/* gm_collide.c - bounding boxes, precise collisions, collision events (GMS1.4 compat mode) */
#include "gm_rt.h"
#include "gm_spk.h"
#include "gm_mem.h"
static inline uint32_t fbits(float f) { union { float f; uint32_t u; } u; u.f = f; return u.u; }

static inline int iround(float v) { return (int)gm_iround(v); }

/* exact cos/sin of an angle in degrees, cached for the last angle (loops test the same rotated mask many times) */
static void rot_cs(float deg, float* c, float* s) {
    static uint32_t lastb = 0; static float lc = 1.0f, ls = 0.0f;
    uint32_t b = fbits(deg);
    if (b != lastb) { float a = deg * 0.017453292519943f; lc = cosf(a); ls = sinf(a); lastb = b; }
    *c = lc; *s = ls;
}

static int mask_sprite(Inst* in) {
    int s = in->mask_index >= 0 ? in->mask_index : in->sprite_index;
    return spr_exists(s) && pak_sprites[s].nframes > 0 ? s : -1;
}

/* compute bbox at position (x,y). The position-independent terms are cached for the last few
   (mask, scale, angle) combinations: loops that move one instance around (line-of-sight scripts) reuse them. */
typedef struct { uint32_t k[4]; int rot; float a, w, b, h; float cxmin, cxmax, symin, symax, cymin, cymax, sxmin, sxmax; } BBConst;
static BBConst bbc[4] = { { { 0xFFFFFFFFu } }, { { 0xFFFFFFFFu } }, { { 0xFFFFFFFFu } }, { { 0xFFFFFFFFu } } }; static int bbc_next;
static const BBConst* bb_const(Inst* in, int s) {
    uint32_t k0 = (uint32_t)s, k1 = fbits(in->image_xscale), k2 = fbits(in->image_yscale), k3 = fbits(in->image_angle);
    for (int q = 0; q < 4; q++) { BBConst* c = &bbc[q]; if (c->k[0] == k0 && c->k[1] == k1 && c->k[2] == k2 && c->k[3] == k3 && c->k[0] != 0xFFFFFFFFu) return c; }
    BBConst* c = &bbc[bbc_next]; bbc_next = (bbc_next + 1) & 3;
    c->k[0] = k0; c->k[1] = k1; c->k[2] = k2; c->k[3] = k3;
    const PakSprite* sp = &pak_sprites[s];
    float xs = in->image_xscale, ys = in->image_yscale;
    if (in->image_angle == 0) {
        float width = (sp->bbr + 1) - sp->bbl, height = (sp->bbb + 1) - sp->bbt;
        c->rot = 0;
        c->a = xs * (sp->bbl - sp->xo); c->w = xs * width;
        c->b = ys * (sp->bbt - sp->yo); c->h = ys * height;
    } else {
        float xmin = xs * (sp->bbl - sp->xo), xmax = xs * (sp->bbr - sp->xo + 1);
        float ymin = ys * (sp->bbt - sp->yo), ymax = ys * (sp->bbb - sp->yo + 1);
        float cc, ss, t; rot_cs(in->image_angle, &cc, &ss);
        float cxmax = cc * xmax, cxmin = cc * xmin, symax = ss * ymax, symin = ss * ymin;
        if (cxmax < cxmin) { t = cxmin; cxmin = cxmax; cxmax = t; }
        if (symax < symin) { t = symin; symin = symax; symax = t; }
        float cymax = cc * ymax, cymin = cc * ymin, sxmax = ss * xmax, sxmin = ss * xmin;
        if (cymax < cymin) { t = cymin; cymin = cymax; cymax = t; }
        if (sxmax < sxmin) { t = sxmin; sxmin = sxmax; sxmax = t; }
        c->rot = 1;
        c->cxmin = cxmin; c->cxmax = cxmax; c->symin = symin; c->symax = symax;
        c->cymin = cymin; c->cymax = cymax; c->sxmin = sxmin; c->sxmax = sxmax;
    }
    return c;
}
static int bbox_at(Inst* in, float x, float y, IBox* bb) {
    int s = mask_sprite(in);
    if (s < 0) return 0;
    const BBConst* c = bb_const(in, s);
    if (!c->rot) {
        int l = iround(x + c->a);
        int r = iround(l + c->w);
        if (l > r) { int t = l; l = r; r = t; }
        int t = iround(y + c->b);
        int b = iround(t + c->h);
        if (t > b) { int q = t; t = b; b = q; }
        bb->l = l; bb->r = r - 1; bb->t = t; bb->b = b - 1;
    } else {
        bb->l = gm_ifloor(x + c->cxmin + c->symin + 0.5f);
        bb->r = gm_ifloor(x + c->cxmax + c->symax - 0.5f);
        bb->t = gm_ifloor(y + c->cymin - c->sxmax + 0.5f);
        bb->b = gm_ifloor(y + c->cymax - c->sxmin - 0.5f);
    }
    return 1;
}

/* cached bbox at the instance's own position */
static int bbox_cached(Inst* in, IBox* bb) {
    uint32_t k0 = fbits(in->x), k1 = fbits(in->y), k2 = (uint32_t)in->sprite_index ^ ((uint32_t)in->mask_index << 16),
             k3 = fbits(in->image_xscale), k4 = fbits(in->image_yscale), k5 = fbits(in->image_angle);
    if (in->bbvalid && in->bbk[0] == k0 && in->bbk[1] == k1 && in->bbk[2] == k2 && in->bbk[3] == k3 && in->bbk[4] == k4 && in->bbk[5] == k5) {
        if (in->bbvalid == 2) return 0;
        bb->l = in->bbl; bb->t = in->bbt; bb->r = in->bbr; bb->b = in->bbb; return 1;
    }
    in->bbk[0] = k0; in->bbk[1] = k1; in->bbk[2] = k2; in->bbk[3] = k3; in->bbk[4] = k4; in->bbk[5] = k5;
    if (!bbox_at(in, in->x, in->y, bb)) { in->bbvalid = 2; return 0; }
    in->bbl = bb->l; in->bbt = bb->t; in->bbr = bb->r; in->bbb = bb->b; in->bbvalid = 1;
    return 1;
}
int gm_inst_bbox(Inst* in, IBox* bb) { return bbox_cached(in, bb); }
static inline int box_overlap(const IBox* a, const IBox* b) {
    return !(b->l >= a->r + 1 || b->r + 1 <= a->l || b->t >= a->b + 1 || b->b + 1 <= a->t);
}

static inline int mask_bit(int s, int img, int xx, int yy) {
    const PakSprite* sp = &pak_sprites[s];
    if (xx < 0 || yy < 0 || xx >= sp->w || yy >= sp->h) return 0;
    const uint8_t* m = spr_mask(s, img);
    if (!m) return xx >= sp->bbl && xx <= sp->bbr && yy >= sp->bbt && yy <= sp->bbb;
    int stride = (sp->w + 7) >> 3;
    return (m[yy * stride + (xx >> 3)] >> (xx & 7)) & 1;
}

static int bbox_cached(Inst* in, IBox* bb);
/* v1.5 LOGIC: shapes are built in two steps. make_shape_lite = mask sprite, bbox, rotation flag, full-mask flag (all the
   bbox overlap test and the full-rectangle shortcut need); shape_complete = the mask-texel mapping (image index, rounded
   position, scale reciprocals, rotation sin/cos), only needed by the per-pixel test (shapes_collide completes lazily). */
typedef struct { int s, img; float x, y, xs, ys, cc, ss; int rot, full; IBox bb; Inst* src; float sx, sy; int done; } ColShape;

static inline int make_shape_lite(Inst* in, float x, float y, ColShape* c) {
    c->s = mask_sprite(in);
    if (c->s < 0) return 0;
    if (fbits(x) == fbits(in->x) && fbits(y) == fbits(in->y)) bbox_cached(in, &c->bb);
    else bbox_at(in, x, y, &c->bb);
    c->rot = (fbits(in->image_angle) & 0x7FFFFFFFu) != 0;
    c->full = pak_sprites[c->s].maskfull;
    c->src = in; c->sx = x; c->sy = y; c->done = 0;
    return 1;
}
static void shape_complete(ColShape* c) {
    Inst* in = c->src; float x = c->sx, y = c->sy;
    const PakSprite* sp = &pak_sprites[c->s];
    int n = sp->nframes;
    int img = (int)in->image_index;
    if (sp->sepmasks && n > 0) { img %= n; if (img < 0) img += n; } else img = 0;
    c->img = img;
    c->x = (float)iround(x); c->y = (float)iround(y);
    {   uint32_t bx = fbits(in->image_xscale), by = fbits(in->image_yscale);
        c->xs = (bx == 0x3F800000u || !(bx & 0x7FFFFFFFu)) ? 1.0f : 1.0f / in->image_xscale;
        c->ys = (by == 0x3F800000u || !(by & 0x7FFFFFFFu)) ? 1.0f : 1.0f / in->image_yscale; }
    if (c->rot) { float cc, ss; rot_cs(in->image_angle, &cc, &ss); c->cc = cc; c->ss = -ss; }
    c->done = 1;
}
static int make_shape(Inst* in, float x, float y, ColShape* c) {
    if (!make_shape_lite(in, x, y, c)) return 0;
    shape_complete(c);
    return 1;
}

static inline int shape_hit(const ColShape* c, float i, float j) {
    const PakSprite* sp = &pak_sprites[c->s];
    float xx, yy;
    if (!c->rot) { xx = (i - c->x) * c->xs + sp->xo; yy = (j - c->y) * c->ys + sp->yo; }
    else {
        xx = (c->cc * (i - c->x) + c->ss * (j - c->y)) * c->xs + sp->xo;
        yy = (c->cc * (j - c->y) - c->ss * (i - c->x)) * c->ys + sp->yo;
    }
    if (xx < 0 || yy < 0 || xx >= sp->w || yy >= sp->h) return 0;
    return mask_bit(c->s, c->img, (int)xx, (int)yy);
}

/* affine map from room pixel (i,j) to mask texel, in 16.16 fixed point:
   xx = x0 + i*ai + j*aj, yy = y0 + i*bi + j*bj  (same formula as shape_hit) */
