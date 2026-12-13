/* gm_perf_mem.c - v1.0 PERF agent: RAM caps applied between rooms + PC memory log.
   - gm_mem_room_switch(): called by gm_do_room_change between leave_room and enter_room (no collision / draw in
     flight). Sprite collision masks are loaded on demand (spr_mask) and were never freed: over a long session every
     precise-collision sprite of every level stayed resident (pak total 4.1 MB). When the resident masks exceed
     MASK_CAP they are all dropped (re-read on the next use; masks of the new room load during its first steps,
     small reads). Pure cache: spr_mask() always returns the same bytes.
   - The RAM texture cache budget (gm_raster.c TCACHE_BUDGET) is 3.5 MB on the DS (was 6 MB).
   - PC harness only: HM_MEMLOG=N prints every N frames (and on each room switch) live heap bytes (mallinfo2),
     texture cache, masks, room stores and the 6 most numerous objects. HM_DSMEM=1 (compile flag) = DS budgets.
   - v2.3 OOM: this file also owns the allocation-failure helpers and the live RAM budget (gm_mem.h). */
#include "gm_rt.h"
#include "gm_draw.h"
#include "gm_mem.h"

/* What enter_room() still has to allocate after gm_mem_budget_init() runs: the floor composite of a big room
   (room_w * room_h * 2, up to ~380 KB), its instances, the room store and the per-room collision grid. Measured
   worst case over the 20 heavy rooms was ~1.1 MB on DSi; on 4 MB DS floors are half-res so ~192 KB suffices. */
#ifdef __NDS__
#include <nds.h>
int gm_is_lowmem(void) {
#ifdef HM_LOWMEM
    return 1;
#else
    static int cached = -1;
    if (cached < 0) {
        extern void* fake_heap_end;
        /* DSi has 16 MB RAM (fake_heap_end >= 0x02800000); original DS has 4 MB RAM (<= 0x02400000) */
        cached = (!isDSiMode() && (uintptr_t)fake_heap_end < 0x02600000u) ? 1 : 0;
    }
    return cached;
#endif
}
#else
int gm_is_lowmem(void) {
#ifdef HM_LOWMEM
    return 1;
#else
    return 0;
#endif
}
#endif
uint32_t gm_ram_margin(void) { return gm_is_lowmem() ? (64u * 1024u) : (768u * 1024u); }
#define GM_ROOM_RESERVE (gm_is_lowmem() ? (128u * 1024u) : (1280u * 1024u))
#ifndef GM_TCACHE_MAX
#if defined(__NDS__) || defined(HM_DSMEM)
#define GM_TCACHE_MAX (gm_is_lowmem() ? (128u * 1024u) : (2816u * 1024u))
#elif defined(__3DS__)
#define GM_TCACHE_MAX (7u * 1024u * 1024u)
#else
#define GM_TCACHE_MAX (64u * 1024u * 1024u)
#endif
#endif
#define GM_TCACHE_MIN (gm_is_lowmem() ? (32u * 1024u) : (384u * 1024u))


/* v2.3 OOM: the resident-mask cap is now derived from the live budget (gm_budget_masks()); this is the ceiling. */
#define MASK_CAP (gm_budget_masks())
static uint32_t mask_bytes(void) {
    uint32_t n = 0;
    if (!spr_rt) return 0;
    for (int s = 0; s < (int)pak_hdr.nsprites; s++) if (spr_rt[s].mask) n += pak_sprites[s].mask_size;
    return n;
}
static void masks_free(void) {
    for (int s = 0; s < (int)pak_hdr.nsprites; s++) if (spr_rt[s].mask) { free(spr_rt[s].mask); spr_rt[s].mask = NULL; }
}
/* GML leaks fixed natively (exact otherwise):
   - objScoreStats Create does global.surf1=surface_create(room_width,room_height) without freeing the previous one
     (every other user frees first or creates only if !surface_exists): +1 room-sized surface (~380 KB of RAM on the
     DS: 16bpp + alpha) per finished level, never reachable again. The wrapper frees the surface global.surf1 still
     names before the original Create overwrites the variable.
   - objSurfaceManager (created by objGoreSurface in every gameplay room) never destroys its surflist ds_list: one of
     the 256 ds_list slots leaked per level room (exhaustion = ds_list_create -1 = broken scrInstanceNearest/
     scrHearPlayer late in a long session). Destroy event: original, then the list is freed. */
