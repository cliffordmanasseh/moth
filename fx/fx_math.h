#ifndef FX_MATH_H
#define FX_MATH_H

#include <math.h>
#include <stdint.h>
#include "fx/fx_types.h"

FX_INLINE float fx_flush_denormal(float x)
{
#if defined(__arm__) && PLAY
    /* Hardware audio_fpu_init() enables FPSCR.FZ|DN so subnormals never exist
     * on the board; skip the 2 compares + branch in hot sample loops. */
    return x;
#else
    if (x > -1e-15f && x < 1e-15f) {
        return 0.0f;
    }
    return x;
#endif
}

FX_INLINE int fx_is_denormal(float x)
{
    return x != 0.0f && x > -1.17549435e-38f && x < 1.17549435e-38f;
}

FX_INLINE int fx_is_nonfinite(float x)
{
    return x != x || x > 3.40282347e+38f || x < -3.40282347e+38f;
}

FX_INLINE float fx_fast_log2(float x)
{
    if (x <= 1.17549435e-38f) {
        return -126.0f;
    }
    union {
        float f;
        uint32_t u;
    } num;
    num.f = x;
    int32_t exp = (int32_t)((num.u >> 23) & 0xFF) - 127;
    num.u = (num.u & 0x007FFFFFu) | 0x3F800000u;
    float z = num.f - 1.0f;
    /* Degree 4 minimax approximation of log2(1 + z) on [0, 1] */
    float p = z * (1.43854765f + z * (-0.67808746f + z * (0.32364232f - z * 0.08429226f)));
    return (float)exp + p;
}

FX_INLINE float fx_fast_exp2(float x)
{
    if (x <= -126.0f) {
        return 0.0f;
    }
    if (x >= 126.0f) {
        return 8.507059e+37f;
    }
    int32_t k = (int32_t)x;
    if ((float)k > x) {
        k--;
    }
    float f = x - (float)k;
    /* Degree 4 minimax approximation of 2^f on [0, 1] */
    float p = 1.0f + f * (0.69301867f + f * (0.24140448f + f * (0.05207452f + f * 0.01349313f)));
    union {
        uint32_t u;
        float f;
    } scale;
    scale.u = (uint32_t)((k + 127) << 23);
    return p * scale.f;
}

FX_INLINE float fx_lin_to_db(float lin)
{
    return 6.0205999f * fx_fast_log2(lin);
}

FX_INLINE float fx_db_to_lin(float db)
{
    return fx_fast_exp2(db * 0.1660964f);
}

/* Reciprocal square root by Newton-Raphson.  Used once per block for the
 * quadrature LFO renormalisation; no libm call from .ramfunc. */
FX_INLINE float fx_fast_rsqrt(float x)
{
    if (x <= 1.0e-12f) {
        return 1.0f;
    }
    union {
        float f;
        uint32_t u;
    } v;
    v.f = x;
    v.u = 0x5F3759DFu - (v.u >> 1);
    float y = v.f;
    y = y * (1.5f - 0.5f * x * y * y);
    y = y * (1.5f - 0.5f * x * y * y);
    return y;
}

FX_INLINE float fx_softclip(float x)
{
    if (x <= -1.5f) {
        return -1.0f;
    }
    if (x >= 1.5f) {
        return 1.0f;
    }
    return x - (4.0f / 27.0f) * x * x * x;
}

/* ----------------------------------------------------------- 1-Pole Filter -- */
typedef struct {
    float s;
} fx_onepole_t;

FX_INLINE float fx_onepole_lp_step(fx_onepole_t *f, float x, float alpha)
{
    f->s += alpha * (x - f->s);
    return f->s;
}

FX_INLINE float fx_onepole_hp_step(fx_onepole_t *f, float x, float alpha)
{
    f->s += alpha * (x - f->s);
    return x - f->s;
}

/* ----------------------------------------------------------- Pseudo-RNG ----- */
FX_INLINE uint32_t fx_xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    if (x == 0) {
        x = 0x12345678u;
    }
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

FX_INLINE float fx_prng_uniform(uint32_t *state)
{
    uint32_t r = fx_xorshift32(state);
    return (float)(r >> 8) * (1.0f / 16777216.0f);
}

#endif /* FX_MATH_H */
