/* gm_bg.c - world background composite (tiles + baked gore) and live tile layers */
#include "gm_draw.h"
#include "gm_mem.h"
#if defined(__NDS__) && defined(HM_DEBUGCON)
#include <nds/timers.h>
#define BT() cpuGetTiming()
#else
#define BT() 0u
#endif

uint16_t* gm_bg_px;
int gm_bg_w, gm_bg_h;
extern PakRoomTile* gm_tiles; extern int gm_ntiles; extern uint8_t* gm_tile_deleted;
#define BAKE_DEPTH 1000

static uint16_t** bg_full;   /* full-res RGBA5551 per background (loaded during gm_bg_build, freed after) */
static uint8_t* bg_half;     /* 1 = bg_full[bg] was loaded at 1/2 resolution (DS 4 MB mode) */

static void bg_full_drop(void) {
    if (!bg_full) return;
    for (int i = 0; i < (int)pak_hdr.nbgs; i++) { free(bg_full[i]); bg_full[i] = NULL; if (bg_half) bg_half[i] = 0; }
}

static const uint16_t* bg_full_image(int bg, int* is_half) {
    if (is_half) *is_half = 0;
    if (bg < 0 || bg >= (int)pak_hdr.nbgs) return NULL;
    if (!bg_full) bg_full = (uint16_t**)calloc(pak_hdr.nbgs, sizeof(uint16_t*));
    if (!bg_half) bg_half = (uint8_t*)calloc(pak_hdr.nbgs, 1);
    if (!bg_full) { gm_oom_note((uint32_t)(pak_hdr.nbgs * sizeof(uint16_t*))); return NULL; }   /* v2.3 OOM */
    if (!bg_full[bg] && pak_bgs[bg].rgb_off) {
        int bw = pak_bgs[bg].w, bh = pak_bgs[bg].h;
        uint32_t full_sz = (uint32_t)bw * (uint32_t)bh * 2u;
        if (gm_is_lowmem() && full_sz > 128u * 1024u) {
            /* DS 4 MB mode: read big tileset (e.g. 816x368 = 586 KB) row-by-row into 1/2 res (~146 KB) */
            int hw = (bw + 1) >> 1, hh = (bh + 1) >> 1;
            uint16_t* dst = (uint16_t*)malloc((size_t)hw * (size_t)hh * 2u);
            uint16_t* row = (uint16_t*)malloc((size_t)bw * 2u);
            if (dst && row) {
                for (int y = 0; y < hh; y++) {
                    int sy = y * 2; if (sy >= bh) sy = bh - 1;
                    pak_read(pak_bgs[bg].rgb_off + (uint32_t)sy * (uint32_t)bw * 2u, row, (uint32_t)bw * 2u);
                    uint16_t* out = dst + y * hw;
                    for (int x = 0; x < hw; x++) { int sx = x * 2; out[x] = row[sx < bw ? sx : bw - 1]; }
                }
                free(row);
                bg_full[bg] = dst;
                if (bg_half) bg_half[bg] = 1;
            } else { free(dst); free(row); }
        } else {
            bg_full[bg] = (uint16_t*)pak_load(pak_bgs[bg].rgb_off, full_sz);
            if (bg_half) bg_half[bg] = 0;
        }
    }
    if (is_half && bg_half) *is_half = bg_half[bg];
    return bg_full[bg];
}

static uint16_t* lowmem_bg_buf;   /* DS 4 MB: single reusable 40 KB floor buffer (never fragments heap) */
#define LOWMEM_BG_MAX (40u * 1024u)

void gm_bg_free(void) {
    if (gm_bg_px && gm_bg_px != lowmem_bg_buf) free(gm_bg_px);
    gm_bg_px = NULL; gm_bg_w = gm_bg_h = 0;
}

/* v0.5: composites of persistent rooms (baked blood / corpses) survive leaving the room: pause (rmPause), the
   other floor of a level. Without this the floor was rebuilt from the tiles on return = gore gone after a pause.
   Up to 2 rooms (both floors of the metro), ~2.5MB max. */
