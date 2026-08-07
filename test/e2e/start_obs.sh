#!/usr/bin/env bash
# Start OBS (apt build) headless-ish and verify plugin load.
pkill -x obs 2>/dev/null
sleep 2
(setsid obs --minimize-to-tray >/tmp/obs-e2e.log 2>&1 &)
sleep 18
pgrep -x obs >/dev/null && echo OBS_VIVO || echo OBS_MUERTO
(timeout 2 bash -c 'echo > /dev/tcp/127.0.0.1/4455' 2>/dev/null && echo WS_ABIERTO) || echo WS_CERRADO
LOG=$(ls -t "$HOME/.config/obs-studio/logs/"*.txt | head -1)
echo "=== LOG: $LOG ==="
grep -E 'app-audio' "$LOG" | head -5
