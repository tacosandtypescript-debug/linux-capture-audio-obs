#!/usr/bin/env bash
pw-dump > /tmp/diag.json 2>/dev/null
python3 - <<'PYEOF'
import json
d = json.load(open('/tmp/diag.json'))
print('=== nodos con OBS / pulse / monitor ===')
for n in d:
    if n['type'] != 'PipeWire:Interface:Node':
        continue
    p = n.get('info', {}).get('props', {})
    nm = str(p.get('node.name', ''))
    if 'OBS' in nm or 'pulse' in nm or 'monitor' in nm:
        print(f"  id={n['id']} state={n['info'].get('state')} class={p.get('media.class')} name={nm} app={p.get('application.name','?')}")
print()
print('=== TODOS los links ===')
for l in d:
    if l['type'] != 'PipeWire:Interface:Link':
        continue
    p = l.get('info', {}).get('props', {})
    print(f"  in={p.get('link.input.node')}/{p.get('link.input.port')} <- out={p.get('link.output.node')}/{p.get('link.output.port')}")
PYEOF
