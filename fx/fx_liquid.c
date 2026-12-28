/* fx/fx_liquid.c - Liquid FX (Mode A: Resonate, Mode B: Dissolve)
 *
 * Kees van den Doel (2005), "Physically Based Models for Liquid Sounds":
 *   f0 = 3 / r
 *   d  = 0.13 / r + 0.0072 * r^(-3/2)
 *   a  = D * r^alpha, D = u^beta
 *   f(t) = f0 * (1 + xi * d * t)
 *   Poisson births over 50 radius classes with weights 1 / r^gamma
 *
 * Mode A: 12 bubble-tuned SVF band-pass resonators (Q = pi*f0/d clamped [2, 200]),
 * with tan-free coefficient updates, input-driven birth density, pitch lock
 * (off/octave/scale/chord), tempo sync, and internal noise source.
 *
 * Clean-room implementation based strictly on the paper's equations.
 */

#include "fx/fx_liquid.h"
#include "rt/fastmath.h"
#include "engine/ram.h"

#ifndef FX_RAMFUNC
#define FX_RAMFUNC ENGINE_FLASHFUNC
#endif

#include <math.h>
#include <string.h>

#define FX_LIQ_PI 3.14159265358979323846f
#if !PLAY
#define FX_LIQ_HIST_MASK (FX_LIQUID_HIST_FRAMES - 1u)

ENGINE_SDRAM static int16_t s_liquid_hist[FX_LIQUID_HIST_FRAMES];

/* 2-grain SRAM staging buffer (544 bytes vs 4.25 KB): shared by every Liquid
 * instance (one send/insert at a time on the board).  Lives in single-cycle
 * SRAM (.bss), keeping both SDRAM scratch traffic and audio stack usage at 0. */
static int16_t s_grain_pair[2][FX_LIQUID_GRAIN_SCRATCH] __attribute__((aligned(4)));
#endif

/* Octave 0 (MIDI 0..11, C-1..B-1) in Hz for exact table+shift MIDI->Hz. */
static const float k_oct0_hz[12] = {
    8.175798916f,  8.661957218f,  9.177023997f,  9.722718241f,
    10.300861154f, 10.913382232f, 11.562325710f, 12.249857374f,
    12.978271799f, 13.750000000f, 14.567617547f, 15.433853164f
};

static inline uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    if (x == 0u) x = 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static inline float rand_f01(uint32_t *state)
{
    return (float)(xorshift32(state) >> 8) * (1.0f / 16777216.0f);
}

static inline float fast_pow_u(float u, float beta)
{
    if (beta == 2.0f) return u * u;
    if (beta == 3.0f) return u * u * u;
    if (beta == 4.0f) {
        float u2 = u * u;
        return u2 * u2;
    }
    if (beta == 1.0f) return u;
    if (beta <= 0.0f) return 1.0f;
    return fast_powf(u, beta);
}

static inline float midi_int_to_hz(int m)
{
    if (m < 0) m = 0;
    if (m > 127) m = 127;
    int oct = m / 12;
    return k_oct0_hz[m - oct * 12] * (float)(1u << oct);
}

float fx_liquid_f0(float r_m)
{
    if (r_m < 0.00005f) r_m = 0.00005f;
    return 3.0f / r_m;
}

float fx_liquid_damping(float r_m)
{
    if (r_m < 0.00005f) r_m = 0.00005f;
    return (0.13f + 0.0072f / fast_sqrtf(r_m)) / r_m;
}

static float hz_to_midi(float hz)
{
    if (hz < 20.0f) hz = 20.0f;
    return 69.0f + 12.0f * fast_log2f(hz * (1.0f / 440.0f));
}

static float fx_liquid_snap_hz(float f0, fx_liquid_lock_t lock, uint8_t root_note,
                               uint16_t lock_mask)
{
    if (lock == FX_LIQ_LOCK_OFF) {
        return f0;
    }

    /* Bitmasks relative to root:
     * Octave: {0}
     * Scale (natural minor): {0, 2, 3, 5, 7, 8, 10}
     * Chord (minor 7th): {0, 3, 7, 10}
     */
    uint16_t mask = 0x0001u;
    if (lock == FX_LIQ_LOCK_SCALE) {
        mask = (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) |
               (1u << 7) | (1u << 8) | (1u << 10);
    } else if (lock == FX_LIQ_LOCK_CHORD) {
        mask = (1u << 0) | (1u << 3) | (1u << 7) | (1u << 10);
    }

    if (lock_mask != 0u) mask = (uint16_t)(lock_mask & 0x0FFFu);
    if (mask == 0u) return f0;

    float midi = hz_to_midi(f0);
    int root_pc = (int)(root_note % 12u);
    int center = (int)fast_roundf(midi);
    int pc0 = (center - root_pc) % 12;
    if (pc0 < 0) pc0 += 12;

    int best_m = center;
    if (!(mask & (1u << pc0))) {
        int dir = (midi >= (float)center) ? 1 : -1;
        for (int off = 1; off <= 11; off++) {
            int pc1 = pc0 + dir * off;
            if (pc1 >= 12) pc1 -= 12;
            else if (pc1 < 0) pc1 += 12;
            if (mask & (1u << pc1)) {
                best_m = center + dir * off;
                break;
            }

            int pc2 = pc0 - dir * off;
            if (pc2 >= 12) pc2 -= 12;
            else if (pc2 < 0) pc2 += 12;
            if (mask & (1u << pc2)) {
                best_m = center - dir * off;
                break;
            }
        }
    }

    if (best_m < 24) best_m = 24;
    if (best_m > 124) best_m = 124;
    return midi_int_to_hz(best_m);
}

