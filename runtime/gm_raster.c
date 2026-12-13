/* gm_raster.c - software rasterizer (surfaces, DS software frames, PC backend) */
#include "gm_draw.h"
#include "gm_spk.h"
#include "gm_mem.h"

/* ------------------------------------------------------------ texture data cache (RAM) */
typedef struct { uint32_t off; uint32_t size; void* data; uint32_t last; } CacheEnt;
static CacheEnt* tcache;
static int tcache_n;
#define TCACHE_N tcache_n
static uint32_t tcache_bytes, tcache_clock, tc_gen;   /* tc_gen: bumped whenever a cached block is freed (pointer reuse) */
/* v2.3 OOM: the budget is no longer a constant. gm_perf_mem.c measures the free heap between rooms and calls
   gm_tcache_set_budget(); these figures are only the starting point / ceiling. */
#if defined(HM_LOWMEM)
#define TCACHE_BUDGET0 (320u * 1024u)
#elif defined(__NDS__) || defined(HM_DSMEM)
#define TCACHE_BUDGET0 (3584u * 1024u)   /* v1.0 perf: was 6 MB (session RAM ~13.4 MB by ch4); preload ~1.4 MB fits */
#elif defined(__3DS__)
#define TCACHE_BUDGET0 (7u * 1024u * 1024u)   /* 3DS (64 MB app, Old 3DS): decoded pak frames; the GPU textures live in linear memory */
#else
#define TCACHE_BUDGET0 (64u * 1024u * 1024u)
#endif
static uint32_t tcache_budget = TCACHE_BUDGET0;
#define TCACHE_BUDGET tcache_budget
static void tcache_init(void) {
    if (tcache) return;
    int low = gm_is_lowmem();
    if (low && tcache_budget > 128u * 1024u) tcache_budget = 128u * 1024u;
    tcache_n = low ? 256 : 1024;
    tcache = (CacheEnt*)calloc((size_t)tcache_n, sizeof(CacheEnt));
    if (!tcache) { tcache_n = 0; gm_oom_note(256 * sizeof(CacheEnt)); }
}
void gm_tcache_set_budget(uint32_t b) { uint32_t mn = gm_is_lowmem() ? (32u * 1024u) : (64u * 1024u); if (b < mn) b = mn; tcache_budget = b; }
uint32_t gm_tcache_budget(void) { return tcache_budget; }
/* Free LRU entries until at most `bytes` are resident. Safe between frames only (callers hold TexSrc pointers
   into these blocks during a frame): gm_mem_tick() / gm_mem_room_switch() are the call sites. */
void gm_tcache_shrink_to(uint32_t bytes) {
    while (tcache_bytes > bytes) {
        int lru = -1;
        for (int i = 0; i < TCACHE_N; i++) if (tcache[i].data && (lru < 0 || tcache[i].last < tcache[lru].last)) lru = i;
        if (lru < 0) break;
        free(tcache[lru].data); tc_gen++; tcache_bytes -= tcache[lru].size; tcache[lru].data = NULL;
    }
}

/* v0.7 perf: O(1) hit path. Every software-rastered textured op (bottom-screen glyphs, sprites) looked its texture
   (+ palette) up by a linear scan of the 512 entries = ~8 KB of cache-missing loads per lookup on the DSi
   (measured ~1.2 ms per 64x16 HUD tile, most of it in these scans). A direct-mapped hint table remembers the
   slot of each key; misses still take the full scan (LRU eviction unchanged). */
#define TC_HINT_N 2048
static int16_t tc_hint[TC_HINT_N];
static inline unsigned tc_hidx(uint32_t key) { return ((key >> 2) ^ (key >> 13) ^ (key >> 31)) & (TC_HINT_N - 1); }
static inline void* tc_hint_get(uint32_t key) {
    if (!tcache) return NULL;
    int s = tc_hint[tc_hidx(key)] - 1;
    if (s >= 0 && s < tcache_n && tcache[s].data && tcache[s].off == key) { tcache[s].last = ++tcache_clock; return tcache[s].data; }
    return NULL;
}
static inline void tc_hint_set(uint32_t key, int slot) { tc_hint[tc_hidx(key)] = (int16_t)(slot + 1); }
uint32_t gm_tcache_used(void) { return tcache_bytes; }

void* gm_tex_data(uint32_t off, uint32_t size) {
    tcache_init();
    if (!tcache) return NULL;
    { void* h = tc_hint_get(off); if (h) return h; }
    tcache_clock++;
    int freeslot = -1, lru = -1;
    for (int i = 0; i < TCACHE_N; i++) {
        if (tcache[i].data && tcache[i].off == off) { tcache[i].last = tcache_clock; tc_hint_set(off, i); return tcache[i].data; }
        if (!tcache[i].data) { if (freeslot < 0) freeslot = i; }
        else if (lru < 0 || tcache[i].last < tcache[lru].last) lru = i;
    }
    while ((tcache_bytes + size > TCACHE_BUDGET || freeslot < 0) && lru >= 0) {
        free(tcache[lru].data); tc_gen++; tcache_bytes -= tcache[lru].size;
        tcache[lru].data = NULL;
        if (freeslot < 0) freeslot = lru;
        lru = -1;
        for (int i = 0; i < TCACHE_N; i++) if (tcache[i].data && (lru < 0 || tcache[i].last < tcache[lru].last)) lru = i;
        if (tcache_bytes + size <= TCACHE_BUDGET && freeslot >= 0) break;
    }
    if (freeslot < 0) return NULL;
    void* d = pak_load(off, size);
    if (!d) { gm_oom_note(size); return NULL; }   /* v2.3 OOM */
    tcache[freeslot].off = off; tcache[freeslot].size = size; tcache[freeslot].data = d; tcache[freeslot].last = tcache_clock;
    tcache_bytes += size; tc_hint_set(off, freeslot);
    return d;
}

/* LZ77 type 0x10 decoder */
static void lz77_decode(const uint8_t* src, uint8_t* dst, uint32_t outn) {
    uint32_t o = 0; src += 4;
    while (o < outn) {
        uint8_t flags = *src++;
        for (int b = 0; b < 8 && o < outn; b++) {
            if (flags & (0x80 >> b)) {
                int l = (src[0] >> 4) + 3, d = (((src[0] & 15) << 8) | src[1]) + 1; src += 2;
                for (int k = 0; k < l && o < outn; k++, o++) dst[o] = dst[o - d];
            } else dst[o++] = *src++;
        }
    }
}

