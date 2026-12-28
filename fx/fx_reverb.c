#include "fx/fx_reverb.h"
#include "rt/fastmath.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>

#include <stddef.h>

/* The FDN lines share one flat uint16_t array and fixed offsets, so the tank
 * loop reads/writes them from one base pointer. */
_Static_assert(FX_RV_END_L3 == FX_REVERB_FDN_TOTAL, "reverb FDN flat end");


/* 15-tap halfband, Hann-windowed.  The passband is flat to about 6.6 kHz
 * (+/-0.05 dB) and the stopband is -44 dB or better above 15.4 kHz, so the
 * band that folds into 0-6.6 kHz comes back at least 44 dB down.  The older
 * sharp design peaked at -26 dB above 13 kHz (BUG_HUNT P12 follow-up): hats
 * and bright saws still smeared the tail.  This trades a wider transition
 * band (12-15 kHz) for the deeper stopband where it is heard. */
static const float k_hb_h0 = -0.00172546f;
static const float k_hb_h2 =  0.01959021f;
static const float k_hb_h4 = -0.07313120f;
static const float k_hb_h6 =  0.30526645f;
static const float k_hb_h7 =  0.50000000f;

/* Block windows for the SDRAM predelay: one contiguous read run and one
 * write run per 16-sample half-rate block. */
#define RV_SPAN 16

size_t fx_reverb_memory_bytes(void)
{
    return sizeof(fx_reverb_lines_t);
}

void fx_reverb_params_default(fx_reverb_params_t *p)
{
    p->predelay_ms = 20.0f;
    p->decay_s = 2.0f;
    p->damping_hz = 6000.0f;
    p->size = 1.0f;
    p->mod_depth = 0.3f;
    p->mod_rate_hz = 1.0f;
    p->width = 1.0f;
    p->lowcut_hz = 80.0f;
    p->mix = 0.3f;
}

#if defined(__arm__)
/* One reverb instance on the board (g_fx.reverb): its tank lives in
 * SRAM as half floats (.bss, single-cycle data access). */
static fx_reverb_tank_t s_reverb_tank;
#endif

void fx_reverb_init(fx_reverb_t *st)
{
    memset(st, 0, sizeof(*st));
    st->enabled = 1;
#ifndef __arm__
    /* Host tests: each instance owns its lines.  The board attaches SDRAM
     * lines from the app before the first block. */
    st->lines = calloc(1, sizeof(*st->lines));
    st->tk = calloc(1, sizeof(*st->tk));
#else
    st->tk = &s_reverb_tank;
#endif
    if (st->lines) memset(st->lines, 0, sizeof(*st->lines));
    if (st->tk) memset(st->tk, 0, sizeof(*st->tk));
    fx_reverb_params_t def;
    fx_reverb_params_default(&def);
    fx_reverb_prepare(st, &def);
}

void fx_reverb_attach(fx_reverb_t *st, fx_reverb_lines_t *lines)
{
    if (!st) return;
    st->lines = lines;
    if (lines) memset(lines, 0, sizeof(*lines));
}