static inline int sample_radius_class(const fx_liquid_t *fx, float u_cls)
{
    int lo = 0;
    int hi = FX_LIQUID_RADIUS_CLASSES - 1;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (fx->class_cdf[mid] < u_cls) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

__attribute__((optimize("Os")))
void fx_liquid_rebuild_classes(fx_liquid_t *fx)
{
    float r_min = fx->params.r_min;
    float r_max = fx->params.r_max;
    float gamma = fx->params.gamma;
    float alpha = fx->params.alpha;

    if (r_min < 0.0002f) r_min = 0.0002f;
    if (r_max < r_min + 0.0001f) r_max = r_min + 0.0001f;

    float log_min = fast_logf(r_min);
    float log_span = fast_logf(r_max) - log_min;
    float step_log = log_span * (1.0f / (float)FX_LIQUID_RADIUS_CLASSES);

    float r = fast_expf(log_min + 0.5f * step_log);
    float r_mul = fast_expf(step_log);
    float inv_r_max_norm = 1.0f / (fx->params.r_max > 0.0002f ? fx->params.r_max : 0.01f);

    float w = fast_powf(r, -gamma);
    float w_mul = fast_expf(-gamma * step_log);

    float r_pow_a = fast_powf(r * inv_r_max_norm, alpha);
    float a_mul = fast_expf(alpha * step_log);

    float sum = 0.0f;
    for (int k = 0; k < FX_LIQUID_RADIUS_CLASSES; k++) {
        fx->class_r[k] = r;
        fx->class_f0[k] = fx_liquid_f0(r);
        fx->class_d[k] = fx_liquid_damping(r);
        fx->class_r_pow_alpha[k] = r_pow_a;
        sum += w;
        fx->class_cdf[k] = sum;

        r *= r_mul;
        w *= w_mul;
        r_pow_a *= a_mul;
    }

    float inv_sum = (sum > 0.0f) ? (1.0f / sum) : 1.0f;
    for (int k = 0; k < FX_LIQUID_RADIUS_CLASSES; k++) {
        fx->class_cdf[k] *= inv_sum;
    }
    fx->class_cdf[FX_LIQUID_RADIUS_CLASSES - 1] = 1.0f;

    fx->cached_r_min = fx->params.r_min;
    fx->cached_r_max = fx->params.r_max;
    fx->cached_gamma = fx->params.gamma;
    fx->cached_alpha = fx->params.alpha;
}

static inline void res_update_coeffs(fx_liquid_res_t *r, float inv_sr)
{
    float g = FX_LIQ_PI * r->f_hz * inv_sr;
    if (g > 0.42f) g = 0.42f;
    if (g < 0.002f) g = 0.002f;
    float a1 = 1.0f / (1.0f + g * (g + r->k));
    r->g = g;
    r->a1 = a1;
    r->a2 = g * a1;
    r->a3 = g * r->a2;
}

static void liquid_spawn_bubble(fx_liquid_t *fx)
{
    /* Pick the quietest resonator */
    int best = 0;
    float min_gain = 1e9f;
    for (int i = 0; i < FX_LIQUID_NUM_RESONATORS; i++) {
        if (!fx->res[i].active) {
            best = i;
            break;
        }
        float e = fx->res[i].gain + fast_fabsf(fx->res[i].ic1eq) * 0.25f;
        if (e < min_gain) {
            min_gain = e;
            best = i;
        }
    }

    /* Sample radius class from 1/r^gamma CDF */
    int k = sample_radius_class(fx, rand_f01(&fx->rng));

    float f0 = fx->class_f0[k];
    float d = fx->class_d[k] * (fx->params.damp_mul > 0.0f ? fx->params.damp_mul : 1.0f);
    float f_locked = fx_liquid_snap_hz(f0, fx->params.lock, fx->params.root_note, fx->params.lock_mask);

    /* Clamp frequency to stable SVF range */
    float f_hi = fx->sr * 0.20f;
    if (f_locked < 50.0f) f_locked = 50.0f;
    if (f_locked > f_hi) f_locked = f_hi;

    fx->last_birth_hz = f_locked;
    fx->births_total++;

    float Q = (FX_LIQ_PI * f_locked) / d;
    if (Q < 2.0f) Q = 2.0f;
    if (Q > 200.0f) Q = 200.0f;

    float u_amp = rand_f01(&fx->rng);
    float D = fast_pow_u(u_amp, fx->params.beta);
    float a = D * fx->class_r_pow_alpha[k];

    /* Normalize for expected concurrent energy across 12 resonators,
     * compensating for 1/sqrt(Q) noise bandwidth loss in unit-peak BP. */
    float q_makeup = fast_sqrtf(Q);
    if (q_makeup > 14.0f) q_makeup = 14.0f;
    float norm_gain = a * 10.0f * q_makeup;
    if (norm_gain > 32.0f) norm_gain = 32.0f;

    float pan = (rand_f01(&fx->rng) * 2.0f - 1.0f) * fx->params.width;
    float pan_l = 0.70710678f * (1.0f - 0.5f * pan);
    float pan_r = 0.70710678f * (1.0f + 0.5f * pan);

    fx_liquid_res_t *res = &fx->res[best];
    res->ic1eq = 0.0f;
    res->ic2eq = 0.0f;
    res->f_hz = f_locked;
    res->f_max = f_locked * 2.2f;
    if (res->f_max > f_hi) res->f_max = f_hi;
    res->df_per_4 = (fx->params.xi * d * f_locked) * (4.0f * fx->inv_sr);
    res->k = 1.0f / Q;
    /* Pre-scale gain by k so inner loop skips (v1 * k) */
    res->gain = norm_gain * res->k;
    res->decay_per_sample = fast_expf(-d * fx->inv_sr);
    res->pan_l = pan_l;
    res->pan_r = pan_r;

#if !PLAY
    /* Optional impact click: off by default, capped at -24 dB (0.0631) */
    float imp = fx->params.impact;
    if (imp > 0.0001f) {
        float ping = a * imp * 0.063f;
        if (ping > 0.063f) ping = 0.063f;
        res->ping_amp = ping;
        res->ping_decay = 0.85f;
    } else {
        res->ping_amp = 0.0f;
        res->ping_decay = 0.0f;
    }
#else
    res->ping_amp = 0.0f;
    res->ping_decay = 0.0f;
#endif
    res->active = 1u;

    res_update_coeffs(res, fx->inv_sr);
}

void fx_liquid_init(fx_liquid_t *fx, float sr, uint32_t seed)
{
    memset(fx, 0, sizeof(*fx));
#if !PLAY
    memset(s_liquid_hist, 0, sizeof(s_liquid_hist));
    fx->hist = s_liquid_hist;
#else
    fx->hist = NULL;
#endif
    fx->sr = (sr > 1000.0f) ? sr : 44100.0f;
    fx->inv_sr = 1.0f / fx->sr;
    fx->rng = seed ? seed : 0x51A7F321u;
    fx_liquid_set_preset(fx, FX_LIQ_BROOK, 0);
}

void fx_liquid_init_slot(fx_liquid_t *fx, float sr, uint32_t seed,
                         int16_t *hist)
{
    if (!fx) return;
    memset(fx, 0, sizeof(*fx));
    fx->hist = hist;
    fx->sr = (sr > 1000.0f) ? sr : 44100.0f;
    fx->inv_sr = 1.0f / fx->sr;
    fx->rng = seed ? seed : 0x51A7F321u;
    fx_liquid_set_preset(fx, FX_LIQ_BROOK, 0);
}

int16_t *fx_liquid_engine_hist(void)
{
#if !PLAY
    return s_liquid_hist;
#else
    return NULL;
#endif
}

void fx_liquid_reset_runtime(fx_liquid_t *fx, uint32_t seed)
{
    if (!fx) return;
    fx->rng = seed ? seed : 0x51A7F321u;
    fx->env = 0.0f;
    fx->birth_accum = 0.0f;
    fx->sync_phase = 0.0f;
    fx->sync_step = 0u;
    fx->births_total = 0;
    fx->last_birth_hz = 0.0f;
    fx->write_pos = 0;
    memset(fx->res, 0, sizeof fx->res);
    memset(fx->grains, 0, sizeof fx->grains);
}

__attribute__((optimize("Os")))
void fx_liquid_set_preset(fx_liquid_t *fx, fx_liquid_preset_t preset, int is_send)
{
    fx_liquid_params_t *p = &fx->params;
    p->mix = is_send ? 1.0f : 0.35f;
    p->width = 0.75f;
    p->impact = 0.0f;
    p->root_note = 60u;
    p->tempo_sync = 0u;
    p->freeze = 0u;
    p->bpm = 120.0f;
    p->births_per_beat = 4.0f;
    p->swing = 0.0f;
    p->jitter = 0.35f;
    p->mode = FX_LIQ_MODE_RESONATE;

    switch (preset) {
    case FX_LIQ_BROOK:
        p->source = FX_LIQ_SRC_NOISE;
        p->lock = FX_LIQ_LOCK_OFF;
        p->rate = 110.0f;
        p->r_min = 0.0012f;
        p->r_max = 0.0075f;
        p->gamma = 1.5f;
        p->alpha = 1.5f;
        p->beta = 3.0f;
        p->xi = 0.12f;
        p->follow = 0.0f;
        break;

    case FX_LIQ_RAIN_ON_GLASS:
        p->source = FX_LIQ_SRC_NOISE;
        p->lock = FX_LIQ_LOCK_OFF;
        p->rate = 140.0f;
        p->r_min = 0.0008f;
        p->r_max = 0.0045f;
        p->gamma = 5.0f;
        p->alpha = 1.2f;
        p->beta = 4.0f;
        p->xi = 0.10f;
        p->follow = 0.0f;
        break;

    case FX_LIQ_BUBBLING_DRUMS:
        p->source = FX_LIQ_SRC_INPUT_NOISE;
        p->lock = FX_LIQ_LOCK_OFF;
        p->rate = 90.0f;
        p->r_min = 0.0015f;
        p->r_max = 0.0080f;
        p->gamma = 2.0f;
        p->alpha = 1.3f;
        p->beta = 2.5f;
        p->xi = 0.18f;
        p->follow = 0.7f;
        break;

    case FX_LIQ_PITCHED_POND:
        p->source = FX_LIQ_SRC_INPUT_NOISE;
        p->lock = FX_LIQ_LOCK_OCTAVE;
        p->rate = 24.0f;
        p->r_min = 0.0020f;
        p->r_max = 0.0120f;
        p->gamma = 1.5f;
        p->alpha = 1.4f;
        p->beta = 2.0f;
        p->xi = 0.12f;
        p->follow = 0.5f;
        break;

#if !PLAY
    case FX_LIQ_DISS_DROPLETS:
        p->mode = FX_LIQ_MODE_DISSOLVE;
        p->source = FX_LIQ_SRC_INPUT;
        p->lock = FX_LIQ_LOCK_OCTAVE;
        p->rate = 18.0f;
        p->r_min = 0.0015f;
        p->r_max = 0.0065f;
        p->gamma = 2.0f;
        p->alpha = 1.3f;
        p->beta = 2.0f;
        p->xi = 0.14f;
        p->follow = 0.5f;
        p->jitter = 0.35f;
        break;

    case FX_LIQ_DISS_FIZZ:
        p->mode = FX_LIQ_MODE_DISSOLVE;
        p->source = FX_LIQ_SRC_INPUT;
        p->lock = FX_LIQ_LOCK_OFF;
        p->rate = 180.0f;
        p->r_min = 0.0008f;
        p->r_max = 0.0030f;
        p->gamma = 3.5f;
        p->alpha = 1.2f;
        p->beta = 2.5f;
        p->xi = 0.12f;
        p->follow = 0.3f;
        p->jitter = 0.25f;
        break;

    case FX_LIQ_DISS_MELT:
        p->mode = FX_LIQ_MODE_DISSOLVE;
        p->source = FX_LIQ_SRC_INPUT;
        p->lock = FX_LIQ_LOCK_OFF;
        p->rate = 10.0f;
        p->r_min = 0.0050f;
        p->r_max = 0.0150f;
        p->gamma = 1.2f;
        p->alpha = 1.5f;
        p->beta = 1.5f;
        p->xi = 0.04f;
        p->follow = 0.4f;
        p->jitter = 0.65f;
        break;

    case FX_LIQ_DISS_SCALE_RAIN:
        p->mode = FX_LIQ_MODE_DISSOLVE;
        p->source = FX_LIQ_SRC_INPUT;
        p->lock = FX_LIQ_LOCK_SCALE;
        p->rate = 45.0f;
        p->r_min = 0.0015f;
        p->r_max = 0.0075f;
        p->gamma = 1.8f;
        p->alpha = 1.3f;
        p->beta = 2.0f;
        p->xi = 0.10f;
        p->follow = 0.5f;
        p->jitter = 0.45f;
        break;
#endif

    case FX_LIQ_GURGLE_BASS:
    default:
        p->source = FX_LIQ_SRC_INPUT;
        p->lock = FX_LIQ_LOCK_OFF;
        p->rate = 65.0f;
        p->r_min = 0.0040f;
        p->r_max = 0.0160f;
        p->gamma = 1.2f;
        p->alpha = 1.5f;
        p->beta = 2.0f;
        p->xi = 0.50f;
        p->follow = 0.6f;
        break;
    }

    fx_liquid_rebuild_classes(fx);
}

/* Per-sample inner loop in .ramfunc: zero bl, zero vdiv, zero vsqrt.
 * Uses the algebraic SVF reduction u = 2*v1 = (2*a1)*ic1 + (2*a2)*(ex - ic2),
 * ic1' = u - ic1, ic2' = ic2 + g*u (exact identity since a2 = g*a1, a3 = g*a2),
 * cutting per-resonator FP ops from 14 to 9 and keeping pair state in M4F FPU
 * registers without spilling.  Rare impact clicks are applied in a separate pass. */
__attribute__((optimize("no-tree-loop-distribute-patterns")))
FX_RAMFUNC void fx_liquid_resonate_render(fx_liquid_t *restrict fx,
                                          const float *restrict ex_buf,
                                          const float *restrict in_l,
                                          const float *restrict in_r,
                                          float *restrict out_l,
                                          float *restrict out_r,
                                          uint32_t frames,
                                          float dry_g,
                                          float wet_g)
{
    int act[FX_LIQUID_NUM_RESONATORS];
    int na = 0;
    for (int r = 0; r < FX_LIQUID_NUM_RESONATORS; r++) {
        if (fx->res[r].active) act[na++] = r;
    }

    if (na == 0) {
        for (uint32_t i = 0; i < frames; i++) {
            out_l[i] = in_l[i] * dry_g;
            out_r[i] = in_r[i] * dry_g;
        }
        return;
    }

    float wet_l[32];
    float wet_r[32];
    int g = 0;

    for (; g + 2 <= na; g += 2) {
        fx_liquid_res_t *r0 = &fx->res[act[g + 0]];
        fx_liquid_res_t *r1 = &fx->res[act[g + 1]];

        float a1_0 = 2.0f * r0->a1, a2_0 = 2.0f * r0->a2, gc_0 = r0->g;
        float ic1_0 = r0->ic1eq, ic2_0 = r0->ic2eq;
        float g_0 = 0.5f * r0->gain, d_0 = r0->decay_per_sample;
        float pl_0 = r0->pan_l, pr_0 = r0->pan_r;

        float a1_1 = 2.0f * r1->a1, a2_1 = 2.0f * r1->a2, gc_1 = r1->g;
        float ic1_1 = r1->ic1eq, ic2_1 = r1->ic2eq;
        float g_1 = 0.5f * r1->gain, d_1 = r1->decay_per_sample;
        float pl_1 = r1->pan_l, pr_1 = r1->pan_r;

        if (g == 0) {
            for (uint32_t i = 0; i < frames; i++) {
                float ex = ex_buf[i];

                float u0 = a1_0 * ic1_0 + a2_0 * (ex - ic2_0);
                ic1_0 = u0 - ic1_0;
                ic2_0 += gc_0 * u0;
                float s0 = u0 * g_0;
                g_0 *= d_0;

                float u1 = a1_1 * ic1_1 + a2_1 * (ex - ic2_1);
                ic1_1 = u1 - ic1_1;
                ic2_1 += gc_1 * u1;
                float s1 = u1 * g_1;
                g_1 *= d_1;

                wet_l[i] = s0 * pl_0 + s1 * pl_1;
                wet_r[i] = s0 * pr_0 + s1 * pr_1;
            }
        } else {
            for (uint32_t i = 0; i < frames; i++) {
                float ex = ex_buf[i];

                float u0 = a1_0 * ic1_0 + a2_0 * (ex - ic2_0);
                ic1_0 = u0 - ic1_0;
                ic2_0 += gc_0 * u0;
                float s0 = u0 * g_0;
                g_0 *= d_0;

                float u1 = a1_1 * ic1_1 + a2_1 * (ex - ic2_1);
                ic1_1 = u1 - ic1_1;
                ic2_1 += gc_1 * u1;
                float s1 = u1 * g_1;
                g_1 *= d_1;

                wet_l[i] += s0 * pl_0 + s1 * pl_1;
                wet_r[i] += s0 * pr_0 + s1 * pr_1;
            }
        }

#if !defined(__arm__)
        if (fast_fabsf(ic1_0) < 1e-18f) ic1_0 = 0.0f;
        if (fast_fabsf(ic2_0) < 1e-18f) ic2_0 = 0.0f;
        if (fast_fabsf(ic1_1) < 1e-18f) ic1_1 = 0.0f;
        if (fast_fabsf(ic2_1) < 1e-18f) ic2_1 = 0.0f;
#endif
        r0->ic1eq = ic1_0; r0->ic2eq = ic2_0; r0->gain = 2.0f * g_0;
        r1->ic1eq = ic1_1; r1->ic2eq = ic2_1; r1->gain = 2.0f * g_1;
    }

    if (g < na) {
        fx_liquid_res_t *res = &fx->res[act[g]];
        float a1 = 2.0f * res->a1, a2 = 2.0f * res->a2, gc = res->g;
        float ic1 = res->ic1eq, ic2 = res->ic2eq;
        float gain = 0.5f * res->gain, decay = res->decay_per_sample;
        float pan_l = res->pan_l, pan_r = res->pan_r;

        if (g == 0) {
            for (uint32_t i = 0; i < frames; i++) {
                float u = a1 * ic1 + a2 * (ex_buf[i] - ic2);
                ic1 = u - ic1;
                ic2 += gc * u;
                float sig = u * gain;
                gain *= decay;
                wet_l[i] = sig * pan_l;
                wet_r[i] = sig * pan_r;
            }
        } else {
            for (uint32_t i = 0; i < frames; i++) {
                float u = a1 * ic1 + a2 * (ex_buf[i] - ic2);
                ic1 = u - ic1;
                ic2 += gc * u;
                float sig = u * gain;
                gain *= decay;
                wet_l[i] += sig * pan_l;
                wet_r[i] += sig * pan_r;
            }
        }
#if !defined(__arm__)
        if (fast_fabsf(ic1) < 1e-18f) ic1 = 0.0f;
        if (fast_fabsf(ic2) < 1e-18f) ic2 = 0.0f;
#endif
        res->ic1eq = ic1; res->ic2eq = ic2; res->gain = 2.0f * gain;
    }

#if !PLAY
    /* Rare impact click: only executes when impact > 0 and freshly spawned */
    for (int j = 0; j < na; j++) {
        fx_liquid_res_t *res = &fx->res[act[j]];
        float pg = res->ping_amp;
        if (pg <= 1e-6f) continue;
        float pd = res->ping_decay;
        float pl = res->pan_l, pr = res->pan_r;
        for (uint32_t i = 0; i < frames; i++) {
            wet_l[i] += pg * pl;
            wet_r[i] += pg * pr;
            pg *= pd;
        }
        res->ping_amp = (pg > 1e-6f) ? pg : 0.0f;
    }
#endif

    for (uint32_t i = 0; i < frames; i++) {
        float wl = wet_l[i];
        float wr = wet_r[i];
        if (wl > 2.0f) wl = 2.0f;
        if (wl < -2.0f) wl = -2.0f;
        if (wr > 2.0f) wr = 2.0f;
        if (wr < -2.0f) wr = -2.0f;
        out_l[i] = in_l[i] * dry_g + wl * wet_g;
        out_r[i] = in_r[i] * dry_g + wr * wet_g;
    }
}

static void fx_liquid_resonate_prepare(fx_liquid_t *fx,
                                       const float *in_l,
                                       const float *in_r,
                                       float *ex_buf,
                                       uint32_t n,
                                       float base_rate,
                                       float follow)
{
    const float env_atk = 0.02f;
    const float env_rel = 0.0008f;
#if !PLAY
    fx_liquid_source_t src_mode = fx->params.source;
#endif
    float inv_sr = fx->inv_sr;

    /* Retire decayed resonators and advance chirps once per block in flash. */
    float chirp_mul = 0.25f * (float)n;
    for (int r = 0; r < FX_LIQUID_NUM_RESONATORS; r++) {
        fx_liquid_res_t *res = &fx->res[r];
        if (!res->active) continue;
        if (res->gain < 1e-6f && res->ping_amp < 1e-6f) {
            res->active = 0u;
            continue;
        }
        if (res->df_per_4 > 0.0f && res->f_hz < res->f_max) {
            res->f_hz += res->df_per_4 * chirp_mul;
            if (res->f_hz > res->f_max) res->f_hz = res->f_max;
            res_update_coeffs(res, inv_sr);
        }
    }

#if PLAY
    /* PLAY=1 board build: ins_liquid.c hardcodes tempo_sync=0 and
     * source=FX_LIQ_SRC_INPUT, so noise/tempo_sync paths are unreachable. */
    {
        float env_norm = 0.0f;
        if (follow > 0.0f) {
            float env = fx->env;
            const float atk4 = env_atk * 4.0f;
            const float rel4 = env_rel * 4.0f;
            for (uint32_t i = 0; i < n; i += 4u) {
                float abs_in = fast_fabsf(0.5f * (in_l[i] + in_r[i]));
                float coef = (abs_in > env) ? atk4 : rel4;
                env += coef * (abs_in - env);
            }
            if (env < 1e-7f) {
                env = 0.0f;
                env_norm = 0.0f;
            } else {
                env_norm = env * 4.0f;
                if (env_norm > 2.0f) env_norm = 2.0f;
            }
            fx->env = env;
        }
        if (!fx->params.freeze) {
            float eff_rate = base_rate * ((1.0f - follow) + follow * env_norm);
            fx->birth_accum += eff_rate * ((float)n * inv_sr);
            while (fx->birth_accum >= 1.0f) {
                fx->birth_accum -= 1.0f;
                if (fx->birth_accum > 4.0f) fx->birth_accum = 0.0f;
                liquid_spawn_bubble(fx);
            }
        }
        for (uint32_t i = 0; i < n; i++) {
            ex_buf[i] = 0.5f * (in_l[i] + in_r[i]);
        }
        return;
    }
}
#else
    if (!fx->params.tempo_sync) {
        /* Fast block-rate env + birth scheduler + excitation */
        float env_norm = 0.0f;
        if (follow > 0.0f || src_mode == FX_LIQ_SRC_INPUT_NOISE) {
            float env = fx->env;
            const float atk4 = env_atk * 4.0f;
            const float rel4 = env_rel * 4.0f;
            for (uint32_t i = 0; i < n; i += 4u) {
                float abs_in = fast_fabsf(0.5f * (in_l[i] + in_r[i]));
                float coef = (abs_in > env) ? atk4 : rel4;
                env += coef * (abs_in - env);
            }
            if (env < 1e-7f) {
                env = 0.0f;
                env_norm = 0.0f;
            } else {
                env_norm = env * 4.0f;
                if (env_norm > 2.0f) env_norm = 2.0f;
            }
            fx->env = env;
        }
        if (!fx->params.freeze) {
            float eff_rate = base_rate * ((1.0f - follow) + follow * env_norm);
            fx->birth_accum += eff_rate * ((float)n * inv_sr);
            while (fx->birth_accum >= 1.0f) {
                fx->birth_accum -= 1.0f;
                if (fx->birth_accum > 4.0f) fx->birth_accum = 0.0f;
                liquid_spawn_bubble(fx);
            }
        }
        if (src_mode == FX_LIQ_SRC_INPUT) {
            for (uint32_t i = 0; i < n; i++) {
                ex_buf[i] = 0.5f * (in_l[i] + in_r[i]);
            }
        } else if (src_mode == FX_LIQ_SRC_NOISE) {
            uint32_t rng = fx->rng ? fx->rng : 0x6D2B79F5u;
            const float k = 0.25f * (1.0f / 2147483648.0f);
            for (uint32_t i = 0; i < n; i++) {
                rng ^= rng << 13;
                rng ^= rng >> 17;
                rng ^= rng << 5;
                ex_buf[i] = (float)(int32_t)rng * k;
            }
            fx->rng = rng;
        } else {
            uint32_t rng = fx->rng ? fx->rng : 0x6D2B79F5u;
            float n_scale = (follow > 0.0f) ? (0.04f + 1.2f * env_norm) * 0.25f : 0.25f;
            const float k = n_scale * (1.0f / 2147483648.0f);
            for (uint32_t i = 0; i < n; i++) {
                rng ^= rng << 13;
                rng ^= rng >> 17;
                rng ^= rng << 5;
                ex_buf[i] = 0.5f * (in_l[i] + in_r[i]) + (float)(int32_t)rng * k;
            }
            fx->rng = rng;
        }
        return;
    }

    /* Tempo-synced path: incremental single-precision phase in [0, grid)
     * avoids 64-bit / double soft-float math and never loses precision. */
    const float bpm = (fx->params.bpm > 20.0f) ? fx->params.bpm : 120.0f;
    const float bpb = (fx->params.births_per_beat > 0.25f) ? fx->params.births_per_beat : 1.0f;
    const float grid = (fx->sr * 60.0f) / (bpm * bpb);
    const float swing_off = fx->params.swing * 0.35f * grid;
    const float grid_dt = grid * inv_sr;
    const int do_births = (!fx->params.freeze && base_rate > 0.0f);

    uint32_t step_idx = fx->sync_step;
    float phase_in_step = fx->sync_phase;
    if (phase_in_step >= grid) {
        uint32_t adv = (uint32_t)(phase_in_step / grid);
        phase_in_step -= (float)adv * grid;
        if (phase_in_step < 0.0f) phase_in_step = 0.0f;
        step_idx += adv;
    }

    float env = fx->env;
    uint32_t rng = fx->rng ? fx->rng : 0x6D2B79F5u;
    const float noise_k = 0.25f * (1.0f / 2147483648.0f);

    for (uint32_t i = 0; i < n; i++) {
        float mono_in = 0.5f * (in_l[i] + in_r[i]);

        float abs_in = fast_fabsf(mono_in);
        float coef = (abs_in > env) ? env_atk : env_rel;
        env += coef * (abs_in - env);
        float env_norm = 0.0f;
        if (env >= 1e-7f) {
            env_norm = env * 4.0f;
            if (env_norm > 2.0f) env_norm = 2.0f;
        } else {
            env = 0.0f;
        }

        if (do_births) {
            float trig_offset = (step_idx & 1u) ? swing_off : 0.0f;
            if (phase_in_step >= trig_offset && phase_in_step < trig_offset + 1.0f) {
                float eff_rate = base_rate * ((1.0f - follow) + follow * env_norm);
                rng ^= rng << 13;
                rng ^= rng >> 17;
                rng ^= rng << 5;
                float u_trig = (float)(rng >> 8) * (1.0f / 16777216.0f);
                if (u_trig < (eff_rate * grid_dt)) {
                    fx->rng = rng;
                    liquid_spawn_bubble(fx);
                    rng = fx->rng ? fx->rng : 0x6D2B79F5u;
                }
            }
            phase_in_step += 1.0f;
            if (phase_in_step >= grid) {
                phase_in_step -= grid;
                step_idx++;
            }
        }

        if (src_mode == FX_LIQ_SRC_INPUT) {
            ex_buf[i] = mono_in;
        } else if (src_mode == FX_LIQ_SRC_NOISE) {
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            ex_buf[i] = (float)(int32_t)rng * noise_k;
        } else {
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            float n_val = (float)(int32_t)rng * noise_k;
            if (follow > 0.0f) {
                n_val *= (0.04f + 1.2f * env_norm);
            }
            ex_buf[i] = mono_in + n_val;
        }
    }

    if (!do_births) {
        phase_in_step += (float)n;
        if (phase_in_step >= grid) {
            uint32_t adv = (uint32_t)(phase_in_step / grid);
            phase_in_step -= (float)adv * grid;
            if (phase_in_step < 0.0f) phase_in_step = 0.0f;
            step_idx += adv;
        }
    }

    fx->env = env;
    fx->rng = rng;
    fx->sync_phase = phase_in_step;
    fx->sync_step = step_idx;
}

