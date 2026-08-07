#!/usr/bin/env bash
set -e
echo '=== 1. grabamos sink OBS (77) 3s para confirmar que los tonos siguen ahi ==='
python3 - <<'PYEOF'
import json, subprocess, time, math, struct, wave
d = json.loads(subprocess.run(['pw-dump'], capture_output=True, text=True, timeout=15).stdout)
obs = [n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
       and n.get('info',{}).get('props',{}).get('node.name')=='OBS: App Audio Capture'
       and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink']
print('  sinks OBS:', obs)
if not obs:
    print('  FAIL: sin sink OBS'); raise SystemExit(1)
rec = subprocess.Popen(['pw-record','--target',str(obs[0]),'--rate','48000','--channels','2','/tmp/obs-multi2.wav'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(3); rec.terminate(); rec.wait(timeout=5)
with wave.open('/tmp/obs-multi2.wav','rb') as w:
    n=w.getnframes(); data=w.readframes(n); ch=w.getnchannels()
samples=struct.unpack(f'<{n*ch}h', data)
peak=max((abs(s) for s in samples), default=0)
rms=math.sqrt(sum(s*s for s in samples)/max(1,len(samples)))
print(f'  sink OBS: peak={peak} rms={int(rms)}')
print('  RESULT:', 'OK - tonos en el sink OBS' if peak>500 else 'SILENCIO')
PYEOF
echo
echo '=== 2. subimos volumen del sink sistema (49) a 100% temporalmente ==='
wpctl get-volume 49 2>/dev/null || true
wpctl set-volume 49 1.0
wpctl get-volume 49 2>/dev/null || true
echo
echo '=== 3. grabamos sink sistema 49 4s (solo via monitor OBS) ==='
python3 - <<'PYEOF'
import json, subprocess, time, math, struct, wave
d = json.loads(subprocess.run(['pw-dump'], capture_output=True, text=True, timeout=15).stdout)
sys_ = [n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
        and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink'
        and 'OBS' not in str(n.get('info',{}).get('props',{}).get('node.name',''))]
print('  sinks sistema:', sys_)
if not sys_:
    print('  FAIL: sin sink sistema'); raise SystemExit(1)
rec = subprocess.Popen(['pw-record','--target',str(sys_[0]),'--rate','48000','--channels','2','/tmp/obs-multi-sys2.wav'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(4); rec.terminate(); rec.wait(timeout=5)
with wave.open('/tmp/obs-multi-sys2.wav','rb') as w:
    n=w.getnframes(); data=w.readframes(n); ch=w.getnchannels()
samples=struct.unpack(f'<{n*ch}h', data)
peak=max((abs(s) for s in samples), default=0)
rms=math.sqrt(sum(s*s for s in samples)/max(1,len(samples)))
print(f'  sink sistema: peak={peak} rms={int(rms)}')
print('  RESULT:', 'PASS - el audio de los 3 navegadores sale por OBS (monitor)' if peak>500 else 'FAIL - silencio')
PYEOF
