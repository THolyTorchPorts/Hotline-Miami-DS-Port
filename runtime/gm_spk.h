/* gm_spk.h - v1.9 SPIKES: per-frame spike counters (HM_PERFLOG builds only) + spike-spreading helpers (gm_perf_spikes.c) */
#ifndef GM_SPK_H
#define GM_SPK_H
#include <stdint.h>
#if defined(__NDS__) && defined(HM_PERFLOG)
#define HM_SPK 1
#include <nds/timers.h>
/* v2.1: the array was [32] while the enum already ran to 35 -> SPK_EV_ONE / SPK_EV_MO / SPK_ROOMCALLS / SPK_EV_T
   wrote past it (the "one39821952 mo40392425" garbage in the v1.9 logs). 48 entries now. */
extern uint32_t gm_spk[48];
enum { SPK_CARD_N, SPK_CARD_B, SPK_CARD_T, SPK_LZ_N, SPK_LZ_B, SPK_LZ_T, SPK_TXRES, SPK_TXEVICT, SPK_UPKB, SPK_CR_N, SPK_CR_T, SPK_RM_T, SPK_UPL_T, SPK_GLYPH_T, SPK_TXMISS_T, SPK_X15, SPK_SUB0, SPK_SUB1, SPK_SUB2, SPK_SUB3, SPK_SUB4, SPK_SUB5, SPK_TILES, SPK_MOB, SPK_CACHEHIT, SPK_PATH_T, SPK_PATH_N, SPK_COLEV_T, SPK_ALARM_T, SPK_PF_N, SPK_PF_T, SPK_EV_ROOM, SPK_EV_ONE, SPK_EV_MO, SPK_ROOMCALLS, SPK_EV_T,
       /* v2.1 SPIKES: sub_render prologue (untimed by the pf_sub stages) */
       SPK_SR_MOV, SPK_SR_DT, SPK_SR_FLIP, SPK_SR_MOF, SPK_SR_MM,
       SPK_MO_CLS, SPK_MO_FADE, SPK_MO_IMG, SPK_MO_PLACE, SPK_MO_FLAGS, SPK_MO_DEFER, SPK_EVDEF, SPK_SR_N };
#define SPK_T() cpuGetTiming()
#define SPK_ADD(i, n) (gm_spk[i] += (uint32_t)(n))
#define SPK_SET(i, n) (gm_spk[i] = (uint32_t)(n))
#else
#define SPK_T() 0
#define SPK_ADD(i, n) ((void)0)
#define SPK_SET(i, n) ((void)0)
#endif
#endif
