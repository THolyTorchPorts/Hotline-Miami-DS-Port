/* gm_builtins.c - implementations of GML builtin functions */
#include "gm_draw.h"
#include "gm_mem.h"
#include <ctype.h>
#include <stdarg.h>

#define ARGR(i) ((i) < argc ? R(argv[i]) : 0.0f)
#define ARGI(i) ((int)ARGR(i))
#define ARGV(i) ((i) < argc ? argv[i] : VR(0))
#define ARGS(i) ((i) < argc ? v_cstr(argv[i]) : "")
#define B(name) Value B_##name(Inst* self, Inst* other, int argc, Value* argv)
#define UNUSED (void)self; (void)other; (void)argc; (void)argv
#define RET0 return VR(0)

/* ------------------------------------------------------------ math / random */
uint32_t gm_rand_seed = 0x12345678;
uint32_t gm_rand(void) {
    uint32_t x = gm_rand_seed;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    gm_rand_seed = x;
    return x;
}
void gm_random_set_seed(uint32_t s) { gm_rand_seed = s ? s : 1; }
static inline float frand(void) { return (gm_rand() >> 8) * (1.0f / 16777216.0f); }

gmreal F_random(gmreal n) { return frand() * n; }
gmreal F_irandom(gmreal n) { return floorf(frand() * (floorf(n) + 1)); }
gmreal F_random_range(gmreal a, gmreal b) { return a + frand() * (b - a); }

#define DEG2RAD 0.017453292519943f
/* ---- fast trigonometry: 4096-entry sine table (degrees), linear interpolation */
#define TRIG_N 4096
static float sin_tab[TRIG_N + TRIG_N / 4 + 1];
static int trig_ok;
static void trig_init(void) {
    for (int i = 0; i < TRIG_N + TRIG_N / 4 + 1; i++) sin_tab[i] = sinf(i * (6.283185307179586f / TRIG_N));
    sin_tab[0] = 0; sin_tab[TRIG_N / 4] = 1; sin_tab[TRIG_N / 2] = 0; sin_tab[3 * TRIG_N / 4] = -1; sin_tab[TRIG_N] = 0; sin_tab[TRIG_N + TRIG_N / 4] = 1;
    trig_ok = 1;
}
/* v1.2 perf: 8-entry memo keyed by the exact bits of deg (pure function -> bit-identical results). The GML
   computes lengthdir_x(l,dir) and lengthdir_y(l,dir) in pairs and enemies keep the same direction for many steps,
   so most calls hit. */
static struct { uint32_t k, ok; float s, c; } sc_memo[8];
void gm_sincos_deg(float deg, float* sn, float* cs) {
    union { float f; uint32_t u; } kb; kb.f = deg;
    uint32_t mi = (kb.u ^ (kb.u >> 11) ^ (kb.u >> 19)) & 7u;
#ifndef HM_NO_TRIGMEMO
    if (sc_memo[mi].ok && sc_memo[mi].k == kb.u) { *sn = sc_memo[mi].s; *cs = sc_memo[mi].c; return; }
#endif
    if (!trig_ok) trig_init();
    float f = deg * (TRIG_N / 360.0f);
    int32_t i = (int32_t)f; if (f < (float)i) i--;      /* floor */
    float fr = f - (float)i;
    int k = i & (TRIG_N - 1);
    float s0 = sin_tab[k], s1 = sin_tab[k + 1], c0 = sin_tab[k + TRIG_N / 4], c1 = sin_tab[k + TRIG_N / 4 + 1];
    if (fr == 0.0f) { *sn = s0; *cs = c0; }
    else { *sn = s0 + (s1 - s0) * fr; *cs = c0 + (c1 - c0) * fr; }
    sc_memo[mi].k = kb.u; sc_memo[mi].ok = 1; sc_memo[mi].s = *sn; sc_memo[mi].c = *cs;
}
/* v0.8 perf: the same table lookup in 16.16 fixed point with integer ops only (sprite rotation in sprite_quad_fx:
   ~12 soft-float calls per rotated sprite before). Results equal fx16(gm_sincos_deg) within ~2e-5. */
static int32_t sin_fx[TRIG_N + TRIG_N / 4 + 1]; static int trig_fx_ok;
void gm_sincos_deg_fx(float deg, int32_t* sn, int32_t* cs) {
    if (!trig_fx_ok) { if (!trig_ok) trig_init();
        for (int i = 0; i < TRIG_N + TRIG_N / 4 + 1; i++) { float v = sin_tab[i] * 65536.0f; sin_fx[i] = (int32_t)(v < 0 ? v - 0.5f : v + 0.5f); }
        trig_fx_ok = 1; }
    union { float f; uint32_t u; } b; b.f = deg;
    int e = (int)((b.u >> 23) & 255) - 127;
    int64_t d16;                                   /* deg in 16.16 (truncated) */
    if (e < -16) d16 = 0;
    else if (e > 38) { float s, c; gm_sincos_deg(deg, &s, &c); *sn = (int32_t)(s * 65536.0f); *cs = (int32_t)(c * 65536.0f); return; }
    else { int64_t m = (int64_t)((b.u & 0x7FFFFFu) | 0x800000u); d16 = e >= 7 ? (m << (e - 7)) : (m >> (7 - e)); }
    if (b.u >> 31) d16 = -d16;
    int64_t p = (d16 * 11930465LL) >> 20;          /* table units (TRIG_N/360 per degree) in 16.16 */
    int32_t i = (int32_t)(p >> 16), fr = (int32_t)(p & 0xFFFF);
    int k = i & (TRIG_N - 1);
    int32_t s0 = sin_fx[k], s1 = sin_fx[k + 1], c0 = sin_fx[k + TRIG_N / 4], c1 = sin_fx[k + TRIG_N / 4 + 1];
    *sn = s0 + (int32_t)(((int64_t)(s1 - s0) * fr) >> 16);
    *cs = c0 + (int32_t)(((int64_t)(c1 - c0) * fr) >> 16);
}
gmreal F_lengthdir_x(gmreal len, gmreal dir) { float s, c; gm_sincos_deg(dir, &s, &c); return len * c; }
gmreal F_lengthdir_y(gmreal len, gmreal dir) { float s, c; gm_sincos_deg(dir, &s, &c); return -len * s; }
static float fast_atan2_deg(float y, float x) {
    /* octant reduction + minimax polynomial, max error ~0.005 deg */
    float ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    float mn = ax < ay ? ax : ay, mx = ax < ay ? ay : ax;
    float t = mn / mx, t2 = t * t;
    float a = ((((-0.0040540580f * t2 + 0.0218612288f) * t2 - 0.0559098861f) * t2 + 0.0964200441f) * t2 - 0.1390853351f) * t2;
    a = (a + 0.1994653599f) * t2;
    a = ((a - 0.3332985605f) * t2 + 0.9999993329f) * t;
    a *= 57.29577951308232f;
    if (ay > ax) a = 90.0f - a;
    if (x < 0) a = 180.0f - a;
    if (y < 0) a = -a;
    return a;
}
gmreal F_point_direction(gmreal x1, gmreal y1, gmreal x2, gmreal y2) {
    gmreal dx = x2 - x1, dy = y2 - y1;
    if (dx == 0 && dy == 0) return 0;
    gmreal a = fast_atan2_deg(-dy, dx);
    if (a < 0) a += 360.0f;
    return a;
}
#ifdef __NDS__
#include <nds/arm9/math.h>
float gm_fast_sqrt(float v) {
    if (v <= 0) return 0;
    if (v < 16777216.0f) { uint64_t q = (uint64_t)(v * 65536.0f); return (float)sqrt64(q) * (1.0f / 256.0f); }
    return sqrtf(v);
}
#else
float gm_fast_sqrt(float v) { return v > 0 ? sqrtf(v) : 0; }
#endif
gmreal F_point_distance(gmreal x1, gmreal y1, gmreal x2, gmreal y2) {
    gmreal dx = x2 - x1, dy = y2 - y1;
    return gm_fast_sqrt(dx * dx + dy * dy);
}
static gmreal F_merge_color_(gmreal c1f, gmreal c2f, gmreal amt);
gmreal F_merge_color(gmreal c1f, gmreal c2f, gmreal amt) {
#if defined(HM_PHASEPROF) && HM_PHASEPROF == 4
    uint32_t __t = gm_prof_now(); gmreal r = F_merge_color_(c1f, c2f, amt); gm_prof_fn("__merge_color", gm_prof_now() - __t); return r;
#else
    return F_merge_color_(c1f, c2f, amt);
#endif
}
static gmreal F_merge_color_(gmreal c1f, gmreal c2f, gmreal amt) {
    int32_t c1 = (int32_t)c1f, c2 = (int32_t)c2f;
    int32_t ka = FKEY(amt);
    if (ka <= 0) return (gmreal)(c1 & 0xFFFFFF);
    if (ka >= 0x3F800000) return (gmreal)(c2 & 0xFFFFFF);
    /* fixed point (amt in 1/65536): one float multiply instead of ~12 soft-float operations */
    int32_t a = (int32_t)(amt * 65536.0f), ia = 65536 - a;
    int r = (int)(((c1 & 0xFF) * ia + (c2 & 0xFF) * a) >> 16);
    int g = (int)((((c1 >> 8) & 0xFF) * ia + ((c2 >> 8) & 0xFF) * a) >> 16);
    int b = (int)((((c1 >> 16) & 0xFF) * ia + ((c2 >> 16) & 0xFF) * a) >> 16);
    return (gmreal)(r | (g << 8) | (b << 16));
}
gmreal F_make_color_rgb(gmreal r, gmreal g, gmreal b) {
    int R_ = (int)r & 255, G_ = (int)g & 255, B_ = (int)b & 255;
    return (gmreal)(R_ | (G_ << 8) | (B_ << 16));
}
gmreal F_make_color_hsv(gmreal hh, gmreal ss, gmreal vv) {
    float h = hh / 255.0f * 360.0f, s = ss / 255.0f, v = vv / 255.0f;
    if (h >= 360.0f) h = 0;
    float c = v * s, x = c * (1 - fabsf(fmodf(h / 60.0f, 2) - 1)), m = v - c;
    float r, g, b;
    if (h < 60) { r = c; g = x; b = 0; } else if (h < 120) { r = x; g = c; b = 0; }
    else if (h < 180) { r = 0; g = c; b = x; } else if (h < 240) { r = 0; g = x; b = c; }
    else if (h < 300) { r = x; g = 0; b = c; } else { r = c; g = 0; b = x; }
    return F_make_color_rgb(gm_round((r + m) * 255), gm_round((g + m) * 255), gm_round((b + m) * 255));
}

