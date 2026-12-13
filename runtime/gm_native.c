/* gm_native.c - native replacements for GML code that relies on PC-only features */
#include "gm_rt.h"
#include "gm_draw.h"
#include <string.h>

extern void gm_set_event_override(int obj, int type, int num, GMEventFn fn);

/* objGoreSurface: bake ground clutter, blood and corpses into the world background
   (the PC game renders them into room-sized surfaces). */
static const int gore_ground[] = { OBJ_objShirts, OBJ_objJackets, OBJ_objUnderwear, OBJ_objShoes, OBJ_objVinylRecord,
                                   OBJ_objHomelessBed, OBJ_objWetSpot, OBJ_objPizza, OBJ_objTrashbag, -1 };
static const int gore_done[] = { OBJ_objBloodPool, OBJ_objBloodSplat, OBJ_objShell, OBJ_objDebris, OBJ_objShard,
                                 OBJ_objDeadBody, OBJ_objBodyPart, -1 };

static void bake_inst(Inst* i) {
    gm_bg_blit_frame(i->sprite_index, (int)floorf(i->image_index), i->x, i->y, i->image_xscale, i->image_yscale,
                     i->image_angle, i->image_blend, i->image_alpha);
    gm_instance_destroy(i);
}

static void gore_predraw(Inst* self, Inst* other) {
    (void)self; (void)other;
    static int tick;
    if ((++tick & 3) != 0) return;   /* baking every 4th drawn frame is plenty */
    WithIt it; Inst* i;
    for (int k = 0; gore_ground[k] >= 0; k++) {
        with_begin(&it, (gmreal)gore_ground[k], self, other);
        while ((i = with_next(&it))) bake_inst(i);
        with_end(&it);
    }
    for (int k = 0; gore_done[k] >= 0; k++) {
        with_begin(&it, (gmreal)gore_done[k], self, other);
        while ((i = with_next(&it))) {
            if (R(gm_var_get(i, VAR_done)) > 0.5f) bake_inst(i);
        }
        with_end(&it);
    }
}
static void gore_draw(Inst* self, Inst* other) { (void)self; (void)other; }

/* ------------------------------------------------------------------ DS lighting (v0.5 #3) */
/* PC: objLightingEngine (dream rooms) / objTutorialLight render coloured circles into a 500x288 surface every step
   (cleared near-white, each objLight subtracts merge_color(black,color,strength) with a radial falloff, the player
   (and in the tutorial enemies + hobo) subtract a c_gray halo) and subtract that surface from the screen:
   darkness with coloured spotlights. DS: the same model evaluated on a 64x48 grid (4x4 screen px per texel) into
   an A5I3 texture (alpha = darkness, 3-bit index = tint colour), rebuilt only when an input changes (view, light
   strength, halo positions), drawn by plat_nds.c as ONE screen quad (TEX_RADIAL id HM_DARK_TEXID).
   ~3 KB of RAM, ~0.3 ms per rebuild. */
#define HM_DARK_TEXID 30001
#define DARK_W 64
#define DARK_H 48
uint8_t hm_dark_tex[DARK_W * DARK_H] __attribute__((aligned(32)));
uint32_t hm_dark_ver;
/* tint palette (RGB15) indexed by the 3-bit "channels kept" code r|g<<1|b<<2 of the light colour */
const uint16_t hm_dark_pal[8] __attribute__((aligned(4))) = {   /* dim (9/31): the veil is mostly darkness */
    0x0000,                                   /* 0: black (plain darkness) */
    0x0009,                                   /* 1: red */
    0x0120,                                   /* 2: green */
    0x0129,                                   /* 3: yellow */
    0x2400,                                   /* 4: blue */
    0x2409,                                   /* 5: fuchsia */
    0x2520,                                   /* 6: aqua */
    0x2529,                                   /* 7: grey */
};

#define DARK_BASE 228                 /* surface clear value (PC ~252; a bit less for the small DSi screen) -> ~90% darkness outside the lights */
static uint8_t dark_fall[257];        /* (1 - sqrt(q/256)) * 255, q = d^2/r^2 * 256 */
static uint8_t dark_s[3][DARK_W * DARK_H];   /* subtract surface per channel (r,g,b) */
static int dark_floor_pct;            /* minimum light strength in %, per room (dream: the 3 masked men always lit) */

extern void gm_xform_pub(float wx, float wy, float* sx, float* sy);

