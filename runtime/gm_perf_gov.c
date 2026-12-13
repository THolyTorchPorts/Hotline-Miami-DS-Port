/* gm_perf_gov.c - v1.5 SWEEP agent (own file; hooks: gm_core.c gm_step -> gm_gov_step(), gm_native_init -> gm_gov_init()).
 *
 *  1. PERFLOG / PC census: "CEN" lines = instance census (top object types, dynamic ones, enemy / cosmetic totals)
 *  2. per-room perf SWEEP driver (test only: HM_SWEEP build define on DS, env HM_SWEEP=<file> on PC), see tools/perf_sweep/
 *  3. LOAD GOVERNOR: static caps on purely cosmetic instances (shards / debris / casings / blood / gore pieces / smoke ...)
 *     (guard -DHM_NO_PERFGOV disables the governor, census + driver stay)
 */
#include "gm_draw.h"
#include "gm_mem.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

extern int plat_frame_no(void);
extern uint32_t gm_room_epoch;
extern void gm_inst_discard(Inst* in);
extern void gm_set_event_override(int obj, int type, int num, GMEventFn fn);

/* ------------------------------------------------------------------------------------------ object classes */
enum { C_ENEMY = 1, C_COS = 2, C_BODY = 4 };
static uint8_t g_cls[GM_NUM_OBJECTS];
static int g_cls_ok;
static int obj_by_name(const char* n) { for (int o = 0; o < GM_NUM_OBJECTS; o++) if (!strcmp(gm_objects[o].name, n)) return o; return -1; }
static int obj_is(int o, int root) { int g = 0; while (o >= 0 && g++ < 64) { if (o == root) return 1; o = gm_objects[o].parent; } return 0; }

/* purely cosmetic object types (no gameplay variable of theirs is read by game logic; see NOTES v1.5 SWEEP) */
static const char* const k_cosmetic[] = {
    "objShard", "objTinyShard", "objDebris", "objDoorDebris", "objShell", "objBloodDrop", "objBloodDrop2", "objBloodSplat",
    "objBloodSplat2", "objBloodPool", "objBloodSmoke", "objBloodSmoke2", "objBloodSquirt", "objBloodHit", "objBloodCut",
    "objBrains", "objBrains2", "objBrainChunk2", "objGuts2", "objSkinPiece2", "objBodyPart", "objSmokeHit", "objBulletHit",
    "objSpark1", "objSpark2", "objFlameParticle", "objSteam", "objRainSplash", "objVomit", "objBrokenBottle",
    NULL };
static void cls_build(void) {
    memset(g_cls, 0, sizeof g_cls);
    int en = obj_by_name("objEnemy");
    for (int o = 0; o < GM_NUM_OBJECTS; o++) if (en >= 0 && obj_is(o, en)) g_cls[o] |= C_ENEMY;
    for (int k = 0; k_cosmetic[k]; k++) { int o = obj_by_name(k_cosmetic[k]); if (o >= 0) g_cls[o] |= C_COS; }
    int db = obj_by_name("objDeadBody"); if (db >= 0) g_cls[db] |= C_BODY;
    g_cls_ok = 1;
}

/* v1.9 A/B switch for the blood / corpse rules (sweep driver command `v17:1` = the v1.7 behaviour; constant 0 outside sweep builds) */
#if defined(HM_SWEEP) || !defined(__NDS__)
static int g_blood_v17;
#else
#define g_blood_v17 0
#endif
static uint32_t gv_baked, gv_removed, gv_settled, gv_static, gv_offcam;   /* governor statistics (printed with the census) */
/* ------------------------------------------------------------------------------------------ census */
#if defined(HM_PERFLOG) || !defined(__NDS__)
#define GOV_CENSUS 1
static void census(void) {
#ifndef __NDS__
    static int on = -1; if (on < 0) on = getenv("HM_CENSUS") != NULL;
    if (!on) return;
#endif
    static uint16_t cnt[GM_NUM_OBJECTS], dcnt[GM_NUM_OBJECTS];
    memset(cnt, 0, sizeof cnt); memset(dcnt, 0, sizeof dcnt);
    int tot = 0, en = 0, cos = 0, body = 0, dyn = 0;
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (i->destroyed) continue;
        tot++; if (cnt[i->obj] < 65535) cnt[i->obj]++;
        if (g_cls[i->obj] & C_ENEMY) en++;
        if (g_cls[i->obj] & C_COS) cos++;
        if (g_cls[i->obj] & C_BODY) body++;
        if (i->gstate == 0) { dyn++; if (dcnt[i->obj] < 65535) dcnt[i->obj]++; }
    }
    char b[240]; int o = snprintf(b, sizeof b, "CEN f%d r%d n%d dyn%d en%d body%d cos%d |", plat_frame_no(), gm_room, tot, dyn, en, body, cos);
    for (int r = 0; r < 9; r++) {
        int best = -1; for (int q = 0; q < GM_NUM_OBJECTS; q++) if (cnt[q] && (best < 0 || cnt[q] > cnt[best])) best = q;
        if (best < 0) break;
        o += snprintf(b + o, sizeof b - o, " %.14s:%d", gm_objects[best].name + 3, cnt[best]); cnt[best] = 0;
    }
    plat_log("%s\n", b);
    plat_log("CEG baked%u removed%u settled%u static%u offcam%u\n", (unsigned)gv_baked, (unsigned)gv_removed, (unsigned)gv_settled, (unsigned)gv_static, (unsigned)gv_offcam);
    o = snprintf(b, sizeof b, "CED |");
    for (int r = 0; r < 9; r++) {
        int best = -1; for (int q = 0; q < GM_NUM_OBJECTS; q++) if (dcnt[q] && (best < 0 || dcnt[q] > dcnt[best])) best = q;
        if (best < 0) break;
        o += snprintf(b + o, sizeof b - o, " %.14s:%d", gm_objects[best].name + 3, dcnt[best]); dcnt[best] = 0;
    }
    plat_log("%s\n", b);
}
#endif

/* ------------------------------------------------------------------------------------------ sweep driver */
#if defined(HM_SWEEP) || !defined(__NDS__)
#define GOV_SWEEP 1
/* sweep file: one line per room: "<room> <drawn frames> @<rel>:<cmd> @<rel>:<cmd> ..." (# = comment)
   cmds: spawn:obj:x:y | spawnfree:obj:x:y | tp:x:y | tpfree:x:y | kill | in:KEY:val | gset:name:val | iset:obj:var:val | destroy:obj | log
   rel = drawn frames since the room was entered. */
static char* sw_buf; static int sw_n;
static int sw_load(void) {
    static int tried;
    if (tried) return sw_buf != NULL;
    tried = 1;
#ifdef __NDS__
    FILE* f = fopen("nitro:/sweep.txt", "rb");
#else
    const char* p = getenv("HM_SWEEP"); FILE* f = p ? fopen(p, "rb") : NULL;
#endif
    if (!f) return 0;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    sw_buf = (char*)malloc((size_t)sz + 2);
    if (!sw_buf) { fclose(f); return 0; }
    sw_n = (int)fread(sw_buf, 1, (size_t)sz, f); fclose(f);
    sw_buf[sw_n] = 0;
    return 1;
}
static int sw_find(const char* name) { for (int r = 0; r < GM_NUM_ROOMS; r++) if (!strcmp(gm_room_names[r], name)) return r; return -1; }

