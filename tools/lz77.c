/* lz77.c - GBA/NDS BIOS compatible LZ77 (type 0x10) compressor, used by mkpak.py via ctypes.
 * build: gcc -O2 -shared -fPIC -o liblz77.so lz77.c
 */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#define MINM 3
#define MAXM 18
#define WIN 4096
#define HBITS 15

/* returns compressed size or 0 on failure. out must hold at least 4 + n + n/8 + 16 bytes */
int lz77_compress(const uint8_t* in, int n, uint8_t* out) {
    int* head = (int*)malloc(sizeof(int) << HBITS);
    int* prev = (int*)malloc(sizeof(int) * (n + 1));
    if (!head || !prev) { free(head); free(prev); return 0; }
    for (int i = 0; i < (1 << HBITS); i++) head[i] = -1;
    int o = 0;
    out[o++] = 0x10; out[o++] = n & 255; out[o++] = (n >> 8) & 255; out[o++] = (n >> 16) & 255;
    int i = 0;
    while (i < n) {
        int flagpos = o++; uint8_t flags = 0;
        for (int b = 0; b < 8 && i < n; b++) {
            int best = 0, bestd = 0;
            if (i + MINM <= n) {
                uint32_t h = ((in[i] << 10) ^ (in[i + 1] << 5) ^ in[i + 2]) & ((1 << HBITS) - 1);
                int c = head[h], tries = 64;
                while (c >= 0 && i - c <= WIN && tries--) {
                    int d = i - c;
                    if (d >= 2) {   /* distance 1 is avoided for VRAM-safe decoding */
                        int l = 0, maxl = n - i < MAXM ? n - i : MAXM;
                        while (l < maxl && in[c + l] == in[i + l]) l++;
                        if (l > best) { best = l; bestd = d; if (l == MAXM) break; }
                    }
                    c = prev[c];
                }
            }
            int adv;
            if (best >= MINM) {
                flags |= 0x80 >> b;
                int d = bestd - 1;
                out[o++] = (uint8_t)(((best - 3) << 4) | (d >> 8));
                out[o++] = (uint8_t)(d & 255);
                adv = best;
            } else {
                out[o++] = in[i];
                adv = 1;
            }
            for (int k = 0; k < adv; k++, i++) {
                if (i + 2 < n) {
                    uint32_t h = ((in[i] << 10) ^ (in[i + 1] << 5) ^ in[i + 2]) & ((1 << HBITS) - 1);
                    prev[i] = head[h]; head[h] = i;
                }
            }
        }
        out[flagpos] = flags;
    }
    while (o & 3) out[o++] = 0;
    free(head); free(prev);
    return o;
}
