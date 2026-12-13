#!/usr/bin/env python3
"""Normaliza el soundtrack a un loudness objetivo con ffmpeg (two-pass EBU R128 loudnorm).

  python3 tools/normalize_music.py [src_dir] [dst_dir] [--force]
    defaults: ../Source_Codes/Music/MP3   ../Source_Codes/Music/MP3_norm

Por fichero:
  1) medida:  ffmpeg -af loudnorm=I=<obj>:TP=-1:LRA=11:print_format=json -f null -
  2) aplicacion: loudnorm con los valores medidos + linear=true (ganancia constante,
     no "bombea" el tema: la dinamica del master original se respeta).

Objetivo por defecto: -14 LUFS integrado, true peak -1 dBTP (lo que pide el proyecto).
Static.mp3 se deja a -24 LUFS: es el zumbido/estatico del menu, y a -14 tapa la musica.

Salida: MP3 320 kbps CBR conservando el nombre (mkmusic.py solo acepta .mp3 y mapea
"<Nombre>.mp3" -> nitrofs/music/<nombre>.adp). El ADPCM final es mono 16 kHz, asi que
un 320 kbps deja el margen suficiente como para no añadir perdidas apreciables.

Es reanudable: si la salida ya existe y cumple el objetivo (+-0.7 LU) se omite.
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.normpath(os.path.join(HERE, '..', '..', 'Source_Codes', 'Music', 'MP3'))
DST = os.path.normpath(os.path.join(HERE, '..', '..', 'Source_Codes', 'Music', 'MP3_norm'))

TARGET_LUFS = -14.0          # pistas de juego
TARGET_LUFS_SILENT = -24.0   # Static: ambiente del menu
TP = -1.0                    # true peak (dBTP)
LRA = 11.0
TOL = 0.7                    # tolerancia de reanudacion (LU)
OVERRIDE = {'static.mp3': TARGET_LUFS_SILENT}

JSON_RE = re.compile(r'\{\s*"input_i".*?\}', re.S)


def duration(path):
    """Duración en segundos del fichero (ffprobe). 0 si no se puede leer."""
    try:
        r = subprocess.run(['ffprobe', '-v', 'error', '-show_entries', 'format=duration',
                            '-of', 'csv=p=0', path], capture_output=True, text=True, errors='replace')
        return float(r.stdout.strip() or 0)
    except Exception:
        return 0


def measure(src, lufs):
    """Pasada 1: devuelve los valores medidos por loudnorm (dominio nativo del fichero).

    Se mide el MP3 tal cual (estereo 44.1k): asi el propio fichero cumple -14 LUFS y,
    como la musica es practicamente mono/correlacionada, la ROM (mono reproducido por
    ambos altavoces: +3 dB) suena tambien a ~-14. Medir ya en dominio mono desplazaba
    el objetivo 3 dB y dejaba la musica caliente."""
    cmd = ['ffmpeg', '-hide_banner', '-nostdin', '-i', src,
           '-af', 'loudnorm=I=%g:TP=%g:LRA=%g:print_format=json' % (lufs, TP, LRA),
           '-f', 'null', '-']
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace')
    m = JSON_RE.search(r.stderr)
    if not m:
        raise RuntimeError('loudnorm no devolvio JSON para %s' % src)
    return dict(re.findall(r'"(\w+)"\s*:\s*"(-?[\d.]+)"', m.group(0)))


def apply(src, dst, lufs, v, boost=0.0):
    """Pasada 2: ganancia constante con los valores de la pasada 1.

    boost: dB extra aplicados tras loudnorm (compensacion de reintentos). No se puede
    lograr tocando input_i porque eso solo cambia la ganancia que loudnorm calcula."""
    # target_offset no siempre aparece en el JSON (loudnorm lo omite ya cerca del objetivo)
    off = v.get('target_offset', '0.0')
    af = ('loudnorm=I=%g:TP=%g:LRA=%g:'
          'measured_I=%s:measured_TP=%s:measured_LRA=%s:measured_thresh=%s:'
          'offset=%s:linear=true'
          % (lufs, TP, LRA, v['input_i'], v['input_tp'], v['input_lra'],
             v['input_thresh'], off))
    if boost:
        af += (',volume=%gdB' % boost)
    cmd = ['ffmpeg', '-hide_banner', '-nostdin', '-y', '-i', src, '-af', af,
           '-c:a', 'libmp3lame', '-b:a', '320k', dst]
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace')
    if r.returncode != 0 or not os.path.exists(dst) or os.path.getsize(dst) == 0:
        raise RuntimeError('ffmpeg fallo normalizando %s:\n%s' % (src, r.stderr[-800:]))


def file_lufs(path, lufs):
    """Loudness del MP3 ya escrito (verificacion independiente de la pasada 1)."""
    return float(measure(path, lufs)['input_i'])


def main():
    src = sys.argv[1] if len(sys.argv) > 1 and not sys.argv[1].startswith('-') else SRC
    dst = sys.argv[2] if len(sys.argv) > 2 and not sys.argv[2].startswith('-') else DST
    force = '--force' in sys.argv
    os.makedirs(dst, exist_ok=True)
    files = sorted(f for f in os.listdir(src) if f.lower().endswith('.mp3'))
    for i, fn in enumerate(files, 1):
        out = os.path.join(dst, fn)
        lufs = OVERRIDE.get(fn.lower(), TARGET_LUFS)
        if not force and os.path.exists(out) and os.path.getsize(out) > 0:
            try:                              # reanudacion: ya cumple -> no se toca
                got = file_lufs(out, lufs)
                # la duracion debe coincidir con la fuente: un fichero truncado por disco
                # lleno mide -14 LUFS igualmente, y sin este control se daria por bueno
                d0, d1 = duration(os.path.join(src, fn)), duration(out)
                if abs(got - lufs) <= TOL and d0 > 0 and abs(d1 - d0) <= 1.0:
                    print('[%2d/%d] %-22s %7s LUFS  (ya normalizado, se omite)'
                          % (i, len(files), fn, '%.2f' % got), flush=True)
                    continue
                if d0 > 0 and abs(d1 - d0) > 1.0:
                    print('[%2d/%d] %-22s truncado (%.1fs de %.1fs) -> se regenera'
                          % (i, len(files), fn, d1, d0), flush=True)
            except Exception:
                pass                          # salida incompleta/corrupta: se regenera
        v = measure(os.path.join(src, fn), lufs)
        apply(os.path.join(src, fn), out, lufs, v)
        chk = file_lufs(out, lufs)            # verificacion independiente de lo escrito
        # recompensacion: si la pasada queda bajita, subir la ganancia con un volumen extra
        boost = 0.0
        for _ in range(3):
            if abs(chk - lufs) <= TOL or chk > lufs:
                break
            boost = round(boost + (lufs - chk), 1)
            print('    %-22s bajo (%.2f) -> +%.1f dB' % (fn, chk, boost), flush=True)
            apply(os.path.join(src, fn), out, lufs, v, boost)
            chk = file_lufs(out, lufs)
        print('[%2d/%d] %-22s %7s -> %7s LUFS (obj  %.0f)'
              % (i, len(files), fn, v['input_i'], chk, lufs), flush=True)


if __name__ == '__main__':
    main()
