/* gm_wq.c - v1.3 render: static world layers drawn by the GPU from prebuilt GX command lists.
 *
 * Room-placed instances that draw exactly their own sprite (no draw event, or objWall's draw_sprite_ext of its own
 * state), never move / animate, and sit above the floor are "static records". Each frame the draw collection loop
 * validates them (bit compare of the drawn state; any change -> the instance is dynamic from then on) instead of
 * sorting + running their draw event. Records with the same depth form a layer; a layer is drawn at its place in
 * the depth order (before dynamic instances of the same depth) as ONE display-list op (OP_STATIC). The platform
 * layer replays per-128px-chunk packed GX command lists whose vertices are in WORLD coordinates (quarter pixels,
 * relative to the chunk origin); the camera (rotation, sway, translation) is the GX modelview matrix loaded once
 * per chunk. Vertex z = rank of the record in its layer (instance order), so the depth test keeps the exact
 * overlap order of opaque quads whatever the chunk order. Lists are rebuilt only when a texture moves in VRAM or
 * the layer changes. */
#include "gm_draw.h"
#include "gm_mem.h"
#include <string.h>
#include <math.h>

#ifdef __NDS__
#include <nds.h>

#define WQ_CELL_LOG 7               /* 128 px chunks */
typedef struct {
    Inst* inst; uint32_t serial, seen;
    uint32_t fx, fy, fxs, fys, fang, falpha, fimg, fdepth; int32_t spr, blend;
    int32_t cx[4], cy[4];           /* world corners, 16.16 */
    int16_t u[4], v[4];             /* texels */
    const PakFrame* fr;
    int16_t layer; uint16_t rank; uint8_t a5, alive;
} WqRec;
typedef struct {
    int32_t ox, oy;                 /* origin (world px) */
    int32_t x0, y0, x1, y1;         /* world bbox */
    uint16_t first, n;              /* records (layer order index range in lay_recs) */
    uint32_t* gx; int gxn, gxcap;   /* packed GX words */
    uint8_t valid, missing;
    int16_t ndep; int16_t dep_t[12]; uint32_t dep_param[12]; const PakFrame* dep_fr[12];
} WqChunk;
typedef struct {
    int32_t key; float depth;
    int nrec; int* recs;            /* record indices sorted by (chunk, rank) */
    int nch; WqChunk* ch;
    uint8_t dirty;
} WqLayer;

static WqRec* recs; static int nrec, reccap;
static WqLayer lays[64]; static int nlay;
static int lay_order[64], lay_pos;
static uint32_t wq_frame, wq_gen = 1;
static uint32_t wq_epoch = 0xFFFFFFFF; extern uint32_t gm_room_epoch; static uint32_t wq_serial_max; static int wq_on, wq_any_dirty;
int gm_wq_disable;                  /* debug / A-B switch */

extern int gm_room;
extern int gm_hud_mode;
extern int32_t gm_floor_key;
extern Inst* gm_inst_head; extern Inst* gm_inst_tail;
extern void E_objWall_8_0(Inst*, Inst*) __attribute__((weak));
int gm_wq_camera(int32_t* cam);
extern void gm_sincos_deg_fx(float deg, int32_t* sn, int32_t* cs);
#define WFB(f) (((union { float f_; uint32_t u_; }){ .f_ = (f) }).u_)
static inline int32_t wfx(float f) {           /* = gm_draw.c fx16 (truncating, saturating) */
    uint32_t u = WFB(f), a = u & 0x7FFFFFFFu; int e = (int)(a >> 23) - 127;
    if (e < -16) return 0;
    if (e >= 15) return (u >> 31) ? -0x7FFFFFFF : 0x7FFFFFFF;
    uint32_t m = (a & 0x7FFFFFu) | 0x800000u;
    int32_t r = e >= 7 ? (int32_t)(m << (e - 7)) : (int32_t)(m >> (7 - e));
    return (u >> 31) ? -r : r;
}
static inline int32_t wmul(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 16); }
static inline int wfx_ok(float f) { return ((WFB(f) >> 23) & 0xFF) < 127 + 13; }   /* |f| < 8192 */