void fx_reverb_prepare(fx_reverb_t *st, const fx_reverb_params_t *p)
{
    /* Predelay samples at 22.05 kHz */
    float pre = p->predelay_ms * 0.001f * FX_HALF_RATE;
    if (pre < 0.0f) {
        pre = 0.0f;
    }
    if (pre > (float)(FX_REVERB_PREDELAY_MAX - 1)) {
        pre = (float)(FX_REVERB_PREDELAY_MAX - 1);
    }
    st->predelay_samples = (uint16_t)pre;

    /* Per-line RT60 gains and size-scaled tap lengths for the 4-line FDN.
     * p->size in [0.5, 1.5] scales the active tap length across [0.5, 1.0] of
     * the fixed tank buffers (0.5 = tight room, 1.0 = medium hall, 1.5 = full
     * prime lengths).  Odd lengths preserve clean modal density. */
    float rt60 = p->decay_s;
    if (rt60 < 0.1f) {
        rt60 = 0.1f;
    }
    float size = p->size;
    if (size < 0.5f) {
        size = 0.5f;
    }
    if (size > 1.5f) {
        size = 1.5f;
    }
    float size_scale = 0.25f + 0.5f * size;
    static const uint16_t k_fdn_len[4] = {
        FX_REVERB_FDN0_LEN, FX_REVERB_FDN1_LEN,
        FX_REVERB_FDN2_LEN, FX_REVERB_FDN3_LEN
    };
    for (int i = 0; i < 4; i++) {
        uint16_t len = (size >= 1.4999f)
                           ? k_fdn_len[i]
                           : (uint16_t)((uint16_t)((float)k_fdn_len[i] * size_scale + 0.5f) | 1u);
        if (len < 65u) len = 65u;
        if (len > k_fdn_len[i]) len = k_fdn_len[i];
        st->fdn_len[i] = len;
        float g = fast_expf(-6.907755f * (float)len /
                            (FX_HALF_RATE * rt60));
        st->g_line[i] = 0.5f * g;
    }

    /* Damping 1-pole filter alpha (above tank Nyquist = undamped bypass). */
    float damp_hz = p->damping_hz;
    if (damp_hz < 100.0f) {
        damp_hz = 100.0f;
    }
    if (damp_hz >= FX_HALF_RATE * 0.49f) {
        st->damp_alpha = 1.0f;
    } else {
        st->damp_alpha = 1.0f - fast_expf(-2.0f * 3.14159265f * damp_hz / FX_HALF_RATE);
    }

    /* Lowcut 1-pole HPF alpha */
    float lc_hz = p->lowcut_hz;
    if (lc_hz < 10.0f) {
        lc_hz = 10.0f;
    }
    if (lc_hz > 1000.0f) {
        lc_hz = 1000.0f;
    }
    st->lowcut_alpha = 1.0f - fast_expf(-2.0f * 3.14159265f * lc_hz / FX_HALF_RATE);

    /* LFO modulation: store both single-sample and 16-sample block increments */
    float rate = p->mod_rate_hz;
    if (rate < 0.05f) {
        rate = 0.05f;
    }
    if (rate > 10.0f) {
        rate = 10.0f;
    }
    float inc = 2.0f * 3.14159265f * rate / FX_HALF_RATE;
    float inc_blk = inc * (float)RV_SPAN;
    st->lfo_cos = fast_cosf(inc);
    st->lfo_sin = fast_sinf(inc);
    st->lfo_cos_blk = fast_cosf(inc_blk);
    st->lfo_sin_blk = fast_sinf(inc_blk);
    if (st->lfo_c == 0.0f && st->lfo_s == 0.0f) {
        st->lfo_c = 1.0f;
        st->lfo_s = 0.0f;
    }
    st->mod_depth_samples = p->mod_depth * 8.0f; /* 0 to 8 samples */

    st->width = p->width;
    st->mix = p->mix;
}

void fx_reverb_copy_prepared(fx_reverb_t *dst, const fx_reverb_t *src)
{
    if (!dst || !src) return;
    dst->predelay_samples = src->predelay_samples;
    for (int i = 0; i < 4; i++) {
        dst->fdn_len[i] = src->fdn_len[i];
        dst->g_line[i] = src->g_line[i];
    }
    dst->damp_alpha = src->damp_alpha;
    dst->lowcut_alpha = src->lowcut_alpha;
    dst->lfo_cos = src->lfo_cos;
    dst->lfo_sin = src->lfo_sin;
    dst->lfo_cos_blk = src->lfo_cos_blk;
    dst->lfo_sin_blk = src->lfo_sin_blk;
    dst->mod_depth_samples = src->mod_depth_samples;
    dst->width = src->width;
    dst->mix = src->mix;
}

/* Half-float tank access.  Board: VCVTB (one instruction each way, IEEE
 * half, round to nearest).  Splitting vmov and vcvtb into separate asm
 * statements allows GCC to pipeline consecutive ldrh loads and schedule
 * integer wrap arithmetic across the core->FPU transfer latency. */