static Inst* probe_free(float x, float y, float* ox, float* oy) {   /* nearest place_free spot for a player-sized probe (spiral) */
    Inst* pr = gm_create_instance(x, y, OBJ_objPlayerMouse, NULL, 0, 0);
    static const int dir16[16][2] = { {4,0},{4,2},{3,3},{2,4},{0,4},{-2,4},{-3,3},{-4,2},{-4,0},{-4,-2},{-3,-3},{-2,-4},{0,-4},{2,-4},{3,-3},{4,-2} };
    float bx = x, by = y; int found = 0;
    if (F_place_free(pr, x, y) > 0.5f) found = 1;
    for (int r = 1; r <= 24 && !found; r++) {
        for (int k = 0; k < 16 && !found; k++) {
            float cx = x + dir16[k][0] * 2 * r, cy = y + dir16[k][1] * 2 * r;
            if (cx < 4 || cy < 4 || cx > gm_room_width - 4 || cy > gm_room_height - 4) continue;
            if (F_place_free(pr, cx, cy) > 0.5f) { bx = cx; by = cy; found = 1; }
        }
    }
    gm_inst_discard(pr);
    *ox = bx; *oy = by;
    return NULL;
}

static int sw_god;
static void sw_god_tick(void) {   /* v2.5 AUDIT (test only): see "god:" */
    Inst* pl = gm_first(OBJ_objPlayer); if (pl == &gm_dummy) return;
    for (Inst* i = gm_obj_head[OBJ_objEBullet]; i; i = i->onext) if (!i->destroyed) {
        float dx = i->x - pl->x, dy = i->y - pl->y;
        if (dx * dx + dy * dy < 28.0f * 28.0f) { i->x += F_lengthdir_x(60.0f, i->direction); i->y += F_lengthdir_y(60.0f, i->direction); }
    }
}
static void sw_cmd(const char* c) {
    Inst* pl = gm_first(OBJ_objPlayer);
    if (!strncmp(c, "kill", 4)) {
        static const int ko[] = { OBJ_objEnemy, OBJ_objKnockedOut, OBJ_objECrawl, OBJ_objMiscEnemy, OBJ_objESubwayStatic, OBJ_objEHideM16, OBJ_objHobo, -1 };
        for (int k = 0; ko[k] >= 0; k++) for (const int16_t* d = gm_obj_desc[ko[k]]; *d >= 0; d++)
            for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed) gm_instance_destroy(i);
    } else if (!strncmp(c, "tpfree:", 7) || !strncmp(c, "tp:", 3)) {
        int fr = c[2] == 'f'; const char* a = c + (fr ? 7 : 3);
        float x = (float)atof(a); const char* c2 = strchr(a, ':'); float y = c2 ? (float)atof(c2 + 1) : 0;
        if (fr) probe_free(x, y, &x, &y);
        if (pl != &gm_dummy) { pl->x = x; pl->y = y; }
    } else if (!strncmp(c, "spawnfree:", 10) || !strncmp(c, "spawn:", 6)) {
        int fr = c[5] == 'f'; const char* q = c + (fr ? 10 : 6); char nm[64]; int k = 0;
        while (*q && *q != ':' && k < 63) nm[k++] = *q++; nm[k] = 0;
        float x = *q ? (float)atof(q + 1) : 0; const char* q2 = *q ? strchr(q + 1, ':') : NULL; float y = q2 ? (float)atof(q2 + 1) : 0;
        if (fr) probe_free(x, y, &x, &y);
        int o = obj_by_name(nm); if (o >= 0) gm_create_instance(x, y, o, NULL, 1, 0);
    } else if (!strncmp(c, "in:", 3)) {
        char kn[16]; int k = 0; const char* q = c + 3; while (*q && *q != ':' && k < 15) kn[k++] = *q++; kn[k] = 0;
        extern void plat_pc_inject(const char* key, float val); plat_pc_inject(kn, *q ? (float)atof(q + 1) : 0);
    } else if (!strncmp(c, "gset:", 5)) {
        char nm[64]; int k = 0; const char* q = c + 5; while (*q && *q != ':' && k < 63) nm[k++] = *q++; nm[k] = 0;
        for (int gi = 0; gi < GM_NUM_GVARS; gi++) if (!strcmp(gm_gvar_names[gi], nm)) { VSET(&G[gi], VR((gmreal)atof(*q ? q + 1 : "0"))); break; }
    } else if (!strncmp(c, "destroy:", 8)) {
        char nm[64]; int k = 0; const char* q = c + 8; while (*q && *q != ' ' && k < 63) nm[k++] = *q++; nm[k] = 0;
        int o = obj_by_name(nm);
        if (o >= 0) for (const int16_t* d = gm_obj_desc[o]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed) gm_instance_destroy(i);
    } else if (!strncmp(c, "iset:", 5)) {
        char on[64], vn[64]; int k = 0; const char* q = c + 5;
        while (*q && *q != ':' && k < 63) on[k++] = *q++; on[k] = 0; if (*q) q++;
        k = 0; while (*q && *q != ':' && k < 63) vn[k++] = *q++; vn[k] = 0;
        gmreal val = (gmreal)atof(*q ? q + 1 : "0"); int o = obj_by_name(on);
        if (o >= 0) for (const int16_t* d = gm_obj_desc[o]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext)
            for (int j = 0; j < GM_NUM_VARS; j++) if (!strcmp(gm_var_names[j], vn)) { VSET(VSLOT(i, j), VR(val)); break; }
    } else if (!strncmp(c, "shoot:", 6) || !strncmp(c, "shootglass:", 11)) {
        /* "carnage": N bullets (objBullet created exactly like a shot) dropped on alive enemies (shoot) or glass panels (shootglass):
           the game's own collision events do the rest (death animations, blood, corpses, gore pieces, shards, kill score) */
        int gl = c[5] == 'g'; const char* q = c + (gl ? 11 : 6); int n = atoi(q); const char* q2 = strchr(q, ':'); int cal = q2 ? atoi(q2 + 1) : 0;
        static const int en_o[] = { OBJ_objEnemy, OBJ_objMiscEnemy, -1 }, gl_o[] = { OBJ_objGlassPanelH, OBJ_objGlassPanelV, -1 };
        const int* lst = gl ? gl_o : en_o; static unsigned rr;
        Inst* cand[96]; int nc = 0;
        for (int k = 0; lst[k] >= 0; k++) for (const int16_t* d = gm_obj_desc[lst[k]]; *d >= 0; d++)
            for (Inst* i = gm_obj_head[*d]; i && nc < 96; i = i->onext) if (!i->destroyed) cand[nc++] = i;
        for (int k = 0; k < n && nc; k++) {
            Inst* t = cand[(rr++ * 7u) % (unsigned)nc];
            Inst* b = gm_create_instance(t->x, t->y, OBJ_objBullet, NULL, 1, 0);
            gm_set_direction(b, (gmreal)((rr * 67u) % 360u)); gm_set_speed(b, 16.0f);
            b->image_angle = b->direction;
            for (int j = 0; j < GM_NUM_VARS; j++) if (!strcmp(gm_var_names[j], "caliber")) { VSET(VSLOT(b, j), VR((gmreal)cal)); break; }
        }
    } else if (!strncmp(c, "volley:", 7)) {
        /* shotgun-like volley from the player: volley:N[:dir] = N bullets (speed 10..16, spread +-10) fired in direction dir (default: towards the nearest enemy) */
        int n = atoi(c + 7); const char* q2 = strchr(c + 7, ':'); float dir = q2 ? (float)atoi(q2 + 1) : -1000.0f;
        if (pl != &gm_dummy) {
            if (dir < -999.0f) { float bd = 1e30f; Inst* be = NULL;
                for (const int16_t* d = gm_obj_desc[OBJ_objEnemy]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed) {
                    float dx = i->x - pl->x, dy = i->y - pl->y, d2 = dx * dx + dy * dy; if (d2 < bd) { bd = d2; be = i; } }
                dir = be ? F_point_direction(pl->x, pl->y, be->x, be->y) : 0.0f; }
            static unsigned rr2 = 12345;
            for (int k = 0; k < n; k++) {
                rr2 = rr2 * 1103515245u + 12345u; float sp = (float)((rr2 >> 16) % 21) - 10.0f;
                rr2 = rr2 * 1103515245u + 12345u; float v = 10.0f + (float)((rr2 >> 16) % 7);
                Inst* b = gm_create_instance(pl->x + F_lengthdir_x(16.0f, dir), pl->y + F_lengthdir_y(16.0f, dir), OBJ_objBullet, NULL, 1, 0);
                gm_set_direction(b, dir + sp); gm_set_speed(b, v); b->image_angle = b->direction;
            }
        }
    } else if (!strncmp(c, "bullets:", 8)) {
        /* bullets:N:speed = keep N slow bullets alive around the player (sustained 30-40 live bullets for per-bullet cost measurements) */
        int n = atoi(c + 8); const char* q2 = strchr(c + 8, ':'); float sp = q2 ? (float)atof(q2 + 1) : 1.0f;
        int have = 0; for (const int16_t* d = gm_obj_desc[OBJ_objBullet]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed) have++;
        static unsigned rr3 = 777;
        if (pl != &gm_dummy) for (int k = have; k < n; k++) {
            rr3 = rr3 * 1103515245u + 12345u; float a = (float)((rr3 >> 8) % 360), r = 24.0f + (float)((rr3 >> 20) % 56);
            Inst* b = gm_create_instance(pl->x + F_lengthdir_x(r, a), pl->y + F_lengthdir_y(r, a), OBJ_objBullet, NULL, 1, 0);
            gm_set_direction(b, (float)((rr3 >> 4) % 360)); gm_set_speed(b, sp); b->image_angle = b->direction;
        }
    } else if (!strncmp(c, "god:", 4)) {
        sw_god = atoi(c + 4);        /* v2.5 AUDIT (test only): enemy bullets skip past the player -> sustained gunfight measurements */
    } else if (!strncmp(c, "v17:", 4)) {
        g_blood_v17 = atoi(c + 4);   /* A/B: v1.7 blood / corpse rules */
    } else if (!strncmp(c, "log", 3)) {
        plat_log("SWLOG f%d room %s player %s %.0f,%.0f\n", plat_frame_no(), gm_room >= 0 ? gm_room_names[gm_room] : "-",
                 pl != &gm_dummy ? gm_objects[pl->obj].name : "-", pl != &gm_dummy ? pl->x : 0, pl != &gm_dummy ? pl->y : 0);
    }
}

