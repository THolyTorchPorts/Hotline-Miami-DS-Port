/* gm_rooms.c - rooms, persistence, game_save / game_load */
#include "gm_rt.h"
#include "gm_mem.h"
#if defined(__NDS__) && defined(HM_DEBUGCON)
#include <nds/timers.h>
#endif

int gm_room = -1;
int gm_room_width = 640, gm_room_height = 480, gm_room_speed = 60, gm_room_persistent_flag;
int gm_room_colour, gm_room_showcolour, gm_view_enabled = 1;
int gm_new_room = -1;
int gm_restart_game;
int gm_game_load_pending;
char gm_game_load_name[128];

gmreal GV_view_xview[GM_MAXVIEWS], GV_view_yview[GM_MAXVIEWS], GV_view_wview[GM_MAXVIEWS],
    GV_view_hview[GM_MAXVIEWS], GV_view_angle[GM_MAXVIEWS], GV_view_visible[GM_MAXVIEWS],
    GV_view_wport[GM_MAXVIEWS], GV_view_hport[GM_MAXVIEWS], GV_view_xport[GM_MAXVIEWS],
    GV_view_yport[GM_MAXVIEWS], GV_view_object[GM_MAXVIEWS], GV_view_hborder[GM_MAXVIEWS],
    GV_view_vborder[GM_MAXVIEWS], GV_view_hspeed[GM_MAXVIEWS], GV_view_vspeed[GM_MAXVIEWS];

typedef struct { uint8_t* data; int size; int cap; } Buf;
static void buf_put(Buf* b, const void* p, int n) {
    /* v2.3 OOM: a room store that cannot grow is marked unusable (b->cap = -1) instead of being written past;
       gm_room_store_end() then drops it, so the room is re-created from the pak rather than from a torn store. */
    if (b->cap < 0) return;
    if (b->size + n > b->cap) {
        int nc = (b->size + n) * 2 + 1024;
        uint8_t* nd = (uint8_t*)realloc(b->data, nc);
        if (!nd) { nd = (uint8_t*)realloc(b->data, b->size + n); nc = b->size + n; }
        if (!nd) { gm_oom_note((uint32_t)(b->size + n)); b->cap = -1; return; }
        b->data = nd; b->cap = nc;
    }
    memcpy(b->data + b->size, p, n); b->size += n;
}
#define PUT(b, v) buf_put((b), &(v), sizeof(v))
typedef struct { const uint8_t* p; const uint8_t* end; } Rd;
static void rd_get(Rd* r, void* dst, int n) {
    if (r->p + n > r->end) { memset(dst, 0, n); r->p = r->end; return; }
    memcpy(dst, r->p, n); r->p += n;
}
#define GET(r, v) rd_get((r), &(v), sizeof(v))

/* per-room runtime info */
typedef struct {
    int persistent;          /* room_persistent */
    Buf store;               /* stored instances when persistent */
    int has_store;
    int view_override;       /* room_set_view applied */
    PakView* views;          /* allocated on demand (saves ~70 KB static BSS) */
    uint8_t* tile_hidden;    /* tile deletion flags */
} RoomRT;
static RoomRT rooms_rt[GM_NUM_ROOMS];
static int rt_ensure_views(int room) {
    RoomRT* rt = &rooms_rt[room];
    if (rt->view_override && rt->views) return 1;
    if (!rt->views) {
        rt->views = (PakView*)malloc(8 * sizeof(PakView));
        if (!rt->views) { gm_oom_note(8 * sizeof(PakView)); return 0; }
    }
    memcpy(rt->views, pak_rooms[room].views, 8 * sizeof(PakView));
    rt->view_override = 1;
    return 1;
}

/* current room tiles (live) */
PakRoomTile* gm_tiles; int gm_ntiles;
uint8_t* gm_tile_deleted;

