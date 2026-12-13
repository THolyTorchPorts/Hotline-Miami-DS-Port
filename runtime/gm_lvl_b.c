/* gm_lvl_b.c - v0.7 LEVELS-B: native fixes for chapters 8..13 (Push It, Crackdown, Hot & Heavy, Deadline,
   Trauma, Assault). Registered from gm_native_init(). */
#include "gm_rt.h"
#include "gm_draw.h"
#include <string.h>

extern void gm_set_event_override(int obj, int type, int num, GMEventFn fn);

#if defined(__NDS__) && defined(HM_TESTENV)
/* HM_CHEAT "in:KEY:val" (gm_core.c test hook) on DS test ROMs: same key names as the PC HM_INPUT (MX/MY screen
   px, MB1/MB2, BTNA, ENTER/ESC/SPACE/R...); held until set to 0, applied after the real pad (plat_poll_input). */
static uint8_t tin_key[256], tin_mb[4]; static int tin_a, tin_m; static float tin_mx = 128, tin_my = 96;
void plat_pc_inject(const char* key, float val) {
    int v = val != 0;
    if (!strcmp(key, "BTNA")) tin_a = v;
    else if (!strcmp(key, "MX")) { tin_mx = val; tin_m = 1; }
    else if (!strcmp(key, "MY")) { tin_my = val; tin_m = 1; }
    else if (!strcmp(key, "MB1")) tin_mb[1] = v;
    else if (!strcmp(key, "MB2")) tin_mb[2] = v;
    else if (!strcmp(key, "ENTER")) tin_key[13] = v;
    else if (!strcmp(key, "ESC")) tin_key[27] = v;
    else if (!strcmp(key, "SPACE")) tin_key[32] = v;
    else if (key[0] && !key[1]) tin_key[(uint8_t)key[0]] = v;
}
void lvlb_test_input(InputState* in) {
    extern int gm_btn_accept;
    for (int k = 0; k < 256; k++) if (tin_key[k]) in->key[k] = 1;
    for (int k = 0; k < 4; k++) if (tin_mb[k]) in->mb[k] = 1;
    if (tin_a) gm_btn_accept = 1;
    if (tin_m) { in->mouse_dx = tin_mx; in->mouse_dy = tin_my; }
}
#endif

void gm_lvl_b_init(void) {
}
