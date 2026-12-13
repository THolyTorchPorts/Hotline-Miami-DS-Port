/* gm_perf_rooms.c - v1.9 ROOMS agent: per-room cuts for the heaviest decorative effects (DS only, cosmetic only).
 *
 * objDanceFloor (rmHouse3Basement: 151 tiles, rmHouse3Downstairs: 25). Original: every tile runs a step event (h / sdir counters +
 * merge_color / lengthdir every 4th step) and a draw event with 2-3 sprite draws (soft-float colour merges): ~35 % of the CPU of the
 * club basement. Now ONE aggregate: the first tile (master) draws the whole floor as a single OP_ROOMFX display-list op that the DS
 * platform replays straight into the GX FIFO (gm_rooms_present below: two quads per tile, colours from a table), all colour math in
 * integers, the table refreshed every 4th logic step exactly like the original's cadence. The other tiles are invisible, do not
 * animate and have empty step / draw events. The original's phase (h = y * 0.1 + t, sdir = (x + y) * 0.25 + t) and colour formulas are
 * kept. The additive floor-light sprite stays dropped (as in v1.5 SWEEP). Nothing else reads the object's variables.
 * The master follows the view centre so its draw event is never culled (the draw loop culls by instance position).
 * Fallback (unusual draw state, odd tiles): the per-tile sprite draws with the same colours.
 */
#include "gm_draw.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>
extern uint32_t gm_rand(void);

extern void gm_set_event_override(int obj, int type, int num, GMEventFn fn);
extern uint32_t gm_room_epoch;

#if defined(__NDS__) && !defined(HM_NO_PERFGOV) && !defined(HM_NO_ROOMS)
#include <nds.h>

extern int gm_wq_camera(int32_t* cam);
extern int plat_wq_tex(const PakFrame* fr, uint32_t* param, uint32_t* pal);
extern void gm_sincos_deg_fx(float deg, int32_t* sn, int32_t* cs);

#define DF_MAX 192
typedef struct { int16_t x, y; Inst* in; int32_t h0, sd0; uint16_t cb, cf; } DfTile;   /* world px; phase (Q8 degrees) at df_f0; RGB15 base / frame colours */
static DfTile df[DF_MAX]; static int df_n, df_ok; static uint32_t df_epoch = 0xFFFFFFFFu, df_f0, df_col_stamp = 0xFFFFFFFFu;
static Inst* df_master; static int df_ox, df_oy;
static int32_t cos_q[360];            /* cos(deg) in 16.16 */
static int cos_ok;

static void cos_init(void) {
    if (cos_ok) return;
    for (int d = 0; d < 360; d++) { int32_t s, c; gm_sincos_deg_fx((float)d, &s, &c); cos_q[d] = c; }
    cos_ok = 1;
}
static inline int32_t cosd(int64_t v, int shift) { int d = (int)((v >> shift) % 360); if (d < 0) d += 360; return cos_q[d]; }
static inline int lerp8(int a, int b, int t8) { return a + (((b - a) * t8) >> 8); }

static void df_colours(uint32_t frame) {
    int32_t n = (int32_t)(frame - df_f0) << 8;
    for (int k = 0; k < df_n; k++) {
        DfTile* t = &df[k];
        int64_t h = (int64_t)t->h0 + n, sd = (int64_t)t->sd0 + n;
        int t1 = (65536 + cosd(h * 7, 8)) >> 9;                 /* 0.5 + 0.5 cos(7 h)            0..256 */
        int t2 = (65536 + cosd(sd * 9, 8)) >> 10;               /* 0.25 + 0.25 cos(9 sdir)       0..128 */
        int t3 = (65536 + cosd(sd * 51, 16)) >> 10;             /* 0.25 + 0.25 cos(0.2 sdir)     0..128 */
        int t4 = (65536 + cosd(sd * 12, 8)) >> 9;               /* 0.5 + 0.5 cos(12 sdir)        0..256 */
        /* merge_color(merge_color(aqua, fuchsia, t1), merge_color(white, gray, t2), t3); aqua = (0,255,255) fuchsia = (255,0,255) */
        int m1[3] = { lerp8(0, 255, t1), lerp8(255, 0, t1), 255 };
        int g = lerp8(255, 128, t2);
        int b[3] = { lerp8(m1[0], g, t3), lerp8(m1[1], g, t3), lerp8(m1[2], g, t3) };
        int f[3] = { lerp8(b[0], 255, t4), lerp8(b[1], 255, t4), lerp8(b[2], 255, t4) };
        t->cb = (uint16_t)((b[0] >> 3) | ((b[1] >> 3) << 5) | ((b[2] >> 3) << 10));
        t->cf = (uint16_t)((f[0] >> 3) | ((f[1] >> 3) << 5) | ((f[2] >> 3) << 10));
    }
}