B(choose) { UNUSED; if (argc <= 0) RET0; return argv[gm_rand() % argc]; }
B(real) { UNUSED; if (argc < 1) RET0; if (!v_isstr(argv[0])) return VR(R(argv[0])); return VR((gmreal)atof(v_cstr(argv[0]))); }
B(array_length_1d) { UNUSED; return VR((gmreal)arr_len(ARGV(0))); }

/* ------------------------------------------------------------ strings */
B(string) {
    UNUSED;
    if (argc < 1) return v_strz("");
    if (v_isstr(argv[0])) return argv[0];
    return gm_real_to_string(R(argv[0]));
}
B(chr) { UNUSED; char c = (char)ARGI(0); return v_str(&c, 1); }
B(ord) { UNUSED; const char* s = ARGS(0); return VR((gmreal)(uint8_t)s[0]); }
B(string_length) { UNUSED; return VR((gmreal)v_slen(ARGV(0))); }
B(string_upper) { UNUSED; Value s = ARGV(0); int n = v_slen(s); Value r = v_str(v_cstr(s), n); char* p = v_obj(r)->s.p; for (int i = 0; i < n; i++) p[i] = (char)toupper((uint8_t)p[i]); return r; }
B(string_lower) { UNUSED; Value s = ARGV(0); int n = v_slen(s); Value r = v_str(v_cstr(s), n); char* p = v_obj(r)->s.p; for (int i = 0; i < n; i++) p[i] = (char)tolower((uint8_t)p[i]); return r; }
B(string_copy) {
    UNUSED;
    Value s = ARGV(0); int n = v_slen(s);
    int idx = ARGI(1) - 1, cnt = ARGI(2);
    if (idx < 0) idx = 0;
    if (idx >= n || cnt <= 0) return v_strz("");
    if (idx + cnt > n) cnt = n - idx;
    return v_str(v_cstr(s) + idx, cnt);
}
B(string_count) {
    UNUSED;
    const char* sub = ARGS(0); const char* s = ARGS(1);
    int ls = (int)strlen(sub), c = 0;
    if (!ls) RET0;
    for (const char* p = strstr(s, sub); p; p = strstr(p + ls, sub)) c++;
    return VR((gmreal)c);
}
B(string_digits) {
    UNUSED;
    const char* s = ARGS(0); char buf[256]; int k = 0;
    for (; *s && k < 255; s++) if (isdigit((uint8_t)*s)) buf[k++] = *s;
    return v_str(buf, k);
}
B(string_replace) {
    UNUSED;
    const char* s = ARGS(0); const char* sub = ARGS(1); const char* rep = ARGS(2);
    const char* p = *sub ? strstr(s, sub) : NULL;
    if (!p) return ARGV(0);
    int a = (int)(p - s), ls = (int)strlen(sub), lr = (int)strlen(rep), n = (int)strlen(s);
    char* buf = (char*)malloc(n - ls + lr + 1);
    if (!buf) { gm_oom_note((uint32_t)(n - ls + lr + 1)); return ARGV(0); }   /* v2.3 OOM: unreplaced string */
    memcpy(buf, s, a); memcpy(buf + a, rep, lr); memcpy(buf + a + lr, p + ls, n - a - ls);
    Value r = v_str(buf, n - ls + lr); free(buf); return r;
}
B(string_width) { UNUSED; Value s = ARGV(0); if (!v_isstr(s)) s = gm_real_to_string(R(s)); return VR(gm_string_width(v_cstr(s))); }
B(string_height) { UNUSED; Value s = ARGV(0); if (!v_isstr(s)) s = gm_real_to_string(R(s)); return VR(gm_string_height(v_cstr(s))); }

