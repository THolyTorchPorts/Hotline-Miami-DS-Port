/* gm_perf_logic.c - v0.9 PERF-LOGIC agent: game-logic CPU helpers.
   - gm_pl_statehash(): PC harness only (HM_STATEHASH=N): every N frames prints a hash of the complete game state
     (every instance's built-in fields + variables, every global) -> differential checks between a native/optimised
     build and the transpiled reference (identical HM_GOTO/HM_CHEAT scripts must give identical hash sequences). */
#include "gm_rt.h"

#ifndef __NDS__
static uint32_t h32(uint32_t h, uint32_t v) { h ^= v; h *= 16777619u; return h; }
void gm_pl_statehash(void) {
    static int every = -1; if (every < 0) { const char* e = getenv("HM_STATEHASH"); every = e ? atoi(e) : 0; }
    extern int plat_frame_no(void);
    if (every <= 0 || plat_frame_no() % every || gm_room < 0) return;
    uint32_t h = 2166136261u; int n = 0;
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (i->destroyed) continue;
        n++;
        h = h32(h, (uint32_t)i->obj);
        /* v1.3 logic: explicit field list in a fixed order (independent of the Inst layout) */
#define HF(f) h = h32(h, *(const uint32_t*)&i->f)
        HF(x); HF(y); HF(xprevious); HF(yprevious); HF(image_index); HF(image_speed); HF(sprite_index); HF(mask_index);
        HF(hspeed); HF(vspeed); HF(depth); HF(visible); HF(friction); HF(gravity); HF(path_index); HF(path_position);
        HF(path_posprev); HF(image_xscale); HF(image_yscale); HF(image_angle); HF(image_alpha); HF(solid); HF(id);
        HF(image_blend); HF(xstart); HF(ystart); HF(speed); HF(direction); HF(gravity_direction); HF(persistent);
        HF(path_speed); HF(path_scale); HF(path_orientation); HF(path_endaction); HF(path_xstart); HF(path_ystart);
        for (int a = 0; a < 12; a++) HF(alarm[a]);
#undef HF
        for (int k = 0; k < i->vcount; k++) { h = h32(h, i->vars[k].id); h = h32(h, i->vars[k].v.u); }
    }
    uint32_t hg = 2166136261u;
    for (int g = 0; g < GM_NUM_GVARS; g++) hg = h32(hg, G[g].u);
    plat_log("SH f%d %s n%d h%08x g%08x\n", plat_frame_no(), gm_room_names[gm_room], n, h, hg);
}
#endif
