/* gm_rt.h - runtime-internal declarations (not used by generated code) */
#ifndef GM_RT_H
#define GM_RT_H
#include "gm_gen.h"
#include <stdio.h>
#include <stdlib.h>

/* ---------------------------------------------------------------- assets */
typedef struct {
    uint8_t fmt;        /* 0 = 4bpp pal, 1 = 8bpp pal, 2 = A3I5, 3 = A5I3, 4 = direct A1RGB5 */
    uint8_t tw_log, th_log;   /* texture size (log2) */
    uint8_t comp;       /* 1 = LZ77 (type 0x10) compressed */
    uint16_t w, h;      /* used area in texels */
    uint16_t npal;      /* palette entries */
    uint16_t pad2;
    uint32_t pal_off;   /* offset in pak of palette (RGB555) */
    uint32_t data_off;  /* offset of texel data */
    uint32_t data_size;
    uint8_t bx0, by0, bx1, by1;   /* v0.5: inclusive bbox of non-transparent texels (bx1 < bx0: empty) */
} PakFrame;

typedef struct {
    int16_t w, h, xo, yo;
    int16_t nframes;
    int16_t bbl, bbt, bbr, bbb;
    uint8_t colkind, sepmasks, maskfull, tscale_q;  /* tscale = tscale_q / 128 (texels per pixel) */
    uint8_t mip_qx, mip_qy;  /* v0.5: 0 = no mip; else frames[nframes..2*nframes-1] = copy prefiltered at mip_q/128 (x, y) */
    uint32_t frames_off;     /* offset of PakFrame[nframes] (+ mip frames) */
    uint32_t mask_off;       /* offset of mask data (0 = none / full) */
    uint32_t mask_size;
} PakSprite;

typedef struct {
    int16_t w, h;
    uint8_t tscale_q, pad[3];
    uint32_t frame_off;      /* one PakFrame */
    uint32_t rgb_off;        /* full res RGBA5551 image (for tile compositing) */
} PakBackground;

typedef struct {
    int32_t obj; float x, y, xs, ys, rot; uint32_t colour; int32_t code;
} PakRoomInst;
typedef struct {
    int16_t bg; int16_t pad; float x, y; int16_t w, h, xo, yo; int32_t depth; float xs, ys; int32_t id;
} PakRoomTile;
typedef struct {
    uint8_t visible; uint8_t pad[3];
    float xview, yview, wview, hview, xport, yport, wport, hport, hborder, vborder, hspeed, vspeed;
    int32_t obj;
} PakView;
typedef struct {
    int32_t width, height, speed, persistent, colour, showcolour, enable_views;
    PakView views[8];
    int32_t ninst, ntiles;
    uint32_t inst_off, tile_off;
} PakRoom;

typedef struct {
    int16_t ch, x, y, w, h, shift, offset, pad;
} PakGlyph;
typedef struct {
    int16_t first, last;
    int16_t nglyph; int16_t size;
    uint32_t glyph_off;      /* PakGlyph[] */
    uint32_t frame_off;      /* PakFrame for the font atlas (pre-scaled) */
    uint8_t tscale_q; uint8_t mip_qx, mip_qy, pad;
    uint32_t mip_off;        /* v0.5: PakFrame of the atlas prefiltered at mip_q/128 (menus / GUI scale) */
} PakFont;

typedef struct {
    uint32_t off, size;      /* raw pcm data (8 or 16 bit) */
    uint32_t rate;
    uint8_t bits, loop, pad[2];
    float volume;
} PakSound;

typedef struct {
    char magic[4];
    uint32_t version;
    uint32_t nsprites, sprites_off;
    uint32_t nbgs, bgs_off;
    uint32_t nrooms, rooms_off;
    uint32_t nfonts, fonts_off;
    uint32_t nsounds, sounds_off;
    float render_scale;
} PakHeader;

int  pak_open(const char* path);
static inline uint32_t frame_raw_size(const PakFrame* fr) {
    static const uint8_t bpp[5] = { 4, 8, 8, 8, 16 };
    return ((uint32_t)1 << fr->tw_log) * ((uint32_t)1 << fr->th_log) * bpp[fr->fmt > 4 ? 1 : fr->fmt] / 8;
}
const void* gm_frame_data(const PakFrame* fr);   /* decompressed texel data (cached) */
void pak_read(uint32_t off, void* dst, uint32_t size);
void* pak_load(uint32_t off, uint32_t size);   /* malloc+read */
extern PakHeader pak_hdr;
extern PakSprite* pak_sprites;
extern PakBackground* pak_bgs;
extern PakRoom* pak_rooms;
extern PakFont* pak_fonts;
extern PakSound* pak_sounds;
extern float gm_render_scale;