static GMEventFn ss_create_orig, sm_destroy_orig;
static void ss_create(Inst* self, Inst* other) {
    extern void gm_surface_free(int i);
    gmreal v = R(G[GVAR_surf1]);
    int i = (int)v;
    if ((gmreal)i == v && i >= 0 && i < GM_MAX_SURF && gm_surf[i].exists) gm_surface_free(i);
    if (ss_create_orig) ss_create_orig(self, other);
}
static void sm_destroy(Inst* self, Inst* other) {
    extern void gm_ds_list_free(int i);
    if (sm_destroy_orig) sm_destroy_orig(self, other);
    gmreal v = R(gm_var_get(self, VAR_surflist));
    int i = (int)v;
    if ((gmreal)i == v) gm_ds_list_free(i);
}
static void leak_hooks_init(void) {
    extern void gm_set_event_override(int obj, int type, int num, GMEventFn fn);
    ss_create_orig = gm_event_fn(OBJ_objScoreStats, 0, 0);
    if (ss_create_orig) gm_set_event_override(OBJ_objScoreStats, 0, 0, ss_create);
    sm_destroy_orig = gm_event_fn(OBJ_objSurfaceManager, 1, 0);
    if (sm_destroy_orig) gm_set_event_override(OBJ_objSurfaceManager, 1, 0, sm_destroy);
}

/* v1.7: emergency RAM release for gm_bg.c when the floor composite of a big room cannot be allocated (the map would not be drawn at all):
   the collision masks are a pure cache (re-read on use). The stashed floors of other levels are dropped by the caller. */
/* v2.3 OOM: this now also drops the texture cache down to its floor - under real pressure the masks alone
   (<= 768 KB) are not enough to free a room-sized floor composite, and the texture cache is pure cache too. */
void gm_mem_trim(void) { if (spr_rt) masks_free(); { extern void gm_tcache_shrink_to(uint32_t); gm_tcache_shrink_to(GM_TCACHE_MIN); } }

void gm_mem_room_switch(void) {
    static int inited; if (!inited) { inited = 1; leak_hooks_init(); }
    if (!spr_rt) return;
    if (mask_bytes() > MASK_CAP) masks_free();
    { extern void gm_path_trim(void); gm_path_trim(); }
    {   /* reclaim oversized display lists (e.g. after mask menu / dialogue) so they don't hold 600+ KB across rooms */
        int lim = gm_is_lowmem() ? 512 : 2048;
        DisplayList* dls[3] = { &gm_dl, &gm_dl_under, &gm_dl_hud };
        for (int k = 0; k < 3; k++) {
            if (dls[k]->cap > lim && dls[k]->n == 0) {
                DrawOp* t = (DrawOp*)realloc(dls[k]->ops, (size_t)lim * sizeof(DrawOp));
                if (t) { dls[k]->ops = t; dls[k]->cap = lim; }
            }
        }
    }
    gm_mem_budget_init();   /* v2.3 OOM: re-size the caches from what is really free between the two rooms */
    { extern void gm_grid_lowmem_reset(void); gm_grid_lowmem_reset(); }   /* v2.3 OOM: allow statics again */
}

/* ======================================================================================================================
   v2.3 OOM - allocation-failure safety and the live RAM budget.
   ====================================================================================================================== */
uint32_t gm_oom_n, gm_oom_want;
static int oom_armed;
static uint32_t s_free_cached = 0xFFFFFFFFu, s_contig_cached = 0xFFFFFFFFu, s_peak_used;