/* ------------------------------------------------------------ value serialization */
static void ser_value(Buf* b, Value v) {
    uint8_t tag;
    if (v_isstr(v)) {
        tag = 1; PUT(b, tag);
        int32_t len = v_slen(v); PUT(b, len); buf_put(b, v_cstr(v), len);
    } else if (v_isarr(v)) {
        tag = 2; PUT(b, tag);
        GMObj* o = v_obj(v);
        int32_t rows = o->a.rows; PUT(b, rows);
        for (int r = 0; r < rows; r++) {
            int32_t n = o->a.len[r]; PUT(b, n);
            for (int i = 0; i < n; i++) ser_value(b, o->a.row[r][i]);
        }
    } else {
        tag = 0; PUT(b, tag); PUT(b, v.u);
    }
}

/* returns value with rc 0 (temp) -- caller VSETs it */
static Value deser_value(Rd* r) {
    uint8_t tag = 0; GET(r, tag);
    if (tag == 1) {
        int32_t len = 0; GET(r, len);
        if (len < 0 || r->p + len > r->end) return VR(0);
        Value s = v_str((const char*)r->p, len); r->p += len; return s;
    } else if (tag == 2) {
        int32_t rows = 0; GET(r, rows);
        Value a = v_newarr();
        for (int rr = 0; rr < rows; rr++) {
            int32_t n = 0; GET(r, n);
            for (int i = 0; i < n; i++) {
                Value e = deser_value(r);
                VSET(arr_slot(&a, (gmreal)rr, (gmreal)i), e);
            }
        }
        return a;
    }
    Value v; GET(r, v.u); return v;
}

static void ser_inst(Buf* b, Inst* in) {
    PUT(b, *in);   /* raw struct (pointers are rebuilt on load) */
    uint16_t n = 0;
    for (int i = 0; i < in->vcap; i++) if (in->vars[i].id) n++;
    PUT(b, n);
    for (int i = 0; i < in->vcap; i++) if (in->vars[i].id) {
        uint16_t id = in->vars[i].id - 1; PUT(b, id);
        ser_value(b, in->vars[i].v);
    }
}

extern Inst* gm_create_instance(gmreal x, gmreal y, int obj, Inst* creator, int run_create, int32_t forced_id);
extern void gm_set_serial_counter(uint32_t s);
extern uint32_t gm_serial_counter(void);
extern void gm_inst_discard(Inst* in);

static Inst* deser_inst(Rd* r) {
    Inst tmp; GET(r, tmp);
    Inst* in = gm_create_instance(tmp.x, tmp.y, tmp.obj, NULL, 0, tmp.id);
    /* copy builtin fields, keep list pointers / var storage of the new instance */
    Inst keep = *in;
    *in = tmp;
    in->next = keep.next; in->prev = keep.prev; in->onext = keep.onext; in->oprev = keep.oprev;
    in->dnext = NULL; in->serial = keep.serial;
    in->vars = NULL; in->vcap = in->vcount = 0; in->vlast = 0;
    in->destroyed = 0; in->asleep = 0;   /* v1.7: a stored instance never comes back asleep */
    in->gstate = 0; in->gdyn = -1; in->gstamp = 0; in->bbvalid = 0;
    { extern uint32_t gm_first_gen; gm_first_gen++; }
    uint16_t n = 0; GET(r, n);
    for (int i = 0; i < n; i++) {
        uint16_t id = 0; GET(r, id);
        Value v = deser_value(r);
        VSET(gm_var_slot(in, id), v);
    }
    return in;
}

/* ------------------------------------------------------------ views */
static void apply_views(int room) {
    const PakRoom* pr = &pak_rooms[room];
    const PakView* vw = (rooms_rt[room].view_override && rooms_rt[room].views) ? rooms_rt[room].views : pr->views;
    gm_view_enabled = pr->enable_views;
    for (int v = 0; v < 8; v++) {
        GV_view_visible[v] = vw[v].visible;
        GV_view_xview[v] = vw[v].xview; GV_view_yview[v] = vw[v].yview;
        GV_view_wview[v] = vw[v].wview; GV_view_hview[v] = vw[v].hview;
        GV_view_xport[v] = vw[v].xport; GV_view_yport[v] = vw[v].yport;
        GV_view_wport[v] = vw[v].wport; GV_view_hport[v] = vw[v].hport;
        GV_view_hborder[v] = vw[v].hborder; GV_view_vborder[v] = vw[v].vborder;
        GV_view_hspeed[v] = vw[v].hspeed; GV_view_vspeed[v] = vw[v].vspeed;
        GV_view_object[v] = vw[v].obj; GV_view_angle[v] = 0;
    }
}