static void liquid_spawn_grain(fx_liquid_t *fx)
{
    int best = 0;
    float min_env = 1e30f;
    for (int g = 0; g < FX_LIQUID_NUM_GRAINS; g++) {
        if (!fx->grains[g].active) {
            best = g;
            break;
        }
        if (fx->grains[g].env < min_env) {
            min_env = fx->grains[g].env;
            best = g;
        }
    }

    int k = sample_radius_class(fx, rand_f01(&fx->rng));
    float f0 = fx->class_f0[k];
    float d = fx->class_d[k] * (fx->params.damp_mul > 0.0f ? fx->params.damp_mul : 1.0f);
    float f_locked = fx_liquid_snap_hz(f0, fx->params.lock, fx->params.root_note, fx->params.lock_mask);

    fx->last_birth_hz = f_locked;
    fx->births_total++;

    float ref_hz = midi_int_to_hz((int)fx->params.root_note);
    if (ref_hz < 20.0f) ref_hz = 261.625565f;
    float rate_ratio = f_locked / ref_hz;
    if (rate_ratio < 0.25f) rate_ratio = 0.25f;
    if (rate_ratio > 4.0f) rate_ratio = 4.0f;

    float u_amp = rand_f01(&fx->rng);
    float D = fast_pow_u(u_amp, fx->params.beta);
    float a = D * fx->class_r_pow_alpha[k];
    float peak = a * 4.5f;
    if (peak > 1.2f) peak = 1.2f;
    if (peak < 0.05f) peak = 0.05f;

    float jit = fx->params.jitter;
    if (jit < 0.02f) jit = 0.02f;
    if (jit > 0.90f) jit = 0.90f;
    uint32_t max_back = (uint32_t)(jit * fx->sr);
    if (max_back > FX_LIQUID_HIST_FRAMES - 256u) max_back = FX_LIQUID_HIST_FRAMES - 256u;
    uint32_t back = 192u + (uint32_t)(rand_f01(&fx->rng) * (float)(max_back > 192u ? (max_back - 192u) : 1u));

    float pan = (rand_f01(&fx->rng) * 2.0f - 1.0f) * fx->params.width;
    float pan_l = 0.70710678f * (1.0f - 0.5f * pan);
    float pan_r = 0.70710678f * (1.0f + 0.5f * pan);

    fx_liquid_grain_t *gr = &fx->grains[best];
    gr->phase_q12 = 0u;
    gr->rate_ratio = rate_ratio;
    gr->inc_q12 = (uint32_t)(rate_ratio * 4096.0f);
    gr->max_rate = (rate_ratio * 2.0f < 4.0f) ? (rate_ratio * 2.0f) : 4.0f;
    gr->drate_per_block = (rate_ratio * fx->params.xi * d) * (32.0f * fx->inv_sr);
    gr->read_pos = (fx->write_pos - back) & FX_LIQ_HIST_MASK;
    gr->env = 0.0f;
    gr->env_peak = peak;
    gr->decay_per_sample = fast_expf(-d * fx->inv_sr);
    gr->pan_l = pan_l;
    gr->pan_r = pan_r;
    gr->age = 0u;
    gr->atk_samples = 64u;
    gr->active = 1u;
}

