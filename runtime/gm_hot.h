/* gm_hot.h - v1.5 CODEGEN: memory / instruction-set placement attributes (code generation only, no behaviour).
   Most placement is done from the Makefile (cg_lists.mk: per-file ARM / -O3 lists, per-function ITCM lists via
   tools/cg_itcm.sh, libgcc soft-float helpers copied to ITCM), so sources normally need NOTHING from this header.
   It exists for the rare case where a function / table must be pinned from the source:

     HM_ITCM      function placed in ITCM (zero-wait instruction memory, 32 KB shared with raster_quad, IntrMain, ...),
                  compiled in ARM state. Callers in Thumb state pay a linker veneer, so only for functions called
                  from ARM-state code or with a lot of work per call. ITCM budget: see NOTES.md "v1.5 CODEGEN".
     HM_ARM       function compiled in ARM state (smull / clz / conditional execution, no Thumb 64-bit mul libcalls).
     HM_DTCM      small, hot, initialised-or-zero data placed in DTCM (1 cycle, never evicted by the 4 KB D-cache).
                  DTCM is 16 KB and also holds the user stack (grows down from the top), keep the sum of HM_DTCM
                  objects under ~3 KB (linker ASSERT only checks the static part, not stack depth).
     HM_ALIGN32   32-byte (cache line) aligned object.
   All of them expand to nothing on the PC harness. */
#ifndef GM_HOT_H
#define GM_HOT_H

#ifdef __NDS__
#define HM_ITCM      __attribute__((section(".itcm.hm"), long_call, target("arm")))
#define HM_ARM       __attribute__((target("arm")))
#define HM_DTCM      __attribute__((section(".dtcm.hm")))
#define HM_ALIGN32   __attribute__((aligned(32)))
#else
#define HM_ITCM
#define HM_ARM
#define HM_DTCM
#define HM_ALIGN32
#endif

#endif