/* ------------------------------------------------------------ instances */
gmreal F_instance_exists(gmreal objf) {
    int obj = (int)objf;
    if (obj >= 100000) { Inst* i = gm_find_id(obj); return (i && !i->destroyed && i->active) ? 1.0f : 0.0f; }
    if (obj < 0 || obj >= GM_NUM_OBJECTS) return 0;
    /* v0.9 perf-logic: same answer as the descendant walk, via gm_first's generation cache (bumped on every
       create / destroy / (de)activation / restore); instance_exists(objPlayer) is tested by every enemy every step */
    return gm_first(obj) != &gm_dummy ? 1.0f : 0.0f;
}
gmreal F_instance_number(gmreal objf) {
    int obj = (int)objf, n = 0;
    if (obj == -3) { for (Inst* i = gm_inst_head; i; i = i->next) if (!i->destroyed && i->active) n++; return (gmreal)n; }
    if (obj < 0 || obj >= GM_NUM_OBJECTS) return 0;
    for (int16_t* d = gm_obj_desc[obj]; *d >= 0; d++)
        for (Inst* i = gm_obj_head[*d]; i; i = i->onext) if (!i->destroyed && i->active) n++;
    return (gmreal)n;
}
extern int gm_fx_deny(int obj);
gmreal F_instance_create(Inst* self, gmreal x, gmreal y, gmreal obj) {
    if (gm_fx_deny((int)obj)) return -4.0f;   /* v1.7: per-step budget of impact / casing effect instances (noone, like a failed create) */
    Inst* i = gm_create_instance(x, y, (int)obj, self, 1, 0);
    return (gmreal)i->id;
}
B(instance_destroy) { UNUSED; if (argc >= 1) gm_instance_destroy(gm_inst(ARGR(0), self, other)); else gm_instance_destroy(self); RET0; }
B(instance_find) {
    UNUSED;
    int obj = ARGI(0), n = ARGI(1);
    WithIt it; with_begin(&it, (gmreal)obj, self, other);
    Inst* r = NULL; Inst* i; int k = 0;
    while ((i = with_next(&it))) { if (k++ == n) { r = i; break; } }
    with_end(&it);
    return VR(r ? (gmreal)r->id : -4.0f);
}
B(instance_nearest) {
    UNUSED;
    float x = ARGR(0), y = ARGR(1); int obj = ARGI(2);
    WithIt it; with_begin(&it, (gmreal)obj, self, other);
    Inst* best = NULL; float bd = 1e30f; Inst* i;
    while ((i = with_next(&it))) { float d = (i->x - x) * (i->x - x) + (i->y - y) * (i->y - y); if (d < bd) { bd = d; best = i; } }
    with_end(&it);
    return VR(best ? (gmreal)best->id : -4.0f);
}
B(instance_deactivate_all) {
    UNUSED; int notme = ARGI(0);
    for (Inst* i = gm_inst_head; i; i = i->next) if (!(notme && i == self)) i->active = 0;
    { extern uint32_t gm_first_gen; gm_first_gen++; }
    RET0;
}
B(instance_activate_all) { UNUSED; for (Inst* i = gm_inst_head; i; i = i->next) i->active = 1; { extern uint32_t gm_first_gen; gm_first_gen++; } RET0; }
B(instance_deactivate_object) {
    UNUSED; int obj = ARGI(0);
    for (Inst* i = gm_inst_head; i; i = i->next) {
        if (obj >= 100000 ? i->id == obj : (obj >= 0 && obj < GM_NUM_OBJECTS && gm_obj_is(i->obj, obj))) i->active = 0;
    }
    { extern uint32_t gm_first_gen; gm_first_gen++; }
    RET0;
}
B(object_get_parent) { UNUSED; int o = ARGI(0); return VR((o >= 0 && o < GM_NUM_OBJECTS) ? (gmreal)gm_objects[o].parent : -1.0f); }
B(event_perform) { UNUSED; gm_perform_event(self, other, ARGI(0), ARGI(1)); RET0; }
B(event_inherited) { UNUSED; RET0; }
B(motion_add) {
    UNUSED;
    gm_set_hspeed(self, self->hspeed + F_lengthdir_x(ARGR(1), ARGR(0)));
    gm_set_vspeed(self, self->vspeed + F_lengthdir_y(ARGR(1), ARGR(0)));
    RET0;
}
extern void gm_move_contact_all(Inst* self, gmreal dir, gmreal maxdist);
extern void gm_move_bounce(Inst* self, int solid_only);
B(move_contact_all) { UNUSED; gm_move_contact_all(self, ARGR(0), ARGR(1)); RET0; }
B(move_bounce_all) { UNUSED; gm_move_bounce(self, 0); RET0; }
B(move_bounce_solid) { UNUSED; gm_move_bounce(self, 1); RET0; }

B(collision_line) {
    UNUSED;
    float x1 = ARGR(0), y1 = ARGR(1), x2 = ARGR(2), y2 = ARGR(3);
    int obj = ARGI(4), prec = ARGI(5), notme = ARGI(6);
    if (obj >= 100000) {
        Inst* i = gm_find_id(obj);
        if (i && !i->destroyed && i->active && !(notme && i == self) && gm_collision_line_inst(i, x1, y1, x2, y2, prec)) return VR((gmreal)i->id);
        return VR(-4);
    }
    if (obj != -3 && (obj < 0 || obj >= GM_NUM_OBJECTS)) return VR(-4);
    { extern Inst* gm_collision_line_obj(Inst* self, int obj, gmreal x1, gmreal y1, gmreal x2, gmreal y2, int prec, int notme);
      Inst* i = gm_collision_line_obj(self, obj, x1, y1, x2, y2, prec, notme);
      return VR(i ? (gmreal)i->id : -4.0f); }
}

/* ------------------------------------------------------------ rooms / game */
B(room_goto) { UNUSED; gm_room_goto(ARGI(0)); RET0; }
B(room_goto_next) { UNUSED; if (gm_room + 1 < GM_NUM_ROOMS) gm_room_goto(gm_room + 1); RET0; }
B(room_next) { UNUSED; int r = ARGI(0); return VR((r >= 0 && r + 1 < GM_NUM_ROOMS) ? (gmreal)(r + 1) : -1.0f); }
B(room_previous) { UNUSED; int r = ARGI(0); return VR((r >= 1 && r < GM_NUM_ROOMS) ? (gmreal)(r - 1) : -1.0f); }
B(room_restart) { UNUSED; gm_room_goto(gm_room); RET0; }
B(room_exists) { UNUSED; int r = ARGI(0); return VR((r >= 0 && r < GM_NUM_ROOMS) ? 1.0f : 0.0f); }
B(room_get_name) { UNUSED; int r = ARGI(0); return v_strz((r >= 0 && r < GM_NUM_ROOMS) ? gm_room_names[r] : "<undefined>"); }
B(room_set_persistent) { UNUSED; int r = ARGI(0); gm_room_set_persistent(r, ARGI(1)); if (r == gm_room) gm_room_persistent_flag = ARGI(1); RET0; }
B(room_set_view) {
    UNUSED;
    gm_room_set_view(ARGI(0), ARGI(1), ARGI(2), ARGR(3), ARGR(4), ARGR(5), ARGR(6), ARGR(7), ARGR(8), ARGR(9), ARGR(10), ARGR(11), ARGR(12), ARGR(13), ARGR(14), ARGI(15));
    RET0;
}
B(game_end) { UNUSED; RET0; }
B(game_restart) { UNUSED; gm_restart_game = 1; RET0; }
static void norm_name(const char* in, char* out, int n) {
    const char* p = in; const char* last = in;
    for (; *p; p++) if (*p == '\\' || *p == '/') last = p + 1;
    int k = 0; for (p = last; *p && k < n - 1; p++) out[k++] = (char)tolower((uint8_t)*p);
    out[k] = 0;
}
B(game_save) { UNUSED; char nm[128]; norm_name(ARGS(0), nm, sizeof nm); gm_game_save_slot(nm); RET0; }
B(game_load) { UNUSED; char nm[128]; norm_name(ARGS(0), nm, sizeof nm); strcpy(gm_game_load_name, nm); gm_game_load_pending = 1; RET0; }

/* ------------------------------------------------------------ views/display/input */
B(display_get_width) { UNUSED; return VR((gmreal)plat_display_w()); }
B(display_get_height) { UNUSED; return VR((gmreal)plat_display_h()); }
/* v0.7 ui: gameplay cursor. The GML places the cursor at objPlayer + (display_mouse - display/2) * (view/display)
   * factor (objEffector*, factor 1.8 while SHIFT = LOOK) and moves the camera towards objPlayer + that offset
   (players, aimfar). On PC that lands under the OS mouse; on the DS the top screen shows the world 1:1 (256x192
   world px), so the raw stylus value put the cursor up to ~1.9x (LOOK: 3.4x) too far = off screen. Here, once per
   step: offset d = stylus - centre in world px, cursor W = player + factor*d, projected with the shown projection
   and clamped into the visible screen (rotation included); display_mouse_* return the value that reproduces the
   clamped offset in the GML formulas and mouse_x/y return W. Without LOOK the clamp is written back into the
   relative stylus state (the cursor sticks to the screen edge while the camera moves); with LOOK it is not (the
   camera is still travelling, the cursor follows it to the full look distance). Menus / objFinalDialogue keep the
   plain screen value. */