/* Inline span copy from SDRAM history into SRAM pair buffer (no bl/memcpy). */
static inline void dissolve_stage_grain(int16_t *restrict dst,
                                        const int16_t *restrict hist,
                                        const fx_liquid_grain_t *gr,
                                        uint32_t frames)
{
    uint32_t span = ((gr->phase_q12 + frames * gr->inc_q12) >> 12) + 2u;
    if (span > FX_LIQUID_GRAIN_SCRATCH) span = FX_LIQUID_GRAIN_SCRATCH;
    uint32_t rp = gr->read_pos;
    uint32_t tail = FX_LIQUID_HIST_FRAMES - rp;
    if (tail >= span) {
        const int16_t *src = &hist[rp];
        for (uint32_t j = 0; j < span; j++) dst[j] = src[j];
    } else {
        const int16_t *src = &hist[rp];
        for (uint32_t j = 0; j < tail; j++) dst[j] = src[j];
        uint32_t rem = span - tail;
        int16_t *dst2 = dst + tail;
        for (uint32_t j = 0; j < rem; j++) dst2[j] = hist[j];
    }
}

/* Per-sample Dissolve inner loop in .ramfunc: zero bl, zero vdiv, zero vsqrt.
 * Uses integer Q12 linear interpolation (1 int->float per grain per sample)
 * with 2^-27 scaling folded into the final mix, and partitions decaying vs.
 * attacking grains so decaying pairs run branchless.  When scratch == NULL,
 * stages 2 grains at a time from SDRAM hist into 544-byte SRAM s_grain_pair. */
