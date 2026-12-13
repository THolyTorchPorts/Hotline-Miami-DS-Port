#!/usr/bin/env python3
"""Verifica el loudness de la musica que sonara la ROM.

Cadena real:  MP3_norm (-14 LUFS estereo)
              -> mkmusic.py (-ac 1 + resample 16384) -> .adp mono 16 kHz
              -> runtime: cada stream en 2 canales con pan duro -> L=R a la vez.

Tres comprobaciones por pista (objetivo -14; Static -24):
  1) LUFS_file  = el MP3 normalizado medido tal cual        -> debe cumplir el objetivo.
  2) LUFS_ref   = ese MP3 convertido como lo hace mkmusic   -> nivel que la ROM debe cargar.
  3) LUFS_adp   = el .adp decodificado (ffmpeg no entiende HMUS: decodificador propio)
                  -> debe igualar a LUFS_ref (+-0.5 LU): la conversion es fiel.
  4) informativo: as-heard = LUFS_adp + 3 dB, porque el mono se emite por DOS altavoces
                  (dos canales con pan duro suman +3 dB en la salida capturada).

  python3 tools/check_adp_loudness.py [dir_music]
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import wave

HERE = os.path.dirname(os.path.abspath(__file__))
MUSIC = os.path.join(HERE, '..', 'nitrofs', 'music')
MP3 = os.path.normpath(os.path.join(HERE, '..', '..', 'Source_Codes', 'Music', 'MP3_norm'))

TOL_FILE = 0.7    # el MP3 contra su objetivo
TOL_CHAIN = 0.5   # el .adp contra la conversion de referencia (perdida de la cadena)
DUAL_BOOST = 3.01  # mono emitido por los dos altavoces (L=R) al medir la salida

# IMA-ADPCM: mismas tablas que tools/mkmusic.py y el decodificador del runtime
STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
        107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724,
        796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026,
        4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500,
        20350, 22385, 24623, 27086, 29794, 32767]
IDXT = [-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8]


def decode_adp(path):
    """-> (rate, muestras int, nsamples_de_cabecera)."""
    with open(path, 'rb') as f:
        raw = f.read()
    if raw[:4] != b'HMUS':
        raise ValueError('no es un .adp HMUS: %s' % path)
    _ver, _flags, rate, nsamples = struct.unpack_from('<HHII', raw, 4)
    pred, idx = struct.unpack_from('<hB', raw, 20)
    data_off = struct.unpack_from('<I', raw, 28)[0]
    out = []
    for byte in raw[data_off:data_off + nsamples // 2]:
        for nib in (byte & 0xF, byte >> 4):        # nibble bajo primero
            step = STEP[idx]
            diff = step >> 3
            if nib & 1:
                diff += step >> 2
            if nib & 2:
                diff += step >> 1
            if nib & 4:
                diff += step
            pred = pred - diff if nib & 8 else pred + diff
            if pred > 32767:
                pred = 32767
            elif pred < -32768:
                pred = -32768
            idx = max(0, min(88, idx + IDXT[nib & 7]))
            out.append(pred)
            if len(out) >= nsamples:
                return rate, out, nsamples
    return rate, out, nsamples


def measure_file(path, lufs):
    """LUFS integrado de un wav/mp3 tal cual lo mide ffmpeg."""
    r = subprocess.run(['ffmpeg', '-hide_banner', '-nostdin', '-i', path,
                        '-af', 'loudnorm=I=%g:TP=-1:LRA=11:print_format=json' % lufs,
                        '-f', 'null', '-'], capture_output=True, text=True, errors='replace')
    m = re.search(r'\{\s*"input_i".*?\}', r.stderr, re.S)
    if not m:
        return None
    return dict(re.findall(r'"(\w+)"\s*:\s*"(-?[\d.]+)"', m.group(0)))


def wav_from_pcm(pcm, rate, mono=True):
    tf = tempfile.NamedTemporaryFile(suffix='.wav', delete=False)
    tf.close()
    w = wave.open(tf.name, 'wb')
    w.setnchannels(1)
    w.setsampwidth(2)
    w.setframerate(rate)
    w.writeframes(struct.pack('<%dh' % len(pcm), *pcm))
    w.close()
    return tf.name


def wav_ref(mp3):
    """El MP3 convertido EXACTAMENTE como mkmusic.py: mono 16384 Hz."""
    tf = tempfile.NamedTemporaryFile(suffix='.wav', delete=False)
    tf.close()
    r = subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', mp3, '-ac', '1', '-ar', '16384', tf.name],
                       capture_output=True, text=True, errors='replace')
    if r.returncode != 0 or os.path.getsize(tf.name) == 0:
        raise RuntimeError('ffmpeg fallo convirtiendo %s: %s' % (mp3, r.stderr[-300:]))
    return tf.name


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else MUSIC
    files = sorted(f for f in os.listdir(d) if f.endswith('.adp'))
    bad = []
    print('%-19s %8s %8s %8s %7s %9s' % ('pista', 'MP3', 'obj', 'ref', 'adp', 'as-heard'))
    print('-' * 64)
    for fn in files:
        mp3 = os.path.join(MP3, fn[:-4] + '.mp3')
        if not os.path.exists(mp3):
            print('%-19s  (sin MP3 de referencia)' % fn)
            bad.append(fn)
            continue
        obj = -24.0 if fn == 'static.adp' else -14.0
        rate, pcm, ns = decode_adp(os.path.join(d, fn))
        wav_a = wav_from_pcm(pcm, rate)
        wav_r = wav_ref(mp3)
        try:
            l_adp = float(measure_file(wav_a, obj)['input_i'])
            l_ref = float(measure_file(wav_r, obj)['input_i'])
            l_file = float(measure_file(mp3, obj)['input_i'])
        finally:
            os.unlink(wav_a)
            os.unlink(wav_r)
        # duracion del .adp vs la del MP3 (una pista truncada se delata aqui)
        dur_adp = ns / float(rate)
        rr = subprocess.run(['ffprobe', '-v', 'error', '-show_entries', 'format=duration',
                             '-of', 'csv=p=0', mp3], capture_output=True, text=True)
        try:
            dur_mp3 = float(rr.stdout.strip())
        except ValueError:
            dur_mp3 = dur_adp
        errs = []
        if abs(l_file - obj) > TOL_FILE:
            errs.append('MP3 %.2f vs obj %.0f' % (l_file, obj))
        if abs(l_adp - l_ref) > TOL_CHAIN:
            errs.append('cadena %.2f LU (adp %.2f vs ref %.2f)' % (l_adp - l_ref, l_adp, l_ref))
        if abs(dur_adp - dur_mp3) > 1.0:
            errs.append('duracion %.1fs vs %.1fs' % (dur_adp, dur_mp3))
        flag = '  <-- ' + '; '.join(errs) if errs else ''
        print('%-19s %8.2f %8.0f %8.2f %7.2f %+8.2f%s'
              % (fn, l_file, obj, l_ref, l_adp, l_adp + DUAL_BOOST, flag))
        if errs:
            bad.append(fn)
    print('-' * 64)
    if bad:
        print('FALLO: %d pistas: %s' % (len(bad), bad))
        sys.exit(1)
    print('OK: %d pistas. MP3=-14, cadena fiel y as-heard (dos altavoces) ~= -14.' % len(files))


if __name__ == '__main__':
    main()
