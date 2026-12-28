#include "fx/fx_comp.h"
#include "rt/fastmath.h"
#include "engine/dsp_lut.h"
#include <math.h>

void fx_comp_params_default(fx_comp_params_t *p)
{
    p->enabled = 0;       /* Default off */
    p->threshold_db = -12.0f;
    p->ratio = 4.0f;
    p->knee_db = 6.0f;
    p->attack_ms = 10.0f;
    p->release_ms = 100.0f;
    p->makeup_db = 0.0f;
    p->mix = 1.0f;
    p->detector = FX_COMP_DET_PEAK;
    p->sc_source = FX_COMP_SC_NONE;
    p->sc_track_idx = 0;
    p->sc_hpf_hz = 80.0f;
    p->sc_lpf_hz = 18000.0f;
    p->hold_ms = 0.0f;
    p->mode = FX_COMP_MODE_COMP;
    p->trigger_depth = 1.0f;
    p->trigger_att_ms = 5.0f;
    p->trigger_dec_ms = 80.0f;
}

void fx_track_comp_init(fx_track_comp_t *st)
{
    st->enabled = 0;
    st->env_db = 0.0f;
    st->gain_curr = 1.0f;
    st->sc_hpf.s = 0.0f;
    st->sc_lpf = 0.0f;
    st->sc_lpf_alpha = 1.0f;
    st->hold_ctr = 0;
    st->hold_rem = 0;
    st->mode = FX_COMP_MODE_COMP;
    st->trigger_env = 0.0f;
    st->trigger_offset = -1;
    st->trigger_state = 0;
    st->threshold_mod_db = 0.0f;

    fx_comp_params_t def;
    fx_comp_params_default(&def);
    fx_track_comp_prepare(st, &def);
}

void fx_track_comp_prepare(fx_track_comp_t *st, const fx_comp_params_t *p)
{
    st->enabled = p->enabled;
    if (!p->enabled) {
        st->gain_curr = 1.0f;
        st->env_db = 0.0f;
        return;
    }

    st->threshold_db = p->threshold_db;
    st->slope = (p->ratio > 1.0f) ? (1.0f - 1.0f / p->ratio) : 0.0f;
    st->knee_db = p->knee_db;
    st->half_knee = 0.5f * p->knee_db;
    st->inv_two_knee = (p->knee_db > 1e-4f) ? (1.0f / (2.0f * p->knee_db)) : 0.0f;

    /* Gain calculation happens every 8 samples = 8 / FX_SAMPLE_RATE seconds */
    float dt = 8.0f / FX_SAMPLE_RATE;
    float att_s = p->attack_ms * 0.001f;
    if (att_s < 1e-4f) {
        att_s = 1e-4f;
    }
    float rel_s = p->release_ms * 0.001f;
    if (rel_s < 1e-4f) {
        rel_s = 1e-4f;
    }
    st->alpha_attack = dsp_lut_exp(-dt / att_s);
    st->alpha_release = dsp_lut_exp(-dt / rel_s);

    st->makeup_lin = fx_db_to_lin(p->makeup_db);
    st->mix = p->mix;
    st->detector = p->detector;
    st->sc_source = p->sc_source;
    if (p->mode == FX_COMP_MODE_DUCK) st->sc_source = FX_COMP_SC_TRIGGER;
    st->sc_track_idx = p->sc_track_idx;
    st->mode = p->mode;

    /* 1-pole HPF alpha: y[n] = x[n] - s; s += alpha * (x[n] - s)
     * Bypassed if <= 20.0 Hz */
    if (p->sc_hpf_hz > 20.0f) {
        float fc = p->sc_hpf_hz;
        if (fc > 2000.0f) {
            fc = 2000.0f;
        }
        st->sc_hpf_alpha = 1.0f - dsp_lut_exp(-2.0f * 3.14159265f * fc / FX_SAMPLE_RATE);
    } else {
        st->sc_hpf_alpha = 0.0f;
    }

    /* Sidechain low pass: one more 1-pole after the HPF. */
    if (p->sc_lpf_hz < FX_SAMPLE_RATE * 0.45f && p->sc_lpf_hz < 17990.0f) {
        st->sc_lpf_alpha = 1.0f - dsp_lut_exp(-2.0f * 3.14159265f * p->sc_lpf_hz / FX_SAMPLE_RATE);
    } else {
        st->sc_lpf_alpha = 1.0f;   /* off: the 1-pole is a pass-through */
    }

    /* Hold time in 8-sample detector steps. */
    {
        float blocks = p->hold_ms * 0.001f * FX_SAMPLE_RATE * 0.125f;

        st->hold_ctr = (int32_t)(blocks + 0.5f);
        if (st->hold_ctr < 0) st->hold_ctr = 0;
        if (st->hold_ctr > 4096) st->hold_ctr = 4096;
    }

    /* Trigger envelope alphas: 1-sample and 8-sample closed form */
    float tr_att_s = p->trigger_att_ms * 0.001f;
    if (tr_att_s < 1e-4f) {
        tr_att_s = 1e-4f;
    }
    float tr_dec_s = p->trigger_dec_ms * 0.001f;
    if (tr_dec_s < 1e-4f) {
        tr_dec_s = 1e-4f;
    }
    st->trigger_alpha_att = 1.0f - dsp_lut_exp(-1.0f / (tr_att_s * FX_SAMPLE_RATE));
    st->trigger_alpha_dec = 1.0f - dsp_lut_exp(-1.0f / (tr_dec_s * FX_SAMPLE_RATE));
    st->trigger_att8 = dsp_lut_exp(-8.0f / (tr_att_s * FX_SAMPLE_RATE));
    st->trigger_dec8 = dsp_lut_exp(-8.0f / (tr_dec_s * FX_SAMPLE_RATE));
    st->trigger_depth = p->trigger_depth;
}

