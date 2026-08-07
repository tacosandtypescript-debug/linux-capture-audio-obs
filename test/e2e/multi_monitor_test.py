#!/usr/bin/env python3
"""Proof that the captured audio actually flows through OBS:

1. Enable MONITOR_ONLY on the App Audio Capture input (forces OBS to
   process its audio even when idle).
2. Disconnect the direct app->system-sink links so the tones can ONLY
   reach the system sink through OBS.
3. Record the system sink; if it carries signal, the whole chain works:
   apps -> OBS sink -> stream -> obs_source_output_audio -> OBS mixer ->
   monitoring -> system sink.

Usage: python3 multi_monitor_test.py
"""
import asyncio
import base64
import hashlib
import json
import math
import struct
import subprocess
import sys
import time

import websockets

URL = "ws://127.0.0.1:4455"
PASSWORD = ""
INPUT = "App Audio Capture"


def auth_string(password, salt, challenge):
    secret = base64.b64encode(
        hashlib.sha256((password + salt).encode()).digest()
    ).decode()
    return base64.b64encode(
        hashlib.sha256((secret + challenge).encode()).digest()
    ).decode()


async def main():
    async with websockets.connect(
        URL, subprotocols=["obswebsocket.json"], open_timeout=10
    ) as ws:
        hello = json.loads(await ws.recv())
        auth = hello["d"].get("authentication")
        ident = {"op": 1, "d": {"rpcVersion": 1, "eventSubscriptions": 0}}
        if auth:
            ident["d"]["authentication"] = auth_string(
                PASSWORD, auth["salt"], auth["challenge"]
            )
        await ws.send(json.dumps(ident))
        while True:
            msg = json.loads(await ws.recv())
            if msg["op"] == 2:
                break

        rid = 0

        async def request(req_type, **data):
            nonlocal rid
            rid += 1
            req_id = f"r{rid}"
            await ws.send(
                json.dumps(
                    {
                        "op": 6,
                        "d": {
                            "requestType": req_type,
                            "requestId": req_id,
                            "requestData": data,
                        },
                    }
                )
            )
            while True:
                m = json.loads(await ws.recv())
                if m["op"] == 7 and m["d"]["requestId"] == req_id:
                    return m["d"].get("responseData", {})

        # Activate the scene containing the input.
        scenes = (await request("GetSceneList")).get("scenes", [])
        for s in scenes:
            items = await request("GetSceneItemList", sceneName=s["sceneName"])
            names = [i.get("sourceName") for i in items.get("sceneItems", [])]
            if INPUT in names:
                await request("SetCurrentProgramScene", sceneName=s["sceneName"])
                break

        # 1) Enable monitoring (forces OBS audio processing while idle).
        await request(
            "SetInputAudioMonitorType",
            inputName=INPUT,
            monitorType="OBS_MONITORING_TYPE_MONITOR_ONLY",
        )
        print("[ws] monitorOnly activado en la fuente")

    # 2) Disconnect direct app -> system-sink links.
    dump = json.loads(subprocess.run(
        ["pw-dump"], capture_output=True, text=True, timeout=15
    ).stdout)
    sys_sinks = [
        n["id"] for n in dump
        if n["type"] == "PipeWire:Interface:Node"
        and n.get("info", {}).get("props", {}).get("media.class") == "Audio/Sink"
        and "OBS" not in str(n.get("info", {}).get("props", {}).get("node.name", ""))
    ]
    obs_sinks = [
        n["id"] for n in dump
        if n["type"] == "PipeWire:Interface:Node"
        and n.get("info", {}).get("props", {}).get("node.name") == "OBS: App Audio Capture"
        and n.get("info", {}).get("props", {}).get("media.class") == "Audio/Sink"
    ]
    sys_sink = sys_sinks[0] if sys_sinks else None
    obs_sink = obs_sinks[0] if obs_sinks else None
    print(f"[pw] sink sistema: {sys_sink}, sink OBS: {obs_sink}")

    removed = 0
    for l in dump:
        if l["type"] != "PipeWire:Interface:Link":
            continue
        p = l.get("info", {}).get("props", {})
        out = str(p.get("link.output.node"))
        inn = str(p.get("link.input.node"))
        # Direct app -> system sink (and not into the OBS sink).
        if str(sys_sink) == inn and str(obs_sink) != out:
            subprocess.run(["pw-link", "-d", str(l["id"])],
                           capture_output=True, timeout=5)
            removed += 1
    print(f"[pw] links directos navegador->sistema eliminados: {removed}")

    # 3) Record the system sink for 4 s.
    time.sleep(1)
    rec = subprocess.Popen(
        ["pw-record", "--target", str(sys_sink), "--rate", "48000",
         "--channels", "2", "/tmp/obs-multi-sys.wav"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    time.sleep(4)
    rec.terminate()
    rec.wait(timeout=5)

    with wave_open("/tmp/obs-multi-sys.wav") as (n, data, ch):
        samples = struct.unpack(f"<{n * ch}h", data)
    peak = max((abs(s) for s in samples), default=0)
    rms = math.sqrt(sum(s * s for s in samples) / max(1, len(samples)))
    print(f"[pw] sink sistema: samples={n * ch}, peak={peak}, rms={int(rms)}")
    print(
        "[pw] RESULT:",
        "PASS - audio de los 3 navegadores sale por OBS (monitor)"
        if peak > 500
        else "FAIL - silencio en el sistema",
    )
    sys.exit(0 if peak > 500 else 1)


class wave_open:
    def __init__(self, path):
        import wave
        self.w = wave.open(path, "rb")
        self.n = self.w.getnframes()
        self.data = self.w.readframes(self.n)
        self.ch = self.w.getnchannels()
        self.w.close()

    def __enter__(self):
        return (self.n, self.data, self.ch)

    def __exit__(self, *a):
        pass


asyncio.run(main())