void gm_room_set_view(int room, int vind, int vis, float xv, float yv, float wv, float hv, float xp, float yp,
                      float wp, float hp, float hb, float vb, float hs, float vs, int obj) {
    if (room < 0 || room >= GM_NUM_ROOMS || vind < 0 || vind > 7) return;
    RoomRT* rt = &rooms_rt[room];
    if (!rt_ensure_views(room)) return;
    /* store the view as requested (the game checks view_wview==399 in scrSetCameraView to switch to 480x270);
       the DS crop / letterbox is done by the projection (gm_set_projection) */
    /* scrSetPort (display_get_width()<1200 on the DS) forces 399x255 views everywhere; the updated game
       turns them back into 480x270 only in rooms with an effector (scrSetCameraView). Use 480x270 always so
       menus/title screens (laid out for 480x270) fit and centre correctly. */
    if (wv == 399 && hv == 255) { wv = 480; hv = 270; }
    PakView* v = &rt->views[vind];
    v->visible = (uint8_t)vis; v->xview = xv; v->yview = yv; v->wview = wv; v->hview = hv;
    v->xport = xp; v->yport = yp; v->wport = wp; v->hport = hp; v->hborder = hb; v->vborder = vb;
    v->hspeed = hs; v->vspeed = vs; v->obj = obj;
}

void gm_room_set_persistent(int r, int p) { if (r >= 0 && r < GM_NUM_ROOMS) rooms_rt[r].persistent = p; }

void gm_room_goto(int r) {
    if (r < 0 || r >= GM_NUM_ROOMS) return;
    gm_new_room = r;
}

/* ------------------------------------------------------------ enter / leave */
extern void gm_fire_room_start(void);
extern void gm_fire_room_end(void);
extern void gm_fire_game_start(void);
static int game_started;

uint32_t gm_room_gen;
static void load_room_tiles(int room) {
    gm_room_gen++;
    free(gm_tiles); free(gm_tile_deleted);
    const PakRoom* pr = &pak_rooms[room];
    gm_ntiles = pr->ntiles;
    gm_tiles = (PakRoomTile*)pak_load(pr->tile_off, pr->ntiles * sizeof(PakRoomTile));
    gm_tile_deleted = (uint8_t*)calloc(pr->ntiles + 1, 1);
    /* v2.3 OOM: both are indexed by every tile loop below; without them the room has no tiles at all */
    if (!gm_tiles || !gm_tile_deleted) { gm_oom_note((uint32_t)(pr->ntiles + 1)); gm_mem_emergency();
        if (!gm_tiles) gm_tiles = (PakRoomTile*)pak_load(pr->tile_off, pr->ntiles * sizeof(PakRoomTile));
        if (!gm_tile_deleted) gm_tile_deleted = (uint8_t*)calloc(pr->ntiles + 1, 1);
        if (!gm_tiles || !gm_tile_deleted) { free(gm_tiles); free(gm_tile_deleted); gm_tiles = NULL; gm_tile_deleted = NULL; gm_ntiles = 0; } }
    extern int gm_live_tiles;
    gm_live_tiles = 0;
    for (int i = 0; i < gm_ntiles; i++) if (gm_tiles[i].depth < 1000) gm_live_tiles++;
    extern int32_t gm_floor_key; int maxd = -1;
    for (int i = 0; i < gm_ntiles; i++) if (gm_tiles[i].depth >= 1000 && gm_tiles[i].depth > maxd) maxd = gm_tiles[i].depth;
    gm_floor_key = maxd >= 0 ? FKEY((gmreal)maxd) : 0x7FFFFFFF;
}

