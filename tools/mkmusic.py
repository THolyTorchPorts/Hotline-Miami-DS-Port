#!/usr/bin/env python3
"""Convert the game's MP3 soundtrack into streamable IMA-ADPCM files for the DS port.

  python3 tools/mkmusic.py [mp3_dir] [out_dir] [rate]
    defaults: /mnt/user-data/uploads/Ports_DS/Source_Codes/Music/MP3  nitrofs/music  16384

Every <Name>.mp3 becomes <out_dir>/<name>.adp (lower-case name; the runtime maps the GML song string
"\\Name.mp3" / "\\Name.ogg" to it). Mono, 4-bit IMA-ADPCM, low nibble first.

.adp layout (little endian, 32-byte header, then nsamples/2 data bytes):
  0  'HMUS'            4  u16 version=1, u16 flags (bit0 = loop)
  8  u32 rate         12  u32 nsamples (even)       16  u32 loop_sample (even, 0 = whole track)
  20 s16 pred0, u8 idx0, u8 0  (decoder state at sample 0)
  24 s16 lpred, u8 lidx, u8 0  (decoder state at loop_sample)
  28 u32 data_off (=32)
The decoder (runtime/plat_music.c) mirrors the encoder below bit for bit, and on reaching nsamples resets its
state to (lpred, lidx) and continues at byte loop_sample/2 -> the loop is sample exact and seamless.
"""
import os, sys, struct, subprocess, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

ENC_C = r'''
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
static const int16_t STEP[89] = {7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,
 107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,
 1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,
 11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767};
static const int8_t IDX[8] = {-1,-1,-1,-1,2,4,6,8};
/* decode one nibble exactly like the runtime */
static inline void dec(int n, int* pred, int* idx) {
    int step = STEP[*idx], diff = step >> 3;
    if (n & 1) diff += step >> 2;
    if (n & 2) diff += step >> 1;
    if (n & 4) diff += step;
    int p = (n & 8) ? *pred - diff : *pred + diff;
    if (p > 32767) p = 32767; if (p < -32768) p = -32768;
    *pred = p; int i = *idx + IDX[n & 7]; if (i < 0) i = 0; if (i > 88) i = 88; *idx = i;
}
/* stdin: s16le mono; argv: none. stdout: u32 n, s16 pred0, u8 idx0, then n/2 bytes */
int main(void) {
    size_t cap = 1 << 22, n = 0; int16_t* s = malloc(cap * 2);
    for (;;) { if (n == cap) { cap *= 2; s = realloc(s, cap * 2); } size_t r = fread(s + n, 2, cap - n, stdin); if (!r) break; n += r; }
    n &= ~(size_t)1;
    int pred = n ? s[0] : 0, idx = 16;
    uint32_t n32 = (uint32_t)n; int16_t p0 = (int16_t)pred; uint8_t i0 = (uint8_t)idx;
    fwrite(&n32, 4, 1, stdout); fwrite(&p0, 2, 1, stdout); fwrite(&i0, 1, 1, stdout);
    uint8_t* out = malloc(n / 2 + 1);
    for (size_t k = 0; k < n; k++) {
        /* greedy: pick the nibble whose reconstruction is closest, with a 1-sample lookahead tie-break */
        int best = 0; long long beste = -1;
        for (int c = 0; c < 16; c++) {
            int p = pred, i = idx; dec(c, &p, &i);
            long long e = (long long)(p - s[k]) * (p - s[k]);
            if (k + 1 < n) { /* best achievable error for the next sample from this state */
                long long be2 = -1;
                for (int c2 = 0; c2 < 16; c2++) { int p2 = p, i2 = i; dec(c2, &p2, &i2); long long e2 = (long long)(p2 - s[k+1]) * (p2 - s[k+1]); if (be2 < 0 || e2 < be2) be2 = e2; }
                e = e * 2 + be2;
            }
            if (beste < 0 || e < beste) { beste = e; best = c; }
        }
        dec(best, &pred, &idx);
        if (k & 1) out[k >> 1] |= (uint8_t)(best << 4); else out[k >> 1] = (uint8_t)best;
    }
    fwrite(out, 1, n / 2, stdout);
    return 0;
}
'''


def build_encoder(tmpdir):
    exe = os.path.join(tmpdir, 'imaenc')
    src = os.path.join(tmpdir, 'imaenc.c')
    open(src, 'w').write(ENC_C)
    subprocess.check_call(['gcc', '-O2', '-o', exe, src])
    return exe


# ---------------------------------------------------------------- loudness chain (v0.6)
TARGET_LUFS = -14.0          # integrated loudness of every track (EBU R128, measured on the final mono 16384 Hz signal)
TP_LIMIT = 0.79              # limiter ceiling (sample peak, -2 dBFS) -> true peak ~-1 dBTP after ADPCM coding
PRE_LUFS = -18.0             # tracks are first brought here so the compressor threshold means the same for all
COMP = 'acompressor=threshold=0.0708:ratio=2:knee=6:attack=15:release=250:makeup=1'   # -23 dB, 2:1 soft knee
TRACK_TARGET = {'static': -24.0}   # the tape-static drone stays well under the music (PC: ~18 dB under)
WRAP_S = 3.0                 # seconds of loop context processed on each side -> compressor/limiter state at the
                             # loop seam is the same as after a real loop (sample-exact seamless loop is preserved)


def ff_filter(x, rate, af):
    import numpy as np
    r = subprocess.run(['ffmpeg', '-v', 'error', '-f', 'f32le', '-ar', str(rate), '-ac', '1', '-i', '-',
                        '-af', af, '-f', 'f32le', '-acodec', 'pcm_f32le', '-'],
                       input=x.astype('<f4').tobytes(), check=True, stdout=subprocess.PIPE).stdout
    y = np.frombuffer(r, '<f4').astype(np.float32)
    assert len(y) == len(x), (len(y), len(x), af)
    return y


