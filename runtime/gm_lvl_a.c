/* gm_lvl_a.c - LEVELS-A agent (v0.7): chapters 2-7 (Overdose .. Neighbors).
   - PC harness autopilot (HM_AUTO) used to walk the story chain room by room.
   - level-specific DS fixes (see lvla_* hooks). */
#include "gm_draw.h"
#include <string.h>
#include <stdlib.h>

#if !defined(__NDS__) || defined(HM_LVLA_TEST)
#include <stdio.h>
#include <time.h>
/* HM_AUTO="room@rel:cmd[,room@rel:cmd...]": cmd runs `rel` frames after every (re)entry of `room` (* = any room, room#N = only its N-th entry,
   T@n = absolute logic step n).
   cmds: goto:room | spawn:obj:x:y | destroy:obj | iset:obj:var:v | kill | tp:x:y | mouse:sx:sy (screen px) | l (tap L / mb2) | a (tap DS A) | enter | click | esc | gset:name:v | log | key:K:v
   HM_AUTOA=N: tap A every N frames while a phone conversation / dialogue exists. */
#if defined(__NDS__) && defined(HM_LVLA_TEST)
#if defined(__has_include)
#if __has_include("lvla_auto.h")
#include "lvla_auto.h"   /* #define HM_LVLA_AUTO "..." (test build include dir) */
#endif
#else
#include "lvla_auto.h"
#endif
#endif
#ifdef __NDS__   /* melonDS test ROMs (-DHM_LVLA_TEST, lvla_auto.h): injected input is OR-ed in by plat_poll_input -> lvla_inject */
extern int gm_btn_accept;
static uint8_t lk[256], lmb[4], lacc; static float lmx = -1, lmy;
static void plat_pc_key(int code, int v) { lk[code & 255] = (uint8_t)v; }
static void plat_pc_mb(int b, int v) { lmb[b & 3] = (uint8_t)v; }
static void plat_pc_mouse(float x, float y) { lmx = x; lmy = y; }
void lvla_inject(InputState* in) {
    for (int k = 0; k < 256; k++) if (lk[k]) in->key[k] = 1;
    for (int b = 0; b < 4; b++) if (lmb[b]) in->mb[b] = 1;
    if (lmx >= 0) { in->mouse_dx = lmx; in->mouse_dy = lmy; }
    if (lacc) gm_btn_accept = 1;
}
#define getenv(k) lvla_env(k)
static const char* lvla_env(const char* k) {
#ifdef HM_TESTENV   /* v2.5 AUDIT: test ROMs may also take HM_AUTO / HM_AUTOA from nitro:/testenv.txt (one ROM, many chains) */
    { extern const char* gm_testenv(const char* k); const char* v = gm_testenv(k); if (v) return v; }
#endif
#ifdef HM_LVLA_AUTO
    if (!strcmp(k, "HM_AUTO")) return HM_LVLA_AUTO;
#endif
#ifdef HM_LVLA_AUTOA
    if (!strcmp(k, "HM_AUTOA")) return HM_LVLA_AUTOA;
#endif
    (void)k; return NULL;
}
#else
extern void plat_pc_key(int code, int v);
extern void plat_pc_mb(int b, int v);
extern void plat_pc_mouse(float x, float y);
#endif
extern int plat_frame_no(void);
extern int gm_btn_accept;
static int taps[8];   /* frames left for: 0 mb2, 1 A, 2 enter, 3 mb1, 4 esc */
static void tap(int k) { taps[k] = 4; }
void lvla_autopilot(void) {
    static const char* g = (const char*)1; if (g == (const char*)1) g = getenv("HM_AUTO");
    static int autoa = -1; if (autoa < 0) { const char* e = getenv("HM_AUTOA"); autoa = e ? atoi(e) : 0; }
    static int last_room = -1, entered = 0, nent[GM_NUM_ROOMS];
    if (gm_room != last_room) { last_room = gm_room; entered = (int)gm_frame; if (gm_room >= 0) nent[gm_room]++; }
    int rel = (int)gm_frame - entered;   /* logic steps since entering the room */
#ifndef __NDS__
    {   /* HM_STEPMS=n: log logic steps (incl. room loads) slower than n ms (PC wall clock) */
        static int lim = -1; static struct timespec tp0; if (lim < 0) { const char* e = getenv("HM_STEPMS"); lim = e ? atoi(e) : 0; }
        if (lim > 0) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
            double ms = (t.tv_sec - tp0.tv_sec) * 1e3 + (t.tv_nsec - tp0.tv_nsec) / 1e6; tp0 = t;
            if (ms > lim && ms < 1e6) plat_log("SLOWSTEP %.1fms room %s rel %d\n", ms, gm_room >= 0 ? gm_room_names[gm_room] : "-", rel); }
    }