void fx_track_comp_copy_prepared(fx_track_comp_t *dst,
                                 const fx_track_comp_t *src)
{
    if (!dst || !src) return;
    dst->enabled = src->enabled;
    if (!src->enabled) {
        dst->gain_curr = 1.0f;
        dst->env_db = 0.0f;
        dst->sc_hpf.s = 0.0f;
        dst->sc_lpf = 0.0f;
        dst->hold_rem = 0;
        dst->trigger_env = 0.0f;
        dst->trigger_state = 0;
        dst->trigger_offset = -1;
        return;
    }
    dst->threshold_db = src->threshold_db;
    dst->slope = src->slope;
    dst->knee_db = src->knee_db;
    dst->half_knee = src->half_knee;
    dst->inv_two_knee = src->inv_two_knee;
    dst->alpha_attack = src->alpha_attack;
    dst->alpha_release = src->alpha_release;
    dst->makeup_lin = src->makeup_lin;
    dst->mix = src->mix;
    dst->sc_hpf_alpha = src->sc_hpf_alpha;
    dst->sc_lpf_alpha = src->sc_lpf_alpha;
    dst->hold_ctr = src->hold_ctr;
    if (dst->hold_rem > src->hold_ctr) dst->hold_rem = src->hold_ctr;
    dst->detector = src->detector;
    dst->sc_source = src->sc_source;
    dst->sc_track_idx = src->sc_track_idx;
    dst->mode = src->mode;
    dst->trigger_alpha_att = src->trigger_alpha_att;
    dst->trigger_alpha_dec = src->trigger_alpha_dec;
    dst->trigger_att8 = src->trigger_att8;
    dst->trigger_dec8 = src->trigger_dec8;
    dst->trigger_depth = src->trigger_depth;
}

void fx_track_comp_trigger(fx_track_comp_t *st, uint32_t offset_in_block)
{
    st->trigger_offset = (int32_t)offset_in_block;
}

void fx_track_duck_prepare(fx_track_comp_t *st, uint8_t enabled,
                           uint8_t src_track, float depth, float release_ms)
{
    fx_comp_params_t p;

    if (!st) return;
    fx_comp_params_default(&p);
    p.enabled = enabled ? 1u : 0u;
    p.mode = FX_COMP_MODE_DUCK;
    p.sc_source = FX_COMP_SC_TRIGGER;
    p.sc_track_idx = src_track;
    p.makeup_db = 0.0f;
    p.mix = 1.0f;
    if (depth < 0.0f) depth = 0.0f;
    if (depth > 1.0f) depth = 1.0f;
    if (release_ms < 10.0f) release_ms = 10.0f;
    if (release_ms > 1000.0f) release_ms = 1000.0f;
    p.trigger_depth = depth;
    p.trigger_att_ms = 2.0f;
    p.trigger_dec_ms = release_ms;
    fx_track_comp_prepare(st, &p);
}

