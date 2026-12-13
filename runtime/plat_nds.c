/* plat_nds.c - Nintendo DSi platform layer (BlocksDS / libnds)
 *
 * Top screen (main engine, MODE 5 + 3D):
 *   BG0 = 3D layer: every display-list quad (sprites, text, primitives)
 *   BG3 = 16bpp affine bitmap 512x256 (VRAM A+B): ring buffer that streams the
 *         world background composite (floor tiles + baked blood/corpses), or a
 *         software-rendered frame when the game draws big surfaces.
 * Bottom screen (sub engine, MODE 5): 8bpp bitmap (VRAM H+I) with a tactical
 *   map of the visible area. The stylus aims there (= mouse cursor).
 *
 * Texture VRAM C+D (256KB) and palette VRAM E (64KB) are managed by buddy
 * allocators with LRU eviction; uploads happen at the start of VBlank.
 */
#ifdef __NDS__
#include <nds.h>
#include <filesystem.h>
#include <fat.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>
#include "gm_draw.h"
#include "gm_mem.h"
#include "gm_spk.h"

#if defined(HM_DEBUGCON) || defined(HM_PERFLOG)
/* v0.6 perf: debug text is mirrored into a RAM ring that the test frontend (scratchpad lrfront_p6) prints */
static int save_path(const char* name, char* out, int n);   /* from user tree 2026-11-05 */
static void hm_ramlog(const char* buf) {
    static struct { char magic[8]; volatile uint32_t wpos; char ring[16384]; } __attribute__((aligned(32))) lg = { { 'H', 'M', 'D', 'B', 'G', 'L', 'G', '6' }, 0, {0} };
    int k = 0;
    for (; buf[k]; k++) lg.ring[(lg.wpos + k) & 16383] = buf[k];
    lg.wpos += (uint32_t)k;
#if defined(HM_PERFLOG) && !defined(HM_DEBUGCON) && !defined(HM_TESTENV)
    /* from user tree 2026-11-05 */
    {   /* v1.7: real-hardware perf log -> sd:/data/hotlinemiami/perf.log (buffered, flushed every ~6 KB) */
        static char sd[6144]; static int n;
        if (n + k >= (int)sizeof sd) { char p[128]; if (n && save_path("perf.log", p, sizeof p)) { FILE* f = fopen(p, "ab"); if (f) { fwrite(sd, 1, n, f); fclose(f); } } n = 0; }
        if (k < (int)sizeof sd) { memcpy(sd + n, buf, k); n += k; }
    }
#endif
}
#endif
#if defined(HM_DEBUGCON) || defined(HM_PERFLOG)
void hm_ramlog_ext(const char* b) { hm_ramlog(b); }   /* v1.9 SPIKES: long lines (plat_log truncates at 256) */
#endif
#ifdef HM_DEBUGCON
static int hm_dbg_printf(const char* fmt, ...) {
    char buf[320]; va_list ap; va_start(ap, fmt); int n = vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    fputs(buf, stdout);
    hm_ramlog(buf);
    return n;
}
#define printf hm_dbg_printf
#define vprintf(f, ap) do { char __b[320]; vsnprintf(__b, sizeof __b, f, ap); hm_dbg_printf("%s", __b); } while (0)
#endif
#define SCR_W 256
#define SCR_H 192
#define SUBPIX 4            /* vertex coordinates in quarter pixels */

static int frame_no;
static int32_t pending_clear, clear_for_flush;
uint16_t* gm_capture_px; float gm_capture_scale = 1;

/* =========================================================== buddy allocator */
typedef struct {
    int minlog, maxlog;          /* block sizes 2^minlog .. 2^maxlog */
    uint32_t* bits[20];          /* free bitmap per level (index level-minlog) */
    int nblocks[20];
} Buddy;

static void buddy_init(Buddy* b, int minlog, int maxlog) {
    b->minlog = minlog; b->maxlog = maxlog;
    for (int l = minlog; l <= maxlog; l++) {
        int n = 1 << (maxlog - l);
        b->nblocks[l - minlog] = n;
        b->bits[l - minlog] = (uint32_t*)calloc((n + 31) / 32, 4);
        if (!b->bits[l - minlog]) gm_fatal("out of memory (VRAM allocator)");   /* v2.3 OOM: boot-time */
    }
    b->bits[maxlog - minlog][0] = 1;      /* whole area free */
}
static inline int bget(uint32_t* w, int i) { return (w[i >> 5] >> (i & 31)) & 1; }
static inline void bset(uint32_t* w, int i, int v) { if (v) w[i >> 5] |= 1u << (i & 31); else w[i >> 5] &= ~(1u << (i & 31)); }

/* returns block index at level l or -1 */
static int buddy_alloc_l(Buddy* b, int l) {
    if (l > b->maxlog) return -1;
    int k = l - b->minlog;
    uint32_t* w = b->bits[k]; int n = b->nblocks[k];
    for (int i = 0; i < (n + 31) / 32; i++) {
        if (w[i]) {
            int bit = __builtin_ctz(w[i]);
            int idx = i * 32 + bit;
            if (idx >= n) break;
            bset(w, idx, 0);
            return idx;
        }
    }
    int p = buddy_alloc_l(b, l + 1);
    if (p < 0) return -1;
    bset(w, p * 2 + 1, 1);       /* right half free */
    return p * 2;
}
static int buddy_alloc(Buddy* b, uint32_t size, int* lvl) {
    int l = b->minlog;
    while ((1u << l) < size) l++;
    if (l > b->maxlog) return -1;
    int idx = buddy_alloc_l(b, l);
    if (idx < 0) return -1;
    *lvl = l;
    return idx << l;               /* byte offset */
}
static void buddy_free(Buddy* b, int off, int l) {
    int idx = off >> l;
    while (l < b->maxlog) {
        int k = l - b->minlog;
        int bud = idx ^ 1;
        if (bget(b->bits[k], bud)) { bset(b->bits[k], bud, 0); idx >>= 1; l++; }
        else break;
    }
    bset(b->bits[l - b->minlog], idx, 1);
}

/* =========================================================== texture cache */
/* Rules (so it is safe on real hardware, not only in emulators):
 *  - texture/palette VRAM is written only while the 3D engine does not read it: the banks are
 *    mapped to the CPU at the start of VBlank and back before scanline UP_LAST_LINE (the
 *    rendering engine starts on line 214). Whatever does not fit is carried over to the next
 *    VBlank (FIFO queue, uploaded in 1KB chunks, staging data kept in a ring buffer).
 *  - a quad is drawn only when its texture (and its palette) upload has fully completed;
 *    otherwise the quad is skipped for that frame.
 *  - VRAM of a texture used by the current or the previous frame (the GPU may still be showing
 *    it) is never reused; textures whose layout changes are retired, not freed.
 *  - keys are exact (tag + two ids): two different textures can never share an entry. */
#define TEXMEM_LOG 18           /* 256KB (VRAM C + D) */
#define PALMEM_LOG 17           /* from user tree 2026-11-05 -- v1.7: 128KB buddy space, only 0..96KB usable (VRAM E 64KB + F 16KB (slot 4) + G 16KB (slot 5)) */
#define UP_LAST_LINE 208
#define HM_DARK_TEXID 30001     /* TEX_RADIAL id used by gm_native.c's darkness overlay */
static Buddy tex_buddy, pal_buddy;

enum { TK_FRAME = 1, TK_SUBFRAME, TK_SUBSURF, TK_SURF, TK_DYNSPR, TK_CAPTURE, TK_RADIAL, TK_DARK, TK_SUBRECT, TK_DEAD = 0xFF };
#define TEX_MAX_BYTES (64 * 1024)   /* bigger frames are drawn through sub-rectangle textures (never thrash VRAM) */

typedef struct {
    uint32_t k0, k1, k2;         /* key */
    int16_t lvl; int16_t pal;    /* buddy level, palette entry (-1 none) */
    int32_t off;                 /* vram offset */
    uint32_t param;              /* TEXIMAGE_PARAM */
    uint32_t last;               /* last frame used */
    uint32_t ver;                /* content version for dynamic textures */
    uint8_t ready;               /* first upload completed */
    uint8_t used;
    uint8_t twl, thl;
    uint16_t pending;            /* queued uploads not yet done */
    float us, vs;                /* uv scale for downsampled dynamic textures */
    float uo, vo;                /* uv origin of sub-rectangle textures */
} TexEnt;
typedef struct { uint32_t key, n; int32_t off; int16_t lvl, refs; uint8_t used, ready; uint16_t pending; } PalEnt;

static int g_ntex = 1024, g_npal = 512;
#define NTEX g_ntex
#define NPAL g_npal
static TexEnt* texs;
static PalEnt* pals;

/* ---- upload queue (FIFO ring, survives across vblanks) */
enum { UP_TEX = 0, UP_PAL = 1, UP_DEAD = 2 };
typedef struct { uint8_t kind; int16_t slot; int32_t off; const uint8_t* src; uint32_t size, done; int32_t stage_end; } Upload;
#define MAXUP 256
static Upload ups[MAXUP];
static int uq_head, uq_n;
static uint32_t up_frame_bytes;            /* bytes queued while building the current frame */
#define UP_BUDGET (96 * 1024)
static uint32_t wait_k0, wait_k1, wait_k2, wait_size; static int wait_frames;   /* starving big request */

/* ---- staging ring (dynamic: 192 KB DSi / 48 KB DS 4 MB, saves 192 KB static BSS) */
static uint8_t* stage_buf;
static uint32_t g_stage_size = 192 * 1024;
#define STAGE_SIZE g_stage_size
static uint32_t st_head, st_tail;
static void* stage_alloc(uint32_t n) {
    n = (n + 31) & ~31u;
    if (st_tail >= st_head) {
        if (st_tail + n <= STAGE_SIZE) { void* p = stage_buf + st_tail; st_tail += n; return p; }
        if (n < st_head) { st_tail = n; return stage_buf; }      /* wrap (strict: never tail == head) */
        return NULL;
    }
    if (st_tail + n < st_head) { void* p = stage_buf + st_tail; st_tail += n; return p; }
    return NULL;
}

static int up_push(int kind, int slot, int32_t off, const void* src, uint32_t size, int staged) {
    if (uq_n >= MAXUP) return 0;
    Upload* u = &ups[(uq_head + uq_n) % MAXUP]; uq_n++;
    u->kind = (uint8_t)kind; u->slot = (int16_t)slot; u->off = off; u->src = (const uint8_t*)src;
    u->size = (size + 3) & ~3u; u->done = 0;
    u->stage_end = staged ? (int32_t)st_tail : -1;   /* pushed right after its stage_alloc */
    up_frame_bytes += size; SPK_ADD(SPK_UPKB, size >> 10);
    return 1;
}
static void up_cancel(int kind, int slot) {
    for (int k = 0; k < uq_n; k++) { Upload* u = &ups[(uq_head + k) % MAXUP]; if (u->kind == kind && u->slot == slot) u->kind = UP_DEAD; }
}
static void up_pop(void) {
    Upload* u = &ups[uq_head];
    if (u->stage_end >= 0) st_head = (uint32_t)u->stage_end;
    uq_head = (uq_head + 1) % MAXUP; uq_n--;
}
static inline int same_wait(uint32_t k0, uint32_t k1, uint32_t k2) { return wait_size && k0 == wait_k0 && k1 == wait_k1 && k2 == wait_k2; }
static void note_starved(uint32_t size, uint32_t k0, uint32_t k1, uint32_t k2) {
    if (wait_size) return;
    wait_size = size; wait_k0 = k0; wait_k1 = k1; wait_k2 = k2; wait_frames = 0;
}
static int tex_crit;      /* v1.6: priority request in progress (see evict_one) */
/* v2.1 SPIKES: evictions this frame. A single new texture whose size finds no free aligned block used to call
   evict_one() until one coalesced: measured 218 evict_one + 15 make_room calls for 2 reservations in one frame
   of rmHouse4Upstairs (60 ms inside tex_for_frame, C 75 ms) and 138 in rmHospitalTopFloor (C 45 ms). Over the
   budget the reservation fails like a spent upload budget: the quad keeps its previous resident frame and the
   request is retried next frame (note_starved gives it priority), so nothing disappears for more than a frame.
   The dead player's body (tex_crit) is exempt. */
#ifndef EVICT_BUDGET
#define EVICT_BUDGET 24
#endif
static int tf_evicts;
static int make_room(uint32_t memsize);
extern int gm_crit_spr;   /* gm_core.c: sprite of the dead player's body, -1 = none */
/* per-frame upload budget; a request that keeps missing it gets a reservation so it cannot starve */
static int up_allowed(uint32_t size, uint32_t k0, uint32_t k1, uint32_t k2) {
    if (uq_n + 3 >= MAXUP) return 0;
    if (tex_crit) return 1;
    int me = same_wait(k0, k1, k2);
    uint32_t reserve = (wait_size && !me) ? wait_size : 0;
    if ((up_frame_bytes == 0 && !reserve) || up_frame_bytes + size + reserve <= UP_BUDGET) { if (me) wait_size = 0; return 1; }
    note_starved(size, k0, k1, k2);
    return 0;
}

/* ---- key hash */
#define THASH 2048
static int16_t thash[THASH];
static int thash_fill, thash_dirty;
static inline uint32_t hkey3(uint32_t k0, uint32_t k1, uint32_t k2) {
    uint32_t h = k1 * 2654435761u ^ (k2 * 40503u + k0 * 0x9E3779B1u);
    h ^= h >> 15; h *= 0x85EBCA6Bu; h ^= h >> 13;
    return h & (THASH - 1);
}
static int tex_lookup(uint32_t k0, uint32_t k1, uint32_t k2) {
    uint32_t h = hkey3(k0, k1, k2);
    for (int n = 0; n < THASH; n++) {
        int i = thash[h];
        if (i < 0) return -1;
        const TexEnt* t = &texs[i];
        if (t->used && t->k0 == k0 && t->k1 == k1 && t->k2 == k2) return i;
        h = (h + 1) & (THASH - 1);
    }
    return -1;
}
static void thash_put(int i) {
    uint32_t h = hkey3(texs[i].k0, texs[i].k1, texs[i].k2);
    while (thash[h] >= 0) h = (h + 1) & (THASH - 1);
    thash[h] = (int16_t)i; thash_fill++;
}
static void thash_rebuild(void) {
    for (int i = 0; i < THASH; i++) thash[i] = -1;
    thash_fill = 0;
    for (int i = 0; i < NTEX; i++) if (texs[i].used && texs[i].k0 != TK_DEAD) thash_put(i);
    thash_dirty = 0;
}
static void thash_insert(int i) {
    if (thash_fill >= THASH * 3 / 4) thash_rebuild();   /* drops stale entries (texs[i] is already used) */
    else thash_put(i);
}

static inline int tex_ok(int i) { return texs[i].ready && (texs[i].pal < 0 || pals[texs[i].pal].ready); }

static void pal_release(int p) {
    if (p < 0) return;
    if (--pals[p].refs <= 0) { buddy_free(&pal_buddy, pals[p].off, pals[p].lvl); up_cancel(UP_PAL, p); pals[p].used = 0; }
}
static void tex_evict(int i) {
    SPK_ADD(SPK_TXEVICT, 1);
    buddy_free(&tex_buddy, texs[i].off, texs[i].lvl);
    up_cancel(UP_TEX, i);
    pal_release(texs[i].pal);
    texs[i].used = 0;
    thash_dirty = 1;
}
/* layout changed: keep the VRAM until no displayed frame can reference it (LRU frees it) */
static void tex_retire(int i) { texs[i].k0 = TK_DEAD; up_cancel(UP_TEX, i); thash_dirty = 1; }
/* v2.7: defragment Texture VRAM (256 KB) & Palette VRAM (96 KB) between rooms while faded to black.
   Leaves mo_state's upper-half VRAM D reservation and palette upper-32KB reservation completely intact. */
void plat_vram_flush_room(void) {
    for (int i = 0; i < NTEX; i++) {
        if (texs[i].used) tex_evict(i);
    }
    thash_rebuild();
    wait_size = 0; wait_frames = 0;
}

/* v1.6: priority request (the dead player's body): may also take VRAM from textures that were only used by the
   PREVIOUS frame, and ignores the per-frame upload budget. A body that cannot get VRAM would be invisible. */
/* evict the least recently used texture not used by this or the previous frame */
static int evict_one(void) {
    int best = -1;
    for (int i = 0; i < NTEX; i++) {
        TexEnt* t = &texs[i];
        if (!t->used || (tex_crit ? t->last >= (uint32_t)frame_no : t->last + 1 >= (uint32_t)frame_no)) continue;
        if (best < 0) { best = i; continue; }
        int dead = t->k0 == TK_DEAD, bdead = texs[best].k0 == TK_DEAD;
        if (dead > bdead || (dead == bdead && t->last < texs[best].last)) best = i;
    }
    if (best < 0) return 0;
    SPK_ADD(SPK_EV_ONE, 1);
    tf_evicts++;
    tex_evict(best);
    return 1;
}

static int pal_get(uint32_t key, const uint16_t* data, int n) {
    for (int i = 0; i < NPAL; i++) if (pals[i].used && pals[i].key == key && pals[i].n == (uint32_t)n) { pals[i].refs++; return i; }
    int slot = -1;
    for (;;) {
        for (int i = 0; i < NPAL; i++) if (!pals[i].used) { slot = i; break; }
        if (slot >= 0) break;
        if (!evict_one()) return -1;        /* all palette slots taken: free LRU textures (and their palettes) */
    }
    uint32_t sz = (uint32_t)n * 2; if (sz < 16) sz = 16;
    int lvl, off;
    while ((off = buddy_alloc(&pal_buddy, sz, &lvl)) < 0) if (!evict_one()) return -1;
    uint32_t mark = st_tail;
    uint16_t* pc = (uint16_t*)stage_alloc(n * 2);
    if (!pc) { buddy_free(&pal_buddy, off, lvl); return -1; }
    memcpy(pc, data, n * 2);
    if (!up_push(UP_PAL, slot, off, pc, (uint32_t)n * 2, 1)) { st_tail = mark; buddy_free(&pal_buddy, off, lvl); return -1; }
    PalEnt* p = &pals[slot];
    p->key = key; p->n = (uint32_t)n; p->off = off; p->lvl = (int16_t)lvl; p->refs = 1; p->used = 1; p->ready = 0; p->pending = 1;
    return slot;
}

static const uint8_t fmt_ds[5] = { GL_RGB16, GL_RGB256, GL_RGB32_A3, GL_RGB8_A5, GL_RGBA };

/* reserve VRAM (+ palette, queued) for a new texture; the caller stages its texels and calls
   tex_commit(), or tex_evict() on failure. Returns slot or -1. */
static int tex_reserve(uint32_t k0, uint32_t k1, uint32_t k2, int fmt, int tw_log, int th_log, uint32_t memsize,
                       uint32_t palkey, const uint16_t* paldata, int npal) {
    if (memsize > (1u << TEXMEM_LOG) / 2) return -1;   /* would evict everything every frame */
    int slot = -1;
    for (int i = 0; i < NTEX; i++) if (!texs[i].used) { slot = i; break; }
    while (slot < 0) {
#ifndef HM_NO_SPIKES21
        if (!tex_crit && tf_evicts >= EVICT_BUDGET) { SPK_ADD(SPK_EVDEF, 1); return -1; }
#endif
        if (!evict_one()) return -1;
        for (int i = 0; i < NTEX; i++) if (!texs[i].used) { slot = i; break; }
    }
    int lvl, off;
    while ((off = buddy_alloc(&tex_buddy, memsize, &lvl)) < 0) {
#ifndef HM_NO_SPIKES21
        if (!tex_crit && tf_evicts >= EVICT_BUDGET) { SPK_ADD(SPK_EVDEF, 1); return -1; }   /* v2.1 SPIKES: next frame */
#endif
#ifndef HM_OLD_EVICT
        if (make_room(memsize)) continue;   /* v1.9 SPIKES: free ONE aligned block in one pass (see make_room) */
#endif
        if (!evict_one()) return -1;
    }
    int p = -1;
    if (npal > 0) {
        p = pal_get(palkey, paldata, npal);
        if (p < 0) { buddy_free(&tex_buddy, off, lvl); return -1; }
    }
    SPK_ADD(SPK_TXRES, 1);
    TexEnt* t = &texs[slot];
    memset(t, 0, sizeof *t);
    t->k0 = k0; t->k1 = k1; t->k2 = k2;
    t->lvl = (int16_t)lvl; t->off = off; t->pal = (int16_t)p; t->used = 1; t->last = frame_no;
    t->twl = (uint8_t)tw_log; t->thl = (uint8_t)th_log;
    t->us = t->vs = 1.0f;
    t->param = ((uint32_t)off >> 3) | ((uint32_t)(tw_log - 3) << 20) | ((uint32_t)(th_log - 3) << 23) |
               ((uint32_t)fmt_ds[fmt] << 26) | ((fmt <= 1) ? GL_TEXTURE_COLOR0_TRANSPARENT : 0);
    thash_insert(slot);
    return slot;
}
/* queue texel data for slot i (src staged right before, or static when staged == 0) */
static int tex_commit(int i, const void* src, uint32_t size, int staged) {
    if (!up_push(UP_TEX, i, texs[i].off, src, size, staged)) return 0;
    texs[i].pending++;
    return 1;
}

static int mo_state;   /* v0.9 perf-render: VRAM D lent to the sub engine (see mo_* below) */
/* v1.9 SPIKES: texture VRAM is a buddy allocator; a request that finds no free aligned block used to call evict_one() (an O(NTEX)
   LRU scan that frees ONE random-looking texture) until neighbouring frees happened to coalesce: measured 93 / 103 / 154 / 247
   evictions (10-40 ms, and the whole cache thrashed) for ONE 5-32 KB texture. make_room(): one pass over the textures finds the
   aligned window of the requested size whose resident textures are all evictable and whose most recently used one is the oldest
   (LRU at window level, ties: fewer bytes) and evicts exactly those textures; the freed window coalesces into one block.
   Returns 0 when no window qualifies (the caller falls back to evict_one()). */
static int make_room(uint32_t memsize) {
    uint32_t spk_e0 = SPK_T(); (void)spk_e0;
    int lvl = tex_buddy.minlog; while ((1u << lvl) < memsize) lvl++;
    if (lvl >= tex_buddy.maxlog) return 0;
    uint32_t total = 1u << tex_buddy.maxlog;
    if (mo_state) total >>= 1;                       /* the upper half is lent to the sub engine */
    int nw = (int)(total >> lvl); if (nw < 1 || nw > 1024) return 0;
    static uint32_t w_last[1024]; static uint16_t w_bytes[1024]; static uint8_t w_bad[1024];
    for (int w = 0; w < nw; w++) { w_last[w] = 0; w_bytes[w] = 0; w_bad[w] = 0; }
    for (int i = 0; i < NTEX; i++) {
        const TexEnt* t = &texs[i];
        if (!t->used) continue;
        uint32_t off = (uint32_t)t->off; if (off >= total) continue;
        int w = (int)(off >> lvl);
        if (tex_crit ? t->last >= (uint32_t)frame_no : t->last + 1 >= (uint32_t)frame_no) { w_bad[w] = 1; continue; }
        uint32_t last = t->k0 == TK_DEAD ? 0 : t->last;
        if (last > w_last[w]) w_last[w] = last;
        uint32_t b = w_bytes[w] + (1u << (t->lvl - 6));
        w_bytes[w] = (uint16_t)(b > 65535u ? 65535u : b);
    }
    int best = -1;
    for (int w = 0; w < nw; w++) {
        if (w_bad[w] || !w_bytes[w]) continue;
        if (best < 0 || w_last[w] < w_last[best] || (w_last[w] == w_last[best] && w_bytes[w] < w_bytes[best])) best = w;
    }
    if (best < 0) return 0;
    int n = 0;
    for (int i = 0; i < NTEX; i++) {
        const TexEnt* t = &texs[i];
        if (!t->used || (uint32_t)t->off >= total || (int)((uint32_t)t->off >> lvl) != best) continue;
        tex_evict(i); n++;
    }
    SPK_ADD(SPK_EV_ROOM, n); SPK_ADD(SPK_ROOMCALLS, 1); SPK_ADD(SPK_EV_T, SPK_T() - spk_e0);
    tf_evicts += n;
    return n;
}
static void do_uploads(void) {
    while (uq_n && ups[uq_head].kind == UP_DEAD) up_pop();
    if (!uq_n) { st_head = st_tail = 0; return; }
    int vc = REG_VCOUNT;
    if (vc < 192 || vc >= UP_LAST_LINE) return;          /* missed the safe window: next vblank */
    vramSetBankC(VRAM_C_LCD); if (mo_state != 3) vramSetBankD(VRAM_D_LCD); vramSetBankE(VRAM_E_LCD); vramSetBankF(VRAM_F_LCD); vramSetBankG(VRAM_G_LCD);   /* from user tree 2026-11-05 */
    while (uq_n) {
        Upload* u = &ups[uq_head];
        if (u->kind != UP_DEAD) {
            uintptr_t base = u->kind == UP_TEX ? 0x06840000 : 0x06880000;
            while (u->done < u->size) {
                int v = REG_VCOUNT;
                if (v < 192 || v >= UP_LAST_LINE) goto out;
                uint32_t n = u->size - u->done; if (n > 1024) n = 1024;
                const uint32_t* s = (const uint32_t*)(u->src + u->done);
                volatile uint32_t* d = (volatile uint32_t*)(base + (uint32_t)u->off + u->done);
                for (uint32_t k = 0; k < n / 4; k++) d[k] = s[k];
                u->done += n;
            }
            if (u->kind == UP_TEX) { TexEnt* t = &texs[u->slot]; if (t->pending) t->pending--; if (!t->pending) t->ready = 1; }
            else { PalEnt* p = &pals[u->slot]; if (p->pending) p->pending--; if (!p->pending) p->ready = 1; }
        }
        up_pop();
    }
out:
    vramSetBankC(VRAM_C_TEXTURE_SLOT0); if (mo_state != 3) vramSetBankD(VRAM_D_TEXTURE_SLOT1); vramSetBankE(VRAM_E_TEX_PALETTE); vramSetBankF(VRAM_F_TEX_PALETTE_SLOT4); vramSetBankG(VRAM_G_TEX_PALETTE_SLOT5);   /* from user tree 2026-11-05 */
    while (uq_n && ups[uq_head].kind == UP_DEAD) up_pop();
    if (!uq_n) st_head = st_tail = 0;
}

extern void* gm_tex_data(uint32_t off, uint32_t size);
extern PakFrame* bg_frame(int bg);
extern PakFrame* font_frame(int f);
extern PakFrame* font_frame_mip(int f, int mip);

static inline uint32_t frame_key(const PakFrame* fr) {
    int fmt = fr->fmt > 4 ? 1 : fr->fmt;
    return TK_FRAME | ((uint32_t)fmt << 8) | ((uint32_t)fr->tw_log << 12) | ((uint32_t)fr->th_log << 16);
}
/* resident (uploaded) texture of a frame, without requesting an upload */
static int tex_resident(const PakFrame* fr) {
    if (!fr || !fr->data_size) return -1;
    int i = tex_lookup(frame_key(fr), fr->data_off, fr->pal_off);
    if (i >= 0 && tex_ok(i)) { texs[i].last = frame_no; return i; }
    return -1;
}
static uint32_t tf_t0; static int tf_miss;
#ifdef HM_SPK
#endif
static int spk_cur_spr = -1, spk_cur_img;
static int tex_for_frame_(const PakFrame* fr);
/* v1.9 SPIKES: first-use cost per frame. A texture miss reads the pak (card / SD) and LZ77-decodes in the middle of the frame (measured 1-3 ms per
   miss, 8-26 ms for a burst of 10+ new blood / gore / weapon frames). Every miss that touched the card charges the scanlines it took to
   tf_miss_lines; once MISS_BUDGET_LINES are spent this frame, further misses wait for the next frame (the quad is skipped / its neighbour animation
   frame shown, like an upload-budget deferral). The dead player's body (tex_crit) is exempt. -DHM_NO_MISSBUDGET disables. */
#ifndef MISS_BUDGET_LINES
#define MISS_BUDGET_LINES 40      /* ~2.5 ms of the 33 ms frame */
#endif
static int tf_miss_lines, tf_ml_on; static uint32_t tf_ml_rd0, tf_ml_ln0;
extern uint32_t gm_pak_reads;
uint32_t plat_lines(void);
static uint32_t wl_step0;         /* v2.1 SPIKES: plat_lines() at the mark before this frame's drawn logic step */
/* v2.1 SPIKES: one drawn frame at the locked 30 fps lasts 2 vblanks = 526 scanlines. Work that can be put off a
   frame (HUD tile raster, the mask / portrait OBJ image rebuild, texture evictions) asks frame_over_deadline()
   first: past FRAME_DL_LINES the frame is nearly full and doing one more unit of it would drop a frame.
   -DHM_NO_SPIKES21 restores the v2.0 behaviour (A/B for the sweep). */
#ifndef FRAME_DL_LINES
#define FRAME_DL_LINES 440
#endif
static inline int frame_lines_used(void) { return (int)(plat_lines() - wl_step0); }
static inline int frame_over_deadline(void) {
#ifdef HM_NO_SPIKES21
    return 0;
#else
    return frame_lines_used() > FRAME_DL_LINES;
#endif
}
static inline int miss_budget_spent(void) {
#ifdef HM_NO_MISSBUDGET
    return 0;
#else
    if (tex_crit) return 0;
    if (tf_miss_lines >= MISS_BUDGET_LINES) return 1;
    return frame_over_deadline();   /* v2.1 SPIKES: no first-use card read / decode on an already full frame */
#endif
}
static inline void miss_charge_begin(void) { tf_ml_rd0 = gm_pak_reads; tf_ml_ln0 = plat_lines(); tf_ml_on = 1; }
static inline void miss_charge_end(void) {
    if (!tf_ml_on) return;
    tf_ml_on = 0;
    if (gm_pak_reads != tf_ml_rd0) { int d = (int)(plat_lines() - tf_ml_ln0); tf_miss_lines += d > 1 ? d : 1; }
}
static int tex_for_frame(const PakFrame* fr) {
    tf_ml_on = 0;
    int r = tex_for_frame_(fr);
    miss_charge_end();
#ifdef HM_SPK
    if (tf_miss) { tf_miss = 0; SPK_ADD(SPK_TXMISS_T, SPK_T() - tf_t0); }
#endif
    return r;
}
static int tex_for_frame_(const PakFrame* fr) {
    if (!fr || !fr->data_size) return -1;
    int fmt = fr->fmt > 4 ? 1 : fr->fmt;
    uint32_t k0 = frame_key(fr);
    int i = tex_lookup(k0, fr->data_off, fr->pal_off);
    if (i >= 0) { texs[i].last = frame_no; return tex_ok(i) ? i : -1; }
#ifdef HM_SPK
    tf_t0 = SPK_T(); tf_miss = 1;
#endif
    uint32_t rsz = frame_raw_size(fr);
    if (rsz > TEX_MAX_BYTES) return -1;      /* drawn with tex_subrect() */
    if (miss_budget_spent()) return -1;
    miss_charge_begin();
    if (!up_allowed(rsz, k0, fr->data_off, fr->pal_off)) return -1;
    const uint16_t* pal = NULL;
    if (fr->npal) { pal = (const uint16_t*)gm_tex_data(fr->pal_off, fr->npal * 2); if (!pal) return -1; }
    int s = tex_reserve(k0, fr->data_off, fr->pal_off, fmt, fr->tw_log, fr->th_log, rsz, fr->pal_off, pal, fr->npal);
    if (s < 0) return -1;
    uint32_t spk_rd0 = gm_pak_reads;
#ifdef HM_SPK
    uint32_t spk_c0 = gm_spk[SPK_CARD_N], spk_l0 = gm_spk[SPK_LZ_N], spk_t0 = SPK_T();
#endif
    const void* d = gm_frame_data(fr);       /* after the palette was copied (may recycle RAM cache) */
#ifdef HM_SPK
    if (gm_spk[SPK_CARD_N] != spk_c0 || gm_spk[SPK_LZ_N] != spk_l0) { extern void gm_spk_note_miss(int, int, uint32_t, uint32_t); gm_spk_note_miss(spk_cur_spr, spk_cur_img, rsz, SPK_T() - spk_t0); }
#endif
    if (gm_pak_reads != spk_rd0 && spk_cur_spr >= 0) { extern void gm_spikes_learn(int); gm_spikes_learn(spk_cur_spr); }
    void* own = d ? stage_alloc(rsz) : NULL;
    if (!own) { tex_evict(s); if (d) note_starved(rsz, k0, fr->data_off, fr->pal_off); return -1; }
    memcpy(own, d, rsz);
    if (!tex_commit(s, own, rsz, 1)) tex_evict(s);
    return -1;   /* drawable once uploaded */
}

/* part of an oversized frame (e.g. a 1024x512 tileset used by live tiles): a texture holding only the
   texel rectangle the quad samples (aligned to 8 texels, same palette), uv offset kept in uo/vo */
static int tex_subrect_(const PakFrame* fr, const DrawOp* op);
static int tex_subrect(const PakFrame* fr, const DrawOp* op) {
    tf_ml_on = 0;
    int r = tex_subrect_(fr, op);
    miss_charge_end();
#ifdef HM_SPK
    if (tf_miss) { tf_miss = 0; SPK_ADD(SPK_TXMISS_T, SPK_T() - tf_t0); }
#endif
    return r;
}
static int tex_subrect_(const PakFrame* fr, const DrawOp* op) {
    if (!fr || !fr->data_size) return -1;
    int fmt = fr->fmt > 4 ? 1 : fr->fmt;
    float mnu = op->v[0].u, mxu = mnu, mnv = op->v[0].v, mxv = mnv;
    for (int k = 1; k < 4; k++) {
        if (op->v[k].u < mnu) mnu = op->v[k].u; if (op->v[k].u > mxu) mxu = op->v[k].u;
        if (op->v[k].v < mnv) mnv = op->v[k].v; if (op->v[k].v > mxv) mxv = op->v[k].v;
    }
    int TW = 1 << fr->tw_log, TH = 1 << fr->th_log;
    int u0 = (int)mnu, v0 = (int)mnv; if (u0 < 0) u0 = 0; if (v0 < 0) v0 = 0;
    u0 &= ~7; v0 &= ~7;
    int u1 = (int)mxu + 1, v1 = (int)mxv + 1; if (u1 > TW) u1 = TW; if (v1 > TH) v1 = TH;
    int w = u1 - u0, h = v1 - v0;
    if (w <= 0 || h <= 0 || w > 256 || h > 256) return -1;
    int twl = 3, thl = 3; while ((1 << twl) < w) twl++; while ((1 << thl) < h) thl++;
    int tw = 1 << twl, th = 1 << thl;
    uint32_t k0 = TK_SUBRECT | ((uint32_t)fmt << 8) | ((uint32_t)twl << 12) | ((uint32_t)thl << 16);
    uint32_t k2 = (uint32_t)u0 | ((uint32_t)v0 << 16);
    int i = tex_lookup(k0, fr->data_off, k2);
    if (i >= 0) { texs[i].last = frame_no; return tex_ok(i) ? i : -1; }
#ifdef HM_SPK
    tf_t0 = SPK_T(); tf_miss = 1;
#endif
    static const uint8_t bpp[5] = { 4, 8, 8, 8, 16 };
    int b = bpp[fmt];
    uint32_t sz = (uint32_t)tw * th * b / 8;
    if (miss_budget_spent()) return -1;
    miss_charge_begin();
    if (!up_allowed(sz, k0, fr->data_off, k2)) return -1;
    const uint16_t* pal = NULL;
    if (fr->npal) { pal = (const uint16_t*)gm_tex_data(fr->pal_off, fr->npal * 2); if (!pal) return -1; }
    int s = tex_reserve(k0, fr->data_off, k2, fmt, twl, thl, sz, fr->pal_off, pal, fr->npal);
    if (s < 0) return -1;
    const uint8_t* d = (const uint8_t*)gm_frame_data(fr);
    uint8_t* own = d ? (uint8_t*)stage_alloc(sz) : NULL;
    if (!own) { tex_evict(s); return -1; }
    uint32_t srow = (uint32_t)TW * b / 8, drow = (uint32_t)tw * b / 8, ox = (uint32_t)u0 * b / 8;
    uint32_t n = (uint32_t)(TW - u0 < tw ? TW - u0 : tw) * b / 8;
    for (int y = 0; y < th; y++) {
        uint8_t* dr = own + y * drow;
        if (v0 + y < TH) { memcpy(dr, d + (uint32_t)(v0 + y) * srow + ox, n); if (n < drow) memset(dr + n, 0, drow - n); }
        else memset(dr, 0, drow);
    }
    texs[s].uo = (float)u0; texs[s].vo = (float)v0;
    if (!tex_commit(s, own, sz, 1)) tex_evict(s);
    return -1;
}

/* dynamic (surface/capture/dynamic sprite) -> direct texture, max 256x256 */
static int tex_dynamic(uint32_t k0, uint32_t k1, uint32_t k2, uint32_t ver, TexRef tr) {
    int i = tex_lookup(k0, k1, k2);
    if (i >= 0) {
        texs[i].last = frame_no;
        /* up to date, or a refresh still in flight (throttle) */
        if (texs[i].ver == ver || texs[i].pending) return tex_ok(i) ? i : -1;
    }
    TexSrc s;
    if (!tex_get_src(tr, &s) || s.w <= 0 || s.h <= 0) return i >= 0 && tex_ok(i) ? i : -1;
    int w = s.w, h = s.h;
    float sx = 1, sy = 1;
    int dw = w, dh = h;
    while (dw > 256) { dw = (dw + 1) / 2; sx *= 0.5f; }
    while (dh > 256) { dh = (dh + 1) / 2; sy *= 0.5f; }
    int twl = 3, thl = 3; while ((1 << twl) < dw) twl++; while ((1 << thl) < dh) thl++;
    int tw = 1 << twl, th = 1 << thl;
    if (i >= 0 && (texs[i].twl != twl || texs[i].thl != thl)) { tex_retire(i); i = -1; }
    uint32_t upsz = (uint32_t)tw * dh * 2;        /* only the used rows */
    if (!up_allowed(upsz, k0, k1, k2)) return i >= 0 && tex_ok(i) ? i : -1;
    int fresh = 0;
    if (i < 0) { i = tex_reserve(k0, k1, k2, 4, twl, thl, (uint32_t)tw * th * 2, 0, NULL, 0); if (i < 0) return -1; fresh = 1; }
    uint16_t* buf = (uint16_t*)stage_alloc(upsz);
    if (!buf) { note_starved(upsz, k0, k1, k2); if (fresh) { tex_evict(i); return -1; } return tex_ok(i) ? i : -1; }
    int stepx = (int)(65536.0f / sx), stepy = (int)(65536.0f / sy);
    for (int y = 0, fy = 0; y < dh; y++, fy += stepy) {
        int yy = fy >> 16;
        uint16_t* row = buf + y * tw;
        for (int x = 0, fx = 0; x < dw; x++, fx += stepx) {
            uint16_t c = 0; uint8_t a;
            tex_fetch(&s, fx >> 16, yy, &c, &a);
            row[x] = a >= 128 ? (uint16_t)(c | 0x8000) : 0;
        }
        for (int x = dw; x < tw; x++) row[x] = 0;
    }
    if (!tex_commit(i, buf, upsz, 1)) { if (fresh) tex_evict(i); return !fresh && tex_ok(i) ? i : -1; }
    texs[i].ver = ver; texs[i].us = sx; texs[i].vs = sy;
    return !fresh && tex_ok(i) ? i : -1;
}