#if !defined(__arm__)
static inline float rv_h2f(uint16_t h)
{
    uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t man = h & 0x3FFu;
    union { uint32_t u; float f; } v;

    if (exp == 0) {
        /* Zero or subnormal: man * 2^-24 is exact in float. */
        v.f = (float)man * (1.0f / 16777216.0f);
        v.u |= sign;
        return v.f;
    }
    if (exp == 31) {
        v.u = sign | 0x7F800000u | (man << 13);
        return v.f;
    }
    v.u = sign | ((exp + 112u) << 23) | (man << 13);
    return v.f;
}

static inline uint16_t rv_f2h(float f)
{
    union { float f; uint32_t u; } v = { f };
    uint32_t sign = (v.u >> 16) & 0x8000u;
    uint32_t a = v.u & 0x7FFFFFFFu;

    if (a >= 0x7F800000u)                       /* Inf / NaN */
        return (uint16_t)(sign | 0x7C00u | (a > 0x7F800000u ? 0x200u : 0u));
    if (a >= 0x477FF000u)                       /* rounds past 65504 */
        return (uint16_t)(sign | 0x7C00u);
    if (a >= 0x38800000u) {                     /* normal half */
        uint32_t r = a - 0x38000000u;           /* rebias 127 -> 15 */
        uint32_t h = r >> 13;
        uint32_t rem = r & 0x1FFFu;

        if (rem > 0x1000u || (rem == 0x1000u && (h & 1u))) h++;
        return (uint16_t)(sign | h);
    }
    if (a < 0x33000000u)                        /* below half of 2^-24 */
        return (uint16_t)sign;
    {
        /* Subnormal half: round (a as float) / 2^-24 to nearest even. */
        uint32_t e = a >> 23;
        uint32_t m = (a & 0x7FFFFFu) | 0x800000u;
        uint32_t shift = 126u - e;              /* 14..24 */
        uint32_t h = m >> shift;
        uint32_t rem = m & ((1u << shift) - 1u);
        uint32_t half = 1u << (shift - 1u);

        if (rem > half || (rem == half && (h & 1u))) h++;
        return (uint16_t)(sign | h);
    }
}
#endif

FX_INLINE float rv_ld(const uint16_t *b, uint32_t i)
{
#if defined(__arm__)
    float f;
    uint32_t h = b[i];

    __asm__ ("vmov %0, %1" : "=t" (f) : "r" (h));
    __asm__ ("vcvtb.f32.f16 %0, %0" : "+t" (f));
    return f;
#else
    return rv_h2f(b[i]);
#endif
}

FX_INLINE void rv_st(uint16_t *b, uint32_t i, float x)
{
#if defined(__arm__)
    uint32_t h;

    __asm__ ("vcvtb.f16.f32 %0, %0" : "+t" (x));
    __asm__ ("vmov %0, %1" : "=r" (h) : "t" (x));
    b[i] = (uint16_t)h;
#else
    b[i] = rv_f2h(x);
#endif
}

FX_INLINE float allpass16(uint16_t *buf, uint32_t len, uint32_t *idx, float in, float g)
{
    uint32_t i = *idx;
    float buf_out = rv_ld(buf, i);
    float y = -g * in + buf_out;

    rv_st(buf, i, in + g * y);
    if (++i >= len) i = 0;
    *idx = i;
    return y;
}

/* Flat-indexed tank helpers: wr_idx is pre-biased into [off, end), so all
 * tank reads/writes share a single base pointer register (tb = T->line) and
 * emit a single indexed Thumb-2 ldrh/strh without extra base registers. */
FX_INLINE uint32_t tap_idx_flat(uint32_t off, uint32_t len,
                                uint32_t wr_idx, uint32_t tap_offset)
{
    int32_t rd = (int32_t)wr_idx - (int32_t)tap_offset;

    /* tap_offset can be len + the LFO depth (up to 8), so one wrap is not
     * always enough. */
    if (rd < (int32_t)off) rd += (int32_t)len;
    if (rd < (int32_t)off) rd += (int32_t)len;
    return (uint32_t)rd;
}

