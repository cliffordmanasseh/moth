#ifndef ASM_FX_CASES_H
#define ASM_FX_CASES_H

/* Delay bit-exactness: the board runs the scheduled assembly window loop
 * (fx/fx_delay_arm.c); the host runs the C reference.  Four settings that
 * exercise the window copy (375 ms and 1,999 ms), wow off/on (0/1) and the
 * feedback extremes (0.4/1.1).  Every output sample is hashed; the first
 * eight are emitted as well. */

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "fx/fx.h"

static fx_delay_lines_t asm_delay_lines __attribute__((section(".sdram_bss")));

static uint32_t asm_delay_hash(uint32_t h, const float *l, const float *r,
                               uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        uint32_t bl, br;

        memcpy(&bl, &l[i], 4);
        memcpy(&br, &r[i], 4);
        h = (h ^ bl) * 16777619u;
        h = (h ^ br) * 16777619u;
    }
    return h;
}


static void asm_run_delay_cases(asm_emit_fn emit)
{
    static const float times_ms[2] = { 375.0f, 1999.0f };
    static const float wows[2] = { 0.0f, 1.0f };
    static const float fbs[2] = { 0.4f, 1.1f };
    static float in_l[32], in_r[32], out_l[32], out_r[32];
    static float shown_l[10], shown_r[10];

    for (int t = 0; t < 2; t++) {
        for (int w = 0; w < 2; w++) {
            for (int f = 0; f < 2; f++) {
                fx_delay_t del;
                fx_delay_params_t p;
                char name[32];
                uint32_t blocks = times_ms[t] < 1000.0f
                                      ? (44100u * 10u / 10u) / 32u
                                      : (44100u * 21u / 10u) / 32u;
                uint32_t rng = 0x12345678u ^ ((uint32_t)t << 8) ^
                               ((uint32_t)w << 4) ^ (uint32_t)f;
                uint32_t h = 2166136261u;
                uint32_t nz_block = 0xFFFFFFFFu;

                fx_delay_params_default(&p);
                p.sync_div = FX_DELAY_SYNC_FREE;
                p.time_ms = times_ms[t];
                p.wow_depth = wows[w];
                p.feedback = fbs[f];
                p.mix = 0.5f;
                fx_delay_init(&del);
                fx_delay_attach(&del, &asm_delay_lines);
                fx_delay_prepare(&del, &p);

                for (uint32_t b = 0; b < blocks; b++) {
                    for (uint32_t i = 0; i < 32; i++) {
                        rng = rng * 1664525u + 1013904223u;
                        in_l[i] = ((float)(int32_t)(rng >> 8) -
                                   (float)(1 << 23)) * (1.0f / 8388608.0f);
                        rng = rng * 1664525u + 1013904223u;
                        in_r[i] = ((float)(int32_t)(rng >> 8) -
                                   (float)(1 << 23)) * (1.0f / 8388608.0f);
                    }
                    fx_delay_process(&del, in_l, in_r, out_l, out_r, 32);
                    h = asm_delay_hash(h, out_l, out_r, 32);
                    if (b == 517u) {
                        nz_block = b;
                        for (uint32_t j = 0; j < 8; j++) {
                            shown_l[j] = out_l[j];
                            shown_r[j] = out_r[j];
                        }
                    }
                }
                shown_l[8] = shown_r[8] = 0.0f;
                shown_l[9] = shown_r[9] = 0.0f;
                {
                    uint32_t bits = h;

                    memcpy(&shown_l[8], &bits, 4);
                    bits = blocks * 32u;
                    memcpy(&shown_l[9], &bits, 4);
                    (void)nz_block;
                }
                snprintf(name, sizeof name, "delay_%d_w%d_f%d",
                         (int)times_ms[t], w, f);
                emit(name, shown_l, shown_r, 10, 0);
            }
        }
    }
}

#endif