#define BG_STASH_N 2
#define BG_STASH_MAX (2600u * 1024u)
typedef struct { uint16_t* px; int w, h, room; uint32_t age; } BgStash;
static BgStash bg_stash[BG_STASH_N];
static int bg_room = -1; static uint32_t bg_stash_clock;
static uint32_t stash_bytes(void) { uint32_t n = 0; for (int i = 0; i < BG_STASH_N; i++) if (bg_stash[i].px) n += (uint32_t)bg_stash[i].w * bg_stash[i].h * 2; return n; }
static void stash_drop(int i) { free(bg_stash[i].px); memset(&bg_stash[i], 0, sizeof bg_stash[i]); bg_stash[i].room = -1; }
/* called by leave_room (gm_rooms.c) */
void gm_bg_leave(int persistent) {
    if (!gm_bg_px || bg_room < 0) return;
    if (gm_is_lowmem()) { gm_bg_free(); bg_room = -1; return; }   /* DS 4 MB: never stash multi-floor composites */
    for (int i = 0; i < BG_STASH_N; i++) if (bg_stash[i].px && bg_stash[i].room == bg_room) stash_drop(i);
    if (!persistent) return;
    uint32_t need = (uint32_t)gm_bg_w * gm_bg_h * 2;
    if (need > BG_STASH_MAX) return;
    int slot = -1;
    for (int i = 0; i < BG_STASH_N; i++) if (!bg_stash[i].px) { slot = i; break; }
    while (slot < 0 || stash_bytes() + need > BG_STASH_MAX) {
        int old = -1;
        for (int i = 0; i < BG_STASH_N; i++) if (bg_stash[i].px && (old < 0 || bg_stash[i].age < bg_stash[old].age)) old = i;
        if (old < 0) break;
        stash_drop(old); if (slot < 0) slot = old;
    }
    if (slot < 0) return;
    bg_stash[slot].px = gm_bg_px; bg_stash[slot].w = gm_bg_w; bg_stash[slot].h = gm_bg_h; bg_stash[slot].room = bg_room;
    bg_stash[slot].age = ++bg_stash_clock;
    gm_bg_px = NULL; gm_bg_w = gm_bg_h = 0; bg_room = -1;
}
/* v0.7 LEVELS-A: forget every stashed composite (called with gm_room_drop_stores when a level / scene is over) */
void gm_bg_drop_stashes(void) { for (int i = 0; i < BG_STASH_N; i++) if (bg_stash[i].px) stash_drop(i); }
static int stash_restore(int W, int H) {
    for (int i = 0; i < BG_STASH_N; i++) {
        BgStash* b = &bg_stash[i];
        if (!b->px || b->room != gm_room) continue;
        if (b->w != W || b->h != H || !gm_room_persistent_flag) { stash_drop(i); return 0; }
        gm_bg_px = b->px; gm_bg_w = b->w; gm_bg_h = b->h; bg_room = gm_room;
        b->px = NULL; b->room = -1;
        return 1;
    }
    return 0;
}

static int tile_cmp_depth(const void* a, const void* b) {
    const PakRoomTile* x = *(const PakRoomTile* const*)a; const PakRoomTile* y = *(const PakRoomTile* const*)b;
    if (x->depth != y->depth) return x->depth > y->depth ? -1 : 1;
    return (x < y) ? -1 : 1;
}