FX_INLINE void rv_ld2(const uint16_t *tb, uint32_t i0, uint32_t i1,
                      float *f0, float *f1)
{
#if defined(__arm__)
    float a, b;
    uint32_t h0 = tb[i0];
    uint32_t h1 = tb[i1];

    __asm__ ("vmov %0, %1" : "=t" (a) : "r" (h0));
    __asm__ ("vmov %0, %1" : "=t" (b) : "r" (h1));
    __asm__ ("vcvtb.f32.f16 %0, %0" : "+t" (a));
    __asm__ ("vcvtb.f32.f16 %0, %0" : "+t" (b));
    *f0 = a;
    *f1 = b;
#else
    *f0 = rv_h2f(tb[i0]);
    *f1 = rv_h2f(tb[i1]);
#endif
}

/* Fractional read of a tank line: tap_offset is the integer part and frac
 * the 0..1 step towards the next older sample.  Used for the block-rate LFO
 * modulation of the four FDN lines. */
FX_INLINE float tap16_frac(const uint16_t *tb, uint32_t off, uint32_t len,
                           uint32_t wr_idx, uint32_t tap_offset, float frac)
{
    uint32_t i0 = tap_idx_flat(off, len, wr_idx, tap_offset);
    uint32_t i1 = (i0 == off) ? (off + len - 1u) : (i0 - 1u);
    float s0, s1;

    rv_ld2(tb, i0, i1, &s0, &s1);
    return s0 + frac * (s1 - s0);
}

static inline void rv_copy(float *dst, const float *src, uint32_t n)
{
#pragma GCC unroll 4
    for (uint32_t i = 0; i < n; i++) dst[i] = src[i];
}

static FX_RAMFUNC void rv_diffusers_pass(fx_reverb_t *st, fx_reverb_tank_t *T,
                                         float *pre, uint32_t n)
{
    uint32_t i_diff1 = st->idx_diff1;
    uint32_t i_diff3 = st->idx_diff3;
#if PLAY
    for (uint32_t k = 0; k < n; k++) {
        float d = allpass16(T->diff1, FX_REVERB_DIFF1_LEN, &i_diff1, pre[k], 0.75f);
        pre[k] = allpass16(T->diff3, FX_REVERB_DIFF3_LEN, &i_diff3, d, 0.625f);
    }
    st->idx_diff1 = (uint16_t)i_diff1;
    st->idx_diff3 = (uint16_t)i_diff3;
#else
    uint32_t i_diff2 = st->idx_diff2;
    uint32_t i_diff4 = st->idx_diff4;

    for (uint32_t k = 0; k < n; k++) {
        float d = allpass16(T->diff1, FX_REVERB_DIFF1_LEN, &i_diff1, pre[k], 0.75f);
        d = allpass16(T->diff2, FX_REVERB_DIFF2_LEN, &i_diff2, d, 0.75f);
        d = allpass16(T->diff3, FX_REVERB_DIFF3_LEN, &i_diff3, d, 0.625f);
        pre[k] = allpass16(T->diff4, FX_REVERB_DIFF4_LEN, &i_diff4, d, 0.625f);
    }

    st->idx_diff1 = (uint16_t)i_diff1;
    st->idx_diff2 = (uint16_t)i_diff2;
    st->idx_diff3 = (uint16_t)i_diff3;
    st->idx_diff4 = (uint16_t)i_diff4;
#endif
}

