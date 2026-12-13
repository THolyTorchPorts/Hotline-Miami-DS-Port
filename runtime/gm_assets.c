/* gm_assets.c - pak file access */
#include "gm_draw.h"
#include "gm_spk.h"
#include "gm_mem.h"

PakHeader pak_hdr;
PakSprite* pak_sprites;
PakBackground* pak_bgs;
PakRoom* pak_rooms;
PakFont* pak_fonts;
PakSound* pak_sounds;
SpriteRT* spr_rt;
static FILE* pakf;
static PakFrame** bgframes; static PakFrame** fontframes; static PakFrame** fontmips; static PakGlyph** fontglyphs;

int pak_open(const char* path) {
    pakf = fopen(path, "rb");
    if (!pakf) return 0;
#ifdef __NDS__
    /* v0.9 perf-render: 4 KB (was 64 KB). Mid-game reads are small and random (28-byte frame headers, palettes,
       one frame's texels) and every pak_read seeks: each one refilled the whole 64 KB buffer from the card
       (profile of a TENSION combat hitch: 10% of all ARM9 time in cardPolledTransfer for ~28 KB requested). */
    setvbuf(pakf, NULL, _IOFBF, 4 * 1024);
#endif
    if (fread(&pak_hdr, sizeof pak_hdr, 1, pakf) != 1) return 0;
    if (memcmp(pak_hdr.magic, "HMDS", 4)) return 0;
    pak_sprites = (PakSprite*)pak_load(pak_hdr.sprites_off, pak_hdr.nsprites * sizeof(PakSprite));
    pak_bgs = (PakBackground*)pak_load(pak_hdr.bgs_off, pak_hdr.nbgs * sizeof(PakBackground));
    pak_rooms = (PakRoom*)pak_load(pak_hdr.rooms_off, pak_hdr.nrooms * sizeof(PakRoom));
    pak_fonts = (PakFont*)pak_load(pak_hdr.fonts_off, pak_hdr.nfonts * sizeof(PakFont));
    pak_sounds = (PakSound*)pak_load(pak_hdr.sounds_off, pak_hdr.nsounds * sizeof(PakSound));
    spr_rt = (SpriteRT*)calloc(pak_hdr.nsprites + 1, sizeof(SpriteRT));
    bgframes = (PakFrame**)calloc(pak_hdr.nbgs + 1, sizeof(void*));
    fontframes = (PakFrame**)calloc(pak_hdr.nfonts + 1, sizeof(void*));
    fontmips = (PakFrame**)calloc(pak_hdr.nfonts + 1, sizeof(void*));
    fontglyphs = (PakGlyph**)calloc(pak_hdr.nfonts + 1, sizeof(void*));
    /* v2.3 OOM: boot-time tables indexed everywhere without a NULL test - there is nothing to degrade to */
    if (!pak_sprites || !pak_bgs || !pak_rooms || !pak_fonts || !pak_sounds ||
        !spr_rt || !bgframes || !fontframes || !fontmips || !fontglyphs) return 0;
    gm_render_scale = pak_hdr.render_scale;
    return 1;
}

static uint32_t pak_pos = 0xFFFFFFFF;
uint32_t gm_pak_reads, gm_pak_bytes;   /* v0.9 perf-render: card reads (PERFLOG statistics) */
void pak_read(uint32_t off, void* dst, uint32_t size) {
    if (!pakf || !size) return;
    gm_pak_reads++; gm_pak_bytes += size;
    uint32_t spk0 = SPK_T();
    if (pak_pos != off) fseek(pakf, (long)off, SEEK_SET);
    size_t r = fread(dst, 1, size, pakf);
    pak_pos = off + (uint32_t)r;
    SPK_ADD(SPK_CARD_N, 1); SPK_ADD(SPK_CARD_B, size); SPK_ADD(SPK_CARD_T, SPK_T() - spk0);
#ifdef HM_SPK
    if (size >= 8192) { extern void gm_spk_bigread(uint32_t, uint32_t, uint32_t); gm_spk_bigread(off, size, SPK_T() - spk0); }
#endif
}

void* pak_load(uint32_t off, uint32_t size) {
    void* p = malloc(size ? size : 4);
    if (!p) return NULL;
    pak_read(off, p, size);
    return p;
}

