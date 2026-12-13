#include <stdio.h>
#include <stdlib.h>
/* gm_draw.c - GameMaker drawing API on top of a per-frame display list */
#include "gm_draw.h"
#include "gm_mem.h"

#if defined(__NDS__) && defined(HM_PERFLOG)
/* v1.5 render: per-category draw cost counters (ticks, count) printed by plat_nds.c perf_frame_end (" RZ" line) */
extern uint32_t cpuGetTiming(void);
uint32_t gm_rz[16];
#define RZ0() uint32_t __rz = cpuGetTiming()
#define RZ1(k) do { gm_rz[k] += cpuGetTiming() - __rz; gm_rz[(k) + 1]++; } while (0)
#else
#define RZ0()
#define RZ1(k)
#endif
DrawState ds;
Proj gm_proj;
DisplayList gm_dl, gm_dl_under, gm_dl_hud;
int gm_underfloor, gm_hud_mode, gm_cur_world;
int gm_hud_skip; int gm_hud_text_gen;   /* v1.5 render, see gm.h */
int gm_draw_suppress;
static int gm_capture_drawn;   /* the full-screen pause screenshot was drawn this frame (no letterbox) */
/* v0.5: a deferred surface regenerated (cleared + redrawn) in every step is only replayed on drawn frames: the
   content recorded in an undrawn logic step (60 Hz logic / 30 Hz display) is discarded by the next step's clear
   before anyone sees it, so recording it is skipped (main menu: title + menu text are rebuilt in Step). */
static uint8_t surf_elide[GM_MAX_SURF], surf_streak[GM_MAX_SURF];
static uint32_t surf_last_clear[GM_MAX_SURF];
extern int gm_draw_enabled;
int gm_draw_elide;   /* current target is an elided surface (GM_DRAWING() false: draw calls and their arguments skipped) */
#define SUPPRESSED() ((gm_draw_suppress && gm_draw_to_surface < 0) || (gm_draw_to_surface >= 0 && surf_elide[gm_draw_to_surface]) || (gm_hud_skip && !gm_cur_world && gm_draw_to_surface < 0))
float gm_hud_k = 1;   /* bottom-screen scale relative to current projection */
int gm_draw_to_surface = -1;
Surface gm_surf[GM_MAX_SURF];
uint32_t gm_surf_ver[GM_MAX_SURF];
RTarget gm_swbuf;
WorldXf gm_world_xf;
float gm_render_scale = 0.7111111f;
#ifndef __NDS__
static uint16_t swbuf_px[256 * 192];
#endif

#define SCR_W 256
#define SCR_H 192
/* bottom screen: the 480x270 GUI is fitted to 256x144 at the top (y 0..144); the minimap uses the band below */
#define HUD_CY gm_hud_cy
static float gm_hud_cy = 72;
#define FBITS(f) (((union { float f_; uint32_t u_; }){ .f_ = (f) }).u_)
#define FNZ(f) ((FBITS(f) & 0x7FFFFFFFu) != 0)

/* ---- 16.16 fixed point helpers (bit-level conversions: no soft-float calls) */
#ifdef __NDS__
#define HOT_ARM __attribute__((target("arm")))
#else
#define HOT_ARM
#endif
static inline int32_t fx16(float f) {           /* truncating, saturating at +-32768 */
    union { float f; uint32_t u; } v; v.f = f;
    uint32_t a = v.u & 0x7FFFFFFFu; int e = (int)(a >> 23) - 127;
    if (e < -16) return 0;
    if (e >= 15) return (v.u >> 31) ? -0x7FFFFFFF : 0x7FFFFFFF;
    uint32_t m = (a & 0x7FFFFFu) | 0x800000u;
    int32_t r = e >= 7 ? (int32_t)(m << (e - 7)) : (int32_t)(m >> (7 - e));
    return (v.u >> 31) ? -r : r;
}
static inline float unfx16(int32_t x) {
    if (!x) return 0.0f;
    uint32_t sg = 0, a = (uint32_t)x;
    if (x < 0) { sg = 0x80000000u; a = (uint32_t)(-x); }
    int p = 31 - __builtin_clz(a);
    uint32_t m = p > 23 ? (a >> (p - 23)) : (a << (23 - p));
    union { uint32_t u; float f; } v; v.u = sg | ((uint32_t)(p - 16 + 127) << 23) | (m & 0x7FFFFFu);
    return v.f;
}
static inline int32_t fxmul(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 16); }
static inline int fx_ok(float f) { return ((FBITS(f) >> 23) & 0xFF) < 127 + 14; }   /* |f| < 16384 */

static int32_t pfx00, pfx01, pfx10, pfx11, pfxtx, pfxty; static int pfx_ok;   /* projection in 16.16 */
void gm_reset_draw_state(void) {
    /* GM keeps draw state across events; only blend/fog are commonly reset by game code itself.
       We keep state (faithful) - nothing to do. */
}

/* ------------------------------------------------------------ projection */
/* v0.5:
 *  - gameplay world (view 0 while an objPlayer / objPlayerDead exists): native 1:1 pixels, i.e. 256x192 world px are
 *    visible. The 480x270 GM view keeps driving the game logic; the shown rectangle is centred on
 *    anchor + (view centre - anchor) * 192/hview (anchor = player), so the player keeps the screen position it had
 *    with the old fill-height scale (the HM camera leans 20% towards the room centre: a plain centre crop could
 *    push the player off a 256 px wide screen).
 *  - everything else (menus, title, pause, GUI on the bottom screen): stretch-to-fit 256x192 (non-uniform), no
 *    letterbox. */
static float proj_sx = 1, proj_sy = 1;      /* screen px per world unit of the current projection, per axis */
static int proj_force_world;
static int zoom_anchor_ok; static float zoom_ax, zoom_ay;
#define GM_ZOOM 1.0f
static void zoom_center(float x, float y, float w, float h, float* cx, float* cy) {
    *cx = x + w * 0.5f; *cy = y + h * 0.5f;
    if (zoom_anchor_ok && h > 1) {
        float ka = (float)SCR_H / h;          /* old fill-height scale / new scale */
        if (ka > 1) ka = 1;
        /* v0.7 ui: LOOK (SHIFT) shows the full GML look-ahead (view centre -> player + cursor offset, as on PC);
           eased with the same 10%/step rate as the GML camera (gm_builtins.c gm_look_t) */
        { extern float gm_look_t; ka += (1.0f - ka) * gm_look_t; }
        *cx = zoom_ax + (*cx - zoom_ax) * ka; *cy = zoom_ay + (*cy - zoom_ay) * ka;
    }
}
void gm_set_projection(float x, float y, float w, float h, float angle) {
    /* a projection equal to the room view counts as world drawing */
    gm_cur_world = proj_force_world || (gm_view_enabled && fabsf(x - GV_view_xview[0]) < 1 && fabsf(y - GV_view_yview[0]) < 1 &&
                   fabsf(w - GV_view_wview[0]) < 1 && fabsf(h - GV_view_hview[0]) < 1);
    gm_hud_k = 1.0f; gm_hud_cy = 96.0f;       /* GUI is already fitted to the whole bottom screen by the stretch */
    gm_proj.x = x; gm_proj.y = y; gm_proj.w = w; gm_proj.h = h; gm_proj.angle = angle;
    if (h <= 0) h = 1;
    if (w <= 0) w = 1;
    if (gm_hud_mode && gm_cur_world) {
        proj_sx = proj_sy = GM_ZOOM;
        zoom_center(x, y, w, h, &gm_proj.cx, &gm_proj.cy);
    } else {
        proj_sx = (float)SCR_W / w; proj_sy = (float)SCR_H / h;
        gm_proj.cx = x + w * 0.5f; gm_proj.cy = y + h * 0.5f;
    }
    gm_proj.s = proj_sx < proj_sy ? proj_sx : proj_sy;
    if (FBITS(angle) & 0x7FFFFFFFu) { gm_sincos_deg(angle, &gm_proj.sina, &gm_proj.cosa); }
    else { gm_proj.cosa = 1.0f; gm_proj.sina = 0.0f; }
    gm_proj.sx0 = SCR_W * 0.5f; gm_proj.sy0 = SCR_H * 0.5f;
    /* affine form: sx = m00*wx + m01*wy + tx, sy = m10*wx + m11*wy + ty  (M = diag(sx,sy) * R) */
    gm_proj.m00 = proj_sx * gm_proj.cosa; gm_proj.m01 = -proj_sx * gm_proj.sina;
    gm_proj.m10 = proj_sy * gm_proj.sina; gm_proj.m11 = proj_sy * gm_proj.cosa;
    gm_proj.tx = gm_proj.sx0 - (gm_proj.cx * gm_proj.m00 + gm_proj.cy * gm_proj.m01);
    gm_proj.ty = gm_proj.sy0 - (gm_proj.cx * gm_proj.m10 + gm_proj.cy * gm_proj.m11);
    gm_proj.rot = (FBITS(gm_proj.sina) & 0x7FFFFFFFu) != 0;
    pfx_ok = fx_ok(gm_proj.tx) && fx_ok(gm_proj.ty);
    pfx00 = fx16(gm_proj.m00); pfx01 = fx16(gm_proj.m01); pfx10 = fx16(gm_proj.m10); pfx11 = fx16(gm_proj.m11);
    pfxtx = fx16(gm_proj.tx); pfxty = fx16(gm_proj.ty);
}

void gm_view_projection(int v) {
    gm_cur_world = 1;
    proj_force_world = 1;
    if (gm_view_enabled && GV_view_visible[v] > 0.5f)
        gm_set_projection(GV_view_xview[v], GV_view_yview[v], GV_view_wview[v], GV_view_hview[v], GV_view_angle[v]);
    else
        gm_set_projection(0, 0, (float)gm_room_height * 4.0f / 3.0f, (float)gm_room_height, 0);
    proj_force_world = 0;
    gm_world_xf.s = gm_proj.s; gm_world_xf.cosa = gm_proj.cosa; gm_world_xf.sina = gm_proj.sina;
    gm_world_xf.cx = gm_proj.cx; gm_world_xf.cy = gm_proj.cy; gm_world_xf.valid = 1;
    gm_world_xf.sx = proj_sx; gm_world_xf.sy = proj_sy;
    gm_cur_world = 1;
}

/* v0.7 quickfix (floor change): screen-space drawing in GML view coordinates (after an ortho 0,0,wview,hview
   projection: room fade, persistent player walking through a floor change) mapped onto the game screen with
   the REAL shown world projection: view point p = world point (xview,yview)+p, i.e. the world projection
   (1:1 in gameplay, zoom anchor + rotation included = inverse of gm_screen_to_world) translated by the view
   origin. The player keeps its world size/position (no 480x270 stretch shrink) and stays on the top screen.
   gm_screen_world_end restores the previous projection (gm_cur_world recomputed) and the stylus transform. */
static int scrw_on; static float scrw_x, scrw_y, scrw_w, scrw_h, scrw_a; static WorldXf scrw_xf;
void gm_screen_world_begin(void) {
    if (scrw_on) return;
    scrw_on = 1;
    scrw_x = gm_proj.x; scrw_y = gm_proj.y; scrw_w = gm_proj.w; scrw_h = gm_proj.h; scrw_a = gm_proj.angle;
    scrw_xf = gm_world_xf;
    gm_view_projection(0);
    float xv = 0, yv = 0;
    if (gm_view_enabled && GV_view_visible[0] > 0.5f) { xv = GV_view_xview[0]; yv = GV_view_yview[0]; }
    gm_proj.tx += gm_proj.m00 * xv + gm_proj.m01 * yv;
    gm_proj.ty += gm_proj.m10 * xv + gm_proj.m11 * yv;
    gm_proj.cx -= xv; gm_proj.cy -= yv;           /* projection-space centre (draw_sprite_tiled coverage) */
    pfx_ok = fx_ok(gm_proj.tx) && fx_ok(gm_proj.ty);
    pfxtx = fx16(gm_proj.tx); pfxty = fx16(gm_proj.ty);
    gm_world_xf = scrw_xf;                       /* mouse_x/y keep this frame's world transform */
    gm_cur_world = 1;
}
void gm_screen_world_end(void) {
    if (!scrw_on) return;
    scrw_on = 0;
    gm_set_projection(scrw_x, scrw_y, scrw_w, scrw_h, scrw_a);
    gm_world_xf = scrw_xf;
}

/* stylus -> world (mouse_x / mouse_y): exact inverse of the last world projection (rotation and zoom included) */
void gm_screen_to_world(float scx, float scy, float* wx, float* wy) {
    const WorldXf* w = &gm_world_xf;
    float cx, cy, c = 1, s = 0, sx, sy;
    if (w->sx > 0 && w->sy > 0) { cx = w->cx; cy = w->cy; c = w->cosa; s = w->sina; sx = w->sx; sy = w->sy; }
    else {
        float vw = GV_view_wview[0] > 0 ? GV_view_wview[0] : 480, vh = GV_view_hview[0] > 0 ? GV_view_hview[0] : 270;
        cx = GV_view_xview[0] + vw * 0.5f; cy = GV_view_yview[0] + vh * 0.5f; sx = SCR_W / vw; sy = SCR_H / vh;
    }
    float dx = (scx - SCR_W * 0.5f) / sx, dy = (scy - SCR_H * 0.5f) / sy;
    *wx = cx + c * dx + s * dy; *wy = cy - s * dx + c * dy;
}

/* world rectangle visible on the top screen through view 0 (bounding box of the rotated screen), + margin */
int gm_view_visible_rect(int margin, int* x0, int* y0, int* x1, int* y1) {
    if (!gm_view_enabled || !(GV_view_visible[0] > 0.5f)) return 0;
    float w = GV_view_wview[0], h = GV_view_hview[0];
    if (!(w > 0) || !(h > 0)) return 0;
    float cx, cy, sx = SCR_W / w, sy = SCR_H / h, c = 1, s = 0;
    if (gm_hud_mode) { zoom_center(GV_view_xview[0], GV_view_yview[0], w, h, &cx, &cy); sx = sy = GM_ZOOM; }
    else { cx = GV_view_xview[0] + w * 0.5f; cy = GV_view_yview[0] + h * 0.5f; }
    if (FNZ(GV_view_angle[0])) gm_sincos_deg(GV_view_angle[0], &s, &c);
    float hw = SCR_W * 0.5f / sx, hh = SCR_H * 0.5f / sy;
    float ex = fabsf(c) * hw + fabsf(s) * hh, ey = fabsf(s) * hw + fabsf(c) * hh;
    *x0 = (int)(cx - ex) - margin; *x1 = (int)(cx + ex) + 1 + margin;
    *y0 = (int)(cy - ey) - margin; *y1 = (int)(cy + ey) + 1 + margin;
    return 1;
}