float gm_look_t;                              /* 0..1 eased LOOK state (gm_draw.c: zoom anchor) */
static float ds_dmx = 128, ds_dmy = 96, ds_cwx, ds_cwy; static int ds_cur_on;
static void ds_cursor_update(void) {
    gm_look_t += ((gm_in.key[16] ? 1.0f : 0.0f) - gm_look_t) * 0.1f;
    ds_dmx = gm_in.mouse_dx; ds_dmy = gm_in.mouse_dy; ds_cur_on = 0;
#ifdef OBJ_objPlayer
    Inst* p = gm_first(OBJ_objPlayer);
    if (p == &gm_dummy || !gm_view_enabled) return;
#ifdef OBJ_objFinalDialogue
    if (gm_first(OBJ_objFinalDialogue) != &gm_dummy) return;
#endif
#ifdef OBJ_objFinalDialogue2
    if (gm_first(OBJ_objFinalDialogue2) != &gm_dummy) return;
#endif
    float W = (float)plat_display_w(), H = (float)plat_display_h();
    float vw = GV_view_wview[0], vh = GV_view_hview[0];
    const WorldXf* w = &gm_world_xf;
    if (!(vw > 1) || !(vh > 1) || !(w->sx > 0) || !(w->sy > 0)) return;
    int look = gm_in.key[16] != 0;
    float f = look ? 1.8f : 1.0f;
    float dx = (gm_in.mouse_dx - W * 0.5f) / w->sx, dy = (gm_in.mouse_dy - H * 0.5f) / w->sy;
    float wx = p->x + f * dx, wy = p->y + f * dy;
    float ex = wx - w->cx, ey = wy - w->cy;
    float sx = W * 0.5f + (w->cosa * ex - w->sina * ey) * w->sx, sy = H * 0.5f + (w->sina * ex + w->cosa * ey) * w->sy;
    const float M = 6.0f;                     /* cursor sprite half size + one step of player movement */
    /* v0.7 perf2: clamp ALONG the player->cursor ray (the aim direction = point_direction(player, cursor) is kept
       exactly; a per-axis clamp turned "up" into "up-right" near an edge = could not face the answering machine),
       and only while the player itself is on screen (camera lag after a room entry / scripted camera: clamping
       against an off-screen player wrote a bogus offset back into the relative stylus state = aim stuck sideways). */
    float pex = p->x - w->cx, pey = p->y - w->cy;
    float psx = W * 0.5f + (w->cosa * pex - w->sina * pey) * w->sx, psy = H * 0.5f + (w->sina * pex + w->cosa * pey) * w->sy;
    float csx = sx, csy = sy;
    if (psx >= M && psx <= W - M && psy >= M && psy <= H - M) {
        float t = 1.0f, ddx = sx - psx, ddy = sy - psy;
        if (sx < M) t = fminf(t, (M - psx) / ddx); else if (sx > W - M) t = fminf(t, (W - M - psx) / ddx);
        if (sy < M) t = fminf(t, (M - psy) / ddy); else if (sy > H - M) t = fminf(t, (H - M - psy) / ddy);
        if (t < 1.0f) { if (t < 0) t = 0; csx = psx + ddx * t; csy = psy + ddy * t; }
    }
    if (csx != sx || csy != sy) {
        gm_screen_to_world(csx, csy, &wx, &wy);
        dx = (wx - p->x) / f; dy = (wy - p->y) / f;
        if (!look) { extern void plat_set_mouse(float, float); plat_set_mouse(W * 0.5f + dx * w->sx, H * 0.5f + dy * w->sy); }
    }
    ds_dmx = W * 0.5f + dx * (W / vw); ds_dmy = H * 0.5f + dy * (H / vh);
    ds_cwx = wx; ds_cwy = wy; ds_cur_on = 1;
#endif
}
B(display_mouse_get_x) { UNUSED; return VR(ds_dmx); }
B(display_mouse_get_y) { UNUSED; return VR(ds_dmy); }
B(display_set_gui_size) { UNUSED; RET0; }
B(window_handle) { UNUSED; RET0; }
B(show_message) { UNUSED; plat_log("show_message: %s\n", ARGS(0)); RET0; }
B(texture_set_interpolation) { UNUSED; RET0; }
B(mouse_clear) { UNUSED; int b = ARGI(0); if (b >= 1 && b <= 3) { gm_in.mb[b] = 0; gm_in.mb_prev[b] = 0; } RET0; }
B(d3d_set_projection_ortho) { UNUSED; gm_set_projection(ARGR(0), ARGR(1), ARGR(2), ARGR(3), ARGR(4)); RET0; }
B(d3d_set_fog) { UNUSED; ds.fog = ARGI(0) != 0; ds.fog_color = ARGI(1); RET0; }
/* DS-only (gmlc DS_PATCHES): screen-space drawing between these stays on the game screen instead of being
   routed to the bottom (HUD) screen: room fades and the persistent player of a floor change (objEffector) */
/* v0.7 quickfix: the FIRST ds_world_begin of an instance per step (objEffector / objEffectorHouse: fade + persistent
   player, scrDrawPlayer) maps the GML view coords with the real shown world projection (gm_screen_world_begin:
   1:1, player not shrunk, top screen); a later one in the same step (objEffectorHouse TV-static "brus" noise +
   15px black bars = full-screen effect) keeps the stretch-to-fit screen mapping on the top screen. */
static int ds_world_on, ds_world_saved, ds_world_mapped; static Inst* ds_world_last; static uint32_t ds_world_frame;
B(ds_world_begin) { UNUSED; extern int gm_cur_world; extern void gm_screen_world_begin(void);
    if (ds_world_on) RET0;
    ds_world_saved = gm_cur_world; ds_world_on = 1;
    ds_world_mapped = !(ds_world_last == self && ds_world_frame == gm_frame);
    ds_world_last = self; ds_world_frame = gm_frame;
    if (ds_world_mapped) gm_screen_world_begin(); else gm_cur_world = 1;
    RET0; }
B(ds_world_end) { UNUSED; extern int gm_cur_world; extern void gm_screen_world_end(void);
    if (ds_world_on) { if (ds_world_mapped) gm_screen_world_end(); else gm_cur_world = ds_world_saved; }
    ds_world_on = 0; ds_world_mapped = 0; RET0; }
/* v0.8 bugfix: screen-space overlay drawn after d3d_set_projection_ortho(0,0,view_w,view_h) that belongs on the TOP
   screen (objCheckpoint "STAGE CLEAR" banner, objDizzy noise/glow): keeps the stretch-to-screen mapping, never the HUD */
static int ds_top_saved = -1;
B(ds_top_begin) { UNUSED; extern int gm_cur_world, gm_ds_top; if (ds_top_saved < 0) ds_top_saved = gm_cur_world; gm_cur_world = 1; gm_ds_top = 1; RET0; }
B(ds_top_end) { UNUSED; extern int gm_cur_world, gm_ds_top; if (ds_top_saved >= 0) gm_cur_world = ds_top_saved; ds_top_saved = -1; gm_ds_top = 0; RET0; }

/* ------------------------------------------------------------ drawing */
B(draw_self) {
    UNUSED;
    gm_draw_sprite_general(self->sprite_index, (int)floorf(self->image_index), self->x, self->y, self->image_xscale,
                           self->image_yscale, self->image_angle, self->image_blend, self->image_alpha);
    RET0;
}
B(draw_set_font) { UNUSED; ds.font = ARGI(0); RET0; }
B(draw_set_halign) { UNUSED; ds.halign = ARGI(0); RET0; }
B(draw_set_valign) { UNUSED; ds.valign = ARGI(0); RET0; }
static const char* tostr(Value v) { if (v_isstr(v)) return v_cstr(v); return v_cstr(gm_real_to_string(R(v))); }
B(draw_text) { UNUSED; gm_draw_text(ARGR(0), ARGR(1), tostr(ARGV(2)), 1, 1, 0, ds.color, ds.color, ds.color, ds.color, ds.alpha); RET0; }
B(draw_text_transformed) { UNUSED; gm_draw_text(ARGR(0), ARGR(1), tostr(ARGV(2)), ARGR(3), ARGR(4), ARGR(5), ds.color, ds.color, ds.color, ds.color, ds.alpha); RET0; }
B(draw_text_color) { UNUSED; gm_draw_text(ARGR(0), ARGR(1), tostr(ARGV(2)), 1, 1, 0, ARGI(3), ARGI(4), ARGI(5), ARGI(6), ARGR(7)); RET0; }
B(draw_text_colour) { return B_draw_text_color(self, other, argc, argv); }
B(draw_triangle_color) {
    UNUSED;
    if (ARGI(9)) {
        gm_draw_line(ARGR(0), ARGR(1), ARGR(2), ARGR(3), 1, ARGI(6), ARGI(7));
        gm_draw_line(ARGR(2), ARGR(3), ARGR(4), ARGR(5), 1, ARGI(7), ARGI(8));
        gm_draw_line(ARGR(4), ARGR(5), ARGR(0), ARGR(1), 1, ARGI(8), ARGI(6));
    } else gm_draw_tri_color(ARGR(0), ARGR(1), ARGR(2), ARGR(3), ARGR(4), ARGR(5), ARGI(6), ARGI(7), ARGI(8), ds.alpha);
    RET0;
}
B(draw_line_color) { UNUSED; gm_draw_line(ARGR(0), ARGR(1), ARGR(2), ARGR(3), 1, ARGI(4), ARGI(5)); RET0; }
B(draw_line_width) { UNUSED; gm_draw_line(ARGR(0), ARGR(1), ARGR(2), ARGR(3), ARGR(4), ds.color, ds.color); RET0; }
B(draw_line_width_color) { UNUSED; gm_draw_line(ARGR(0), ARGR(1), ARGR(2), ARGR(3), ARGR(4), ARGI(5), ARGI(6)); RET0; }
extern void gm_draw_sprite_part_general(int spr, int img, float left, float top, float w, float h, float x, float y, float xs, float ys, float rot, int32_t c1, int32_t c2, int32_t c3, int32_t c4, float alpha);
extern void gm_draw_sprite_tiled(int spr, int img, float x, float y, float xs, float ys, int32_t col, float alpha);
B(draw_sprite_general) {
    UNUSED;
    gm_draw_sprite_part_general(ARGI(0), (int)floorf(ARGR(1)), ARGR(2), ARGR(3), ARGR(4), ARGR(5), ARGR(6), ARGR(7), ARGR(8), ARGR(9), ARGR(10),
                                ARGI(11), ARGI(12), ARGI(13), ARGI(14), ARGR(15));
    RET0;
}
B(draw_sprite_tiled) { UNUSED; gm_draw_sprite_tiled(ARGI(0), (int)floorf(ARGR(1)), ARGR(2), ARGR(3), 1, 1, 0xFFFFFF, ds.alpha); RET0; }
B(draw_sprite_tiled_ext) { UNUSED; gm_draw_sprite_tiled(ARGI(0), (int)floorf(ARGR(1)), ARGR(2), ARGR(3), ARGR(4), ARGR(5), ARGI(6), ARGR(7)); RET0; }
B(draw_clear) { UNUSED; gm_draw_clear(ARGI(0), 1); RET0; }
B(draw_clear_alpha) { UNUSED; gm_draw_clear(ARGI(0), ARGR(1)); RET0; }
B(draw_primitive_begin_texture) { UNUSED; RET0; }
B(draw_primitive_end) { UNUSED; RET0; }
B(draw_vertex_texture) { UNUSED; RET0; }

