#ifndef ASM_VECTORS_H
#define ASM_VECTORS_H

#include <stdint.h>
#include <math.h>
#include "engine/engines/sample.h"

#define ASM_TEST_FRAMES 32u
#define ASM_SAMPLE_LEN  256u

static void asm_build_test_pcm(int16_t *mono, int16_t *stereo)
{
    uint32_t rng = 0x12345678u;
    for (uint32_t i = 0; i < ASM_SAMPLE_LEN; i++) {
        rng = rng * 1664525u + 1013904223u;
        int16_t s1 = (int16_t)((int32_t)(rng >> 16) - 32768);
        rng = rng * 1664525u + 1013904223u;
        int16_t s2 = (int16_t)((int32_t)(rng >> 16) - 32768);
        mono[i] = s1;
        stereo[i * 2u] = s1;
        stereo[i * 2u + 1u] = s2;
    }
}

static void asm_init_out(float *buf, uint32_t n, int nonzero)
{
    for (uint32_t i = 0; i < n; i++) {
        buf[i] = nonzero ? ((float)((int32_t)i - 16) * (1.0f / 128.0f)) : 0.0f;
    }
}

#endif
