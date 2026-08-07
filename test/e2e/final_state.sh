#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
pw-dump > /tmp/final.json 2>/dev/null
python3 - <<'PYEOF'
import json
d = json.load(open('/tmp/final.json'))
sys_ = [n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
        and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink'
        and 'OBS' not in str(n.get('info',{}).get('props',{}).get('node.name',''))]
obs = [n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
       and n.get('info',{}).get('props',{}).get('node.name')=='OBS: App Audio Capture'
       and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink']
print('sinks sistema:', sys_, '| sink OBS:', obs)
print('--- links app -> sistema ---')
for l in d:
    if l['type']=='PipeWire:Interface:Link':
        p = l.get('info',{}).get('props',{})
        if str(p.get('link.input.node')) in [str(s) for s in sys_]:
            print(f"  sistema <- nodo {p.get('link.output.node')}")
print('--- links app -> sink OBS ---')
for l in d:
    if l['type']=='PipeWire:Interface:Link':
        p = l.get('info',{}).get('props',{})
        if str(p.get('link.input.node')) in [str(s) for s in obs]:
            print(f"  OBS <- nodo {p.get('link.output.node')}")
PYEOF
echo
echo '=== config fuente (modo multiple con los 3 navegadores) ==='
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
    await ws.send(json.dumps({'op':6,'d':{'requestType':'GetInputSettings','requestId':'r1','requestData':{'inputName':'App Audio Capture'}}}))
    while True:
        m = json.loads(await ws.recv())
        if m.get('op')==7 and m['d'].get('requestId')=='r1':
            print('  settings:', m['d'].get('responseData',{}).get('inputSettings'))
            break
asyncio.run(main())
PYEOF
echo
echo '=== navegadores con audio siguen corriendo ==='
python3 - <<'PYEOF'
import json, subprocess
d = json.loads(subprocess.run(['pw-dump'],capture_output=True,text=True,timeout=15).stdout)
for n in d:
    if n['type']=='PipeWire:Interface:Node' and 'Stream/Output/Audio' in str(n.get('info',{}).get('props',{}).get('media.class','')):
        print(f"  id={n['id']} {n['info']['props'].get('node.name','?')} state={n['info'].get('state')}")
PYEOF