static inline void xform(float wx, float wy, float* sx, float* sy) {
    if (gm_draw_to_surface >= 0) {
        float s = gm_surf[gm_draw_to_surface].scale;
        *sx = wx * s; *sy = wy * s;
        return;
    }
    /* GM view_angle rotates the view counter-clockwise: world appears rotated clockwise */
    if (!gm_proj.rot) { *sx = wx * gm_proj.m00 + gm_proj.tx; *sy = wy * gm_proj.m11 + gm_proj.ty; return; }
    *sx = wx * gm_proj.m00 + wy * gm_proj.m01 + gm_proj.tx;
    *sy = wx * gm_proj.m10 + wy * gm_proj.m11 + gm_proj.ty;
}

void gm_xform_pub(float wx, float wy, float* sx, float* sy) { xform(wx, wy, sx, sy); }
/* v1.3 render (gm_wq.c): the current world projection in 16.16 (m00 m01 m10 m11 tx ty), when the draw state is
   exactly what a default sprite draw of a static wall/shadow would see on the top screen (normal blend, no fog,
   world drawing, not into a surface, not suppressed, not the floor-change screen-world mapping). 0 otherwise. */
int gm_wq_camera(int32_t* cam) {
    if (gm_draw_to_surface >= 0 || !gm_cur_world || !gm_hud_mode || !pfx_ok || scrw_on) return 0;
    if (ds.blend != BLEND_NORMAL || ds.fog || SUPPRESSED() || FBITS(proj_sx) != 0x3F800000u) return 0;
    cam[0] = pfx00; cam[1] = pfx01; cam[2] = pfx10; cam[3] = pfx11; cam[4] = pfxtx; cam[5] = pfxty;
    return 1;
}
/* linear part only (direction vectors) */
static inline void xform_vec(float wx, float wy, float* sx, float* sy) {
    if (gm_draw_to_surface >= 0) { float s = gm_surf[gm_draw_to_surface].scale; *sx = wx * s; *sy = wy * s; return; }
    if (!gm_proj.rot) { *sx = wx * gm_proj.m00; *sy = wy * gm_proj.m11; return; }
    *sx = wx * gm_proj.m00 + wy * gm_proj.m01;
    *sy = wx * gm_proj.m10 + wy * gm_proj.m11;
}

static inline float cur_scale(void) {
    return gm_draw_to_surface >= 0 ? gm_surf[gm_draw_to_surface].scale : gm_proj.s;
}

/* ------------------------------------------------------------ op emission */
/* integer ordering keys of the screen bounds (float compares are soft-float calls on the DS) */
#define K_M2 ((int32_t)-0x40000000)          /* FKEY(-2.0f) */
#define K_0  0                                /* FKEY(0.0f) */
#define K_W2 ((int32_t)0x43810000)           /* FKEY(258.0f) */
#define K_H2 ((int32_t)0x43420000)           /* FKEY(194.0f) */
static int op_offscreen(const DrawOp* op, int nv) {
    int32_t minx = 0x7FFFFFFF, maxx = -0x7FFFFFFF, miny = 0x7FFFFFFF, maxy = -0x7FFFFFFF;
    for (int i = 0; i < nv; i++) {
        int32_t kx = FKEY(op->v[i].x), ky = FKEY(op->v[i].y);
        if (kx < minx) minx = kx; if (kx > maxx) maxx = kx;
        if (ky < miny) miny = ky; if (ky > maxy) maxy = ky;
    }
    if (gm_draw_to_surface >= 0) {
        Surface* s = &gm_surf[gm_draw_to_surface];
        return maxx < K_0 || maxy < K_0 || minx > s->kw || miny > s->kh;
    }
    return maxx < K_M2 || maxy < K_M2 || minx > K_W2 || miny > K_H2;
}

/* v2.3 OOM: this is where the real DSi died. `d->ops = realloc(d->ops, ...)` returned NULL at cap 4096 (an 819200
   byte contiguous request) and `d->ops[d->n++] = *op` then wrote 100 bytes to NULL + 4096*100 = 0x64000.
   Now: the old buffer is kept, the op is dropped, and the list stays consistent. One op short of a frame is a
   missing glyph; a wild write is a Guru Meditation. DL_HARD_CAP is a runaway guard only - it is far above what
   any room really emits (the worst measured frame is ~4.3k ops), so no visuals are lost in normal play. */
int gm_dl_reserve(DisplayList* d, int mincap) {
    if (HM_DLCAP0) mincap = HM_DLCAP0;
#ifdef HM_OOM_UNSAFE
    /* v2.3 OOM: the pre-v2.3 code, kept behind a flag ONLY so the crash can be reproduced on demand in the
       emulator (build with -DHM_OOM_UNSAFE -DHM_HEAPCAP=N). Never define this in a shipping build. */
    if (d->n >= d->cap) {
        d->cap = d->cap ? d->cap * 2 : mincap;
        /* with -DHM_OOM_INJECT this is the exact v2.2 failure: ops becomes NULL while cap/n stay, and the
           caller's `d->ops[d->n++] = *op` writes sizeof(DrawOp) bytes to NULL + n*100. */
        if (gm_oom_inject()) d->ops = NULL;
        else d->ops = (DrawOp*)realloc(d->ops, (size_t)d->cap * sizeof(DrawOp));
    }
    return 1;
#else
    if (d->n < d->cap && d->ops) return 1;
    if (d->n >= DL_HARD_CAP) return 0;
    if (gm_is_lowmem() && mincap > 256) mincap = 256;
    return GM_GROWM(d->ops, d->cap, d->n + 1, DrawOp, mincap);
#endif
}
static void dl_push(DisplayList* d, const DrawOp* op) {
    if (!gm_dl_reserve(d, 256)) return;
    d->ops[d->n++] = *op;
}
static void gm_emit_op_(const DrawOp* op);
void gm_emit_op(const DrawOp* op) {
#if defined(HM_PHASEPROF) && HM_PHASEPROF == 4
    uint32_t __t = gm_prof_now();
#endif
    gm_emit_op_(op);
#if defined(HM_PHASEPROF) && HM_PHASEPROF == 4
    gm_prof_fn("__emit_op", gm_prof_now() - __t);
#endif
}
static void gm_emit_op_(const DrawOp* op) {
    if (SUPPRESSED()) return;
    int nv = op->op == OP_TRI_COL ? 3 : 4;
    if (gm_draw_to_surface < 0 && gm_hud_mode && !gm_cur_world && op->op != OP_CLEAR) {
        /* HUD / GUI drawing in gameplay rooms goes to the bottom screen, fitted to its width */
        DrawOp h = *op;
        for (int i = 0; i < nv; i++) { h.v[i].x = 128 + (h.v[i].x - 128) * gm_hud_k; h.v[i].y = HUD_CY + (h.v[i].y - 96) * gm_hud_k; }
        if (!op_offscreen(&h, nv)) dl_push(&gm_dl_hud, &h);
        return;
    }
    if (op->op != OP_CLEAR && op_offscreen(op, nv)) return;
    if (gm_draw_to_surface < 0 && gm_underfloor && op->op != OP_CLEAR) { dl_push(&gm_dl_under, op); return; }
    if (gm_draw_to_surface >= 0) {
        Surface* s = &gm_surf[gm_draw_to_surface];
        if (!s->exists) return;
        if (s->nops >= s->opcap || !s->ops) {
            if (s->opcap >= 1024) gm_surface_flatten(gm_draw_to_surface);
            /* v2.3 OOM: on failure flatten what is already there and drop this op rather than index NULL */
            else if (!GM_GROWM(s->ops, s->opcap, s->nops + 1, DrawOp, 64)) { gm_surface_flatten(gm_draw_to_surface); return; }
        }
        if (s->nops >= s->opcap || !s->ops) return;   /* flatten did not make room: drop the op */
        ((DrawOp*)s->ops)[s->nops++] = *op;
        gm_surf_ver[gm_draw_to_surface]++;
        return;
    }
    if (!gm_dl_reserve(&gm_dl, 2048)) return;   /* v2.3 OOM: drop the op, never index a NULL list */
    gm_dl.ops[gm_dl.n++] = *op;
}

static inline int cur_blend(void) { return ds.blend; }

/* HUD / GUI drawing in gameplay rooms goes to the bottom screen: gm_emit_op scales every vertex about the
   screen centre by gm_hud_k. Primitives built from a position + two axis vectors fold that scaling into
   the vectors once and push the op directly. */
static inline int hud_fold(float* px, float* py, float* ux, float* uy, float* vx, float* vy) {
    if (!(gm_draw_to_surface < 0 && gm_hud_mode && !gm_cur_world)) return 0;
    float k = gm_hud_k;
    *px = 128.0f + (*px - 128.0f) * k; *py = (float)HUD_CY + (*py - 96.0f) * k;
    *ux *= k; *uy *= k; *vx *= k; *vy *= k;
    return 1;
}
static inline void emit_folded(const DrawOp* op, int hud, int checked) {
    if (!hud) { gm_emit_op(op); return; }
    if (!checked && op_offscreen(op, 4)) return;
    dl_push(&gm_dl_hud, op);
}

/* ------------------------------------------------------------ sprites */
static void sprite_quad_float(TexRef tr, float tsx, float tsy, float lx0, float ly0, float lx1, float ly1, float u0, float v0, float u1, float v1,
                        float x, float y, float xs, float ys, float rot, const int32_t* cols, float alpha) {
    /* corners = P + lx*U + ly*V  (P = screen position of (x,y), U/V = screen images of the local axes) */
    float px, py, ux, uy, vx, vy;
    xform(x, y, &px, &py);
    if (FNZ(rot)) {
        float c, s; gm_sincos_deg(rot, &s, &c);
        xform_vec(xs * c, -xs * s, &ux, &uy);
        xform_vec(ys * s, ys * c, &vx, &vy);
    } else {
        xform_vec(xs, 0.0f, &ux, &uy);
        xform_vec(0.0f, ys, &vx, &vy);
    }
    int hud = hud_fold(&px, &py, &ux, &uy, &vx, &vy), checked = 0;
    DrawOp op;
    if (!FNZ(uy) && !FNZ(vx)) {
        /* axis aligned on screen */
        float xa = px + lx0 * ux, xb = px + lx1 * ux, ya = py + ly0 * vy, yb = py + ly1 * vy;
        if (gm_draw_to_surface >= 0) {
            Surface* sf = &gm_surf[gm_draw_to_surface];
            int32_t ka = FKEY(xa), kb = FKEY(xb), kc = FKEY(ya), kd = FKEY(yb);
            int32_t mnx = ka < kb ? ka : kb, mxx = ka < kb ? kb : ka, mny = kc < kd ? kc : kd, mxy = kc < kd ? kd : kc;
            if (mxx < K_0 || mxy < K_0 || mnx > sf->kw || mny > sf->kh) return;
        } else {
            checked = hud;
            /* early reject (same bounds as op_offscreen) before building the op */
            int32_t ka = FKEY(xa), kb = FKEY(xb), kc = FKEY(ya), kd = FKEY(yb);
            int32_t mnx = ka < kb ? ka : kb, mxx = ka < kb ? kb : ka, mny = kc < kd ? kc : kd, mxy = kc < kd ? kd : kc;
            if (mxx < K_M2 || mxy < K_M2 || mnx > K_W2 || mny > K_H2) return;
        }
        op.v[0].x = xa; op.v[0].y = ya; op.v[1].x = xb; op.v[1].y = ya;
        op.v[2].x = xb; op.v[2].y = yb; op.v[3].x = xa; op.v[3].y = yb;
    } else {
        float ax0 = lx0 * ux, ax1 = lx1 * ux, ay0 = lx0 * uy, ay1 = lx1 * uy;
        float qx0 = px + ly0 * vx, qx1 = px + ly1 * vx, qy0 = py + ly0 * vy, qy1 = py + ly1 * vy;
        op.v[0].x = qx0 + ax0; op.v[0].y = qy0 + ay0;
        op.v[1].x = qx0 + ax1; op.v[1].y = qy0 + ay1;
        op.v[2].x = qx1 + ax1; op.v[2].y = qy1 + ay1;
        op.v[3].x = qx1 + ax0; op.v[3].y = qy1 + ay0;
    }
    op.op = OP_QUAD_TEX; op.blend = (uint8_t)cur_blend(); op.fog = (uint8_t)ds.fog; op.swreq = 0;
    op.tex = tr; op.alpha = alpha; op.fogcol = ds.fog_color;
    float ua = u0 * tsx, ub = u1 * tsx, va = v0 * tsy, vb = v1 * tsy;
    op.v[0].u = ua; op.v[0].v = va; op.v[1].u = ub; op.v[1].v = va;
    op.v[2].u = ub; op.v[2].v = vb; op.v[3].u = ua; op.v[3].v = vb;
    op.col[0] = cols[0]; op.col[1] = cols[1]; op.col[2] = cols[2]; op.col[3] = cols[3];
    emit_folded(&op, hud, checked);
}