void gm_oom_note(uint32_t want) {
    gm_oom_n++; gm_oom_want = want;
    oom_armed = 1;                /* gm_mem_tick() releases the caches at the next safe point */
    s_free_cached = 0;            /* every allocating path sees "low" until the next measurement */
    s_contig_cached = 0;
}

/* ---- heap accounting ---------------------------------------------------------------------------------------- */
#if defined(__NDS__)
#include <malloc.h>
extern void* fake_heap_end;
extern void* sbrk(int);
/* v2.5 AUDIT: the sbrk headroom alone is NOT "the largest block one allocation can get": the break never moves
   back, so once a heavy room has pushed it near the top (peak ~9.9 MB of 10.7) the headroom stays at 130-170 KB for
   the rest of the session while malloc's free list holds 3-4 MB. v2.3 read that as "RAM low" on every frame from
   then on: gm_mem_tick() cut the texture cache to its 384 KB floor and every preload returned early, so each later
   room ran without preload and re-decoded the 512 KB floor tileset whenever a live tile was drawn (100-135 ms
   frames in rmApartment1Upstairs / rmApartment2Upstairs of the full sweep). The free list is now probed as well:
   the largest size of a short ladder that malloc() can really hand out (allocator-agnostic, a failed malloc has no
   side effect). Probed at room switches and every 16th frame while the headroom is small; a cached value between. */
static uint32_t s_probe_contig; static uint8_t s_probe_age;
static uint32_t heap_headroom(void) {
    char* brk = (char*)sbrk(0);
    char* lim = (char*)fake_heap_end;
    return (lim > brk) ? (uint32_t)(lim - brk) : 0u;
}
static void contig_probe(void) {
    static const uint32_t k_sz[] = { 2048u << 10, 1536u << 10, 1024u << 10, 768u << 10, 512u << 10, 384u << 10, 256u << 10, 128u << 10, 64u << 10 };
    s_probe_contig = 0; s_probe_age = 0;
    unsigned k0 = gm_is_lowmem() ? 4u : 0u;
    for (unsigned k = k0; k < sizeof k_sz / sizeof k_sz[0]; k++) {
        void* t = malloc(k_sz[k]);
        if (t) { free(t); s_probe_contig = k_sz[k]; return; }
    }
}
uint32_t gm_free_contig(void) {
    uint32_t hr = heap_headroom();
#ifndef HM_NO_CONTIGPROBE
    if (hr >= (1024u << 10)) return hr;
    return hr > s_probe_contig ? hr : s_probe_contig;
#else
    return hr;
#endif
}
uint32_t gm_used_ram(void) { struct mallinfo mi = mallinfo(); return (uint32_t)mi.uordblks; }
uint32_t gm_free_ram(void) {
    struct mallinfo mi = mallinfo();
    return heap_headroom() + (uint32_t)mi.fordblks;
}
#define GM_CONTIG_PROBE() contig_probe()
#define GM_CONTIG_TICK() do { if (heap_headroom() < (1024u << 10) && (++s_probe_age & 15) == 0) contig_probe(); } while (0)
#elif defined(__3DS__)
uint32_t gm_free_contig(void) { return 24u * 1024u * 1024u; }
uint32_t gm_used_ram(void) { return 0; }
uint32_t gm_free_ram(void) { return 24u * 1024u * 1024u; }
#else
#include <malloc.h>
uint32_t gm_free_contig(void) { return 64u * 1024u * 1024u; }
uint32_t gm_used_ram(void) {
#ifdef HM_MALLINFO2
    struct mallinfo2 mi = mallinfo2(); return (uint32_t)mi.uordblks;
#else
    struct mallinfo mi = mallinfo(); return (uint32_t)mi.uordblks;
#endif
}
uint32_t gm_free_ram(void) { return 64u * 1024u * 1024u; }
#endif

#ifndef GM_CONTIG_PROBE
#define GM_CONTIG_PROBE() ((void)0)
#define GM_CONTIG_TICK() ((void)0)
#endif