typedef struct { int32_t x0, ai, aj, y0, bi, bj; int w, h, stride, bl, bt, br, bb; const uint8_t* m; } ShapeFx;
static void shape_fx(const ColShape* c, ShapeFx* f, int l, int t) {
    const PakSprite* sp = &pak_sprites[c->s];
    float ai, aj, bi, bj, x0, y0;
    if (!c->rot && fbits(c->xs) == 0x3F800000u && fbits(c->ys) == 0x3F800000u) {
        /* v1.3 logic: unrotated, unscaled: the float formulas below give exactly these integers (small whole
           numbers times 1.0 / 65536), without ~20 soft-float calls */
        f->ai = 65536; f->aj = 0; f->bi = 0; f->bj = 65536;
        f->x0 = (int32_t)((uint32_t)((int32_t)sp->xo - (int32_t)c->x + l) << 16);
        f->y0 = (int32_t)((uint32_t)((int32_t)sp->yo - (int32_t)c->y + t) << 16);
        f->w = sp->w; f->h = sp->h; f->stride = (sp->w + 7) >> 3;
        f->bl = sp->bbl; f->bt = sp->bbt; f->br = sp->bbr; f->bb = sp->bbb;
        f->m = spr_mask(c->s, c->img);
        return;
    }
    if (!c->rot) {
        ai = c->xs; aj = 0; bi = 0; bj = c->ys;
        x0 = sp->xo - c->x * c->xs; y0 = sp->yo - c->y * c->ys;
    } else {
        ai = c->cc * c->xs; aj = c->ss * c->xs; bi = -c->ss * c->ys; bj = c->cc * c->ys;
        x0 = sp->xo - (c->cc * c->x + c->ss * c->y) * c->xs;
        y0 = sp->yo - (c->cc * c->y - c->ss * c->x) * c->ys;
    }
    f->ai = (int32_t)(ai * 65536.0f); f->aj = (int32_t)(aj * 65536.0f);
    f->bi = (int32_t)(bi * 65536.0f); f->bj = (int32_t)(bj * 65536.0f);
    /* origin at room pixel (l,t): keeps the fixed-point values small */
    f->x0 = (int32_t)((x0 + (float)l * ai + (float)t * aj) * 65536.0f);
    f->y0 = (int32_t)((y0 + (float)l * bi + (float)t * bj) * 65536.0f);
    f->w = sp->w; f->h = sp->h; f->stride = (sp->w + 7) >> 3;
    f->bl = sp->bbl; f->bt = sp->bbt; f->br = sp->bbr; f->bb = sp->bbb;
    f->m = spr_mask(c->s, c->img);
}
static inline int fx_hit(const ShapeFx* f, int32_t xx, int32_t yy) {
    if (xx < 0 || yy < 0) return 0;
    int ix = xx >> 16, iy = yy >> 16;
    if (ix >= f->w || iy >= f->h) return 0;
    if (!f->m) return ix >= f->bl && ix <= f->br && iy >= f->bt && iy <= f->bb;
    return (f->m[iy * f->stride + (ix >> 3)] >> (ix & 7)) & 1;
}

static int shapes_collide(const ColShape* a, const ColShape* b) {
    const IBox* b1 = &a->bb; const IBox* b2 = &b->bb;
    if (b2->l >= b1->r + 1) return 0;
    if (b2->r + 1 <= b1->l) return 0;
    if (b2->t >= b1->b + 1) return 0;
    if (b2->b + 1 <= b1->t) return 0;
    if (a->full && b->full && !a->rot && !b->rot) return 1;
    if (!a->done) shape_complete((ColShape*)a);
    if (!b->done) shape_complete((ColShape*)b);
    int l = b1->l > b2->l ? b1->l : b2->l, r = b1->r < b2->r ? b1->r : b2->r;
    int t = b1->t > b2->t ? b1->t : b2->t, bt = b1->b < b2->b ? b1->b : b2->b;
    /* per-pixel test with the mask coordinates stepped in 16.16 fixed point (no soft-float per pixel) */
    ShapeFx fa, fb; shape_fx(a, &fa, l, t); shape_fx(b, &fb, l, t);
    for (int i = l; i <= r; i++) {
        int di = i - l;
        int32_t axx = fa.x0 + di * fa.ai, ayy = fa.y0 + di * fa.bi;
        int32_t bxx = fb.x0 + di * fb.ai, byy = fb.y0 + di * fb.bi;
        for (int j = t; j <= bt; j++) {
            if (fx_hit(&fa, axx, ayy) && fx_hit(&fb, bxx, byy)) return 1;
            axx += fa.aj; ayy += fa.bj; bxx += fb.aj; byy += fb.bj;
        }
    }
    return 0;
}
#ifndef __NDS__
static int shapes_collide_float(const ColShape* a, const ColShape* b) {
    const IBox* b1 = &a->bb; const IBox* b2 = &b->bb;
    if (b2->l >= b1->r + 1 || b2->r + 1 <= b1->l || b2->t >= b1->b + 1 || b2->b + 1 <= b1->t) return 0;
    if (a->full && b->full && !a->rot && !b->rot) return 1;
    int l = b1->l > b2->l ? b1->l : b2->l, r = b1->r < b2->r ? b1->r : b2->r;
    int t = b1->t > b2->t ? b1->t : b2->t, bt = b1->b < b2->b ? b1->b : b2->b;
    for (int i = l; i <= r; i++)
        for (int j = t; j <= bt; j++)
            if (shape_hit(a, (float)i, (float)j) && shape_hit(b, (float)i, (float)j)) return 1;
    return 0;
}
long gm_shapecheck_n, gm_shapecheck_bad;
static int shapes_collide_chk(const ColShape* a, const ColShape* b) {
    int r = shapes_collide(a, b);
    if (!a->done) shape_complete((ColShape*)a);
    if (!b->done) shape_complete((ColShape*)b);
    static int on = -1; if (on < 0) on = getenv("HM_GRIDCHECK") != NULL;
    if (on) { gm_shapecheck_n++; if (shapes_collide_float(a, b) != r) gm_shapecheck_bad++; }
    return r;
}
#define shapes_collide shapes_collide_chk
#endif

int gm_collide_at(Inst* a, gmreal x, gmreal y, Inst* b) {
    if (a == b || a->destroyed || b->destroyed) return 0;
    ColShape sa, sb;
    if (!make_shape(a, x, y, &sa) || !make_shape(b, b->x, b->y, &sb)) return 0;
    return shapes_collide(&sa, &sb);
}
int gm_collide(Inst* a, Inst* b) { return gm_collide_at(a, a->x, a->y, b); }


/* ------------------------------------------------------------ uniform spatial grid
   Instances that cannot move by themselves (no step/collision events, no speed/path, no pending alarm)
   are bucketed into 64px cells; everything else is kept in a short dynamic list. Static entries are
   re-validated (bbox inputs compared bit-exactly) once per step and the grid is rebuilt when one moved,
   when a static instance is freed or when the room changes. Instances created after the build are
   found by walking the creation list backwards from its tail. */
#define GSH 6
typedef struct { Inst* in; uint32_t k[6]; } GStat;
static int g_w, g_h, g_built, g_dirty = 1, g_check;
static uint32_t g_room_gen, g_serial, g_stamp, g_rebuild_frame; static int g_nabs;
static int* g_cstart; static Inst** g_cell; static int g_ncell_cap, g_cell_cap;
static GStat* g_stat; static int g_nstat, g_stat_cap;
static Inst** g_dyn; static int g_ndyn, g_dyn_cap;
/* v1.5 LOGIC: compact list of the dynamic instances with solid != 0 (place_free scanned every dynamic instance's `solid`
   field on every call). Kept exact by gm_solid_changed() (every write of Instance.solid goes through gm_set_solid). */
static Inst** g_dsol; static int g_ndsol, g_dsol_cap; static int32_t* g_dsx;   /* g_dsx[gdyn] = index in g_dsol or -1 */
/* v2.3 OOM: g_dsx is indexed by gdyn, so its real length must be known - it is no longer assumed to equal
   g_dyn_cap, because the grow can fail. Every g_dsx access is bounded by g_dsx_cap. */
static int g_dsx_cap;
static inline int dsol_grow(void) {
    if (g_ndsol < g_dsol_cap && g_dsol) return 1;
    return GM_GROWM(g_dsol, g_dsol_cap, g_ndsol + 1, Inst*, 64);
}
static inline int dsx_have(int gd) { return g_dsx && gd >= 0 && gd < g_dsx_cap; }
/* v2.3 OOM: set when the per-cell static arrays could not be allocated - every instance then goes into the
   dynamic list, which every query scans in full (slower, same results). Cleared at the next room switch, once
   gm_mem_room_switch() has released the caches, so one tight room does not slow the rest of the session down. */
static int g_nostatic;
void gm_grid_lowmem_reset(void) { if (g_nostatic) { g_nostatic = 0; g_dirty = 1; } }
static inline void dyn_added(Inst* i) {   /* i->gdyn just set */
    if (g_dsx_cap < g_dyn_cap || !g_dsx) GM_GROWM(g_dsx, g_dsx_cap, g_dyn_cap, int32_t, 128);
    if (!dsx_have(i->gdyn)) return;        /* out of RAM: this instance is simply not in the solid index */
    g_dsx[i->gdyn] = -1;
    if (i->solid) { if (!dsol_grow()) return; g_dsx[i->gdyn] = g_ndsol; g_dsol[g_ndsol++] = i; }
}
static inline void dsol_remove_at(int gd) {
    if (!dsx_have(gd)) return;
    int pos = g_dsx[gd]; if (pos < 0 || pos >= g_ndsol) return;
    Inst* last = g_dsol[--g_ndsol]; g_dsol[pos] = last; if (dsx_have(last->gdyn)) g_dsx[last->gdyn] = pos; g_dsx[gd] = -1;
}
uint32_t gm_solid_epoch;
void gm_solid_changed(Inst* i) {
    int gd = i->gdyn;
    if (gd < 0 || gd >= g_ndyn || g_dyn[gd] != i) return;
    if (!dsx_have(gd)) return;
    if (i->solid) { if (g_dsx[gd] < 0) { if (!dsol_grow()) return; g_dsx[gd] = g_ndsol; g_dsol[g_ndsol++] = i; } }
    else dsol_remove_at(gd);
}
static int16_t* g_dyn_obj; static int16_t* g_cell_obj;   /* object index per entry: family filtering without touching Inst */
static IBox* g_cell_bb;   /* v0.7 perf: bbox per static cell entry (statics cannot move): overlap prefilter without touching Inst */
static int g_pf; static IBox g_pfbox;   /* prefilter request for the next g_query_f (see g_query_box) */
static Inst** g_out; static int g_nout, g_out_cap;   /* query result buffer */
extern uint32_t gm_room_gen;
extern uint32_t gm_serial_counter(void);
extern uint32_t gm_frame;
static uint8_t g_objmovable[GM_NUM_OBJECTS]; static int g_objinit;

