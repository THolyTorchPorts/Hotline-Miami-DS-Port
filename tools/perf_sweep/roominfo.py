import re,os,sys,collections,json
R='/home/claude/hm/hotline_miami_source/'
par={}
for f in os.listdir(R+'objects'):
    s=open(R+'objects/'+f).read(); n=f.split('.')[0]
    m=re.search(r'<parentName>(.*?)</parentName>',s); par[n]=m.group(1) if m else None
def anc(n):
    out=[]
    while n and n in par: out.append(n); n=par[n]
    return out
def isa(n,a): return a in anc(n)
info={}
for f in sorted(os.listdir(R+'rooms')):
    n=f.split('.')[0]; s=open(R+'rooms/'+f).read()
    w=int(re.search(r'<width>(\d+)',s).group(1)); h=int(re.search(r'<height>(\d+)',s).group(1))
    ins=re.findall(r'<instance objName="(\w+)" x="(-?\d+)" y="(-?\d+)"',s)
    c=collections.Counter(o for o,_,_ in ins)
    en=[(o,int(x),int(y)) for o,x,y in ins if isa(o,'objEnemy') or isa(o,'objMiscEnemy') or o.startswith('objPolice') and 'Desk' not in o and 'Hat' not in o and 'Tape' not in o and 'Sofa' not in o and 'Armchair' not in o and 'Read' not in o and 'Talk' not in o or isa(o,'objBoss')]
    pl=[(o,int(x),int(y)) for o,x,y in ins if o.startswith('objPlayer') and o not in('objPlayerController',)]
    info[n]=dict(w=w,h=h,n=len(ins),enemies=len(en),player=pl[:4],top=c.most_common(6),encent=(sum(x for _,x,_ in en)//len(en),sum(y for _,_,y in en)//len(en)) if en else None,en=en[:60])
if __name__=='__main__':
    for n,i in info.items():
        if len(sys.argv)>1 and not re.search(sys.argv[1],n): continue
        print("%-28s %4dx%-4d inst%4d en%3d pl%s ctr%s"%(n,i['w'],i['h'],i['n'],i['enemies'],i['player'],i['encent']))
