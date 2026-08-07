#!/usr/bin/env python3
"""Grab the OBS virtual capture sink for ~3s and check if it carries audio."""
import json
import os
import signal
import struct
import subprocess
import sys
import time

pw = subprocess.run(["pw-dump"], capture_output=True, text=True)
d = json.loads(pw.stdout)

nodes = [n for n in d if n["type"] == "PipeWire:Interface:Node"]
obs = [
    n["id"]
    for n in nodes
    if n.get("info", {}).get("props", {}).get("node.name") == "OBS: App Audio Capture"
    and n.get("info", {}).get("state") == "running"
]
print("OBS running nodes:", obs)
if not obs:
    sys.exit(1)

sink = obs[0]
out = "/tmp/obs-sink.wav"
try:
    os.remove(out)
except OSError:
    pass

print("grabbing node", sink, "for ~3s...")
proc = subprocess.Popen(
    ["pw-record", "--target", str(sink), "--rate", "48000", "--channels", "2", out],
    stdout=subprocess.DEVNULL,
    stderr=subprocess.DEVNULL,
    start_new_session=True,
)
time.sleep(3.2)
proc.send_signal(signal.SIGTERM)
try:
    proc.wait(timeout=3)
except subprocess.TimeoutExpired:
    proc.kill()

if not os.path.exists(out) or os.path.getsize(out) < 100:
    print("no audio file captured")
    sys.exit(1)

raw = open(out, "rb").read()
# find 'data' chunk
pos = 12
while pos + 8 <= len(raw):
    cid = raw[pos : pos + 4]
    size = struct.unpack("<I", raw[pos + 4 : pos + 8])[0]
    if cid == b"data":
        start = pos + 8
        break
    pos += 8 + size + (size & 1)
else:
    start = 44

body = raw[start:]
samples = len(body) // 2
peak = 0
step = max(1, samples // 200000)
for j in range(0, samples, step):
    v = abs(struct.unpack_from("<h", body, j * 2)[0])
    if v > peak:
        peak = v
print("bytes:", len(body), "peak16:", peak)
print("RESULT:", "PASS - sink carries audio" if peak > 200 else "FAIL - sink is silent")
sys.exit(0 if peak > 200 else 1)