static inline void gkey(Inst* in, uint32_t* k) {
    k[0] = fbits(in->x); k[1] = fbits(in->y); k[2] = (uint32_t)in->sprite_index ^ ((uint32_t)in->mask_index << 16);
    k[3] = fbits(in->image_xscale); k[4] = fbits(in->image_yscale); k[5] = fbits(in->image_angle);
}
static void g_objs_init(void) {
    for (int o = 0; o < GM_NUM_OBJECTS; o++) {
        int mv = 0;
        for (const GMEvEntry* e = gm_objects[o].events; e->type >= 0; e++) {
            if (e->type == EV_STEP || e->type == EV_KEYBOARD || e->type == EV_MOUSE || e->type == EV_KEYPRESS || e->type == EV_KEYRELEASE) mv = 1;
            if (e->type == EV_OTHER && (e->num == 7 || e->num == 0 || e->num == 8)) mv = 1;   /* animation end / outside / path end */
        }
        if (gm_objects[o].cols && gm_objects[o].cols[0].obj >= 0) mv = 1;
        g_objmovable[o] = (uint8_t)mv;
    }
    g_objinit = 1;
}
static inline int g_can_static(Inst* in) {
    return !g_objmovable[in->obj] && !in->pad2[0] && !in->alarm_mask && in->path_index < 0 && !in->destroyed &&
           !(fbits(in->hspeed) & 0x7FFFFFFFu) && !(fbits(in->vspeed) & 0x7FFFFFFFu) &&
           !(fbits(in->friction) & 0x7FFFFFFFu) && !(fbits(in->gravity) & 0x7FFFFFFFu);
}
static inline void g_cellrange(int l, int t, int r, int b, int* cx0, int* cy0, int* cx1, int* cy1) {
    int a = l >> GSH, c = r >> GSH, d = t >> GSH, e = b >> GSH;
    if (a < 0) a = 0; if (a >= g_w) a = g_w - 1; if (c < 0) c = 0; if (c >= g_w) c = g_w - 1;
    if (d < 0) d = 0; if (d >= g_h) d = g_h - 1; if (e < 0) e = 0; if (e >= g_h) e = g_h - 1;
    *cx0 = a; *cx1 = c; *cy0 = d; *cy1 = e;
}
#ifdef HM_LCOUNT
long lq_builds, lq_build_dirty, lq_build_room, lq_build_moved;
#endif
static void g_build(void) {
#ifdef HM_LCOUNT
    lq_builds++; if (g_dirty) lq_build_dirty++;
#endif
    if (!g_objinit) g_objs_init();
    g_w = (gm_room_width >> GSH) + 2; g_h = (gm_room_height >> GSH) + 2;
    if (g_w < 1) g_w = 1; if (g_h < 1) g_h = 1;
    if (g_w > 256) g_w = 256; if (g_h > 256) g_h = 256;
    int nc = g_w * g_h;
    /* v2.3 OOM: the cell-start table must cover nc+1 cells. If it cannot grow, fall back to a coarser grid that
       does fit (down to 1x1): g_cellrange() clamps every bbox to g_w/g_h, so a coarser grid returns MORE
       candidates, never fewer - collisions stay exact, only the query gets slower. */
    if (nc + 1 > g_ncell_cap || !g_cstart) {
        static int* cs_heap; static int cs_heap_cap;     /* only this is ever reallocated */
        static int cs_min[2];                            /* last resort, so g_cstart is never NULL */
        if (GM_GROW(cs_heap, cs_heap_cap, nc + 1, int)) { g_cstart = cs_heap; g_ncell_cap = cs_heap_cap; }
        else {
            if (cs_heap && cs_heap_cap >= 2) { g_cstart = cs_heap; g_ncell_cap = cs_heap_cap; }
            else { g_cstart = cs_min; g_ncell_cap = 2; }
            while (nc + 1 > g_ncell_cap && (g_w > 1 || g_h > 1)) {
                if (g_w >= g_h) g_w = (g_w + 1) / 2; else g_h = (g_h + 1) / 2;
                nc = g_w * g_h;
            }
        }
    }
    memset(g_cstart, 0, (nc + 1) * sizeof(int));
    g_nstat = 0; g_ndyn = 0; g_ndsol = 0;
    int pending = 0;
    for (Inst* i = gm_inst_head; i; i = i->next) {
        IBox bb;
        i->gstate = 0; i->gdyn = -1;
        /* v2.3 OOM: a static table that cannot grow sends the instance down the dynamic path instead (every query
           scans the whole dynamic list, so the candidate set stays a superset: collisions remain exact, the query
           is only slower). Nothing is ever written past an array. */
        int as_static = !g_nostatic && g_can_static(i) && bbox_cached(i, &bb);
        if (as_static && (g_nstat >= g_stat_cap || !g_stat) && !GM_GROWM(g_stat, g_stat_cap, g_nstat + 1, GStat, 256)) as_static = 0;
        if (as_static) {
            GStat* st = &g_stat[g_nstat++]; st->in = i; gkey(i, st->k);
            i->gstate = 1;
            int cx0, cy0, cx1, cy1; g_cellrange(bb.l, bb.t, bb.r, bb.b, &cx0, &cy0, &cx1, &cy1);
            for (int cy = cy0; cy <= cy1; cy++) for (int cx = cx0; cx <= cx1; cx++) g_cstart[cy * g_w + cx + 1]++;
        } else {
            if (i->alarm_mask && !g_objmovable[i->obj] && !i->pad2[0]) pending = 1;
            if ((g_ndyn >= g_dyn_cap || !g_dyn || !g_dyn_obj) &&
                !GM_GROW2M(g_dyn, g_dyn_obj, g_dyn_cap, g_ndyn + 1, Inst*, int16_t, 128)) continue;   /* truly out of RAM */
            i->gdyn = g_ndyn; g_dyn_obj[g_ndyn] = i->obj; g_dyn[g_ndyn++] = i; dyn_added(i);
        }
    }
    for (int c = 0; c < nc; c++) g_cstart[c + 1] += g_cstart[c];
    int tot = g_cstart[nc];
    /* v2.3 OOM: g_cstart's prefix sums and the g_cell arrays must agree, or a query reads past g_cell. So a cell
       array that cannot hold `tot` entries is not patched up - the whole build is redone with every instance
       dynamic (6 bytes each instead of 14 bytes per cell entry, and every query scans that list in full, so the
       candidate set is still a superset and collisions stay exact). One retry, then give up on statics. */
    if (tot > g_cell_cap || !g_cell || !g_cell_obj || !g_cell_bb) {
        static int cap_a, cap_b, cap_c;                /* one cap per array; g_cell_cap = their minimum */
        int need = tot + 64;
        GM_GROWM(g_cell, cap_a, need, Inst*, 256);
        GM_GROWM(g_cell_obj, cap_b, need, int16_t, 256);
        GM_GROWM(g_cell_bb, cap_c, need, IBox, 256);
        g_cell_cap = cap_a; if (cap_b < g_cell_cap) g_cell_cap = cap_b; if (cap_c < g_cell_cap) g_cell_cap = cap_c;
        if (!g_cell || !g_cell_obj || !g_cell_bb) g_cell_cap = 0;
        if (tot > g_cell_cap) {
            if (!g_nostatic) { g_nostatic = 1; g_build(); return; }
            g_nstat = 0; memset(g_cstart, 0, (nc + 1) * sizeof(int)); tot = 0;
        }
    }
    /* fill (use a running cursor per cell: reuse g_out as a temporary int array) */
    static int* cur; static int curcap;
    if ((nc > curcap || !cur) && !GM_GROW(cur, curcap, nc, int)) { g_nstat = 0; tot = 0; memset(g_cstart, 0, (nc + 1) * sizeof(int)); }
    if (cur && curcap >= nc) memcpy(cur, g_cstart, nc * sizeof(int));
    for (int k = 0; k < g_nstat; k++) {
        Inst* i = g_stat[k].in; IBox bb; bbox_cached(i, &bb);
        int cx0, cy0, cx1, cy1; g_cellrange(bb.l, bb.t, bb.r, bb.b, &cx0, &cy0, &cx1, &cy1);
        for (int cy = cy0; cy <= cy1; cy++) for (int cx = cx0; cx <= cx1; cx++) { int q = cur[cy * g_w + cx]++; g_cell[q] = i; g_cell_obj[q] = i->obj; g_cell_bb[q] = bb; }
    }
    g_serial = gm_serial_counter(); g_nabs = 0;
    g_room_gen = gm_room_gen;
    g_built = 1; g_dirty = 0; g_check = 0;
    g_rebuild_frame = pending ? gm_frame + 20 : 0;   /* promote instances whose start-up alarms are still pending */
}
/* called by the step loop once per step */
void gm_grid_step(void) { g_check = 1; if (g_rebuild_frame && gm_frame >= g_rebuild_frame) g_dirty = 1;
#ifdef HM_LCOUNT
    if (gm_frame % 200 == 0 && gm_room >= 0) { int ds = 0; for (int k = 0; k < g_ndyn; k++) if (g_dyn[k]->solid) ds++;
        fprintf(stderr, "CENSUS f%u %s inst %d stat %d dyn %d dynsolid %d\n", gm_frame, gm_room_names[gm_room], gm_instance_count, g_nstat, g_ndyn, ds); }
#endif
}
/* called before an instance is freed */
void gm_grid_forget(Inst* in) {
    if (in->gstate == 1) { g_dirty = 1; in->gstate = 0; }
    if (in->gdyn >= 0 && in->gdyn < g_ndyn && g_dyn[in->gdyn] == in) {
        dsol_remove_at(in->gdyn);
        --g_ndyn; Inst* last = g_dyn[g_ndyn]; g_dyn[in->gdyn] = last; g_dyn_obj[in->gdyn] = g_dyn_obj[g_ndyn];
        if (dsx_have(in->gdyn) && dsx_have(g_ndyn)) g_dsx[in->gdyn] = g_dsx[g_ndyn];   /* v2.3 OOM: bounded */
        last->gdyn = in->gdyn;
    }
    in->gdyn = -1;
}
static void g_ensure(void) {
    if (!g_built || g_dirty || g_room_gen != gm_room_gen) { g_build(); return; }
    if (g_check) {
        g_check = 0;
        for (int k = 0; k < g_nstat; k++) {
            GStat* st = &g_stat[k]; Inst* i = st->in;
            uint32_t kk[6]; gkey(i, kk);
            if (kk[0] != st->k[0] || kk[1] != st->k[1] || kk[2] != st->k[2] || kk[3] != st->k[3] || kk[4] != st->k[4] || kk[5] != st->k[5]) {
                i->pad2[0] = 1;   /* moved by someone else: never static again */
#ifdef HM_LCOUNT
                lq_build_moved++; fprintf(stderr, "MOVED %s f%u\n", gm_objects[i->obj].name, gm_frame);
#endif
                g_build(); return;
            }
        }
    }
}
static inline void g_push(Inst* i) {
    if ((g_nout >= g_out_cap || !g_out) && !GM_GROWM(g_out, g_out_cap, g_nout + 1, Inst*, 256)) return;   /* v2.3 OOM */
    g_out[g_nout++] = i;
}
/* candidates whose bbox may intersect [l,r]x[t,b] (static ones are pre-filtered by cell, dynamic ones are all
   returned); fam (optional): object-family bitset, entries of other objects are skipped without touching them */
