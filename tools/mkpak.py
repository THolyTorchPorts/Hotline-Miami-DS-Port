#!/usr/bin/env python3
"""mkpak.py - convert GameMaker project assets into hm.pak for the DS runtime.

usage: mkpak.py <project.pkl> <symbols.pkl> <srcdir> <out.pak> [--jobs N]

Layout must match runtime/gm_rt.h (Pak* structs, little endian, natural alignment).
"""
import os, sys, struct, pickle, math, wave, hashlib
from multiprocessing import Pool
import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gmxload import Project  # noqa: F401 (needed for unpickling)

import ctypes
_lz = ctypes.CDLL(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'liblz77.so'))

def lz77(data):
    out = ctypes.create_string_buffer(len(data) + len(data) // 8 + 64)
    n = _lz.lz77_compress(data, len(data), out)
    return out.raw[:n] if n else None

# v0.5: gameplay is drawn at native 1:1 pixels (view = 256x192 world px). Sprites are stored at native scale; a
# second, prefiltered 'mip' copy at the menu / bottom-screen stretch-to-fit scale (480x270 -> 256x192, i.e.
# 0.533 x 0.711, non-uniform) is used whenever a sprite is drawn that small (menus, GUI, pause), so it is sampled ~1:1.
RENDER_SCALE = 1.0
TS_Q = 128
MAX_TEX = 256                                # max texture side in texels
MIP_QX = int(round(128 * 256 / 480.0))       # 68
MIP_QY = int(round(128 * 192 / 270.0))       # 91
SND_RATE = 16384

_IMA_STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
             107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
             876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
             4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
             22385, 24623, 27086, 29794, 32767]
_IMA_IDX = [-1, -1, -1, -1, 2, 4, 6, 8]