void gm_bg_build(void) {
    gm_bg_free();
    bg_room = -1;
    int W = gm_room_width, H = gm_room_height;
    if (W <= 0 || H <= 0) return;
    int any = 0;
    for (int i = 0; i < gm_ntiles; i++) if (gm_tiles[i].depth >= BAKE_DEPTH) { any = 1; break; }
    float rs = pak_hdr.render_scale > 0.0f ? pak_hdr.render_scale : 1.0f;
    if (gm_is_lowmem()) {
        /* DS 4 MB: scaled floor composite capped <= 64 KB in a reusable pool so every level has a rendered floor */
        rs = 0.5f;
        uint32_t bytes = (uint32_t)((int)(W * rs + 0.5f)) * (uint32_t)((int)(H * rs + 0.5f)) * 2u;
        if (bytes > LOWMEM_BG_MAX) {
            rs *= sqrtf((float)LOWMEM_BG_MAX / (float)bytes);
            if (rs < 0.18f) rs = 0.18f;
        }
        while ((uint32_t)((int)(W * rs + 0.5f)) * (uint32_t)((int)(H * rs + 0.5f)) * 2u > LOWMEM_BG_MAX && rs > 0.15f)
            rs *= 0.95f;
    }
    gm_render_scale = rs;
    if (stash_restore((int)(W * rs + 0.5f), (int)(H * rs + 0.5f))) {
        plat_bg_set(1, gm_room_showcolour ? gm_room_colour : 0);
        plat_bg_invalidate(0, 0, gm_bg_w, gm_bg_h);
        return;
    }
    /* a room with its own floor: older stashes of other rooms stay (other floor of the level) */
    bg_room = gm_room;
    gm_bg_w = (int)(W * rs + 0.5f); gm_bg_h = (int)(H * rs + 0.5f);
    if (gm_bg_w < 1) gm_bg_w = 1; if (gm_bg_h < 1) gm_bg_h = 1;
    if (gm_is_lowmem()) {
        if (!lowmem_bg_buf) {
            lowmem_bg_buf = (uint16_t*)malloc(LOWMEM_BG_MAX);
            if (!lowmem_bg_buf) { extern void gm_mem_trim(void); gm_mem_trim(); lowmem_bg_buf = (uint16_t*)malloc(LOWMEM_BG_MAX); }
        }
        gm_bg_px = lowmem_bg_buf;
    } else {
        gm_bg_px = (uint16_t*)malloc(gm_bg_w * gm_bg_h * 2);
        if (!gm_bg_px) {   /* v1.7: out of RAM = no map at all (3rd floor of a big level): free the other floors' stashes + caches and retry */
            extern void gm_mem_trim(void);
            gm_bg_drop_stashes(); gm_mem_trim();
            gm_bg_px = (uint16_t*)malloc(gm_bg_w * gm_bg_h * 2);
        }
    }
    if (!gm_bg_px) { gm_bg_w = gm_bg_h = 0; return; }
    uint16_t clear = 0;   /* transparent: the gradient backdrop shows through */
    plat_bg_set(1, gm_room_showcolour ? gm_room_colour : 0);
    if (!any) {
        for (int i = 0; i < gm_bg_w * gm_bg_h; i++) gm_bg_px[i] = clear;
        plat_bg_invalidate(0, 0, gm_bg_w, gm_bg_h);
        return;
    }
    /* DS 4 MB direct scaled composite with 8-band tileset streaming (~19 KB peak RAM, works even under tight 4 MB heap) */
    if (gm_is_lowmem()) {
        for (int i = 0; i < gm_bg_w * gm_bg_h; i++) gm_bg_px[i] = clear;
        PakRoomTile** order = (PakRoomTile**)malloc((gm_ntiles ? gm_ntiles : 1) * sizeof(PakRoomTile*));
        if (!order) { gm_oom_note((uint32_t)(gm_ntiles * sizeof(PakRoomTile*))); plat_bg_invalidate(0, 0, gm_bg_w, gm_bg_h); return; }
        int n = 0;
        for (int i = 0; i < gm_ntiles; i++) if (gm_tiles[i].depth >= BAKE_DEPTH && !gm_tile_deleted[i]) order[n++] = &gm_tiles[i];
        qsort(order, n, sizeof(PakRoomTile*), tile_cmp_depth);
        /* Process each referenced background one at a time in <= 32 KB horizontal bands (1/2 res for big tilesets) */
        for (int bg = 0; bg < (int)pak_hdr.nbgs; bg++) {
            int used = 0;
            for (int k = 0; k < n; k++) if (order[k]->bg == bg) { used = 1; break; }
            if (!used || !pak_bgs[bg].rgb_off) continue;
            int bw = pak_bgs[bg].w, bh = pak_bgs[bg].h;
            uint32_t full_sz = (uint32_t)bw * (uint32_t)bh * 2u;
            int half = full_sz > 64u * 1024u;
            int sw_img = half ? ((bw + 1) >> 1) : bw;
            int sh_img = half ? ((bh + 1) >> 1) : bh;
            float sscale = half ? 0.5f : 1.0f;
            int band_h = sh_img;
            while (band_h > 8 && (uint32_t)sw_img * (uint32_t)band_h * 2u > 24u * 1024u) band_h = (band_h + 1) >> 1;
            uint16_t* band = (uint16_t*)malloc((size_t)sw_img * (size_t)band_h * 2u);
            uint16_t* row = half ? (uint16_t*)malloc((size_t)bw * 2u) : NULL;
            if (!band || (half && !row)) { free(band); free(row); continue; }
            for (int by0 = 0; by0 < sh_img; by0 += band_h) {
                int by1 = by0 + band_h; if (by1 > sh_img) by1 = sh_img;
                int bh_cur = by1 - by0;
                if (half) {
                    for (int y = 0; y < bh_cur; y++) {
                        int sy = (by0 + y) * 2; if (sy >= bh) sy = bh - 1;
                        pak_read(pak_bgs[bg].rgb_off + (uint32_t)sy * (uint32_t)bw * 2u, row, (uint32_t)bw * 2u);
                        uint16_t* out = band + y * sw_img;
                        for (int x = 0; x < sw_img; x++) { int sx = x * 2; out[x] = row[sx < bw ? sx : bw - 1]; }
                    }
                } else {
                    pak_read(pak_bgs[bg].rgb_off + (uint32_t)by0 * (uint32_t)bw * 2u, band, (uint32_t)bh_cur * (uint32_t)bw * 2u);
                }
                for (int k = 0; k < n; k++) {
                    const PakRoomTile* t = order[k];
                    if (t->bg != bg) continue;
                    int sy_min = (int)(t->yo * sscale), sy_max = (int)((t->yo + t->h) * sscale + 1.0f);
                    if (sy_max <= by0 || sy_min >= by1) continue;
                    int dx0 = (int)(t->x * rs), dy0 = (int)(t->y * rs);
                    int dw = (int)(t->w * t->xs * rs + 0.5f), dh = (int)(t->h * t->ys * rs + 0.5f);
                    if (dw < 1) dw = 1; if (dh < 1) dh = 1;
                    int32_t stx = (int32_t)((t->w * sscale * 65536.0f) / (float)dw);
                    int32_t sty = (int32_t)((t->h * sscale * 65536.0f) / (float)dh);
                    int32_t ox = (int32_t)(t->xo * sscale * 65536.0f), oy = (int32_t)(t->yo * sscale * 65536.0f);
                    for (int yy = 0; yy < dh; yy++) {
                        int dy = dy0 + yy; if ((unsigned)dy >= (unsigned)gm_bg_h) continue;
                        int sy = (int)((oy + (int64_t)yy * sty) >> 16);
                        if (sy < by0 || sy >= by1) continue;
                        const uint16_t* srow = band + (sy - by0) * sw_img;
                        uint16_t* drow = gm_bg_px + dy * gm_bg_w;
                        for (int xx = 0; xx < dw; xx++) {
                            int dx = dx0 + xx; if ((unsigned)dx >= (unsigned)gm_bg_w) continue;
                            int sx = (int)((ox + (int64_t)xx * stx) >> 16); if ((unsigned)sx >= (unsigned)sw_img) continue;
                            uint16_t p = srow[sx];
                            if (p & 0x8000) drow[dx] = p;
                        }
                    }
                }
            }
            free(band); free(row);
        }
        free(order);
        plat_bg_invalidate(0, 0, gm_bg_w, gm_bg_h);
        return;
    }
    /* full resolution composite (rooms <= 1500x900); at render scale 1 (v0.5) it IS the result */
    int native = gm_bg_w == W && gm_bg_h == H;
    uint16_t* full = native ? gm_bg_px : (uint16_t*)malloc(W * H * 2);
    if (!full) { extern void gm_mem_trim(void); gm_bg_drop_stashes(); gm_mem_trim(); full = (uint16_t*)malloc(W * H * 2); }
    if (!full) { for (int i = 0; i < gm_bg_w * gm_bg_h; i++) gm_bg_px[i] = clear; return; }
    for (int i = 0; i < W * H; i++) full[i] = clear;
    PakRoomTile** order = (PakRoomTile**)malloc((gm_ntiles ? gm_ntiles : 1) * sizeof(PakRoomTile*));
    if (!order) {   /* v2.3 OOM: no tile order = a blank (transparent) floor instead of a wild write */
        gm_oom_note((uint32_t)(gm_ntiles * sizeof(PakRoomTile*)));
        for (int i = 0; i < gm_bg_w * gm_bg_h; i++) gm_bg_px[i] = clear;
        if (!native) free(full);
        plat_bg_invalidate(0, 0, gm_bg_w, gm_bg_h); return;
    }
    int n = 0;
    for (int i = 0; i < gm_ntiles; i++) if (gm_tiles[i].depth >= BAKE_DEPTH && !gm_tile_deleted[i]) order[n++] = &gm_tiles[i];
    qsort(order, n, sizeof(PakRoomTile*), tile_cmp_depth);
    uint32_t bt0 = BT(), bt_load = 0;
    for (int k = 0; k < n; k++) { uint32_t bl0 = BT(); (void)bg_full_image(order[k]->bg, NULL); bt_load += BT() - bl0; }
    for (int k = 0; k < n; k++) {
        const PakRoomTile* t = order[k];
        const uint16_t* img = bg_full_image(t->bg, NULL);
        if (!img) continue;
        int bw = pak_bgs[t->bg].w, bh = pak_bgs[t->bg].h;
        int tx = (int)t->x, ty = (int)t->y;
        int sw = (int)(t->w * t->xs), sh = (int)(t->h * t->ys);
        /* source step per destination pixel in 16.16 (no per-pixel float division) */
        int unit_x = t->xs == 1.0f, unit_y = t->ys == 1.0f;
        int32_t stx = unit_x ? 65536 : (int32_t)(65536.0f / t->xs), sty = unit_y ? 65536 : (int32_t)(65536.0f / t->ys);
        for (int yy = 0; yy < sh; yy++) {
            int dy = ty + yy; if (dy < 0 || dy >= H) continue;
            int sy = t->yo + (unit_y ? yy : (int)(((int64_t)yy * sty) >> 16)); if (sy < 0 || sy >= bh) continue;
            const uint16_t* srow = img + sy * bw;
            uint16_t* drow = full + dy * W;
            for (int xx = 0; xx < sw; xx++) {
                int dx = tx + xx; if (dx < 0 || dx >= W) continue;
                int sx = t->xo + (unit_x ? xx : (int)(((int64_t)xx * stx) >> 16)); if (sx < 0 || sx >= bw) continue;
                uint16_t p = srow[sx];
                if (p & 0x8000) drow[dx] = p;
            }
        }
    }
    free(order);
    bg_full_drop();   /* free raw 586 KB tilesets immediately once floor composite is baked */
    uint32_t bt1 = BT();
    if (native) {
#if defined(__NDS__) && defined(HM_DEBUGCON)
        plat_log("bg %dx%d n%d load%lu blit%lu\n", W, H, n, (unsigned long)(bt_load / 33514), (unsigned long)((bt1 - bt0 - bt_load) / 33514));
#endif
        plat_bg_invalidate(0, 0, gm_bg_w, gm_bg_h);
        return;
    }
    /* box-filter downscale to render scale, integer weights (1/256 px) from per-row/column tables:
       a destination pixel covers at most 3 source pixels per axis (render scale > 0.5) */
    float inv = 1.0f / rs;
    int16_t* cx0 = (int16_t*)malloc(gm_bg_w * sizeof(int16_t)); uint8_t* cn = (uint8_t*)malloc(gm_bg_w); int16_t* cw = (int16_t*)malloc(gm_bg_w * 3 * sizeof(int16_t));
    int16_t* ry0 = (int16_t*)malloc(gm_bg_h * sizeof(int16_t)); uint8_t* rn = (uint8_t*)malloc(gm_bg_h); int16_t* rw = (int16_t*)malloc(gm_bg_h * 3 * sizeof(int16_t));
    if (!cx0 || !cn || !cw || !ry0 || !rn || !rw || inv > 2.99f) {
        free(cx0); free(cn); free(cw); free(ry0); free(rn); free(rw);
        for (int i = 0; i < gm_bg_w * gm_bg_h; i++) gm_bg_px[i] = clear;
        free(full); plat_bg_invalidate(0, 0, gm_bg_w, gm_bg_h); return;
    }
    for (int pass = 0; pass < 2; pass++) {
        int nd = pass ? gm_bg_h : gm_bg_w, ns = pass ? H : W;
        int16_t* o0 = pass ? ry0 : cx0; uint8_t* on = pass ? rn : cn; int16_t* ow = pass ? rw : cw;
        for (int d = 0; d < nd; d++) {
            float f0 = d * inv, f1 = (d + 1) * inv;
            int a = (int)f0, b = (int)ceilf(f1); if (b > ns) b = ns;
            int m = 0;
            for (int sidx = a; sidx < b && m < 3; sidx++) {
                float w = fminf(f1, sidx + 1.0f) - fmaxf(f0, (float)sidx);
                ow[d * 3 + m++] = (int16_t)(w > 0 ? (int)(w * 16.0f + 0.5f) : 0);   /* 1/16 px */
            }
            o0[d] = (int16_t)a; on[d] = (uint8_t)m;
        }
    }
    /* reciprocal table: total weight <= (3*16)^2 */
    static uint32_t* rtab;
    if (!rtab) { rtab = (uint32_t*)malloc(2305 * sizeof(uint32_t)); if (rtab) { rtab[0] = 0; for (int k = 1; k <= 2304; k++) rtab[k] = (65536u + (uint32_t)k / 2) / (uint32_t)k; } }
    for (int y = 0; y < gm_bg_h; y++) {
        int sy0 = ry0[y], nyy = rn[y];
        const int16_t* wyv = rw + y * 3;
        uint16_t* out = gm_bg_px + y * gm_bg_w;
        for (int x = 0; x < gm_bg_w; x++) {
            int sx0 = cx0[x], nxx = cn[x];
            const int16_t* wxv = cw + x * 3;
            int32_t ar = 0, ag = 0, ab = 0, aw = 0, cov = 0;
            for (int j = 0; j < nyy; j++) {
                int wy = wyv[j]; if (wy <= 0) continue;
                const uint16_t* srow = full + (sy0 + j) * W + sx0;
                for (int i = 0; i < nxx; i++) {
                    int wx = wxv[i]; if (wx <= 0) continue;
                    int32_t w = wx * wy;
                    uint16_t p = srow[i];
                    cov += w;
                    if (!(p & 0x8000)) continue;
                    ar += (p & 31) * w; ag += ((p >> 5) & 31) * w; ab += ((p >> 10) & 31) * w; aw += w;
                }
            }
            if (aw <= 0 || 2 * aw < cov) { out[x] = clear; continue; }
            uint32_t rcp = (rtab && aw <= 2304) ? rtab[aw] : 65536u / (uint32_t)aw;   /* 1/aw in 16.16, no division */
            int r = (int)(((uint32_t)ar * rcp + 32768u) >> 16);
            int g = (int)(((uint32_t)ag * rcp + 32768u) >> 16);
            int b = (int)(((uint32_t)ab * rcp + 32768u) >> 16);
            if (r > 31) r = 31; if (g > 31) g = 31; if (b > 31) b = 31;
            out[x] = (uint16_t)(r | (g << 5) | (b << 10) | 0x8000);
        }
    }
    free(cx0); free(cn); free(cw); free(ry0); free(rn); free(rw);
#if defined(__NDS__) && defined(HM_DEBUGCON)
    plat_log("bg %dx%d n%d load%lu blit%lu down%lu\n", W, H, n, (unsigned long)(bt_load / 33514), (unsigned long)((bt1 - bt0 - bt_load) / 33514), (unsigned long)((BT() - bt1) / 33514));
#endif
    free(full);
    plat_bg_invalidate(0, 0, gm_bg_w, gm_bg_h);
}