/* subtract a radial circle of colour (cr,cg,cb) (0..255, already * strength) from the surface */
static void dark_circle(float wx, float wy, float wr, int cr, int cg, int cb) {
    if ((cr | cg | cb) <= 0 || wr <= 0) return;
    float sx, sy; gm_xform_pub(wx, wy, &sx, &sy);
    float sr = wr * gm_proj.s;
    int cx = (int)(sx * 4.0f), cy = (int)(sy * 4.0f), r = (int)(sr * 4.0f);   /* texel units, 4 fractional bits */
    if (r < 8) return;
    int x0 = (cx - r) >> 4, x1 = (cx + r) >> 4, y0 = (cy - r) >> 4, y1 = (cy + r) >> 4;
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > DARK_W - 1) x1 = DARK_W - 1; if (y1 > DARK_H - 1) y1 = DARK_H - 1;
    if (x0 > x1 || y0 > y1) return;
    int32_t r2 = r * r;
    int32_t inv = (int32_t)((256u << 16) / (uint32_t)r2);
    for (int ty = y0; ty <= y1; ty++) {
        int dy = (ty << 4) + 8 - cy;
        int base = ty * DARK_W;
        for (int tx = x0; tx <= x1; tx++) {
            int dx = (tx << 4) + 8 - cx;
            int32_t d2 = dx * dx + dy * dy;
            if (d2 >= r2) continue;
            int q = (int)(((int64_t)d2 * inv) >> 16); if (q > 256) q = 256;
            int f = dark_fall[q];
            int k = base + tx, v;
            v = dark_s[0][k] - ((cr * f) >> 8); dark_s[0][k] = (uint8_t)(v < 0 ? 0 : v);
            v = dark_s[1][k] - ((cg * f) >> 8); dark_s[1][k] = (uint8_t)(v < 0 ? 0 : v);
            v = dark_s[2][k] - ((cb * f) >> 8); dark_s[2][k] = (uint8_t)(v < 0 ? 0 : v);
        }
    }
}

static int light_strength_pct(Inst* i) {
    int s = (int)(R(gm_var_get(i, VAR_strength)) * 100.0f + 0.5f);
    if (s < dark_floor_pct) s = dark_floor_pct;
    return s > 100 ? 100 : s;
}

/* halo objects of the room's lighting object (PC: c_gray circle r=32..36) */
static int halo_objs(int tutorial, int* out) {
    int n = 0;
    out[n++] = OBJ_objPlayer;
    if (tutorial) { out[n++] = OBJ_objEnemy; out[n++] = OBJ_objTutorialHobo; }
    return n;
}

static uint32_t dark_inputs_hash(int tutorial) {
    uint32_t h = 2166136261u;
#define MIX(v) (h = (h ^ (uint32_t)(v)) * 16777619u)
    MIX((int)(GV_view_xview[0] * 0.5f)); MIX((int)(GV_view_yview[0] * 0.5f)); MIX((int)(GV_view_angle[0] * 1.0f));
    MIX((int)(GV_view_wview[0])); MIX(dark_floor_pct);
    for (const int16_t* d = gm_obj_desc[OBJ_objLight]; *d >= 0; d++)
        for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed && i->active) { MIX(light_strength_pct(i)); MIX((int)i->x); MIX((int)i->y); }
    int ho[4], nh = halo_objs(tutorial, ho);
    for (int k = 0; k < nh; k++)
        for (const int16_t* d = gm_obj_desc[ho[k]]; *d >= 0; d++)
            for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed && i->active) { MIX((int)(i->x * 0.5f)); MIX((int)(i->y * 0.5f)); }
#undef MIX
    return h;
}

static void dark_build(int tutorial) {
    static int init;
    if (!init) { for (int q = 0; q <= 256; q++) dark_fall[q] = (uint8_t)(q >= 256 ? 0 : (int)((1.0f - sqrtf(q / 256.0f)) * 255.0f)); init = 1; }
    /* from user tree 2026-11-05 */
    memset(dark_s, gm_room == RM_rmDream3 ? 176 : DARK_BASE, sizeof dark_s);   /* v1.7: Visitations (rmDream3) starts ~95% dark = black on a DSi LCD: ~70% veil there */
    for (const int16_t* d = gm_obj_desc[OBJ_objLight]; *d >= 0; d++)
        for (Inst* i = gm_obj_head[*d]; i; i = i->onext) {
            if (i->destroyed || !i->active) continue;
            int s = light_strength_pct(i);
            int32_t c = (int32_t)R(gm_var_get(i, VAR_color));
#ifndef __NDS__
            if (getenv("HM_DARKLOG")) { float sx, sy; gm_xform_pub(i->x, i->y, &sx, &sy);
                plat_log("light %.0f,%.0f -> %.1f,%.1f s=%d col=%06x r=%.0f projs=%.3f\n", i->x, i->y, sx, sy, s, (unsigned)c, R(gm_var_get(i, VAR_radius)), gm_proj.s); }
#endif
            dark_circle(i->x, i->y, R(gm_var_get(i, VAR_radius)),
                        (c & 255) * s / 100, ((c >> 8) & 255) * s / 100, ((c >> 16) & 255) * s / 100);
        }
    int ho[4], nh = halo_objs(tutorial, ho);
    for (int k = 0; k < nh; k++)
        for (const int16_t* d = gm_obj_desc[ho[k]]; *d >= 0; d++)
            for (Inst* i = gm_obj_head[*d]; i; i = i->onext)
                if (!i->destroyed && i->active) dark_circle(i->x, i->y, 34.0f, 128, 128, 128);
    /* screen - S  ~  screen*(1-a) + tint*a : a = max channel of S, tint = the channels S left alone */
    for (int k = 0; k < DARK_W * DARK_H; k++) {
        int r = dark_s[0][k], g = dark_s[1][k], b = dark_s[2][k];
        int m = (r + g + b) * 85 >> 8;     /* ~average: darkness */
        int a = (m * 31 + 127) / 255;
        int code = 0;
        int mx = r > g ? r : g; if (b > mx) mx = b;
        int t = mx - 70;                   /* a channel clearly below the strongest one is "kept" (light of that colour) */
        if (t > 0) { code = (r < t ? 1 : 0) | (g < t ? 2 : 0) | (b < t ? 4 : 0); if (code == 7) code = 0; }
        hm_dark_tex[k] = (uint8_t)((a << 3) | code);
    }
    hm_dark_ver++;
}

