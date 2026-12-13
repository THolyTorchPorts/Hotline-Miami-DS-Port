/* lrfront.c - minimal headless libretro frontend (Windows) used to run the DS ROM in the melonDS libretro core,
   read the game's RAM log ring ("HMDBGLG6", plat_nds.c hm_ramlog) and dump screenshots.

   gcc -O2 -o build/tools/lrfront.exe tools/lrfront.c
   lrfront core.dll rom.nds frames [-s sysdir] [-o key=value]... [-i script] [-p every outprefix] [-l logfile]
     script lines: "frame BUTTON 0|1"  (A B SELECT START RIGHT LEFT UP DOWN R L X Y)
                   "frame TOUCH x y" / "frame UNTOUCH"
     -p N prefix : write the screen (both screens stacked, PPM) every N frames to prefix%05d.ppm */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define RETRO_ENVIRONMENT_EXPERIMENTAL 0x10000
typedef struct { const char* key; const char* value; } retro_variable;
struct retro_game_info { const char* path; const void* data; size_t size; const char* meta; };
struct retro_system_info { const char* library_name; const char* library_version; const char* valid_extensions; unsigned char need_fullpath; unsigned char block_extract; };
struct retro_game_geometry { unsigned base_width, base_height, max_width, max_height; float aspect_ratio; };
struct retro_system_timing { double fps, sample_rate; };
struct retro_system_av_info { struct retro_game_geometry geometry; struct retro_system_timing timing; };
typedef void (*retro_log_printf_t)(int level, const char* fmt, ...);
struct retro_log_callback { retro_log_printf_t log; };

static char sysdir[512] = ".", savedir[512] = ".";
static char* opt_k[64]; static char* opt_v[64]; static int nopt;
static int pixfmt = 0;   /* 0 = 0RGB1555, 1 = XRGB8888, 2 = RGB565 */
static unsigned vw, vh; static uint8_t* vbuf; static size_t vpitch;
static int btn[16]; static int touch_on, touch_x, touch_y;
static int core_opts_ver = 0;

static void logcb(int level, const char* fmt, ...) { (void)level; va_list ap; va_start(ap, fmt); if (getenv("LR_LOG")) vfprintf(stderr, fmt, ap); va_end(ap); }

static int env_cb(unsigned cmd, void* data) {
    switch (cmd) {
    case 3: *(int*)data = 1; return 1;                       /* GET_CAN_DUPE */
    case 9: *(const char**)data = sysdir; return 1;          /* GET_SYSTEM_DIRECTORY */
    case 31: *(const char**)data = savedir; return 1;        /* GET_SAVE_DIRECTORY */
    case 30: *(const char**)data = savedir; return 1;        /* GET_CONTENT_DIRECTORY */
    case 10: pixfmt = *(int*)data; return 1;                 /* SET_PIXEL_FORMAT */
    case 27: ((struct retro_log_callback*)data)->log = logcb; return 1;
    case 15: { retro_variable* v = (retro_variable*)data;    /* GET_VARIABLE */
        for (int i = 0; i < nopt; i++) if (!strcmp(opt_k[i], v->key)) { v->value = opt_v[i]; return 1; }
        v->value = NULL; return 0; }
    case 17: *(int*)data = 0; return 1;                      /* GET_VARIABLE_UPDATE */
    case 16: return 1;                                       /* SET_VARIABLES */
    case 18: return 1;                                       /* SET_SUPPORT_NO_GAME */
    case 52: *(unsigned*)data = 0; return 1;                 /* GET_CORE_OPTIONS_VERSION: legacy */
    case 51: return 0;
    case 47: *(int*)data = 3; return 1;                      /* GET_AUDIO_VIDEO_ENABLE */
    case 49: *(int*)data = 1; return 1;                      /* fast forwarding */
    default: return 0;
    }
}
static void video_cb(const void* data, unsigned w, unsigned h, size_t pitch) {
    if (!data) return;
    vw = w; vh = h; vpitch = pitch;
    size_t n = pitch * h; vbuf = (uint8_t*)realloc(vbuf, n); memcpy(vbuf, data, n);
}
static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t* d, size_t f) { (void)d; return f; }
static void input_poll_cb(void) {}
static int16_t input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port) return 0;
    if (device == 1) return (id < 16) ? btn[id] : 0;            /* JOYPAD */
    if (device == 6) {                                           /* POINTER */
        if (id == 0) return (int16_t)((touch_x * 65535 / 256) - 32768);
        if (id == 1) return (int16_t)((touch_y * 65535 / 192) - 32768);
        if (id == 2) return touch_on;
    }
    return 0;
}

