/* gm_perf_sleep.c - v1.6 instance sleep (hook: gm_core.c gm_step -> gm_sleep_step(), before the animation pass).
 *
 * Idle (alert 0, no alert countdown, nobody told it to hear the player) police / enemies / dogs that are farther than R from the camera
 * rectangle do not run begin-step / step / end-step / alarms / outside events / collision events / path+motion update / animation
 * (Inst.asleep, tested by those passes in gm_core.c and gm_collide.c). They still exist for everything else: instance_number, with(),
 * instance_exists, collision *targets*, drawing (off-camera anyway). They wake up, and continue exactly where they were, when
 *   - the camera rectangle grown by 0.9 R reaches them,
 *   - one of the variables the AI is driven by was written by somebody else: alert, alertwait, valid (scrHearPlayer: the player made noise
 *     within 300 px), energie (damage), on, or the sprite changed (the snapshot is a hash kept in Inst.room_cell),
 *   - the player disappears, a phone conversation starts, the quality level drops (R grows), or the room changes.
 * Never asleep: bosses, objEnemyIdle family (sitting / drinking / phone: scripted by the rooms), objInspector / objChief / objEGiveUp,
 * Swat (sets the global `done` flag every step), anything younger than 90 steps in the room.
 * Quality level q (gm_perf_gov.c calls gm_sleep_set_level; default 1): R = 1.5 / 1.0 / 0.5 / 0.25 camera widths (x) and heights (y);
 * Also asleep (no step / collision-event passes; still collision targets, still drawn): weapons lying on the floor (objWeapon family) and settled
 * floor particles (blood pools / splats, shards, debris, shells, gore pieces) as soon as they are standing still (speed 0, no alarm pending, 12+
 * governor steps old); they wake when their position / speed / sprite changes (thrown, kicked, picked up), weapons also when the player is within 64 px.
 * Bullets (objBullet, objEBullet) are not slept but destroyed once outside the camera rectangle grown by 0.5 / 0.25 / 0.1 camera size (q1/q2/q3, none at q0),
 * and the number of live bullets is capped to 40 / 24 / 14 (q1/q2/q3), oldest bullets outside the camera rectangle first.
 * Sleeping only toggles Inst.asleep: nothing is created, destroyed, re-initialised or reset, so a dead enemy (a destroyed instance) can never come back.
 */
#include "gm_draw.h"
#include "gm_mem.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

extern uint32_t gm_room_epoch;
extern void gm_instance_destroy(Inst* in);
extern void gm_remove_destroyed(void);

static int g_q = 1;
#ifndef __NDS__
__attribute__((constructor)) static void sleep_envq(void) { const char* e = getenv("HM_SLEEPQ"); if (e) g_q = atoi(e) & 3; }
#endif
static const float k_R[4] = { 1.25f, 0.75f, 0.35f, 0.18f }; /* v2.6: tighter off-screen sleep for 60 FPS in large rooms */
void gm_sleep_set_level(int q) {
    if (q < 0) q = 0; if (q > 3) q = 3;
#ifndef __NDS__
    { const char* e = getenv("HM_SLEEPQ"); if (e) q = atoi(e) & 3; }   /* PC harness: fixed level */
#endif
    g_q = q;
}
int gm_sleep_level(void) { return g_q; }

enum { SC_ENEMY = 1, SC_BULLET = 2, SC_FLOOR = 4, SC_WEAP = 8 };
static const char* const k_floor[] = { "objShard", "objTinyShard", "objDebris", "objDoorDebris", "objShell", "objBrokenBottle", "objBloodSplat", "objBloodSplat2",
    "objBloodPool", "objBloodDrop2", "objBrains", "objBrains2", "objBrainChunk2", "objGuts2", "objSkinPiece2", "objBodyPart", NULL };
static uint8_t g_cls[GM_NUM_OBJECTS];
static int g_root[64], g_nroot;
static uint32_t g_ep = 0xFFFFFFFFu; static int g_age; static int g_init;
static uint32_t g_ncrowd, g_npathdeny, g_nlookskip, g_nbullet, g_nsleep, g_nwake_pos, g_nwake_var;