static void df_build(void) {
    df_epoch = gm_room_epoch; df_n = 0; df_ok = 0; df_master = NULL; df_f0 = gm_frame & ~3u; df_col_stamp = 0xFFFFFFFFu;
    cos_init();
    int minx = 0x7FFFFFFF, miny = 0x7FFFFFFF, maxx = -0x7FFFFFFF, maxy = -0x7FFFFFFF; uint32_t ms = 0xFFFFFFFFu; int ok = 1;
    for (const int16_t* d = gm_obj_desc[OBJ_objDanceFloor]; *d >= 0; d++)
        for (Inst* i = gm_obj_head[*d]; i; i = i->onext) {
            if (i->destroyed) continue;
            if (df_n >= DF_MAX) { ok = 0; break; }
            if (i->sprite_index != SPR_sprDanceFloor || i->image_angle != 0.0f || i->image_xscale != 1.0f || i->image_yscale != 1.0f) ok = 0;
            DfTile* t = &df[df_n++];
            t->x = (int16_t)(int)i->x; t->y = (int16_t)(int)i->y; t->in = i;
            t->h0 = (int32_t)(R(gm_var_get(i, VAR_h)) * 256.0f); t->sd0 = (int32_t)(R(gm_var_get(i, VAR_sdir)) * 256.0f);
            if (t->x < minx) minx = t->x; if (t->y < miny) miny = t->y; if (t->x > maxx) maxx = t->x; if (t->y > maxy) maxy = t->y;
            if (i->serial < ms) { ms = i->serial; df_master = i; }
        }
    if (!df_n || !df_master) { df_n = 0; return; }
    if (maxx - minx > 6000 || maxy - miny > 6000) ok = 0;
    if (pak_sprites[SPR_sprDanceFloor].tscale_q != 128 || pak_sprites[SPR_sprDanceFloorFrame].tscale_q != 128) ok = 0;
    df_ox = minx; df_oy = miny; df_ok = ok;
    for (int k = 0; k < df_n; k++) { Inst* i = df[k].in; if (i == df_master) continue; i->visible = 0; i->image_speed = 0.0f; }
}

