/* gm_perf_spikes.c - v1.9 SPIKES agent.
 *  1. PERFLOG: per-frame spike log (" SPK" lines, frames whose CPU time C exceeds SPK_THR_MS): phase zones, card reads, lz77,
 *     texture reservations / evictions / upload bytes, instance creation (count, time, top types), top step / draw objects.
 *  2. (see below, added later) spike spreading helpers.
 */
#include "gm_draw.h"
#include "gm_mem.h"
#include "gm_spk.h"
#include <stdio.h>
#include <string.h>

#ifdef HM_SPK
#ifndef SPK_THR_MS
#define SPK_THR_MS 24
#endif
uint32_t gm_spk[48];
extern uint32_t gm_pz[24], gm_prof_obj[][2], gm_created[GM_NUM_OBJECTS];
extern void hm_ramlog_ext(const char* b);
extern int plat_frame_no(void);
static uint32_t s_pz[24], s_obj[GM_NUM_OBJECTS][2], s_cr[GM_NUM_OBJECTS];
static int s_ok;

void gm_spk_frame_mark(void) {
    memcpy(s_pz, gm_pz, sizeof s_pz);
    memcpy(s_obj, gm_prof_obj, sizeof s_obj);
    memcpy(s_cr, gm_created, sizeof s_cr);
    memset(gm_spk, 0, sizeof gm_spk);
    s_ok = 1;
}
void gm_spk_note_miss(int spr, int img, uint32_t bytes, uint32_t ticks) {
    char b[120];
    if (spr >= 0 && spr < GM_NUM_SPRITES) snprintf(b, sizeof b, " MISS f%d r%d %s/%d %luB %lu\n", plat_frame_no(), gm_room, gm_sprite_names[spr], img, (unsigned long)bytes, (unsigned long)(ticks / 335));
    else snprintf(b, sizeof b, " MISS f%d r%d font%d/%d %luB %lu\n", plat_frame_no(), gm_room, -2 - spr, img, (unsigned long)bytes, (unsigned long)(ticks / 335));
    hm_ramlog_ext(b);
}
void gm_spk_bigread(uint32_t off, uint32_t size, uint32_t ticks) {
    char b[100]; snprintf(b, sizeof b, " BIGRD f%d r%d off%lu %luB %lu\n", plat_frame_no(), gm_room, (unsigned long)off, (unsigned long)size, (unsigned long)(ticks / 335));
    hm_ramlog_ext(b);
}
#define MS(t) ((t) / 3351)   /* ms * 10 */
void gm_spk_frame_end(int frame, int room, uint32_t C, uint32_t L, uint32_t D, uint32_t P, uint32_t S) {
    if (!s_ok || C < (uint32_t)SPK_THR_MS * 33514u) return;
    char b[800]; int o = snprintf(b, sizeof b, " SPK f%d r%d C%lu L%lu D%lu P%lu S%lu |", frame, room, (unsigned long)MS(C), (unsigned long)MS(L), (unsigned long)MS(D), (unsigned long)MS(P), (unsigned long)MS(S));
    /* top 3 zones (delta since the frame mark) */
    for (int r = 0; r < 3; r++) {
        int best = -1; uint32_t bv = 0;
        for (int k = 0; k < 24; k++) { if (k == 20 || k == 21 || k == 22 || k == 23) continue; uint32_t d = gm_pz[k] - s_pz[k]; if (d > bv && (int32_t)d > 0) { bv = d; best = k; } }
        if (best < 0) break;
        o += snprintf(b + o, sizeof b - o, " z%d:%lu", best, (unsigned long)MS(bv)); s_pz[best] = gm_pz[best];
    }
    o += snprintf(b + o, sizeof b - o, " z20:%lu z23:%lu | card%lu/%luK/%lu lz%lu/%luK/%lu tx%lu/%lu/%luK cr%lu/%lu rm%lu up%lu gl%lu |",
        (unsigned long)(gm_pz[20] - s_pz[20]) / 3351, (unsigned long)(gm_pz[23] - s_pz[23]) / 3351,
        (unsigned long)gm_spk[SPK_CARD_N], (unsigned long)(gm_spk[SPK_CARD_B] >> 10), (unsigned long)MS(gm_spk[SPK_CARD_T]),
        (unsigned long)gm_spk[SPK_LZ_N], (unsigned long)(gm_spk[SPK_LZ_B] >> 10), (unsigned long)MS(gm_spk[SPK_LZ_T]),
        (unsigned long)gm_spk[SPK_TXRES], (unsigned long)gm_spk[SPK_TXEVICT], (unsigned long)(gm_spk[SPK_UPKB]),
        (unsigned long)gm_spk[SPK_CR_N], (unsigned long)MS(gm_spk[SPK_CR_T]), (unsigned long)MS(gm_spk[SPK_RM_T]), (unsigned long)MS(gm_spk[SPK_UPL_T]), (unsigned long)MS(gm_spk[SPK_GLYPH_T]));
    for (int pass = 0; pass < 2; pass++) {
        o += snprintf(b + o, sizeof b - o, pass ? " OD" : " OS");
        for (int r = 0; r < 2; r++) {
            int best = -1; uint32_t bv = 0;
            for (int q = 0; q < GM_NUM_OBJECTS; q++) { uint32_t d = gm_prof_obj[q][pass] - s_obj[q][pass]; if (d > bv && (int32_t)d > 0) { bv = d; best = q; } }
            if (best < 0) break;
            o += snprintf(b + o, sizeof b - o, " %.14s:%lu", gm_objects[best].name + 3, (unsigned long)MS(bv)); s_obj[best][pass] = gm_prof_obj[best][pass];
        }
    }
    o += snprintf(b + o, sizeof b - o, " CR");
    for (int r = 0; r < 3; r++) {
        int best = -1; uint32_t bv = 0;
        for (int q = 0; q < GM_NUM_OBJECTS; q++) { uint32_t d = gm_created[q] - s_cr[q]; if (d > bv && (int32_t)d > 0) { bv = d; best = q; } }
        if (best < 0) break;
        o += snprintf(b + o, sizeof b - o, " %.14s:%lu", gm_objects[best].name + 3, (unsigned long)bv); s_cr[best] = gm_created[best];
    }
    o += snprintf(b + o, sizeof b - o, " | ops%lu txmiss%lu sub%lu/%lu/%lu/%lu/%lu/%lu tiles%lu hit%lu mob%lu path%lu/%lu colev%lu alarm%lu pf%lu/%lu ev(room%lu/%lu one%lu mo%lu t%lu)",
        (unsigned long)(gm_pz[22] - s_pz[22]), (unsigned long)MS(gm_spk[SPK_TXMISS_T]),
        (unsigned long)MS(gm_spk[SPK_SUB0]), (unsigned long)MS(gm_spk[SPK_SUB1]), (unsigned long)MS(gm_spk[SPK_SUB2]), (unsigned long)MS(gm_spk[SPK_SUB3]), (unsigned long)MS(gm_spk[SPK_SUB4]), (unsigned long)MS(gm_spk[SPK_SUB5]),
        (unsigned long)gm_spk[SPK_TILES], (unsigned long)gm_spk[SPK_CACHEHIT], (unsigned long)gm_spk[SPK_MOB],
        (unsigned long)MS(gm_spk[SPK_PATH_T]), (unsigned long)gm_spk[SPK_PATH_N], (unsigned long)MS(gm_spk[SPK_COLEV_T]), (unsigned long)MS(gm_spk[SPK_ALARM_T]), (unsigned long)gm_spk[SPK_PF_N], (unsigned long)MS(gm_spk[SPK_PF_T]),
        (unsigned long)gm_spk[SPK_EV_ROOM], (unsigned long)gm_spk[SPK_ROOMCALLS], (unsigned long)gm_spk[SPK_EV_ONE], (unsigned long)gm_spk[SPK_EV_MO], (unsigned long)MS(gm_spk[SPK_EV_T]));
    o += snprintf(b + o, sizeof b - o, " sr(mov%lu dt%lu flip%lu mof%lu mm%lu)",   /* v2.1 SPIKES: sub_render prologue */
        (unsigned long)MS(gm_spk[SPK_SR_MOV]), (unsigned long)MS(gm_spk[SPK_SR_DT]), (unsigned long)MS(gm_spk[SPK_SR_FLIP]), (unsigned long)MS(gm_spk[SPK_SR_MOF]), (unsigned long)MS(gm_spk[SPK_SR_MM]));
    o += snprintf(b + o, sizeof b - o, " mo(cls%lu fade%lu img%lu place%lu fl%lx df%lu)",   /* v2.4: df = deferred image rebuilds */
        (unsigned long)MS(gm_spk[SPK_MO_CLS]), (unsigned long)MS(gm_spk[SPK_MO_FADE]), (unsigned long)MS(gm_spk[SPK_MO_IMG]), (unsigned long)MS(gm_spk[SPK_MO_PLACE]), (unsigned long)gm_spk[SPK_MO_FLAGS],
        (unsigned long)gm_spk[SPK_MO_DEFER]);
    snprintf(b + o, sizeof b - o, "\n");
    hm_ramlog_ext(b);
}
#endif