/* radial textures (A5I3 64x64): generated into staging buffer on demand (saves 12 KB static BSS) */
static uint16_t radial_pal[8] __attribute__((aligned(4))) = { 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF };
static uint16_t black_pal[8] __attribute__((aligned(4)));
static int tex_radial(int variant) {
    int i = tex_lookup(TK_RADIAL, (uint32_t)variant, 0);
    if (i >= 0) { texs[i].last = frame_no; return tex_ok(i) ? i : -1; }
    if (!up_allowed(64 * 64, TK_RADIAL, (uint32_t)variant, 0)) return -1;
    int s = tex_reserve(TK_RADIAL, (uint32_t)variant, 0, 3, 6, 6, 64 * 64, 0xFFFF0002u, radial_pal, 8);
    if (s < 0) return -1;
    uint8_t* buf = (uint8_t*)stage_alloc(64 * 64);
    if (!buf) { tex_evict(s); return -1; }
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
        float dx = (x + 0.5f - 32) / 32.0f, dy = (y + 0.5f - 32) / 32.0f;
        float d = sqrtf(dx * dx + dy * dy);
        if (d >= 1.0f) buf[y * 64 + x] = 0;
        else if (variant == 0) buf[y * 64 + x] = (uint8_t)(((int)(d * 31.0f + 0.5f)) << 3);
        else if (variant == 1) buf[y * 64 + x] = (uint8_t)(((int)((1.0f - d) * 31.0f + 0.5f)) << 3);
        else buf[y * 64 + x] = (uint8_t)(31 << 3);
    }
    if (!tex_commit(s, buf, 64 * 64, 1)) tex_evict(s);
    return -1;
}

/* darkness overlay of objLightingEngine (built by gm_native.c): A5I3 64x48 used of 64x64, black */
extern uint8_t hm_dark_tex[64 * 48];
extern uint32_t hm_dark_ver;
static int tex_dark(void) {
    int i = tex_lookup(TK_DARK, 0, 0);
    if (i >= 0) {
        texs[i].last = frame_no;
        if (texs[i].ver == hm_dark_ver || texs[i].pending) return tex_ok(i) ? i : -1;
    }
    if (!up_allowed(64 * 48, TK_DARK, 0, 0)) return i >= 0 && tex_ok(i) ? i : -1;
    int fresh = 0;
    if (i < 0) { extern const uint16_t hm_dark_pal[8];   /* logic v0.5: tinted darkness (gm_native.c) */
        i = tex_reserve(TK_DARK, 0, 0, 3, 6, 6, 64 * 64, 0xFFFF0004u, hm_dark_pal, 8); if (i < 0) return -1; fresh = 1; }
    uint8_t* buf = (uint8_t*)stage_alloc(64 * 48);
    if (!buf) { if (fresh) { tex_evict(i); return -1; } return tex_ok(i) ? i : -1; }
    memcpy(buf, hm_dark_tex, 64 * 48);
    if (!tex_commit(i, buf, 64 * 48, 1)) { if (fresh) tex_evict(i); return !fresh && tex_ok(i) ? i : -1; }
    texs[i].ver = hm_dark_ver;
    return !fresh && tex_ok(i) ? i : -1;
}

/* subtractive textured draw: A5I3 texture, black, alpha = texel luminance * alpha (max 256x256) */
static int tex_subtract(const DrawOp* op) {
    TexSrc s;
    uint32_t k0, k1, k2 = 0, ver = 0;
    if (op->tex.kind == TEX_SPRITE) { PakFrame* fr = spr_frame_mip(op->tex.id, op->tex.img, op->tex.pad); if (!fr) return -1; k0 = TK_SUBFRAME; k1 = fr->data_off; k2 = fr->pal_off; }
    else if (op->tex.kind == TEX_BG) { PakFrame* fr = bg_frame(op->tex.id); if (!fr) return -1; k0 = TK_SUBFRAME; k1 = fr->data_off; k2 = fr->pal_off; }
    else if (op->tex.kind == TEX_SURFACE) { k0 = TK_SUBSURF; k1 = (uint32_t)op->tex.id; ver = gm_surf_ver[op->tex.id] + 1; }
    else return -1;
    int i = tex_lookup(k0, k1, k2);
    if (i >= 0) {
        texs[i].last = frame_no;
        if (texs[i].ver == ver || texs[i].pending) return tex_ok(i) ? i : -1;
    }
    if (!tex_get_src(op->tex, &s) || s.w <= 0 || s.h <= 0) return i >= 0 && tex_ok(i) ? i : -1;
    float sx = 1, sy = 1; int dw = s.w, dh = s.h;
    while (dw > 256) { dw = (dw + 1) / 2; sx *= 0.5f; }
    while (dh > 256) { dh = (dh + 1) / 2; sy *= 0.5f; }
    int twl = 3, thl = 3; while ((1 << twl) < dw) twl++; while ((1 << thl) < dh) thl++;
    int tw = 1 << twl, th = 1 << thl;
    if (i >= 0 && (texs[i].twl != twl || texs[i].thl != thl)) { tex_retire(i); i = -1; }
    uint32_t upsz = (uint32_t)tw * dh;
    if (!up_allowed(upsz, k0, k1, k2)) return i >= 0 && tex_ok(i) ? i : -1;
    int fresh = 0;
    if (i < 0) { i = tex_reserve(k0, k1, k2, 3, twl, thl, (uint32_t)tw * th, 0xFFFF0003u, black_pal, 8); if (i < 0) return -1; fresh = 1; }
    uint8_t* buf = (uint8_t*)stage_alloc(upsz);
    if (!buf) { note_starved(upsz, k0, k1, k2); if (fresh) { tex_evict(i); return -1; } return tex_ok(i) ? i : -1; }
    memset(buf, 0, upsz);
    int stepx = (int)(65536.0f / sx), stepy = (int)(65536.0f / sy);
    for (int y = 0, fy = 0; y < dh; y++, fy += stepy) for (int x = 0, fx = 0; x < dw; x++, fx += stepx) {
        uint16_t c = 0; uint8_t a = 0;
        tex_fetch(&s, fx >> 16, fy >> 16, &c, &a);
        int lum = ((c & 31) + ((c >> 5) & 31) + ((c >> 10) & 31)) / 3;   /* 0..31 */
        int al = (lum * a) / 255;
        buf[y * tw + x] = (uint8_t)(al << 3);
    }
    if (!tex_commit(i, buf, upsz, 1)) { if (fresh) tex_evict(i); return !fresh && tex_ok(i) ? i : -1; }
    texs[i].ver = ver; texs[i].us = sx; texs[i].vs = sy;
    return !fresh && tex_ok(i) ? i : -1;
}

/* =========================================================== world BG ring */
static uint16_t* const bgvram = (uint16_t*)BG_GFX;   /* 512x256 16bpp */
static int ring_valid, rx0, ry0, rx1, ry1;
static int bg3_mode;   /* 0 hidden, 1 world, 2 software frame */
static uint16_t world_clear;

#ifndef RING_SLOW
/* v1.8: whole-row spans of the ring are copied as 32-bit words (same pixels as the per-pixel loop below); x runs are
   split at the 512 px wrap and at the composite's edges (outside the composite = transparent 0) */
static void ring_copy(int x0, int y0, int x1, int y1) {
    for (int y = y0; y < y1; y++) {
        uint16_t* row = bgvram + ((y & 255) << 9);
        const uint16_t* src = (gm_bg_px && y >= 0 && y < gm_bg_h) ? gm_bg_px + y * gm_bg_w : NULL;
        int x = x0;
        while (x < x1) {
            int n = 512 - (x & 511); if (n > x1 - x) n = x1 - x;       /* run inside one ring row */
            if (!src) { for (int k = 0; k < n; k++) row[(x + k) & 511] = 0; x += n; continue; }
            int a = x, b = x + n;
            int ia = a < 0 ? 0 : a, ib = b > gm_bg_w ? gm_bg_w : b;    /* part inside the composite */
            if (ia >= ib) { for (int k = a; k < b; k++) row[k & 511] = 0; x += n; continue; }
            for (int k = a; k < ia; k++) row[k & 511] = 0;
            uint16_t* d = row + (ia & 511); const uint16_t* sp = src + ia; int m = ib - ia;
            if (m >= 8 && !(((uintptr_t)d ^ (uintptr_t)sp) & 2)) {
                if ((uintptr_t)d & 2) { *d++ = *sp++; m--; }
                uint32_t* d4 = (uint32_t*)d; const uint32_t* s4 = (const uint32_t*)sp; int w = m >> 1;
                for (int k = 0; k < w; k++) d4[k] = s4[k];
                if (m & 1) d[m - 1] = sp[m - 1];
            } else for (int k = 0; k < m; k++) d[k] = sp[k];
            for (int k = ib; k < b; k++) row[k & 511] = 0;
            x += n;
        }
    }
}
#else
static void ring_copy(int x0, int y0, int x1, int y1) {
    for (int y = y0; y < y1; y++) {
        uint16_t* row = bgvram + ((y & 255) << 9);
        const uint16_t* src = (gm_bg_px && y >= 0 && y < gm_bg_h) ? gm_bg_px + y * gm_bg_w : NULL;
        for (int x = x0; x < x1; x++) {
            row[x & 511] = (src && x >= 0 && x < gm_bg_w) ? src[x] : 0;   /* bit15=0 -> transparent (backdrop gradient) */
        }
    }
}
#endif

static void ring_stream(int cx, int cy) {
    int nx0 = cx - 256, ny0 = cy - 128, nx1 = nx0 + 512, ny1 = ny0 + 256;
    if (!ring_valid || nx0 >= rx1 || nx1 <= rx0 || ny0 >= ry1 || ny1 <= ry0) {
        ring_copy(nx0, ny0, nx1, ny1);
    } else {
        /* horizontal strips (rows newly in view) */
        if (ny0 < ry0) ring_copy(nx0, ny0, nx1, ry0);
        if (ny1 > ry1) ring_copy(nx0, ry1, nx1, ny1);
        int oy0 = ny0 > ry0 ? ny0 : ry0, oy1 = ny1 < ry1 ? ny1 : ry1;
        if (nx0 < rx0) ring_copy(nx0, oy0, rx0, oy1);
        if (nx1 > rx1) ring_copy(rx1, oy0, nx1, oy1);
    }
    rx0 = nx0; ry0 = ny0; rx1 = nx1; ry1 = ny1; ring_valid = 1;
}

void plat_bg_set(int enabled, int32_t clearcol) { (void)enabled; world_clear = gm_c555(clearcol); }
static uint32_t mm_bg_ver;   /* v1.5: floor composite changed (minimap cache) */
void plat_bg_invalidate(int x, int y, int w, int h) {
    mm_bg_ver++;
    if (!ring_valid) return;
    if (w >= gm_bg_w && h >= gm_bg_h) { ring_valid = 0; return; }
    int x0 = x > rx0 ? x : rx0, y0 = y > ry0 ? y : ry0;
    int x1 = x + w < rx1 ? x + w : rx1, y1 = y + h < ry1 ? y + h : ry1;
    if (x0 < x1 && y0 < y1) ring_copy(x0, y0, x1, y1);
}

/* BG3 scroll/rotation is latched at the next VBlank, together with the 3D buffer swap of the frame being
   built: written immediately it would scroll the floor one frame before the sprites (floor and objects
   "swim" against each other when the camera moves) and tear mid-screen */
static volatile int32_t bg3_pend[6] = { 256, 0, 0, 256, 0, 0 }; static volatile int bg3_dirty;
static void bg3_set_affine(int32_t pa, int32_t pb, int32_t pc, int32_t pd, int32_t x, int32_t y) {
    bg3_pend[0] = pa; bg3_pend[1] = pb; bg3_pend[2] = pc; bg3_pend[3] = pd; bg3_pend[4] = x; bg3_pend[5] = y;
    bg3_dirty = 1;
}
static void bg3_latch(void) {
    if (!bg3_dirty) return;
    REG_BG3PA = (int16_t)bg3_pend[0]; REG_BG3PB = (int16_t)bg3_pend[1]; REG_BG3PC = (int16_t)bg3_pend[2]; REG_BG3PD = (int16_t)bg3_pend[3];
    REG_BG3X = bg3_pend[4]; REG_BG3Y = bg3_pend[5];
    bg3_dirty = 0;
}

/* =========================================================== bottom screen (HUD) */
/* The bottom screen shows the game's HUD / GUI output (score, combo, weapon, dialogues),
   rendered in software from gm_dl_hud, plus a small level minimap in the top-right corner. */
#ifdef HM_DEBUGCON
static uint8_t sub_dummy[256 * 192];                   /* debug: HUD rendered off-screen (console on sub) for timing */
static uint8_t* const subvram = sub_dummy;
#else
static uint8_t* const subvram = (uint8_t*)BG_GFX_SUB;   /* 256x192 8bpp */
#endif
/* v0.7 perf: 15-bit -> 3-3-2 by arithmetic (lut332 removed: saves 32 KB static BSS) */
#define C332(c) ((uint32_t)((((c) << 3) & 0xE0) | (((c) >> 5) & 0x1C) | (((c) >> 13) & 3)))
/* 4 pixels at once (two per 32-bit word, the masks keep the halves apart) */
static inline uint32_t C332x4(const uint32_t* p) {
    uint32_t w0 = p[0], w1 = p[1];
    uint32_t v0 = ((w0 << 3) & 0x00E000E0u) | ((w0 >> 5) & 0x001C001Cu) | ((w0 >> 13) & 0x00030003u);
    uint32_t v1 = ((w1 << 3) & 0x00E000E0u) | ((w1 >> 5) & 0x001C001Cu) | ((w1 >> 13) & 0x00030003u);
    return ((v0 | (v0 >> 8)) & 0xFFFFu) | ((v1 | (v1 >> 8)) << 16);
}
static uint16_t* hudbuf;   /* dynamic 256x192 (allocated in plat_init; saves 96 KB static BSS) */
static float mouse_sx = 128 + 48, mouse_sy = 96;
static int touch_last_x, touch_last_y, touching;
/* v0.7 ui: LOOK toggle button (bottom-right corner, below the portrait column, right of the dialogue text) */
#define LOOK_X0 207
#define LOOK_Y0 169
#define LOOK_X1 252
#define LOOK_Y1 188
static int look_on, look_vis, look_touch;
/* v0.8: dialogue SKIP button (top-right of the bottom screen, only while an objPhoneConversation exists) */
#define SKIP_X0 207
#define SKIP_Y0 3
#define SKIP_X1 252
#define SKIP_Y1 20
static int skip_vis, skip_touch;
/* v2.6: death-screen touch RESTART button (bottom-right, only while dead) */
#define REST_X0 186
#define REST_Y0 166
#define REST_X1 250
#define REST_Y1 186
static int rest_vis, rest_touch;
/* gm_builtins.c clamps the gameplay cursor to the visible view and writes the clamped value back */
void plat_set_mouse(float x, float y) {
    if (x < 2) x = 2; if (x > 253) x = 253; if (y < 2) y = 2; if (y > 189) y = 189;
    mouse_sx = x; mouse_sy = y;
}

static void hud_bg_init(void);
static void sub_init(void) {
#ifndef HM_DEBUGCON
    for (int i = 0; i < 256; i++) {
        int r = (i >> 5) & 7, g = (i >> 2) & 7, b = i & 3;
        BG_PALETTE_SUB[i] = RGB15(r * 31 / 7, g * 31 / 7, b * 31 / 3);
    }
#endif
    hud_bg_init();   /* v0.7 quickfix: bottom-screen backdrop */
}

/* Compact 50 Blessings bottom-screen backdrop: pure black (0x8000) everywhere except the 64x60 centered logo
   (saves 92 KB static BSS vs uint16_t hud_bg[256*192], and speeds up clearing non-logo HUD tiles). */
#define HUD_LOGO_X 96
#define HUD_LOGO_Y 66
#define HUD_LOGO_W 64
#define HUD_LOGO_H 60
static uint8_t hud_logo[HUD_LOGO_H * HUD_LOGO_W];
static void hud_bg_init(void) {
    static const char* const logo[25] = {
        ".............rrrrr.........",
        ".....r....rrrrrrrrrrr......",
        "........rrrr......ddrrr....",
        ".......rd.....rrrrrrrrrr...",
        ".....rrrrrrrrrrrrrrrrrrrr..",
        "..rrrrrrrrrr..........rrr..",
        ".....d...r..............rr.",
        ".....r...r...r...........dr",
        "....rr....................r",
        ".rrrrrrrrrrrrrrrrrrrrrrrrdr",
        "rrrrddddrrrrrrrrrr..drrrrrr",
        "....rr.......r.......r..r.r",
        "....rrd............r....r.r",
        ".....dd..................dr",
        "rrrrrrrrrrrrrr.......rrrrr.",
        "...rrrrrrrrrrrrrrrrrrdddr..",
        ".....rrrr..rrrrrrrrr...rr.r",
        "......rddd............rr...",
        "......rrrrd........rrrr....",
        "......rd..rrd....rrrrr.....",
        "......r......rrrrr..dr.....",
        "......r........rr....r.....",
        "................r....r.....",
        ".....................r.....",
        ".....................r.....",
    };
    for (int y = 0; y < HUD_LOGO_H; y++) {
        int sy = (y * 25) / HUD_LOGO_H;
        for (int x = 0; x < HUD_LOGO_W; x++) {
            int sx = (x * 27) / HUD_LOGO_W;
            char ch = logo[sy][sx];
            hud_logo[y * HUD_LOGO_W + x] = (ch == 'r') ? 2 : (ch == 'd') ? 1 : 0;
        }
    }
}
static inline uint16_t hud_bg_px(int x, int y) {
    if ((unsigned)(x - HUD_LOGO_X) < HUD_LOGO_W && (unsigned)(y - HUD_LOGO_Y) < HUD_LOGO_H) {
        uint8_t v = hud_logo[(y - HUD_LOGO_Y) * HUD_LOGO_W + (x - HUD_LOGO_X)];
        if (v == 2) return (uint16_t)(RGB15(31, 0, 0) | 0x8000);
        if (v == 1) return (uint16_t)(RGB15(22, 0, 0) | 0x8000);
    }
    return 0x8000;
}
static void hud_bg_fill_tile(int x0, int y0) {
    const uint32_t blk2 = 0x80008000u;
    int overlap = !(x0 + 64 <= HUD_LOGO_X || x0 >= HUD_LOGO_X + HUD_LOGO_W || y0 + 16 <= HUD_LOGO_Y || y0 >= HUD_LOGO_Y + HUD_LOGO_H);
    for (int y = y0; y < y0 + 16; y++) {
        uint32_t* d = (uint32_t*)(hudbuf + y * 256 + x0);
        for (int k = 0; k < 32; k++) d[k] = blk2;
        if (overlap && y >= HUD_LOGO_Y && y < HUD_LOGO_Y + HUD_LOGO_H) {
            int xa = x0 > HUD_LOGO_X ? x0 : HUD_LOGO_X;
            int xb = x0 + 64 < HUD_LOGO_X + HUD_LOGO_W ? x0 + 64 : HUD_LOGO_X + HUD_LOGO_W;
            const uint8_t* lr = hud_logo + (y - HUD_LOGO_Y) * HUD_LOGO_W;
            uint16_t* dr = hudbuf + y * 256;
            const uint16_t c_dark = (uint16_t)(RGB15(22, 0, 0) | 0x8000);
            const uint16_t c_red  = (uint16_t)(RGB15(31, 0, 0) | 0x8000);
            for (int x = xa; x < xb; x++) {
                uint8_t v = lr[x - HUD_LOGO_X];
                if (v) dr[x] = v == 2 ? c_red : c_dark;
            }
        }
    }
}

static inline void hud_px(int x, int y, uint16_t c) { if ((unsigned)x < 256 && (unsigned)y < 192) hudbuf[y * 256 + x] = c; }
static void hud_dot(int x, int y, int r, uint16_t c) { for (int j = -r; j <= r; j++) for (int i = -r; i <= r; i++) hud_px(x + i, y + j, c); }

/* v0.5: minimap in the top-left corner of the bottom screen (the GUI is stretched over the whole screen and
   drawn on top of it) */
/* v2.4 FIX (3) - THE MINIMAP IS REMOVED (user: "quitale el minimap tambien"). Build with -DHM_MINIMAP to get
   it back, including the v2.0 MERGE VHS "REC / PLAY" post-pass, which was part of it.
   MM_ON is a compile-time 0, so with the minimap off the compiler drops every minimap branch, and the code
   and data below are not compiled at all. What that gives back:
     RAM  ~60 KB of BSS: mmbuf (82 x 256 x 2 = 41 KB) + mm_cache (82 x 114 x 2 = 18 KB);
     CPU  hud_minimap() every 8th HUD list (a walk of the whole instance list + the scaled, dimmed floor copy
          + the view rectangle) and vhs_post() (a per-pixel chroma / scanline / band pass over 114 x 82 plus
          speckles and glyphs) - pf_sub[1], 0.9-2.3 ms per refresh in the v1.5 measurements;
     and, per drawn frame, the three-pass tile order (background -> minimap -> GUI) collapses back to the
          plain one-pass op order for every tile, and no tile is force-re-rendered just because the minimap
          under it was refreshed (hud_pending at the `has_mm && mm` line).
   VRAM: none - the minimap was composed in main RAM and written into the shared bottom-screen bitmap.
   Nothing on the bottom screen was laid out AROUND the minimap, so nothing has to move: it was an opaque
   overlay drawn on top of the stretched GUI, and the only layout rule that mentioned it (mm_w_dyn) narrowed
   the MINIMAP to keep clear of the score / combo text, not the other way round. Removing it simply uncovers
   the backdrop and the full-width GUI underneath. */
#ifdef HM_MINIMAP
#define MM_ON 1
#else
#define MM_ON 0
#endif
#define MM_X 3
#define MM_Y 3
static int mm_w_dyn = 112;   /* v0.9 (user): narrowed (per room) so HUD text keeps a margin from the minimap */
#define MM_W mm_w_dyn     /* v0.7 quickfix: 112 wide; was 80x56; ends at y 84, above the dialogue rows (~y 100), left of the portrait (x 166) */
#define MM_H 80
/* v1.5 render: the minimap is composed in its own buffer (rows MMR0..MMR1 of the 256-wide HUD space) and the dimmed,
   downscaled floor (+ box + border) is cached: it only depends on the floor composite, its fit and the width, so a
   refresh = row copies + the view rectangle + the unit dots (was ~7 ms of per-pixel 64-bit scaling every refresh).
   The cache follows the floor's gore bakes (plat_bg_invalidate) with at most one rebuild per 6 refreshes. */
enum { MMR0 = MM_Y - 1, MMR1 = MM_Y + MM_H + 1 };
#if MM_ON
static uint16_t mmbuf[(MMR1 - MMR0) * 256];
static inline void mm_px(int x, int y, uint16_t c) { if ((unsigned)x < 256 && (unsigned)(y - MMR0) < (unsigned)(MMR1 - MMR0)) mmbuf[(y - MMR0) * 256 + x] = c; }
static void mm_dot(int x, int y, int r, uint16_t c) { for (int j = -r; j <= r; j++) for (int i = -r; i <= r; i++) mm_px(x + i, y + j, c); }

/* from user tree 2026-11-05 */
/* v1.7: the minimap is shown as a VHS recording of what happens on the top screen: red/blue chroma bleed, REC dot, PLAY label and
   a running timestamp, scanlines, a tracking band that scrolls down the tape, and static speckles. Runs on the minimap buffer only. */
static const char* const vhs_gl[] = {   /* 3x5 glyphs, rows top->bottom: 0-9 : R E C P L A Y */
    "111101101101111", "010110010010111", "111001111100111", "111001111001111", "101101111001001",
    "111100111001111", "111100111101111", "111001001001001", "111101111101111", "111101111001111",
    "000010000010000", "110101110101101", "111100110100111", "111100100100111", "111101111100100",
    "100100100100111", "010101111101101", "101101010010010" };
static void vhs_char(int x, int y, int g, uint16_t c) {
    for (int j = 0; j < 5; j++) for (int i = 0; i < 3; i++) if (vhs_gl[g][j * 3 + i] == '1') mm_px(x + i, y + j, c);
}
static void vhs_post(void) {
    static uint32_t vf, rng = 12345u;
    vf++;
    const int X0 = MM_X - 1, X1 = MM_X + MM_W + 1, Y0 = MM_Y - 1, Y1 = MM_Y + MM_H + 1;
    uint16_t tmp[112 + 4];
    /* tracking band position (rows), sweeping down the tape every ~4 s, plus a second faint one */
    int band = (int)((vf * 2) % (uint32_t)(MM_H + 24)) - 12;
    for (int y = Y0; y < Y1; y++) {
        uint16_t* row = mmbuf + (y - MMR0) * 256;
        int inband = (y - MM_Y >= band && y - MM_Y < band + 4);
        int sh = inband ? (int)((vf * 3 + y) % 7) - 3 : 0;
        /* chroma bleed: red from the left, blue from the right (1 px) */
        for (int x = X0; x < X1; x++) {
            uint16_t c = row[x], cl = row[x - 1], cr = row[x + 1];
            tmp[x - X0] = (uint16_t)((c & 0x03E0) | (cl & 0x001F) | (cr & 0x7C00));
        }
        for (int x = X0; x < X1; x++) {
            int sx = x - X0 + sh; if (sx < 0) sx = 0; if (sx >= X1 - X0) sx = X1 - X0 - 1;
            uint16_t c = tmp[sx];
            if (inband) { rng = rng * 1664525u + 1013904223u; if ((rng >> 28) < 5) c = RGB15(26, 26, 28); }   /* snow in the band */
            else if ((y & 1)) c = (uint16_t)(((c >> 1) & 0x3DEF) + ((c >> 2) & 0x1CE7));                       /* scanline: 75% */
            row[x] = c;
        }
    }
    for (int n = 0; n < 10; n++) {   /* static speckles */
        rng = rng * 1664525u + 1013904223u;
        int x = MM_X + (int)((rng >> 8) % (uint32_t)MM_W), y = MM_Y + (int)((rng >> 20) % (uint32_t)MM_H);
        mm_px(x, y, RGB15(24, 24, 26));
    }
    /* overlays: REC dot + text, PLAY label, timestamp */
    if (MM_W >= 48) {
        uint16_t w = RGB15(31, 31, 31);
        if ((vf >> 4) & 1) mm_dot(MM_X + 4, MM_Y + 4, 1, RGB15(31, 2, 2));           /* blinking red dot */
        vhs_char(MM_X + 9, MM_Y + 2, 11, w); vhs_char(MM_X + 13, MM_Y + 2, 12, w); vhs_char(MM_X + 17, MM_Y + 2, 13, w);     /* REC */
        int sec = (int)(vf / 30u), mn = (sec / 60) % 100, sc = sec % 60;
        int tx = MM_X + MM_W - 19;
        vhs_char(tx, MM_Y + 2, mn / 10, w); vhs_char(tx + 4, MM_Y + 2, mn % 10, w); vhs_char(tx + 8, MM_Y + 2, 10, w);
        vhs_char(tx + 10, MM_Y + 2, sc / 10, w); vhs_char(tx + 14, MM_Y + 2, sc % 10, w);
        int py = MM_Y + MM_H - 8;                                                      /* PLAY + triangle */
        for (int j = 0; j < 5; j++) for (int i = 0; i <= (j < 3 ? j : 4 - j); i++) mm_px(MM_X + 3 + i, py + j, RGB15(8, 31, 8));
        vhs_char(MM_X + 8, py, 14, w); vhs_char(MM_X + 12, py, 15, w); vhs_char(MM_X + 16, py, 16, w); vhs_char(MM_X + 20, py, 17, w);
    }
}
static uint16_t mm_cache[(MM_H + 2) * (112 + 2)];
static void hud_minimap(void) {
    memset(mmbuf, 0, sizeof mmbuf);
    if (!gm_bg_px || gm_bg_w <= 0 || gm_bg_h <= 0) return;
    /* fit the floor's bounding box (rooms have wide empty margins), computed once per composite */
    static const uint16_t* bb_px; static int bb_w, bb_h, bx0, by0, bx1, by1;
    if (bb_px != gm_bg_px || bb_w != gm_bg_w || bb_h != gm_bg_h) {
        bb_px = gm_bg_px; bb_w = gm_bg_w; bb_h = gm_bg_h;
        bx0 = gm_bg_w; by0 = gm_bg_h; bx1 = -1; by1 = -1;
        /* v0.7 perf: same result as testing every 2nd pixel of every 2nd row, but each row only scans the parts
           outside the bbox found so far (was a full scan of the composite = a 20-35 ms hitch at room start) */
        for (int y = 0; y < gm_bg_h; y += 2) {
            const uint16_t* r = gm_bg_px + y * gm_bg_w;
            int hit = 0;
            for (int x = 0; x < gm_bg_w && x < bx0; x += 2) if (r[x] & 0x8000) { bx0 = x; hit = 1; break; }
            int xs = (gm_bg_w - 1) & ~1;
            for (int x = xs; x >= 0 && x > bx1; x -= 2) if (r[x] & 0x8000) { bx1 = x; hit = 1; break; }
            if (!hit && bx1 >= bx0) {   /* the row may still have floor inside [bx0,bx1] */
                for (int x = bx0; x <= bx1; x += 2) if (r[x] & 0x8000) { hit = 1; break; }
            }
            if (hit) { if (y < by0) by0 = y; by1 = y; }
        }
        if (bx1 < bx0) { bx0 = 0; by0 = 0; bx1 = gm_bg_w - 1; by1 = gm_bg_h - 1; }
        bx0 -= 16; by0 -= 16; bx1 += 17; by1 += 17;
        if (bx0 < 0) bx0 = 0; if (by0 < 0) by0 = 0; if (bx1 > gm_bg_w) bx1 = gm_bg_w; if (by1 > gm_bg_h) by1 = gm_bg_h;
    }
    int fw = bx1 - bx0, fh = by1 - by0;
    int32_t kx = (fw << 16) / MM_W, ky = (fh << 16) / MM_H;
    int32_t k = kx > ky ? kx : ky;
    if (k < 1) k = 1;
    int ox = MM_X + (MM_W - (int)(((int64_t)fw << 16) / k)) / 2, oy = MM_Y + (MM_H - (int)(((int64_t)fh << 16) / k)) / 2;
    {   /* cached box + border + dimmed floor, (MM_W + 2) x (MM_H + 2) */
        static const uint16_t* c_px; static int c_w, c_h, c_mmw, c_bx0, c_by0, c_bx1, c_by1; static int32_t c_k; static uint32_t c_ver, c_age; static int c_ok;
        int same = c_ok && c_px == gm_bg_px && c_w == gm_bg_w && c_h == gm_bg_h && c_mmw == MM_W && c_bx0 == bx0 && c_by0 == by0 && c_bx1 == bx1 && c_by1 == by1 && c_k == k;
        c_age++;
        if (!same || (c_ver != mm_bg_ver && c_age >= 6)) {
            c_px = gm_bg_px; c_w = gm_bg_w; c_h = gm_bg_h; c_mmw = MM_W; c_bx0 = bx0; c_by0 = by0; c_bx1 = bx1; c_by1 = by1; c_k = k; c_ver = mm_bg_ver; c_age = 0; c_ok = 1;
            const int cw = MM_W + 2;
            for (int y = 0; y < MM_H + 2; y++) {
                uint16_t* row = mm_cache + y * cw;
                if (y == 0 || y == MM_H + 1) { for (int x = 0; x < cw; x++) row[x] = 0x6318; }
                else { row[0] = row[cw - 1] = 0x6318; for (int x = 1; x < cw - 1; x++) row[x] = 0x0842; }
            }
            int sxt[112]; int nx = 0;
            for (int x = 0; x < MM_W; x++) { int sx = bx0 + (int)(((int64_t)x * k) >> 16); if (sx >= bx1) break; sxt[nx++] = sx; }
            int oxc = ox - (MM_X - 1), oyc = oy - (MM_Y - 1);   /* origin inside the cache rect */
            for (int y = 0; y < MM_H; y++) {
                int sy = by0 + (int)(((int64_t)y * k) >> 16); if (sy >= by1) break;
                int cy = oyc + y; if ((unsigned)cy >= (unsigned)(MM_H + 2)) continue;
                const uint16_t* src = gm_bg_px + sy * gm_bg_w;
                uint16_t* row = mm_cache + cy * cw + oxc;
                for (int x = 0; x < nx; x++) {
                    uint16_t c = src[sxt[x]];
                    if ((c & 0x8000) && (unsigned)(oxc + x) < (unsigned)cw) row[x] = (uint16_t)((c & 0x7BDE) >> 1);   /* dimmed floor */
                }
            }
        }
        for (int y = 0; y < MM_H + 2; y++) memcpy(mmbuf + (MM_Y - 1 + y - MMR0) * 256 + MM_X - 1, mm_cache + y * (MM_W + 2), (MM_W + 2) * 2);
    }
    ox -= (int)(((int64_t)bx0 << 16) / k); oy -= (int)(((int64_t)by0 << 16) / k);
    /* what the top screen shows */
    { int a, b, c, d;
      if (gm_view_visible_rect(0, &a, &b, &c, &d)) {
          float q = gm_render_scale * 65536.0f / (float)k;
          int x0 = ox + (int)(a * q), y0 = oy + (int)(b * q), x1 = ox + (int)(c * q), y1 = oy + (int)(d * q);
          for (int x = x0; x <= x1; x++) { if (x >= MM_X && x < MM_X + MM_W) { if (y0 >= MM_Y && y0 < MM_Y + MM_H) mm_px(x, y0, 0x4E73); if (y1 >= MM_Y && y1 < MM_Y + MM_H) mm_px(x, y1, 0x4E73); } }
          for (int y = y0; y <= y1; y++) { if (y >= MM_Y && y < MM_Y + MM_H) { if (x0 >= MM_X && x0 < MM_X + MM_W) mm_px(x0, y, 0x4E73); if (x1 >= MM_X && x1 < MM_X + MM_W) mm_px(x1, y, 0x4E73); } }
      } }
    float rs = gm_render_scale * 65536.0f / (float)k;   /* world px -> minimap px */
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (i->destroyed || !i->active) continue;
        int mx = ox + (int)(i->x * rs), my = oy + (int)(i->y * rs);
        if (mx < MM_X || my < MM_Y || mx >= MM_X + MM_W || my >= MM_Y + MM_H) continue;
#ifdef OBJ_objEnemy
        if (gm_obj_is(i->obj, OBJ_objEnemy)) { mm_dot(mx, my, 1, RGB15(31, 4, 4)); continue; }
#endif
#ifdef OBJ_objDogPatrol
        if (gm_obj_is(i->obj, OBJ_objDogPatrol)) { mm_dot(mx, my, 1, RGB15(31, 4, 4)); continue; }
#endif
#ifdef OBJ_objWeapon
        if (gm_obj_is(i->obj, OBJ_objWeapon)) { mm_px(mx, my, RGB15(4, 31, 4)); continue; }
#endif
#ifdef OBJ_objPlayerMouse
        if (gm_obj_is(i->obj, OBJ_objPlayerMouse)) { mm_dot(mx, my, 1, RGB15(31, 31, 31)); continue; }
#endif
    }
    vhs_post();   /* from user tree 2026-11-05 */
}
#endif   /* MM_ON (v2.4 FIX (3): minimap + VHS post-pass) */

/* v0.7 ui: LOOK toggle button, drawn over the GUI (clipped to one HUD tile). st: 1 off, 2 on, +2 while touched */
static void hud_look_button(int st, int cx0, int cy0, int cx1, int cy1) {
    static const char* const eye[7] = { "...#####...", ".##.....##.", "#...###...#", "#...###...#", "#...###...#", ".##.....##.", "...#####..." };
    static const char* const gl[3][7] = {
        { "#....", "#....", "#....", "#....", "#....", "#....", "#####" },
        { ".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###." },
        { "#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#" } };
    static const uint8_t word[4] = { 0, 1, 1, 2 };   /* L O O K */
    int on = (st - 1) & 1, pressed = st >= 3;
    uint16_t bg = on ? RGB15(31, 2, 22) : RGB15(4, 1, 8);
    uint16_t bd = pressed ? RGB15(0, 31, 31) : on ? RGB15(0, 31, 31) : RGB15(26, 4, 22);
    uint16_t fg = on ? RGB15(31, 31, 31) : RGB15(0, 28, 31);
    if (cx0 < LOOK_X0) cx0 = LOOK_X0; if (cy0 < LOOK_Y0) cy0 = LOOK_Y0;
    if (cx1 > LOOK_X1 + 1) cx1 = LOOK_X1 + 1; if (cy1 > LOOK_Y1 + 1) cy1 = LOOK_Y1 + 1;
    for (int y = cy0; y < cy1; y++) for (int x = cx0; x < cx1; x++) {
        int lx = x - LOOK_X0, ly = y - LOOK_Y0, w = LOOK_X1 - LOOK_X0, hh = LOOK_Y1 - LOOK_Y0;
        int ex = (lx == 0 || lx == w), ey = (ly == 0 || ly == hh);
        if (ex && ey) continue;                                 /* rounded corners: keep the GUI pixel */
        uint16_t c = (ex || ey) ? bd : bg;
        int gy = ly - 6;
        if (gy >= 0 && gy < 7) {
            int ix = lx - 4;
            if (ix >= 0 && ix < 11 && eye[gy][ix] == '#') c = fg;
            int tx = lx - 18;
            if (tx >= 0 && tx < 24 && tx % 6 < 5 && gl[word[tx / 6]][gy][tx % 6] == '#') c = fg;
        }
        hudbuf[y * 256 + x] = c | 0x8000;   /* v1.0: bit 15 = real colour (tags have it clear) */
    }
}