static void save_ppm(const char* path) {
    if (!vbuf) return;
    FILE* f = fopen(path, "wb"); if (!f) return;
    fprintf(f, "P6\n%u %u\n255\n", vw, vh);
    for (unsigned y = 0; y < vh; y++) for (unsigned x = 0; x < vw; x++) {
        uint8_t rgb[3];
        if (pixfmt == 1) { uint32_t p = ((uint32_t*)(vbuf + y * vpitch))[x]; rgb[0] = p >> 16; rgb[1] = p >> 8; rgb[2] = p; }
        else if (pixfmt == 2) { uint16_t p = ((uint16_t*)(vbuf + y * vpitch))[x]; rgb[0] = (p >> 11) << 3; rgb[1] = ((p >> 5) & 63) << 2; rgb[2] = (p & 31) << 3; }
        else { uint16_t p = ((uint16_t*)(vbuf + y * vpitch))[x]; rgb[0] = ((p >> 10) & 31) << 3; rgb[1] = ((p >> 5) & 31) << 3; rgb[2] = (p & 31) << 3; }
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

typedef struct { int frame; int kind; int id; int a, b; } Ev;   /* kind 0 = button, 1 = touch, 2 = untouch */
static Ev* evs; static int nev;
static const char* bnames[] = { "B", "Y", "SELECT", "START", "UP", "DOWN", "LEFT", "RIGHT", "A", "X", "L", "R" };   /* libretro joypad ids */

int main(int argc, char** argv) {
    if (argc < 4) { fprintf(stderr, "usage: lrfront core.dll rom.nds frames [-s sysdir] [-o k=v] [-i script] [-p N prefix] [-l log]\n"); return 1; }
    const char *script = NULL, *prefix = NULL, *logf = NULL; int every = 0;
    for (int i = 4; i < argc; i++) {
        if (!strcmp(argv[i], "-s") && i + 1 < argc) { strncpy(sysdir, argv[++i], 511); strncpy(savedir, sysdir, 511); }
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) { char* e = strchr(argv[++i], '='); if (e) { *e = 0; opt_k[nopt] = argv[i]; opt_v[nopt++] = e + 1; } }
        else if (!strcmp(argv[i], "-i") && i + 1 < argc) script = argv[++i];
        else if (!strcmp(argv[i], "-p") && i + 2 < argc) { every = atoi(argv[++i]); prefix = argv[++i]; }
        else if (!strcmp(argv[i], "-l") && i + 1 < argc) logf = argv[++i];
    }
    if (script) { FILE* f = fopen(script, "r"); char line[256];
        while (f && fgets(line, sizeof line, f)) { Ev e = {0}; char k[32]; int a = 0, b = 0;
            if (sscanf(line, "%d %31s %d %d", &e.frame, k, &a, &b) < 2) continue;
            if (!strcmp(k, "TOUCH")) { e.kind = 1; e.a = a; e.b = b; }
            else if (!strcmp(k, "UNTOUCH")) e.kind = 2;
            else { e.kind = 0; e.id = -1; for (int j = 0; j < 12; j++) if (!strcmp(k, bnames[j])) e.id = j; e.a = a; if (e.id < 0) continue; }
            evs = (Ev*)realloc(evs, (nev + 1) * sizeof(Ev)); evs[nev++] = e; }
        if (f) fclose(f); }
    HMODULE h = LoadLibraryA(argv[1]);
    if (!h) { fprintf(stderr, "cannot load core (%lu)\n", GetLastError()); return 1; }
#define SYM(r, a, n) r (*n)a = (r (*)a)GetProcAddress(h, #n); if (!n) { fprintf(stderr, "missing %s\n", #n); return 1; }
    SYM(void, (void*), retro_set_environment) SYM(void, (void*), retro_set_video_refresh) SYM(void, (void*), retro_set_audio_sample)
    SYM(void, (void*), retro_set_audio_sample_batch) SYM(void, (void*), retro_set_input_poll) SYM(void, (void*), retro_set_input_state)
    SYM(void, (void), retro_init) SYM(int, (const struct retro_game_info*), retro_load_game) SYM(void, (void), retro_run)
    SYM(void, (struct retro_system_info*), retro_get_system_info) SYM(void*, (unsigned), retro_get_memory_data) SYM(size_t, (unsigned), retro_get_memory_size)
    SYM(void, (unsigned, unsigned), retro_set_controller_port_device)
    retro_set_environment(env_cb); retro_set_video_refresh(video_cb); retro_set_audio_sample(audio_cb); retro_set_audio_sample_batch(audio_batch_cb);
    retro_set_input_poll(input_poll_cb); retro_set_input_state(input_state_cb);
    retro_init();
    struct retro_system_info si; retro_get_system_info(&si);
    fprintf(stderr, "core: %s %s need_fullpath=%d\n", si.library_name, si.library_version, si.need_fullpath);
    struct retro_game_info gi = { argv[2], NULL, 0, NULL };
    uint8_t* rom = NULL;
    if (!si.need_fullpath) { FILE* f = fopen(argv[2], "rb"); fseek(f, 0, SEEK_END); gi.size = ftell(f); fseek(f, 0, SEEK_SET); rom = (uint8_t*)malloc(gi.size); fread(rom, 1, gi.size, f); fclose(f); gi.data = rom; }
    if (!retro_load_game(&gi)) { fprintf(stderr, "load_game failed\n"); return 1; }
    retro_set_controller_port_device(0, 1);
    int frames = atoi(argv[3]);
    FILE* lf = logf ? fopen(logf, "wb") : stdout;
    uint32_t lastw = 0; uint8_t* ram = NULL; size_t ramsz = 0; long ringoff = -1;
    for (int fr = 0; fr < frames; fr++) {
        for (int i = 0; i < nev; i++) if (evs[i].frame == fr) {
            if (evs[i].kind == 0) btn[evs[i].id] = evs[i].a;
            else if (evs[i].kind == 1) { touch_on = 1; touch_x = evs[i].a; touch_y = evs[i].b; } else touch_on = 0; }
        retro_run();
        if (prefix && every && fr % every == 0) { char p[512]; snprintf(p, sizeof p, "%s%05d.ppm", prefix, fr); save_ppm(p); }
        if (fr % 30 == 29) {
            if (!ram) { ram = (uint8_t*)retro_get_memory_data(2); ramsz = retro_get_memory_size(2); }
            if (ram && ringoff < 0) { for (size_t o = 0; o + 16 < ramsz; o += 4) if (!memcmp(ram + o, "HMDBGLG6", 8)) { ringoff = (long)o; fprintf(stderr, "ring at +%lx (ram %zu)\n", (long)o, ramsz); break; } }
            if (ram && ringoff >= 0) {
                uint32_t w = *(volatile uint32_t*)(ram + ringoff + 8); const char* ring = (const char*)(ram + ringoff + 12);
                if (w - lastw > 16384) lastw = w - 16384;
                for (; lastw != w; lastw++) fputc(ring[lastw & 16383], lf);
                fflush(lf);
            }
        }
    }
    if (lf != stdout) fclose(lf);
    return 0;
}