static void dark_draw_common(int tutorial) {
    static uint32_t last_hash; static int last_room = -1;
    uint32_t h = dark_inputs_hash(tutorial);
    if (h != last_hash || gm_room != last_room || !hm_dark_ver) { dark_build(tutorial); last_hash = h; last_room = gm_room; }
    DrawOp op; memset(&op, 0, sizeof op);
    op.op = OP_QUAD_TEX; op.blend = BLEND_NORMAL;
    op.tex.kind = TEX_RADIAL; op.tex.id = HM_DARK_TEXID;
    op.v[0] = (PVert){ 0, 0, 0, 0 };
    op.v[1] = (PVert){ 256, 0, DARK_W, 0 };
    op.v[2] = (PVert){ 256, 192, DARK_W, DARK_H };
    op.v[3] = (PVert){ 0, 192, 0, DARK_H };
    for (int k = 0; k < 4; k++) op.col[k] = 0xFFFFFF;   /* palette colours unmodulated */
    op.alpha = 1.0f;
    gm_emit_op(&op);
}
static void lighting_draw(Inst* self, Inst* other) {
    (void)self; (void)other;
    dark_floor_pct = (gm_room == RM_rmDream1 || gm_room == RM_rmDream2 || gm_room == RM_rmDream3) ? 40 : 0;
    dark_draw_common(0);
}
static void tutorial_light_draw(Inst* self, Inst* other) {
    (void)self; (void)other;
    dark_floor_pct = 0;
    dark_draw_common(1);
}