def measure(x, rate):
    """(integrated LUFS, true peak dBTP) of a float mono signal"""
    r = subprocess.run(['ffmpeg', '-nostats', '-hide_banner', '-f', 'f32le', '-ar', str(rate), '-ac', '1', '-i', '-',
                        '-af', 'ebur128=peak=true', '-f', 'null', '-'],
                       input=x.astype('<f4').tobytes(), check=True, stderr=subprocess.PIPE).stderr.decode()
    summ = r[r.rindex('Summary:'):]
    I = float(summ.split('I:')[1].split('LUFS')[0])
    tp = float(summ.split('True peak:')[1].split('Peak:')[1].split('dBFS')[0])
    return I, tp


def master(x, rate, target):
    """loop-aware loudness processing; returns (y, info). x: float mono, loops end -> start."""
    import numpy as np
    n = len(x); W = min(int(WRAP_S * rate), n)
    ext = np.concatenate([x[n - W:], x, x[:W]])
    I0, tp0 = measure(x, rate)
    g0 = 10 ** ((PRE_LUFS - I0) / 20.0)
    comp = ff_filter(ext * g0, rate, 'highpass=f=30,' + COMP)
    g = 10 ** ((target - measure(comp[W:W + n], rate)[0]) / 20.0)
    for it in range(4):     # limiter lowers loudness a bit -> converge the make-up gain (2-pass style)
        y_ext = ff_filter(comp * g, rate, 'alimiter=limit=%g:attack=5:release=80:level=false:latency=true' % TP_LIMIT)
        I, tp = measure(y_ext[W:W + n], rate)
        if abs(I - target) < 0.15:
            break
        g *= 10 ** ((target - I) / 20.0)
    y = y_ext[W:W + n]
    # loop check: what plays after the last sample (y[0..]) vs what the processing produced as continuation
    k = min(rate // 2, n)
    seam_err = float(np.abs(y_ext[W + n:W + n + k] - y[:k]).max()) if W >= k else 0.0
    return y, dict(I0=I0, tp0=tp0, I=I, tp=tp, seam=seam_err)


def convert(mp3, out, rate, enc, name=''):
    import numpy as np
    pcm = subprocess.run(['ffmpeg', '-v', 'error', '-i', mp3,
                          '-af', 'pan=mono|c0=0.5*c0+0.5*c1,aresample=resampler=soxr:precision=28',
                          '-ar', str(rate), '-f', 'f32le', '-acodec', 'pcm_f32le', '-'],
                         check=True, stdout=subprocess.PIPE).stdout
    x = np.frombuffer(pcm, '<f4').astype(np.float32)
    x = x[:len(x) & ~1]
    y, info = master(x, rate, TRACK_TARGET.get(name, TARGET_LUFS))
    s16 = np.clip(np.round(y * 32767.0), -32768, 32767).astype('<i2')
    r = subprocess.run([enc], input=s16.tobytes(), check=True, stdout=subprocess.PIPE).stdout
    n, p0, i0 = struct.unpack_from('<IhB', r, 0)
    data = r[7:]
    assert len(data) == n // 2 and n == len(x)
    hdr = b'HMUS' + struct.pack('<HHIII', 1, 1, rate, n, 0) + struct.pack('<hBB', p0, i0, 0) \
        + struct.pack('<hBB', p0, i0, 0) + struct.pack('<I', 32)
    assert len(hdr) == 32
    with open(out + '.tmp', 'wb') as f:
        f.write(hdr); f.write(data)
    os.replace(out + '.tmp', out)
    return n, info


def _job(a):
    fn, src, out, rate, enc = a
    n, info = convert(os.path.join(src, fn), out, rate, enc, os.path.splitext(fn)[0].lower())
    return fn, n, info


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else '/mnt/user-data/uploads/Ports_DS/Source_Codes/Music/MP3'
    dst = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, '..', 'nitrofs', 'music')
    rate = int(sys.argv[3]) if len(sys.argv) > 3 else 16384
    force = os.environ.get('MKMUSIC_FORCE') == '1'
    os.makedirs(dst, exist_ok=True)
    me = os.path.getmtime(os.path.abspath(__file__))
    with tempfile.TemporaryDirectory() as td:
        enc = build_encoder(td)
        jobs = []
        for fn in sorted(os.listdir(src)):
            if not fn.lower().endswith('.mp3'):
                continue
            out = os.path.join(dst, os.path.splitext(fn)[0].lower() + '.adp')
            if not force and os.path.exists(out) and os.path.getmtime(out) > max(me, os.path.getmtime(os.path.join(src, fn))) \
                    and struct.unpack_from('<I', open(out, 'rb').read(12), 8)[0] == rate:
                continue
            jobs.append((fn, src, out, rate, enc))
        import multiprocessing
        with multiprocessing.Pool(max(1, min(4, os.cpu_count() or 1))) as pool:
            for fn, n, i in pool.imap(_job, jobs):
                print('%-20s %6.1fs  in %6.1f LUFS %5.1f dBTP -> %6.1f LUFS %5.1f dBTP  seam %.4f' %
                      (fn, n / rate, i['I0'], i['tp0'], i['I'], i['tp'], i['seam']), flush=True)
        total = sum(os.path.getsize(os.path.join(dst, f)) for f in os.listdir(dst) if f.endswith('.adp'))
        print('total %.1f MB' % (total / 1048576.0))


if __name__ == '__main__':
    main()