/* surfaces */
extern int gm_surface_create(int w, int h);
extern void gm_surface_free(int i);
extern void gm_surface_set_target(int i);
extern void gm_surface_reset_target(void);
extern void gm_draw_surface_general(int id, float left, float top, float w, float h, float x, float y, float xs, float ys, float rot, int32_t c1, int32_t c2, int32_t c3, int32_t c4, float alpha);
B(surface_create) { UNUSED; return VR((gmreal)gm_surface_create(ARGI(0), ARGI(1))); }
B(surface_exists) { UNUSED; int i = ARGI(0); return VR((i >= 0 && i < GM_MAX_SURF && gm_surf[i].exists) ? 1.0f : 0.0f); }
B(surface_free) { UNUSED; gm_surface_free(ARGI(0)); RET0; }
B(surface_set_target) { UNUSED; gm_surface_set_target(ARGI(0)); RET0; }
B(surface_reset_target) { UNUSED; gm_surface_reset_target(); RET0; }
B(surface_get_width) { UNUSED; int i = ARGI(0); return VR((i >= 0 && i < GM_MAX_SURF && gm_surf[i].exists) ? gm_surf[i].w / gm_surf[i].scale : 0.0f); }
B(surface_get_height) { UNUSED; int i = ARGI(0); return VR((i >= 0 && i < GM_MAX_SURF && gm_surf[i].exists) ? gm_surf[i].h / gm_surf[i].scale : 0.0f); }
B(surface_get_texture) { UNUSED; return VR(ARGR(0)); }
B(surface_save) { UNUSED; RET0; }
B(draw_surface) { UNUSED; int c = 0xFFFFFF; gm_draw_surface_general(ARGI(0), 0, 0, -1, -1, ARGR(1), ARGR(2), 1, 1, 0, c, c, c, c, ds.alpha); RET0; }
B(draw_surface_ext) { UNUSED; int c = ARGI(6); gm_draw_surface_general(ARGI(0), 0, 0, -1, -1, ARGR(1), ARGR(2), ARGR(3), ARGR(4), ARGR(5), c, c, c, c, ARGR(7)); RET0; }
B(draw_surface_stretched) {
    UNUSED;
    int id = ARGI(0);
    if (id < 0 || id >= GM_MAX_SURF || !gm_surf[id].exists) RET0;
    float sw = gm_surf[id].w / gm_surf[id].scale, sh = gm_surf[id].h / gm_surf[id].scale;
    int c = 0xFFFFFF;
    gm_draw_surface_general(id, 0, 0, sw, sh, ARGR(1), ARGR(2), ARGR(3) / sw, ARGR(4) / sh, 0, c, c, c, c, ds.alpha);
    RET0;
}
B(draw_surface_part_ext) {
    UNUSED; int c = ARGI(9);
    gm_draw_surface_general(ARGI(0), ARGR(1), ARGR(2), ARGR(3), ARGR(4), ARGR(5), ARGR(6), ARGR(7), ARGR(8), 0, c, c, c, c, ARGR(10));
    RET0;
}

/* ------------------------------------------------------------ sprites (dynamic) */
#define MAX_DYNSPR 8
typedef struct { int used; int w, h; uint16_t* px; float scale; } DynSpr;
static DynSpr dynspr[MAX_DYNSPR];
extern uint16_t* gm_capture_px; extern float gm_capture_scale;
int gm_dynspr_src(int id, int img, TexSrc* s) {
    (void)img;
    int k = id - GM_NUM_SPRITES;
    if (k < 0 || k >= MAX_DYNSPR || !dynspr[k].used) return 0;
    memset(s, 0, sizeof *s);
    s->spx = dynspr[k].px; s->w = s->tw = dynspr[k].w; s->h = s->th = dynspr[k].h;
    return 1;
}
int gm_dynspr_info(int id, int* w, int* h, float* scale) {
    int k = id - GM_NUM_SPRITES;
    if (k < 0 || k >= MAX_DYNSPR || !dynspr[k].used) return 0;
    *w = dynspr[k].w; *h = dynspr[k].h; *scale = dynspr[k].scale; return 1;
}
static int dynspr_new(int w, int h, const uint16_t* px, float scale) {
    for (int k = 0; k < MAX_DYNSPR; k++) if (!dynspr[k].used) {
        dynspr[k].used = 1; dynspr[k].w = w; dynspr[k].h = h; dynspr[k].scale = scale;
        dynspr[k].px = (uint16_t*)malloc(w * h * 2);
        if (!dynspr[k].px) { gm_oom_note((uint32_t)(w * h * 2)); dynspr[k].used = 0; return -1; }   /* v2.3 OOM */
        memcpy(dynspr[k].px, px, w * h * 2);
        return GM_NUM_SPRITES + k;
    }
    return -1;
}
B(screen_save) { UNUSED; plat_screen_capture(); RET0; }
B(sprite_add) {
    UNUSED;
    /* only used for the pause screenshot */
    if (!gm_capture_px) return VR(-1);
    return VR((gmreal)dynspr_new(256, 192, gm_capture_px, gm_capture_scale));
}
B(sprite_create_from_surface) {
    UNUSED;
    int id = ARGI(0);
    if (id < 0 || id >= GM_MAX_SURF || !gm_surf[id].exists) return VR(-1);
    gm_surface_flatten(id);
    return VR((gmreal)dynspr_new(gm_surf[id].w, gm_surf[id].h, gm_surf[id].px, gm_surf[id].scale));
}
B(sprite_delete) {
    UNUSED; int k = ARGI(0) - GM_NUM_SPRITES;
    if (k >= 0 && k < MAX_DYNSPR && dynspr[k].used) { free(dynspr[k].px); memset(&dynspr[k], 0, sizeof(DynSpr)); }
    RET0;
}
B(sprite_exists) { UNUSED; int s = ARGI(0); int w, h; float sc; return VR((spr_exists(s) || gm_dynspr_info(s, &w, &h, &sc)) ? 1.0f : 0.0f); }
B(sprite_get_number) { UNUSED; int s = ARGI(0); return VR(spr_exists(s) ? (gmreal)pak_sprites[s].nframes : 1.0f); }
B(sprite_get_width) { UNUSED; int s = ARGI(0); int w, h; float sc; if (gm_dynspr_info(s, &w, &h, &sc)) return VR(w / sc); return VR(spr_exists(s) ? (gmreal)pak_sprites[s].w : 0.0f); }
B(sprite_get_height) { UNUSED; int s = ARGI(0); int w, h; float sc; if (gm_dynspr_info(s, &w, &h, &sc)) return VR(h / sc); return VR(spr_exists(s) ? (gmreal)pak_sprites[s].h : 0.0f); }
B(sprite_get_name) { UNUSED; int s = ARGI(0); return v_strz(spr_exists(s) ? gm_sprite_names[s] : "<undefined>"); }
B(sprite_save) { UNUSED; RET0; }