#ifdef HM_LCOUNT
long lq_total, lq_so, lq_fam, lq_nofam, lq_out, lq_dyn_scanned, lq_cg_calls, lq_cg_cand, lq_cg_pass, lq_cg_pairs, lq_gp_calls, lq_gp_cand, lq_line, lq_lkcalls, lq_ens;
#endif
extern long gm_gridcheck_bad;
static int g_solidonly;   /* v0.9 perf-logic: next g_query_f may drop candidates with solid == 0 (place_free) */
static int g_query_f(int l, int t, int r, int b, const uint32_t* fam) {
    g_ensure();
#ifdef HM_LCOUNT
    lq_total++; if (g_solidonly) lq_so++; else if (fam) lq_fam++; else lq_nofam++; lq_dyn_scanned += g_ndyn;
#endif
    g_nout = 0;
    int pf = g_pf; g_pf = 0;
    int so = g_solidonly; g_solidonly = 0;
    uint32_t st = ++g_stamp;
    int cx0, cy0, cx1, cy1; g_cellrange(l, t, r, b, &cx0, &cy0, &cx1, &cy1);
    /* v0.9 perf-logic: instances created since the build are appended to the dynamic list once (they were walked
       from the list tail by every query); same candidate set, the rebuild threshold is unchanged */
    if (gm_inst_tail && gm_inst_tail->serial > g_serial) {
        uint32_t top = gm_inst_tail->serial;
        for (Inst* i = gm_inst_tail; i && i->serial > g_serial; i = i->prev) {
            if (i->gdyn >= 0 && i->gdyn < g_ndyn && g_dyn[i->gdyn] == i) continue;
            if ((g_ndyn >= g_dyn_cap || !g_dyn || !g_dyn_obj) &&
                !GM_GROW2M(g_dyn, g_dyn_obj, g_dyn_cap, g_ndyn + 1, Inst*, int16_t, 128)) { g_dirty = 1; break; }   /* v2.3 OOM: rebuild instead */
            i->gdyn = g_ndyn; g_dyn_obj[g_ndyn] = i->obj; g_dyn[g_ndyn++] = i; dyn_added(i);
            g_nabs++;
        }
        g_serial = top;
        if (g_nabs > 48) g_dirty = 1;
    }
    /* capacity for the worst case up front, then fill through locals (the per-push global reloads of g_push
       dominated the query cost in Thumb code) */
    {   int need = g_ndyn;
        for (int cy = cy0; cy <= cy1; cy++) { const int* cs = &g_cstart[cy * g_w]; need += cs[cx1 + 1] - cs[cx0]; }
        /* v2.3 OOM: if the candidate buffer cannot be made big enough the loops below clamp at `lim` instead of
           running past it; a query then returns fewer candidates (a missed collision test) rather than
           overwriting the heap. g_out is never NULL-indexed because lim is 0 then. */
        if (need > g_out_cap || !g_out) GM_GROWM(g_out, g_out_cap, need, Inst*, 256); }
    Inst** out = g_out; int n = 0; const int lim = g_out ? g_out_cap : 0;
    Inst** const cell = g_cell; const int16_t* const cobj = g_cell_obj; const IBox* const cbb = g_cell_bb;
    const IBox pfb = g_pfbox;
    for (int cy = cy0; cy <= cy1; cy++) {
        const int* cs = &g_cstart[cy * g_w];
        for (int k = cs[cx0], e = cs[cx1 + 1]; k < e; k++) {   /* cells cx0..cx1 of a row are contiguous */
            if (fam && !((fam[cobj[k] >> 5] >> (cobj[k] & 31)) & 1u)) continue;
            if (pf && (cbb[k].l >= pfb.r + 1 || cbb[k].r + 1 <= pfb.l || cbb[k].t >= pfb.b + 1 || cbb[k].b + 1 <= pfb.t)) continue;
            Inst* i = cell[k];
            if (i->gstamp == st) continue;
            if (so && !i->solid) continue;
            if (n >= lim) goto filled;
            i->gstamp = st; out[n++] = i;
        }
    }
filled:;
#if !defined(__NDS__)
    if (so) { static int on = -1; if (on < 0) on = getenv("HM_GRIDCHECK") != NULL;
        if (on) { int c = 0; for (int k = 0; k < g_ndyn; k++) if (g_dyn[k]->solid) { c++; if (!dsx_have(k) || g_dsx[k] < 0 || g_dsol[g_dsx[k]] != g_dyn[k]) { fprintf(stderr, "GRIDCHECK dsol missing\n"); gm_gridcheck_bad++; } }
            if (c != g_ndsol) { fprintf(stderr, "GRIDCHECK dsol count %d vs %d\n", c, g_ndsol); gm_gridcheck_bad++; } } }
#endif
    {   Inst** const dyn = g_dyn; const int16_t* const dobj = g_dyn_obj; int nd = g_ndyn;
        if (nd > lim - n) nd = lim - n > 0 ? lim - n : 0;        /* v2.3 OOM: clamp, never write past g_out */
        if (so) { Inst** const ds = g_dsol; int ns = g_ndsol; if (ns > lim - n) ns = lim - n > 0 ? lim - n : 0;
                  for (int k = 0; k < ns; k++) out[n++] = ds[k]; }
        else if (!fam) { memcpy(out + n, dyn, nd * sizeof(Inst*)); n += nd; }
        else for (int k = 0; k < nd; k++) if ((fam[dobj[k] >> 5] >> (dobj[k] & 31)) & 1u) out[n++] = dyn[k]; }
    g_nout = n;
#ifdef HM_LCOUNT
    lq_out += n;
#endif
    return n;
}
static int g_query(int l, int t, int r, int b) { return g_query_f(l, t, r, b, NULL); }
/* same, but static entries whose bbox does not overlap [l,r]x[t,b] (box_overlap semantics) are dropped: only for
   callers that test exactly that overlap (or a box inside it) on every candidate anyway */
static int g_query_box(int l, int t, int r, int b, const uint32_t* fam) {
    g_pf = 1; g_pfbox.l = l; g_pfbox.t = t; g_pfbox.r = r; g_pfbox.b = b;
    return g_query_f(l, t, r, b, fam);
}

/* object-family membership bitsets (small LRU), replaces parent-chain walks per candidate */
#define FAMW ((GM_NUM_OBJECTS + 31) / 32)
/* v1.5 LOGIC: bits first (a `const uint32_t* fam` is a pointer to its slot), plus the iteration-order rank of each
   member (index in the descendant list = what g_desc_index computes by a linear search) */
static struct { uint32_t bits[FAMW]; int obj; int16_t rank[GM_NUM_OBJECTS]; } g_fam[4]; static int g_fam_next, g_fam_init;
#define FAM_RANK(fam, o) (((const int16_t*)((const uint8_t*)(fam) + offsetof(__typeof__(g_fam[0]), rank)))[o])
static const uint32_t* g_family(int obj) {
    if (!g_fam_init) { for (int k = 0; k < 4; k++) g_fam[k].obj = -1; g_fam_init = 1; }
    for (int k = 0; k < 4; k++) if (g_fam[k].obj == obj) return g_fam[k].bits;
    int k = g_fam_next; g_fam_next = (g_fam_next + 1) & 3;
    g_fam[k].obj = obj; memset(g_fam[k].bits, 0, sizeof g_fam[k].bits);
    { int r = 0; for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++, r++) { g_fam[k].bits[*d >> 5] |= 1u << (*d & 31); g_fam[k].rank[*d] = (int16_t)r; } }
    return g_fam[k].bits;
}
#define FAM_HAS(b, o) (((b)[(o) >> 5] >> ((o) & 31)) & 1u)

/* iteration-order rank of instance i for a query on object obj (desc list index, then creation order) */
static int g_desc_index(int obj, int o) {
    int k = 0; for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++, k++) if (*d == o) return k;
    return 1 << 20;
}
static Inst* g_first_in_order(Inst** hits, int n, int obj) {
    Inst* best = hits[0];
    if (n == 1) return best;
    int bk = obj >= 0 ? g_desc_index(obj, best->obj) : 0;
    for (int k = 1; k < n; k++) {
        Inst* h = hits[k]; int hk = obj >= 0 ? g_desc_index(obj, h->obj) : 0;
        if (hk < bk || (hk == bk && h->serial < best->serial)) { best = h; bk = hk; }
    }
    return best;
}
/* v0.9 perf-logic: hit buffer that never drops a hit (the first-in-order result no longer depends on the order the
   grid returns candidates in): when full, it is reduced to its first-in-order element */
static inline void hits_add(Inst** hits, int* nh, Inst* o, int obj) {
    if (*nh >= 32) { hits[0] = g_first_in_order(hits, *nh, obj); *nh = 1; }
    hits[(*nh)++] = o;
}


#ifndef __NDS__
/* ---- PC self-check: compare grid results with the legacy linear scans (HM_GRIDCHECK=1) */
static Inst* legacy_place(Inst* self, gmreal x, gmreal y, int obj) {
    ColShape sa;
    if (!make_shape(self, x, y, &sa)) return NULL;
    if (obj == -3) {
        for (Inst* o = gm_inst_head; o; o = o->next) {
            if (o == self || o->destroyed || !o->active) continue;
            IBox ob; if (!bbox_cached(o, &ob) || !box_overlap(&sa.bb, &ob)) continue;
            ColShape sb; if (!make_shape(o, o->x, o->y, &sb)) continue;
            if (shapes_collide(&sa, &sb)) return o;
        }
        return NULL;
    }
    for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++)
        for (Inst* o = gm_obj_head[*d]; o; o = o->onext) {
            if (o == self || o->destroyed || !o->active) continue;
            IBox ob; if (!bbox_cached(o, &ob) || !box_overlap(&sa.bb, &ob)) continue;
            ColShape sb; if (!make_shape(o, o->x, o->y, &sb)) continue;
            if (shapes_collide(&sa, &sb)) return o;
        }
    return NULL;
}
static int legacy_free(Inst* self, float x, float y) {
    ColShape sa;
    if (!make_shape(self, x, y, &sa)) return 1;
    for (Inst* o = gm_inst_head; o; o = o->next) {
        if (!o->solid || o == self || o->destroyed || !o->active) continue;
        IBox ob; if (!bbox_cached(o, &ob) || !box_overlap(&sa.bb, &ob)) continue;
        ColShape sb; if (!make_shape(o, o->x, o->y, &sb)) continue;
        if (shapes_collide(&sa, &sb)) return 0;
    }
    return 1;
}
static Inst* legacy_line(Inst* self, int obj, gmreal x1, gmreal y1, gmreal x2, gmreal y2, int prec, int notme) {
    if (obj == -3) {
        for (Inst* i = gm_inst_head; i; i = i->next) {
            if (i->destroyed || !i->active || (notme && i == self)) continue;
            if (gm_collision_line_inst(i, x1, y1, x2, y2, prec)) return i;
        }
        return NULL;
    }
    for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++)
        for (Inst* i = gm_obj_head[*d]; i; i = i->onext) {
            if (i->destroyed || !i->active || (notme && i == self)) continue;
            if (gm_collision_line_inst(i, x1, y1, x2, y2, prec)) return i;
        }
    return NULL;
}
static int gridcheck = -1; long gm_gridcheck_n, gm_gridcheck_bad;
static void gc_report(void) { extern long gm_shapecheck_n, gm_shapecheck_bad, gm_lccheck_n, gm_lccheck_bad, gm_lkcheck_n, gm_lkcheck_bad; fprintf(stderr, "GRIDCHECK total %ld bad %ld shapes %ld bad %ld lines %ld bad %ld looks %ld bad %ld\n", gm_gridcheck_n, gm_gridcheck_bad, gm_shapecheck_n, gm_shapecheck_bad, gm_lccheck_n, gm_lccheck_bad, gm_lkcheck_n, gm_lkcheck_bad); }
static int gc_on(void) { if (gridcheck < 0) { gridcheck = getenv("HM_GRIDCHECK") != NULL; if (gridcheck) atexit(gc_report); } return gridcheck; }
#endif

/* ------------------------------------------------------------ place_* */
#if defined(HM_PHASEPROF) && HM_PHASEPROF == 4
#define CPROF_BEGIN uint32_t __t = gm_prof_now()
#define CPROF_END(n) gm_prof_fn(n, gm_prof_now() - __t)
#else
#define CPROF_BEGIN
#define CPROF_END(n)
#endif
gmreal F_place_meeting(Inst* self, gmreal x, gmreal y, gmreal objf) {
    CPROF_BEGIN;
    gmreal r = gm_instance_place(self, x, y, (int)objf) ? 1.0f : 0.0f;
    CPROF_END("__place_meeting");
    return r;
}

