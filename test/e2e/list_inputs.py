#!/usr/bin/env python3
"""List all App Audio Capture inputs and their current settings."""
import asyncio
import base64
import hashlib
import json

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

        inputs = (await request("GetInputList")).get("inputs", [])
        for i in inputs:
            if i.get("inputKind") != "app_audio_capture_pipewire":
                continue
            name = i["inputName"]
            st = (await request("GetInputSettings", inputName=name)).get(
                "inputSettings", {}
            )
            print(f"  {name!r}: {st}")


asyncio.run(main())