static void sweep_tick(void) {
    if (!sw_load()) return;
    static int state, line_off, entry_fr, expect = -1, last_room = -1, fired, line_T;
    static const char* cur;     /* start of the current line's command text */
    int fr = plat_frame_no();
    if (state == 0) { if (fr >= 40) { gm_room_goto(RM_rmMenu); state = 1; } return; }     /* via the menu (key setup) as HM_GOTO scripts do */
    if (state == 1) { if (fr >= 230) { state = 2; line_off = 0; expect = -1; } else return; }
    if (gm_room != last_room) {   /* entered a room */
        last_room = gm_room;
        if (gm_room == expect) { entry_fr = fr; fired = 0; }
    }
    if (sw_god) sw_god_tick();
    if (state == 2 && expect >= 0 && gm_room == expect) {
        int rel = fr - entry_fr; int k = 0;
        for (const char* p = cur; p && *p && *p != '\n'; k++) {
            while (*p == ' ') p++;
            if (*p != '@') break;
            int r0 = atoi(p + 1); const char* c = strchr(p, ':'); if (!c) break; c++;
            const char* e = c; while (*e && *e != ' ' && *e != '\n') e++;
            if (rel >= r0 && !(fired & (1 << k))) {
                fired |= 1 << k; char cb[96]; int n = (int)(e - c); if (n > 95) n = 95; memcpy(cb, c, (size_t)n); cb[n] = 0; sw_cmd(cb);
            }
            p = e;
        }
        if (rel >= line_T) { expect = -1; }
    }
    if (state == 2 && expect < 0) {    /* next line */
        for (;;) {
            if (line_off >= sw_n) { plat_log("SWEEP DONE f%d\n", fr); state = 3; gm_room_goto(RM_rmMenu); return; }
            const char* l = sw_buf + line_off; const char* nl = strchr(l, '\n'); int len = nl ? (int)(nl - l) : (int)strlen(l);
            line_off += len + 1;
            if (len == 0 || l[0] == '#') continue;
            char rn[64]; int k = 0; while (l[k] && l[k] != ' ' && l[k] != '\n' && k < 63) { rn[k] = l[k]; k++; } rn[k] = 0;
            int r = sw_find(rn); if (r < 0) { plat_log("SWEEP bad room %s\n", rn); continue; }
            const char* p = l + k; while (*p == ' ') p++;
            line_T = atoi(p); while (*p && *p != ' ' && *p != '\n') p++; while (*p == ' ') p++;
            cur = p; expect = r; entry_fr = fr; fired = 0; sw_god = 0;
            plat_log("SWEEP room %s T%d f%d\n", rn, line_T, fr);
            if (r == gm_room) last_room = -1; /* force re-detection on re-entry */
            { extern long gm_room_drop_stores(int keep); gm_room_drop_stores(-1); }   /* sweep jumps between rooms: stored room states are never reused (RAM) */
            gm_room_goto(r);
            break;
        }
    }
}
#endif

/* ------------------------------------------------------------------------------------------ governor */
/* LOAD GOVERNOR. Everything here is purely visual: none of these objects is read by game logic (checked in the GML:
   only their own events and objGoreSurface touch them; objBloodPool is only polled by corpse code for baking decisions).
   1. SETTLE-BAKE: gore / debris objects that came to rest but are not in objGoreSurface's bake list (objTinyShard, objDoorDebris,
      objBrokenBottle, objBrains, objBrains2, objGuts2, objSkinPiece2, objBrainChunk2, objBloodDrop2, objBloodSplat2: on PC they stay
      alive forever, drawing 2 quads per step) are baked into the floor composite and destroyed (what the original surfaces do for
      the listed types). At most GOV_BAKE_STEP bakes per step (soft-float blit ~0.3-1 ms each on the DSi).
   2. STATIC CAPS on the live count per group (oldest first = lowest serial): over the cap the oldest instance is baked into the floor
      (when its current frame is its final look: debris / shards / gore pieces / settled blood) else just removed (smoke, sparks,
      flying blood drops...). Caps are far above what normal play reaches; they only cut the bursts (a shotgun volley through
      4 windows = 96 shards + blood + smoke) that make single frames explode. No reactive / frame-time dependent behaviour:
      the result depends only on instance counts, so runs are reproducible. */