static Inst* grid_place(Inst* self, gmreal x, gmreal y, int obj) {
    ColShape sa;
    if (!make_shape_lite(self, x, y, &sa)) return NULL;
    if (obj >= 100000) {
        Inst* o = gm_find_id(obj);
        if (!o || o->destroyed || o == self) return NULL;
        ColShape sb; if (!make_shape_lite(o, o->x, o->y, &sb)) return NULL;
        return shapes_collide(&sa, &sb) ? o : NULL;
    }
    if (obj == -3) {
        int n = g_query_box(sa.bb.l, sa.bb.t, sa.bb.r, sa.bb.b, NULL);
        Inst* hits[32]; int nh = 0;
        for (int k = 0; k < n; k++) {
            Inst* o = g_out[k];
            if (o == self || o->destroyed || !o->active) continue;
            IBox ob; if (!bbox_cached(o, &ob) || !box_overlap(&sa.bb, &ob)) continue;
            ColShape sb; if (!make_shape_lite(o, o->x, o->y, &sb)) continue;
            if (shapes_collide(&sa, &sb)) hits_add(hits, &nh, o, -1);
        }
        return nh ? g_first_in_order(hits, nh, -1) : NULL;
    }
    if (obj < 0 || obj >= GM_NUM_OBJECTS) return NULL;
    if (!gm_obj_subtree_n[obj]) return NULL;
    if (gm_obj_subtree_n[obj] <= 24) {
        /* few instances of this object family: scan its per-object lists directly (exact iteration order) */
        for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++) {
            for (Inst* o = gm_obj_head[*d]; o; o = o->onext) {
                if (o == self || o->destroyed || !o->active) continue;
                IBox ob; if (!bbox_cached(o, &ob) || !box_overlap(&sa.bb, &ob)) continue;
                ColShape sb; if (!make_shape_lite(o, o->x, o->y, &sb)) continue;
                if (shapes_collide(&sa, &sb)) return o;
            }
        }
        return NULL;
    }
    const uint32_t* fam = g_family(obj);
    int n = g_query_box(sa.bb.l, sa.bb.t, sa.bb.r, sa.bb.b, fam);
    Inst* hits[32]; int nh = 0;
    for (int k = 0; k < n; k++) {
        Inst* o = g_out[k];
        if (!FAM_HAS(fam, o->obj) || o == self || o->destroyed || !o->active) continue;
        IBox ob; if (!bbox_cached(o, &ob) || !box_overlap(&sa.bb, &ob)) continue;
        ColShape sb; if (!make_shape_lite(o, o->x, o->y, &sb)) continue;
        if (shapes_collide(&sa, &sb)) hits_add(hits, &nh, o, obj);
    }
    return nh ? g_first_in_order(hits, nh, obj) : NULL;
}

#ifdef HM_LCOUNT
static long lc_pf[GM_NUM_OBJECTS], lc_pf_cand, lc_pf_dyn, lc_pf_calls, lc_pm[GM_NUM_OBJECTS];
#endif
/* solid instances list cache per frame */
static int grid_free(Inst* self, float x, float y) {
    ColShape sa;
    if (!make_shape_lite(self, x, y, &sa)) return 1;
    g_solidonly = 1;   /* only solid candidates are tested below */
    int n = g_query_box(sa.bb.l, sa.bb.t, sa.bb.r, sa.bb.b, NULL);
#ifdef HM_LCOUNT
    lc_pf_cand += n; lc_pf_dyn += g_ndyn;
#endif
    const int safull = sa.full && !sa.rot;
    for (int k = 0; k < n; k++) {
        Inst* o = g_out[k];
        if (!o->solid || o == self || o->destroyed || !o->active) continue;
        IBox ob; if (!bbox_cached(o, &ob) || !box_overlap(&sa.bb, &ob)) continue;
        /* v1.3 logic: both masks full rectangles, unrotated -> shapes_collide would return 1 right after the same
           bbox overlap test (make_shape(o) takes the same cached bbox); skip building the shape */
        if (safull && !(fbits(o->image_angle) & 0x7FFFFFFFu) && pak_sprites[mask_sprite(o)].maskfull) return 0;
        ColShape sb; if (!make_shape_lite(o, o->x, o->y, &sb)) continue;
        if (shapes_collide(&sa, &sb)) return 0;
    }
    return 1;
}


Inst* gm_instance_place(Inst* self, gmreal x, gmreal y, int obj) {
    Inst* r = grid_place(self, x, y, obj);
#ifndef __NDS__
    if (gc_on() && (obj == -3 || (obj >= 0 && obj < GM_NUM_OBJECTS))) { Inst* l = legacy_place(self, x, y, obj); gm_gridcheck_n++;
        if (l != r) { gm_gridcheck_bad++; fprintf(stderr, "GRIDCHECK place %s obj %d: grid %p legacy %p\n", gm_objects[self->obj].name, obj, (void*)r, (void*)l); } }
#endif
    return r;
}
static int place_free_check(Inst* self, float x, float y) {
    int r = grid_free(self, x, y);
#ifndef __NDS__
    if (gc_on()) { int l = legacy_free(self, x, y); gm_gridcheck_n++;
        if (l != r) { gm_gridcheck_bad++; fprintf(stderr, "GRIDCHECK free %s: grid %d legacy %d\n", gm_objects[self->obj].name, r, l); } }
#endif
    return r;
}

#ifdef HM_LCOUNT
extern long lq_builds, lq_build_dirty, lq_build_moved; extern long lq_total, lq_so, lq_fam, lq_nofam, lq_out, lq_dyn_scanned, lq_cg_calls, lq_cg_cand, lq_cg_pass, lq_cg_pairs, lq_gp_calls, lq_gp_cand, lq_line, lq_lkcalls, lq_ens;
static void lc_report(void) { fprintf(stderr, "LQ builds %ld dirty %ld moved %ld\n", lq_builds, lq_build_dirty, lq_build_moved); fprintf(stderr, "LQ total %ld solidonly %ld fam %ld nofam %ld out %ld dynscan %ld colgather calls %ld cand %ld pass %ld\n", lq_total, lq_so, lq_fam, lq_nofam, lq_out, lq_dyn_scanned, lq_cg_calls, lq_cg_cand, lq_cg_pass); fprintf(stderr, "LCOUNT place_free calls %ld cand %ld dyn %ld\n", lc_pf_calls, lc_pf_cand, lc_pf_dyn);
    for (int k = 0; k < 20; k++) { int b = -1; long bv = 0; for (int o = 0; o < GM_NUM_OBJECTS; o++) if (lc_pf[o] > bv) { bv = lc_pf[o]; b = o; } if (b < 0) break; fprintf(stderr, "  PF %s %ld\n", gm_objects[b].name, bv); lc_pf[b] = 0; }
    for (int k = 0; k < 20; k++) { int b = -1; long bv = 0; for (int o = 0; o < GM_NUM_OBJECTS; o++) if (lc_pm[o] > bv) { bv = lc_pm[o]; b = o; } if (b < 0) break; fprintf(stderr, "  PM %s %ld\n", gm_objects[b].name, bv); lc_pm[b] = 0; } }
#endif
gmreal F_place_free(Inst* self, gmreal x, gmreal y) { CPROF_BEGIN;
#ifdef HM_LCOUNT
    { static int init; if (!init) { init = 1; atexit(lc_report); } lc_pf[self->obj]++; lc_pf_calls++; }
#endif
#ifdef HM_SPK
    uint32_t spk0 = SPK_T(); gmreal r = place_free_check(self, x, y) ? 1.0f : 0.0f; SPK_ADD(SPK_PF_T, SPK_T() - spk0); SPK_ADD(SPK_PF_N, 1); CPROF_END("__place_free"); return r; }
#else
    gmreal r = place_free_check(self, x, y) ? 1.0f : 0.0f; CPROF_END("__place_free"); return r; }
#endif

void F_move_contact_solid(Inst* self, gmreal dir, gmreal maxdist) {
    if (maxdist <= 0) maxdist = 1000;
    float dx = F_lengthdir_x(1, dir), dy = F_lengthdir_y(1, dir);
    if (!place_free_check(self, self->x, self->y)) return;
    for (int i = 1; i <= (int)maxdist; i++) {
        float nx = self->x + dx, ny = self->y + dy;
        if (!place_free_check(self, nx, ny)) return;
        self->x = nx; self->y = ny;
    }
}

void F_move_outside_solid(Inst* self, gmreal dir, gmreal maxdist) {
    if (maxdist <= 0) maxdist = 1000;
    float dx = F_lengthdir_x(1, dir), dy = F_lengthdir_y(1, dir);
    for (int i = 0; i < (int)maxdist; i++) {
        if (place_free_check(self, self->x, self->y)) return;
        self->x += dx; self->y += dy;
    }
}

void gm_move_contact_all(Inst* self, gmreal dir, gmreal maxdist) {
    if (maxdist <= 0) maxdist = 1000;
    float dx = F_lengthdir_x(1, dir), dy = F_lengthdir_y(1, dir);
    if (gm_instance_place(self, self->x, self->y, -3)) return;
    for (int i = 1; i <= (int)maxdist; i++) {
        float nx = self->x + dx, ny = self->y + dy;
        if (gm_instance_place(self, nx, ny, -3)) return;
        self->x = nx; self->y = ny;
    }
}

void gm_move_bounce(Inst* self, int solid_only) {
    /* simplified GM bounce: test horizontal/vertical separately */
    float nx = self->x + self->hspeed, ny = self->y + self->vspeed;
    int (*blocked)(Inst*, float, float);
    (void)blocked;
    int hb, vb, db;
    if (solid_only) {
        if (place_free_check(self, nx, ny)) return;
        hb = !place_free_check(self, nx, self->y);
        vb = !place_free_check(self, self->x, ny);
        db = 1;
    } else {
        if (!gm_instance_place(self, nx, ny, -3)) return;
        hb = gm_instance_place(self, nx, self->y, -3) != NULL;
        vb = gm_instance_place(self, self->x, ny, -3) != NULL;
        db = 1;
    }
    if (hb) gm_set_hspeed(self, -self->hspeed);
    if (vb) gm_set_vspeed(self, -self->vspeed);
    if (!hb && !vb && db) { gm_set_hspeed(self, -self->hspeed); gm_set_vspeed(self, -self->vspeed); }
}

/* ------------------------------------------------------------ point/rect/line/circle */
int gm_collision_point_inst(Inst* in, gmreal px, gmreal py, int prec) {
    ColShape s; if (!make_shape(in, in->x, in->y, &s)) return 0;
    int x = (int)floorf(px), y = (int)floorf(py);
    if (x < s.bb.l || x > s.bb.r || y < s.bb.t || y > s.bb.b) return 0;
    if (!prec || s.full) return 1;
    return shape_hit(&s, (float)x, (float)y);
}