/* ------------------------------------------------------------ tiles */
extern PakRoomTile* gm_tiles; extern int gm_ntiles; extern uint8_t* gm_tile_deleted;
static uint8_t layer_hidden_dummy;
B(tile_layer_hide) { UNUSED; (void)layer_hidden_dummy; RET0; }
B(tile_layer_show) { UNUSED; RET0; }
B(tile_layer_find) {
    UNUSED; int depth = ARGI(0); float x = ARGR(1), y = ARGR(2);
    for (int i = 0; i < gm_ntiles; i++) {
        PakRoomTile* t = &gm_tiles[i];
        if (gm_tile_deleted[i] || t->depth != depth) continue;
        if (x >= t->x && x < t->x + t->w * t->xs && y >= t->y && y < t->y + t->h * t->ys) return VR((gmreal)t->id);
    }
    return VR(-1);
}
B(tile_exists) { UNUSED; int id = ARGI(0); for (int i = 0; i < gm_ntiles; i++) if (gm_tiles[i].id == id && !gm_tile_deleted[i]) return VR(1); RET0; }
B(tile_delete) {
    UNUSED; int id = ARGI(0);
    for (int i = 0; i < gm_ntiles; i++) if (gm_tiles[i].id == id && !gm_tile_deleted[i]) {
        gm_tile_deleted[i] = 1;
        if (gm_tiles[i].depth >= 1000) gm_bg_build();
    }
    RET0;
}

/* ------------------------------------------------------------ ds_list */
typedef struct { int used; Value* v; int n, cap; } DsList;
#define MAX_DS 256
static DsList dsl[MAX_DS];
void gm_ds_reset_all(void) {
    for (int i = 0; i < MAX_DS; i++) if (dsl[i].used) {
        for (int k = 0; k < dsl[i].n; k++) v_release(dsl[i].v[k]);
        free(dsl[i].v); memset(&dsl[i], 0, sizeof(DsList));
    }
}
void gm_ds_list_free(int i) { if (i >= 0 && i < MAX_DS && dsl[i].used) { for (int k = 0; k < dsl[i].n; k++) v_release(dsl[i].v[k]); free(dsl[i].v); memset(&dsl[i], 0, sizeof(DsList)); } }   /* v1.0 perf */
int gm_ds_live(int* elems) { int n = 0, e = 0; for (int i = 0; i < MAX_DS; i++) if (dsl[i].used) { n++; e += dsl[i].cap; } if (elems) *elems = e; return n; }   /* v1.0 perf: PC memlog */
static DsList* getl(Value id) { int i = (int)R(id); return (i >= 0 && i < MAX_DS && dsl[i].used) ? &dsl[i] : NULL; }
B(ds_list_create) { UNUSED; for (int i = 0; i < MAX_DS; i++) if (!dsl[i].used) { dsl[i].used = 1; dsl[i].n = 0; return VR((gmreal)i); } return VR(-1); }
B(ds_list_destroy) {
    UNUSED; DsList* l = getl(ARGV(0)); if (!l) RET0;
    for (int k = 0; k < l->n; k++) v_release(l->v[k]);
    free(l->v); memset(l, 0, sizeof *l); RET0;
}
B(ds_list_clear) { UNUSED; DsList* l = getl(ARGV(0)); if (!l) RET0; for (int k = 0; k < l->n; k++) v_release(l->v[k]); l->n = 0; RET0; }
B(ds_list_add) {
    UNUSED; DsList* l = getl(ARGV(0)); if (!l) RET0;
    for (int a = 1; a < argc; a++) {
        if ((l->n >= l->cap || !l->v) && !GM_GROWM(l->v, l->cap, l->n + 1, Value, 16)) break;   /* v2.3 OOM */
        l->v[l->n] = VR(0); VSET(&l->v[l->n], argv[a]); l->n++;
    }
    RET0;
}
B(ds_list_delete) {
    UNUSED; DsList* l = getl(ARGV(0)); int p = ARGI(1); if (!l || p < 0 || p >= l->n) RET0;
    v_release(l->v[p]); memmove(&l->v[p], &l->v[p + 1], (l->n - p - 1) * sizeof(Value)); l->n--; RET0;
}
B(ds_list_size) { UNUSED; DsList* l = getl(ARGV(0)); return VR(l ? (gmreal)l->n : 0.0f); }
B(ds_list_find_value) { UNUSED; return ds_list_get(ARGV(0), ARGR(1)); }
B(ds_list_shuffle) {
    UNUSED; DsList* l = getl(ARGV(0)); if (!l) RET0;
    for (int i = l->n - 1; i > 0; i--) { int j = gm_rand() % (i + 1); Value t = l->v[i]; l->v[i] = l->v[j]; l->v[j] = t; }
    RET0;
}
static int asc_cmp(const void* a, const void* b) { return v_cmp(*(const Value*)a, *(const Value*)b); }
static int desc_cmp(const void* a, const void* b) { return -v_cmp(*(const Value*)a, *(const Value*)b); }
B(ds_list_sort) { UNUSED; DsList* l = getl(ARGV(0)); if (!l) RET0; qsort(l->v, l->n, sizeof(Value), ARGI(1) ? asc_cmp : desc_cmp); RET0; }
Value ds_list_get(Value id, gmreal i) { DsList* l = getl(id); int k = (int)i; if (!l || k < 0 || k >= l->n) return VR(0); return l->v[k]; }
void ds_list_set(Value id, gmreal i, Value v) {
    DsList* l = getl(id); int k = (int)i; if (!l || k < 0) return;
    while (k >= l->n) { Value z = VR(0); Value args[2] = { id, z }; B_ds_list_add(NULL, NULL, 2, args); }
    VSET(&l->v[k], v);
}
Value ds_map_get(Value m, Value k) { (void)m; (void)k; return VR(0); }
void ds_map_set(Value m, Value k, Value v) { (void)m; (void)k; (void)v; }
Value ds_grid_get(Value g, gmreal x, gmreal y) { (void)g; (void)x; (void)y; return VR(0); }
void ds_grid_set(Value g, gmreal x, gmreal y, Value v) { (void)g; (void)x; (void)y; (void)v; }