static FX_RAMFUNC void rv_fdn_pass(fx_reverb_t *st, uint16_t *tb,
                                   const float *pre, uint32_t n,
                                   float m0, float m1, float m2, float m3,
                                   float *half_out_l, float *half_out_r,
                                   float g_pos, float g_neg)
{
    const float damp_alpha = st->damp_alpha;
    const float g0 = st->g_line[0];
    const float g1 = st->g_line[1];
    const float g2 = st->g_line[2];
    const float g3 = st->g_line[3];
    float s0 = st->damp0, s1 = st->damp1, s2 = st->damp2, s3 = st->damp3;
    uint32_t i0 = (uint32_t)st->idx_line0 + FX_RV_OFF_L0;
    uint32_t i1 = (uint32_t)st->idx_line1 + FX_RV_OFF_L1;
    uint32_t i2 = (uint32_t)st->idx_line2 + FX_RV_OFF_L2;
    uint32_t i3 = (uint32_t)st->idx_line3 + FX_RV_OFF_L3;

    /* Block-rate modulation: the integer tap and fraction stay constant for
     * this span.  Two loads plus one lerp per line replace a single integer
     * read, and remove the one-sample delay jumps of a truncated LFO.
     *
     * The modulation must stay below the line length: a tap above L wraps to
     * a near-zero delay and destroys the tail.  Centre the swing on
     * L - depth so the zero-modulation delay is exactly L (the odd prime
     * length) and the maximum tap is L.  The read happens before the write,
     * so tap L reads the oldest sample, not the new one. */
    const float dmax = st->mod_depth_samples;
    float o0 = (float)st->fdn_len[0] - dmax + m0;
    float o1 = (float)st->fdn_len[1] - dmax + m1;
    float o2 = (float)st->fdn_len[2] - dmax + m2;
    float o3 = (float)st->fdn_len[3] - dmax + m3;
    uint32_t t0 = (uint32_t)(int32_t)o0;
    uint32_t t1 = (uint32_t)(int32_t)o1;
    uint32_t t2 = (uint32_t)(int32_t)o2;
    uint32_t t3 = (uint32_t)(int32_t)o3;
    float f0 = o0 - (float)t0;
    float f1 = o1 - (float)t1;
    float f2 = o2 - (float)t2;
    float f3 = o3 - (float)t3;

    for (uint32_t k = 0; k < n; k++) {
        float d0 = tap16_frac(tb, FX_RV_OFF_L0, FX_REVERB_FDN0_LEN, i0, t0, f0);
        float d1 = tap16_frac(tb, FX_RV_OFF_L1, FX_REVERB_FDN1_LEN, i1, t1, f1);
        float d2 = tap16_frac(tb, FX_RV_OFF_L2, FX_REVERB_FDN2_LEN, i2, t2, f2);
        float d3 = tap16_frac(tb, FX_RV_OFF_L3, FX_REVERB_FDN3_LEN, i3, t3, f3);

        s0 += damp_alpha * (d0 - s0);
        s1 += damp_alpha * (d1 - s1);
        s2 += damp_alpha * (d2 - s2);
        s3 += damp_alpha * (d3 - s3);

        /* Output straight from the four decorrelated lines: no extra reads. */
        float sum_l = s0 + s2;
        float sum_r = s1 + s3;

        half_out_l[k] = g_pos * sum_l + g_neg * sum_r;
        half_out_r[k] = g_pos * sum_r + g_neg * sum_l;

        /* Orthogonal 4x4 Hadamard feedback; the 0.5 is in g_line[]. */
        float a = s0 + s1;
        float b = s0 - s1;
        float c = s2 + s3;
        float d = s2 - s3;
        float in = pre[k];

        rv_st(tb, i0, g0 * (a + c) + in);
        rv_st(tb, i1, g1 * (b + d) - in);
        rv_st(tb, i2, g2 * (a - c) + in);
        rv_st(tb, i3, g3 * (b - d) - in);

        if (++i0 >= FX_RV_END_L0) i0 = FX_RV_OFF_L0;
        if (++i1 >= FX_RV_END_L1) i1 = FX_RV_OFF_L1;
        if (++i2 >= FX_RV_END_L2) i2 = FX_RV_OFF_L2;
        if (++i3 >= FX_RV_END_L3) i3 = FX_RV_OFF_L3;
    }

    st->idx_line0 = (uint16_t)(i0 - FX_RV_OFF_L0);
    st->idx_line1 = (uint16_t)(i1 - FX_RV_OFF_L1);
    st->idx_line2 = (uint16_t)(i2 - FX_RV_OFF_L2);
    st->idx_line3 = (uint16_t)(i3 - FX_RV_OFF_L3);
#if !PLAY
    st->damp0 = fx_flush_denormal(s0);
    st->damp1 = fx_flush_denormal(s1);
    st->damp2 = fx_flush_denormal(s2);
    st->damp3 = fx_flush_denormal(s3);
#else
    st->damp0 = s0;
    st->damp1 = s1;
    st->damp2 = s2;
    st->damp3 = s3;
#endif
}

