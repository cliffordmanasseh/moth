#ifndef FX_INSERT_DSP_H
#define FX_INSERT_DSP_H

/* Inline helpers shared by more than one insert (fx/inserts/ins_*.c) and the
 * dispatcher.  Private to the insert module.  A helper used by one effect
 * only lives in that effect's file. */

#include <stdint.h>
#include "fx/fx_types.h"
#include "fx/fx_math.h"
#include "engine/dsp_lut.h"

/* UI value i, or `def` when it is missing or NaN. */
static inline float ins_pv(const float *p, int n, int i, float def)
{
    return (p && i < n && p[i] == p[i]) ? p[i] : def;
}

static inline float ins_clampf(float v, float lo, float hi)
{
    if (!(v == v)) return lo;            /* NaN -> low bound */
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* One-pole coefficient for y += a (x - y) at fc Hz.  Out of line in
 * fx_insert_dispatch.c so each insert's prepare() shares one copy instead
 * of inlining dsp_lut_exp() across every parameter branch. */
float fx_ins_onepole(float fc);

static inline float ins_onepole(float fc)
{
    return fx_ins_onepole(fc);
}

static inline float ins_dc_block(float x, float *x1, float *y1)
{
    /* 15 Hz DC blocker: y = x - x1 + R y1, R = 1 - 2 pi 15 / fs */
    const float r = 0.9978630f;
    float y = x - *x1 + r * (*y1);

    *x1 = x;
    *y1 = fx_flush_denormal(y);
    return y;
}

#endif /* FX_INSERT_DSP_H */
