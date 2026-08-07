#!/usr/bin/env python3
"""Two-source isolation test: each App Audio Capture instance must only
link its OWN selected app (one source = one app)."""
import asyncio
import base64
import hashlib
import json
import subprocess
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
        names = [i["inputName"] for i in inputs
                 if i.get("inputKind") == "app_audio_capture_pipewire"]
        if len(names) < 2:
            print(f"[ws] se necesitan 2 fuentes, hay: {names}")
            sys.exit(1)
        src1, src2 = names[0], names[1]
        print(f"[ws] fuente 1: {src1!r} -> pw-play")
        print(f"[ws] fuente 2: {src2!r} -> Brave (no suena, no debe linkear)")

        await request(
            "SetInputSettings",
            inputName=src1,
            inputSettings={"match_priority": 0, "target": "pw-play", "except": False},
        )
        await request(
            "SetInputSettings",
            inputName=src2,
            inputSettings={"match_priority": 0, "target": "Brave", "except": False},
        )
        await asyncio.sleep(1.5)

    dump = json.loads(subprocess.run(
        ["pw-dump"], capture_output=True, text=True, timeout=15
    ).stdout)
    # sink por fuente (uno por instancia)
    sinks = {}
    for n in dump:
        if n["type"] == "PipeWire:Interface:Node":
            p = n.get("info", {}).get("props", {})
            nm = p.get("node.name", "")
            if nm.startswith("OBS:") and p.get("media.class") == "Audio/Sink":
                sinks[nm] = n["id"]
    print(f"[pw] sinks: {sinks}")

    linked = {}
    for l in dump:
        if l["type"] != "PipeWire:Interface:Link":
            continue
        p = l.get("info", {}).get("props", {})
        inn = str(p.get("link.input.node"))
        for nm, sid in sinks.items():
            if str(sid) == inn:
                linked.setdefault(nm, []).append(str(p.get("link.output.node")))

    ok = True
    for nm, sid in sinks.items():
        srcs = linked.get(nm, [])
        print(f"[pw] {nm!r} (sink {sid}): links desde {sorted(set(srcs))}")
        if "pw-play" in nm.lower() or nm == "OBS: App Audio Capture":
            # fuente 1 debe tener a pw-play
            if "78" not in srcs:
                ok = False
        else:
            # la otra fuente NO debe capturar pw-play
            if "78" in srcs:
                ok = False
    print("[pw] RESULT:", "PASS - cada fuente captura solo su app" if ok else "FAIL")
    sys.exit(0 if ok else 1)


asyncio.run(main())