enum { GR_DEBRIS, GR_BLOOD, GR_POOL, GR_GORE, GR_PART, GR_FX, GR_DROP, GR_BODY, GR_POP, GR_N };
#ifndef GOV_CAP_DEBRIS
#define GOV_CAP_DEBRIS 20
#endif
#ifndef GOV_CAP_BLOOD
#define GOV_CAP_BLOOD 16
#endif
#ifndef GOV_CAP_POOL
#define GOV_CAP_POOL 8
#endif
#ifndef GOV_CAP_GORE
#define GOV_CAP_GORE 12
#endif
#ifndef GOV_CAP_PART
#define GOV_CAP_PART 8
#endif
#ifndef GOV_CAP_FX
#define GOV_CAP_FX 20
#endif
#ifndef GOV_CAP_DROP
#define GOV_CAP_DROP 12
#endif
#define GOV_BAKE_STEP 3
#define GOV_MAX_FIX 24         /* instances handled per group and step (the rest next step) */
/* QUALITY LEVELS (adaptive governor, see gm_gov_frame): q0 = no caps, no baking, no culling (original look); q1 = the caps below (default);
   q2 = half the caps, short effect life, instant corpse baking, 1 score popup, no glimmer; q3 = minimum: no decorative particles / smoke / drops,
   tiny debris/blood/gore budgets, HUD sub-screen refresh every 4th frame, zero draw-cull margin. Order: DEBRIS BLOOD POOL GORE PART FX DROP BODY POP */
#define BIG 100000
static const int k_capq[4][GR_N] = {
    { BIG, BIG, BIG, BIG, BIG, BIG, BIG, BIG, BIG },
    { GOV_CAP_DEBRIS, GOV_CAP_BLOOD, GOV_CAP_POOL, GOV_CAP_GORE, GOV_CAP_PART, GOV_CAP_FX, GOV_CAP_DROP, BIG, 3 },
    { GOV_CAP_DEBRIS / 2, GOV_CAP_BLOOD / 2, GOV_CAP_POOL / 2, GOV_CAP_GORE / 2, GOV_CAP_PART / 2, GOV_CAP_FX / 2, GOV_CAP_DROP / 2, BIG, 1 },
    { 8, 8, 4, 4, 0, 0, 0, BIG, 1 },
};
int gm_gov_q = 1;                 /* current quality level (read by plat_nds.c / gm_core.c for the q3 HUD / cull settings) */
#ifdef HM_GOV_Q
#define GOV_FIXED_Q HM_GOV_Q      /* sweep builds: fixed level, adaptive controller off */
#endif
/* flags: 1 = bake when over cap, 2 = settle-bake (not in objGoreSurface's list), 4 = current frame is not the final look -> remove unless done
   rest alpha / blend: applied on early bake to look like the settled instance (shards alpha 0.85, debris / shells light gray) */
typedef struct { const char* name; uint8_t grp, flags; float rest_alpha; int32_t rest_blend; } GovDef;
static const GovDef k_gov[] = {
    { "objShard", GR_DEBRIS, 1, 0.85f, -1 }, { "objTinyShard", GR_DEBRIS, 1 | 2, 0.85f, -1 }, { "objDebris", GR_DEBRIS, 1, 1.0f, 0xC0C0C0 },
    { "objShell", GR_DEBRIS, 1, 1.0f, 0xC0C0C0 }, { "objDoorDebris", GR_DEBRIS, 1 | 2, 1.0f, -1 }, { "objBrokenBottle", GR_DEBRIS, 1 | 2, 1.0f, -1 },
    { "objToyLego", GR_DEBRIS, 1 | 2, 1.0f, -1 }, { "objShirts", GR_DEBRIS, 1 | 2, 1.0f, -1 },
    { "objBloodSplat", GR_BLOOD, 1 | 4, 1.0f, -1 }, { "objBloodSplat2", GR_BLOOD, 1 | 2 | 4, 1.0f, -1 },
    { "objBloodPool", GR_POOL, 1 | 4, 1.0f, -1 },
    { "objBloodDrop2", GR_GORE, 1 | 2, 1.0f, -1 }, { "objBrains", GR_GORE, 1 | 2, 1.0f, -1 }, { "objBrains2", GR_GORE, 1 | 2, 1.0f, -1 },
    { "objBrainChunk2", GR_GORE, 1 | 2, 1.0f, -1 }, { "objGuts2", GR_GORE, 1 | 2, 1.0f, -1 }, { "objSkinPiece2", GR_GORE, 1 | 2, 1.0f, -1 },
    { "objBodyPart", GR_PART, 1, 1.0f, -1 }, { "objDeadBody", GR_BODY, 2, 1.0f, -1 }, { "objScore", GR_POP, 0, 1.0f, -1 },   /* kill/combo popups: 3 live at most (each costs ~0.8 ms of text draws on the DSi) */
    { "objBloodDrop", GR_DROP, 0, 1.0f, -1 },
    { "objBloodSmoke", GR_FX, 0, 1.0f, -1 }, { "objBloodSmoke2", GR_FX, 0, 1.0f, -1 }, { "objBloodSquirt", GR_FX, 0, 1.0f, -1 },
    { "objBloodHit", GR_FX, 0, 1.0f, -1 }, { "objBloodCut", GR_FX, 0, 1.0f, -1 }, { "objSmokeHit", GR_FX, 0, 1.0f, -1 },
    { "objBulletHit", GR_FX, 0, 1.0f, -1 }, { "objSpark1", GR_FX, 0, 1.0f, -1 }, { "objSpark2", GR_FX, 0, 1.0f, -1 },
    { "objFlameParticle", GR_FX, 0, 1.0f, -1 }, { "objSteam", GR_FX, 0, 1.0f, -1 },
};
#define GOV_N (int)(sizeof k_gov / sizeof k_gov[0])
static int16_t g_gov_obj[GOV_N];
static uint32_t g_gov_epoch = 0xFFFFFFFFu;

static int gov_done(Inst* i) { return R(gm_var_get(i, VAR_done)) > 0.5f; }
static void gov_bake(Inst* i, const GovDef* d) {
    float a = i->image_alpha; int32_t col = i->image_blend;
    if (d->rest_alpha < 1.0f && a > d->rest_alpha) a = d->rest_alpha;
    if (d->rest_blend >= 0 && !gov_done(i)) col = d->rest_blend;
    gm_bg_blit_frame(i->sprite_index, (int)floorf(i->image_index), i->x, i->y, i->image_xscale, i->image_yscale, i->image_angle, col, a);
}
/* settled test for the types objGoreSurface does not bake */
static int gov_settled(Inst* i, int o) {
    if (i->pad3 < 12) return 0;                       /* age in governor steps: created/initialised long enough ago */
    /* v1.9 ROOMS (blood): a corpse is only baked in its FINAL look: the original's own `done` (addToSurface), or - as the fallback that
       replaces objGoreSurface's wait=500 - after 300 steps (200 at q3) standing still with its blood already spilled (bled=1). The v1.7
       rule (stopped for 2 steps) froze death animations mid-play and cut the blood pool / squirts the corpse spawns while it plays. */
    if (o == OBJ_objDeadBody && g_blood_v17) return i->pad3 >= (gm_gov_q >= 2 ? 2 : 60) && i->speed == 0.0f;   /* A/B: the v1.7 behaviour */
    if (o == OBJ_objDeadBody) return gov_done(i) || (i->pad3 >= (gm_gov_q >= 3 ? 200 : 300) && i->speed == 0.0f && R(gm_var_get(i, VAR_bled)) > 0.5f);
    if (o == OBJ_objBloodSplat2) return i->image_index >= 2.0f || gov_done(i);
    if (o == OBJ_objBloodDrop2) return i->speed == 0.0f;
    if (o == OBJ_objBrains2 || o == OBJ_objGuts2 || o == OBJ_objSkinPiece2 || o == OBJ_objBrainChunk2) return i->speed == 0.0f && i->pad3 >= 24;
    if (o == OBJ_objToyLego || o == OBJ_objShirts) return i->pad3 >= 12;
    return gov_done(i);                               /* objTinyShard / objDoorDebris / objBrokenBottle / objBrains: addToSurface sets done=1 at rest */
}

