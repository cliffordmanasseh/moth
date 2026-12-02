#ifndef RT_FASTMATH_H
#define RT_FASTMATH_H

/* Libm-free scalar helpers for the firmware.
 *
 * The board has a single-precision FPU, so these are inline or LUT calls:
 *   - exp/log/pow/sin/cos/atan2 come from engine/dsp_lut.* (tested at
 *     ~1e-6 relative/absolute error by tests/test_dsp_lut.c).
 *   - fabs/sqrt map to the FPU instructions.
 *   - floor/ceil/round are integer casts with a large-magnitude guard.
 * None is used in the audio callback; prepare/UI/control only.
 *
 * Host builds may keep libm; this header is still correct there. */

#include <stdint.h>

#include "engine/dsp_lut.h"

#define FASTMATH_INT_LIMIT 8388608.0f   /* 2^23: all floats here are integers */

static inline float fast_fabsf(float x)
{
    return __builtin_fabsf(x);
}

static inline float fast_floorf(float x)
{
    if (x >= FASTMATH_INT_LIMIT || x <= -FASTMATH_INT_LIMIT) return x;
    int i = (int)x;
    return (float)(i - (x < (float)i));
}

static inline float fast_ceilf(float x)
{
    if (x >= FASTMATH_INT_LIMIT || x <= -FASTMATH_INT_LIMIT) return x;
    int i = (int)x;
    return (float)(i + (x > (float)i));
}

static inline float fast_roundf(float x)
{
    if (x >= FASTMATH_INT_LIMIT || x <= -FASTMATH_INT_LIMIT) return x;
    return (x >= 0.0f) ? fast_floorf(x + 0.5f) : fast_ceilf(x - 0.5f);
}

static inline long fast_lroundf(float x)
{
    return (long)fast_roundf(x);
}

static inline float fast_sqrtf(float x)
{
    return __builtin_sqrtf(x);
}

static inline float fast_expf(float x)
{
    return dsp_lut_exp(x);
}

static inline float fast_exp2f(float x)
{
    return dsp_lut_exp2(x);
}

static inline float fast_log2f(float x)
{
    return dsp_lut_log2(x);
}

static inline float fast_logf(float x)
{
    return dsp_lut_log2(x) * 0.69314718f;
}

static inline float fast_log10f(float x)
{
    return dsp_lut_log2(x) * 0.30103000f;
}

static inline float fast_powf(float a, float b)
{
    return dsp_lut_pow(a, b);
}

static inline float fast_sinf(float x)
{
    return dsp_lut_sin(x);
}

static inline float fast_cosf(float x)
{
    return dsp_lut_cos(x);
}

static inline float fast_tanf(float x)
{
    float c = dsp_lut_cos(x);

    if (c > -1.0e-6f && c < 1.0e-6f) c = (c < 0.0f) ? -1.0e-6f : 1.0e-6f;
    return dsp_lut_sin(x) / c;
}

static inline float fast_tanhf(float x)
{
    float e;

    if (x > 15.0f) return 1.0f;
    if (x < -15.0f) return -1.0f;
    e = dsp_lut_exp(2.0f * x);
    return (e - 1.0f) / (e + 1.0f);
}

#endif /* RT_FASTMATH_H */