/* fixed-point version of sprite_quad_float (same geometry, 16.16 maths) */
static HOT_ARM void sprite_quad_fx(TexRef tr, float tsx, float tsy, float lx0, float ly0, float lx1, float ly1, float u0, float v0, float u1, float v1,
                        float x, float y, float xs, float ys, float rot, const int32_t* cols, float alpha) {
    if (FKEY(alpha) <= 0 && cur_blend() == BLEND_NORMAL) return;
    if (SUPPRESSED()) return;
    if (!(fx_ok(x) && fx_ok(y) && fx_ok(xs) && fx_ok(ys) && fx_ok(lx0) && fx_ok(lx1) && fx_ok(ly0) && fx_ok(ly1) &&
          (gm_draw_to_surface >= 0 || pfx_ok))) {
        sprite_quad_float(tr, tsx, tsy, lx0, ly0, lx1, ly1, u0, v0, u1, v1, x, y, xs, ys, rot, cols, alpha);
        return;
    }
    int32_t X = fx16(x), Y = fx16(y), XS = fx16(xs), YS = fx16(ys);
    int32_t exx, exy, eyx, eyy;                 /* local axes in world space */
    if (FNZ(rot)) {
        extern void gm_sincos_deg_fx(float deg, int32_t* sn, int32_t* cs);   /* v0.8 perf: integer-only */
        int32_t C, S; gm_sincos_deg_fx(rot, &S, &C);
        exx = fxmul(XS, C); exy = -fxmul(XS, S); eyx = fxmul(YS, S); eyy = fxmul(YS, C);
    } else { exx = XS; exy = 0; eyx = 0; eyy = YS; }
    int32_t px, py, ux, uy, vx, vy;
    if (gm_draw_to_surface >= 0) {
        int32_t sc = fx16(gm_surf[gm_draw_to_surface].scale);
        px = fxmul(X, sc); py = fxmul(Y, sc);
        ux = fxmul(exx, sc); uy = fxmul(exy, sc); vx = fxmul(eyx, sc); vy = fxmul(eyy, sc);
    } else if (!gm_proj.rot) {
        px = fxmul(X, pfx00) + pfxtx; py = fxmul(Y, pfx11) + pfxty;
        ux = fxmul(exx, pfx00); uy = fxmul(exy, pfx11); vx = fxmul(eyx, pfx00); vy = fxmul(eyy, pfx11);
    } else {
        px = fxmul(X, pfx00) + fxmul(Y, pfx01) + pfxtx; py = fxmul(X, pfx10) + fxmul(Y, pfx11) + pfxty;
        ux = fxmul(exx, pfx00) + fxmul(exy, pfx01); uy = fxmul(exx, pfx10) + fxmul(exy, pfx11);
        vx = fxmul(eyx, pfx00) + fxmul(eyy, pfx01); vy = fxmul(eyx, pfx10) + fxmul(eyy, pfx11);
    }
    int hud = gm_draw_to_surface < 0 && gm_hud_mode && !gm_cur_world, checked = 0;
    if (hud) {
        int32_t k = fx16(gm_hud_k);
        px = (128 << 16) + fxmul(px - (128 << 16), k); py = fx16(HUD_CY) + fxmul(py - (96 << 16), k);
        ux = fxmul(ux, k); uy = fxmul(uy, k); vx = fxmul(vx, k); vy = fxmul(vy, k);
    }
    int32_t LX0 = fx16(lx0), LX1 = fx16(lx1), LY0 = fx16(ly0), LY1 = fx16(ly1);
    DrawOp op;
    if (!uy && !vx) {
        int32_t xa = px + fxmul(LX0, ux), xb = px + fxmul(LX1, ux), ya = py + fxmul(LY0, vy), yb = py + fxmul(LY1, vy);
        int32_t mnx = xa < xb ? xa : xb, mxx = xa < xb ? xb : xa, mny = ya < yb ? ya : yb, mxy = ya < yb ? yb : ya;
        if (gm_draw_to_surface >= 0) {
            Surface* sf = &gm_surf[gm_draw_to_surface];
            if (mxx < 0 || mxy < 0 || mnx > (sf->w << 16) || mny > (sf->h << 16)) return;
        } else {
            checked = hud;
            if (mxx < (-2 << 16) || mxy < (-2 << 16) || mnx > (258 << 16) || mny > (194 << 16)) return;
        }
        float fxa = unfx16(xa), fxb = unfx16(xb), fya = unfx16(ya), fyb = unfx16(yb);
        op.v[0].x = fxa; op.v[0].y = fya; op.v[1].x = fxb; op.v[1].y = fya;
        op.v[2].x = fxb; op.v[2].y = fyb; op.v[3].x = fxa; op.v[3].y = fyb;
    } else {
        int32_t ax0 = fxmul(LX0, ux), ax1 = fxmul(LX1, ux), ay0 = fxmul(LX0, uy), ay1 = fxmul(LX1, uy);
        int32_t qx0 = px + fxmul(LY0, vx), qx1 = px + fxmul(LY1, vx), qy0 = py + fxmul(LY0, vy), qy1 = py + fxmul(LY1, vy);
        op.v[0].x = unfx16(qx0 + ax0); op.v[0].y = unfx16(qy0 + ay0);
        op.v[1].x = unfx16(qx0 + ax1); op.v[1].y = unfx16(qy0 + ay1);
        op.v[2].x = unfx16(qx1 + ax1); op.v[2].y = unfx16(qy1 + ay1);
        op.v[3].x = unfx16(qx1 + ax0); op.v[3].y = unfx16(qy1 + ay0);
    }
    op.op = OP_QUAD_TEX; op.blend = (uint8_t)cur_blend(); op.fog = (uint8_t)ds.fog; op.swreq = 0;
    op.tex = tr; op.alpha = alpha; op.fogcol = ds.fog_color;
    float ua = FNZ(u0) ? u0 * tsx : 0.0f, ub = u1 * tsx, va = FNZ(v0) ? v0 * tsy : 0.0f, vb = v1 * tsy;
    op.v[0].u = ua; op.v[0].v = va; op.v[1].u = ub; op.v[1].v = va;
    op.v[2].u = ub; op.v[2].v = vb; op.v[3].u = ua; op.v[3].v = vb;
    op.col[0] = cols[0]; op.col[1] = cols[1]; op.col[2] = cols[2]; op.col[3] = cols[3];
    emit_folded(&op, hud, checked);
}

static inline float i2f_u(int v) {   /* exact int -> float for 0 <= v < 2^23 without the soft-float call */
    if (v <= 0) return 0.0f;
    int p = 31 - __builtin_clz((uint32_t)v);
    union { uint32_t u; float f; } r; r.u = ((uint32_t)(p + 127) << 23) | (((uint32_t)v << (23 - p)) & 0x7FFFFFu);
    return r.f;
}
/* v1.5 render: integer variant of sprite_quad_fx for the native-scale sprite fast path (texel scale 1: the local
   rectangle and the texel rectangle are whole numbers: no int->float->fixed round trips; fixed products by whole numbers are exact) */
static HOT_ARM void sprite_quad_i(TexRef tr, int iu0, int iv0, int iu1, int iv1, int xo, int yo,
                        float x, float y, float xs, float ys, float rot, const int32_t* cols, float alpha) {
    if (FKEY(alpha) <= 0 && cur_blend() == BLEND_NORMAL) return;
    if (SUPPRESSED()) return;
    if (!(fx_ok(x) && fx_ok(y) && fx_ok(xs) && fx_ok(ys) && (gm_draw_to_surface >= 0 || pfx_ok))) {
        sprite_quad_float(tr, 1.0f, 1.0f, (float)(iu0 - xo), (float)(iv0 - yo), (float)(iu1 - xo), (float)(iv1 - yo), (float)iu0, (float)iv0, (float)iu1, (float)iv1, x, y, xs, ys, rot, cols, alpha);
        return;
    }
    int32_t X = fx16(x), Y = fx16(y), XS = fx16(xs), YS = fx16(ys);
    int32_t exx, exy, eyx, eyy;                 /* local axes in world space */
    if (FNZ(rot)) {
        extern void gm_sincos_deg_fx(float deg, int32_t* sn, int32_t* cs);   /* v0.8 perf: integer-only */
        int32_t C, S; gm_sincos_deg_fx(rot, &S, &C);
        exx = fxmul(XS, C); exy = -fxmul(XS, S); eyx = fxmul(YS, S); eyy = fxmul(YS, C);
    } else { exx = XS; exy = 0; eyx = 0; eyy = YS; }
    int32_t px, py, ux, uy, vx, vy;
    if (gm_draw_to_surface >= 0) {
        int32_t sc = fx16(gm_surf[gm_draw_to_surface].scale);
        px = fxmul(X, sc); py = fxmul(Y, sc);
        ux = fxmul(exx, sc); uy = fxmul(exy, sc); vx = fxmul(eyx, sc); vy = fxmul(eyy, sc);
    } else if (!gm_proj.rot) {
        px = fxmul(X, pfx00) + pfxtx; py = fxmul(Y, pfx11) + pfxty;
        ux = fxmul(exx, pfx00); uy = fxmul(exy, pfx11); vx = fxmul(eyx, pfx00); vy = fxmul(eyy, pfx11);
    } else {
        px = fxmul(X, pfx00) + fxmul(Y, pfx01) + pfxtx; py = fxmul(X, pfx10) + fxmul(Y, pfx11) + pfxty;
        ux = fxmul(exx, pfx00) + fxmul(exy, pfx01); uy = fxmul(exx, pfx10) + fxmul(exy, pfx11);
        vx = fxmul(eyx, pfx00) + fxmul(eyy, pfx01); vy = fxmul(eyx, pfx10) + fxmul(eyy, pfx11);
    }
    int hud = gm_draw_to_surface < 0 && gm_hud_mode && !gm_cur_world, checked = 0;
    if (hud) {
        int32_t k = fx16(gm_hud_k);
        px = (128 << 16) + fxmul(px - (128 << 16), k); py = fx16(HUD_CY) + fxmul(py - (96 << 16), k);
        ux = fxmul(ux, k); uy = fxmul(uy, k); vx = fxmul(vx, k); vy = fxmul(vy, k);
    }
    int32_t LX0 = iu0 - xo, LX1 = iu1 - xo, LY0 = iv0 - yo, LY1 = iv1 - yo;   /* whole local units: LXn * u = fxmul(LXn << 16, u) exactly */
    DrawOp op;
    if (!uy && !vx) {
        int32_t xa = px + (int32_t)((int64_t)LX0 * ux), xb = px + (int32_t)((int64_t)LX1 * ux), ya = py + (int32_t)((int64_t)LY0 * vy), yb = py + (int32_t)((int64_t)LY1 * vy);
        int32_t mnx = xa < xb ? xa : xb, mxx = xa < xb ? xb : xa, mny = ya < yb ? ya : yb, mxy = ya < yb ? yb : ya;
        if (gm_draw_to_surface >= 0) {
            Surface* sf = &gm_surf[gm_draw_to_surface];
            if (mxx < 0 || mxy < 0 || mnx > (sf->w << 16) || mny > (sf->h << 16)) return;
        } else {
            checked = hud;
            if (mxx < (-2 << 16) || mxy < (-2 << 16) || mnx > (258 << 16) || mny > (194 << 16)) return;
        }
        float fxa = unfx16(xa), fxb = unfx16(xb), fya = unfx16(ya), fyb = unfx16(yb);
        op.v[0].x = fxa; op.v[0].y = fya; op.v[1].x = fxb; op.v[1].y = fya;
        op.v[2].x = fxb; op.v[2].y = fyb; op.v[3].x = fxa; op.v[3].y = fyb;
    } else {
        int32_t ax0 = (int32_t)((int64_t)LX0 * ux), ax1 = (int32_t)((int64_t)LX1 * ux), ay0 = (int32_t)((int64_t)LX0 * uy), ay1 = (int32_t)((int64_t)LX1 * uy);
        int32_t qx0 = px + (int32_t)((int64_t)LY0 * vx), qx1 = px + (int32_t)((int64_t)LY1 * vx), qy0 = py + (int32_t)((int64_t)LY0 * vy), qy1 = py + (int32_t)((int64_t)LY1 * vy);
        op.v[0].x = unfx16(qx0 + ax0); op.v[0].y = unfx16(qy0 + ay0);
        op.v[1].x = unfx16(qx0 + ax1); op.v[1].y = unfx16(qy0 + ay1);
        op.v[2].x = unfx16(qx1 + ax1); op.v[2].y = unfx16(qy1 + ay1);
        op.v[3].x = unfx16(qx1 + ax0); op.v[3].y = unfx16(qy1 + ay0);
    }
    op.op = OP_QUAD_TEX; op.blend = (uint8_t)cur_blend(); op.fog = (uint8_t)ds.fog; op.swreq = 0;
    op.tex = tr; op.alpha = alpha; op.fogcol = ds.fog_color;
    float ua = i2f_u(iu0), ub = i2f_u(iu1), va = i2f_u(iv0), vb = i2f_u(iv1);
    op.v[0].u = ua; op.v[0].v = va; op.v[1].u = ub; op.v[1].v = va;
    op.v[2].u = ub; op.v[2].v = vb; op.v[3].u = ua; op.v[3].v = vb;
    op.col[0] = cols[0]; op.col[1] = cols[1]; op.col[2] = cols[2]; op.col[3] = cols[3];
    emit_folded(&op, hud, checked);
}

static void sprite_quad(TexRef tr, float tsx, float tsy, float lx0, float ly0, float lx1, float ly1, float u0, float v0, float u1, float v1,
                        float x, float y, float xs, float ys, float rot, const int32_t* cols, float alpha) {
#if defined(HM_PHASEPROF) && HM_PHASEPROF == 4
    uint32_t __t = gm_prof_now();
#endif
    sprite_quad_fx(tr, tsx, tsy, lx0, ly0, lx1, ly1, u0, v0, u1, v1, x, y, xs, ys, rot, cols, alpha);
#if defined(HM_PHASEPROF) && HM_PHASEPROF == 4
    gm_prof_fn("__sprite_quad", gm_prof_now() - __t);
#endif
}
extern int gm_dynspr_info(int id, int* w, int* h, float* scale);
/* texel scale of a sprite draw: the native copy, or the prefiltered mip (menus / GUI / pause: 0.53 x 0.71) when the
   sprite is shown so small that the native texture would be minified (nearest sampling would drop pixels) */
static inline void spr_tex_scale(const PakSprite* sp, TexRef* tr, float xs, float ys, float* tsx, float* tsy) {
    float ts = sp->tscale_q * (1.0f / 128.0f);
    *tsx = *tsy = ts;
    if (!sp->mip_qx) return;
    float kx, ky;
    if (gm_draw_to_surface >= 0) { kx = ky = gm_surf[gm_draw_to_surface].scale; }
    else { kx = proj_sx; ky = proj_sy; }
    kx *= fabsf(xs); ky *= fabsf(ys);           /* screen px per sprite px */
    float mx = sp->mip_qx * (1.0f / 128.0f), my = sp->mip_qy * (1.0f / 128.0f);
    /* use the mip when it is closer to 1:1 sampling than the native copy (geometric midpoint, x axis) */
    if (kx < ts * 0.9f && kx * kx < ts * mx) { tr->pad = 1; *tsx = mx; *tsy = my; }
}
/* trim the sprite-space rectangle [u0,u1]x[v0,v1] to the frame's non-transparent texel bbox (DS fill-rate);
   returns 0 when nothing visible remains */
