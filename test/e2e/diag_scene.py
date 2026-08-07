#!/usr/bin/env python3
"""Print the raw GetCurrentProgramScene / GetSceneList responses."""
import asyncio
import json
import sys

sys.path.insert(0, ".")
from lib.obs_client import ObsClient  # noqa: E402


async def main():
    client = ObsClient()
    await client.connect()
    try:
        cur = await client.request("GetCurrentProgramScene")
        print("GetCurrentProgramScene:", json.dumps(cur))
        scenes = await client.request("GetSceneList")
        print("GetSceneList:", json.dumps(scenes)[:400])
    finally:
        await client.close()


asyncio.run(main())
