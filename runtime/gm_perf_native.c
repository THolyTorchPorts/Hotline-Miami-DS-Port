/* gm_perf_native.c - v0.6/v0.7 perf: native versions of hot GML helper scripts (registered in tools/gmlc.py
   NATIVE_SCRIPTS). Same semantics as the GML (iteration order, global side effects), no `with` stack / ds_list
   boxing. Called by every enemy every step (scrMoveSolidOn/Off) or per weapon per check (scrInstanceNearest). */
#include "gm_rt.h"
#include "gm_mem.h"

extern Value B_ds_list_create(Inst* self, Inst* other, int argc, Value* argv);
extern Value B_ds_list_destroy(Inst* self, Inst* other, int argc, Value* argv);

/* `with obj solid = v` for one object (and its descendants): every active, not destroyed instance */
static void set_solid(int obj, int v) {
    if (obj < 0 || obj >= GM_NUM_OBJECTS || !gm_obj_subtree_n[obj]) return;
    for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++)
        for (Inst* i = gm_obj_head[*d]; i; i = i->onext)
            if (!i->destroyed && i->active) gm_set_solid(i, v);
}

/* v0.9 perf-logic: the instances of the toggled families are listed once per gm_first_gen (bumped on every
   create / destroy / (de)activation / restore, i.e. whenever the set of active not-destroyed instances can change);
   each enemy calls scrMoveSolidOn/Off 2-4 times per step. Same instances, same values as the family walks. */
static Inst** ms_list; static int ms_n, ms_non, ms_cap; static uint32_t ms_gen;
static void ms_add_family(int obj) {
    if (obj < 0 || obj >= GM_NUM_OBJECTS || !gm_obj_subtree_n[obj]) return;
    for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++)
        for (Inst* i = gm_obj_head[*d]; i; i = i->onext)
            if (!i->destroyed && i->active) {
                if ((ms_n >= ms_cap || !ms_list) && !GM_GROWM(ms_list, ms_cap, ms_n + 1, Inst*, 64)) return;   /* v2.3 OOM */
                ms_list[ms_n++] = i;
            }
}
static void ms_refresh(void) {
    extern uint32_t gm_first_gen;
    if (ms_list && ms_gen == gm_first_gen) return;
    ms_n = 0;
    ms_add_family(OBJ_objWallSoftH); ms_add_family(OBJ_objWallSoftV);
    ms_add_family(OBJ_objGlassPanelH); ms_add_family(OBJ_objGlassPanelV);
    ms_add_family(OBJ_objGlassPanelHBroken); ms_add_family(OBJ_objGlassPanelVBroken);
    ms_non = ms_n;   /* [0, ms_non): scrMoveSolidOn set; [0, ms_n): scrMoveSolidOff set */
    ms_add_family(OBJ_objFatmanEating); ms_add_family(OBJ_objFatmanTelephone);
    if (!ms_list) { ms_cap = 0; GM_GROWM(ms_list, ms_cap, 64, Inst*, 64); }
    if (!ms_list) { ms_cap = 0; ms_n = ms_non = 0; return; }   /* v2.3 OOM: retried on the next call */
    ms_gen = gm_first_gen;
}
/* v1.5 LOGIC: repeated same-direction calls with no solid change in between (gm_solid_epoch) and the same instance
   set (gm_first_gen) are no-ops: skip the walk. */
static uint32_t ms_on_ep = 0xFFFFFFFFu, ms_on_gen, ms_off_ep = 0xFFFFFFFFu, ms_off_gen;
/* scrMoveSolidOn: with objWallSoftH/V, objGlassPanelH/V, objGlassPanelHBroken/VBroken solid=1 */
Value N_scrMoveSolidOn(Inst* self, Inst* other, int argc, Value* argv) {
    extern uint32_t gm_first_gen;
    (void)self; (void)other; (void)argc; (void)argv;
    if (ms_on_ep == gm_solid_epoch && ms_on_gen == gm_first_gen && ms_list && ms_gen == gm_first_gen) return VR(0);
    ms_refresh();
    for (int k = 0; k < ms_non; k++) gm_set_solid(ms_list[k], 1);
    ms_on_ep = gm_solid_epoch; ms_on_gen = gm_first_gen;
    return VR(0);
}
/* scrMoveSolidOff: the same six + objFatmanEating / objFatmanTelephone, solid=0 */
Value N_scrMoveSolidOff(Inst* self, Inst* other, int argc, Value* argv) {
    extern uint32_t gm_first_gen;
    (void)self; (void)other; (void)argc; (void)argv;
    if (ms_off_ep == gm_solid_epoch && ms_off_gen == gm_first_gen && ms_list && ms_gen == gm_first_gen) return VR(0);
    ms_refresh();
    for (int k = 0; k < ms_n; k++) gm_set_solid(ms_list[k], 0);
    ms_off_ep = gm_solid_epoch; ms_off_gen = gm_first_gen;
    return VR(0);
}