static float inv_q[256];
static inline int trim_to_bbox(const PakFrame* fr, int qx, int qy, float* u0, float* v0, float* u1, float* v1) {
    if (!fr) return 1;
    if (fr->bx1 < fr->bx0 || fr->by1 < fr->by0) return 0;
    if (!inv_q[1]) for (int q = 1; q < 256; q++) inv_q[q] = 128.0f / (float)q;
    if (qx <= 0 || qy <= 0) return 1;
    float ix = inv_q[qx], iy = inv_q[qy];
    float bu0 = (float)fr->bx0 * ix, bu1 = (float)(fr->bx1 + 1) * ix, bv0 = (float)fr->by0 * iy, bv1 = (float)(fr->by1 + 1) * iy;
    if (FKEY(*u0) < FKEY(bu0)) *u0 = bu0; if (FKEY(*u1) > FKEY(bu1)) *u1 = bu1;
    if (FKEY(*v0) < FKEY(bv0)) *v0 = bv0; if (FKEY(*v1) > FKEY(bv1)) *v1 = bv1;
    return FKEY(*u1) > FKEY(*u0) && FKEY(*v1) > FKEY(*v0);
}
static void gm_draw_sprite_general_(int spr, int img, float x, float y, float xs, float ys, float rot, int32_t col, float alpha);
void gm_draw_sprite_general(int spr, int img, float x, float y, float xs, float ys, float rot, int32_t col, float alpha) {
    RZ0();
    gm_draw_sprite_general_(spr, img, x, y, xs, ys, rot, col, alpha);
    if (gm_hud_mode && !gm_cur_world) RZ1(2); else RZ1(0);
}
#ifndef __NDS__
int plat_hud_skip_next(void) { return 0; }
static uint32_t spr_calls[GM_NUM_SPRITES > 0 ? GM_NUM_SPRITES : 1];   /* v1.5 render: PC-only call statistics (HM_SPRSTAT=1) */
void gm_sprstat_dump(void) {
    static int on = -1; if (on < 0) on = getenv("HM_SPRSTAT") != NULL;
    if (!on) return;
    int idx[GM_NUM_SPRITES], n = 0;
    for (int k = 0; k < GM_NUM_SPRITES; k++) if (spr_calls[k]) idx[n++] = k;
    for (int a = 1; a < n; a++) { int t = idx[a], b = a; while (b > 0 && spr_calls[idx[b - 1]] < spr_calls[t]) { idx[b] = idx[b - 1]; b--; } idx[b] = t; }
    fprintf(stderr, "SPR:"); for (int k = 0; k < n && k < 24; k++) fprintf(stderr, " %s=%u", gm_sprite_names[idx[k]], spr_calls[idx[k]]);
    fprintf(stderr, "\n");
    memset(spr_calls, 0, sizeof spr_calls);
}
#endif
static void gm_draw_sprite_general_(int spr, int img, float x, float y, float xs, float ys, float rot, int32_t col, float alpha) {
    if (SUPPRESSED()) return;
#ifndef __NDS__
    if (spr >= 0 && spr < GM_NUM_SPRITES) spr_calls[spr]++;
#endif
    if (!spr_exists(spr)) {
        int w, h; float sc;
        if (!gm_dynspr_info(spr, &w, &h, &sc)) return;
        TexRef tr = { TEX_DYNSPR, 0, (int16_t)spr, 0 };
        int32_t cols[4] = { col, col, col, col };
        { extern float gm_capture_scale;
          if (w == SCR_W && h == SCR_H && sc == gm_capture_scale && gm_draw_to_surface < 0 && !gm_hud_mode) {
              /* the pause screenshot (screen_save + sprite_add): objPause scales it for a PC window
                 (lowres = 0.444); show it exactly over the DS screen so the frozen frame does not jump */
              if (SUPPRESSED()) return;
              /* v0.5: TEX_CAPTURE = "the frozen last gameplay frame" (display list + floor BG + backdrop),
                 re-presented by the platform layer: always the current room, no 128KB screenshot texture */
              DrawOp op; memset(&op, 0, sizeof op);
              op.op = OP_QUAD_TEX; op.tex = tr; op.tex.kind = TEX_CAPTURE; op.alpha = alpha; op.blend = (uint8_t)cur_blend();
              float vx[4] = { 0, SCR_W, SCR_W, 0 }, vy[4] = { 0, 0, SCR_H, SCR_H };
              for (int i = 0; i < 4; i++) { op.v[i].x = vx[i]; op.v[i].y = vy[i]; op.v[i].u = vx[i]; op.v[i].v = vy[i]; op.col[i] = col; }
              gm_emit_op(&op);
              gm_capture_drawn = 1;
              return;
          } }
        sprite_quad(tr, sc, sc, 0, 0, w / sc, h / sc, 0, 0, w / sc, h / sc, x, y, xs, ys, rot, cols, alpha);
        return;
    }
    const PakSprite* sp = &pak_sprites[spr];
    if (sp->nframes <= 0) return;
    img %= sp->nframes; if (img < 0) img += sp->nframes;
    TexRef tr = { TEX_SPRITE, 0, (int16_t)spr, (int16_t)img };
    int32_t cols[4] = { col, col, col, col };
    /* v0.8 perf: integer fast path for the common case (native texel scale, no mip: unscaled or magnified world
       drawing): the bbox trim is exact in integers; same result as spr_tex_scale + trim_to_bbox below */
#ifndef HM_NO_SPRFAST
    if (sp->tscale_q == 128 && (!sp->mip_qx || (gm_draw_to_surface < 0 && FBITS(proj_sx) == 0x3F800000u &&
        (FBITS(xs) & 0x7FFFFFFFu) >= 0x3F800000u))) {
        const PakFrame* fr = spr_frame(spr, img);
        int iu0 = 0, iv0 = 0, iu1 = sp->w, iv1 = sp->h;
        if (fr) {
            if (fr->bx1 < fr->bx0 || fr->by1 < fr->by0) return;
            if (fr->bx0 > iu0) iu0 = fr->bx0; if (fr->bx1 + 1 < iu1) iu1 = fr->bx1 + 1;
            if (fr->by0 > iv0) iv0 = fr->by0; if (fr->by1 + 1 < iv1) iv1 = fr->by1 + 1;
            if (iu1 <= iu0 || iv1 <= iv0) return;
        }
        sprite_quad_i(tr, iu0, iv0, iu1, iv1, sp->xo, sp->yo, x, y, xs, ys, rot, cols, alpha);
        return;
    }
#endif
    float tsx, tsy; spr_tex_scale(sp, &tr, xs, ys, &tsx, &tsy);
    float u0 = 0, v0 = 0, u1 = (float)sp->w, v1 = (float)sp->h;
    if (!trim_to_bbox(spr_frame_mip(spr, img, tr.pad), tr.pad ? sp->mip_qx : sp->tscale_q, tr.pad ? sp->mip_qy : sp->tscale_q, &u0, &v0, &u1, &v1)) return;
    float xo = (float)sp->xo, yo = (float)sp->yo;
    sprite_quad(tr, tsx, tsy, u0 - xo, v0 - yo, u1 - xo, v1 - yo, u0, v0, u1, v1, x, y, xs, ys, rot, cols, alpha);
}

/* v0.7 quickfix: chapter title / loading screen (objLevelTitle: skyline + palms over a purple/teal gradient) is
   almost black on the dim DSi LCD. While objLevelTitle exists: black-blended silhouettes (objHouse, sprPalmTrees)
   -> dark indigo, the normal-blend gradient rectangle brightened with a dark purple floor (still brighter than the
   silhouettes, letterbox bars / outlines stay black; gradient x2 + rgb(56,28,72)), the subtractive vignette halved. Same look, readable. */
static int chapter_lift;
#define CH_SIL 0x200C16                     /* BGR: rgb(22,12,32) silhouettes */
static int32_t chapter_grad(int32_t c) {
    int r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255;
    r = r * 2 + 56; g = g * 2 + 28; b = b * 2 + 72;
    if (r > 255) r = 255; if (g > 255) g = 255; if (b > 255) b = 255;
    return r | (g << 8) | (b << 16);
}
void F_draw_sprite_ext(gmreal spr, gmreal img, gmreal x, gmreal y, gmreal xs, gmreal ys, gmreal rot, gmreal col, gmreal alpha) {
    int s = (int)spr;
    if (s < 0) return;          /* dynamic sprites (pause screenshot) are handled by gm_draw_sprite_general */
    if (chapter_lift && (int32_t)col == 0 && gm_draw_to_surface < 0 && ds.blend == BLEND_NORMAL) col = CH_SIL;
    int im = gm_ifloor(img);
    gm_draw_sprite_general(s, im, x, y, xs, ys, rot, (int32_t)col, alpha);
}

void F_draw_sprite(Inst* self, gmreal spr, gmreal img, gmreal x, gmreal y) {
    int s = (int)spr;
    int im = img < 0 ? gm_ifloor(self->image_index) : gm_ifloor(img);
    gm_draw_sprite_general(s, im, x, y, 1, 1, 0, 0xFFFFFF, ds.alpha);
}

void gm_draw_sprite_part_general(int spr, int img, float left, float top, float w, float h, float x, float y,
                                 float xs, float ys, float rot, int32_t c1, int32_t c2, int32_t c3, int32_t c4, float alpha) {
    if (SUPPRESSED() || !spr_exists(spr)) return;
    const PakSprite* sp = &pak_sprites[spr];
    if (sp->nframes <= 0) return;
    img %= sp->nframes; if (img < 0) img += sp->nframes;
    if (left < 0) { w += left; x -= left * xs; left = 0; }
    if (top < 0) { h += top; y -= top * ys; top = 0; }
    if (left + w > sp->w) w = sp->w - left;
    if (top + h > sp->h) h = sp->h - top;
    if (w <= 0 || h <= 0) return;
    TexRef tr = { TEX_SPRITE, 0, (int16_t)spr, (int16_t)img };
    int32_t cols[4] = { c1, c2, c3, c4 };
    float tsx, tsy; spr_tex_scale(sp, &tr, xs, ys, &tsx, &tsy);
    float u0 = left, v0 = top, u1 = left + w, v1 = top + h;
    if (!trim_to_bbox(spr_frame_mip(spr, img, tr.pad), tr.pad ? sp->mip_qx : sp->tscale_q, tr.pad ? sp->mip_qy : sp->tscale_q, &u0, &v0, &u1, &v1)) return;
    sprite_quad(tr, tsx, tsy, u0 - left, v0 - top, u1 - left, v1 - top, u0, v0, u1, v1, x, y, xs, ys, rot, cols, alpha);
}

void gm_draw_sprite_tiled(int spr, int img, float x, float y, float xs, float ys, int32_t col, float alpha) {
    if (SUPPRESSED()) return;
    if (!spr_exists(spr)) return;
    const PakSprite* sp = &pak_sprites[spr];
    float w = sp->w * xs, h = sp->h * ys;
    if (w <= 0.5f || h <= 0.5f) return;
    /* cover the current projection area */
    float ex = (SCR_W * 0.5f) / proj_sx, ey = (SCR_H * 0.5f) / proj_sy;
    if (gm_proj.rot) { float e = ex > ey ? ex : ey; ex = ey = e * 1.42f; }
    float vx0 = gm_proj.cx - ex - 8, vx1 = gm_proj.cx + ex + 8;
    float vy0 = gm_proj.cy - ey - 8, vy1 = gm_proj.cy + ey + 8;
    if (gm_draw_to_surface >= 0) { vx0 = 0; vy0 = 0; vx1 = gm_surf[gm_draw_to_surface].w / gm_surf[gm_draw_to_surface].scale; vy1 = gm_surf[gm_draw_to_surface].h / gm_surf[gm_draw_to_surface].scale; }
    float sx = x - sp->xo * xs; float sy = y - sp->yo * ys;
    float ox = fmodf(sx - vx0, w); if (ox > 0) ox -= w;
    float oy = fmodf(sy - vy0, h); if (oy > 0) oy -= h;
    int n = 0;
    for (float yy = vy0 + oy; yy < vy1 && n < 400; yy += h)
        for (float xx = vx0 + ox; xx < vx1 && n < 400; xx += w, n++)
            gm_draw_sprite_general(spr, img, xx + sp->xo * xs, yy + sp->yo * ys, xs, ys, 0, col, alpha);
}

/* ------------------------------------------------------------ primitives */
void F_draw_set_color(gmreal c) { ds.color = (int32_t)c & 0xFFFFFF; }
void F_draw_set_alpha(gmreal a) { ds.alpha = a < 0 ? 0 : (a > 1 ? 1 : a); }
void F_draw_set_blend_mode(gmreal m) {
    int b = (int)m;
    ds.blend = (b == 1) ? BLEND_ADD : (b == 2) ? BLEND_MAX : (b == 3) ? BLEND_SUB : BLEND_NORMAL;
}

static void draw_quad_color_(const float* xy, const int32_t* cols, float alpha);
void gm_draw_quad_color(const float* xy, const int32_t* cols, float alpha) {
    RZ0(); draw_quad_color_(xy, cols, alpha); RZ1(8);
}
static void draw_quad_color_(const float* xy, const int32_t* cols, float alpha) {
    if (SUPPRESSED()) return;
    DrawOp op; memset(&op, 0, sizeof op);
    op.op = OP_QUAD_COL; op.alpha = alpha; op.blend = (uint8_t)ds.blend;
    for (int i = 0; i < 4; i++) { xform(xy[i * 2], xy[i * 2 + 1], &op.v[i].x, &op.v[i].y); op.col[i] = cols[i]; }
    gm_emit_op(&op);
}

void gm_draw_tri_color(float x1, float y1, float x2, float y2, float x3, float y3, int32_t c1, int32_t c2, int32_t c3, float alpha) {
    if (SUPPRESSED()) return;
    DrawOp op; memset(&op, 0, sizeof op);
    op.op = OP_TRI_COL; op.alpha = alpha; op.blend = (uint8_t)ds.blend;
    xform(x1, y1, &op.v[0].x, &op.v[0].y); xform(x2, y2, &op.v[1].x, &op.v[1].y); xform(x3, y3, &op.v[2].x, &op.v[2].y);
    op.col[0] = c1; op.col[1] = c2; op.col[2] = c3;
    gm_emit_op(&op);
}

