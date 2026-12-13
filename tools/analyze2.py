import pickle, collections, sys
sys.path.insert(0,'.')
from gmxload import Project
from gmllex import lex
p = pickle.load(open('../build/project.pkl','rb'))
src=open('../build/allcode.gml').read()
toks=lex(src)
calls=collections.Counter(); ids=collections.Counter()
for a,b in zip(toks,toks[1:]):
    if a.t=='id':
        if b.t=='op' and b.v=='(': calls[a.v]+=1
        else: ids[a.v]+=1
known=set(p.script_names)
bi={k:v for k,v in calls.items() if k not in known}
print('NBUILTIN',len(bi))
print(' '.join('%s:%d'%(k,v) for k,v in sorted(bi.items(), key=lambda x:-x[1])))
assets=set(p.objects)|set(p.sprites)|set(p.rooms)|set(p.sounds)|set(p.backgrounds)|set(p.fonts)|known
print('NIDS',len(ids), 'assets referenced', sum(1 for k in ids if k in assets))
pickle.dump((calls,ids),open('../build/ids.pkl','wb'))