/* ======================================================================================================================================
   v1.9 SPIKES part 2: first-use preload at room entry (called from gm_preload_room, i.e. while the screen is black).
   Measured with the sweep (772 in-fight texture misses over 27 rooms, avg 1 ms each on melonDS, bursts of 8-26 ms): the first frames of bullet impacts
   (sprSmokeHit, sprHit, sprBullet, sprShards, sprWallDebris ...: the SAME sprite re-missed 50-100 times because every animation frame is its own pak
   read), enemy walk / leg / attack strips and shells. Three sources, all bounded by the RAM texture cache cap used by gm_preload.c:
     1. static list (exact names + prefixes below, taken from that measurement),
     2. a learned list: every sprite that had to read the card in the middle of a room (gm_spikes_learn) is preloaded on every later room entry,
     3. SFX (plat_sound_preload): the sound cache is filled smallest-first, 256 KB per room entry.
   Output only: no game state is touched.
   ====================================================================================================================================== */
extern void* gm_tex_data(uint32_t off, uint32_t size);
extern uint32_t gm_tcache_used(void);
extern void plat_sound_preload(uint32_t budget) __attribute__((weak));
void gm_spikes_preload_masks(void);
void gm_spikes_mask_one(int spr);
static const char* const k_pre_exact[] = { "sprHit", "sprSmokeHit", "sprShards", "sprWallDebris", "sprSpark1", "sprSpark2", "sprM16Shell", "sprShotgunShell",
    "sprGlassPanelBrokenV", "sprGlassPanelBrokenH", "sprEnemyRise", "sprBodyguardThrow", "sprBodyguardAttack", "sprPInspectorAttack", "sprPantherSit", "sprMCHelmet",
    "sprPoliceHat", "sprDoctorWalk", "sprBloodSplat", "sprBloodPool", "sprBloodDrop", "sprBloodSmoke", "sprDebris", "sprTinyShard", "sprCasing", "sprOldmanDeath", NULL };
