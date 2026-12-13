/* gm_lvl_c.c - v0.7 LEVELS-C: native fixes for chapter 14 .. end of the game (Vengeance, Showdown, the
   ending/credits, the Biker campaign, the janitors' secret and rmBikeEnding). Registered from gm_native_init(). */
#include "gm_rt.h"
#include "gm_draw.h"
#include <string.h>

extern void gm_set_event_override(int obj, int type, int num, GMEventFn fn);
extern int gm_hud_mode, gm_cur_world, gm_btn_accept;
extern int plat_display_h(void);
extern const char* const gm_background_names[];
extern void gm_draw_bg_part(int bg, float left, float top, float w, float h, float x, float y, float xs, float ys, int32_t col, float alpha);

/* view_current (gm_builtins.c BG_view_current). The runtime draws only view 0; rooms that use a second view
   draw it natively here. */
int gm_view_current;

/* ---------------------------------------------------------------- rmBikeEnding
   The original splits the window in two views: view 0 (480x139) = the Biker riding off, view 1 (y 140..271) =
   the scrolling end credits; objBikeEnding's draw event checks view_current. On the DS: view 0 on the top
   screen, view 1 (the credits text) on the bottom screen (routed like the HUD). */
static GMEventFn bike_draw_orig;
static void bike_draw(Inst* self, Inst* other) {
    gm_view_current = 0;
    bike_draw_orig(self, other);
    if (!gm_view_enabled || !(GV_view_visible[1] > 0.5f) || self->destroyed) return;
    int hm = gm_hud_mode;
    gm_hud_mode = 1;                      /* screen-space ops -> bottom screen list */
    gm_set_projection(GV_view_xview[1], GV_view_yview[1], GV_view_wview[1], GV_view_hview[1], 0);
    gm_cur_world = 0;
    gm_view_current = 1;
    bike_draw_orig(self, other);
    gm_view_current = 0;
    gm_hud_mode = hm;
    gm_view_projection(0);
}

/* The room's two visible backgrounds (tlRoadEnd2 asphalt + tlRoadEnd grass edge / lane marks, htiled,
   hspeed -21) are not handled by the runtime (no other room uses a room background): drawn here in
   objBikeEnding's pre-draw (before every instance, view 0 only), scrolled by the logic step counter. */
static int bike_bg[2] = { -1, -1 };
static void bike_predraw(Inst* self, Inst* other) {
    (void)self; (void)other;
    if (bike_bg[0] < 0) return;
    gm_view_projection(0);
    float off = (float)((gm_frame * 21u) % 200u);
    for (int k = 0; k < 2; k++)
        for (float x = -off; x < 480.0f + 200.0f; x += 200.0f)
            if (bike_bg[k] >= 0) gm_draw_bg_part(bike_bg[k], 0, 0, 200, 140, x, 0, 1, 1, 0xFFFFFF, 1.0f);
}

/* ---------------------------------------------------------------- rmHideout final dialogues
   objFinalDialogue (the janitors' Q&A, bottom screen): the PC picks a question by the mouse Y band
   (draw event: mousey = display_mouse_get_y()*256/display_h, bands 197.5..215.5 / 215.5..233.5) and confirms with
   a left click. On the DS the cursor is relative (stylus), so: D-pad up/down highlights a question (we park the
   cursor in its band: the GML draw event computes select from it, the cursor sprite shows next to the line),
   A or R confirms; moving the stylus switches back to the cursor. objFinalDialogue / objFinalDialogue2 (secret
   ending, linear): A advances like a click (R = click already). */
