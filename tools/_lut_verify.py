# -*- coding: utf-8 -*-
"""Verifica el arreglo del halo azul/cyan del HUD inferior.

Pipeline real del NDS (plat_nds.c):
   hudbuf RGB555 (0..31 por canal)
     -> lut332[idx]        (codificador, 3-3-2, 256 indices)
     -> BG_PALETTE_SUB[idx](decodificador: r=i*31/7, g=i*31/7, b=i*31/3)
     -> lo que se ve en pantalla

El codificador VIEJO trunca (v>>2, v>>3). El decodificador expande con *31/7 y *31/3.
Si las bins del codificador no coinciden con los niveles del decodificador hay sesgo.
El NUEVO codificador elige el nivel mas cercano (error nulo en media).
"""
# ---- decodificador = BG_PALETTE_SUB (identico en ambas rutas) ----
def decode(idx):
    r = ((idx >> 5) & 7) * 31 // 7
    g = ((idx >> 2) & 7) * 31 // 7
    b = (idx & 3) * 31 // 3
    return r, g, b

# ---- codificador VIEJO: truncamiento ----
def enc_old(r, g, b):
    return ((r >> 2) << 5) | ((g >> 2) << 2) | (b >> 3)

# ---- codificador NUEVO: nivel mas cercano (espejo de sub_init) ----
def _nearest(v, levels):
    best, bestd = 0, 10**9
    for i, lv in enumerate(levels):
        d = abs(lv - v)
        if d < bestd:
            bestd, best = d, i
    return best
LV_RG = [i * 31 // 7 for i in range(8)]
LV_B = [i * 31 // 3 for i in range(4)]
NRG = [_nearest(v, LV_RG) for v in range(32)]
NB = [_nearest(v, LV_B) for v in range(32)]
def enc_new(r, g, b):
    return (NRG[r] << 5) | (NRG[g] << 2) | NB[b]

def esc(v): return 'OK' if v else 'XX'

def medir(enc, etiqueta):
    """Sesgo (b - r) en escala 0..31 y error RMS por canal, sobre ramps de gris puro."""
    bias = []          # b - r en grises puros
    errs = []          # error por canal sobre TODA la gama 0..31 en gris
    worst_b = 0
    for v in range(32):
        r, g, b = decode(enc(v, v, v))
        bias.append(b - r)
        errs += [r - v, g - v, b - v]
        worst_b = max(worst_b, b - v)
    mb = sum(bias) / len(bias)
    rms = (sum(e * e for e in errs) / len(errs)) ** 0.5
    # media del sesgo en el rango que domina el HUD (grises claros 20..30)
    claro = [b - r for v in range(20, 31) for r, g, b in [decode(enc(v, v, v))]]
    mb_claro = sum(claro) / len(claro)
    return mb, mb_claro, rms, worst_b

print("=" * 72)
print("SESGO CIAN DEL HUD  (b - r, en niveles 0..31; >0 = inclina a AZUL/CYAN)")
print("=" * 72)
for enc, nom in ((enc_old, "VIEJO (trunca  v>>2, v>>3)"), (enc_new, "NUEJO (nivel mas cercano)")):
    mb, mb_claro, rms, wb = medir(enc, nom)
    print("  %s" % nom)
    print("     sesgo medio gris puro      : %+.2f   (%s)" % (mb, esc(abs(mb) < 0.5)))
    print("     sesgo medio grises claros  : %+.2f   (%s)   <- zona del fondo GUI y bordes de texto" % (mb_claro, esc(abs(mb_claro) < 0.5)))
    print("     peor sesgo azul en gris    : %+.2f" % wb)
    print("     RMS error por canal        : %.2f" % rms)
    print()

print("=" * 72)
print("DESGLOSE CANAL A CANAL EN EL GRIS MEDIO (r=g=b=26, el fondo del dialogo)")
print("=" * 22)
for enc, nom in ((enc_old, "VIEJO"), (enc_new, "NUEJO")):
    r, g, b = decode(enc(26, 26, 26))
    print("  %s: entrada(26,26,26) -> (%2d,%2d,%2d)   b-r = %+d" % (nom, r, g, b, b - r))
print()
print("  (b-r>0 significa que el gris medio se ve AZUL/CYAN: es exactamente el halo")
print("   que se ve en la foto del DSi sobre el fondo gris del dialogo y los glifos)")