static void df_step(Inst* self, Inst* other) {
    (void)other;
    if (df_epoch != gm_room_epoch) df_build();
    if (self == df_master && GV_view_wview[0] > 16.0f) {   /* follow the view centre: the master's draw event is never culled */
        self->x = GV_view_xview[0] + GV_view_wview[0] * 0.5f; self->y = GV_view_yview[0] + GV_view_hview[0] * 0.5f;
    }
}
static inline int32_t c555_bgr(uint16_t c) { return (int32_t)(((c & 31) << 3) | (((c >> 5) & 31) << 11) | (((c >> 10) & 31) << 19)); }
static void df_draw(Inst* self, Inst* other) {
    (void)other;
    if (df_epoch != gm_room_epoch) df_build();
    if (self != df_master || !df_n) return;
    for (int k = 0; k < df_n; k++) (void)gm_rand();   /* the original's random() calls of the draw events (keeps the RNG stream moving as before) */
    if (!GM_DRAWING()) return;
    uint32_t stamp = gm_frame >> 2;
    if (stamp != df_col_stamp) { df_col_stamp = stamp; df_colours(gm_frame & ~3u); }
    int ii = (int)floorf(self->image_index);
    int32_t cam[6];
    if (!df_ok || !gm_wq_camera(cam)) {
        for (int k = 0; k < df_n; k++) {
            F_draw_sprite_ext((gmreal)SPR_sprDanceFloor, (gmreal)ii, (gmreal)df[k].x, (gmreal)df[k].y, 1.0f, 1.0f, 0.0f, (gmreal)c555_bgr(df[k].cb), 1.0f);
            F_draw_sprite_ext((gmreal)SPR_sprDanceFloorFrame, (gmreal)ii, (gmreal)df[k].x, (gmreal)df[k].y, 1.0f, 1.0f, 0.0f, (gmreal)c555_bgr(df[k].cf), 1.0f);
        }
        return;
    }
    if (!gm_dl_reserve(&gm_dl, 2048)) return;   /* v2.3 OOM: the dance floor is not drawn this frame */
    DrawOp* op = &gm_dl.ops[gm_dl.n++];
    memset(op, 0, sizeof *op);
    op->op = OP_ROOMFX; op->tex.id = 0; op->tex.img = (int16_t)ii; op->alpha = 1.0f;
    int32_t* d = (int32_t*)op->v;
    for (int k = 0; k < 6; k++) d[k] = cam[k];
    int a, b, c, e;
    if (gm_view_visible_rect(40, &a, &b, &c, &e)) { d[6] = a; d[7] = b; d[8] = c; d[9] = e; } else { d[6] = d[7] = -100000; d[8] = d[9] = 100000; }
}