#if defined(OBJ_objFinalDialogue) && defined(VAR_question)
static GMEventFn fd_step_orig[2];
static void fd_step_common(Inst* self, int k) {
    static int prev_a, dsmode = 1, dsq = 0; static float last_raw = -1;
    int a = gm_btn_accept, apress = a && !prev_a; prev_a = a;
    float raw = gm_in.mouse_dy;
    if (last_raw >= 0 && (raw > last_raw + 0.5f || raw < last_raw - 0.5f)) dsmode = 0;   /* stylus moved */
    last_raw = raw;
    {   /* v0.8 bugfix: each new question starts with question 1 highlighted (D-pad mode) */
        static int prev_q; int q = k == 0 && R(gm_var_get(self, VAR_question)) > 0.5f;
        if (q && !prev_q) { dsq = 0; dsmode = 1; }
        prev_q = q;
    }
    if (k == 0 && R(gm_var_get(self, VAR_question)) > 0.5f) {
        if (gm_in.key[38] && !gm_in.key_prev[38]) { dsq = 0; dsmode = 1; }
        if (gm_in.key[40] && !gm_in.key_prev[40]) { dsq = 1; dsmode = 1; }
        if (dsmode) {
            float h = (float)plat_display_h();
            gm_in.mouse_dy = (dsq ? 256.0f - 31.5f : 256.0f - 49.5f) * h / 256.0f;
            last_raw = raw;   /* our override is not a stylus move */
        }
    }
    if (fd_step_orig[k]) fd_step_orig[k](self, self);
    if (apress && !self->destroyed) {
        GMEventFn f = gm_event_fn(self->obj, 6, 53);
        if (f) f(self, self);
    }
}
static void fd_step0(Inst* self, Inst* other) { (void)other; fd_step_common(self, 0); }
static void fd_step1(Inst* self, Inst* other) { (void)other; fd_step_common(self, 1); }
#endif

/* ---------------------------------------------------------------- DS test hooks
   HM_TESTENV builds (my melonDS test ROMs only): the PC harness hooks of gm_core.c (HM_GOTO / HM_CHEAT /
   HM_VIEWLOG) read their strings from nitro:/testenv.txt. */
#if defined(__NDS__) && defined(HM_TESTENV)
#include <stdio.h>
#include <stdlib.h>
/* nitro:/testenv.txt: lines "HM_GOTO=..." / "HM_CHEAT=..." */
const char* gm_testenv(const char* k) {
    static char* lines[8]; static int n = -1;
    if (n < 0) {
        n = 0;
        FILE* f = fopen("nitro:/testenv.txt", "r");
        if (f) { static char buf[16384]; while (n < 8 && fgets(buf, sizeof buf, f)) { size_t l = strlen(buf);
                     while (l && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = 0; lines[n] = strdup(buf); n++; }
                 fclose(f); }
    }
    size_t kl = strlen(k);
    for (int i = 0; i < n; i++) if (!strncmp(lines[i], k, kl) && lines[i][kl] == '=') return lines[i] + kl + 1;
    return NULL;
}
#endif

void gm_lvl_c_init(void) {
#ifdef OBJ_objBikeEnding
    bike_draw_orig = gm_event_fn(OBJ_objBikeEnding, 8, 0);
    if (bike_draw_orig) gm_set_event_override(OBJ_objBikeEnding, 8, 0, bike_draw);
    for (int b = 0; b < GM_NUM_BACKGROUNDS; b++) {
        if (!strcmp(gm_background_names[b], "tlRoadEnd2")) bike_bg[0] = b;
        if (!strcmp(gm_background_names[b], "tlRoadEnd")) bike_bg[1] = b;
    }
    if (!gm_event_fn(OBJ_objBikeEnding, 8, 76)) gm_set_event_override(OBJ_objBikeEnding, 8, 76, bike_predraw);
#endif
#if defined(OBJ_objFinalDialogue) && defined(VAR_question)
    fd_step_orig[0] = gm_event_fn(OBJ_objFinalDialogue, 3, 0);
    gm_set_event_override(OBJ_objFinalDialogue, 3, 0, fd_step0);
#ifdef OBJ_objFinalDialogue2
    fd_step_orig[1] = gm_event_fn(OBJ_objFinalDialogue2, 3, 0);
    gm_set_event_override(OBJ_objFinalDialogue2, 3, 0, fd_step1);
#endif
#endif
}
