/* Streamed music for the DS port (v0.5).
 *
 * Tracks: nitro:/music/<name>.adp, produced by tools/mkmusic.py (mono 4-bit IMA-ADPCM, 32-byte header with loop
 * info). Only one track plays at a time (the game's sxeasy_* GML scripts use a single "current song" stream).
 *
 * Pipeline (RAM: 48KB compressed ring + 8KB PCM ring = 56KB, nothing else):
 *   main loop  : plat_music_update() (called from gm_audio_update every logic step) tops up the compressed ring with
 *                small fread()s (2KB) from NitroFS; at end of data it seeks back to the loop point.
 *                48KB = 6 s of audio at 16384 Hz, so blocking room loads (1-2 s) never starve the stream.
 *   timer IRQ  : TIMER2 fires once per 512 output samples, phase-locked to the sound channel (same 33.5MHz crystal:
 *                channel period T = 0x1000000/rate at 16.7MHz, timer period 512*2T at 33.5MHz = 16T ticks at /64).
 *                A cascaded TIMER3 counts chunks played (survives lost/merged ticks). The handler decodes 512-sample
 *                chunks into PCM ring slots already played, keeping the write position 6 chunks (~190 ms) ahead of
 *                the play cursor. No file access in IRQ context.
 *   hardware   : two libnds sound channels play the 8KB PCM16 ring as a looping sample (soundPlaySample), one hard
 *                left (pan 0) and one hard right (pan 127): a single centred channel (pan 64) only reaches HALF scale
 *                on each speaker (DS mixer: out = sample*vol*pan/128), the pair plays the mono stream at full scale
 *                per side (+6 dB, v0.6 audio). Falls back to one centred channel if only one is free. SFX (plat_nds.c,
 *                also soundPlaySample) keep working unchanged; plat_music_owns() lets the SFX code avoid ever
 *                killing/re-volume-ing a music channel through a stale SFX voice entry.
 * CPU: ~25 cycles/sample decode = ~0.4M cycles/s (~0.1 ms per 30 Hz frame) + one 2KB fread every ~0.25 s.
 */
#ifdef __NDS__
#include <nds.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "gm_mem.h"

#define CHUNK     512                  /* samples per timer IRQ (timer reload = 16*T works for any rate >= 4.1kHz) */
#define NCHUNK    8
#define READ_SZ   2048
#define MUS_TIMER 2                    /* timers 0+1 are cpuStartTiming(); TIMER3 cascades = chunks played */
#define CNT_TIMER 3

static int16_t pcm[CHUNK * NCHUNK] __attribute__((aligned(32)));
static uint8_t* cbuf;                  /* dynamic: 48 KB on DSi, 16 KB on DS 4 MB (saves 48 KB static BSS) */
static int cbuf_size;
#define CBUF_SIZE cbuf_size
static uint8_t rbuf[READ_SZ] __attribute__((aligned(32)));   /* v0.7: fread bounce buffer, never touched by the IRQ */
static volatile int c_rd, c_wr;        /* c_rd owned by the IRQ, c_wr by the main loop; one byte always kept free */

typedef struct {
    char magic[4]; uint16_t version, flags; uint32_t rate, nsamples, loop_sample;
    int16_t pred0; uint8_t idx0, pad0; int16_t lpred; uint8_t lidx, pad1; uint32_t data_off;
} AdpHeader;

static FILE* m_file;
static AdpHeader m_hdr;
static int m_loop, m_chan = -1, m_chan2 = -1, m_vol = 127, m_irq_set;
static uint32_t m_file_left;           /* data bytes left before end-of-track in the file */
/* decoder state (IRQ side) */
static volatile int m_active, m_ended;
static int d_pred, d_idx; static uint32_t d_samp; static uint32_t next_abs, elapsed; static uint16_t last_cnt;
static char m_name[32];

static const int16_t STEP[89] = {7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,
 107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,
 1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,
 11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767};
static const int8_t IDXT[16] = {-1,-1,-1,-1,2,4,6,8,-1,-1,-1,-1,2,4,6,8};

int plat_music_chan(void) { return m_chan; }
int plat_music_owns(int ch) { return ch >= 0 && (ch == m_chan || ch == m_chan2); }

static inline int cb_used(void) { int u = c_wr - c_rd; return u < 0 ? u + CBUF_SIZE : u; }

#define DEC_NIB(n) do { int st = STEP[idx], df = st >> 3;              \
        if ((n) & 1) df += st >> 2; if ((n) & 2) df += st >> 1; if ((n) & 4) df += st; \
        pred = ((n) & 8) ? pred - df : pred + df;                       \
        if (pred > 32767) pred = 32767; else if (pred < -32768) pred = -32768; \
        idx += IDXT[n]; if (idx < 0) idx = 0; else if (idx > 88) idx = 88; } while (0)

