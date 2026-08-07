#!/usr/bin/env bash
# Quick environment check for the E2E browser test.
echo '=== OBS ==='
pgrep -x obs >/dev/null && echo VIVO || echo MUERTO
echo '=== navegadores instalados ==='
for b in firefox brave-browser brave chromium chromium-browser google-chrome; do
  if command -v "$b" >/dev/null 2>&1; then echo "  OK: $b -> $(command -v $b)"; fi
done
echo '=== plugin instalado ==='
ls -la "$HOME/.config/obs-studio/plugins/linux-capture-audio-obs/bin/64bit/" 2>/dev/null | tail -1
echo '=== websocket en 4455 ==='
(timeout 2 bash -c 'echo > /dev/tcp/127.0.0.1/4455' 2>/dev/null && echo ABIERTO) || echo CERRADO
echo '=== apps con audio ahora ==='
pw-dump 2>/dev/null | python3 - <<'PYEOF'
import sys, json
d = json.load(sys.stdin)
nodes = [n for n in d if n['type'] == 'PipeWire:Interface:Node'
         and 'Stream/Output/Audio' in str(n.get('info', {}).get('props', {}).get('media.class', ''))]
for n in nodes:
    print(f"  id={n['id']} {n['info']['props'].get('node.name', '?')} state={n['info'].get('state')}")
if not nodes:
    print('  (sin nodos de salida de audio)')
PYEOF
