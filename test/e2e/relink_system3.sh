#!/usr/bin/env bash
set -e
echo '=== puertos IN del sink del sistema ==='
pw-link -i 2>/dev/null | head -8
echo
echo '=== relink con nombres exactos ==='
link_pair() {
  if pw-link -l "$1" "$2" 2>/dev/null; then
    echo "  OK: $1 -> $2"
  else
    echo "  FAIL: $1 -> $2"
  fi
}
# Puertos OUT de las apps (nombres exactos)
link_pair "Google Chrome:output_FL" "ALC294 Analog:playback_FL" || true
link_pair "Google Chrome:output_FR" "ALC294 Analog:playback_FR" || true
link_pair "Brave:output_FL" "ALC294 Analog:playback_FL" || true
link_pair "Brave:output_FR" "ALC294 Analog:playback_FR" || true
link_pair "Firefox:output_FL" "ALC294 Analog:playback_FL" || true
link_pair "Firefox:output_FR" "ALC294 Analog:playback_FR" || true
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
rec = subprocess.Popen(['pw-record','--target',str(sys_[0]),'--rate','48000','--channels','2','/tmp/sys-relink3.wav'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(3); rec.terminate(); rec.wait(timeout=5)
with wave.open('/tmp/sys-relink3.wav','rb') as w:
    n=w.getnframes(); data=w.readframes(n); ch=w.getnchannels()
samples=struct.unpack(f'<{n*ch}h', data)
peak=max((abs(s) for s in samples), default=0)
rms=math.sqrt(sum(s*s for s in samples)/max(1,len(samples)))
print(f'sink sistema: peak={peak} rms={int(rms)}')
print('RESULT:', 'PASS - los navegadores suenan en el sistema' if peak>500 else 'FAIL - silencio')
PYEOF
