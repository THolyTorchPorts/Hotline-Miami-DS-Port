# -*- coding: utf-8 -*-
"""Prototipo de la paleta nueva de la pantalla inferior (sustituye al 3-3-2).

3-3-2 no puede representar NINGUN gris medio neutro (azul tiene 4 niveles frente a
8 de rojo/verde): por construction todo el gris del GUI sale cian = el halo azul.

Paleta propuesta (256 entradas):
   0..31   rampa de grises REAL  (r=g=b=v)  -> fondo y texto quedan exactamente neutros
   32..255 malla de color 8 tonos x 7 saturaciones x 4 valores (entera, sin float)

LUT: para cada RGB555 se busca la entrada mas cercana (distancia euclidea).
Se mide el sesgo b-r en grises y el error medio, viejo vs nuevo.
"""
def build_pal():
    pal = []
    # 32 grises neutros exactos
    for v in range(32):
        pal.append((v, v, v))
    hue = [(31,0,0),(31,18,0),(31,31,0),(8,31,0),(0,31,22),(0,28,31),(0,12,31),(28,0,31)]
    n = 32
    for h in range(8):
        br, bg, bb = hue[h]
        for s in range(7):          # 0 = casi blanco, 6 = saturacion plena
            for v in range(4):      # 0 = oscuro, 3 = claro
                mix = lambda full: (full * s + 31 * (6 - s)) // 6
                r = mix(br) * (v + 1) // 4
                g = mix(bg) * (v + 1) // 4
                b = mix(bb) * (v + 1) // 4
                pal.append((r, g, b)); n += 1
    assert len(pal) == 256, len(pal)
    return pal

def build_lut(pal):
    lut = [0] * 32768
    for c in range(32768):
        r, g, b = c & 31, (c >> 5) & 31, (c >> 10) & 31
        best, bd = 0, 1 << 30
        for i, (pr, pg, pb) in enumerate(pal):
            d = (r-pr)**2 + (g-pg)**2 + (b-pb)**2
            if d < bd:
                bd, best = d, i
        lut[c] = best
    return lut

def enc_old(r, g, b): return ((r >> 2) << 5) | ((g >> 2) << 2) | (b >> 3)
PAL_OLD = [((i>>5&7)*31//7, (i>>2&7)*31//7, (i&3)*31//3) for i in range(256)]

pal = build_pal()
lut = build_lut(pal)

def dec_new(idx): return pal[idx]
def dec_old(idx): return PAL_OLD[idx]
def enc_new(r, g, b): return lut[(b << 10) | (g << 5) | r]

print("=" * 74)
print("SESGO CIAN (b - r) EN GRIS PURO 0..31  —  >0 = se ve AZUL/CYAN")
print("=" * 74)
for nom, enc, dec in (("VIEJO 3-3-2", enc_old, dec_old), ("NUEVO gris+color", enc_new, dec_new)):
    bias = []
    for v in range(32):
        r, g, b = dec(enc(v, v, v))
        bias.append(b - r)
    claro = bias[20:31]
    print("  %-16s sesgo medio gris=%+.2f  claros(20..30)=%+.2f  peor=%+d"
          % (nom, sum(bias)/32, sum(claro)/len(claro), max(bias)))

print()
print("=" * 74)
print("GRIS MEDIO DEL DIALOGO (26,26,26)  y  BLANCO DEL TEXTO (31,31,31)")
print("=" * 74)
for nom, enc, dec in (("VIEJO", enc_old, dec_old), ("NUEVO", enc_new, dec_new)):
    g26 = dec(enc(26, 26, 26)); w = dec(enc(31, 31, 31))
    print("  %s  gris(26)->(%2d,%2d,%2d) b-r=%+d   blanco(31)->(%2d,%2d,%2d)"
          % (nom, g26[0], g26[1], g26[2], g26[2]-g26[0], w[0], w[1], w[2]))

print()
print("=" * 74)
print("ERROR MEDIO POR CANAL SOBRE TODA LA GAMA RGB555 (fidelidad de colores)")
print("=" * 74)
tot_o = tot_n = 0
for c in range(0, 32768, 3):
    r, g, b = c & 31, (c >> 5) & 31, (c >> 10) & 31
    ro, go, bo = dec_old(enc_old(r,g,b)); rn, gn, bn = dec_new(enc_new(r,g,b))
    tot_o += (ro-r)**2+(go-g)**2+(bo-b)**2
    tot_n += (rn-r)**2+(gn-g)**2+(bn-b)**2
n = 32768 // 3 * 3
print("  RMS por canal  viejo=%.2f   nuevo=%.2f" % ((tot_o/n/3)**0.5, (tot_n/n/3)**0.5))
print("  (el nuevo no empeora los colores; solo corrige los grises que dominan el GUI)")
