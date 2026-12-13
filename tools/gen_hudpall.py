#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Genera gen/gm_hudpall.c: paleta y LUT de cuantizacion de la pantalla inferior (HUD).

Por que no 3-3-2: con solo 4 niveles de azul frente a 8 de rojo/verde, el esquema
3-3-2 no puede representar NINGUN gris medio neutro. Todo el gris del GUI (fondo del
dialogo, bordes de glifos) salia con b>r = sesgo cian = el "halo azul" de la foto del
DSi. La paleta nueva reserva 32 entradas para una rampa de grises REAL (r=g=b) y el
resto para una malla de color 8 tonos x 7 saturaciones x 4 valores. El fondo y el texto
quedan exactamente neutros (b-r = 0 en todo gris).

Se emite como tabla const de 256 (paleta RGB15) + 32768 (LUT) para que la ROM no pague
ningun calculo en arranque.
"""
import os, sys

HUE = [(31,0,0),(31,18,0),(31,31,0),(8,31,0),(0,31,22),(0,28,31),(0,12,31),(28,0,31)]

def build_pal():
    pal = [(v, v, v) for v in range(32)]          # 0..31  grises neutros exactos
    for br, bg, bb in HUE:
        for s in range(7):                        # 0 casi blanco .. 6 saturacion plena
            for v in range(4):                    # 0 oscuro .. 3 claro
                mix = lambda full: (full * s + 31 * (6 - s)) // 6
                pal.append((mix(br) * (v + 1) // 4,
                            mix(bg) * (v + 1) // 4,
                            mix(bb) * (v + 1) // 4))
    assert len(pal) == 256
    return pal

def build_lut(pal):
    # nearest por canal con pre-filtrado por distancia de caja: 32768x256 es mucho
    # para el generador, asi que usamos la estructura: primero grises exactos, luego
    # busqueda real. Sigue siendo exacta (mismo resultado que la fuerza bruta).
    lut = [0] * 32768
    for c in range(32768):
        r, g, b = c & 31, (c >> 5) & 31, (c >> 10) & 31
        best, bd = 0, 1 << 30
        for i, (pr, pg, pb) in enumerate(pal):
            d = (r-pr)*(r-pr) + (g-pg)*(g-pg) + (b-pb)*(b-pb)
            if d < bd:
                bd, best = d, i
        lut[c] = best
    return lut

def rgb15(r, g, b):
    return (r & 31) | ((g & 31) << 5) | ((b & 31) << 10)   # bit15 = 0 (sin alpha en BG)

def main():
    out_dir = os.path.join(os.path.dirname(__file__), "..", "gen")
    pal = build_pal()
    lut = build_lut(pal)
    path = os.path.join(out_dir, "gm_hudpall.c")
    with open(path, "w") as f:
        f.write("/* GENERADO por tools/gen_hudpall.py - NO EDITAR.\n"
                "   Paleta y LUT de cuantizacion de la pantalla inferior (HUD).\n"
                "   32 grises neutros + malla de color 8x7x4. Sustituye al 3-3-2, que no\n"
                "   puede representar grises medios neutros (azul: 4 niveles vs 8) y por\n"
                "   eso tenia de cian el fondo y los glifos (halo azul en hardware). */\n"
                "#include <stdint.h>\n\n")
        f.write("const uint16_t gm_hudpal[256] = {\n")
        for i in range(0, 256, 8):
            row = ", ".join("0x%04X" % rgb15(*pal[j]) for j in range(i, i + 8))
            f.write("    " + row + ",\n")
        f.write("};\n\n")
        f.write("const uint8_t gm_hudlut[32768] = {\n")
        for i in range(0, 32768, 32):
            f.write("    " + ",".join(str(lut[j]) for j in range(i, i + 32)) + ",\n")
        f.write("};\n")
    print("escrito %s (paleta %d, lut %d)" % (os.path.abspath(path), len(pal), len(lut)))

if __name__ == "__main__":
    main()