int gm_collision_rect_inst(Inst* in, gmreal x1, gmreal y1, gmreal x2, gmreal y2, int prec) {
    ColShape s; if (!make_shape(in, in->x, in->y, &s)) return 0;
    if (x1 > x2) { gmreal t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { gmreal t = y1; y1 = y2; y2 = t; }
    int l = iround(x1), r = iround(x2), t = iround(y1), b = iround(y2);
    if (l > s.bb.r || r < s.bb.l || t > s.bb.b || b < s.bb.t) return 0;
    if (!prec || (s.full && !s.rot)) return 1;
    int L = l > s.bb.l ? l : s.bb.l, Rr = r < s.bb.r ? r : s.bb.r, T = t > s.bb.t ? t : s.bb.t, B = b < s.bb.b ? b : s.bb.b;
    for (int i = L; i <= Rr; i++) for (int j = T; j <= B; j++) if (shape_hit(&s, (float)i, (float)j)) return 1;
    return 0;
}

int gm_collision_line_inst(Inst* in, gmreal x1, gmreal y1, gmreal x2, gmreal y2, int prec) {
    IBox qb; if (!bbox_cached(in, &qb)) return 0;
    /* bbox reject */
    float minx = x1 < x2 ? x1 : x2, maxx = x1 < x2 ? x2 : x1, miny = y1 < y2 ? y1 : y2, maxy = y1 < y2 ? y2 : y1;
    if (maxx < qb.l || minx > qb.r + 1 || maxy < qb.t || miny > qb.b + 1) return 0;
    ColShape s; if (!make_shape(in, in->x, in->y, &s)) return 0;
    /* clip line to bbox, then step along it */
    float dx = x2 - x1, dy = y2 - y1;
    float t0 = 0, t1 = 1;
    float p[4] = { -dx, dx, -dy, dy };
    float q[4] = { x1 - s.bb.l, (s.bb.r + 1) - x1, y1 - s.bb.t, (s.bb.b + 1) - y1 };
    for (int k = 0; k < 4; k++) {
        if (p[k] == 0) { if (q[k] < 0) return 0; continue; }
        float r = q[k] / p[k];
        if (p[k] < 0) { if (r > t1) return 0; if (r > t0) t0 = r; }
        else { if (r < t0) return 0; if (r < t1) t1 = r; }
    }
    if (!prec || (s.full && !s.rot)) return 1;
    float len = sqrtf(dx * dx + dy * dy) * (t1 - t0);
    int steps = (int)len + 1;
    for (int k = 0; k <= steps; k++) {
        float tt = t0 + (t1 - t0) * k / (float)steps;
        float px = x1 + dx * tt, py = y1 + dy * tt;
        if (shape_hit(&s, floorf(px), floorf(py))) return 1;
    }
    return 0;
}

int gm_collision_circle_inst(Inst* in, gmreal cx, gmreal cy, gmreal rad, int prec) {
    ColShape s; if (!make_shape(in, in->x, in->y, &s)) return 0;
    float nx = cx < s.bb.l ? s.bb.l : (cx > s.bb.r ? s.bb.r : cx);
    float ny = cy < s.bb.t ? s.bb.t : (cy > s.bb.b ? s.bb.b : cy);
    if ((nx - cx) * (nx - cx) + (ny - cy) * (ny - cy) > rad * rad) return 0;
    if (!prec || (s.full && !s.rot)) return 1;
    int l = (int)floorf(cx - rad), r = (int)ceilf(cx + rad), t = (int)floorf(cy - rad), b = (int)ceilf(cy + rad);
    if (l < s.bb.l) l = s.bb.l; if (r > s.bb.r) r = s.bb.r; if (t < s.bb.t) t = s.bb.t; if (b > s.bb.b) b = s.bb.b;
    for (int i = l; i <= r; i++) for (int j = t; j <= b; j++)
        if ((i - cx) * (i - cx) + (j - cy) * (j - cy) <= rad * rad && shape_hit(&s, (float)i, (float)j)) return 1;
    return 0;
}

/* ------------------------------------------------------------ collision events */
/* one collision pair, exactly the body of the GM loop; returns 1 when the room changed */
static inline int col_pair(Inst* a, Inst* b, const GMColEntry* ce) {
    if (!gm_collide(a, b)) return 0;
    if (a->solid || b->solid) {
        a->x = a->xprevious; a->y = a->yprevious;
        b->x = b->xprevious; b->y = b->yprevious;
    }
#ifdef HM_SPK
    { uint32_t spk0 = SPK_T(); ce->fn(a, b); uint32_t spk1 = SPK_T() - spk0; SPK_ADD(SPK_COLEV_T, spk1); { extern uint32_t gm_prof_obj[][2]; gm_prof_obj[a->obj][0] += spk1; } }
#else
    ce->fn(a, b);
#endif
    if (gm_new_room >= 0) return 1;
    if (a->solid || b->solid) {
        a->x += a->hspeed; a->y += a->vspeed;
        b->x += b->hspeed; b->y += b->vspeed;
        if (gm_collide(a, b)) {
            a->x = a->xprevious; a->y = a->yprevious;
            b->x = b->xprevious; b->y = b->yprevious;
        }
    }
    return 0;
}
/* v0.6 perf: collision events against big families (objShell/objBullet vs objSolid = every wall) take their
   candidates from the spatial grid instead of walking every instance of the family per step. Candidates are
   processed in GM iteration order (descendant list index, then creation order); when a callback moves `a`, the
   rest is re-gathered at the new position, so the pairs and their order are those of the linear loop. */
typedef struct { Inst* in; int32_t k; uint32_t ser; } ColCand;
static ColCand* cc_buf; static int cc_cap;
static int col_gather(Inst* a, const GMColEntry* ce, uint32_t maxser, const IBox* ab, int32_t lastk, uint32_t lastser) {
    const uint32_t* fam = g_family(ce->obj);
    int n = g_query_box(ab->l - 1, ab->t - 1, ab->r + 1, ab->b + 1, fam), m = 0;
#ifdef HM_LCOUNT
    lq_cg_calls++; lq_cg_cand += n;
#endif
    for (int q = 0; q < n; q++) {
        Inst* b = g_out[q];
        if (b == a || b->destroyed || !b->active || b->serial > maxser || !FAM_HAS(fam, b->obj)) continue;
        /* static entries cannot move: drop the non-overlapping ones now; dynamic ones are tested when reached
           (an earlier callback may move them into `a`) */
        if (b->gstate == 1) { IBox bb; if (!bbox_cached(b, &bb) || !box_overlap(ab, &bb)) continue; }
        int32_t k = g_desc_index(ce->obj, b->obj);
        if (k < lastk || (k == lastk && b->serial <= lastser)) continue;
        if ((m >= cc_cap || !cc_buf) && !GM_GROWM(cc_buf, cc_cap, m + 1, ColCand, 64)) break;   /* v2.3 OOM: rank what we have */
        cc_buf[m].in = b; cc_buf[m].k = k; cc_buf[m].ser = b->serial; m++;
    }
#ifdef HM_LCOUNT
    lq_cg_pass += m;
#endif
    for (int i = 1; i < m; i++) {   /* insertion sort: a handful of candidates */
        ColCand c = cc_buf[i]; int j = i - 1;
        while (j >= 0 && (cc_buf[j].k > c.k || (cc_buf[j].k == c.k && cc_buf[j].ser > c.ser))) { cc_buf[j + 1] = cc_buf[j]; j--; }
        cc_buf[j + 1] = c;
    }
    return m;
}
/* v1.5 LOGIC: eager variant. Until the first collision callback runs nothing in the world changes, so the bbox-overlap
   test (done at each candidate's turn by the loop below) can be applied while gathering: only overlapping candidates
   are ranked/sorted. The caller switches to the full col_gather list at the first real collision (state still unchanged
   there, so that list is exactly what the original gather would have produced at the start). */
static int col_gather_eager(Inst* a, const GMColEntry* ce, uint32_t maxser, const IBox* ab) {
    const uint32_t* fam = g_family(ce->obj);
    int n = g_query_box(ab->l - 1, ab->t - 1, ab->r + 1, ab->b + 1, fam), m = 0;
    for (int q = 0; q < n; q++) {
        Inst* b = g_out[q];
        if (b == a || b->destroyed || !b->active || b->serial > maxser || !FAM_HAS(fam, b->obj)) continue;
        IBox bb; if (!bbox_cached(b, &bb) || !box_overlap(ab, &bb)) continue;
        if ((m >= cc_cap || !cc_buf) && !GM_GROWM(cc_buf, cc_cap, m + 1, ColCand, 64)) break;   /* v2.3 OOM: rank what we have */
        cc_buf[m].in = b; cc_buf[m].k = FAM_RANK(fam, b->obj); cc_buf[m].ser = b->serial; m++;
    }
    for (int i = 1; i < m; i++) {
        ColCand c = cc_buf[i]; int j = i - 1;
        while (j >= 0 && (cc_buf[j].k > c.k || (cc_buf[j].k == c.k && cc_buf[j].ser > c.ser))) { cc_buf[j + 1] = cc_buf[j]; j--; }
        cc_buf[j + 1] = c;
    }
    return m;
}
void gm_handle_collisions(void) {
    extern Inst** gm_evlist_cols(int* n);
    uint32_t maxser = gm_serial_counter();
    int na; Inst** arr = gm_evlist_cols(&na);
    for (int q = 0; q < na; q++) {
        Inst* a = arr[q];
        if (a->serial > maxser) break;
        if (a->destroyed || !a->active || (a->asleep & 1)) continue;
        const GMColEntry* ce = gm_objects[a->obj].cols;
        if (ce->obj < 0) continue;
        for (; ce->obj >= 0; ce++) {
            if (!gm_obj_subtree_n[ce->obj]) continue;   /* v1.3 logic: no instance of that family exists (exact) */
#ifndef __NDS__
            static int lin = -1; if (lin < 0) lin = getenv("HM_COLLINEAR") != NULL;
            if (!lin && gm_obj_subtree_n[ce->obj] > 12) {
#else
            if (gm_obj_subtree_n[ce->obj] > 12) {
#endif
                IBox ab; if (!bbox_cached(a, &ab)) continue;   /* no mask: no pair can collide (bbox_cached(a) fails) */
                int eager = 1;
                int m = col_gather_eager(a, ce, maxser, &ab);
                for (int c = 0; c < m; c++) {
                    if (eager) {
                        Inst* b0 = cc_buf[c].in;
                        if (a->destroyed) goto next_a;
                        if (!gm_collide(a, b0)) continue;
                        /* first real collision: continue with the exact original candidate list from this candidate */
                        eager = 0;
                        m = col_gather(a, ce, maxser, &ab, -1, 0);
                        c = 0; while (c < m && cc_buf[c].in != b0) c++;
                        if (c >= m) c = 0;   /* cannot happen (b0 passes every filter of the full gather) */
                    }
                    Inst* b = cc_buf[c].in;
                    if (b->destroyed || !b->active) continue;
                    if (a->destroyed) goto next_a;
                    IBox bb2; if (!bbox_cached(b, &bb2) || !box_overlap(&ab, &bb2)) continue;
                    int32_t ck = cc_buf[c].k; uint32_t cs = cc_buf[c].ser;
                    if (col_pair(a, b, ce)) return;
                    IBox nb; int ok = bbox_cached(a, &nb);
                    if (!ok || nb.l != ab.l || nb.t != ab.t || nb.r != ab.r || nb.b != ab.b) {
                        /* `a` moved (or lost its mask): the remaining pairs are taken at its new position */
                        if (!ok) break;
                        ab = nb; m = col_gather(a, ce, maxser, &ab, ck, cs); c = -1;
                    }
                }
                continue;
            }
            for (int16_t* d = gm_obj_desc[ce->obj]; *d >= 0; d++) {
                for (Inst* b = gm_obj_head[*d]; b; b = b->onext) {
                    if (b == a || b->destroyed || !b->active || b->serial > maxser) continue;
                    if (a->destroyed) goto next_a;
                    { IBox ab, bb2; if (!bbox_cached(a, &ab) || !bbox_cached(b, &bb2) || !box_overlap(&ab, &bb2)) continue; }
                    if (col_pair(a, b, ce)) return;
                }
            }
        }
    next_a:;
    }
}

/* collision_line over an object (or all, obj = -3): first instance in iteration order, or NULL */
static Inst* grid_line(Inst* self, int obj, gmreal x1, gmreal y1, gmreal x2, gmreal y2, int prec, int notme) {
    if (obj >= 0 && gm_obj_subtree_n[obj] <= 24) {
        for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++)
            for (Inst* i = gm_obj_head[*d]; i; i = i->onext) {
                if (i->destroyed || !i->active || (notme && i == self)) continue;
                if (gm_collision_line_inst(i, x1, y1, x2, y2, prec)) return i;
            }
        return NULL;
    }
    float minx = x1 < x2 ? x1 : x2, maxx = x1 < x2 ? x2 : x1, miny = y1 < y2 ? y1 : y2, maxy = y1 < y2 ? y2 : y1;
    const uint32_t* fam = obj >= 0 ? g_family(obj) : NULL;
    int n = g_query_f((int)floorf(minx) - 2, (int)floorf(miny) - 2, (int)ceilf(maxx) + 2, (int)ceilf(maxy) + 2, fam);
    Inst* hits[32]; int nh = 0;
    for (int k = 0; k < n; k++) {
        Inst* i = g_out[k];
        if (i->destroyed || !i->active || (notme && i == self)) continue;
        if (fam && !FAM_HAS(fam, i->obj)) continue;
        if (gm_collision_line_inst(i, x1, y1, x2, y2, prec)) hits_add(hits, &nh, i, obj >= 0 ? obj : -1);
    }
    return nh ? g_first_in_order(hits, nh, obj >= 0 ? obj : -1) : NULL;
}

Inst* gm_collision_line_obj(Inst* self, int obj, gmreal x1, gmreal y1, gmreal x2, gmreal y2, int prec, int notme) {
    Inst* r = grid_line(self, obj, x1, y1, x2, y2, prec, notme);
#ifndef __NDS__
    if (gc_on()) { Inst* l = legacy_line(self, obj, x1, y1, x2, y2, prec, notme); gm_gridcheck_n++;
        if (l != r) { gm_gridcheck_bad++; fprintf(stderr, "GRIDCHECK line obj %d: grid %p legacy %p\n", obj, (void*)r, (void*)l); } }
#endif
    return r;
}

/* native scrCollisionLineExt (enemy line of sight): identical sampling to the GML script, but stops at the
   first blocked sample (later samples can only set the result to 1 again; x/y are restored either way). */
static Value N_scrCollisionLineExt_(Inst* self, Inst* other, int argc, Value* argv);
#ifndef __NDS__
static int lc_slow(Inst* self, int argc, Value* argv) {
    gmreal a[8]; for (int k = 0; k < 8; k++) a[k] = k < argc ? R(argv[k]) : 0.0f;
    gmreal sx = self->x, sy = self->y;
    gmreal dist = F_point_distance(a[0], a[1], a[2], a[3]), dir = F_point_direction(a[0], a[1], a[2], a[3]);
    gmreal rep = FGT(dist, 0.0f) ? F_round(gm_div(dist, a[4])) : 0.0f;
    gmreal ax = F_lengthdir_x(a[4], dir), ay = F_lengthdir_y(a[4], dir), i = 0; int test = 0;
    while (!REQ(i, rep) && i < rep) {
        self->x = self->x + ax; self->y = self->y + ay;
        if (gm_instance_place(self, self->x, self->y, (int)a[5]) || gm_instance_place(self, self->x, self->y, (int)a[6]) || gm_instance_place(self, self->x, self->y, (int)a[7])) test = 1;
        i = i + 1.0f;
    }
    self->x = sx; self->y = sy;
    return test;
}
long gm_lccheck_n, gm_lccheck_bad;
#endif
Value N_scrCollisionLineExt(Inst* self, Inst* other, int argc, Value* argv) {
    CPROF_BEGIN; Value r = N_scrCollisionLineExt_(self, other, argc, argv); CPROF_END("__colline");
#ifndef __NDS__
    if (gc_on()) { gm_lccheck_n++; if (lc_slow(self, argc, argv) != (R(r) > 0.5f)) { gm_lccheck_bad++; fprintf(stderr, "LCCHECK mismatch %s\n", gm_objects[self->obj].name); } }
#endif
    return r;
}
/* candidate shapes of object family obj overlapping box r (excluding self); returns count or -1 on overflow */
static int lc_collect(Inst* self, int obj, const IBox* r, ColShape* out, int cap) {
    int n = 0;
    if (obj < 0 || obj >= GM_NUM_OBJECTS) return -1;
    if (!gm_obj_subtree_n[obj]) return 0;
    if (gm_obj_subtree_n[obj] <= 24) {
        for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++)
            for (Inst* o = gm_obj_head[*d]; o; o = o->onext) {
                if (o == self || o->destroyed || !o->active) continue;
                IBox ob; if (!bbox_cached(o, &ob) || !box_overlap(r, &ob)) continue;
                if (n >= cap) return -1;
                if (make_shape(o, o->x, o->y, &out[n])) n++;
            }
        return n;
    }
    const uint32_t* fam = g_family(obj);
    int m = g_query_f(r->l, r->t, r->r, r->b, fam);
    for (int k = 0; k < m; k++) {
        Inst* o = g_out[k];
        if (!FAM_HAS(fam, o->obj) || o == self || o->destroyed || !o->active) continue;
        IBox ob; if (!bbox_cached(o, &ob) || !box_overlap(r, &ob)) continue;
        if (n >= cap) return -1;
        if (make_shape(o, o->x, o->y, &out[n])) n++;
    }
    return n;
}