static const char* const k_pre_prefix[] = { "sprELegs", "sprEFatLegs", "sprPoliceLegs", "sprPWalk", "sprEWalk", "sprPoliceBack", "sprMCBack", "sprEFatAttack",
    "sprEAttack", "sprPBack", "sprPFront", "sprBlood", "sprBulletHit", NULL };
/* v2.3 OOM: was a fixed 3.0 MB of a presumed 3.5 MB cache. Now 6/8 of the measured budget, so the ordering
   against gm_preload.c's room preload (11/16) is kept at any budget, and preloading stops when RAM is tight. */
#define SP_CAP ((uint32_t)((uint64_t)gm_budget_tcache() * 6u / 8u))
#define LEARN_MAX 160
static int16_t s_learn[LEARN_MAX]; static int s_nlearn;
static int16_t* s_static; static int s_nstatic = -1;
void gm_spikes_learn(int spr) {
    if (spr < 0 || spr >= GM_NUM_SPRITES) return;
    for (int i = 0; i < s_nlearn; i++) if (s_learn[i] == spr) return;
    if (s_nlearn < LEARN_MAX) s_learn[s_nlearn++] = (int16_t)spr;
}
static void warm_sprite(int s) {
    if (s < 0 || s >= GM_NUM_SPRITES || s >= (int)pak_hdr.nsprites) return;
    int nf = pak_sprites[s].nframes; if (nf > 64) nf = 64;
    for (int i = 0; i < nf; i++) {
        if (gm_tcache_used() > SP_CAP || gm_mem_low()) return;   /* v2.3 OOM */
        const PakFrame* f = spr_frame(s, i);
        if (!f || !f->data_size || frame_raw_size(f) > 64 * 1024) continue;
        if (f->npal) gm_tex_data(f->pal_off, f->npal * 2);
        gm_frame_data(f);
    }
}
void gm_spikes_preload_room(void) {
    if (gm_mem_low() || gm_is_lowmem()) return;   /* v2.3 OOM / DS 4 MB: never prefetch into tight RAM */
    if (s_nstatic < 0) {
        s_nstatic = 0;
        s_static = (int16_t*)malloc(GM_NUM_SPRITES * sizeof(int16_t));
        if (s_static) for (int s = 0; s < GM_NUM_SPRITES && s < (int)pak_hdr.nsprites; s++) {
            const char* n = gm_sprite_names[s]; int hit = 0;
            if (!n) continue;
            for (int k = 0; k_pre_exact[k] && !hit; k++) hit = !strcmp(n, k_pre_exact[k]);
            for (int k = 0; k_pre_prefix[k] && !hit; k++) hit = !strncmp(n, k_pre_prefix[k], strlen(k_pre_prefix[k]));
            if (hit) s_static[s_nstatic++] = (int16_t)s;
        }
    }
    if (plat_sound_preload) plat_sound_preload(256u * 1024u);
    {   /* HUD / text fonts (software-rastered glyphs on the bottom screen decode the atlas on first use: font14 = 5 ms per frame measured) */
        extern PakFrame* font_frame_mip(int f, int mip); extern PakGlyph* font_glyphs(int f);
        for (int f = 0; f < (int)pak_hdr.nfonts; f++) {
            font_glyphs(f);
            for (int mip = 0; mip < 2; mip++) {
                const PakFrame* fr = font_frame_mip(f, mip);
                if (!fr || !fr->data_size || frame_raw_size(fr) > 32 * 1024 || gm_tcache_used() > SP_CAP || gm_mem_low()) continue;   /* v2.3 OOM */
                if (fr->npal) gm_tex_data(fr->pal_off, fr->npal * 2);
                gm_frame_data(fr);
            }
        }
    }
    for (int i = 0; i < s_nlearn; i++) warm_sprite(s_learn[i]);
    for (int i = 0; i < s_nstatic; i++) warm_sprite(s_static[i]);
    gm_spikes_preload_masks();
}