/* Out of line on purpose: 26 inlined copies cost 15 KB of SRAM_L. */
static FX_RAMFUNC void rv_span_in(float *dst, const float *line, uint32_t len,
                          int32_t start, uint32_t n)
{
    uint32_t a;

    while (start < 0) start += (int32_t)len;
    while ((uint32_t)start >= len) start -= (int32_t)len;
    a = len - (uint32_t)start;
    if (a >= n) {
        rv_copy(dst, line + start, n);
    } else {
        rv_copy(dst, line + start, a);
        rv_copy(dst + a, line, n - a);
    }
}

static FX_RAMFUNC void rv_span_out(float *line, uint32_t len, uint32_t start,
                           const float *src, uint32_t n)
{
    uint32_t a = len - start;

    if (a >= n) {
        rv_copy(line + start, src, n);
    } else {
        rv_copy(line + start, src, a);
        rv_copy(line, src + a, n - a);
    }
}

FX_INLINE uint16_t rv_adv(uint16_t idx, uint32_t n, uint32_t len)
{
    uint32_t i = (uint32_t)idx + n;

    if (i >= len) i -= len;
    return (uint16_t)i;
}

static FX_RAMFUNC void fx_reverb_process_span(fx_reverb_t *st,
                       const float *restrict in_l, const float *restrict in_r,
                       float *restrict out_l, float *restrict out_r,
                       uint32_t frames)
{
    float half_in_l[RV_SPAN];
    float half_out_l[RV_SPAN];
    float half_out_r[RV_SPAN];

    uint32_t num_half = frames >> 1;
    if (num_half > RV_SPAN) {
        num_half = RV_SPAN;
    }
    const uint32_t n = num_half;

    /* 1. Mono sum, then decimate 44.1 kHz to 22.05 kHz with one halfband
     *    FIR.  Writing to a mirrored 32-float history allows all 9 tap
     *    reads to use constant immediate offsets (d[1]..d[15]) with zero
     *    per-tap (c + offset) & 15 bitmasking.
     *
     *    The board build (PLAY) used to average the two input samples instead
     *    (0.5 * (x[2k] + x[2k+1])).  That has almost no stop band: everything
     *    between 11 and 22 kHz (hats, bright saws) folded into the audible
     *    range, and the reverb tail turned it into a smeared, bit-crushed
     *    wash (BUG_HUNT P12).  The filter costs about a hundred cycles a
     *    block. */
    uint32_t dec_idx = st->fir_dec_idx;
    float *dec_buf = st->fir_dec_l;
    for (uint32_t k = 0; k < n; k++) {
#if PLAY
        float s0 = in_l[2u * k];            /* the send bus is already mono */
        float s1 = in_l[2u * k + 1u];

        (void)in_r;
#else
        float s0 = 0.5f * (in_l[2 * k]     + in_r[2 * k]);
        float s1 = 0.5f * (in_l[2 * k + 1] + in_r[2 * k + 1]);
#endif

        dec_buf[dec_idx]      = s0;
        dec_buf[dec_idx + 16] = s0;
        dec_idx = (dec_idx + 1) & 15u;

        dec_buf[dec_idx]      = s1;
        dec_buf[dec_idx + 16] = s1;
        dec_idx = (dec_idx + 1) & 15u;

        /* Symmetric 15-tap halfband; centre at dec_idx + 8. */
        const float *d = &dec_buf[dec_idx];
        half_in_l[k] = k_hb_h7 * d[8]
                     + k_hb_h6 * (d[9]  + d[7])
                     + k_hb_h4 * (d[11] + d[5])
                     + k_hb_h2 * (d[13] + d[3])
                     + k_hb_h0 * (d[15] + d[1]);
    }
    st->fir_dec_idx = (uint8_t)dec_idx;

    /* 2a. Input lowcut + SDRAM predelay + 4 series input diffusers.
     *     Running the 4 input diffusers in their own pass before the tank
     *     loop eliminates 4 live index registers (i_diff1..4) from the main
     *     feedback loop so all remaining indices fit in Cortex-M4 GPRs. */
    const float lowcut_alpha = st->lowcut_alpha;
    const uint16_t predelay_len = st->predelay_samples;
    fx_reverb_lines_t *L = st->lines;
    fx_reverb_tank_t *T = st->tk;
    float ins[RV_SPAN], pre[RV_SPAN];
    const uint16_t p0 = st->idx_predelay;

    if (n == 0u) {
        if (frames == 1u) {
            out_l[0] = 0.0f;
            out_r[0] = 0.0f;
        }
        return;
    }
    ins[0] = 0.0f;

    for (uint32_t k = 0; k < n; k++) {
        ins[k] = fx_onepole_hp_step(&st->lowcut_l, half_in_l[k], lowcut_alpha);
    }
    if (predelay_len > 0) {
        uint32_t n_rd = (predelay_len < n) ? predelay_len : n;
        rv_span_in(pre, L->buf_predelay, FX_REVERB_PREDELAY_MAX,
                   (int32_t)p0 - (int32_t)predelay_len, n_rd);
        for (uint32_t k = n_rd; k < n; k++) {
            pre[k] = ins[k - predelay_len];
        }
    } else {
        for (uint32_t k = 0; k < n; k++) {
            pre[k] = ins[k];
        }
    }
    rv_span_out(L->buf_predelay, FX_REVERB_PREDELAY_MAX, p0, ins, n);
    st->idx_predelay = rv_adv(p0, n, FX_REVERB_PREDELAY_MAX);

    rv_diffusers_pass(st, T, pre, n);

    /* 2b. Modulation LFO at block rate.  The four FDN lines use a quadrature
     *     pair with alternating signs; the values are sampled at the start of
     *     the span and the phasor advances once for the whole span. */
    float lfo_c = st->lfo_c;
    float lfo_s = st->lfo_s;
    const float mod_depth = st->mod_depth_samples;

    float m0 = mod_depth * lfo_s;
    float m1 = mod_depth * lfo_c;
    float m2 = -m0;
    float m3 = -m1;

    if (n == RV_SPAN) {
        const float cb = st->lfo_cos_blk;
        const float sb = st->lfo_sin_blk;
        const float nc = lfo_c * cb - lfo_s * sb;
        const float ns = lfo_s * cb + lfo_c * sb;
        lfo_c = nc;
        lfo_s = ns;
    } else {
        const float c_step = st->lfo_cos;
        const float s_step = st->lfo_sin;
        for (uint32_t k = 0; k < n; k++) {
            float nc = lfo_c * c_step - lfo_s * s_step;
            float ns = lfo_s * c_step + lfo_c * s_step;
            lfo_c = nc;
            lfo_s = ns;
        }
    }

    /* 2c. 4-line Hadamard FDN tank. */
    {
        const float width = st->width;
        const float g_pos = 0.3f * (1.0f + width);
        const float g_neg = 0.3f * (1.0f - width);

        rv_fdn_pass(st, T->line, pre, n, m0, m1, m2, m3,
                    half_out_l, half_out_r, g_pos, g_neg);
    }

    {
        float norm = lfo_c * lfo_c + lfo_s * lfo_s;

        if (norm < 1.0e-12f) {
            lfo_c = 1.0f;
            lfo_s = 0.0f;
        } else {
            float inv = fx_fast_rsqrt(norm);

            lfo_c *= inv;
            lfo_s *= inv;
        }
#if !PLAY
        /* The board sets FPSCR.FZ|DN for the whole audio callback, so its FP
         * results can never be denormal and these repairs are dead there.
         * Same split as fx/fx_core.c. */
        st->lfo_c = fx_flush_denormal(lfo_c);
        st->lfo_s = fx_flush_denormal(lfo_s);
    }
#else
        st->lfo_c = lfo_c;
        st->lfo_s = lfo_s;
    }
