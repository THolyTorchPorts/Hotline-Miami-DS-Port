/* gm_core.c - instances, variables, events, main step loop */
#include "gm_draw.h"
#include "gm_spk.h"
#include "gm_mem.h"
extern int gm_gov_q;   /* v1.5 SWEEP adaptive quality level (gm_perf_gov.c) */
#if defined(__NDS__) && (defined(HM_DEBUGCON) || defined(HM_PERFLOG))
#include <nds/timers.h>
#define PROF_T() cpuGetTiming()
#else
#define PROF_T() 0
#endif
uint32_t gm_prof_obj[GM_NUM_OBJECTS][2];
#if defined(__NDS__) && defined(HM_PERFLOG)
/* v0.6 perf: zone timers (release-code timing log, see plat_nds.c perf_frame_end):
   0..9 logic phases, 10..15 draw phases, 16 side-effect draw, 17 audio, 18 room change */
uint32_t gm_pz[24];
#define HM_PZ 1
#endif
int gm_draw_enabled = 1;
uint32_t gm_logic_steps = 0;   /* v2.4 FIX (2): 60 Hz logic steps run so far (main.c); PERFLOG "st" field */
#ifdef __NDS__
extern volatile const char* hm_dbg_where; extern volatile int hm_dbg_obj;
#define WHERE(s) (hm_dbg_where = (s))
#define WHO(o) (hm_dbg_obj = (o))
#else
#define WHERE(s)
#define WHO(o)
#endif

Value G[GM_NUM_GVARS > 0 ? GM_NUM_GVARS : 1];
Inst gm_dummy;
Inst* gm_inst_head;
Inst* gm_inst_tail;
Inst* gm_obj_head[GM_NUM_OBJECTS];
int gm_instance_count;
int16_t* gm_obj_desc[GM_NUM_OBJECTS];
int gm_obj_desc_n[GM_NUM_OBJECTS];
int32_t gm_obj_subtree_n[GM_NUM_OBJECTS];
static inline void subtree_add(int o, int d) { int g = 0; while (o >= 0 && g++ < 64) { gm_obj_subtree_n[o] += d; o = gm_objects[o].parent; } }
int32_t gm_next_id = 100001;
uint32_t gm_frame;
static uint32_t serial_counter;

/* hot event caches */
static GMEventFn ev_create[GM_NUM_OBJECTS], ev_destroy[GM_NUM_OBJECTS], ev_step[3][GM_NUM_OBJECTS],
    ev_draw[GM_NUM_OBJECTS], ev_animend[GM_NUM_OBJECTS],
    ev_roomstart[GM_NUM_OBJECTS], ev_roomend[GM_NUM_OBJECTS], ev_drawgui[GM_NUM_OBJECTS],
    ev_predraw[GM_NUM_OBJECTS], ev_outside[GM_NUM_OBJECTS], ev_gamestart[GM_NUM_OBJECTS],
    ev_drawguiend[GM_NUM_OBJECTS], ev_endpath[GM_NUM_OBJECTS];
static uint8_t obj_has_input[GM_NUM_OBJECTS];   /* has keyboard/mouse events */
static uint8_t obj_has_alarm[GM_NUM_OBJECTS];
static uint8_t obj_has_col[GM_NUM_OBJECTS];
float gm_spr_nframes_f[GM_NUM_SPRITES > 0 ? GM_NUM_SPRITES : 1];   /* (float)nframes per sprite, 0 if none */

/* instance-set generation: bumped whenever an instance is linked/unlinked or event tables change.
   Per-event instance arrays (creation order) are rebuilt lazily when it changes. */
uint32_t gm_inst_gen = 1;
static uint32_t destroy_pending;
enum { EVL_BEGIN, EVL_STEP, EVL_END, EVL_OUTSIDE, EVL_INPUT, EVL_COL, EVL_ANIMEND, EVL_N };
typedef struct { Inst** a; int n, cap; uint32_t gen; } EvList;
static EvList evl[EVL_N];
static int evl_has(int k, int o);
static EvList* evl_get(int k) {
    EvList* L = &evl[k];
    if (L->gen == gm_inst_gen) return L;
    L->gen = gm_inst_gen; L->n = 0;
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (!evl_has(k, i->obj)) continue;
        if ((L->n >= L->cap || !L->a) && !GM_GROWM(L->a, L->cap, L->n + 1, Inst*, 64)) break;   /* v2.3 OOM */
        L->a[L->n++] = i;
    }
    return L;
}
Inst** gm_evlist_cols(int* n) { EvList* L = evl_get(EVL_COL); *n = L->n; return L->a; }

static int evl_has(int k, int o) {
    switch (k) {
    case EVL_BEGIN: return ev_step[1][o] != 0;
    case EVL_STEP: return ev_step[0][o] != 0;
    case EVL_END: return ev_step[2][o] != 0;
    case EVL_OUTSIDE: return ev_outside[o] != 0;
    case EVL_INPUT: return obj_has_input[o];
    case EVL_COL: return obj_has_col[o];
    case EVL_ANIMEND: return ev_animend[o] != 0;
    }
    return 0;
}

GMEventFn gm_create_fn(int obj) { return (obj >= 0 && obj < GM_NUM_OBJECTS) ? ev_create[obj] : 0; }   /* v1.0 perf: create incl. overrides */
GMEventFn gm_event_fn(int obj, int type, int num) {
    if (obj < 0 || obj >= GM_NUM_OBJECTS) return 0;
    for (const GMEvEntry* e = gm_objects[obj].events; e->type >= 0; e++)
        if (e->type == type && e->num == num) return e->fn;
    return 0;
}
int gm_has_event(int obj, int type, int num) { return gm_event_fn(obj, type, num) != 0; }

int gm_obj_is(int obj, int anc) {
    int g = 0;
    while (obj >= 0 && g++ < 64) {
        if (obj == anc) return 1;
        obj = gm_objects[obj].parent;
    }
    return 0;
}

static void build_tables(void) {
    for (int o = 0; o < GM_NUM_OBJECTS; o++) {
        ev_create[o] = gm_event_fn(o, 0, 0);
        ev_destroy[o] = gm_event_fn(o, 1, 0);
        ev_step[0][o] = gm_event_fn(o, 3, 0);
        ev_step[1][o] = gm_event_fn(o, 3, 1);
        ev_step[2][o] = gm_event_fn(o, 3, 2);
        ev_draw[o] = gm_event_fn(o, 8, 0);
        ev_drawgui[o] = gm_event_fn(o, 8, 64);
        ev_drawguiend[o] = gm_event_fn(o, 8, 75);
        ev_predraw[o] = gm_event_fn(o, 8, 76);
        ev_animend[o] = gm_event_fn(o, 7, 7);
        ev_roomstart[o] = gm_event_fn(o, 7, 4);
        ev_roomend[o] = gm_event_fn(o, 7, 5);
        ev_outside[o] = gm_event_fn(o, 7, 0);
        ev_gamestart[o] = gm_event_fn(o, 7, 2);
        ev_endpath[o] = gm_event_fn(o, 7, 8);
        for (int a = 0; a < 12; a++) if (gm_event_fn(o, 2, a)) { obj_has_alarm[o] = 1; break; }
        for (const GMEvEntry* e = gm_objects[o].events; e->type >= 0; e++)
            if (e->type == 5 || e->type == 6 || e->type == 9 || e->type == 10) obj_has_input[o] = 1;
        obj_has_col[o] = gm_objects[o].cols && gm_objects[o].cols[0].obj >= 0;
        /* descendants */
        int n = 0; int16_t tmp[GM_NUM_OBJECTS];
        for (int c = 0; c < GM_NUM_OBJECTS; c++) if (gm_obj_is(c, o)) tmp[n++] = (int16_t)c;
        gm_obj_desc[o] = (int16_t*)malloc((n + 1) * sizeof(int16_t));
        if (!gm_obj_desc[o]) gm_fatal("out of memory (object descendant tables)");   /* v2.3 OOM: boot-time */
        memcpy(gm_obj_desc[o], tmp, n * sizeof(int16_t));
        gm_obj_desc[o][n] = -1;
        gm_obj_desc_n[o] = n;
    }
}

/* ------------------------------------------------------------ id table */
static Inst** idtab; static int idcap, idcount;
static uint32_t idhash(int32_t id) { return (uint32_t)id * 2654435761u; }
static void id_insert(Inst* in);
/* v2.3 OOM: a failed rehash keeps the old table (dropping it would lose every live id and then fault on the
   NULL table). Returns 0 so the caller can refuse the insert rather than probe a full table forever. */
static int id_rehash(int ncap) {
    Inst** old = idtab; int oc = idcap;
    Inst** nt = (Inst**)calloc(ncap, sizeof(Inst*));
    if (!nt) { gm_oom_note((uint32_t)(ncap * sizeof(Inst*))); return 0; }
    idtab = nt; idcap = ncap; idcount = 0;
    for (int i = 0; i < oc; i++) if (old[i] && old[i] != &gm_dummy) id_insert(old[i]);
    free(old);
    return 1;
}
static void id_insert(Inst* in) {
    if ((idcount + 1) * 2 > idcap) {
        if (!id_rehash(idcap ? idcap * 2 : 1024) && (!idtab || idcount + 1 >= idcap)) return;   /* v2.3 OOM */
    }
    uint32_t m = idcap - 1, h = idhash(in->id) & m;
    while (idtab[h] && idtab[h] != &gm_dummy) h = (h + 1) & m;
    idtab[h] = in; idcount++;
}
Inst* gm_find_id(int32_t id) {
    if (!idcap) return NULL;
    uint32_t m = idcap - 1, h = idhash(id) & m;
    while (idtab[h]) {
        if (idtab[h] != &gm_dummy && idtab[h]->id == id) return idtab[h];
        h = (h + 1) & m;
    }
    return NULL;
}
static void id_remove(Inst* in) {
    if (!idcap) return;
    uint32_t m = idcap - 1, h = idhash(in->id) & m;
    while (idtab[h]) {
        if (idtab[h] == in) { idtab[h] = &gm_dummy; idcount--; /* tombstone counts towards load */ idcount++; return; }
        h = (h + 1) & m;
    }
}