static void rect_col(float x1, float y1, float x2, float y2, int32_t c1, int32_t c2, int32_t c3, int32_t c4, int outline) {
    if (x1 > x2) { float t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { float t = y1; y1 = y2; y2 = t; }
    if (!outline) {
        float xy[8] = { x1, y1, x2 + 1, y1, x2 + 1, y2 + 1, x1, y2 + 1 };
        int32_t c[4] = { c1, c2, c3, c4 };
        gm_draw_quad_color(xy, c, ds.alpha);
    } else {
        float t = 1.0f / cur_scale(); if (t < 1) t = 1;
        float a[8] = { x1, y1, x2 + 1, y1, x2 + 1, y1 + t, x1, y1 + t };
        float b[8] = { x1, y2 + 1 - t, x2 + 1, y2 + 1 - t, x2 + 1, y2 + 1, x1, y2 + 1 };
        float c[8] = { x1, y1, x1 + t, y1, x1 + t, y2 + 1, x1, y2 + 1 };
        float d[8] = { x2 + 1 - t, y1, x2 + 1, y1, x2 + 1, y2 + 1, x2 + 1 - t, y2 + 1 };
        int32_t ca[4] = { c1, c2, c2, c1 }, cb[4] = { c4, c3, c3, c4 }, cc[4] = { c1, c1, c4, c4 }, cd[4] = { c2, c2, c3, c3 };
        gm_draw_quad_color(a, ca, ds.alpha); gm_draw_quad_color(b, cb, ds.alpha);
        gm_draw_quad_color(c, cc, ds.alpha); gm_draw_quad_color(d, cd, ds.alpha);
    }
}

void F_draw_rectangle(gmreal x1, gmreal y1, gmreal x2, gmreal y2, gmreal outline) {
    rect_col(x1, y1, x2, y2, ds.color, ds.color, ds.color, ds.color, outline > 0.5f);
}
void F_draw_rectangle_color(gmreal x1, gmreal y1, gmreal x2, gmreal y2, gmreal c1, gmreal c2, gmreal c3, gmreal c4, gmreal outline) {
    if (chapter_lift && ds.blend == BLEND_NORMAL && gm_draw_to_surface < 0) {
        rect_col(x1, y1, x2, y2, chapter_grad((int32_t)c1), chapter_grad((int32_t)c2), chapter_grad((int32_t)c3), chapter_grad((int32_t)c4), outline > 0.5f);
        return;
    }
    rect_col(x1, y1, x2, y2, (int32_t)c1, (int32_t)c2, (int32_t)c3, (int32_t)c4, outline > 0.5f);
}

#define CIRCLE_SEG 24
static void draw_circle_color_(gmreal x, gmreal y, gmreal r, gmreal c1, gmreal c2, gmreal outline);
void F_draw_circle_color(gmreal x, gmreal y, gmreal r, gmreal c1, gmreal c2, gmreal outline) {
    RZ0(); draw_circle_color_(x, y, r, c1, c2, outline); RZ1(6);
}
static void draw_circle_color_(gmreal x, gmreal y, gmreal r, gmreal c1, gmreal c2, gmreal outline) {
    if (SUPPRESSED()) return;
#ifdef __NDS__
    /* v0.8 perf: additive glow discs around player/enemies in gameplay world drawing are dropped by plat_nds
       present_op anyway (TEX_RADIAL + BLEND_ADD + gm_hud_mode): skip building them (4 float xforms + op copy each) */
    if (ds.blend == BLEND_ADD && gm_hud_mode && gm_cur_world && gm_draw_to_surface < 0 && !gm_underfloor && FKEY(outline) <= FKEY(0.5f)) return;
#endif
    /* subtractive vignettes are drawn as a radial gradient texture (DS-friendly) */
    if (!(outline > 0.5f)) {
        if (r <= 0) return;
        DrawOp op; memset(&op, 0, sizeof op);
        op.op = OP_QUAD_TEX; op.tex.kind = TEX_RADIAL; op.alpha = ds.alpha; op.blend = (uint8_t)ds.blend;
        float xs[4] = { x - r, x + r, x + r, x - r }, ys[4] = { y - r, y - r, y + r, y + r };
        float us[4] = { 0, 64, 64, 0 }, vs[4] = { 0, 0, 64, 64 };
        for (int i = 0; i < 4; i++) { xform(xs[i], ys[i], &op.v[i].x, &op.v[i].y); op.v[i].u = us[i]; op.v[i].v = vs[i]; }
        op.col[0] = (int32_t)c1; op.col[1] = (int32_t)c2;   /* center, edge */
        if (chapter_lift && ds.blend == BLEND_SUB) op.col[1] = ((int32_t)c2 >> 1) & 0x7F7F7F;   /* v0.7 quickfix */
        gm_emit_op(&op);
        return;
    }
    for (int i = 0; i < CIRCLE_SEG; i++) {
        float a0 = i * 6.2831853f / CIRCLE_SEG, a1 = (i + 1) * 6.2831853f / CIRCLE_SEG;
        float x0 = x + r * cosf(a0), y0 = y + r * sinf(a0), xx1 = x + r * cosf(a1), yy1 = y + r * sinf(a1);
        if (outline > 0.5f) gm_draw_line(x0, y0, xx1, yy1, 1, (int32_t)c2, (int32_t)c2);
        else gm_draw_tri_color(x, y, x0, y0, xx1, yy1, (int32_t)c1, (int32_t)c2, (int32_t)c2, ds.alpha);
    }
}
void F_draw_circle(gmreal x, gmreal y, gmreal r, gmreal outline) { F_draw_circle_color(x, y, r, ds.color, ds.color, outline); }

void gm_draw_line(float x1, float y1, float x2, float y2, float w, int32_t c1, int32_t c2) {
    if (SUPPRESSED()) return;
    float dx = x2 - x1, dy = y2 - y1;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.0001f) return;
    float minw = 1.0f / cur_scale();
    if (w < minw) w = minw;
    float nx = -dy / len * w * 0.5f, ny = dx / len * w * 0.5f;
    float xy[8] = { x1 + nx, y1 + ny, x2 + nx, y2 + ny, x2 - nx, y2 - ny, x1 - nx, y1 - ny };
    int32_t c[4] = { c1, c2, c2, c1 };
    gm_draw_quad_color(xy, c, ds.alpha);
}

void gm_draw_clear(int32_t col, float alpha) {
    if (gm_draw_to_surface >= 0) {
        Surface* s = &gm_surf[gm_draw_to_surface];
        if (!s->exists) return;
        s->clear_pending = 1; s->clear_col = col; s->clear_alpha = alpha; s->nops = 0;
        gm_surf_ver[gm_draw_to_surface]++;
        { int i = gm_draw_to_surface;
          if (surf_last_clear[i] + 1 == gm_frame) { if (surf_streak[i] < 255) surf_streak[i]++; }
          else if (surf_last_clear[i] != gm_frame) surf_streak[i] = 0;
          surf_last_clear[i] = gm_frame;
          surf_elide[i] = !gm_draw_enabled && surf_streak[i] >= 4 && !(alpha > 0.0f); gm_draw_elide = surf_elide[i]; }
        return;
    }
    if (gm_draw_suppress) return;
    DrawOp op; memset(&op, 0, sizeof op);
    op.op = OP_CLEAR; op.col[0] = col; op.alpha = alpha;
    gm_dl.n = 0;     /* everything before is overwritten */
    gm_emit_op(&op);
}

/* ------------------------------------------------------------ text */
static const PakFont* cur_font(void) {
    if (ds.font < 0 || ds.font >= (int)pak_hdr.nfonts) return pak_hdr.nfonts ? &pak_fonts[0] : NULL;
    return &pak_fonts[ds.font];
}
extern PakGlyph* font_glyphs(int f);

/* per-font glyph cache indexed by byte value, with float metrics (int->float conversions are soft-float calls) */
typedef struct { float u0, u1, v0, v1, off, w, h, shift; int8_t kind; int16_t ishift; } GlyphF;   /* kind: 0 missing, 1 glyph, 2 drawable glyph */
static GlyphF* gcache[64];
static GlyphF* font_cache(int f) {
    if (f < 0 || f >= 64) return NULL;
    if (gcache[f]) return gcache[f];
    const PakFont* pf = &pak_fonts[f];
    PakGlyph* g = font_glyphs(f);
    if (!g) return NULL;
    GlyphF* c = (GlyphF*)calloc(256, sizeof(GlyphF));
    if (!c) return NULL;
    float ts = pf->tscale_q / 128.0f;
    for (int k = 0; k < pf->nglyph; k++) {
        int ch = g[k].ch; if (ch < 0 || ch > 255) continue;
        GlyphF* e = &c[ch];
        e->u0 = g[k].x * ts; e->u1 = (g[k].x + g[k].w) * ts; e->v0 = g[k].y * ts; e->v1 = (g[k].y + g[k].h) * ts;
        e->off = (float)g[k].offset; e->w = (float)g[k].w; e->h = (float)g[k].h; e->shift = (float)g[k].shift; e->ishift = (int16_t)g[k].shift;
        e->kind = (g[k].w > 0 && g[k].h > 0) ? 2 : 1;
    }
    gcache[f] = c;
    return c;
}
/* glyph rectangles in the mip atlas (integer texel edges, as laid out by mkpak's box downscale) */
typedef struct { int16_t u0, u1, v0, v1; } GlyphM;
static GlyphM* gmcache[64];
static GlyphM* font_cache_mip(int f) {
    if (f < 0 || f >= 64 || !pak_fonts[f].mip_off) return NULL;
    if (gmcache[f]) return gmcache[f];
    const PakFont* pf = &pak_fonts[f];
    PakGlyph* g = font_glyphs(f);
    if (!g) return NULL;
    GlyphM* c = (GlyphM*)calloc(256, sizeof(GlyphM));
    if (!c) return NULL;
    for (int k = 0; k < pf->nglyph; k++) {
        int ch = g[k].ch; if (ch < 0 || ch > 255) continue;
        c[ch].u0 = (int16_t)((g[k].x * pf->mip_qx + 64) >> 7); c[ch].u1 = (int16_t)(((g[k].x + g[k].w) * pf->mip_qx + 64) >> 7);
        c[ch].v0 = (int16_t)((g[k].y * pf->mip_qy + 64) >> 7); c[ch].v1 = (int16_t)(((g[k].y + g[k].h) * pf->mip_qy + 64) >> 7);
    }
    gmcache[f] = c;
    return c;
}
/* v0.7: glyph rectangles in the native atlas (tscale_q 128: glyph table coordinates) */
static GlyphM* gncache[64];
static GlyphM* font_cache_nat(int f) {
    if (f < 0 || f >= 64) return NULL;
    if (gncache[f]) return gncache[f];
    const PakFont* pf = &pak_fonts[f];
    PakGlyph* g = font_glyphs(f);
    if (!g) return NULL;
    GlyphM* c = (GlyphM*)calloc(256, sizeof(GlyphM));
    if (!c) return NULL;
    for (int k = 0; k < pf->nglyph; k++) {
        int ch = g[k].ch; if (ch < 0 || ch > 255) continue;
        c[ch].u0 = (int16_t)((g[k].x * pf->tscale_q + 64) >> 7); c[ch].u1 = (int16_t)(((g[k].x + g[k].w) * pf->tscale_q + 64) >> 7);
        c[ch].v0 = (int16_t)((g[k].y * pf->tscale_q + 64) >> 7); c[ch].v1 = (int16_t)(((g[k].y + g[k].h) * pf->tscale_q + 64) >> 7);
    }
    gncache[f] = c;
    return c;
}
static const PakGlyph* glyph(int f, int ch) {
    const PakFont* pf = &pak_fonts[f];
    PakGlyph* g = font_glyphs(f);
    if (!g) return NULL;
    /* glyph table sorted by char */
    int lo = 0, hi = pf->nglyph - 1;
    while (lo <= hi) { int m = (lo + hi) >> 1; if (g[m].ch == ch) return &g[m]; if (g[m].ch < ch) lo = m + 1; else hi = m - 1; }
    return NULL;
}

static float line_height(int f) {
    GlyphF* c = font_cache(f);
    if (c && c['M'].kind) return c['M'].h;
    return (float)pak_fonts[f].size;
}

static float line_width(int f, const char* s, int n) {
    GlyphF* c = font_cache(f);
    if (!c) return 0;
    /* v1.5 render: integer accumulation (glyph advances are whole pixels); the spaces of glyph-less fonts add size*0.4 */
    float sp = pak_fonts[f].size * 0.4f;
    int wi = 0, nsp = 0;
    for (int i = 0; i < n; i++) {
        const GlyphF* e = &c[(uint8_t)s[i]];
        if (e->kind) wi += e->ishift; else if (s[i] == ' ') nsp++;
    }
    float w = (float)wi;
    if (nsp) w += (float)nsp * sp;
    return w;
}

/* split by '#' (GM 1.4 newline, unless escaped "\#") and '\n' */
static int next_line(const char* s, int* len) {
    int i = 0;
    while (s[i]) {
        if (s[i] == '\n' || s[i] == '\r') { *len = i; return i + 1 + ((s[i] == '\r' && s[i + 1] == '\n') ? 1 : 0); }
        if (s[i] == '#' && !(i > 0 && s[i - 1] == '\\')) { *len = i; return i + 1; }
        i++;
    }
    *len = i; return i;
}

/* v0.7: in the stretched GUI projection text is drawn with uniform whole-pixel glyphs (gm_draw_text_), i.e.
   wider than the stretched layout: string_width reports the width the text really takes there, so GML that
   places text pieces side by side (credits letters, "HIGHSCORE: " + value, boxes behind the HUD score) matches */
