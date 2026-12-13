"""GML (GameMaker Studio 1.4) lexer."""
import re
KEYWORDS = {'var','globalvar','if','then','else','while','do','for','repeat','until','switch','case',
            'default','break','continue','exit','return','with','begin','end','and','or','xor','not','div','mod',
            'enum'}
OPS = ['<<=','>>=','[|','[?','[#','[@','==','!=','<>','<=','>=','&&','||','^^','++','--','+=','-=','*=','/=',
       '|=','&=','^=','%=','<<','>>',':=',
       '+','-','*','/','%','=','<','>','!','~','&','|','^','(',')','[',']','{','}',';',',','.','?',':']
class Tok:
    __slots__=('t','v','line')
    def __init__(s,t,v,line): s.t=t; s.v=v; s.line=line
    def __repr__(s): return '%s:%r'%(s.t,s.v)
def lex(src):
    toks=[]; i=0; n=len(src); line=1
    while i<n:
        c=src[i]
        if c=='\n': line+=1; i+=1; continue
        if c in ' \t\r\f\v': i+=1; continue
        if c=='/' and i+1<n and src[i+1]=='/':
            j=src.find('\n',i); i = n if j<0 else j; continue
        if c=='/' and i+1<n and src[i+1]=='*':
            j=src.find('*/',i+2); seg = src[i: (n if j<0 else j+2)]; line+=seg.count('\n'); i = n if j<0 else j+2; continue
        if c=='"' or c=="'":
            j=src.find(c,i+1)
            if j<0: j=n
            s=src[i+1:j]; line+=s.count('\n'); toks.append(Tok('str',s,line)); i=j+1; continue
        if c.isdigit() or (c=='.' and i+1<n and src[i+1].isdigit()):
            m=re.match(r'\d*\.?\d*(?:[eE][+-]?\d+)?',src[i:])
            v=m.group(0)
            # avoid "1." followed by identifier e.g. 1.x? rare
            toks.append(Tok('num',float(v) if v not in ('.',) else 0.0,line)); i+=len(v); continue
        if c=='$':
            m=re.match(r'\$[0-9A-Fa-f]+',src[i:])
            if m: toks.append(Tok('num',float(int(m.group(0)[1:],16)),line)); i+=len(m.group(0)); continue
        if c.isalpha() or c=='_':
            m=re.match(r'[A-Za-z_][A-Za-z0-9_]*',src[i:]); v=m.group(0)
            lv=v
            if lv in KEYWORDS: toks.append(Tok('kw',lv,line))
            else: toks.append(Tok('id',v,line))
            i+=len(v); continue
        for op in OPS:
            if src.startswith(op,i):
                toks.append(Tok('op',op,line)); i+=len(op); break
        else:
            # unknown char: skip (e.g. stray backtick, #)
            i+=1
    toks.append(Tok('eof',None,line))
    return toks