#if defined(__NDS__) && defined(HM_DEBUGCON)
static uint32_t ph_t[6];
#define RPH(k) (ph_t[k] = cpuGetTiming())
#else
#define RPH(k)
#endif
uint32_t gm_room_epoch;   /* v1.3 render: bumped on every room entry / load (gm_wq.c static layer cache) */
static void enter_room(int room, int fresh_instances) {
    RPH(0);
    gm_room = room; gm_room_epoch++;
    const PakRoom* pr = &pak_rooms[room];
    gm_room_width = pr->width; gm_room_height = pr->height; gm_room_speed = pr->speed;
    gm_room_colour = pr->colour; gm_room_showcolour = pr->showcolour;
    if (!rooms_rt[room].persistent && pr->persistent) rooms_rt[room].persistent = 1;
    gm_room_persistent_flag = rooms_rt[room].persistent;
    apply_views(room);
    load_room_tiles(room);
    RPH(1);
    /* logic v0.5: a stashed floor/gore composite (gm_bg.c) belongs to the stored instances of a persistent room:
       entering the room fresh (level restart, new run) must not bring back the gore of an earlier attempt */
    if (!rooms_rt[room].has_store) { int pf = gm_room_persistent_flag; gm_room_persistent_flag = 0; gm_bg_build(); gm_room_persistent_flag = pf; }
    else gm_bg_build();
    RPH(2);
    int restored = rooms_rt[room].has_store;
    if (rooms_rt[room].has_store) {
        Rd r = { rooms_rt[room].store.data, rooms_rt[room].store.data + rooms_rt[room].store.size };
        int32_t n = 0; GET(&r, n);
        for (int i = 0; i < n; i++) deser_inst(&r);
        free(rooms_rt[room].store.data);
        memset(&rooms_rt[room].store, 0, sizeof(Buf));
        rooms_rt[room].has_store = 0;
    } else if (fresh_instances) {
        PakRoomInst* ri = (PakRoomInst*)pak_load(pr->inst_off, pr->ninst * sizeof(PakRoomInst));
        const GMEventFn* codes = gm_inst_code[room];
        Inst** made = (Inst**)calloc(pr->ninst + 1, sizeof(Inst*));
        /* v2.3 OOM: a room with no instance table cannot be populated at all - release the caches and retry once */
        if (!ri || !made) { gm_oom_note((uint32_t)(pr->ninst + 1)); gm_mem_emergency();
            if (!ri) ri = (PakRoomInst*)pak_load(pr->inst_off, pr->ninst * sizeof(PakRoomInst));
            if (!made) made = (Inst**)calloc(pr->ninst + 1, sizeof(Inst*));
            if (!ri || !made) gm_fatal("out of memory (room instances)"); }
        /* create all instances, run create events + creation code in order */
        for (int i = 0; i < pr->ninst; i++) {
            if (ri[i].obj < 0) continue;
            Inst* in = gm_create_instance(ri[i].x, ri[i].y, ri[i].obj, NULL, 0, 0);
            in->image_xscale = ri[i].xs; in->image_yscale = ri[i].ys; in->image_angle = ri[i].rot;
            in->image_blend = (int32_t)(ri[i].colour & 0xFFFFFF);
            in->image_alpha = ((ri[i].colour >> 24) & 0xFF) / 255.0f;
            made[i] = in;
        }
        for (int i = 0; i < pr->ninst; i++) {
            Inst* in = made[i];
            if (!in) continue;
            extern GMEventFn gm_create_fn(int obj); GMEventFn cf = gm_create_fn(in->obj);   /* v1.0: honours create overrides */
            if (cf && !in->destroyed) { in->in_create = 1; cf(in, in); in->in_create = 0; }
            if (codes && codes[i] && !in->destroyed) codes[i](in, in);
            if (gm_new_room >= 0 && gm_new_room != room) break;
        }
        free(made); free(ri);
    }
    RPH(3);
    /* logic v0.5 #8: GM runs a room's creation code only when its instances are created, not when a persistent room
       is re-entered (rmTrainstationEntrance's "global.done=0" reset the objective on returning from downstairs:
       the train never came, the metro could not be finished) */
    if (gm_room_code[room] && !restored) gm_room_code[room](&gm_dummy, &gm_dummy);
    if (!game_started) { game_started = 1; gm_fire_game_start(); }
    RPH(4);
    gm_fire_room_start();
    RPH(5);
}

