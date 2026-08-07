#!/usr/bin/env python3
"""End-to-end verification for obs-app-audio-capture.

Connects to the obs-websocket v5 server of a running OBS, locates the
"App Audio Capture (PipeWire)" input and watches its InputVolumeMeters
events while an application (pw-play) is playing a tone. Exits 0 when a
non-silent level is observed (i.e. the PipeWire capture path into OBS
works end to end).

Usage:
    python3 verify_capture.py [inputName]
"""
import asyncio
import base64
import hashlib
import json
import sys
import time

import websockets

URL = "ws://127.0.0.1:4455"
INPUT = sys.argv[1] if len(sys.argv) > 1 else "App Audio Capture"
TARGET = "pw-play"
SCENE = "Escena"
THRESHOLD = 0.0005  # linear peak ~ -66 dB: clearly audible, far above silence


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
        if hello["op"] != 0:
            sys.exit(f"expected Hello, got: {hello}")

        auth = hello["d"].get("authentication")
        ident = {"op": 1, "d": {"rpcVersion": 1, "eventSubscriptions": 0}}
        if auth:
            # obs-websocket >= 5.1 expects the computed challenge as a
            # plain string (older 5.0 expected an object).
            ident["d"]["authentication"] = auth_string(
                "", auth["salt"], auth["challenge"]
            )
        await ws.send(json.dumps(ident))
        while True:
            msg = json.loads(await ws.recv())
            if msg["op"] == 2:
                break
            if msg.get("d", {}).get("error"):
                sys.exit(f"identify failed: {msg}")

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
                        raise RuntimeError(
                            f"{req_type} failed: {m['d']['requestStatus']}"
                        )
                    return m["d"]["responseData"]

        ver = await request("GetVersion")
        print(
            f"[ws] OBS {ver.get('obsVersion')} / obs-websocket "
            f"{ver.get('obsWebSocketVersion')} connected OK"
        )

        inputs = (await request("GetInputList")).get("inputs", [])
        names = [i["inputName"] for i in inputs]
        print(f"[ws] current inputs: {names}")
        created = False
        if INPUT not in names:
            print(f"[ws] input {INPUT!r} missing, creating it...")
            await request(
                "CreateInput",
                sceneName=SCENE,
                inputName=INPUT,
                inputKind="app_audio_capture_pipewire",
                inputSettings={
                    "mode": 0,
                    "match_priority": 0,
                    "target": TARGET,
                    "except": False,
                },
            )
            created = True

        # Make sure the input is shown in the scene so the source is
        # active (its PipeWire stream only runs while visible).
        items = (
            await request("GetSceneItemList", sceneName=SCENE)
        ).get("sceneItems", [])
        if not any(i.get("sourceName") == INPUT for i in items):
            print(f"[ws] adding {INPUT!r} to scene {SCENE!r}...")
            await request(
                "CreateSceneItem", sceneName=SCENE, sourceName=INPUT
            )
            created = True
        if created:
            await asyncio.sleep(1.0)  # let the sink and links be set up

        st = await request("GetInputSettings", inputName=INPUT)
        print(f"[ws] {INPUT} settings: {st.get('inputSettings')}")

        print(f"[ws] collecting InputVolumeMeters for 6 s (a tone must be playing)...")
        end = time.monotonic() + 6
        best = 0.0
        got = 0
        while time.monotonic() < end:
            try:
                m = json.loads(
                    await asyncio.wait_for(ws.recv(), timeout=end - time.monotonic())
                )
            except asyncio.TimeoutError:
                break
            if m.get("op") != 5:
                continue
            ev = m["d"]
            if ev.get("eventType") != "InputVolumeMeters":
                continue
            for inp in ev["eventData"]["inputs"]:
                if inp["inputName"] != INPUT:
                    continue
                got += 1
                for chan in inp["inputLevelsMul"]:
                    best = max(best, max(chan))

        print(f"[ws] meter events for {INPUT}: {got}, peak linear level: {best:.6f}")
        ok = best > THRESHOLD
        print(
            "[ws] RESULT:",
            "PASS - audio detected inside OBS" if ok else "FAIL - no audio reached OBS",
        )
        sys.exit(0 if ok else 1)


asyncio.run(main())