PakFrame* spr_frame(int spr, int img) {
    if (!spr_exists(spr)) return NULL;
    const PakSprite* sp = &pak_sprites[spr];
    if (sp->nframes <= 0) return NULL;
    SpriteRT* rt = &spr_rt[spr];
    if (!rt->frames) rt->frames = (PakFrame*)pak_load(sp->frames_off, sp->nframes * (sp->mip_qx ? 2 : 1) * sizeof(PakFrame));
    if (!rt->frames) return NULL;
    img %= sp->nframes; if (img < 0) img += sp->nframes;
    return &rt->frames[img];
}
PakFrame* spr_frame_mip(int spr, int img, int mip) {
    PakFrame* f = spr_frame(spr, img);
    if (!f || !mip || !pak_sprites[spr].mip_qx) return f;
    return f + pak_sprites[spr].nframes;
}

const uint8_t* spr_mask(int spr, int img) {
    const PakSprite* sp = &pak_sprites[spr];
    if (sp->maskfull || !sp->mask_off) return NULL;
    SpriteRT* rt = &spr_rt[spr];
    if (!rt->mask) {
        /* v2.1 SPIKES: a mask read here happens in the LOGIC phase and cannot be deferred without changing
           gameplay (measured 89 KB = 19.8 ms inside one objWeaponThrow collision in rmArcadeUpstairs). Remember
           the sprite so the next room entry pulls it in during the fade (gm_perf_spikes.c). */
        { extern void gm_spikes_learn_mask(int) __attribute__((weak)); if (gm_spikes_learn_mask) gm_spikes_learn_mask(spr); }
        rt->mask = (uint8_t*)pak_load(sp->mask_off, sp->mask_size);
        rt->mask_stride = ((sp->w + 7) >> 3) * sp->h;
        rt->mask_count = sp->sepmasks ? sp->nframes : 1;
    }
    if (!rt->mask) return NULL;
    int k = sp->sepmasks ? img : 0;
    if (k < 0 || k >= rt->mask_count) k = 0;
    return rt->mask + k * rt->mask_stride;
}

PakFrame* bg_frame(int bg) {
    if (bg < 0 || bg >= (int)pak_hdr.nbgs) return NULL;
    if (!bgframes[bg]) bgframes[bg] = (PakFrame*)pak_load(pak_bgs[bg].frame_off, sizeof(PakFrame));
    return bgframes[bg];
}

PakFrame* font_frame(int f) {
    if (f < 0 || f >= (int)pak_hdr.nfonts) return NULL;
    if (!fontframes[f]) fontframes[f] = (PakFrame*)pak_load(pak_fonts[f].frame_off, sizeof(PakFrame));
    return fontframes[f];
}

PakFrame* font_frame_mip(int f, int mip) {
    if (!mip) return font_frame(f);
    if (f < 0 || f >= (int)pak_hdr.nfonts) return NULL;
    if (!pak_fonts[f].mip_off) return font_frame(f);
    if (!fontmips[f]) fontmips[f] = (PakFrame*)pak_load(pak_fonts[f].mip_off, sizeof(PakFrame));
    return fontmips[f];
}

PakGlyph* font_glyphs(int f) {
    if (f < 0 || f >= (int)pak_hdr.nfonts) return NULL;
    if (!fontglyphs[f]) fontglyphs[f] = (PakGlyph*)pak_load(pak_fonts[f].glyph_off, pak_fonts[f].nglyph * sizeof(PakGlyph));
    return fontglyphs[f];
}

/* background drawing (tiles / draw_background) */
void gm_draw_bg_part(int bg, float left, float top, float w, float h, float x, float y, float xs, float ys, int32_t col, float alpha) {
    if (bg < 0 || bg >= (int)pak_hdr.nbgs) return;
    const PakBackground* b = &pak_bgs[bg];
    float ts = b->tscale_q / 128.0f;
    DrawOp op; memset(&op, 0, sizeof op);
    op.op = OP_QUAD_TEX; op.tex.kind = TEX_BG; op.tex.id = (int16_t)bg;
    op.alpha = alpha; op.blend = (uint8_t)ds.blend;
    float lx[4] = { 0, w * xs, w * xs, 0 }, ly[4] = { 0, 0, h * ys, h * ys };
    float uu[4] = { left, left + w, left + w, left }, vv[4] = { top, top, top + h, top + h };
    extern void gm_xform_pub(float wx, float wy, float* sx, float* sy);
    for (int i = 0; i < 4; i++) {
        gm_xform_pub(x + lx[i], y + ly[i], &op.v[i].x, &op.v[i].y);
        op.v[i].u = uu[i] * ts; op.v[i].v = vv[i] * ts;
        op.col[i] = col;
    }
    gm_emit_op(&op);
}