/* v0.8: SKIP button (same style as LOOK). st: 1 shown, 2 touched */
static void hud_skip_button(int st, int cx0, int cy0, int cx1, int cy1) {
    static const char* const gl[4][7] = {
        { ".####", "#....", "#....", ".###.", "....#", "....#", "####." },
        { "#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#" },
        { ".###.", "..#..", "..#..", "..#..", "..#..", "..#..", ".###." },
        { "####.", "#...#", "#...#", "####.", "#....", "#....", "#...." } };
    static const char* const ff[7] = { "#...#...", "##..##..", "###.###.", "########", "###.###.", "##..##..", "#...#..." };
    int pressed = st >= 2;
    uint16_t bg = pressed ? RGB15(31, 2, 22) : RGB15(4, 1, 8);
    uint16_t bd = pressed ? RGB15(31, 31, 31) : RGB15(0, 31, 31);
    uint16_t fg = pressed ? RGB15(31, 31, 31) : RGB15(31, 26, 31);
    if (cx0 < SKIP_X0) cx0 = SKIP_X0; if (cy0 < SKIP_Y0) cy0 = SKIP_Y0;
    if (cx1 > SKIP_X1 + 1) cx1 = SKIP_X1 + 1; if (cy1 > SKIP_Y1 + 1) cy1 = SKIP_Y1 + 1;
    for (int y = cy0; y < cy1; y++) for (int x = cx0; x < cx1; x++) {
        int lx = x - SKIP_X0, ly = y - SKIP_Y0, w = SKIP_X1 - SKIP_X0, hh = SKIP_Y1 - SKIP_Y0;
        int ex = (lx == 0 || lx == w), ey = (ly == 0 || ly == hh);
        if (ex && ey) continue;
        uint16_t c = (ex || ey) ? bd : bg;
        int gy = ly - 5;
        if (gy >= 0 && gy < 7) {
            int tx = lx - 4;
            if (tx >= 0 && tx < 24 && tx % 6 < 5 && gl[tx / 6][gy][tx % 6] == '#') c = fg;
            int ix = lx - 30;
            if (ix >= 0 && ix < 8 && ff[gy][ix] == '#') c = fg;
        }
        hudbuf[y * 256 + x] = c | 0x8000;   /* v1.0: bit 15 = real colour (tags have it clear) */
    }
}

/* v2.6: neon RESTART button on the death screen (st: 1 shown, 2 touched) */
static void hud_restart_button(int st, int cx0, int cy0, int cx1, int cy1) {
    static const char* const gl[5][7] = {
        { "####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#" }, /* R */
        { "#####", "#....", "#....", "####.", "#....", "#....", "#####" }, /* E */
        { ".####", "#....", "#....", ".###.", "....#", "....#", "####." }, /* S */
        { "#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.." }, /* T */
        { ".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#" }  /* A */
    };
    static const uint8_t word[7] = { 0, 1, 2, 3, 4, 0, 3 }; /* R E S T A R T */
    int pressed = st >= 2;
    uint16_t bg = pressed ? RGB15(0, 26, 31) : RGB15(26, 2, 18);
    uint16_t bd = pressed ? RGB15(31, 31, 31) : RGB15(0, 31, 31);
    uint16_t fg = pressed ? RGB15(3, 1, 6) : RGB15(31, 31, 31);
    if (cx0 < REST_X0) cx0 = REST_X0; if (cy0 < REST_Y0) cy0 = REST_Y0;
    if (cx1 > REST_X1 + 1) cx1 = REST_X1 + 1; if (cy1 > REST_Y1 + 1) cy1 = REST_Y1 + 1;
    for (int y = cy0; y < cy1; y++) for (int x = cx0; x < cx1; x++) {
        int lx = x - REST_X0, ly = y - REST_Y0, w = REST_X1 - REST_X0, hh = REST_Y1 - REST_Y0;
        int ex = (lx == 0 || lx == w), ey = (ly == 0 || ly == hh);
        if (ex && ey) continue;
        uint16_t c = (ex || ey) ? bd : bg;
        int gy = ly - 7;
        if (gy >= 0 && gy < 7) {
            int tx = lx - 12;
            if (tx >= 0 && tx < 42 && tx % 6 < 5 && gl[word[tx / 6]][gy][tx % 6] == '#') c = fg;
        }
        hudbuf[y * 256 + x] = c | 0x8000;
    }
}

static DisplayList hud_list;   /* copy of the last frame's HUD ops */
static int hud_dirty;
extern int gm_hud_mode;
/* Phase C (#13): the bottom screen is cached in 16-row bands. A band is re-rasterized (and re-converted
   to 8bpp) only when the HUD ops touching it changed (hash of op bytes in order); the minimap band is
   refreshed every 8th render. Static dialogue text therefore costs nothing after its first frame. */
#define HUD_BANDS 12
/* v0.6 perf: each band is split into 4 tiles of 64 columns (dialogue text on the left only re-renders when
   it changes, the swaying portrait / phone line on the right no longer forces the text columns to redraw) */
#define HUD_COLS 4
#define HUD_TILES (HUD_BANDS * HUD_COLS)
static uint32_t hud_band_hash[HUD_TILES];

static int hud_band_valid;
static uint32_t hud_hash_op(const DrawOp* op) {
    const uint32_t* w = (const uint32_t*)op; uint32_t h = 2166136261u;
    for (unsigned k = 0; k < sizeof(DrawOp) / 4; k++) h = (h ^ w[k]) * 16777619u;
    return h;
}
#ifdef HM_DEBUGCON
static uint32_t dbg_t_sub, dbg_t_mm, dbg_n_mm, dbg_n_band;
static uint32_t hud_prof[16], hud_profn[16];
#endif
static uint64_t hud_pending;      /* tiles still to re-render (time-sliced over frames) */
static uint64_t hud_mmpend;       /* v0.7: tiles whose GUI is unchanged but the minimap was refreshed: copy it only */
/* v0.8 perf: rendered-tile cache. A HUD tile's pixels are a pure function of its op hash (backdrop hud_bg is static;
   minimap / LOOK-button tiles and tiles with surface / dynamic textures are never cached), so animations that cycle
   through a few states (dialogue portraits, blinking text) re-render only on their first appearance: later frames
   copy the 1KB 8bpp tile. LRU pool of HUD_TC_N tiles (192 KB). */
#define HUD_TC_MAX 192
static int hud_tc_n(void) { return gm_is_lowmem() ? 16 : HUD_TC_MAX; }
static uint8_t* hud_tc_px; static uint32_t hud_tc_key[HUD_TC_MAX], hud_tc_last[HUD_TC_MAX], hud_tc_clock;
static uint8_t hud_tc_tile[HUD_TC_MAX]; static uint64_t hud_nocache;
/* v0.8 perf: per-tile background snapshot. The ops of a tile before its first sprite / glyph op (flat or gradient
   panels: the dialogue portrait's striped backdrop, boxes) usually stay the same while the portrait sprite sways
   by sub-pixels every frame: the 16bpp tile after those ops is kept (hash of them = key) and the next render
   restarts from it, rasterizing only the sprite / text ops. */
static uint16_t* hud_snap; static uint32_t hud_snap_key[HUD_TILES], hud_pre_h[HUD_TILES]; static int16_t hud_split[HUD_TILES];
static int hud_tc_find(int t, uint32_t h) {
    int n = hud_tc_n();
    for (int k = 0; k < n; k++) if (hud_tc_key[k] == h && hud_tc_tile[k] == (uint8_t)(t + 1)) { hud_tc_last[k] = ++hud_tc_clock; return k; }
    return -1;
}
static void hud_tc_store(int t, uint32_t h, const uint8_t* tile) {   /* v1.5: from the RAM tile (VRAM reads are slow) */
    int n = hud_tc_n();
    if (!hud_tc_px) { hud_tc_px = (uint8_t*)malloc((size_t)n * 1024u); if (!hud_tc_px) return; }
    int v = 0; for (int k = 1; k < n; k++) if (hud_tc_last[k] < hud_tc_last[v]) v = k;
    hud_tc_key[v] = h; hud_tc_tile[v] = (uint8_t)(t + 1); hud_tc_last[v] = ++hud_tc_clock;
    memcpy(hud_tc_px + v * 1024, tile, 1024);
}
/* ---- v0.9 perf-render: mask selection column in hardware ---------------------------------------------------
   scrDrawMaskMenu animates every frame: the colour band (color1/color2 cycle), the selected mask (1.5x, wobbling
   rotation + its 50% black shadow) and two full-width subtract fades with random(4) jitter -> the left two HUD
   tile columns were re-rastered every frame (~7 of ~20 dirty tiles fit the budget = choppy, torn column).
   While objMaskMenu exists:
   - VRAM D (texture slot 1) is lent to the sub engine as OBJ VRAM (textures in it are evicted first and the slot
     is kept reserved; the top screen keeps the 128 KB of VRAM C). The selected mask is rendered once per
     (mask, tint) into 8bpp OBJ tiles (3x3 overlapping 64x64 affine double-size pieces, nearest sampling like GM);
     its rotation / position follow the GML every frame through one affine matrix. Its shadow = the same tiles as
     semi-transparent OBJs with EVA 0 / EVB 8 (= the black 0.5 alpha draw: background * 0.5).
   - the band is written into the bitmap as tags, shown through 32 reserved sub BG palette entries (16 ramp
     steps + the same at half brightness under the other masks' shadows) updated every frame from the band's
     colours: the band animates with zero tile work. Reserved entries = 3-3-2 colours r2..5 g6..7 (yellow-green);
     other pixels of those colours are shown with g5 while the menu is up.
   - the two full-width subtract fades become a per-scanline brightness decrease (REG_BLDY_SUB from an HBlank
     IRQ) of the same height and ramp, so the random(4) jitter costs no tiles.
   Everything else (text, other masks, phone lines, letterbox) stays in the software HUD (static tiles). */
#ifndef HM_DEBUGCON
#define MO_ON 1
#endif
#define PFBITS(f) (((union { float f_; uint32_t u_; }){ .f_ = (f) }).u_)
static int mo_state;              /* 0 off, 1 D reserved (waiting for frames that may still sample it), 3 D = sub OBJ */
static int mo_wait, mo_want;
static int mo_sel_i = -1, mo_sh_i = -1, mo_band_i = -1, mo_fade_i[2] = { -1, -1 };   /* indices in hud_list (tile pass) */
static int16_t mo_band_x0, mo_band_x1;     /* band columns (pixel centres inside) */
static uint8_t mo_res[32];                 /* reserved palette indices: ramp 0..15, half 16..31 */
static uint8_t mo_remap[256];              /* 3-3-2 index -> index shown while the menu is up (reserved -> g5) */
static volatile uint8_t mo_bldy[264];
static uint32_t mo_img_key; static int mo_img_ok;
#define MO_CANVAS 160
#define MO_STRIDE 48
static int mo_is_res(int i) { int r = i >> 5, g = (i >> 2) & 7; return r >= 2 && r <= 5 && g >= 6; }
static void mo_tables(void) {
    int n = 0;
    for (int i = 0; i < 256; i++) { mo_remap[i] = (uint8_t)i; if (mo_is_res(i)) { if (n < 32) mo_res[n++] = (uint8_t)i; mo_remap[i] = (uint8_t)((i & ~0x1C) | (5 << 2)); } }
}
static uint32_t* dl_shadow; static int dl_shown, dl_flip;   /* v1.1 atomic dialogue screen */
#ifdef HM_PERFLOG
static uint32_t pf_dl_flips;
#endif
/* v1.1: the face OBJs follow the HUD list whose tiles are on screen (stage: list being built; cur: shown) */
static DrawOp dl_fstage[2], dl_fcur[2]; static int dl_fstage_ok, dl_fcur_ok, dl_fupd;
static volatile uint16_t dl_pal[192];   /* v1.0 dialogue hw: panel colour per scanline (tag 0 = mo_res[0]) */
static int mo_dlg;
static int dt_on, dt_rebuild;   /* v1.3 dialogue tiles: hardware tile layers shown / bitmap being rebuilt after them */
static void mo_hbl(void) {
    int v = REG_VCOUNT; v = v >= 262 ? 0 : v + 1;
    if (v < 192) { REG_BLDY_SUB = mo_bldy[v]; if (mo_dlg) BG_PALETTE_SUB[mo_res[0]] = dl_pal[v]; }
}
static void mo_restore_palette(void) {
    for (int k = 0; k < 32; k++) { int i = mo_res[k], r = (i >> 5) & 7, g = (i >> 2) & 7, b = i & 3; BG_PALETTE_SUB[i] = RGB15(r * 31 / 7, g * 31 / 7, b * 31 / 3); }
}
/* classification of the mask-menu ops of a HUD list */
static int mo_mask_spr(void) {
#ifdef OBJ_objMaskMenu
    Inst* m = gm_first(OBJ_objMaskMenu); if (m != &gm_dummy) return (int)m->sprite_index;
#endif
    return -1;
}
static inline float mo_len(float x, float y) { return sqrtf(x * x + y * y); }
static void mo_classify(const DisplayList* l, int* sel, int* sh, int* band, int* fade) {
    *sel = *sh = *band = -1; fade[0] = fade[1] = -1;
    int spr = mo_mask_spr(); if (spr < 0) return;
    for (int i = 0; i < l->n; i++) {
        const DrawOp* op = &l->ops[i];
        if (op->op == OP_QUAD_TEX && op->tex.kind == TEX_SPRITE && op->tex.id == spr && op->blend == BLEND_NORMAL && op->alpha >= 0.99f) *sel = i;
        else if (op->op == OP_QUAD_COL && op->blend == BLEND_NORMAL && op->alpha >= 0.99f && *band < 0) {
            float h = op->v[2].y - op->v[0].y, w = op->v[1].x - op->v[0].x;
            if (h > 150 && w > 12 && w < 60 && op->v[0].y == op->v[1].y && op->v[1].x == op->v[2].x) *band = i;
        } else if (op->op == OP_QUAD_COL && op->blend == BLEND_SUB && op->v[0].x <= 0 && op->v[1].x >= 255 && op->v[0].y == op->v[1].y) {
            float yc = (op->v[0].y + op->v[2].y) * 0.5f;
            fade[yc < 96 ? 0 : 1] = i;
        }
    }
    if (*sel < 0) return;
    const DrawOp* s = &l->ops[*sel];
    float sw = mo_len(s->v[1].x - s->v[0].x, s->v[1].y - s->v[0].y);
    for (int i = 0; i < *sel; i++) {   /* its shadow: same frame, same size, black, translucent */
        const DrawOp* op = &l->ops[i];
        if (op->op == OP_QUAD_TEX && op->tex.kind == TEX_SPRITE && op->tex.id == spr && op->tex.img == s->tex.img && op->alpha < 0.99f &&
            !(op->col[0] & 0xFFFFFF) && fabsf(mo_len(op->v[1].x - op->v[0].x, op->v[1].y - op->v[0].y) - sw) < 1.0f) *sh = i;
    }
}
/* v1.0 dialogue hw: the same OBJ path for the dialogue portrait (objEffector*: draw_sprite_ext(sprite, index, ..,
   lengthdir_x(4, global.dir*1.67), c_black, 0.5) shadow, then the same frame in white). While an objPhoneConversation
   exists VRAM D is lent exactly as for the mask menu (mo_dlg = 1): the face frame is rendered once per (sprite, frame)
   into the 9 OBJ pieces and swayed / rotated / moved by the affine matrix every frame; the shadow = the same pieces
   semi-transparent (EVB 8 = background * 0.5). Both ops are left out of the tile hashes, so the sway costs no tile
   work. No band / fade / palette remap in this mode. Falls back to software when anything drawn later overlaps it. */
static const uint32_t* mo_upload_pend;
/* v1.0: dialogue panel + text through palette tags. The panel = objEffector's 2 draw_triangle_color: top vertices
   phonecolor1, bottom vertices phonecolor2 -> colour depends on y only: drawn once as tag 0, the entry is rewritten
   per scanline (HBlank IRQ) with the 3-3-2-quantized lerp. Dialogue text = 2 font layers (textcolor1 / textcolor2,
   both change every frame): glyphs drawn once as tags 1 + 4*layer + level (level = glyph brightness, 3 = full), the
   entries rewritten every frame. Tiles where something blends over a tag after it are drawn normally (colours
   in their hash). Tag ops are hashed without colours -> colour cycling costs no tile work. */
static int dl_panel_tri(const DrawOp* o, int32_t* c1, int32_t* c2, float* yt, float* yb) {
    if (o->op != OP_TRI_COL || o->blend != BLEND_NORMAL || o->alpha < 1.0f) return 0;
    float a = o->v[0].y, b = a;
    for (int k = 1; k < 3; k++) { if (o->v[k].y < a) a = o->v[k].y; if (o->v[k].y > b) b = o->v[k].y; }
    if (!(b > a + 1)) return 0;
    int32_t ca = -1, cb = -1;
    for (int k = 0; k < 3; k++) { int32_t c = o->col[k] & 0xFFFFFF;
        if (o->v[k].y == a) { if (ca >= 0 && ca != c) return 0; ca = c; }
        else if (o->v[k].y == b) { if (cb >= 0 && cb != c) return 0; cb = c; }
        else return 0; }
    *c1 = ca; *c2 = cb; *yt = a; *yb = b; return 1;
}
static int dl_font_ok(const DrawOp* o) {
    if (o->op != OP_QUAD_TEX || o->tex.kind != TEX_FONT || o->blend != BLEND_NORMAL || o->alpha < 0.999f) return 0;
    if (o->col[1] != o->col[0] || o->col[2] != o->col[0] || o->col[3] != o->col[0]) return 0;
    const PakFrame* fr = font_frame_mip(o->tex.id, o->tex.pad); return fr && fr->fmt <= 1;
}
/* op that only overwrites pixels (never reads the destination): safe over tags */
static int dl_op_safe(const DrawOp* o) {
    if (o->op == OP_CLEAR) return 1;
    if (o->op == OP_QUAD_COL || o->op == OP_TRI_COL) return o->blend == BLEND_NORMAL && o->alpha >= 1.0f;
    if (o->op != OP_QUAD_TEX || o->blend != BLEND_NORMAL || o->alpha < 0.999f) return 0;
    if (o->col[1] != o->col[0] || o->col[2] != o->col[0] || o->col[3] != o->col[0]) return 0;
    const PakFrame* fr = o->tex.kind == TEX_FONT ? font_frame_mip(o->tex.id, o->tex.pad) : o->tex.kind == TEX_SPRITE ? spr_frame_mip(o->tex.id, o->tex.img, o->tex.pad) : NULL;
    return fr && fr->fmt <= 1;
}
static inline uint16_t dl_q332(int r8, int g8, int b8) {   /* exactly what the 3-3-2 sub palette shows */
    int r = r8 >> 5, g = g8 >> 5, b = b8 >> 6; return (uint16_t)RGB15(r * 31 / 7, g * 31 / 7, b * 31 / 3);
}
static void dlg_classify(const DisplayList* l, int* sel, int* sh) {
    *sel = *sh = -1;
    for (int i = l->n - 1; i >= 1; i--) {
        const DrawOp* f = &l->ops[i], *s = &l->ops[i - 1];
        if (f->op != OP_QUAD_TEX || f->tex.kind != TEX_SPRITE || f->blend != BLEND_NORMAL || f->alpha < 0.99f || (f->col[0] & 0xFFFFFF) != 0xFFFFFF) continue;
        if (s->op != OP_QUAD_TEX || s->tex.kind != TEX_SPRITE || s->tex.id != f->tex.id || s->tex.img != f->tex.img || s->blend != BLEND_NORMAL ||
            s->alpha >= 0.99f || (s->col[0] & 0xFFFFFF)) continue;
        float w = mo_len(f->v[1].x - f->v[0].x, f->v[1].y - f->v[0].y), h = mo_len(f->v[3].x - f->v[0].x, f->v[3].y - f->v[0].y);
        if (w < 4 || h < 4 || w > MO_CANVAS - 8 || h > MO_CANVAS - 8 || fabsf(mo_len(s->v[1].x - s->v[0].x, s->v[1].y - s->v[0].y) - w) > 1.0f) continue;
        /* bbox of face + shadow; later ops (text) or the SKIP / LOOK buttons over it -> software this frame */
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (int k = 0; k < 4; k++) for (int q = 0; q < 2; q++) { const DrawOp* o = q ? s : f;
            if (o->v[k].x < x0) x0 = o->v[k].x; if (o->v[k].x > x1) x1 = o->v[k].x; if (o->v[k].y < y0) y0 = o->v[k].y; if (o->v[k].y > y1) y1 = o->v[k].y; }
        for (int j = i + 1; j < l->n; j++) {
            const DrawOp* o = &l->ops[j]; int nv = o->op == OP_TRI_COL ? 3 : 4;
            float a0 = o->v[0].x, a1 = a0, b0 = o->v[0].y, b1 = b0;
            for (int k = 1; k < nv; k++) { if (o->v[k].x < a0) a0 = o->v[k].x; if (o->v[k].x > a1) a1 = o->v[k].x; if (o->v[k].y < b0) b0 = o->v[k].y; if (o->v[k].y > b1) b1 = o->v[k].y; }
            if (o->op == OP_QUAD_TEX && o->blend == BLEND_SUB && o->tex.kind == TEX_SPRITE) continue;   /* not drawn on the DS (scanlines) */
            if (o->op == OP_QUAD_TEX && o->tex.kind == TEX_RADIAL) continue;
            if (a1 > x0 && a0 < x1 && b1 > y0 && b0 < y1) return;
        }
        if ((skip_vis && SKIP_X1 + 1 > x0 && SKIP_X0 < x1 && SKIP_Y1 + 1 > y0 && SKIP_Y0 < y1) ||
            (look_vis && LOOK_X1 + 1 > x0 && LOOK_X0 < x1 && LOOK_Y1 + 1 > y0 && LOOK_Y0 < y1)) return;
        *sel = i; *sh = i - 1; return;
    }
}
/* the selected mask, unrotated, centred in a MO_CANVAS^2 canvas -> 8bpp OBJ tiles (9 pieces of 64x64) */
/* v1.3 portrait pieces (dialogue mode): non-double-size affine 64x64 OBJs on a 56 px grid fitted to the face's bounding box
   (4 px overlap each side >= the <= 4 degree sway's displacement at a cell corner, 2.8 px): an affine OBJ costs
   2 * box width + 10 cycles per scanline, so the hobo face (71x95) = 2 columns: 2-4 face + 2-4 shadow boxes of 138
   cycles on a line (<= 1104; was 9 + 9 double-size boxes of 266 = up to 4788, far over the ~1210 line budget). The mask
   menu keeps the 3x3 double-size layout (larger wobble). meta = piece origins in the canvas, switched with the tiles. */
typedef struct { int8_t n, tall; int16_t ox[9], oy[9]; } MoMeta;   /* tall: 32x64 pieces on a 24 x 56 grid */
static MoMeta mo_meta_new, mo_meta_cur;
#ifdef HM_PERFLOG
static uint32_t pf_oc_max;   /* max OBJ render cycles on one scanline (dialogue frames) */
#endif
static uint32_t* mo_tiles_buf;   /* dynamic 9 * 4 KB = 36 KB (freed when mask/dialogue closes; saves 88 KB static BSS with cv) */
static void mo_build_image(const DrawOp* s) {
    uint16_t* cv = (uint16_t*)malloc(MO_CANVAS * MO_CANVAS * sizeof(uint16_t));
    if (!cv) { extern void gm_mem_trim(void); gm_mem_trim(); cv = (uint16_t*)malloc(MO_CANVAS * MO_CANVAS * sizeof(uint16_t)); }
    if (!cv) { return; }
    if (!mo_tiles_buf) {
        mo_tiles_buf = (uint32_t*)malloc(9 * 4096);
        if (!mo_tiles_buf) { extern void gm_mem_trim(void); gm_mem_trim(); mo_tiles_buf = (uint32_t*)malloc(9 * 4096); }
    }
    if (!mo_tiles_buf) { free(cv); return; }
    for (int i = 0; i < MO_CANVAS * MO_CANVAS; i++) cv[i] = 0x7C1F;   /* bit15 clear = untouched */
    float w = mo_len(s->v[1].x - s->v[0].x, s->v[1].y - s->v[0].y), h = mo_len(s->v[3].x - s->v[0].x, s->v[3].y - s->v[0].y);
    DrawOp c = *s; float x0 = MO_CANVAS * 0.5f - w * 0.5f, y0 = MO_CANVAS * 0.5f - h * 0.5f;
    c.v[0].x = x0; c.v[0].y = y0; c.v[1].x = x0 + w; c.v[1].y = y0; c.v[2].x = x0 + w; c.v[2].y = y0 + h; c.v[3].x = x0; c.v[3].y = y0 + h;
    RTarget t = { MO_CANVAS, MO_CANVAS, cv, NULL, 0, 0, MO_CANVAS, MO_CANVAS };
    raster_op(&t, &c);
    uint32_t* tiles = mo_tiles_buf;
    uint8_t* tb = (uint8_t*)tiles;
    int np = 9;
    if (mo_dlg) {   /* v1.3: grid fitted to the content */
        int bx0 = MO_CANVAS, by0 = MO_CANVAS, bx1 = -1, by1 = -1;
        for (int y = 0; y < MO_CANVAS; y++) for (int x = 0; x < MO_CANVAS; x++) if (cv[y * MO_CANVAS + x] & 0x8000) {
            if (x < bx0) bx0 = x; if (x > bx1) bx1 = x; if (y < by0) by0 = y; if (y > by1) by1 = y; }
        np = 0;
        if (bx1 >= bx0) {
            int nr = (by1 - by0 + 1 + 55) / 56, nt = (bx1 - bx0 + 1 + 23) / 24, nc = (bx1 - bx0 + 1 + 55) / 56; if (nc > 3) nc = 3; if (nr > 3) nr = 3;
            int tall = nt * nr <= 9, cw = tall ? 24 : 56; if (tall) nc = nt;   /* 32-wide pieces: 74 cycles each instead of 138 */
            mo_meta_new.tall = (int8_t)tall;
            for (int j = 0; j < nr; j++) for (int i = 0; i < nc; i++) { mo_meta_new.ox[np] = (int16_t)(bx0 - 4 + cw * i); mo_meta_new.oy[np] = (int16_t)(by0 - 4 + 56 * j); np++; }
        }
        mo_meta_new.n = (int8_t)np;
    }
    memset(tiles, 0, 9 * 4096);
    for (int p = 0; p < np; p++) {
        int px0 = mo_dlg ? mo_meta_new.ox[p] : (p % 3) * MO_STRIDE, py0 = mo_dlg ? mo_meta_new.oy[p] : (p / 3) * MO_STRIDE;
        int TW = (mo_dlg && mo_meta_new.tall) ? 4 : 8;
        for (int ty = 0; ty < 8; ty++) for (int tx = 0; tx < TW; tx++) for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
            int cx = px0 + tx * 8 + x, cy = py0 + ty * 8 + y;
            uint16_t v = ((unsigned)cx < MO_CANVAS && (unsigned)cy < MO_CANVAS) ? cv[cy * MO_CANVAS + cx] : 0x7C1F;
            uint8_t idx = 0;
            if (v & 0x8000) { idx = (uint8_t)C332(v); if (idx < 2) idx = 1; }   /* 0 = transparent: black -> entry 1 */
            tb[p * 4096 + (ty * TW + tx) * 64 + y * 8 + x] = idx;
        }
    }
    free(cv);
    if (mo_dlg) { mo_upload_pend = tiles; return; }   /* v1.0: uploaded at the start of the next vblank (no tearing) */
    volatile uint32_t* d = (volatile uint32_t*)0x06600000;   /* VRAM D as sub OBJ */
    for (int k = 0; k < 9 * 1024; k++) d[k] = tiles[k];
}
#define MO_OAM ((volatile uint16_t*)0x07000400)
static void mo_hide_oam(void) { for (int k = 0; k < 128; k++) { MO_OAM[k * 4] = 0x0200; MO_OAM[k * 4 + 1] = 0; MO_OAM[k * 4 + 2] = 0; } }
/* place the 9 pieces of the selected mask (+ 9 shadow pieces) from this frame's ops */
static void mo_place(const DrawOp* s, const DrawOp* sh) {
    float ex = s->v[1].x - s->v[0].x, ey = s->v[1].y - s->v[0].y, fx = s->v[3].x - s->v[0].x, fy = s->v[3].y - s->v[0].y;
    float w = mo_len(ex, ey), h = mo_len(fx, fy);
    if (w < 1 || h < 1) { mo_hide_oam(); return; }
    float ax = ex / w, ay = ey / w, bx = fx / h, by = fy / h;      /* screen = C + ax*u + bx*v ... */
    float det = ax * by - bx * ay; if (det > -1e-3f && det < 1e-3f) { mo_hide_oam(); return; }
    float ia = by / det, ib = -bx / det, ic = -ay / det, id = ax / det;   /* inverse: tex = M^-1 * screen */
    MO_OAM[3] = (uint16_t)(int16_t)(ia * 256); MO_OAM[7] = (uint16_t)(int16_t)(ib * 256);
    MO_OAM[11] = (uint16_t)(int16_t)(ic * 256); MO_OAM[15] = (uint16_t)(int16_t)(id * 256);
    int n = 0;
    for (int pass = 0; pass < 2; pass++) {
        const DrawOp* o = pass ? sh : s;
        if (!o) { continue; }
        float cx = (o->v[0].x + o->v[1].x + o->v[2].x + o->v[3].x) * 0.25f, cy = (o->v[0].y + o->v[1].y + o->v[2].y + o->v[3].y) * 0.25f;
        int np = mo_dlg ? mo_meta_cur.n : 9, half = mo_dlg ? 32 : 64, tall = mo_dlg && mo_meta_cur.tall, hw = tall ? 16 : half;   /* v1.3: dialogue = fitted non-double-size pieces */
        for (int p = 0; p < np; p++) {
            float dx = (mo_dlg ? mo_meta_cur.ox[p] : (p % 3) * MO_STRIDE) + hw - MO_CANVAS * 0.5f, dy = (mo_dlg ? mo_meta_cur.oy[p] : (p / 3) * MO_STRIDE) + 32 - MO_CANVAS * 0.5f;
            float sx = cx + ax * dx + bx * dy, sy = cy + ay * dx + by * dy;
            int X = (int)floorf(sx + 0.5f) - hw, Y = (int)floorf(sy + 0.5f) - half;
            volatile uint16_t* e = MO_OAM + n * 4; n++;
            if (X <= -2 * half || X >= 256 || Y <= -2 * half || Y >= 192) { e[0] = 0x0200; continue; }
            /* attr0: y, affine (+ double size outside dialogues), mode (1 = semi-transparent shadow), 256 colours, square */
            e[0] = (uint16_t)((Y & 0xFF) | 0x0100 | (mo_dlg ? 0 : 0x0200) | (pass ? 0x0400 : 0) | 0x2000 | (tall ? 0x8000 : 0));   /* shape 2 = tall (32x64) */
            e[1] = (uint16_t)((X & 0x1FF) | (0 << 9) | (3 << 14));       /* affine matrix 0, 64x64 */
            e[2] = (uint16_t)((p * 32) | ((dt_on ? 1 : 0) << 10));        /* tile (128-byte units), priority 0 (v1.3 tiles: 1, text BG0 above) */
        }
    }
    for (; n < 18; n++) MO_OAM[n * 4] = 0x0200;
}
/* tile pass helpers: tags in hudbuf have bit 15 clear (every rastered / backdrop pixel has it set) */
static uint16_t mo_ramp[32];
static void mo_resolve(int x0, int y0, int x1, int y1) {
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) { uint16_t* p = &hudbuf[y * 256 + x]; if (!(*p & 0x8000)) *p = mo_ramp[*p & 31] | 0x8000; }
}
static void mo_set_ramp(const DrawOp* b) {
    int32_t c0 = b->col[0], c1 = b->col[1];
    for (int k = 0; k < 16; k++) {
        int t = k * 2 + 1;   /* /32 */
        int r = ((c0 & 255) * (32 - t) + (c1 & 255) * t) >> 5, g = (((c0 >> 8) & 255) * (32 - t) + ((c1 >> 8) & 255) * t) >> 5,
            bb = (((c0 >> 16) & 255) * (32 - t) + ((c1 >> 16) & 255) * t) >> 5;
        mo_ramp[k] = (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((bb >> 3) << 10));
        mo_ramp[16 + k] = (uint16_t)((r >> 4) | ((g >> 4) << 5) | ((bb >> 4) << 10));
    }
}
/* v1.0: this frame's panel gradient (per scanline) and the 2 text layer colours (4 brightness levels each) */
static void dl_palettes(const DisplayList* l) {
    int32_t c1, c2, tc[2]; float yt, yb; int have = 0, ntc = 0;
    for (int i = 0; i < l->n; i++) {
        const DrawOp* o = &l->ops[i];
        if (!have && dl_panel_tri(o, &c1, &c2, &yt, &yb)) have = 1;
        else if (ntc < 2 && dl_font_ok(o)) { int32_t c = o->col[0] & 0xFFFFFF; if (!ntc || tc[0] != c) tc[ntc++] = c; }
    }
    if (have) {
        int r1 = c1 & 255, g1 = (c1 >> 8) & 255, b1 = (c1 >> 16) & 255, r2 = c2 & 255, g2 = (c2 >> 8) & 255, b2 = (c2 >> 16) & 255;
        int32_t h16 = (int32_t)((yb - yt) * 16.0f), t16 = (int32_t)(yt * 16.0f);
        for (int y = 0; y < 192; y++) {
            int t = ((y * 16 + 8 - t16) << 8) / h16; if (t < 0) t = 0; if (t > 256) t = 256;
            dl_pal[y] = dl_q332(r1 + (((r2 - r1) * t) >> 8), g1 + (((g2 - g1) * t) >> 8), b1 + (((b2 - b1) * t) >> 8));
        }
    }
    for (int L = 0; L < ntc; L++) {
        int cr = tc[L] & 255, cg = (tc[L] >> 8) & 255, cb = (tc[L] >> 16) & 255;
        int cr8 = cr + (cr >> 7), cg8 = cg + (cg >> 7), cb8 = cb + (cb >> 7);
        for (int q = 0; q < 4; q++) {   /* glyph pixel brightness level (31 * (q+1) / 4), tinted like tint_build */
            int p5 = 31 * (q + 1) / 4, r = (p5 * cr8) >> 8, g = (p5 * cg8) >> 8, b = (p5 * cb8) >> 8;
            BG_PALETTE_SUB[mo_res[1 + L * 4 + q]] = (uint16_t)RGB15((r >> 2) * 31 / 7, (g >> 2) * 31 / 7, (b >> 3) * 31 / 3);
        }
    }
}
/* tile pass: one tag op drawn into tile (x0..x1, y0..y1) as tags: pixels it covers -> tag value (bit 15 clear) */
static void dl_raster_tag(const DrawOp* op, int code, int x0, int y0, int x1, int y1) {
    int nv = op->op == OP_TRI_COL ? 3 : 4;
    float a0 = op->v[0].x, a1 = a0, b0 = op->v[0].y, b1 = b0;
    for (int k = 1; k < nv; k++) { if (op->v[k].x < a0) a0 = op->v[k].x; if (op->v[k].x > a1) a1 = op->v[k].x; if (op->v[k].y < b0) b0 = op->v[k].y; if (op->v[k].y > b1) b1 = op->v[k].y; }
    int xa = (int)floorf(a0) - 1, xb = (int)ceilf(a1) + 1, ya = (int)floorf(b0) - 1, yb = (int)ceilf(b1) + 1;
    if (xa < x0) xa = x0; if (xb > x1) xb = x1; if (ya < y0) ya = y0; if (yb > y1) yb = y1;
    if (xa >= xb || ya >= yb) return;
    static uint16_t sv[16 * 64];
    int w = xb - xa;
    for (int y = ya; y < yb; y++) { memcpy(sv + (y - ya) * 64, hudbuf + y * 256 + xa, w * 2); memset(hudbuf + y * 256 + xa, 0, w * 2); }
    DrawOp c = *op; for (int k = 0; k < 4; k++) c.col[k] = (int32_t)((c.col[k] & ~0xFFFFFF) | 0xFFFFFF);
    RTarget r = { 256, 192, hudbuf, NULL, xa, ya, xb, yb };
    raster_op(&r, &c);
    for (int y = ya; y < yb; y++) for (int x = xa; x < xb; x++) {
        uint16_t* p = &hudbuf[y * 256 + x], v = *p;
        if (!(v & 0x8000)) { *p = sv[(y - ya) * 64 + x - xa]; continue; }
        if (code == 1) { *p = 0; continue; }
        int m = v & 31, g = (v >> 5) & 31, b = (v >> 10) & 31; if (g > m) m = g; if (b > m) m = b;
        int q = (m * 4 + 15) / 31 - 1; if (q < 0) q = 0; if (q > 3) q = 3;
        *p = (uint16_t)(1 + (code - 2) * 4 + q);
    }
}
/* per frame (vblank, from sub_render): palette ramp, fades, OBJ placement from the newest HUD list */
/* v1.3 dialogue tiles: cache of built face OBJ images (animated portraits cycle through a few frames; a rebuild =
   raster_op of the face + 36 KB of tile conversion, several ms on the DSi) */
