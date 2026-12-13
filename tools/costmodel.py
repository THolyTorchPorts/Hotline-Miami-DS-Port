#!/usr/bin/env python3
"""costmodel.py - modelo de costo estatico del ARM9 (DSi, 134 MHz, sin FPU) para runtime/*.c y gen/*.c.
Cuenta por funcion las operaciones caras (coma flotante por software, divisiones, trigonometria, memoria) con el coste
aproximado en ciclos de libgcc soft-float en ARM946E-S, multiplica por 8 por cada nivel de bucle y ordena.
Uso: python3 tools/costmodel.py [dir_proyecto] [N]      (salida: ranking + resumen por archivo)
Es una ESTIMACION por logica (no mide llamadas reales): sirve para saber donde mirar primero."""
import re, sys, os, glob
root = sys.argv[1] if len(sys.argv) > 1 else '.'
topn = int(sys.argv[2]) if len(sys.argv) > 2 else 25
# ciclos aproximados ARM9 soft-float (libgcc), en ITCM/RAM principal con cache
C = dict(fadd=55, fmul=70, fdiv=190, fcmp=40, i2f=35, f2i=35, sin=900, sqrt=700, atan=1200, idiv=75, mem=3, call=12)
MACROS = {'R','VR','VGET','VSET','VSLOT','FGT','FLT','FGE','FLE','FEQ','REQ','RNE','TRUTHV','GM_DRAWING','with_mark','with_reset'}
FCMP = re.compile(r'\b(FGT|FLT|FGE|FLE|FEQ|REQ|RNE)\s*\(')
FUNC = re.compile(r'^[A-Za-z_][\w\s\*]*?\b([A-Za-z_]\w*)\s*\([^;{]*\)\s*(?:__attribute__\(\([^)]*\)\)\s*)?\{', re.M)
def strip(s):
    s = re.sub(r'/\*.*?\*/', ' ', s, flags=re.S); return re.sub(r'//[^\n]*', ' ', s)
def funcs(src):
    out = []
    for m in FUNC.finditer(src):
        name = m.group(1)
        if name in ('if', 'for', 'while', 'switch', 'return'): continue
        i = m.end(); d = 1
        while i < len(src) and d:
            c = src[i]; d += (c == '{') - (c == '}'); i += 1
        out.append((name, src[m.end():i - 1]))
    return out
def cost(body):
    # multiplicador por nivel de bucle: recorre linea a linea con pila de llaves
    total = 0.0; det = {}; depth = 0; loopstack = []; pending = False
    for line in body.split('\n'):
        mult = 8 ** min(sum(1 for b in loopstack if b), 4)
        l = line
        n = dict(
            fadd=len(re.findall(r'(?<![\w\)\]])-?\d+\.\d*f?\s*[+\-]|[+\-]\s*-?\d+\.\d*f\b|\+= |-= ', l)) if 'float' in l or 'f)' in l or '.0f' in l else 0,
            fmul=len(re.findall(r'\*\s*-?\d+\.\d*f|\d+\.\d*f\s*\*', l)),
            fdiv=len(re.findall(r'/\s*-?\d+\.\d*f|\bfdiv\b|/\s*\(float\)', l)),
            fcmp=len(FCMP.findall(l)),
            i2f=len(re.findall(r'\(float\)', l)),
            f2i=len(re.findall(r'\((?:int|int32_t|uint32_t|short)\)\s*\(?\s*[\w\.]*[\d]\.\d*f|\(int\)\s*\(', l)) if '.0f' in l or 'f)' in l else 0,
            sin=len(re.findall(r'\b(sinf|cosf|lengthdir_[xy]|F_lengthdir|F_sin|F_cos|F_degtorad)\b', l)),
            sqrt=len(re.findall(r'\b(sqrtf|F_sqrt|point_distance|F_point_distance)\b', l)),
            atan=len(re.findall(r'\b(atan2f|atanf|point_direction|F_point_direction|F_arctan2?)\b', l)),
            idiv=len(re.findall(r'[^/*]/(?![/*=])\s*[A-Za-z_\(]', l)) if '.0f' not in l else 0,
            mem=len(re.findall(r'\[[^\]]+\]|->', l)),
            call=len([m for m in re.findall(r'\b([A-Za-z_]\w*)\s*\(', l) if m not in MACROS and not m.isupper() and not m.startswith(('F_','VGET','VSET','VSLOT','VR','R','TRUTHV')) and m not in ('if','for','while','switch','return','sizeof')]),
        )
        for k, v in n.items():
            if v:
                total += v * C[k] * mult; det[k] = det.get(k, 0) + v * C[k] * mult
        # bucles
        if re.search(r'\b(for|while)\s*\(', l): pending = True
        for ch in l:
            if ch == '{':
                depth += 1
                loopstack.append(pending); pending = False
            elif ch == '}':
                depth -= 1
                if loopstack: loopstack.pop()
        loopstack = loopstack  # solo bucles cuentan:
    return total, det
def loopmult_fix(body):
    return body
rows = []; per_file = {}
for path in sorted(glob.glob(os.path.join(root, 'runtime', '*.c')) + glob.glob(os.path.join(root, 'gen', '*.c'))):
    src = strip(open(path, errors='ignore').read())
    tot = 0
    for name, body in funcs(src):
        c, det = cost(body)
        # el multiplicador usa pila de bools: contar solo True
        rows.append((c, os.path.relpath(path, root), name, det)); tot += c
    per_file[os.path.relpath(path, root)] = tot
rows.sort(reverse=True)
rt=[r for r in rows if r[1].startswith('runtime')]; gn=[r for r in rows if r[1].startswith('gen')]
print('== Top %d funciones por coste estatico (ciclos ARM9 aprox. por llamada, bucles x8) ==' % topn)
for c, f, n, det in rt[:topn]:
    main = sorted(det.items(), key=lambda kv: -kv[1])[:3]
    print('%10.0f  %-26s %-34s %s' % (c, f, n, ', '.join('%s %.0f%%' % (k, 100 * v / c) for k, v in main)))
print('\n== Top 10 del codigo GML generado (gen/) ==')
for c, f, n, det in gn[:10]:
    main = sorted(det.items(), key=lambda kv: -kv[1])[:3]
    print('%10.0f  %-26s %-34s %s' % (c, f, n, ', '.join('%s %.0f%%' % (k, 100 * v / max(c,1)) for k, v in main)))
print('\n== Coste estatico total por archivo (runtime) ==')
for f, t in sorted(per_file.items(), key=lambda kv: -kv[1]):
    if f.startswith('runtime'): print('%12.0f  %s' % (t, f))