/* sprite runtime info */
typedef struct {
    PakFrame* frames;          /* loaded on demand */
    uint8_t* mask;             /* loaded on demand */
    int mask_stride, mask_count;
} SpriteRT;
extern SpriteRT* spr_rt;
PakFrame* spr_frame(int spr, int img);
PakFrame* spr_frame_mip(int spr, int img, int mip);   /* mip=1: prefiltered small copy (falls back to main) */
const uint8_t* spr_mask(int spr, int img);   /* NULL if full rect */
static inline int spr_exists(int s) { return s >= 0 && s < GM_NUM_SPRITES; }

/* ------------------------------------------------------------- instances */
extern Inst* gm_inst_head;
extern Inst* gm_inst_tail;
extern Inst* gm_obj_head[GM_NUM_OBJECTS];
extern int gm_instance_count;
extern int16_t* gm_obj_desc[GM_NUM_OBJECTS];     /* -1 terminated list of obj + descendants */
extern int gm_obj_desc_n[GM_NUM_OBJECTS];
extern int32_t gm_obj_subtree_n[GM_NUM_OBJECTS];   /* linked instances of the object and its descendants */
int gm_obj_is(int obj, int ancestor);
Inst* gm_create_instance(gmreal x, gmreal y, int obj, Inst* creator, int run_create, int32_t forced_id);
void gm_remove_destroyed(void);
void gm_perform_event(Inst* self, Inst* other, int type, int num);
GMEventFn gm_event_fn(int obj, int type, int num);
void gm_event_perform_obj(Inst* self, Inst* other, int obj, int type, int num);
int  gm_has_event(int obj, int type, int num);
void gm_runtime_init(void);
void gm_game_start(void);
void gm_step(void);
void gm_draw_frame(void);
int  gm_room_pending(void);

/* rooms */
extern int gm_room;
extern int gm_room_width, gm_room_height, gm_room_speed, gm_room_persistent_flag;
extern int gm_room_colour, gm_room_showcolour, gm_view_enabled;
extern int gm_new_room;        /* -1 none */
extern int gm_restart_game;
void gm_room_goto(int r);
void gm_do_room_change(void);
void gm_room_set_persistent(int r, int p);
void gm_room_set_view(int room, int vind, int vis, float xv, float yv, float wv, float hv, float xp, float yp, float wp, float hp, float hb, float vb, float hs, float vs, int obj);
int  gm_game_save_slot(const char* name);
int  gm_game_load_slot(const char* name);
extern int gm_game_load_pending;
extern char gm_game_load_name[128];

/* bbox / collisions */
typedef struct { int l, t, r, b; } IBox;
int  gm_inst_bbox(Inst* in, IBox* bb);    /* returns 0 if no mask */
int  gm_collide(Inst* a, Inst* b);
int  gm_collide_at(Inst* a, gmreal x, gmreal y, Inst* b);
Inst* gm_instance_place(Inst* self, gmreal x, gmreal y, int obj);
int  gm_collision_point_inst(Inst* in, gmreal px, gmreal py, int prec);
int  gm_collision_rect_inst(Inst* in, gmreal x1, gmreal y1, gmreal x2, gmreal y2, int prec);
int  gm_collision_line_inst(Inst* in, gmreal x1, gmreal y1, gmreal x2, gmreal y2, int prec);
int  gm_collision_circle_inst(Inst* in, gmreal x, gmreal y, gmreal r, int prec);
void gm_handle_collisions(void);

/* ------------------------------------------------------------- drawing */
typedef struct {
    int32_t color; float alpha; int blend; int font; int halign, valign;
    int fog; int32_t fog_color;
    int surface_target;   /* -1 = screen */
} DrawState;
extern DrawState ds;
/* projection: world -> screen */
typedef struct { float cx, cy, s, cosa, sina, sx0, sy0; float x, y, w, h, angle;
    float m00, m01, m10, m11, tx, ty; int rot; } Proj;   /* screen = M * world + t (rot: M has off-diagonal terms) */