__attribute__((target("arm"), noinline))
static void decode_chunk(int16_t* out) {
    int k = 0;
    if (m_active && !m_ended) {
        int pred = d_pred, idx = d_idx, rd = c_rd, avail = cb_used();
        uint32_t samp = d_samp, ns = m_hdr.nsamples;
        for (; k < CHUNK; k += 2) {
            if (samp >= ns) {
                if (!m_loop) { m_ended = 1; break; }
                samp = m_hdr.loop_sample; pred = m_hdr.lpred; idx = m_hdr.lidx;
            }
            if (avail <= 0) break;                      /* underrun: silence, resume when data arrives */
            int b = cbuf[rd]; if (++rd == CBUF_SIZE) rd = 0; avail--;
            int n = b & 15; DEC_NIB(n); out[k] = (int16_t)pred;
            n = b >> 4;     DEC_NIB(n); out[k + 1] = (int16_t)pred;
            samp += 2;
        }
        d_pred = pred; d_idx = idx; d_samp = samp; c_rd = rd;
    }
    for (; k < CHUNK; k++) out[k] = 0;
}

static void music_irq(void) {
    if (!m_active) return;
    /* chunks fully played so far, from the cascaded hardware counter: robust against lost/merged ticks */
    uint16_t cnt = TIMER_DATA(CNT_TIMER);
    elapsed += (uint16_t)(cnt - last_cnt); last_cnt = cnt;
    if (next_abs <= elapsed) next_abs = elapsed + 1;  /* fell behind (IRQs blocked > 6 chunks): resync */
    /* absolute chunk j lives in slot j%8; it may be written once chunk j-8 is played; keep 1 chunk margin */
    while (next_abs <= elapsed + NCHUNK - 2) {
        int16_t* out = pcm + (next_abs % NCHUNK) * CHUNK;
        decode_chunk(out);
        DC_FlushRange(out, CHUNK * 2);
        next_abs++;
    }
}

/* top up the compressed ring; at most `maxreads` 2KB reads */
static void refill(int maxreads) {
    while (maxreads-- > 0 && m_file) {
        int freeb = CBUF_SIZE - 1 - cb_used();
        if (freeb < READ_SZ) return;
        if (m_file_left == 0) {
            if (!m_loop) return;
            uint32_t lb = m_hdr.loop_sample / 2;
            fseek(m_file, (long)(m_hdr.data_off + lb), SEEK_SET);
            m_file_left = m_hdr.nsamples / 2 - lb;
            if (!m_file_left) return;
        }
        int wr = c_wr, n = READ_SZ;
        if (n > CBUF_SIZE - wr) n = CBUF_SIZE - wr;
        if ((uint32_t)n > m_file_left) n = (int)m_file_left;
        /* v0.7: read into a private bounce buffer, then CPU-copy into the ring. The DSi SD / DLDI drivers DMA (or the
           ARM7 writes) straight into the destination after a DC_FlushRange; the decoder IRQ reading the neighbouring
           ring bytes during the transfer could pull a shared 32-byte line back into the ARM9 cache -> stale bytes
           decoded ("repeats a fragment with errors" on hardware only: melonDS has no cache model). */
        int r = (int)fread(rbuf, 1, (size_t)n, m_file);
        if (r <= 0) { fclose(m_file); m_file = NULL; return; }
        memcpy(cbuf + wr, rbuf, (size_t)r);
        m_file_left -= (uint32_t)r;
        wr += r; if (wr == CBUF_SIZE) wr = 0;
        c_wr = wr;
    }
}

void plat_music_update(void) {
    if (!m_file) return;
    int u = cb_used();
    refill(u < CBUF_SIZE / 3 ? 4 : 1);
}

void plat_music_stop(void) {
    TIMER_CR(MUS_TIMER) = 0; TIMER_CR(CNT_TIMER) = 0;
    m_active = 0;
    if (m_chan >= 0) { soundKill(m_chan); m_chan = -1; }
    if (m_chan2 >= 0) { soundKill(m_chan2); m_chan2 = -1; }
    if (m_file) { fclose(m_file); m_file = NULL; }
    REG_IF = IRQ_TIMER(MUS_TIMER);     /* v0.7: no stale tick may reach the next track's setup */
    m_name[0] = 0;
}

