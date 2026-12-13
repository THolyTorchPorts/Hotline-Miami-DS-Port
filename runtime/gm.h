/*
 * gm.h - minimal GameMaker Studio 1.4 compatible runtime for Nintendo DS(i)
 * Used by the C code generated from GML by tools/gmlc.py
 */
#ifndef GM_H
#define GM_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

typedef float gmreal;

/* ------------------------------------------------------------------------
 * Values: 32-bit NaN-boxed (real float, or handle to string/array)
 * ---------------------------------------------------------------------- */
typedef union { uint32_t u; float f; } Value;

#define VBOX_MASK   0xFFC00000u
#define VBOX_TAG    0x7FC00000u
#define VBOX_ARRBIT 0x00200000u
#define VBOX_IDX    0x001FFFFFu

static inline int v_isbox(Value v) { return ((v.u & VBOX_MASK) == VBOX_TAG) && (v.u & VBOX_IDX); }
static inline int v_isstr(Value v) { return v_isbox(v) && !(v.u & VBOX_ARRBIT); }
static inline int v_isarr(Value v) { return v_isbox(v) && (v.u & VBOX_ARRBIT); }
static inline uint32_t v_handle(Value v) { return v.u & VBOX_IDX; }
static inline Value VR(gmreal r) { Value v; v.f = r; return v; }
static inline gmreal R(Value v) { return v_isbox(v) ? 0.0f : v.f; }
static inline int TRUTHV(Value v) { return !v_isbox(v) && (v.u & 0x80000000u) == 0 && v.u > 0x3F000000u; }

#define GM_EPS 0.00001f
/* integer ordering key of a float (no NaNs in game code): fast comparisons without soft-float calls */
static inline int32_t FKEY(gmreal f) { union { float f; int32_t i; } u; u.f = f; return u.i < 0 ? -(u.i & 0x7FFFFFFF) : u.i; }
#define FLT(a, b) (FKEY(a) < FKEY(b))
#define FGT(a, b) (FKEY(a) > FKEY(b))
#define FLE(a, b) (FKEY(a) <= FKEY(b))
#define FGE(a, b) (FKEY(a) >= FKEY(b))
static inline int REQ(gmreal a, gmreal b) {
    int32_t ka = FKEY(a), kb = FKEY(b);
    if (ka == kb) return 1;
    int32_t d = ka - kb; if (d < 0) d = -d;
    if (d > 0x01000000) return 0;           /* far apart (different binades) */
    /* v0.8 perf (exact): both |a|,|b| >= 1 -> every ulp step between them is >= 2^-23, so more than 128 steps apart
       means |a-b| > 1.5e-5 > GM_EPS (sprite ids, states, object ids compared without a soft-float subtract) */
    if (d > 128 && (ka >= 0x3F800000 || ka <= -0x3F800000) && (kb >= 0x3F800000 || kb <= -0x3F800000)) return 0;
    gmreal x = a - b; return x < GM_EPS && x > -GM_EPS;
}

/* v1.5 LOGIC: scrIsSearching(sprite_index) / scrEnemyIsAttacking(sprite_index) inlined by gmlc (gm_is_*_i): the GML is a
   chain of `if (arg == const) return 1` tests on integer sprite ids (REQ = integer equality there) */
static inline int gm_is_searching_i(int32_t s) {
    uint32_t b = (uint32_t)(s - 402);
    return b < 82u && (((b < 32u ? 0x000000FFu : b < 64u ? 0x3C008000u : 0x00020000u) >> (b & 31u)) & 1u);
}
static inline int gm_is_attacking_i(int32_t s) { return s == 349 || s == 351 || s == 354 || s == 348; }

/* heap objects (strings/arrays) referenced by handle */
typedef struct GMStr { int32_t len; char* p; } GMStr;
typedef struct GMArr { int32_t rows; int32_t* len; Value** row; } GMArr;
typedef struct GMObj {
    int32_t rc;          /* references from variables (not temporaries) */
    uint8_t kind;        /* 0 free, 1 string, 2 array */
    uint8_t intemp;      /* queued in temp/free list */
    uint8_t lit;         /* literal: never freed */
    uint8_t pad;
    union { GMStr s; GMArr a; };
} GMObj;

extern GMObj* gm_heap;
static inline GMObj* v_obj(Value v) { return &gm_heap[v_handle(v)]; }
static inline const char* v_cstr(Value v) { const char* p = v_isstr(v) ? v_obj(v)->s.p : ""; return p ? p : ""; }   /* v2.3 OOM: s.p is NULL if the payload could not be allocated */
static inline int v_slen(Value v) { return v_isstr(v) ? v_obj(v)->s.len : 0; }