const void* gm_frame_data(const PakFrame* fr) {
    if (!fr) return NULL;
    tcache_init();
    if (!tcache) return NULL;
    if (!fr->comp) return gm_tex_data(fr->data_off, fr->data_size);
    uint32_t raw = frame_raw_size(fr);
    /* reuse the main cache with a tagged key: store decompressed under off|0x80000000 */
    uint32_t key = fr->data_off | 0x80000000u;
    { void* h = tc_hint_get(key); if (h) return h; }
    tcache_clock++;
    int freeslot = -1, lru = -1;
    for (int i = 0; i < TCACHE_N; i++) {
        if (tcache[i].data && tcache[i].off == key) { tcache[i].last = tcache_clock; tc_hint_set(key, i); return tcache[i].data; }
        if (!tcache[i].data) { if (freeslot < 0) freeslot = i; }
        else if (lru < 0 || tcache[i].last < tcache[lru].last) lru = i;
    }
    while ((tcache_bytes + raw > TCACHE_BUDGET || freeslot < 0) && lru >= 0) {
        free(tcache[lru].data); tc_gen++; tcache_bytes -= tcache[lru].size; tcache[lru].data = NULL;
        if (freeslot < 0) freeslot = lru;
        lru = -1;
        for (int i = 0; i < TCACHE_N; i++) if (tcache[i].data && (lru < 0 || tcache[i].last < tcache[lru].last)) lru = i;
        if (tcache_bytes + raw <= TCACHE_BUDGET && freeslot >= 0) break;
    }
    if (freeslot < 0) return NULL;
    uint32_t spk0 = SPK_T();
    uint8_t* comp = (uint8_t*)pak_load(fr->data_off, fr->data_size);
    if (!comp) return NULL;
    uint8_t* d = (uint8_t*)malloc(raw);
    if (!d) { gm_oom_note(raw); free(comp); return NULL; }   /* v2.3 OOM: arms the cache release */
    lz77_decode(comp, d, raw);
    free(comp);
    SPK_ADD(SPK_LZ_N, 1); SPK_ADD(SPK_LZ_B, raw); SPK_ADD(SPK_LZ_T, SPK_T() - spk0);
    tcache[freeslot].off = key; tcache[freeslot].size = raw; tcache[freeslot].data = d; tcache[freeslot].last = tcache_clock;
    tcache_bytes += raw; tc_hint_set(key, freeslot);
    return d;
}

/* radial gradient texture (64x64, alpha = distance; allocated on demand — unused on NDS hardware) */
static uint8_t* radial_a;
static uint16_t* radial_c;
static int radial_ok;
static int radial_init(void) {
    if (radial_ok) return 1;
    radial_a = (uint8_t*)malloc(64 * 64);
    radial_c = (uint16_t*)malloc(64 * 64 * 2);
    if (!radial_a || !radial_c) { free(radial_a); free(radial_c); radial_a = NULL; radial_c = NULL; return 0; }
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
        float dx = (x + 0.5f - 32) / 32.0f, dy = (y + 0.5f - 32) / 32.0f;
        float d = sqrtf(dx * dx + dy * dy);
        radial_a[y * 64 + x] = d >= 1.0f ? 255 : (uint8_t)(d * 254);
        radial_c[y * 64 + x] = 0x7FFF;
    }
    radial_ok = 1;
    return 1;
}

extern PakFrame* bg_frame(int bg);
extern PakFrame* font_frame(int f);
extern PakFrame* font_frame_mip(int f, int mip);
extern int gm_dynspr_src(int id, int img, TexSrc* s);

static int frame_src(const PakFrame* fr, TexSrc* s) {
    if (!fr) return 0;
    memset(s, 0, sizeof *s);
    s->fmt = fr->fmt; s->tw = 1 << fr->tw_log; s->th = 1 << fr->th_log; s->w = fr->w; s->h = fr->h;
    s->data = (const uint8_t*)gm_frame_data(fr);
    if (!s->data) return 0;
    if (fr->npal) { s->pal = (const uint16_t*)gm_tex_data(fr->pal_off, fr->npal * 2); if (!s->pal) return 0; s->npal = fr->npal; }
    return 1;
}

int tex_get_src(TexRef t, TexSrc* s) {
    switch (t.kind) {
    case TEX_SPRITE: return frame_src(spr_frame_mip(t.id, t.img, t.pad), s);
    case TEX_BG: return frame_src(bg_frame(t.id), s);
    case TEX_FONT: return frame_src(font_frame_mip(t.id, t.pad), s);
    case TEX_SURFACE: {
        if (t.id < 0 || t.id >= GM_MAX_SURF || !gm_surf[t.id].exists) return 0;
        gm_surface_flatten(t.id);
        memset(s, 0, sizeof *s);
        s->spx = gm_surf[t.id].px; s->sa = gm_surf[t.id].a; s->w = s->tw = gm_surf[t.id].w; s->h = s->th = gm_surf[t.id].h;
        return 1;
    }
    case TEX_RADIAL:
        if (!radial_init()) return 0;
        memset(s, 0, sizeof *s);
        s->spx = radial_c; s->sa = radial_a; s->w = s->tw = 64; s->h = s->th = 64;
        return 1;
    case TEX_DYNSPR: return gm_dynspr_src(t.id, t.img, s);
#ifdef __3DS__
    case 15: { extern int plat3ds_tex_src(int id, TexSrc* s); return plat3ds_tex_src(t.id, s); }   /* 3ds/plat_3ds.c: HUD images */
#endif
    }
    return 0;
}