#endif
    for (int k = 0; k < 5; k++) if (taps[k] > 0) {
        taps[k]--; int v = taps[k] > 0;
        if (k == 0) plat_pc_mb(2, v); else if (k == 1) {
            gm_btn_accept = v;
#ifdef __NDS__
            lacc = (uint8_t)v;
#endif
        } else if (k == 2) plat_pc_key(13, v);
        else if (k == 3) plat_pc_mb(1, v); else if (k == 4) plat_pc_key(27, v);
    }
    if (autoa > 0 && rel % autoa == 0 && gm_room >= 0 &&
        (gm_first(OBJ_objPhoneConversation) != &gm_dummy)) tap(1);
    for (const char* p = g; p && *p; ) {
        char rn[64]; int k = 0; while (*p && *p != '@' && k < 63) rn[k++] = *p++; rn[k] = 0;
        if (*p != '@') break; p++;
        int want = 0; char* hs = strchr(rn, '#'); if (hs) { *hs = 0; want = atoi(hs + 1); }
        int f = atoi(p); const char* c = strchr(p, ':'); if (!c) break; c++;
        const char* nx = strchr(c, ',');
        int absf = !strcmp(rn, "T");   /* T@frame: absolute logic step */
        if (absf ? (f == (int)gm_frame && gm_room >= 0) : f == rel && gm_room >= 0 && (!strcmp(rn, "*") || !strcmp(rn, gm_room_names[gm_room])) && (!want || nent[gm_room] == want)) {
            Inst* pl = gm_first(OBJ_objPlayer);
            if (!strncmp(c, "kill", 4)) {
                static const int ko[] = { OBJ_objEnemy, OBJ_objKnockedOut, OBJ_objECrawl, OBJ_objMiscEnemy, OBJ_objESubwayStatic, OBJ_objEHideM16, OBJ_objHobo, -1 };
                for (int q = 0; ko[q] >= 0; q++) for (const int16_t* d = gm_obj_desc[ko[q]]; *d >= 0; d++)
                    for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed) gm_instance_destroy(i);
            } else if (!strncmp(c, "tp:", 3)) {
                float x = (float)atof(c + 3); const char* c2 = strchr(c + 3, ':'); float y = c2 ? (float)atof(c2 + 1) : 0;
                if (pl != &gm_dummy) { pl->x = x; pl->y = y; }
            } else if (c[0] == 'l' && (c[1] == ',' || !c[1])) tap(0);
            else if (c[0] == 'a' && (c[1] == ',' || !c[1])) tap(1);
            else if (!strncmp(c, "enter", 5)) tap(2);
            else if (!strncmp(c, "click", 5)) tap(3);
            else if (!strncmp(c, "esc", 3)) tap(4);
            else if (!strncmp(c, "mouse:", 6)) { const char* c2 = strchr(c + 6, ':'); plat_pc_mouse((float)atof(c + 6), c2 ? (float)atof(c2 + 1) : 96); }
            else if (!strncmp(c, "key:", 4)) { plat_pc_key(c[4] == '#' ? atoi(c + 5) : (unsigned char)c[4], atoi(strchr(c + 4, ':') + 1)); }
            else if (!strncmp(c, "gset:", 5)) {
                char nm[64]; int q = 0; const char* s = c + 5; while (*s && *s != ':' && q < 63) nm[q++] = *s++; nm[q] = 0;
                for (int gi = 0; gi < GM_NUM_GVARS; gi++) if (!strcmp(gm_gvar_names[gi], nm)) { VSET(&G[gi], VR((gmreal)atof(*s ? s + 1 : "0"))); break; }
            } else if (!strncmp(c, "goto:", 5)) {      /* goto:roomName */
                char rn2[64]; int q = 0; const char* s = c + 5; while (*s && *s != ',' && q < 63) rn2[q++] = *s++; rn2[q] = 0;
                for (int k2 = 0; k2 < GM_NUM_ROOMS; k2++) if (!strcmp(gm_room_names[k2], rn2)) gm_room_goto(k2);
            } else if (!strncmp(c, "spawn:", 6)) {     /* spawn:objName:x:y (e.g. a player in an upstairs room) */
                char on[64]; int q = 0; const char* s = c + 6; while (*s && *s != ':' && q < 63) on[q++] = *s++; on[q] = 0;
                float x = *s ? (float)atof(s + 1) : 0; const char* s2 = *s ? strchr(s + 1, ':') : NULL; float y = s2 ? (float)atof(s2 + 1) : 0;
                for (int o = 0; o < GM_NUM_OBJECTS; o++) if (!strcmp(gm_objects[o].name, on)) { gm_create_instance(x, y, o, NULL, 1, 0); break; }
            } else if (!strncmp(c, "drop", 4)) {       /* drop every stored room (as the score screen does) */
                extern long gm_room_drop_stores(int keep); gm_room_drop_stores(gm_room);
            } else if (!strncmp(c, "destroy:", 8)) {   /* destroy:objName (with descendants) */
                char on[64]; int q = 0; const char* s = c + 8; while (*s && *s != ',' && q < 63) on[q++] = *s++; on[q] = 0;
                for (int o = 0; o < GM_NUM_OBJECTS; o++) if (!strcmp(gm_objects[o].name, on))
                    for (const int16_t* d = gm_obj_desc[o]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed) gm_instance_destroy(i);
            } else if (!strncmp(c, "iset:", 5)) {     /* iset:obj:var:value  (value = number or sprite name) */
                char on[64], vn[64], vv[64]; int q = 0; const char* s = c + 5;
                while (*s && *s != ':' && q < 63) on[q++] = *s++; on[q] = 0; if (*s) s++;
                q = 0; while (*s && *s != ':' && q < 63) vn[q++] = *s++; vn[q] = 0; if (*s) s++;
                q = 0; while (*s && *s != ',' && q < 63) vv[q++] = *s++; vv[q] = 0;
                gmreal val = (gmreal)atof(vv);
                if (vv[0] == 's' && vv[1] == 'p' && vv[2] == 'r') for (int k2 = 0; k2 < GM_NUM_SPRITES; k2++) if (!strcmp(gm_sprite_names[k2], vv)) val = k2;
                for (int o = 0; o < GM_NUM_OBJECTS; o++) if (!strcmp(gm_objects[o].name, on))
                    for (const int16_t* d = gm_obj_desc[o]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext)
                        for (int j = 0; j < GM_NUM_VARS; j++) if (!strcmp(gm_var_names[j], vn)) { VSET(VSLOT(i, j), VR(val)); break; }
                if (!strcmp(vn, "sprite_index")) for (int o = 0; o < GM_NUM_OBJECTS; o++) if (!strcmp(gm_objects[o].name, on))
                    for (const int16_t* d = gm_obj_desc[o]; *d >= 0; d++) for (Inst* i = gm_obj_head[*d]; i; i = i->onext) { i->sprite_index = (int)val; i->image_index = 0; }
            } else if (!strncmp(c, "log", 3)) {
                plat_log("AUTOLOG f%d room %s rel %d player %s %.1f,%.1f\n", plat_frame_no(), gm_room_names[gm_room], rel,
                         pl != &gm_dummy ? gm_objects[pl->obj].name : "-", pl->x, pl->y);
            }
        }
        p = nx ? nx + 1 : NULL;
    }
}
#endif

/* ---------------------------------------------------------------- RAM: drop finished rooms' stored instances
   Called by gm_do_room_change before entering room r: the score screen (level finished), the chapter title (story
   scene finished, level not started yet), the drive / part title between scenes. Nothing in the story goes back to a
   room stored before these points (chapter select re-enters levels fresh after game_restart). */
int lvla_drop_stores_on_enter(int r) {
    return r == RM_rmScore || r == RM_rmChapter || r == RM_rmInterlude || r == RM_rmPart
#ifdef RM_rmMCChapter
        || r == RM_rmMCChapter
#endif
        ;
}
