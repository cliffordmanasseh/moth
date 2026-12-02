#include "env_curve.h"

#include "dsp.h"
#include "dsp_lut.h"
#include "ram.h"

/* Envelope curve maths.
 * One implementation, called by the engine (block rate) and by the FM
 * ENVELOPE overlay (frame rate). */

static inline float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

float env_stretch_k(float m)
{
    if (m == 0.5f) return 1.0f;
    return dsp_lut_exp2(4.0f * (clampf(m, 0.0f, 1.0f) - 0.5f));
}

static inline float env_gamma_nonlin(float snap)
{
    float g = dsp_lut_exp2(4.0f * (clampf(snap, 0.0f, 1.0f) - 0.5f));

    return clampf(g, 0.25f, 4.0f);
}

static inline float env_rel_exp_nonlin(float snap)
{
    float g = dsp_lut_exp2(4.0f * (0.5f - clampf(snap, 0.0f, 1.0f)));

    return clampf(g, 0.25f, 4.0f);
}

/* Attack curve on open interval tau in (0, 1):
 *   s_atk == 0.5 -> linear (gamma = 1), zero LUT calls
 *   s_atk >= 1.0 -> quartic (gamma = 4), 2 multiplies, zero LUT calls */
static inline float env_seg_attack_open(float tau, float s_atk)
{
    if (__builtin_expect(s_atk == 0.5f, 1)) return tau;
    if (s_atk >= 1.0f) {
        float t2 = tau * tau;

        return t2 * t2;
    }
    return dsp_lut_exp2(env_gamma_nonlin(s_atk) * dsp_lut_log2(tau));
}

/* Decay curve on open interval tau in (0, 1) with s in [0, 1):
 *   e_dec(tau) = S + (1-S)*(1-tau)^g_rel
 *   s_rel == 0.5 -> linear (g_rel = 1), zero LUT calls
 *   s_rel <= 0.0 -> quartic (g_rel = 4), 2 multiplies, zero LUT calls */
static inline float env_seg_decay_open(float tau, float s, float s_rel)
{
    float u = 1.0f - tau;

    if (__builtin_expect(s_rel == 0.5f, 1)) return s + (1.0f - s) * u;
    if (s_rel <= 0.0f) {
        float u2 = u * u;

        return s + (1.0f - s) * (u2 * u2);
    }
    return s + (1.0f - s) * dsp_lut_exp2(env_rel_exp_nonlin(s_rel) *
                                         dsp_lut_log2(u));
}

/* Release curve on open interval tau in (0, 1) with level in (0, 1]:
 *   s_rel == 0.5 -> linear (g_rel = 1), zero LUT calls
 *   s_rel <= 0.0 -> quartic (g_rel = 4), 2 multiplies, zero LUT calls */
static inline float env_seg_release_open(float tau, float level, float s_rel)
{
    float u = 1.0f - tau;

    if (__builtin_expect(s_rel == 0.5f, 1)) return level * u;
    if (s_rel <= 0.0f) {
        float u2 = u * u;

        return level * (u2 * u2);
    }
    return level * dsp_lut_exp2(env_rel_exp_nonlin(s_rel) * dsp_lut_log2(u));
}

float env_seg_attack(float tau, float s_atk)
{
    if (tau <= 0.0f) return 0.0f;
    if (tau >= 1.0f) return 1.0f;
    return env_seg_attack_open(tau, s_atk);
}

float env_seg_decay(float tau, float sus, float s_rel)
{
    float s = clampf(sus, 0.0f, 1.0f);

    if (s >= 1.0f || tau <= 0.0f) return 1.0f;
    if (tau >= 1.0f) return s;
    return env_seg_decay_open(tau, s, s_rel);
}

float env_seg_release(float tau, float level, float s_rel)
{
    if (level <= 0.0f || tau >= 1.0f) return 0.0f;
    if (level > 1.0f) level = 1.0f;
    if (tau <= 0.0f) return level;
    return env_seg_release_open(tau, level, s_rel);
}

void env_curve_prime(env_curve_t *c, float m)
{
    if (!c) return;
    if (m == 0.5f) {
        c->t_pre = clampf(c->t_pre, 0.0f, 0.5f);
        c->t_a = clampf(c->t_a, 0.001f, 4.0f);
        c->t_d = clampf(c->t_d, 0.001f, 8.0f);
        c->t_r = clampf(c->t_r, 0.001f, 8.0f);
        c->t_h = clampf(c->t_h, 0.0f, 5.0f);
    } else {
        float k = env_stretch_k(m);

        c->t_pre = clampf(c->t_pre * k, 0.0f, 0.5f);
        c->t_a = clampf(c->t_a * k, 0.001f, 4.0f);
        c->t_d = clampf(c->t_d * k, 0.001f, 8.0f);
        c->t_r = clampf(c->t_r * k, 0.001f, 8.0f);
        c->t_h = clampf(c->t_h * k, 0.0f, 5.0f);
    }
    c->s = clampf(c->s, 0.0f, 1.0f);
    c->s_atk = clampf(c->s_atk, 0.0f, 1.0f);
    c->s_rel = clampf(c->s_rel, 0.0f, 1.0f);
}

ENGINE_RAMFUNC_HI float env_eval(const env_curve_t *c, float t, float rel_t, float rel_level)
{
    float ta, td;

    if (!c) return 0.0f;
    if (rel_t >= 0.0f) {
        float tr;

        if (rel_level <= 0.0f) return 0.0f;
        if (rel_level > 1.0f) rel_level = 1.0f;
        if (rel_t <= 0.0f) return rel_level;
        tr = clampf(c->t_r, 0.001f, 8.0f);
        if (rel_t >= tr) return 0.0f;
        return env_seg_release_open(rel_t / tr, rel_level, c->s_rel);
    }
    if (t <= c->t_pre) return 0.0f;
    t -= c->t_pre;
    ta = clampf(c->t_a, 0.001f, 4.0f);
    if (t < ta) return env_seg_attack_open(t / ta, c->s_atk);
    t -= ta;
    if (t < c->t_h) return 1.0f;
    t -= c->t_h;
    td = clampf(c->t_d, 0.001f, 8.0f);
    if (t < td) {
        float s = clampf(c->s, 0.0f, 1.0f);

        if (s >= 1.0f || t <= 0.0f) return 1.0f;
        return env_seg_decay_open(t / td, s, c->s_rel);
    }
    return clampf(c->s, 0.0f, 1.0f);
}

ENGINE_RAMFUNC_HI float env_eval_invert(float e, int invert, int bipolar)
{
    if (__builtin_expect(!invert, 1)) return e;
    return bipolar ? -e : (1.0f - e);
}