static int is_desc(int o, int root) { int g = 0; while (o >= 0 && g++ < 64) { if (o == root) return 1; o = gm_objects[o].parent; } return 0; }
/* v1.7 bullet profile: effect instances a bullet impact creates (objHit, objSmokeHit, 4 x objDebris per wall / glass hit, casings per shot) go through a per-step
   creation budget at q >= 1 (F_instance_create returns noone when it is spent, like a failed create; the governor's live caps are unchanged).
   Debris / casings: 10 / 6 / 4 per step, hit flashes and smoke: 12 / 8 / 5 per step at q1 / q2 / q3. */
static uint8_t g_fxcls[GM_NUM_OBJECTS];
static void __attribute__((unused)) bullet_step(Inst* self, Inst* other) {
    (void)other;
    self->image_blend = (int32_t)F_merge_color(16777215.0f, 65535.0f, F_random(1.0f));   /* objBullet step: flicker colour (generated event minus the call frame) */
}
int gm_fx_deny(int obj) {
    if (obj < 0 || obj >= GM_NUM_OBJECTS || !g_fxcls[obj] || !g_q) return 0;
#ifndef __NDS__
    { static int off = -1; if (off < 0) off = getenv("HM_NOFX") != NULL; if (off) return 0; }
#endif
    static uint32_t lf; static int used[3];
    static const int k_fxcap[4][3] = { { 0, 0, 0 }, { 0, 10, 12 }, { 0, 6, 8 }, { 0, 4, 5 } };
    if (lf != gm_frame) { lf = gm_frame; used[1] = used[2] = 0; }
    int c = g_fxcls[obj];
    if (used[c] >= k_fxcap[g_q][c]) return 1;
    used[c]++; return 0;
}
static void build(void) {
    extern void gm_set_event_override(int obj, int type, int num, GMEventFn fn);
    { static const char* const k1[] = { "objDebris", "objShell", NULL }, * const k2[] = { "objHit", "objSmokeHit", "objBulletHit", "objSpark1", "objSpark2", "objSteam", NULL };
      for (int o = 0; o < GM_NUM_OBJECTS; o++) { for (int k = 0; k1[k]; k++) if (!strcmp(gm_objects[o].name, k1[k])) g_fxcls[o] = 1;
                                                  for (int k = 0; k2[k]; k++) if (!strcmp(gm_objects[o].name, k2[k])) g_fxcls[o] = 2; } }

    memset(g_cls, 0, sizeof g_cls); g_nroot = 0;
    for (int o = 0; o < GM_NUM_OBJECTS; o++) {
        if (is_desc(o, OBJ_objEnemy) && !is_desc(o, OBJ_objEnemyIdle) && o != OBJ_objInspector && o != OBJ_objChief && o != OBJ_objEGiveUp) g_cls[o] |= SC_ENEMY;
        if (o == OBJ_objBullet || o == OBJ_objEBullet) g_cls[o] |= SC_BULLET;
        if (is_desc(o, OBJ_objWeapon)) g_cls[o] |= SC_WEAP;
        for (int k = 0; k_floor[k]; k++) if (!strcmp(gm_objects[o].name, k_floor[k])) g_cls[o] |= SC_FLOOR;
        if (g_cls[o] && g_nroot < 64) g_root[g_nroot++] = o;
    }
    g_init = 1;
}

static inline uint32_t vbits(Inst* i, int v) { Value x = gm_var_get(i, v); return x.u; }
static uint32_t snap(Inst* i) {
    uint32_t h = vbits(i, VAR_alert);
    h = (h * 31u) ^ vbits(i, VAR_alertwait);
    h = (h * 31u) ^ vbits(i, VAR_energie);
    h = (h * 31u) ^ vbits(i, VAR_valid);
    h = (h * 31u) ^ vbits(i, VAR_on);
    h = (h * 31u) ^ (uint32_t)i->sprite_index;
    return h;
}
static uint32_t snap_move(Inst* i) {
    union { float f; uint32_t u; } a, b, c, d, e;
    a.f = i->x; b.f = i->y; c.f = i->hspeed; d.f = i->vspeed; e.f = i->speed;
    uint32_t h = a.u; h = h * 31u ^ b.u; h = h * 31u ^ c.u; h = h * 31u ^ d.u; h = h * 31u ^ e.u;
    return h * 31u ^ (uint32_t)i->sprite_index ^ ((uint32_t)i->visible << 7) ^ ((uint32_t)i->path_index << 11);
}
static inline uint32_t fb_(float f) { union { float f; uint32_t u; } v; v.f = f; return v.u; }
static inline int still(Inst* i) { return !((fb_(i->speed) | fb_(i->hspeed) | fb_(i->vspeed)) & 0x7FFFFFFFu) && i->path_index < 0 && !i->alarm_mask; }
static inline float fabs_(float f) { return f < 0 ? -f : f; }


