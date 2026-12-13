/* main.c - Hotline Miami DS entry point */
#include "gm_draw.h"

#ifdef __NDS__
#define PAK_PATH "nitro:/hm.pak"
#elif defined(__3DS__)
extern const char* plat_3ds_pak_path(void);   /* 3ds/plat_3ds.c: sdmc:/3ds/hotlinemiami/hm.pak, else romfs:/hm.pak */
#define PAK_PATH plat_3ds_pak_path()
#else
#define PAK_PATH "hm.pak"
#endif

int main(int argc, char** argv) {
    (void)argc; (void)argv;
#ifdef HM_EMU16
    /* v2.3 OOM: this was 0x02F00000 = 512 KB MORE heap than a real DSi has, so every melonDS measurement since
       v0.x ran with a heap the hardware does not have - which is why the v2.2 out-of-RAM crash never reproduced
       here. __eheap_end is the linker's own end of EWRAM (0x02E80000 for dsi_arm9.mem: 15M - 512k), i.e. exactly
       the limit the DSi crt0 installs, so the harness now models the hardware heap. */
    { extern void* fake_heap_end; extern char __eheap_end[]; fake_heap_end = (void*)__eheap_end; }
#ifdef HM_OLDHEAP
    /* v2.3 OOM, measurement only: the pre-v2.3 HM_EMU16 value, to separate "the budget / hardening costs this" from
       "the 512 KB of heap the old harness invented costs this" in the perf sweep. Never ship this. */
    { extern void* fake_heap_end; fake_heap_end = (void*)0x02F00000; }
#endif
#endif
#ifdef HM_HEAPCAP
    /* v2.3 OOM (test builds only): cap the whole malloc heap at HM_HEAPCAP bytes, so an emulator with 16 MB
       runs out of RAM at the point a real DSi does. Must run before the first allocation. */
    { extern void* fake_heap_end; extern void* fake_heap_start;
      char* e = (char*)fake_heap_start + (HM_HEAPCAP);
      if (e < (char*)fake_heap_end) fake_heap_end = e; }
#endif
#ifdef HM_TESTMAIN
    { extern void consoleDemoInit(void); consoleDemoInit(); printf("hello %p\n", (void*)main); for(;;) { extern void swiWaitForVBlank(void); swiWaitForVBlank(); } }
#endif
    plat_init();
    const char* pak = PAK_PATH;
#if !defined(__NDS__) && !defined(__3DS__)
    if (getenv("HM_PAK")) pak = getenv("HM_PAK");
#endif
    plat_log("plat ok\n");
    if (!pak_open(pak)) gm_fatal("cannot open hm.pak");
    plat_log("pak ok %d spr\n", (int)pak_hdr.nsprites);
    gm_runtime_init();
    plat_log("rt ok\n");
    gm_game_start();
    plat_log("started room %d\n", gm_room);
#ifdef HM_TESTMAIN2
    { extern RTarget gm_swbuf; DisplayList dl; memset(&dl,0,sizeof dl); for(;;) { plat_present(&dl, -1, &gm_swbuf); plat_frame_wait(); } }
#endif
#if defined(__NDS__) || defined(__3DS__)
    /* 30 fps display, 60 Hz game logic: run as many logic steps as vblanks elapsed (2 normally,
       up to 4 when a frame was late) and draw only on the last one. */
    extern int gm_draw_enabled;
    extern int plat_vblanks_elapsed(void);
    extern void plat_frame_mark(void);
    /* v1.3 render: 60 fps display (1 step per drawn frame) whenever a frame fits in one vblank period, else 30
       (plat_frame_wait decides with hysteresis); logic stays at 60 Hz in both modes */
    extern int plat_fps60(void); extern void plat_mark_drawn_step(void);
    /* v2.4 FIX (2) - "que los FPS queden en 30 sin que se ralentice el juego ... debe ser igual de rapido".
       THE LOGIC CLOCK IS THE VBLANK CLOCK, THE DRAW CLOCK IS NOT.
       `steps` is the number of 60 Hz logic steps the game OWES real time: exactly the number of vblanks the
       previous frame consumed (plat_vblanks_elapsed() = vbl_count - the mark taken at the start of that frame,
       so the marks tile real time without gaps and nothing is lost to rounding). Only the LAST step of the
       batch draws, so a frame that cost 3 or 4 vblanks is paid for by DROPPING DRAWN FRAMES (30 -> 20 -> 15
       fps) while the simulation keeps running at 60 steps/s. Game time can never run FASTER than real time
       either, because `steps` is measured, not assumed.
       v1.8 / the user tree capped this at HM_MAX_STEPS = 2, which is the same as the 30 fps draw lock: a room
       that could not afford 2 steps per drawn frame simply ran fewer than 60 steps per second, i.e. in SLOW
       MOTION (2 steps per 50 ms frame = 40 steps/s = 2/3 speed). That is the bug the user reported, so the cap
       is now 4 and it is a RUNAWAY GUARD, not the normal operating point: past 4 steps (a frame of ~67 ms) the
       missing time is written off rather than chased, so a one-off stall - a card read, a room load - can
       never start a catch-up spiral. Build with -DHM_MAX_STEPS=2 to get the v1.8 behaviour back.
       Audio is unaffected in principle and better in practice: plat_music_update() is called from
       gm_audio_update() once per LOGIC step, so the compressed ring is now topped up 60 times a second again
       instead of 40-44 (that starvation is what made the music drag with the rest of the game). */
#ifndef HM_MAX_STEPS
#define HM_MAX_STEPS 4
#endif
    extern uint32_t gm_logic_steps;
    int steps = 2;
    while (plat_running()) {
        plat_frame_mark();
        for (int i = 0; i < steps; i++) {
            gm_draw_enabled = (i == steps - 1);   /* render only on the last step: the others are skipped frames */
            if (gm_draw_enabled) plat_mark_drawn_step();
            gm_step();
            gm_logic_steps++;
        }
        plat_frame_wait();
        steps = plat_vblanks_elapsed();          /* real time, in 60 Hz logic steps */
        int mn = plat_fps60() ? 1 : 2;           /* v1.7: the draw rate stays locked at 30 fps (2 vblanks) */
        if (steps < mn) steps = mn;
        if (steps > HM_MAX_STEPS) steps = HM_MAX_STEPS;
    }
#else
    while (plat_running()) {
        gm_step();
        plat_frame_wait();
    }
#endif
    return 0;
}