#define MO_FC_MAX 16
static int mo_fc_n(void) { return gm_is_lowmem() ? 2 : MO_FC_MAX; }
static uint32_t* mo_fc_px; static uint32_t mo_fc_key[MO_FC_MAX], mo_fc_last[MO_FC_MAX], mo_fc_clock; static MoMeta mo_fc_meta[MO_FC_MAX];
/* v2.4 FIX: peek without touching the LRU - "is this image already built?" (a hit costs a memcpy, not a raster) */
static int mo_fc_has(uint32_t key) {
    if (!mo_fc_px) return 0;
    int n = mo_fc_n();
    for (int k = 0; k < n; k++) if (mo_fc_last[k] && mo_fc_key[k] == key) return 1;
    return 0;
}
static int mo_fc_get(uint32_t key) {
    if (!mo_fc_px) return 0;
    int n = mo_fc_n();
    for (int k = 0; k < n; k++) if (mo_fc_last[k] && mo_fc_key[k] == key) { mo_fc_last[k] = ++mo_fc_clock; mo_upload_pend = mo_fc_px + k * 9 * 1024; mo_meta_new = mo_fc_meta[k]; return 1; }
    return 0;
}
static void mo_fc_put(uint32_t key) {
    if (!mo_upload_pend) return;
    int n = mo_fc_n();
    if (!mo_fc_px) { mo_fc_px = (uint32_t*)malloc((size_t)n * 9u * 4096u); if (!mo_fc_px) return; }
    if (mo_meta_new.n <= 0) return;   /* face texels not loaded yet (empty canvas): not kept */
    int v = 0; for (int k = 1; k < n; k++) if (mo_fc_last[k] < mo_fc_last[v]) v = k;
    memcpy(mo_fc_px + v * 9 * 1024, mo_upload_pend, 9 * 4096); mo_fc_key[v] = key; mo_fc_last[v] = ++mo_fc_clock; mo_fc_meta[v] = mo_meta_new;
    mo_upload_pend = mo_fc_px + v * 9 * 1024;
}
static void mo_frame(void) {
#ifdef MO_ON
    extern DisplayList gm_dl_hud;
    if (mo_state != 3) return;
    if (mo_upload_pend) { volatile uint32_t* d = (volatile uint32_t*)0x06600000; for (int k = 0; k < 9 * 1024; k++) d[k] = mo_upload_pend[k]; mo_upload_pend = NULL; mo_meta_cur = mo_meta_new; }
    int sel, sh, band, fade[2];
    uint32_t mot = SPK_T(); (void)mot;
    if (mo_dlg) { sel = dl_fcur_ok ? 1 : -1; sh = 0; band = -1; fade[0] = fade[1] = -1; dl_palettes(&gm_dl_hud); }   /* v1.0 dialogue hw (v1.1: face of the shown list) */
    else
    mo_classify(&gm_dl_hud, &sel, &sh, &band, fade);
    SPK_SET(SPK_MO_FLAGS, (uint32_t)(mo_state | (mo_dlg ? 8 : 0) | (dl_shown ? 16 : 0) | (gm_dl_hud.n << 8)));
    SPK_ADD(SPK_MO_CLS, SPK_T() - mot); mot = SPK_T();
    if (band >= 0) { mo_set_ramp(&gm_dl_hud.ops[band]); for (int k = 0; k < 32; k++) BG_PALETTE_SUB[mo_res[k]] = mo_ramp[k]; }
    {   /* fades: brightness decrease per scanline, ramp of the subtract colour (lum 0..255 -> EVY 0..16) */
        uint8_t tab[192]; memset(tab, 0, sizeof tab);
        for (int f = 0; f < 2; f++) { if (fade[f] < 0) continue; const DrawOp* o = &gm_dl_hud.ops[fade[f]];
            float ya = o->v[0].y, yb = o->v[3].y; int32_t ca = o->col[0], cb = o->col[3];
            int la = ((ca & 255) + ((ca >> 8) & 255) + ((ca >> 16) & 255)) / 3, lb = ((cb & 255) + ((cb >> 8) & 255) + ((cb >> 16) & 255)) / 3;
            float lo = ya < yb ? ya : yb, hi = ya < yb ? yb : ya;
            if (yb == ya) continue;
            for (int y = (int)lo; y <= (int)hi && y < 192; y++) { if (y < 0) continue;
                float t = (y + 0.5f - ya) / (yb - ya); if (t < 0) t = 0; if (t > 1) t = 1;
                int l = (int)(la + (lb - la) * t), e = (l * 16 + 127) / 255; if (e > tab[y]) tab[y] = (uint8_t)e; } }
        for (int y = 0; y < 192; y++) mo_bldy[y] = tab[y];
        REG_BLDY_SUB = mo_bldy[0];
    }
    SPK_ADD(SPK_MO_FADE, SPK_T() - mot); mot = SPK_T();
    if (sel < 0 || (mo_dlg && !dl_shown)) { mo_hide_oam(); return; }   /* v1.1: face only once panel + text are on screen */
    const DrawOp* s = mo_dlg ? &dl_fcur[1] : &gm_dl_hud.ops[sel];
    uint32_t key = ((uint32_t)(uint16_t)s->tex.img << 16) ^ (uint32_t)s->tex.id ^ ((uint32_t)s->col[0] * 2654435761u) ^
                   ((uint32_t)(int)(mo_len(s->v[1].x - s->v[0].x, s->v[1].y - s->v[0].y) * (mo_dlg ? 1 : 4) + 0.5f) << 24) ^ ((uint32_t)(int)(mo_len(s->v[3].x - s->v[0].x, s->v[3].y - s->v[0].y) * (mo_dlg ? 1 : 4) + 0.5f) << 8);
#ifdef HM_PERFLOG
    { extern uint32_t pf_dlg_rebuild; if (mo_dlg && (!mo_img_ok || key != mo_img_key)) pf_dlg_rebuild++; }
#endif
    if (!mo_img_ok || key != mo_img_key) {
        /* the frame data must be in RAM (raster_op reads it); if not yet, keep the OBJs hidden this frame */
        if (!mo_dlg || !mo_img_ok) mo_hide_oam();
        /* v2.1 SPIKES: rebuilding the mask-column / portrait OBJ image costs ~15.6 ms of software raster. On a
           frame that is already nearly full that is a dropped frame on its own (S 20-25 ms in rmPoliceHQFloor1,
           rmHouse4Middle, rmHouse3Downstairs, rmSwatDownstairs). Put it off to the next frame instead - the OBJs
           are hidden anyway while the image is not ready - but never for more than MO_DEFER_MAX frames in a row. */
        static int mo_build_lines = 250;   /* what the last rebuild really cost, in scanlines */
        /* v2.4 FIX - the dialogue portrait was never drawn at all (user report 2026-11-06).
           The v2.1 counter above was keyed on the image: `if (dkey != key) defer = 0;`. A dialogue portrait is
           ANIMATED, so `key` (sprite frame ^ colour ^ quad size) is a different value nearly every frame; the
           counter was therefore reset before it was tested, `++defer` was always 1, and the "at most 4 frames"
           deferral became permanent: mo_build_image() never ran, mo_img_ok never became 1, the OBJs stayed
           hidden by line 1530 and the slanted panel showed only its gradient. (The sweep only ever measured the
           MASK COLUMN, whose key is stable, which is why v2.1 did not catch it.)
           Now: (a) the counter counts CONSECUTIVE deferred frames and is never reset by a new key, so the
           deferral is bounded whatever the image does; (b) the dialogue portrait is not deferred at all - it has
           to appear in the same frame as its panel and text, and its cost is already bounded by the 16-entry
           mo_fc face cache; (c) a cache hit is never deferred, it is a memcpy and not a software raster.
           The mask column (mo_dlg == 0), which is what v2.1 actually measured, keeps the deferral. */
        { static int defer;
#ifndef HM_NO_SPIKES21
          if (!mo_dlg && !mo_fc_has(key) && frame_lines_used() + mo_build_lines > FRAME_DL_LINES && ++defer <= 4) {
              SPK_ADD(SPK_MO_DEFER, 1); return; }
#endif
          defer = 0; }
        if (!(mo_dlg && mo_fc_get(key))) { uint32_t b0 = plat_lines(); mo_build_image(s);
            { int bl = (int)(plat_lines() - b0); if (bl > 0) mo_build_lines = bl; }
            if (mo_dlg) mo_fc_put(key);
#ifdef HM_PERFLOG
            { extern uint32_t pf_mo_builds; pf_mo_builds++; }
#endif
        }   /* v1.3: built face images cached */
        mo_img_key = key;
        if (mo_dlg && dt_on && mo_upload_pend) {   /* v1.3 tiles: we are in the vblank: upload now, face shows this frame */
            volatile uint32_t* d = (volatile uint32_t*)0x06600000; for (int k = 0; k < 9 * 1024; k++) d[k] = mo_upload_pend[k]; mo_upload_pend = NULL; mo_meta_cur = mo_meta_new;
        } else
        if (mo_dlg && !mo_img_ok) { mo_img_ok = 1; return; }   /* v1.0: hidden until the first upload */
        mo_img_ok = 1;
    }
    SPK_ADD(SPK_MO_IMG, SPK_T() - mot); mot = SPK_T();
    mo_place(s, mo_dlg ? &dl_fcur[0] : sh >= 0 ? &gm_dl_hud.ops[sh] : NULL);
    SPK_ADD(SPK_MO_PLACE, SPK_T() - mot);
#endif
}
/* state machine (plat_present, before any texture lookup of the frame) */
static int buddy_take_upper(Buddy* b) {
    int L = b->maxlog, k1 = L - 1 - b->minlog, k0 = L - b->minlog;
    if (bget(b->bits[k0], 0)) { bset(b->bits[k0], 0, 0); bset(b->bits[k1], 0, 1); return 1; }
    if (bget(b->bits[k1], 1)) { bset(b->bits[k1], 1, 0); return 1; }
    return 0;
}
static void mo_update_state(int want) {
#ifdef MO_ON
    mo_want = want;
    if (want && mo_state == 0) {
        for (int i = 0; i < NTEX; i++) if (texs[i].used && texs[i].off >= (1 << (TEXMEM_LOG - 1))) { SPK_ADD(SPK_EV_MO, 1); tex_evict(i); }
        if (!buddy_take_upper(&tex_buddy)) return;
        mo_state = 1; mo_wait = 3;
    } else if (!want && mo_state == 1) {
        buddy_free(&tex_buddy, 1 << (TEXMEM_LOG - 1), TEXMEM_LOG - 1); mo_state = 0;
    }
#else
    (void)want;
#endif
}
/* called right after the vblank (sub_render): bank switches are safe here */
static void mo_vblank(void) {
#ifdef MO_ON
    if (mo_state == 1 && mo_want && --mo_wait <= 0) {
        if (!mo_remap[255] && !mo_res[0]) mo_tables();
        vramSetBankD(VRAM_D_SUB_SPRITE);
        mo_hide_oam();
        for (int i = 0; i < 256; i++) { int r = (i >> 5) & 7, g = (i >> 2) & 7, b = i & 3; SPRITE_PALETTE_SUB[i] = RGB15(r * 31 / 7, g * 31 / 7, b * 31 / 3); }
        SPRITE_PALETTE_SUB[1] = 0;
        REG_DISPCNT_SUB |= DISPLAY_SPR_ACTIVE | DISPLAY_SPR_1D | DISPLAY_SPR_1D_SIZE_128;
        REG_BLDCNT_SUB = BLEND_FADE_BLACK | BLEND_SRC_BG3 | BLEND_SRC_SPRITE | BLEND_SRC_BACKDROP | BLEND_DST_BG3 | BLEND_DST_BACKDROP;
        REG_BLDALPHA_SUB = 0 | (8 << 8);
        memset((void*)mo_bldy, 0, sizeof mo_bldy); REG_BLDY_SUB = 0;
        irqSet(IRQ_HBLANK, mo_hbl); irqEnable(IRQ_HBLANK);
        mo_state = 3; mo_img_ok = 0; hud_band_valid = 0; hud_dirty = 1;
        dl_shown = 0; dl_flip = 0;
        if (!dl_shadow) dl_shadow = (uint32_t*)malloc(256 * 192);
        if (dl_shadow) memcpy(dl_shadow, (const void*)subvram, 256 * 192);
    } else if (mo_state == 3 && !mo_want) {
        irqDisable(IRQ_HBLANK); REG_BLDY_SUB = 0; REG_BLDCNT_SUB = 0;
        REG_DISPCNT_SUB &= ~DISPLAY_SPR_ACTIVE;
        mo_hide_oam();
        mo_restore_palette();
        vramSetBankD(VRAM_D_TEXTURE_SLOT1);
        buddy_free(&tex_buddy, 1 << (TEXMEM_LOG - 1), TEXMEM_LOG - 1);
        mo_state = 0; hud_band_valid = 0; hud_dirty = 1;
        mo_upload_pend = NULL;
        free(mo_tiles_buf); mo_tiles_buf = NULL;
        if (gm_is_lowmem()) {
            free(mo_fc_px); mo_fc_px = NULL; memset(mo_fc_last, 0, sizeof mo_fc_last);
            free(dl_shadow); dl_shadow = NULL;
        }
    }
#endif
}

static int dl_on, dl_tagcap; static uint8_t* dl_tagk; static uint64_t dl_unsafe;   /* v1.0: tag ops of hud_list */
static int sub_frozen;            /* the pause shows the frozen gameplay frame: keep the gameplay HUD + minimap */
extern int gm_gov_q;
static int hud_budget = 48;       /* v0.7 perf: scanlines of HUD work per frame: 112 (~7 ms) when the last frame's CPU work
                                     ended within one vblank (top screen cheap, e.g. mask selection / dialogue), else 48 */
/* ---- v1.3 dialogue tiles (DIALOGUE-2): the whole dialogue screen in hardware layers, no tile rasterisation ----------
   Real DSi (v1.3 report): the v1.1 off-screen software build (~50-60 HUD tiles of raster_op per new line, the whole panel
   / text on the first frame) still lagged. While an objPhoneConversation exists, VRAM D is lent (mo_state 3) and the
   newest HUD list consists only of dialogue ops (classified every frame by dt_classify), the sub engine switches from the
   8bpp bitmap (mode 5) to tiled layers in the same 48 KB of VRAM H+I:
   - BG3 (prio 3): hud_bg backdrop as deduplicated 8bpp tiles (built once, ~60-100 tiles), uploaded on entry.
   - panel (objEffector's 2 draw_triangle_color: left edge slanted, colour depends on y): window 0 per scanline from an
     HBlank-DMA table (DMA 1 -> WIN0H: x1 = left edge, x2 = 0 = up to the right border); inside it BG3 is off and the
     backdrop colour shows, written per scanline by HBlank DMA 2 (dl_pal = the 3-3-2 lerp of phonecolor1/2). No IRQ.
   - BG2 (prio 2): opaque sprites drawn before the bars (sprPhoneLine cord) as 8bpp tiles, re-rastered only when those
     ops change (slide-in; a 2 px wide line, a few dozen 8x8 cells).
   - black bars (blackx): 64x64 black OBJs (prio 1, after the face in OAM) -> above backdrop / panel / cord, below text.
   - face + shadow: the v1.0 affine OBJs (prio 1).
   - BG0 (prio 0): text + SKIP / LOOK buttons, 4bpp tiles. Glyph images (exact raster_op output, 4 brightness levels) are
     cached per (font, uv, size, sub-pixel offset); a new line = blit of cached glyph levels into the canvas + upload of
     the touched tiles and the map (no raster_op after a glyph's first use). textcolor1 / textcolor2 = palette entries
     (bank 5: 89..92 / 93,94,95,88), buttons bank 7 (121..126); colours change every frame at zero cost.
   Everything is written right after the vblank, so face, panel, bars and text appear in the same frame. Any other op
   (fading date / level title, score text, fades) -> back to the v1.1 path (bitmap rebuilt off-screen in one go). */
#if defined(MO_ON) && !defined(HM_NO_DLGTILES)
#define DT_ON 1
#endif
#ifdef DT_ON
#define DT_R16(a) (*(volatile uint16_t*)(a))
#define DT_WIN0H 0x04001040
#define DT_T8 0x0000      /* char base 0: 8bpp tiles: 0 transparent, 1..dt_nbg-1 backdrop, then the BG2 pool (< 384) */
#define DT_T4 0x8000      /* char base 2: 4bpp text tiles, 0 transparent, 1..255 BG1 (layer 1 + buttons), 256..510 BG0 */
#define DT_M3 0x6000      /* map base 12: backdrop (maps after the 384 8bpp tiles) */
#define DT_M2 0x6800      /* map base 13: BG2 (cord) */
#define DT_M0 0x7000      /* map base 14: BG0 text layer 2 */
#define DT_M1 0x7800      /* map base 15: BG1 text layer 1 + buttons */
#define DT_NT4 256
#define DT_BARTILE 320    /* OBJ tile (128-byte units) of the 64x64 black block in VRAM D, after the 9 face pieces (36 KB) */
#define DT_GC_N 128
#define DT_BLACK 127      /* reserved entry shown black: backdrop pixels of 3-3-2 index 0 (0 = transparent in tiles) */
#define DT_NG 320
typedef struct { int ok, face, shadow, ntri, tri[2], nbar, bar[4], nx, x[8], ng, nlay; int32_t lay[2]; int16_t gi[DT_NG]; uint8_t gl[DT_NG]; } DtCls;
static uint8_t* dt_bgt; static uint16_t dt_bgmap[32 * 24]; static int dt_nbg = -1;
static uint16_t dt_tab[2][2][193] __attribute__((aligned(32)));   /* [buffer][0 = WIN0H, 1 = backdrop colour][line] */
static volatile int dt_cur, dt_dma;
static uint32_t dt_txt_sig, dt_x_sig; static int dt_force, dt_nobj;
static uint8_t* dt_cv; static uint8_t dt_cvbank[32 * 24];
static uint8_t* dt_gc; static uint32_t dt_gck[DT_GC_N]; static int dt_gcn, dt_gcrr;
static uint16_t dt_btnpal[6], dt_saved_bg3cnt, dt_saved_bldcnt;
static uint32_t dt_tiles[256 * 8];   /* 4bpp tile staging (32 B each) */
static uint16_t dt_map[32 * 32];
#ifdef HM_PERFLOG
static uint32_t pf_dt_frames, pf_dt_txt, pf_dt_x, pf_dt_max, pf_dt_t[5]; uint32_t pf_mo_builds;
#define DT_PT(k) do { uint32_t t1_ = cpuGetTiming(); pf_dt_t[k] += t1_ - t0_; t0_ = t1_; } while (0)
#else
#define DT_PT(k) do { } while (0)
#endif
static inline uint32_t dt_h(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }
static void dt_cpy(uint32_t off, const void* src, int bytes) {
    volatile uint32_t* d = (volatile uint32_t*)((uint8_t*)BG_GFX_SUB + off); const uint32_t* s = (const uint32_t*)src;
    for (int k = 0; k < bytes / 4; k++) d[k] = s[k];
}
static void dt_fill(uint32_t off, uint32_t v, int bytes) {
    volatile uint32_t* d = (volatile uint32_t*)((uint8_t*)BG_GFX_SUB + off); for (int k = 0; k < bytes / 4; k++) d[k] = v;
}
static int dt_bg_build(void) {   /* hud_bg -> deduplicated 8bpp tiles (exactly what the bitmap shows during dialogues) */
    if (dt_nbg >= 0) return dt_nbg > 0;
    dt_nbg = 0; dt_bgt = (uint8_t*)malloc(384 * 64); if (!dt_bgt) return 0;
    memset(dt_bgt, 0, 64); int n = 1; uint8_t t[64];
    for (int ty = 0; ty < 24; ty++) for (int tx = 0; tx < 32; tx++) {
        for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) { int ix = mo_remap[C332(hud_bg_px(tx * 8 + x, ty * 8 + y))]; t[y * 8 + x] = (uint8_t)(ix ? ix : DT_BLACK); }
        int k = 1; while (k < n && memcmp(dt_bgt + k * 64, t, 64)) k++;
        if (k == n) { if (n >= 256) return 0; memcpy(dt_bgt + n * 64, t, 64); n++; }
        dt_bgmap[ty * 32 + tx] = (uint16_t)k;
    }
    dt_nbg = n; return 1;
}
static void dt_arm(void) {   /* vblank: per-scanline WIN0H + backdrop colour by HBlank DMA 1 / 2 */
    DMA_CR(1) = 0; DMA_CR(2) = 0;
    if (!dt_dma) return;
    const uint16_t* w = dt_tab[dt_cur][0], *c = dt_tab[dt_cur][1];
    DT_R16(DT_WIN0H) = w[0]; BG_PALETTE_SUB[0] = c[0];
    DMA_SRC(1) = (uint32_t)(w + 1); DMA_DEST(1) = DT_WIN0H;
    DMA_CR(1) = DMA_ENABLE | DMA_REPEAT | DMA_START_HBL | DMA_16_BIT | DMA_SRC_INC | DMA_DST_FIX | 1;
    DMA_SRC(2) = (uint32_t)(c + 1); DMA_DEST(2) = (uint32_t)&BG_PALETTE_SUB[0];
    DMA_CR(2) = DMA_ENABLE | DMA_REPEAT | DMA_START_HBL | DMA_16_BIT | DMA_SRC_INC | DMA_DST_FIX | 1;
}
static inline int dt_axis(const DrawOp* o) {
    return o->v[0].y == o->v[1].y && o->v[1].x == o->v[2].x && o->v[2].y == o->v[3].y && o->v[3].x == o->v[0].x && o->v[1].x > o->v[0].x && o->v[3].y > o->v[0].y;
}
static void dt_classify(const DisplayList* l, DtCls* c) {
    memset(c, 0, offsetof(DtCls, gi)); c->face = c->shadow = -1;
    for (int i = l->n - 1; i >= 1; i--) {   /* face pair (as dlg_classify; text / buttons may overlap it: BG0 is above) */
        const DrawOp* f = &l->ops[i], *s = &l->ops[i - 1];
        if (f->op != OP_QUAD_TEX || f->tex.kind != TEX_SPRITE || f->blend != BLEND_NORMAL || f->alpha < 0.99f || (f->col[0] & 0xFFFFFF) != 0xFFFFFF) continue;
        if (s->op != OP_QUAD_TEX || s->tex.kind != TEX_SPRITE || s->tex.id != f->tex.id || s->tex.img != f->tex.img || s->blend != BLEND_NORMAL ||
            s->alpha >= 0.99f || (s->col[0] & 0xFFFFFF)) continue;
        float w = mo_len(f->v[1].x - f->v[0].x, f->v[1].y - f->v[0].y), h = mo_len(f->v[3].x - f->v[0].x, f->v[3].y - f->v[0].y);
        if (w < 4 || h < 4 || w > MO_CANVAS - 8 || h > MO_CANVAS - 8 || fabsf(mo_len(s->v[1].x - s->v[0].x, s->v[1].y - s->v[0].y) - w) > 1.0f) continue;
        c->face = i; c->shadow = i - 1; break;
    }
    for (int i = 0; i < l->n; i++) {
        if (i == c->face || i == c->shadow) continue;
        const DrawOp* o = &l->ops[i]; int32_t a1, a2; float ya, yb;
        if (o->op == OP_QUAD_TEX && (o->tex.kind == TEX_RADIAL || (o->blend == BLEND_SUB && o->tex.kind == TEX_SPRITE))) continue;   /* not drawn on the bottom screen */
        if (o->op != OP_QUAD_TEX && (o->blend == BLEND_SUB || o->blend == BLEND_ADD) && !(o->col[0] & 0xFFFFFF) && !(o->col[1] & 0xFFFFFF) &&
            !(o->col[2] & 0xFFFFFF) && (o->op == OP_TRI_COL || !(o->col[3] & 0xFFFFFF))) continue;
        int afterface = c->face >= 0 && i > c->face;
        if (dl_panel_tri(o, &a1, &a2, &ya, &yb)) {
            if (c->ntri >= 2 || c->nx || c->nbar || c->ng || afterface) return;
            c->tri[c->ntri++] = i; continue;
        }
        if (o->op == OP_QUAD_COL && o->blend == BLEND_NORMAL && o->alpha >= 1.0f && dt_axis(o) && !(o->col[0] & 0xFFFFFF) && !(o->col[1] & 0xFFFFFF) &&
            !(o->col[2] & 0xFFFFFF) && !(o->col[3] & 0xFFFFFF) && o->v[0].x <= 0.5f && o->v[1].x >= 255.5f) {
            if (!(o->v[0].y <= 0.5f || o->v[2].y >= 191.5f) || c->nbar >= 4 || c->ng || afterface) return;
            c->bar[c->nbar++] = i; continue;
        }
        if (dl_font_ok(o) && dt_axis(o) && o->v[1].x - o->v[0].x <= 31 && o->v[3].y - o->v[0].y <= 31) {
            if (c->face >= 0 && !afterface) return;
            int32_t col = o->col[0] & 0xFFFFFF; int L = 0; while (L < c->nlay && c->lay[L] != col) L++;
            if (L == c->nlay) { if (L >= 2) return; c->lay[c->nlay++] = col; }
            if (c->ng >= DT_NG) return;
            c->gi[c->ng] = (int16_t)i; c->gl[c->ng] = (uint8_t)L; c->ng++; continue;
        }
        if (o->op == OP_QUAD_TEX && o->tex.kind == TEX_SPRITE && dl_op_safe(o)) {
            if (c->nbar || c->ng || afterface || c->nx >= 8) return;
            c->x[c->nx++] = i; continue;
        }
        return;   /* anything else: software path */
    }
    c->ok = 1;
}
/* glyph levels (0 transparent, 1..4) of one font op, exact raster_op output; cached */
static const uint8_t* dt_glyph(const DrawOp* o, int ix, int iy, int* pw, int* ph) {
    int w = (int)ceilf(o->v[1].x) - ix, h = (int)ceilf(o->v[3].y) - iy;
    if (w <= 0 || h <= 0 || w > 32 || h > 32) return NULL;
    uint32_t k = dt_h(2166136261u, (uint32_t)(uint16_t)o->tex.id | ((uint32_t)o->tex.pad << 16));
    k = dt_h(k, PFBITS(o->v[0].u)); k = dt_h(k, PFBITS(o->v[0].v)); k = dt_h(k, PFBITS(o->v[2].u)); k = dt_h(k, PFBITS(o->v[2].v));
    k = dt_h(k, PFBITS(o->v[0].x - ix)); k = dt_h(k, PFBITS(o->v[0].y - iy)); k = dt_h(k, PFBITS(o->v[1].x - ix)); k = dt_h(k, PFBITS(o->v[3].y - iy)); k |= 1;
    *pw = w; *ph = h;
    for (int e = 0; e < dt_gcn; e++) if (dt_gck[e] == k) return dt_gc + e * 1024;
    static uint16_t sc[32 * 32]; memset(sc, 0, sizeof sc);
    DrawOp c = *o; for (int q = 0; q < 4; q++) { c.v[q].x -= ix; c.v[q].y -= iy; c.col[q] = (int32_t)((c.col[q] & ~0xFFFFFF) | 0xFFFFFF); }
    RTarget r = { 32, 32, sc, NULL, 0, 0, 32, 32 };
    raster_op(&r, &c);
#ifdef HM_PERFLOG
    pf_dt_t[4] += 60 * 335;   /* glyph rasters */
#endif
    int e = dt_gcn < DT_GC_N ? dt_gcn++ : (dt_gcrr++ % DT_GC_N);
    uint8_t* g = dt_gc + e * 1024; int any = 0;
    for (int i = 0; i < 32 * 32; i++) { uint16_t v = sc[i];
        if (!(v & 0x8000)) { g[i] = 0; continue; }
        int m = v & 31, gg = (v >> 5) & 31, b = (v >> 10) & 31; if (gg > m) m = gg; if (b > m) m = b;
        int q = (m * 4 + 15) / 31 - 1; if (q < 0) q = 0; if (q > 3) q = 3; g[i] = (uint8_t)(q + 1); any = 1; }
    dt_gck[e] = any ? k : 0;   /* a blank result (texels not loaded yet) is not kept */
    return g;
}
static int dt_button(int which, int st, uint8_t v0) {   /* SKIP / LOOK into the canvas (bank 7, values v0..v0+2) */
    int X0 = which ? LOOK_X0 : SKIP_X0, Y0 = which ? LOOK_Y0 : SKIP_Y0, X1 = which ? LOOK_X1 : SKIP_X1, Y1 = which ? LOOK_Y1 : SKIP_Y1;
    for (int y = Y0; y <= Y1; y++) memset(hudbuf + y * 256 + X0, 0, (X1 - X0 + 1) * 2);
    if (which) hud_look_button(st, X0, Y0, X1 + 1, Y1 + 1); else hud_skip_button(st, X0, Y0, X1 + 1, Y1 + 1);
    int nc = 0; uint16_t* pal = dt_btnpal + (which ? 3 : 0);
    for (int y = Y0; y <= Y1; y++) for (int x = X0; x <= X1; x++) {
        uint16_t v = hudbuf[y * 256 + x]; if (!(v & 0x8000)) continue;
        v &= 0x7FFF; int k = 0; while (k < nc && pal[k] != v) k++;
        if (k == nc) { if (nc >= 3) return 0; pal[nc++] = v; }
        dt_cv[y * 256 + x] = (uint8_t)(v0 + k);
        uint8_t* bk = &dt_cvbank[(y >> 3) * 32 + (x >> 3)]; if (*bk != 0xFF && *bk != 7) return 0; *bk = 7;
    }
    return 1;
}
/* one text layer: L = 0 (textcolor1 + buttons) -> BG1, L = 1 (textcolor2, swaying by whole pixels) -> BG0. The layer is
   composed relative to its first glyph; a pure translation of the whole layer (the sway) only moves the BG scroll. */
static int dt_cx[2], dt_cy[2], dt_rx[2], dt_ry[2]; static uint32_t dt_lsig[2], dt_lraw[2];
static int dt_layer(const DisplayList* l, const DtCls* c, int L, int look_st, int skip_st) {
    int rx = 0, ry = 0, have = 0;
    uint32_t raw = dt_h(0x7654321u + L, L ? 0u : (uint32_t)(look_st * 8 + skip_st));   /* exact op geometry (no float math) */
    for (int g = 0; g < c->ng; g++) { if (c->gl[g] != L) continue; const DrawOp* o = &l->ops[c->gi[g]];
        raw = dt_h(raw, (uint32_t)(uint16_t)o->tex.id ^ ((uint32_t)o->tex.pad << 24));
        raw = dt_h(raw, PFBITS(o->v[0].x)); raw = dt_h(raw, PFBITS(o->v[0].y)); raw = dt_h(raw, PFBITS(o->v[2].x)); raw = dt_h(raw, PFBITS(o->v[2].y));
        raw = dt_h(raw, PFBITS(o->v[0].u)); raw = dt_h(raw, PFBITS(o->v[0].v)); }
    uint32_t sig = dt_lsig[L];
    if (raw == dt_lraw[L] && !dt_force) { rx = dt_rx[L]; ry = dt_ry[L]; goto scroll; }
    sig = dt_h(0x1234567u + L, L ? 0u : (uint32_t)(look_st * 8 + skip_st));
    for (int gg = 0; gg < c->ng; gg++) { if (c->gl[gg] != L) continue; const DrawOp* o = &l->ops[c->gi[gg]];
        int ix = (int)floorf(o->v[0].x), iy = (int)floorf(o->v[0].y);
        if (!have) { have = 1; rx = ix; ry = iy; }
        sig = dt_h(sig, (uint32_t)(uint16_t)o->tex.id ^ ((uint32_t)o->tex.pad << 24));
        sig = dt_h(sig, (uint32_t)(ix - rx) * 65599u ^ (uint32_t)(iy - ry)); sig = dt_h(sig, PFBITS(o->v[0].x - ix)); sig = dt_h(sig, PFBITS(o->v[0].y - iy));
        sig = dt_h(sig, PFBITS(o->v[2].x - ix)); sig = dt_h(sig, PFBITS(o->v[2].y - iy));
        sig = dt_h(sig, PFBITS(o->v[0].u)); sig = dt_h(sig, PFBITS(o->v[0].v)); sig = dt_h(sig, PFBITS(o->v[2].u)); sig = dt_h(sig, PFBITS(o->v[2].v)); }
    dt_lraw[L] = raw; dt_rx[L] = rx; dt_ry[L] = ry;
    if (sig != dt_lsig[L] || dt_force) {
        memset(dt_cv, 0, 256 * 192); memset(dt_cvbank, 0xFF, sizeof dt_cvbank);
        for (int gg = 0; gg < c->ng; gg++) { if (c->gl[gg] != L) continue; const DrawOp* o = &l->ops[c->gi[gg]];
            int ix = (int)floorf(o->v[0].x), iy = (int)floorf(o->v[0].y), w, h;
            const uint8_t* g = dt_glyph(o, ix, iy, &w, &h); if (!g) return 0;
            for (int y = 0; y < h; y++) { int sy = iy + y; if ((unsigned)sy >= 192) continue;
                for (int x = 0; x < w; x++) { int sx = ix + x, q = g[y * 32 + x]; if (!q || (unsigned)sx >= 256) continue;
                    dt_cv[sy * 256 + sx] = (uint8_t)(L ? (q < 4 ? 12 + q : 8) : 8 + q);
                    dt_cvbank[(sy >> 3) * 32 + (sx >> 3)] = 5; } }
        }
        if (!L && skip_st && !dt_button(0, skip_st, 9)) return 0;
        if (!L && look_st && !dt_button(1, look_st, 12)) return 0;
        int base = L ? 256 : 1, n = base; memset(dt_map, 0, sizeof dt_map);
        for (int t = 0; t < 32 * 24; t++) {
            if (dt_cvbank[t] == 0xFF) continue;
            if (n >= base + 255) return 0;
            uint32_t* d = dt_tiles + (n - base) * 8; const uint8_t* s = dt_cv + (t >> 5) * 8 * 256 + (t & 31) * 8;
            for (int y = 0; y < 8; y++, s += 256) { uint32_t wv = 0; for (int x = 0; x < 8; x++) wv |= (uint32_t)(s[x] & 15) << (x * 4); d[y] = wv; }
            dt_map[t] = (uint16_t)(n | (dt_cvbank[t] << 12)); n++;
        }
        dt_cpy(DT_T4 + base * 32, dt_tiles, (n - base) * 32);
        dt_cpy(L ? DT_M0 : DT_M1, dt_map, sizeof dt_map);
        dt_lsig[L] = sig; dt_cx[L] = rx; dt_cy[L] = ry;
#ifdef HM_PERFLOG
        pf_dt_txt++;
#endif
    }
scroll:   /* screen = map - OFS */
    DT_R16(L ? 0x04001010 : 0x04001014) = (uint16_t)((dt_cx[L] - rx) & 511);
    DT_R16(L ? 0x04001012 : 0x04001016) = (uint16_t)((dt_cy[L] - ry) & 511);
    return 1;
}
static int dt_text(const DisplayList* l, const DtCls* c, int look_st, int skip_st) {
    return dt_layer(l, c, 0, look_st, skip_st) && dt_layer(l, c, 1, 0, 0);
}
static int dt_xlayer(const DisplayList* l, const DtCls* c) {   /* BG2: opaque sprites under the bars (phone cord) */
    uint32_t sig = 0x9E3779B9u ^ (uint32_t)c->nx;
    for (int k = 0; k < c->nx; k++) sig = dt_h(sig, hud_hash_op(&l->ops[c->x[k]]));
    if (sig == dt_x_sig && !dt_force) return 1;
    int bx0 = 256, by0 = 192, bx1 = 0, by1 = 0;
    for (int k = 0; k < c->nx; k++) { const DrawOp* o = &l->ops[c->x[k]];
        for (int q = 0; q < 4; q++) { int x = (int)floorf(o->v[q].x), y = (int)floorf(o->v[q].y);
            if (x < bx0) bx0 = x; if (x + 2 > bx1) bx1 = x + 2; if (y < by0) by0 = y; if (y + 2 > by1) by1 = y + 2; } }
    if (bx0 < 0) bx0 = 0; if (by0 < 0) by0 = 0; if (bx1 > 256) bx1 = 256; if (by1 > 192) by1 = 192;
    bx0 &= ~7; by0 &= ~7; bx1 = (bx1 + 7) & ~7; by1 = (by1 + 7) & ~7;
    memset(dt_map, 0, sizeof dt_map);
    int n = dt_nbg;
    if (bx1 > bx0 && by1 > by0) {
        for (int y = by0; y < by1; y++) memset(hudbuf + y * 256 + bx0, 0, (bx1 - bx0) * 2);
        RTarget r = { 256, 192, hudbuf, NULL, bx0, by0, bx1, by1 };
        for (int k = 0; k < c->nx; k++) raster_op(&r, &l->ops[c->x[k]]);
        static uint32_t tb[16];
        for (int ty = by0 >> 3; ty < by1 >> 3; ty++) for (int tx = bx0 >> 3; tx < bx1 >> 3; tx++) {
            int any = 0; uint8_t* t8 = (uint8_t*)tb;
            for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) { uint16_t v = hudbuf[(ty * 8 + y) * 256 + tx * 8 + x];
                int ix = 0; if (v & 0x8000) { ix = mo_remap[C332(v)]; if (!ix) ix = DT_BLACK; any = 1; } t8[y * 8 + x] = (uint8_t)ix; }
            if (!any) continue;
            if (n >= 384) return 0;
            dt_cpy(DT_T8 + n * 64, tb, 64); dt_map[ty * 32 + tx] = (uint16_t)n; n++;
        }
    }
    dt_cpy(DT_M2, dt_map, sizeof dt_map);
    dt_x_sig = sig;
#ifdef HM_PERFLOG
    pf_dt_x++;