static void leave_room(void) {
    if (gm_room < 0) return;
    gm_fire_room_end();
    rooms_rt[gm_room].persistent = gm_room_persistent_flag;
    { extern void gm_bg_leave(int persistent); gm_bg_leave(gm_room_persistent_flag); }   /* gfx v0.5: keep floor+gore of persistent rooms */
    if (gm_room_persistent_flag) {
        Buf* b = &rooms_rt[gm_room].store;
        b->size = 0;
        int32_t n = 0;
        for (Inst* i = gm_inst_head; i; i = i->next) if (!i->persistent && !i->destroyed) n++;
        PUT(b, n);
        for (Inst* i = gm_inst_head; i; i = i->next) if (!i->persistent && !i->destroyed) ser_inst(b, i);
        /* v2.3 OOM: buf_put sets cap to -1 when it ran out of RAM mid-serialisation. A truncated store would
           deserialise into garbage instances, so it is thrown away and the room is rebuilt from the pak. */
        if (b->cap < 0) { free(b->data); memset(b, 0, sizeof *b); rooms_rt[gm_room].has_store = 0; }
        else {
        rooms_rt[gm_room].has_store = 1;
        if (b->cap > b->size + 256) { uint8_t* nd = (uint8_t*)realloc(b->data, b->size); if (nd) { b->data = nd; b->cap = b->size; } }   /* LEVELS-A: no 2x slack */
        }
        /* GM keeps a persistent room's views: returning from rmPause must not snap the camera back to the
           room's initial view (camera jump after unpausing) */
        RoomRT* rt = &rooms_rt[gm_room];
        if (rt_ensure_views(gm_room)) {
            for (int v = 0; v < 8; v++) {
                rt->views[v].visible = (uint8_t)(GV_view_visible[v] > 0.5f);
                rt->views[v].xview = GV_view_xview[v]; rt->views[v].yview = GV_view_yview[v];
                rt->views[v].wview = GV_view_wview[v]; rt->views[v].hview = GV_view_hview[v];
            }
        }
    }
    Inst* i = gm_inst_head;
    while (i) { Inst* nx = i->next; if (!i->persistent || i->destroyed) gm_inst_discard(i); i = nx; }
    gm_heap_frame_gc();
}

/* logic v0.5 #14: "restart" must restart the level being played. gm_level_room = first room of the current level:
   the last room entered fresh (not rmPause / returning from it, not a floor change carrying the persistent player).
   Every save slot remembers the level it belongs to (restart.dat is saved by the chapter title right after
   room_goto(level): the pending room). A load whose save belongs to another level (restart.dat of the metro while
   in the tutorial: the slots live in RAM for the whole session) restarts the current level fresh instead. */