static Value N_scrCollisionLineExt_(Inst* self, Inst* other, int argc, Value* argv) {
    (void)other;
    gmreal a[8];
    for (int k = 0; k < 8; k++) a[k] = k < argc ? R(argv[k]) : 0.0f;
    gmreal sx = self->x, sy = self->y;
    gmreal dist = F_point_distance(a[0], a[1], a[2], a[3]);
    gmreal dir = F_point_direction(a[0], a[1], a[2], a[3]);
    gmreal rep = FGT(dist, 0.0f) ? F_round(gm_div(dist, a[4])) : 0.0f;
    gmreal ax = F_lengthdir_x(a[4], dir), ay = F_lengthdir_y(a[4], dir);
    gmreal i = 0.0f; int test = 0;
    int32_t guard = 0;
    /* fast path: the three objects' candidates are gathered once for the whole swept area (nothing moves
       during the loop), then each sample only tests those (same per-pair test as place_meeting) */
    static ColShape cand[64];
    int nc = -1;
    int o5 = (int)a[5], o6 = (int)a[6], o7 = (int)a[7];
    IBox b0, b1;
    int nrep = FGT(rep, 0.0f) ? gm_iround(rep) : 0;
    if (nrep > 0 && nrep < 100000 && bbox_at(self, sx + ax, sy + ay, &b0) && bbox_at(self, sx + ax * (gmreal)nrep, sy + ay * (gmreal)nrep, &b1)) {
        IBox rr = { (b0.l < b1.l ? b0.l : b1.l) - 2, (b0.t < b1.t ? b0.t : b1.t) - 2, (b0.r > b1.r ? b0.r : b1.r) + 2, (b0.b > b1.b ? b0.b : b1.b) + 2 };
        int n5 = lc_collect(self, o5, &rr, cand, 64);
        int n6 = n5 >= 0 ? lc_collect(self, o6, &rr, cand + n5, 64 - n5) : -1;
        int n7 = n6 >= 0 ? lc_collect(self, o7, &rr, cand + n5 + n6, 64 - n5 - n6) : -1;
        if (n7 >= 0) nc = n5 + n6 + n7;
    }
    while (!REQ(i, rep) && i < rep) {
        if (++guard > 200000) break;
        self->x = self->x + ax;
        self->y = self->y + ay;
        if (nc >= 0) {
            if (nc) {
                ColShape ss;
                if (make_shape(self, self->x, self->y, &ss)) {
                    for (int k = 0; k < nc; k++) if (shapes_collide(&ss, &cand[k])) { test = 1; break; }
                }
            }
            if (test) break;
        } else if (FGT(F_place_meeting(self, self->x, self->y, a[5]), 0.5f) || FGT(F_place_meeting(self, self->x, self->y, a[6]), 0.5f) ||
            FGT(F_place_meeting(self, self->x, self->y, a[7]), 0.5f)) { test = 1; break; }
        i = i + 1.0f;
    }
    self->x = sx; self->y = sy;
    return VR(test ? 1.0f : 0.0f);
}

/* v0.6 perf: debug statistics (debug console only) */
void gm_grid_stats(int* nstat, int* ndyn) { *nstat = g_nstat; *ndyn = g_ndyn; }

/* ------------------------------------------------------------ v0.9 perf-logic: native scrLook
   scrLook(tx, ty, step): enemy line of sight used by scrSearch / scrChaseSearch / scrMeleeSearch / scrDPatrolStep /
   scrESwatStep / objEHideM16 etc. every step. GML: solid toggles (furniture 0, doors test=solid + 1, scrMoveSolidOff,
   soft walls 1), then N = round((dist-8)/step) samples lx1 = x + k*xadd (float accumulation): while not stopped,
   scrSeeThroughCollision (glass panels / furniture, place_meeting) -> check=2 if check was 0, !place_free -> check=1
   + stop; then the toggles are undone (soft walls 0, scrMoveSolidOn, furniture 1, doors solid=test).
   Result = 1 if some sample is blocked, else 2 if some sample touches glass/furniture, else 0 (identical: once
   stopped, later samples only advance unused locals; place_meeting/place_free have no side effects).
   Native: same toggles, same sample positions, candidates gathered once per chunk of 16 samples (the solid flags and
   positions of other instances cannot change during the loop), early exit at the first blocked sample. */
extern Value N_scrMoveSolidOn(Inst* self, Inst* other, int argc, Value* argv);
extern Value N_scrMoveSolidOff(Inst* self, Inst* other, int argc, Value* argv);
static void lk_set_solid(int obj, int v) {
    if (obj < 0 || obj >= GM_NUM_OBJECTS || !gm_obj_subtree_n[obj]) return;
    for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++)
        for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed && i->active) gm_set_solid(i, v);
}
/* v2.9 perf: zero-toggle scrLook. Instead of toggling solid on every Furniture, DoorV, GlassPanel, WallSoft,
   and Fatman instance TWICE per enemy per step (thousands of gm_set_solid calls + g_dsol mutations + solid_epoch
   invalidations per frame in Police HQ), evaluate the exact look-solid rule directly via a 1-byte per-object
   table (lk_mode), and ensure the exact post-call solid state only when gm_solid_epoch or gm_first_gen changed. */