/* name: normalised GML song string, e.g. "paris2.ogg" (lower case, directory stripped) */
void plat_music_play(const char* name, int loop) {
    char base[32]; int k = 0;
    const char* p = name; for (const char* q = name; *q; q++) if (*q == '\\' || *q == '/') p = q + 1;
    for (; *p && *p != '.' && k < (int)sizeof base - 1; p++) base[k++] = (char)tolower((unsigned char)*p);
    base[k] = 0;
    plat_music_stop();
    char path[64]; snprintf(path, sizeof path, "nitro:/music/%s.adp", base);
    FILE* f = fopen(path, "rb");
    if (!f) return;                    /* track not shipped (Bridal, Lady, ...) -> silence, like a missing file on PC */
    if (fread(&m_hdr, sizeof m_hdr, 1, f) != 1 || memcmp(m_hdr.magic, "HMUS", 4) || m_hdr.rate < 4200 ||
        m_hdr.rate > 48000 || (m_hdr.nsamples & 1) || (m_hdr.loop_sample & 1) || m_hdr.loop_sample >= m_hdr.nsamples) {
        fclose(f); return;
    }
    if (!cbuf) {
        cbuf_size = gm_is_lowmem() ? (16 * 1024) : (48 * 1024);
        cbuf = (uint8_t*)malloc((size_t)cbuf_size);
        if (!cbuf) { cbuf_size = 0; fclose(f); return; }
    }
    fseek(f, (long)m_hdr.data_off, SEEK_SET);
    m_file = f; m_loop = loop; m_file_left = m_hdr.nsamples / 2;
    strncpy(m_name, base, sizeof m_name - 1);
    c_rd = c_wr = 0;
    refill(gm_is_lowmem() ? 4 : 8);    /* 8 KB (1 s) on DS, 16 KB (2 s) on DSi before starting */
    irqDisable(IRQ_TIMER(MUS_TIMER)); REG_IF = IRQ_TIMER(MUS_TIMER);   /* v0.7: setup decodes must not race the IRQ */
    d_pred = m_hdr.pred0; d_idx = m_hdr.idx0; d_samp = 0; m_ended = 0; m_active = 1;
    for (int c = 0; c < NCHUNK; c++) decode_chunk(pcm + c * CHUNK);
    DC_FlushRange(pcm, sizeof pcm);
    next_abs = NCHUNK; elapsed = 0; last_cnt = 0;
    if (!m_irq_set) { irqSet(IRQ_TIMER(MUS_TIMER), music_irq); m_irq_set = 1; }
    /* v0.7 ROOT CAUSE FIX: the channel period must be EXACTLY what the ARM7 programs: BlocksDS SOUNDXTMR_FREQ(n) =
       (-(BUS_CLOCK>>1) - (n+1)/2) / n -> 1023 for 16384 Hz, not 0x1000000/n = 1024. With 1024 the timer ran 0.1% slow
       vs the channel: one 512-sample chunk of drift every ~32 s, so after ~1 min the hardware played ring slots the
       IRQ had not refilled yet (stale 250 ms-old audio = "repeats a fragment") and later skipped ahead ("speeds up"). */
    uint32_t T = ((BUS_CLOCK >> 1) + ((m_hdr.rate + 1) >> 1)) / m_hdr.rate;
    TIMER_DATA(MUS_TIMER) = (u16)(65536u - 16u * T);  /* CHUNK*2T bus cycles / 64 */
    REG_IF = IRQ_TIMER(MUS_TIMER);                    /* drop a stale tick of the previous track */
    irqEnable(IRQ_TIMER(MUS_TIMER));
    TIMER_DATA(CNT_TIMER) = 0; TIMER_CR(CNT_TIMER) = TIMER_ENABLE | TIMER_CASCADE;
    /* soundPlaySample() waits for the ARM7's reply (channel started) -> start the timer right after it */
    m_chan = soundPlaySample(pcm, SoundFormat_16Bit, sizeof pcm, (u16)m_hdr.rate, (u8)m_vol, 0, true, 0);
    if (m_chan >= 0) {   /* right half of the pair; starts a few us later: inaudible (separate speakers, 61us/sample) */
        m_chan2 = soundPlaySample(pcm, SoundFormat_16Bit, sizeof pcm, (u16)m_hdr.rate, (u8)m_vol, 127, true, 0);
        if (m_chan2 < 0) soundSetPan(m_chan, 64);     /* only one channel free: centred (half level per side) */
    }
    TIMER_CR(MUS_TIMER) = TIMER_ENABLE | TIMER_IRQ_REQ | TIMER_DIV_64;
    if (m_chan < 0) plat_music_stop();
}

void plat_music_volume(float v) {
    /* GML gain (sxeasy: v/100 + global.mvol, clamped to 0..1 in audio_sound_gain) -> channel volume, 1.0 = 127 (max).
       Default settings (MUSIC 100%) always give 127; loudness comes from the tracks (-14 LUFS) + the L/R pair. */
    int vol = (int)(v * 127.0f + 0.5f); if (vol < 0) vol = 0; if (vol > 127) vol = 127;
    if (vol == m_vol) return;          /* GML re-sends the gain every frame in some rooms: no FIFO spam */
    m_vol = vol;
    if (m_chan >= 0) soundSetVolume(m_chan, (u8)vol);
    if (m_chan2 >= 0) soundSetVolume(m_chan2, (u8)vol);
}
#endif
