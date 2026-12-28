#ifndef ENGINE_DSP_H
#define ENGINE_DSP_H

/* Small, dependency-free DSP helpers shared by the engines.
 *
 * Everything is float: the MK66 FPU is single precision only, and the host
 * build uses -Wdouble-promotion -fsingle-precision-constant -Werror.
 */

#include <math.h>
#include "rt/fastmath.h"
#include <stdint.h>

#include "ram.h"
#include "sine_table.h"
#include "dsp_lut.h"

#define DSP_PI      3.14159265358979f
#define DSP_TWO_PI  6.28318530717959f
#define DSP_FLUSH   1.0e-20f

ENGINE_INLINE float dsp_clampf(float x, float lo, float hi)
{
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

ENGINE_INLINE float dsp_flushf(float x)
{
#if defined(__arm__) && PLAY
    /* Hardware FPSCR.FZ (and FPDSCR.FZ for ISRs) flushes subnormals in 0 cyc. */
    return x;
#else
    return (fast_fabsf(x) < DSP_FLUSH) ? 0.0f : x;
#endif
}

ENGINE_INLINE float dsp_softclip(float x)
{
    /* Old-shaped knee: exactly linear below 0.9, quadratic above it to 1.0.
     * No division and no branch on the sign. */
    union { float f; uint32_t u; } v, w;
    uint32_t sign;
    float a, d, y;

    v.f = x;
    sign = v.u & 0x80000000u;
    v.u &= 0x7FFFFFFFu;
    a = v.f;
    if (a <= 0.9f) {
        y = a;
    } else {
        d = a - 0.9f;
        if (d > 0.6f) d = 0.6f;
        d = 1.0f - d * (1.0f / 0.6f);
        y = 0.9f + 0.1f * (1.0f - d * d);
    }
    w.f = y;
    w.u = sign | (w.u & 0x7FFFFFFFu);
    return w.f;
}

/* One period of a sine, phase in [0, 1).  Linear interpolation of a 1024-entry
 * table: max error about 1e-5, and no libm call in the audio path. */
static inline float dsp_sine(float phase)
{
    float x = phase * (float)DSP_SINE_TABLE_SIZE;
    int i = (int)x;
    float f = x - (float)i;
    float a, b;
    i &= DSP_SINE_TABLE_SIZE - 1;
    a = dsp_sine_table[i];
    b = dsp_sine_table[i + 1];
    return a + (b - a) * f;
}

/* Integer-phase sine for engines that keep a 32-bit phase accumulator.
 * The top 10 bits index the same 1024-entry table; the low 22 bits
 * interpolate. */
static inline float dsp_sine_u32(uint32_t phase)
{
    uint32_t i = phase >> 22;
    float f = (float)(phase & 0x3FFFFFu) * (1.0f / 4194304.0f);
    float a = dsp_sine_table[i];
    float b = dsp_sine_table[i + 1];

    return a + (b - a) * f;
}

/* Nearest-index 4096-entry sine for the hot FM/wave loops. */
static inline float dsp_sine_u32_fast(uint32_t phase)
{
#if defined(__arm__) && PLAY
    return dsp_sine_table[phase >> 22];
#else
    return dsp_sine_table4096[phase >> 20];
#endif
}

static inline float dsp_midi_hz(int note)
{
    return 440.0f * dsp_lut_exp2(((float)note - 69.0f) * (1.0f / 12.0f));
}

/* ------------------------------------------------------------------ RNG --- */
typedef struct {
    uint32_t state;
} dsp_rng_t;

static inline void dsp_rng_seed(dsp_rng_t *r, uint32_t seed)
{
    r->state = seed ? seed : 0x9E3779B9u;
}

static inline uint32_t dsp_rng_u32(dsp_rng_t *r)
{
    uint32_t x = r->state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    r->state = x;
    return x;
}

/* Uniform in [-1, 1). */
static inline float dsp_rng_bipolar(dsp_rng_t *r)
{
    return (float)(int32_t)dsp_rng_u32(r) * (1.0f / 2147483648.0f);
}

/* Uniform in [0, 1). */
static inline float dsp_rng_unipolar(dsp_rng_t *r)
{
    return (float)(dsp_rng_u32(r) >> 8) * (1.0f / 16777216.0f);
}


/* Integer power by squaring; avoids libm fast_powf(x, 32) in block-coefficient
 * updates and keeps the .ramfunc_hi path self-contained. */
static inline float dsp_pow_int(float base, uint32_t n)
{
    float r = 1.0f;

    while (n) {
        if (n & 1u) r *= base;
        base *= base;
        n >>= 1;
    }
    return r;
}

/* ------------------------------------------------------------ SVF filter --- */
typedef struct {
    float ic1;
    float ic2;
} dsp_svf_t;

enum {
    DSP_SVF_LP = 0,
    DSP_SVF_BP = 1,
    DSP_SVF_HP = 2
};

static inline void dsp_svf_reset(dsp_svf_t *s)
{
    s->ic1 = 0.0f;
    s->ic2 = 0.0f;
}

/* Tanh-shaped soft saturator for the FILTER page's DRIVE stage.  Pade
 * [3/2] approximation, clamped to +/-3 where it reaches exactly +/-1:
 * tanh(x) ~ x(27 + x^2) / (27 + 9x^2) on that interval (max error about
 * 3e-4, monotonic, no division by zero, exactly odd).  Public-domain
 * rational approximation, evaluated without libm. */
ENGINE_INLINE float dsp_tanh_approx(float x)
{
    float x2;

    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    x2 = x * x;
#if PLAY
    /* Division-free Pade [3/2] via x*(27+x^2)/(27+9x^2) = x*(1/9 + (8/3)/(3+x^2)):
     * single-immediate IEEE-754 reciprocal seed (0x7F000000u - bits(3+x^2))
     * plus two Newton-Raphson steps (max error vs Pade [3/2] is 1.88e-4,
     * 1 Thumb-2 rsb, zero vdiv.f32, zero LUT loads; non-bit-identical vs Pade). */
    {
        float d = 3.0f + x2;
        union { float f; uint32_t u; } b;
        float r;

        b.f = d;
        b.u = 0x7F000000u - b.u;
        r = b.f;
        r = r * (2.0f - d * r);
        r = r * (2.0f - d * r);
        return x * (0.111111111f + 2.66666667f * r);
    }
#else
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
#endif
}

/* TPT state-variable filter (Zavalishin).  The coefficients, including the
 * 1/(1+g(g+k)) division, are computed once per block. */
typedef struct {
    float a1;
    float a2;
    float a3;
    float k;
} dsp_svf_coeff_t;

static inline void dsp_svf_coeff(float cutoff, float q, float sr,
                                 dsp_svf_coeff_t *c)
{
    float g;
    cutoff = dsp_clampf(cutoff, 20.0f, sr * 0.45f);
    /* The FILTER page's RESONANCE reaches Q 40 near self-oscillation; every
     * older caller stays at or below 20, so the wider clamp is inert for
     * them. */
    q = dsp_clampf(q, 0.5f, 40.0f);
    /* Prewarp from the tan(pi w) table (exact tan; the old Pade fit was ~3 %
     * low near Nyquist) and table reciprocals instead of divisions. */
    g = dsp_lut_tanpi(cutoff * dsp_lut_recip(sr));
    c->k = dsp_lut_recip(q);
    c->a1 = dsp_lut_recip(1.0f + g * (g + c->k));
    c->a2 = g * c->a1;
    c->a3 = g * c->a2;
}

static inline float dsp_svf_process(dsp_svf_t *s, float in,
                                    const dsp_svf_coeff_t *c, int mode)
{
    float v3 = in - s->ic2;
    float v1 = c->a1 * s->ic1 + c->a2 * v3;
    float v2 = s->ic2 + c->a2 * s->ic1 + c->a3 * v3;
    float low, band, high;

    s->ic1 = dsp_flushf(2.0f * v1 - s->ic1);
    s->ic2 = dsp_flushf(2.0f * v2 - s->ic2);

    low = v2;
    band = v1;
    high = in - c->k * v1 - v2;
    if (mode == DSP_SVF_BP) return band;
    if (mode == DSP_SVF_HP) return high;
    return low;
}

/* SVF without the denormal flush; FZ is set by engine_init. */
ENGINE_INLINE float dsp_svf_process_raw(dsp_svf_t *s, float in,
                                        const dsp_svf_coeff_t *c, int mode)
{
    float v3 = in - s->ic2;
    float v1 = c->a1 * s->ic1 + c->a2 * v3;
    float v2 = s->ic2 + c->a2 * s->ic1 + c->a3 * v3;

    s->ic1 = 2.0f * v1 - s->ic1;
    s->ic2 = 2.0f * v2 - s->ic2;
    if (mode == DSP_SVF_BP) return v1;
    if (mode == DSP_SVF_HP) return in - c->k * v1 - v2;
    return v2;
}

/* All three taps from ONE state update, for the FILTER page's MORPH blend.
 * The taps are the same LP/BP/HP the three-mode version returns; making
 * three calls would advance the state three times per sample. */
ENGINE_INLINE void dsp_svf_taps(dsp_svf_t *s, float in,
                               const dsp_svf_coeff_t *c,
                               float *lp, float *bp, float *hp)
{
    float v3 = in - s->ic2;
    float v1 = c->a1 * s->ic1 + c->a2 * v3;
    float v2 = s->ic2 + c->a2 * s->ic1 + c->a3 * v3;

    s->ic1 = 2.0f * v1 - s->ic1;
    s->ic2 = 2.0f * v2 - s->ic2;
    *lp = v2;
    *bp = v1;
    *hp = in - c->k * v1 - v2;
}

#endif
