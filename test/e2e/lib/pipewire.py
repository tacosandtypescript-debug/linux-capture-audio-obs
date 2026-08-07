"""PipeWire introspection helpers for the E2E suite.

Follows e2e-testing-patterns: instead of fixed sleeps, every condition
(links created, node running, audio present) is polled with wait_until().
"""
import json
import math
import struct
import subprocess
import time

APP_CLASS = "Stream/Output/Audio"
OBS_SINK_PREFIX = "OBS:"


def pw_dump():
    """All PipeWire objects as a flat list.

    pw-dump can emit several concatenated JSON documents (one array per
    batch of changes), so we parse every document with raw_decode and
    merge the arrays instead of assuming a single array.
    """
    out = subprocess.run(
        ["pw-dump"], capture_output=True, text=True, timeout=15
    )
    if out.returncode != 0:
        raise RuntimeError(f"pw-dump failed: {out.stderr.strip()}")
    text = out.stdout.strip()
    if not text:
        return []
    decoder = json.JSONDecoder()
    docs, i = [], 0
    while i < len(text):
        while i < len(text) and text[i] in " \t\r\n":
            i += 1
        if i >= len(text):
            break
        obj, j = decoder.raw_decode(text, i)
        docs.append(obj)
        i = j
    merged = []
    for doc in docs:
        merged.extend(doc if isinstance(doc, list) else [doc])
    return merged


def wait_until(predicate, timeout=15, interval=0.25, what=""):
    """Poll `predicate` until truthy or timeout. Returns the value.

    Raises AssertionError with a descriptive message on timeout.
    """
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        last = predicate()
        if last:
            return last
        time.sleep(interval)
    raise AssertionError(f"timed out waiting for: {what or predicate}")


# ----------------------------------------------------------------------
# Nodes
# ----------------------------------------------------------------------

def audio_app_nodes():
    """[(id, node_name, state)] of app output nodes (Stream/Output/Audio)."""
    result = []
    for n in pw_dump():
        if n.get("type") != "PipeWire:Interface:Node":
            continue
        props = n.get("info", {}).get("props", {})
        if props.get("media.class") != APP_CLASS:
            continue
        result.append((n["id"], props.get("node.name", "?"),
                       n.get("info", {}).get("state")))
    return result


def wait_app_running(app_name, timeout=15):
    """Wait until an app output node with the given name is running."""
    def check():
        for nid, name, state in audio_app_nodes():
            if name == app_name and state == "running":
                return nid
        return None
    return wait_until(check, timeout=timeout,
                      what=f"app {app_name!r} running")


def wait_app_gone(app_name, timeout=15):
    """Wait until no app output node with the given name exists."""
    def check():
        return not any(name == app_name for _, name, _ in audio_app_nodes())
    return wait_until(check, timeout=timeout,
                      what=f"app {app_name!r} gone")


# ----------------------------------------------------------------------
# OBS capture sinks
# ----------------------------------------------------------------------

def obs_capture_sinks():
    """[(node_id, node_name)] of OBS virtual capture sinks (Audio/Sink)."""
    result = []
    for n in pw_dump():
        if n.get("type") != "PipeWire:Interface:Node":
            continue
        props = n.get("info", {}).get("props", {})
        if props.get("media.class") != "Audio/Sink":
            continue
        name = props.get("node.name", "")
        if name.startswith(OBS_SINK_PREFIX):
            result.append((n["id"], name))
    return result


def system_sinks():
    """[node_id] of non-OBS Audio/Sink nodes (the real system output)."""
    result = []
    for n in pw_dump():
        if n.get("type") != "PipeWire:Interface:Node":
            continue
        props = n.get("info", {}).get("props", {})
        if props.get("media.class") == "Audio/Sink" and \
                not props.get("node.name", "").startswith(OBS_SINK_PREFIX):
            result.append(n["id"])
    return result


