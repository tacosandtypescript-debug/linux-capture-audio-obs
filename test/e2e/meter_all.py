#!/usr/bin/env python3
"""Measure InputVolumeMeters for ALL inputs, to tell whether the websocket
meter events work at all and which inputs have signal."""
import asyncio
import base64
import hashlib
import json
import sys
import time

import websockets

URL = "ws://127.0.0.1:4455"
PASSWORD = ""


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
                    return m["d"].get("responseData", {})

        inputs = (await request("GetInputList")).get("inputs", [])
        print(f"[ws] inputs: {[i['inputName'] for i in inputs]}")

        print("[ws] collecting meters for 8s...")
        end = time.monotonic() + 8
        best = {}  # inputName -> peak
        events = 0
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
            events += 1
            for inp in ev["eventData"]["inputs"]:
                pk = max((max(ch) for ch in inp["inputLevelsMul"]), default=0.0)
                if pk > best.get(inp["inputName"], 0.0):
                    best[inp["inputName"]] = pk
        print(f"[ws] meter events received: {events}")
        for name, pk in best.items():
            print(f"[ws]   {name}: peak={pk:.6f}")


asyncio.run(main())