/* ------------------------------------------------------------------------------------------------ crowd mode (v1.6)
   More than N visible active enemies (N = 6 / 4 / 3 at q1 / q2 / q3, off at q0): the unalerted ones that are not among the N nearest to the player run their
   begin/step/end events every second step only (Inst.asleep bit 1, parity from serial + frame; movement, alarms, animation, collision events keep running);
   alerted ones (alert / valid / alertwait) and the N nearest run every step. The same far unalerted-or-not enemies re-use scrLook's last result on the off steps
   (target = player, > 160 px away), mp_grid_path is limited to 2 new searches per step (gm_path.c), and at q >= 2 far enemies (> 200 px) draw without the
   glow circle and the two black drop-shadow copies. */
int gm_crowd_active;
static float g_plx, g_ply;
static const int k_crowdN[4] = { 0, 6, 4, 3 };
enum { CR_MAX = 64 };
static void get_vis_rect(float* x0, float* y0, float* x1, float* y1) {
    int ix0, iy0, ix1, iy1;
    if (gm_view_visible_rect(0, &ix0, &iy0, &ix1, &iy1)) {
        *x0 = (float)ix0; *y0 = (float)iy0; *x1 = (float)ix1; *y1 = (float)iy1;
    } else {
        *x0 = GV_view_xview[0]; *y0 = GV_view_yview[0];
        *x1 = GV_view_xview[0] + GV_view_wview[0]; *y1 = GV_view_yview[0] + GV_view_hview[0];
    }
}
static void crowd_pass(int wakeall, Inst* pl, float vx0, float vy0, float vx1, float vy1) {
    static Inst* vis[CR_MAX]; static float d2[CR_MAX]; static uint8_t al[CR_MAX];
    int n = 0;
    float cx0 = vx0 - 24.0f, cy0 = vy0 - 24.0f, cx1 = vx1 + 24.0f, cy1 = vy1 + 24.0f;
    for (int r = 0; r < g_nroot; r++) {
        int o = g_root[r]; if (!(g_cls[o] & SC_ENEMY)) continue;
        for (Inst* i = gm_obj_head[o]; i; i = i->onext) {
            if (i->asleep & 2) i->asleep &= (uint8_t)~2u;
            if (i->destroyed || (i->asleep & 1) || !i->active) continue;
            if (n < CR_MAX && i->x >= cx0 && i->x <= cx1 && i->y >= cy0 && i->y <= cy1) {
                float dx = i->x - pl->x, dy = i->y - pl->y; vis[n] = i; d2[n] = dx * dx + dy * dy; n++;
            }
        }
    }
    int N = k_crowdN[g_q];
    if (gm_is_lowmem() && N > 0) { static const int k_dsN[4] = { 0, 4, 3, 2 }; N = k_dsN[g_q]; }
#ifndef __NDS__
    static int off = -1; if (off < 0) off = getenv("HM_NOCROWD") != NULL;
    if (off) N = 0;
#endif
#ifdef HM_NOCROWD
    N = 0;   /* A/B builds */
#endif
    gm_crowd_active = 0;
    if (wakeall || N <= 0 || n <= N) return;
    gm_crowd_active = 1; g_plx = pl->x; g_ply = pl->y;
    /* N-th smallest distance: selection on a copy */
    float tmp[CR_MAX]; for (int k = 0; k < n; k++) tmp[k] = d2[k];
    for (int a = 0; a < N; a++) { int m = a; for (int b = a + 1; b < n; b++) if (tmp[b] < tmp[m]) m = b; float t = tmp[a]; tmp[a] = tmp[m]; tmp[m] = t; }
    float thr = tmp[N - 1];
    for (int k = 0; k < n; k++) {
        Inst* i = vis[k];
        if (d2[k] <= thr || !((i->serial + gm_frame) & 1u)) continue;       /* nearest N and this step's runners: nothing to decide */
        al[k] = R(gm_var_get(i, VAR_alert)) > 0.5f || R(gm_var_get(i, VAR_valid)) > 0.5f || R(gm_var_get(i, VAR_alertwait)) > -0.5f;
        if (!al[k]) { i->asleep |= 2; g_ncrowd++; }
    }
}
/* mp_grid_path budget: 2 new searches per step, denied instances queue (ids expire after 3 steps) and are served first */
int gm_crowd_path_deny(Inst* self) {
    static uint32_t pf; static int used; static int32_t fid[32]; static uint32_t ff[32]; static int fn;
    static int lim = 2;
#ifndef __NDS__
    static int li = 0; if (!li) { li = 1; const char* e = getenv("HM_PATHBUDGET"); if (e) lim = atoi(e); }   /* PC test: budget per step */
#else
    lim = gm_is_lowmem() ? 1 : (gm_crowd_active ? 2 : 3);
#endif
    if (pf != gm_frame) { pf = gm_frame; used = 0; }
    int w = 0; for (int k = 0; k < fn; k++) if (gm_frame - ff[k] <= 3) { fid[w] = fid[k]; ff[w] = ff[k]; w++; } fn = w;
    int idx = -1; for (int k = 0; k < fn; k++) if (fid[k] == self->id) { idx = k; break; }
    if (used < lim && (fn == 0 || (idx >= 0 && idx < lim - used))) {
        if (idx >= 0) { for (int k = idx; k + 1 < fn; k++) { fid[k] = fid[k + 1]; ff[k] = ff[k + 1]; } fn--; }
        used++; return 0;
    }
    if (idx < 0 && fn < 32) { fid[fn] = self->id; ff[fn] = gm_frame; fn++; }
    g_npathdeny++;
    return 1;
}
/* scrLook: on every second step a far (> 160 px) enemy looking at the player re-uses its result of the previous step */
static struct { int32_t id; uint32_t f; float v; } g_look[256];
int gm_crowd_look_skip(Inst* self, float tx, float ty, float* res) {
    if (fabs_(tx - g_plx) > 8.0f || fabs_(ty - g_ply) > 8.0f) return 0;
    if (!((self->serial + gm_frame) & 1u)) return 0;
#ifdef __NDS__
    float thr = gm_is_lowmem() ? (96.0f * 96.0f) : (120.0f * 120.0f);
#else
    float thr = 160.0f * 160.0f;
#endif
    float dx = self->x - g_plx, dy = self->y - g_ply; if (dx * dx + dy * dy < thr) return 0;
    int k = self->id & 255;
    if (g_look[k].id != self->id || g_look[k].f + 1 != gm_frame) return 0;
    *res = g_look[k].v; g_nlookskip++; return 1;
}
void gm_crowd_look_store(Inst* self, float tx, float ty, float v) {
    if (fabs_(tx - g_plx) > 8.0f || fabs_(ty - g_ply) > 8.0f) return;
    int k = self->id & 255; g_look[k].id = self->id; g_look[k].f = gm_frame; g_look[k].v = v;
}
/* v2.9: fast enemy / police / swat / dog draw covering ALL 15 enemy draw variants (objPolice, objPolicePatrol,
   objPoliceStationary, objPoliceMelee, objPoliceMeleeStationary, objInspector, objSwat, objEnemy, objEnemyPatrol,
   objEnemyStationary, objEnemyMobile, objEnemyMelee, objEnemyMeleeStationary, objEnemyFat, objDogPatrol).
   Skips the dropped additive glow circle (and its soft-float make_color_hsv + random) and the 2 translucent
   0.5-alpha drop shadows at q >= 2, while preserving EVERY variable side effect of each variant. */
