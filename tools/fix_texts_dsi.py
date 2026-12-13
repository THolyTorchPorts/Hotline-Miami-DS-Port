#!/usr/bin/env python3
"""Reescribe los textos de PC (ratón/teclado) del port a botones de DSi en gen/gm_tables.c.

Caso de uso: el runtime no activa global.xbox, así que el juego muestra las variantes de PC
("left mouse button", "space", "shift", "scroll wheel"). Este script las sustituye por los
botones reales de la DSi segun plat_nds.c:

    R -> boton izquierdo del ratón (mb[1]) = punch / shoot / swing
       -> y tecla espacio (key[32])        = finish / ground kills (ejecutar enemigo caído)
    L -> botón derecho del ratón (mb[2])   = pick up / throw / grab / interactuar
    Stylus -> apuntar (cursor relativo)

"shift" (look) y "scroll wheel" (lock on) NO existen en el port (nada envía la tecla 16 ni
mb[3]), así que esas líneas se reescriben para describir el apuntado con el stylus.

Los strings están DEDUPLICADOS en la tabla: cada literal se comparte entre varios usos
(p. ej. "Left Mouse Button" = Punch/Swing/Shoot, todas -> R), de modo que una sola linea
de la tabla corrige todos los textos a la vez.

También recalcula el prefijo de longitud de cada entrada ({ N, "texto" }), que el runtime
copia a GMStrLit.len y usa en la concatenación.

Uso:  python3 tools/fix_texts_dsi.py [--dry]
"""
import re
import sys

TABLE = __file__.rsplit('\\', 2)[0] + '\\gen\\gm_tables.c'
if not __import__('os').path.exists(TABLE):
    TABLE = '/'.join(__file__.split('/')[:-2]) + '/gen/gm_tables.c'

# (literal original, literal nuevo). El literal es el texto entre comillas tal cual aparece
# en el .c (con sus escapes de C). La longitud se recalcula sola.
REPL = [
    # ---------------- tutorial: punch / finish (R) y pick up / grab (L)
    ("-keys and MOUSE.",                        "-keys and STYLUS."),
    ("your WASD-keys and MOUSE.",               "your WASD-keys and STYLUS."),
    ("Press the left mouse button",             "Press the R button"),
    ("Left mouse button to punch!",             "R button to punch!"),
    ("Space to finish!",                        "R to finish!"),
    ("To do this you press space.",             "To do this you press R."),
    ("Press the right mouse button",            "Press the L button"),
    ("Then you press the left",                 "Then you press the R"),
    ("mouse button to swing it!",               "button to swing it!"),
    ("Right mouse to pick up!",                 "L to pick up!"),
    ("Left mouse to swing it!",                 "R to swing it!"),
    ("Just press the right mouse",              "Just press the L button,"),
    ("button, can you handle that\\077",        "can you handle that\\077"),
    ("Right mouse button to grab!",             "L button to grab!"),
    ("Left mouse button to shoot!",             "R button to shoot!"),
    ("By pressing your right",                  "By pressing the L"),
    ("mouse button.",                           "button."),
    # "look" (shift) y "lock on" (rueda) no existen -> apuntado con stylus
    ("Use the shift button to look ",           "Use the stylus to look"),
    ("Shift to look!",                          "Stylus to look!"),
    ("You can press the scroll",                "You can aim with the"),
    ("wheel to lock on to enemies.",            "stylus at enemies."),
    ("Scroll wheel to lock on!",                "Stylus to aim!"),
    # ---------------- HUD: avisos de acción (pares DS/xbox y PC)
    ("[LEFT BUTTON] TO AIM",                    "[STYLUS] TO AIM"),
    ("[SHIFT] TO AIM",                          "[STYLUS] TO AIM"),
    ("[LEFT TRIGGER] TO TAKE WEAPON",           "[L] TO TAKE WEAPON"),
    ("[RIGHT MOUSE] TO TAKE WEAPON",            "[L] TO TAKE WEAPON"),
    ("[LEFT TRIGGER] TO THROW WEAPON",          "[L] TO THROW WEAPON"),
    ("[RIGHT MOUSE] TO THROW WEAPON",           "[L] TO THROW WEAPON"),
    ("[A] FOR GROUND KILLS",                    "[R] FOR GROUND KILLS"),
    ("[SPACE] FOR GROUND KILLS",                "[R] FOR GROUND KILLS"),
    # ---------------- menú de controles (columna PC y columna xbox, ambas a DSi)
    ("W, A, S, D",                              "D-PAD"),
    ("Left/Right Mouse Button",                 "L Button"),
    ("Left Mouse Button",                       "R Button"),
    ("Right Mouse Button",                      "L Button"),
    ("Hold Right Mouse Button",                 "Hold L Button"),
    ("Left Thumbstick",                         "D-PAD"),
    ("Left/Right Trigger",                      "L Button"),
    ("Hold Start",                              "Hold START"),
]

CLEN = re.compile(r'^(\s*\{\s*)(\d+)(\s*,\s*")(.*)("\s*,?\s*\}\s*,?\s*)$')


def c_strlen(body):
    """Longitud en caracteres (no bytes) del cuerpo de un literal C."""
    n, i = 0, 0
    while i < len(body):
        c = body[i]
        if c == '\\':
            nxt = body[i + 1] if i + 1 < len(body) else ''
            if nxt.isdigit():                       # escape octal \077 = 1 char
                j = i + 1
                while j < len(body) and j < i + 4 and body[j].isdigit():
                    j += 1
                i = j
            else:
                i += 2                              # \n, \", \\, ...
            n += 1
        else:
            i += 1
            n += 1
    return n


def main():
    dry = '--dry' in sys.argv
    src = open(TABLE, encoding='utf-8', errors='surrogateescape').read()
    lines = src.split('\n')
    hits = {old: 0 for old, _ in REPL}
    out = []
    for ln in lines:
        m = CLEN.match(ln)
        if m:
            body = m.group(4)
            new_body = body
            for old, new in REPL:
                if old in new_body:
                    new_body = new_body.replace(old, new)
                    hits[old] += 1
            if new_body != body:
                ln = '%s%d%s%s%s' % (m.group(1), c_strlen(new_body), m.group(3), new_body, m.group(5))
        out.append(ln)

    print('=== sustituciones por literal ===')
    for old, new in REPL:
        print('%-40s -> %-28s %d' % (old, new, hits[old]))
    total = sum(hits.values())
    missing = [o for o, _ in REPL if hits[o] == 0]
    print('\ntotal: %d sustituciones' % total)
    if missing:
        print('NO encontrados (%d): %s' % (len(missing), missing))
    if not dry:
        open(TABLE, 'w', encoding='utf-8', errors='surrogateescape').write('\n'.join(out))
        print('\nescrito: %s' % TABLE)
    else:
        print('\n(--dry: no se escribió nada)')


if __name__ == '__main__':
    main()