/* ------------------------------------------------------------ pixel blending */
static inline void put_px(RTarget* t, int idx, int r, int g, int b, int a, int blend) {
    /* r,g,b 0..31, a 0..256 */
    uint16_t d = t->px[idx];
    int dr = d & 31, dg = (d >> 5) & 31, db = (d >> 10) & 31;
    switch (blend) {
    case BLEND_ADD:
        dr += (r * a) >> 8; dg += (g * a) >> 8; db += (b * a) >> 8;
        if (dr > 31) dr = 31; if (dg > 31) dg = 31; if (db > 31) db = 31;
        break;
    case BLEND_SUB:
        dr = (dr * (256 - ((r * a) >> 5))) >> 8; dg = (dg * (256 - ((g * a) >> 5))) >> 8; db = (db * (256 - ((b * a) >> 5))) >> 8;
        if (dr < 0) dr = 0; if (dg < 0) dg = 0; if (db < 0) db = 0;
        break;
    case BLEND_MAX:
        dr = (r * a + dr * (256 - (r << 3))) >> 8; dg = (g * a + dg * (256 - (g << 3))) >> 8; db = (b * a + db * (256 - (b << 3))) >> 8;
        if (dr > 31) dr = 31; if (dg > 31) dg = 31; if (db > 31) db = 31;
        if (dr < 0) dr = 0; if (dg < 0) dg = 0; if (db < 0) db = 0;
        break;
    default:
        dr = (r * a + dr * (256 - a)) >> 8; dg = (g * a + dg * (256 - a)) >> 8; db = (b * a + db * (256 - a)) >> 8;
        if (t->a) { int da = t->a[idx]; da = a - (a >> 8) + ((da * (256 - a)) >> 8); if (da > 255) da = 255; t->a[idx] = (uint8_t)da; }
    }
    t->px[idx] = (uint16_t)(dr | (dg << 5) | (db << 10) | 0x8000);
}

static inline int col_r(int32_t c) { return (c & 0xFF); }
static inline int col_g(int32_t c) { return (c >> 8) & 0xFF; }
static inline int col_b(int32_t c) { return (c >> 16) & 0xFF; }

/* bilinear colour (GM order BGR ints) with s,t in 0..255 -> r,g,b 0..255 */
static inline void bilerp_col(const int32_t* c, int ss, int tq, int* r, int* g, int* b) {
    int t0r = col_r(c[0]) + (((col_r(c[1]) - col_r(c[0])) * ss) >> 8);
    int t0g = col_g(c[0]) + (((col_g(c[1]) - col_g(c[0])) * ss) >> 8);
    int t0b = col_b(c[0]) + (((col_b(c[1]) - col_b(c[0])) * ss) >> 8);
    int b0r = col_r(c[3]) + (((col_r(c[2]) - col_r(c[3])) * ss) >> 8);
    int b0g = col_g(c[3]) + (((col_g(c[2]) - col_g(c[3])) * ss) >> 8);
    int b0b = col_b(c[3]) + (((col_b(c[2]) - col_b(c[3])) * ss) >> 8);
    *r = t0r + (((b0r - t0r) * tq) >> 8); *g = t0g + (((b0g - t0g) * tq) >> 8); *b = t0b + (((b0b - t0b) * tq) >> 8);
}

/* ------------------------------------------------------------ quad rasterization (parallelogram) */
#define FNZR(f) ((((union { float f_; uint32_t u_; }){ .f_ = (f) }).u_ & 0x7FFFFFFFu) != 0)
#ifdef __NDS__
#define HOT_CODE __attribute__((section(".itcm"), long_call, target("arm")))
#else
#define HOT_CODE
#endif
long gm_raster_px_surf, gm_raster_px_screen, gm_raster_ops;
/* v0.6 perf: paletted texture (fmt 0/1) drawn with one uniform colour = per-entry tinted palette, computed
   with exactly the per-pixel formula of the generic loops (r * (c + c>>7)) >> 8 per channel. Entry 0 is
   transparent. Returns 0 when the texture is not eligible. */
static uint16_t tint_pal[256];
static int tint_build(const TexSrc* src, const DrawOp* op, int white) {
    if (!src || src->spx || !src->pal || (src->fmt != 0 && src->fmt != 1)) return 0;
    int n = src->fmt == 0 ? 16 : 256;
    if (src->npal > 0 && src->npal < n) n = src->npal;
    /* v1.5 render: consecutive glyphs / sprites of one palette and colour (HUD text) reuse the previous table */
    { static const uint16_t* m_pal; static int32_t m_col; static int m_n, m_white, m_fmt; static uint32_t m_gen;
      int32_t c0 = op->col[0] & 0xFFFFFF;
      if (m_pal == src->pal && m_col == c0 && m_n == n && m_white == white && m_fmt == src->fmt && m_gen == tc_gen) return 1;
      m_gen = tc_gen; m_pal = src->pal; m_col = c0; m_n = n; m_white = white; m_fmt = src->fmt; }
    int cr = op->col[0] & 255, cg = (op->col[0] >> 8) & 255, cb = (op->col[0] >> 16) & 255;
    int cr8 = cr + (cr >> 7), cg8 = cg + (cg >> 7), cb8 = cb + (cb >> 7);
    for (int k = 0; k < n; k++) {
        uint16_t c = src->pal[k];
        int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        if (!white) { r = (r * cr8) >> 8; g = (g * cg8) >> 8; b = (b * cb8) >> 8; }
        tint_pal[k] = (uint16_t)(r | (g << 5) | (b << 10) | 0x8000);
    }
    for (int k = n; k < (src->fmt == 0 ? 16 : 256); k++) tint_pal[k] = 0x8000;
    return 1;
}
static inline void tint_put(uint16_t* row, int x, uint16_t c, int a) {
    if (a >= 256) { row[x] = c; return; }
    uint16_t d = row[x]; int ia = 256 - a;
    row[x] = (uint16_t)(((((c & 31) * a) + (d & 31) * ia) >> 8) | ((((((c >> 5) & 31) * a) + ((d >> 5) & 31) * ia) >> 8) << 5) |
                        ((((((c >> 10) & 31) * a) + ((d >> 10) & 31) * ia) >> 8) << 10) | 0x8000);
}
#ifndef FBITS
#define FBITS(f) (((union { float f_; uint32_t u_; }){ .f_ = (f) }).u_)
#endif
/* v1.0 perf: integral float -> int (exact; 0 if f has a fractional part or |f| >= 2^20) */
static inline int f_int(float f, int* out) {
    union { float f; uint32_t u; } v; v.f = f;
    uint32_t a = v.u & 0x7FFFFFFFu;
    if (!a) { *out = 0; return 1; }
    int e = (int)(a >> 23) - 127;
    if (e < 0 || e > 19) return 0;
    uint32_t m = (a & 0x7FFFFFu) | 0x800000u;
    if (m & ((1u << (23 - e)) - 1)) return 0;
    int r = (int)(m >> (23 - e));
    *out = (v.u >> 31) ? -r : r;
    return 1;
}
/* v1.0 perf: bottom-screen glyphs / HUD sprites = axis-aligned quads on whole pixels sampling whole texels at 1:1
   or exactly 2x (pixel text). The generic setup spends ~25 soft-float ops + a division per quad; here everything is
   integer. Texel indices are the same as the float path (sample points sit at texel centres / quarters, never on a
   texel boundary, so the float path's rounding of 1/det cannot change them). Uniform colour only. */