typedef struct {
    int16_t legs;          /* 0 = no legs (dog), else legs sprite index */
    int16_t extra_search;  /* extra sprite_index treated like searching (446 Fat, 481 Inspector, 0 none) */
    uint8_t flags;         /* 1=shake(107), 2=set60, 4=set334, 8=fix712, 16=swat491 */
} EnemyDrawSpec;
enum { ED_SHAKE = 1, ED_SET60 = 2, ED_SET334 = 4, ED_FIX712 = 8, ED_SWAT = 16 };
static const EnemyDrawSpec k_edspec[] = {
    { 341,   0, ED_SHAKE | ED_SET60 | ED_SET334 }, /* 1: objEnemy */
    { 341,   0, ED_SHAKE | ED_SET60             }, /* 2: objEnemyStationary */
    { 341,   0, ED_SHAKE                        }, /* 3: objEnemyPatrol / objEnemyMobile */
    { 341,   0, ED_FIX712 | ED_SET334           }, /* 4: objEnemyMelee / objEnemyMeleeStationary */
    { 447, 446, 0                               }, /* 5: objEnemyFat */
    {   0,   0, 0                               }, /* 6: objDogPatrol */
    { 456,   0, ED_SHAKE | ED_SET60             }, /* 7: objPolice / objPoliceStationary */
    { 456,   0, ED_SHAKE                        }, /* 8: objPolicePatrol */
    { 456,   0, 0                               }, /* 9: objPoliceMelee / objPoliceMeleeStationary */
    { 447, 481, 0                               }, /* 10: objInspector */
    { 488,   0, ED_SWAT                         }, /* 11: objSwat */
};
static int8_t ed_kind[GM_NUM_OBJECTS];
static int ed_inited;
static void ed_init(void) {
    if (ed_inited) return;
    ed_inited = 1;
    memset(ed_kind, -1, sizeof ed_kind);
    struct { int obj; int8_t kind; } refs[] = {
        { OBJ_objEnemy, 1 },
        { OBJ_objEnemyStationary, 2 },
        { OBJ_objEnemyPatrol, 3 },
        { OBJ_objEnemyMobile, 3 },
        { OBJ_objEnemyMelee, 4 },
        { OBJ_objEnemyMeleeStationary, 4 },
        { OBJ_objEnemyFat, 5 },
        { OBJ_objDogPatrol, 6 },
        { OBJ_objPolice, 7 },
        { OBJ_objPoliceStationary, 7 },
        { OBJ_objPolicePatrol, 8 },
        { OBJ_objPoliceMelee, 9 },
        { OBJ_objPoliceMeleeStationary, 9 },
        { OBJ_objInspector, 10 },
        { OBJ_objSwat, 11 },
    };
    GMEventFn rfns[sizeof refs / sizeof refs[0]];
    for (unsigned r = 0; r < sizeof refs / sizeof refs[0]; r++) rfns[r] = gm_event_fn(refs[r].obj, 8, 0);
    for (int o = 0; o < GM_NUM_OBJECTS; o++) {
        GMEventFn fn = gm_event_fn(o, 8, 0);
        if (!fn) continue;
        for (unsigned r = 0; r < sizeof refs / sizeof refs[0]; r++) {
            if (rfns[r] && fn == rfns[r]) { ed_kind[o] = refs[r].kind; break; }
        }
    }
}
int gm_crowd_draw_simple(Inst* in) {
    if (g_q < 1) return 0;
    if (!ed_inited) ed_init();
    int kind = ed_kind[in->obj];
    if (kind < 1) return 0;
    float dx = in->x - g_plx, dy = in->y - g_ply;
    float d2 = dx * dx + dy * dy;
    /* At q == 1 (PC default) preserve exact v2.8 behavior for objEnemy/objPolice only;
       at q >= 2 (NDS DSi & DS default) fast-draw ALL 15 enemy/police/swat/dog variants */
    if (g_q == 1) {
        if ((kind != 1 && kind != 7) || !gm_crowd_active || d2 < 160.0f * 160.0f || R(gm_var_get(in, VAR_alert)) > 0.5f) return 0;
    }
    const EnemyDrawSpec* sp = &k_edspec[kind - 1];
    uint8_t fl = sp->flags;
    if ((fl & ED_FIX712) && in->sprite_index == 712) in->sprite_index = (int32_t)R(VGET(in, 334));
    float sh = 0.0f;
    if (fl & ED_SHAKE) {
        sh = R(VGET(in, 107));
        if (sh > 0.0f) { sh -= 0.5f; VSET(VSLOT(in, 107), VR(sh)); }
    }
    float ang;
    if (fl & ED_SWAT) {
        if (in->sprite_index == 491) VSET(VSLOT(in, 15), VR(1.0f));
        else VSET(VSLOT(in, 60), VR(in->direction));
        ang = R(VGET(in, 60));
    } else if (fl & ED_SET60) {
        VSET(VSLOT(in, 60), VR(in->direction));
        ang = in->direction;
    } else {
        ang = in->direction;
    }
    if (R(VGET(in, 37)) > 0.0f) VSET(VSLOT(in, 37), VR(R(VGET(in, 37)) - 1.0f));
    if (sp->legs) {
        int searching = (sp->extra_search && in->sprite_index == sp->extra_search) || gm_is_searching_i(in->sprite_index);
        if (searching) {
            VSET(VSLOT(in, 15), VR(1.0f));
        } else if (GM_DRAWING()) {
            /* Draw legs for nearby/alerted enemies; skip legs only for far unalerted ones (or DS lowmem > 112 px) */
            float leg_thr = gm_is_lowmem() ? (112.0f * 112.0f) : (160.0f * 160.0f);
            if (d2 < leg_thr || R(gm_var_get(in, VAR_alert)) > 0.5f) {
                F_draw_sprite_ext((gmreal)sp->legs, in->image_index * 2.0f, in->x, in->y, in->image_xscale, in->image_yscale, ang, (gmreal)in->image_blend, in->image_alpha);
            }
        }
    }
    if (GM_DRAWING()) {
        float bx = in->x, by = in->y;
        if (sh > 0.0f) { bx = (bx - sh) + F_random(sh * 0.5f); by = (by - sh) + F_random(sh * 0.5f); }
        F_draw_sprite_ext((gmreal)in->sprite_index, in->image_index, bx, by, in->image_xscale, in->image_yscale, ang, (gmreal)in->image_blend, in->image_alpha);
    }
    F_draw_set_color(16777215.0f);
    if (fl & ED_SET334) VSET(VSLOT(in, 334), VR((gmreal)in->sprite_index));
    return 1;
}