/* ======================================================================================================================================
   v2.1 SPIKES: COLLISION MASKS.  spr_mask() loads a sprite's whole mask bitmap (1 bpp, every frame when sepmasks)
   from the card the first time a precise collision touches it - in the LOGIC phase, where nothing may be skipped
   without changing gameplay. Measured: rmArcadeUpstairs frame 8842 = 89 KB in 3 card reads = 19.8 ms inside one
   objWeaponThrow collision event (C 43.1 ms). So the masks are pulled in during the room-entry fade instead:
   every sprite an instance in the room uses, plus the death / gore / weapon / effect lists that the texture
   preload already walks, plus the sprites learned from earlier mid-room mask loads. The memory is the same as
   before (spr_mask caches it for the whole session either way), only the moment changes. MASK_CAP bounds one
   room entry. -DHM_NO_MASKPRELOAD disables.
   ====================================================================================================================================== */
extern const uint8_t* spr_mask(int spr, int img);
/* v2.3 OOM: the per-entry mask budget comes from the live figure too (<= 768 KB, the v2.1 value, but less when
   the heap is tight). gm_perf_mem.c uses the same number as its resident-mask ceiling, so the two no longer
   disagree (v2.1 preloaded up to 768 KB while gm_perf_mem.c dropped everything above a fixed 384 KB). */
#ifndef MASK_CAP
#define MASK_CAP (gm_budget_masks())
#endif
#define MLEARN_MAX 96
static int16_t s_mlearn[MLEARN_MAX]; static int s_nmlearn;
static uint32_t s_mbytes;
void gm_spikes_learn_mask(int spr) {   /* called from gm_assets.c when a mask had to be read mid-room */
    if (spr < 0 || spr >= GM_NUM_SPRITES) return;
    for (int i = 0; i < s_nmlearn; i++) if (s_mlearn[i] == spr) return;
    if (s_nmlearn < MLEARN_MAX) s_mlearn[s_nmlearn++] = (int16_t)spr;
}
static uint8_t* s_mseen;
void gm_spikes_mask_one(int s) {   /* also called from gm_preload.c for its death / gore / weapon list */
#ifndef HM_NO_MASKPRELOAD
    if (!s_mseen || s < 0 || s >= GM_NUM_SPRITES || s >= (int)pak_hdr.nsprites) return;
    if (s_mseen[s >> 3] & (1 << (s & 7))) return;
    s_mseen[s >> 3] |= (uint8_t)(1 << (s & 7));
    const PakSprite* sp = &pak_sprites[s];
    if (sp->maskfull || !sp->mask_off || !sp->mask_size) return;
    if (s_mbytes + sp->mask_size > MASK_CAP || gm_mem_low()) return;   /* v2.3 OOM */
    s_mbytes += sp->mask_size;
    spr_mask(s, 0);
#else
    (void)s;
#endif
}
void gm_spikes_preload_masks(void) {
#ifndef HM_NO_MASKPRELOAD
    if (!s_mseen) s_mseen = (uint8_t*)malloc((GM_NUM_SPRITES + 7) / 8);
    if (!s_mseen) return;
    memset(s_mseen, 0, (GM_NUM_SPRITES + 7) / 8);
    s_mbytes = 0;
    for (int i = 0; i < s_nmlearn; i++) gm_spikes_mask_one(s_mlearn[i]);     /* learned first (they really happened) */
    for (Inst* in = gm_inst_head; in; in = in->next) {                       /* every sprite / mask placed in the room */
        if (in->destroyed) continue;
        gm_spikes_mask_one(in->mask_index >= 0 ? in->mask_index : in->sprite_index);
    }
    for (int i = 0; i < s_nstatic; i++) gm_spikes_mask_one(s_static[i]);     /* effects / gore / weapons that appear later */
    for (int i = 0; i < s_nlearn; i++) gm_spikes_mask_one(s_learn[i]);
#endif
}