void fx_track_duck_trigger(fx_track_comp_t *st, uint32_t offset_in_block)
{
    if (!st) return;
    st->trigger_offset = (int32_t)offset_in_block;
}

void fx_duck_mod_threshold(fx_track_comp_t *st, float db_offset)
{
    if (!st) return;
    if (!(db_offset == db_offset)) db_offset = 0.0f;
    if (db_offset < -60.0f) db_offset = -60.0f;
    if (db_offset > 60.0f) db_offset = 60.0f;
    st->threshold_mod_db = db_offset;
}

float fx_comp_static_curve(float x_db, float threshold_db, float ratio, float knee_db)
{
    float slope = (ratio > 1.0f) ? (1.0f - 1.0f / ratio) : 0.0f;
    float delta = x_db - threshold_db;
    if (knee_db > 1e-4f) {
        float half_w = 0.5f * knee_db;
        if (delta <= -half_w) {
            return x_db;
        } else if (delta >= half_w) {
            return threshold_db + (x_db - threshold_db) / ratio;
        } else {
            float k = delta + half_w;
            return x_db - slope * k * k / (2.0f * knee_db);
        }
    } else {
        if (delta > 0.0f) {
            return threshold_db + (x_db - threshold_db) / ratio;
        }
        return x_db;
    }
}

/* 8-sample common gain computer (out-of-line to avoid 4x flash bloat across
 * the detector loops; runs only once per 8 samples). */
static __attribute__((noinline)) float comp_calc_gain_target(float level, float *env_db,
                                         int32_t *hold_rem, int32_t hold_ctr,
                                         float threshold_db, float slope,
                                         float knee_db, float half_knee, float inv_two_knee,
                                         float alpha_att, float alpha_rel,
                                         float makeup_lin, float mix)
{
    float x_db = fx_lin_to_db(level);
    float delta = x_db - threshold_db;
    float gr_db = 0.0f;

    if (knee_db > 1e-4f) {
        if (delta <= -half_knee) {
            gr_db = 0.0f;
        } else if (delta >= half_knee) {
            gr_db = -slope * delta;
        } else {
            float k = delta + half_knee;
            gr_db = -slope * k * k * inv_two_knee;
        }
    } else {
        if (delta > 0.0f) {
            gr_db = -slope * delta;
        }
    }

    float x_g = -gr_db;
    if (x_g > *env_db) {
        /* More gain reduction needed: attack, and re-arm the hold. */
        *env_db = alpha_att * (*env_db) + (1.0f - alpha_att) * x_g;
        *hold_rem = hold_ctr;
    } else {
        /* Release direction: a hold freezes the gain before it recovers. */
        if (*hold_rem > 0) {
            (*hold_rem)--;
        } else {
            *env_db = alpha_rel * (*env_db) + (1.0f - alpha_rel) * x_g;
        }
    }

    float g_tgt = fx_db_to_lin(-(*env_db)) * makeup_lin;
    return (1.0f - mix) + mix * g_tgt;
}

static inline void comp_apply_gain_ramp(float *restrict bus, float *gain_curr, float g_tgt)
{
    float step = (g_tgt - *gain_curr) * 0.125f;
    float g = *gain_curr;
    uint32_t k = 0;

    /* 2x: compute the two gains first so the two multiplies are independent
     * of the add that produced them (same adds, same order: bit-exact). */
    for (; k < 8; k += 2) {
        float ga, gb;

        g += step;
        ga = g;
        g += step;
        gb = g;
        bus[k] *= ga;
        bus[k + 1] *= gb;
    }
    *gain_curr = g;
}

