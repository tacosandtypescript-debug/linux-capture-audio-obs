#!/usr/bin/env python3
"""Probe OBS scene/studio state and mixer audio routing."""
import asyncio
import base64
import hashlib
import json
import sys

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
        ident = {"op": 1, "d": {"rpcVersion": 1, "eventSubscriptions": (1 << 1)}}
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
                    return m["d"]

        print("[ws] GetStudioModeEnabled:",
              (await request("GetStudioModeEnabled")).get("responseData"))
        print("[ws] GetCurrentProgramScene:",
              (await request("GetCurrentProgramScene")).get("responseData"))
        print("[ws] GetSceneList:",
              (await request("GetSceneList")).get("responseData"))
        # Old-style calls may also report the current scene
        try:
            print("[ws] GetCurrentScene:",
                  (await request("GetCurrentScene")).get("responseData"))
        except Exception as e:
            print("[ws] GetCurrentScene error:", e)
        # Input audio state
        try:
            print("[ws] GetInputVolume:",
                  (await request("GetInputVolume",
                                 inputName="App Audio Capture")).get("responseData"))
        except Exception as e:
            print("[ws] GetInputVolume error:", e)


asyncio.run(main())