__attribute__((optimize("no-tree-loop-distribute-patterns")))
FX_RAMFUNC void fx_liquid_dissolve_render(fx_liquid_t *restrict fx,
                                          const int16_t (*restrict scratch)[FX_LIQUID_GRAIN_SCRATCH],
                                          const float *restrict in_l,
                                          const float *restrict in_r,
                                          float *restrict out_l,
                                          float *restrict out_r,
                                          uint32_t frames,
                                          float dry_g,
                                          float wet_g)
{
    int dec_act[FX_LIQUID_NUM_GRAINS];
    int atk_act[FX_LIQUID_NUM_GRAINS];
    int nd = 0;
    int na = 0;

    for (int g = 0; g < FX_LIQUID_NUM_GRAINS; g++) {
        if (!fx->grains[g].active) continue;
        if (fx->grains[g].age >= fx->grains[g].atk_samples) {
            dec_act[nd++] = g;
        } else {
            atk_act[na++] = g;
        }
    }

    if (nd == 0 && na == 0) {
        for (uint32_t i = 0; i < frames; i++) {
            out_l[i] = in_l[i] * dry_g;
            out_r[i] = in_r[i] * dry_g;
        }
        return;
    }

    const int16_t *hist = fx->hist ? fx->hist : s_liquid_hist;
    float wet_l[32];
    float wet_r[32];
    int first = 1;

    /* Fast path: pairs of purely decaying grains (branchless, Q12 int lerp) */
    int k = 0;
    for (; k + 2 <= nd; k += 2) {
        int i0 = dec_act[k + 0];
        int i1 = dec_act[k + 1];
        fx_liquid_grain_t *g0 = &fx->grains[i0];
        fx_liquid_grain_t *g1 = &fx->grains[i1];

        const int16_t *b0;
        const int16_t *b1;
        if (scratch) {
            b0 = scratch[i0];
            b1 = scratch[i1];
        } else {
            dissolve_stage_grain(s_grain_pair[0], hist, g0, frames);
            dissolve_stage_grain(s_grain_pair[1], hist, g1, frames);
            b0 = s_grain_pair[0];
            b1 = s_grain_pair[1];
        }

        uint32_t ph0 = g0->phase_q12, in0 = g0->inc_q12;
        uint32_t ph1 = g1->phase_q12, in1 = g1->inc_q12;
        float e0 = g0->env, dc0 = g0->decay_per_sample, pl0 = g0->pan_l, pr0 = g0->pan_r;
        float e1 = g1->env, dc1 = g1->decay_per_sample, pl1 = g1->pan_l, pr1 = g1->pan_r;

        if (first) {
            for (uint32_t i = 0; i < frames; i++) {
                uint32_t x0 = ph0 >> 12;
                int32_t y0 = b0[x0];
                int32_t q0 = y0 * 4096 + (int32_t)(ph0 & 0xFFFu) * (b0[x0 + 1u] - y0);
                e0 *= dc0;
                float a0 = (float)q0 * e0;
                ph0 += in0;

                uint32_t x1 = ph1 >> 12;
                int32_t y1 = b1[x1];
                int32_t q1 = y1 * 4096 + (int32_t)(ph1 & 0xFFFu) * (b1[x1 + 1u] - y1);
                e1 *= dc1;
                float a1 = (float)q1 * e1;
                ph1 += in1;

                wet_l[i] = a0 * pl0 + a1 * pl1;
                wet_r[i] = a0 * pr0 + a1 * pr1;
            }
            first = 0;
        } else {
            for (uint32_t i = 0; i < frames; i++) {
                uint32_t x0 = ph0 >> 12;
                int32_t y0 = b0[x0];
                int32_t q0 = y0 * 4096 + (int32_t)(ph0 & 0xFFFu) * (b0[x0 + 1u] - y0);
                e0 *= dc0;
                float a0 = (float)q0 * e0;
                ph0 += in0;

                uint32_t x1 = ph1 >> 12;
                int32_t y1 = b1[x1];
                int32_t q1 = y1 * 4096 + (int32_t)(ph1 & 0xFFFu) * (b1[x1 + 1u] - y1);
                e1 *= dc1;
                float a1 = (float)q1 * e1;
                ph1 += in1;

                wet_l[i] += a0 * pl0 + a1 * pl1;
                wet_r[i] += a0 * pr0 + a1 * pr1;
            }
        }

        g0->phase_q12 = ph0; g0->env = e0;
        g1->phase_q12 = ph1; g1->env = e1;
    }

    if (first) {
        for (uint32_t i = 0; i < frames; i++) {
            wet_l[i] = 0.0f;
            wet_r[i] = 0.0f;
        }
    }

    /* Odd decaying grain (at most 1) */
    if (k < nd) {
        int gi = dec_act[k];
        fx_liquid_grain_t *gr = &fx->grains[gi];
        const int16_t *buf;
        if (scratch) {
            buf = scratch[gi];
        } else {
            dissolve_stage_grain(s_grain_pair[0], hist, gr, frames);
            buf = s_grain_pair[0];
        }
        uint32_t ph = gr->phase_q12, inc = gr->inc_q12;
        float e = gr->env, dc = gr->decay_per_sample, pl = gr->pan_l, pr = gr->pan_r;

        for (uint32_t i = 0; i < frames; i++) {
            uint32_t x = ph >> 12;
            int32_t y0 = buf[x];
            int32_t q = y0 * 4096 + (int32_t)(ph & 0xFFFu) * (buf[x + 1u] - y0);
            e *= dc;
            float amp = (float)q * e;
            ph += inc;
            wet_l[i] += amp * pl;
            wet_r[i] += amp * pr;
        }
        gr->phase_q12 = ph;
        gr->env = e;
    }

    /* Attacking grains (typically 0-2 active per block) */
    const float inv_atk = 1.0f / 64.0f;
    for (int a = 0; a < na; a++) {
        int gi = atk_act[a];
        fx_liquid_grain_t *gr = &fx->grains[gi];
        const int16_t *buf;
        if (scratch) {
            buf = scratch[gi];
        } else {
            dissolve_stage_grain(s_grain_pair[0], hist, gr, frames);
            buf = s_grain_pair[0];
        }
        uint32_t ph = gr->phase_q12, inc = gr->inc_q12;
        float e = gr->env, as = gr->env_peak * inv_atk, dc = gr->decay_per_sample;
        float pl = gr->pan_l, pr = gr->pan_r;
        uint16_t age = gr->age, atk_n = gr->atk_samples;

        if ((uint32_t)age + frames <= (uint32_t)atk_n) {
            for (uint32_t i = 0; i < frames; i++) {
                uint32_t x = ph >> 12;
                int32_t y0 = buf[x];
                int32_t q = y0 * 4096 + (int32_t)(ph & 0xFFFu) * (buf[x + 1u] - y0);
                e += as;
                float amp = (float)q * e;
                ph += inc;
                wet_l[i] += amp * pl;
                wet_r[i] += amp * pr;
            }
            age = (uint16_t)(age + frames);
        } else {
            for (uint32_t i = 0; i < frames; i++) {
                uint32_t x = ph >> 12;
                int32_t y0 = buf[x];
                int32_t q = y0 * 4096 + (int32_t)(ph & 0xFFFu) * (buf[x + 1u] - y0);
                if (age < atk_n) {
                    e += as;
                    age++;
                } else {
                    e *= dc;
                }
                float amp = (float)q * e;
                ph += inc;
                wet_l[i] += amp * pl;
                wet_r[i] += amp * pr;
            }
        }
        gr->phase_q12 = ph;
        gr->env = e;
        gr->age = age;
    }

    /* Fold 1 / (32768 * 4096) = 2^-27 into clamp & wet gain */
    const float clamp_hi = 268435456.0f; /* 2.0f * 32768.0f * 4096.0f */
    const float wet_scale = wet_g * (1.0f / 134217728.0f);
    for (uint32_t i = 0; i < frames; i++) {
        float wl = wet_l[i];
        float wr = wet_r[i];
        if (wl > clamp_hi) wl = clamp_hi;
        if (wl < -clamp_hi) wl = -clamp_hi;
        if (wr > clamp_hi) wr = clamp_hi;
        if (wr < -clamp_hi) wr = -clamp_hi;
        out_l[i] = in_l[i] * dry_g + wl * wet_scale;
        out_r[i] = in_r[i] * dry_g + wr * wet_scale;
    }
}