int gm_ds_top;   /* v0.8 bugfix: inside ds_top_begin/end (stretched screen-space overlay on the top screen) */
static float text_xcomp_(int f, float sx, float sy);
static float text_xcomp(int f) {
    if (gm_draw_to_surface < 0 && gm_cur_world && !gm_ds_top) return 1.0f;
    float sx = proj_sx, sy = proj_sy;
    if (!(sx > 0.01f && sy > 0.01f)) return 1.0f;
    /* v1.5 render: pure function of (font, sx, sy) called several times per HUD text draw: 4-entry memo */
    static struct { int f; uint32_t bx, by; float r; } memo[4]; static int mn;
    for (int k = 0; k < 4; k++) if (memo[k].f == f + 1 && memo[k].bx == FBITS(sx) && memo[k].by == FBITS(sy)) return memo[k].r;
    float r = text_xcomp_(f, sx, sy);
    memo[mn & 3].f = f + 1; memo[mn & 3].bx = FBITS(sx); memo[mn & 3].by = FBITS(sy); memo[mn & 3].r = r; mn++;
    return r;
}
static float text_xcomp_(int f, float sx, float sy) {
    float d = sx - sy; if (d < 0) d = -d;
    if (d < 0.02f * sy) return 1.0f;
    const PakFont* pf = &pak_fonts[f];
    if (!pf->mip_off) return 1.0f;
    float my = pf->mip_qy * (1.0f / 128.0f), best = 1e9f, g = sy;
    for (int a = 1; a >= 0; a--) {
        float sc = a ? my : 1.0f;
        if (!a && my >= 0.999f) continue;
        for (int n = 1; n <= 4; n++) {
            float gg = sc * (float)n, r = gg > sy ? gg / sy : sy / gg;
            if (a && n == 1 && sy < gg) r = 1.0f;
            if (r < best - 0.01f) { best = r; g = gg; }
        }
    }
    if (best > 1.6f) return 1.0f;
    return g / sx;
}
float gm_string_width(const char* s) {
    const PakFont* pf = cur_font(); if (!pf) return 0;
    int f = (int)(pf - pak_fonts);
    float mw = 0;
    while (*s) {
        int len; int adv = next_line(s, &len);
        float w = line_width(f, s, len); if (w > mw) mw = w;
        s += adv; if (adv == 0) break;
    }
    return mw * text_xcomp(f);
}
float gm_string_height(const char* s) {
    const PakFont* pf = cur_font(); if (!pf) return 0;
    int f = (int)(pf - pak_fonts);
    int lines = 1;
    while (*s) { int len; int adv = next_line(s, &len); s += adv; if (*s || (adv > len)) { if (adv > len) lines++; } if (adv == 0) break; }
    if (lines > 1 && s[-1] != '#' && s[-1] != '\n') { }
    return lines * line_height(f);
}

static inline float lw_max_guess(const char* s) { int n = 0; while (s[n] && n < 255) n++; return (float)(n * 64); }
static void gm_draw_text_(float x, float y, const char* s, float xs, float ys, float angle,
                  int32_t c1, int32_t c2, int32_t c3, int32_t c4, float alpha);
void gm_draw_port_credit(float cx, float cy, float scale, float alpha) {
    if (!GM_DRAWING() || alpha <= 0.01f) return;
    if (alpha > 1.0f) alpha = 1.0f;
    int of = ds.font, oh = ds.halign, ov = ds.valign;
    ds.font = 8; /* FNT_fntDescription (supports upper + lowercase) */
    ds.halign = 1;
    ds.valign = 1;
    const char* msg = "Port made by the holy torch";
    gm_draw_text(cx + 1.0f, cy + 1.0f, msg, scale, scale, 0.0f, 0, 0, 0, 0, alpha);
    gm_draw_text(cx, cy, msg, scale, scale, 0.0f, 0xFFFFFF, 0xFFFFFF, 0xFFFFFF, 0xFFFFFF, alpha);
    ds.font = of; ds.halign = oh; ds.valign = ov;
}

void gm_draw_text(float x, float y, const char* s, float xs, float ys, float angle,
                  int32_t c1, int32_t c2, int32_t c3, int32_t c4, float alpha) {
#if defined(HM_PHASEPROF) && HM_PHASEPROF == 4
    uint32_t __t = gm_prof_now();
#endif
    RZ0();
    if (gm_draw_to_surface < 0 && gm_hud_mode && !gm_cur_world && !SUPPRESSED()) {
        /* v1.5 render: bottom-screen HUD text is laid out the same every frame (score, ammo, combo, dialogue):
           remember the emitted ops of the last few strings and replay them instead of redoing the layout */
        enum { TC_N = 6, TC_OPS = 32, TC_STR = 64 };
        typedef struct { float x, y, xs, ys, angle, alpha, k; int32_t c[4], fogcol; const void* pf; uint8_t hal, val, blend, fog; int n; char s[TC_STR]; DrawOp ops[TC_OPS]; } TC;
        static TC tc[TC_N]; static int tc_next, tc_gen_seen = -1;
        extern int gm_hud_text_gen; /* bumped when fonts / room change */
        if (tc_gen_seen != gm_hud_text_gen) { for (int i = 0; i < TC_N; i++) tc[i].n = 0; tc_gen_seen = gm_hud_text_gen; }
        const PakFont* pf0 = cur_font(); size_t sl = strlen(s);
        if (pf0 && sl < TC_STR) {
            for (int i = 0; i < TC_N; i++) {
                TC* e = &tc[i];
                if (e->n && e->pf == pf0 && e->x == x && e->y == y && e->xs == xs && e->ys == ys && e->angle == angle && e->alpha == alpha && e->k == gm_hud_k &&
                    e->c[0] == c1 && e->c[1] == c2 && e->c[2] == c3 && e->c[3] == c4 && e->hal == (uint8_t)ds.halign && e->val == (uint8_t)ds.valign &&
                    e->blend == (uint8_t)ds.blend && e->fog == (uint8_t)ds.fog && e->fogcol == ds.fog_color && !strcmp(e->s, s)) {
                    for (int k = 0; k < e->n; k++) dl_push(&gm_dl_hud, &e->ops[k]);
                    RZ1(4); return;
                }
            }
            int n0 = gm_dl_hud.n;
            gm_draw_text_(x, y, s, xs, ys, angle, c1, c2, c3, c4, alpha);
            int nn = gm_dl_hud.n - n0;
            if (nn > 0 && nn <= TC_OPS && gm_dl_hud.n >= n0) {
                TC* e = &tc[tc_next]; tc_next = (tc_next + 1) % TC_N;
                e->pf = pf0; e->x = x; e->y = y; e->xs = xs; e->ys = ys; e->angle = angle; e->alpha = alpha; e->k = gm_hud_k;
                e->c[0] = c1; e->c[1] = c2; e->c[2] = c3; e->c[3] = c4; e->hal = (uint8_t)ds.halign; e->val = (uint8_t)ds.valign;
                e->blend = (uint8_t)ds.blend; e->fog = (uint8_t)ds.fog; e->fogcol = ds.fog_color; memcpy(e->s, s, sl + 1);
                memcpy(e->ops, gm_dl_hud.ops + n0, nn * sizeof(DrawOp)); e->n = nn;
            }
            RZ1(4); return;
        }
    }
    gm_draw_text_(x, y, s, xs, ys, angle, c1, c2, c3, c4, alpha);
    RZ1(4);
#if defined(HM_PHASEPROF) && HM_PHASEPROF == 4
    gm_prof_fn("__draw_text", gm_prof_now() - __t);
#endif
}
static void gm_draw_text_(float x, float y, const char* s, float xs, float ys, float angle,
                  int32_t c1, int32_t c2, int32_t c3, int32_t c4, float alpha) {
    const PakFont* pf = cur_font(); if (!pf || !*s) return;
    if (SUPPRESSED()) return;
    int f = (int)(pf - pak_fonts);
    float lh = line_height(f);
    /* count lines for valign */
    int nlines = 0; { const char* t = s; while (*t) { int len; int adv = next_line(t, &len); nlines++; t += adv; if (adv == 0) break; } }
    float total_h = nlines * lh;
    float oy = 0;
    if (ds.valign == 1) oy = -total_h * 0.5f; else if (ds.valign == 2) oy = -total_h;
    float ca = 1.0f, sa = 0.0f;
    /* v0.6: a few degrees of wobble (HUD score / ammo, score screen) make nearest-sampled glyphs ragged on the
       DS: small rotations are dropped (the text stays upright and crisp) */
    if (FNZ(angle)) { float a = fmodf(angle, 360.0f); if (a > 180.0f) a -= 360.0f; else if (a < -180.0f) a += 360.0f; if (fabsf(a) <= 8.0f) angle = 0.0f; }
    if (FNZ(angle)) gm_sincos_deg(angle, &sa, &ca);
    float ts = pf->tscale_q / 128.0f;
    /* corners = P + lx*U + ly*V */
    float px, py, ux, uy, vx, vy;
    xform(x, y, &px, &py);
    xform_vec(xs * ca, -xs * sa, &ux, &uy);
    xform_vec(ys * sa, ys * ca, &vx, &vy);
    int hud = hud_fold(&px, &py, &ux, &uy, &vx, &vy);
    /* v0.5 atlas choice: native (1 texel per world px: world text in gameplay) or the mip prefiltered at the
       menu/GUI stretch scale (0.53 x 0.71): text in menus, pause and on the bottom screen is sampled 1:1 */
    int use_mip = 0; float umul = 1.0f, vmul = 1.0f;
    float kx = fabsf(ux) + fabsf(uy), ky = fabsf(vx) + fabsf(vy);     /* screen px per font px */
    /* v0.6 content: text drawn into a menu surface (recorded at surface scale, later replayed through the
       stretched GUI projection) is laid out in the predicted SCREEN pixels and converted back at emit, so the
       replayed glyphs land 1:1 on the pixel grid with their real shapes */
    float sfx = 1.0f, sfy = 1.0f; int spred = 0;
    float opx = px, opy = py, oux = ux, ovy = vy, okx = kx, oky = ky;
    if (gm_draw_to_surface >= 0 && !gm_hud_mode && !FNZ(uy) && !FNZ(vx) && FKEY(proj_sx) > 0 && FKEY(proj_sy) > 0) {
        float ss = gm_surf[gm_draw_to_surface].scale;
        if (ss > 0.01f) {
            sfx = proj_sx / ss; sfy = proj_sy / ss; spred = 1;
            px *= sfx; py *= sfy; ux *= sfx; vy *= sfy; kx *= sfx; ky *= sfy;
        }
    }
    if (pf->mip_off) {
        float mx = pf->mip_qx * (1.0f / 128.0f), my = pf->mip_qy * (1.0f / 128.0f);
        if (okx < ts * 0.9f && okx * okx < ts * mx) { use_mip = 1; umul = mx / ts; vmul = my / ts; }
        /* v0.6 pixel text: unrotated text whose on-screen size is near the font's uniform mip (TTF fonts: 0.711 =
           GUI vertical stretch; pixel fonts: their native 1:1 atlas) is drawn with UNIFORM whole-pixel glyphs
           (never squashed by the non-uniform 256x192 stretch), at 1x or 2x, snapped to the pixel grid. The
           layout grows horizontally (x 1.33 in menus); bottom-screen text wraps, grown blocks stay on screen. */
        /* v0.7: atlas + integer multiple chosen for the wanted vertical size: candidates mip x N and native x N
           (N 1..4), closest ratio wins; never smaller than the mip at 1x (tiny / x0.75 text grows to legible size).
           Designed non-uniform scales (score / credits / unlock extrusions) also get uniform glyphs. */
        float m = my; int atl = 1, N0 = 1, pixsel = 0;
        if (!FNZ(uy) && !FNZ(vx) && ux > 0 && vy > 0 && ky > 0.02f && ky < 4.5f) {
            float best = 1e9f;
            for (int a = 1; a >= 0; a--) {
                float sc = a ? my : 1.0f;
                if (!a && my >= 0.999f) continue;
                for (int n = 1; n <= 4; n++) {
                    float g = sc * (float)n, r = g > ky ? g / ky : ky / g;
                    if (a && n == 1 && ky < g) r = 1.0f;          /* below the mip: grow to it */
                    if (r < best - 0.01f) { best = r; atl = a; N0 = n; }
                }
            }
            pixsel = best <= 1.6f;
            m = (atl ? my : 1.0f) * (float)N0;
            if (pixsel && !hud) {   /* top screen: a choice wider than the screen steps down (N, then native -> mip) */
                float av = (ds.halign == 1 ? 2.0f * fminf(px, 256.0f - px) : ds.halign == 2 ? px : 256.0f - px) - 2.0f;
                float ow = 0; { const char* t = s; while (*t) { int len; int adv = next_line(t, &len); float w = line_width(f, t, len); if (w > ow) ow = w; t += adv; if (adv == 0) break; } }
                float lw0 = ow * kx;   /* the width the layout was designed for */
                if (lw0 <= av && av > 8.0f) {
                    while (ow * m > av && (N0 > 1 || (atl == 0 && my < 0.999f))) {
                        if (N0 > 1) N0--; else { atl = 1; N0 = (int)(1.0f / my); if (N0 < 1) N0 = 1; while (N0 > 1 && ow * my * N0 > av) N0--; }
                        m = (atl ? my : 1.0f) * (float)N0;
                    }
                    if (ow * m > av * 1.03f) pixsel = 0;   /* designed squash (score x0.65): keep it on screen */
                }
            }
        }
        if (pixsel) {
            GlyphM* gm = atl ? font_cache_mip(f) : font_cache_nat(f); GlyphF* gc0 = font_cache(f);
            if (gm && gc0) {
                enum { MAXSEG = 48 };
                const char* sp_[MAXSEG]; int sl_[MAXSEG]; int ns = 0;
                { const char* t = s; while (*t && ns < MAXSEG) { int len; int adv = next_line(t, &len); sp_[ns] = t; sl_[ns] = len; ns++; t += adv; if (adv == 0) break; } }
                float spc = pf->size * 0.4f;
                int N = 1, wrapped = 0;
                int want2 = N0 == 1 && ((hud && lh * m < 13.0f) || (!hud && lh * m < 6.5f));
                float avail = (ds.halign == 1 ? 2.0f * fminf(px, 256.0f - px) : ds.halign == 2 ? px : 256.0f - px) - 2.0f;
                int leftedge = hud && ds.halign == 0 && px < 40.0f;
                if (N0 > 1 && avail > 16.0f) {     /* a multiple that does not fit the screen steps down */
                    float wmax = 0; for (int k = 0; k < ns; k++) { float w = line_width(f, sp_[k], sl_[k]); if (w > wmax) wmax = w; }
                    float base = m / (float)N0;
                    while (N0 > 1 && wmax * m > avail) { N0--; m = base * (float)N0; }
                }
                for (int tn = want2 ? 2 : 1; tn >= 1; tn--) {
                    float a2 = leftedge ? fminf(avail, 166.0f - px) : avail;   /* keep the portrait column free */
                    float lim = a2 / (m * (float)tn);
                    int over = 0;
                    for (int k = 0; k < ns && !over; k++) if (line_width(f, sp_[k], sl_[k]) > lim) over = 1;
                    if (!over) { N = tn; break; }
                    if (!hud || a2 <= 16.0f) { N = 1; continue; }
                    const char* wp[MAXSEG]; int wl[MAXSEG]; int nw = 0, ok = 1;
                    for (int k = 0; k < ns && ok; k++) {
                        const char* q = sp_[k]; int rem = sl_[k];
                        do {
                            float w = 0; int cut = -1, c;
                            for (c = 0; c < rem; c++) {
                                uint8_t ch = (uint8_t)q[c];
                                if (ch == ' ' && c > 0) cut = c;
                                const GlyphF* g = &gc0[ch];
                                w += g->kind ? g->shift : (ch == ' ' ? spc : 0.0f);
                                if (w > lim) break;
                            }
                            if (c >= rem) cut = rem;
                            if (cut <= 0 || nw >= MAXSEG) { ok = 0; break; }
                            wp[nw] = q; wl[nw] = cut; nw++;
                            q += cut; rem -= cut; while (rem > 0 && *q == ' ') { q++; rem--; }
                        } while (rem > 0);
                    }
                    if (ok && (float)nw * lh * m * (float)tn <= 188.0f) {
                        N = tn; ns = nw; wrapped = 1;
                        for (int k = 0; k < nw; k++) { sp_[k] = wp[k]; sl_[k] = wl[k]; }
                        break;
                    }
                    N = 1;
                }
                float kN = m * (float)N;
                total_h = ns * lh;
                float ooy = oy;                                    /* original block (1 line count may differ) */
                oy = ds.valign == 1 ? -total_h * 0.5f : ds.valign == 2 ? -total_h : 0.0f;
                int grown = wrapped || kN > ky * 1.05f;
                if (grown) {
                    float otop = py + ooy * ky, obot = otop + nlines * lh * ky;   /* where the text was laid out */
                    float top = py + oy * kN, bot = top + total_h * kN, lh2 = lh * kN;
                    if (leftedge && otop > 96.0f && lh * ky > 1.0f) {
                        /* dialogue lines (separate draw_text calls, each with a shadow copy ~1 px off, cross-faded with
                           the previous message): deterministic slots of 3 rows per original 18 GUI px line counted
                           from the bottom; the sub-line offset is kept so shadow / cross-fade copies land on their twin */
                        float pitch = 18.0f * ky;
                        int kb = (int)((191.0f - otop) / pitch + 0.5f); if (kb < 1) kb = 1;
                        float frac = otop - (191.0f - kb * pitch);
                        float nt = 191.0f - (kb - 1) * 3.0f * lh2 + frac;
                        if (nt > 191.0f - total_h * kN) nt = 191.0f - total_h * kN;
                        if (nt < 62.0f) nt = 62.0f;
                        py += nt - top;
                    } else if (otop >= -1.0f && obot <= 193.0f) {   /* was on screen: keep the grown block on it */
                        if (bot > 191.0f) py -= bot - 191.0f; else if (top < 1.0f) py += 1.0f - top;
                    }
                }
                int grad = !(c1 == c2 && c2 == c3 && c3 == c4);
                float tw = total_h > 0 ? 1.0f / total_h : 0;
                float isx = 1.0f / sfx, isy = 1.0f / sfy;
                for (int line = 0; line < ns; line++) {
                    const char* t = sp_[line]; int len = sl_[line];
                    float lw = line_width(f, t, len);
                    float ox = 0;
                    if (ds.halign == 1) ox = -lw * 0.5f; else if (ds.halign == 2) ox = -lw;
                    float ly0 = oy + line * lh;
                    int yt = (int)floorf(py + ly0 * kN + 0.5f);
                    float pen = (float)(int)floorf(px + ox * kN + 0.5f);
                    for (int i = 0; i < len; i++) {
                        uint8_t ch = (uint8_t)t[i];
                        const GlyphF* g = &gc0[ch];
                        if (!g->kind) { if (ch == ' ') pen += spc * kN; continue; }
                        if (g->kind == 2) {
                            const GlyphM* mm = &gm[ch];
                            int xl = (int)floorf(pen + g->off * kN + 0.5f);
                            float xa = (float)xl, xb = (float)(xl + (mm->u1 - mm->u0) * N * N0);
                            float ya = (float)yt, yb = (float)(yt + (mm->v1 - mm->v0) * N * N0);
                            if (spred) { xa *= isx; xb *= isx; ya *= isy; yb *= isy; }
                            DrawOp op;
                            op.v[0].x = xa; op.v[0].y = ya; op.v[1].x = xb; op.v[1].y = ya;
                            op.v[2].x = xb; op.v[2].y = yb; op.v[3].x = xa; op.v[3].y = yb;
                            op.v[0].u = mm->u0; op.v[0].v = mm->v0; op.v[1].u = mm->u1; op.v[1].v = mm->v0;
                            op.v[2].u = mm->u1; op.v[2].v = mm->v1; op.v[3].u = mm->u0; op.v[3].v = mm->v1;
                            op.op = OP_QUAD_TEX; op.tex.kind = TEX_FONT; op.tex.pad = (uint8_t)atl; op.tex.id = (int16_t)f; op.tex.img = 0;
                            op.alpha = alpha; op.blend = (uint8_t)ds.blend; op.fog = (uint8_t)ds.fog; op.fogcol = ds.fog_color; op.swreq = 0;
                            if (!grad) { op.col[0] = op.col[1] = op.col[2] = op.col[3] = c1; }
                            else {
                                float lx0 = (pen - px) / kN + g->off, lx1 = lx0 + g->w, ly1 = ly0 + g->h;
                                float lxv[4] = { lx0, lx1, lx1, lx0 }, lyv[4] = { ly0, ly0, ly1, ly1 };
                                for (int k = 0; k < 4; k++) {
                                    float fx = lw > 0 ? (lxv[k] - ox) / lw : 0, fy = (lyv[k] - oy) * tw;
                                    int32_t top = (int32_t)F_merge_color(c1, c2, fx), bot = (int32_t)F_merge_color(c4, c3, fx);
                                    op.col[k] = (int32_t)F_merge_color(top, bot, fy);
                                }
                            }
                            emit_folded(&op, hud, 0);
                        }
                        pen += g->shift * kN;
                    }
                }
                return;
            }
        }
    }
    if (spred) { px = opx; py = opy; ux = oux; vy = ovy; kx = okx; ky = oky; }
    (void)kx; (void)ky;
    int grad = !(c1 == c2 && c2 == c3 && c3 == c4);
    float tw = total_h > 0 ? 1.0f / total_h : 0;
    GlyphF* gc = font_cache(f);
    if (!gc) return;
    float spc = pf->size * 0.4f;
    int axis = !FNZ(uy) && !FNZ(vx);
    int tfx = fx_ok(px) && fx_ok(py) && fx_ok(ux) && fx_ok(vy) && fx_ok(lh * (nlines + 1)) && fx_ok(lw_max_guess(s));
    int32_t FPX = fx16(px), FPY = fx16(py), FUX = fx16(ux), FVY = fx16(vy);
    const char* t = s; int line = 0;
    while (*t) {
        int len; int adv = next_line(t, &len);
        float lw = line_width(f, t, len);
        float ox = 0;
        if (ds.halign == 1) ox = -lw * 0.5f; else if (ds.halign == 2) ox = -lw;
        float cx = ox;
        float ly0 = oy + line * lh;
        float ya = py + ly0 * vy;           /* axis-aligned: top edge of the line */
        int32_t FYA = fx16(ya);
        for (int i = 0; i < len; i++) {
            const GlyphF* g = &gc[(uint8_t)t[i]];
            if (!g->kind) { if (t[i] == ' ') cx += spc; continue; }
            if (g->kind == 2) {
                float lx0 = cx + g->off;
                float lx1 = lx0 + g->w, ly1 = ly0 + g->h;
                DrawOp op;
                if (axis && tfx) {
                    int32_t LX0 = fx16(lx0), LX1 = fx16(lx1), LY1 = fx16(ly1);
                    float xa = unfx16(FPX + fxmul(LX0, FUX)), xb = unfx16(FPX + fxmul(LX1, FUX)), yb = unfx16(FPY + fxmul(LY1, FVY));
                    op.v[0].x = xa; op.v[0].y = ya; op.v[1].x = xb; op.v[1].y = ya;
                    op.v[2].x = xb; op.v[2].y = yb; op.v[3].x = xa; op.v[3].y = yb;
                } else if (axis) {
                    float xa = px + lx0 * ux, xb = px + lx1 * ux, yb = py + ly1 * vy;
                    op.v[0].x = xa; op.v[0].y = ya; op.v[1].x = xb; op.v[1].y = ya;
                    op.v[2].x = xb; op.v[2].y = yb; op.v[3].x = xa; op.v[3].y = yb;
                } else {
                    float ax0 = lx0 * ux, ax1 = lx1 * ux, ay0 = lx0 * uy, ay1 = lx1 * uy;
                    float qx0 = px + ly0 * vx, qx1 = px + ly1 * vx, qy0 = py + ly0 * vy, qy1 = py + ly1 * vy;
                    op.v[0].x = qx0 + ax0; op.v[0].y = qy0 + ay0;
                    op.v[1].x = qx0 + ax1; op.v[1].y = qy0 + ay1;
                    op.v[2].x = qx1 + ax1; op.v[2].y = qy1 + ay1;
                    op.v[3].x = qx1 + ax0; op.v[3].y = qy1 + ay0;
                }
                { float U0 = g->u0 * umul, U1 = g->u1 * umul, V0 = g->v0 * vmul, V1 = g->v1 * vmul;
                  op.v[0].u = U0; op.v[0].v = V0; op.v[1].u = U1; op.v[1].v = V0;
                  op.v[2].u = U1; op.v[2].v = V1; op.v[3].u = U0; op.v[3].v = V1; }
                op.op = OP_QUAD_TEX; op.tex.kind = TEX_FONT; op.tex.pad = (uint8_t)use_mip; op.tex.id = (int16_t)f; op.tex.img = 0;
                op.alpha = alpha; op.blend = (uint8_t)ds.blend; op.fog = (uint8_t)ds.fog; op.fogcol = ds.fog_color; op.swreq = 0;
                if (!grad) { op.col[0] = op.col[1] = op.col[2] = op.col[3] = c1; }
                else {
                    float lxv[4] = { lx0, lx1, lx1, lx0 }, lyv[4] = { ly0, ly0, ly1, ly1 };
                    /* gradient colors: c1 top-left, c2 top-right, c3 bottom-right, c4 bottom-left of whole text */
                    for (int k = 0; k < 4; k++) {
                        float fx = lw > 0 ? (lxv[k] - ox) / lw : 0, fy = (lyv[k] - oy) * tw;
                        int32_t top = (int32_t)F_merge_color(c1, c2, fx), bot = (int32_t)F_merge_color(c4, c3, fx);
                        op.col[k] = (int32_t)F_merge_color(top, bot, fy);
                    }
                }
                emit_folded(&op, hud, 0);
            }
            cx += g->shift;
        }
        line++;
        t += adv; if (adv == 0) break;
    }
}