static void wq_reset(void) {
    for (int l = 0; l < nlay; l++) { for (int c = 0; c < lays[l].nch; c++) free(lays[l].ch[c].gx); free(lays[l].ch); free(lays[l].recs); }
    memset(lays, 0, sizeof lays); nlay = 0; nrec = 0; wq_gen++;
}

void wq_frame_begin(int cull_on) {
    wq_frame++;
    wq_on = cull_on && !gm_wq_disable;
    if (wq_on && gm_room_epoch != wq_epoch) {   /* (not in rmPause: the frozen frame keeps replaying this room's layers) */
        wq_reset(); wq_epoch = gm_room_epoch;
        wq_serial_max = gm_inst_tail ? gm_inst_tail->serial : 0;   /* only instances existing at room start */
    }
}

static int lay_get(int32_t key, float depth) {
    for (int l = 0; l < nlay; l++) if (lays[l].key == key) return l;
    if (nlay >= 64) return -1;
    memset(&lays[nlay], 0, sizeof lays[nlay]); lays[nlay].key = key; lays[nlay].depth = depth; lays[nlay].dirty = 1;
    return nlay++;
}

/* returns 1 when the instance is drawn by its static layer this frame */
int wq_visit(Inst* i, int eligible) {
    if (!wq_on) return 0;
    int r = i->room_cell - 1;
    if (r >= 0) {
        if (r < nrec && recs[r].inst == i && recs[r].alive) {
            WqRec* q = &recs[r];
            if (q->fx == WFB(i->x) && q->fy == WFB(i->y) && q->fimg == WFB(i->image_index) && q->spr == i->sprite_index &&
                q->fxs == WFB(i->image_xscale) && q->fys == WFB(i->image_yscale) && q->fang == WFB(i->image_angle) &&
                q->falpha == WFB(i->image_alpha) && q->blend == i->image_blend && q->fdepth == WFB(i->depth)) {
                q->seen = wq_frame; return 1;
            }
            q->alive = 0; lays[q->layer].dirty = 1; wq_any_dirty = 1;
            i->pad2[1] = 1;                     /* changed: dynamic from now on */
        }
        i->room_cell = 0;
        return 0;
    }
    if (!eligible || i->pad2[1] || i->serial > wq_serial_max) return 0;
    /* never moves / animates, above the floor, sprite drawn by the integer fast path of gm_draw_sprite_general */
    int spr = i->sprite_index;
    if (spr < 0 || spr >= GM_NUM_SPRITES || !spr_exists(spr)) return 0;
    const PakSprite* sp = &pak_sprites[spr];
    if (sp->nframes <= 0 || sp->tscale_q != 128) return 0;
    if ((WFB(i->hspeed) | WFB(i->vspeed) | WFB(i->speed)) & 0x7FFFFFFFu) { i->pad2[1] = 1; return 0; }
    if (i->path_index >= 0 || (sp->nframes > 1 && (WFB(i->image_speed) & 0x7FFFFFFFu))) { i->pad2[1] = 1; return 0; }
    if (sp->mip_qx && (WFB(i->image_xscale) & 0x7FFFFFFFu) < 0x3F800000u) { i->pad2[1] = 1; return 0; }
    int32_t key = FKEY(i->depth);
    if (key > gm_floor_key) return 0;
    if (!(wfx_ok(i->x) && wfx_ok(i->y) && wfx_ok(i->image_xscale) && wfx_ok(i->image_yscale))) { i->pad2[1] = 1; return 0; }
    if (WFB(i->image_alpha) & 0x80000000u) { i->pad2[1] = 1; return 0; }
    int img = (int)floorf(i->image_index) % sp->nframes; if (img < 0) img += sp->nframes;
    const PakFrame* fr = spr_frame(spr, img);
    if (!fr || !fr->data_size || frame_raw_size(fr) > 64 * 1024) { i->pad2[1] = 1; return 0; }
    int l = lay_get(key, i->depth);
    if (l < 0) return 0;
    if (nrec >= 65535) return 0;
    /* v2.3 OOM: no new static record this frame; the instance is simply drawn the dynamic way */
    if ((nrec >= reccap || !recs) && !GM_GROWM(recs, reccap, nrec + 1, WqRec, 512)) return 0;
    WqRec* q = &recs[nrec];
    memset(q, 0, sizeof *q);
    q->inst = i; q->serial = i->serial; q->seen = wq_frame; q->alive = 1; q->layer = (int16_t)l;
    q->fx = WFB(i->x); q->fy = WFB(i->y); q->fimg = WFB(i->image_index); q->spr = spr; q->fxs = WFB(i->image_xscale);
    q->fys = WFB(i->image_yscale); q->fang = WFB(i->image_angle); q->falpha = WFB(i->image_alpha); q->blend = i->image_blend;
    q->fdepth = WFB(i->depth); q->fr = fr;
    /* = gm_draw_sprite_general fast path + sprite_quad_fx geometry */
    int iu0 = 0, iv0 = 0, iu1 = sp->w, iv1 = sp->h;
    int empty = fr->bx1 < fr->bx0 || fr->by1 < fr->by0;
    if (!empty) {
        if (fr->bx0 > iu0) iu0 = fr->bx0; if (fr->bx1 + 1 < iu1) iu1 = fr->bx1 + 1;
        if (fr->by0 > iv0) iv0 = fr->by0; if (fr->by1 + 1 < iv1) iv1 = fr->by1 + 1;
        if (iu1 <= iu0 || iv1 <= iv0) empty = 1;
    }
    int a5 = (wfx(i->image_alpha) * 31 + 32768) >> 16; if (a5 > 31) a5 = 31;
    q->a5 = (uint8_t)(empty || a5 <= 0 ? 0 : a5);
    int32_t X = wfx(i->x), Y = wfx(i->y), XS = wfx(i->image_xscale), YS = wfx(i->image_yscale), exx, exy, eyx, eyy;
    if (WFB(i->image_angle) & 0x7FFFFFFFu) {
        int32_t C, S; gm_sincos_deg_fx(i->image_angle, &S, &C);
        exx = wmul(XS, C); exy = -wmul(XS, S); eyx = wmul(YS, S); eyy = wmul(YS, C);
    } else { exx = XS; exy = 0; eyx = 0; eyy = YS; }
    int32_t LX[2] = { (iu0 - sp->xo) << 16, (iu1 - sp->xo) << 16 }, LY[2] = { (iv0 - sp->yo) << 16, (iv1 - sp->yo) << 16 };
    static const uint8_t cxi[4] = { 0, 1, 1, 0 }, cyi[4] = { 0, 0, 1, 1 };
    for (int k = 0; k < 4; k++) {
        int32_t lx = LX[cxi[k]], ly = LY[cyi[k]];
        q->cx[k] = X + wmul(lx, exx) + wmul(ly, eyx); q->cy[k] = Y + wmul(lx, exy) + wmul(ly, eyy);
        q->u[k] = (int16_t)(cxi[k] ? iu1 : iu0); q->v[k] = (int16_t)(cyi[k] ? iv1 : iv0);
    }
    i->room_cell = ++nrec;
    lays[l].dirty = 1; wq_any_dirty = 1;
    return 1;
}