/* ------------------------------------------------------------ variables */
Value gm_var_get(Inst* in, int id) {
    if (!in->vcap) return VR(0);
    uint16_t key = (uint16_t)(id + 1);
    { VarEnt* e = &in->vars[in->vlast]; if (e->id == key) return e->v; }   /* last hit (x = x + 1 patterns) */
    uint32_t m = in->vcap - 1, h = ((uint32_t)id * 40503u) & m;
    for (;;) {
        VarEnt* e = &in->vars[h];
        if (e->id == key) { in->vlast = (uint16_t)h; return e->v; }
        if (!e->id) return VR(0);
        h = (h + 1) & m;
    }
}

static void var_grow(Inst* in) {
    int oc = in->vcap; VarEnt* old = in->vars;
    int nc = oc ? oc * 2 : (gm_is_lowmem() ? 8 : 16);
    VarEnt* nv = (VarEnt*)calloc(nc, sizeof(VarEnt));
    if (!nv) { gm_oom_note((uint32_t)(nc * sizeof(VarEnt))); return; }   /* v2.3 OOM: keep the old table */
    in->vars = nv;
    in->vcap = (uint16_t)nc; in->vcount = 0; in->vlast = 0;
    for (int i = 0; i < oc; i++) if (old[i].id) {
        uint32_t m = nc - 1, h = ((uint32_t)(old[i].id - 1) * 40503u) & m;
        while (in->vars[h].id) h = (h + 1) & m;
        in->vars[h] = old[i]; in->vcount++;
    }
    free(old);
}

Value* gm_var_slot(Inst* in, int id) {
    if (in == &gm_dummy) { static Value d; d = VR(0); return &d; }
    uint16_t key = (uint16_t)(id + 1);
    if (in->vcap) { VarEnt* e = &in->vars[in->vlast]; if (e->id == key) return &e->v; }
    if ((in->vcount + 1) * 4 > in->vcap * 3) var_grow(in);
    /* v2.3 OOM: var_grow may have kept a full (or still absent) table. The probe below would then spin forever
       or dereference NULL, so a scratch slot is returned instead: that one variable is not persisted. */
    if (!in->vars || in->vcount + 1 >= in->vcap) { static Value d; d = VR(0); return &d; }
    uint32_t m = in->vcap - 1, h = ((uint32_t)id * 40503u) & m;
    for (;;) {
        VarEnt* e = &in->vars[h];
        if (e->id == key) { in->vlast = (uint16_t)h; return &e->v; }
        if (!e->id) { e->id = key; e->v = VR(0); in->vcount++; in->vlast = (uint16_t)h; return &e->v; }
        h = (h + 1) & m;
    }
}

static void vars_free(Inst* in) {
    for (int i = 0; i < in->vcap; i++) if (in->vars[i].id && v_isbox(in->vars[i].v)) v_release(in->vars[i].v);
    free(in->vars); in->vars = NULL; in->vcap = in->vcount = 0; in->vlast = 0;
}

/* ------------------------------------------------------------ lookup */
/* v0.6 perf: first-instance cache per object (objPlayer.x, instance_exists(...) walk every descendant list).
   gm_first_gen is bumped whenever the answer can change: link/unlink, destroy, (de)activation, save restore. */
uint32_t gm_first_gen = 1;
static struct { uint32_t gen; Inst* i; } first_cache[GM_NUM_OBJECTS];
Inst* gm_first(int obj) {
    if (obj < 0 || obj >= GM_NUM_OBJECTS) return &gm_dummy;
    if (first_cache[obj].gen == gm_first_gen) return first_cache[obj].i;
    Inst* best = NULL;
    for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++) {
        for (Inst* i = gm_obj_head[*d]; i; i = i->onext)
            if (!i->destroyed && i->active) { if (!best || i->serial < best->serial) best = i; break; }
    }
    first_cache[obj].gen = gm_first_gen; first_cache[obj].i = best ? best : &gm_dummy;
    return first_cache[obj].i;
}

Inst* gm_inst(gmreal target, Inst* self, Inst* other) {
    int32_t t = (int32_t)target;
    if (t == -1) return self;
    if (t == -2) return other ? other : &gm_dummy;
    if (t >= 100000) { Inst* i = gm_find_id(t); return (i && !i->destroyed) ? i : &gm_dummy; }
    if (t >= 0 && t < GM_NUM_OBJECTS) return gm_first(t);
    return &gm_dummy;
}

/* ------------------------------------------------------------ with iteration */
static Inst** wstack; static int wtop, wcap;
int with_mark(void) { return wtop; }
void with_reset(int m) { if (m < wtop) wtop = m; }
static void wpush(Inst* i) {
    if ((wtop >= wcap || !wstack) && !GM_GROWM(wstack, wcap, wtop + 1, Inst*, gm_is_lowmem() ? 512 : 4096)) return;   /* v2.3 OOM */
    wstack[wtop++] = i;
}

void with_begin(WithIt* it, gmreal target, Inst* self, Inst* other) {
    it->base = wtop; it->pos = 0;
    int32_t t = (int32_t)target;
    if (t == -1) { if (self && self != &gm_dummy) wpush(self); }
    else if (t == -2) { if (other && other != &gm_dummy) wpush(other); }
    else if (t == -3) {
        for (Inst* i = gm_inst_head; i; i = i->next) if (!i->destroyed && i->active) wpush(i);
    } else if (t >= 100000) {
        Inst* i = gm_find_id(t);
        if (i && !i->destroyed && i->active) wpush(i);
    } else if (t >= 0 && t < GM_NUM_OBJECTS) {
        int16_t* d = gm_obj_desc[t];
        if (d[1] < 0) {
            for (Inst* i = gm_obj_head[d[0]]; i; i = i->onext) if (!i->destroyed && i->active) wpush(i);
        } else {
            /* merge by creation order across descendant lists */
            int start = wtop;
            for (; *d >= 0; d++)
                for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed && i->active) wpush(i);
            /* insertion sort by serial (lists are short) */
            for (int a = start + 1; a < wtop; a++) {
                Inst* k = wstack[a]; int b = a - 1;
                while (b >= start && wstack[b]->serial > k->serial) { wstack[b + 1] = wstack[b]; b--; }
                wstack[b + 1] = k;
            }
        }
    }
    it->n = wtop - it->base;
}

Inst* with_next(WithIt* it) {
    while (it->pos < it->n) {
        Inst* i = wstack[it->base + it->pos++];
        if (!i->destroyed) return i;
    }
    return NULL;
}
void with_end(WithIt* it) { wtop = it->base; }

/* ------------------------------------------------------------ builtin vars */
void gm_set_hspeed(Inst* in, gmreal v) {
    in->hspeed = v;
    in->speed = sqrtf(in->hspeed * in->hspeed + in->vspeed * in->vspeed);
    if (in->hspeed != 0 || in->vspeed != 0) in->direction = F_point_direction(0, 0, in->hspeed, in->vspeed);
}
void gm_set_vspeed(Inst* in, gmreal v) {
    in->vspeed = v;
    in->speed = sqrtf(in->hspeed * in->hspeed + in->vspeed * in->vspeed);
    if (in->hspeed != 0 || in->vspeed != 0) in->direction = F_point_direction(0, 0, in->hspeed, in->vspeed);
}
static void update_hv(Inst* in) {
    in->hspeed = F_lengthdir_x(in->speed, in->direction);
    in->vspeed = F_lengthdir_y(in->speed, in->direction);
}
void gm_set_speed(Inst* in, gmreal v) { in->speed = v; update_hv(in); }
void gm_set_direction(Inst* in, gmreal v) {
    /* v1.3 logic: exact fast paths for |v| < 720 (fmodf is exact: v, v-360 by Sterbenz, v+360 as before); soft-float
       fmodf only outside. -0.0 stays -0.0 like fmodf(-0, 360). */
    int32_t k = FKEY(v);
    if (k >= 0 && k < 0x43B40000) { }
    else if (k >= 0x43B40000 && k < 0x44340000) v = v - 360.0f;
    else if (k < 0 && k > -0x43B40000) v = v + 360.0f;
    else { v = fmodf(v, 360.0f); if (v < 0) v += 360.0f; }
    in->direction = v; update_hv(in);
}
void gm_set_depth(Inst* in, gmreal v) { in->depth = v; }

gmreal gm_bv_get(Inst* in, int bv) {
    IBox bb;
    switch (bv) {
    case BV_image_number: return spr_exists(in->sprite_index) ? (gmreal)pak_sprites[in->sprite_index].nframes : 0.0f;
    case BV_sprite_width: return spr_exists(in->sprite_index) ? pak_sprites[in->sprite_index].w * in->image_xscale : 0.0f;
    case BV_sprite_height: return spr_exists(in->sprite_index) ? pak_sprites[in->sprite_index].h * in->image_yscale : 0.0f;
    case BV_sprite_xoffset: return spr_exists(in->sprite_index) ? pak_sprites[in->sprite_index].xo : 0.0f;
    case BV_sprite_yoffset: return spr_exists(in->sprite_index) ? pak_sprites[in->sprite_index].yo : 0.0f;
    case BV_bbox_left: if (gm_inst_bbox(in, &bb)) return (gmreal)bb.l; return in->x;
    case BV_bbox_right: if (gm_inst_bbox(in, &bb)) return (gmreal)bb.r; return in->x;
    case BV_bbox_top: if (gm_inst_bbox(in, &bb)) return (gmreal)bb.t; return in->y;
    case BV_bbox_bottom: if (gm_inst_bbox(in, &bb)) return (gmreal)bb.b; return in->y;
    case BV_id: return (gmreal)in->id;
    case BV_object_index: return (gmreal)in->obj;
    }
    return 0;
}