#endif
    return 1;
}
static void dt_panel(const DisplayList* l, const DtCls* c, uint16_t* win, uint16_t* col, const uint16_t* prevwin) {
    static PVert pv[2][3]; static int pn = -1;   /* geometry of the last table (static after the slide-in) */
    int same = pn == c->ntri;
    for (int k = 0; k < c->ntri && same; k++) same = !memcmp(pv[k], l->ops[c->tri[k]].v, sizeof pv[k]);
    if (same) { memcpy(win, prevwin, 193 * 2); for (int y = 0; y < 192; y++) col[y] = dl_pal[y]; col[192] = col[191]; return; }
    pn = c->ntri; for (int k = 0; k < c->ntri; k++) memcpy(pv[k], l->ops[c->tri[k]].v, sizeof pv[k]);
    /* per scanline x span of each triangle (pixel centres), integer 16.16 stepping: 3 float setups per edge only */
    int32_t ex0[2][3], exk[2][3], ey0[2][3], ey1[2][3]; int ne[2] = { 0, 0 };
    for (int k = 0; k < c->ntri; k++) { const DrawOp* o = &l->ops[c->tri[k]];
        for (int e = 0; e < 3; e++) { const PVert* p = &o->v[e], *q = &o->v[(e + 1) % 3];
            if (p->y == q->y) continue;
            const PVert* a = p->y < q->y ? p : q, *b = p->y < q->y ? q : p;
            float kx = (b->x - a->x) / (b->y - a->y); int n = ne[k]++;
            exk[k][n] = (int32_t)(kx * 65536.0f); ex0[k][n] = (int32_t)((a->x + (0.5f - a->y) * kx) * 65536.0f);   /* x at row 0 centre */
            ey0[k][n] = (int32_t)ceilf(a->y - 0.5f); ey1[k][n] = (int32_t)ceilf(b->y - 0.5f);                      /* rows yc in [a.y, b.y) */
        } }
    for (int y = 0; y < 192; y++) {
        int lo[2], hi[2], ns = 0;
        for (int k = 0; k < c->ntri; k++) { int32_t a = 0x7FFFFFFF, b = -0x7FFFFFFF;
            for (int n = 0; n < ne[k]; n++) { if (y < ey0[k][n] || y >= ey1[k][n]) continue;
                int32_t x = ex0[k][n] + y * exk[k][n]; if (x < a) a = x; if (x > b) b = x; }
            if (b > a) { lo[ns] = (a - 32768 + 65535) >> 16; hi[ns] = (b - 32768 + 65535) >> 16; if (hi[ns] > lo[ns]) ns++; } }
        int xl = 256;
        for (int k = 0; k < ns; k++) if (hi[k] >= 256) { xl = lo[k];
            for (int j = 0; j < ns; j++) if (j != k && hi[j] >= xl && lo[j] < xl) xl = lo[j]; }
        if (xl < 1) xl = 1;
        win[y] = (uint16_t)(xl < 256 ? xl << 8 : 0);   /* x1 = edge, x2 = 0: [xl, 256); x1 = x2 = 0: empty */
        col[y] = dl_pal[y];
    }
    win[192] = win[191]; col[192] = col[191];
}
static void dt_bars(const DisplayList* l, const DtCls* c) {   /* 64x64 black OBJs at OAM 18.. (priority 1) */
    int n = 18;
    for (int k = 0; k < c->nbar; k++) { const DrawOp* o = &l->ops[c->bar[k]];
        int ya = (int)ceilf(o->v[0].y - 0.5f), yb = (int)ceilf(o->v[2].y - 0.5f); if (ya < 0) ya = 0; if (yb > 192) yb = 192;
        if (yb <= ya) continue;
        int top = o->v[0].y <= 0.5f;
        for (int r = 0; r < 4; r++) { int y = top ? yb - 64 * (r + 1) : ya + 64 * r;
            if (top ? y + 64 <= ya : y >= yb) break;
            for (int cx = 0; cx < 4 && n < 120; cx++, n++) { volatile uint16_t* e = MO_OAM + n * 4;
                e[0] = (uint16_t)((y & 0xFF) | 0x2000); e[1] = (uint16_t)((cx * 64) | (3 << 14)); e[2] = (uint16_t)(DT_BARTILE | (1 << 10)); } }
    }
    for (int k = n; k < dt_nobj; k++) MO_OAM[k * 4] = 0x0200;
    dt_nobj = n;
}
static int dt_enter(void) {
    if (!dt_bg_build()) return 0;
    if (!dt_cv) dt_cv = (uint8_t*)malloc(256 * 192);
    if (!dt_gc) dt_gc = (uint8_t*)malloc(DT_GC_N * 1024);
    if (!dt_cv || !dt_gc) return 0;
    dt_cpy(DT_T8, dt_bgt, dt_nbg * 64); dt_fill(DT_T4, 0, 32); dt_fill(DT_T4 + 256 * 32, 0, 32);
    memset(dt_map, 0, sizeof dt_map); memcpy(dt_map, dt_bgmap, sizeof dt_bgmap); dt_cpy(DT_M3, dt_map, sizeof dt_map);
    dt_fill(DT_M2, 0, 2048); dt_fill(DT_M0, 0, 2048); dt_fill(DT_M1, 0, 2048);
    { volatile uint32_t* d = (volatile uint32_t*)(0x06600000 + DT_BARTILE * 128); for (int k = 0; k < 1024; k++) d[k] = 0x01010101u; }
    irqDisable(IRQ_HBLANK);   /* the v1.0 per-scanline IRQ is not needed (DMA) */
    dt_saved_bg3cnt = REG_BG3CNT_SUB; dt_saved_bldcnt = REG_BLDCNT_SUB;
    REG_BG0CNT_SUB = (uint16_t)(0 | (2 << 2) | (14 << 8));
    REG_BG1CNT_SUB = (uint16_t)(0 | (2 << 2) | (15 << 8));
    REG_BG2CNT_SUB = (uint16_t)(2 | (0 << 2) | (1 << 7) | (13 << 8));
    REG_BG3CNT_SUB = (uint16_t)(3 | (0 << 2) | (1 << 7) | (12 << 8));
    DT_R16(0x04001010) = 0; DT_R16(0x04001012) = 0; DT_R16(0x04001014) = 0; DT_R16(0x04001016) = 0; DT_R16(0x04001018) = 0; DT_R16(0x0400101A) = 0; DT_R16(0x0400101C) = 0; DT_R16(0x0400101E) = 0;
    DT_R16(0x04001044) = 192;                               /* WIN0V: lines 0..191 */
    DT_R16(0x04001048) = 0x01 | 0x02 | 0x04 | 0x10 | 0x20;  /* WININ (window 0 = panel): BG0, BG1, BG2, OBJ, effects; no BG3 */
    DT_R16(0x0400104A) = 0x01 | 0x02 | 0x04 | 0x08 | 0x10 | 0x20;  /* WINOUT: everything */
    REG_BLDCNT_SUB = BLEND_DST_BG0 | BLEND_DST_BG1 | BLEND_DST_BG2 | BLEND_DST_BG3 | BLEND_DST_BACKDROP;   /* semi-transparent shadow OBJs only */
    REG_BLDY_SUB = 0;
    BG_PALETTE_SUB[DT_BLACK] = 0;
    dt_tab[dt_cur][0][0] = 0;
    REG_DISPCNT_SUB = (REG_DISPCNT_SUB & ~0xFF07u) | MODE_0_2D | DISPLAY_BG0_ACTIVE | DISPLAY_BG1_ACTIVE | DISPLAY_BG2_ACTIVE | DISPLAY_BG3_ACTIVE | DISPLAY_SPR_ACTIVE | DISPLAY_WIN0_ON;
    dt_on = 1; dt_rebuild = 0; dt_force = 1; dt_nobj = 18;
    return 1;
}
static void dt_leave(void) {
    dt_on = 0; dt_dma = 0; DMA_CR(1) = 0; DMA_CR(2) = 0;
    REG_BG3CNT_SUB = dt_saved_bg3cnt;
    for (int k = 18; k < dt_nobj; k++) MO_OAM[k * 4] = 0x0200;
    dt_nobj = 18;
    /* bitmap mode back, BG3 hidden until the v1.1 path has rebuilt the whole bitmap off-screen (flip in sub_render) */
    REG_DISPCNT_SUB = (REG_DISPCNT_SUB & ~0xEF07u) | MODE_5_2D;
    BG_PALETTE_SUB[0] = 0;
    if (mo_state == 3) { mo_restore_palette(); REG_BLDCNT_SUB = dt_saved_bldcnt; irqEnable(IRQ_HBLANK); }
    hud_band_valid = 0; hud_dirty = 1; dl_shown = 0; dl_flip = 0; dl_fcur_ok = 0; dl_fupd = 0;
    if (!dl_shadow) dl_shadow = (uint32_t*)malloc(256 * 192);
    dt_rebuild = dl_shadow != NULL;
    if (!dt_rebuild) REG_DISPCNT_SUB |= DISPLAY_BG3_ACTIVE;
}
/* per drawn frame, right after the vblank (sub_render): returns 1 when the tile layers show this frame */
static int dt_frame(int look_st, int skip_st) {
    extern DisplayList gm_dl_hud;
    DtCls c; int want = mo_state == 3 && mo_dlg && !sub_frozen;
    if (!dt_on && mo_dlg && mo_state == 1 && !sub_frozen && !dl_shown) {   /* VRAM D being handed over (<= 3 frames): keep the */
        dt_classify(&gm_dl_hud, &c); if (c.ok) return 1;                    /* old screen, no software build, all appears at once */
    }
    if (want) { dt_classify(&gm_dl_hud, &c); want = c.ok; }
    if (want && !dt_on) {
        int v = REG_VCOUNT;   /* switch only inside the vblank (else the bitmap would show the new tile data for a few lines) */
        if (v < 192 || v >= 258) { if (!dl_shown) return 1; want = 0; }
        else if (!dt_enter()) want = 0;
    }
    if (!want) { if (dt_on) dt_leave(); return 0; }
#ifdef HM_PERFLOG
    uint32_t t0 = cpuGetTiming();
#endif
    uint32_t t0_ = cpuGetTiming(); (void)t0_;
    if (!dt_text(&gm_dl_hud, &c, look_st, skip_st)) { dt_leave(); return 0; }
    DT_PT(0);
    if (!dt_xlayer(&gm_dl_hud, &c)) { dt_leave(); return 0; }
    DT_PT(1);
    dt_force = 0;
    if (c.face >= 0) { dl_fcur[0] = gm_dl_hud.ops[c.shadow]; dl_fcur[1] = gm_dl_hud.ops[c.face]; dl_fcur_ok = 1; } else dl_fcur_ok = 0;
    dl_shown = 1; dl_flip = 0; dl_fupd = 0; hud_pending = 0; hud_mmpend = 0;
    mo_frame();   /* face OBJs + dl_palettes (text entries 89..95 / 120, dl_pal) */
    DT_PT(2);
    BG_PALETTE_SUB[88] = BG_PALETTE_SUB[120];   /* layer 2, full brightness (bank 5 value 8) */
    for (int k = 0; k < 6; k++) BG_PALETTE_SUB[121 + k] = dt_btnpal[k];
    BG_PALETTE_SUB[DT_BLACK] = 0;
    dt_bars(&gm_dl_hud, &c);
#ifdef HM_PERFLOG
    {   /* OBJ render cycles per scanline (GBATEK: normal = width, affine = 2 * box width + 10) */
        static uint16_t cyc[192]; memset(cyc, 0, sizeof cyc);
        static const uint8_t sw[3][4] = { { 8, 16, 32, 64 }, { 16, 32, 32, 64 }, { 8, 8, 16, 32 } }, shh[3][4] = { { 8, 16, 32, 64 }, { 8, 8, 16, 32 }, { 16, 32, 32, 64 } };
        for (int k = 0; k < dt_nobj; k++) { uint16_t a0 = MO_OAM[k * 4], a1 = MO_OAM[k * 4 + 1];
            int aff = a0 & 0x100, dbl = aff && (a0 & 0x200); if (!aff && (a0 & 0x200)) continue;
            int shp = (a0 >> 14) & 3, sz = a1 >> 14; if (shp == 3) continue;
            int w = sw[shp][sz] << (dbl ? 1 : 0), h = shh[shp][sz] << (dbl ? 1 : 0), y = a0 & 0xFF;
            int cost = aff ? 2 * w + 10 : w;
            for (int r = 0; r < h; r++) { int yy = (y + r) & 0xFF; if (yy < 192) cyc[yy] += cost; } }
        for (int y = 0; y < 192; y++) if (cyc[y] > pf_oc_max) pf_oc_max = cyc[y];
    }
#endif
    int nb = dt_cur ^ 1;
    dt_panel(&gm_dl_hud, &c, dt_tab[nb][0], dt_tab[nb][1], dt_tab[dt_cur][0]);
    DC_FlushRange(dt_tab[nb], sizeof dt_tab[nb]);
    DT_PT(3);
    dt_cur = nb; dt_dma = 1;
    { int v = REG_VCOUNT; if (v >= 192 && v < 261) dt_arm(); }   /* still in the vblank: this frame */
#ifdef HM_PERFLOG
    pf_dt_frames++; { uint32_t d = cpuGetTiming() - t0; if (d > pf_dt_max) pf_dt_max = d; }
#endif
    return 1;
}
#endif
#define HUD_BANDS_PER_CALL 6
#ifdef HM_PERFLOG
static uint32_t pf_hud_tiles, pf_hud_kind[16], pf_hud_conv;
static uint32_t pf_th[48];
static uint32_t pf_sub[8];   /* v1.5 render: sub_render stage ticks: 0 op pass, 1 minimap, 2 tile cache find, 3 tile bg+raster, 4 convert, 5 cache store, 6 total */
#define SZ0() uint32_t __sz = cpuGetTiming()
#define SZ1(k) do { uint32_t __n = cpuGetTiming(); pf_sub[k] += __n - __sz; __sz = __n; } while (0)
uint32_t pf_dlg_rebuild;   /* v1.0: dialogue portrait OBJ image rebuilds */   /* v0.7 perf: tiles rendered, raster time per op kind */
#else
#define SZ0()
#define SZ1(k)
#endif
static void sub_render(void) {
    uint32_t srt = SPK_T();
    mo_vblank();
    SPK_ADD(SPK_SR_MOV, SPK_T() - srt); srt = SPK_T();
#ifdef DT_ON
    {   /* v1.3 dialogue tiles: the whole dialogue screen in hardware layers (no HUD tile pass while they show) */
        int lst = (look_vis && gm_hud_mode && !sub_frozen) ? 1 + look_on + ((look_touch && touching) ? 2 : 0) : 0;
        int sst = (skip_vis && gm_hud_mode && !sub_frozen) ? 1 + ((skip_touch && touching) ? 1 : 0) : 0;
        if (dt_frame(lst, sst)) { SPK_ADD(SPK_SR_DT, SPK_T() - srt); return; }
    }
#endif
    SPK_ADD(SPK_SR_DT, SPK_T() - srt); srt = SPK_T();
    if (dl_flip && dl_shadow && (mo_dlg || dt_rebuild)) {   /* v1.1: completed dialogue screen -> VRAM in one go (vblank) */
        volatile uint32_t* d = (volatile uint32_t*)subvram; for (int k = 0; k < 256 * 192 / 4; k++) d[k] = dl_shadow[k];
        dl_shown = 1;
        if (dt_rebuild) { dt_rebuild = 0; REG_DISPCNT_SUB |= DISPLAY_BG3_ACTIVE; }   /* v1.3: bitmap back after the tile layers */
#ifdef HM_PERFLOG
        pf_dl_flips++;
#endif
    }
    dl_flip = 0;
    if (dl_fupd) { dl_fupd = 0; dl_fcur_ok = dl_fstage_ok && mo_state == 3 && mo_dlg; if (dl_fcur_ok) { dl_fcur[0] = dl_fstage[0]; dl_fcur[1] = dl_fstage[1]; } }
    SPK_ADD(SPK_SR_FLIP, SPK_T() - srt); srt = SPK_T();
    mo_frame();   /* v0.9 perf-render: mask column in hardware */
    SPK_ADD(SPK_SR_MOF, SPK_T() - srt);
    int sub_game = gm_hud_mode || sub_frozen;
#ifdef OBJ_objMaskMenu
    /* v0.7 content: no minimap over the mask selection (its mask column / names use the left side) */
    if (sub_game && !sub_frozen && gm_first(OBJ_objMaskMenu) != &gm_dummy) sub_game = 0;
#endif
    /* v0.8 bugfix: no minimap while dead ("YOU'RE DEAD!" / "R TO RESTART!" were partly under it) nor during a
       dialogue (long lines / portrait text have the whole bottom screen) */
#if defined(OBJ_objPlayerDead) && defined(OBJ_objPlayer)
    if (sub_game && !sub_frozen && gm_first(OBJ_objPlayer) == &gm_dummy &&
        (gm_first(OBJ_objPlayerDead) != &gm_dummy
#ifdef OBJ_objPlayerBombDead
         || gm_first(OBJ_objPlayerBombDead) != &gm_dummy
#endif
        )) sub_game = 0;
#endif
#ifdef OBJ_objPhoneConversation
    if (sub_game && !sub_frozen && gm_first(OBJ_objPhoneConversation) != &gm_dummy) sub_game = 0;
#endif
#ifdef HM_DEBUGCON
    if (hud_dirty) { static int cnt; if (++cnt == 30) { cnt = 0; printf("HUD n%d", hud_list.n);
        for (int k = 0; k < 16; k++) if (hud_profn[k]) printf(" %d:%lu/%lu", k, (unsigned long)(hud_prof[k] / 30 / 33514), (unsigned long)(hud_profn[k] / 30));
        printf("\n"); memset(hud_prof, 0, sizeof hud_prof); memset(hud_profn, 0, sizeof hud_profn); } }
#endif
    /* v0.7 ui: LOOK button state; a change re-renders only the tiles under the button */
    int look_st = (look_vis && gm_hud_mode && !sub_frozen) ? 1 + look_on + ((look_touch && touching) ? 2 : 0) : 0;
    { static int last_st = -1;
      if (look_st != last_st) {
          last_st = look_st;
          for (int b = LOOK_Y0 >> 4; b <= LOOK_Y1 >> 4; b++) for (int c = LOOK_X0 >> 6; c <= LOOK_X1 >> 6; c++) hud_pending |= 1ull << (b * HUD_COLS + c);
      }
    }
    int skip_st = (skip_vis && gm_hud_mode && !sub_frozen) ? 1 + ((skip_touch && touching) ? 1 : 0) : 0;
    { static int last_sk = -1;
      if (skip_st != last_sk) {
          last_sk = skip_st;
          for (int b = SKIP_Y0 >> 4; b <= SKIP_Y1 >> 4; b++) for (int c = SKIP_X0 >> 6; c <= SKIP_X1 >> 6; c++) hud_pending |= 1ull << (b * HUD_COLS + c);
      } }
    int rest_st = (rest_vis && gm_hud_mode && !sub_frozen) ? 1 + ((rest_touch && touching) ? 1 : 0) : 0;
    { static int last_rs = -1;
      if (rest_st != last_rs) {
          last_rs = rest_st;
          for (int b = REST_Y0 >> 4; b <= REST_Y1 >> 4; b++) for (int c = REST_X0 >> 6; c <= REST_X1 >> 6; c++) hud_pending |= 1ull << (b * HUD_COLS + c);
      } }
    static uint8_t* opb; static int opb_cap;   /* per op: first/last band, first/last column (0xFF = skipped) */
    SZ0();
    if (hud_dirty) {
        hud_dirty = 0;
        static int mm_tick, last_mode = -1;
        uint32_t bh[HUD_TILES];
        /* v2.3 OOM: opb[i*4..+3] is indexed for every HUD op below; without it the whole tile pass is skipped
           (the bottom screen keeps the previous frame) rather than reading/writing past the array. */
        if ((opb_cap < hud_list.n || !opb) && !GM_GROW(opb, opb_cap, hud_list.n + 64, uint32_t)) { opb_cap = 0; hud_list.n = 0; }
        for (int b = 0; b < HUD_TILES; b++) bh[b] = 0x9E3779B9u * (b + 1);
        /* v0.7 perf: blk[t] = tile t is entirely opaque black since the last op touching it. A subtractive op
           on such a tile is a no-op (black - x = black, exact in raster_op), so it does not enter the tile's
           hash: the mask menu's random(4)-high subtract bars over the black letterbox no longer dirty every
           tile every frame. The op is still rasterized when the tile re-renders for another reason. */
        uint8_t blk[HUD_TILES]; memset(blk, 0, sizeof blk);
        uint64_t nocache = 0;
        uint64_t presplit = ~0ull;   /* tiles still in their background-op prefix */
        if (mo_state == 3 && mo_dlg) { dlg_classify(&hud_list, &mo_sel_i, &mo_sh_i); mo_band_i = -1; mo_fade_i[0] = mo_fade_i[1] = -1;
            dl_fstage_ok = mo_sel_i >= 0; if (dl_fstage_ok) { dl_fstage[0] = hud_list.ops[mo_sh_i]; dl_fstage[1] = hud_list.ops[mo_sel_i]; } }
        else if (mo_state == 3) mo_classify(&hud_list, &mo_sel_i, &mo_sh_i, &mo_band_i, mo_fade_i);
        else { mo_sel_i = mo_sh_i = mo_band_i = -1; mo_fade_i[0] = mo_fade_i[1] = -1; }
        for (int t = 0; t < HUD_TILES; t++) { hud_split[t] = (int16_t)hud_list.n; hud_pre_h[t] = 0x811C9DC5u; }
        /* v1.0 dialogue hw: tag ops (panel triangles, the 2 dialogue text layers) and the tiles where something reads
           the destination over a tag after it (dl_unsafe: those tiles draw the tag ops normally) */
        dl_on = mo_state == 3 && mo_dlg; dl_unsafe = 0;
        if (dl_on) {
            if (dl_tagcap < hud_list.n || !dl_tagk) GM_GROW(dl_tagk, dl_tagcap, hud_list.n + 64, uint8_t);   /* v2.3 OOM */
            if (!dl_tagk || dl_tagcap < hud_list.n) dl_on = 0;
        }
        if (dl_on) {
            int32_t p1 = 0, p2 = 0, tc[2]; float pyt = 0, pyb = 0; int havep = 0, ntc = 0; uint64_t tagged = 0;
            for (int i = 0; i < hud_list.n; i++) {
                const DrawOp* op = &hud_list.ops[i]; dl_tagk[i] = 0;
                if (i == mo_sel_i || i == mo_sh_i) continue;
                if (op->op == OP_QUAD_TEX && (op->tex.kind == TEX_RADIAL || (op->blend == BLEND_SUB && op->tex.kind == TEX_SPRITE))) continue;
                if (op->op != OP_QUAD_TEX && (op->blend == BLEND_SUB || op->blend == BLEND_ADD) && !(op->col[0] & 0xFFFFFF) && !(op->col[1] & 0xFFFFFF) &&
                    !(op->col[2] & 0xFFFFFF) && (op->op == OP_TRI_COL || !(op->col[3] & 0xFFFFFF))) continue;
                int code = 0; int32_t a1, a2; float ya, yb;
                if (dl_panel_tri(op, &a1, &a2, &ya, &yb)) {
                    if (!havep) { havep = 1; p1 = a1; p2 = a2; pyt = ya; pyb = yb; }
                    if (a1 == p1 && a2 == p2 && ya == pyt && yb == pyb) code = 1;
                } else if (dl_font_ok(op)) {
                    int32_t c = op->col[0] & 0xFFFFFF;
                    for (int L = 0; L < ntc; L++) if (tc[L] == c) code = 2 + L;
                    if (!code && ntc < 2) { tc[ntc] = c; code = 2 + ntc; ntc++; }
                }
                int nv = op->op == OP_TRI_COL ? 3 : 4;
                float mn = op->v[0].y, mx = op->v[0].y, xn = op->v[0].x, xx = op->v[0].x;
                for (int k = 1; k < nv; k++) { if (op->v[k].y < mn) mn = op->v[k].y; if (op->v[k].y > mx) mx = op->v[k].y;
                                               if (op->v[k].x < xn) xn = op->v[k].x; if (op->v[k].x > xx) xx = op->v[k].x; }
                if (mn < -1000) mn = -1000; if (mx > 1000) mx = 1000; if (xn < -1000) xn = -1000; if (xx > 1000) xx = 1000;
                int full = op->op == OP_CLEAR;
                int b0 = full ? 0 : ((int)mn - 1) >> 4, b1 = full ? HUD_BANDS - 1 : ((int)mx + 1) >> 4;
                int c0 = full ? 0 : ((int)xn - 1) >> 6, c1 = full ? HUD_COLS - 1 : ((int)xx + 1) >> 6;
                if (b0 < 0) b0 = 0; if (b1 >= HUD_BANDS) b1 = HUD_BANDS - 1; if (c0 < 0) c0 = 0; if (c1 >= HUD_COLS) c1 = HUD_COLS - 1;
                uint64_t rng = 0; for (int b = b0; b <= b1; b++) for (int c = c0; c <= c1; c++) rng |= 1ull << (b * HUD_COLS + c);
                if (code) { dl_tagk[i] = (uint8_t)code; tagged |= rng; }
                else if (!dl_op_safe(op)) dl_unsafe |= rng & tagged;
            }
        }
        for (int i = 0; i < hud_list.n; i++) {
            const DrawOp* op = &hud_list.ops[i];
            opb[i * 4] = 0xFF; opb[i * 4 + 1] = 0;
            if (i == mo_sel_i || i == mo_sh_i || i == mo_fade_i[0] || i == mo_fade_i[1]) continue;   /* v0.9: OBJ / BLDY */
            /* full-screen radial vignettes (subtractive darkening of the GUI edges) are cosmetic and
               cost ~90 ms per refresh in software: not drawn on the bottom screen */
            if (op->op == OP_QUAD_TEX && op->tex.kind == TEX_RADIAL) continue;
            /* v0.5: subtractive sprite overlays (sprScanlines: 160 tiles over the whole GUI = most of the bottom
               screen's software time) are cosmetic darkening as well; subtract/add of black is a no-op */
            if (op->op == OP_QUAD_TEX && op->blend == BLEND_SUB && op->tex.kind == TEX_SPRITE) continue;
            if (op->op != OP_QUAD_TEX && (op->blend == BLEND_SUB || op->blend == BLEND_ADD) &&
                !(op->col[0] & 0xFFFFFF) && !(op->col[1] & 0xFFFFFF) && !(op->col[2] & 0xFFFFFF) && (op->op == OP_TRI_COL || !(op->col[3] & 0xFFFFFF))) continue;
            int nv = op->op == OP_TRI_COL ? 3 : 4;
            float mn = op->v[0].y, mx = op->v[0].y, xn = op->v[0].x, xx = op->v[0].x;
            for (int k = 1; k < nv; k++) { if (op->v[k].y < mn) mn = op->v[k].y; if (op->v[k].y > mx) mx = op->v[k].y;
                                           if (op->v[k].x < xn) xn = op->v[k].x; if (op->v[k].x > xx) xx = op->v[k].x; }
            if (mn < -1000) mn = -1000; if (mx > 1000) mx = 1000; if (xn < -1000) xn = -1000; if (xx > 1000) xx = 1000;
            int full = op->op == OP_CLEAR;
            int b0 = full ? 0 : ((int)mn - 1) >> 4, b1 = full ? HUD_BANDS - 1 : ((int)mx + 1) >> 4;
            int c0 = full ? 0 : ((int)xn - 1) >> 6, c1 = full ? HUD_COLS - 1 : ((int)xx + 1) >> 6;
            if (b0 < 0) b0 = 0; if (b1 >= HUD_BANDS) b1 = HUD_BANDS - 1;
            if (c0 < 0) c0 = 0; if (c1 >= HUD_COLS) c1 = HUD_COLS - 1;
            if (b0 > b1 || c0 > c1) continue;
            if (MM_ON && sub_game && op->op == OP_QUAD_TEX && op->tex.kind == TEX_FONT && mx > MM_Y - 2 && mn < MM_Y + MM_H + 2 && xn < MM_X + MM_W + 5 && xx > MM_X + 8) {
                /* v0.9 (user): HUD text (score / combo) reaching into the minimap: narrow the minimap for this room so
                   the text keeps a 5 px margin (never below 56 px) */
                int w = (int)xn - 5 - MM_X; if (w < 56) w = 56;
                if (w < mm_w_dyn) { mm_w_dyn = w; hud_band_valid = 0; }
            }
            opb[i * 4] = (uint8_t)b0; opb[i * 4 + 1] = (uint8_t)b1; opb[i * 4 + 2] = (uint8_t)c0; opb[i * 4 + 3] = (uint8_t)c1;
            uint32_t h = hud_hash_op(op), htag = h;
            if (dl_on && dl_tagk[i]) { DrawOp cz = *op; memset(cz.col, 0, sizeof cz.col); htag = (hud_hash_op(&cz) ^ 0x5BD1E995u) + dl_tagk[i]; }   /* v1.0: colour-free */
            if (i == mo_band_i) {   /* v0.9: band = palette tags: only its geometry matters */
                h = 0xB7E15163u; for (int k = 0; k < 4; k++) h = (h ^ PFBITS(op->v[k].x)) * 16777619u ^ PFBITS(op->v[k].y);
                mo_band_x0 = (int16_t)ceilf(op->v[0].x - 0.5f); mo_band_x1 = (int16_t)ceilf(op->v[1].x - 0.5f);
            }
            int nc = op->op == OP_QUAD_TEX && (op->tex.kind == TEX_SURFACE || op->tex.kind == TEX_DYNSPR || op->tex.kind == TEX_CAPTURE);
            if (nc) for (int b = b0; b <= b1; b++) for (int c = c0; c <= c1; c++) nocache |= 1ull << (b * HUD_COLS + c);
            { int fg = op->op == OP_QUAD_TEX && op->tex.kind != TEX_RADIAL;   /* sprite / glyph / surface: foreground */
              for (int b = b0; b <= b1; b++) for (int c = c0; c <= c1; c++) { int t = b * HUD_COLS + c;
                  if (!(presplit & (1ull << t))) continue;
                  if (fg || op->op == OP_CLEAR) { presplit &= ~(1ull << t); hud_split[t] = (int16_t)i; }
                  else hud_pre_h[t] = (hud_pre_h[t] * 31u) ^ ((dl_on && dl_tagk[i] && !(dl_unsafe & (1ull << t))) ? htag : h); } }
            /* v0.7 perf: black-cover tracking (see blk above) */
            int sub = op->blend == BLEND_SUB;
            int blackq = op->op == OP_CLEAR ? !(op->col[0] & 0xFFFFFF) :
                (op->op == OP_QUAD_COL && op->blend == BLEND_NORMAL && op->alpha >= 1.0f && !(op->col[0] & 0xFFFFFF) && !(op->col[1] & 0xFFFFFF) &&
                 !(op->col[2] & 0xFFFFFF) && !(op->col[3] & 0xFFFFFF) && op->v[0].y == op->v[1].y && op->v[1].x == op->v[2].x &&
                 op->v[2].y == op->v[3].y && op->v[3].x == op->v[0].x);
            float qx0 = op->v[0].x < op->v[2].x ? op->v[0].x : op->v[2].x, qx1 = op->v[0].x < op->v[2].x ? op->v[2].x : op->v[0].x;
            float qy0 = op->v[0].y < op->v[2].y ? op->v[0].y : op->v[2].y, qy1 = op->v[0].y < op->v[2].y ? op->v[2].y : op->v[0].y;
            for (int b = b0; b <= b1; b++) for (int c = c0; c <= c1; c++) {
                int t = b * HUD_COLS + c;
                if (sub && blk[t]) continue;
                bh[t] = (bh[t] * 31u) ^ ((dl_on && dl_tagk[i] && !(dl_unsafe & (1ull << t))) ? htag : h);
                /* covers the whole tile (raster_quad fills pixel centres inside the rect) */
                blk[t] = blackq && (op->op == OP_CLEAR || (qx0 <= c * 64 && qx1 >= c * 64 + 64 && qy0 <= b * 16 && qy1 >= b * 16 + 16));
            }
        }
        if (sub_game != last_mode) { hud_band_valid = 0; last_mode = sub_game; }
#if MM_ON
        { static int mm_room = -1; if (gm_room != mm_room) { mm_room = gm_room; if (mm_w_dyn != 112) { mm_w_dyn = 112; hud_band_valid = 0; } } }
        int mm = sub_game && ((++mm_tick & 7) == 0 || !hud_band_valid);
        SZ1(0);
        if (mm) {
            /* minimap rows rendered into their own buffer (MM_Y-1 .. MM_Y+MM_H) */
#ifdef HM_DEBUGCON
            { uint32_t q0 = cpuGetTiming(); hud_minimap(); dbg_t_mm += cpuGetTiming() - q0; dbg_n_mm++; }
#else
            hud_minimap();
#endif
            SZ1(1);
        }
#else
        const int mm = 0;   /* v2.4 FIX (3): no minimap */
        (void)mm_tick; SZ1(0);
#endif
        for (int t = 0; t < HUD_TILES; t++) {
            int b = t / HUD_COLS, c = t % HUD_COLS;
            int y0 = b * 16, y1 = y0 + 16, x0 = c * 64, x1 = x0 + 64;
            int has_mm = MM_ON && sub_game && y1 > MMR0 && y0 < MMR1 && x1 > MM_X - 1 && x0 < MM_X + MM_W + 1;
            if (!hud_band_valid || bh[t] != hud_band_hash[t]) hud_pending |= 1ull << t;
            else if (has_mm && mm) hud_pending |= 1ull << t;   /* v0.9: GUI text is over the minimap: re-render */
            hud_band_hash[t] = bh[t];
        }
        hud_band_valid = 1;
        hud_nocache = nocache;
    }
    /* v1.1: during a dialogue (mo_dlg, D lent) tiles go to an off-screen copy that is flipped to VRAM in the next
       vblank once every pending tile is done (no partially built panel / text, no face before its panel) */
    int dl_atomic = (mo_dlg || dt_rebuild) && dl_shadow;   /* v1.3: also the rebuild after the dialogue tile layers */
    uint32_t* d4 = dl_atomic ? dl_shadow : (uint32_t*)subvram;
    hud_mmpend &= ~hud_pending;
    { uint32_t mmt = SPK_T(); (void)mmt;
#if MM_ON
    if (hud_mmpend) {
        /* minimap refresh only: the minimap rect is opaque and drawn last, so its pixels are just replaced */
        for (int t = 0; t < HUD_TILES; t++) {
            if (!(hud_mmpend & (1ull << t))) continue;
            int b = t / HUD_COLS, c = t % HUD_COLS;
            int y0 = b * 16, y1 = y0 + 16, x0 = c * 64, x1 = x0 + 64;
            int mx0 = MM_X - 1 > x0 ? MM_X - 1 : x0, mx1 = MM_X + MM_W + 1 < x1 ? MM_X + MM_W + 1 : x1;
            int cx0 = mx0 & ~3, cx1 = (mx1 + 3) & ~3;
            for (int y = y0; y < y1; y++) {
                if (y < MMR0 || y >= MMR1 || mx1 <= mx0) continue;
                memcpy(hudbuf + y * 256 + mx0, mmbuf + (y - MMR0) * 256 + mx0, (mx1 - mx0) * 2);
                for (int i = y * 256 + cx0, e = y * 256 + cx1; i < e; i += 4)
                    d4[i >> 2] = C332x4((const uint32_t*)(hudbuf + i));
            }
        }
        hud_mmpend = 0;
    }
#endif
    SPK_ADD(SPK_SR_MM, SPK_T() - mmt); }
    if (!hud_pending) { if (mo_dlg && !dl_flip) dl_fupd = 1; return; }   /* v1.1: list fully shown -> its face */
    int done = 0;
    /* time budget: ~3 ms per frame measured in scanlines (63.5 us each), at least one tile.
       Tiles go column by column from the left: dialogue text appears before the portrait is refreshed. */
    /* v2.1 SPIKES: the budget used to be measured with the raw REG_VCOUNT, which wraps every 263 lines (16.7 ms):
       once a HUD rebuild took longer than one frame the difference folded back under the budget and the loop ran on
       (42 of the 48 tiles in one frame = 48 ms of raster, measured in rmPoliceHQFloor3's death screen). plat_lines()
       is monotonic (vbl_count * 263 + line), so the budget now really caps the work per frame. */
    uint32_t vl0 = plat_lines();
    for (int k = 0; k < HUD_TILES; k++) {
        int c = k / HUD_BANDS, b = k % HUD_BANDS, t = b * HUD_COLS + c;
        if (!(hud_pending & (1ull << t))) continue;
        SZ0();
        int y0c = (t / HUD_COLS) * 16, x0c = (t % HUD_COLS) * 64;
        int cacheable = !sub_game /* v1.5: gameplay HUD states (wobbling text) practically never repeat (0 hits measured) */ && !(hud_nocache & (1ull << t)) && !(MM_ON && sub_game && y0c + 16 > MMR0 && y0c < MMR1 && x0c + 64 > MM_X - 1 && x0c < MM_X + MM_W + 1) &&
                        !(look_st && x0c + 64 > LOOK_X0 && x0c <= LOOK_X1 && y0c + 16 > LOOK_Y0 && y0c <= LOOK_Y1) &&
                        !(skip_st && x0c + 64 > SKIP_X0 && x0c <= SKIP_X1 && y0c + 16 > SKIP_Y0 && y0c <= SKIP_Y1) &&
                        !(rest_st && x0c + 64 > REST_X0 && x0c <= REST_X1 && y0c + 16 > REST_Y0 && y0c <= REST_Y1);
        if (cacheable) { int e = hud_tc_find(t, hud_band_hash[t]);
            if (e >= 0) {   /* v0.8 perf: cached tile (see hud_tc_px) */
                const uint32_t* src = (const uint32_t*)(hud_tc_px + e * 1024);   /* 32-bit writes (no 8-bit VRAM stores) */
                for (int y = 0; y < 16; y++) { uint32_t* dst = d4 + (((y0c + y) * 256 + x0c) >> 2); for (int w = 0; w < 16; w++) dst[w] = *src++; }
                hud_pending &= ~(1ull << t); SZ1(2);
#ifdef HM_PERFLOG
                pf_sub[6]++;
#endif
                continue; } }
        SZ1(2);
        /* v2.1 SPIKES: the first build of an atomic (dialogue) screen used to run unsliced: 42-48 tiles in one
           frame = 48 ms of raster (the worst frame of rmPoliceHQFloor3 and rmMansionMainHall). It is sliced now
           too - dl_shadow is flipped to VRAM only once every tile is done (see dl_flip below), so the screen
           still appears complete, just one or two frames later. */
        if (done
#ifdef HM_NO_SPIKES21
            && (!dl_atomic || dl_shown)
#endif
           ) {
            int el = (int)(plat_lines() - vl0);   /* v2.1: monotonic; the raw REG_VCOUNT wraps every 263 lines */
            if (el > hud_budget) break;   /* ~3 ms (7 ms with slack) */
            if (frame_over_deadline()) break;   /* v2.1: the frame as a whole is full */ }
        hud_pending &= ~(1ull << t); done++;
#ifdef HM_DEBUGCON
        dbg_n_band++;
#endif
        int y0 = b * 16, y1 = y0 + 16, x0 = c * 64, x1 = x0 + 64;
        int has_mm = MM_ON && sub_game && y1 > MMR0 && y0 < MMR1 && x1 > MM_X - 1 && x0 < MM_X + MM_W + 1;
        int istart = 0, snap_ok = !has_mm && !gm_is_lowmem() && hud_split[t] > 0 && (hud_snap || (hud_snap = (uint16_t*)malloc(HUD_TILES * 2048)) != NULL);
#ifdef HM_DEBUGCON
        snap_ok = 0;   /* the debug raster loop below always starts at op 0 */
#endif
        if (snap_ok && hud_snap_key[t] == hud_pre_h[t] + 1u) {   /* v0.8 perf: background prefix unchanged */
            for (int y = y0; y < y1; y++) memcpy(hudbuf + y * 256 + x0, hud_snap + t * 1024 + (y - y0) * 64, 128);
            istart = hud_split[t];
        } else
        hud_bg_fill_tile(x0, y0);   /* compact backdrop (black + centered 50 Blessings logo) */
        RTarget rt = { 256, 192, hudbuf, NULL, x0, y0, x1, y1 };
#ifdef HM_DEBUGCON
        for (int i = 0; i < hud_list.n; i++) { if (b < opb[i * 4] || b > opb[i * 4 + 1] || c < opb[i * 4 + 2] || c > opb[i * 4 + 3]) continue; uint32_t q0 = cpuGetTiming(); raster_op(&rt, &hud_list.ops[i]);
            int kd = hud_list.ops[i].op == OP_QUAD_TEX ? hud_list.ops[i].tex.kind : 8 + hud_list.ops[i].op; if (kd > 15) kd = 15;
            hud_prof[kd] += cpuGetTiming() - q0; hud_profn[kd]++; }
#else
        /* v0.9 (user): minimap tiles draw background -> minimap -> GUI sprites / text, so the score and other HUD
           text stay on top of (and legible over) the minimap; other tiles keep the plain op order (pass 2) */
        for (int pass = has_mm ? 0 : 2, pend = has_mm ? 2 : 3; pass < pend; pass++) {
#if MM_ON
        if (pass == 1) {
            int mx0 = MM_X - 1 > x0 ? MM_X - 1 : x0, mx1 = MM_X + MM_W + 1 < x1 ? MM_X + MM_W + 1 : x1;
            for (int y = y0; y < y1; y++) if (y >= MMR0 && y < MMR1 && mx1 > mx0) memcpy(hudbuf + y * 256 + mx0, mmbuf + (y - MMR0) * 256 + mx0, (mx1 - mx0) * 2);
        }
#endif
        for (int i = istart; i < hud_list.n; i++) {
            if (snap_ok && !istart && i == hud_split[t]) {   /* save the background prefix of this tile */
                for (int y = y0; y < y1; y++) memcpy(hud_snap + t * 1024 + (y - y0) * 64, hudbuf + y * 256 + x0, 128);
                hud_snap_key[t] = hud_pre_h[t] + 1u;
            }
            if (!(b >= opb[i * 4] && b <= opb[i * 4 + 1] && c >= opb[i * 4 + 2] && c <= opb[i * 4 + 3])) continue;
            if (pass < 2) { int fg = hud_list.ops[i].op == OP_QUAD_TEX && hud_list.ops[i].tex.kind != TEX_RADIAL; if (fg != pass) continue; }
            if (mo_state == 3 && mo_band_i >= 0) {   /* v0.9 perf-render: band tags (see mo_*) */
                const DrawOp* o = &hud_list.ops[i];
                if (i == mo_band_i) {
                    int bx0 = mo_band_x0, bx1 = mo_band_x1, bw = bx1 - bx0; if (bw < 1) bw = 1;
                    int ty0 = (int)ceilf(o->v[0].y - 0.5f), ty1 = (int)ceilf(o->v[2].y - 0.5f);
                    if (ty0 < y0) ty0 = y0; if (ty1 > y1) ty1 = y1;
                    int xa = bx0 > x0 ? bx0 : x0, xb = bx1 < x1 ? bx1 : x1;
                    for (int y = ty0; y < ty1; y++) for (int x = xa; x < xb; x++) { int k = (x - bx0) * 16 / bw; hudbuf[y * 256 + x] = (uint16_t)(k > 15 ? 15 : k); }
                    continue;
                }
                if (i > mo_band_i && x1 > mo_band_x0 && x0 < mo_band_x1) {
                    int spr = o->op == OP_QUAD_TEX && o->tex.kind == TEX_SPRITE && o->blend == BLEND_NORMAL;
                    if (spr && o->alpha < 0.99f && !(o->col[0] & 0xFFFFFF) && !(o->col[1] & 0xFFFFFF) && !(o->col[2] & 0xFFFFFF) && !(o->col[3] & 0xFFFFFF)) {
                        /* black translucent shadow: rastered normally; pixels it touched on the band become half tags */
                        static uint16_t pre[16 * 64];
                        for (int y = y0; y < y1; y++) memcpy(pre + (y - y0) * 64, hudbuf + y * 256 + x0, 128);
                        raster_op(&rt, o);
                        for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) { uint16_t a = pre[(y - y0) * 64 + x - x0], *q = &hudbuf[y * 256 + x];
                            if (!(a & 0x8000)) *q = (*q != a) ? (uint16_t)((a & 15) | 16) : a; }
                        continue;
                    }
                    const PakFrame* fr = spr ? spr_frame_mip(o->tex.id, o->tex.img, o->tex.pad) : NULL;
                    if (!(spr && o->alpha >= 0.99f && fr && fr->fmt <= 1)) mo_resolve(x0, y0, x1, y1);   /* blends read real colours */
                }
            }
            if (dl_on && dl_tagk[i] && !(dl_unsafe & (1ull << t))) { dl_raster_tag(&hud_list.ops[i], dl_tagk[i], x0, y0, x1, y1); continue; }   /* v1.0 */
            if (hud_list.ops[i].op == OP_CLEAR) {   /* clear only this tile (raster_op would clear the whole buffer) */
                uint16_t cc = gm_c555(hud_list.ops[i].col[0]) | 0x8000;
                for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) hudbuf[y * 256 + x] = cc;
            } else {
#ifdef HM_PERFLOG
                uint32_t q0 = cpuGetTiming(); raster_op(&rt, &hud_list.ops[i]);
                { int kd = hud_list.ops[i].op == OP_QUAD_TEX ? hud_list.ops[i].tex.kind : 8 + hud_list.ops[i].op; if (kd > 15) kd = 15; pf_hud_kind[kd] += cpuGetTiming() - q0; }
#else
                raster_op(&rt, &hud_list.ops[i]);
#endif
            }
        }
        }   /* pass */