typedef struct { int32_t len; const char* s; } GMStrLit;
extern const GMStrLit gm_strlits[];
extern Value gm_strlit_vals[];
#define SLIT(i) (gm_strlit_vals[i])

Value v_str(const char* s, int len);     /* new temp string (copies) */
Value v_strz(const char* s);
Value v_add(Value a, Value b);
int   v_eq(Value a, Value b);
int   v_cmp(Value a, Value b);
void  v_retain(Value v);
void  v_release(Value v);
static inline void VSET(Value* slot, Value nv) {
    Value old = *slot;
    if (old.u == nv.u) return;
    if (v_isbox(nv)) v_retain(nv);
    *slot = nv;
    if (v_isbox(old)) v_release(old);
}
Value arr_get(Value a, gmreal i0, gmreal i1);
Value* arr_slot(Value* slot, gmreal i0, gmreal i1);
int arr_len(Value a);
Value v_newarr(void);
void gm_heap_frame_gc(void);
void gm_heap_init(void);
Value gm_real_to_string(gmreal r);

static inline gmreal gm_div(gmreal a, gmreal b) { return b == 0.0f ? 0.0f : a / b; }
static inline gmreal gm_idiv(gmreal a, gmreal b) { if (b == 0.0f) return 0.0f; return (gmreal)(int32_t)(a / b); }
static inline gmreal gm_mod(gmreal a, gmreal b) { if (b == 0.0f) return 0.0f; return fmodf(a, b); }
/* round half to even (GM's round) on the raw float bits: no soft-float calls */
static inline int32_t gm_iround(gmreal f) {
    union { float f; uint32_t u; } v; v.f = f;
    uint32_t a = v.u & 0x7FFFFFFFu;
    int e = (int)(a >> 23) - 127;
    if (e < -1) return 0;
    if (e >= 23) return (int32_t)f;            /* already integral (or huge) */
    uint32_t m = (a & 0x7FFFFFu) | 0x800000u;
    int sh = 23 - e;                           /* 1..24 */
    uint32_t ip = m >> sh, rem = m & ((1u << sh) - 1u), half = 1u << (sh - 1);
    if (rem > half || (rem == half && (ip & 1u))) ip++;
    return (v.u >> 31) ? -(int32_t)ip : (int32_t)ip;
}
/* floor to int on the raw float bits */
static inline int32_t gm_ifloor(gmreal f) {
    union { float f; uint32_t u; } v; v.f = f;
    uint32_t a = v.u & 0x7FFFFFFFu; int e = (int)(a >> 23) - 127;
    if (e < 0) return (a && (v.u >> 31)) ? -1 : 0;
    if (e >= 23) return (int32_t)f;
    uint32_t m = (a & 0x7FFFFFu) | 0x800000u; int sh = 23 - e;
    uint32_t ip = m >> sh;
    if (v.u >> 31) return (m & ((1u << sh) - 1u)) ? -(int32_t)ip - 1 : -(int32_t)ip;
    return (int32_t)ip;
}
static inline gmreal gm_round(gmreal a) { /* GM rounds half to even (banker's) */
    union { float f; uint32_t u; } v; v.f = a;
    if (((v.u >> 23) & 0xFF) >= 127 + 23) return a;   /* integral already (or inf/nan) */
    int32_t r = gm_iround(a);
    return (gmreal)r;
}

/* ------------------------------------------------------------------------
 * Instances
 * ---------------------------------------------------------------------- */
typedef struct VarEnt { uint16_t id; uint16_t pad; Value v; } VarEnt;