/* ------------------------------------------------------------ creation / destruction */
static void link_inst(Inst* in) {
    in->prev = gm_inst_tail; in->next = NULL;
    if (gm_inst_tail) gm_inst_tail->next = in; else gm_inst_head = in;
    gm_inst_tail = in;
    /* per-object list: append at tail to keep creation order */
    Inst* h = gm_obj_head[in->obj];
    in->onext = NULL;
    if (!h) { gm_obj_head[in->obj] = in; in->oprev = NULL; }
    else { while (h->onext) h = h->onext; h->onext = in; in->oprev = h; }
    gm_instance_count++;
    gm_inst_gen++; gm_first_gen++;
    subtree_add(in->obj, 1);
}

static void unlink_inst(Inst* in) {
    if (in->prev) in->prev->next = in->next; else gm_inst_head = in->next;
    if (in->next) in->next->prev = in->prev; else gm_inst_tail = in->prev;
    if (in->oprev) in->oprev->onext = in->onext; else gm_obj_head[in->obj] = in->onext;
    if (in->onext) in->onext->oprev = in->oprev;
    gm_instance_count--;
    gm_inst_gen++; gm_first_gen++;
    subtree_add(in->obj, -1);
}

uint32_t gm_created[GM_NUM_OBJECTS];   /* v1.7 bullet profile: instances created per object type */
#ifdef HM_SPK
static Inst* gm_create_instance_(gmreal x, gmreal y, int obj, Inst* creator, int run_create, int32_t forced_id);
Inst* gm_create_instance(gmreal x, gmreal y, int obj, Inst* creator, int run_create, int32_t forced_id) {
    static int depth; uint32_t t0 = depth ? 0 : SPK_T(); depth++;
    Inst* r = gm_create_instance_(x, y, obj, creator, run_create, forced_id);
    if (!--depth) { SPK_ADD(SPK_CR_T, SPK_T() - t0); SPK_ADD(SPK_CR_N, 1); }
    return r;
}
static Inst* gm_create_instance_(gmreal x, gmreal y, int obj, Inst* creator, int run_create, int32_t forced_id) {
#else
Inst* gm_create_instance(gmreal x, gmreal y, int obj, Inst* creator, int run_create, int32_t forced_id) {
#endif
    if (obj < 0 || obj >= GM_NUM_OBJECTS) return &gm_dummy;
    /* v1.3 logic: 32-byte (cache line) aligned, see the Inst field order in gm.h */
    size_t isz = (sizeof(Inst) + 31) & ~(size_t)31;
    Inst* in = (Inst*)aligned_alloc(32, isz);
    if (!in) {
        gm_oom_note((uint32_t)isz);
        gm_mem_emergency();
        in = (Inst*)aligned_alloc(32, isz);
        if (!in) return &gm_dummy;
    }
    memset(in, 0, sizeof(Inst));
    gm_created[obj]++;
    const GMObject* o = &gm_objects[obj];
    in->id = forced_id ? forced_id : gm_next_id++;
    if (forced_id && forced_id >= gm_next_id) gm_next_id = forced_id + 1;
    in->obj = (int16_t)obj;
    in->active = 1;
    in->x = in->xprevious = in->xstart = x;
    in->y = in->yprevious = in->ystart = y;
    in->image_speed = 1; in->image_xscale = 1; in->image_yscale = 1; in->image_alpha = 1;
    in->image_blend = 0xFFFFFF;
    in->sprite_index = o->sprite; in->mask_index = o->mask;
    in->depth = (gmreal)o->depth;
    in->visible = o->visible; in->solid = o->solid; in->persistent = o->persistent;
    in->path_index = -1; in->path_scale = 1;
    in->gravity_direction = 270;
    for (int a = 0; a < 12; a++) in->alarm[a] = -1;
    in->serial = ++serial_counter;
    in->gdyn = -1;
    link_inst(in);
    id_insert(in);
    if (run_create && ev_create[obj]) {
        in->in_create = 1;
        ev_create[obj](in, creator ? creator : in);
        in->in_create = 0;
    }
    return in;
}

void gm_instance_destroy(Inst* in) {
    if (!in || in == &gm_dummy || in->destroyed) return;
    in->destroyed = 1; gm_first_gen++;
    destroy_pending++;
    if (ev_destroy[in->obj]) ev_destroy[in->obj](in, in);
}

static void free_inst(Inst* in) {
    { extern void gm_grid_forget(Inst* in); gm_grid_forget(in); }
    unlink_inst(in);
    id_remove(in);
    vars_free(in);
    free(in);
}

void gm_remove_destroyed(void) {
    if (!destroy_pending) return;
    destroy_pending = 0;
    uint32_t spk0 = SPK_T(); (void)spk0;
    Inst* i = gm_inst_head;
    while (i) {
        Inst* n = i->next;
        if (i->destroyed) free_inst(i);
        i = n;
    }
    SPK_ADD(SPK_RM_T, SPK_T() - spk0);
}

/* remove instance without destroy event (room change) */
void gm_inst_discard(Inst* in) { free_inst(in); }

void gm_perform_event(Inst* self, Inst* other, int type, int num) {
    GMEventFn f = gm_event_fn(self->obj, type, num);
    if (f) f(self, other);
}

void gm_event_perform_obj(Inst* self, Inst* other, int obj, int type, int num) {
    GMEventFn f = gm_event_fn(obj, type, num);
    if (f) f(self, other);
}

/* ------------------------------------------------------------ step */
#define FBITS(f) (((union { float f_; uint32_t u_; }){ .f_ = (f) }).u_)
#define FNZ(f) ((FBITS(f) & 0x7FFFFFFFu) != 0)      /* f != 0 without a soft-float compare */

static void do_event_list(int k, GMEventFn* table) {
    /* iterate creation order; instances created during iteration are not processed this pass */
    uint32_t maxser = serial_counter;
    EvList* L = evl_get(k);
    Inst** arr = L->a; int na = L->n;
    for (int q = 0; q < na; q++) {
        Inst* i = arr[q];
        if (i->serial > maxser) break;
        if (i->destroyed || !i->active || i->asleep) continue;
        GMEventFn f = table[i->obj];
        if (f) { WHO(i->obj);
#if defined(__NDS__) && (defined(HM_DEBUGCON) || defined(HM_PERFLOG))
            uint32_t __a = PROF_T(); f(i, i); gm_prof_obj[i->obj][0] += PROF_T() - __a;
#else
            f(i, i);
#endif
            if (gm_new_room >= 0 || gm_game_load_pending || gm_restart_game) return; }
    }
}

static void do_alarms(void) {
    uint32_t maxser = serial_counter;
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (!i->alarm_mask) continue;
        if (i->serial > maxser) break;
        if (i->destroyed || !i->active || (i->asleep & 1)) continue;
        for (int a = 0; a < 12; a++) {
            if (i->alarm[a] > 0) {
                if (--i->alarm[a] == 0) {
                    i->alarm[a] = -1;
                    i->alarm_mask &= (uint16_t)~(1u << a);
                    GMEventFn f = gm_event_fn(i->obj, 2, a);
#ifdef HM_SPK
                    if (f) { uint32_t spk0 = SPK_T(); f(i, i); uint32_t spk1 = SPK_T() - spk0; SPK_ADD(SPK_ALARM_T, spk1); gm_prof_obj[i->obj][0] += spk1; if (gm_new_room >= 0 || gm_game_load_pending || gm_restart_game) return; }
#else
                    if (f) { f(i, i); if (gm_new_room >= 0 || gm_game_load_pending || gm_restart_game) return; }
#endif
                    if (i->destroyed) break;
                }
            }
        }
    }
}

/* logic v0.5 #6: the DS A button (gameplay) advances dialogues: objPhoneConversation advances on a global left
   press (mouse event 53). The press is delivered to the conversation instances only, so it never attacks. */
int gm_btn_accept;
int gm_btn_skip;   /* v0.8: SKIP touch button pulse (plat_nds.c) */
static void dialog_accept(void) {
    static int prev;
    int press = gm_btn_accept && !prev;
    prev = gm_btn_accept;
#ifdef OBJ_objPhoneConversation
    if (gm_btn_skip) {   /* the original skip: holding the right button 30 steps (6:51) ends the conversation */
        gm_btn_skip = 0;
        GMEventFn f;
        for (const int16_t* d = gm_obj_desc[OBJ_objPhoneConversation]; *d >= 0; d++)
            for (Inst* i = gm_obj_head[*d]; i; i = i->onext) {
                if (i->destroyed || !i->active || !(f = gm_event_fn(i->obj, 6, 51))) continue;
                VSET(VSLOT(i, VAR_skip), VR(30));
                f(i, i);
                return;
            }
    }
#endif
    if (!press) return;
#ifdef OBJ_objPhoneConversation
    GMEventFn f;
    for (const int16_t* d = gm_obj_desc[OBJ_objPhoneConversation]; *d >= 0; d++)
        for (Inst* i = gm_obj_head[*d]; i; i = i->onext) {
            if (i->destroyed || !i->active || !(f = gm_event_fn(i->obj, 6, 53))) continue;
            f(i, i);
            return;        /* one conversation per press (an advance may create the next one) */
        }
#endif
}