static inline int rec_cell(const WqRec* p) { return (((int)(p->cy[0] >> 16) >> WQ_CELL_LOG) << 12) + (((int)(p->cx[0] >> 16) >> WQ_CELL_LOG) & 4095); }
static int wq_cmp(const void* a, const void* b) {
    const WqRec* p = &recs[*(const int*)a]; const WqRec* q = &recs[*(const int*)b];
    int cp = rec_cell(p), cq = rec_cell(q);
    if (cp != cq) return cp < cq ? -1 : 1;
    return p->serial < q->serial ? -1 : p->serial > q->serial;
}
static int wq_cmp_serial(const void* a, const void* b) {
    const WqRec* p = &recs[*(const int*)a]; const WqRec* q = &recs[*(const int*)b];
    return p->serial < q->serial ? -1 : p->serial > q->serial;
}
static void layer_rebuild(int l) {
    WqLayer* L = &lays[l];
    for (int c = 0; c < L->nch; c++) free(L->ch[c].gx);
    free(L->ch); L->ch = NULL; L->nch = 0;
    int n = 0;
    for (int r = 0; r < nrec; r++) if (recs[r].alive && recs[r].layer == l) n++;
    if (!GM_REALLOC(L->recs, (n ? n : 1) * sizeof(int))) { L->nrec = 0; return; }   /* v2.3 OOM: layer stays empty */
    L->nrec = n;
    n = 0;
    for (int r = 0; r < nrec; r++) if (recs[r].alive && recs[r].layer == l) L->recs[n++] = r;
    qsort(L->recs, n, sizeof(int), wq_cmp_serial);
    for (int k = 0; k < n; k++) recs[L->recs[k]].rank = (uint16_t)k;
    qsort(L->recs, n, sizeof(int), wq_cmp);
    /* chunks: runs of the same cell */
    for (int k = 0; k < n; ) {
        int c0 = rec_cell(&recs[L->recs[k]]);
        int e = k + 1;
        while (e < n && rec_cell(&recs[L->recs[e]]) == c0) e++;
        if (!GM_REALLOC(L->ch, (L->nch + 1) * sizeof(WqChunk))) break;   /* v2.3 OOM: fewer chunks in this layer */
        WqChunk* C = &L->ch[L->nch++]; memset(C, 0, sizeof *C);
        C->first = (uint16_t)k; C->n = (uint16_t)(e - k);
        C->x0 = C->y0 = 0x7FFFFFFF; C->x1 = C->y1 = -0x7FFFFFFF;
        for (int j = k; j < e; j++) { WqRec* q = &recs[L->recs[j]];
            for (int v = 0; v < 4; v++) { int32_t x = q->cx[v] >> 16, y = q->cy[v] >> 16;
                if (x < C->x0) C->x0 = x; if (x + 1 > C->x1) C->x1 = x + 1; if (y < C->y0) C->y0 = y; if (y + 1 > C->y1) C->y1 = y + 1; } }
        C->ox = (C->x0 + C->x1) >> 1; C->oy = (C->y0 + C->y1) >> 1;
        k = e;
    }
    L->dirty = 0;
}
/* after the collection loop: drop records not drawn this frame, rebuild changed layers, order layers by depth */
void wq_frame_mid(void) {
    lay_pos = 0;
    if (!wq_on) { for (int l = 0; l < nlay; l++) lay_order[l] = -1; return; }
    for (int r = 0; r < nrec; r++) if (recs[r].alive && recs[r].seen != wq_frame) {
        recs[r].alive = 0; lays[recs[r].layer].dirty = 1; wq_any_dirty = 1; }
    if (wq_any_dirty) { for (int l = 0; l < nlay; l++) if (lays[l].dirty) layer_rebuild(l); wq_any_dirty = 0; }
    int m = 0;
    for (int l = 0; l < nlay; l++) if (lays[l].nrec) lay_order[m++] = l;
    for (int a = 1; a < m; a++) { int t = lay_order[a], b = a; while (b > 0 && lays[lay_order[b - 1]].key < lays[t].key) { lay_order[b] = lay_order[b - 1]; b--; } lay_order[b] = t; }
    for (int a = m; a < 64; a++) lay_order[a] = -1;
}
/* next layer in depth order: key + depth; 0 = none left */
int wq_peek(int32_t* key, float* depth) {
    if (!wq_on || lay_pos >= 64 || lay_order[lay_pos] < 0) return 0;
    *key = lays[lay_order[lay_pos]].key; *depth = lays[lay_order[lay_pos]].depth; return 1;
}
extern DisplayList gm_dl;
extern void gm_call_draw_event(Inst* i);
void wq_emit_next(int cvx0, int cvy0, int cvx1, int cvy1) {
    int l = lay_order[lay_pos++];
    WqLayer* L = &lays[l];
    int32_t cam[6];
    if (!gm_wq_camera(cam)) {
        /* unusual draw state at this depth (blend mode / fog left set by an earlier draw event, ...): exact
           fallback = the normal per-instance draw of the visible records */
        for (int k = 0; k < L->nrec; k++) {
            WqRec* q = &recs[L->recs[k]];
            int x = (int)(q->cx[0] >> 16);
            int y = (int)(q->cy[0] >> 16);
            if (x + 512 < cvx0 || x - 512 > cvx1 || y + 512 < cvy0 || y - 512 > cvy1) continue;
            gm_call_draw_event(q->inst);
        }
        return;
    }
    if (!gm_dl_reserve(&gm_dl, 2048)) return;   /* v2.3 OOM: the static layer is not drawn this frame */
    DrawOp* op = &gm_dl.ops[gm_dl.n++];
    memset(op, 0, sizeof *op);
    op->op = OP_STATIC; op->tex.id = (int16_t)l; op->tex.img = (int16_t)(wq_gen & 0x7FFF);
    int32_t* d = (int32_t*)op->v;
    for (int k = 0; k < 6; k++) d[k] = cam[k];
    d[6] = cvx0; d[7] = cvy0; d[8] = cvx1; d[9] = cvy1;
    op->alpha = 1.0f;
}

