#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
echo '=== 1. relinkear navegadores al sink del sistema ==='
pw-dump > /tmp/restore.json 2>/dev/null
python3 - <<'PYEOF'
import json, subprocess
d = json.load(open('/tmp/restore.json'))
obs = next((n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
            and n.get('info',{}).get('props',{}).get('node.name')=='OBS: App Audio Capture'
            and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink'), None)
sys_ = next((n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
             and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink'
             and 'OBS' not in str(n.get('info',{}).get('props',{}).get('node.name',''))), None)
print(f'  sink OBS={obs} sink sistema={sys_}')
if not obs or not sys_:
    print('  no se pudo relinkear'); raise SystemExit(0)
# nodos app (browsers): Stream/Output/Audio
apps = [n for n in d if n['type']=='PipeWire:Interface:Node'
        and 'Stream/Output/Audio' in str(n.get('info',{}).get('props',{}).get('media.class',''))]
out_ports = {}
sink_in_ports = {}
for n in d:
    if n['type'] != 'PipeWire:Interface:Port':
        continue
    p = n.get('info',{}).get('props',{})
    node = str(p.get('node.id',''))
    if node in {str(a['id']) for a in apps} and p.get('port.direction')=='out':
        out_ports.setdefault(node, []).append(n['id'])
    if node == str(sys_) and p.get('port.direction')=='in':
        sink_in_ports.setdefault(p.get('audio.channel',''), []).append(n['id'])
linked = 0
for a in apps:
    aid = str(a['id'])
    # si ya tiene link directo al sistema, skip
    has_direct = any(str(l.get('info',{}).get('props',{}).get('link.input.node'))==str(sys_)
                     for l in d if l['type']=='PipeWire:Interface:Link'
                     and str(l.get('info',{}).get('props',{}).get('link.output.node'))==aid)
    if has_direct:
        print(f'  nodo {aid} ya linkeado al sistema')
        continue
    for pid in out_ports.get(aid, []):
        # match channel del port con puerto in del sink
        ch = next((n.get('info',{}).get('props',{}).get('audio.channel') for n in d
                   if n['type']=='PipeWire:Interface:Port' and n['id']==pid), None)
        si = sink_in_ports.get(ch, sink_in_ports.get('FL', [None]*(len(out_ports.get(aid,[])))))[0]
        if si:
            subprocess.run(['pw-link','-l',str(pid),str(si)], capture_output=True, timeout=5)
            linked += 1
print(f'  relinkeados {linked} puertos app -> sistema')
PYEOF
echo
echo '=== 2. monitorizacion OFF (fuente sin monitor) ==='
cd "${SCRIPT_DIR}" && python3 - <<'PYEOF'
import asyncio, base64, hashlib, json, websockets
async def main():
    ws = await websockets.connect('ws://127.0.0.1:4455', subprotocols=['obswebsocket.json'], open_timeout=10)
    hello = json.loads(await ws.recv())
    auth = hello['d'].get('authentication')
    ident = {'op':1,'d':{'rpcVersion':1}}
    if auth:
        secret = base64.b64encode(hashlib.sha256((''+auth['salt']).encode()).digest()).decode()
        ident['d']['authentication'] = base64.b64encode(hashlib.sha256((secret+auth['challenge']).encode()).digest()).decode()
    await ws.send(json.dumps(ident))
    while True:
        m = json.loads(await ws.recv())
        if m['op']==2: break
    await ws.send(json.dumps({'op':6,'d':{'requestType':'SetInputAudioMonitorType','requestId':'r1',
        'requestData':{'inputName':'App Audio Capture','monitorType':'OBS_MONITORING_TYPE_NONE'}}}))
    while True:
        m = json.loads(await ws.recv())
        if m.get('op')==7 and m['d'].get('requestId')=='r1':
            print('  monitor OFF:', 'OK' if m['d'].get('requestStatus',{}).get('result') else m['d'].get('requestStatus',{}).get('code'))
            break
asyncio.run(main())
PYEOF
echo
echo '=== 3. volumen sistema al 100% (para que oigas los navegadores) ==='
wpctl set-volume 49 1.0
wpctl get-volume 49
echo
echo '=== estado final: links navegadores ==='
pw-dump > /tmp/restore2.json 2>/dev/null
python3 - <<'PYEOF'
import json
d = json.load(open('/tmp/restore2.json'))
sys_ = next((n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
             and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink'
             and 'OBS' not in str(n.get('info',{}).get('props',{}).get('node.name',''))), None)
for l in d:
    if l['type']=='PipeWire:Interface:Link':
        p = l.get('info',{}).get('props',{})
        if str(p.get('link.input.node'))==str(sys_):
            out = p.get('link.output.node')
            print(f'  sistema <- nodo {out}')
PYEOF