/* draw a sprite permanently into the world composite (blood, corpses, debris) */
void gm_bg_blit_frame(int spr, int img, float x, float y, float xs, float ys, float rot, int32_t col, float alpha) {
    if (!gm_bg_px || !spr_exists(spr)) return;
    const PakSprite* sp = &pak_sprites[spr];
    if (sp->nframes <= 0) return;
    img %= sp->nframes; if (img < 0) img += sp->nframes;
    float rs = gm_render_scale, ts = sp->tscale_q / 128.0f;
    float a = rot * 0.017453292519943f, c = cosf(a), s = sinf(a);
    float lx[4] = { (float)-sp->xo, (float)(sp->w - sp->xo), (float)(sp->w - sp->xo), (float)-sp->xo };
    float ly[4] = { (float)-sp->yo, (float)-sp->yo, (float)(sp->h - sp->yo), (float)(sp->h - sp->yo) };
    float uu[4] = { 0, (float)sp->w, (float)sp->w, 0 }, vv[4] = { 0, 0, (float)sp->h, (float)sp->h };
    DrawOp op; memset(&op, 0, sizeof op);
    op.op = OP_QUAD_TEX; op.tex.kind = TEX_SPRITE; op.tex.id = (int16_t)spr; op.tex.img = (int16_t)img;
    op.alpha = alpha; op.blend = BLEND_NORMAL;
    float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
    for (int i = 0; i < 4; i++) {
        float px = lx[i] * xs, py = ly[i] * ys;
        op.v[i].x = (x + px * c + py * s) * rs;
        op.v[i].y = (y - px * s + py * c) * rs;
        op.v[i].u = uu[i] * ts; op.v[i].v = vv[i] * ts;
        op.col[i] = col;
        if (op.v[i].x < minx) minx = op.v[i].x; if (op.v[i].x > maxx) maxx = op.v[i].x;
        if (op.v[i].y < miny) miny = op.v[i].y; if (op.v[i].y > maxy) maxy = op.v[i].y;
    }
    RTarget t = { gm_bg_w, gm_bg_h, gm_bg_px, NULL, 0, 0, gm_bg_w, gm_bg_h };
    raster_op(&t, &op);
    int ix = (int)floorf(minx), iy = (int)floorf(miny);
    plat_bg_invalidate(ix, iy, (int)ceilf(maxx) - ix + 1, (int)ceilf(maxy) - iy + 1);
}