/* ---------------------------------------------------------------- GX lists (platform side) */
extern int plat_wq_tex(const PakFrame* fr, uint32_t* param, uint32_t* pal);
static uint32_t* gb; static int gbn, gbcap, ghdr, gcnt;
/* v2.3 OOM: g_need() reports whether the GX staging buffer really has room. g_bad latches a failure so the
   whole chunk build is abandoned (chunk_build's caller sees gbn == 0) instead of writing past gb. */
static int g_bad;
static inline int g_need(int n) {
    if (gbn + n <= gbcap && gb) return 1;
    if (!GM_GROW(gb, gbcap, (gbn + n) * 2 + 256, uint32_t)) { g_bad = 1; return 0; }
    return 1;
}
static inline void g_cmd(int cmd, int np) {
    if (gcnt == 4 || ghdr < 0) { if (!g_need(1)) return; ghdr = gbn++; gb[ghdr] = 0; gcnt = 0; }
    if (ghdr < 0) return;
    gb[ghdr] |= (uint32_t)cmd << (8 * gcnt); gcnt++;
    g_need(np);
}
#define G_PARAM(x) do { if (gbn < gbcap) gb[gbn++] = (uint32_t)(x); else g_bad = 1; } while (0)
/* builds the chunk's packed commands into gb (tint/alpha: pause replay) */
static void chunk_build(WqLayer* L, WqChunk* C, int32_t tint, int amul32, int* missing) {
    gbn = 0; ghdr = -1; gcnt = 0; g_bad = 0;
    uint32_t lfmt = 0xFFFFFFFF, lparam = 0xFFFFFFFF, lpal = 0xFFFFFFFF, lcol = 0xFFFFFFFF;
    *missing = 0; C->ndep = 0;
    for (int j = C->first; j < C->first + C->n; j++) {
        WqRec* q = &recs[L->recs[j]];
        if (!q->a5) continue;
        uint32_t param, pal;
        int t = plat_wq_tex(q->fr, &param, &pal);
        if (C->ndep >= 0) {
            int k = 0; while (k < C->ndep && C->dep_fr[k] != q->fr) k++;
            if (k == C->ndep) { if (k < 12) { C->dep_fr[k] = q->fr; C->dep_t[k] = (int16_t)t; C->dep_param[k] = param; C->ndep++; } else C->ndep = -1; }
        }
        if (t < 0) { *missing = 1; continue; }
        int a5 = q->a5; if (amul32 < 32) a5 = (a5 * amul32) >> 5;
        if (a5 <= 0) continue;
        int tf = (param >> 26) & 7;
        int transl = a5 < 31 || tf == GL_RGB32_A3 || tf == GL_RGB8_A5;
        uint32_t fmt = POLY_ALPHA(a5) | POLY_ID(transl ? 1 + (q->rank % 62) : 0) | POLY_CULL_NONE;
        int32_t c = q->blend;
        if ((tint & 0xFFFFFF) != 0xFFFFFF) c = (((c & 255) * (tint & 255)) >> 8) | (((((c >> 8) & 255) * ((tint >> 8) & 255)) >> 8) << 8) | (((((c >> 16) & 255) * ((tint >> 16) & 255)) >> 8) << 16);
        uint32_t col = gm_c555(c);
        if (fmt != lfmt || param != lparam || pal != lpal) {
            g_cmd(0x29, 1); G_PARAM(fmt); g_cmd(0x2A, 1); G_PARAM(param); g_cmd(0x2B, 1); G_PARAM(pal); g_cmd(0x40, 1); G_PARAM(GL_QUADS);
            lfmt = fmt; lparam = param; lpal = pal; lcol = 0xFFFFFFFF;
        }
        if (col != lcol) { g_cmd(0x20, 1); G_PARAM(col); lcol = col; }
        for (int v = 0; v < 4; v++) {
            int32_t vx = (q->cx[v] - (C->ox << 16) + (1 << 13)) >> 14, vy = (q->cy[v] - (C->oy << 16) + (1 << 13)) >> 14;
            g_cmd(0x22, 1); G_PARAM((uint32_t)(uint16_t)(q->u[v] << 4) | ((uint32_t)(uint16_t)(q->v[v] << 4) << 16));
            g_cmd(0x23, 2); G_PARAM((uint32_t)(uint16_t)vx | ((uint32_t)(uint16_t)vy << 16)); G_PARAM((uint32_t)(uint16_t)q->rank);
        }
    }
    /* v2.3 OOM: the staging buffer ran out mid-build, so the command list is truncated and would be invalid GX
       input - throw it away. The layer is drawn the ordinary dynamic way until memory frees up. */
    if (g_bad) { gbn = 0; *missing = 1; }
}
static int chunk_deps_ok(WqChunk* C) {
    if (C->ndep < 0) return 0;
    for (int k = 0; k < C->ndep; k++) {
        uint32_t param, pal;
        int t = plat_wq_tex(C->dep_fr[k], &param, &pal);
        if (t != C->dep_t[k] || (t >= 0 && param != C->dep_param[k])) return 0;
    }
    return 1;
}
/* v1.7: number of quads of the chunk that are really emitted AND touch the view rectangle (world px, 2 px margin). The geometry engine clips away
   quads that are completely outside the view (they use no polygon / vertex RAM), so the budget only has to count these. The old estimate counted every
   record of every 128 px chunk touching the screen (up to ~2.4x the visible area, 8 vertices each at the edges) and ran dry in decoration-heavy rooms:
   `break` then dropped every remaining chunk and layer = decoration vanishing. */