def ima_adpcm(samples):
    """NDS IMA-ADPCM: 4-byte header (int16 first sample, u8 index, 0) + nibbles (low first)."""
    samples = [int(x) for x in samples]
    if not samples:
        samples = [0]
    pred = samples[0]; idx = 0
    out = bytearray(struct.pack('<hBB', pred, 0, 0))
    nib = []
    for x in samples[1:]:
        step = _IMA_STEP[idx]
        d = x - pred
        code = 0
        if d < 0: code = 8; d = -d
        diff = step >> 3
        if d >= step: code |= 4; d -= step; diff += step
        step >>= 1
        if d >= step: code |= 2; d -= step; diff += step
        step >>= 1
        if d >= step: code |= 1; diff += step
        if code & 8: pred -= diff
        else: pred += diff
        if pred > 32767: pred = 32767
        elif pred < -32768: pred = -32768
        idx += _IMA_IDX[code & 7]
        if idx < 0: idx = 0
        elif idx > 88: idx = 88
        nib.append(code)
    if len(nib) & 1: nib.append(0)
    while (len(nib) // 2) % 4: nib += [0, 0]
    for i in range(0, len(nib), 2):
        out.append(nib[i] | (nib[i + 1] << 4))
    return bytes(out)

FMT_4BPP, FMT_8BPP, FMT_A3I5, FMT_A5I3, FMT_DIRECT = 0, 1, 2, 3, 4


def pow2(n):
    p = 8
    while p < n:
        p <<= 1
    return p


def log2i(n):
    return int(math.log2(n))


def c555(r, g, b):
    return (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10)


# ---------------------------------------------------------------------------
# image helpers
# ---------------------------------------------------------------------------
def load_rgba(path, w, h):
    try:
        im = Image.open(path).convert('RGBA')
    except Exception:
        im = Image.new('RGBA', (max(1, w), max(1, h)), (0, 0, 0, 0))
    if w and h and im.size != (w, h):
        c = Image.new('RGBA', (w, h), (0, 0, 0, 0))
        c.paste(im, (0, 0))
        im = c
    return im


def downscale(im, ts_q, ts_qy=None):
    """area-filter downscale by ts_q/128 (x) and ts_qy/128 (y, default = x) keeping exact ratio (pads source)."""
    w, h = im.size
    if ts_qy is None:
        ts_qy = ts_q
    if ts_q >= 128 and ts_qy >= 128:
        return im
    ts = ts_q / 128.0
    tsy = ts_qy / 128.0
    dw = max(1, int(math.ceil(w * ts - 1e-6)))
    dh = max(1, int(math.ceil(h * tsy - 1e-6)))
    sw = int(round(dw / ts))
    sh = int(round(dh / tsy))
    if (sw, sh) != (w, h):
        c = Image.new('RGBA', (max(sw, w), max(sh, h)), (0, 0, 0, 0))
        c.paste(im, (0, 0))
        im = c.crop((0, 0, sw, sh))
    pm = im.convert('RGBa')
    pm = pm.resize((dw, dh), Image.BOX)
    return pm.convert('RGBA')


def choose_ts(w, h):
    if min(w, h) <= 6:
        return 128
    ts = TS_Q
    m = max(w, h)
    while m * ts / 128.0 > MAX_TEX and ts > 24:
        ts -= 1
    return ts


# ---------------------------------------------------------------------------
# palette encoding of a group of RGBA frames (shared palette)
# ---------------------------------------------------------------------------
def quantize_colors(cols, n):
    """cols: Nx3 uint8 array of colours (weighted by repetition). returns palette list of (r,g,b)."""
    if len(cols) == 0:
        return [(0, 0, 0)]
    side = int(math.ceil(math.sqrt(len(cols))))
    arr = np.zeros((side * side, 3), np.uint8)
    arr[:len(cols)] = cols
    arr[len(cols):] = cols[0]
    im = Image.fromarray(arr.reshape(side, side, 3), 'RGB')
    q = im.quantize(colors=n, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    pal = q.getpalette()[:n * 3]
    used = sorted(set(q.getdata()))
    return [tuple(pal[i * 3:i * 3 + 3]) for i in used]


def nearest_index(rgb, pal):
    """rgb: Mx3 int array; pal: Kx3 -> indices M"""
    p = np.array(pal, np.int32)
    d = ((rgb[:, None, :].astype(np.int32) - p[None, :, :]) ** 2).sum(-1)
    return d.argmin(1)


def encode_binary(frames, src_pal=None):
    """binary alpha (pixel art): 4bpp when <= 15 colours, else 8bpp; colour 0 transparent.
    src_pal: colours (q15) of the full-res source when it has <= 15 of them: the box-filtered pixels are mapped back
    to the source palette (crisp, palette-faithful, half the VRAM of A5I3/A3I5)."""
    arrs = [np.asarray(f, np.uint8) for f in frames]
    allpx = np.concatenate([a.reshape(-1, 4) for a in arrs])
    vis = allpx[allpx[:, 3] >= 128]
    if src_pal is not None and len(src_pal) <= 15:
        pal = [((int(c) & 31) << 3, ((int(c) >> 5) & 31) << 3, ((int(c) >> 10) & 31) << 3) for c in src_pal]
        exact = None
    else:
        q15 = (vis[:, 0] >> 3).astype(np.int32) | ((vis[:, 1] >> 3).astype(np.int32) << 5) | ((vis[:, 2] >> 3).astype(np.int32) << 10)
        uniq = np.unique(q15)
        if len(uniq) <= 255:
            pal = [((int(c) & 31) << 3, ((int(c) >> 5) & 31) << 3, ((int(c) >> 10) & 31) << 3) for c in uniq]
            exact = {int(c): i for i, c in enumerate(uniq)}
        else:
            src = vis[:, :3]
            if len(src) > 60000:
                src = src[np.linspace(0, len(src) - 1, 60000).astype(np.int64)]
            pal = quantize_colors(src, 255)
            exact = None
    if not pal:
        pal = [(0, 0, 0)]
    fmt = FMT_4BPP if len(pal) <= 15 else FMT_8BPP
    pal555 = [0] + [c555(*c) for c in pal]
    datas, dims = [], []
    lut = None
    if exact is not None:
        lut = np.zeros(32768, np.int32)
        for c, i in exact.items():
            lut[c] = i
    for arr in arrs:
        h, w = arr.shape[:2]
        tw, th = pow2(w), pow2(h)
        px = arr.reshape(-1, 4)
        if lut is not None:
            k = (px[:, 0] >> 3).astype(np.int32) | ((px[:, 1] >> 3).astype(np.int32) << 5) | ((px[:, 2] >> 3).astype(np.int32) << 10)
            ind = lut[k]
        else:
            ind = nearest_index(px[:, :3], pal)
        v = ind + 1
        v[px[:, 3] < 128] = 0
        img = np.zeros((th, tw), np.uint8)
        img[:h, :w] = v.reshape(h, w).astype(np.uint8)
        if fmt == FMT_4BPP:
            b = (img[:, 0::2] | (img[:, 1::2] << 4)).astype(np.uint8).tobytes()
        else:
            b = img.tobytes()
        datas.append(b)
        dims.append((w, h, tw, th))
    return fmt, pal555, datas, dims


def src_stats(ims):
    """(soft, colours): soft = the source really uses partial alpha; colours = sorted q15 colours if <= 15 else None"""
    allpx = np.concatenate([np.asarray(im, np.uint8).reshape(-1, 4) for im in ims])
    a = allpx[:, 3]
    semi = np.count_nonzero((a > 16) & (a < 240))
    soft = semi > 0.04 * max(1, np.count_nonzero(a > 16))
    vis = allpx[a >= 128]
    q15 = (vis[:, 0] >> 3).astype(np.int32) | ((vis[:, 1] >> 3).astype(np.int32) << 5) | ((vis[:, 2] >> 3).astype(np.int32) << 10)
    u = np.unique(q15)
    return soft, (list(u) if 0 < len(u) <= 15 else None)


def encode_group(frames, force=None):
    """frames: list of RGBA PIL images (already downscaled). returns (fmt, palette555 list, [bytes per frame], [(w,h,tw,th)])"""
    arrs = [np.asarray(f, np.uint8) for f in frames]
    allpx = np.concatenate([a.reshape(-1, 4) for a in arrs]) if arrs else np.zeros((0, 4), np.uint8)
    a = allpx[:, 3]
    vis = allpx[a >= 24]
    q15 = (vis[:, 0] >> 3).astype(np.int32) | ((vis[:, 1] >> 3).astype(np.int32) << 5) | ((vis[:, 2] >> 3).astype(np.int32) << 10)
    uniq = np.unique(q15)
    soft = np.count_nonzero((a > 16) & (a < 240)) > 0
    nun = len(uniq)
    if force is not None:
        fmt = force
    elif nun <= 8:
        fmt = FMT_A5I3
    elif nun <= 32:
        fmt = FMT_A3I5
    elif soft and np.count_nonzero((a > 16) & (a < 240)) > 0.25 * max(1, np.count_nonzero(a > 16)):
        fmt = FMT_A3I5
    elif nun <= 15:
        fmt = FMT_4BPP
    else:
        fmt = FMT_8BPP
    maxcol = {FMT_A5I3: 8, FMT_A3I5: 32, FMT_4BPP: 15, FMT_8BPP: 255}[fmt]
    if nun <= maxcol:
        pal = [((int(c) & 31) << 3, ((int(c) >> 5) & 31) << 3, ((int(c) >> 10) & 31) << 3) for c in uniq]
        exact = {int(c): i for i, c in enumerate(uniq)}
    else:
        # quantize (subsample for speed)
        src = vis[:, :3]
        if len(src) > 60000:
            idx = np.linspace(0, len(src) - 1, 60000).astype(np.int64)
            src = src[idx]
        pal = quantize_colors(src, maxcol)
        exact = None
    if not pal:
        pal = [(0, 0, 0)]
    base = 1 if fmt in (FMT_4BPP, FMT_8BPP) else 0
    pal555 = ([0] if base else []) + [c555(*c) for c in pal]
    datas, dims = [], []
    for arr in arrs:
        h, w = arr.shape[:2]
        tw, th = pow2(w), pow2(h)
        px = arr.reshape(-1, 4)
        if exact is not None:
            k = (px[:, 0] >> 3).astype(np.int32) | ((px[:, 1] >> 3).astype(np.int32) << 5) | ((px[:, 2] >> 3).astype(np.int32) << 10)
            lut = np.zeros(32768, np.int32)
            for c, i in exact.items():
                lut[c] = i
            ind = lut[k]
            # pixels whose colour isn't in the table (only possible when alpha < 24): map nearest
            miss = np.ones(len(k), bool)
            miss[:] = False
        else:
            ind = nearest_index(px[:, :3], pal)
        al = px[:, 3].astype(np.int32)
        if fmt == FMT_A5I3:
            v = ((al * 31 + 127) // 255) << 3 | ind
            v[al < 8] = 0
        elif fmt == FMT_A3I5:
            v = ((al * 7 + 127) // 255) << 5 | ind
            v[al < 18] = 0
        else:
            v = ind + 1
            v[al < 128] = 0
        img = np.zeros((th, tw), np.uint8)
        img[:h, :w] = v.reshape(h, w).astype(np.uint8)
        if fmt == FMT_4BPP:
            lo = img[:, 0::2]
            hi = img[:, 1::2]
            b = (lo | (hi << 4)).astype(np.uint8).tobytes()
        else:
            b = img.tobytes()
        datas.append(b)
        dims.append((w, h, tw, th))
    return fmt, pal555, datas, dims


def encode_direct(im):
    arr = np.asarray(im, np.uint8)
    h, w = arr.shape[:2]
    tw, th = pow2(w), pow2(h)
    v = (arr[:, :, 0] >> 3).astype(np.uint16) | ((arr[:, :, 1] >> 3).astype(np.uint16) << 5) | ((arr[:, :, 2] >> 3).astype(np.uint16) << 10)
    v[arr[:, :, 3] >= 128] |= 0x8000
    v[arr[:, :, 3] < 128] = 0
    img = np.zeros((th, tw), np.uint16)
    img[:h, :w] = v
    return img.astype('<u2').tobytes(), (w, h, tw, th)


# ---------------------------------------------------------------------------
# sprites
# ---------------------------------------------------------------------------
def build_masks(s, ims):
    w, h = s['width'], s['height']
    ck = s['colkind']
    l, r, t, b = s['bbox_left'], s['bbox_right'], s['bbox_top'], s['bbox_bottom']
    if ck == 1 or w <= 0 or h <= 0:
        return 1, b''
    stride = (w + 7) >> 3
    yy, xx = np.mgrid[0:h, 0:w]
    inbox = (xx >= l) & (xx <= r) & (yy >= t) & (yy <= b)
    if ck == 2:
        cx, cy = (l + r) / 2.0, (t + b) / 2.0
        rx, ry = max(0.5, (r - l + 1) / 2.0), max(0.5, (b - t + 1) / 2.0)
        shape = (((xx + 0.5 - cx - 0.5) / rx) ** 2 + ((yy + 0.5 - cy - 0.5) / ry) ** 2) <= 1.0
        masks = [shape & inbox]
    elif ck == 3:
        cx, cy = (l + r) / 2.0, (t + b) / 2.0
        rx, ry = max(0.5, (r - l + 1) / 2.0), max(0.5, (b - t + 1) / 2.0)
        shape = (np.abs(xx - cx) / rx + np.abs(yy - cy) / ry) <= 1.0
        masks = [shape & inbox]
    else:
        alphas = [np.asarray(im, np.uint8)[:, :, 3] > 0 for im in ims]
        if s['sepmasks']:
            masks = [a & inbox for a in alphas]
        else:
            u = np.zeros((h, w), bool)
            for a in alphas:
                u |= a
            masks = [u & inbox]
    full = all(m[t:b + 1, l:r + 1].all() for m in masks if b >= t and r >= l)
    if full and not s['sepmasks']:
        return 1, b''
    out = bytearray()
    for m in masks:
        pad = np.zeros((h, stride * 8), bool)
        pad[:, :w] = m
        bits = np.packbits(pad.reshape(h, stride, 8)[:, :, ::-1], axis=2).reshape(h, stride)
        out += bits.tobytes()
    return 0, bytes(out)


def fix_sheet_frames(paths, ims, w, h):
    """v0.5 #10: a frame whose source image is bigger than the sprite (sprWeapons_4.png is a 256x256 sheet with the
    bat, pipe, crowbar, knife, ...) used to be cropped to its top-left w x h = several weapons on the floor. Keep only
    the first item (reading order) and centre it where the other frames have their content."""
    import scipy.ndimage as ndi
    sizes = []
    for pth in paths:
        try:
            sizes.append(Image.open(pth).size)
        except Exception:
            sizes.append((w, h))
    bad = [i for i, sz in enumerate(sizes) if sz[0] > w or sz[1] > h]
    if not bad:
        return ims
    cs = []
    for i, im in enumerate(ims):
        if i in bad:
            continue
        bb = im.getchannel('A').getbbox()
        if bb:
            cs.append(((bb[0] + bb[2]) / 2.0, (bb[1] + bb[3]) / 2.0))
    cx = float(np.median([c[0] for c in cs])) if cs else w / 2.0
    cy = float(np.median([c[1] for c in cs])) if cs else h / 2.0
    out = list(ims)
    for i in bad:
        full = Image.open(paths[i]).convert('RGBA')
        a = np.asarray(full)[:, :, 3] > 0
        lab, n = ndi.label(ndi.binary_dilation(a, iterations=2), structure=np.ones((3, 3)))   # parts 1-3 px apart = one item
        lab[~a] = 0
        if n == 0:
            continue
        objs = ndi.find_objects(lab)
        top = min(sl[0].start for sl in objs)
        cand = [k for k, sl in enumerate(objs) if sl[0].start <= top + 4]
        k = min(cand, key=lambda k: objs[k][1].start)
        sl = objs[k]
        piece = np.asarray(full).copy()
        piece[lab != k + 1] = 0
        crop = Image.fromarray(piece[sl[0], sl[1]], 'RGBA')
        c = Image.new('RGBA', (w, h), (0, 0, 0, 0))
        c.paste(crop, (int(round(cx - crop.size[0] / 2.0)), int(round(cy - crop.size[1] / 2.0))))
        out[i] = c
        print('fixed sheet frame', paths[i], 'item', crop.size, flush=True)
    return out


def process_sprite(args):
    s, srcdir = args
    w, h = s['width'], s['height']
    paths = [os.path.join(srcdir, 'sprites', f) for f in s['frames']]
    ims = [load_rgba(pth, w, h) for pth in paths]
    if w > 0 and h > 0:
        ims = fix_sheet_frames(paths, ims, w, h)
    if not ims:
        ims = [Image.new('RGBA', (max(1, w), max(1, h)), (0, 0, 0, 0))]
    if w <= 0 or h <= 0:
        w, h = ims[0].size
        s = dict(s, width=w, height=h)
    ts = choose_ts(w, h)
    small = [downscale(im, ts) for im in ims]
    soft, spal = src_stats(ims)
    if soft:
        fmt, pal, datas, dims = encode_group(small)
    else:
        fmt, pal, datas, dims = encode_binary(small, spal)
    # mip at the menu/GUI stretch scale (only when it really is smaller than the main copy)
    mip = None
    if min(w, h) > 6 and ts * 0.85 > MIP_QX:
        msmall = [downscale(im, MIP_QX, MIP_QY) for im in ims]
        if soft:
            mfmt, mpal, mdatas, mdims = encode_group(msmall)
        else:
            mfmt, mpal, mdatas, mdims = encode_binary(msmall, spal)
        mip = (mfmt, mpal, mdatas, mdims)
    maskfull, mask = build_masks(s, ims)
    return dict(name=s['name'], w=w, h=h, ts=ts, fmt=fmt, pal=pal, datas=datas, dims=dims, mip=mip,
                maskfull=maskfull, mask=mask, nframes=len(s['frames']))


# ---------------------------------------------------------------------------
# writer
# ---------------------------------------------------------------------------
class Pak:
    def __init__(self):
        self.buf = bytearray(b'\0' * 52)
        self.dedup = {}

    def align(self, a=4):
        while len(self.buf) % a:
            self.buf.append(0)

    def add(self, data, align=4, dedup=False):
        if dedup:
            k = hashlib.sha1(data).digest()
            if k in self.dedup:
                return self.dedup[k]
        self.align(align)
        off = len(self.buf)
        self.buf += data
        if dedup:
            self.dedup[k] = off
        return off

    def frame(self, fmt, dims, pal_off, npal, data):
        w, h, tw, th = dims
        # v0.5: bounding box of the non-transparent texels (inclusive, 0..255): quads are trimmed to it at draw time
        # (DS 3D fill-rate: e.g. a 60x60 weapon frame holds a 31x11 weapon)
        if fmt == FMT_4BPP:
            b = np.frombuffer(data, np.uint8)
            a = np.stack([b & 15, b >> 4], 1).reshape(th, tw) != 0
        elif fmt == FMT_8BPP:
            a = np.frombuffer(data, np.uint8).reshape(th, tw) != 0
        elif fmt == FMT_A3I5:
            a = (np.frombuffer(data, np.uint8).reshape(th, tw) >> 5) != 0
        elif fmt == FMT_A5I3:
            a = (np.frombuffer(data, np.uint8).reshape(th, tw) >> 3) != 0
        else:
            a = (np.frombuffer(data, '<u2').reshape(th, tw) & 0x8000) != 0
        ys, xs = np.nonzero(a)
        if len(xs):
            bb = (min(255, int(xs.min())), min(255, int(ys.min())), min(255, int(xs.max())), min(255, int(ys.max())))
        else:
            bb = (1, 1, 0, 0)
        comp = 0
        if len(data) >= 128:
            c = lz77(data)
            if c and len(c) < len(data) * 0.9:
                data = c; comp = 1
        doff = self.add(data, 8, dedup=True)
        return struct.pack('<4B2H2H3I4B', fmt, log2i(tw), log2i(th), comp, w, h, npal, 0, pal_off, doff, len(data), *bb)


def main():
    proj = pickle.load(open(sys.argv[1], 'rb'))
    sym = pickle.load(open(sys.argv[2], 'rb'))
    srcdir = sys.argv[3]
    out = sys.argv[4]
    jobs = 2
    if '--jobs' in sys.argv:
        jobs = int(sys.argv[sys.argv.index('--jobs') + 1])
    only = None
    if '--only' in sys.argv:
        only = set(sys.argv[sys.argv.index('--only') + 1].split(','))
    pk = Pak()

    # ---------------- sprites
    spr_names = proj.sprite_order
    assert [n for n, _ in sorted(sym['spr_index'].items(), key=lambda x: x[1])] == list(spr_names)
    tasks = [(proj.sprites[n], srcdir) for n in spr_names]
    if only:
        tasks = [t for t in tasks if t[0]['name'] in only]
    results = {}
    with Pool(jobs) as pool:
        for i, r in enumerate(pool.imap(process_sprite, tasks, chunksize=4)):
            results[r['name']] = r
            if i % 100 == 0:
                print('sprites', i, '/', len(tasks), flush=True)
    sprite_recs = []
    stats = {}
    for n in spr_names:
        s = proj.sprites[n]
        r = results.get(n)
        if r is None:
            sprite_recs.append(struct.pack('<9h4B2B3I', 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 128, 0, 0, 0, 0, 0))
            continue
        stats[r['fmt']] = stats.get(r['fmt'], 0) + 1
        pal_off = pk.add(struct.pack('<%dH' % len(r['pal']), *r['pal']), 4, dedup=True)
        frames = b''.join(pk.frame(r['fmt'], d, pal_off, len(r['pal']), dat) for d, dat in zip(r['dims'], r['datas']))
        mqx = mqy = 0
        if r['mip'] is not None:
            mfmt, mpal, mdatas, mdims = r['mip']
            mpal_off = pk.add(struct.pack('<%dH' % len(mpal), *mpal), 4, dedup=True)
            frames += b''.join(pk.frame(mfmt, d, mpal_off, len(mpal), dat) for d, dat in zip(mdims, mdatas))
            mqx, mqy = MIP_QX, MIP_QY
            stats['mip'] = stats.get('mip', 0) + 1
        frames_off = pk.add(frames)
        mask_off = pk.add(r['mask']) if r['mask'] else 0
        sprite_recs.append(struct.pack('<9h4B2B3I', r['w'], r['h'], s['xorig'], s['yorig'], r['nframes'],
                                       s['bbox_left'], s['bbox_top'], s['bbox_right'], s['bbox_bottom'],
                                       s['colkind'], 1 if s['sepmasks'] else 0, r['maskfull'], r['ts'], mqx, mqy,
                                       frames_off, mask_off, len(r['mask'])))
    sprites_off = pk.add(b''.join(sprite_recs))
    print('sprite formats', stats)

    # ---------------- backgrounds
    bg_recs = []
    for n in proj.bg_order:
        b = proj.backgrounds[n]
        im = load_rgba(os.path.join(srcdir, 'background', b['data']), 0, 0)
        w, h = im.size
        ts = choose_ts(w, h) if max(w, h) <= MAX_TEX else 128
        small = downscale(im, ts)
        if max(small.size) > 1024:
            small = small.resize((min(1024, small.size[0]), min(1024, small.size[1])))
        fmt, pal, datas, dims = encode_group([small], force=FMT_8BPP)
        pal_off = pk.add(struct.pack('<%dH' % len(pal), *pal))
        fr_off = pk.add(pk.frame(fmt, dims[0], pal_off, len(pal), datas[0]))
        arr = np.asarray(im, np.uint8)
        v = (arr[:, :, 0] >> 3).astype(np.uint16) | ((arr[:, :, 1] >> 3).astype(np.uint16) << 5) | ((arr[:, :, 2] >> 3).astype(np.uint16) << 10)
        v[arr[:, :, 3] >= 128] |= 0x8000
        v[arr[:, :, 3] < 128] = 0
        rgb_off = pk.add(v.astype('<u2').tobytes())
        bg_recs.append(struct.pack('<2h4B2I', w, h, ts, 0, 0, 0, fr_off, rgb_off))
    bgs_off = pk.add(b''.join(bg_recs))

    # ---------------- fonts
    font_recs = []
    for n in proj.font_order:
        f = proj.fonts[n]
        im = load_rgba(os.path.join(srcdir, 'fonts', f['image'] or (n + '.png')), 0, 0)
        w, h = im.size
        # main atlas at native scale (world text, max 1024 texels), mip at the menu/GUI stretch scale: both
        # thresholded (crisp, white, 4bpp) so the DS samples them ~1:1 wherever text is drawn
        ts = 128
        while max(w, h) * ts / 128.0 > 1024:
            ts -= 1

        def font_frame(tsx, tsy):
            small = downscale(im, tsx, tsy)
            arr = np.array(small, np.uint8)
            on = arr[:, :, 3] >= 96
            arr[:, :, :3] = 255
            arr[:, :, 3] = np.where(on, 255, 0)
            fmt, pal, datas, dims = encode_binary([Image.fromarray(arr, 'RGBA')], [0x7FFF])
            pal_off = pk.add(struct.pack('<%dH' % len(pal), *pal))
            return pk.add(pk.frame(fmt, dims[0], pal_off, len(pal), datas[0]))
        fr_off = font_frame(ts, ts)
        # v0.6 content: the mip is UNIFORM (glyph shapes kept; the old 68x91 mip squashed every glyph). AA (TTF)
        # fonts: 91/128 = the GUI's vertical stretch. Pixel fonts (no AA / pixel-designed faces) are never
        # resampled: their "mip" is the native 1:1 atlas (drawn at whole-pixel multiples by the runtime).
        pixel_font = f.get('aa', '3') == '0' or any(k in (f.get('fontname') or '') for k in ('Lunchtime', 'Lilliput', 'Secrets'))
        fq = 128 if pixel_font else MIP_QY
        mip_off = font_frame(fq, fq)
        gl = sorted(f['glyphs'], key=lambda g: g['character'])
        gdata = b''.join(struct.pack('<8h', g['character'], g['x'], g['y'], g['w'], g['h'], g['shift'], g['offset'], 0) for g in gl)
        g_off = pk.add(gdata)
        first = gl[0]['character'] if gl else 32
        last = gl[-1]['character'] if gl else 32
        size = int(float(f['size'] or 12))
        font_recs.append(struct.pack('<4h2I4BI', first, last, len(gl), size, g_off, fr_off, ts, fq, fq, 0, mip_off))
    fonts_off = pk.add(b''.join(font_recs))

    # ---------------- sounds
    # v0.6 audio: resample with soxr (np.interp aliased the 44.1k sources), peak-normalise to SFX_PEAK (-0.5 dBFS,
    # boost <= +12 dB), and give very peaky SFX (crest > 15 dB: menu blips, lock, swing...) up to +4 dB more through a
    # lookahead limiter at SFX_PEAK. The runtime plays each SFX on an L/R channel pair (plat_nds.c SFX_SIDE_VOL).
    SFX_PEAK, SFX_MAX_BOOST, SFX_CREST, SFX_LIM_DB = 0.944, 4.0, 15.0, 4.0   # -0.5 dBFS (sample peak is what the DS mixer sees)
    import subprocess

    def sfx_ff(x, fr, af):
        r = subprocess.run(['ffmpeg', '-v', 'error', '-f', 'f32le', '-ar', str(fr), '-ac', '1', '-i', '-', '-af', af,
                            '-f', 'f32le', '-acodec', 'pcm_f32le', '-'], input=x.astype('<f4').tobytes(),
                           check=True, stdout=subprocess.PIPE).stdout
        return np.frombuffer(r, '<f4').astype(np.float32)

    def sfx_level(a, fr):
        """a: float mono (-1..1) at fr -> float mono at SND_RATE, levelled"""
        pk_src = float(np.abs(a).max()) if len(a) else 0.0   # gain from the source peak: band-limiting a clipped
        if fr != SND_RATE:                                     # source overshoots (Gibbs) -> limiter, not a gain cut
            try:
                a = sfx_ff(a, fr, 'aresample=%d:resampler=soxr:precision=28' % SND_RATE)
            except Exception as e:   # no ffmpeg: linear interpolation (old path)
                print('sound: ffmpeg resample failed (%s), using np.interp' % e)
                n2 = int(len(a) * SND_RATE / fr)
                a = np.interp(np.linspace(0, len(a) - 1, n2), np.arange(len(a)), a).astype(np.float32)
        pk_ = float(np.abs(a).max()) if len(a) else 0.0
        if pk_ < 0.002 or pk_src < 0.002:
            return a
        w = SND_RATE // 10
        e = np.convolve(a * a, np.ones(w) / w, 'valid') if len(a) > w else np.array([np.mean(a * a)])
        crest = 20 * math.log10(min(pk_, pk_src) / math.sqrt(float(e.max()) + 1e-12))
        g = min(SFX_PEAK / pk_src, SFX_MAX_BOOST)
        extra = min(max(crest - SFX_CREST, 0.0), SFX_LIM_DB)
        if extra > 0:
            g *= 10 ** (extra / 20.0)
        if g * pk_ > SFX_PEAK * 1.001:
            try:
                pad = np.zeros(SND_RATE // 10, np.float32)
                y = sfx_ff(np.concatenate([a * g, pad]), SND_RATE,
                           'alimiter=limit=%g:attack=2:release=60:level=false:latency=true' % SFX_PEAK)[:len(a)]
                if len(y) == len(a):
                    return y
            except Exception as e:
                print('sound: ffmpeg limiter failed (%s)' % e)
            g = SFX_PEAK / pk_
        return a * g

    snd_recs = []
    for n in proj.sound_order:
        s = proj.sounds[n]
        path = os.path.join(srcdir, 'sound', 'audio', s['file'] or (n + '.wav'))
        pcm = b''
        rate = SND_RATE
        try:
            wv = wave.open(path)
            ch, sw, fr, nf = wv.getnchannels(), wv.getsampwidth(), wv.getframerate(), wv.getnframes()
            raw = wv.readframes(nf)
            if sw == 2:
                a = np.frombuffer(raw, '<i2').astype(np.float32)
            elif sw == 1:
                a = (np.frombuffer(raw, np.uint8).astype(np.float32) - 128) * 256
            else:
                a = np.frombuffer(raw, '<i4').astype(np.float32) / 65536
            a = sfx_level(a.reshape(-1, ch).mean(1) / 32768.0, fr) * 32767.0
            pcm = ima_adpcm(np.clip(np.round(a), -32768, 32767).astype(np.int16))
        except Exception as e:
            print('sound fail', n, e)
        off = pk.add(pcm) if pcm else 0
        snd_recs.append(struct.pack('<3I4Bf', off, len(pcm), rate, 4, 0, 0, 0, float(s['volume'])))
    sounds_off = pk.add(b''.join(snd_recs))

    # ---------------- rooms
    obj_index = sym['obj_index']
    bg_index = sym['bg_index']
    room_recs = []

    def fl(d, k, dv=0.0):
        try:
            return float(d.get(k, dv))
        except Exception:
            return dv

    for rn in proj.room_order:
        r = proj.rooms[rn]
        insts = b''
        for ins in r['instances']:
            on = ins.get('objName')
            oi = obj_index.get(on, -1)
            col = int(ins.get('colour', '4294967295')) & 0xFFFFFFFF
            insts += struct.pack('<i5fIi', oi, fl(ins, 'x'), fl(ins, 'y'), fl(ins, 'scaleX', 1), fl(ins, 'scaleY', 1),
                                 fl(ins, 'rotation'), col, 0)
        tiles = b''
        for t in r['tiles']:
            bi = bg_index.get(t.get('bgName'), -1)
            tiles += struct.pack('<hh2f4hi2fi', bi, 0, fl(t, 'x'), fl(t, 'y'), int(fl(t, 'w')), int(fl(t, 'h')),
                                 int(fl(t, 'xo')), int(fl(t, 'yo')), int(fl(t, 'depth')), fl(t, 'scaleX', 1), fl(t, 'scaleY', 1),
                                 int(fl(t, 'id')))
        inst_off = pk.add(insts) if insts else 0
        tile_off = pk.add(tiles) if tiles else 0
        views = b''
        for i in range(8):
            v = r['views'][i] if i < len(r['views']) else {}
            vobj = obj_index.get(v.get('objName'), -1)
            views += struct.pack('<B3x12fi', 1 if v.get('visible', '0') != '0' else 0,
                                 fl(v, 'xview'), fl(v, 'yview'), fl(v, 'wview', 640), fl(v, 'hview', 480),
                                 fl(v, 'xport'), fl(v, 'yport'), fl(v, 'wport', 640), fl(v, 'hport', 480),
                                 fl(v, 'hborder', 32), fl(v, 'vborder', 32), fl(v, 'hspeed', -1), fl(v, 'vspeed', -1), vobj)
        room_recs.append(struct.pack('<7i', r['width'], r['height'], r['speed'], 1 if r['persistent'] else 0,
                                     r['colour'], 1 if r['showcolour'] else 0, 1 if r['enableViews'] else 0)
                         + views + struct.pack('<2i2I', len(r['instances']), len(r['tiles']), inst_off, tile_off))
    rooms_off = pk.add(b''.join(room_recs))

    hdr = struct.pack('<4sI10If', b'HMDS', 1, len(spr_names), sprites_off, len(proj.bg_order), bgs_off,
                      len(proj.room_order), rooms_off, len(proj.font_order), fonts_off,
                      len(proj.sound_order), sounds_off, RENDER_SCALE)
    pk.buf[0:52] = hdr
    open(out, 'wb').write(pk.buf)
    print('wrote', out, len(pk.buf) // 1024, 'KB')


if __name__ == '__main__':
    main()
