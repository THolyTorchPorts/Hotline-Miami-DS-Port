/* gm_path.c - paths and mp_grid pathfinding */
#include "gm_rt.h"
#include "gm_spk.h"
#include "gm_mem.h"

#define B(name) Value B_##name(Inst* self, Inst* other, int argc, Value* argv)
#define UNUSED (void)self; (void)other; (void)argc; (void)argv
#define ARGR(i) ((i) < argc ? R(argv[i]) : 0.0f)
#define ARGI(i) ((int)ARGR(i))

typedef struct { int used; int n, cap; float* x; float* y; float len; int closed, kind; } Path;
#define MAX_PATHS 128
static Path paths[MAX_PATHS];

static Path* getp(int id) { return (id >= 0 && id < MAX_PATHS && paths[id].used) ? &paths[id] : NULL; }
static void path_clear(Path* p) { p->n = 0; p->len = 0; }
static void path_push(Path* p, float x, float y) {
    /* v2.3 OOM: a path that cannot grow keeps the points it has (a shorter route) instead of writing past it */
    if ((p->n >= p->cap || !p->x || !p->y) && !GM_GROW2M(p->x, p->y, p->cap, p->n + 1, float, float, 16)) return;
    p->x[p->n] = x; p->y[p->n] = y; p->n++;
}
static void path_calc_len(Path* p) {
    float L = 0;
    for (int i = 1; i < p->n; i++) L += F_point_distance(p->x[i - 1], p->y[i - 1], p->x[i], p->y[i]);
    if (p->closed && p->n > 1) L += F_point_distance(p->x[p->n - 1], p->y[p->n - 1], p->x[0], p->y[0]);
    p->len = L;
}
static void path_point_at(Path* p, float pos, float* x, float* y) {
    if (p->n == 0) { *x = *y = 0; return; }
    if (p->n == 1 || p->len <= 0) { *x = p->x[0]; *y = p->y[0]; return; }
    if (pos < 0) pos = 0; if (pos > 1) pos = 1;
    float d = pos * p->len;
    int segs = p->closed ? p->n : p->n - 1;
    for (int i = 0; i < segs; i++) {
        int j = (i + 1) % p->n;
        float sl = F_point_distance(p->x[i], p->y[i], p->x[j], p->y[j]);
        if (d <= sl || i == segs - 1) {
            float t = sl > 0 ? d / sl : 0; if (t > 1) t = 1;
            *x = p->x[i] + (p->x[j] - p->x[i]) * t; *y = p->y[i] + (p->y[j] - p->y[i]) * t;
            return;
        }
        d -= sl;
    }
    *x = p->x[p->n - 1]; *y = p->y[p->n - 1];
}

B(path_add) { UNUSED; for (int i = 0; i < MAX_PATHS; i++) if (!paths[i].used) { paths[i].used = 1; path_clear(&paths[i]); paths[i].closed = 0; return VR((gmreal)i); } return VR(-1); }
B(path_exists) { UNUSED; return VR(getp(ARGI(0)) ? 1.0f : 0.0f); }
B(path_get_length) { UNUSED; Path* p = getp(ARGI(0)); return VR(p ? p->len : 0.0f); }
B(path_set_kind) { UNUSED; Path* p = getp(ARGI(0)); if (p) p->kind = ARGI(1); return VR(0); }
B(path_set_precision) { UNUSED; return VR(0); }
B(path_set_closed) { UNUSED; Path* p = getp(ARGI(0)); if (p) { p->closed = ARGI(1); path_calc_len(p); } return VR(0); }
B(path_end) { UNUSED; self->path_index = -1; self->path_speed = 0; return VR(0); }
B(path_start) {
    UNUSED;
    Path* p = getp(ARGI(0));
    if (!p || p->n == 0) { self->path_index = -1; return VR(0); }
    self->path_index = ARGI(0);
    self->path_speed = ARGR(1);
    self->path_endaction = ARGI(2);
    int absolute = ARGI(3);
    self->path_position = 0; self->path_posprev = 0;
    if (absolute) { self->path_xstart = 0; self->path_ystart = 0; self->x = p->x[0]; self->y = p->y[0]; }
    else { self->path_xstart = self->x - p->x[0]; self->path_ystart = self->y - p->y[0]; }
    return VR(0);
}