static void do_input_events(void) {
    InputState* in = &gm_in;
    uint32_t maxser = serial_counter;
    int anyheld = 0, anypress = 0, anyrel = 0;
    for (int k = 2; k < 256; k++) {
        if (in->key[k]) anyheld = 1;
        if (in->key[k] && !in->key_prev[k]) anypress = 1;
        if (!in->key[k] && in->key_prev[k]) anyrel = 1;
    }
    EvList* L = evl_get(EVL_INPUT);
    Inst** arr = L->a; int na = L->n;
    for (int q = 0; q < na; q++) {
        Inst* i = arr[q];
        if (i->serial > maxser) break;
        if (i->destroyed || !i->active) continue;
        for (const GMEvEntry* e = gm_objects[i->obj].events; e->type >= 0; e++) {
            int t = e->type, k = e->num, fire = 0;
            if (t == 5) {
                if (k == 1) fire = anyheld; else if (k == 0) fire = !anyheld; else if (k < 256) fire = in->key[k];
            } else if (t == 9) {
                if (k == 1) fire = anypress; else if (k < 256 && k > 1) fire = in->key[k] && !in->key_prev[k];
            } else if (t == 10) {
                if (k == 1) fire = anyrel; else if (k < 256 && k > 1) fire = !in->key[k] && in->key_prev[k];
            } else if (t == 6) {
                switch (k) {
                case 50: fire = in->mb[1]; break;
                case 51: fire = in->mb[2]; break;
                case 52: fire = in->mb[3]; break;
                case 53: fire = in->mb[1] && !in->mb_prev[1]; break;
                case 54: fire = in->mb[2] && !in->mb_prev[2]; break;
                case 55: fire = in->mb[3] && !in->mb_prev[3]; break;
                case 56: fire = !in->mb[1] && in->mb_prev[1]; break;
                case 57: fire = !in->mb[2] && in->mb_prev[2]; break;
                case 58: fire = !in->mb[3] && in->mb_prev[3]; break;
                case 60: fire = in->wheel > 0; break;
                case 61: fire = in->wheel < 0; break;
                default: fire = 0;  /* local mouse events (over instance) not used by HM */
                }
            }
            if (fire) {
                e->fn(i, i);
                if (gm_new_room >= 0 || gm_game_load_pending || gm_restart_game) return;
                if (i->destroyed) break;
            }
        }
    }
}

static void update_positions(void) {
    extern int gm_path_step(Inst* in);
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (i->destroyed || !i->active || (i->asleep & 1)) continue;
        if (FNZ(i->friction)) {
            gmreal ns = i->speed > 0 ? i->speed - i->friction : i->speed + i->friction;
            if ((i->speed > 0 && ns < 0) || (i->speed < 0 && ns > 0)) gm_set_speed(i, 0);
            else if (i->speed != 0) gm_set_speed(i, ns);
        }
        if (FNZ(i->gravity)) {
            gm_set_hspeed(i, i->hspeed + F_lengthdir_x(i->gravity, i->gravity_direction));
            gm_set_vspeed(i, i->vspeed + F_lengthdir_y(i->gravity, i->gravity_direction));
        }
        if (i->path_index >= 0 && gm_path_step(i)) {
            if (ev_endpath[i->obj]) ev_endpath[i->obj](i, i);
        }
        if (FNZ(i->hspeed) || FNZ(i->vspeed)) { i->x += i->hspeed; i->y += i->vspeed; }
    }
}

static void handle_other(void) {
    /* outside room events */
    EvList* L = evl_get(EVL_OUTSIDE);
    Inst** arr = L->a; int na = L->n;
    for (int q = 0; q < na; q++) {
        Inst* i = arr[q];
        if (i->destroyed || !i->active || (i->asleep & 1)) continue;
        GMEventFn f = ev_outside[i->obj];
        if (!f) continue;
        IBox bb;
        int out;
        if (gm_inst_bbox(i, &bb)) out = bb.r < 0 || bb.l > gm_room_width || bb.b < 0 || bb.t > gm_room_height;
        else out = i->x < 0 || i->x > gm_room_width || i->y < 0 || i->y > gm_room_height;
        if (out) { f(i, i); if (gm_new_room >= 0) return; }
    }
}

static void remember_and_animate(void) {
    /* single pass: previous positions + image_index advance + wrap; animation-end events are fired
       afterwards (creation order) for the instances whose object has one, re-checking the wrap condition. */
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (!i->active || (i->asleep & 1)) continue;
        i->xprevious = i->x; i->yprevious = i->y;
        i->path_posprev = i->path_position;
        int s = i->sprite_index;
        float numf = (s >= 0 && s < GM_NUM_SPRITES) ? gm_spr_nframes_f[s] : 0.0f;
        /* 1-frame sprite at index 0 with image_speed 1 (walls, furniture): 0+1 wraps back to 0 */
        if (FBITS(numf) == 0x3F800000u && FBITS(i->image_speed) == 0x3F800000u && FBITS(i->image_index) == 0 &&
            !i->destroyed && !ev_animend[i->obj]) continue;
        if (FNZ(i->image_speed)) i->image_index += i->image_speed;
        if (i->destroyed || ev_animend[i->obj]) continue;
        int32_t ki = FKEY(i->image_index);
        if (ki >= FKEY(numf)) i->image_index -= numf;
        else if (ki < 0) i->image_index += numf;
    }
    uint32_t maxser = serial_counter;
    EvList* L = evl_get(EVL_ANIMEND);
    Inst** arr = L->a; int na = L->n;
    for (int q = 0; q < na; q++) {
        Inst* i = arr[q];
        if (i->serial > maxser) break;
        if (i->destroyed || !i->active || (i->asleep & 1)) continue;
        int s = i->sprite_index;
        float numf = (s >= 0 && s < GM_NUM_SPRITES) ? gm_spr_nframes_f[s] : 0.0f;
        int32_t ki = FKEY(i->image_index);
        if (ki >= FKEY(numf)) {
            i->image_index -= numf;
            if (ev_animend[i->obj]) { ev_animend[i->obj](i, i); if (gm_new_room >= 0 || gm_game_load_pending) return; }
        } else if (ki < 0) {
            i->image_index += numf;
            if (ev_animend[i->obj]) { ev_animend[i->obj](i, i); if (gm_new_room >= 0 || gm_game_load_pending) return; }
        }
    }
}

#define CHECK_ROOM() do { if (gm_new_room >= 0 || gm_game_load_pending || gm_restart_game) goto done; } while (0)