#endif

    /* 3. Interpolate 22.05 kHz output back to 44.1 kHz using halfband FIR.
     *    Mirroring into a 32-float history allows constant-offset loads
     *    (pl[1]..pl[15]), and pre-scaling the tap weights by (2.0f * mix)
     *    eliminates 4 multiplies per half-sample. */
    uint32_t int_idx = st->fir_int_idx;
    float *int_l = st->fir_int_l;
    float *int_r = st->fir_int_r;
    const float mix = st->mix;
    const float mix_h6 = (2.0f * k_hb_h6) * mix;
    const float mix_h4 = (2.0f * k_hb_h4) * mix;
    const float mix_h2 = (2.0f * k_hb_h2) * mix;
    const float mix_h0 = (2.0f * k_hb_h0) * mix;

    for (uint32_t k = 0; k < n; k++) {
        float xl = half_out_l[k];
        float xr = half_out_r[k];

        int_l[int_idx]      = xl;
        int_l[int_idx + 16] = xl;
        int_r[int_idx]      = xr;
        int_r[int_idx + 16] = xr;
        int_idx = (int_idx + 1) & 15u;

        const float *pl = &int_l[int_idx];
        const float *pr = &int_r[int_idx];

        /* Even output is the delayed half-rate sample y[k-4] at pl[11].
         * The odd output is the halfband midpoint between y[k-4] (pl[11])
         * and y[k-3] (pl[12]).  The old code reused the decimator's
         * stride-2 offsets around pl[8] (y[k-7]), which centres both
         * phases on the same sample: sample-and-hold at low frequencies
         * and a full-scale mirror image of 5.5-11 kHz content. */
        out_l[2 * k] = mix * pl[11];
        out_r[2 * k] = mix * pr[11];

        /* Odd sample is halfband FIR interpolated with pre-scaled (2 * mix) taps */
        out_l[2 * k + 1] = mix_h6 * (pl[12] + pl[11])
                         + mix_h4 * (pl[13] + pl[10])
                         + mix_h2 * (pl[14] + pl[9])
                         + mix_h0 * (pl[15] + pl[8]);

        out_r[2 * k + 1] = mix_h6 * (pr[12] + pr[11])
                         + mix_h4 * (pr[13] + pr[10])
                         + mix_h2 * (pr[14] + pr[9])
                         + mix_h0 * (pr[15] + pr[8]);
    }
    st->fir_int_idx = (uint8_t)int_idx;
    if ((frames & 1u) && (2u * n) < frames) {
        out_l[2u * n] = out_l[2u * n - 1u];
        out_r[2u * n] = out_r[2u * n - 1u];
    }
}

FX_RAMFUNC void fx_reverb_process(fx_reverb_t *st,
                       const float *restrict in_l, const float *restrict in_r,
                       float *restrict out_l, float *restrict out_r,
                       uint32_t frames)
{
    uint32_t done = 0;

    /* One span is RV_SPAN half-rate samples = 32 frames.  A board block is
     * 64 frames, so process it as two spans.  The old code took
     * num_half = frames >> 1, capped it at RV_SPAN and returned, leaving the
     * second half of every board block unwritten: the reverb was silent for
     * 32 of every 64 frames, a 689 Hz gate on the wet return. */
    while (done < frames) {
        uint32_t chunk = frames - done;

        if (chunk > 2u * RV_SPAN) {
            chunk = 2u * RV_SPAN;
        }
        fx_reverb_process_span(st, in_l + done, in_r + done,
                               out_l + done, out_r + done, chunk);
        done += chunk;
    }
}