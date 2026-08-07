"""Page-object for the OBS WebSocket (v5) protocol.

Encapsulates connection, authentication and high-level helpers so tests
talk about intent ("set the source target", "activate the scene") instead
of protocol details. Follows the Page Object pattern from
e2e-testing-patterns.

Usage:
    client = ObsClient()
    client.connect()
    try:
        client.set_target("App Audio Capture", "Firefox")
    finally:
        client.close()
"""
import asyncio
import base64
import hashlib
import json

import websockets

URL = "ws://127.0.0.1:4455"
PASSWORD = ""


def _auth_string(password, salt, challenge):
    secret = base64.b64encode(
        hashlib.sha256((password + salt).encode()).digest()
    ).decode()
    return base64.b64encode(
        hashlib.sha256((secret + challenge).encode()).digest()
    ).decode()


class ObsClient:
    """A single authenticated OBS WebSocket session."""

    def __init__(self, url=URL, password=PASSWORD):
        self.url = url
        self.password = password
        self._ws = None
        self._rid = 0

    async def connect(self):
        self._ws = await websockets.connect(
            self.url, subprotocols=["obswebsocket.json"], open_timeout=10
        )
        hello = json.loads(await self._ws.recv())
        auth = hello["d"].get("authentication")
        ident = {"op": 1, "d": {"rpcVersion": 1, "eventSubscriptions": 0}}
        if auth:
            ident["d"]["authentication"] = _auth_string(
                self.password, auth["salt"], auth["challenge"]
            )
        await self._ws.send(json.dumps(ident))
        while True:
            msg = json.loads(await self._ws.recv())
            if msg["op"] == 2:  # Identified
                return

    async def close(self):
        if self._ws:
            await self._ws.close()
            self._ws = None

    async def request(self, req_type, **data):
        """Send a request and return responseData (raises on failure)."""
        self._rid += 1
        req_id = f"r{self._rid}"
        await self._ws.send(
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
            m = json.loads(await self._ws.recv())
            if m["op"] == 7 and m["d"]["requestId"] == req_id:
                status = m["d"].get("requestStatus", {})
                if not status.get("result"):
                    raise RuntimeError(
                        f"{req_type} failed: {status.get('code')} "
                        f"{status.get('comment', '')}"
                    )
                return m["d"].get("responseData", {})

    # ------------------------------------------------------------------
    # High-level helpers
    # ------------------------------------------------------------------

    async def list_plugin_inputs(self):
        """Names of all App Audio Capture inputs (empty list if none)."""
        inputs = (await self.request("GetInputList")).get("inputs", [])
        return [
            i["inputName"]
            for i in inputs
            if i.get("inputKind") == "app_audio_capture_pipewire"
        ]

    async def ensure_inputs(self, count, base_name="E2E Capture"):
        """Return `count` plugin input names, creating missing ones.

        Idempotent: reuses existing inputs when possible so re-runs do not
        pile up sources. Creates fresh, clean inputs otherwise.
        """
        names = await self.list_plugin_inputs()
        while len(names) < count:
            name = f"{base_name} {len(names) + 1}"
            await self.request(
                "CreateInput",
                inputName=name,
                inputKind="app_audio_capture_pipewire",
                inputSettings={},
            )
            names.append(name)
        return names[:count]

    async def set_target(self, input_name, target, match_priority=0):
        await self.request(
            "SetInputSettings",
            inputName=input_name,
            inputSettings={
                "target": target,
                "match_priority": match_priority,
                "except": False,
            },
        )

    async def get_settings(self, input_name):
        return (await self.request(
            "GetInputSettings", inputName=input_name
        )).get("inputSettings", {})

    async def activate_scene_with(self, input_name):
        """Make active the scene that contains `input_name` (if any)."""
        scenes = (await self.request("GetSceneList")).get("scenes", [])
        for s in scenes:
            items = await self.request(
                "GetSceneItemList", sceneName=s["sceneName"]
            )
            names = [i.get("sourceName") for i in items.get("sceneItems", [])]
            if input_name in names:
                await self.request(
                    "SetCurrentProgramScene", sceneName=s["sceneName"]
                )
                return s["sceneName"]
        return None

    async def set_monitor(self, input_name, monitor_type):
        """monitor_type: OBS_MONITORING_TYPE_NONE or _MONITOR_ONLY."""
        await self.request(
            "SetInputAudioMonitorType",
            inputName=input_name,
            monitorType=monitor_type,
        )

    async def get_monitor(self, input_name):
        return (await self.request(
            "GetInputAudioMonitorType", inputName=input_name
        )).get("monitorType", "")


async def with_client(fn):
    """Run async fn(client) with a connected client, always closed."""
    client = ObsClient()
    await client.connect()
    try:
        return await fn(client)
    finally:
        await client.close()