/* ------------------------------------------------------------ files (virtual fs, persisted) */
typedef struct { char name[64]; uint8_t* data; int size; } VFile;
#define MAX_VF 64
static VFile vfs[MAX_VF];
static VFile* vf_find(const char* nm, int create) {
    for (int i = 0; i < MAX_VF; i++) if (vfs[i].name[0] && !strcmp(vfs[i].name, nm)) return &vfs[i];
    /* try platform storage */
    uint8_t* d = NULL; int sz = 0;
    if (plat_file_read(nm, &d, &sz)) {
        for (int i = 0; i < MAX_VF; i++) if (!vfs[i].name[0]) { strncpy(vfs[i].name, nm, 63); vfs[i].data = d; vfs[i].size = sz; return &vfs[i]; }
        free(d);
    }
    if (!create) return NULL;
    for (int i = 0; i < MAX_VF; i++) if (!vfs[i].name[0]) { strncpy(vfs[i].name, nm, 63); vfs[i].data = NULL; vfs[i].size = 0; return &vfs[i]; }
    return NULL;
}
static int persist_name(const char* nm) {
    /* flag files like "restartmusic" / temp saves stay in RAM */
    return strstr(nm, ".dat") || strstr(nm, ".ini") || strstr(nm, ".cfg") || strstr(nm, ".sav");
}
B(file_exists) {
    UNUSED; char nm[64]; norm_name(ARGS(0), nm, sizeof nm);
    for (int i = 0; i < MAX_VF; i++) if (vfs[i].name[0] && !strcmp(vfs[i].name, nm)) return VR(1);
    if (persist_name(nm) && (plat_file_exists(nm) || vf_find(nm, 0))) return VR(1);   /* vf_find: platform read incl. debug test saves */
    RET0;
}
B(file_delete) {
    UNUSED; char nm[64]; norm_name(ARGS(0), nm, sizeof nm);
    for (int i = 0; i < MAX_VF; i++) if (vfs[i].name[0] && !strcmp(vfs[i].name, nm)) { free(vfs[i].data); memset(&vfs[i], 0, sizeof(VFile)); }
    if (persist_name(nm)) plat_file_delete(nm);
    RET0;
}
typedef struct { int used; VFile* f; int pos; int write; } TFile;
static TFile tf[8];
B(file_text_open_read) {
    UNUSED; char nm[64]; norm_name(ARGS(0), nm, sizeof nm);
    VFile* f = vf_find(nm, 0);
    if (!f) return VR(-1);
    for (int i = 0; i < 8; i++) if (!tf[i].used) { tf[i].used = 1; tf[i].f = f; tf[i].pos = 0; tf[i].write = 0; return VR((gmreal)i); }
    return VR(-1);
}
B(file_text_open_write) {
    UNUSED; char nm[64]; norm_name(ARGS(0), nm, sizeof nm);
    VFile* f = vf_find(nm, 1);
    if (!f) return VR(-1);
    free(f->data); f->data = NULL; f->size = 0;
    for (int i = 0; i < 8; i++) if (!tf[i].used) { tf[i].used = 1; tf[i].f = f; tf[i].pos = 0; tf[i].write = 1; return VR((gmreal)i); }
    return VR(-1);
}
static TFile* gettf(Value v) { int i = (int)R(v); return (i >= 0 && i < 8 && tf[i].used) ? &tf[i] : NULL; }
static void vf_append(VFile* f, const char* s, int n) {
    if (!GM_REALLOC(f->data, f->size + n + 1)) return;   /* v2.3 OOM: the line is not appended */
    memcpy(f->data + f->size, s, n); f->size += n; f->data[f->size] = 0;
}
B(file_text_close) {
    UNUSED; TFile* t = gettf(ARGV(0)); if (!t) RET0;
    if (t->write && persist_name(t->f->name)) plat_file_write(t->f->name, t->f->data, t->f->size);
    t->used = 0; RET0;
}
B(file_text_write_string) { UNUSED; TFile* t = gettf(ARGV(0)); if (!t || !t->write) RET0; const char* s = tostr(ARGV(1)); vf_append(t->f, s, (int)strlen(s)); RET0; }
B(file_text_writeln) { UNUSED; TFile* t = gettf(ARGV(0)); if (!t || !t->write) RET0; vf_append(t->f, "\r\n", 2); RET0; }
B(file_text_eof) { UNUSED; TFile* t = gettf(ARGV(0)); if (!t) return VR(1); return VR(t->pos >= t->f->size ? 1.0f : 0.0f); }
B(file_text_readln) {
    UNUSED; TFile* t = gettf(ARGV(0)); if (!t) RET0;
    while (t->pos < t->f->size && t->f->data[t->pos] != '\n') t->pos++;
    if (t->pos < t->f->size) t->pos++;
    RET0;
}
B(file_text_read_string) {
    UNUSED; TFile* t = gettf(ARGV(0)); if (!t) return v_strz("");
    int a = t->pos;
    while (t->pos < t->f->size && t->f->data[t->pos] != '\n' && t->f->data[t->pos] != '\r') t->pos++;
    return v_str((const char*)t->f->data + a, t->pos - a);
}
B(file_text_read_real) {
    UNUSED; TFile* t = gettf(ARGV(0)); if (!t) RET0;
    while (t->pos < t->f->size && isspace(t->f->data[t->pos])) t->pos++;
    char buf[64]; int k = 0;
    while (t->pos < t->f->size && k < 63 && (isdigit(t->f->data[t->pos]) || strchr("+-.eE", t->f->data[t->pos]))) buf[k++] = (char)t->f->data[t->pos++];
    buf[k] = 0;
    return VR((gmreal)atof(buf));
}

/* ------------------------------------------------------------ external / misc stubs */
B(external_define) { UNUSED; RET0; }
B(external_call) { UNUSED; RET0; }
B(external_free) { UNUSED; RET0; }

/* ------------------------------------------------------------ audio */
#define MAX_PLAY 32
typedef struct { int snd; int handle; } Playing;
static Playing playing[MAX_PLAY];
static int next_handle = 1000000;
#define STREAM_BASE 50000
#define MAX_STREAMS 16
static char stream_names[MAX_STREAMS][64];
static float stream_gain[MAX_STREAMS];
static int music_stream = -1;
static float snd_gain[GM_NUM_SOUNDS > 0 ? GM_NUM_SOUNDS : 1];
static int snd_gain_init;

gmreal F_audio_play_sound(gmreal sndf, gmreal prio, gmreal loop) {
    (void)prio;
    int snd = (int)sndf;
    if (snd >= STREAM_BASE && snd < STREAM_BASE + MAX_STREAMS) {
        int k = snd - STREAM_BASE;
        music_stream = k;
        plat_music_play(stream_names[k], loop > 0.5f);
        plat_music_volume(stream_gain[k]);
        return (gmreal)snd;
    }
    if (snd < 0 || snd >= GM_NUM_SOUNDS) return -1;
    if (!snd_gain_init) { for (int i = 0; i < GM_NUM_SOUNDS; i++) snd_gain[i] = 1; snd_gain_init = 1; }
    if (loop < 0.5f) {   /* v1.7: one start per sound per step, at most 4 one-shot starts per step (a 16-pellet volley is one bang, not 16) */
        static uint32_t last[GM_NUM_SOUNDS]; static uint32_t lf; static int nstart;
        if (lf != gm_frame) { lf = gm_frame; nstart = 0; }
        if (last[snd] == gm_frame + 1u || nstart >= 4) return (gmreal)next_handle++;
        last[snd] = gm_frame + 1u; nstart++;
    }
    int h = next_handle++;
    int slot = -1;
    for (int i = 0; i < MAX_PLAY; i++) if (!playing[i].handle || !plat_sound_playing(playing[i].handle)) { slot = i; break; }
    if (slot < 0) slot = h % MAX_PLAY;
    if (playing[slot].handle) plat_sound_stop(playing[slot].handle);
    playing[slot].snd = snd; playing[slot].handle = h;
    plat_sound_play(snd, loop > 0.5f, snd_gain[snd], h);
    return (gmreal)h;
}
gmreal F_audio_is_playing(gmreal sndf) {
    int s = (int)sndf;
    if (s >= STREAM_BASE && s < STREAM_BASE + MAX_STREAMS) return (music_stream == s - STREAM_BASE) ? 1.0f : 0.0f;
    for (int i = 0; i < MAX_PLAY; i++) {
        if (!playing[i].handle) continue;
        if ((playing[i].snd == s || playing[i].handle == s) && plat_sound_playing(playing[i].handle)) return 1;
    }
    return 0;
}
void F_audio_stop_sound(gmreal sndf) {
    int s = (int)sndf;
    if (s >= STREAM_BASE && s < STREAM_BASE + MAX_STREAMS) { if (music_stream == s - STREAM_BASE) { plat_music_stop(); music_stream = -1; } return; }
    for (int i = 0; i < MAX_PLAY; i++)
        if (playing[i].handle && (playing[i].snd == s || playing[i].handle == s)) { plat_sound_stop(playing[i].handle); playing[i].handle = 0; }
}
B(audio_sound_gain) {
    UNUSED; int s = ARGI(0); float v = ARGR(1); if (v < 0) v = 0; if (v > 1) v = 1;
    if (s >= STREAM_BASE && s < STREAM_BASE + MAX_STREAMS) { stream_gain[s - STREAM_BASE] = v; if (music_stream == s - STREAM_BASE) plat_music_volume(v); RET0; }
    if (s >= 0 && s < GM_NUM_SOUNDS) { if (!snd_gain_init) { for (int i = 0; i < GM_NUM_SOUNDS; i++) snd_gain[i] = 1; snd_gain_init = 1; } snd_gain[s] = v; }
    for (int i = 0; i < MAX_PLAY; i++) if (playing[i].handle && (playing[i].snd == s || playing[i].handle == s)) plat_sound_gain(playing[i].handle, v);
    RET0;
}
B(audio_create_stream) {
    UNUSED; char nm[64]; norm_name(ARGS(0), nm, sizeof nm);
    /* v0.7 music fix: a NEW id per call like GMS. sxeasy_play does create(new) -> play -> destroy(lastsong); with a
       shared id per name, replaying the current song destroyed (= stopped) the stream it had just started. */
    for (int k = 0; k < MAX_STREAMS; k++) if (!stream_names[k][0]) { strcpy(stream_names[k], nm); stream_gain[k] = 1; return VR((gmreal)(STREAM_BASE + k)); }
    for (int k = 0; k < MAX_STREAMS; k++) if (k != music_stream && !strcmp(stream_names[k], nm)) return VR((gmreal)(STREAM_BASE + k));
    for (int k = 0; k < MAX_STREAMS; k++) if (k != music_stream) { strcpy(stream_names[k], nm); stream_gain[k] = 1; return VR((gmreal)(STREAM_BASE + k)); }
    return VR(-1);
}
B(audio_destroy_stream) {
    UNUSED; int s = ARGI(0) - STREAM_BASE;
    if (s >= 0 && s < MAX_STREAMS) { if (music_stream == s) { plat_music_stop(); music_stream = -1; } stream_names[s][0] = 0; }
    RET0;
}
B(sound_play) { UNUSED; F_audio_play_sound(ARGR(0), 0, 0); RET0; }
B(sound_exists) { UNUSED; int s = ARGI(0); return VR((s >= 0 && s < GM_NUM_SOUNDS) ? 1.0f : 0.0f); }
B(sound_get_name) { UNUSED; int s = ARGI(0); return v_strz((s >= 0 && s < GM_NUM_SOUNDS) ? gm_sound_names[s] : "<undefined>"); }
void gm_audio_update(void) {
#ifdef __NDS__
    extern void plat_music_update(void);
    plat_music_update();               /* top up the music stream ring (runtime/plat_music.c) */
#endif
}