/* ------------------------------------------------------------ surfaces */
int gm_surface_create(int w, int h) {
    for (int i = 0; i < GM_MAX_SURF; i++) {
        if (!gm_surf[i].exists) {
            Surface* s = &gm_surf[i];
            s->scale = gm_render_scale;
            s->w = (int)(w * s->scale + 0.5f); s->h = (int)(h * s->scale + 0.5f);
            if (s->w < 1) s->w = 1; if (s->h < 1) s->h = 1;
            /* cap huge surfaces (e.g. room*3 sizes) to keep memory sane */
            while ((long)s->w * s->h > 600 * 600) { s->scale *= 0.5f; s->w = (int)(w * s->scale + 0.5f); s->h = (int)(h * s->scale + 0.5f); }
#ifdef __NDS__
            /* DS: big surfaces are software rendered -> keep them small (max 160px side).
               Surfaces that are only replayed as draw lists are not affected by this. */
            if (s->w > 128 || s->h > 128) {
                float k = 128.0f / (s->w > s->h ? s->w : s->h);
                s->scale *= k; s->w = (int)(w * s->scale + 0.5f); s->h = (int)(h * s->scale + 0.5f);
                if (s->w < 1) s->w = 1; if (s->h < 1) s->h = 1;
            }
#endif
            s->kw = FKEY((float)s->w); s->kh = FKEY((float)s->h);
            s->px = (uint16_t*)calloc(s->w * s->h, 2);
            s->a = (uint8_t*)calloc(s->w * s->h, 1);
            if (!s->px || !s->a) { free(s->px); free(s->a); s->px = NULL; s->a = NULL; return -1; }
            s->exists = 1;
            s->clear_pending = 1; s->clear_col = 0; s->clear_alpha = 0; s->nops = 0;
            surf_elide[i] = 0; surf_streak[i] = 0;
            gm_surf_ver[i]++;
            return i;
        }
    }
    return -1;
}

void gm_surface_free(int i) {
    if (i < 0 || i >= GM_MAX_SURF || !gm_surf[i].exists) return;
    free(gm_surf[i].px); free(gm_surf[i].a); free(gm_surf[i].ops);
    memset(&gm_surf[i], 0, sizeof(Surface));
    surf_elide[i] = 0; surf_streak[i] = 0;
    if (gm_draw_to_surface == i) { gm_draw_to_surface = -1; gm_draw_elide = 0; }
}

static int surf_stack[8]; static int surf_sp;
void gm_surface_set_target(int i) {
    if (i < 0 || i >= GM_MAX_SURF || !gm_surf[i].exists) return;
    if (surf_sp < 8) surf_stack[surf_sp++] = gm_draw_to_surface;
    gm_draw_to_surface = i;
    if (gm_draw_enabled) surf_elide[i] = 0;    /* drawn step: always record */
    gm_draw_elide = surf_elide[i];
}
void gm_surface_reset_target(void) {
    gm_draw_to_surface = surf_sp > 0 ? surf_stack[--surf_sp] : -1;
    if (gm_draw_to_surface >= 0 && !gm_surf[gm_draw_to_surface].exists) gm_draw_to_surface = -1;
    gm_draw_elide = gm_draw_to_surface >= 0 ? surf_elide[gm_draw_to_surface] : 0;
}

void gm_surface_flatten(int i) {
    if (i < 0 || i >= GM_MAX_SURF || !gm_surf[i].exists) return;
    Surface* s = &gm_surf[i];
    if (s->clear_pending) {
        uint16_t c = gm_c555(s->clear_col);
        int n = s->w * s->h;
        for (int k = 0; k < n; k++) s->px[k] = c;
        if (s->a) memset(s->a, (int)(s->clear_alpha * 255), n);
        s->clear_pending = 0;
    }
    if (s->nops) {
        RTarget t = { s->w, s->h, s->px, s->a, 0, 0, s->w, s->h };
        int n = s->nops; s->nops = 0;
        for (int k = 0; k < n; k++) raster_op(&t, &((DrawOp*)s->ops)[k]);
    }
}

