/* gm_perf_deadhud.c - v2.2 DEADHUD agent: the dead-player bottom-screen HUD ("YOU'RE DEAD!" / "R TO RESTART!").
 *
 * PROBLEM (measured in v1.9 ROOMS / v2.1 SPIKES): while the player is dead the bottom screen costs S 7-10 ms per drawn
 * frame in rmPoliceHQFloor3 and 4.5 ms in rmHouse3Downstairs. The text comes from scrScoreDraw(Story) / scrStoryDrawAmmo
 * (objEffector / objEffectorHouse): both the shadow and the body copy of every glyph are placed at
 *     x + lengthdir_x(1, a),  y + lengthdir_y(1, a),  rotated by lengthdir_x(2, a * 1.34)
 * with a = self[4] advancing by 18 degrees per consumed HUD list, and their colour is a merge_color chain of the same
 * phase. 18 deg/list is 20-periodic but a * 1.34 is not (period 1000 lists), and the colours drift as well, so every
 * consumed list produces a NEW op byte pattern: the v0.8 rendered-tile cache in plat_nds.c (which IS enabled on the
 * death screen, because sub_game is cleared there - no minimap over the text) scores 0 hits and ~12 tiles are
 * re-rasterised per list, every list, for as long as the player stays dead.
 * v1.9 tried the cheap fix (consume the HUD list less often on the death screen): no gain, because the work is
 * per dirty tile and the tiles are dirtied again by the next list.
 *
 * WHAT THIS DOES (only while the player is dead, nothing else is touched): the glyph ops of the HUD list are made
 * EXACTLY PERIODIC so the tile cache can hit. The first DH_N lists after the text has settled are let through
 * unchanged and their glyph quads (position, rotation, colour, alpha) are captured; from then on every list gets its
 * glyph quads overwritten with one of those DH_N captured states, cycled back and forth (ping-pong) and held
 * DH_HOLD lists each. So the text keeps wobbling and pulsing with the original's own positions and colours, at a
 * fixed 2*(DH_N-1)*DH_HOLD-list period instead of drifting forever, and the HUD tiles it touches repeat -> after one
 * cycle they all come out of the 192-tile cache (1 KB memcpy) instead of being rasterised again.
 * Nothing about gameplay, logic or timing changes: the GML still runs and still advances its own phase, only the ops
 * that reach the bott-screen rasteriser are snapped to the periodic set. The capture is dropped (and rebuilt) as soon
 * as the text itself changes - the slide-in of the "R TO RESTART!" box, a different string, a different glyph count -
 * so the real content is never stale.
 *
 * A/B: -DHM_NO_DEADHUD compiles the normalisation out (the dead-frame counters stay, for before/after measurements).
 */
#include "gm_draw.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>

#define DH_MAX_OPS 160   /* glyph ops of one dead-HUD list that we handle (more = give up, draw as before) */
#define DH_N       6     /* captured states */
#define DH_HOLD    2     /* consumed HUD lists per state */

typedef struct { float x[4], y[4]; int32_t col[4]; float alpha; } DhOp;

static DhOp* dh_ring;                 /* DH_N * DH_MAX_OPS, allocated on the first death screen, freed on revive */
static uint32_t dh_sig[DH_MAX_OPS];   /* glyph identity per op (font + glyph page) */
static float dh_bx[DH_MAX_OPS], dh_by[DH_MAX_OPS];   /* reference centre of each glyph quad */
static int dh_n;                      /* ops in the capture (0 = none) */
static int dh_filled;                 /* captured states so far */
static int dh_phase;                  /* ping-pong position, in units of 1/DH_HOLD list */
static int dh_was;                    /* dead last call */

/* PERFLOG counters (both A and B builds): dead drawn frames / normalised lists / captures started */
uint32_t gm_dh_stat[3];

static void dh_drop(void) {
    dh_n = 0; dh_filled = 0; dh_phase = 0;
    if (dh_ring) { free(dh_ring); dh_ring = NULL; }
}

/* the death screen: the player instance is gone and a dead-player body exists (same condition plat_nds.c uses to
   drop the minimap), and no mask menu / dialogue is up (those own the bottom screen and have their own paths) */
static int dh_dead(void) {
#if defined(OBJ_objPlayer) && defined(OBJ_objPlayerDead)
    if (gm_first(OBJ_objPlayer) != &gm_dummy) return 0;
    int body = gm_first(OBJ_objPlayerDead) != &gm_dummy;
#ifdef OBJ_objPlayerBombDead
    if (!body) body = gm_first(OBJ_objPlayerBombDead) != &gm_dummy;
#endif
    if (!body) return 0;
#ifdef OBJ_objMaskMenu
    if (gm_first(OBJ_objMaskMenu) != &gm_dummy) return 0;
#endif
#ifdef OBJ_objPhoneConversation
    if (gm_first(OBJ_objPhoneConversation) != &gm_dummy) return 0;
#endif
    return 1;
#else
    return 0;
#endif
}