typedef struct Inst {
    /* hot fields first (iterated every step: keep them in the first cache lines) */
    struct Inst *next;                  /* global creation-order list */
    uint32_t serial;                    /* creation order */
    int16_t obj;
    uint8_t active;       /* not deactivated */
    uint8_t destroyed;    /* marked for removal */
    uint16_t alarm_mask;  /* bit k set <=> alarm[k] > 0 (maintained by gm_alarm_set / runtime) */
    uint8_t asleep;       /* v1.6 gm_perf_sleep.c: bit 0 = asleep (idle + far from the camera): skipped by step / alarm / anim / motion / collision-event passes; bit 1 = crowd mode: only the begin/step/end events are skipped this step */
    uint8_t bbvalid;
    /* v1.3 logic: field order by access pattern, Inst allocated 32-byte aligned (gm_create_instance):
       line 0 = list/state + x/y/previous (every walk), line 1 = animation + bbox/grid key inputs + solid (anim walk,
       grid validation, place_free solid scan), line 2 = motion fields (update_positions walk) */
    gmreal x, y, xprevious, yprevious;
    gmreal image_index, image_speed;
    int32_t sprite_index, mask_index;
    gmreal image_xscale, image_yscale, image_angle;
    int32_t solid;
    gmreal hspeed, vspeed;
    gmreal friction, gravity;
    int32_t path_index; gmreal path_position, path_posprev;
    int32_t visible;
    gmreal depth;
    gmreal image_alpha;
    int32_t id;
    int32_t image_blend;
    gmreal xstart, ystart;
    gmreal speed, direction, gravity_direction;
    int32_t persistent;
    gmreal path_speed, path_scale, path_orientation;
    int32_t path_endaction; gmreal path_xstart, path_ystart;
    int32_t alarm[12];
    /* variables */
    VarEnt* vars; uint16_t vcap, vcount;
    uint16_t vlast;                     /* index of the last variable hit (lookup cache) */
    uint16_t pad3;
    /* lists */
    struct Inst *prev;
    struct Inst *onext, *oprev;         /* per-object list */
    struct Inst *dnext;                 /* unused */
    int32_t room_cell;                  /* unused */
    uint8_t in_create;
    uint8_t gstate;                     /* collision grid: 0 = dynamic, 1 = static (in grid cells) */
    uint8_t pad2[2];
    int32_t gdyn;                       /* index in the grid's dynamic list (-1 none) */
    uint32_t gstamp;                    /* query de-duplication stamp */
    uint32_t gkey;                      /* bbox key hash at last grid build */
    /* bbox cache (key = raw bits of the inputs) */
    uint32_t bbk[7];
    int32_t bbl, bbt, bbr, bbb;
} Inst;

Value gm_var_get(Inst* in, int id);
Value* gm_var_slot(Inst* in, int id);
#define VGET(inst, id) gm_var_get((inst), (id))
#define VSLOT(inst, id) gm_var_slot((inst), (id))

extern Value G[];               /* globals */
extern Inst gm_dummy;           /* returned when target not found */

Inst* gm_first(int obj);                        /* first instance of obj (or descendants) */
Inst* gm_inst(gmreal target, Inst* self, Inst* other);
Inst* gm_find_id(int32_t id);

typedef struct WithIt { int base, n, pos; } WithIt;
void  with_begin(WithIt* it, gmreal target, Inst* self, Inst* other);
Inst* with_next(WithIt* it);
void  with_end(WithIt* it);
int   with_mark(void);
void  with_reset(int m);

void gm_instance_destroy(Inst* in);
gmreal gm_bv_get(Inst* in, int bv);
void gm_set_hspeed(Inst* in, gmreal v);
void gm_set_vspeed(Inst* in, gmreal v);
void gm_set_speed(Inst* in, gmreal v);
void gm_solid_changed(Inst* in);
extern uint32_t gm_solid_epoch;   /* bumped by every effective change of Instance.solid */
static inline void gm_set_solid(Inst* in, int32_t v) { if (in->solid != v) { in->solid = v; gm_solid_epoch++; gm_solid_changed(in); } }
void gm_set_direction(Inst* in, gmreal v);
void gm_set_depth(Inst* in, gmreal v);
static inline gmreal gm_alarm_get(Inst* in, gmreal i) { int k = (int)i; return (k >= 0 && k < 12) ? (gmreal)in->alarm[k] : -1.0f; }
static inline void gm_alarm_set(Inst* in, gmreal i, gmreal v) {
    int k = (int)i;
    if (k >= 0 && k < 12) { int32_t a = (int32_t)v; in->alarm[k] = a; if (a > 0) in->alarm_mask |= (uint16_t)(1u << k); else in->alarm_mask &= (uint16_t)~(1u << k); }
}

/* builtin global vars */
#define GM_MAXVIEWS 8
extern gmreal GV_view_xview[GM_MAXVIEWS], GV_view_yview[GM_MAXVIEWS], GV_view_wview[GM_MAXVIEWS],
    GV_view_hview[GM_MAXVIEWS], GV_view_angle[GM_MAXVIEWS], GV_view_visible[GM_MAXVIEWS],
    GV_view_wport[GM_MAXVIEWS], GV_view_hport[GM_MAXVIEWS], GV_view_xport[GM_MAXVIEWS],
    GV_view_yport[GM_MAXVIEWS], GV_view_object[GM_MAXVIEWS], GV_view_hborder[GM_MAXVIEWS],
    GV_view_vborder[GM_MAXVIEWS], GV_view_hspeed[GM_MAXVIEWS], GV_view_vspeed[GM_MAXVIEWS];