int gm_level_room = -1;
static Buf level_globals;            /* globals at the fresh entry of gm_level_room */
static int save_level[4];
static void level_enter_check(int prev, int r) {
    if (r == RM_rmPause || prev == RM_rmPause) return;
    if (gm_first(OBJ_objPlayer) != &gm_dummy) return;        /* persistent player carried: floor change */
    gm_level_room = r;
    level_globals.size = 0;
    for (int g = 0; g < GM_NUM_GVARS; g++) ser_value(&level_globals, G[g]);
}
__attribute__((weak)) void plat_on_room_reset(void) {}
static void restart_level_fresh(void) {
    int lvl = gm_level_room;
    plat_log("restart level %s (no matching save)\n", gm_room_names[lvl]);
    { extern void gm_deadhud_reset(void); gm_deadhud_reset(); }
    { extern void gm_bg_drop_stashes(void); gm_bg_drop_stashes(); }
    { extern void gm_clear_input_edges(void); gm_clear_input_edges(); }
    plat_on_room_reset();
    Inst* i = gm_inst_head;
    while (i) {
        Inst* nx = i->next;
        int pl = 0;
        for (const int16_t* d = gm_obj_desc[OBJ_objPlayer]; *d >= 0; d++) if (*d == i->obj) pl = 1;
        if (!i->persistent || i->destroyed || pl) gm_inst_discard(i);
        i = nx;
    }
    for (int r = 0; r < GM_NUM_ROOMS; r++) {
        free(rooms_rt[r].store.data); memset(&rooms_rt[r].store, 0, sizeof(Buf));
        rooms_rt[r].has_store = 0; rooms_rt[r].persistent = 0;
    }
    Rd rd = { level_globals.data, level_globals.data + level_globals.size };
    for (int g = 0; g < GM_NUM_GVARS && rd.p < rd.end; g++) { Value v = deser_value(&rd); VSET(&G[g], v); }
    gm_room = -1;                    /* nothing to leave / store */
    gm_new_room = lvl;
    gm_heap_frame_gc();
}

/* v1.6: restart the current level fresh (death soft-lock guard, requested via gm_force_restart_req) */
int gm_force_level_restart(void) {
    if (gm_level_room >= 0 && level_globals.size) { restart_level_fresh(); return 1; }
    return 0;
}

/* v0.7 LEVELS-A: free the stored instances of every persistent room but `keep` (a finished level's floors / the
   apartment of a finished story scene are never re-entered; GM keeps them for the whole session, on the DS each one
   is 30-150KB of heap and is copied into every game_save slot). Returns the bytes freed. */
long gm_room_drop_stores(int keep) {
    long n = 0;
    for (int r = 0; r < GM_NUM_ROOMS; r++) {
        if (r == keep || !rooms_rt[r].has_store) continue;
        n += rooms_rt[r].store.cap;
        free(rooms_rt[r].store.data); memset(&rooms_rt[r].store, 0, sizeof(Buf));
        rooms_rt[r].has_store = 0;
    }
    { extern void gm_bg_drop_stashes(void); gm_bg_drop_stashes(); }
    if (n) plat_log("drop room stores: %ld bytes\n", n);
    return n;
}

void gm_do_room_change(void) {
    int guard = 0;
    while (gm_new_room >= 0 && guard++ < 8) {
        int r = gm_new_room;
        gm_new_room = -1;
        int prev = gm_room;
        leave_room();
        level_enter_check(prev, r);
        { extern int lvla_drop_stores_on_enter(int r); if (lvla_drop_stores_on_enter(r)) gm_room_drop_stores(r); }   /* LEVELS-A: RAM */
        { extern void gm_mem_room_switch(void); gm_mem_room_switch(); }   /* v1.0 perf: RAM caps between rooms */
#if defined(__NDS__) && defined(HM_DEBUGCON)
        uint32_t __t0 = cpuGetTiming();
#endif
        enter_room(r, 1);
#if defined(__NDS__) && defined(HM_DEBUGCON)
        { extern void* sbrk(int); plat_log("room %s %lums [t%lu b%lu i%lu c%lu s%lu] heap@%p\n", gm_room_names[r], (unsigned long)((cpuGetTiming() - __t0) / 33514),
            (unsigned long)((ph_t[1] - ph_t[0]) / 33514), (unsigned long)((ph_t[2] - ph_t[1]) / 33514), (unsigned long)((ph_t[3] - ph_t[2]) / 33514),
            (unsigned long)((ph_t[4] - ph_t[3]) / 33514), (unsigned long)((ph_t[5] - ph_t[4]) / 33514), sbrk(0)); }
#elif !defined(__NDS__)
        { extern int plat_frame_no(void); plat_log("room %d %s f%d\n", r, gm_room_names[r], plat_frame_no()); }
        { extern void gm_mem_log(const char*); gm_mem_log("enter"); }
#endif
    }
}

void gm_game_start(void) {
    gm_new_room = 0;
    gm_do_room_change();
}