static uint8_t lk_mode[GM_NUM_OBJECTS];   /* 0 = o->solid, 1 = forced solid during look, 2 = forced non-solid */
static int lk_mode_ok;
static void lk_mark(int obj, uint8_t m) {
    if (obj < 0 || obj >= GM_NUM_OBJECTS) return;
    for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++) lk_mode[*d] = m;
}
static void lk_mode_init(void) {
    if (lk_mode_ok) return;
    memset(lk_mode, 0, sizeof lk_mode);
    lk_mark(OBJ_objFurniture, 2);
    lk_mark(OBJ_objDoorV, 1);
    lk_mark(OBJ_objWallSoftH, 2); lk_mark(OBJ_objWallSoftV, 2);
    lk_mark(OBJ_objGlassPanelH, 2); lk_mark(OBJ_objGlassPanelV, 2);
    lk_mark(OBJ_objGlassPanelHBroken, 2); lk_mark(OBJ_objGlassPanelVBroken, 2);
    lk_mark(OBJ_objFatmanEating, 2); lk_mark(OBJ_objFatmanTelephone, 2);
    lk_mark(OBJ_objWallSoftH, 1); lk_mark(OBJ_objWallSoftV, 1);
    lk_mode_ok = 1;
}
static inline int lk_is_solid(const Inst* o) {
    uint8_t m = lk_mode[o->obj];
    return m ? (m == 1) : (o->solid != 0);
}
static int lk_place_free_check(Inst* self, float x, float y) {
    ColShape a;
    if (!make_shape_lite(self, x, y, &a)) return 1;
    g_solidonly = 1;
    int n = g_query_box(a.bb.l, a.bb.t, a.bb.r, a.bb.b, NULL);
    for (int k = 0; k < n; k++) {
        Inst* o = g_out[k];
        if (o == self || o->destroyed || !o->active || !lk_is_solid(o)) continue;
        ColShape b;
        if (make_shape_lite(o, o->x, o->y, &b) && shapes_collide(&a, &b)) return 0;
    }
    static const int forced[3] = { OBJ_objDoorV, OBJ_objWallSoftH, OBJ_objWallSoftV };
    for (int f = 0; f < 3; f++) {
        if (!gm_obj_subtree_n[forced[f]]) continue;
        for (int16_t* d = gm_obj_desc[forced[f]]; *d >= 0; d++)
            for (Inst* o = gm_obj_head[*d]; o; o = o->onext) {
                if (o == self || o->destroyed || !o->active || o->solid) continue;
                ColShape b;
                if (make_shape_lite(o, o->x, o->y, &b) && shapes_collide(&a, &b)) return 0;
            }
    }
    return 1;
}
/* solid instances (under look rules) overlapping box r, excluding self; -1 on overflow */
static int lk_collect_solid(Inst* self, const IBox* r, ColShape* out, int cap) {
    g_solidonly = 1;
    int n = 0, m = g_query_box(r->l, r->t, r->r, r->b, NULL);
    for (int k = 0; k < m; k++) {
        Inst* o = g_out[k];
        uint8_t md = lk_mode[o->obj];
        if (md == 2 || md == 1) continue;   /* forced-0 skipped; forced-1 added directly below (no duplicates) */
        if (!o->solid || o == self || o->destroyed || !o->active) continue;
        IBox ob; if (!bbox_cached(o, &ob) || !box_overlap(r, &ob)) continue;
        if (n >= cap) return -1;
        if (make_shape(o, o->x, o->y, &out[n])) n++;
    }
    static const int forced[3] = { OBJ_objDoorV, OBJ_objWallSoftH, OBJ_objWallSoftV };
    for (int f = 0; f < 3; f++) {
        if (!gm_obj_subtree_n[forced[f]]) continue;
        for (int16_t* d = gm_obj_desc[forced[f]]; *d >= 0; d++)
            for (Inst* o = gm_obj_head[*d]; o; o = o->onext) {
                if (o == self || o->destroyed || !o->active) continue;
                IBox ob; if (!bbox_cached(o, &ob) || !box_overlap(r, &ob)) continue;
                if (n >= cap) return -1;
                if (make_shape(o, o->x, o->y, &out[n])) n++;
            }
    }
    return n;
}
#define LK_CHUNK 16
#define LK_MAXS 1024
static int lk_loop(Inst* self, int n, gmreal x0, gmreal y0, gmreal xadd, gmreal yadd, int slow) {
    static float px[LK_MAXS], py[LK_MAXS];
    static ColShape cs[64], cg[64];
    static const int seeobj[5] = { OBJ_objGlassPanelH, OBJ_objGlassPanelV, OBJ_objGlassPanelHBroken, OBJ_objGlassPanelVBroken, OBJ_objFurniture };
    int check = 0;
    if (n <= 0) return 0;
    if (n > LK_MAXS || slow) {   /* generic path (exact GML sequence) */
        gmreal lx = x0, ly = y0;
        for (int k = 0; k < n; k++) {
            int see = 0;
            for (int q = 0; q < 5 && !see; q++) see = gm_instance_place(self, lx, ly, seeobj[q]) != NULL;
            if (see && check == 0) check = 2;
            if (!lk_place_free_check(self, lx, ly)) return 1;
            lx = lx + xadd; ly = ly + yadd;
        }
        return check;
    }
    { gmreal lx = x0, ly = y0; for (int k = 0; k < n; k++) { px[k] = lx; py[k] = ly; lx = lx + xadd; ly = ly + yadd; } }
    for (int k0 = 0; k0 < n; k0 += LK_CHUNK) {
        int k1 = k0 + LK_CHUNK < n ? k0 + LK_CHUNK : n;
        IBox b0, b1; int ns = -1, ng = -1;
        if (bbox_at(self, px[k0], py[k0], &b0) && bbox_at(self, px[k1 - 1], py[k1 - 1], &b1)) {
            IBox rr = { (b0.l < b1.l ? b0.l : b1.l) - 2, (b0.t < b1.t ? b0.t : b1.t) - 2, (b0.r > b1.r ? b0.r : b1.r) + 2, (b0.b > b1.b ? b0.b : b1.b) + 2 };
            ns = lk_collect_solid(self, &rr, cs, 64);
            if (check == 0 && ns >= 0) {
                ng = 0;
                for (int q = 0; q < 5 && ng >= 0; q++) { int c = lc_collect(self, seeobj[q], &rr, cg + ng, 64 - ng); ng = c < 0 ? -1 : ng + c; }
            } else ng = 0;   /* check already 2: the see-through test can no longer change it */
        }
        for (int k = k0; k < k1; k++) {
            if (ns < 0 || ng < 0) {   /* overflow / no mask: exact per-sample calls */
                if (check == 0) { int see = 0; for (int q = 0; q < 5 && !see; q++) see = gm_instance_place(self, px[k], py[k], seeobj[q]) != NULL; if (see) check = 2; }
                if (!lk_place_free_check(self, px[k], py[k])) return 1;
                continue;
            }
            if (!ns && (check || !ng)) continue;
            ColShape ss;
            if (!make_shape(self, px[k], py[k], &ss)) continue;   /* no mask: place_meeting false, place_free true */
            if (check == 0) for (int c = 0; c < ng; c++) if (shapes_collide(&ss, &cg[c])) { check = 2; break; }
            for (int c = 0; c < ns; c++) if (shapes_collide(&ss, &cs[c])) return 1;
        }
    }
    return check;
}
#ifndef __NDS__
long gm_lkcheck_n, gm_lkcheck_bad;
#endif
extern int gm_crowd_active;
int gm_crowd_look_skip(Inst* self, float tx, float ty, float* res);
void gm_crowd_look_store(Inst* self, float tx, float ty, float v);
static uint32_t lk_post_ep = 0xFFFFFFFFu, lk_post_gen;
Value N_scrLook(Inst* self, Inst* other, int argc, Value* argv) {
    extern uint32_t gm_first_gen;
    (void)other;
    CPROF_BEGIN;
    gmreal a0 = R(argc > 0 ? argv[0] : VR(0)), a1 = R(argc > 1 ? argv[1] : VR(0)), a2 = R(argc > 2 ? argv[2] : VR(0));
#ifdef __NDS__
    { extern int gm_gov_q; if (gm_crowd_active || gm_gov_q >= 2) { float r; if (gm_crowd_look_skip(self, a0, a1, &r)) { VSET(&G[GVAR_check], VR(r)); return G[GVAR_check]; } } }
#else
    if (gm_crowd_active) { float r; if (gm_crowd_look_skip(self, a0, a1, &r)) { VSET(&G[GVAR_check], VR(r)); return G[GVAR_check]; } }   /* v1.6 crowd mode */
#endif
    lk_mode_init();
    VSET(&G[GVAR_check], VR(0.0f));
    gmreal dir = F_point_direction(self->x, self->y, a0, a1);
    gmreal xadd = F_lengthdir_x(a2, dir), yadd = F_lengthdir_y(a2, dir);
    int32_t n = (int32_t)gm_round(F_round(((F_point_distance(self->x, self->y, a0, a1) - 8.0f) * gm_div(1.0f, a2))));
    int check = lk_loop(self, n, self->x, self->y, xadd, yadd, 0);
#ifndef __NDS__
    if (gc_on()) { int ref = lk_loop(self, n, self->x, self->y, xadd, yadd, 1); gm_lkcheck_n++;
        if (ref != check) { gm_lkcheck_bad++; fprintf(stderr, "LKCHECK mismatch %s native %d ref %d n %d\n", gm_objects[self->obj].name, check, ref, n); } }
#endif
    /* Exact post-condition of scrLook (only executed when solid flags or instance set actually changed since last scrLook) */
    if (lk_post_ep != gm_solid_epoch || lk_post_gen != gm_first_gen) {
        lk_set_solid(OBJ_objFatmanEating, 0); lk_set_solid(OBJ_objFatmanTelephone, 0);
        N_scrMoveSolidOn(self, other, 0, NULL);
        lk_set_solid(OBJ_objFurniture, 1);
        if (gm_obj_subtree_n[OBJ_objDoorV]) {
            for (int16_t* d = gm_obj_desc[OBJ_objDoorV]; *d >= 0; d++)
                for (Inst* i = gm_obj_head[*d]; i; i = i->onext)
                    if (!i->destroyed && i->active) VSET(VSLOT(i, VAR_test), VR((gmreal)i->solid));
        }
        lk_post_ep = gm_solid_epoch; lk_post_gen = gm_first_gen;
    }
    VSET(&G[GVAR_check], VR((gmreal)check));
#ifdef __NDS__
    { extern int gm_gov_q; if (gm_crowd_active || gm_gov_q >= 2) gm_crowd_look_store(self, a0, a1, (float)check); }
#else
    if (gm_crowd_active) gm_crowd_look_store(self, a0, a1, (float)check);
#endif
    CPROF_END("__scrLook");
    return G[GVAR_check];
}