/* Dedicated per-mode detector loops */
static void comp_process_peak_nohpf(fx_track_comp_t *st, float *restrict bus,
                                    const float *restrict src, uint32_t frames)
{
    float env_db = st->env_db;
    float gain_curr = st->gain_curr;
    const float threshold_db = st->threshold_db + st->threshold_mod_db;
    const float slope = st->slope;
    const float knee_db = st->knee_db;
    const float half_knee = st->half_knee;
    const float inv_two_knee = st->inv_two_knee;
    const float alpha_att = st->alpha_attack;
    const float alpha_rel = st->alpha_release;
    const float makeup_lin = st->makeup_lin;
    const float mix = st->mix;

    uint32_t base = 0;
    for (; base + 8u <= frames; base += 8u) {
        float level = 0.0f;
        for (uint32_t i = 0; i < 8; i++) {
            float mag = fast_fabsf(src[base + i]);
            if (mag > level) level = mag;
        }
        float g_eff = comp_calc_gain_target(level, &env_db,
                                           &st->hold_rem, st->hold_ctr,
                                           threshold_db, slope,
                                           knee_db, half_knee, inv_two_knee,
                                           alpha_att, alpha_rel, makeup_lin, mix);
        comp_apply_gain_ramp(&bus[base], &gain_curr, g_eff);
    }
    for (; base < frames; base++) bus[base] *= gain_curr;
    st->env_db = fx_flush_denormal(env_db);
    st->gain_curr = gain_curr;
}

static void comp_process_peak_hpf(fx_track_comp_t *st, float *restrict bus,
                                  const float *restrict src, uint32_t frames)
{
    float env_db = st->env_db;
    float gain_curr = st->gain_curr;
    float hpf_s = st->sc_hpf.s;
    float lpf_s = st->sc_lpf;
    const float hpf_alpha = st->sc_hpf_alpha;
    const float lpf_alpha = st->sc_lpf_alpha;
    const float threshold_db = st->threshold_db + st->threshold_mod_db;
    const float slope = st->slope;
    const float knee_db = st->knee_db;
    const float half_knee = st->half_knee;
    const float inv_two_knee = st->inv_two_knee;
    const float alpha_att = st->alpha_attack;
    const float alpha_rel = st->alpha_release;
    const float makeup_lin = st->makeup_lin;
    const float mix = st->mix;

    uint32_t base = 0;
    for (; base + 8u <= frames; base += 8u) {
        float level = 0.0f;
        for (uint32_t i = 0; i < 8; i++) {
            float s = src[base + i];
            hpf_s += hpf_alpha * (s - hpf_s);
            float shp = s - hpf_s;
            lpf_s += lpf_alpha * (shp - lpf_s);
            float mag = fast_fabsf(lpf_s);
            if (mag > level) level = mag;
        }
        float g_eff = comp_calc_gain_target(level, &env_db,
                                           &st->hold_rem, st->hold_ctr,
                                           threshold_db, slope,
                                           knee_db, half_knee, inv_two_knee,
                                           alpha_att, alpha_rel, makeup_lin, mix);
        comp_apply_gain_ramp(&bus[base], &gain_curr, g_eff);
    }
    for (; base < frames; base++) bus[base] *= gain_curr;
    st->env_db = fx_flush_denormal(env_db);
    st->gain_curr = gain_curr;
    st->sc_hpf.s = fx_flush_denormal(hpf_s);
    st->sc_lpf = fx_flush_denormal(lpf_s);
}

static void comp_process_rms_nohpf(fx_track_comp_t *st, float *restrict bus,
                                   const float *restrict src, uint32_t frames)
{
    float env_db = st->env_db;
    float gain_curr = st->gain_curr;
    const float threshold_db = st->threshold_db + st->threshold_mod_db;
    const float slope = st->slope;
    const float knee_db = st->knee_db;
    const float half_knee = st->half_knee;
    const float inv_two_knee = st->inv_two_knee;
    const float alpha_att = st->alpha_attack;
    const float alpha_rel = st->alpha_release;
    const float makeup_lin = st->makeup_lin;
    const float mix = st->mix;

    uint32_t base = 0;
    for (; base + 8u <= frames; base += 8u) {
        float sum_sq = 0.0f;
        for (uint32_t i = 0; i < 8; i++) {
            float s = src[base + i];
            sum_sq += s * s;
        }
        float level = fast_sqrtf(sum_sq * 0.125f);
        float g_eff = comp_calc_gain_target(level, &env_db,
                                           &st->hold_rem, st->hold_ctr,
                                           threshold_db, slope,
                                           knee_db, half_knee, inv_two_knee,
                                           alpha_att, alpha_rel, makeup_lin, mix);
        comp_apply_gain_ramp(&bus[base], &gain_curr, g_eff);
    }
    for (; base < frames; base++) bus[base] *= gain_curr;
    st->env_db = fx_flush_denormal(env_db);
    st->gain_curr = gain_curr;
}