void gm_do_restart(void) {
    gm_restart_game = 0;
    /* remove everything, reset globals and rooms */
    Inst* i = gm_inst_head;
    while (i) { Inst* nx = i->next; gm_inst_discard(i); i = nx; }
    for (int g = 0; g < GM_NUM_GVARS; g++) VSET(&G[g], VR(0));
    for (int r = 0; r < GM_NUM_ROOMS; r++) {
        free(rooms_rt[r].store.data);
        memset(&rooms_rt[r], 0, sizeof(RoomRT));
    }
    extern void gm_ds_reset_all(void);
    gm_ds_reset_all();
    game_started = 0;
    gm_room = -1;
    gm_new_room = 0;
}

/* ------------------------------------------------------------ game_save / game_load (in memory + file) */
static Buf saves[4]; static char save_names[4][128]; static int nsaves;

static Buf* save_slot(const char* name, int create) {
    for (int i = 0; i < nsaves; i++) if (!strcmp(save_names[i], name)) return &saves[i];
    if (!create) return NULL;
    int k = nsaves < 4 ? nsaves++ : 3;
    strncpy(save_names[k], name, 127);
    saves[k].size = 0;
    return &saves[k];
}

int gm_game_save_slot(const char* name) {
    Buf* b = save_slot(name, 1);
    if (b->cap < 0) { free(b->data); b->data = NULL; b->cap = 0; }   /* v2.6: recover from prior OOM */
    b->size = 0;
    save_level[b - saves] = gm_new_room >= 0 ? gm_new_room : gm_level_room;   /* logic v0.5 #14 */
    uint32_t magic = 0x47534156; PUT(b, magic);
    PUT(b, gm_room); PUT(b, gm_room_persistent_flag); PUT(b, gm_next_id);
    uint32_t ser = gm_serial_counter(); PUT(b, ser);
    PUT(b, gm_rand_seed);
    buf_put(b, GV_view_xview, sizeof GV_view_xview); buf_put(b, GV_view_yview, sizeof GV_view_yview);
    buf_put(b, GV_view_wview, sizeof GV_view_wview); buf_put(b, GV_view_hview, sizeof GV_view_hview);
    buf_put(b, GV_view_angle, sizeof GV_view_angle);
    int32_t ng = GM_NUM_GVARS; PUT(b, ng);
    for (int g = 0; g < GM_NUM_GVARS; g++) ser_value(b, G[g]);
    /* rooms persistence state */
    for (int r = 0; r < GM_NUM_ROOMS; r++) {
        PUT(b, rooms_rt[r].persistent);
        PUT(b, rooms_rt[r].has_store);
        if (rooms_rt[r].has_store) { PUT(b, rooms_rt[r].store.size); buf_put(b, rooms_rt[r].store.data, rooms_rt[r].store.size); }
    }
    int32_t n = 0;
    for (Inst* i = gm_inst_head; i; i = i->next) if (!i->destroyed) n++;
    PUT(b, n);
    for (Inst* i = gm_inst_head; i; i = i->next) if (!i->destroyed) ser_inst(b, i);
    uint32_t end_magic = 0x454E4453u; PUT(b, end_magic);   /* v2.6: 'ENDS' integrity sentinel */
    if (b->cap < 0) { free(b->data); b->data = NULL; b->size = 0; b->cap = 0; return 0; }   /* never keep a torn save */
    return 1;
}