uint32_t gm_peak_ram(void) { return s_peak_used; }

/* ---- the budget --------------------------------------------------------------------------------------------- */
static uint32_t s_b_tcache, s_b_preload, s_b_masks;
static void budget_derive(void) {
    uint32_t tmin = GM_TCACHE_MIN, tmax = GM_TCACHE_MAX;
    if (s_b_tcache < tmin) s_b_tcache = tmin;
    if (s_b_tcache > tmax) s_b_tcache = tmax;
    /* the room preload may fill 11/16 of the cache, the static/learned effect lists 6/8 of it (v2.1 ratios:
       2.75 MB and 3.0 MB of 3.5 MB), so the ordering between them is preserved at any budget */
    s_b_preload = (uint32_t)((uint64_t)s_b_tcache * 11u / 16u);
    /* collision masks are a pure cache outside the texture cache: 3/16 of the texture budget. */
    uint32_t mmax = gm_is_lowmem() ? (64u * 1024u) : (768u * 1024u);
    uint32_t mmin = gm_is_lowmem() ? (32u * 1024u) : (128u * 1024u);
    s_b_masks = (uint32_t)((uint64_t)s_b_tcache * 3u / 16u);
    if (s_b_masks > mmax) s_b_masks = mmax;
    if (s_b_masks < mmin) s_b_masks = mmin;
}
uint32_t gm_budget_tcache(void)  { if (!s_b_preload) budget_derive(); return s_b_tcache; }
uint32_t gm_budget_preload(void) { if (!s_b_preload) budget_derive(); return s_b_preload; }
uint32_t gm_budget_masks(void)   { if (!s_b_preload) budget_derive(); return s_b_masks; }

void gm_mem_budget_init(void) {
    extern uint32_t gm_tcache_used(void);
    extern void gm_tcache_set_budget(uint32_t b);
    /* RAM the texture cache could occupy = what is free now + what it already holds (it is pure cache). */
    GM_CONTIG_PROBE();            /* v2.5 AUDIT */
    uint64_t pot = (uint64_t)gm_free_ram() + gm_tcache_used();
    uint64_t resv = (uint64_t)GM_RAM_MARGIN + GM_ROOM_RESERVE;
    s_b_tcache = (pot > resv) ? (uint32_t)(pot - resv) : 0u;
    budget_derive();
    gm_tcache_set_budget(s_b_tcache);
    { uint32_t u = gm_used_ram(); if (u > s_peak_used) s_peak_used = u; }
    s_free_cached = gm_free_ram(); s_contig_cached = gm_free_contig();
}

int gm_mem_low(void)   { return s_free_cached <= GM_RAM_MARGIN || s_contig_cached <= GM_RAM_MARGIN / 2; }
int gm_mem_tight(void) { return s_free_cached <= GM_RAM_MARGIN * 2u; }

void gm_mem_emergency(void) {
    extern void gm_tcache_shrink_to(uint32_t bytes);
    if (spr_rt) masks_free();                       /* pure cache, re-read on use */
    gm_tcache_shrink_to(GM_TCACHE_MIN);             /* pure cache, re-read/re-decoded on use */
    { extern void gm_bg_drop_stashes(void); gm_bg_drop_stashes(); }
    s_b_tcache = GM_TCACHE_MIN; budget_derive();
    { extern void gm_tcache_set_budget(uint32_t b); gm_tcache_set_budget(s_b_tcache); }
    GM_CONTIG_PROBE();
    s_free_cached = gm_free_ram(); s_contig_cached = gm_free_contig();
}