/* live tiles (depth < BAKE_DEPTH) drawn between instances.
   Sorted once per room (depth descending); each frame they are consumed in order with frustum culling. */
static PakRoomTile** live; static int nlive, live_room = -1, live_ntiles = -1; static PakRoomTile* live_base;
static int live_pos;
static int live_cmp(const void* a, const void* b) {
    const PakRoomTile* x = *(PakRoomTile* const*)a; const PakRoomTile* y = *(PakRoomTile* const*)b;
    if (x->depth != y->depth) return x->depth > y->depth ? -1 : 1;
    return x < y ? -1 : 1;
}
static void live_prepare(void) {
    static uint32_t live_gen; extern uint32_t gm_room_gen;
    if (live_base == gm_tiles && live_ntiles == gm_ntiles && live_gen == gm_room_gen) return;
    live_gen = gm_room_gen;
    free(live); live = NULL; nlive = 0;
    live_base = gm_tiles; live_ntiles = gm_ntiles;
    for (int i = 0; i < gm_ntiles; i++) if (gm_tiles[i].depth < BAKE_DEPTH) nlive++;
    if (!nlive) return;
    live = (PakRoomTile**)malloc(nlive * sizeof(PakRoomTile*));
    if (!live) { gm_oom_note((uint32_t)(nlive * sizeof(PakRoomTile*))); nlive = 0; live_base = NULL; return; }   /* v2.3 OOM */
    int n = 0;
    for (int i = 0; i < gm_ntiles; i++) if (gm_tiles[i].depth < BAKE_DEPTH) live[n++] = &gm_tiles[i];
    qsort(live, nlive, sizeof(PakRoomTile*), live_cmp);
}
/* v0.8 perf: the draw loop calls gm_draw_tiles_layer at every depth change of the sorted instance list (hundreds of
   calls per frame); the view rectangle (~30 soft-float ops incl. 2 divisions + sincos) was recomputed by every call,
   even when no tile was due. Now: early out when the next tile is not due, rectangle computed once per frame. */
