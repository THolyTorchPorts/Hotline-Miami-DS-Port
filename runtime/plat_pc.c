/* plat_pc.c - headless PC test platform (software renderer, scripted input, PPM output) */
#ifndef __NDS__
#include "gm_draw.h"
#include <stdarg.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

static uint16_t fb[256 * 192];
static int frame_no;
static int dump_every = 0, dump_from = 0, max_frames = 600;
static const char* out_dir = "frames";
uint16_t* gm_capture_px; float gm_capture_scale = 1;
static DisplayList last_dl; static int last_K;

/* scripted input: lines "frame key value" (key = name like W,A,S,D,R,L,START,MX,MY,TOUCH) */
typedef struct { int frame; char key[16]; float val; } InEv;
static InEv* evs; static int nev, evpos;
static uint8_t keys[256]; static uint8_t mbs[4]; static float mx = 128, my = 96;

void plat_init(void) {
    const char* e;
    if ((e = getenv("HM_DUMP_EVERY"))) dump_every = atoi(e);
    if ((e = getenv("HM_DUMP_FROM"))) dump_from = atoi(e);
    if ((e = getenv("HM_FRAMES"))) max_frames = atoi(e);
    if ((e = getenv("HM_OUT"))) out_dir = e;
    mkdir(out_dir, 0755);
    if ((e = getenv("HM_INPUT"))) {
        FILE* f = fopen(e, "r");
        if (f) {
            char line[128];
            while (fgets(line, sizeof line, f)) {
                InEv ev; if (sscanf(line, "%d %15s %f", &ev.frame, ev.key, &ev.val) == 3) {
                    evs = (InEv*)realloc(evs, (nev + 1) * sizeof(InEv)); evs[nev++] = ev;
                }
            }
            fclose(f);
        }
    }
}

int plat_running(void) { return frame_no < max_frames; }
void plat_frame_wait(void) { frame_no++; }
int plat_display_w(void) { return 256; }
int plat_display_h(void) { return 192; }
uint32_t plat_ticks_ms(void) { return (uint32_t)(frame_no * 1000 / 60); }

static int keycode(const char* k) {
    if (!strcmp(k, "UP")) return 38; if (!strcmp(k, "DOWN")) return 40; if (!strcmp(k, "LEFT")) return 37; if (!strcmp(k, "RIGHT")) return 39;
    if (!strcmp(k, "ENTER")) return 13; if (!strcmp(k, "ESC")) return 27; if (!strcmp(k, "SPACE")) return 32; if (!strcmp(k, "SHIFT")) return 16;
    if (strlen(k) == 1) return (uint8_t)k[0];
    return 0;
}

/* LEVELS-B v0.7: HM_CHEAT "in:KEY:val" (room-relative scripted input) */
void plat_pc_inject(const char* key, float val) {
    InEv e; memset(&e, 0, sizeof e); e.frame = frame_no; strncpy(e.key, key, 15); e.val = val;
    evs = (InEv*)realloc(evs, (nev + 1) * sizeof(InEv));
    memmove(evs + evpos + 1, evs + evpos, (nev - evpos) * sizeof(InEv)); evs[evpos] = e; nev++;
}

void plat_poll_input(InputState* in) {
    while (evpos < nev && evs[evpos].frame <= frame_no) {
        InEv* e = &evs[evpos++];
        if (!strcmp(e->key, "MX")) mx = e->val;
        else if (!strcmp(e->key, "MY")) my = e->val;
        else if (!strcmp(e->key, "MB1")) mbs[1] = (uint8_t)e->val;
        else if (!strcmp(e->key, "MB2")) mbs[2] = (uint8_t)e->val;
        else if (!strcmp(e->key, "MB3")) mbs[3] = (uint8_t)e->val;
        else if (!strcmp(e->key, "BTNA")) { extern int gm_btn_accept; gm_btn_accept = (int)e->val; }   /* DS A in gameplay */
        else if (!strcmp(e->key, "SKIP")) { extern int gm_btn_skip; if (e->val) gm_btn_skip = 1; }   /* v0.8: DS SKIP touch button */
        else { int k = keycode(e->key); if (k) keys[k] = (uint8_t)e->val; }
    }
    memcpy(in->key, keys, 256);
    memcpy(in->mb, mbs, 4);
    in->mouse_dx = mx; in->mouse_dy = my;
}

