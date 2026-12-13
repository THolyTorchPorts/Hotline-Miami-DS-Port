import pickle, re, collections, sys
sys.path.insert(0,'.')
from gmxload import Project
p = pickle.load(open('../build/project.pkl','rb'))
evc = collections.Counter(); actc = collections.Counter()
code_blobs = []
for o in p.objects.values():
    for e in o['events']:
        evc[(e['type'], e['num'] if e['type'] not in (4,) else 'coll')] += 1
        for a in e['actions']:
            if a['id'] == '603': code_blobs.append(a['args'][0][1])
            else: actc[(a['id'], a['kind'], a['fn'])] += 1
for s in p.scripts.values(): code_blobs.append(s)
for r in p.rooms.values():
    code_blobs.append(r['code'])
    for i in r['instances']:
        if i.get('code'): code_blobs.append(i['code'])
print('EVENTS', sorted(evc.items(), key=lambda x: -x[1]))
print('DND ACTIONS', actc.most_common())
src = '\n'.join(code_blobs)
open('../build/allcode.gml','w').write(src)
print('code chars', len(src))
src2 = re.sub(r'"[^"]*"|\'[^\']*\'', '""', src)
src2 = re.sub(r'//[^\n]*|/\*.*?\*/', '', src2, flags=re.S)
calls = collections.Counter(re.findall(r'\b([A-Za-z_][A-Za-z0-9_]*)\s*\(', src2))
known = set(p.script_names)
builtin = {k:v for k,v in calls.items() if k not in known and k not in ('if','while','for','switch','with','repeat','return','until','exit')}
print('NBUILTIN', len(builtin))
print(' '.join('%s:%d'%(k,v) for k,v in sorted(builtin.items(), key=lambda x:-x[1])))