int gm_force_restart_req;   /* v1.7: set by plat_poll_input when the death screen's R restart did not start */
int gm_crit_spr = -1;       /* v1.7: sprite of the dead player's body (priority texture), -1 = none */
uint32_t gm_prof_logic, gm_prof_draw, gm_prof_present;
void gm_draw_side_effects(void);
void gm_step(void) {
    uint32_t __t0 = PROF_T();
    gm_frame++;
    { extern void gm_grid_step(void); gm_grid_step(); }
#if defined(__NDS__) && defined(HM_TESTENV)   /* v0.7 LEVELS-C: test ROMs take the hook strings from defines */
#define getenv(k) gm_testenv(k)
    extern const char* gm_testenv(const char* k);
#endif
#if !defined(__NDS__) || defined(HM_LVLA_TEST)
    { extern void lvla_autopilot(void); lvla_autopilot(); }   /* LEVELS-A: HM_AUTO room-relative test script */
#endif
#if !defined(__NDS__) || defined(HM_TESTENV)
    {   /* test hook: HM_GOTO="frame:room[,frame:room...]" jumps to a room (PC harness only) */
        static const char* g = (const char*)1; if (g == (const char*)1) g = getenv("HM_GOTO");
        extern int plat_frame_no(void);
        /* v1.5 LOGIC: the hook string is parsed once (test ROMs scanned it with atoi/strchr every step) */
        typedef struct { int f; char nm[64]; } GoEnt; static GoEnt ge[64]; static int gen_ = -1;
        if (gen_ < 0) { gen_ = 0; const char* p = g; while (p && *p && gen_ < 64) { int f = atoi(p); const char* c = strchr(p, ':'); if (!c) break;
            int k = 0; c++; while (*c && *c != ',' && k < 63) ge[gen_].nm[k++] = *c++; ge[gen_].nm[k] = 0; ge[gen_].f = f; gen_++;
            p = *c ? c + 1 : NULL; } }
        if (gen_ > 0) { int pf = plat_frame_no(); for (int e = 0; e < gen_; e++) if (ge[e].f == pf)
            for (int r = 0; r < GM_NUM_ROOMS; r++) if (!strcmp(gm_room_names[r], ge[e].nm)) gm_room_goto(r); }
    }
    {   /* test hook: HM_CHEAT="frame:kill[,frame:tp:x:y][,frame:log]" (PC harness only) kill = destroy all
           enemies (objEnemy/objKnockedOut/objECrawl/objMiscEnemy family), tp = teleport objPlayer, log = print state */
        static const char* g = (const char*)1; if (g == (const char*)1) g = getenv("HM_CHEAT");
        extern int plat_frame_no(void);
        /* LEVELS-B v0.7: an entry may also be "roomName+N:..." = N frames after (re)entering that room; action
           "in:KEY:val" injects scripted input (same key names as HM_INPUT) */
        /* "roomName*K+N:..." = only on the K-th entry of that room */
        static int lb_room = -1, lb_entry = 0; static uint8_t lb_cnt[GM_NUM_ROOMS];
        /* room-relative entries count LOGIC steps (gm_frame): identical on PC and DS (2-4 steps per DS frame) */
        if (gm_room != lb_room) { lb_room = gm_room; lb_entry = (int)gm_frame; if (gm_room >= 0) lb_cnt[gm_room]++; }
        /* v1.5 LOGIC: entries parsed once; rm = -1 absolute frame f, >= 0 room index (relative: rel / cnt), -2 never */
        typedef struct { const char* c; int f, rm, rel, cnt; } HkEnt; static HkEnt hk[128]; static int hkn = -1;
        if (hkn < 0) {
            hkn = 0;
            for (const char* p = g; p && *p && hkn < 128; ) {
                HkEnt* H = &hk[hkn];
                int f = atoi(p); const char* c = strchr(p, ':'); if (!c) break; c++;
                H->c = c; H->f = f; H->rm = -1; H->rel = 0; H->cnt = -1;
                if (*p == 'r') { const char* pl = strchr(p, '+'); const char* st = strchr(p, '*'); H->rm = -2;
                    const char* ne = (st && st < pl) ? st : pl;
                    if (pl && pl < c) {
                        for (int r = 0; r < GM_NUM_ROOMS; r++)
                            if ((int)strlen(gm_room_names[r]) == (int)(ne - p) && !strncmp(gm_room_names[r], p, ne - p)) { H->rm = r; break; }
                        H->rel = atoi(pl + 1); H->cnt = (ne == pl) ? -1 : atoi(st + 1); } }
                hkn++;
                const char* nx = strchr(c, ','); p = nx ? nx + 1 : NULL;
            }
        }
        for (int e = 0; e < hkn; e++) {
            const char* c = hk[e].c; int f = hk[e].f;
            if (hk[e].rm != -1) { f = -1;
                if (hk[e].rm == gm_room && hk[e].rel == (int)gm_frame - lb_entry && (hk[e].cnt < 0 || hk[e].cnt == lb_cnt[gm_room])) f = plat_frame_no(); }
            if (f == plat_frame_no()) {
                if (!strncmp(c, "in:", 3)) {
                    char kn[16]; int k = 0; const char* q = c + 3; while (*q && *q != ':' && k < 15) kn[k++] = *q++; kn[k] = 0;
                    extern void plat_pc_inject(const char* key, float val); plat_pc_inject(kn, *q ? (float)atof(q + 1) : 0);
                } else if (!strncmp(c, "killto:", 7)) {   /* LEVELS-B: kill objEnemy until N objEnemy+objKnockedOut remain */
                    int keep = atoi(c + 7), n = 0;
                    for (const int16_t* d = gm_obj_desc[OBJ_objEnemy]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed) n++;
                    for (const int16_t* d = gm_obj_desc[OBJ_objKnockedOut]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed) n++;
                    for (const int16_t* d = gm_obj_desc[OBJ_objEnemy]; *d >= 0 && n > keep; d++)
                        for (Inst* i = gm_obj_head[*d]; i && n > keep; i = i->onext) if (!i->destroyed) { gm_instance_destroy(i); n--; }
                } else if (!strncmp(c, "kill", 4)) {
                    static const int ko[] = { OBJ_objEnemy, OBJ_objKnockedOut, OBJ_objECrawl, OBJ_objMiscEnemy, OBJ_objESubwayStatic, OBJ_objEHideM16, OBJ_objHobo, -1 };
                    for (int k = 0; ko[k] >= 0; k++) for (const int16_t* d = gm_obj_desc[ko[k]]; *d >= 0; d++)
                        for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed) gm_instance_destroy(i);
                } else if (!strncmp(c, "tp:", 3)) {
                    float x = (float)atof(c + 3); const char* c2 = strchr(c + 3, ':'); float y = c2 ? (float)atof(c2 + 1) : 0;
                    Inst* pl = gm_first(OBJ_objPlayer); if (pl != &gm_dummy) { pl->x = x; pl->y = y; }
                } else if (!strncmp(c, "destroy:", 8)) {  /* destroy:objName (all instances incl. children; LEVELS-C) */
                    char nm[64]; int k = 0; const char* q = c + 8; while (*q && *q != ',' && *q != ':' && k < 63) nm[k++] = *q++; nm[k] = 0;
                    for (int o = 0; o < GM_NUM_OBJECTS; o++) if (!strcmp(gm_objects[o].name, nm))
                        for (const int16_t* d = gm_obj_desc[o]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed) gm_instance_destroy(i);
                } else if (!strncmp(c, "spawn:", 6)) {    /* spawn:objName:x:y */
                    char nm[64]; int k = 0; const char* q = c + 6; while (*q && *q != ':' && k < 63) nm[k++] = *q++; nm[k] = 0;
                    float x = *q ? (float)atof(q + 1) : 0; const char* q2 = *q ? strchr(q + 1, ':') : NULL; float y = q2 ? (float)atof(q2 + 1) : 0;
                    for (int o = 0; o < GM_NUM_OBJECTS; o++) if (!strcmp(gm_objects[o].name, nm)) { gm_create_instance(x, y, o, NULL, 1, 0); break; }
                } else if (!strncmp(c, "gset:", 5)) {     /* gset:globalName:value */
                    char nm[64]; int k = 0; const char* q = c + 5; while (*q && *q != ':' && k < 63) nm[k++] = *q++; nm[k] = 0;
                    for (int gi = 0; gi < GM_NUM_GVARS; gi++) if (!strcmp(gm_gvar_names[gi], nm)) { VSET(&G[gi], VR((gmreal)atof(*q ? q + 1 : "0"))); break; }
                } else if (!strncmp(c, "iset:", 5)) {     /* iset:objName:varName:value (every instance, incl. children) */
                    char on[64], vn[64]; int k = 0; const char* q = c + 5;
                    while (*q && *q != ':' && k < 63) on[k++] = *q++; on[k] = 0; if (*q) q++;
                    k = 0; while (*q && *q != ':' && k < 63) vn[k++] = *q++; vn[k] = 0;
                    gmreal val = (gmreal)atof(*q ? q + 1 : "0");
                    for (int o = 0; o < GM_NUM_OBJECTS; o++) if (!strcmp(gm_objects[o].name, on))
                        for (const int16_t* d = gm_obj_desc[o]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext)
                            for (int j = 0; j < GM_NUM_VARS; j++) if (!strcmp(gm_var_names[j], vn)) { VSET(VSLOT(i, j), VR(val)); break; }
                } else if (!strncmp(c, "die", 3)) {       /* v0.8 bugfix: player death (objPlayerDead at the player, player destroyed) */
                    Inst* pl = gm_first(OBJ_objPlayer);
                    if (pl != &gm_dummy) { float x = pl->x, y = pl->y; gm_instance_destroy(pl); gm_create_instance(x, y, OBJ_objPlayerDead, NULL, 1, 0); }
                } else if (!strncmp(c, "respawn", 7)) {   /* re-create the player at the end of the instance list (as an execution does) */
                    Inst* pl = gm_first(OBJ_objPlayer);
                    if (pl != &gm_dummy) { float x = pl->x, y = pl->y; int o = pl->obj; gm_instance_destroy(pl); gm_create_instance(x, y, o, NULL, 1, 0); }
                } else if (!strncmp(c, "log", 3)) {
                    Inst* pl = gm_first(OBJ_objPlayer);
                    plat_log("CHEATLOG f%d room %s player %s %.1f,%.1f view %.1f,%.1f %gx%g\n", plat_frame_no(), gm_room_names[gm_room],
                             pl != &gm_dummy ? gm_objects[pl->obj].name : "-", pl->x, pl->y, GV_view_xview[0], GV_view_yview[0], GV_view_wview[0], GV_view_hview[0]);
                }
            }
        }
#ifndef __NDS__
        { extern void gm_pl_statehash(void); gm_pl_statehash(); }   /* v0.9 PERF-LOGIC: HM_STATEHASH=N differential hash */
        { extern void gm_mem_log(const char*); gm_mem_log(NULL); }   /* v1.0 perf: HM_MEMLOG=N */
#endif
        static int vlog = -1; if (vlog < 0) { const char* e = getenv("HM_VIEWLOG"); vlog = e ? atoi(e) : 0; }
        if (vlog > 0 && plat_frame_no() % vlog == 0 && gm_room >= 0) {
            Inst* pl = gm_first(OBJ_objPlayer);
            plat_log("VIEW f%d %s pl=%s %.1f,%.1f view %.1f,%.1f %gx%g dlg=%d\n", plat_frame_no(), gm_room_names[gm_room],
                     pl != &gm_dummy ? gm_objects[pl->obj].name : "-", pl->x, pl->y, GV_view_xview[0], GV_view_yview[0], GV_view_wview[0], GV_view_hview[0],
                     gm_first(OBJ_objPhoneConversation) != &gm_dummy);
            plat_log("  done=%g\n", R(G[GVAR_done]));
            /* HM_OBJLOG="objName:var1:var2..." prints those instance variables (+visible) of every instance */
            static const char* ol = (const char*)1; if (ol == (const char*)1) ol = getenv("HM_OBJLOG");
            for (const char* q = ol; q && *q; ) {
                char nm[64]; int k = 0; while (*q && *q != ':' && *q != ',' && k < 63) nm[k++] = *q++; nm[k] = 0;
                int o = -1; for (int j = 0; j < GM_NUM_OBJECTS; j++) if (!strcmp(gm_objects[j].name, nm)) { o = j; break; }
                char vars[8][32]; int nv = 0;
                while (*q == ':') { q++; k = 0; while (*q && *q != ':' && *q != ',' && k < 31) vars[nv][k++] = *q++; vars[nv][k] = 0; if (nv < 7) nv++; }
                if (*q == ',') q++;
                if (o < 0) continue;
                for (const int16_t* d = gm_obj_desc[o]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext) {
                    if (i->destroyed) continue;
                    plat_log("   %s#%d (%.0f,%.0f) vis=%d", gm_objects[i->obj].name, (int)i->id, i->x, i->y, i->visible);
                    for (int v = 0; v < nv; v++) for (int j = 0; j < GM_NUM_VARS; j++) if (!strcmp(gm_var_names[j], vars[v])) {
                        Value vv = gm_var_get(i, j); if (v_isstr(vv)) plat_log(" %s='%s'", vars[v], v_cstr(vv)); else plat_log(" %s=%g", vars[v], R(vv)); break; }
                    plat_log("\n");
                }
            }
            Inst* t = gm_first(OBJ_objTitleUpdated);
            if (t != &gm_dummy) plat_log("  MENU select=%g level=%g fade=%g max=%g\n", R(gm_var_get(t, VAR_select)), R(gm_var_get(t, VAR_level)),
                                         R(gm_var_get(t, VAR_fade)), R(gm_var_get(t, VAR_selectionMax)));
        }
    }
#endif
#if defined(__NDS__) && defined(HM_TESTENV)
#undef getenv
#endif
    gm_input_update();