static int chunk_quads_in_view(const WqLayer* L, const WqChunk* C, int vx0, int vy0, int vx1, int vy1) {
    int n = 0;
    vx0 -= 2; vy0 -= 2; vx1 += 2; vy1 += 2;
    for (int j = C->first; j < C->first + C->n; j++) {
        const WqRec* q = &recs[L->recs[j]];
        if (!q->a5) continue;
        int32_t mnx = q->cx[0], mxx = mnx, mny = q->cy[0], mxy = mny;
        for (int v = 1; v < 4; v++) {
            int32_t x = q->cx[v], y = q->cy[v];
            if (x < mnx) mnx = x; if (x > mxx) mxx = x;
            if (y < mny) mny = y; if (y > mxy) mxy = y;
        }
        if ((mxx >> 16) < vx0 || (mnx >> 16) > vx1 || (mxy >> 16) < vy0 || (mny >> 16) > vy1) continue;
        n++;
    }
    return n;
}
/* replays one OP_STATIC; returns the number of polygons, adds the z range used to *pz */
void wq_present(const DrawOp* op, int32_t tint, float alpha, int* pz, int* npoly, int* nvert) {
    int l = op->tex.id;
    if (op->tex.img != (int16_t)(wq_gen & 0x7FFF) || l < 0 || l >= nlay) return;   /* stale (frozen frame of another cache) */
    WqLayer* L = &lays[l];
    if (L->dirty) return;
    const int32_t* d = (const int32_t*)op->v;
    int32_t m00 = d[0], m01 = d[1], m10 = d[2], m11 = d[3], tx = d[4], ty = d[5];
    int amul = alpha >= 1.0f ? 32 : (int)(alpha * 32.0f);
    int plain = (tint & 0xFFFFFF) == 0xFFFFFF && amul >= 32;
    int z0 = *pz;
    for (int c = 0; c < L->nch; c++) {
        WqChunk* C = &L->ch[c];
        if (C->x1 < d[6] || C->x0 > d[8] || C->y1 < d[7] || C->y0 > d[9]) continue;
        int cn = (C->x0 >= d[6] && C->x1 <= d[8] && C->y0 >= d[7] && C->y1 <= d[9]) ? C->n : chunk_quads_in_view(L, C, d[6], d[7], d[8], d[9]);   /* v1.7 */
        if (!cn) continue;
        if (*npoly + cn >= 2000 || *nvert + cn * 8 >= 6100) continue;   /* v1.7: skip this chunk only (was: break = every later chunk / layer lost) */
        const uint32_t* w; int wn;
        if (plain) {
            if (!C->valid || C->missing || !chunk_deps_ok(C)) {
                int miss; chunk_build(L, C, 0xFFFFFF, 32, &miss);
                if (!GM_REALLOC(C->gx, (gbn ? gbn : 1) * 4)) { C->valid = 0; C->gxn = 0; continue; }   /* v2.3 OOM */
                memcpy(C->gx, gb, gbn * 4); C->gxn = gbn;
                C->valid = 1; C->missing = (uint8_t)miss;
            }
            w = C->gx; wn = C->gxn;
        } else { int miss; chunk_build(L, C, tint, amul, &miss); w = gb; wn = gbn; C->valid = 0; }
        if (!wn) continue;
        /* camera: screen quarter px = M * (vertex quarter px) + 4*(M*origin + t); +2 = round to the nearest pixel
           like the CPU path's snapping (the rasterizer truncates) */
        int32_t Tx = (wmul(C->ox << 16, m00) + wmul(C->oy << 16, m01) + tx + (1 << 13)) >> 14;
        int32_t Ty = (wmul(C->ox << 16, m10) + wmul(C->oy << 16, m11) + ty + (1 << 13)) >> 14;
        MATRIX_CONTROL = GL_MODELVIEW;
        MATRIX_LOAD4x3 = m00 >> 4; MATRIX_LOAD4x3 = m10 >> 4; MATRIX_LOAD4x3 = 0;
        MATRIX_LOAD4x3 = m01 >> 4; MATRIX_LOAD4x3 = m11 >> 4; MATRIX_LOAD4x3 = 0;
        MATRIX_LOAD4x3 = 0; MATRIX_LOAD4x3 = 0; MATRIX_LOAD4x3 = 1 << 12;
        MATRIX_LOAD4x3 = Tx; MATRIX_LOAD4x3 = Ty; MATRIX_LOAD4x3 = z0;
        for (int k = 0; k < wn; k++) GFX_FIFO = w[k];
        *npoly += cn;
        {   /* vertex RAM: polys crossing the screen edge are clipped into up to 8 vertices */
            int32_t sx0 = Tx >> 2, sy0 = Ty >> 2, r = ((C->x1 - C->x0) + (C->y1 - C->y0));
            *nvert += (sx0 - r >= 0 && sy0 - r >= 0 && sx0 + r < 256 && sy0 + r < 192) ? cn * 4 : cn * 8; }
    }
    MATRIX_IDENTITY = 0;
    *pz = z0 + ((L->nrec + 1) & ~1);
}
#else   /* PC harness: static layers are not used (the software raster draws every instance) */
void wq_frame_begin(int cull_on) { (void)cull_on; }
int wq_visit(Inst* i, int eligible) { (void)i; (void)eligible; return 0; }
void wq_frame_mid(void) {}
int wq_peek(int32_t* key, float* depth) { (void)key; (void)depth; return 0; }
void wq_emit_next(int a, int b, int c, int d) { (void)a; (void)b; (void)c; (void)d; }
#endif
