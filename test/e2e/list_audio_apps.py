#!/usr/bin/env python3
"""List PipeWire audio output nodes (apps) with state and identity."""
import json
import subprocess

dump = json.loads(
    subprocess.run(["pw-dump"], capture_output=True, text=True, timeout=15).stdout
)
for n in dump:
    if n["type"] != "PipeWire:Interface:Node":
        continue
    props = n.get("info", {}).get("props", {})
    if "Stream/Output/Audio" not in str(props.get("media.class", "")):
        continue
    name = props.get("node.name", "?")
    binary = props.get("application.process.binary", "?")
    app = props.get("application.name", "?")
    print(
        f"  id={n['id']:>4} state={n['info'].get('state'):>8} "
        f"name={name:<24} app={app:<12} bin={binary}"
    )