/* v1.9 ROOMS (blood): a flying blood drop that the governor retires (age / off-screen / cap) becomes the splat it would have become on landing
   (objBloodDrop step: speed <= 0 -> objBloodSplat with the same scales); a body part becomes a decal (+ the pool it would have bled).
   Nothing that lies on the floor is ever deleted without being baked. Returns 1 when the instance was consumed. At most GOV_RETIRE_STEP per step
   (instance creation costs); the rest keep flying and are retired on a later step. */
#define GOV_RETIRE_STEP 6
static int g_retire_left;
static int gov_retire(Inst* i, const GovDef* d, int* bakes, int bake_step) {
    if (g_blood_v17) { gm_instance_destroy(i); gv_removed++; return 1; }
    if (i->obj == OBJ_objBloodDrop) {
        if (g_retire_left <= 0) return 0;
        g_retire_left--;
        Inst* sp = gm_create_instance(i->x, i->y, OBJ_objBloodSplat, NULL, 1, 0);
        if (sp && sp != &gm_dummy) { sp->image_xscale = i->image_xscale; sp->image_yscale = i->image_yscale; }
    } else if (i->obj == OBJ_objBodyPart) {
        if (*bakes >= bake_step || g_retire_left <= 0) return 0;
        g_retire_left--;
        gov_bake(i, d); (*bakes)++; gv_baked++;
        if (R(gm_var_get(i, VAR_bled)) < 0.5f) {
            Inst* pl = gm_create_instance(i->x, i->y, OBJ_objBloodPool, NULL, 1, 0);
            if (pl && pl != &gm_dummy) { pl->image_xscale = 0.5f; pl->image_yscale = 0.5f; }
        }
    }
    gm_instance_destroy(i); gv_removed++;
    return 1;
}

/* v1.5 SWEEP (user direction): non-interactive scenery decorations are baked ONCE into the floor composite and their live instance is
   destroyed (no per-frame draw op, no step). objWallShadow: no events but create (image_speed 0), not solid, no collision event, nothing
   in the GML reads it; 100+ per room = 4-5 ms of draw per frame on the DSi. They are drawn beneath actors instead of over them
   (their depth -9): a shadow that falls on a character is the only visible difference. */
static const char* const k_static_decor[] = { "objWallShadow", NULL };
static int16_t g_static_obj[4];
extern uint16_t* gm_bg_px;
/* v1.7: wall shadows are not needed (user request): destroyed without baking them into the floor (no blit cost on room entry, nothing drawn).
   Build with -DGOV_KEEP_SHADOWS to bake them as in v1.6. */
#ifndef GOV_KEEP_SHADOWS
#define GOV_KEEP_SHADOWS 0
#endif
static void gov_bake_static(void) {
    if (GOV_KEEP_SHADOWS && !gm_bg_px) return;
    for (int k = 0; k_static_decor[k]; k++) {
        int o = g_static_obj[k]; if (o < 0) continue;
        int n = 0;
        for (Inst* i = gm_obj_head[o]; i; i = i->onext) {
            if (i->destroyed || i->sprite_index < 0) continue;
            if (GOV_KEEP_SHADOWS) gm_bg_blit_frame(i->sprite_index, (int)floorf(i->image_index), i->x, i->y, i->image_xscale, i->image_yscale, i->image_angle, i->image_blend, i->image_alpha);
            gm_instance_destroy(i); n++;
        }
        if (n) { gv_static += n; gm_remove_destroyed(); }
    }
}