#endif
#ifdef HM_PERFLOG
        pf_hud_tiles++; pf_th[t]++;
#endif
        if (look_st && x1 > LOOK_X0 && x0 <= LOOK_X1 && y1 > LOOK_Y0 && y0 <= LOOK_Y1) hud_look_button(look_st, x0, y0, x1, y1);
        if (skip_st && x1 > SKIP_X0 && x0 <= SKIP_X1 && y1 > SKIP_Y0 && y0 <= SKIP_Y1) hud_skip_button(skip_st, x0, y0, x1, y1);
        if (rest_st && x1 > REST_X0 && x0 <= REST_X1 && y1 > REST_Y0 && y0 <= REST_Y1) hud_restart_button(rest_st, x0, y0, x1, y1);
        SZ1(3);
        /* 16bpp -> 8bpp (3-3-2), 32-bit VRAM writes */
        static uint32_t tile8[256];   /* v1.5: the converted tile in RAM (cache store without VRAM reads) */
        if (mo_state == 3) {   /* v0.9: band tags (v1.0: also dialogue panel / text tags) -> reserved entries, reserved colours -> g5 */
            for (int y = y0; y < y1; y++)
                for (int i = y * 256 + x0, e = i + 64; i < e; i += 4) {
                    uint32_t w = 0;
                    for (int q = 0; q < 4; q++) { uint16_t v = hudbuf[i + q]; uint32_t ix = (v & 0x8000) ? mo_remap[C332(v)] : mo_res[v & 31]; w |= ix << (q * 8); }
                    tile8[(y - y0) * 16 + ((i - y * 256 - x0) >> 2)] = w;
                }
        } else
        for (int y = y0; y < y1; y++) {
            const uint32_t* sp = (const uint32_t*)(hudbuf + y * 256 + x0); uint32_t* tp = tile8 + (y - y0) * 16;
            for (int w = 0; w < 16; w++) tp[w] = C332x4(sp + w * 2);
        }
        for (int y = y0; y < y1; y++) { uint32_t* dp = d4 + ((y * 256 + x0) >> 2); const uint32_t* tp = tile8 + (y - y0) * 16; for (int w = 0; w < 16; w++) dp[w] = tp[w]; }
        SZ1(4);
        if (cacheable) hud_tc_store(t, hud_band_hash[t], (const uint8_t*)tile8);
        SZ1(5);
    }
    if (dl_atomic && !hud_pending) { dl_flip = 1; dl_fupd = 1; }   /* v1.1: whole screen built -> shown at the next vblank */
}

/* =========================================================== backdrop gradient (HBlank DMA) */
/* Instances drawn before the floor tiles (objBackgroundColor's gradient) become a per-scanline
   backdrop colour, so they appear BEHIND the BG3 floor like on PC. */
static uint16_t bd_table[2][193] __attribute__((aligned(32)));
static volatile int bd_cur = 0;
static int bd_active;
static int quad_color_at(const DrawOp* op, float px, float py, int32_t* out) {
    float x0 = op->v[0].x, y0 = op->v[0].y;
    float ex = op->v[1].x - x0, ey = op->v[1].y - y0, fx = op->v[3].x - x0, fy = op->v[3].y - y0;
    float det = ex * fy - ey * fx; if (det > -1e-6f && det < 1e-6f) return 0;
    float id = 1.0f / det, dx = px - x0, dy = py - y0;
    float u = (dx * fy - dy * fx) * id, v = (dy * ex - dx * ey) * id;
    if (u < 0 || u > 1 || v < 0 || v > 1) return 0;
    int su = (int)(u * 255), sv = (int)(v * 255);
    const int32_t* c = op->col;
    int r0 = (c[0] & 255) + ((((c[1] & 255) - (c[0] & 255)) * su) >> 8), r1 = (c[3] & 255) + ((((c[2] & 255) - (c[3] & 255)) * su) >> 8);
    int g0 = ((c[0] >> 8) & 255) + (((((c[1] >> 8) & 255) - ((c[0] >> 8) & 255)) * su) >> 8), g1 = ((c[3] >> 8) & 255) + (((((c[2] >> 8) & 255) - ((c[3] >> 8) & 255)) * su) >> 8);
    int b0 = ((c[0] >> 16) & 255) + (((((c[1] >> 16) & 255) - ((c[0] >> 16) & 255)) * su) >> 8), b1 = ((c[3] >> 16) & 255) + (((((c[2] >> 16) & 255) - ((c[3] >> 16) & 255)) * su) >> 8);
    int r = r0 + (((r1 - r0) * sv) >> 8), g = g0 + (((g1 - g0) * sv) >> 8), b = b0 + (((b1 - b0) * sv) >> 8);
    *out = r | (g << 8) | (b << 16);
    return 1;
}
static void backdrop_build(const DisplayList* under, int32_t fallback) {
    int nb = bd_cur ^ 1;
    uint16_t* t = bd_table[nb];
    for (int y = 0; y < 192; y++) t[y] = gm_c555(fallback);
    /* later quads cover earlier ones. Axis-aligned rectangles (objBackgroundColor's gradient) are evaluated once
       per quad with integer row stepping (v0.5: the per-row float solve cost ~3 ms per frame) */
    for (int i = 0; i < under->n; i++) {
        const DrawOp* op = &under->ops[i];
        if (op->op != OP_QUAD_COL) continue;
        int32_t y0k = FKEY(op->v[0].y), y1k = FKEY(op->v[1].y), x0k = FKEY(op->v[0].x), x3k = FKEY(op->v[3].x);
        if (y0k == y1k && x0k == x3k) {
            float x0 = op->v[0].x, x1 = op->v[1].x, ya = op->v[0].y, yb = op->v[3].y;
            if (!(x1 > x0) || !(yb > ya) || x0 > 128.0f || x1 < 128.0f) continue;
            int ss = (int)((128.0f - x0) * 256.0f / (x1 - x0)); if (ss < 0) ss = 0; if (ss > 256) ss = 256;
            const int32_t* c = op->col;
            int tr = (c[0] & 255) + ((((c[1] & 255) - (c[0] & 255)) * ss) >> 8), br = (c[3] & 255) + ((((c[2] & 255) - (c[3] & 255)) * ss) >> 8);
            int tg = ((c[0] >> 8) & 255) + (((((c[1] >> 8) & 255) - ((c[0] >> 8) & 255)) * ss) >> 8), bg = ((c[3] >> 8) & 255) + (((((c[2] >> 8) & 255) - ((c[3] >> 8) & 255)) * ss) >> 8);
            int tb = ((c[0] >> 16) & 255) + (((((c[1] >> 16) & 255) - ((c[0] >> 16) & 255)) * ss) >> 8), bb = ((c[3] >> 16) & 255) + (((((c[2] >> 16) & 255) - ((c[3] >> 16) & 255)) * ss) >> 8);
            int iy0 = (int)ya, iy1 = (int)yb; if (yb > (float)iy1) iy1++;
            int32_t h16 = (int32_t)((yb - ya) * 16.0f); if (h16 < 1) h16 = 1;
            int32_t ya16 = (int32_t)(ya * 16.0f);
            for (int y = iy0 < 0 ? 0 : iy0; y < 192 && y < iy1; y++) {
                int tq = ((y * 16 + 8 - ya16) << 8) / h16; if (tq < 0) tq = 0; if (tq > 256) tq = 256;
                int r = tr + (((br - tr) * tq) >> 8), g = tg + (((bg - tg) * tq) >> 8), b = tb + (((bb - tb) * tq) >> 8);
                t[y] = (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10));
            }
            continue;
        }
        {   /* v0.6 perf: rotated quad (the camera sways): (u,v) at x=128 is linear in y -> solved once, stepped in
               16.16 per row (was a float solve per row, ~1.5 ms per frame in gameplay) */
            float x0 = op->v[0].x, y0 = op->v[0].y;
            float ex = op->v[1].x - x0, ey = op->v[1].y - y0, fx = op->v[3].x - x0, fy = op->v[3].y - y0;
            float det = ex * fy - ey * fx; if (det > -1e-6f && det < 1e-6f) continue;
            float id = 1.0f / det, dx = 128.0f - x0, dyb = 0.5f - y0;
            float ua = (dx * fy - dyb * fx) * id, ub = -fx * id, va = (dyb * ex - dx * ey) * id, vb = ex * id;
            if (ua > 30000.0f || ua < -30000.0f || va > 30000.0f || va < -30000.0f || ub > 100.0f || ub < -100.0f || vb > 100.0f || vb < -100.0f) {
                for (int y = 0; y < 192; y++) { int32_t col; if (quad_color_at(op, 128.0f, y + 0.5f, &col)) t[y] = gm_c555(col); }
                continue;
            }
            int32_t U = (int32_t)(ua * 65536.0f), dU = (int32_t)(ub * 65536.0f), V = (int32_t)(va * 65536.0f), dV = (int32_t)(vb * 65536.0f);
            const int32_t* c = op->col;
            int c0r = c[0] & 255, c0g = (c[0] >> 8) & 255, c0b = (c[0] >> 16) & 255, c1r = c[1] & 255, c1g = (c[1] >> 8) & 255, c1b = (c[1] >> 16) & 255;
            int c2r = c[2] & 255, c2g = (c[2] >> 8) & 255, c2b = (c[2] >> 16) & 255, c3r = c[3] & 255, c3g = (c[3] >> 8) & 255, c3b = (c[3] >> 16) & 255;
            for (int y = 0; y < 192; y++, U += dU, V += dV) {
                if (U < 0 || U > 65536 || V < 0 || V > 65536) continue;
                int su = (int)(((int64_t)U * 255) >> 16), sv = (int)(((int64_t)V * 255) >> 16);
                int r0 = c0r + (((c1r - c0r) * su) >> 8), r1 = c3r + (((c2r - c3r) * su) >> 8);
                int g0 = c0g + (((c1g - c0g) * su) >> 8), g1 = c3g + (((c2g - c3g) * su) >> 8);
                int b0 = c0b + (((c1b - c0b) * su) >> 8), b1 = c3b + (((c2b - c3b) * su) >> 8);
                int r = r0 + (((r1 - r0) * sv) >> 8), g = g0 + (((g1 - g0) * sv) >> 8), b = b0 + (((b1 - b0) * sv) >> 8);
                t[y] = (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10));
            }
        }
    }
    t[192] = t[191];
    DC_FlushRange(t, sizeof bd_table[0]);
    bd_cur = nb;
}
static void backdrop_vblank(void) {
    DMA_CR(0) = 0;
    const uint16_t* t = bd_table[bd_cur];
    BG_PALETTE[0] = t[0];
    if (!bd_active) return;
    DMA_SRC(0) = (uint32_t)(t + 1);
    DMA_DEST(0) = (uint32_t)&BG_PALETTE[0];
    DMA_CR(0) = DMA_ENABLE | DMA_REPEAT | DMA_START_HBL | DMA_16_BIT | DMA_SRC_INC | DMA_DST_FIX | 1;
}

/* =========================================================== init */
volatile const char* hm_dbg_where = "init"; volatile int hm_dbg_obj = -1;
static volatile uint32_t vbl_count;
/* logic v0.5 #5: room-change fade = hardware master brightness of both engines (0 = normal, 16 = black),
   stepped in the vblank IRQ. plat_fade_out blocks until black (the last frame keeps being displayed);
   plat_fade_in holds black for `hold` vblanks (first frames of the new room, texture uploads) then fades in. */
static volatile int fade_lvl8;          /* brightness * 8 (0..128) */
static volatile int fade_step8, fade_hold;
static void fade_vblank(void) {
    if (fade_hold > 0) { fade_hold--; return; }
    if (!fade_step8) return;
    int l = fade_lvl8 + fade_step8;
    if (l >= 128) { l = 128; fade_step8 = 0; }
    if (l <= 0) { l = 0; fade_step8 = 0; }
    fade_lvl8 = l;
    uint16_t v = l ? (uint16_t)((2u << 14) | (uint16_t)(l >> 3)) : 0;
    REG_MASTER_BRIGHT = v; REG_MASTER_BRIGHT_SUB = v;
}
void plat_fade_out(int vblanks) {
    if (vblanks < 1) vblanks = 1;
    fade_hold = 0; fade_step8 = (128 + vblanks - 1) / vblanks;
    for (int guard = 0; fade_lvl8 < 128 && guard < vblanks + 4; guard++) swiWaitForVBlank();
    fade_step8 = 0; fade_lvl8 = 128;
    REG_MASTER_BRIGHT = (2u << 14) | 16; REG_MASTER_BRIGHT_SUB = (2u << 14) | 16;
}
void plat_fade_in(int vblanks, int hold) {
    if (vblanks < 1) vblanks = 1;
    if (fade_lvl8 == 0) return;
    fade_hold = hold; fade_step8 = -((128 + vblanks - 1) / vblanks);
}
static void vblank_handler(void) { vbl_count++; backdrop_vblank(); fade_vblank();
#ifdef DT_ON
    if (dt_dma) dt_arm();   /* v1.3 dialogue tiles: per-scanline panel edge / colour */
#endif
}

#ifdef HM_DEBUGCON
#define DBG(...) do { printf(__VA_ARGS__); swiWaitForVBlank(); } while (0)
#else
#define DBG(...) do {} while (0)
#endif
#ifdef HM_EMU16
static void emu_cache_16mb(void);
#endif
void plat_init(void) {
#ifdef HM_DEBUGCON
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);
    printf("HM DS debug console\n");
#endif
    defaultExceptionHandler();
    if (isDSiMode()) setCpuClock(true);
    {   /* allocate dynamic platform tables sized for DS (4 MB) vs DSi (16 MB) */
        int low = gm_is_lowmem();
        g_ntex = low ? 256 : 1024;
        g_npal = low ? 128 : 512;
        g_stage_size = low ? (24u * 1024u) : (192u * 1024u);
        texs = (TexEnt*)calloc((size_t)g_ntex, sizeof(TexEnt));
        pals = (PalEnt*)calloc((size_t)g_npal, sizeof(PalEnt));
        stage_buf = (uint8_t*)malloc(g_stage_size);
        hudbuf = (uint16_t*)malloc(256u * 192u * sizeof(uint16_t));
        if (!texs || !pals || !stage_buf || !hudbuf) gm_fatal("out of memory (plat_init)");
    }
    DBG("%s\n", "lcdMainOnTop();");
    lcdMainOnTop();
    /* main: mode 5 + 3D, BG3 16bpp bitmap */
    videoSetMode(MODE_5_3D | DISPLAY_BG3_ACTIVE);
    /* translucent 3D pixels (alpha 1..30: shadows, darkness overlay, A3I5/A5I3 sprite edges) are only blended
       with the 2D layers below when those are 2nd targets; without this they show as opaque (black) blocks */
    REG_BLDCNT = BLEND_ALPHA | BLEND_SRC_BG0 | BLEND_DST_BG3 | BLEND_DST_BACKDROP;
    REG_BLDALPHA = 16 | (0 << 8);
    vramSetBankA(VRAM_A_MAIN_BG_0x06000000);
    vramSetBankB(VRAM_B_MAIN_BG_0x06020000);
    vramSetBankC(VRAM_C_TEXTURE_SLOT0);
    vramSetBankD(VRAM_D_TEXTURE_SLOT1);
    vramSetBankE(VRAM_E_TEX_PALETTE); vramSetBankF(VRAM_F_TEX_PALETTE_SLOT4); vramSetBankG(VRAM_G_TEX_PALETTE_SLOT5);   /* from user tree 2026-11-05 */
    int bg = bgInit(3, BgType_Bmp16, BgSize_B16_512x256, 0, 0);
    bgSetPriority(bg, 3);
    bgWrapOn(bg);
    bgSetPriority(0, 0);
    memset(bgvram, 0, 512 * 256 * 2);
    /* sub: mode 5, BG3 8bpp bitmap in H+I */
#ifdef HM_DEBUGCON
    sub_init();
#else
    videoSetModeSub(MODE_5_2D | DISPLAY_BG3_ACTIVE);
    vramSetBankH(VRAM_H_SUB_BG);
    vramSetBankI(VRAM_I_SUB_BG_0x06208000);
    int sbg = bgInitSub(3, BgType_Bmp8, BgSize_B8_256x256, 0, 0);
    (void)sbg;
    sub_init();
#ifdef DT_ON
    mo_tables(); dt_bg_build();   /* v1.3 dialogue tiles: backdrop tiles deduplicated once at boot (~20 ms), not at the first dialogue */
#endif
#endif
    /* 3D */
    DBG("%s\n", "glInit();");
    glInit();
    glEnable(GL_TEXTURE_2D | GL_BLEND);
    glDisable(GL_ANTIALIAS);
    glClearColor(0, 0, 0, 0);
    glClearPolyID(63);
    glClearDepth(GL_MAX_DEPTH);
    glEnable(GL_TOON_HIGHLIGHT);
    { uint16_t toon[32]; for (int i = 0; i < 32; i++) toon[i] = RGB15(31, 31, 31); glSetToonTable(toon); }
    glViewport(0, 0, 255, 191);
    glMatrixMode(GL_PROJECTION); glLoadIdentity();
    glOrthof32(0, SCR_W * SUBPIX, SCR_H * SUBPIX, 0, -(1 << 12), 1 << 12);
    glMatrixMode(GL_TEXTURE); glLoadIdentity();
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    DBG("%s\n", "buddy_init(&tex_budd");
    buddy_init(&tex_buddy, 6, TEXMEM_LOG);
    buddy_init(&pal_buddy, 4, PALMEM_LOG);
    /* from user tree 2026-11-05 */
    { int l, o[4]; for (int k = 0; k < 4; k++) o[k] = buddy_alloc(&pal_buddy, 32768, &l);   /* keep 0..96KB, reserve 96..128KB */
      for (int k = 0; k < 3; k++) buddy_free(&pal_buddy, o[k], 15); }
    for (int i = 0; i < THASH; i++) thash[i] = -1;
    irqSet(IRQ_VBLANK, vblank_handler);
    /* filesystems */
    DBG("%s\n", "if (!nitroFSInit(NUL");
    if (!nitroFSInit(NULL)) {
        consoleDemoInit();
        printf("NitroFS init failed\n");
        while (1) swiWaitForVBlank();
    }
    DBG("%s\n", "fatInitDefault();");
    fatInitDefault();
    DBG("%s\n", "soundEnable();");
    soundEnable();
#if defined(HM_DEBUGCON) || defined(HM_PERFLOG)
    cpuStartTiming(0);
#endif
#ifdef HM_EMU16
    if (!isDSiMode()) emu_cache_16mb();
#endif
}

/* v0.7 ui: DSi power button (short press) / SELECT+START+L+R -> back to the loader or the DSi menu.
   The custom ARM7 core (arm7/source/main.c) sends HM_EXIT_REQ on FIFO_USER_08 instead of resetting at once;
   the request is served here, between two frames in the main loop (never inside a room load / save write):
   music + SFX stopped, saves are already on disk (plat_file_write = fopen/fwrite/fclose per call), screens
   faded to black, then exit(0) = BlocksDS _exit: bootstub present (TWiLight Menu++, hbmenu, Unlaunch-booted
   loaders) -> back to that loader; no bootstub -> systemReboot() = DSi system menu (DS: power off).
   With the stock ARM7 core the handler is simply never called (the ARM7 reboots by itself). */
#define HM_EXIT_REQ 0x484D5857u
static volatile int power_exit_req;
static void power_fifo_handler(u32 value, void* userdata) { (void)userdata; if (value == HM_EXIT_REQ) power_exit_req = 1; }
static void power_exit(void) {
    plat_music_stop();
    for (int ch = 0; ch < 16; ch++) soundKill(ch);
    plat_fade_out(12);
    exit(0);
}
int plat_running(void) {
    static int inst;
    if (!inst) { inst = 1; fifoSetValue32Handler(FIFO_USER_08, power_fifo_handler, NULL); }
    if (power_exit_req) power_exit();
    return 1;
}

#ifdef HM_EMU16
/* v0.7 perf: melonDS runs this DSi ROM in DS mode (+16MB hack), where libnds' MPU setup caches only the first
   4 MB of main RAM: the heap (DrawOps, instances, buffers) above 0x02400000 was UNCACHED in the emulator, unlike a
   real DSi (DSi mode = 16 MB cacheable). Region 6 is widened to 16 MB so the emulator timing matches the DSi. */
__attribute__((target("arm"), noinline)) static void emu_cache_16mb(void) {
    uint32_t r = 0x02000000u | (0x17u << 1) | 1u;   /* base | CP15_REGION_SIZE_16MB | enable */
    uint32_t z = 0;
    __asm__ volatile("mcr p15, 0, %1, c7, c10, 4\n\tmcr p15, 0, %0, c6, c6, 0" :: "r"(r), "r"(z) : "memory");
}
#endif

#ifdef HM_PERFLOG
/* v0.6 perf: release-code timing log (RAM ring, read by the scratchpad test frontend). Per 60 drawn frames:
   vblanks, worst frame (vblanks), frames >= 3 vblanks, avg/max ms of logic (all steps of a frame), draw (incl.
   3D submit), 3D submit, sub screen, and the CPU total. Every late frame (>= 3 vblanks) is also logged alone. */
extern uint32_t gm_prof_logic, gm_prof_draw, gm_prof_present;
static uint32_t pf_t0, pf_l0, pf_d0, pf_p0, pf_lastvbl, pf_n, pf_v, pf_worst, pf_late;
static uint32_t pf_st, pf_stlast;   /* v2.4 FIX (2): logic steps over the same window as pf_v */
static uint32_t pf_sum[5], pf_max[5], pf_cur[5];
static uint32_t pf_fps60, pf_est, pf_estd;   /* v1.3: drawn frames presented in 60 fps mode, est lines */
static int pf_room = -1;
static uint32_t spk_sub0[7], spk_tiles0, spk_mob0;
static void perf_frame_mark(void) {
    /* the frame that just ended: vblanks from its mark to now */
    uint32_t dv = vbl_count - pf_lastvbl; pf_lastvbl = vbl_count;
    /* v2.4 FIX (2): sample the logic-step counter on the SAME boundary as pf_v, so "st * 60 / v" is exactly the
       achieved logic steps per real second with no half-frame offset. */
    { extern uint32_t gm_logic_steps; uint32_t ds = gm_logic_steps - pf_stlast; pf_stlast = gm_logic_steps; if (pf_n || pf_v) pf_st += ds; }
    if (pf_n || pf_v) {
        pf_v += dv; if (dv > pf_worst) pf_worst = dv;
        if (dv >= 3) { pf_late++;
            if (gm_room == pf_room) { char b[128]; snprintf(b, sizeof b, " late f%d v%lu L%lu D%lu P%lu S%lu C%lu\n", frame_no, (unsigned long)dv,
                (unsigned long)(pf_cur[0] / 3351), (unsigned long)(pf_cur[1] / 3351), (unsigned long)(pf_cur[2] / 3351), (unsigned long)(pf_cur[3] / 3351), (unsigned long)(pf_cur[4] / 3351)); hm_ramlog(b); } }
    }
    pf_room = gm_room;
    pf_t0 = cpuGetTiming(); pf_l0 = gm_prof_logic; pf_d0 = gm_prof_draw; pf_p0 = gm_prof_present;
    { extern void gm_spk_frame_mark(void); gm_spk_frame_mark(); memcpy(spk_sub0, pf_sub, sizeof spk_sub0); spk_tiles0 = pf_hud_tiles; spk_mob0 = pf_mo_builds; }
}
static void perf_frame_end(uint32_t sub, uint32_t pre) {
    pf_cur[0] = gm_prof_logic - pf_l0; pf_cur[1] = gm_prof_draw - pf_d0; pf_cur[2] = gm_prof_present - pf_p0; pf_cur[3] = sub;
    pf_cur[4] = pre - pf_t0 + sub;
    for (int k = 0; k < 6; k++) gm_spk[SPK_SUB0 + k] = pf_sub[k] - spk_sub0[k];
    gm_spk[SPK_TILES] = pf_hud_tiles - spk_tiles0; gm_spk[SPK_CACHEHIT] = pf_sub[6] - spk_sub0[6]; gm_spk[SPK_MOB] = pf_mo_builds - spk_mob0;
    { extern void gm_spk_frame_end(int, int, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t); gm_spk_frame_end(frame_no, gm_room, pf_cur[4], pf_cur[0], pf_cur[1], pf_cur[2], pf_cur[3]); }
    for (int k = 0; k < 5; k++) { pf_sum[k] += pf_cur[k]; if (pf_cur[k] > pf_max[k]) pf_max[k] = pf_cur[k]; }
    if (++pf_n >= 60) {
        char b[520];
        #define PFA(k) (unsigned long)(pf_sum[k] / 60 / 3351), (unsigned long)(pf_max[k] / 3351)
        /* v2.4 FIX (2): st = logic steps over the same vblank window as v. steps/s = st * 60 / v, drawn fps = 3600 / v. */
        snprintf(b, sizeof b, "PF f%d r%d v%lu w%lu late%lu L%lu/%lu D%lu/%lu P%lu/%lu S%lu/%lu C%lu/%lu st%lu\n", frame_no, gm_room,
                 (unsigned long)pf_v, (unsigned long)pf_worst, (unsigned long)pf_late, PFA(0), PFA(1), PFA(2), PFA(3), PFA(4),
                 (unsigned long)pf_st);
        #undef PFA
        hm_ramlog(b);
        {   /* zones (ms*10 per drawn frame) and the top objects of step / draw */
            extern uint32_t gm_pz[24], gm_prof_obj[][2];
            int o = snprintf(b, sizeof b, " Z");
            for (int k = 0; k < 22; k++) { o += snprintf(b + o, sizeof b - o, " %lu", (unsigned long)(gm_pz[k] / 60 / 3351)); gm_pz[k] = 0; }
            o += snprintf(b + o, sizeof b - o, " ops%lu ring%lu", (unsigned long)(gm_pz[22] / 60), (unsigned long)(gm_pz[23] / 60 / 335)); gm_pz[22] = 0; gm_pz[23] = 0;
            { extern void gm_grid_stats(int*, int*); extern int gm_instance_count; int a, c; gm_grid_stats(&a, &c);
              o += snprintf(b + o, sizeof b - o, " | inst%d stat%d dyn%d", gm_instance_count, a, c); }
            snprintf(b + o, sizeof b - o, "\n"); hm_ramlog(b);
            {   /* v1.5 render: draw-call categories (ms*100 / calls per drawn frame): spr world, spr hud, text, circle, quad_color; ops: hud / dl */
                extern uint32_t gm_rz[16];
                uint32_t nf = gm_rz[14] ? gm_rz[14] : 1;
                snprintf(b, sizeof b, " RZ sw%lu/%lu sh%lu/%lu tx%lu/%lu ci%lu/%lu qc%lu/%lu hudops%lu dlops%lu tsurf%lu thud%lu", (unsigned long)(gm_rz[0] / nf / 335), (unsigned long)(gm_rz[1] / nf),
                         (unsigned long)(gm_rz[2] / nf / 335), (unsigned long)(gm_rz[3] / nf), (unsigned long)(gm_rz[4] / nf / 335), (unsigned long)(gm_rz[5] / nf),
                         (unsigned long)(gm_rz[6] / nf / 335), (unsigned long)(gm_rz[7] / nf), (unsigned long)(gm_rz[8] / nf / 335), (unsigned long)(gm_rz[9] / nf),
                         (unsigned long)(gm_rz[12] / nf), (unsigned long)(gm_rz[13] / nf), (unsigned long)(gm_rz[10] * 10 / nf), (unsigned long)(gm_rz[11] * 10 / nf));
                hm_ramlog(b); b[0] = 0; memset(gm_rz, 0, sizeof gm_rz); }
            o = snprintf(b, sizeof b, " H f60:%lu est%lu/%lu tiles%lu dlgimg%lu flips%lu", (unsigned long)pf_fps60, (unsigned long)(pf_est / 60), (unsigned long)(pf_estd / 60), (unsigned long)pf_hud_tiles, (unsigned long)pf_dlg_rebuild, (unsigned long)pf_dl_flips); pf_hud_tiles = 0; pf_dlg_rebuild = 0; pf_dl_flips = 0; pf_fps60 = 0; pf_est = pf_estd = 0;
            {   /* v2.2 DEADHUD: dead drawn frames / normalised HUD lists / captures, per 60 drawn frames */
                extern uint32_t gm_dh_stat[3];
                o += snprintf(b + o, sizeof b - o, " dh%lu/%lu/%lu", (unsigned long)gm_dh_stat[0], (unsigned long)gm_dh_stat[1], (unsigned long)gm_dh_stat[2]);
                gm_dh_stat[0] = gm_dh_stat[1] = gm_dh_stat[2] = 0; }
            {   /* v2.3 OOM: live heap. free = sbrk headroom + malloc free chunks, cntg = headroom alone (the
                   honest limit for one big block), used/peak = malloc'd now / ever, tcb = texture cache budget,
                   dlc = the three display lists' capacities in ops, oom = failed allocations so far. */
                extern DisplayList gm_dl, gm_dl_under, gm_dl_hud;
                extern uint32_t gm_tcache_used(void);
                o += snprintf(b + o, sizeof b - o, " MEM free%luK cntg%luK used%luK peak%luK tc%luK/%luK msk%luK dlc%d/%d/%d oom%lu",
                    (unsigned long)(gm_free_ram() >> 10), (unsigned long)(gm_free_contig() >> 10),
                    (unsigned long)(gm_used_ram() >> 10), (unsigned long)(gm_peak_ram() >> 10),
                    (unsigned long)(gm_tcache_used() >> 10), (unsigned long)(gm_budget_tcache() >> 10),
                    (unsigned long)(gm_budget_masks() >> 10),
                    gm_dl.cap, gm_dl_under.cap, gm_dl_hud.cap, (unsigned long)gm_oom_n); }
#ifdef DT_ON
            o += snprintf(b + o, sizeof b - o, " dt%lu/%lu/%lu max%lu", (unsigned long)pf_dt_frames, (unsigned long)pf_dt_txt, (unsigned long)pf_dt_x, (unsigned long)(pf_dt_max / 335));   /* v1.3: tile frames / text / cord rebuilds, max ms*10 */
            for (int k = 0; k < 5; k++) { o += snprintf(b + o, sizeof b - o, " t%d:%lu", k, (unsigned long)(pf_dt_t[k] / 60 / 335)); pf_dt_t[k] = 0; }
            o += snprintf(b + o, sizeof b - o, " fb%lu oc%lu", (unsigned long)pf_mo_builds, (unsigned long)pf_oc_max); pf_mo_builds = 0; pf_oc_max = 0;
            pf_dt_frames = pf_dt_txt = pf_dt_x = pf_dt_max = 0;
#endif
            {   /* v0.9 perf-render: free texture VRAM (KB), free in the upper half (VRAM D), cache-miss card reads */
                uint32_t fr = 0, frd = 0; for (int l = tex_buddy.minlog; l <= tex_buddy.maxlog; l++) { uint32_t* w = tex_buddy.bits[l - tex_buddy.minlog];
                    for (int k = 0; k < tex_buddy.nblocks[l - tex_buddy.minlog]; k++) if (bget(w, k)) { fr += 1u << l; if ((uint32_t)k << l >= (1u << (TEXMEM_LOG - 1))) frd += 1u << l; } }
                extern uint32_t gm_pak_reads, gm_pak_bytes;
                o += snprintf(b + o, sizeof b - o, " txfree%lu/%lu card%lu/%luK", (unsigned long)(fr >> 10), (unsigned long)(frd >> 10), (unsigned long)gm_pak_reads, (unsigned long)(gm_pak_bytes >> 10));
                gm_pak_reads = gm_pak_bytes = 0; }
            o += snprintf(b + o, sizeof b - o, " sub:");
            for (int k = 0; k < 6; k++) { o += snprintf(b + o, sizeof b - o, "%lu%s", (unsigned long)(pf_sub[k] / 60 / 335), k < 5 ? "/" : ""); pf_sub[k] = 0; }
            o += snprintf(b + o, sizeof b - o, " hit%lu", (unsigned long)pf_sub[6]); pf_sub[6] = 0;
            o += snprintf(b + o, sizeof b - o, " TH"); for (int k = 0; k < 48; k++) { if (pf_th[k] > 20) o += snprintf(b + o, sizeof b - o, " %d:%lu", k, (unsigned long)pf_th[k]); pf_th[k] = 0; }
            for (int k = 0; k < 16; k++) if (pf_hud_kind[k]) { o += snprintf(b + o, sizeof b - o, " k%d:%lu", k, (unsigned long)(pf_hud_kind[k] / 60 / 335)); pf_hud_kind[k] = 0; }
            snprintf(b + o, sizeof b - o, "\n"); hm_ramlog(b);
            for (int pass = 0; pass < 2; pass++) {
                o = snprintf(b, sizeof b, pass ? " OD" : " OS");
                for (int r = 0; r < (pass ? 14 : 5); r++) { int best = -1; for (int q = 0; q < GM_NUM_OBJECTS; q++) if (gm_prof_obj[q][pass] && (best < 0 || gm_prof_obj[q][pass] > gm_prof_obj[best][pass])) best = q;
                    if (best < 0) break; o += snprintf(b + o, sizeof b - o, " %.16s %lu", gm_objects[best].name + 3, (unsigned long)(gm_prof_obj[best][pass] / 60 / 335)); gm_prof_obj[best][pass] = 0; }
                snprintf(b + o, sizeof b - o, "\n"); hm_ramlog(b);
            }
            memset(gm_prof_obj, 0, sizeof(uint32_t) * 2 * GM_NUM_OBJECTS);
        }
        pf_n = 0; pf_v = 0; pf_st = 0; pf_worst = 0; pf_late = 0; memset(pf_sum, 0, sizeof pf_sum); memset(pf_max, 0, sizeof pf_max);
    }
}
#endif