static void comp_process_rms_hpf(fx_track_comp_t *st, float *restrict bus,
                                 const float *restrict src, uint32_t frames)
{
    float env_db = st->env_db;
    float gain_curr = st->gain_curr;
    float hpf_s = st->sc_hpf.s;
    float lpf_s = st->sc_lpf;
    const float hpf_alpha = st->sc_hpf_alpha;
    const float lpf_alpha = st->sc_lpf_alpha;
    const float threshold_db = st->threshold_db + st->threshold_mod_db;
    const float slope = st->slope;
    const float knee_db = st->knee_db;
    const float half_knee = st->half_knee;
    const float inv_two_knee = st->inv_two_knee;
    const float alpha_att = st->alpha_attack;
    const float alpha_rel = st->alpha_release;
    const float makeup_lin = st->makeup_lin;
    const float mix = st->mix;

    uint32_t base = 0;
    for (; base + 8u <= frames; base += 8u) {
        float sum_sq = 0.0f;
        for (uint32_t i = 0; i < 8; i++) {
            float s = src[base + i];
            hpf_s += hpf_alpha * (s - hpf_s);
            float shp = s - hpf_s;
            lpf_s += lpf_alpha * (shp - lpf_s);
            sum_sq += lpf_s * lpf_s;
        }
        float level = fast_sqrtf(sum_sq * 0.125f);
        float g_eff = comp_calc_gain_target(level, &env_db,
                                           &st->hold_rem, st->hold_ctr,
                                           threshold_db, slope,
                                           knee_db, half_knee, inv_two_knee,
                                           alpha_att, alpha_rel, makeup_lin, mix);
        comp_apply_gain_ramp(&bus[base], &gain_curr, g_eff);
    }
    for (; base < frames; base++) bus[base] *= gain_curr;
    st->env_db = fx_flush_denormal(env_db);
    st->gain_curr = gain_curr;
    st->sc_hpf.s = fx_flush_denormal(hpf_s);
    st->sc_lpf = fx_flush_denormal(lpf_s);
}

static void comp_process_trigger(fx_track_comp_t *st, float *restrict bus, uint32_t frames)
{
    float tr_env = st->trigger_env;
    const float tr_att8 = st->trigger_att8;
    const float tr_dec8 = st->trigger_dec8;
    const float tr_alpha_att = st->trigger_alpha_att;
    const float tr_alpha_dec = st->trigger_alpha_dec;
    float tr_depth = st->trigger_depth;
    const float makeup_lin = st->makeup_lin;
    const float mix = st->mix;
    const int32_t hold_ctr = st->hold_ctr;
    int32_t hold_rem = st->hold_rem;
    float gain_curr = st->gain_curr;
    int32_t tr_offset = st->trigger_offset;
    uint8_t tr_state = st->trigger_state;

    if (tr_state == 0 && tr_offset < 0 && tr_env == 0.0f &&
        gain_curr == 1.0f && makeup_lin == 1.0f) {
        return;
    }
    if (st->threshold_mod_db != 0.0f) {
        float eff_thr = st->threshold_db + st->threshold_mod_db;
        float gr_db = (eff_thr < 0.0f) ? (st->slope * (-eff_thr)) : 0.0f;
        tr_depth = 1.0f - fx_db_to_lin(-gr_db);
        if (tr_depth < 0.0f) tr_depth = 0.0f;
        if (tr_depth > 1.0f) tr_depth = 1.0f;
    }
    const float dry_g = 1.0f - mix;
    const float wet_mk = mix * makeup_lin;

    uint32_t base = 0;
    for (; base + 8u <= frames; base += 8u) {
        if (tr_offset >= (int32_t)base && tr_offset < (int32_t)(base + 8)) {
            uint32_t k = (uint32_t)(tr_offset - (int32_t)base);
            for (uint32_t s = 0; s < k; s++) {
                if (tr_state == 1) {
                    tr_env += tr_alpha_att * (1.0f - tr_env);
                } else if (tr_state == 2) {
                    tr_env -= tr_alpha_dec * tr_env;
                }
            }
            tr_state = 1;
            for (uint32_t s = k; s < 8; s++) {
                if (tr_state == 1) {
                    tr_env += tr_alpha_att * (1.0f - tr_env);
                    if (tr_env >= 0.99f) {
                        tr_env = 1.0f;
                        if (hold_ctr > 0) {
                            hold_rem = hold_ctr;
                            tr_state = 3;
                        } else {
                            tr_state = 2;
                        }
                    }
                } else if (tr_state == 2) {
                    tr_env -= tr_alpha_dec * tr_env;
                }
            }
            tr_offset = -1;
        } else {
            if (tr_state == 1) {
                tr_env = 1.0f - (1.0f - tr_env) * tr_att8;
                if (tr_env >= 0.99f) {
                    tr_env = 1.0f;
                    if (hold_ctr > 0) {
                        hold_rem = hold_ctr;
                        tr_state = 3;
                    } else {
                        tr_state = 2;
                    }
                }
            } else if (tr_state == 3) {
                if (hold_rem > 0) {
                    hold_rem--;
                }
                if (hold_rem <= 0) {
                    tr_state = 2;
                }
            } else if (tr_state == 2) {
                tr_env = tr_env * tr_dec8;
                if (tr_env <= 1e-4f) {
                    tr_env = 0.0f;
                    tr_state = 0;
                }
            }
        }

        float g_duck = 1.0f - tr_depth * tr_env;
        if (g_duck < 0.0f) g_duck = 0.0f;
        float g_eff = dry_g + wet_mk * g_duck;

        comp_apply_gain_ramp(&bus[base], &gain_curr, g_eff);
    }
    for (; base < frames; base++) bus[base] *= gain_curr;

    st->trigger_env = fx_flush_denormal(tr_env);
    st->gain_curr = gain_curr;
    st->hold_rem = hold_rem;
    st->trigger_offset = tr_offset;
    st->trigger_state = tr_state;
}