static void governor(void) {
    if (gm_room < 0 || gm_gov_q <= 0) return;
    const int q = gm_gov_q; const int bake_step = q >= 3 ? 6 : q == 2 ? 4 : GOV_BAKE_STEP;
    if (g_gov_epoch != gm_room_epoch) {   /* resolve names once; age counters restart with the instances */
        if (g_gov_epoch == 0xFFFFFFFFu) {
            for (int k = 0; k < GOV_N; k++) g_gov_obj[k] = (int16_t)obj_by_name(k_gov[k].name);
            for (int k = 0; k_static_decor[k]; k++) g_static_obj[k] = (int16_t)obj_by_name(k_static_decor[k]);
        }
        g_gov_epoch = gm_room_epoch;
    }
    gov_bake_static();
    /* off-camera (with margin) short-lived effects are removed, not simulated: nobody can see them and they never feed logic */
    float vcx = 0, vcy = 0, vrad = -1;
    if (GV_view_wview[0] > 16.0f && GV_view_hview[0] > 16.0f) {
        vcx = GV_view_xview[0] + GV_view_wview[0] * 0.5f; vcy = GV_view_yview[0] + GV_view_hview[0] * 0.5f;
        vrad = sqrtf(GV_view_wview[0] * GV_view_wview[0] + GV_view_hview[0] * GV_view_hview[0]) * 0.5f + 96.0f;
    }
    int offn = 0;
    if (q >= 2) {   /* no glimmer sparkles (objGlimmer: pure decoration, 100+ per mansion room) */
        static int16_t og = -2; if (og == -2) og = (int16_t)obj_by_name("objGlimmer");
        if (og >= 0) for (Inst* i = gm_obj_head[og]; i; i = i->onext) if (!i->destroyed) { gm_instance_destroy(i); gv_offcam++; }
    }
    static Inst* cand[GR_N][GOV_MAX_FIX + 160];
    int cnt[GR_N] = { 0 }, nc[GR_N] = { 0 }; int bakes = 0, destroyed = 0; g_retire_left = GOV_RETIRE_STEP;
    /* pass 1: walk the live cosmetic instances: age, settle-bake, group counts */
    for (int k = 0; k < GOV_N; k++) {
        int o = g_gov_obj[k]; if (o < 0) continue;
        const GovDef* d = &k_gov[k]; int g = d->grp;
        for (Inst* i = gm_obj_head[o]; i; i = i->onext) {
            if (i->destroyed) continue;
            if (i->pad3 < 65535) i->pad3++;
            if ((d->flags & 2) && bakes < bake_step && gov_settled(i, o)) {
                gov_bake(i, d); gm_instance_destroy(i); destroyed++; bakes++; gv_settled++; continue;
            }
            if (o == OBJ_objSteam && q >= 2 && i->pad3 > 16 && offn < 64) { gm_instance_destroy(i); destroyed++; offn++; gv_offcam++; continue; }
            if ((g == GR_FX || g == GR_PART || g == GR_DROP) && i->pad3 > (q >= 2 ? 40 : 90) && offn < 64) {   /* short effect life (drops / parts: kept as decals, see gov_retire) */
                if (g == GR_FX) { gm_instance_destroy(i); destroyed++; offn++; gv_offcam++; continue; }
                if (gov_retire(i, d, &bakes, bake_step)) { destroyed++; offn++; continue; }
            }
            /* casings / debris / blood at rest for a while are part of the floor: bake and drop the instance */
            /* v1.7 blood decals: splats and pools become floor decals as soon as they finished growing (age 12 governor steps = initialised) */
            if ((g == GR_DEBRIS || g == GR_BLOOD || g == GR_POOL) && bakes < bake_step && i->pad3 > (g != GR_DEBRIS && q >= 2 ? 12 : q >= 2 ? 60 : 150) && i->speed == 0.0f && (!(d->flags & 4) || gov_done(i))) {
                gov_bake(i, d); gm_instance_destroy(i); destroyed++; bakes++; gv_baked++; continue;
            }
            if (vrad > 0 && (g == GR_FX || g == GR_PART || g == GR_DROP) && offn < 64) {
                float dx = i->x - vcx, dy = i->y - vcy;
                if (dx * dx + dy * dy > vrad * vrad) {
                    if (g == GR_FX) { gm_instance_destroy(i); destroyed++; offn++; gv_offcam++; continue; }
                    if (gov_retire(i, d, &bakes, bake_step)) { destroyed++; offn++; continue; }
                }
            }
            cnt[g]++;
            if (nc[g] < (int)(sizeof cand[g] / sizeof cand[g][0])) cand[g][nc[g]++] = i;
        }
    }
    /* pass 2: static caps, oldest (lowest serial) first */
    for (int g = 0; g < GR_N; g++) {
        int excess = cnt[g] - k_capq[q][g];
        if (excess <= 0) continue;
        if (excess > GOV_MAX_FIX) excess = GOV_MAX_FIX;
        for (int e = 0; e < excess; e++) {
            int best = -1;
            for (int q = 0; q < nc[g]; q++) { Inst* c = cand[g][q]; if (c && (best < 0 || c->serial < cand[g][best]->serial)) best = q; }
            if (best < 0) break;
            Inst* i = cand[g][best]; cand[g][best] = NULL;
            const GovDef* d = NULL; for (int k = 0; k < GOV_N; k++) if (g_gov_obj[k] == i->obj) { d = &k_gov[k]; break; }
            if (d && (d->flags & 1) && bakes < bake_step && (!(d->flags & 4) || gov_done(i))) { gov_bake(i, d); bakes++; gv_baked++; }
            else if (!g_blood_v17 && (g == GR_BLOOD || g == GR_POOL || g == GR_GORE)) continue;   /* v1.9: blood / gore on the floor is never deleted: waits for a free bake slot */
            else if (!g_blood_v17 && (g == GR_DROP || g == GR_PART)) { if (gov_retire(i, d, &bakes, bake_step)) destroyed++; continue; }
            else gv_removed++;
            gm_instance_destroy(i); destroyed++;
        }
    }
    if (destroyed) gm_remove_destroyed();
}

/* ---- cheap versions of always-on decorative per-step effects (DS only; measured as the worst rooms of the sweep) ----
   objDanceFloor (151 tiles in the club basement: 21 ms of step + 12 ms of draw per drawn frame), objDiscoLights / objSequence12Light
   (a software surface redrawn every logic step) and objSpotlight. Gameplay variables are untouched; RNG calls of the draw events are kept. */
#if defined(__NDS__) && !defined(HM_NO_PERFGOV)
static GMEventFn ev_disco_step, ev_s12_step, ev_spot_step, ev_glim_step, ev_pool_step, ev_bottle_step;
extern int gm_draw_enabled;
__attribute__((unused)) static void df_step(Inst* self, Inst* other) {
    (void)other;
    gmreal h = R(gm_var_get(self, VAR_h)) + 1.0f, sd = R(gm_var_get(self, VAR_sdir)) + 1.0f;
    VSET(VSLOT(self, VAR_h), VR(h)); VSET(VSLOT(self, VAR_sdir), VR(sd));
    if (((gm_frame + (uint32_t)self->id) & 3u) == 0) {   /* colour cycle refreshed every 4th step (15 Hz): merge_color / lengthdir are soft-float heavy */
        self->image_blend = (int32_t)F_merge_color(F_merge_color(0xFFFF00, 0xFF00FF, 0.5f + F_lengthdir_x(0.5f, h * 7.0f)),
            F_merge_color(0xFFFFFF, 0x808080, 0.25f + F_lengthdir_x(0.25f, sd * 9.0f)), 0.25f + F_lengthdir_x(0.25f, sd * 0.2f));
    }
}
__attribute__((unused)) static void df_draw(Inst* self, Inst* other) {
    (void)other;
    gmreal idx = R(gm_var_get(self, VAR_index));
    if (idx < 3.5f) idx += 0.5f; else idx = 0.0f;
    VSET(VSLOT(self, VAR_index), VR(idx));
    (void)F_random(1.0f);   /* the original's random() in the additive light colour: keeps the RNG stream identical */
    if (!GM_DRAWING()) return;
    int ii = (int)floorf(self->image_index);
    F_draw_sprite_ext((gmreal)self->sprite_index, (gmreal)ii, self->x, self->y, self->image_xscale, self->image_yscale, self->image_angle, (gmreal)self->image_blend, self->image_alpha);
    F_draw_sprite_ext((gmreal)SPR_sprDanceFloorFrame, (gmreal)ii, self->x, self->y, self->image_xscale, self->image_yscale, self->image_angle,
                      F_merge_color((gmreal)self->image_blend, 0xFFFFFF, 0.75f), self->image_alpha);
    /* the additive floor-light sprite is dropped (the DS additive pass is the most expensive part of this effect) */
}
static void disco_step(Inst* self, Inst* other) {
    /* v1.9 ROOMS: the view-sized surface (triangle raster + texture re-upload + subtractive draw) is redrawn every 2nd drawn frame only;
       the beams' angle (objDiscoLight dir += 4 per redraw) still advances on the skipped frames, the strobe flag follows the same rule */
    static uint32_t df_cnt;
    if (gm_draw_enabled && (++df_cnt & 1u)) { ev_disco_step(self, other); return; }   /* surface only redrawn for drawn frames */
    if (gm_draw_enabled) {
        static int16_t odl = -2; if (odl == -2) odl = (int16_t)obj_by_name("objDiscoLight");
        if (odl >= 0) for (Inst* l = gm_obj_head[odl]; l; l = l->onext) if (!l->destroyed) VSET(VSLOT(l, VAR_dir), VR(R(gm_var_get(l, VAR_dir)) + 4.0f));
    }
    gmreal on = R(gm_var_get(self, VAR_strobeon));
    VSET(&G[GVAR_strobe], VR(on != 0.0f ? (R(G[GVAR_strobe]) != 0.0f ? 0.0f : 1.0f) : 1.0f));
}
static void s12_step(Inst* self, Inst* other) { if (gm_draw_enabled) ev_s12_step(self, other); }
static void spot_step(Inst* self, Inst* other) { if (((gm_frame + (uint32_t)self->id) % 3u) == 0) ev_spot_step(self, other); }
/* objGlimmer (105 per mansion hall, step = view-dependent image_index/angle, nothing else): recomputed every 2nd step, phase counter still advances
   every step. objPoolChair / objFloatingBottle (non-solid drifting pool decor): rotation every step, wall probes (place_free x2) every 3rd step. */