extern Proj gm_proj;
void gm_set_projection(float x, float y, float w, float h, float angle);
void gm_view_projection(int v);
void gm_draw_sprite_general(int spr, int img, float x, float y, float xs, float ys, float rot, int32_t col, float alpha);
void gm_draw_text(float x, float y, const char* s, float xs, float ys, float angle, int32_t c1, int32_t c2, int32_t c3, int32_t c4, float alpha);
float gm_string_width(const char* s);
float gm_string_height(const char* s);
void gm_draw_tri_color(float x1, float y1, float x2, float y2, float x3, float y3, int32_t c1, int32_t c2, int32_t c3, float alpha);
void gm_draw_quad_color(const float* xy, const int32_t* cols, float alpha);
void gm_draw_line(float x1, float y1, float x2, float y2, float w, int32_t c1, int32_t c2);
void gm_draw_clear(int32_t col, float alpha);
void gm_draw_begin_frame(void);
void gm_draw_end_frame(void);

/* surfaces (software, RGBA5551 + alpha byte) */
typedef struct { int w, h; uint16_t* px; uint8_t* a; int exists; float scale;
    void* ops; int nops, opcap; int clear_pending; int32_t clear_col; float clear_alpha;
    int32_t kw, kh; } Surface;   /* kw/kh: FKEY of w/h (integer bound tests) */
void gm_surface_flatten(int i);
#define GM_MAX_SURF 64
extern Surface gm_surf[GM_MAX_SURF];

/* ------------------------------------------------------------- input */
typedef struct {
    uint8_t key[256], key_prev[256];
    uint8_t mb[4], mb_prev[4];
    float mouse_dx, mouse_dy;          /* display coords */
    int wheel;
} InputState;
extern InputState gm_in;
void gm_input_update(void);
extern int gm_keyboard_lastkey;

/* ------------------------------------------------------------- platform */
void plat_init(void);
void plat_frame_wait(void);
int  plat_running(void);
void plat_poll_input(InputState* in);
int  plat_display_w(void);
int  plat_display_h(void);
/* 3D-ish primitive submission in SCREEN coordinates (pixels, 256x192) */
typedef struct { float x, y, u, v; } PVert;
void plat_quad_tex(int spr, int img, const PVert* v4, int32_t col, float alpha, int blend, int fog, int32_t fogcol);
void plat_quad_font(int font, const PVert* v4, int32_t col, float alpha, int blend);
void plat_quad_col(const PVert* v4, const int32_t* cols4, float alpha, int blend);
void plat_bg_set(int enabled, int32_t clearcol);
void plat_bg_invalidate(int x, int y, int w, int h);
void plat_begin_frame(void);
void plat_end_frame(void);
void plat_sound_play(int snd, int loop, float vol, int handle);
void plat_sound_stop(int handle);
int  plat_sound_playing(int handle);
void plat_sound_gain(int handle, float vol);
void plat_music_play(const char* name, int loop);
void plat_music_stop(void);
void plat_music_volume(float v);
int  plat_file_read(const char* name, uint8_t** data, int* size);
int  plat_file_write(const char* name, const uint8_t* data, int size);
int  plat_file_exists(const char* name);
int  plat_file_delete(const char* name);
void plat_screen_capture(void);
void plat_log(const char* fmt, ...);
uint32_t plat_ticks_ms(void);
void gm_fatal(const char* msg);

/* background composite (floor tiles + baked gore), at render scale */
extern uint16_t* gm_bg_px;      /* RGB555 | 0x8000 */
extern int gm_bg_w, gm_bg_h;
void gm_bg_build(void);
void gm_bg_blit_frame(int spr, int img, float x, float y, float xs, float ys, float rot, int32_t col, float alpha);
void gm_bg_free(void);

/* misc */
extern uint32_t gm_frame;
extern int32_t gm_next_id;
uint32_t gm_rand(void);
void gm_random_set_seed(uint32_t s);
extern uint32_t gm_rand_seed;
void gm_audio_update(void);
void gm_reset_draw_state(void);
int  gm_room_start_hooks(void);
void gm_native_init(void);
extern const GMEventFn gm_draw_fns_pure[], gm_draw_fns_impure[];   /* generated: draw-type events without / with side effects */
extern int gm_draw_suppress;   /* 1 while running draw events only for their side effects (screen output dropped) */
int  gm_native_draw_override(Inst* in);
#endif