int gm_game_load_slot(const char* name) {
    Buf* b = save_slot(name, 0);
    if (!b || b->cap < 0 || b->size < 12) return 0;
    uint32_t end_magic = 0;
    memcpy(&end_magic, b->data + b->size - 4, 4);
    if (end_magic != 0x454E4453u) return 0;   /* v2.6: reject truncated/corrupt save before tearing down room */
    Rd r = { b->data, b->data + b->size - 4 };
    uint32_t magic = 0; GET(&r, magic);
    if (magic != 0x47534156) return 0;
    { extern void gm_deadhud_reset(void); gm_deadhud_reset(); }
    { extern void gm_bg_drop_stashes(void); gm_bg_drop_stashes(); }
    { extern void gm_clear_input_edges(void); gm_clear_input_edges(); }
    plat_on_room_reset();
    int room = 0, pers = 0; int32_t nid = 0; uint32_t ser = 0;
    GET(&r, room); GET(&r, pers); GET(&r, nid); GET(&r, ser); GET(&r, gm_rand_seed);
    /* clear current instances */
    gm_fire_room_end();
    Inst* i = gm_inst_head;
    while (i) { Inst* nx = i->next; gm_inst_discard(i); i = nx; }
    gmreal vx[8], vy[8], vw[8], vh[8], va[8];
    rd_get(&r, vx, sizeof vx); rd_get(&r, vy, sizeof vy); rd_get(&r, vw, sizeof vw); rd_get(&r, vh, sizeof vh); rd_get(&r, va, sizeof va);
    int32_t ng = 0; GET(&r, ng);
    for (int g = 0; g < ng; g++) { Value v = deser_value(&r); if (g < GM_NUM_GVARS) VSET(&G[g], v); }
    for (int rr = 0; rr < GM_NUM_ROOMS; rr++) {
        GET(&r, rooms_rt[rr].persistent);
        int hs = 0; GET(&r, hs);
        free(rooms_rt[rr].store.data); memset(&rooms_rt[rr].store, 0, sizeof(Buf));
        rooms_rt[rr].has_store = hs;
        if (hs) { int sz = 0; GET(&r, sz); rooms_rt[rr].store.data = (uint8_t*)malloc(sz ? sz : 1);
            if (!rooms_rt[rr].store.data) { gm_oom_note((uint32_t)sz); rooms_rt[rr].has_store = 0; r.p += sz > (int)(r.end - r.p) ? (int)(r.end - r.p) : sz; }   /* v2.3 OOM: room re-created from the pak */
            else { rd_get(&r, rooms_rt[rr].store.data, sz); rooms_rt[rr].store.size = rooms_rt[rr].store.cap = sz; } }
    }
    /* set up room without instances */
    gm_room = room; gm_room_epoch++;
    const PakRoom* pr = &pak_rooms[room];
    gm_room_width = pr->width; gm_room_height = pr->height; gm_room_speed = pr->speed;
    gm_room_colour = pr->colour; gm_room_showcolour = pr->showcolour;
    gm_room_persistent_flag = pers;
    apply_views(room);
    memcpy(GV_view_xview, vx, sizeof vx); memcpy(GV_view_yview, vy, sizeof vy);
    memcpy(GV_view_wview, vw, sizeof vw); memcpy(GV_view_hview, vh, sizeof vh); memcpy(GV_view_angle, va, sizeof va);
    load_room_tiles(room);
    gm_room_persistent_flag = 0; gm_bg_build(); gm_room_persistent_flag = pers;   /* fresh floor: no stashed gore (PC: scrResetSurfaces before game_load) */
    int32_t n = 0; GET(&r, n);
    for (int k = 0; k < n; k++) deser_inst(&r);
    gm_next_id = nid;
    gm_set_serial_counter(ser > gm_serial_counter() ? ser : gm_serial_counter());
    gm_new_room = -1;
    { extern void gm_mem_room_switch(void); gm_mem_room_switch(); }   /* v2.6: rebalance caches on reload */
    return 1;
}

/* logic v0.5 #14: game_load through the level check (see gm_level_room) */
int gm_game_load_request(const char* name) {
    Buf* b = save_slot(name, 0);
    uint32_t em = 0;
    if (b && b->cap >= 0 && b->size >= 12) memcpy(&em, b->data + b->size - 4, 4);
    int ok = b && b->cap >= 0 && b->size >= 12 && em == 0x454E4453u;
    if (gm_level_room >= 0 && level_globals.size && (!ok || save_level[b - saves] != gm_level_room)) { restart_level_fresh(); return 1; }
    if (!gm_game_load_slot(name) && gm_level_room >= 0 && level_globals.size) { restart_level_fresh(); return 1; }
    return 1;
}