/* PC harness: HM_DARKDUMP=frame writes the darkness map as dark.ppm (alpha as grey, tint shown) */
#ifndef __NDS__
static void dark_dump_check(void) {
    static int f = -2; if (f == -2) { const char* e = getenv("HM_DARKDUMP"); f = e ? atoi(e) : -1; }
    extern int plat_frame_no(void);
    if (f < 0 || plat_frame_no() != f) return;
    FILE* fp = fopen("dark.ppm", "wb"); if (!fp) return;
    fprintf(fp, "P6\n%d %d\n255\n", DARK_W * 4, DARK_H * 4);
    for (int y = 0; y < DARK_H * 4; y++) for (int x = 0; x < DARK_W * 4; x++) {
        uint8_t t = hm_dark_tex[(y >> 2) * DARK_W + (x >> 2)]; int a = t >> 3; uint16_t p = hm_dark_pal[t & 7];
        int bg = 200;   /* light grey "floor" */
        uint8_t rgb[3];
        for (int c = 0; c < 3; c++) { int pc = ((p >> (5 * c)) & 31) << 3; rgb[c] = (uint8_t)((bg * (31 - a) + pc * a) / 31); }
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
    plat_log("dark map dumped (ver %u)\n", (unsigned)hm_dark_ver);
}
#endif

/* step: no surface drawing; only the dream-room dialogue / room transition of the original */
static void effector_set(int var, Value v) {
    for (const int16_t* d = gm_obj_desc[OBJ_objEffector]; *d >= 0; d++)
        for (Inst* e = gm_obj_head[*d]; e; e = e->onext) if (!e->destroyed && e->active) VSET(VSLOT(e, var), v);
}
static void lighting_step(Inst* self, Inst* other) {
    if (!TRUTHV(gm_var_get(self, VAR_on))) return;
    if (gm_room != RM_rmDream1 && gm_room != RM_rmDream2 && gm_room != RM_rmDream3) return;
    Inst* p = gm_first(OBJ_objPlayer);
    if (p == &gm_dummy || !(p->y < 148.0f)) return;
    for (const int16_t* d = gm_obj_desc[OBJ_objPlayer]; *d >= 0; d++)
        for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed && i->active) VSET(VSLOT(i, VAR_active), VR(0.0f));
    if (F_instance_exists((gmreal)OBJ_objPhoneConversation) > 0.5f) return;
    float reload = R(gm_var_get(self, VAR_reload));
    if (reload > 0) { VSET(VSLOT(self, VAR_reload), VR(reload - 1.0f)); return; }
    VSET(VSLOT(self, VAR_reload), VR(20.0f));
    if (v_cmp(gm_var_get(self, VAR_talk), gm_var_get(self, VAR_talks)) < 0) {
        (void)S_scrGetMessage(self, other, 1, (Value[]){ gm_var_get(self, VAR_talk) });
        for (const int16_t* d = gm_obj_desc[OBJ_objEffector]; *d >= 0; d++)
            for (Inst* e = gm_obj_head[*d]; e; e = e->onext) if (!e->destroyed && e->active) { e->image_xscale = 1.5f; e->image_yscale = 1.5f; }
        VSET(VSLOT(self, VAR_talk), VR(R(gm_var_get(self, VAR_talk)) + 1.0f));
    } else {
        if (gm_room == RM_rmDream1) effector_set(VAR_nextroom, VR((gmreal)RM_rmSequence1));
        if (gm_room == RM_rmDream2) effector_set(VAR_nextroom, VR((gmreal)RM_rmSequence5));
        if (gm_room == RM_rmDream3) effector_set(VAR_nextroom, VR((gmreal)RM_rmSequence9));
        effector_set(VAR_next, VR(1.0f));
        effector_set(VAR_fade, VR(1.0f));
        effector_set(VAR_newsong, VR(1.0f));
        effector_set(VAR_song, v_strz("\\DeepCover.mp3"));
    }
}



static void noop_event(Inst* self, Inst* other) { (void)self; (void)other; }
#ifndef __NDS__
static void lighting_draw_pc(Inst* s, Inst* o) { lighting_draw(s, o); dark_dump_check(); }
static void tutorial_light_draw_pc(Inst* s, Inst* o) { tutorial_light_draw(s, o); dark_dump_check(); }
#endif

void gm_native_init(void) {
#if (defined(__NDS__) || defined(__3DS__)) && defined(OBJ_objScanlines)
    /* CRT scanline overlay: 100+ full-screen quads per frame, purely cosmetic -> skipped on DS (and 3DS) */
    gm_set_event_override(OBJ_objScanlines, 8, 0, noop_event);
    gm_set_event_override(OBJ_objScanlines, 8, 64, noop_event);
    gm_set_event_override(OBJ_objScanlines, 8, 75, noop_event);
#endif
    gm_set_event_override(OBJ_objGoreSurface, 8, 76, gore_predraw);
    gm_set_event_override(OBJ_objGoreSurface, 8, 0, gore_draw);
    int ds_light = 1;
#if !defined(__NDS__) && !defined(__3DS__)
    ds_light = getenv("HM_DSLIGHT") != NULL;   /* PC harness: the original surface lighting unless asked */
#endif
    if (ds_light) {
#if defined(__NDS__) || defined(__3DS__)
        gm_set_event_override(OBJ_objLightingEngine, 8, 0, lighting_draw);
        gm_set_event_override(OBJ_objTutorialLight, 8, 0, tutorial_light_draw);
#else
        gm_set_event_override(OBJ_objLightingEngine, 8, 0, lighting_draw_pc);
        gm_set_event_override(OBJ_objTutorialLight, 8, 0, tutorial_light_draw_pc);
#endif
        gm_set_event_override(OBJ_objLightingEngine, 3, 0, lighting_step);     /* dream-room dialogue logic only */
        gm_set_event_override(OBJ_objTutorialLight, 3, 0, noop_event);         /* light surface + dust particles: visual only */
    }
    { extern void gm_lvl_c_init(void); gm_lvl_c_init(); }   /* v0.7 LEVELS-C (runtime/gm_lvl_c.c) */
    { extern void gm_lvl_b_init(void); gm_lvl_b_init(); }   /* v0.7 LEVELS-B (runtime/gm_lvl_b.c) */
    { extern void gm_gov_init(void); gm_gov_init(); }       /* v1.5 SWEEP (runtime/gm_perf_gov.c) */
}

extern int gm_crowd_draw_simple(Inst* in);
int gm_native_draw_override(Inst* in) { return gm_crowd_draw_simple(in); }