#if HM_PHASEPROF == 1
#define PH(k) do { uint32_t __n = PROF_T(); gm_prof_obj[100 + (k)][1] += __n - __ph; __ph = __n; } while (0)
    uint32_t __ph = PROF_T();
#elif defined(HM_PZ)
#define PH(k) do { uint32_t __n = PROF_T(); gm_pz[k] += __n - __ph; __ph = __n; } while (0)
    uint32_t __ph = PROF_T();
#else
#define PH(k)
#endif
    { extern void gm_sleep_step(void); gm_sleep_step(); }   /* v1.6 (gm_perf_sleep.c): put far idle enemies to sleep / wake them */
    WHERE("anim"); remember_and_animate(); PH(0); CHECK_ROOM();
    WHERE("beginstep"); do_event_list(EVL_BEGIN, ev_step[1]); PH(1); CHECK_ROOM();
    WHERE("alarms"); do_alarms(); PH(2); CHECK_ROOM();
    WHERE("input"); do_input_events(); PH(3); CHECK_ROOM();
    dialog_accept(); CHECK_ROOM();
    WHERE("step"); do_event_list(EVL_STEP, ev_step[0]); PH(4); CHECK_ROOM();
    WHERE("pos"); update_positions(); PH(5);
    WHERE("other"); handle_other(); PH(6); CHECK_ROOM();
    WHERE("collisions"); gm_handle_collisions(); PH(7); CHECK_ROOM();
    WHERE("endstep"); do_event_list(EVL_END, ev_step[2]); PH(8); CHECK_ROOM();
    gm_remove_destroyed(); PH(9);
    { extern void gm_gov_step(void); gm_gov_step(); }   /* v1.5 SWEEP (gm_perf_gov.c): cosmetic caps / census / sweep driver */
    { uint32_t __t1 = PROF_T(); gm_prof_logic += __t1 - __t0; __t0 = __t1; }
#ifdef HM_PZ
    WHERE("draw"); if (gm_draw_enabled) gm_draw_frame(); else { gm_draw_side_effects(); PH(16); } WHERE("drawn");
#else
    WHERE("draw"); if (gm_draw_enabled) gm_draw_frame(); else gm_draw_side_effects(); WHERE("drawn");
#endif
#if defined(HM_PHASEPROF) && HM_PHASEPROF == 4
    { void gm_prof_fn_report(void); if (gm_draw_enabled) gm_prof_fn_report(); }
#endif
#if HM_PHASEPROF == 1 || defined(HM_PZ)
    __ph = PROF_T();
#endif
    { uint32_t __t1 = PROF_T(); gm_prof_draw += __t1 - __t0; __t0 = __t1; }
done:
    gm_remove_destroyed();
#ifdef HM_PZ
    __ph = PROF_T();
    gm_audio_update();
    PH(17);
#else
    gm_audio_update();
#endif
    /* logic v0.5 #5: every room change / load / restart = hardware fade out (last frame stays on screen),
       the switch happens on black, the new room fades in once its first frames are drawn */
    int __switching = (gm_game_load_pending || gm_restart_game || gm_new_room >= 0 || gm_force_restart_req) && gm_room >= 0;
#if defined(__NDS__) || defined(__3DS__)
    if (__switching) { extern void plat_fade_out(int vblanks); plat_fade_out(8); }
#endif
    if (gm_force_restart_req) {   /* v2.6: 1 = user pressed R/RESTART fallback (90f debounce), 2 = auto soft-lock guard (1800f anti-loop) */
        extern int gm_force_level_restart(void);
        static long last_user_force = -100000, last_auto_force = -100000;
        int req = gm_force_restart_req;
        gm_force_restart_req = 0;
        if (req == 1) {
            if ((long)gm_frame - last_user_force >= 90) { last_user_force = (long)gm_frame; gm_force_level_restart(); }
        } else {
            if ((long)gm_frame - last_auto_force >= 1800) { last_auto_force = (long)gm_frame; gm_force_level_restart(); }
            else plat_log("force-restart ignored (loop guard)\n");
        }
    }
    if (gm_game_load_pending) {
        extern int gm_game_load_request(const char* name);
        gm_game_load_pending = 0;
        gm_game_load_request(gm_game_load_name);
    }
    if (gm_restart_game) {
        extern void gm_do_restart(void);
        gm_do_restart();
    }
    if (gm_new_room >= 0) { WHERE("roomchange"); gm_do_room_change(); }
#ifdef __NDS__
    if (__switching) { extern void plat_vram_flush_room(void); plat_vram_flush_room(); }   /* v2.7: clean unfragmented VRAM per room */
    if (__switching) { extern void gm_preload_room(void); gm_preload_room(); }   /* v0.9 perf-render: warm room + gore frames on black */
    if (__switching) { extern void plat_fade_in(int vblanks, int hold); plat_fade_in(8, 4); }
#elif defined(__3DS__)
    if (__switching) { extern void plat_fade_in(int vblanks, int hold); plat_fade_in(8, 4); }
#else
    (void)__switching;
#endif
    gm_heap_frame_gc();
#if HM_PHASEPROF == 1
    PH(10);
#elif defined(HM_PZ)
    PH(18);
#endif
}

/* ------------------------------------------------------------ drawing loop */
static Inst** dlist; static int dcap;
void gm_call_draw_event(Inst* i) {
    if (gm_native_draw_override(i)) return;
    GMEventFn f = ev_draw[i->obj];
    if (f) f(i, i);
    else if (spr_exists(i->sprite_index))
        gm_draw_sprite_general(i->sprite_index, (int)floorf(i->image_index), i->x, i->y, i->image_xscale,
                               i->image_yscale, i->image_angle, i->image_blend, i->image_alpha);
}

static int32_t* dkey; static Inst** dtmp; static int32_t* dktmp;
/* v2.3 OOM: the depth sort walks all four arrays in lockstep, so they must always have the SAME usable length.
   dcap is only raised when every one of them really grew; otherwise it stays and the caller stops adding. */
static int dgrow(int need) {
    static int ca, cb, cc, cd;
    int mn = gm_is_lowmem() ? 256 : 1024;
    GM_GROWM(dlist, ca, need, Inst*, mn);
    GM_GROWM(dtmp,  cb, need, Inst*, mn);
    GM_GROWM(dkey,  cc, need, int32_t, mn);
    GM_GROWM(dktmp, cd, need, int32_t, mn);
    if (!dlist || !dtmp || !dkey || !dktmp) { dcap = 0; return 0; }
    int m = ca; if (cb < m) m = cb; if (cc < m) m = cc; if (cd < m) m = cd;
    /* dsort() swaps dlist<->dtmp and dkey<->dktmp, so a per-array capacity would end up describing the wrong
       buffer. Collapsing all four to the common minimum makes the swap harmless (and is conservative). */
    ca = cb = cc = cd = dcap = m;
    return m >= need;
}
enum { DF_DRAW = 1, DF_PRE = 2, DF_GUI = 4, DF_GUIEND = 8, DF_ANY = 15, DF_CULL = 16, DF_IMPURE = 32,
       DF_IMP_PRE = 64, DF_IMP_DRAW = 128, DF_IMP_GUI = 256, DF_IMP_GUIEND = 512, DF_WORLD = 1024 };
static int fn_in(const GMEventFn* list, GMEventFn f) { for (; *list; list++) if (*list == f) return 1; return 0; }
static uint16_t obj_drawflags[GM_NUM_OBJECTS];
static int16_t spr_cull_r[GM_NUM_SPRITES > 0 ? GM_NUM_SPRITES : 1];
static int drawflags_ok;
static int obj_root_is(int o, const char* name) {
    int g = 0; while (o >= 0 && g++ < 64) { if (!strcmp(gm_objects[o].name, name)) return 1; o = gm_objects[o].parent; }
    return 0;
}
static void build_drawflags(void) {
    /* world objects whose draw event only draws around the instance (walls, furniture, doors, enemies, ...) */
    static const char* const wl[] = { "objSolid", "objFurniture", "objEnemy", "objEffectsGround", "objDoorV", "objDoorH",
        "objShootThrough", "objWeapon", "objMiscEnemy", "objShadowH", "objShadowV", "objWallShadow", "objBlood", "objBullet", "objEBullet", NULL };
    for (int o = 0; o < GM_NUM_OBJECTS; o++) {
        uint16_t f = 0;
        if (ev_draw[o]) f |= DF_DRAW;
        if (ev_predraw[o]) f |= DF_PRE;
        if (ev_drawgui[o]) f |= DF_GUI;
        if (ev_drawguiend[o]) f |= DF_GUIEND;
        if (!(f & (DF_PRE | DF_GUI | DF_GUIEND))) {
            int ok = !ev_draw[o];
            if (!ok && (o == OBJ_objBullet || o == OBJ_objEBullet)) ok = 1;   /* v2.8: bullet_draw_line is pure & local */
            if (!ok && fn_in(gm_draw_fns_pure, ev_draw[o]))   /* draw event without side effects ... */
                for (int k = 0; !ok && wl[k]; k++) if (obj_root_is(o, wl[k])) ok = 1;   /* ... of a world object */
            if (ok) f |= DF_CULL;
            /* v0.8 perf: impure draw event of a world object (enemy: timers / angle in its draw event): far off
               screen it still runs, but with screen output suppressed (exactly like the undrawn-step side-effect pass) */
            /* (plain enemies only: objEnemy descendants, never bosses / scripted objects; logic is never skipped) */
            else if (ev_draw[o] && obj_root_is(o, "objEnemy") && !strstr(gm_objects[o].name, "Boss")) f |= DF_WORLD;
        }
        if (ev_predraw[o] && fn_in(gm_draw_fns_impure, ev_predraw[o])) f |= DF_IMPURE | DF_IMP_PRE;
        if (ev_draw[o] && fn_in(gm_draw_fns_impure, ev_draw[o])) f |= DF_IMPURE | DF_IMP_DRAW;
        if (ev_drawgui[o] && fn_in(gm_draw_fns_impure, ev_drawgui[o])) f |= DF_IMPURE | DF_IMP_GUI;
        if (ev_drawguiend[o] && fn_in(gm_draw_fns_impure, ev_drawguiend[o])) f |= DF_IMPURE | DF_IMP_GUIEND;
        obj_drawflags[o] = f;
    }
    for (int s = 0; s < GM_NUM_SPRITES; s++) {
        const PakSprite* sp = &pak_sprites[s];
        int ax = sp->xo > sp->w - sp->xo ? sp->xo : sp->w - sp->xo; if (ax < 0) ax = -ax;
        int ay = sp->yo > sp->h - sp->yo ? sp->yo : sp->h - sp->yo; if (ay < 0) ay = -ay;
        int r = ax + ay + 1; if (r > 32767) r = 32767;
        spr_cull_r[s] = (int16_t)r;
    }
    drawflags_ok = 1;
}
int gm_live_tiles = 1;
int32_t gm_floor_key = -0x7FFFFFFF;  /* FKEY of deepest baked tile depth: deeper instances draw under the floor */   /* set by rooms/bg module: number of tiles drawn between instances */
static void dsort(int n) {
    /* stable merge sort, depth descending (key descending) */
    for (int w = 1; w < n; w <<= 1) {
        for (int lo = 0; lo < n; lo += 2 * w) {
            int mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            int a = lo, b = mid, k = lo;
            if (mid >= hi || dkey[mid - 1] >= dkey[mid]) { for (int q = lo; q < hi; q++) { dtmp[q] = dlist[q]; dktmp[q] = dkey[q]; } continue; }
            while (a < mid && b < hi) {
                if (dkey[a] >= dkey[b]) { dtmp[k] = dlist[a]; dktmp[k++] = dkey[a++]; }
                else { dtmp[k] = dlist[b]; dktmp[k++] = dkey[b++]; }
            }
            while (a < mid) { dtmp[k] = dlist[a]; dktmp[k++] = dkey[a++]; }
            while (b < hi) { dtmp[k] = dlist[b]; dktmp[k++] = dkey[b++]; }
        }
        Inst** t = dlist; dlist = dtmp; dtmp = t;
        int32_t* tk = dkey; dkey = dktmp; dktmp = tk;
    }
}