static int raster_axis_int(RTarget* t, const DrawOp* op, const TexSrc* src, int ix0, int iy0, int ix1, int iy1) {
    int x0, y0, x1, y3, ua, ub, va, vb, k;
    if (!f_int(op->v[0].x, &x0) || !f_int(op->v[0].y, &y0) || !f_int(op->v[1].x, &x1) || !f_int(op->v[3].y, &y3)) return 0;
    if (FBITS(op->v[1].y) != FBITS(op->v[0].y) || FBITS(op->v[2].x) != FBITS(op->v[1].x) || FBITS(op->v[2].y) != FBITS(op->v[3].y) ||
        FBITS(op->v[3].x) != FBITS(op->v[0].x)) return 0;
    if (!f_int(op->v[0].u, &ua) || !f_int(op->v[1].u, &ub) || !f_int(op->v[0].v, &va) || !f_int(op->v[3].v, &vb)) return 0;
    if (FBITS(op->v[3].u) != FBITS(op->v[0].u) || FBITS(op->v[1].v) != FBITS(op->v[0].v)) return 0;
    int ex = x1 - x0, fy = y3 - y0, dus = ub - ua, dvt = vb - va;
    if (ex <= 0 || fy <= 0) return 0;
    int kx = dus == ex ? 0 : (2 * dus == ex ? 1 : -1), ky = dvt == fy ? 0 : (2 * dvt == fy ? 1 : -1);
    if (kx < 0 || ky < 0) return 0;
    (void)k;
    int32_t alpha256;
    if (FBITS(op->alpha) == 0x3F800000u) alpha256 = 256;
    else { alpha256 = (int)(op->alpha * 256.0f); if (alpha256 > 256) alpha256 = 256; }
    if (alpha256 <= 0 && op->blend == BLEND_NORMAL) return 1;
    int nb = op->blend;
    int white = (op->col[0] & 0xFFFFFF) == 0xFFFFFF;
    int cr = col_r(op->col[0]), cg = col_g(op->col[0]), cb = col_b(op->col[0]);
    int cr8 = cr + (cr >> 7), cg8 = cg + (cg >> 7), cb8 = cb + (cb >> 7);
    /* u at pixel centre ix0 + 0.5: ua + (ix0 - x0 + 0.5) * dus / ex, in 16.16 */
    int32_t duu = kx ? 32768 : 65536, dvv = ky ? 32768 : 65536;
    int32_t uu0 = (ua << 16) + (ix0 - x0) * duu + (duu >> 1);
    int32_t vv = (va << 16) + (iy0 - y0) * dvv + (dvv >> 1);
    int pal_fast = (src->fmt == 0 || src->fmt == 1) && !src->spx && src->pal;
    if (pal_fast && nb == BLEND_NORMAL && !(white && alpha256 >= 256) && tint_build(src, op, white)) {
        int a = alpha256;
        for (int py = iy0; py < iy1; py++, vv += dvv) {
            int tv = vv >> 16;
            if ((unsigned)tv >= (unsigned)src->h) continue;
            uint16_t* row = t->px + py * t->w;
            int32_t u = uu0;
            if (src->fmt == 0) {
                const uint8_t* line = src->data + ((tv * src->tw) >> 1);
                for (int x = ix0; x < ix1; x++, u += duu) {
                    int tu = u >> 16; if ((unsigned)tu >= (unsigned)src->w) continue;
                    int kk = (tu & 1) ? (line[tu >> 1] >> 4) : (line[tu >> 1] & 15);
                    if (kk) tint_put(row, x, tint_pal[kk], a);
                }
            } else {
                const uint8_t* line = src->data + tv * src->tw;
                for (int x = ix0; x < ix1; x++, u += duu) {
                    int tu = u >> 16; if ((unsigned)tu >= (unsigned)src->w) continue;
                    int kk = line[tu];
                    if (kk) tint_put(row, x, tint_pal[kk], a);
                }
            }
        }
        return 1;
    }
    for (int py = iy0; py < iy1; py++, vv += dvv) {
        int tv = vv >> 16;
        if ((unsigned)tv >= (unsigned)src->h) continue;
        int idx = py * t->w + ix0;
        uint16_t* row = t->px + py * t->w;
        int32_t u = uu0;
        if (pal_fast && white && nb == BLEND_NORMAL && alpha256 >= 256) {
            const uint8_t* line = src->data + (src->fmt == 0 ? (tv * src->tw) >> 1 : tv * src->tw);
            for (int x = ix0; x < ix1; x++, u += duu) {
                int tu = u >> 16; if ((unsigned)tu >= (unsigned)src->w) continue;
                int kk = src->fmt == 0 ? ((tu & 1) ? (line[tu >> 1] >> 4) : (line[tu >> 1] & 15)) : line[tu];
                if (kk) row[x] = src->pal[kk] | 0x8000;
            }
            continue;
        }
        for (int x = ix0; x < ix1; x++, idx++, u += duu) {
            uint16_t c; uint8_t ta;
            tex_fetch(src, u >> 16, tv, &c, &ta);
            if (!ta) continue;
            int a = (ta * alpha256) >> 8; if (ta == 255) a = alpha256;
            int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
            if (!white) { r = (r * cr8) >> 8; g = (g * cg8) >> 8; b = (b * cb8) >> 8; }
            if (nb == BLEND_NORMAL && a >= 256) row[x] = (uint16_t)(r | (g << 5) | (b << 10) | 0x8000);
            else put_px(t, idx, r, g, b, a, nb);
        }
    }
    return 1;
}
HOT_CODE static void raster_quad(RTarget* t, const DrawOp* op, const TexSrc* src) {
    float x0 = op->v[0].x, y0 = op->v[0].y;
    /* bounds + clip first (integer compares on the float keys), the float setup only for visible quads */
    int32_t kminx = FKEY(x0), kmaxx = kminx, kminy = FKEY(y0), kmaxy = kminy; int iminx = 0, imaxx = 0, iminy = 0, imaxy = 0;
    for (int i = 1; i < 4; i++) {
        int32_t kx = FKEY(op->v[i].x), ky = FKEY(op->v[i].y);
        if (kx < kminx) { kminx = kx; iminx = i; } if (kx > kmaxx) { kmaxx = kx; imaxx = i; }
        if (ky < kminy) { kminy = ky; iminy = i; } if (ky > kmaxy) { kmaxy = ky; imaxy = i; }
    }
    int ix0 = gm_ifloor(op->v[iminx].x), iy0 = gm_ifloor(op->v[iminy].y);
    int ix1 = -gm_ifloor(-op->v[imaxx].x), iy1 = -gm_ifloor(-op->v[imaxy].y);
    if (ix0 < t->clip_l) ix0 = t->clip_l; if (iy0 < t->clip_t) iy0 = t->clip_t;
    if (ix1 > t->clip_r) ix1 = t->clip_r; if (iy1 > t->clip_b) iy1 = t->clip_b;
    if (ix0 >= ix1 || iy0 >= iy1) return;
#ifndef HM_NO_RASTINT
    if (src && !op->fog && !t->a && op->tex.kind != TEX_RADIAL && op->col[0] == op->col[1] && op->col[1] == op->col[2] &&
        op->col[2] == op->col[3] && raster_axis_int(t, op, src, ix0, iy0, ix1, iy1)) {
#ifndef __NDS__
        { long npx = (long)(ix1 - ix0) * (iy1 - iy0); if (t->w == 256 && t->h == 192) gm_raster_px_screen += npx; else gm_raster_px_surf += npx; gm_raster_ops++; }
#endif
        return;
    }
#endif
    float ex = op->v[1].x - x0, ey = op->v[1].y - y0;   /* s axis */
    float fx = op->v[3].x - x0, fy = op->v[3].y - y0;   /* t axis */
    float det = ex * fy - ey * fx;
    if (det > -1e-6f && det < 1e-6f) return;
    float id = 1.0f / det;
    /* s = ( (px-x0)*fy - (py-y0)*fx ) * id ; t = ( (py-y0)*ex - (px-x0)*ey ) * id */
#ifndef __NDS__
    { long npx = (long)(ix1 - ix0) * (iy1 - iy0); if (t->w == 256 && t->h == 192 && !t->a) gm_raster_px_screen += npx; else gm_raster_px_surf += npx; gm_raster_ops++; }
#endif
    /* fixed point 16.16 */
    const int FP = 65536;
    float dsdx = fy * id, dsdy = -fx * id, dtdx = -ey * id, dtdy = ex * id;
    float u0 = op->v[0].u, v0 = op->v[0].v;
    float du_s = op->v[1].u - u0, dv_s = op->v[1].v - v0, du_t = op->v[3].u - u0, dv_t = op->v[3].v - v0;
    int alpha256 = (int)(op->alpha * 256.0f); if (alpha256 > 256) alpha256 = 256; if (alpha256 <= 0 && op->blend == BLEND_NORMAL) return;
    int uni = (op->col[0] == op->col[1] && op->col[1] == op->col[2] && op->col[2] == op->col[3]);
    int fog = op->fog;
    int fr = col_r(op->fogcol) >> 3, fg = col_g(op->fogcol) >> 3, fb = col_b(op->fogcol) >> 3;
    int cr = col_r(op->col[0]), cg = col_g(op->col[0]), cb = col_b(op->col[0]);
    int white = uni && (op->col[0] & 0xFFFFFF) == 0xFFFFFF;
    int cr8 = cr + (cr >> 7), cg8 = cg + (cg >> 7), cb8 = cb + (cb >> 7);
    int radial = op->tex.kind == TEX_RADIAL;
    int copaque = !src && op->blend == BLEND_NORMAL && alpha256 >= 256 && !t->a;
    /* v0.5: axis-aligned, unrotated quads (GUI rectangles, glyphs, unrotated sprites: almost everything on the
       bottom screen) use dedicated loops without the per-pixel inside tests: the generic loop costs ~36 cycles per
       pixel for a plain fill (a 256x48 bar took 3.4 ms on the DSi) */
    if (FKEY(op->v[0].y) == FKEY(op->v[1].y) && FKEY(op->v[1].x) == FKEY(op->v[2].x) && FKEY(op->v[2].y) == FKEY(op->v[3].y) &&
        FKEY(op->v[3].x) == FKEY(op->v[0].x) && !radial && !fog && !t->a && (!src || (!FNZR(du_t) && !FNZR(dv_s)))) {
        /* column/row of the first pixel centre in s/t (0..1, 16.16), per-pixel / per-row steps */
        float pyc = iy0 + 0.5f - y0, pxc = ix0 + 0.5f - x0;
        int32_t s0 = (int32_t)(pxc * dsdx * FP), t0 = (int32_t)(pyc * dtdy * FP);
        int32_t dsx = (int32_t)(dsdx * FP), dty2 = (int32_t)(dtdy * FP);
        int nb = op->blend;
        if (!src) {
            int a = alpha256;
            int hgrad = op->col[0] != op->col[1] || op->col[3] != op->col[2];
            for (int py = iy0, tq = t0; py < iy1; py++, tq += dty2) {
                int tt8 = tq >> 8; if (tt8 < 0) tt8 = 0; if (tt8 > 256) tt8 = 256;
                uint16_t* row = t->px + py * t->w;
                /* colours at the left / right edge of this row */
                int lr = col_r(op->col[0]) + (((col_r(op->col[3]) - col_r(op->col[0])) * tt8) >> 8);
                int lg = col_g(op->col[0]) + (((col_g(op->col[3]) - col_g(op->col[0])) * tt8) >> 8);
                int lb = col_b(op->col[0]) + (((col_b(op->col[3]) - col_b(op->col[0])) * tt8) >> 8);
                if (!hgrad) {
                    int r = lr >> 3, g = lg >> 3, b = lb >> 3;
                    if (nb == BLEND_NORMAL && a >= 256) {
                        uint16_t c = (uint16_t)(r | (g << 5) | (b << 10) | 0x8000);
                        int x = ix0;
                        if ((x & 1) && x < ix1) row[x++] = c;
                        uint32_t c2 = c | ((uint32_t)c << 16);
                        for (; x + 1 < ix1; x += 2) *(uint32_t*)(row + x) = c2;
                        if (x < ix1) row[x] = c;
                    } else if (nb == BLEND_NORMAL) {
                        int ra = r * a, ga = g * a, ba = b * a, ia = 256 - a;
                        for (int x = ix0; x < ix1; x++) { uint16_t d = row[x];
                            row[x] = (uint16_t)(((ra + (d & 31) * ia) >> 8) | (((ga + ((d >> 5) & 31) * ia) >> 8) << 5) | (((ba + ((d >> 10) & 31) * ia) >> 8) << 10) | 0x8000); }
                    } else if (nb == BLEND_SUB && !t->a) {
                        /* v0.7 perf: subtract with a per-row constant factor (same formula as put_px); black
                           destination pixels (most of the HUD) stay black and are skipped */
                        int kr = 256 - ((r * a) >> 5), kg = 256 - ((g * a) >> 5), kb = 256 - ((b * a) >> 5);
                        if (kr < 0) kr = 0; if (kg < 0) kg = 0; if (kb < 0) kb = 0;
                        for (int x = ix0; x < ix1; x++) { uint16_t d = row[x]; if (!(d & 0x7FFF)) { row[x] = d | 0x8000; continue; }
                            row[x] = (uint16_t)((((d & 31) * kr) >> 8) | (((((d >> 5) & 31) * kg) >> 8) << 5) | (((((d >> 10) & 31) * kb) >> 8) << 10) | 0x8000); }
                    } else {
                        int idx = py * t->w + ix0;
                        for (int x = ix0; x < ix1; x++, idx++) put_px(t, idx, r, g, b, a, nb);
                    }
                } else {
                    int rr = col_r(op->col[1]) + (((col_r(op->col[2]) - col_r(op->col[1])) * tt8) >> 8);
                    int rg = col_g(op->col[1]) + (((col_g(op->col[2]) - col_g(op->col[1])) * tt8) >> 8);
                    int rb = col_b(op->col[1]) + (((col_b(op->col[2]) - col_b(op->col[1])) * tt8) >> 8);
                    /* colour in 8.16 stepped per pixel */
                    int32_t cr_ = (lr << 16) + (int32_t)(((int64_t)(rr - lr) * s0) >> 0), cg_ = (lg << 16) + (int32_t)((int64_t)(rg - lg) * s0), cb_ = (lb << 16) + (int32_t)((int64_t)(rb - lb) * s0);
                    int32_t dr_ = (rr - lr) * dsx, dg_ = (rg - lg) * dsx, db_ = (rb - lb) * dsx;
                    int idx = py * t->w + ix0;
                    for (int x = ix0; x < ix1; x++, idx++, cr_ += dr_, cg_ += dg_, cb_ += db_) {
                        int r = (cr_ >> 19) & 31, g = (cg_ >> 19) & 31, b = (cb_ >> 19) & 31;
                        if (nb == BLEND_NORMAL && a >= 256) row[x] = (uint16_t)(r | (g << 5) | (b << 10) | 0x8000);
                        else if (nb == BLEND_SUB && !(row[x] & 0x7FFF)) row[x] |= 0x8000;   /* v0.7 perf: black - x = black */
                        else put_px(t, idx, r, g, b, a, nb);
                    }
                }
            }
            return;
        }
        /* textured: u stepped per pixel, v per row */
        int32_t uu0 = (int32_t)((u0 + (pxc * dsdx) * du_s) * FP), duu = (int32_t)(dsdx * du_s * FP);
        int32_t vv = (int32_t)((v0 + (pyc * dtdy) * dv_t) * FP), dvv = (int32_t)(dtdy * dv_t * FP);
        int pal_fast = (src->fmt == 0 || src->fmt == 1) && !src->spx && src->pal;
        /* v0.6 perf: tinted / translucent paletted quads (coloured glyphs, shadows, cross-fades) */
        if (pal_fast && uni && nb == BLEND_NORMAL && !(white && alpha256 >= 256) && tint_build(src, op, white)) {
            int a = alpha256;
            for (int py = iy0; py < iy1; py++, vv += dvv) {
                int tv = vv >> 16;
                if ((unsigned)tv >= (unsigned)src->h) continue;
                uint16_t* row = t->px + py * t->w;
                int32_t u = uu0;
                if (src->fmt == 0) {
                    const uint8_t* line = src->data + ((tv * src->tw) >> 1);
                    for (int x = ix0; x < ix1; x++, u += duu) {
                        int tu = u >> 16; if ((unsigned)tu >= (unsigned)src->w) continue;
                        int k = (tu & 1) ? (line[tu >> 1] >> 4) : (line[tu >> 1] & 15);
                        if (k) tint_put(row, x, tint_pal[k], a);
                    }
                } else {
                    const uint8_t* line = src->data + tv * src->tw;
                    for (int x = ix0; x < ix1; x++, u += duu) {
                        int tu = u >> 16; if ((unsigned)tu >= (unsigned)src->w) continue;
                        int k = line[tu];
                        if (k) tint_put(row, x, tint_pal[k], a);
                    }
                }
            }
            return;
        }
        for (int py = iy0, tq = t0; py < iy1; py++, tq += dty2, vv += dvv) {
            int tv = vv >> 16;
            if ((unsigned)tv >= (unsigned)src->h) continue;
            int idx = py * t->w + ix0;
            uint16_t* row = t->px + py * t->w;
            int32_t u = uu0, ss = s0;
            if (pal_fast && white && nb == BLEND_NORMAL && alpha256 >= 256) {
                const uint8_t* line = src->data + (src->fmt == 0 ? (tv * src->tw) >> 1 : tv * src->tw);
                for (int x = ix0; x < ix1; x++, u += duu) {
                    int tu = u >> 16; if ((unsigned)tu >= (unsigned)src->w) continue;
                    int k = src->fmt == 0 ? ((tu & 1) ? (line[tu >> 1] >> 4) : (line[tu >> 1] & 15)) : line[tu];
                    if (k) row[x] = src->pal[k] | 0x8000;
                }
                continue;
            }
            int tt8 = tq >> 8;
            for (int x = ix0; x < ix1; x++, idx++, u += duu, ss += dsx) {
                uint16_t c; uint8_t ta;
                tex_fetch(src, u >> 16, tv, &c, &ta);
                if (!ta) continue;
                int a = (ta * alpha256) >> 8; if (ta == 255) a = alpha256;
                int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
                if (!white) {
                    if (uni) { r = (r * cr8) >> 8; g = (g * cg8) >> 8; b = (b * cb8) >> 8; }
                    else { int ccr, ccg, ccb; bilerp_col(op->col, ss >> 8, tt8, &ccr, &ccg, &ccb); r = (r * ccr) >> 8; g = (g * ccg) >> 8; b = (b * ccb) >> 8; }
                }
                if (nb == BLEND_NORMAL && a >= 256) row[x] = (uint16_t)(r | (g << 5) | (b << 10) | 0x8000);
                else put_px(t, idx, r, g, b, a, nb);
            }
        }
        return;
    }
    /* all per-row start values stepped in 16.16 fixed point (no soft-float work per row) */
    float pyc0 = iy0 + 0.5f - y0, pxc0 = ix0 + 0.5f - x0;
    float sf0 = pxc0 * dsdx + pyc0 * dsdy, tf0 = pxc0 * dtdx + pyc0 * dtdy;
    int32_t s_r = (int32_t)(sf0 * FP), t_r = (int32_t)(tf0 * FP);
    int32_t ds_ = (int32_t)(dsdx * FP), dt_ = (int32_t)(dtdx * FP);
    int32_t dsy = (int32_t)(dsdy * FP), dty = (int32_t)(dtdy * FP);
    int32_t u_r = (int32_t)((u0 + sf0 * du_s + tf0 * du_t) * FP), v_r = (int32_t)((v0 + sf0 * dv_s + tf0 * dv_t) * FP);
    int32_t du = (int32_t)((dsdx * du_s + dtdx * du_t) * FP), dv = (int32_t)((dsdx * dv_s + dtdx * dv_t) * FP);
    int32_t duy = (int32_t)((dsdy * du_s + dtdy * du_t) * FP), dvy = (int32_t)((dsdy * dv_s + dtdy * dv_t) * FP);
    /* v0.6 perf: rotated paletted sprites with one colour (bottom-screen portraits, phone line): tinted palette */
    if (src && !radial && !fog && uni && op->blend == BLEND_NORMAL && !t->a && tint_build(src, op, white)) {
        int a = alpha256, f4 = src->fmt == 0;
        for (int py = iy0; py < iy1; py++, s_r += dsy, t_r += dty, u_r += duy, v_r += dvy) {
            int32_t s = s_r, tt = t_r, u = u_r, v = v_r;
            uint16_t* row = t->px + py * t->w;
            int inside = 0;
            for (int px = ix0; px < ix1; px++, s += ds_, tt += dt_, u += du, v += dv) {
                if ((uint32_t)s >= (uint32_t)FP || (uint32_t)tt >= (uint32_t)FP) { if (inside) break; continue; }   /* convex */
                inside = 1;
                int tu = u >> 16, tv = v >> 16;
                if ((unsigned)tu >= (unsigned)src->w || (unsigned)tv >= (unsigned)src->h) continue;
                int k = f4 ? ((tu & 1) ? (src->data[(tv * src->tw + tu) >> 1] >> 4) : (src->data[(tv * src->tw + tu) >> 1] & 15)) : src->data[tv * src->tw + tu];
                if (k) tint_put(row, px, tint_pal[k], a);
            }
        }
        return;
    }
    for (int py = iy0; py < iy1; py++, s_r += dsy, t_r += dty, u_r += duy, v_r += dvy) {
        int32_t s = s_r, tt = t_r, u = u_r, v = v_r;
        int idx = py * t->w + ix0;
        int inside = 0;
        for (int px = ix0; px < ix1; px++, s += ds_, tt += dt_, u += du, v += dv, idx++) {
            if ((uint32_t)s >= (uint32_t)FP || (uint32_t)tt >= (uint32_t)FP) { if (inside) break; continue; }   /* convex */
            inside = 1;
            int r, g, b, a;
            if (src) {
                uint16_t c; uint8_t ta;
                tex_fetch(src, u >> 16, v >> 16, &c, &ta);
                if (!ta) continue;
                if (radial) {
                    /* radial: color interpolated center->edge by texel alpha; 255 = outside */
                    int k = ta;
                    if (k == 255) continue;
                    int rr = (col_r(op->col[0]) * (256 - k) + col_r(op->col[1]) * k) >> 8;
                    int gg = (col_g(op->col[0]) * (256 - k) + col_g(op->col[1]) * k) >> 8;
                    int bb = (col_b(op->col[0]) * (256 - k) + col_b(op->col[1]) * k) >> 8;
                    put_px(t, idx, rr >> 3, gg >> 3, bb >> 3, alpha256, op->blend);
                    continue;
                }
                a = (ta * alpha256) >> 8; if (ta == 255) a = alpha256;
                if (fog) { r = fr; g = fg; b = fb; }
                else {
                    r = c & 31; g = (c >> 5) & 31; b = (c >> 10) & 31;
                    if (!white) {
                        if (uni) { r = (r * cr8) >> 8; g = (g * cg8) >> 8; b = (b * cb8) >> 8; }
                        else {
                            int ccr, ccg, ccb; bilerp_col(op->col, s >> 8, tt >> 8, &ccr, &ccg, &ccb);
                            r = (r * ccr) >> 8; g = (g * ccg) >> 8; b = (b * ccb) >> 8;
                        }
                    }
                }
            } else {
                a = alpha256;
                if (uni) { r = cr >> 3; g = cg >> 3; b = cb >> 3; }
                else {
                    int ccr, ccg, ccb; bilerp_col(op->col, s >> 8, tt >> 8, &ccr, &ccg, &ccb);
                    r = ccr >> 3; g = ccg >> 3; b = ccb >> 3;
                }
                if (copaque) { t->px[idx] = (uint16_t)(r | (g << 5) | (b << 10) | 0x8000); continue; }
            }
            put_px(t, idx, r, g, b, a, op->blend);
        }
    }
}