static inline int gm_vidx(gmreal i) { int k = (int)i; return (k >= 0 && k < GM_MAXVIEWS) ? k : 0; }
gmreal gm_gvar_r(int id);
Value gm_gvar_get(int id);
void gm_gvar_set(int id, Value v);

static inline Value gm_argget(int argc, Value* argv, gmreal i) { int k = (int)i; return (k >= 0 && k < argc) ? argv[k] : VR(0); }
static inline void gm_argset(int argc, Value* argv, gmreal i, Value v) { int k = (int)i; if (k >= 0 && k < argc) argv[k] = v; }

/* ds_* accessors */
Value ds_list_get(Value l, gmreal i);
void ds_list_set(Value l, gmreal i, Value v);
Value ds_map_get(Value m, Value k);
void ds_map_set(Value m, Value k, Value v);
Value ds_grid_get(Value g, gmreal x, gmreal y);
void ds_grid_set(Value g, gmreal x, gmreal y, Value v);

/* draw events running only for their side effects (logic steps that are not drawn) skip screen drawing */
extern int gm_draw_suppress, gm_draw_to_surface, gm_draw_elide;   /* gm_draw_elide: gfx v0.5, see gm_draw.c */
/* v1.5 render: gm_hud_skip = this drawn frame's bottom-screen (GUI projection) output will not be consumed (the HUD list is
   taken every 2nd drawn frame): GUI draw calls and their arguments are skipped like in an undrawn step */
extern int gm_hud_skip, gm_cur_world;
#define GM_DRAWING() ((!gm_draw_suppress || gm_draw_to_surface >= 0) && !gm_draw_elide && !(gm_hud_skip && !gm_cur_world && gm_draw_to_surface < 0))

/* loop guard against infinite loops in (buggy) game code */
void gm_loopguard_hit(const char* fn);
#define LOOPGUARD_INIT int32_t __lg = 0
#define LOOPGUARD if (++__lg > 200000) break
#if defined(HM_PHASEPROF) && HM_PHASEPROF == 4
uint32_t gm_prof_now(void);
void gm_prof_fn(const char* name, uint32_t dt);
#define GM_FN_ENTER uint32_t __pt0 = gm_prof_now()
#define GM_FN_LEAVE gm_prof_fn(__func__, gm_prof_now() - __pt0)
#else
#define GM_FN_ENTER
#define GM_FN_LEAVE
#endif

/* ------------------------------------------------------------------------
 * Tables provided by generated code
 * ---------------------------------------------------------------------- */
typedef void (*GMEventFn)(Inst* self, Inst* other);
typedef Value (*GMScriptFn)(Inst* self, Inst* other, int argc, Value* argv);
typedef struct { int16_t type, num; GMEventFn fn; } GMEvEntry;
typedef struct { int16_t obj; GMEventFn fn; } GMColEntry;
typedef struct {
    const char* name;
    int16_t parent, sprite, mask;
    int32_t depth;
    uint8_t visible, solid, persistent;
    const GMEvEntry* events;
    const GMColEntry* cols;
} GMObject;

extern const GMObject gm_objects[];
extern const GMScriptFn gm_scripts[];
extern const char* const gm_script_names[];
extern const GMEventFn gm_room_code[];
extern const GMEventFn* const gm_inst_code[];
extern const char* const gm_var_names[];
extern const char* const gm_gvar_names[];
extern const char* const gm_sprite_names[];
extern const char* const gm_room_names[];
extern const char* const gm_sound_names[];

/* event types */
enum { EV_CREATE = 0, EV_DESTROY = 1, EV_ALARM = 2, EV_STEP = 3, EV_COLLISION = 4, EV_KEYBOARD = 5,
       EV_MOUSE = 6, EV_OTHER = 7, EV_DRAW = 8, EV_KEYPRESS = 9, EV_KEYRELEASE = 10 };

/* ------------------------------------------------------------------------
 * Typed builtins (F_*) -- implemented in gm_builtins.c / gm_math.c
 * ---------------------------------------------------------------------- */