void gm_mem_tick(void) {
    if (oom_armed) GM_CONTIG_PROBE(); else GM_CONTIG_TICK();   /* v2.5 AUDIT */
    s_free_cached = gm_free_ram();
    s_contig_cached = gm_free_contig();
    { uint32_t u = gm_used_ram(); if (u > s_peak_used) s_peak_used = u; }
    if (oom_armed) { oom_armed = 0; gm_mem_emergency(); }
    else if (gm_mem_low()) {                        /* pre-emptive: shed cache before anything can fail */
        extern void gm_tcache_shrink_to(uint32_t bytes);
        uint32_t b = gm_budget_tcache();
        uint32_t step = gm_is_lowmem() ? (48u * 1024u) : (256u * 1024u);
        b = b > step ? b - step : GM_TCACHE_MIN;
        s_b_tcache = b; budget_derive();
        { extern void gm_tcache_set_budget(uint32_t x); gm_tcache_set_budget(s_b_tcache); }
        gm_tcache_shrink_to(s_b_tcache);
        GM_CONTIG_PROBE();
        s_free_cached = gm_free_ram(); s_contig_cached = gm_free_contig();
    }
}

/* ---- the growth helpers ------------------------------------------------------------------------------------- */
/* Growth policy. Doubling stays the rule while the buffer is small, because it keeps the total copy cost O(n)
   (these are per-frame hot paths: the display lists, the collision candidate lists). Past GM_GROW_SLOW bytes it
   switches to 1.5x, which keeps the copy cost at ~3n but asks the allocator for a much smaller contiguous block -
   819200 bytes in one piece is what failed on the real DSi. */
#define GM_GROW_SLOW (256u * 1024u)
static int grow_target(int cap, int need, int mincap, size_t esz) {
    int nc = cap > 0 ? cap : (mincap > 0 ? mincap : 16);
    if (nc < 1) nc = 1;
    while (nc < need) {
        int add;
        if ((uint64_t)nc * esz < GM_GROW_SLOW) add = nc;        /* x2 */
        else { add = nc / 2; if (add < 1) add = 1; }            /* x1.5 */
        if (nc > 0x7FFFFFFF - add) return need;
        nc += add;
    }
    return nc;
}

#ifdef HM_OOM_INJECT
/* v2.3 OOM test hook: fail every HM_OOM_INJECT-th allocation once a room is up (never during boot, where the
   tree deliberately calls gm_fatal instead of degrading). */
static uint32_t inj_n;
int gm_oom_inject(void) {
    if (gm_room < 0) return 0;
    return (++inj_n % (uint32_t)(HM_OOM_INJECT)) == 0;
}
#endif

int gm_realloc_(void** pp, size_t bytes) {
    if (gm_oom_inject()) { gm_oom_note((uint32_t)bytes); return 0; }
    void* t = realloc(*pp, bytes ? bytes : 1);
    if (!t) { gm_oom_note((uint32_t)bytes); return 0; }   /* *pp untouched and still valid */
    *pp = t; return 1;
}

/* Try the ideal size, then progressively smaller ones down to exactly `need`, so a buffer that cannot grow by
   half can usually still grow by a little. Only when even `need` fails does the caller have to drop work. */
static void* grow_try(void* p, int* pnc, int need, size_t esz) {
    int nc = *pnc;
    for (;;) {
        size_t want = (size_t)nc * esz;
        void* t = realloc(p, want > 0 ? want : 1);        /* never ask realloc for 0 bytes */
        if (t) { *pnc = nc; return t; }
        if (nc <= need) return NULL;
        int half = need + (nc - need) / 2;
        nc = (half < nc) ? half : need;
    }
}

int gm_grow_(void** pp, int* pcap, int need, size_t esz, int mincap) {
    if (need <= *pcap && *pp) return 1;
    if (need < 0) return 0;
    if (esz && (size_t)need > (size_t)0x7FFFFFFF / esz) return 0;
    if (gm_oom_inject()) { gm_oom_note((uint32_t)((size_t)need * esz)); return 0; }
    int nc = grow_target(*pcap, need, mincap, esz);
    void* t = grow_try(*pp, &nc, need, esz);
    if (!t) { gm_oom_note((uint32_t)((size_t)need * esz)); return 0; }
    *pp = t; *pcap = nc; return 1;
}

