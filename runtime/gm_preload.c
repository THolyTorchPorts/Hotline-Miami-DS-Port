/* gm_preload.c - v0.9 perf-render: warm the RAM texture cache during the room-change fade.
   Combat hitches (worst frames 125-206 ms) were first-time card reads + LZ77 decodes of enemy death / gore /
   blood / dropped-weapon frames (tex_for_frame -> gm_frame_data -> pak_load) in the middle of a fight. On every
   switch into a room that holds enemies, those sprites' frames (headers, palettes, decompressed texels) are pulled
   into the RAM cache while the screen is black (hits cost a hash probe on later entries). Output-only: no game
   state is touched; VRAM uploads stay budgeted per frame (RAM -> VRAM copies are cheap). */
#include "gm_draw.h"
#include "gm_mem.h"
extern void* gm_tex_data(uint32_t off, uint32_t size);
extern uint32_t gm_tcache_used(void);

static int16_t* pl_list; static int pl_n = -1;
/* v2.3 OOM: the cap is no longer a constant 2.75 MB of a presumed 3.5 MB cache - it is 11/16 of whatever the
   texture cache budget really is this room (gm_perf_mem.c sizes that from the measured free heap). Preloading
   also stops outright when the free heap drops into the safety margin: a prefetch must never be the thing that
   pushes the game into an allocation failure. */
#define PL_ROOM_CAP (gm_budget_preload())

static int pl_match(const char* n) {
    static const char* const pre[] = { "sprEBack", "sprEFront", "sprEDead", "sprEGround", "sprEHeadStomp", "sprECrawl",
        "sprEGetUp", "sprEAttack", "sprBlood", "sprBulletHit", "sprPBack", "sprPFront", "sprPDead", "sprDogDead", NULL };
    if (!n || strncmp(n, "spr", 3)) return 0;
    for (int k = 0; pre[k]; k++) if (!strncmp(n, pre[k], strlen(pre[k]))) return 1;
    if (!strcmp(n, "sprWeapons")) return 1;
    size_t l = strlen(n);   /* sprEBluntKill, sprEChopKill, sprEBrickKill ... (ground executions) */
    return n[3] == 'E' && n[4] >= 'A' && n[4] <= 'Z' && l > 8 && !strcmp(n + l - 4, "Kill");
}

void gm_preload_room(void) {
    if (gm_is_lowmem()) return;              /* DS 4 MB: load frames lazily to keep RAM free for gameplay */
    if (pl_n < 0) {
        pl_n = 0;
        pl_list = (int16_t*)malloc(GM_NUM_SPRITES * sizeof(int16_t));
        if (pl_list) for (int s = 0; s < GM_NUM_SPRITES && s < (int)pak_hdr.nsprites; s++) if (pl_match(gm_sprite_names[s])) pl_list[pl_n++] = (int16_t)s;
    }
    if (!pl_list || !pl_n) return;
    if (gm_mem_low()) return;                /* v2.3 OOM: no RAM to spare - everything loads lazily as before */
#ifdef OBJ_objEnemy
    int has = 0;
    for (const int16_t* d = gm_obj_desc[OBJ_objEnemy]; *d >= 0 && !has; d++) if (gm_obj_head[*d]) has = 1;
    if (!has) return;
#endif
    /* v2.7: preload the CURRENT ROOM's own instance sprites FIRST so walls, furniture, doors and enemies
       of heavy rooms (like Overdose) are guaranteed resident in RAM before global death/gore sprites fill the budget. */
#ifndef HM_NO_ROOMPRELOAD
    {
        static uint8_t* seen; if (!seen) seen = (uint8_t*)malloc((GM_NUM_SPRITES + 7) / 8);
        if (seen) {
            memset(seen, 0, (GM_NUM_SPRITES + 7) / 8);
            for (Inst* in = gm_inst_head; in; in = in->next) {
                int s = in->sprite_index;
                if (in->destroyed || s < 0 || s >= GM_NUM_SPRITES || s >= (int)pak_hdr.nsprites) continue;
                if (seen[s >> 3] & (1 << (s & 7))) continue;
                seen[s >> 3] |= (uint8_t)(1 << (s & 7));
                int nf = pak_sprites[s].nframes;
                if (nf > 48) nf = 48;
                for (int i = 0; i < nf; i++) {
                    if (gm_tcache_used() > PL_ROOM_CAP || gm_mem_low()) break;
                    const PakFrame* f = spr_frame(s, i);
                    if (!f || !f->data_size || frame_raw_size(f) > 64 * 1024) continue;
                    if (f->npal) gm_tex_data(f->pal_off, f->npal * 2);
                    gm_frame_data(f);
                }
                { extern void gm_spikes_mask_one(int); gm_spikes_mask_one(s); }
            }
        }
    }
#endif
    { extern void gm_spikes_preload_room(void); gm_spikes_preload_room(); }   /* v1.9 SPIKES: effects / walk strips / learned misses / SFX */
    for (int k = 0; k < pl_n; k++) {
        int s = pl_list[k];
        int nf = pak_sprites[s].nframes;
        for (int i = 0; i < nf; i++) {
            if (gm_tcache_used() > PL_ROOM_CAP || gm_mem_low()) break;   /* v2.3 OOM: death/gore set capped too */
            const PakFrame* f = spr_frame(s, i);
            if (!f || !f->data_size || frame_raw_size(f) > 64 * 1024) continue;
            if (f->npal) gm_tex_data(f->pal_off, f->npal * 2);
            gm_frame_data(f);
        }
        { extern void gm_spikes_mask_one(int); gm_spikes_mask_one(s); }
    }
}