gmreal F_random(gmreal n);
gmreal F_irandom(gmreal n);
gmreal F_random_range(gmreal a, gmreal b);
gmreal F_lengthdir_x(gmreal len, gmreal dir);
gmreal F_lengthdir_y(gmreal len, gmreal dir);
gmreal F_point_direction(gmreal x1, gmreal y1, gmreal x2, gmreal y2);
gmreal F_point_distance(gmreal x1, gmreal y1, gmreal x2, gmreal y2);
static inline gmreal F_floor(gmreal a) { return floorf(a); }
static inline gmreal F_ceil(gmreal a) { return ceilf(a); }
static inline gmreal F_abs(gmreal a) { return a < 0 ? -a : a; }
static inline gmreal F_round(gmreal a) { return gm_round(a); }
static inline gmreal F_sign(gmreal a) { return a > 0 ? 1.0f : (a < 0 ? -1.0f : 0.0f); }
static inline gmreal F_frac(gmreal a) { return a - (gmreal)(int32_t)a; }
static inline gmreal F_sqr(gmreal a) { return a * a; }
float gm_fast_sqrt(float v);
void gm_sincos_deg(float deg, float* sn, float* cs);
static inline gmreal F_sqrt(gmreal a) { return gm_fast_sqrt(a); }
static inline gmreal F_sin(gmreal a) { float s, c; gm_sincos_deg(a * 57.29577951308232f, &s, &c); return s; }
static inline gmreal F_cos(gmreal a) { float s, c; gm_sincos_deg(a * 57.29577951308232f, &s, &c); return c; }
static inline gmreal F_tan(gmreal a) { return tanf(a); }
static inline gmreal F_exp(gmreal a) { return expf(a); }
static inline gmreal F_ln(gmreal a) { return a > 0 ? logf(a) : 0.0f; }
static inline gmreal F_min(gmreal a, gmreal b) { return a < b ? a : b; }
static inline gmreal F_max(gmreal a, gmreal b) { return a > b ? a : b; }
static inline gmreal F_clamp(gmreal v, gmreal a, gmreal b) { return v < a ? a : (v > b ? b : v); }
static inline gmreal F_degtorad(gmreal a) { return a * 0.017453292519943f; }
static inline gmreal F_radtodeg(gmreal a) { return a * 57.29577951308232f; }
static inline gmreal F_arctan2(gmreal y, gmreal x) { return atan2f(y, x); }
static inline gmreal F_power(gmreal a, gmreal b) { return powf(a, b); }
gmreal F_merge_color(gmreal c1, gmreal c2, gmreal amt);
gmreal F_make_color_hsv(gmreal h, gmreal s, gmreal v);
gmreal F_make_color_rgb(gmreal r, gmreal g, gmreal b);
gmreal F_place_meeting(Inst* self, gmreal x, gmreal y, gmreal obj);
gmreal F_place_free(Inst* self, gmreal x, gmreal y);
gmreal F_instance_exists(gmreal obj);
gmreal F_instance_number(gmreal obj);
gmreal F_instance_create(Inst* self, gmreal x, gmreal y, gmreal obj);
void F_move_contact_solid(Inst* self, gmreal dir, gmreal maxdist);
void F_move_outside_solid(Inst* self, gmreal dir, gmreal maxdist);
void F_draw_sprite_ext(gmreal spr, gmreal img, gmreal x, gmreal y, gmreal xs, gmreal ys, gmreal rot, gmreal col, gmreal alpha);
void F_draw_sprite(Inst* self, gmreal spr, gmreal img, gmreal x, gmreal y);
void F_draw_set_color(gmreal c);
static inline void F_draw_set_colour(gmreal c) { F_draw_set_color(c); }
void F_draw_set_alpha(gmreal a);
void F_draw_set_blend_mode(gmreal m);
void F_draw_rectangle(gmreal x1, gmreal y1, gmreal x2, gmreal y2, gmreal outline);
void F_draw_rectangle_color(gmreal x1, gmreal y1, gmreal x2, gmreal y2, gmreal c1, gmreal c2, gmreal c3, gmreal c4, gmreal outline);
void F_draw_circle_color(gmreal x, gmreal y, gmreal r, gmreal c1, gmreal c2, gmreal outline);
void F_draw_circle(gmreal x, gmreal y, gmreal r, gmreal outline);
gmreal F_audio_play_sound(gmreal snd, gmreal prio, gmreal loop);
gmreal F_audio_is_playing(gmreal snd);
void F_audio_stop_sound(gmreal snd);
gmreal F_keyboard_check_direct(gmreal key);
gmreal F_keyboard_check(gmreal key);
gmreal F_keyboard_check_pressed(gmreal key);
gmreal F_mouse_check_button(gmreal b);
gmreal F_mouse_check_button_pressed(gmreal b);

/* compact dialogue helpers (reduces S_scrGetMessage / S_scrGetMessageFrench code size by ~200 KB) */
void gm_msg_slits(Inst* self, Inst* other, const uint16_t* data, int n);
void gm_msg_r(Inst* self, Inst* other, int var, gmreal val);
void gm_msg_o(Inst* self, Inst* other, gmreal target, int var, gmreal val);

#endif