static uint32_t last_frame_vbl;
int plat_vblanks_elapsed(void) { return (int)(vbl_count - last_frame_vbl); }
/* v1.3 render: dynamic frame rate state (see plat_frame_wait) */
#if defined(HM_ALLOW_60) || defined(HM_DYN60)
static int fps60 = 0, fr_good, fr_badbits, wl_draw, fr_need = 30, fr_in60; static uint32_t wl_sub0;
int gm_fps30_forced = 0;          /* opt-in: dynamic 60 fps */
#else
static int fps60 = 0, fr_good, fr_badbits, wl_draw, fr_need = 30, fr_in60; static uint32_t wl_sub0;
int gm_fps30_forced = 1;          /* v2.7: locked 30 fps by default (60 Hz logic clock, zero slow motion) */
#endif
uint32_t plat_lines(void);
void plat_frame_wait(void) {
#ifdef HM_SLOWTEST
    /* v2.4 FIX (2), MEASUREMENT ONLY (never in a shipping build): burn HM_SLOWTEST scanlines on every drawn
       frame, so the harness models a machine that cannot hold 30 fps the way a real DSi (no cache model in
       melonDS, ~1.4x slower) does. Used to show that the logic clock keeps 60 steps/s and the DRAW rate is
       what gives way. */
    { uint32_t e = plat_lines() + (uint32_t)(HM_SLOWTEST); while ((int32_t)(plat_lines() - e) < 0) { } }
#endif
#ifdef HM_PERFLOG
    uint32_t pf_pre = cpuGetTiming();
#endif
    wl_draw = (int)(plat_lines() - wl_step0);
    hud_budget = (int)(vbl_count - last_frame_vbl) <= 0 ? (gm_is_lowmem() ? 48 : 112) : (gm_is_lowmem() ? 28 : 48);   /* v0.7 perf: adaptive HUD budget */
    if (fps60) hud_budget = 36;    /* v2.6: keep sub-screen slice tight at 60 fps so top screen never misses vblank */
    swiWaitForVBlank();
    wl_sub0 = plat_lines();
    bg3_latch();
    /* the frame flushed before this vblank is rendered from now on: set its clear colour */
    { int32_t c = clear_for_flush;
      if (c) glClearColor((c & 255) >> 3, ((c >> 8) & 255) >> 3, ((c >> 16) & 255) >> 3, 31);
      else glClearColor(0, 0, 0, 0); }
    { uint32_t u0 = SPK_T(); do_uploads(); SPK_ADD(SPK_UPL_T, SPK_T() - u0); }
#ifdef HM_PERFLOG
    uint32_t pf_s0 = cpuGetTiming();
#endif
#ifndef HM_DEBUGCON
    sub_render();
#else
    { extern uint32_t gm_prof_present; uint32_t t0 = cpuGetTiming(); sub_render(); gm_prof_present += cpuGetTiming() - t0; dbg_t_sub += cpuGetTiming() - t0; }
#endif
#ifdef HM_PERFLOG
    perf_frame_end(cpuGetTiming() - pf_s0, pf_pre);
#endif
    /* v1.3 render: dynamic frame rate. est = scanlines one 60 Hz frame would need (the drawn logic step + draw +
       3D submit, measured from main.c's mark before the drawn step, + uploads/sub screen after the vblank).
       30 -> 60 fps after fr_need (45, doubled up to 720 after a quick drop) consecutive frames with est <= 220 lines (~14 ms of the 16.7 ms vblank period);
       60 -> 30 as soon as 2 of the last 8 frames needed more than 250 lines or missed their vblank. 30 fps:
       a drawn frame lasts at least 2 vblanks (uploads continue in every vblank window). */
    {   int sub_l = (int)(plat_lines() - wl_sub0);
        int est = wl_draw + (sub_l < 48 ? sub_l : 48);   /* 30 fps frames give the sub screen up to 112 lines; 60 fps 40 */
        if (!fps60) {
            fr_good = est <= 232 ? fr_good + 1 : 0;
            if (fr_good >= fr_need && !gm_fps30_forced) { fps60 = 1; fr_badbits = 0; fr_in60 = 0; }
        } else {
            int bad = est > 256 || (int)(vbl_count - last_frame_vbl) > 1;
            fr_badbits = ((fr_badbits << 1) | bad) & 0xFF;
            if (++fr_in60 >= 180) fr_need = 30;              /* stable at 60: fast re-entry next time */
            if (__builtin_popcount(fr_badbits) >= 3 || gm_fps30_forced) {
                fps60 = 0; fr_good = 0;
                if (fr_in60 < 90 && fr_need < 180) fr_need *= 2;
            }
        }
        { extern void gm_gov_frame(int took, int est, int fps60); gm_gov_frame((int)(vbl_count - last_frame_vbl), est, fps60); }   /* v1.5 SWEEP: adaptive quality governor */
#ifdef HM_PERFLOG
        if (fps60) pf_fps60++;
        pf_est += est; pf_estd += wl_draw;
#endif
    }
    while ((int)(vbl_count - last_frame_vbl) < (fps60 ? 1 : 2)) { swiWaitForVBlank(); do_uploads(); }
    frame_no++;
}
void plat_frame_mark(void) {
#ifdef HM_PERFLOG
    perf_frame_mark();
#endif
    /* v2.3 OOM: once per frame, outside any drawing, refresh the free-RAM figures and run a pending emergency
       release. This is the only point where cached texture blocks may be freed - no TexSrc is in flight here. */
    gm_mem_tick();
    last_frame_vbl = vbl_count;
}
int plat_fps60(void) { return fps60; }
/* monotonic scanline counter (263 lines per vblank period; vbl_count ticks at line 192) */
uint32_t plat_lines(void) {
    uint32_t v, c, v2;
    do { v = vbl_count; c = REG_VCOUNT; v2 = vbl_count; } while (v != v2);
    int d = (int)c - 192; if (d < 0) d += 263;
    return v * 263 + (uint32_t)d;
}
void plat_mark_drawn_step(void) { wl_step0 = plat_lines(); }

int plat_display_w(void) { return SCR_W; }
int plat_display_h(void) { return SCR_H; }
uint32_t plat_ticks_ms(void) { return (uint32_t)(vbl_count * 500 / 60); }   /* v1.3: = the old 30 fps frame_no*1000/60, independent of the frame rate */
int plat_frame_no(void) { return frame_no; }

/* =========================================================== input */
/* player (objPlayerMouse or child) standing on a knocked-out / crawling enemy? */
static int near_downed_enemy(void) {
#if defined(OBJ_objPlayerMouse) && defined(OBJ_objKnockedOut)
    Inst* p = gm_first(OBJ_objPlayerMouse);
    if (p == &gm_dummy) return 0;
    static const int downed[] = { OBJ_objKnockedOut,
#ifdef OBJ_objECrawl
        OBJ_objECrawl,
#endif
#ifdef OBJ_objHoboKnockedOut
        OBJ_objHoboKnockedOut,
#endif
        -1 };
    for (int k = 0; downed[k] >= 0; k++) {
        const int16_t* d = gm_obj_desc[downed[k]];
        for (; d && *d >= 0; d++)
            for (Inst* i = gm_obj_head[*d]; i; i = i->onext) {
                if (i->destroyed || !i->active) continue;
                float dx = i->x - p->x, dy = i->y - p->y;
                if (dx * dx + dy * dy < 20.0f * 20.0f) return 1;
            }
    }
#endif
    return 0;
}

/* from user tree 2026-11-05 */

/* v1.8 story-scene guard exemption. The v1.6/v1.7 death soft-lock guards below assume "objPlayer gone for ~2 s" or
   "objPlayerDead + objPlayer together for ~2.5 s" means a stuck death screen. Scripted story scenes break both
   assumptions (Jacket is shot on purpose and the scene keeps going: Dream / Hospital / Sequence 12b of PART FOUR),
   so the guard restarted the level in a loop. In these rooms, or while a conversation box is open, the guards stay off. */
static int gm_story_scene_now(void) {
#ifdef OBJ_objPhoneConversation
    if (gm_first(OBJ_objPhoneConversation) != &gm_dummy) return 1;
#endif
    switch (gm_room) {
#ifdef RM_rmDream1
    case RM_rmDream1:
#endif
#ifdef RM_rmDream2
    case RM_rmDream2:
#endif
#ifdef RM_rmDream3
    case RM_rmDream3:
#endif
#ifdef RM_rmHospitalTitle
    case RM_rmHospitalTitle:
#endif
#ifdef RM_rmSequence12b
    case RM_rmSequence12b:
#endif
#ifdef RM_rmSequence12bDownstairs
    case RM_rmSequence12bDownstairs:
#endif
#ifdef RM_rmSequence12c
    case RM_rmSequence12c:
#endif
#ifdef RM_rmHospitalCutscene
    case RM_rmHospitalCutscene:
#endif
#ifdef RM_rmHospitalTopFloor
    case RM_rmHospitalTopFloor:
#endif
#ifdef RM_rmHospitalEntrance
    case RM_rmHospitalEntrance:
#endif
#ifdef RM_rmHospitalTransition
    case RM_rmHospitalTransition:
#endif
        return 1;
    default:
        return 0;
    }
}

/* v1.8: a room that already contains an objPlayerDead on its first frame has a SCRIPTED death (head explosion,
   flashback body): idempotent per room, safe to call several times per poll. */
extern uint32_t gm_room_epoch;
static int gm_scripted_death_room(void) {
#ifdef OBJ_objPlayerDead
    static uint32_t sc_ep = 0xFFFFFFFFu; static int sc_flag;
    if (sc_ep != gm_room_epoch) {
        sc_ep = gm_room_epoch;
        sc_flag = gm_first(OBJ_objPlayerDead) != &gm_dummy;
#ifdef OBJ_objPlayerBombDead
        if (gm_first(OBJ_objPlayerBombDead) != &gm_dummy) sc_flag = 1;
#endif
    }
    return sc_flag;
#else
    return 0;
#endif
}

void plat_poll_input(InputState* in) {
    scanKeys();
    uint32_t h = keysHeld();
    memset(in->key, 0, sizeof in->key);
    memset(in->mb, 0, sizeof in->mb);
    /* gameplay room = an objPlayer instance exists; everything else is a menu / selection screen */
    int menu = 1;
#ifdef OBJ_objPlayer
    menu = gm_first(OBJ_objPlayer) == &gm_dummy;
#endif
    if (h & KEY_UP) { in->key[38] = 1; in->key['W'] = 1; }
    if (h & KEY_DOWN) { in->key[40] = 1; in->key['S'] = 1; }
    if (h & KEY_LEFT) { in->key[37] = 1; in->key['A'] = 1; }
    if (h & KEY_RIGHT) { in->key[39] = 1; in->key['D'] = 1; }


    /* player dead (objPlayerDead in a gameplay room): R restarts (objEffector: keyboard_check_pressed(restartkey)
       acts only while no objPlayer exists). Alive, R never sends 'R' (bosses / hobo / van use that key). */
    int dead = 0;
    /* v2.6: track epoch so reloading the SAME room on death resets all death-detection timers cleanly */
    static uint32_t d_ep = 0xFFFFFFFFu;
    static int alive_seen, absent, rst_wait, both_wait, dead_r_armed;
    if (d_ep != gm_room_epoch) { d_ep = gm_room_epoch; alive_seen = 0; absent = 0; rst_wait = 0; both_wait = 0; dead_r_armed = 0; }
#if defined(OBJ_objPlayerDead) && defined(OBJ_objEffector)
    dead = menu && gm_first(OBJ_objPlayerDead) != &gm_dummy && gm_first(OBJ_objEffector) != &gm_dummy;
/* from user tree 2026-11-05 */
#ifdef OBJ_objPlayerBombDead
    if (menu && gm_first(OBJ_objPlayerBombDead) != &gm_dummy && gm_first(OBJ_objEffector) != &gm_dummy) dead = 1;
#endif
    if (!menu) { alive_seen = 1; absent = 0; }
    else if (alive_seen && gm_first(OBJ_objEffector) != &gm_dummy) { if (absent < 1000) absent++; }
    else absent = 0;
    if (gm_story_scene_now()) absent = 0;
    if (menu && absent >= 60) dead = 1;
    if (!alive_seen || gm_scripted_death_room()) dead = 0;
#endif
    /* v2.6: require R to be released once after dying before arming restart, so holding R to attack on the
       death frame never misfires an instant restart or poisons rst_wait. */
    if (!dead) { dead_r_armed = 0; rst_wait = 0; }
    else {
        if (!(h & KEY_R)) dead_r_armed = 1;
        if (rst_wait > 0) { extern int gm_force_restart_req; if (++rst_wait > 60) { gm_force_restart_req = 1; rst_wait = 0; } }
        else if ((dead_r_armed && (h & KEY_R)) || rest_touch) rst_wait = 1;
    }
#if defined(OBJ_objPlayerDead)
    {   /* v2.6: objPlayer + objPlayerDead coexisting = soft-lock (uses req=2 auto anti-loop guard) */
        extern int gm_force_restart_req;
        if (!menu && gm_first(OBJ_objPlayerDead) != &gm_dummy && !gm_story_scene_now() && !gm_scripted_death_room()) { if (++both_wait > 150) { gm_force_restart_req = 2; both_wait = 0; } }
        else both_wait = 0;
    }
#endif
    if (dead && ((dead_r_armed && (h & KEY_R)) || rest_touch)) {
        in->key['R'] = 1;
    } else if (!dead && (h & KEY_R)) {                    /* attack, or execute a downed enemy (Space) */
        if (!menu && near_downed_enemy()) in->key[32] = 1; else in->mb[1] = 1;
    }
    if (h & KEY_L) { in->mb[2] = 1; }                     /* interact, pick up / throw */
    if (h & KEY_START) { if (menu && !dead) in->key[13] = 1; else in->key[27] = 1; }   /* pause (also while dead!) */
    if (menu && !dead) {                                  /* A/B only navigate menus */
        if (h & KEY_A) { in->key[13] = 1; in->mb[1] = 1; }
        if (h & KEY_B) in->key[27] = 1;
    }
#ifdef OBJ_objMaskMenu
    /* mask selection at level start (objMaskMenu: W/S = D-pad scroll, Enter / click selects): A confirms */
    if ((h & KEY_A) && !menu && gm_first(OBJ_objMaskMenu) != &gm_dummy) in->key[13] = 1;
#endif
    /* logic v0.5 #6: A in gameplay = advance the dialogue (gm_core.c delivers it to objPhoneConversation only,
       never as a mouse click: A must not attack) */
    { extern int gm_btn_accept; gm_btn_accept = (h & KEY_A) && !menu; }
    /* v0.7 ui: on-screen LOOK toggle (bottom-right of the bottom screen) = the PC's SHIFT "look further":
       a tap that STARTS on the button flips it (key 16 held while on); that touch never moves the cursor.
       Shown only in gameplay (objPlayer, no mask selection); switched off on death / a new level. */
    {
        int vis = !menu;
#ifdef OBJ_objMaskMenu
        if (vis && gm_first(OBJ_objMaskMenu) != &gm_dummy) vis = 0;
#endif
        extern int gm_level_room; static int lvl = -2;
        if (dead || gm_level_room != lvl) look_on = 0;
        lvl = gm_level_room;
        look_vis = vis;
        int sv = gm_hud_mode;
#ifdef OBJ_objMaskMenu
        if (sv && gm_first(OBJ_objMaskMenu) != &gm_dummy) sv = 0;
#endif
#ifdef OBJ_objPhoneConversation
        if (sv && gm_first(OBJ_objPhoneConversation) == &gm_dummy) sv = 0;
#else
        sv = 0;
#endif
        skip_vis = sv;
        rest_vis = dead && gm_hud_mode && !sv;
    }
    /* stylus = relative cursor (touchpad style) */
    if (h & KEY_TOUCH) {
        touchPosition t; touchRead(&t);
        if (t.px || t.py) {
            if (!touching) {                              /* touch start: on a HUD button? */
                look_touch = look_vis && t.px >= LOOK_X0 - 4 && t.px <= LOOK_X1 + 4 && t.py >= LOOK_Y0 - 4 && t.py <= LOOK_Y1 + 4;
                if (look_touch) look_on ^= 1;
                /* v0.8: SKIP button: a touch starting on it skips the current conversation (never moves the cursor) */
                skip_touch = skip_vis && t.px >= SKIP_X0 - 4 && t.px <= SKIP_X1 + 4 && t.py >= SKIP_Y0 - 4 && t.py <= SKIP_Y1 + 4;
                if (skip_touch) { extern int gm_btn_skip; gm_btn_skip = 1; }
                /* v2.6: RESTART button on death screen */
                rest_touch = rest_vis && t.px >= REST_X0 - 4 && t.px <= REST_X1 + 4 && t.py >= REST_Y0 - 4 && t.py <= REST_Y1 + 4;
                if (rest_touch && dead) in->key['R'] = 1;
            } else if (!look_touch && !skip_touch && !rest_touch) {
                float g = menu ? 1.5f : 2.0f;             /* gameplay: 1 screen px = 1 world px (cursor clamped in gm_builtins) */
                mouse_sx += (t.px - touch_last_x) * g;
                mouse_sy += (t.py - touch_last_y) * g;
                if (mouse_sx < 2) mouse_sx = 2; if (mouse_sx > 253) mouse_sx = 253;
                if (mouse_sy < 2) mouse_sy = 2; if (mouse_sy > 189) mouse_sy = 189;
            }
            touch_last_x = t.px; touch_last_y = t.py; touching = 1;
        }
    } else { touching = 0; look_touch = 0; skip_touch = 0; rest_touch = 0; }
    if (look_on && look_vis) in->key[16] = 1;
    in->mouse_dx = mouse_sx; in->mouse_dy = mouse_sy;
#ifdef HM_TESTENV
    { extern void lvlb_test_input(InputState*); lvlb_test_input(in); }   /* LEVELS-B test ROMs: HM_CHEAT in:KEY:val */
#endif
#ifdef HM_LVLA_TEST
    { extern void lvla_inject(InputState* in); lvla_inject(in); }   /* LEVELS-A melonDS autopilot (test ROMs only) */
#endif
}

/* =========================================================== rendering */
static inline uint16_t rgb15(int32_t bgr) { return gm_c555(bgr); }
#define PFBITS(f) (((union { float f_; uint32_t u_; }){ .f_ = (f) }).u_)
/* float -> 16.16 fixed point with integer ops (truncating toward zero, saturating at +-32768) */
static inline int32_t pfx16(float f) {
    uint32_t u = PFBITS(f), a = u & 0x7FFFFFFFu; int e = (int)(a >> 23) - 127;
    if (e < -16) return 0;
    if (e >= 15) return (u >> 31) ? -0x7FFFFFFF : 0x7FFFFFFF;
    uint32_t m = (a & 0x7FFFFFu) | 0x800000u;
    int32_t r = e >= 7 ? (int32_t)(m << (e - 7)) : (int32_t)(m >> (7 - e));
    return (u >> 31) ? -r : r;
}
static int fog_on; static uint16_t fog_col;

static void emit_quad(const DrawOp* op, int nv, int z, int tex, int polyid) {
    int a5 = (pfx16(op->alpha) * 31 + 32768) >> 16;
    int32_t cols[4] = { op->col[0], op->col[1], op->col[2], op->col[3] };
    if (op->tex.kind == TEX_RADIAL && op->blend != BLEND_SUB) { for (int i = 0; i < 4; i++) cols[i] = op->col[0]; }
    if (op->blend == BLEND_ADD) {
        /* additive -> translucent towards the normalised colour, alpha ~ brightness */
        int mx = 1;
        for (int i = 0; i < 4; i++) { int32_t c = cols[i]; int m = c & 255; if (((c >> 8) & 255) > m) m = (c >> 8) & 255; if (((c >> 16) & 255) > m) m = (c >> 16) & 255; if (m > mx) mx = m; }
        a5 = (a5 * mx) / 255;
        for (int i = 0; i < 4; i++) { int32_t c = cols[i];
            int r = ((c & 255) * 255) / mx, g = (((c >> 8) & 255) * 255) / mx, b = (((c >> 16) & 255) * 255) / mx;
            cols[i] = (r > 255 ? 255 : r) | ((g > 255 ? 255 : g) << 8) | ((b > 255 ? 255 : b) << 16); }
    }
    else if (op->blend == BLEND_SUB && (op->tex.kind == TEX_SPRITE || op->tex.kind == TEX_BG || op->tex.kind == TEX_SURFACE)) {
        /* texture already encodes the darkening; modulate by vertex colour brightness */
        int32_t c = op->col[0]; int lum = ((c & 255) + ((c >> 8) & 255) + ((c >> 16) & 255)) / 3;
        a5 = (a5 * lum) / 255;
        for (int i = 0; i < 4; i++) cols[i] = 0x7FFF7FFF;  /* white so texture black stays black */
    }
    else if (op->blend == BLEND_SUB) {
        /* subtractive darkening -> black with alpha ~ colour brightness */
        int32_t c = op->col[0]; int lum = ((c & 255) + ((c >> 8) & 255) + ((c >> 16) & 255)) / 3;
        if (op->tex.kind == TEX_RADIAL) { int32_t e = op->col[1]; lum = ((e & 255) + ((e >> 8) & 255) + ((e >> 16) & 255)) / 3; }
        a5 = (a5 * lum) / 255;
        for (int i = 0; i < 4; i++) cols[i] = 0;
    }
    if (a5 <= 0) return;
    if (a5 > 31) a5 = 31;
    /* translucent polygons (alpha < 31 or A3I5/A5I3 textures) need distinct ids: a translucent pixel is not
       drawn over a translucent pixel of the same polygon id */
    int transl = a5 < 31 || (tex >= 0 && (((texs[tex].param >> 26) & 7) == GL_RGB32_A3 || ((texs[tex].param >> 26) & 7) == GL_RGB8_A5));
    uint32_t fmt = POLY_ALPHA(a5) | POLY_ID(transl ? polyid : 0) | POLY_CULL_NONE;
    int fogged = op->fog && tex >= 0;
    if (fogged) { fmt |= POLY_TOON_HIGHLIGHT; }
    glPolyFmt(fmt);
    if (tex >= 0) {
        TexEnt* t = &texs[tex];
        GFX_TEX_FORMAT = t->param;
        if (t->pal >= 0) {
            uint32_t pfmt = (t->param >> 26) & 7;
            GFX_PAL_FORMAT = (pfmt == GL_RGB4) ? (pals[t->pal].off >> 3) : (pals[t->pal].off >> 4);
        }
    } else {
        GFX_TEX_FORMAT = 0;
    }
    /* vertices in quarter pixels (rounded). Textured quads are snapped to whole pixels so that adjacent
       sprites/tiles share exact edges (no hairline seams) and glyphs stay crisp; a quad that would collapse
       (thin bullet / line sprite) keeps its sub-pixel coordinates. */
    int vx[4], vy[4];
    for (int i = 0; i < nv; i++) {
        /* float -> quarter pixels with integer ops only (no soft-float calls): floor(x*4 + 0.5), clamped */
        int32_t X = pfx16(op->v[i].x), Y = pfx16(op->v[i].y);
        int ix = (X >> 14) + ((X >> 13) & 1), iy = (Y >> 14) + ((Y >> 13) & 1);
        if (ix < -28000) ix = -28000; else if (ix > 28000) ix = 28000;
        if (iy < -28000) iy = -28000; else if (iy > 28000) iy = 28000;
        vx[i] = ix; vy[i] = iy;
    }
    if (tex >= 0 && nv == 4) {
        int sx[4], sy[4], mnx = 1 << 30, mxx = -(1 << 30), mny = 1 << 30, mxy = -(1 << 30);
        for (int i = 0; i < 4; i++) {
            sx[i] = ((vx[i] + 2) >> 2) << 2; sy[i] = ((vy[i] + 2) >> 2) << 2;
            if (sx[i] < mnx) mnx = sx[i]; if (sx[i] > mxx) mxx = sx[i];
            if (sy[i] < mny) mny = sy[i]; if (sy[i] > mxy) mxy = sy[i];
        }
        if (mxx > mnx && mxy > mny) for (int i = 0; i < 4; i++) { vx[i] = sx[i]; vy[i] = sy[i]; }
    }
    glBegin(nv == 3 ? GL_TRIANGLES : GL_QUADS);
    float us = tex >= 0 ? texs[tex].us : 1, vs = tex >= 0 ? texs[tex].vs : 1;
    float uo = tex >= 0 ? texs[tex].uo : 0, vo = tex >= 0 ? texs[tex].vo : 0;
    /* plain textures (no sub-rect origin, no downsampling): texcoords via integer ops */
    int uv_int = PFBITS(us) == 0x3F800000u && PFBITS(vs) == 0x3F800000u;
    int32_t iuo = (int32_t)uo << 4, ivo = (int32_t)vo << 4;    /* sub-rect origins are whole texels */
    for (int i = 0; i < nv; i++) {
        if (fogged || cols[i] == 0x7FFF7FFF) glColor(RGB15(31, 31, 31)); else glColor(rgb15(cols[i]));
        if (tex >= 0) {
            if (uv_int) glTexCoord2t16((t16)((pfx16(op->v[i].u) >> 12) - iuo), (t16)((pfx16(op->v[i].v) >> 12) - ivo));
            else glTexCoord2t16((t16)(int)((op->v[i].u - uo) * us * 16.0f), (t16)(int)((op->v[i].v - vo) * vs * 16.0f));
        }
        glVertex3v16((v16)vx[i], (v16)vy[i], (v16)z);
    }
    glEnd();
}

/* v1.3 render (gm_wq.c): resident texture of a plain sprite frame (requests the upload like a draw would):
   TEXIMAGE_PARAM + PLTT_BASE for the GX lists, -1 while not drawable */
int plat_wq_tex(const PakFrame* fr, uint32_t* param, uint32_t* pal) {
    int t = tex_for_frame(fr);
    if (t < 0) { *param = 0; *pal = 0; return -1; }
    *param = texs[t].param; *pal = 0;
    if (texs[t].pal >= 0) *pal = (((texs[t].param >> 26) & 7) == GL_RGB4) ? (pals[texs[t].pal].off >> 3) : (pals[texs[t].pal].off >> 4);
    return t;
}
static int op_texture(const DrawOp* op) {
    spk_cur_spr = -1;
    switch (op->tex.kind) {
    case TEX_SPRITE: {
        int mip = op->tex.pad;
        PakFrame* fr = spr_frame_mip(op->tex.id, op->tex.img, mip);
        spk_cur_spr = op->tex.id; spk_cur_img = op->tex.img;
        if (fr && frame_raw_size(fr) > TEX_MAX_BYTES) return tex_subrect(fr, op);
        /* v1.6: the dead player's body is a priority texture (VRAM + upload budget, see tex_crit) */
        int crit = op->tex.id == gm_crit_spr;
        tex_crit = crit;
        int t = tex_for_frame(fr);
        tex_crit = 0;
        const PakSprite* sp = &pak_sprites[op->tex.id];
        int n = sp->nframes;
        if (n > 1) {
            if (t < 0) {
                /* not resident yet: show the neighbouring animation frame that was on screen in the previous frame
                   (torso / bullet animations never blink out). Only frames drawn last frame qualify: a static
                   frame of a strip (sprWeapons: one weapon per frame) must not show another weapon (v0.5 #10).
                   The dead body accepts any resident frame of its own sprite until its frame arrives. */
                for (int k = 1; k < n && (crit || k <= 2) && t < 0; k++) {
                    int j = op->tex.img - k; while (j < 0) j += n;
                    const PakFrame* jf = spr_frame_mip(op->tex.id, j, mip);
                    int c = jf && jf->data_size ? tex_lookup(frame_key(jf), jf->data_off, jf->pal_off) : -1;
                    if (c >= 0 && tex_ok(c) && (crit || texs[c].last + 1 >= (uint32_t)frame_no)) { texs[c].last = frame_no; t = c; }
                }
            } else if (up_frame_bytes < UP_BUDGET / 2) {
                /* prefetch the next animation frame while there is upload bandwidth left */
                PakFrame* nf = spr_frame_mip(op->tex.id, (op->tex.img + 1) % n, mip);
                if (nf && frame_raw_size(nf) <= TEX_MAX_BYTES && tex_lookup(frame_key(nf), nf->data_off, nf->pal_off) < 0) tex_for_frame(nf);
            }
        }
        return t;
    }
    case TEX_BG: {
        PakFrame* fr = bg_frame(op->tex.id);
        if (fr && frame_raw_size(fr) > TEX_MAX_BYTES) return tex_subrect(fr, op);
        return tex_for_frame(fr);
    }
    case TEX_FONT: {
        PakFrame* fr = font_frame_mip(op->tex.id, op->tex.pad);
        spk_cur_spr = -2 - op->tex.id; spk_cur_img = op->tex.pad;
        /* big atlases (fntGrade / fntUnlock / fntChapter ...: 32-256KB at 1:1) are uploaded per glyph rectangle:
           a whole 64KB atlas often finds no free VRAM block next to a full gameplay frame (pause: PAUSE missing) */
        if (fr && frame_raw_size(fr) > 16 * 1024) return tex_subrect(fr, op);
        return tex_for_frame(fr);
    }
    case TEX_RADIAL: {
        if (op->tex.id == HM_DARK_TEXID) return tex_dark();
        if (op->blend == BLEND_SUB) return tex_radial(0);
        int32_t c1 = op->col[0] & 0xFFFFFF, c2 = op->col[1] & 0xFFFFFF;
        return tex_radial(c1 == c2 ? 2 : 1);
    }
    case TEX_SURFACE: return tex_dynamic(TK_SURF, (uint32_t)op->tex.id, 0, gm_surf_ver[op->tex.id], op->tex);
    case TEX_DYNSPR: return tex_dynamic(TK_DYNSPR, (uint32_t)(uint16_t)op->tex.id, (uint32_t)(uint16_t)op->tex.img, 1, op->tex);
    case TEX_CAPTURE: return tex_dynamic(TK_CAPTURE, 0, 0, (uint32_t)frame_no, op->tex);
    }
    return -1;
}

static DisplayList last_dl; static int last_start;
/* the darkness overlay only exists as a DS texture: the software rasterizer must skip it */
static inline int is_dark_op(const DrawOp* op) { return op->op == OP_QUAD_TEX && op->tex.kind == TEX_RADIAL && op->tex.id == HM_DARK_TEXID; }
#ifdef HM_DEBUGCON
static int dbg_miss[8], dbg_lastmiss;
#endif

/* ---- per-frame 3D submission state */
static int pz, ppolyid, pnpoly, pnvert;
static inline int present_full(void) { return pnpoly >= 2000 || pnvert >= 6100; }
/* from user tree 2026-11-05 */
/* v1.7: soft limit for the bulk of the list; the last PRESENT_TAIL ops (topmost: player, enemies in front, GUI) may use the reserve up to the hard limit */
#define PRESENT_TAIL 96
static inline int present_soft_full(void) { return pnpoly >= 1830 || pnvert >= 5450; }
/* tint (multiply) + alpha applied to replayed frozen ops (pause background) */
static int32_t present_tint = 0xFFFFFF; static float present_alpha = 1.0f; static int present_frozen;
static void present_op(const DrawOp* op0) {
    const DrawOp* op = op0;
    DrawOp tmp;
    if (op->op == OP_CLEAR) { pending_clear = op->col[0] | 0x01000000; return; }
    if (op->op == OP_STATIC) {   /* v1.3 render: static world layer, GX lists in world coordinates (gm_wq.c) */
        extern void wq_present(const DrawOp* op, int32_t tint, float alpha, int* pz, int* npoly, int* nvert);
        wq_present(op, present_tint, present_alpha, &pz, &pnpoly, &pnvert); return; }
    if (op->op == OP_ROOMFX) {   /* v1.9 ROOMS: aggregate dance floor (gm_perf_rooms.c) */
        extern void gm_rooms_present(const DrawOp* op, int32_t tint, float alpha, int* pz, int* npoly, int* nvert);
        gm_rooms_present(op, present_tint, present_alpha, &pz, &pnpoly, &pnvert); return; }
    /* (subtractive darkness / additive ops keep their own colour: tinting them would lighten the darkness) */
    if (((present_tint & 0xFFFFFF) != 0xFFFFFF || present_alpha < 1.0f) && op0->blend == BLEND_NORMAL) {
        tmp = *op0; op = &tmp;
        for (int k = 0; k < 4; k++) {
            int32_t c = tmp.col[k], t = present_tint;
            tmp.col[k] = (((c & 255) * (t & 255)) >> 8) | (((((c >> 8) & 255) * ((t >> 8) & 255)) >> 8) << 8) | (((((c >> 16) & 255) * ((t >> 16) & 255)) >> 8) << 16);
        }
        tmp.alpha *= present_alpha;
    }
    int tex = -1;
    if (op->op == OP_QUAD_TEX) {
        /* additive glow circles around player/enemies: dropped in gameplay rooms (cheap lighting) */
        if (op->tex.kind == TEX_RADIAL && op->blend == BLEND_ADD && (gm_hud_mode || present_frozen)) return;
        if (op->blend == BLEND_SUB && (op->tex.kind == TEX_SPRITE || op->tex.kind == TEX_BG || op->tex.kind == TEX_SURFACE)) tex = tex_subtract(op);
        else tex = op_texture(op);
        if (tex < 0) {
#ifdef HM_DEBUGCON
            dbg_miss[op->tex.kind & 7]++; dbg_lastmiss = op->tex.id;
#endif
            /* logic v0.5: darkness map not uploaded yet (first frames of a dark room): plain darkness, never a
               fully lit flash */
            if (is_dark_op(op)) { DrawOp d = *op; d.op = OP_QUAD_COL; d.alpha = 0.9f; for (int k = 0; k < 4; k++) d.col[k] = 0;
                emit_quad(&d, 4, pz, -1, ppolyid); pz += 2; pnpoly++; pnvert += 4; if (++ppolyid > 62) ppolyid = 1; }
            return; }       /* not resident yet */
    }
    emit_quad(op, op->op == OP_TRI_COL ? 3 : 4, pz, tex, ppolyid);
    pz += 2; pnpoly++;
    { int32_t k0 = FKEY(op->v[0].x), k1 = FKEY(op->v[2].x), k2 = FKEY(op->v[0].y), k3 = FKEY(op->v[2].y);
      /* inside [0,256)x[0,192) by both diagonal corners -> no clipping (cheap integer test) */
      pnvert += (k0 >= 0 && k1 >= 0 && k2 >= 0 && k3 >= 0 && k0 < 0x43800000 && k1 < 0x43800000 && k2 < 0x43400000 && k3 < 0x43400000) ? 4 : 8; }
    if (++ppolyid > 62) ppolyid = 1;
}

/* v0.5 (#1/#13): redundant layered draws. The fake-3D title (the same sprite drawn ~40x, each copy 0.13 px
   further) and the selected menu item (text drawn ~10x at 0.5 px steps) put hundreds of big polygons on the same
   scanlines: on hardware the 3D engine runs out of per-scanline time (white bands / boxes in the menu; melonDS
   does not emulate that). Walking the list backwards, an opaque binary-alpha sprite/glyph quad is dropped when a
   later kept quad of the same texture rectangle is the same quad translated by less than 0.9 px: the layered look
   keeps one layer per pixel of displacement. */
static uint8_t* skipbuf; static int skipcap;
static inline int op_opaque_binary(const DrawOp* op) {
    if (op->op != OP_QUAD_TEX || op->blend != BLEND_NORMAL || op->fog || PFBITS(op->alpha) < 0x3F7D70A4u /* 0.99 */) return 0;
    if (op->tex.kind == TEX_SPRITE) { const PakFrame* fr = spr_frame_mip(op->tex.id, op->tex.img, op->tex.pad); return fr && fr->fmt <= 1; }
    if (op->tex.kind == TEX_FONT) return 1;   /* fonts are 4bpp binary */
    return 0;
}
static inline int near_translate(const DrawOp* a, const DrawOp* b) {
    if (a->tex.kind != b->tex.kind || a->tex.id != b->tex.id || a->tex.img != b->tex.img || a->tex.pad != b->tex.pad) return 0;
    for (int k = 0; k < 4; k++)
        if (PFBITS(a->v[k].u) != PFBITS(b->v[k].u) || PFBITS(a->v[k].v) != PFBITS(b->v[k].v)) return 0;
    /* fixed point (1/256 px): pure translation of less than 0.9 px; layers of one flat colour (black shadow
       copies) only show their silhouette: up to 2.5 px */
    int lim = 230;
    if (a->col[0] == b->col[0] && a->col[1] == b->col[1] && a->col[2] == b->col[2] && a->col[3] == b->col[3] &&
        a->col[0] == a->col[1] && a->col[0] == a->col[2] && a->col[0] == a->col[3]) lim = 640;
    int dx0 = (pfx16(a->v[0].x) - pfx16(b->v[0].x)) >> 8, dy0 = (pfx16(a->v[0].y) - pfx16(b->v[0].y)) >> 8;
    if (dx0 > lim || dx0 < -lim || dy0 > lim || dy0 < -lim) return 0;
    for (int k = 1; k < 4; k++) {
        int dx = ((pfx16(a->v[k].x) - pfx16(b->v[k].x)) >> 8) - dx0, dy = ((pfx16(a->v[k].y) - pfx16(b->v[k].y)) >> 8) - dy0;
        if (dx > 16 || dx < -16 || dy > 16 || dy < -16) return 0;
    }
    return 1;
}
/* v0.6 perf: candidate pairs are pre-filtered on a packed texture key and the first vertex position
   (near_translate needs equal texture refs and |d| <= 640/256 px), so the 32-op window costs a few integer
   compares per pair instead of a full near_translate call (was ~8 ms per frame in gameplay rooms) */
static uint32_t* skkey; static int32_t* skxy; static int skkcap;
/* v0.7: compact per-op copies of what near_translate tests (16.16 vertex coords, uniform colour), so the
   candidate pairs are rejected without re-reading the big DrawOps; near_translate() confirms the survivors */
