#!/usr/bin/env python3
"""Configure App Audio Capture to MULTI mode with the three browsers and
verify that links are created and the OBS sink carries real audio.

Usage: python3 multi_browser_test.py
"""
import asyncio
import base64
import hashlib
import json
import subprocess
import sys
import time

import websockets

URL = "ws://127.0.0.1:4455"
PASSWORD = ""
INPUT = "App Audio Capture"
# App names as shown in the dropdown (registry global events carry
# application.name but NOT application.process.binary, so the dropdown
# falls back to the app name).
APPS = ["Google Chrome", "Brave", "Firefox"]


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

        # Ensure the scene with our input is active (mixer chain).
        scenes = (await request("GetSceneList")).get("scenes", [])
        for s in scenes:
            items = await request("GetSceneItemList", sceneName=s["sceneName"])
            names = [i.get("sourceName") for i in items.get("sceneItems", [])]
            if INPUT in names:
                await request("SetCurrentProgramScene", sceneName=s["sceneName"])
                print(f"[ws] escena activa: {s['sceneName']!r}")
                break

        # Switch to multi mode with the three browsers.
        apps_array = [
            {"value": a, "enabled": True} for a in APPS
        ]
        await request(
            "SetInputSettings",
            inputName=INPUT,
            inputSettings={
                "mode": 1,               # CAPTURE_MODE_MULTIPLE
                "match_priority": 0,     # binary first
                "apps": apps_array,
                "except": False,
            },
        )
        await asyncio.sleep(1.0)
        st = await request("GetInputSettings", inputName=INPUT)
        print(f"[ws] settings: {st.get('inputSettings')}")

        # Inspect PipeWire: links into the OBS sink.
        dump = json.loads(subprocess.run(
            ["pw-dump"], capture_output=True, text=True, timeout=15
        ).stdout)
        sink = None
        for n in dump:
            if n["type"] == "PipeWire:Interface:Node":
                p = n.get("info", {}).get("props", {})
                if p.get("node.name") == "OBS: App Audio Capture" and \
                        p.get("media.class") == "Audio/Sink":
                    sink = n["id"]
        if sink is None:
            print("[pw] FAIL: OBS sink no encontrado")
            sys.exit(1)
        print(f"[pw] sink OBS: id={sink}")

        in_links = []
        for l in dump:
            if l["type"] != "PipeWire:Interface:Link":
                continue
            p = l.get("info", {}).get("props", {})
            if str(p.get("link.input.node")) == str(sink):
                in_links.append(p.get("link.output.node"))
        print(f"[pw] links hacia el sink: {len(in_links)} -> nodos {sorted(set(in_links))}")

        # Now grab the sink audio and measure the peak.
        rec = subprocess.Popen(
            ["pw-record", "--target", str(sink), "--rate", "48000",
             "--channels", "2", "/tmp/obs-multi.wav"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        time.sleep(3.0)
        rec.terminate()
        rec.wait(timeout=5)

        import math
        import struct
        import wave
        with wave.open("/tmp/obs-multi.wav", "rb") as w:
            n = w.getnframes()
            data = w.readframes(n)
            ch = w.getnchannels()
            samples = struct.unpack(f"<{n * ch}h", data)
        peak = max((abs(s) for s in samples), default=0)
        rms = math.sqrt(sum(s * s for s in samples) / max(1, len(samples)))
        print(f"[pw] sink audio: {n * ch} samples, peak={peak}, rms={int(rms)}")

        ok = len(set(in_links)) >= 3 and peak > 500
        print("[pw] RESULT:", "PASS - 3 apps capturadas con audio real" if ok
              else "FAIL")
        sys.exit(0 if ok else 1)


asyncio.run(main())