static void fx_liquid_dissolve_prepare(fx_liquid_t *fx,
                                       const float *in_l,
                                       const float *in_r,
                                       uint32_t n,
                                       float base_rate,
                                       float follow)
{
    int16_t *hist = fx->hist ? fx->hist : s_liquid_hist;
    uint32_t wp = fx->write_pos;
    if (wp + n <= FX_LIQUID_HIST_FRAMES) {
        int16_t *dst = &hist[wp];
        for (uint32_t i = 0; i < n; i++) {
            float m = 0.5f * (in_l[i] + in_r[i]);
            if (m > 1.0f) m = 1.0f;
            if (m < -1.0f) m = -1.0f;
            dst[i] = (int16_t)(m * 32767.0f);
        }
        wp = (wp + n) & FX_LIQ_HIST_MASK;
    } else {
        for (uint32_t i = 0; i < n; i++) {
            float m = 0.5f * (in_l[i] + in_r[i]);
            if (m > 1.0f) m = 1.0f;
            if (m < -1.0f) m = -1.0f;
            hist[wp] = (int16_t)(m * 32767.0f);
            wp = (wp + 1u) & FX_LIQ_HIST_MASK;
        }
    }
    fx->write_pos = wp;

    /* Update input envelope follower (4:1 decimated) and birth scheduler */
    float env_norm = 0.0f;
    if (follow > 0.0f) {
        const float env_atk = 0.08f;
        const float env_rel = 0.0032f;
        float env = fx->env;
        for (uint32_t i = 0; i < n; i += 4u) {
            float abs_in = fast_fabsf(0.5f * (in_l[i] + in_r[i]));
            float coef = (abs_in > env) ? env_atk : env_rel;
            env += coef * (abs_in - env);
        }
        if (env < 1e-7f) {
            env = 0.0f;
            env_norm = 0.0f;
        } else {
            env_norm = env * 4.0f;
            if (env_norm > 2.0f) env_norm = 2.0f;
        }
        fx->env = env;
    }

    if (!fx->params.freeze) {
        float eff_rate = base_rate * ((1.0f - follow) + follow * env_norm);
        fx->birth_accum += eff_rate * ((float)n * fx->inv_sr);
        while (fx->birth_accum >= 1.0f) {
            fx->birth_accum -= 1.0f;
            if (fx->birth_accum > 4.0f) fx->birth_accum = 0.0f;
            liquid_spawn_grain(fx);
        }
    }

    /* Retire decayed grains and advance chirp rate + history read cursor */
    for (int g = 0; g < FX_LIQUID_NUM_GRAINS; g++) {
        fx_liquid_grain_t *gr = &fx->grains[g];
        if (!gr->active) continue;
        if (gr->age >= gr->atk_samples && gr->env < 1e-4f) {
            gr->active = 0u;
            continue;
        }
        if (gr->drate_per_block > 0.0f && gr->rate_ratio < gr->max_rate) {
            gr->rate_ratio += gr->drate_per_block;
            if (gr->rate_ratio > gr->max_rate) gr->rate_ratio = gr->max_rate;
            gr->inc_q12 = (uint32_t)(gr->rate_ratio * 4096.0f);
        }
        gr->read_pos = (gr->read_pos + (gr->phase_q12 >> 12)) & FX_LIQ_HIST_MASK;
        gr->phase_q12 &= 0xFFFu;
    }
}
#endif