static inline int32_t tint_col(int32_t c, int32_t t) {
    if ((t & 0xFFFFFF) == 0xFFFFFF) return c;
    int r = ((c & 255) * (t & 255)) / 255, g = (((c >> 8) & 255) * ((t >> 8) & 255)) / 255, b = (((c >> 16) & 255) * ((t >> 16) & 255)) / 255;
    return r | (g << 8) | (b << 16);
}

void gm_draw_surface_general(int id, float left, float top, float w, float h, float x, float y, float xs, float ys,
                             float rot, int32_t c1, int32_t c2, int32_t c3, int32_t c4, float alpha) {
    if (id < 0 || id >= GM_MAX_SURF || !gm_surf[id].exists) return;
    if (id == gm_draw_to_surface) return;
    if (SUPPRESSED()) return;
    Surface* s = &gm_surf[id];
    if (gm_draw_to_surface < 0 && s->clear_pending && s->clear_alpha <= 0.0f) {
        /* deferred surface: replay its draw ops directly on screen (3D friendly).
           surface pixel -> world -> screen is one affine map, composed once per replay. */
        /* v0.5: the menu / pause draw their text+title surface 6x (4-5 black copies at +-1 px = outline, then
           white). Every replay re-emits every op: 6x the polygons on the same scanlines (on hardware the 3D
           engine runs out of per-line time -> white bands / boxes) and 6x the CPU. Black copies at small
           offsets are merged into ONE drop shadow 1 screen px down-right. */
        if ((c1 & 0xFFFFFF) == 0 && fabsf(x) <= 2.5f && fabsf(y) <= 2.5f && FNZ(proj_sx) && FNZ(proj_sy)) {
            static uint32_t shadow_frame[GM_MAX_SURF];
            if (shadow_frame[id] == gm_frame + 1) return;
            shadow_frame[id] = gm_frame + 1;
            x = 1.0f / proj_sx; y = 1.0f / proj_sy; alpha = 1.0f;
        }
        float isc = 1.0f / s->scale;
        float c = 1.0f, sn = 0.0f;
        if (FNZ(rot)) gm_sincos_deg(rot, &sn, &c);
        float a00 = isc * xs * c, a01 = isc * ys * sn, a10 = -isc * xs * sn, a11 = isc * ys * c;
        float w0x = x - left * xs * c - top * ys * sn, w0y = y + left * xs * sn - top * ys * c;
        float s00, s01, s10, s11, t0, t1;
        if (!gm_proj.rot) {
            s00 = gm_proj.m00 * a00; s01 = gm_proj.m00 * a01; s10 = gm_proj.m11 * a10; s11 = gm_proj.m11 * a11;
            t0 = gm_proj.m00 * w0x + gm_proj.tx; t1 = gm_proj.m11 * w0y + gm_proj.ty;
        } else {
            s00 = gm_proj.m00 * a00 + gm_proj.m01 * a10; s01 = gm_proj.m00 * a01 + gm_proj.m01 * a11;
            s10 = gm_proj.m10 * a00 + gm_proj.m11 * a10; s11 = gm_proj.m10 * a01 + gm_proj.m11 * a11;
            t0 = gm_proj.m00 * w0x + gm_proj.m01 * w0y + gm_proj.tx; t1 = gm_proj.m10 * w0x + gm_proj.m11 * w0y + gm_proj.ty;
        }
        int diag = !FNZ(s01) && !FNZ(s10);
        int tint = (c1 & 0xFFFFFF) != 0xFFFFFF, black = (c1 & 0xFFFFFF) == 0;
        int unit_alpha = FBITS(alpha) == 0x3F800000u;
        /* 16.16 fixed point when everything is in range (surface coordinates are small) */
        int usefx = fx_ok(t0) && fx_ok(t1) && fx_ok(s00) && fx_ok(s01) && fx_ok(s10) && fx_ok(s11) && s->w < 8192 && s->h < 8192;
        int32_t F00 = fx16(s00), F01 = fx16(s01), F10 = fx16(s10), F11 = fx16(s11), FT0 = fx16(t0), FT1 = fx16(t1);
        DrawOp op;
        const DrawOp* src = (const DrawOp*)s->ops;
        for (int k = 0; k < s->nops; k++) {
            if (src[k].op == OP_CLEAR) continue;
            op = src[k];
            int nv = op.op == OP_TRI_COL ? 3 : 4;
            for (int i = 0; i < nv; i++) {
                float vx = op.v[i].x, vy = op.v[i].y;
                if (usefx && fx_ok(vx) && fx_ok(vy)) {
                    int32_t X = fx16(vx), Y = fx16(vy);
                    if (diag) { op.v[i].x = unfx16(fxmul(F00, X) + FT0); op.v[i].y = unfx16(fxmul(F11, Y) + FT1); }
                    else { op.v[i].x = unfx16(fxmul(F00, X) + fxmul(F01, Y) + FT0); op.v[i].y = unfx16(fxmul(F10, X) + fxmul(F11, Y) + FT1); }
                } else if (diag) { op.v[i].x = s00 * vx + t0; op.v[i].y = s11 * vy + t1; }
                else { op.v[i].x = s00 * vx + s01 * vy + t0; op.v[i].y = s10 * vx + s11 * vy + t1; }
                if (black) op.col[i] = 0; else if (tint) op.col[i] = tint_col(op.col[i], c1);
            }
            if (!unit_alpha) op.alpha *= alpha;
            if (ds.blend != BLEND_NORMAL) op.blend = (uint8_t)ds.blend;
            gm_emit_op(&op);
        }
        return;
    }
#ifndef __NDS__
    if (getenv("HM_SURFDBG")) { extern int plat_frame_no(void); fprintf(stderr, "SURFDRAW f%d id%d %dx%d clr%d a%.2f nops%d tgt%d blend%d\n", plat_frame_no(), id, s->w, s->h, s->clear_pending, s->clear_alpha, s->nops, gm_draw_to_surface, ds.blend); }
#endif
    gm_surface_flatten(id);
    float sc = s->scale;
    if (w < 0) { w = s->w / sc; h = s->h / sc; }
    DrawOp op; memset(&op, 0, sizeof op);
    op.op = OP_QUAD_TEX; op.tex.kind = TEX_SURFACE; op.tex.id = (int16_t)id;
    op.alpha = alpha; op.blend = (uint8_t)ds.blend; op.fog = (uint8_t)ds.fog; op.fogcol = ds.fog_color;
    float lx[4] = { 0, w, w, 0 }, ly[4] = { 0, 0, h, h };
    float a = rot * 0.017453292519943f, c = cosf(a), sn = sinf(a);
    int32_t cols[4] = { c1, c2, c3, c4 };
    for (int i = 0; i < 4; i++) {
        float px = lx[i] * xs, py = ly[i] * ys;
        xform(x + px * c + py * sn, y - px * sn + py * c, &op.v[i].x, &op.v[i].y);
        op.v[i].u = (left + lx[i]) * sc; op.v[i].v = (top + ly[i]) * sc;
        op.col[i] = cols[i];
    }
    /* large opaque surface draws need software compositing on the DS */
    if (gm_draw_to_surface < 0) {
        float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
        for (int i = 0; i < 4; i++) {
            if (op.v[i].x < minx) minx = op.v[i].x; if (op.v[i].x > maxx) maxx = op.v[i].x;
            if (op.v[i].y < miny) miny = op.v[i].y; if (op.v[i].y > maxy) maxy = op.v[i].y;
        }
        float area = (maxx - minx) * (maxy - miny);
        /* menus/title: the surface goes through 3D as a dynamic texture (software path dropped the whole frame) */
        if (gm_hud_mode && op.blend == BLEND_NORMAL && area > SCR_W * SCR_H * 0.25f) op.swreq = 1;
    }
    gm_emit_op(&op);
}

/* ------------------------------------------------------------ frame */
void gm_draw_begin_frame(void) {
    gm_dl.n = 0; gm_dl_under.n = 0; gm_dl_hud.n = 0; gm_underfloor = 0; gm_capture_drawn = 0;
    { extern Inst* gm_first(int obj);
      /* gameplay = a player (alive or dead: the death screen keeps the zoom and the bottom-screen HUD) */
      Inst* pl = &gm_dummy;
#ifdef OBJ_objPlayer
      pl = gm_first(OBJ_objPlayer);
#endif
#ifdef OBJ_objPlayerDead
      if (pl == &gm_dummy) pl = gm_first(OBJ_objPlayerDead);
#endif
      gm_hud_mode = pl != &gm_dummy;
      /* v0.8 bugfix (cinematic framing): story moments replace the player by a stand-in object (objPVomit, bash /
         execution / boss animations, girl rescue...) while the level's objEffector keeps running: stay at the 1:1
         gameplay framing (was: stretch-to-fit 480x270 = camera much farther than the original), anchored where the
         player last was (the stand-in spawns there) */
      static int sub_room = -1, sub_anchor;
      if (gm_room != sub_room) { sub_room = gm_room; sub_anchor = 0; }
#ifdef OBJ_objEffector
      if (!gm_hud_mode && gm_view_enabled && GV_view_wview[0] >= 300 && gm_first(OBJ_objEffector) != &gm_dummy) {
          gm_hud_mode = 1;
          chapter_lift = 0;
          zoom_anchor_ok = sub_anchor;          /* keep the last player anchor (or the view centre) */
#ifdef OBJ_objLevelTitle
          chapter_lift = gm_first(OBJ_objLevelTitle) != &gm_dummy;
#endif
          goto anchor_done;
      }
#endif
      chapter_lift = 0;
#ifdef OBJ_objLevelTitle
      chapter_lift = gm_first(OBJ_objLevelTitle) != &gm_dummy;   /* v0.7 quickfix: brighter chapter screen */
#endif
      zoom_anchor_ok = gm_hud_mode;
      if (zoom_anchor_ok) { zoom_ax = pl->x; zoom_ay = pl->y; sub_anchor = 1; }
    anchor_done:;
    }
    { extern int plat_hud_skip_next(void); gm_hud_skip = gm_hud_mode && plat_hud_skip_next(); }
    gm_draw_to_surface = -1; surf_sp = 0; gm_draw_elide = 0;
#ifndef __NDS__
    gm_swbuf.w = SCR_W; gm_swbuf.h = SCR_H; gm_swbuf.px = swbuf_px; gm_swbuf.a = NULL;
#else
    gm_swbuf.w = SCR_W; gm_swbuf.h = SCR_H; gm_swbuf.px = NULL; gm_swbuf.a = NULL;
#endif
    gm_swbuf.clip_l = 0; gm_swbuf.clip_t = 0; gm_swbuf.clip_r = SCR_W; gm_swbuf.clip_b = SCR_H;
    gm_world_xf.valid = 0;
}

void gm_draw_end_frame(void) {
    gm_hud_skip = 0;
#ifndef __NDS__
    { extern void gm_sprstat_dump(void); static int fc; if ((++fc % 30) == 0) gm_sprstat_dump(); }
#endif
    /* v0.5: no letterbox bars - non-gameplay views are stretched to the whole 256x192 screen */
#ifndef __NDS__
    { static int df = -2; extern int plat_frame_no(void);
      if (df == -2) { const char* e = getenv("HM_OPDUMP"); df = e ? atoi(e) : -1; }
      if (df >= 0 && plat_frame_no() >= df && (plat_frame_no() < df + 2 || (getenv("HM_OPDUMP_ALL") && plat_frame_no() % 10 == 0))) {
          for (int i = 0; i < gm_dl.n; i++) { const DrawOp* o = &gm_dl.ops[i];
              const char* nm = (o->op == OP_QUAD_TEX && o->tex.kind == TEX_SPRITE && o->tex.id >= 0 && o->tex.id < GM_NUM_SPRITES) ? gm_sprite_names[o->tex.id] : "";
              fprintf(stderr, "OP f%d %d op%d k%d id%d img%d mip%d bl%d a%.2f v(%.1f,%.1f)(%.1f,%.1f)(%.1f,%.1f) col%06x %s\n", plat_frame_no(), i, o->op, o->tex.kind, o->tex.id, o->tex.img, o->tex.pad,
                      o->blend, o->alpha, o->v[0].x, o->v[0].y, o->v[1].x, o->v[1].y, o->v[2].x, o->v[2].y, o->col[0] & 0xFFFFFF, nm); }
          fprintf(stderr, "HUD f%d n%d\n", plat_frame_no(), gm_dl_hud.n);
          for (int i = 0; i < gm_dl_hud.n; i++) { const DrawOp* o = &gm_dl_hud.ops[i];
              const char* nm = (o->op == OP_QUAD_TEX && o->tex.kind == TEX_SPRITE && o->tex.id >= 0 && o->tex.id < GM_NUM_SPRITES) ? gm_sprite_names[o->tex.id] : "";
              fprintf(stderr, "HOP f%d %d op%d k%d id%d img%d mip%d bl%d a%.2f v(%.1f,%.1f)(%.1f,%.1f)(%.1f,%.1f) col%06x %s\n", plat_frame_no(), i, o->op, o->tex.kind, o->tex.id, o->tex.img, o->tex.pad,
                      o->blend, o->alpha, o->v[0].x, o->v[0].y, o->v[1].x, o->v[1].y, o->v[2].x, o->v[2].y, o->col[0] & 0xFFFFFF, nm); }
      } }
#endif
#if defined(__NDS__) && defined(HM_PERFLOG)
    gm_rz[12] += gm_dl_hud.n; gm_rz[13] += gm_dl.n; gm_rz[14]++;
#endif
    int K = -1;
    for (int i = 0; i < gm_dl.n; i++) if (gm_dl.ops[i].swreq || gm_dl.ops[i].op == OP_CLEAR) K = i;
    /* a lone clear at the start does not need software mode */
    if (K >= 0 && gm_dl.ops[K].op == OP_CLEAR) {
        int need = 0; for (int i = 0; i <= K; i++) if (gm_dl.ops[i].swreq) need = 1;
        if (!need) K = -1;
    }
    extern uint32_t gm_prof_present;
#if defined(__NDS__) && (defined(HM_DEBUGCON) || defined(HM_PERFLOG))
    extern uint32_t cpuGetTiming(void);
    uint32_t t0 = cpuGetTiming();
    plat_present(&gm_dl, K, &gm_swbuf);
    gm_prof_present += cpuGetTiming() - t0;
#else
    plat_present(&gm_dl, K, &gm_swbuf);
#endif
}