static int32_t* skv; static int32_t* skc; static int skvcap;
#if defined(HM_DEBUGCON) || defined(HM_PERFLOG)
int hm_dbg_nt, hm_dbg_it;
#endif
static void compute_skips(const DisplayList* dl, int start) {
    /* v2.3 OOM: GM_GROW keeps the old buffer when it cannot grow (the previous code assigned realloc's NULL
       straight back, leaking the block it still needed), and the caps stay truthful so a later, smaller frame
       still works. No skip analysis this frame = every op is drawn the plain way. */
    if (skipcap < dl->n || !skipbuf) GM_GROW(skipbuf, skipcap, dl->n + 256, uint8_t);
    if (!skipbuf || skipcap < dl->n) return;
    if (skkcap < dl->n || !skkey || !skxy) GM_GROW2(skkey, skxy, skkcap, dl->n + 256, uint32_t, int64_t);
    if (!skkey || !skxy || skkcap < dl->n) { memset(skipbuf, 0, dl->n); return; }
    if (skvcap < dl->n || !skv || !skc) GM_GROW2(skv, skc, skvcap, dl->n + 256, int32_t[8], int32_t[2]);
    if (!skv || !skc || skvcap < dl->n) { memset(skipbuf, 0, dl->n); return; }
    memset(skipbuf, 0, dl->n);
    int n = dl->n;
    for (int i = start; i < n; i++) {
        const DrawOp* op = &dl->ops[i];
        if (op->op != OP_QUAD_TEX || (op->tex.kind != TEX_SPRITE && op->tex.kind != TEX_FONT) || op->blend != BLEND_NORMAL) { skkey[i] = 0; continue; }
        /* v0.7: the texel rect is part of the key (near_translate needs identical u/v): glyphs of one font atlas
           no longer share one chain (menus: ~8 ms -> well under 1 ms) */
        {   uint32_t h = (((uint32_t)(uint16_t)op->tex.id << 16) ^ ((uint32_t)(uint16_t)op->tex.img << 4) ^ ((uint32_t)op->tex.pad << 1) ^ ((uint32_t)op->tex.kind << 28));
            h = (h ^ PFBITS(op->v[0].u)) * 0x9E3779B1u; h = (h ^ PFBITS(op->v[0].v)) * 0x85EBCA77u;
            h = (h ^ PFBITS(op->v[2].u)) * 0xC2B2AE3Du; h = (h ^ PFBITS(op->v[2].v)) * 0x27D4EB2Fu;
            skkey[i] = (h ^ (h >> 15)) | 1u; }
        skxy[i * 2] = pfx16(op->v[0].x) >> 8; skxy[i * 2 + 1] = pfx16(op->v[0].y) >> 8;
        for (int q = 0; q < 4; q++) { skv[i * 8 + q] = pfx16(op->v[q].x); skv[i * 8 + 4 + q] = pfx16(op->v[q].y); }
        skc[i * 2] = (op->col[0] == op->col[1] && op->col[0] == op->col[2] && op->col[0] == op->col[3]);
        skc[i * 2 + 1] = op->col[0];
    }
    /* walking backwards, each candidate links to the next later op of the same key bucket */
    static int sklast[256];
    for (int b = 0; b < 256; b++) sklast[b] = -1;
    static int* skn; static int skncap;
    if (skncap < n || !skn) GM_GROW(skn, skncap, n + 256, int);   /* v2.3 OOM */
    if (!skn || skncap < n) return;
    for (int i = n - 1; i >= start; i--) {
        uint32_t k = skkey[i];
        if (!k) continue;
        int bk = (int)((k ^ (k >> 8) ^ (k >> 16) ^ (k >> 24)) & 255);
        int32_t x = skxy[i * 2], y = skxy[i * 2 + 1];
        const DrawOp* op = &dl->ops[i];
        for (int j = sklast[bk]; j >= 0 && j <= i + 32; j = skn[j]) {
            if (skkey[j] != k || skipbuf[j]) continue;
            int32_t dx = skxy[j * 2] - x, dy = skxy[j * 2 + 1] - y;
            if (dx > 650 || dx < -650 || dy > 650 || dy < -650) continue;
            {   /* the geometric part of near_translate on the compact copies (same arithmetic) */
                int lim = (skc[i * 2] && skc[j * 2] && skc[i * 2 + 1] == skc[j * 2 + 1]) ? 640 : 230;
                const int32_t* va = &skv[i * 8]; const int32_t* vb = &skv[j * 8];
                int dx0 = (va[0] - vb[0]) >> 8, dy0 = (va[4] - vb[4]) >> 8;
                if (dx0 > lim || dx0 < -lim || dy0 > lim || dy0 < -lim) continue;
                int bad = 0;
                for (int q = 1; q < 4 && !bad; q++) {
                    int ex = ((va[q] - vb[q]) >> 8) - dx0, ey = ((va[4 + q] - vb[4 + q]) >> 8) - dy0;
                    if (ex > 16 || ex < -16 || ey > 16 || ey < -16) bad = 1;
                }
                if (bad) continue;
            }
#if defined(HM_DEBUGCON) || defined(HM_PERFLOG)
            { extern int hm_dbg_nt; hm_dbg_nt++; }
#endif
            if (near_translate(op, &dl->ops[j]) && op_opaque_binary(&dl->ops[j])) { skipbuf[i] = 1; break; }
        }
        skn[i] = sklast[bk]; sklast[bk] = i;
    }
}
static inline int op_hidden(const DisplayList* dl, int i) { return skipcap >= dl->n && skipbuf && skipbuf[i]; }
/* v0.7 perf: in gameplay rooms (top screen = world only) layered near-identical copies are rare; compute_skips
   (~1.2 ms per frame there) runs every 8th frame while it keeps finding nothing, and every frame again as soon
   as it finds a hidden copy. Menus / title screens (not gm_hud_mode) always run it. */
static void compute_skips_adaptive(const DisplayList* dl, int start) {
    static int idle, tick;
    extern int gm_hud_mode;
    if (gm_hud_mode && idle >= 30 && (++tick & 7)) {
        if (skipcap < dl->n || !skipbuf) { GM_GROW(skipbuf, skipcap, dl->n + 256, uint8_t); if (!skipbuf || skipcap < dl->n) return; }   /* v2.3 OOM */
        memset(skipbuf, 0, dl->n);
        return;
    }
    compute_skips(dl, start);
    int any = 0;
    for (int i = start; i < dl->n; i++) if (skipbuf && skipbuf[i]) { any = 1; break; }
    if (any || !gm_hud_mode) idle = 0; else if (idle < 1000) idle++;
}

/* v0.5 (#11/#12) pause background: the last gameplay frame (display list, floor BG3 affine, backdrop gradient)
   is frozen by screen_save and re-presented under the pause menu wherever the game draws its screenshot
   (TEX_CAPTURE op): always the current room/floor, no 128KB screenshot texture, no software raster. */
static DisplayList frozen_dl; static int frozen_valid, frozen_start, frozen_bg3_mode, frozen_bd_active, frozen_idle;
void plat_on_room_reset(void) {
    /* v2.6: clear transient UI/HUD/pause/touch states on every game_load or level restart */
    look_on = 0; look_touch = 0; skip_touch = 0; rest_touch = 0; rest_vis = 0;
    sub_frozen = 0; frozen_valid = 0; frozen_dl.n = 0;
    hud_band_valid = 0; dl_shown = 0; dl_flip = 0;
}
static int32_t frozen_bg3[6];
static uint16_t frozen_bd[193];

#ifdef HM_DEBUGCON
static uint32_t dbg_rowload_max, dbg_t_ring, dbg_t_3d, dbg_t_bd;   /* estimated max per-scanline polygon pixel load (overdraw), last frame */
static void dbg_rowload(const DisplayList* dl, int start) {
    static uint16_t row[192]; memset(row, 0, sizeof row);
    for (int i = start; i < dl->n; i++) {
        const DrawOp* op = &dl->ops[i]; if (op->op == OP_CLEAR) continue;
        if (op->op == OP_QUAD_TEX && (op->tex.kind == TEX_SPRITE || op->tex.kind == TEX_FONT) && op_hidden(dl, i)) continue;
        int nv = op->op == OP_TRI_COL ? 3 : 4; float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
        for (int k = 0; k < nv; k++) { if (op->v[k].x < x0) x0 = op->v[k].x; if (op->v[k].x > x1) x1 = op->v[k].x; if (op->v[k].y < y0) y0 = op->v[k].y; if (op->v[k].y > y1) y1 = op->v[k].y; }
        if (x0 < 0) x0 = 0; if (x1 > 256) x1 = 256; if (y0 < 0) y0 = 0; if (y1 > 192) y1 = 192;
        int w = (int)(x1 - x0); if (w <= 0) continue;
        for (int y = (int)y0; y < (int)y1; y++) { int v = row[y] + w; row[y] = v > 65535 ? 65535 : v; }
    }
    uint32_t m = 0; for (int y = 0; y < 192; y++) if (row[y] > m) m = row[y];
    dbg_rowload_max = m;
}
#endif

static int hud_tick;
/* v1.8: the HUD list is consumed every Nth drawn frame: 2 (15 Hz at the locked 30 fps); in plain gameplay (not dialogue / mask menu / pause /
   death screen) every 3rd at governor q2 and every 4th at q3 (q3 was already 4th everywhere), so the bottom screen costs 1/3 less */
static int hud_period(void) {
    int q = gm_gov_q, g = gm_hud_mode && !frozen_valid && !sub_frozen;
#ifdef OBJ_objMaskMenu
    if (g && gm_first(OBJ_objMaskMenu) != &gm_dummy) g = 0;
#endif
#ifdef OBJ_objPhoneConversation
    if (g && gm_first(OBJ_objPhoneConversation) != &gm_dummy) g = 0;
#endif
#if defined(OBJ_objPlayer)
    if (g && gm_first(OBJ_objPlayer) == &gm_dummy) g = 0;   /* death screen / no player */
#endif
    int r = fps60 ? (q >= 3 ? 6 : (g && q >= 2) ? 4 : 3) : (q >= 3 ? 4 : (g && q == 2) ? 3 : 2);
    if (gm_is_lowmem() && g && r < 4) r = 4;   /* DS 67 MHz: keep bottom screen at 7.5 Hz during gameplay */
#ifdef HUD_PERIOD_OLD
    r = q >= 3 ? 4 : 2;   /* v1.7 behaviour (A/B) */
#endif
    return r;
}
/* v1.5 render: will the HUD list of the frame about to be drawn be copied by plat_present (same condition)? 0 = its
   bottom-screen draw calls can be skipped (gm.h gm_hud_skip). Conservative: mask menu / dialogue / pause = wanted. */
int plat_hud_skip_next(void) {
    if (!hud_list.ops || frozen_valid || (!hud_pending && ((hud_tick + 1) % hud_period()) == 0)) return 0;   /* (copied at an even tick when no tile is still pending) */
#ifdef OBJ_objMaskMenu
    if (gm_first(OBJ_objMaskMenu) != &gm_dummy) return 0;
#endif
#ifdef OBJ_objPhoneConversation
    if (gm_first(OBJ_objPhoneConversation) != &gm_dummy) return 0;
#endif
    return 1;
}
void plat_present(DisplayList* dl, int K, RTarget* swbuf) {
#ifdef HM_PERFLOG
    uint32_t pf_qp0 = cpuGetTiming();
#endif
    if (thash_dirty) thash_rebuild();
    up_frame_bytes = 0; tf_miss_lines = 0; tf_evicts = 0;   /* v2.1 SPIKES: per-frame eviction budget */
    if (wait_size && ++wait_frames > 30) wait_size = 0;   /* reservation timed out (request vanished) */
    /* pause: is the frozen gameplay frame shown this frame? */
    int cap_i = -1;
    if (frozen_valid) {
        for (int i = 0; i < dl->n; i++) if (dl->ops[i].op == OP_QUAD_TEX && dl->ops[i].tex.kind == TEX_CAPTURE) { cap_i = i; break; }
        if (cap_i < 0) { if (++frozen_idle > 2) { frozen_valid = 0; frozen_dl.n = 0; } } else frozen_idle = 0;
    }
    sub_frozen = cap_i >= 0;
    {   int mw = 0;   /* v0.9 perf-render: lend VRAM D to the sub engine while the mask selection is up */
#ifdef OBJ_objMaskMenu
        mw = cap_i < 0 && gm_first(OBJ_objMaskMenu) != &gm_dummy;
#endif
        int dw = 0;   /* v1.0 dialogue hw: also during a dialogue (portrait as OBJs, see dlg_classify) */
#ifdef OBJ_objPhoneConversation
        dw = !mw && cap_i < 0 && gm_hud_mode && gm_first(OBJ_objPhoneConversation) != &gm_dummy;
#endif
        if (mo_dlg != (dw && !mw)) {
            mo_dlg = dw && !mw;
            /* v1.1: atomic dialogue screen from the first frame (also while VRAM D is still being handed over) */
            hud_band_valid = 0; hud_dirty = 1; dl_shown = 0; dl_flip = 0;
            if (mo_dlg && !dl_shadow) dl_shadow = (uint32_t*)malloc(256 * 192);
            if (mo_dlg && dl_shadow) memcpy(dl_shadow, (const void*)subvram, 256 * 192);
            if (mo_state == 3) { mo_img_ok = 0; hud_band_valid = 0; hud_dirty = 1; mo_hide_oam(); mo_restore_palette(); REG_BLDY_SUB = 0; memset((void*)mo_bldy, 0, sizeof mo_bldy); }
        }
        mo_update_state(mw || dw); }
    /* bottom screen HUD: keep a copy of this frame's HUD ops, rendered at the next vblank wait
       (while paused the gameplay HUD + minimap stay on the bottom screen) */
    { extern DisplayList gm_dl_hud;
      /* a new HUD list is taken only once the previous one is fully on screen (time-sliced bands) */
      /* v0.6: bottom screen: new GUI list at most every 2nd frame (15 Hz; was 7.5 Hz = choppy dialogue text),
         tiles that did not change cost only their hash */
      /* v0.7 perf: during the mask selection (bottom screen = the animated mask column) every frame, 30 Hz */
      int hud_every = 0;
#ifdef OBJ_objMaskMenu
      hud_every = gm_first(OBJ_objMaskMenu) != &gm_dummy;
#endif
      /* v0.8 perf: 30 Hz too during a dialogue when the last frame left CPU slack (smooth portrait animation;
         repeated states come from the tile cache, the striped backdrop from the per-tile snapshot) */
#ifdef OBJ_objPhoneConversation
      if (hud_budget > 48 && gm_first(OBJ_objPhoneConversation) != &gm_dummy) hud_every = 1;
#endif
      if (cap_i < 0 && ((((++hud_tick % hud_period()) == 0 || hud_every) && !hud_pending) || !hud_list.ops)) {
          /* v2.3 OOM: the HUD snapshot is a copy of gm_dl_hud; if it cannot be made the previous snapshot is
             kept (the bottom screen shows the last HUD for another frame) instead of memcpy'ing into NULL. */
          int hud_ok = (hud_list.cap >= gm_dl_hud.n && hud_list.ops) || GM_GROW(hud_list.ops, hud_list.cap, gm_dl_hud.n + 64, DrawOp);
          if (hud_ok) {
          if (gm_dl_hud.n) memcpy(hud_list.ops, gm_dl_hud.ops, gm_dl_hud.n * sizeof(DrawOp));
          hud_list.n = gm_dl_hud.n; hud_dirty = 1;
          /* v2.2 DEADHUD: on the death screen the glyph ops are snapped to a short periodic set so the tile
             cache below can hit (gm_perf_deadhud.c; the GML's own phase keeps running) */
          { extern void gm_deadhud_norm(DisplayList*); gm_deadhud_norm(&hud_list); }
          }   /* v2.3 OOM: end of hud_ok */
      } }
    /* gradient behind the floor (frozen while paused) */
    if (cap_i < 0) { extern DisplayList gm_dl_under;
#ifdef HM_DEBUGCON
      uint32_t q0 = cpuGetTiming();
#endif
      bd_active = gm_dl_under.n > 0;
      backdrop_build(&gm_dl_under, gm_room_showcolour ? gm_room_colour : 0);
#ifdef HM_DEBUGCON
      dbg_t_bd += cpuGetTiming() - q0;
#endif
    }   /* room colour in every room (rmDevolver: 0xDEE9EA) */
    else {
        int nb = bd_cur ^ 1; memcpy(bd_table[nb], frozen_bd, sizeof frozen_bd); DC_FlushRange(bd_table[nb], sizeof bd_table[0]);
        bd_cur = nb; bd_active = frozen_bd_active;
    }
    int start = 0;
    if (cap_i >= 0) {
        /* BG3 keeps the frozen frame: ring / software frame VRAM untouched, affine of that frame */
        bg3_set_affine(frozen_bg3[0], frozen_bg3[1], frozen_bg3[2], frozen_bg3[3], frozen_bg3[4], frozen_bg3[5]);
        bg3_mode = frozen_bg3_mode;
        if (K >= 0) start = K + 1;     /* (a software part of the pause room itself is dropped) */
    } else if (K >= 0) {
        /* software part: ops 0..K into a temporary 256x192 buffer, shown on BG3 (no static 96 KB BSS) */
        uint16_t* tmp_px = swbuf->px ? swbuf->px : (uint16_t*)malloc(SCR_W * SCR_H * 2);
        if (tmp_px) {
            RTarget t = *swbuf; t.px = tmp_px;
            if (dl->ops[0].op != OP_CLEAR) {
                /* start from the world composite under the view */
                raster_world(&t);
            }
            for (int i = 0; i <= K; i++) if (!is_dark_op(&dl->ops[i])) raster_op(&t, &dl->ops[i]);
            for (int y = 0; y < SCR_H; y++) {
                uint32_t* d = (uint32_t*)(bgvram + (y << 9));
                const uint16_t* s = t.px + y * SCR_W;
                for (int x = 0; x < SCR_W; x += 2) d[x >> 1] = (uint32_t)(s[x] | 0x8000) | ((uint32_t)(s[x + 1] | 0x8000) << 16);
            }
            if (!swbuf->px) free(tmp_px);
        }
        bg3_set_affine(256, 0, 0, 256, 0, 0);
        ring_valid = 0;
        bg3_mode = 2;
        start = K + 1;
    } else {
        WorldXf* w = &gm_world_xf;
        if (w->valid && gm_bg_px) {
            float rs = gm_render_scale;
            float kx = rs / (w->sx > 0 ? w->sx : w->s), ky = rs / (w->sy > 0 ? w->sy : w->s);   /* inverse of diag(sx,sy)*R */
            float pa = kx * w->cosa, pb = ky * w->sina, pc = -kx * w->sina, pd = ky * w->cosa;
            float cxb = w->cx * rs, cyb = w->cy * rs;
#ifdef HM_DEBUGCON
            { uint32_t q0 = cpuGetTiming(); ring_stream((int)cxb, (int)cyb); dbg_t_ring += cpuGetTiming() - q0; }
#elif defined(HM_PERFLOG)
            { extern uint32_t gm_pz[24]; uint32_t q0 = cpuGetTiming(); ring_stream((int)cxb, (int)cyb); gm_pz[23] += cpuGetTiming() - q0; }
#else
            ring_stream((int)cxb, (int)cyb);
#endif
            float X = cxb - 128 * pa - 96 * pb, Y = cyb - 128 * pc - 96 * pd;
            bg3_set_affine((int32_t)(pa * 256), (int32_t)(pb * 256), (int32_t)(pc * 256), (int32_t)(pd * 256),
                           (int32_t)(X * 256), (int32_t)(Y * 256));
            bg3_mode = 1;
        } else {
            bg3_mode = 0;
            /* clear colour */
            if (ring_valid || bg3_mode != 3) {
                uint32_t c = 0;
                for (int y = 0; y < SCR_H; y++) { uint32_t* d = (uint32_t*)(bgvram + (y << 9)); for (int x = 0; x < 128; x++) d[x] = c; }
                bg3_set_affine(256, 0, 0, 256, 0, 0);
                ring_valid = 0;
            }
        }
    }
    /* 3D part */
    pz = -4000; ppolyid = 1; pnpoly = 0; pnvert = 0;
#ifdef HM_PERFLOG
    uint32_t pf_q3d = cpuGetTiming();
    { extern uint32_t gm_pz[24]; gm_pz[21] += pf_q3d - pf_qp0; }
#endif
#ifdef HM_DEBUGCON
    uint32_t q3d = cpuGetTiming();
#endif
#ifdef HM_DEBUGCON
    { uint32_t q0 = cpuGetTiming(); compute_skips(dl, start); static uint32_t acc, cnt; acc += cpuGetTiming() - q0; if (++cnt == 60) { extern int hm_dbg_nt; printf("skips %lu us n%d st%d nt%d\n", (unsigned long)(acc / 60 / 34), dl->n, start, hm_dbg_nt / 60); hm_dbg_nt = 0; acc = cnt = 0; } }
#elif defined(HM_PERFLOG)
    { extern uint32_t gm_pz[24]; uint32_t q0 = cpuGetTiming(); compute_skips_adaptive(dl, start); gm_pz[19] += cpuGetTiming() - q0; gm_pz[22] += dl->n; }
#else
    compute_skips_adaptive(dl, start);
#endif
#ifdef HM_DEBUGCON
    glPolyFmt(POLY_ALPHA(31) | POLY_ID(0) | POLY_CULL_NONE); GFX_TEX_FORMAT = 0;
    glBegin(GL_QUADS); glColor(RGB15(31,0,0));
    glVertex3v16(10*SUBPIX, 10*SUBPIX, -4090); glVertex3v16(60*SUBPIX, 10*SUBPIX, -4090);
    glVertex3v16(60*SUBPIX, 60*SUBPIX, -4090); glVertex3v16(10*SUBPIX, 60*SUBPIX, -4090); glEnd();
    if ((frame_no % 60) == 0) { compute_skips(dl, start); dbg_rowload(dl, start); }
#endif
#ifndef HM_MAXOPS
#define HM_MAXOPS 100000
#endif
    /* hardware limits per frame: 2048 polygons / 6144 vertices in polygon RAM. A polygon crossing the screen
       edge is clipped into up to 8 vertices; count that so the topmost ops (player, HUD) are never dropped
       by a vertex RAM overflow. */
    for (int i = start; i < dl->n && i < HM_MAXOPS; i++) {
        /* from user tree 2026-11-05 */
        if (i >= dl->n - PRESENT_TAIL) { if (present_full()) break; }   /* v1.7: overflow drops mid-depth ops, never the topmost ones */
        else if (present_soft_full()) continue;
        const DrawOp* op = &dl->ops[i];
        if (op->op == OP_QUAD_TEX && op->tex.kind == TEX_CAPTURE) {
            if (i != cap_i) continue;          /* the game draws its screenshot twice (blur): once is enough */
            /* frozen gameplay frame, tinted like the screenshot, then darkened */
            present_tint = op->col[0] & 0xFFFFFF; present_alpha = 1.0f; present_frozen = 1;
            compute_skips(&frozen_dl, frozen_start);
            for (int k = frozen_start; k < frozen_dl.n && !present_full(); k++) {
                const DrawOp* f = &frozen_dl.ops[k];
                if (f->op == OP_QUAD_TEX && f->tex.kind == TEX_CAPTURE) continue;
                if (op_hidden(&frozen_dl, k)) continue;
                present_op(f);
            }
            compute_skips(dl, start);
            present_tint = 0xFFFFFF; present_alpha = 1.0f; present_frozen = 0;
            DrawOp d; memset(&d, 0, sizeof d); d.op = OP_QUAD_COL; d.alpha = 0.35f;
            d.v[0].x = 0; d.v[0].y = 0; d.v[1].x = SCR_W; d.v[1].y = 0; d.v[2].x = SCR_W; d.v[2].y = SCR_H; d.v[3].x = 0; d.v[3].y = SCR_H;
            present_op(&d);
            continue;
        }
        if (op_hidden(dl, i)) continue;
        present_op(op);
    }
    glFlush(GL_TRANS_MANUALSORT);
#ifdef HM_DEBUGCON
    dbg_t_3d += cpuGetTiming() - q3d;
#endif
#ifdef HM_PERFLOG
    { extern uint32_t gm_pz[24]; gm_pz[20] += cpuGetTiming() - pf_q3d; }
#endif
    clear_for_flush = pending_clear; pending_clear = 0;
#ifdef HM_PERFLOG
    if ((frame_no % 60) == 0) { static uint32_t lv; char b[96]; snprintf(b, sizeof b, "f%d v%lu r%d ops%d p%d\n", frame_no, (unsigned long)(vbl_count - lv), gm_room, dl->n, pnpoly); hm_ramlog(b); lv = vbl_count; }
#endif
#ifdef HM_DEBUGCON
    if ((frame_no % 60) == 0) {
        int nt = 0; for (int i = 0; i < NTEX; i++) nt += texs[i].used;
        { static uint32_t lv; extern uint32_t gm_prof_logic, gm_prof_draw, gm_prof_present;
          /* timer ticks at 33.514MHz: ms per frame = ticks/60/33514 */
          { uint32_t fr = 0; int big = 0; for (int l = tex_buddy.minlog; l <= tex_buddy.maxlog; l++) { uint32_t* w = tex_buddy.bits[l - tex_buddy.minlog]; for (int k = 0; k < tex_buddy.nblocks[l - tex_buddy.minlog]; k++) if (bget(w, k)) { fr += 1u << l; if (l > big) big = l; } }
            int np = 0; for (int k = 0; k < NPAL; k++) np += pals[k].used;
            printf("miss %d %d %d %d %d %d id%d t%d p%d fr%luK b%d q%d\n", dbg_miss[0], dbg_miss[1], dbg_miss[2], dbg_miss[3], dbg_miss[4], dbg_miss[5], dbg_lastmiss, nt, np, (unsigned long)(fr >> 10), big, uq_n); }
          memset(dbg_miss, 0, sizeof dbg_miss);
          printf("mm%lu/%lu bands%lu ", (unsigned long)(dbg_t_mm / 33514), (unsigned long)dbg_n_mm, (unsigned long)dbg_n_band); dbg_t_mm = dbg_n_mm = dbg_n_band = 0;
          printf("ring%lu bd%lu 3d%lu sub%lu\n", (unsigned long)(dbg_t_ring / 60 / 33514), (unsigned long)(dbg_t_bd / 60 / 33514), (unsigned long)(dbg_t_3d / 60 / 33514), (unsigned long)(dbg_t_sub / 60 / 33514)); dbg_t_ring = dbg_t_bd = dbg_t_3d = dbg_t_sub = 0;
          { extern void gm_grid_stats(int*, int*); extern int gm_instance_count; int a, b; gm_grid_stats(&a, &b); printf("inst%d stat%d dyn%d\n", gm_instance_count, a, b); }
          printf("f%d v%lu r%d ops%d p%d rl%lu L%lu D%lu P%lu\n", frame_no, (unsigned long)(vbl_count - lv), gm_room, dl->n, pnpoly, (unsigned long)dbg_rowload_max,
                 (unsigned long)(gm_prof_logic / 60 / 33514), (unsigned long)(gm_prof_draw / 60 / 33514), (unsigned long)(gm_prof_present / 60 / 33514));
          { extern uint32_t gm_prof_obj[][2];
            for (int pass = 0; pass < 2; pass++) {
              printf(pass ? " D:" : " S:");
              for (int k = 0; k < 3; k++) { int best = -1; for (int o = 0; o < GM_NUM_OBJECTS; o++) if (gm_prof_obj[o][pass] && (best < 0 || gm_prof_obj[o][pass] > gm_prof_obj[best][pass])) best = o;
                if (best < 0) break; printf(" %.10s %lu", gm_objects[best].name + 3, (unsigned long)(gm_prof_obj[best][pass] / 60 / 335)); gm_prof_obj[best][pass] = 0; }
              printf("\n"); }
            memset(gm_prof_obj, 0, sizeof(uint32_t) * 2 * GM_NUM_OBJECTS); }
          gm_prof_logic = gm_prof_draw = gm_prof_present = 0; lv = vbl_count; }
    }
#endif
    /* keep this frame's list for screen capture: swap buffers instead of copying (not while it shows the frozen frame) */
    if (cap_i < 0) { DisplayList tmp = last_dl; last_dl = *dl; *dl = tmp; dl->n = 0; last_start = start; }
    else dl->n = 0;
}

void plat_screen_capture(void) {
    /* v0.5: freeze the last presented frame instead of rasterizing a screenshot (see plat_present) */
    if (!gm_capture_px) gm_capture_px = (uint16_t*)calloc(SCR_W * SCR_H, 2);   /* sprite_add needs pixels: kept blank */
    if (!gm_capture_px) { gm_oom_note(SCR_W * SCR_H * 2); frozen_valid = 0; return; }   /* v2.3 OOM */
    if (frozen_dl.cap < last_dl.n || !frozen_dl.ops) GM_GROW(frozen_dl.ops, frozen_dl.cap, last_dl.n + 64, DrawOp);
    if (!frozen_dl.ops) { frozen_valid = 0; return; }
    if (last_dl.n) memcpy(frozen_dl.ops, last_dl.ops, last_dl.n * sizeof(DrawOp));
    frozen_dl.n = last_dl.n;
    frozen_start = last_start;
    for (int k = 0; k < 6; k++) frozen_bg3[k] = bg3_pend[k];
    frozen_bg3_mode = bg3_mode;
    memcpy(frozen_bd, bd_table[bd_cur], sizeof frozen_bd); frozen_bd_active = bd_active;
    frozen_valid = 1; frozen_idle = 0;
    gm_capture_scale = gm_proj.s;
}

/* =========================================================== sound */
typedef struct { int8_t* data; uint32_t size; uint32_t last; } SndCache;
static SndCache* sndc;
static uint32_t sndc_bytes, sndc_clock;
static void sndc_trim(uint32_t want) {
    uint32_t cap = gm_is_lowmem() ? (32u * 1024u) : (1536u * 1024u);
    while (sndc_bytes + want > cap) {
        int lru = -1;
        for (int k = 0; k < (int)pak_hdr.nsounds; k++) {
            if (!sndc[k].data) continue;
            /* skip sounds played in the last ~2 seconds so ARM7 DMA never reads freed RAM */
            if (frame_no - (int)sndc[k].last < 75) continue;
            if (lru < 0 || sndc[k].last < sndc[lru].last) lru = k;
        }
        if (lru < 0) break;
        free(sndc[lru].data); sndc[lru].data = NULL;
        sndc_bytes -= sndc[lru].size; sndc[lru].size = 0;
    }
}
/* v0.6 audio: every SFX plays on a hard-left + hard-right channel pair. One centred channel (pan 64) reaches only half
   scale per speaker (DS mixer: sample*vol*pan/128); the pair at SFX_SIDE_VOL gives 88/64 = +2.8 dB over v0.5 and keeps
   ~2 dB of the per-speaker range for the music pair's peaks (the ARM7 mixer hard-clips the sum; measured in an offline
   model of the mixer: dense gunfire over a -14 LUFS track clips < 0.5% of samples). The pak's SFX are peak-normalised
   to -1 dBFS (tools/mkpak.py). If only one channel is free the SFX plays centred on it. */
#define SFX_SIDE_VOL 88.0f
typedef struct { int handle; int chan, chan2; uint32_t end_frame; int loop; float base; } Voice;
#define NVOICE 16
static Voice voices[NVOICE];
extern int plat_music_owns(int ch);    /* plat_music.c: a finished SFX's channel may now belong to the music stream */

static int sfx_side_vol(float v, int centred) {
    int r = (int)(v * SFX_SIDE_VOL * (centred ? 2.0f : 1.0f) + 0.5f);
    return r < 0 ? 0 : (r > 127 ? 127 : r);
}

/* v1.9 SPIKES: SFX are read from the card on their first play (an 80 KB ADPCM explosion = 20 ms inside one collision event, measured). Loaded at room entry
   instead (the room-change black): smallest first, at most `budget` bytes per call, sounds over 48 KB (hospital tinnitus, rewind ...) stay lazy. */
void plat_sound_preload(uint32_t budget) {
    if (!pak_hdr.nsounds) return;
    if (!sndc) sndc = (SndCache*)calloc(pak_hdr.nsounds, sizeof(SndCache));
    if (!sndc) return;
    uint32_t used = 0;
    for (;;) {
        int best = -1;
        for (int k = 0; k < (int)pak_hdr.nsounds; k++) {
            const PakSound* ps = &pak_sounds[k];
            if (sndc[k].data || !ps->size || ps->size > 48 * 1024) continue;
            if (best < 0 || ps->size < pak_sounds[best].size) best = k;
        }
        if (best < 0 || used + pak_sounds[best].size > budget) break;
        sndc[best].data = (int8_t*)pak_load(pak_sounds[best].off, pak_sounds[best].size);
        if (!sndc[best].data) break;
        sndc[best].size = pak_sounds[best].size; sndc[best].last = 0; sndc_bytes += pak_sounds[best].size; used += pak_sounds[best].size;
        DC_FlushRange(sndc[best].data, pak_sounds[best].size);
    }
}
void plat_sound_play(int snd, int loop, float vol, int handle) {
    if (snd < 0 || snd >= (int)pak_hdr.nsounds) return;
    if (!sndc) sndc = (SndCache*)calloc(pak_hdr.nsounds, sizeof(SndCache));
    if (!sndc) return;
    const PakSound* ps = &pak_sounds[snd];
    if (!ps->size) return;
    if (!sndc[snd].data) {
        sndc_trim(ps->size);
        sndc[snd].data = (int8_t*)pak_load(ps->off, ps->size);
        if (!sndc[snd].data) return;
        sndc[snd].size = ps->size; sndc_bytes += ps->size;
    }
    sndc[snd].last = (uint32_t)frame_no;
    DC_FlushRange(sndc[snd].data, ps->size);
    int v = sfx_side_vol(vol * ps->volume, 0);     /* GML gain x GMX asset volume (0.76..1) */
    SoundFormat sf = ps->bits == 4 ? SoundFormat_ADPCM : (ps->bits == 16 ? SoundFormat_16Bit : SoundFormat_8Bit);
    int ch = soundPlaySample(sndc[snd].data, sf, ps->size & ~3u, (u16)ps->rate, (u8)v, 0, loop ? true : false, 0), ch2 = -1;
    if (ch >= 0) {
        ch2 = soundPlaySample(sndc[snd].data, sf, ps->size & ~3u, (u16)ps->rate, (u8)v, 127, loop ? true : false, 0);
        if (ch2 < 0) { soundSetPan(ch, 64); soundSetVolume(ch, (u8)sfx_side_vol(vol * ps->volume, 1)); }
    }
    for (int i = 0; i < NVOICE; i++) {
        if (voices[i].handle == 0 || (!voices[i].loop && (uint32_t)frame_no >= voices[i].end_frame)) {
            voices[i].handle = handle; voices[i].chan = ch; voices[i].chan2 = ch2; voices[i].loop = loop;
            voices[i].base = ps->volume;
            { uint32_t nsamp = ps->bits == 4 ? (ps->size - 4) * 2 : (ps->bits == 16 ? ps->size / 2 : ps->size);
              voices[i].end_frame = frame_no + (nsamp * 30u) / (ps->rate ? ps->rate : 16384) + 1; }
            break;
        }
    }
}
void plat_sound_stop(int handle) {
    for (int i = 0; i < NVOICE; i++) if (voices[i].handle == handle) {
        if (voices[i].loop || (uint32_t)frame_no < voices[i].end_frame) {
            if (voices[i].chan >= 0 && !plat_music_owns(voices[i].chan)) soundKill(voices[i].chan);
            if (voices[i].chan2 >= 0 && !plat_music_owns(voices[i].chan2)) soundKill(voices[i].chan2);
        }
        voices[i].handle = 0; }
}
int plat_sound_playing(int handle) {
    for (int i = 0; i < NVOICE; i++)
        if (voices[i].handle == handle) return voices[i].loop || (uint32_t)frame_no < voices[i].end_frame;
    return 0;
}
void plat_sound_gain(int handle, float vol) {
    for (int i = 0; i < NVOICE; i++) if (voices[i].handle == handle) {
        int c2 = voices[i].chan2 >= 0, v = sfx_side_vol(vol * voices[i].base, !c2);
        if (voices[i].chan >= 0 && !plat_music_owns(voices[i].chan)) soundSetVolume(voices[i].chan, (u8)v);
        if (c2 && !plat_music_owns(voices[i].chan2)) soundSetVolume(voices[i].chan2, (u8)v);
    }
}
/* plat_music_play/stop/volume: runtime/plat_music.c */

/* =========================================================== files */
static const char* save_dir(void) {
    static char dir[64]; static int init;
    if (!init) {
        init = 1;
        const char* cands[] = { "sd:/data/hotlinemiami", "fat:/data/hotlinemiami" };
        for (int i = 0; i < 2; i++) {
            char tmp[64]; snprintf(tmp, sizeof tmp, "%.*s", (int)(strchr(cands[i], '/') - cands[i] + 1), cands[i]);
            mkdir(i == 0 ? "sd:/data" : "fat:/data", 0777);
            mkdir(cands[i], 0777);
            struct stat st;
            if (stat(cands[i], &st) == 0) { strcpy(dir, cands[i]); break; }
        }
    }
    return dir[0] ? dir : NULL;
}
static int save_path(const char* name, char* out, int n) {
    const char* d = save_dir(); if (!d) return 0;
    const char* base = strrchr(name, '/'); base = base ? base + 1 : name;
    snprintf(out, n, "%s/%s", d, base); return 1;
}
int plat_file_read(const char* name, uint8_t** data, int* size) {
    char p[128]; FILE* f = NULL;
    if (save_path(name, p, sizeof p)) f = fopen(p, "rb");
#ifdef HM_TESTSAVE
    if (!f) { const char* base = strrchr(name, '/'); base = base ? base + 1 : name; snprintf(p, sizeof p, "nitro:/test_%s", base); f = fopen(p, "rb"); }
#endif
    if (!f) return 0;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    *data = (uint8_t*)malloc(sz + 1);
    if (!*data) { gm_oom_note((uint32_t)(sz + 1)); *size = 0; fclose(f); return 0; }   /* v2.3 OOM */
    *size = (int)fread(*data, 1, sz, f); (*data)[*size] = 0;
    fclose(f); return 1;
}
int plat_file_write(const char* name, const uint8_t* data, int size) {
    char p[128]; if (!save_path(name, p, sizeof p)) return 0;
    FILE* f = fopen(p, "wb"); if (!f) return 0;
    fwrite(data, 1, size, f); fclose(f); return 1;
}
int plat_file_exists(const char* name) { char p[128]; if (!save_path(name, p, sizeof p)) return 0; return access(p, F_OK) == 0; }
int plat_file_delete(const char* name) { char p[128]; if (!save_path(name, p, sizeof p)) return 0; return unlink(p) == 0; }

#ifdef HM_DEBUGCON
void plat_log(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); }
#elif defined(HM_PERFLOG)
void plat_log(const char* fmt, ...) { char b[256]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap); hm_ramlog(b); }
#else
void plat_log(const char* fmt, ...) { (void)fmt; }
#endif
void plat_fatal(const char* msg);
void __wrap_libndsCrash(const char* msg) {
#ifdef HM_DEBUGCON
    printf("CRASH: %s\n", msg ? msg : "?");
    printf("at %s obj %d\n", hm_dbg_where, hm_dbg_obj);
    while (1) swiWaitForVBlank();
#else
    plat_fatal(msg ? msg : "crash");
#endif
}
void plat_fatal(const char* msg) {
    /* v0.9 visitation fix: a fatal error / crash during a room switch happened while both screens were faded to
       black (master brightness 16) -> the message was invisible = "screen stays black". Undo the fade first. */
    fade_hold = 0; fade_step8 = 0; fade_lvl8 = 0; REG_MASTER_BRIGHT = 0; REG_MASTER_BRIGHT_SUB = 0;
    videoSetModeSub(MODE_0_2D);
    vramSetBankC(VRAM_C_SUB_BG);
    consoleDemoInit();
    printf("\n  HOTLINE MIAMI DS - ERROR\n\n  %s\n", msg);
    while (1) swiWaitForVBlank();
}
#endif