static void glim_step(Inst* self, Inst* other) {
    if (((gm_frame + (uint32_t)self->id) & 1u) == 0) ev_glim_step(self, other);
    else { Value* p = VSLOT(self, 182); VSET(p, VR(R(*p) + 0.05f)); }   /* slot 182 = the glimmer phase (gen/gm_code16.c E_objGlimmer_3_0) */
}
static void drift_step(Inst* self, Inst* other, GMEventFn ev) {
    if (((gm_frame + (uint32_t)self->id) % 3u) == 0) ev(self, other);
    else self->image_angle = self->image_angle - fabsf(self->hspeed);
}
/* objScore (kill / combo popup): the draw event issued 11 draw_text_transformed per popup per frame (8 outline + 3 fill) = 12-17 ms per drawn frame
   in a firefight. Same state updates, one black drop shadow + the 2 fill draws (3 text draws). */
static void score_draw(Inst* self, Inst* other) {
    if (self->visible != 1) return;
    gmreal a4 = R(VGET(self, 4)), sc = R(VGET(self, 189));
    VSET(VSLOT(self, 5), VR(F_merge_color(F_merge_color(16776960.0f, 16711935.0f, (0.5f + F_lengthdir_x(0.5f, a4 * 2.32f))), 16777215.0f, (0.5f + F_lengthdir_x(0.5f, a4 * 3.0f)))));
    VSET(VSLOT(self, 6), VR(F_merge_color(128.0f, F_merge_color(16776960.0f, 16711935.0f, (0.5f + F_lengthdir_x(0.5f, a4 * 2.32f))), (0.75f + F_lengthdir_x(0.25f, a4 * 3.0f)))));
    if (GM_DRAWING()) {
        gmreal ax = F_lengthdir_x(1.0f, a4 * 4.0f), ay = F_lengthdir_y(1.0f, a4 * 4.0f), bx = F_lengthdir_x(1.0f, a4 * 4.0f - 180.0f), by = F_lengthdir_y(1.0f, a4 * 4.0f - 180.0f);
        F_draw_set_color(0.0f);
        B_draw_set_font(self, other, 1, (Value[]){VR(16.0f)}); B_draw_set_halign(self, other, 1, (Value[]){VR(1.0f)}); B_draw_set_valign(self, other, 1, (Value[]){VR(1.0f)});
        B_draw_text_transformed(self, other, 6, (Value[]){VR(self->x + ax + 1.0f), VR(self->y + ay + 1.0f), VGET(self, 1), VR(sc), VR(sc), VR(self->image_angle)});   /* one black drop shadow instead of the 8-way outline */
        F_draw_set_color(R(VGET(self, 6)));
        B_draw_text_transformed(self, other, 6, (Value[]){VR(self->x + ax), VR(self->y + ay), VGET(self, 1), VR(sc), VR(sc), VR(self->image_angle)});
        F_draw_set_color(R(VGET(self, 5)));
        B_draw_text_transformed(self, other, 6, (Value[]){VR(self->x + bx), VR(self->y + by), VGET(self, 1), VR(sc), VR(sc), VR(self->image_angle)});
    }
    if (R(VGET(self, 169)) == 1.0f) {
        if (sc > 0.0f) VSET(VSLOT(self, 189), VR(sc - 0.1f)); else gm_instance_destroy(self);
        gm_set_vspeed(self, self->vspeed + 0.2f);
    }
    if (R(VGET(self, 169)) == 0.0f) {
        if (R(VGET(self, 189)) < 0.9f) VSET(VSLOT(self, 189), VR(R(VGET(self, 189)) + 0.006125f)); else VSET(VSLOT(self, 169), VR(1.0f));
    }
    VSET(VSLOT(self, 4), VR(a4 + 4.0f));
}
static void pool_step(Inst* self, Inst* other) { drift_step(self, other, ev_pool_step); }
static void bottle_step(Inst* self, Inst* other) { drift_step(self, other, ev_bottle_step); }
/* v2.7 (Overdose): objWallSoftV / objWallSoftH draw a 0.5-alpha drop shadow + wall sprite (38 quads in rmApartment2Upstairs).
   At q >= 2 skip the translucent shadow and draw only the crisp opaque wall sprite. */
static void wallsoft_draw(Inst* self, Inst* other) {
    (void)other;
    if (!GM_DRAWING()) return;
    if (gm_gov_q < 2) {
        float sx = (self->obj == OBJ_objWallSoftV) ? 3.0f : 0.0f;
        float sy = (self->obj == OBJ_objWallSoftH) ? 3.0f : 0.0f;
        F_draw_sprite_ext((gmreal)self->sprite_index, self->image_index, self->x + sx, self->y + sy, self->image_xscale, self->image_yscale, self->image_angle, 0.0f, 0.5f);
    }
    F_draw_sprite_ext((gmreal)self->sprite_index, self->image_index, self->x, self->y, self->image_xscale, self->image_yscale, self->image_angle, (gmreal)self->image_blend, self->image_alpha);
}
static void metaldet_draw(Inst* self, Inst* other) {
    (void)other;
    if (REQ(R(VGET(self, 27)), 1.0f)) { self->sprite_index = 1329; self->image_speed = 0.25f; }
    else { self->sprite_index = 1328; self->image_speed = 0.0f; }
    if (!GM_DRAWING()) return;
    if (gm_gov_q < 2)
        F_draw_sprite_ext((gmreal)self->sprite_index, self->image_index, self->x + 2.0f, self->y + 3.0f, self->image_xscale, self->image_yscale, self->image_angle, 0.0f, 0.5f);
    F_draw_sprite_ext((gmreal)self->sprite_index, self->image_index, self->x, self->y, self->image_xscale, self->image_yscale, self->image_angle, (gmreal)self->image_blend, self->image_alpha);
}
#endif

/* v2.7: untextured line bullets (objBullet / objEBullet) - zero texture VRAM, zero palette VRAM, zero soft-float step flicker! */
static void bullet_step_fast(Inst* self, Inst* other) { (void)self; (void)other; }
static void bullet_draw_line(Inst* self, Inst* other) {
    (void)other;
    if (!GM_DRAWING()) return;
    /* v2.8: zero-sqrtf, zero-division LUT tracer quad (replaces 2x sqrtf + 4 float divs per bullet) */
    extern void gm_sincos_deg_fx(float deg, int32_t* sn, int32_t* cs);
    float ang = (self->speed > 0.01f || self->speed < -0.01f) ? self->direction : self->image_angle;
    int32_t sn, cs; gm_sincos_deg_fx(ang, &sn, &cs);
    float ux = (float)cs * (1.0f / 65536.0f);
    float uy = -(float)sn * (1.0f / 65536.0f);
    float x1 = self->x - ux * 12.0f, y1 = self->y - uy * 12.0f;
    float x2 = self->x + ux * 2.5f,  y2 = self->y + uy * 2.5f;
    float nx = -uy * 0.9f, ny = ux * 0.9f;
    float xy[8] = { x1 + nx, y1 + ny, x2 + nx, y2 + ny, x2 - nx, y2 - ny, x1 - nx, y1 - ny };
    int32_t tail_col = (self->obj == OBJ_objEBullet) ? 0x3058FF : 0x00B8FF;
    int32_t head_col = 0xD8FFFF;
    int32_t cols[4] = { tail_col, head_col, head_col, tail_col };
    gm_draw_quad_color(xy, cols, 1.0f);
}