static int live_rect_ok; static float live_vx0, live_vx1, live_vy0, live_vy1;
void gm_tiles_frame_begin(void) { live_prepare(); live_pos = 0; live_rect_ok = 0; }
void gm_draw_tiles_layer(float mindepth, float maxdepth) {
    (void)maxdepth;
    if (!nlive) return;
    if (live_pos >= nlive || !((float)live[live_pos]->depth >= mindepth)) return;
    extern void gm_draw_bg_part(int bg, float left, float top, float w, float h, float x, float y, float xs, float ys, int32_t col, float alpha);
    /* view rectangle: what the top screen shows (rotation bound) + small margin */
    {   /* the cached rectangle is reused only while the view is unchanged (a draw event may move the view) */
        static uint32_t vk[7]; extern int gm_hud_mode;
        union { float f; uint32_t u; } q[5] = { { GV_view_xview[0] }, { GV_view_yview[0] }, { GV_view_wview[0] }, { GV_view_hview[0] }, { GV_view_angle[0] } };
        uint32_t k[7] = { q[0].u, q[1].u, q[2].u, q[3].u, q[4].u, (uint32_t)gm_hud_mode, (uint32_t)gm_view_enabled };
        if (memcmp(k, vk, sizeof k)) { memcpy(vk, k, sizeof k); live_rect_ok = 0; } }
    if (!live_rect_ok) { int a, b, c, d; live_rect_ok = 1;
      if (gm_view_visible_rect(16, &a, &b, &c, &d)) { live_vx0 = (float)a; live_vy0 = (float)b; live_vx1 = (float)c; live_vy1 = (float)d; }
      else { live_vx0 = gm_proj.cx - 200.0f / gm_proj.s; live_vx1 = gm_proj.cx + 200.0f / gm_proj.s;
             live_vy0 = gm_proj.cy - 160.0f / gm_proj.s; live_vy1 = gm_proj.cy + 160.0f / gm_proj.s; } }
    float vx0 = live_vx0, vx1 = live_vx1, vy0 = live_vy0, vy1 = live_vy1;
    while (live_pos < nlive) {
        const PakRoomTile* t = live[live_pos];
        if (!((float)t->depth >= mindepth)) break;
        live_pos++;
        if (gm_tile_deleted[t - gm_tiles]) continue;
        if (t->bg < 0 || t->bg >= (int)pak_hdr.nbgs) continue;
        float tw = t->w * t->xs, th = t->h * t->ys;
        if (t->x > vx1 || t->y > vy1 || t->x + tw < vx0 || t->y + th < vy0) continue;
        gm_draw_bg_part(t->bg, t->xo, t->yo, t->w, t->h, t->x, t->y, t->xs, t->ys, 0xFFFFFF, 1.0f);
    }
}