/* ---- platform side (called from plat_nds.c present_op for OP_ROOMFX): direct GX register writes, camera = modelview */
static inline int32_t wmul(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 16); }
static inline uint32_t tint555(uint32_t c, int32_t tint) {
    int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    r = (r * (tint & 255)) >> 8; g = (g * ((tint >> 8) & 255)) >> 8; b = (b * ((tint >> 16) & 255)) >> 8;
    return (uint32_t)(r | (g << 5) | (b << 10));
}
void gm_rooms_present(const DrawOp* op, int32_t tint, float alpha, int* pz, int* npoly, int* nvert) {
    (void)alpha;
    if (!df_n || !df_ok) return;
    const int32_t* d = (const int32_t*)op->v;
    int32_t m00 = d[0], m01 = d[1], m10 = d[2], m11 = d[3], tx = d[4], ty = d[5];
    uint8_t vis[DF_MAX]; int cn = 0;
    for (int k = 0; k < df_n; k++) {
        int v = !(df[k].x + 32 < d[6] || df[k].x > d[8] || df[k].y + 32 < d[7] || df[k].y > d[9]);
        vis[k] = (uint8_t)v; cn += v;
    }
    if (!cn) return;
    int z0 = *pz, plain = (tint & 0xFFFFFF) == 0xFFFFFF, any = 0;
    int32_t Tx = (wmul(df_ox << 16, m00) + wmul(df_oy << 16, m01) + tx + (1 << 13)) >> 14;
    int32_t Ty = (wmul(df_ox << 16, m10) + wmul(df_oy << 16, m11) + ty + (1 << 13)) >> 14;
    for (int pass = 0; pass < 2; pass++) {
        int spr = pass ? SPR_sprDanceFloorFrame : SPR_sprDanceFloor;
        const PakSprite* sp = &pak_sprites[spr];
        if (sp->nframes <= 0) continue;
        if (*npoly + cn >= 2000 || *nvert + cn * 8 >= 6100) continue;
        int img = op->tex.img % sp->nframes; if (img < 0) img += sp->nframes;
        uint32_t param = 0, pal = 0; int t = -1;
        for (int k = 0; k < 4 && t < 0; k++) {   /* frame not resident yet: the previous animation frames (never blink out) */
            int j = img - k; while (j < 0) j += sp->nframes;
            const PakFrame* fr = spr_frame(spr, j);
            if (fr && fr->data_size) t = plat_wq_tex(fr, &param, &pal);
        }
        if (t < 0) continue;
        if (!any) {
            any = 1;
            MATRIX_CONTROL = GL_MODELVIEW;
            MATRIX_LOAD4x3 = m00 >> 4; MATRIX_LOAD4x3 = m10 >> 4; MATRIX_LOAD4x3 = 0;
            MATRIX_LOAD4x3 = m01 >> 4; MATRIX_LOAD4x3 = m11 >> 4; MATRIX_LOAD4x3 = 0;
            MATRIX_LOAD4x3 = 0; MATRIX_LOAD4x3 = 0; MATRIX_LOAD4x3 = 1 << 12;
            MATRIX_LOAD4x3 = Tx; MATRIX_LOAD4x3 = Ty; MATRIX_LOAD4x3 = z0;
        }
        int tf = (param >> 26) & 7, transl = tf == GL_RGB32_A3 || tf == GL_RGB8_A5;
        GFX_TEX_FORMAT = param; GFX_PAL_FORMAT = pal;
        if (!transl) { GFX_POLY_FORMAT = POLY_ALPHA(31) | POLY_ID(0) | POLY_CULL_NONE; GFX_BEGIN = GL_QUADS; }
        const int w = sp->w, h = sp->h, xo = sp->xo, yo = sp->yo;
        const uint32_t z = (uint32_t)pass & 0xFFFF;
        for (int k = 0; k < df_n; k++) {
            if (!vis[k]) continue;
            uint32_t col = pass ? df[k].cf : df[k].cb;
            if (!plain) col = tint555(col, tint);
            if (transl) { GFX_POLY_FORMAT = POLY_ALPHA(31) | POLY_ID(1 + (k % 62)) | POLY_CULL_NONE; GFX_BEGIN = GL_QUADS; }
            int x0 = (df[k].x - xo - df_ox) * 4, y0 = (df[k].y - yo - df_oy) * 4, x1 = x0 + w * 4, y1 = y0 + h * 4;
            uint32_t a0 = (uint32_t)(uint16_t)x0, a1 = (uint32_t)(uint16_t)x1, b0 = (uint32_t)(uint16_t)y0 << 16, b1 = (uint32_t)(uint16_t)y1 << 16;
            GFX_COLOR = col;
            GFX_TEX_COORD = 0;                                       GFX_VERTEX16 = a0 | b0; GFX_VERTEX16 = z;
            GFX_TEX_COORD = (uint32_t)(w << 4);                      GFX_VERTEX16 = a1 | b0; GFX_VERTEX16 = z;
            GFX_TEX_COORD = (uint32_t)(w << 4) | ((uint32_t)(h << 4) << 16); GFX_VERTEX16 = a1 | b1; GFX_VERTEX16 = z;
            GFX_TEX_COORD = (uint32_t)(h << 4) << 16;                GFX_VERTEX16 = a0 | b1; GFX_VERTEX16 = z;
        }
        *npoly += cn; *nvert += cn * 6;
    }
    if (any) MATRIX_IDENTITY = 0;
    *pz = z0 + 2;
}

void gm_rooms_init(void) {
    gm_set_event_override(OBJ_objDanceFloor, 3, 0, df_step);
    gm_set_event_override(OBJ_objDanceFloor, 8, 0, df_draw);
}
#else   /* PC harness / disabled: nothing */
void gm_rooms_present(const DrawOp* op, int32_t tint, float alpha, int* pz, int* npoly, int* nvert) { (void)op; (void)tint; (void)alpha; (void)pz; (void)npoly; (void)nvert; }
void gm_rooms_init(void) {}
#endif
