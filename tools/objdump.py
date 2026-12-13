import sys, xml.etree.ElementTree as ET
EV={0:'create',1:'destroy',2:'alarm',3:'step',4:'collision',5:'keyboard',6:'mouse',7:'other',8:'draw',9:'keypress',10:'keyrelease',12:'cleanup',13:'gesture'}
for f in sys.argv[1:]:
    r=ET.parse(f).getroot()
    print('#### OBJECT',f.split('/')[-1], 'sprite=',r.findtext('spriteName'),'parent=',r.findtext('parentName'),'depth=',r.findtext('depth'),'solid=',r.findtext('solid'),'mask=',r.findtext('maskName'),'visible=',r.findtext('visible'),'persistent=',r.findtext('persistent'))
    for e in r.find('events') or []:
        t=int(e.get('eventtype')); n=e.get('enumb') or e.get('ename')
        print('--- EVENT',EV.get(t,t),n)
        for a in e.findall('action'):
            kind=a.findtext('kind'); fid=a.findtext('id')
            args=[x.findtext('string') for x in a.findall('arguments/argument')]
            if fid=='603': print(args[0])
            else: print('[action id=%s kind=%s args=%s who=%s]'%(fid,kind,args,a.findtext('whoName')))