def links_into(sink_id):
    """[output_node_id] of links whose input is `sink_id`."""
    result = []
    for l in pw_dump():
        if l.get("type") != "PipeWire:Interface:Link":
            continue
        props = l.get("info", {}).get("props", {})
        if str(props.get("link.input.node")) == str(sink_id):
            result.append(int(props.get("link.output.node")))
    return result


def wait_links_into(sink_id, count, timeout=15):
    """Wait until the sink has at least `count` links; return the ids."""
    return wait_until(
        lambda: links_into(sink_id) if len(links_into(sink_id)) >= count
        else None,
        timeout=timeout, what=f"{count} links into sink {sink_id}",
    )


def wait_no_links(sink_id, timeout=15):
    """Wait until the sink has zero links."""
    return wait_until(
        lambda: True if not links_into(sink_id) else None,
        timeout=timeout, what=f"no links into sink {sink_id}",
    )


def wait_obs_sink_gone(node_name, timeout=15):
    """Wait until an OBS capture sink is removed after source teardown."""
    return wait_until(
        lambda: not any(name == node_name for _, name in obs_capture_sinks()),
        timeout=timeout, what=f"OBS sink {node_name!r} gone",
    )


# ----------------------------------------------------------------------
# Audio measurement
# ----------------------------------------------------------------------

def grab_sink_audio(sink_id, seconds=3.0):
    """Record a sink for `seconds` and return (peak, rms) of the samples."""
    rec = subprocess.Popen(
        ["pw-record", "--target", str(sink_id), "--rate", "48000",
         "--channels", "2", "/tmp/e2e-grab.wav"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    time.sleep(seconds)
    rec.terminate()
    rec.wait(timeout=5)

    import wave
    with wave.open("/tmp/e2e-grab.wav", "rb") as w:
        n = w.getnframes()
        data = w.readframes(n)
        ch = w.getnchannels()
    if not data:
        return 0, 0
    samples = struct.unpack(f"<{n * ch}h", data)
    peak = max((abs(s) for s in samples), default=0)
    rms = math.sqrt(sum(s * s for s in samples) / max(1, len(samples)))
    return peak, int(rms)


def wait_audio_on_sink(sink_id, threshold=500, seconds=2.0, timeout=15):
    """Wait until the sink carries real audio above `threshold`."""
    def check():
        peak, _ = grab_sink_audio(sink_id, seconds)
        return peak if peak > threshold else None
    return wait_until(check, timeout=timeout,
                      what=f"audio (peak>{threshold}) on sink {sink_id}")


def wait_silent_on_sink(sink_id, seconds=2.0, timeout=15):
    """Wait until the sink is silent (peak below threshold)."""
    def check():
        peak, _ = grab_sink_audio(sink_id, seconds)
        return True if peak < 200 else None
    return wait_until(check, timeout=timeout,
                      what=f"silence on sink {sink_id}")


# ----------------------------------------------------------------------
# Link manipulation (for the isolated-monitor E2E test)
# ----------------------------------------------------------------------

def disconnect_links(app_node_id, to_sink_id):
    """Disconnect all links app_node -> to_sink_id; return count removed."""
    removed = 0
    for l in pw_dump():
        if l.get("type") != "PipeWire:Interface:Link":
            continue
        props = l.get("info", {}).get("props", {})
        if str(props.get("link.output.node")) == str(app_node_id) and \
                str(props.get("link.input.node")) == str(to_sink_id):
            subprocess.run(["pw-link", "-d", str(l["id"])],
                           capture_output=True, timeout=5)
            removed += 1
    return removed


def link_ports(out_name, in_name):
    """Create a link between named ports (pw-link -l). Returns exit code."""
    r = subprocess.run(["pw-link", "-l", out_name, in_name],
                       capture_output=True, text=True, timeout=5)
    return r.returncode


def port_names():
    """(out_names, in_names) tuples from pw-link -o / -i."""
    out = subprocess.run(["pw-link", "-o"], capture_output=True, text=True,
                         timeout=5).stdout.splitlines()
    inp = subprocess.run(["pw-link", "-i"], capture_output=True, text=True,
                         timeout=5).stdout.splitlines()
    return out, inp