void fx_liquid_process(fx_liquid_t *fx,
                       const float *in_l, const float *in_r,
                       float *out_l, float *out_r,
                       uint32_t frames)
{
    if (!fx || frames == 0u) return;

    float mix = fx->params.mix;
    if (mix <= 0.0f) {
        if (out_l != in_l) memcpy(out_l, in_l, frames * sizeof(float));
        if (out_r != in_r) memcpy(out_r, in_r, frames * sizeof(float));
        return;
    }
    if (mix > 1.0f) mix = 1.0f;

    if (fx->params.r_min != fx->cached_r_min ||
        fx->params.r_max != fx->cached_r_max ||
        fx->params.gamma != fx->cached_gamma ||
        fx->params.alpha != fx->cached_alpha) {
        fx_liquid_rebuild_classes(fx);
    }

    float dry_g = 1.0f - mix;
    float wet_g = mix;
    float follow = fx->params.follow;
    if (follow < 0.0f) follow = 0.0f;
    if (follow > 1.0f) follow = 1.0f;

    float base_rate = fx->params.rate;
#if !PLAY
    if (fx->params.tempo_sync) {
        float bpm = fx->params.bpm > 20.0f ? fx->params.bpm : 120.0f;
        base_rate = (bpm * (1.0f / 60.0f)) * fx->params.births_per_beat;
    }

    if (fx->params.mode == FX_LIQ_MODE_DISSOLVE) {
        uint32_t pos = 0;
        while (pos < frames) {
            uint32_t n = frames - pos;
            if (n > 32u) n = 32u;
            fx_liquid_dissolve_prepare(fx, &in_l[pos], &in_r[pos],
                                       n, base_rate, follow);
            fx_liquid_dissolve_render(fx, NULL,
                                      &in_l[pos], &in_r[pos],
                                      &out_l[pos], &out_r[pos], n, dry_g,
                                      wet_g);
            pos += n;
        }
    } else
#endif
    {
        float ex_buf[32];
        uint32_t pos = 0;
        while (pos < frames) {
            uint32_t n = frames - pos;
            if (n > 32u) n = 32u;
            fx_liquid_resonate_prepare(fx, &in_l[pos], &in_r[pos], ex_buf, n, base_rate, follow);
            fx_liquid_resonate_render(fx, ex_buf, &in_l[pos], &in_r[pos],
                                      &out_l[pos], &out_r[pos], n, dry_g, wet_g);
            pos += n;
        }
    }
}

void fx_liquid_process_mono(fx_liquid_t *fx,
                            const float *in, float *out,
                            uint32_t frames)
{
    float tmp_l[32];
    float tmp_r[32];
    uint32_t pos = 0;
    while (pos < frames) {
        uint32_t n = frames - pos;
        if (n > 32u) n = 32u;
        fx_liquid_process(fx, &in[pos], &in[pos], tmp_l, tmp_r, n);
        for (uint32_t i = 0; i < n; i++) {
            out[pos + i] = 0.5f * (tmp_l[i] + tmp_r[i]);
        }
        pos += n;
    }
}

uint16_t fx_liquid_weight(int stereo)
{
    /* Re-measure on Renode after optimization (was 273 / 279 cyc/smp). */
    return stereo ? 273u : 279u;
}

#if !PLAY
uint16_t fx_liquid_dissolve_weight(int stereo)
{
    /* Re-measure on Renode after optimization (was 344 / 350 cyc/smp). */
    return stereo ? 344u : 350u;
}
#endif
