#!/usr/bin/env bash
set -e
echo '=== puertos disponibles (pw-link -o / -i) ==='
echo '--- puertos OUT (apps) ---'
pw-link -o 2>/dev/null | grep -iE 'chrome|brave|firefox' | head -10
echo '--- puertos IN (sinks) ---'
pw-link -i 2>/dev/null | grep -E 'ALC294|sink' | head -6
echo
echo '=== relink por nombre ==='
link_pair() {
  local out="$1" inp="$2"
  if pw-link -l "$out" "$inp" 2>/dev/null; then
    echo "  OK: $out -> $inp"
  else
    echo "  FAIL: $out -> $inp (ya linkeado o no existe)"
  fi
}
# Encontrar los nombres exactos
CHROME_FL=$(pw-link -o 2>/dev/null | grep -i chrome | grep -i playback_FL | head -1 | awk '{print $1}')
CHROME_FR=$(pw-link -o 2>/dev/null | grep -i chrome | grep -i playback_FR | head -1 | awk '{print $1}')
BRAVE_FL=$(pw-link -o 2>/dev/null | grep -i brave | grep -i playback_FL | head -1 | awk '{print $1}')
BRAVE_FR=$(pw-link -o 2>/dev/null | grep -i brave | grep -i playback_FR | head -1 | awk '{print $1}')
FF_FL=$(pw-link -o 2>/dev/null | grep -i firefox | grep -i playback_FL | head -1 | awk '{print $1}')
FF_FR=$(pw-link -o 2>/dev/null | grep -i firefox | grep -i playback_FR | head -1 | awk '{print $1}')
SYS_FL=$(pw-link -i 2>/dev/null | grep -i 'ALC294.*Analog' | grep -i playback_FL | head -1 | awk '{print $1}')
SYS_FR=$(pw-link -i 2>/dev/null | grep -i 'ALC294.*Analog' | grep -i playback_FR | head -1 | awk '{print $1}')
echo "  Chrome: $CHROME_FL / $CHROME_FR"
echo "  Brave:  $BRAVE_FL / $BRAVE_FR"
echo "  Firefox:$FF_FL / $FF_FR"
echo "  Sistema: $SYS_FL / $SYS_FR"
[ -n "$CHROME_FL" ] && link_pair "$CHROME_FL" "$SYS_FL"
[ -n "$CHROME_FR" ] && link_pair "$CHROME_FR" "$SYS_FR"
[ -n "$BRAVE_FL" ] && link_pair "$BRAVE_FL" "$SYS_FL"
[ -n "$BRAVE_FR" ] && link_pair "$BRAVE_FR" "$SYS_FR"
[ -n "$FF_FL" ] && link_pair "$FF_FL" "$SYS_FL"
[ -n "$FF_FR" ] && link_pair "$FF_FR" "$SYS_FR"
echo
echo '=== verificacion: grabo sink sistema 3s ==='
python3 - <<'PYEOF'
import json, subprocess, time, math, struct, wave
d = json.loads(subprocess.run(['pw-dump'], capture_output=True, text=True, timeout=15).stdout)
sys_ = [n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
        and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink'
        and 'OBS' not in str(n.get('info',{}).get('props',{}).get('node.name',''))]
print('sinks sistema:', sys_)
if not sys_:
    raise SystemExit(1)
rec = subprocess.Popen(['pw-record','--target',str(sys_[0]),'--rate','48000','--channels','2','/tmp/sys-relink.wav'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(3); rec.terminate(); rec.wait(timeout=5)
with wave.open('/tmp/sys-relink.wav','rb') as w:
    n=w.getnframes(); data=w.readframes(n); ch=w.getnchannels()
samples=struct.unpack(f'<{n*ch}h', data)
peak=max((abs(s) for s in samples), default=0)
rms=math.sqrt(sum(s*s for s in samples)/max(1,len(samples)))
print(f'sink sistema: peak={peak} rms={int(rms)}')
print('RESULT:', 'PASS - los navegadores suenan en el sistema' if peak>500 else 'FAIL - silencio')
PYEOF