/* advance path following; returns 1 when path end reached */
int gm_path_step(Inst* in) {
    Path* p = getp(in->path_index);
    if (!p || p->len <= 0) return 0;
    int ended = 0;
    float dpos = in->path_speed / p->len;
    in->path_position += dpos;
    if (in->path_position >= 1 || in->path_position < 0) {
        ended = 1;
        switch (in->path_endaction) {
        case 0: in->path_position = in->path_position >= 1 ? 1 : 0; break;
        case 1: in->path_position = fmodf(in->path_position + 1, 1); break;
        case 2: in->path_position = fmodf(in->path_position + 1, 1); break;
        case 3: in->path_speed = -in->path_speed; in->path_position = in->path_position >= 1 ? 1 : 0; break;
        }
    }
    float nx, ny;
    path_point_at(p, in->path_position, &nx, &ny);
    nx += in->path_xstart; ny += in->path_ystart;
    if (nx != in->x || ny != in->y) {
        in->direction = F_point_direction(in->x, in->y, nx, ny);
    }
    in->x = nx; in->y = ny;
    if (ended && in->path_endaction == 0) { in->path_index = -1; in->path_speed = 0; }
    return ended;
}

/* ------------------------------------------------------------ mp_grid */
typedef struct { int used; float left, top; int hc, vc; float cw, ch; uint8_t* cell; uint32_t born; uint32_t ver; } Grid;
#define MAX_GRIDS 8
static Grid grids[MAX_GRIDS]; static uint32_t grid_born;
static Grid* getg(int id) { return (id >= 0 && id < MAX_GRIDS && grids[id].used) ? &grids[id] : NULL; }

B(mp_grid_create) {
    UNUSED;
    /* v0.8 bugfix (DECADENCE boss / enemies never pathing): the GML creates a new grid in every level room start
       (scrInitPathFinding: each floor, each restart) and never destroys one; with 8 slots mp_grid_create returned -1
       after ~8 rooms -> mp_grid_path always failed -> enemies/bosses stood still unless they had line of sight.
       When all slots are used, the OLDEST grid is recycled (only global.grid, the latest, is ever used). */
    { int fr = -1; uint32_t ob = 0xFFFFFFFFu;
      for (int i = 0; i < MAX_GRIDS; i++) { if (!grids[i].used) { fr = -1; break; } if (grids[i].born < ob) { ob = grids[i].born; fr = i; } }
      if (fr >= 0) { free(grids[fr].cell); memset(&grids[fr], 0, sizeof(Grid)); } }
    for (int i = 0; i < MAX_GRIDS; i++) if (!grids[i].used) {
        grids[i].born = ++grid_born;
        Grid* g = &grids[i];
        g->used = 1; g->left = ARGR(0); g->top = ARGR(1); g->hc = ARGI(2); g->vc = ARGI(3); g->cw = ARGR(4); g->ch = ARGR(5);
        if (g->hc < 1) g->hc = 1; if (g->vc < 1) g->vc = 1;
        g->cell = (uint8_t*)calloc(g->hc * g->vc, 1);
        if (!g->cell) { gm_oom_note((uint32_t)(g->hc * g->vc)); g->used = 0; return VR(-1); }   /* v2.3 OOM: no grid */
        return VR((gmreal)i);
    }
    return VR(-1);
}
void gm_mp_grids_reset(void) { for (int i = 0; i < MAX_GRIDS; i++) if (grids[i].used) { free(grids[i].cell); memset(&grids[i], 0, sizeof(Grid)); } }

B(mp_grid_add_instances) {
    UNUSED;
    Grid* g = getg(ARGI(0)); if (!g) return VR(0);
    int obj = ARGI(1), prec = ARGI(2);
    WithIt it; with_begin(&it, (gmreal)obj, self, other);
    Inst* i;
    while ((i = with_next(&it))) {
        IBox bb; if (!gm_inst_bbox(i, &bb)) continue;
        int cx0 = (int)floorf((bb.l - g->left) / g->cw), cx1 = (int)floorf((bb.r - g->left) / g->cw);
        int cy0 = (int)floorf((bb.t - g->top) / g->ch), cy1 = (int)floorf((bb.b - g->top) / g->ch);
        if (cx0 < 0) cx0 = 0; if (cy0 < 0) cy0 = 0; if (cx1 >= g->hc) cx1 = g->hc - 1; if (cy1 >= g->vc) cy1 = g->vc - 1;
        for (int cy = cy0; cy <= cy1; cy++) for (int cx = cx0; cx <= cx1; cx++) {
            if (g->cell[cy * g->hc + cx]) continue;
            if (prec) {
                float x1 = g->left + cx * g->cw, y1 = g->top + cy * g->ch;
                if (!gm_collision_rect_inst(i, x1, y1, x1 + g->cw - 1, y1 + g->ch - 1, 1)) continue;
            }
            g->cell[cy * g->hc + cx] = 1; g->ver++;
        }
    }
    with_end(&it);
    return VR(0);
}
B(mp_grid_draw) { UNUSED; return VR(0); }

