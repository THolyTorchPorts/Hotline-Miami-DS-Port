/* gm_mem.h - v2.3 OOM: allocation-failure safety + the runtime RAM budget.
 *
 * The v2.2 crash on real DSi hardware ("Data abort, pc 0222CA94 addr 00064000", __aeabi_memcpy4 called from
 * gm_emit_op_) was `gm_dl.ops = realloc(gm_dl.ops, cap * sizeof(DrawOp)); gm_dl.ops[n++] = *op;` with the realloc
 * returning NULL: sizeof(DrawOp) is 100, the list held n = 4096 ops, and NULL + 4096 * 100 = 0x64000 is exactly the
 * faulting address (r2 = 0x44 = 100 - 32 is the memcpy's own remaining byte count after its first `subs r2,#32`).
 * The same `p = realloc(p, n)` pattern (which also leaks the old block when it fails) was in ~40 more places.
 *
 * Rules this header exists to enforce:
 *   - a failed realloc never destroys the old pointer (assign to a temp first)  -> gm_grow_ / GM_GROW
 *   - no buffer is ever indexed past what was really allocated                  -> the caller must honour the 0 return
 *   - large buffers grow in bounded steps, not by doubling, so a grow never asks for a huge contiguous block
 *   - every failure is counted and arms the emergency release of the caches
 */
#ifndef GM_MEM_H
#define GM_MEM_H
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

/* ---- allocation-failure bookkeeping */
extern uint32_t gm_oom_n;        /* failed allocations since boot */
extern uint32_t gm_oom_want;     /* bytes wanted by the last failure */
void gm_oom_note(uint32_t want); /* counts it and arms gm_mem_emergency() for the next safe point */

/* ---- live heap accounting (DS: fake_heap_end - sbrk(0) + malloc's own free chunks) */
int      gm_is_lowmem(void);     /* 1 on original Nintendo DS (4 MB RAM / 67 MHz), 0 on DSi (16 MB / 133 MHz) or PC */
uint32_t gm_free_ram(void);      /* bytes that could still be handed out (fragmented) */
uint32_t gm_free_contig(void);   /* bytes still available as one block below the break (the honest limit) */
uint32_t gm_used_ram(void);      /* bytes currently handed out by malloc */
uint32_t gm_peak_ram(void);      /* high-water mark of gm_used_ram() */
void     gm_mem_tick(void);      /* cheap: refresh the cached figures + run a pending emergency (once per frame) */

/* ---- the budget.  GM_RAM_MARGIN bytes must stay free at all times; the caches size themselves from what is
   really left over after the room is loaded, not from fixed constants. */
uint32_t gm_ram_margin(void);
#ifndef GM_RAM_MARGIN
#define GM_RAM_MARGIN (gm_ram_margin())
#endif
int      gm_mem_low(void);        /* free RAM at or below the margin: stop growing, stop preloading */
int      gm_mem_tight(void);      /* within 2x the margin: preloading stops, caches may stay */
void     gm_mem_emergency(void);  /* free masks + shrink the texture cache hard; safe to call any time */
void     gm_mem_budget_init(void);/* measure once the game is up and set the cache budgets */
uint32_t gm_budget_tcache(void);  /* bytes - replaces the fixed TCACHE_BUDGET */
uint32_t gm_budget_preload(void); /* bytes - room preload stops here */
uint32_t gm_budget_masks(void);   /* bytes - collision-mask preload stops here */

/* ---- growth helper.
   Grows *pp so it holds at least `need` elements of `esz` bytes.
   Returns 1 and updates *pp / *pcap on success; returns 0 and leaves *pp and *pcap EXACTLY as they were on
   failure (the old buffer is still valid and still *pcap elements long), so the caller can clamp and carry on.
   Growth is geometric only while the buffer is small: past GM_GROW_LINEAR elements it grows by a fixed step, so
   a long display list never asks the allocator for a single 800 KB block.
   On failure it retries with progressively smaller targets down to exactly `need` before giving up. */
int gm_grow_(void** pp, int* pcap, int need, size_t esz, int mincap);
#define GM_GROW(p, cap, need, type)        gm_grow_((void**)&(p), &(cap), (int)(need), sizeof(type), 0)
#define GM_GROWM(p, cap, need, type, mn)   gm_grow_((void**)&(p), &(cap), (int)(need), sizeof(type), (mn))

/* Grow two parallel arrays together: both succeed or neither is changed. */
int gm_grow2_(void** pa, size_t ea, void** pb, size_t eb, int* pcap, int need, int mincap);
#define GM_GROW2(a, b, cap, need, ta, tb)  gm_grow2_((void**)&(a), sizeof(ta), (void**)&(b), sizeof(tb), &(cap), (int)(need), 0)
#define GM_GROW2M(a, b, cap, need, ta, tb, mn) gm_grow2_((void**)&(a), sizeof(ta), (void**)&(b), sizeof(tb), &(cap), (int)(need), (mn))

/* ---- fault injection (test builds only).  -DHM_OOM_INJECT=N makes every Nth allocation through these helpers
   report failure once the game is past boot, so every "out of RAM" branch in the tree can be exercised in the
   emulator without having to arrange a genuinely exhausted heap. Never define it in a shipping build. */
#ifdef HM_OOM_INJECT
int gm_oom_inject(void);
#else
#define gm_oom_inject() 0
#endif

/* realloc that never loses the old pointer: returns 1 and stores the new block, or 0 leaving *pp untouched. */
int gm_realloc_(void** pp, size_t bytes);
#define GM_REALLOC(p, bytes) gm_realloc_((void**)&(p), (size_t)(bytes))

#endif
