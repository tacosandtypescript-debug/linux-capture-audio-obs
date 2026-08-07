#!/usr/bin/env bash
echo '=== wpctl status (sinks) ==='
wpctl status 2>/dev/null | grep -A 12 'Sinks:' | head -16
echo
echo '=== sink por defecto ==='
wpctl status 2>/dev/null | grep -E '^\s+[0-9]+\.' | head -4
echo
echo '=== log OBS: monitorizacion ==='
LOG=$(ls -t "$HOME/.config/obs-studio/logs/"*.txt | head -1)
grep -iE 'monitor|pulse' "$LOG" | head -6
echo
echo '=== OBS sigue vivo? ==='
pgrep -x obs >/dev/null && echo VIVO || echo MUERTO
echo
echo '=== tonos suenan en sink OBS? (grabar 3s) ==='
pw-dump 2>/dev/null | python3 - <<'PYEOF'
import json, subprocess, sys
d = json.load(sys.stdin)
obs = [n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
       and n.get('info',{}).get('props',{}).get('node.name')=='OBS: App Audio Capture'
       and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink']
print('  sinks OBS:', obs)
if not obs: sys.exit(0)
sys_ = [n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
        and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink'
        and 'OBS' not in str(n.get('info',{}).get('props',{}).get('node.name',''))]
print('  sinks sistema:', sys_)
PYEOF
