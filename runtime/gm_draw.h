/* gm_draw.h - display list, software rasterizer and texture sources */
#ifndef GM_DRAW_H
#define GM_DRAW_H
#include "gm_rt.h"

/* texture reference */
enum { TEX_NONE = 0, TEX_SPRITE = 1, TEX_BG = 2, TEX_FONT = 3, TEX_SURFACE = 4, TEX_CAPTURE = 5, TEX_RADIAL = 6, TEX_DYNSPR = 7 };
typedef struct { uint8_t kind; uint8_t pad; int16_t id; int16_t img; } TexRef;

enum { OP_QUAD_TEX = 1, OP_QUAD_COL = 2, OP_TRI_COL = 3, OP_CLEAR = 4,
       OP_STATIC = 5, /* v1.3 render: a static world layer (gm_wq.c), replayed from GX lists by the DS platform only */
       OP_ROOMFX = 6 /* v1.9 ROOMS: aggregate decorative effect (dance floor), replayed by gm_perf_rooms.c gm_rooms_present (DS only) */ };
enum { BLEND_NORMAL = 0, BLEND_ADD = 1, BLEND_MAX = 2, BLEND_SUB = 3 };

typedef struct {
    uint8_t op, blend, fog, swreq;
    TexRef tex;
    PVert v[4];            /* screen pixels + texel uv */
    int32_t col[4];        /* BGR colors (GM order) */
    int32_t fogcol;
    float alpha;
} DrawOp;

typedef struct { DrawOp* ops; int n, cap; } DisplayList;
extern DisplayList gm_dl, gm_dl_under, gm_dl_hud;
extern int gm_hud_mode;
/* v2.3 OOM: make room for one more op. Returns 1 when d->ops[d->n] may be written, 0 when the list could not grow
   (allocation failure or the runaway guard) - the caller must then DROP the op, never index the buffer. The old
   buffer and d->cap are untouched on failure. Every list growth in the tree goes through this. */
int gm_dl_reserve(DisplayList* d, int mincap);
#define DL_HARD_CAP 12288
/* v2.3 OOM, test builds only: -DHM_DLCAP0=N shrinks the display lists' initial capacity so the grow path (the
   v2.2 crash site) is walked many times per room instead of almost never. Shipping builds leave it at 0. */
#ifndef HM_DLCAP0
#define HM_DLCAP0 0
#endif

/* software render target */
typedef struct {
    int w, h;
    uint16_t* px;          /* RGB555 (bit15 unused) */
    uint8_t* a;            /* optional alpha channel */
    int clip_l, clip_t, clip_r, clip_b;
} RTarget;

/* decoded texture access for the software rasterizer */
typedef struct {
    const uint8_t* data; const uint16_t* pal;
    int fmt, tw, th, w, h;
    /* for surfaces */
    const uint16_t* spx; const uint8_t* sa;
    int npal;              /* v0.6: palette entries (paletted frames), 0 = unknown */
} TexSrc;
int  tex_get_src(TexRef t, TexSrc* s);      /* returns 0 if unavailable */
static inline void tex_fetch(const TexSrc* s, int u, int v, uint16_t* c, uint8_t* a) {
    if ((unsigned)u >= (unsigned)s->w || (unsigned)v >= (unsigned)s->h) { *a = 0; return; }
    if (s->spx) { int i = v * s->w + u; *c = s->spx[i]; *a = s->sa ? s->sa[i] : 255; return; }
    switch (s->fmt) {
    case 0: { uint8_t b = s->data[(v * s->tw + u) >> 1]; int k = (u & 1) ? (b >> 4) : (b & 15);
              if (!k) { *a = 0; return; } *c = s->pal[k]; *a = 255; return; }
    case 1: { int k = s->data[v * s->tw + u]; if (!k) { *a = 0; return; } *c = s->pal[k]; *a = 255; return; }
    case 2: { uint8_t b = s->data[v * s->tw + u]; int al = b >> 5; *a = (uint8_t)((al << 5) | (al << 2) | (al >> 1));
              if (!*a) return; *c = s->pal[b & 31]; return; }
    case 3: { uint8_t b = s->data[v * s->tw + u]; int al = b >> 3; *a = (uint8_t)((al << 3) | (al >> 2));
              if (!*a) return; *c = s->pal[b & 7]; return; }
    default: { uint16_t p = ((const uint16_t*)s->data)[v * s->tw + u]; if (!(p & 0x8000)) { *a = 0; return; }
               *c = p & 0x7FFF; *a = 255; return; }
    }
}

void raster_op(RTarget* t, const DrawOp* op);
void raster_world(RTarget* t);               /* blit visible part of world bg composite */
static inline uint16_t gm_c555(int32_t bgr) { return (uint16_t)(((bgr & 0xFF) >> 3) | (((bgr >> 8) & 0xFF) >> 3) << 5 | (((bgr >> 16) & 0xFF) >> 3) << 10); }

/* the current screen projection */
extern int gm_draw_to_surface;    /* -1 or surface index */
void gm_emit_op(const DrawOp* op);

/* platform presentation of a frame */
void plat_present(DisplayList* dl, int sw_upto, RTarget* swbuf);
extern RTarget gm_swbuf;
extern uint32_t gm_surf_ver[];          /* 256x192 screen buffer */

/* world view rectangle (for bg streaming) */
typedef struct { float s, cosa, sina, cx, cy; int valid; float sx, sy; } WorldXf;   /* screen = S(sx,sy) R (world - c) + (128,96) */
extern WorldXf gm_world_xf;
void gm_screen_to_world(float scx, float scy, float* wx, float* wy);       /* inverse of the last world projection (stylus) */
int  gm_view_visible_rect(int margin, int* x0, int* y0, int* x1, int* y1);  /* world rect shown on the top screen (culling) */
#endif