static inline int dh_take(const DrawOp* op) {
    /* opaque glyph quads only: the fading hint line ("[START] TO RESTART", draw_set_alpha ramp) is left alone */
    return op->op == OP_QUAD_TEX && op->tex.kind == TEX_FONT && op->alpha >= 0.99f;
}

/* called once per consumed HUD list (plat_nds.c, right after the list was copied) */
void gm_deadhud_norm(DisplayList* l)
{
    int dead = dh_dead();
    if (!dead) { if (dh_was) { dh_was = 0; dh_drop(); } return; }
    dh_was = 1;
    gm_dh_stat[0]++;
    if (!l || !l->ops || l->n <= 0) return;

    /* collect the glyph ops of this list */
    int idx[DH_MAX_OPS], n = 0;
    for (int i = 0; i < l->n; i++) {
        if (!dh_take(&l->ops[i])) continue;
        if (n >= DH_MAX_OPS) { dh_drop(); return; }   /* too many: leave the list alone */
        idx[n++] = i;
    }
    if (!n) { dh_drop(); return; }

    /* does this list still show the same glyphs in the same places as the capture? */
    int same = (n == dh_n);
    if (same) for (int k = 0; k < n; k++) {
        const DrawOp* op = &l->ops[idx[k]];
        uint32_t sg = ((uint32_t)(uint16_t)op->tex.id << 16) | (uint32_t)(uint16_t)op->tex.img;
        float cx = (op->v[0].x + op->v[1].x + op->v[2].x + op->v[3].x) * 0.25f;
        float cy = (op->v[0].y + op->v[1].y + op->v[2].y + op->v[3].y) * 0.25f;
        if (sg != dh_sig[k] || fabsf(cx - dh_bx[k]) > 2.5f || fabsf(cy - dh_by[k]) > 2.5f) { same = 0; break; }
    }

    if (!same) {   /* (re)start a capture from this list: the text moved or changed */
        if (!dh_ring) { dh_ring = (DhOp*)malloc((size_t)DH_N * DH_MAX_OPS * sizeof(DhOp)); if (!dh_ring) { dh_n = 0; return; } }
        dh_n = n; dh_filled = 0; dh_phase = 0; gm_dh_stat[2]++;
        for (int k = 0; k < n; k++) {
            const DrawOp* op = &l->ops[idx[k]];
            dh_sig[k] = ((uint32_t)(uint16_t)op->tex.id << 16) | (uint32_t)(uint16_t)op->tex.img;
            dh_bx[k] = (op->v[0].x + op->v[1].x + op->v[2].x + op->v[3].x) * 0.25f;
            dh_by[k] = (op->v[0].y + op->v[1].y + op->v[2].y + op->v[3].y) * 0.25f;
        }
    }

    if (dh_filled < DH_N) {   /* learning: let this list through and keep it as state dh_filled */
        DhOp* d = dh_ring + (size_t)dh_filled * DH_MAX_OPS;
        for (int k = 0; k < dh_n; k++) {
            const DrawOp* op = &l->ops[idx[k]];
            for (int v = 0; v < 4; v++) { d[k].x[v] = op->v[v].x; d[k].y[v] = op->v[v].y; d[k].col[v] = op->col[v]; }
            d[k].alpha = op->alpha;
        }
        dh_filled++;
        return;
    }

#ifndef HM_NO_DEADHUD
    {   /* replay: ping-pong 0,1,..,N-1,N-2,..,1 , DH_HOLD lists per state */
        int per = 2 * (DH_N - 1) * DH_HOLD;
        if (per < DH_HOLD) per = DH_HOLD;
        dh_phase = (dh_phase + 1) % per;
        int p = dh_phase / DH_HOLD;
        int s = p < DH_N ? p : 2 * (DH_N - 1) - p;
        if (s < 0) s = 0; else if (s >= DH_N) s = DH_N - 1;
        const DhOp* d = dh_ring + (size_t)s * DH_MAX_OPS;
        for (int k = 0; k < dh_n; k++) {
            DrawOp* op = &l->ops[idx[k]];
            for (int v = 0; v < 4; v++) { op->v[v].x = d[k].x[v]; op->v[v].y = d[k].y[v]; op->col[v] = d[k].col[v]; }
            op->alpha = d[k].alpha;
        }
        gm_dh_stat[1]++;
    }
#else
    dh_phase++;
#endif
}

void gm_deadhud_reset(void) { dh_was = 0; dh_drop(); memset(gm_dh_stat, 0, sizeof gm_dh_stat); }