int gm_grow2_(void** pa, size_t ea, void** pb, size_t eb, int* pcap, int need, int mincap) {
    if (need <= *pcap && *pa && *pb) return 1;
    if (need < 0) return 0;
    if (gm_oom_inject()) { gm_oom_note((uint32_t)((size_t)need * ea)); return 0; }
    int nc = grow_target(*pcap, need, mincap, ea > eb ? ea : eb);
    int nca = nc;
    void* ta = grow_try(*pa, &nca, need, ea);
    if (!ta) { gm_oom_note((uint32_t)((size_t)need * ea)); return 0; }
    *pa = ta;                                  /* a is now at least nca elements; keep it whatever happens next */
    int ncb = nca;
    void* tb = grow_try(*pb, &ncb, need, eb);
    if (!tb) { gm_oom_note((uint32_t)((size_t)need * eb)); return 0; }   /* cap unchanged: both still valid at *pcap */
    *pb = tb;
    *pcap = nca < ncb ? nca : ncb;
    return 1;
}

#if !defined(__NDS__) && !defined(__3DS__)
#include <malloc.h>
extern uint32_t gm_tcache_used(void);
void gm_mem_log(const char* why) {
    static int every = -1; if (every < 0) { const char* e = getenv("HM_MEMLOG"); every = e ? atoi(e) : 0; }
    extern int plat_frame_no(void);
    if (every <= 0 || gm_room < 0) return;
    if (!why && plat_frame_no() % every) return;
    struct mallinfo2 mi = mallinfo2();
    static int cnt[GM_NUM_OBJECTS];
    memset(cnt, 0, sizeof cnt);
    int n = 0;
    for (Inst* i = gm_inst_head; i; i = i->next) if (!i->destroyed) { cnt[i->obj]++; n++; }
    char top[256]; int tl = 0; top[0] = 0;
    for (int k = 0; k < 6; k++) {
        int b = -1; for (int o = 0; o < GM_NUM_OBJECTS; o++) if (cnt[o] && (b < 0 || cnt[o] > cnt[b])) b = o;
        if (b < 0) break;
        tl += snprintf(top + tl, sizeof top - tl, " %s:%d", gm_objects[b].name, cnt[b]); cnt[b] = 0;
        if (tl >= (int)sizeof top - 1) break;
    }
    extern int gm_ds_live(int*); extern int gm_heap_live(void); extern Surface gm_surf[];
    int dse = 0, dsn = gm_ds_live(&dse); uint32_t sb = 0; int sn = 0;
    for (int k = 0; k < GM_MAX_SURF; k++) if (gm_surf[k].exists) { sn++; if (gm_surf[k].px) sb += (uint32_t)gm_surf[k].w * gm_surf[k].h * 3; sb += (uint32_t)gm_surf[k].opcap * sizeof(DrawOp); }
    if (getenv("HM_MEMSURF")) plat_log("  g.surf1=%g surf2=%g surf3=%g\n", (double)R(G[GVAR_surf1]), (double)R(G[GVAR_surf2]), (double)R(G[GVAR_surf3]));
    if (getenv("HM_MEMSURF")) for (int k = 0; k < GM_MAX_SURF; k++) if (gm_surf[k].exists) plat_log("  surf %d %dx%d px%d\n", k, gm_surf[k].w, gm_surf[k].h, gm_surf[k].px != NULL);
    extern uint32_t gm_pak_reads, gm_pak_bytes;
    plat_log("MEM f%d %s %s rd%u/%uK live%zuK tc%uK mask%uK surf%d/%uK ds%d/%d heap%d inst%d%s\n", plat_frame_no(), why ? why : "-", gm_room_names[gm_room], gm_pak_reads, gm_pak_bytes / 1024,
             mi.uordblks / 1024, gm_tcache_used() / 1024, mask_bytes() / 1024, sn, sb / 1024, dsn, dse, gm_heap_live(), n, top);
}
#endif
#ifdef __3DS__
void gm_mem_log(const char* why) { (void)why; }   /* 3DS: no mallinfo2 in newlib; the PC memory log is not built */
#endif