HOT_CODE static void raster_tri(RTarget* t, const DrawOp* op) {
    float x0 = op->v[0].x, y0 = op->v[0].y, x1 = op->v[1].x, y1 = op->v[1].y, x2 = op->v[2].x, y2 = op->v[2].y;
    float det = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (det > -1e-6f && det < 1e-6f) return;
    float id = 1.0f / det;
    float minx = fminf(x0, fminf(x1, x2)), maxx = fmaxf(x0, fmaxf(x1, x2));
    float miny = fminf(y0, fminf(y1, y2)), maxy = fmaxf(y0, fmaxf(y1, y2));
    int ix0 = (int)floorf(minx), ix1 = (int)ceilf(maxx), iy0 = (int)floorf(miny), iy1 = (int)ceilf(maxy);
    if (ix0 < t->clip_l) ix0 = t->clip_l; if (iy0 < t->clip_t) iy0 = t->clip_t;
    if (ix1 > t->clip_r) ix1 = t->clip_r; if (iy1 > t->clip_b) iy1 = t->clip_b;
    if (ix0 >= ix1 || iy0 >= iy1) return;
    int alpha256 = (int)(op->alpha * 256.0f); if (alpha256 > 256) alpha256 = 256;
    if (alpha256 <= 0) return;
    int uni = op->col[0] == op->col[1] && op->col[1] == op->col[2];
    int opaque = op->blend == BLEND_NORMAL && alpha256 >= 256 && !t->a;
    /* barycentrics l1, l2 in 16.16 with per-pixel increments */
    const float FP = 65536.0f;
    float a1x = (y2 - y0) * id, a1y = -(x2 - x0) * id;     /* dl1/dx, dl1/dy */
    float a2x = -(y1 - y0) * id, a2y = (x1 - x0) * id;     /* dl2/dx, dl2/dy */
    int32_t d1x = (int32_t)(a1x * FP), d2x = (int32_t)(a2x * FP);
    int r0 = col_r(op->col[0]), g0 = col_g(op->col[0]), b0 = col_b(op->col[0]);
    int r1 = col_r(op->col[1]) - r0, g1 = col_g(op->col[1]) - g0, b1 = col_b(op->col[1]) - b0;
    int r2 = col_r(op->col[2]) - r0, g2 = col_g(op->col[2]) - g0, b2 = col_b(op->col[2]) - b0;
    float cx0 = ix0 + 0.5f - x0, cy0 = iy0 + 0.5f - y0;
    int32_t l1_r = (int32_t)((cx0 * a1x + cy0 * a1y) * FP), l2_r = (int32_t)((cx0 * a2x + cy0 * a2y) * FP);
    int32_t d1y = (int32_t)(a1y * FP), d2y = (int32_t)(a2y * FP);
    for (int py = iy0; py < iy1; py++, l1_r += d1y, l2_r += d2y) {
        int32_t l1 = l1_r, l2 = l2_r;
        int idx = py * t->w + ix0;
        int inside = 0;
        for (int px = ix0; px < ix1; px++, l1 += d1x, l2 += d2x, idx++) {
            if (l1 < 0 || l2 < 0 || l1 + l2 > 65536) { if (inside) break; continue; }   /* convex: one span per row */
            inside = 1;
            int r, g, b;
            if (uni) { r = r0; g = g0; b = b0; }
            else {
                int s1 = l1 >> 8, s2 = l2 >> 8;
                r = r0 + ((r1 * s1 + r2 * s2) >> 8); g = g0 + ((g1 * s1 + g2 * s2) >> 8); b = b0 + ((b1 * s1 + b2 * s2) >> 8);
            }
            if (opaque) t->px[idx] = (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | 0x8000);
            else put_px(t, idx, r >> 3, g >> 3, b >> 3, alpha256, op->blend);
        }
    }
}

