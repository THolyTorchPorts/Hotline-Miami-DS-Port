# -*- coding: utf-8 -*-
"""Compara antes/despues de la paleta del HUD inferior sobre los frames del harness.

Mide, en los pixeles que son "grises" (r~=g~=b), el sesgo b-r ( >0 = se ve azul/cian ),
y el numero de pixeles claramente cian (b > max(r,g)+18). El halo azul de la foto del
DSi desaparece cuando el sesgo en gris baja a ~0.
"""
import os

def load_rgb(path):
    d = open(path, 'rb').read()
    # header P6\n<w> <h>\n<max>\n  -> tres lineas
    i = 0
    for _ in range(3):
        i = d.index(b'\n', i) + 1
    return d[i:]

def stats(px):
    n = len(px) // 3
    grey = 0
    gsum = 0
    cyan = 0
    for i in range(0, len(px), 3):
        r, g, b = px[i], px[i + 1], px[i + 2]
        if abs(r - g) + abs(g - b) + abs(b - r) <= 12:
            grey += 1
            gsum += b - r
        elif b > max(r, g) + 18:
            cyan += 1
    return n, grey, (gsum / grey if grey else 0.0), cyan

BEFORE = r'C:\Users\JonasLaptop\AppData\Local\Temp\opencode\lutbefore'
AFTER = r'C:\Users\JonasLaptop\AppData\Local\Temp\opencode\lutafter'

print('=' * 78)
print('HUD INFERIOR: sesgo azul/cian en los grises  (>0 = halo azul)')
print('=' * 78)
for f in ['f00120_sub.ppm', 'f00150_sub.ppm', 'f00180_sub.ppm', 'f00240_sub.ppm', 'f00300_sub.ppm']:
    row = [f]
    for nom, base in (('ANTES', BEFORE), ('DESPUES', AFTER)):
        p = os.path.join(base, f)
        if os.path.exists(p):
            n, grey, gb, cyan = stats(load_rgb(p))
            row.append('%s: %%gris=%5.1f  sesgo=%+5.1f  cian=%5d' % (nom, 100.0 * grey / n, gb, cyan))
        else:
            row.append('%s: (sin frame)' % nom)
    print('  %-16s %s' % (row[0], row[1]))
    print('  %-16s %s' % ('', row[2]))
    print()