/* A* (v2.9: compact uint16_t buffers save ~180 KB RAM; packed (cy<<8|cx) eliminates all % and / divides in the inner loop) */
#define PCACHE_N 16
typedef struct { uint32_t born, ver; int start, goal, diag, cnt, valid; uint16_t* seq; } PCache;
static PCache pc[PCACHE_N]; static int pc_next;
static uint16_t* a_gcost; static uint16_t* a_parent; static uint8_t* a_state;
static uint16_t* a_heap; static uint16_t* a_hkey;
static int a_capN, a_ca, a_cb, a_cc, a_cd, a_ce;
void gm_path_trim(void) {
    if (gm_is_lowmem()) {
        free(a_gcost); free(a_parent); free(a_state); free(a_heap); free(a_hkey);
        a_gcost = a_parent = a_heap = a_hkey = NULL; a_state = NULL;
        a_capN = a_ca = a_cb = a_cc = a_cd = a_ce = 0;
        for (int q = 0; q < PCACHE_N; q++) { free(pc[q].seq); pc[q].seq = NULL; pc[q].valid = 0; }
    }
}
extern int gm_crowd_active;
int gm_crowd_path_deny(Inst* self);
B(mp_grid_path) {
    UNUSED;
    Grid* g = getg(ARGI(0)); Path* p = getp(ARGI(1));
    if (!g || !p) return VR(0);
    float xs = ARGR(2), ys = ARGR(3), xg = ARGR(4), yg = ARGR(5); int diag = ARGI(6);
    int sx = (int)floorf((xs - g->left) / g->cw), sy = (int)floorf((ys - g->top) / g->ch);
    int gx = (int)floorf((xg - g->left) / g->cw), gy = (int)floorf((yg - g->top) / g->ch);
    int hc = g->hc, vc = g->vc;
    /* v1.6/v2.9: budget new A* searches per step (cache hits are free). On NDS always active when an enemy already has a path
       so bursts of alerted police in Police HQ spread their A* over 2-3 frames instead of spiking 25+ ms in one step. */
    int use_budget = gm_crowd_active;
#ifdef __NDS__
    use_budget = 1;
#endif
    if (use_budget && p->n >= 2 && sx >= 0 && sy >= 0 && sx < hc && sy < vc && gx >= 0 && gy >= 0 && gx < hc && gy < vc &&
        !g->cell[sy * hc + sx] && !g->cell[gy * hc + gx]) {
        int hit = 0, ps = sy * hc + sx, pg = gy * hc + gx;
        for (int q = 0; q < PCACHE_N; q++) { PCache* c = &pc[q];
            if (c->valid && c->born == g->born && c->ver == g->ver && c->start == ps && c->goal == pg && c->diag == diag) { hit = 1; break; } }
        if (!hit && gm_crowd_path_deny(self)) { p->x[0] = xs; p->y[0] = ys; path_calc_len(p); return VR(1); }
    }
    path_clear(p);
    if (sx < 0 || sy < 0 || sx >= hc || sy >= vc || gx < 0 || gy < 0 || gx >= hc || gy >= vc) return VR(0);
    if (g->cell[sy * hc + sx] || g->cell[gy * hc + gx]) return VR(0);
    int N = hc * vc;
    if (N >= 65534) return VR(0);
    /* v1.5 LOGIC: A* result memo (cell sequence) */
    int pstart = sy * hc + sx, pgoal = gy * hc + gx;
    for (int q = 0; q < PCACHE_N; q++) {
        PCache* c = &pc[q];
        if (!c->valid || c->born != g->born || c->ver != g->ver || c->start != pstart || c->goal != pgoal || c->diag != diag) continue;
        if (c->cnt == 0) return VR(0);
        path_push(p, xs, ys);
        for (int i = 1; i < c->cnt - 1; i++) { int cc = c->seq[i];
            path_push(p, g->left + (cc % hc) * g->cw + g->cw * 0.5f, g->top + (cc / hc) * g->ch + g->ch * 0.5f); }
        path_push(p, xg, yg);
        path_calc_len(p);
        return VR(1);
    }
    PCache* pce = &pc[pc_next]; pc_next = (pc_next + 1) & (PCACHE_N - 1);
    free(pce->seq); pce->seq = NULL; pce->valid = 1; pce->born = g->born; pce->ver = g->ver; pce->start = pstart; pce->goal = pgoal; pce->diag = diag; pce->cnt = 0;
    int hcap = N * 2;
    if (hcap < 256) hcap = 256;
    if (N > a_capN || !a_gcost || !a_parent || !a_state || !a_heap || !a_hkey || a_cd < hcap || a_ce < hcap) {
        GM_GROW(a_gcost, a_ca, N, uint16_t); GM_GROW(a_parent, a_cb, N, uint16_t); GM_GROW(a_state, a_cc, N, uint8_t);
        GM_GROW(a_heap, a_cd, hcap, uint16_t); GM_GROW(a_hkey, a_ce, hcap, uint16_t);
        if (a_ca < N || a_cb < N || a_cc < N || a_cd < hcap || a_ce < hcap || !a_gcost || !a_parent || !a_state || !a_heap || !a_hkey) return VR(0);
        a_capN = N;
    }
    uint16_t* const gcost = a_gcost; uint16_t* const parent = a_parent; uint8_t* const state = a_state;
    uint16_t* const heap = a_heap; uint16_t* const hkey = a_hkey;
    const uint8_t* const cell = g->cell;
    uint32_t spk0 = SPK_T(); (void)spk0;
    memset(state, 0, (size_t)N);
    int hn = 0;
    int packed = (hc <= 256 && vc <= 256);
    #define HPUSH(c, f) do { int _i = hn++; uint16_t _k = (uint16_t)((f) > 65534 ? 65534 : (f)); \
        while (_i > 0) { int _p = (_i - 1) >> 1; if (hkey[_p] <= _k) break; heap[_i] = heap[_p]; hkey[_i] = hkey[_p]; _i = _p; } \
        heap[_i] = (uint16_t)(c); hkey[_i] = _k; } while (0)
    int start = sy * hc + sx, goal = gy * hc + gx;
    gcost[start] = 0; parent[start] = 0xFFFFu; state[start] = 1;
    HPUSH(packed ? ((sy << 8) | sx) : start, (abs(sx - gx) + abs(sy - gy)) * 10);
    int found = 0, iter = 0;
    int max_iter = gm_is_lowmem() ? (N * 2) : (N * 4);
    while (hn > 0 && iter++ < max_iter) {
        uint16_t raw = heap[0];
        { uint16_t lc = heap[--hn], lk = hkey[hn]; int i = 0;
          while (1) { int c = (i << 1) + 1; if (c >= hn) break; if (c + 1 < hn && hkey[c + 1] < hkey[c]) c++; if (hkey[c] >= lk) break; heap[i] = heap[c]; hkey[i] = hkey[c]; i = c; }
          if (hn > 0) { heap[i] = lc; hkey[i] = lk; } }
        int cx, cy, cur;
        if (packed) { cx = raw & 255; cy = raw >> 8; cur = cy * hc + cx; }
        else { cur = raw; cx = cur % hc; cy = cur / hc; }
        if (state[cur] == 2) continue;
        state[cur] = 2;
        if (cur == goal) { found = 1; break; }
        int gcur = gcost[cur];
        for (int dy = -1; dy <= 1; dy++) {
            int ny = cy + dy; if ((unsigned)ny >= (unsigned)vc) continue;
            int nrow = ny * hc;
            for (int dx = -1; dx <= 1; dx++) {
                if (!dx && !dy) continue;
                if (dx && dy && !diag) continue;
                int nx = cx + dx; if ((unsigned)nx >= (unsigned)hc) continue;
                int nc = nrow + nx;
                if (cell[nc] || state[nc] == 2) continue;
                if (dx && dy && (cell[cur + dx] || cell[nrow + cx])) continue;  /* no corner cutting */
                int ng = gcur + ((dx && dy) ? 14 : 10);
                if (state[nc] == 0 || ng < gcost[nc]) {
                    gcost[nc] = (uint16_t)ng; parent[nc] = (uint16_t)cur;
                    state[nc] = 1;
                    if (hn < hcap) HPUSH(packed ? ((ny << 8) | nx) : nc, ng + (abs(nx - gx) + abs(ny - gy)) * 10);
                }
            }
        }
    }
    SPK_ADD(SPK_PATH_T, SPK_T() - spk0); SPK_ADD(SPK_PATH_N, iter);
    #undef HPUSH
    if (!found) return VR(0);   /* memo entry stays cnt == 0 */
    /* reconstruct */
    int cnt = 0; for (uint16_t c = (uint16_t)goal; c != 0xFFFFu; c = parent[c]) cnt++;
    uint16_t* seq = (uint16_t*)malloc((size_t)cnt * sizeof(uint16_t));
    if (!seq) { gm_oom_note((uint32_t)(cnt * sizeof(uint16_t))); return VR(0); }
    int k = cnt; for (uint16_t c = (uint16_t)goal; c != 0xFFFFu; c = parent[c]) seq[--k] = c;
    pce->seq = seq; pce->cnt = cnt;   /* reuse seq directly for cache (avoids second malloc+memcpy+free!) */
    path_push(p, xs, ys);
    for (int i = 1; i < cnt - 1; i++) {
        int c = seq[i];
        path_push(p, g->left + (c % hc) * g->cw + g->cw * 0.5f, g->top + (c / hc) * g->ch + g->ch * 0.5f);
    }
    path_push(p, xg, yg);
    path_calc_len(p);
    return VR(1);
}