void raster_op(RTarget* t, const DrawOp* op) {
    switch (op->op) {
    case OP_QUAD_TEX: {
        TexSrc src;
        if (!tex_get_src(op->tex, &src)) return;
        raster_quad(t, op, &src);
        break;
    }
    case OP_QUAD_COL: raster_quad(t, op, NULL); break;
    case OP_TRI_COL: raster_tri(t, op); break;
    case OP_CLEAR: {
        uint16_t c = gm_c555(op->col[0]);
        for (int i = 0; i < t->w * t->h; i++) t->px[i] = c;
        if (t->a) memset(t->a, (int)(op->alpha * 255), t->w * t->h);
        break;
    }
    }
}

/* ------------------------------------------------------------ world background blit */
void raster_world(RTarget* t) {
    uint16_t clear = gm_c555(gm_room_showcolour ? gm_room_colour : 0);
    if (!gm_bg_px || !gm_world_xf.valid) return;
    float rs = gm_render_scale;
    /* screen (sx,sy) -> world: inverse of projection (per-axis scale, rotation); bg pixel = world*rs */
    float isx = rs / (gm_world_xf.sx > 0 ? gm_world_xf.sx : gm_world_xf.s), isy = rs / (gm_world_xf.sy > 0 ? gm_world_xf.sy : gm_world_xf.s);
    float c = gm_world_xf.cosa, s = gm_world_xf.sina;
    const int FP = 65536;
    for (int sy = 0; sy < t->h; sy++) {
        float dy = sy + 0.5f - t->h * 0.5f;
        float dx = 0.5f - t->w * 0.5f;
        /* inverse rotation */
        float wx = gm_world_xf.cx * rs + dx * c * isx + dy * s * isy;
        float wy = gm_world_xf.cy * rs - dx * s * isx + dy * c * isy;
        int32_t X = (int32_t)(wx * FP), Y = (int32_t)(wy * FP);
        int32_t dX = (int32_t)(c * isx * FP), dY = (int32_t)(-s * isx * FP);
        uint16_t* row = t->px + sy * t->w;
        for (int sx = 0; sx < t->w; sx++, X += dX, Y += dY) {
            int bx = X >> 16, by = Y >> 16;
            /* LEVELS-B v0.7: outside the room / transparent composite pixels = room colour (was left stale: smeared
               sprites + the previous room's last frame around small rooms in the PC harness / DS software path) */
            if ((unsigned)bx < (unsigned)gm_bg_w && (unsigned)by < (unsigned)gm_bg_h) { uint16_t p = gm_bg_px[by * gm_bg_w + bx]; row[sx] = (p & 0x8000) ? (p & 0x7FFF) : clear; }
            else row[sx] = clear;
        }
    }
}