__attribute__((optimize("Os"))) void fx_track_comp_process(fx_track_comp_t *st, float *restrict bus,
                           const float *sc, uint32_t frames)
{
    if (!st->enabled) {
        return;
    }

    if (st->sc_source == FX_COMP_SC_TRIGGER) {
        comp_process_trigger(st, bus, frames);
        return;
    }

    const float *src = (st->sc_source == FX_COMP_SC_TRACK && sc != NULL) ? sc : bus;
    int mode = ((st->detector == FX_COMP_DET_RMS) ? 2 : 0) |
               (((st->sc_hpf_alpha > 0.0f) ||
                 (st->sc_lpf_alpha < 0.999f)) ? 1 : 0);

    switch (mode) {
    case 0: comp_process_peak_nohpf(st, bus, src, frames); break;
    case 1: comp_process_peak_hpf(st, bus, src, frames); break;
    case 2: comp_process_rms_nohpf(st, bus, src, frames); break;
    case 3: comp_process_rms_hpf(st, bus, src, frames); break;
    }
}

uint16_t fx_track_comp_weight(const fx_track_comp_t *comp)
{
    if (!comp || !comp->enabled) {
        return 0;
    }
    if (comp->sc_source == FX_COMP_SC_TRIGGER) {
        return 17;
    }
    if (comp->sc_hpf_alpha > 0.0f || comp->sc_lpf_alpha < 0.999f) {
        return 40;
    }
    return 33;
}

void fx_track_duck_process_sc(fx_track_comp_t *st, float *restrict bus,
                              const float *sc, uint32_t frames)
{
    if (!st || !st->enabled) return;
    if (st->mode == FX_COMP_MODE_COMP) {
        /* Level compressor / ducker: self or sidechain, per the SC source. */
        fx_track_comp_process(st, bus, sc, frames);
        return;
    }
    comp_process_trigger(st, bus, frames);
}

void fx_track_duck_process(fx_track_comp_t *st,
                           float *restrict bus, uint32_t frames)
{
    fx_track_duck_process_sc(st, bus, NULL, frames);
}

uint16_t fx_track_duck_weight(const fx_track_comp_t *st)
{
    if (!st || !st->enabled) return 0;
    if (st->mode == FX_COMP_MODE_COMP) {
        return st->sc_hpf_alpha > 0.0f || st->sc_lpf_alpha < 0.999f ? 40 : 33;
    }
    return 8;
}
