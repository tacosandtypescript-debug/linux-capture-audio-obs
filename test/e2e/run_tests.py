#!/usr/bin/env python3
"""E2E test suite for obs-app-audio-capture.

Built on the e2e-testing-patterns skill:

- Page Object: lib/obs_client.py wraps the OBS WebSocket protocol.
- Fixtures:   lib/fixtures.py creates/destroys tone apps and sources.
- Waits:      lib/pipewire.py polls conditions instead of fixed sleeps.
- Independence: every test creates its own inputs/apps and removes them.

Run:  python3 run_tests.py
"""
import asyncio
import sys
import traceback

from lib import pipewire as pw
from lib.fixtures import CaptureSource, ToneApp
from lib.obs_client import ObsClient

# Each test function receives (client, ctx) and returns None or raises.
TESTS = []


def test(fn):
    TESTS.append(fn)
    return fn


@test
async def test_capture_single_app(client, ctx):
    """One source + one playing app -> links created, real audio captured."""
    with ToneApp("pw-play", freq=440) as app:
        async with CaptureSource(client, "E2E Single") as source:
            await client.set_target(source, app)
            sink = pw.wait_until(
                lambda: next((s for s in pw.obs_capture_sinks()
                              if s[1] == "OBS: E2E Single"), None),
                what="OBS sink for E2E Single",
            )[0]
            # The plugin must link both FL and FR ports of the app.
            ids = pw.wait_links_into(sink, 2, timeout=15)
            assert ids, "no links into the capture sink"
            # And the sink must carry real audio (peak well above noise).
            peak = pw.wait_audio_on_sink(sink, threshold=500, timeout=15)
            assert peak > 500, f"sink silent, peak={peak}"


@test
async def test_two_sources_are_isolated(client, ctx):
    """Two sources, two apps: each sink links ONLY its own app."""
    with ToneApp("pw-play", freq=440) as app_a, \
            ToneApp("paplay", freq=554) as app_b:
        async with CaptureSource(client, "E2E Iso A", target=app_a) as sa, \
                CaptureSource(client, "E2E Iso B", target=app_b) as sb:
            sink_a = pw.wait_until(
                lambda: next((s for s in pw.obs_capture_sinks()
                              if s[1] == "OBS: E2E Iso A"), None),
                what="sink A")[0]
            sink_b = pw.wait_until(
                lambda: next((s for s in pw.obs_capture_sinks()
                              if s[1] == "OBS: E2E Iso B"), None),
                what="sink B")[0]
            links_a = pw.wait_links_into(sink_a, 2, timeout=15)
            links_b = pw.wait_links_into(sink_b, 2, timeout=15)
            # Resolve node ids to app names to prove isolation.
            nodes = {nid: name for nid, name, _ in pw.audio_app_nodes()}
            names_a = {nodes.get(i, "?") for i in links_a}
            names_b = {nodes.get(i, "?") for i in links_b}
            assert names_a == {app_a}, f"sink A captured {names_a}"
            assert names_b == {app_b}, f"sink B captured {names_b}"
            # Both sinks should carry their own tone.
            pw.wait_audio_on_sink(sink_a, threshold=500, timeout=15)
            pw.wait_audio_on_sink(sink_b, threshold=500, timeout=15)


@test
async def test_target_with_nowplaying_marker(client, ctx):
    """Regression: selecting an app from the editable dropdown stores the
    visible text including the localized '(now playing)' marker; the
    plugin must strip it and still match the app."""
    with ToneApp("pw-play", freq=440) as app:
        async with CaptureSource(client, "E2E Marker",
                                 target=f"{app} (sonando)") as source:
            sink = pw.wait_until(
                lambda: next((s for s in pw.obs_capture_sinks()
                              if s[1] == "OBS: E2E Marker"), None),
                what="marker sink")[0]
            ids = pw.wait_links_into(sink, 2, timeout=15)
            assert ids, "no links: marker was not stripped"
            peak = pw.wait_audio_on_sink(sink, threshold=500, timeout=15)
            assert peak > 500, f"sink silent, peak={peak}"