#if HM_PHASEPROF == 2
#define DPH(k) do { uint32_t __n = PROF_T(); gm_prof_obj[100 + (k)][1] += __n - __ph; __ph = __n; } while (0)
#elif defined(HM_PZ)
#define DPH(k) do { uint32_t __n = PROF_T(); gm_pz[10 + (k)] += __n - __ph; __ph = __n; } while (0)
#else
#define DPH(k)
#endif
/* Logic steps that are not drawn (the DS draws every 2nd step) still run the draw-type events that change
   game state (timers decremented in draw events, aim direction, ...), in depth order, with all screen output
   dropped, so that game logic keeps the original 60 Hz rate. */
void gm_draw_side_effects(void) {
#ifdef HM_NOSIDE
    return;
#endif
    if (!drawflags_ok) build_drawflags();
    int n = 0;
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (i->destroyed || !i->active || !i->visible) continue;
        if (!(obj_drawflags[i->obj] & DF_IMPURE)) continue;
        if (n >= dcap && !dgrow(n + 1)) break;   /* v2.3 OOM: the deepest instances are not drawn this frame */
        dkey[n] = FKEY(i->depth);
        dlist[n++] = i;
    }
    if (!n) return;
    dsort(n);
    gm_draw_suppress = 1;
    for (int a = 0; a < n; a++) { Inst* i = dlist[a]; if ((obj_drawflags[i->obj] & DF_IMP_PRE) && !i->destroyed) ev_predraw[i->obj](i, i); }
    gm_view_projection(0);
    for (int a = 0; a < n; a++) { Inst* i = dlist[a]; if ((obj_drawflags[i->obj] & DF_IMP_DRAW) && !i->destroyed) ev_draw[i->obj](i, i); }
    gm_set_projection(0, 0, GV_view_wview[0], GV_view_hview[0], 0);
    for (int a = 0; a < n; a++) { Inst* i = dlist[a]; if ((obj_drawflags[i->obj] & DF_IMP_GUI) && !i->destroyed) ev_drawgui[i->obj](i, i); }
    for (int a = 0; a < n; a++) { Inst* i = dlist[a]; if ((obj_drawflags[i->obj] & DF_IMP_GUIEND) && !i->destroyed) ev_drawguiend[i->obj](i, i); }
    gm_draw_suppress = 0;
    { extern int gm_draw_to_surface; gm_draw_to_surface = -1; }
}

void gm_draw_frame(void) {
#if HM_PHASEPROF == 2 || defined(HM_PZ)
    uint32_t __ph = PROF_T();
#endif
    gm_draw_begin_frame();
    /* v1.7: the player's body must never vanish: the renderer gives its sprite priority for VRAM / upload budget */
    { gm_crit_spr = -1;
#ifdef OBJ_objPlayerDead
      Inst* pd = gm_first(OBJ_objPlayerDead);
      if (pd != &gm_dummy && !pd->destroyed && pd->sprite_index >= 0 && pd->sprite_index < GM_NUM_SPRITES) gm_crit_spr = pd->sprite_index;
#endif
#ifdef OBJ_objPlayerBombDead
      if (gm_crit_spr < 0) {
          Inst* pb = gm_first(OBJ_objPlayerBombDead);
          if (pb != &gm_dummy && !pb->destroyed && pb->sprite_index >= 0 && pb->sprite_index < GM_NUM_SPRITES) gm_crit_spr = pb->sprite_index;
      }
#endif
    }
    if (!drawflags_ok) build_drawflags();
    /* frustum culling (gameplay rooms): instances of world objects (default sprite draw, or a whitelisted
       draw event that only draws around the instance) whose sprite extent is far outside the view are not
       collected at all. Instances with pre-draw / GUI events are never culled. */
    extern int gm_hud_mode;
    int cull_on = gm_hud_mode && gm_view_enabled && GV_view_visible[0] > 0.5f;
    int cvx0 = 0, cvy0 = 0, cvx1 = 0, cvy1 = 0;
    if (cull_on) {
        /* gfx v0.5: exactly what the top screen shows (1:1 zoom, rotation bound) + small margin */
        if (!gm_view_visible_rect(gm_gov_q >= 3 ? 0 : (gm_gov_q >= 2 ? 8 : 24), &cvx0, &cvy0, &cvx1, &cvy1)) {
            cvx0 = gm_iround(GV_view_xview[0]) - 96; cvy0 = gm_iround(GV_view_yview[0]) - 96;
            cvx1 = gm_iround(GV_view_xview[0] + GV_view_wview[0]) + 96; cvy1 = gm_iround(GV_view_yview[0] + GV_view_hview[0]) + 96;
        }
    }
    /* collect visible instances that actually draw something */
    int n = 0;
    /* v1.3 render: static walls / shadows / props are validated here and drawn as GPU layers (gm_wq.c) */
    extern void wq_frame_begin(int cull_on); extern int wq_visit(Inst* i, int eligible); extern void wq_frame_mid(void);
    extern int wq_peek(int32_t* key, float* depth); extern void wq_emit_next(int cvx0, int cvy0, int cvx1, int cvy1);
    extern void E_objWall_8_0(Inst*, Inst*) __attribute__((weak));
    wq_frame_begin(cull_on);
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (i->destroyed || !i->active || !i->visible) continue;
        int o = i->obj;
        uint16_t fl = obj_drawflags[o];
        int spr = i->sprite_index;
        int has_spr = spr >= 0 && spr < GM_NUM_SPRITES;
        if (!(fl & DF_ANY) && !has_spr) continue;
        if (cull_on && (i->room_cell || ((fl & DF_CULL) && has_spr && (!ev_draw[o] || ev_draw[o] == E_objWall_8_0))) &&
            wq_visit(i, (fl & DF_CULL) && has_spr && (!ev_draw[o] || ev_draw[o] == E_objWall_8_0))) continue;
        if (cull_on && (fl & DF_CULL) && has_spr) {
            int r = spr_cull_r[spr];
            uint32_t bx = FBITS(i->image_xscale) & 0x7FFFFFFFu, by = FBITS(i->image_yscale) & 0x7FFFFFFFu;
            if (bx != 0x3F800000u || by != 0x3F800000u) {
                uint32_t bm = bx > by ? bx : by;      /* max(|xs|,|ys|) (positive float bits order like the values) */
                union { uint32_t u; float f; } m; m.u = bm;
                r = (int)(r * m.f) + 1;
            }
            int ix = gm_iround(i->x), iy = gm_iround(i->y);
            if (ix + r < cvx0 || ix - r > cvx1 || iy + r < cvy0 || iy - r > cvy1) continue;
        }
        if (n >= dcap && !dgrow(n + 1)) break;   /* v2.3 OOM: the deepest instances are not drawn this frame */
        dkey[n] = FKEY(i->depth);
        dlist[n++] = i;
    }
    dsort(n); DPH(0);
    wq_frame_mid();
    { extern void gm_tiles_frame_begin(void); gm_tiles_frame_begin(); }
    /* pre-draw */
    for (int a = 0; a < n; a++) if (ev_predraw[dlist[a]->obj] && !dlist[a]->destroyed) ev_predraw[dlist[a]->obj](dlist[a], dlist[a]);
    DPH(1);
    /* views: draw view 0 (HM only uses one view) */
    gm_view_projection(0);
    extern void gm_draw_tiles_layer(float mindepth, float maxdepth);
    int32_t last_key = 0x7FFFFFFF; float last_depth = 1e30f;
    int32_t wq_key; float wq_depth;
    for (int a = 0; a <= n; a++) {
        /* v1.3 render: static layers at/above this depth first (before same-depth dynamic instances) */
        while (wq_peek(&wq_key, &wq_depth) && (a == n || wq_key >= dkey[a])) {
            if (gm_live_tiles && wq_key < last_key) { gm_draw_tiles_layer(wq_depth, last_depth); last_depth = wq_depth; last_key = wq_key; }
            wq_emit_next(cvx0, cvy0, cvx1, cvy1);
        }
        if (a == n) break;
        Inst* i = dlist[a];
        if (i->destroyed) continue;
        /* tiles that are in front of the bg but behind this instance */
        if (gm_live_tiles && dkey[a] < last_key) { gm_draw_tiles_layer(i->depth, last_depth); last_depth = i->depth; last_key = dkey[a]; }
        if (!ev_draw[i->obj] && !spr_exists(i->sprite_index)) continue;
        WHO(i->obj);
        { extern int gm_underfloor; gm_underfloor = gm_hud_mode && dkey[a] > gm_floor_key; }
        int supp = 0;
        if (cull_on && (obj_drawflags[i->obj] & DF_WORLD) && spr_exists(i->sprite_index)) {
            /* v0.8 perf: more than (sprite extent + 96 px) outside the shown rect -> side effects only */
            int r = spr_cull_r[i->sprite_index] + (gm_gov_q >= 3 ? 0 : (gm_gov_q >= 2 ? 8 : 24)), ix = gm_iround(i->x), iy = gm_iround(i->y);
            if (ix + r < cvx0 || ix - r > cvx1 || iy + r < cvy0 || iy - r > cvy1) { supp = 1; gm_draw_suppress = 1; }
        }
#if HM_PHASEPROF == 3 || defined(HM_PZ)
        { uint32_t __a = PROF_T(); gm_call_draw_event(i); gm_prof_obj[i->obj][1] += PROF_T() - __a; }
#else
        gm_call_draw_event(i);
#endif
        if (supp) gm_draw_suppress = 0;
        { extern int gm_underfloor; gm_underfloor = 0; }
    }
    DPH(2);
    if (gm_live_tiles) gm_draw_tiles_layer(-1e30f, last_depth);
    DPH(3);
    /* GUI (goes to the bottom screen in gameplay rooms) */
    gm_set_projection(0, 0, GV_view_wview[0], GV_view_hview[0], 0);
    { extern int gm_cur_world; gm_cur_world = 0; }
    for (int a = 0; a < n; a++) if (ev_drawgui[dlist[a]->obj] && !dlist[a]->destroyed) {
        uint32_t __a = PROF_T(); ev_drawgui[dlist[a]->obj](dlist[a], dlist[a]); gm_prof_obj[dlist[a]->obj][1] += PROF_T() - __a; }
    for (int a = 0; a < n; a++) if (ev_drawguiend[dlist[a]->obj] && !dlist[a]->destroyed) {
        uint32_t __a = PROF_T(); ev_drawguiend[dlist[a]->obj](dlist[a], dlist[a]); gm_prof_obj[dlist[a]->obj][1] += PROF_T() - __a; }
    DPH(4);
    gm_draw_end_frame();
    DPH(5);
}

