#!/usr/bin/env python3
"""Set the App Audio Capture target to a running browser app and verify
that its audio reaches OBS (watches InputVolumeMeters events).

Usage:
    python3 verify_browser.py [target] [password] [inputName]
"""
import asyncio
import base64
import hashlib
import json
import sys
import time

import websockets

URL = "ws://127.0.0.1:4455"
TARGET = sys.argv[1] if len(sys.argv) > 1 else "firefox-bin"
PASSWORD = sys.argv[2] if len(sys.argv) > 2 else ""
INPUT = sys.argv[3] if len(sys.argv) > 3 else "App Audio Capture"
THRESHOLD = 0.0005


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
        # Subscribe to Inputs (1<<1) + InputVolumeMeters (1<<11) so meter
        # events actually arrive; with eventSubscriptions=0 the server
        # sends no events and the meter loop below would always see 0.
        ident = {
            "op": 1,
            "d": {"rpcVersion": 1, "eventSubscriptions": (1 << 1) | (1 << 11)},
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
                        raise RuntimeError(
                            f"{req_type} failed: {m['d']['requestStatus']}"
                        )
                    return m["d"].get("responseData", {})

        ver = await request("GetVersion")
        print(
            f"[ws] OBS {ver.get('obsVersion')} / obs-websocket "
            f"{ver.get('obsWebSocketVersion')} connected OK"
        )

        inputs = (await request("GetInputList")).get("inputs", [])
        names = [i["inputName"] for i in inputs]
        if INPUT not in names:
            print(f"[ws] input {INPUT!r} not found")
            sys.exit(1)

        # Set the target so connect_targets() re-runs under the loop lock.
        await request(
            "SetInputSettings",
            inputName=INPUT,
            inputSettings={
                "mode": 0,
                "match_priority": 0,
                "target": TARGET,
                "except": False,
            },
        )
        st = await request("GetInputSettings", inputName=INPUT)
        print(f"[ws] {INPUT} settings now: {st.get('inputSettings')}")

        print(
            f"[ws] collecting InputVolumeMeters for 8 s "
            f"(target={TARGET!r} must be playing audio)..."
        )
        end = time.monotonic() + 8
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

        print(f"[ws] meter events: {got}, peak linear level: {best:.6f}")
        ok = best > THRESHOLD
        print(
            "[ws] RESULT:",
            "PASS - audio detected inside OBS"
            if ok
            else "FAIL - no audio reached OBS",
        )
        sys.exit(0 if ok else 1)


asyncio.run(main())
