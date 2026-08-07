#!/usr/bin/env python3
"""Toggle the input monitor type off and back on, then check whether the
OBS-Monitor node in PipeWire gets linked to the system sink."""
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


async def set_monitor(ws, req, monitor_type):
    await ws.send(json.dumps({
        "op": 6,
        "d": {
            "requestType": "SetInputAudioMonitorType",
            "requestId": "t1",
            "requestData": {"inputName": INPUT, "monitorType": monitor_type},
        },
    }))
    while True:
        m = json.loads(await ws.recv())
        if m.get("op") == 7 and m["d"].get("requestId") == "t1":
            return m["d"].get("requestStatus", {})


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

        print("[ws] monitor OFF:", await set_monitor(ws, None, "OBS_MONITORING_TYPE_NONE"))
        await asyncio.sleep(2)
        print("[ws] monitor ON :", await set_monitor(ws, None, "OBS_MONITORING_TYPE_MONITOR_ONLY"))
        await asyncio.sleep(3)

    dump = json.loads(subprocess.run(
        ["pw-dump"], capture_output=True, text=True, timeout=15
    ).stdout)
    mon = None
    for n in dump:
        if n["type"] == "PipeWire:Interface:Node":
            p = n.get("info", {}).get("props", {})
            if p.get("node.name") == "OBS-Monitor":
                mon = n
    if mon is None:
        print("[pw] OBS-Monitor no existe")
        sys.exit(1)
    mon_id = mon["id"]
    print(f"[pw] OBS-Monitor: id={mon_id} state={mon['info'].get('state')}")
    links = []
    for l in dump:
        if l["type"] != "PipeWire:Interface:Link":
            continue
        p = l.get("info", {}).get("props", {})
        if str(p.get("link.output.node")) == str(mon_id):
            links.append(p.get("link.input.node"))
    print(f"[pw] links OBS-Monitor -> {sorted(set(links))}")
    ok = mon["info"].get("state") == "running" and len(links) > 0
    print("[pw] RESULT:", "PASS - monitor conectado al sistema" if ok else "FAIL")
    sys.exit(0 if ok else 1)


asyncio.run(main())