/* ------------------------------------------------------------ init */
void gm_set_event_override(int obj, int type, int num, GMEventFn fn) {
    if (obj < 0 || obj >= GM_NUM_OBJECTS) return;
    for (int o = 0; o < GM_NUM_OBJECTS; o++) {
        if (!gm_obj_is(o, obj)) continue;
        /* only override where the object resolves to the same event as obj */
        if (type == 8 && num == 0) ev_draw[o] = fn;
        else if (type == 8 && num == 76) ev_predraw[o] = fn;
        else if (type == 3 && num == 0) ev_step[0][o] = fn;
        else if (type == 3 && num == 1) ev_step[1][o] = fn;
        else if (type == 3 && num == 2) ev_step[2][o] = fn;
        else if (type == 0) ev_create[o] = fn;
        else if (type == 1 && num == 0) ev_destroy[o] = fn;   /* v1.0 perf (objSurfaceManager list leak) */
        else if (type == 8 && num == 64) ev_drawgui[o] = fn;
        else if (type == 8 && num == 75) ev_drawguiend[o] = fn;
    }
    gm_inst_gen++;
}

void gm_runtime_init(void) {
    gm_heap_init();
    build_tables();
    for (int k = 0; k < GM_NUM_SPRITES; k++) gm_spr_nframes_f[k] = pak_sprites[k].nframes > 0 ? (float)pak_sprites[k].nframes : 0.0f;
    for (int i = 0; i < GM_NUM_GVARS; i++) G[i] = VR(0);
    memset(&gm_dummy, 0, sizeof gm_dummy);
    gm_dummy.id = -4; gm_dummy.obj = -1;
    gm_dummy.image_xscale = gm_dummy.image_yscale = 1;
    { extern DrawState ds; memset(&ds, 0, sizeof ds); ds.alpha = 1.0f; ds.color = 0; ds.font = -1; ds.surface_target = -1; }
    gm_native_init();
}

/* room start/end events (called from rooms module) */
void gm_fire_room_start(void) {
    uint32_t maxser = serial_counter;
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (i->serial > maxser) break;
        if (i->destroyed || !i->active) continue;
        if (ev_roomstart[i->obj]) { ev_roomstart[i->obj](i, i); if (gm_new_room >= 0) return; }
    }
}
void gm_fire_room_end(void) {
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (i->destroyed || !i->active) continue;
        if (ev_roomend[i->obj]) ev_roomend[i->obj](i, i);
    }
}
void gm_fire_game_start(void) {
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (i->destroyed || !i->active) continue;
        if (ev_gamestart[i->obj]) ev_gamestart[i->obj](i, i);
    }
}
uint32_t gm_serial_counter(void) { return serial_counter; }
void gm_set_serial_counter(uint32_t s) { serial_counter = s; }

#if defined(HM_PHASEPROF) && HM_PHASEPROF == 4
/* temporary per-function inclusive profiler (debug console) */
uint32_t gm_prof_now(void) { return PROF_T(); }
typedef struct { const char* n; uint32_t t, c; } FnProf;
static FnProf fnp[512];
void gm_prof_fn(const char* name, uint32_t dt) {
    uint32_t h = ((uint32_t)(uintptr_t)name >> 2) & 511;
    for (int k = 0; k < 512; k++, h = (h + 1) & 511) {
        if (fnp[h].n == name) { fnp[h].t += dt; fnp[h].c++; return; }
        if (!fnp[h].n) { fnp[h].n = name; fnp[h].t = dt; fnp[h].c = 1; return; }
    }
}
#ifdef HM_LFNCOUNT
static void lfn_dump(void) {
    uint32_t tot = 0; for (int k = 0; k < 512; k++) if (fnp[k].n) tot += fnp[k].c;
    fprintf(stderr, "LFN total calls %u\n", tot);
    for (int r = 0; r < 70; r++) { int best = -1; for (int k = 0; k < 512; k++) if (fnp[k].n && fnp[k].c && (best < 0 || fnp[k].c > fnp[best].c)) best = k;
        if (best < 0) break; fprintf(stderr, "LFN %-34s %8u\n", fnp[best].n, fnp[best].c); fnp[best].c = 0; } }
#endif
void gm_prof_fn_report(void) {
#ifdef HM_LFNCOUNT
    { static int reg; if (!reg) { reg = 1; atexit(lfn_dump); } return; }
#endif
    static int cnt;
    if (++cnt < 60) return;
    cnt = 0;
    char ln[400]; int o = snprintf(ln, sizeof ln, "FN:");
    for (int r = 0; r < 14; r++) {
        int best = -1;
        for (int k = 0; k < 512; k++) if (fnp[k].n && fnp[k].t && (best < 0 || fnp[k].t > fnp[best].t)) best = k;
        if (best < 0) break;
        if (o < (int)sizeof ln - 40) o += snprintf(ln + o, sizeof ln - o, " %.18s %lu/%lu", fnp[best].n + 2, (unsigned long)(fnp[best].t / 60 / 335), (unsigned long)(fnp[best].c / 60));
        fnp[best].t = 0;
    }
    plat_log("%s\n", ln);
    for (int k = 0; k < 512; k++) fnp[k].t = fnp[k].c = 0;
}
#endif

/* a GML loop hit the 200000-iteration guard (busy-wait or endless loop): report each function once */
void gm_loopguard_hit(const char* fn) {
    static const char* seen[16]; static int ns;
    for (int k = 0; k < ns; k++) if (seen[k] == fn) return;
    if (ns < 16) seen[ns++] = fn;
    plat_log("LOOPGUARD %s\n", fn);
}

/* compact dialogue helpers for S_scrGetMessage / S_scrGetMessageFrench (saves ~200 KB of .text) */
void gm_msg_slits(Inst* self, Inst* other, const uint16_t* data, int n) {
    for (int k = 0; k < n; k++) {
        uint16_t var = data[k * 3], idx = data[k * 3 + 1], slit = data[k * 3 + 2];
        Value v = SLIT(slit);
        WithIt w; with_begin(&w, R(VGET(self, 0)), self, other); Inst* ti;
        while ((ti = with_next(&w)) != 0) VSET(arr_slot(VSLOT(ti, var), 0.0f, (gmreal)idx), v);
        with_end(&w);
    }
}
void gm_msg_r(Inst* self, Inst* other, int var, gmreal val) {
    Value v = VR(val);
    WithIt w; with_begin(&w, R(VGET(self, 0)), self, other); Inst* ti;
    while ((ti = with_next(&w)) != 0) VSET(VSLOT(ti, var), v);
    with_end(&w);
}
void gm_msg_o(Inst* self, Inst* other, gmreal target, int var, gmreal val) {
    Value v = VR(val);
    WithIt w; with_begin(&w, target, self, other); Inst* ti;
    while ((ti = with_next(&w)) != 0) VSET(VSLOT(ti, var), v);
    with_end(&w);
}
