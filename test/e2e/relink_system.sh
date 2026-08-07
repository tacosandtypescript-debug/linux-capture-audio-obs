#!/usr/bin/env bash
pw-dump > /tmp/relink.json 2>/dev/null
python3 - <<'PYEOF'
import json, subprocess

d = json.load(open('/tmp/relink.json'))
sys_ = next((n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
             and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink'
             and 'OBS' not in str(n.get('info',{}).get('props',{}).get('node.name',''))), None)
print(f'sink sistema: {sys_}')

# puertos in del sink del sistema por canal
sink_in = {}
for n in d:
    if n['type']=='PipeWire:Interface:Port':
        p = n.get('info',{}).get('props',{})
        if str(p.get('node.id'))==str(sys_) and p.get('port.direction')=='in':
            sink_in[p.get('audio.channel')] = n['id']
print('puertos in del sistema:', sink_in)

# nodos app (Stream/Output/Audio)
apps = [n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
        and 'Stream/Output/Audio' in str(n.get('info',{}).get('props',{}).get('media.class',''))]
print('apps:', apps)

# links existentes app->sistema
linked = set()
for l in d:
    if l['type']=='PipeWire:Interface:Link':
        p = l.get('info',{}).get('props',{})
        if str(p.get('link.input.node'))==str(sys_):
            linked.add(str(p.get('link.output.node')))
print('ya linkeadas al sistema:', sorted(linked))

created = 0
for aid in apps:
    if str(aid) in linked:
        continue
    out_ports = [n['id'] for n in d if n['type']=='PipeWire:Interface:Port'
                 and str(n.get('info',{}).get('props',{}).get('node.id'))==str(aid)
                 and n.get('info',{}).get('props',{}).get('port.direction')=='out']
    # ordenar por canal FL, FR
    out_ports.sort(key=lambda pid: next(
        (n.get('info',{}).get('props',{}).get('audio.channel','ZZ') for n in d
         if n['type']=='PipeWire:Interface:Port' and n['id']==pid), 'ZZ'))
    for pid in out_ports:
        ch = next((n.get('info',{}).get('props',{}).get('audio.channel') for n in d
                   if n['type']=='PipeWire:Interface:Port' and n['id']==pid), None)
        si = sink_in.get(ch) or (sink_in.get('FL'))
        if si is None:
            continue
        r = subprocess.run(['pw-link','-l',str(pid),str(si)], capture_output=True, text=True, timeout=5)
        created += 1
        print(f'  app{aid} port {pid} ({ch}) -> sink {si}: {"OK" if r.returncode==0 else r.stderr.strip()[:60]}')
print(f'creados {created} links')
PYEOF
echo
echo '=== verificacion final ==='
pw-dump > /tmp/relink2.json 2>/dev/null
python3 - <<'PYEOF'
import json
d = json.load(open('/tmp/relink2.json'))
sys_ = next((n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
             and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink'
             and 'OBS' not in str(n.get('info',{}).get('props',{}).get('node.name',''))), None)
obs = next((n['id'] for n in d if n['type']=='PipeWire:Interface:Node'
            and n.get('info',{}).get('props',{}).get('node.name')=='OBS: App Audio Capture'
            and n.get('info',{}).get('props',{}).get('media.class')=='Audio/Sink'), None)
for l in d:
    if l['type']=='PipeWire:Interface:Link':
        p = l.get('info',{}).get('props',{})
        if str(p.get('link.input.node')) in (str(sys_), str(obs)):
            where = 'SISTEMA' if str(p.get('link.input.node'))==str(sys_) else 'OBS'
            print(f'  {where} <- nodo {p.get("link.output.node")}')
PYEOF