/* global.result / global.instance only exist when some other GML still uses them (globalvar of this script) */
#ifdef GVAR_result
#define SET_RESULT(v) VSET(&G[GVAR_result], (v))
#else
#define SET_RESULT(v) ((void)0)
#endif
#ifdef GVAR_instance
#define SET_INSTANCE(v) VSET(&G[GVAR_instance], (v))
#define GET_INSTANCE() G[GVAR_instance]
#else
static Value nat_instance;
#define SET_INSTANCE(v) (nat_instance = (v))
#define GET_INSTANCE() nat_instance
#endif
/* scrInstanceNearest(obj, n): id of the instance whose distance equals the n-th smallest distance (the last such
   instance in `with` order wins), -12324 when none. Sets global.list/myx/myy/result/instance like the script. */
static int fcmp(const void* a, const void* b) { float x = *(const float*)a, y = *(const float*)b; return x < y ? -1 : x > y ? 1 : 0; }
/* v2.3 OOM: the three candidate arrays are walked in lockstep, so nr_cap is only raised when all three grew. */
static Inst** nr_in; static float* nr_ds; static float* nr_sd; static int nr_cap;
static int near_grow(int need) {
    static int ca, cb, cc;
    if (need <= nr_cap && nr_in && nr_ds && nr_sd) return 1;
    GM_GROWM(nr_in, ca, need, Inst*, 64); GM_GROWM(nr_ds, cb, need, float, 64); GM_GROWM(nr_sd, cc, need, float, 64);
    if (!nr_in || !nr_ds || !nr_sd) { nr_cap = 0; return 0; }
    nr_cap = ca; if (cb < nr_cap) nr_cap = cb; if (cc < nr_cap) nr_cap = cc;
    return nr_cap >= need;
}
Value N_scrInstanceNearest(Inst* self, Inst* other, int argc, Value* argv) {
    /* v2.3 OOM: no local aliases of nr_in/nr_ds/nr_sd - near_grow() may realloc them inside the loops below. */
    Value lst = B_ds_list_create(self, other, 0, NULL);
#ifdef GVAR_list
    VSET(&G[GVAR_list], lst);
#endif
    gmreal mx = self->x, my = self->y;
#ifdef GVAR_myx
    VSET(&G[GVAR_myx], VR(mx));
#endif
#ifdef GVAR_myy
    VSET(&G[GVAR_myy], VR(my));
#endif
    int obj = (int)R(argc > 0 ? argv[0] : VR(0));
    int n = 0;
    if (obj >= 0 && obj < GM_NUM_OBJECTS) {
        int16_t* d = gm_obj_desc[obj];
        for (; *d >= 0; d++)
            for (Inst* i = gm_obj_head[*d]; i; i = i->onext) {
                if (i->destroyed || !i->active) continue;
                if (n >= nr_cap && !near_grow(n + 1)) break;   /* v2.3 OOM: rank only what fits */
                nr_in[n++] = i;
            }
        if (gm_obj_desc[obj][0] >= 0 && gm_obj_desc[obj][1] >= 0)   /* creation order across descendant lists (as with_begin) */
            for (int a = 1; a < n; a++) { Inst* k = nr_in[a]; int b = a - 1; while (b >= 0 && nr_in[b]->serial > k->serial) { nr_in[b + 1] = nr_in[b]; b--; } nr_in[b + 1] = k; }
    } else if (obj >= 100000 || obj == -1 || obj == -2 || obj == -3) {
        /* not used by the game with these targets: keep the generic (slow) semantics out of scope */
        Inst* i = obj == -1 ? self : obj == -2 ? other : obj >= 100000 ? gm_find_id(obj) : NULL;
        if (i && i != &gm_dummy && !i->destroyed && i->active) { if (near_grow(n + 1)) nr_in[n++] = i; }   /* v2.3 OOM */
    }
    for (int k = 0; k < n; k++) { nr_ds[k] = F_point_distance(nr_in[k]->x, nr_in[k]->y, mx, my); nr_sd[k] = nr_ds[k]; }
    gmreal result;
    if (n > 0) {
        qsort(nr_sd, n, sizeof(float), fcmp);
        int idx = (int)R(argc > 1 ? argv[1] : VR(0));
        result = (idx >= 0 && idx < n) ? nr_sd[idx] : 0.0f;
    } else result = -12324.0f;
    SET_RESULT(VR(result));
    if (FGT(result, 0.0f)) {
        for (int k = 0; k < n; k++) if (!nr_in[k]->destroyed && REQ(nr_ds[k], result)) SET_INSTANCE(VR((gmreal)nr_in[k]->id));
    } else SET_INSTANCE(VR(-12324.0f));
    { Value a[1] = { lst }; B_ds_list_destroy(self, other, 1, a); }
    return GET_INSTANCE();
}
