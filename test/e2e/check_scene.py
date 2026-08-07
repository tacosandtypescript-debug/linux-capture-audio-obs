#!/usr/bin/env python3
"""Check whether the App Audio Capture source is in the ACTIVE scene,
and grab the PipeWire sink audio to confirm it carries real signal.

Usage: python3 check_scene.py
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
        ident = {
            "op": 1,
            "d": {
                "rpcVersion": 1,
                "eventSubscriptions": (1 << 1) | (1 << 2),  # Inputs + Scenes
            },
        }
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
                    if not m["d"]["requestStatus"]["result"]:
                        raise RuntimeError(f"{req_type} failed")
                    return m["d"].get("responseData", {})

        scene = await request("GetCurrentProgramScene")
        print(f"[ws] current scene: {scene.get('sceneName')}")

        # Find the scene that contains our input and make it active so the
        # source's audio enters the mixer chain (otherwise the meter is 0).
        scenes = (await request("GetSceneList")).get("scenes", [])
        scene_names = [s["sceneName"] for s in scenes]
        print(f"[ws] scenes: {scene_names}")
        home = None
        for s in scene_names:
            items = await request("GetSceneItemList", sceneName=s)
            names = [i.get("sourceName") for i in items.get("sceneItems", [])]
            if INPUT in names:
                home = s
                print(f"[ws] {INPUT!r} found in scene {s!r} (items: {names})")
                break
        if home and scene.get("sceneName") != home:
            await request("SetCurrentProgramScene", sceneName=home)
            print(f"[ws] switched active scene to {home!r}")
            await asyncio.sleep(1.0)
            scene = await request("GetCurrentProgramScene")
            print(f"[ws] current scene now: {scene.get('sceneName')}")
        elif not home:
            print(f"[ws] WARNING: {INPUT!r} not in any scene - meter will read 0")

        # Now grab the OBS sink audio for 2.5 s and measure its peak.
        dump = json.loads(subprocess.run(
            ["pw-dump"], capture_output=True, text=True, timeout=10
        ).stdout)
        sink_ids = [
            n["id"]
            for n in dump
            if n["type"] == "PipeWire:Interface:Node"
            and n.get("info", {}).get("props", {}).get("node.name")
            == "OBS: App Audio Capture"
            and n.get("info", {}).get("props", {}).get("media.class")
            == "Audio/Sink"
        ]
        print(f"[pw] OBS sink nodes: {sink_ids}")
        if not sink_ids:
            sys.exit(1)
        sink = sink_ids[0]
        rec = subprocess.Popen(
            ["pw-record", "--target", str(sink), "--rate", "48000",
             "--channels", "2", "/tmp/obs-sink-check.wav"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        time.sleep(2.5)
        rec.terminate()
        rec.wait(timeout=5)

        import wave, struct, math
        with wave.open("/tmp/obs-sink-check.wav", "rb") as w:
            n = w.getnframes()
            data = w.readframes(n)
            ch = w.getnchannels()
            samples = struct.unpack(f"<{n * ch}h", data)
        peak = max((abs(s) for s in samples), default=0)
        rms = math.sqrt(sum(s * s for s in samples) / max(1, len(samples)))
        print(f"[pw] sink audio: {n * ch} samples, peak={peak}, rms={int(rms)}")
        print(f"[pw] RESULT: {'PASS - sink carries real audio' if peak > 500 else 'FAIL - sink silent'}")


asyncio.run(main())