@test
async def test_source_teardown_removes_sink(client, ctx):
    """Removing a source must remove its private PipeWire sink."""
    node_name = "OBS: E2E Teardown"
    async with CaptureSource(client, "E2E Teardown", target="pw-play"):
        pw.wait_until(
            lambda: next((s for s in pw.obs_capture_sinks()
                          if s[1] == node_name), None),
            what="teardown sink",
        )
    pw.wait_obs_sink_gone(node_name, timeout=15)


@test
async def test_reconnect_when_app_restarts(client, ctx):
    """App closes -> links die; app returns -> links re-created."""
    async with CaptureSource(client, "E2E Reconn", target="pw-play") as source:
        # First run: capture works.
        with ToneApp("pw-play", freq=440, seconds=60) as app:
            sink = pw.wait_until(
                lambda: next((s for s in pw.obs_capture_sinks()
                              if s[1] == "OBS: E2E Reconn"), None),
                what="reconnect sink")[0]
            pw.wait_links_into(sink, 2, timeout=15)
            # The app closes: links must disappear by themselves.
        pw.wait_no_links(sink, timeout=15)
        # The app returns: the registry re-links it automatically.
        with ToneApp("pw-play", freq=440, seconds=60) as app2:
            pw.wait_links_into(sink, 2, timeout=20)


@test
async def test_inverted_selection(client, ctx):
    """Inverted selection links the other app, not the excluded one."""
    with ToneApp("pw-play", freq=440) as excluded, \
            ToneApp("paplay", freq=554) as included:
        async with CaptureSource(client, "E2E Except", target=excluded) as source:
            await client.request(
                "SetInputSettings", inputName=source,
                inputSettings={"target": excluded, "except": True},
            )
            sink = pw.wait_until(
                lambda: next((s for s in pw.obs_capture_sinks()
                              if s[1] == "OBS: E2E Except"), None),
                what="except sink")[0]
            ids = pw.wait_links_into(sink, 2, timeout=15)
            nodes = {nid: name for nid, name, _ in pw.audio_app_nodes()}
            names = {nodes.get(i, "?") for i in ids}
            assert excluded not in names, f"excluded app linked: {names}"
            assert included in names, f"included app missing: {names}"


@test
async def test_monitor_forwards_audio(client, ctx):
    """E2E: app -> OBS sink -> OBS mixer -> monitoring -> system sink."""
    with ToneApp("pw-play", freq=440, seconds=90) as app:
        async with CaptureSource(client, "E2E Monitor", target=app) as source:
            sink = pw.wait_until(
                lambda: next((s for s in pw.obs_capture_sinks()
                              if s[1] == "OBS: E2E Monitor"), None),
                what="monitor sink")[0]
            pw.wait_links_into(sink, 2, timeout=15)
            # Force OBS to process the source's audio (monitor-only).
            await client.set_monitor(source, "OBS_MONITORING_TYPE_MONITOR_ONLY")
            sys_sinks = pw.wait_until(
                lambda: pw.system_sinks() or None, what="system sink")
            sys_sink = sys_sinks[0]
            # Isolate the OBS path: cut the app's direct system links.
            app_node = pw.wait_app_running(app, timeout=15)
            removed = pw.disconnect_links(app_node, sys_sink)
            # The tone must still reach the system sink - only via OBS.
            peak = pw.wait_audio_on_sink(sys_sink, threshold=500,
                                         timeout=20)
            assert peak > 500, "no audio reached system sink via OBS"
            assert removed >= 0, f"unexpected disconnect result {removed}"
            await client.set_monitor(source, "OBS_MONITORING_TYPE_NONE")


async def main():
    client = ObsClient()
    await client.connect()
    passed, failed = 0, 0
    try:
        for fn in TESTS:
            name = fn.__name__
            print(f"\n=== {name} ===")
            try:
                await fn(client, None)
                print(f"  PASS  {name}")
                passed += 1
            except Exception as e:  # noqa: BLE001 - report and continue
                print(f"  FAIL  {name}: {e}")
                traceback.print_exc(limit=2)
                failed += 1
    finally:
        await client.close()
    print(f"\n{'=' * 50}\nRESULT: {passed} passed, {failed} failed "
          f"({len(TESTS)} total)")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    asyncio.run(main())