void gm_sleep_step(void) {
    if (!g_init) build();
    if (g_ep != gm_room_epoch) { g_ep = gm_room_epoch; g_age = 0; }
    g_age++;
#ifndef __NDS__
    static int off = -1; if (off < 0) off = getenv("HM_NOSLEEP") != NULL;
    if (off) return;
#endif
    Inst* pl = gm_first(OBJ_objPlayer);
    int wakeall = gm_room < 0 || pl == &gm_dummy || gm_first(OBJ_objPhoneConversation) != &gm_dummy ||
                  !(GV_view_wview[0] > 16.0f && GV_view_hview[0] > 16.0f);
    if (!wakeall) { g_plx = pl->x; g_ply = pl->y; }
    float vx0, vy0, vx1, vy1;
    get_vis_rect(&vx0, &vy0, &vx1, &vy1);
    float vw = vx1 - vx0, vh = vy1 - vy0;
    float R_ = k_R[g_q];
    float mx = R_ * vw, my = R_ * vh;
    if (mx < 32.0f) mx = 32.0f;
    if (my < 32.0f) my = 32.0f;
    /* sleep outside [visible_frustum +- R], wake inside [visible_frustum +- 0.85 R] (hysteresis) */
    float sl = vx0 - mx, sr = vx1 + mx;
    float st = vy0 - my, sb = vy1 + my;
    float wl = vx0 - mx * 0.85f, wr = vx1 + mx * 0.85f;
    float wt = vy0 - my * 0.85f, wb = vy1 + my * 0.85f;
    for (int r = 0; r < g_nroot; r++) {
        int o = g_root[r]; int cls = g_cls[o];
        if (cls == SC_BULLET) continue;
        for (Inst* i = gm_obj_head[o]; i; i = i->onext) {
            if (i->destroyed) continue;
            if (i->asleep & 1) {
                int w = wakeall;
                if (!w && (cls & SC_ENEMY)) {
                    if (i->x >= wl && i->x <= wr && i->y >= wt && i->y <= wb) { w = 1; g_nwake_pos++; }
                    else if (snap(i) != (uint32_t)i->room_cell) { w = 1; g_nwake_var++; }
                } else if (!w) {
                    if (snap_move(i) != (uint32_t)i->room_cell) { w = 1; g_nwake_var++; }
                    else if ((cls & SC_WEAP) && fabs_(i->x - pl->x) < 64.0f && fabs_(i->y - pl->y) < 64.0f) { w = 1; g_nwake_pos++; }
                }
                if (w) i->asleep = 0;
                continue;
            }
            if (!i->active || wakeall) continue;
            if (((i->serial + (uint32_t)g_age) & 3u) || i->in_create) continue;     /* candidates are tested every 4th step */
            if (cls & SC_ENEMY) {
                if (g_age < 24) continue;
                if (i->x >= sl && i->x <= sr && i->y >= st && i->y <= sb) continue;
                if (R(gm_var_get(i, VAR_alert)) > 0.5f || R(gm_var_get(i, VAR_valid)) > 0.5f || R(gm_var_get(i, VAR_alertwait)) > -0.5f) continue;
                i->room_cell = (int32_t)snap(i);
            } else {
                if (g_age < 12 || !still(i)) continue;
                if ((cls & SC_FLOOR) && i->pad3 < 6) continue;
                if ((cls & SC_WEAP) && fabs_(i->x - pl->x) < 64.0f && fabs_(i->y - pl->y) < 64.0f) continue;
                i->room_cell = (int32_t)snap_move(i);
            }
            i->asleep = 1; g_nsleep++;
        }
    }
    crowd_pass(wakeall, pl, vx0, vy0, vx1, vy1);
    /* v2.8 bullets: cull outside real DS frustum + margin, enforce hard live cap (offscreen first, then oldest) */
    if (!wakeall) {
        static const float k_bm[4] = { 0.8f, 0.4f, 0.2f, 0.1f };
        static const int k_bcap[4] = { 48, 28, 18, 12 };
        float bmx = k_bm[g_q] * vw, bmy = k_bm[g_q] * vh;
        if (bmx < 24.0f) bmx = 24.0f;
        if (bmy < 24.0f) bmy = 24.0f;
        float bl = vx0 - bmx, br = vx1 + bmx;
        float bt = vy0 - bmy, bb = vy1 + bmy;
        int live = 0, killed = 0;
        for (int r = 0; r < g_nroot; r++) {
            int o = g_root[r]; if (!(g_cls[o] & SC_BULLET)) continue;
            for (Inst* i = gm_obj_head[o]; i; i = i->onext) {
                if (i->destroyed) continue;
                if (i->x < bl || i->x > br || i->y < bt || i->y > bb) { gm_instance_destroy(i); killed++; g_nbullet++; }
                else live++;
            }
        }
        int excess = live - k_bcap[g_q];
        while (excess > 0) {
            Inst* best_off = NULL;
            Inst* best_any = NULL;
            for (int r = 0; r < g_nroot; r++) {
                int o = g_root[r]; if (!(g_cls[o] & SC_BULLET)) continue;
                for (Inst* i = gm_obj_head[o]; i; i = i->onext) {
                    if (i->destroyed) continue;
                    if ((i->x < vx0 || i->x > vx1 || i->y < vy0 || i->y > vy1)) {
                        if (!best_off || i->serial < best_off->serial) best_off = i;
                    }
                    if (!best_any || i->serial < best_any->serial) best_any = i;
                }
            }
            Inst* victim = best_off ? best_off : best_any;
            if (!victim) break;
            gm_instance_destroy(victim); excess--; killed++; g_nbullet++;
        }
        if (killed) gm_remove_destroyed();
    }
#ifndef __NDS__
    static int lg = -1; if (lg < 0) lg = getenv("HM_SLEEPLOG") != NULL;
    if (lg && (gm_frame % 120) == 0) {
        int n = 0, tot = 0;
        for (Inst* i = gm_inst_head; i; i = i->next) { if (i->destroyed) continue; tot++; if (i->asleep) n++; }
        int ne = 0; for (int r = 0; r < g_nroot; r++) if (g_cls[g_root[r]] & SC_ENEMY) for (Inst* i = gm_obj_head[g_root[r]]; i; i = i->onext) if (!i->destroyed) ne++;
        { extern uint32_t gm_created[]; static uint32_t prev[GM_NUM_OBJECTS]; char tb[300]; int tl = 0; tb[0] = 0;
          if (getenv("HM_CREATELOG")) { for (int k = 0; k < 14; k++) { int b = -1; uint32_t bd = 0;
            for (int o = 0; o < GM_NUM_OBJECTS; o++) if (gm_created[o] - prev[o] > bd) { bd = gm_created[o] - prev[o]; b = o; }
            if (b < 0) break; tl += snprintf(tb + tl, sizeof tb - tl, " %s:%u", gm_objects[b].name, (unsigned)bd); prev[b] = gm_created[b]; }
            plat_log("CRE f%u created since last:%s\n", (unsigned)gm_frame, tb); } }
        plat_log("SLP f%u q%d asleep %d / %d enemies %d view %gx%g (sleeps %u wakes pos %u var %u bullets-killed %u crowd-skips %u pathdeny %u lookskip %u)\n", (unsigned)gm_frame, g_q, n, tot, ne, GV_view_wview[0], GV_view_hview[0], g_nsleep, g_nwake_pos, g_nwake_var, g_nbullet, g_ncrowd, g_npathdeny, g_nlookskip);
    }
#endif
}