/* ------------------------------------------------------------ input */
InputState gm_in;
int gm_keyboard_lastkey;
void gm_clear_input_edges(void) {
    /* v2.6: prevent buttons held across death/restart from firing a spurious press/attack on respawn frame 1 */
    memcpy(gm_in.key_prev, gm_in.key, sizeof gm_in.key);
    memcpy(gm_in.mb_prev, gm_in.mb, sizeof gm_in.mb);
    gm_in.key_prev['R'] = 1; gm_in.key['R'] = 0;
    gm_in.key_prev[32] = 1;  gm_in.key[32] = 0;
    gm_in.mb_prev[1] = 1;    gm_in.mb[1] = 0;
    gm_in.mb_prev[2] = 1;    gm_in.mb[2] = 0;
}
void gm_input_update(void) {
    memcpy(gm_in.key_prev, gm_in.key, sizeof gm_in.key);
    memcpy(gm_in.mb_prev, gm_in.mb, sizeof gm_in.mb);
    plat_poll_input(&gm_in);
    for (int k = 2; k < 256; k++) if (gm_in.key[k] && !gm_in.key_prev[k]) gm_keyboard_lastkey = k;
    ds_cursor_update();                /* v0.7 ui: clamped gameplay cursor (display_mouse_* / mouse_x/y) */
}
gmreal F_keyboard_check_direct(gmreal k) { int i = (int)k; if (i == 1) { for (int j = 2; j < 256; j++) if (gm_in.key[j]) return 1; return 0; } return (i > 1 && i < 256 && gm_in.key[i]) ? 1.0f : 0.0f; }
gmreal F_keyboard_check(gmreal k) { return F_keyboard_check_direct(k); }
gmreal F_keyboard_check_pressed(gmreal k) {
    int i = (int)k;
    if (i == 1) { for (int j = 2; j < 256; j++) if (gm_in.key[j] && !gm_in.key_prev[j]) return 1; return 0; }
    return (i > 1 && i < 256 && gm_in.key[i] && !gm_in.key_prev[i]) ? 1.0f : 0.0f;
}
gmreal F_mouse_check_button(gmreal b) { int i = (int)b; if (i == -1) return (gm_in.mb[1] || gm_in.mb[2] || gm_in.mb[3]) ? 1.0f : 0.0f; return (i >= 1 && i <= 3 && gm_in.mb[i]) ? 1.0f : 0.0f; }
gmreal F_mouse_check_button_pressed(gmreal b) { int i = (int)b; return (i >= 1 && i <= 3 && gm_in.mb[i] && !gm_in.mb_prev[i]) ? 1.0f : 0.0f; }

/* ------------------------------------------------------------ builtin global vars */
gmreal gm_gvar_r(int id) {
    switch (id) {
    case BG_room: return (gmreal)gm_room;
    case BG_room_width: return (gmreal)gm_room_width;
    case BG_room_height: return (gmreal)gm_room_height;
    case BG_room_persistent: return (gmreal)gm_room_persistent_flag;
    case BG_room_first: return 0;
    case BG_room_last: return (gmreal)(GM_NUM_ROOMS - 1);
    case BG_room_speed: return (gmreal)gm_room_speed;
    case BG_view_enabled: return (gmreal)gm_view_enabled;
    case BG_view_current: { extern int gm_view_current; return (gmreal)gm_view_current; }   /* v0.7 LEVELS-C */
    case BG_mouse_x: {
        /* world position under the stylus/cursor (view 0) */
        /* gfx v0.5: exact inverse of the shown projection (1:1 gameplay zoom / stretched menus, rotation) */
        if (ds_cur_on) return ds_cwx;  /* v0.7 ui: gameplay = the (clamped) drawn cursor */
        float wx, wy; gm_screen_to_world(gm_in.mouse_dx, gm_in.mouse_dy, &wx, &wy);
        return wx;
    }
    case BG_mouse_y: {
        if (ds_cur_on) return ds_cwy;
        float wx, wy; gm_screen_to_world(gm_in.mouse_dx, gm_in.mouse_dy, &wx, &wy);
        return wy;
    }
    case BG_current_time: return (gmreal)plat_ticks_ms();
    case BG_keyboard_lastkey: return (gmreal)gm_keyboard_lastkey;
    case BG_background_showcolor: return (gmreal)gm_room_showcolour;
    case BG_background_color: case BG_background_colour: return (gmreal)gm_room_colour;
    case BG_instance_count: return (gmreal)gm_instance_count;
    case BG_fps: case BG_fps_real: return 60;
    case BG_os_type: return 0;
    }
    return 0;
}
Value gm_gvar_get(int id) {
    switch (id) {
    case BG_working_directory: case BG_program_directory: case BG_temp_directory: return v_strz("");
    case BG_room_caption: case BG_keyboard_string: return v_strz("");
    }
    return VR(gm_gvar_r(id));
}
void gm_gvar_set(int id, Value v) {
    gmreal r = R(v);
    switch (id) {
    case BG_room: gm_room_goto((int)r); break;
    case BG_room_persistent: gm_room_persistent_flag = (int)r; gm_room_set_persistent(gm_room, (int)r); break;
    case BG_room_speed: gm_room_speed = (int)r; break;
    case BG_view_enabled: gm_view_enabled = (int)r; break;
    case BG_keyboard_lastkey: gm_keyboard_lastkey = (int)r; break;
    case BG_background_showcolor: gm_room_showcolour = (int)r; break;
    case BG_background_color: case BG_background_colour: gm_room_colour = (int)r; break;
    }
}

#if defined(__NDS__) || defined(__3DS__)
extern void plat_fatal(const char* msg);
void gm_fatal(const char* msg) { plat_fatal(msg); }
#else
void gm_fatal(const char* msg) { plat_log("FATAL: %s\n", msg); for (;;) plat_frame_wait(); }
#endif

/* native sleep(ms): the GML version busy-waits on current_time, which only advances between frames here
   (each call spun 200000 loop-guard iterations: ~0.3 s freezes on the DS during date/rewind screens).
   Frame pacing already provides the pause, so it returns immediately. */
Value N_sleep(Inst* self, Inst* other, int argc, Value* argv) { (void)self; (void)other; (void)argc; (void)argv; return VR(0); }