static void write_ppm(const char* path, const uint16_t* px) {
    FILE* f = fopen(path, "wb"); if (!f) return;
    fprintf(f, "P6\n256 192\n255\n");
    for (int i = 0; i < 256 * 192; i++) {
        uint16_t p = px[i];
        uint8_t rgb[3] = { (uint8_t)((p & 31) << 3), (uint8_t)(((p >> 5) & 31) << 3), (uint8_t)(((p >> 10) & 31) << 3) };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

void plat_present(DisplayList* dl, int K, RTarget* swbuf) {
    { extern long gm_raster_px_surf, gm_raster_px_screen, gm_raster_ops; extern int gm_room;
      if (getenv("HM_PROF") && frame_no % 30 == 0) fprintf(stderr, "PROF f%d room %d K=%d ops=%d surfpx=%ld scrpx=%ld rops=%ld\n", frame_no, gm_room, K, dl->n, gm_raster_px_surf, gm_raster_px_screen, gm_raster_ops);
      gm_raster_px_surf = gm_raster_px_screen = gm_raster_ops = 0; }
    RTarget t = { 256, 192, fb, NULL, 0, 0, 256, 192 };
    (void)swbuf;
    int start = 0;
    if (K >= 0 && dl->ops[0].op == OP_CLEAR) { raster_op(&t, &dl->ops[0]); start = 1; }
    else raster_world(&t);
    for (int i = start; i < dl->n; i++) raster_op(&t, &dl->ops[i]);
    { static int dlf = -2; if (dlf == -2) { const char* e = getenv("HM_DLDUMP"); dlf = e ? atoi(e) : -1; }
      if (dlf == frame_no) {
        static const char* kn[] = {"none","spr","bg","font","surf","cap","radial","dyn"};
        fprintf(stderr, "DL frame %d n=%d K=%d\n", frame_no, dl->n, K);
        for (int i = 0; i < dl->n; i++) { const DrawOp* o = &dl->ops[i];
          fprintf(stderr, " op%d t=%d blend=%d tex=%s:%d:%d a=%.2f col=%06x,%06x,%06x,%06x v=(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f)", i, o->op, o->blend, kn[o->tex.kind&7], o->tex.id, o->tex.img, o->alpha,
            o->col[0]&0xffffff, o->col[1]&0xffffff, o->col[2]&0xffffff, o->col[3]&0xffffff, o->v[0].x,o->v[0].y,o->v[1].x,o->v[1].y,o->v[2].x,o->v[2].y,o->v[3].x,o->v[3].y);
          if (o->tex.kind == 1) fprintf(stderr, " %s", gm_sprite_names[o->tex.id]);
          fprintf(stderr, "\n"); } } }
    if (dump_every > 0 && frame_no >= dump_from && (frame_no % dump_every) == 0) {
        char path[256]; snprintf(path, sizeof path, "%s/f%05d.ppm", out_dir, frame_no);
        write_ppm(path, fb);
        if (getenv("HM_HUDDUMP")) {   /* v0.6: bottom-screen GUI list rasterized like the DS HUD (black, no minimap) */
            extern DisplayList gm_dl_hud; static uint16_t hb[256 * 192];
            memset(hb, 0, sizeof hb);
            RTarget ht = { 256, 192, hb, NULL, 0, 0, 256, 192 };
            for (int i = 0; i < gm_dl_hud.n; i++) { const DrawOp* o = &gm_dl_hud.ops[i];
                if (o->op == OP_QUAD_TEX && (o->tex.kind == TEX_RADIAL || (o->blend == BLEND_SUB && o->tex.kind == TEX_SPRITE))) continue;
                raster_op(&ht, o); }
            snprintf(path, sizeof path, "%s/h%05d.ppm", out_dir, frame_no);
            write_ppm(path, hb);
        }
    }
    /* keep a copy for screen_save */
    if (last_dl.cap < dl->n) { last_dl.cap = dl->n + 64; last_dl.ops = (DrawOp*)realloc(last_dl.ops, last_dl.cap * sizeof(DrawOp)); }
    memcpy(last_dl.ops, dl->ops, dl->n * sizeof(DrawOp)); last_dl.n = dl->n; last_K = K;
}

void plat_screen_capture(void) {
    if (!gm_capture_px) gm_capture_px = (uint16_t*)malloc(256 * 192 * 2);
    memcpy(gm_capture_px, fb, sizeof fb);
    gm_capture_scale = gm_proj.s;
}

void plat_bg_set(int enabled, int32_t clearcol) { (void)enabled; (void)clearcol; }
void plat_bg_invalidate(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
void plat_sound_play(int snd, int loop, float vol, int handle) { (void)snd; (void)loop; (void)vol; (void)handle; }
void plat_sound_stop(int handle) { (void)handle; }
int plat_sound_playing(int handle) { (void)handle; return 0; }
void plat_sound_gain(int handle, float vol) { (void)handle; (void)vol; }
void plat_music_play(const char* name, int loop) { plat_log("[music] play %s loop=%d\n", name, loop); }
void plat_music_stop(void) { plat_log("[music] stop\n"); }
void plat_music_volume(float v) { static float lv = -1; if (v != lv) { plat_log("[music] vol %.2f\n", v); lv = v; } }

static void save_path(const char* name, char* out, int n) { snprintf(out, n, "%s/save_%s", out_dir, name); }
int plat_file_read(const char* name, uint8_t** data, int* size) {
    char p[256]; save_path(name, p, sizeof p);
    FILE* f = fopen(p, "rb"); if (!f) return 0;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    *data = (uint8_t*)malloc(sz + 1); *size = (int)fread(*data, 1, sz, f); (*data)[*size] = 0;
    fclose(f); return 1;
}
int plat_file_write(const char* name, const uint8_t* data, int size) {
    char p[256]; save_path(name, p, sizeof p);
    FILE* f = fopen(p, "wb"); if (!f) return 0;
    fwrite(data, 1, size, f); fclose(f); return 1;
}
int plat_file_exists(const char* name) { char p[256]; save_path(name, p, sizeof p); return access(p, F_OK) == 0; }
int plat_file_delete(const char* name) { char p[256]; save_path(name, p, sizeof p); return unlink(p) == 0; }

void plat_log(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); }
int plat_frame_no(void) { return frame_no; }
/* LEVELS-A autopilot (gm_lvl_a.c) input injection */
void plat_pc_key(int code, int v) { keys[code & 255] = (uint8_t)v; }
void plat_pc_mb(int b, int v) { mbs[b & 3] = (uint8_t)v; }
void plat_pc_mouse(float x, float y) { mx = x; my = y; }
/* v0.7 ui: clamped gameplay cursor written back (gm_builtins.c ds_cursor_update) */
void plat_set_mouse(float x, float y) { mx = x < 2 ? 2 : x > 253 ? 253 : x; my = y < 2 ? 2 : y > 189 ? 189 : y; }
#endif