void gm_gov_init(void) {
    if (!g_cls_ok) cls_build();
#if defined(__NDS__) && !defined(HM_NO_PERFGOV)
#ifdef HM_DF_OLD
    gm_set_event_override(OBJ_objDanceFloor, 3, 0, df_step);
    gm_set_event_override(OBJ_objDanceFloor, 8, 0, df_draw);
#else
    { extern void gm_rooms_init(void); gm_rooms_init(); }   /* v1.9 ROOMS: aggregate dance floor (runtime/gm_perf_rooms.c) */
#endif
    ev_disco_step = gm_event_fn(OBJ_objDiscoLights, 3, 0); if (ev_disco_step) gm_set_event_override(OBJ_objDiscoLights, 3, 0, disco_step);
    ev_s12_step = gm_event_fn(OBJ_objSequence12Light, 3, 0); if (ev_s12_step) gm_set_event_override(OBJ_objSequence12Light, 3, 0, s12_step);
    gm_set_event_override(OBJ_objScore, 8, 0, score_draw);   /* slots 4/5/6/169/189 + string slot 1: gen/gm_code05.c E_objScore_8_0 */
    ev_glim_step = gm_event_fn(OBJ_objGlimmer, 3, 0); if (ev_glim_step) gm_set_event_override(OBJ_objGlimmer, 3, 0, glim_step);
    ev_pool_step = gm_event_fn(OBJ_objPoolChair, 3, 0); if (ev_pool_step) gm_set_event_override(OBJ_objPoolChair, 3, 0, pool_step);
    ev_bottle_step = gm_event_fn(OBJ_objFloatingBottle, 3, 0); if (ev_bottle_step) gm_set_event_override(OBJ_objFloatingBottle, 3, 0, bottle_step);
    ev_spot_step = gm_event_fn(OBJ_objSpotlight, 3, 0); if (ev_spot_step) gm_set_event_override(OBJ_objSpotlight, 3, 0, spot_step);
    gm_set_event_override(OBJ_objWallSoftV, 8, 0, wallsoft_draw);
    gm_set_event_override(OBJ_objWallSoftH, 8, 0, wallsoft_draw);
#ifdef OBJ_objMetalDetector
    gm_set_event_override(OBJ_objMetalDetector, 8, 0, metaldet_draw);
#endif
#endif
    /* v2.7: line bullets enabled on both DS and PC harness */
    gm_set_event_override(OBJ_objBullet, 3, 0, bullet_step_fast);
    gm_set_event_override(OBJ_objEBullet, 3, 0, bullet_step_fast);
    gm_set_event_override(OBJ_objBullet, 8, 0, bullet_draw_line);
    gm_set_event_override(OBJ_objEBullet, 8, 0, bullet_draw_line);
#if defined(HM_SWEEP) || defined(HM_FPS30)
    { extern int gm_fps30_forced; gm_fps30_forced = 1; }   /* sweep numbers are 30 fps frames (RENDER's dynamic 60 fps would change C / fps) */
#endif
}

/* ---------------------------------------------------------------------------------------- adaptive quality controller
   gm_gov_frame is called once per drawn frame by plat_frame_wait with the vblanks the frame needed (30 fps target: 2), the estimated
   scanlines of the drawn step (budget 526 lines per 30 fps frame, 263 in 60 fps mode) and the dynamic-60 state.
   Up: >= 6 of the last 60 drawn frames (~2 s) took > 2 vblanks (steady), or >= 2 of the last 8 in the first 90 frames of a room (fast, < 1 s),
   with a hold-off after each change. Down (slowly): 300 consecutive frames without an overrun and < 75 % of the line budget (>25 % spare),
   to q0 only after 900. q restarts at 1 on every room entry. */
__attribute__((weak)) void gm_sleep_set_level(int q) { (void)q; }   /* LOGIC's gm_perf_sleep.c provides the real one */
/* v1.7: stability over looks (user request: always a steady 30 fps). The quality floor is q2 (halved cosmetic caps, short effects,
   corpses/debris baked early) and every room starts there. Build with -DGOV_QMIN=1 (or 0) for the v1.6 behaviour. */
#ifndef GOV_QMIN
#define GOV_QMIN 2
#endif
static void gov_set_q(int nq, const char* why, int took, int est) {
    int qmin = gm_is_lowmem() ? 3 : GOV_QMIN;
    if (nq < qmin) nq = qmin; if (nq > 3) nq = 3;
    if (nq == gm_gov_q) return;
    gm_gov_q = nq; gm_sleep_set_level(nq);
#if defined(HM_PERFLOG) || !defined(__NDS__)
    plat_log("GQ f%u r%d q%d %s took%d est%d\n", (unsigned)gm_frame, gm_room, nq, why, took, est);
#endif
    (void)why; (void)took; (void)est;
}
void gm_gov_frame(int took, int est, int fps60) {
#if defined(GOV_FIXED_Q)
    (void)took; (void)est; (void)fps60;
    if (gm_gov_q != GOV_FIXED_Q) { gm_gov_q = GOV_FIXED_Q; gm_sleep_set_level(gm_gov_q); }
#elif !defined(HM_NO_PERFGOV)
    static uint64_t hist; static uint32_t ep = 0xFFFFFFFFu; static int room_age, since, slack_run;
    if (ep != gm_room_epoch) { ep = gm_room_epoch; room_age = 0; hist = 0; since = 0; slack_run = 0; gov_set_q(GOV_QMIN > 1 ? GOV_QMIN : 1, "room", took, est); }
    room_age++; since++;
    int target_vbl = fps60 ? 1 : 2;
    int budget = fps60 ? 263 : 526;
    int over = took > target_vbl || est * 100 > budget * 88;       /* v2.6: 60 FPS aware overrun & 88% line-budget headroom */
    int slack = !over && est * 100 < budget * 75;
    hist = (hist << 1) | (uint64_t)over;
    slack_run = slack ? slack_run + 1 : 0;
    int fast = room_age < 90;
    int pc = __builtin_popcountll(hist & (fast ? 0xFFull : 0xFFFFFFFFFFFFFFFull));
    if (over && gm_gov_q < 3 && pc >= (fast ? 2 : 4) && since >= (fast ? 15 : 30)) { gov_set_q(gm_gov_q + 1, "up", took, est); hist = 0; since = 0; slack_run = 0; return; }
    if (slack_run >= 300 && since >= 300 && gm_gov_q > GOV_QMIN && gm_gov_q > 1) { gov_set_q(gm_gov_q - 1, "down", took, est); since = 0; slack_run = 0; }
    else if (GOV_QMIN < 1 && slack_run >= 900 && since >= 900 && gm_gov_q == 1) { gov_set_q(0, "down", took, est); since = 0; slack_run = 0; }
#else
    (void)took; (void)est; (void)fps60;
#endif
}

void gm_gov_step(void) {
    if (!g_cls_ok) cls_build();
#ifdef GOV_SWEEP
    sweep_tick();
#endif
#ifndef HM_NO_PERFGOV
    governor();
#endif
#ifdef GOV_CENSUS
    if ((gm_frame % 120) == 60) census();
#endif
}
