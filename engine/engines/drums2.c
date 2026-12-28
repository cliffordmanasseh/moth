#include "drums2.h"

#include "rt/fastmath.h"
#include "../dsp.h"
#include "../ram.h"

#include <math.h>
#include <string.h>

_Static_assert(sizeof(drums2_voice_t) <= ENGINE_MAX_VOICE_BYTES,
               "drums2_voice_t exceeds ENGINE_MAX_VOICE_BYTES");

/* The drum engine (see drums2.h): one 30-parameter three-layer percussion
 * voice per track, eight models.  All coefficients are computed at note-on or
 * once per block; the per-sample loop is table sine, one or two oscillators,
 * a noise source, two envelopes and optional drive/grit.
 *
 * The MK66 FPU is single precision only: every literal carries the f suffix
 * and every transcendental call is dsp_lut_* (no libm in the audio path).
 */

#define DRM_TWO32 4294967296.0f
/* -40 dB in natural log (exp(-4.60517) = 0.01). */
#define DRM_DECAY_K 4.6051702f

/* Output gains calibrated so the mockup's default patch of each model peaks
 * near -6 dBFS at velocity 1.0 before the track ceiling. */
/* Drums read 2-3 dB quieter than the synths at the same level (owner,
 * W-10); every model gets the same +2.3 dB make-up. */
#define DRM_MAKEUP 1.3f
static const float model_gain_base[DRUMS2_NUM_MODELS] = {
    0.62f,  /* KICK */
    0.60f,  /* SNARE */
    1.04f,  /* CLAP (was 1.35; the make-up below restores it: it already peaked at the ceiling) */
    0.42f,  /* C-HAT */
    0.42f,  /* O-HAT */
    0.58f,  /* TOM */
    0.60f,  /* RIM */
    0.58f   /* FM PERC */
};

/* ---------------------------------------------------- parameter table --- */
static const engine_param_info_t drums2_param_info[DRUMS2_PARAM_COUNT] = {
    { DRUM_PARAM_TUNE,       ENGINE_PARAM_CONTINUOUS, 30.0f,  900.0f, 52.0f,  "tune",       "Hz" },
    { DRUM_PARAM_P_ENV,      ENGINE_PARAM_CONTINUOUS, -24.0f, 48.0f,  34.0f,  "p_env",      "st" },
    { DRUM_PARAM_P_DEC,      ENGINE_PARAM_CONTINUOUS, 0.005f, 0.5f,   0.065f, "p_dec",      "s" },
    { DRUM_PARAM_HARM,       ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.24f,  "harm",       "" },
    { DRUM_PARAM_MODEL,      ENGINE_PARAM_DISCRETE,   0.0f,   7.0f,   0.0f,   "model",      "model" },
    { DRUM_PARAM_BODY_LVL,   ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.94f,  "body_lvl",   "" },
    { DRUM_PARAM_CLICK_LVL,  ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.42f,  "click_lvl",  "" },
    { DRUM_PARAM_NOISE_LVL,  ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.08f,  "noise_lvl",  "" },
    { DRUM_PARAM_CHAR,       ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.58f,  "char",       "" },
    { DRUM_PARAM_DRIVE,      ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.28f,  "drive",      "" },
    { DRUM_PARAM_BODY_DEC,   ENGINE_PARAM_CONTINUOUS, 0.015f, 2.0f,   0.42f,  "body_dec",   "s" },
    { DRUM_PARAM_CLICK_TONE, ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.48f,  "click_tone", "" },
    { DRUM_PARAM_NOISE_DEC,  ENGINE_PARAM_CONTINUOUS, 0.015f, 2.0f,   0.06f,  "noise_dec",  "s" },
    { DRUM_PARAM_NOISE_COL,  ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.35f,  "noise_col",  "" },
    { DRUM_PARAM_TIGHT,      ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.50f,  "tight",      "x" },
    { DRUM_PARAM_ATK,        ENGINE_PARAM_CONTINUOUS, 0.0f,   0.12f,  0.002f, "atk",        "s" },
    { DRUM_PARAM_BODY_SNAP,  ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.32f,  "body_snap",  "" },
    { DRUM_PARAM_NOISE_SNAP, ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.38f,  "noise_snap", "" },
    { DRUM_PARAM_FLAM,       ENGINE_PARAM_CONTINUOUS, 0.0f,   0.08f,  0.0f,   "flam",       "s" },
    { DRUM_PARAM_TRIG,       ENGINE_PARAM_DISCRETE,   0.0f,   2.0f,   0.0f,   "trig",       "" },
    { DRUM_PARAM_VEL_LVL,    ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.75f,  "vel_lvl",    "" },
    { DRUM_PARAM_VEL_PITCH,  ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.28f,  "vel_pitch",  "" },
    { DRUM_PARAM_VEL_CLICK,  ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.62f,  "vel_click",  "" },
    { DRUM_PARAM_VEL_DEC,    ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.35f,  "vel_dec",    "" },
    { DRUM_PARAM_ACCENT,     ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.40f,  "accent",     "" },
    { DRUM_PARAM_HUMAN,      ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.18f,  "human",      "" },
    { DRUM_PARAM_DRIFT,      ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.15f,  "drift",      "" },
    { DRUM_PARAM_GRIT,       ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,   0.0f,   "grit",       "" },
    { DRUM_PARAM_RAND,       ENGINE_PARAM_CONTINUOUS, 0.0f,   100.0f, 0.0f,   "rand",       "seed" }
};

/* ------------------------------------------------------------ helpers --- */
static ENGINE_RAMCODE_HI void decay_calc(float *coef, float time_sec, float sr)
{
    time_sec = dsp_clampf(time_sec, 0.0005f, 30.0f);
    *coef = dsp_lut_exp(-DRM_DECAY_K * dsp_lut_recip(time_sec * sr));
}

static ENGINE_FLASHFUNC __attribute__((noinline))
void decay_calc_32(float *coef, float *coef32, float time_sec, float sr)
{
    decay_calc(coef, time_sec, sr);
    *coef32 = dsp_pow_int(*coef, 32u);
}

/* Advance a raw decay envelope by one block and produce the linear ramp for
 * the render loop.  Snap curvature is already folded into coef at note-on. */
static ENGINE_RAMCODE_HI __attribute__((noinline))
float drm_pow_slow(float coef, uint32_t n)
{
    return dsp_pow_int(coef, n);
}

static inline float drm_pow_block(float coef, float coef32, uint32_t n)
{
    if (n == 64u) return coef32 * coef32;
    if (n == 32u) return coef32;
    return drm_pow_slow(coef, n);
}

static ENGINE_RAMCODE_HI __attribute__((noinline))
void env_block(float *raw, float coef, float coef32,
               uint32_t frames,
               float *start, float *step)
{
    float a = *raw;
    float b;
    float c;

    if (a <= 0.0f) {
        *start = 0.0f;
        *step = 0.0f;
        return;
    }
    c = drm_pow_block(coef, coef32, frames);
    *raw = a * c;
    if (*raw < 1.0e-7f) *raw = 0.0f;
    b = *raw;
    *start = a;
    *step = (b - a) * ((frames == ENGINE_BLOCK_FRAMES) ? (1.0f / (float)ENGINE_BLOCK_FRAMES)
                                                       : dsp_lut_recip((float)frames));
}

static inline float snap_gamma(float snap)
{
    return dsp_lut_exp2(4.0f * (0.5f - snap));
}

static inline float quantize_crush(float x, float levels, float inv_levels)
{
    float q = (x >= 0.0f) ? (float)((int)(x * levels + 0.5f))
                          : -(float)((int)(-x * levels + 0.5f));
    return q * inv_levels;
}

/* Re-apply the strike transient (also the FLAM ghost).  Everything geometric
 * (frequencies, coefficients, gains) was computed in note_on. */
static void drums2_restrike(drums2_voice_t *v)
{
    v->body_raw = v->body_on ? 1.0f : 0.0f;
    v->noise_raw = v->noise_on ? 1.0f : 0.0f;
    v->click_amp = v->click_on ? v->click_amp0 : 0.0f;
    v->click_impulse = v->click_on ? v->click_impulse0 : 0.0f;
    v->pitch_env = (v->p_env_semis != 0.0f) ? 1.0f : 0.0f;
    v->dip_env = (v->dip_semis != 0.0f) ? 1.0f : 0.0f;
    v->fm_idx = v->fm_idx0;
    v->atk_left = v->atk_left0;
    v->atk_gain = (v->atk_left0 == 0u) ? 1.0f : 0.0f;

    v->body_inc = 0u;
    v->body_inc_step = 0;
    v->body_ph = 0;
    v->body_ph2 = 0;
    v->metal_ph[0] = v->metal_ph[1] = v->metal_ph[2] = 0;
    v->metal_ph[3] = v->metal_ph[4] = v->metal_ph[5] = 0;
    v->fm_prev = 0.0f;
    dsp_svf_reset(&v->noise_svf);
    v->click_lp = 0.0f;
    v->col_z1 = 0.0f;
    v->col_z2 = 0.0f;
    v->hat_hp = 0.0f;
    v->hat_bp = 0.0f;
    v->click_impulse = 0.0f;
    v->grit_hold = 0.0f;
    v->grit_phase = 0xFFFFFFFFu;
    v->rattle_ph = 0.0f;
    v->rattle_gain = 1.0f;
    v->burst_left = 0;
    v->burst_timer = 0;
    v->delay = 0;
}

/* ----------------------------------------------------------- voice init --- */
static void drums2_voice_init(void *state, float sample_rate, uint32_t seed)
{
    drums2_voice_t *v = state;

    memset(v, 0, sizeof *v);
    v->sr = sample_rate;
    v->inv_sr = dsp_lut_recip(sample_rate);
    v->atk_gain = 1.0f;
    dsp_rng_seed(&v->rng, seed ? seed : 0x9E3779B9u);
}

/* -------------------------------------------------------- note on / off --- */
static void drums2_note_on(void *state, const void *track_cache, const float *p,
                           int note, float velocity, int16_t cents)
{
    drums2_voice_t *v = (drums2_voice_t *)state;
    int model = (int)fast_roundf(p[DRUM_PARAM_MODEL]);
    float vel = dsp_clampf(velocity, 0.0f, 1.0f);
    float tight, k, tscale, vdec, vlevel, vclick;
    float body_t, noise_t, pitch_t, click_t;
    float accent, human, lvl;
    float gamma_b, gamma_n;
    (void)track_cache;
    (void)note;

    if (model < 0) model = 0;
    if (model >= DRUMS2_NUM_MODELS) model = DRUMS2_NUM_MODELS - 1;
    v->model = (uint8_t)model;
    v->trig = (uint8_t)dsp_clampf(fast_roundf(p[DRUM_PARAM_TRIG]), 0.0f, 2.0f);
    v->active = 1;
    v->fading = 0;
    v->fade = 1.0f;
    v->fade_start = 1.0f;
    v->fade_step = 0.0f;

    /* Global time base: TIGHT is 2^(4*(v-0.5)) (0.25x..4x), higher = tighter. */
    tight = dsp_clampf(p[DRUM_PARAM_TIGHT], 0.0f, 1.0f);
    k = dsp_lut_exp2(4.0f * (tight - 0.5f));
    tscale = dsp_lut_recip(k);

    vdec = 1.0f - p[DRUM_PARAM_VEL_DEC] * (1.0f - vel);
    vlevel = 1.0f - p[DRUM_PARAM_VEL_LVL] * (1.0f - vel);
    vclick = 1.0f - p[DRUM_PARAM_VEL_CLICK] * (1.0f - vel);

    /* Accent: velocity >= 0.9 raises the peak by up to +3.0 dB (0.4125). */
    accent = 1.0f;
    if (vel >= 0.9f)
        accent = 1.0f + 0.4125375f * dsp_clampf(p[DRUM_PARAM_ACCENT], 0.0f, 1.0f);

    /* HUMAN: small seeded per-hit level/pitch/timing variation. */
    human = dsp_clampf(p[DRUM_PARAM_HUMAN], 0.0f, 1.0f);
    {
        float h1 = 0.0f, h2 = 0.0f, h3 = 0.0f;

        if (human > 0.0f) {
            h1 = dsp_rng_bipolar(&v->rng);
            h2 = dsp_rng_bipolar(&v->rng);
            h3 = dsp_rng_unipolar(&v->rng);
        }
        v->gain = model_gain_base[model] * DRM_MAKEUP * vlevel * accent *
                  (1.0f + human * 0.10f * h1);
        v->delay = (uint16_t)(human * 0.003f * v->sr * h3);
        v->vel_pitch_amt = p[DRUM_PARAM_VEL_PITCH] * (vel - 1.0f) * 2.0f -
                           human * 0.10f * h2;
    }

    /* ---- envelopes and time constants -------------------------------- */
    body_t = dsp_clampf(p[DRUM_PARAM_BODY_DEC], 0.015f, 2.0f) * vdec * tscale;
    noise_t = dsp_clampf(p[DRUM_PARAM_NOISE_DEC], 0.015f, 2.0f) * vdec * tscale;
    pitch_t = dsp_clampf(p[DRUM_PARAM_P_DEC], 0.005f, 0.5f) * tscale;

    lvl = dsp_clampf(p[DRUM_PARAM_BODY_LVL], 0.0f, 1.0f);
    v->body_on = lvl > 0.002f;
    v->click_on = dsp_clampf(p[DRUM_PARAM_CLICK_LVL], 0.0f, 1.0f) > 0.002f;
    v->noise_on = dsp_clampf(p[DRUM_PARAM_NOISE_LVL], 0.0f, 1.0f) > 0.002f;

    v->p_env_semis = dsp_clampf(p[DRUM_PARAM_P_ENV], -24.0f, 48.0f);
    if (v->body_on) {
        gamma_b = snap_gamma(dsp_clampf(p[DRUM_PARAM_BODY_SNAP], 0.0f, 1.0f));
        decay_calc(&v->body_coef, body_t, v->sr);
        if (gamma_b > 1.01f || gamma_b < 0.99f)
            v->body_coef = dsp_lut_pow(v->body_coef, gamma_b);
        v->body_coef32 = dsp_pow_int(v->body_coef, 32u);
        if (v->p_env_semis != 0.0f)
            decay_calc_32(&v->pitch_coef, &v->pitch_coef32, pitch_t, v->sr);
    }
    if (v->noise_on) {
        gamma_n = snap_gamma(dsp_clampf(p[DRUM_PARAM_NOISE_SNAP], 0.0f, 1.0f));
        decay_calc(&v->noise_coef, noise_t, v->sr);
        if (gamma_n > 1.01f || gamma_n < 0.99f)
            v->noise_coef = dsp_lut_pow(v->noise_coef, gamma_n);
        v->noise_coef32 = dsp_pow_int(v->noise_coef, 32u);
        v->clap_tail_coef = v->noise_coef;
        v->clap_tail_coef32 = v->noise_coef32;
    }
    v->dip_env = 0.0f;
    v->dip_semis = 0.0f;

    v->tune = dsp_clampf(p[DRUM_PARAM_TUNE], 30.0f, 900.0f);
    /* Per-note pitch offset (a tom tuned from the step): the whole hit follows
     * it, because every model's body, metal and FM frequencies derive from
     * v->tune in this note-on.  cents == 0 leaves tune untouched. */
    if (cents)
        v->tune *= dsp_lut_exp2((float)cents * (1.0f / 1200.0f));

    /* Attack ramp. */
    v->atk_left0 = (uint16_t)dsp_clampf(p[DRUM_PARAM_ATK] * v->sr, 0.0f, 16384.0f);
    v->atk_inc = (v->atk_left0 > 0u) ? dsp_lut_recip((float)v->atk_left0) : 0.0f;

    /* ---- drive / grit / drift flags --------------------------------- */
    {
        float drive = dsp_clampf(p[DRUM_PARAM_DRIVE], 0.0f, 1.0f);
        float grit = dsp_clampf(p[DRUM_PARAM_GRIT], 0.0f, 1.0f);
        float drift = dsp_clampf(p[DRUM_PARAM_DRIFT], 0.0f, 1.0f);

        v->drive_on = drive > 0.002f;
        v->drive = drive;
        v->grit_on = grit > 0.002f;
        if (v->grit_on) {
            /* Gentle below 15%: ~10-11 bits, no sample-rate reduction.
             * Above 15%, rate reduction ramps smoothly to a 32-sample hold
             * at GRIT 1.0 (5 bits at a 32-sample hold = full crush). */
            v->grit_levels = dsp_lut_exp2(5.0f + 6.0f * (1.0f - grit));
            v->grit_inv_levels = dsp_lut_recip(v->grit_levels);
            if (grit <= 0.15f) {
                v->grit_inc = 0xFFFFFFFFu;
            } else {
                float gs = (grit - 0.15f) * (1.0f / 0.85f);
                v->grit_inc = (uint32_t)(4294967040.0f * dsp_lut_recip(
                    1.0f + gs * gs * 31.0f));
            }
        }
        v->drift_on = drift > 0.002f;
        if (v->drift_on) {
            v->drift_inc = (uint32_t)((0.25f + 0.55f * drift) * v->inv_sr *
                                      DRM_TWO32);
            v->drift_amt = drift;
        }
        /* Always advance RNG once so noise sequence stays bit-identical. */
        v->drift_ph = dsp_rng_u32(&v->rng);
    }

    /* ---- CLICK ------------------------------------------------------- */
    if (v->click_on) {
        float tone = dsp_clampf(p[DRUM_PARAM_CLICK_TONE], 0.0f, 1.0f);
        float f = 600.0f * dsp_lut_exp2(tone * 4.0f);
        click_t = (0.014f - 0.009f * tone) * tscale;
        v->click_a = 1.0f - dsp_lut_exp(-6.2831853f * f * v->inv_sr);
        decay_calc(&v->click_coef, click_t, v->sr);
        v->click_amp0 = dsp_clampf(p[DRUM_PARAM_CLICK_LVL], 0.0f, 1.0f) *
                        vclick * 0.9f;
        v->click_impulse0 = tone * tone * 0.55f;
        v->click_impulse = v->click_impulse0;
    } else {
        v->click_amp0 = 0.0f;
        v->click_impulse0 = 0.0f;
        v->click_impulse = 0.0f;
    }

    /* ---- NOISE colour / filter -------------------------------------- */
    v->noise_bp = 0;
    v->noise_hp = 0;
    v->col_a = 0.0f;
    if (v->noise_on && model != DRUM_MODEL_SNARE && model != DRUM_MODEL_CLAP) {
        float col = dsp_clampf(p[DRUM_PARAM_NOISE_COL], 0.0f, 1.0f);
        float fc;

        if (col < 0.5f) {
            fc = 300.0f * dsp_lut_exp2(col * 2.0f * 5.35f);
            v->col_a = 1.0f - dsp_lut_exp(-6.2831853f * fc * v->inv_sr);
        } else {
            fc = 200.0f * dsp_lut_exp2((col - 0.5f) * 2.0f * 5.35f);
            v->col_a = 1.0f - dsp_lut_exp(-6.2831853f * fc * v->inv_sr);
            v->noise_hp = 1;
        }
    }

    v->body2_on = 0;
    v->body2_lvl = 0.0f;
    v->body2_ratio = 1.0f;
    v->harm2_amt = 0.0f;
    v->harm2x = 0;
    v->metal_on = 0;
    v->fm_on = 0;
    v->rattle_on = 0;
    v->clap_on = 0;
    v->fm_fb = 0.0f;
    v->fm_idx0 = 0.0f;
    v->burst_spacing = 0;
    v->choke_group = 0;

    /* ---- per-model character ---------------------------------------- */
    {
        float harm = dsp_clampf(p[DRUM_PARAM_HARM], 0.0f, 1.0f);
        float ch = dsp_clampf(p[DRUM_PARAM_CHAR], 0.0f, 1.0f);

        switch (model) {
        case DRUM_MODEL_KICK:
            v->harm2x = 1;
            v->harm2_amt = harm * 0.55f;
            v->body2_on = ch > 0.01f;
            v->body2_lvl = ch * 0.45f;
            v->body2_ratio = 0.5f;
            v->dip_semis = ch * 3.5f;      /* the second, low dip */
            if (v->body_on && v->dip_semis != 0.0f)
                decay_calc_32(&v->dip_coef, &v->dip_coef32, 0.11f, v->sr);
            break;

        case DRUM_MODEL_SNARE: {
            float fc = 900.0f + 2600.0f * ch;
            float q = 0.8f + 2.6f * ch;

            v->body2_on = 1;
            v->body2_lvl = 0.45f;
            v->body2_ratio = 1.5f + harm * 1.1f;
            v->noise_bp = 1;
            dsp_svf_coeff(fc, q, v->sr, &v->noise_svc);
            v->rattle_on = ch > 0.02f;
            v->rattle_depth = ch * 0.55f;
            v->rattle_inc = (22.0f + 26.0f * ch) * v->inv_sr;
            break;
        }

        case DRUM_MODEL_CLAP: {
            float fc = 800.0f + 1400.0f * harm;
            float q = 7.0f - 5.4f * harm;
            int bursts = 2 + (int)fast_roundf(ch * 3.0f);

            v->body2_on = 1;
            v->body2_lvl = 0.30f;
            v->body2_ratio = 0.5f;
            v->noise_bp = 1;
            dsp_svf_coeff(fc, q, v->sr, &v->noise_svc);
            v->clap_on = 1;
            v->burst_left = (uint16_t)(bursts - 1);
            v->burst_spacing = (uint16_t)dsp_clampf(
                (0.008f + 0.004f * harm) * v->sr * tscale, 32.0f, 8192.0f);
            v->burst_timer = v->burst_spacing;
            /* The burst envelope is short; the last burst decays with N DEC. */
            if (v->noise_on)
                decay_calc_32(&v->noise_coef, &v->noise_coef32,
                              0.010f * tscale, v->sr);
            break;
        }

        case DRUM_MODEL_C_HAT:
        case DRUM_MODEL_O_HAT: {
            static const float ratios[6] = {
                1.0f, 1.34f, 1.61f, 1.98f, 2.43f, 3.11f
            };
            float spread = 0.30f + harm * 0.95f;
            float hp = 0.40f + 0.30f * ch;
            int m;

            v->metal_on = 1;
            v->metal_amt = 1.0f;
            for (m = 0; m < 6; m++) {
                float r = 1.0f + (ratios[m] - 1.0f) * spread;
                float f = v->tune * 12.5f * r;

                if (f > v->sr * 0.45f) f = v->sr * 0.45f;
                v->metal_inc[m] = (uint32_t)(f * v->inv_sr * DRM_TWO32);
            }
            v->hat_a = hp;
            v->hat_b = 0.45f + 0.32f * ch;
            v->choke_group = 1;             /* C-HAT and O-HAT choke each other */
            break;
        }

        case DRUM_MODEL_TOM:
            v->body2_on = 1;
            v->body2_lvl = 0.22f + 0.35f * harm;
            v->body2_ratio = 1.59f;
            v->harm2x = 1;
            v->harm2_amt = harm * 0.30f;
            v->dip_semis = -ch * 2.0f;      /* head rebound */
            if (v->body_on && v->dip_semis != 0.0f)
                decay_calc_32(&v->dip_coef, &v->dip_coef32, 0.20f, v->sr);
            break;

        case DRUM_MODEL_RIM:
            v->body2_on = 1;
            v->body2_lvl = 0.30f + 0.60f * ch;
            v->body2_ratio = 1.35f + harm * 1.30f;
            break;

        case DRUM_MODEL_FM_PERC:
            v->fm_on = 1;
            v->body2_on = 1;
            v->body2_ratio = 1.0f + harm * 7.0f;
            v->fm_idx0 = 1.0f + ch * 9.0f;
            v->fm_fb = ch * 0.55f;
            if (v->body_on)
                decay_calc_32(&v->fm_coef, &v->fm_coef32,
                              dsp_clampf(pitch_t * 2.0f, 0.02f, 1.0f), v->sr);
            break;

        default:
            break;
        }
    }

    /* The noise layer of the bandpass models (snare, clap) uses the model
     * filter; the colour filter is bypassed there. */
    if (v->noise_bp) v->col_a = 0.0f;

    /* TRIG: hats always choke; other models join a choke group in CHOKE. */
    if (v->trig == DRUM_TRIG_CHOKE && v->choke_group == 0)
        v->choke_group = 2;

    /* FLAM: a delayed ghost strike (<= 80 ms). */
    v->flam_left = (uint16_t)dsp_clampf(
        p[DRUM_PARAM_FLAM] * v->sr, 0.0f, 16384.0f);

    {
        uint16_t saved_delay = v->delay;
        uint8_t saved_burst_left = v->burst_left;
        uint16_t saved_burst_timer = v->burst_timer;

        drums2_restrike(v);
        v->delay = saved_delay;
        v->burst_left = saved_burst_left;
        v->burst_timer = saved_burst_timer;
    }

    /* ---- retrigger and choke ---------------------------------------- */
    {
        const engine_voice_t *ev = (const engine_voice_t *)(
            (const char *)state - offsetof(engine_voice_t, state));
        engine_t *eng = ev->engine;
        int i;

        if (eng) {
            for (i = 0; i < (int)eng->max_voices && i < ENGINE_MAX_VOICES; i++) {
                engine_voice_t *oev = &eng->voices[i];
                drums2_voice_t *o;

                if (oev == ev || !oev->active || oev->retiring) continue;
                if (oev->vt != ev->vt) continue;
                o = (drums2_voice_t *)oev->state;
                if (o->fading) continue;
                if (v->choke_group > 0 && o->choke_group == v->choke_group) {
                    o->fading = 1;
                    o->fade_step = dsp_lut_recip(0.0018f * o->sr);
                } else if (oev->render_track == ev->render_track) {
                    o->fading = 1;
                    o->fade_step = dsp_lut_recip(0.0008f * o->sr);
                }
            }
        }
    }
}

static void drums2_note_off(void *state, const float *p, int note)
{
    drums2_voice_t *v = (drums2_voice_t *)state;
    (void)p;
    (void)note;

    if (!v->active || v->trig != DRUM_TRIG_GATE || v->fading) return;
    v->fading = 1;
    v->fade_step = dsp_lut_recip(0.005f * v->sr);
}

/* ------------------------------------------------------------- prepare --- */
static ENGINE_RAMFUNC_HI void drums2_prepare(void *state, uint32_t frames, const float *p)
{
    drums2_voice_t *v = (drums2_voice_t *)state;
    uint32_t eff_frames = frames;
    (void)p;

    /* Choke / gate / retrigger fade: ramp linearly across this block in
     * drm_render(), and reap in drums2_done() after rendering. */
    if (v->fading) {
        float f0 = v->fade;
        float f1 = f0 - v->fade_step * (float)frames;

        if (f1 < 0.0f) f1 = 0.0f;
        v->fade_start = f0;
        v->fade = f1;
        if (f0 <= 0.0f) {
            v->active = 0;
            v->body_amp = 0.0f;
            v->body_step = 0.0f;
            v->noise_amp = 0.0f;
            v->noise_step = 0.0f;
            v->click_amp = 0.0f;
            return;
        }
    }

    /* HUMAN delay: do not advance envelopes/pitch while drm_render() is
     * still skipping initial silence, so delayed hits keep full transient. */
    if (v->delay > 0u) {
        if (v->delay >= frames) {
            v->body_amp = 0.0f;
            v->body_step = 0.0f;
            v->noise_amp = 0.0f;
            v->noise_step = 0.0f;
            return;
        }
        eff_frames = frames - (uint32_t)v->delay;
    }

    /* FLAM ghost: re-strike at block granularity (0.7 ms is below the
     * audible flam resolution). */
    if (v->flam_left > 0u) {
        if (v->flam_left > eff_frames) {
            v->flam_left -= (uint16_t)eff_frames;
        } else {
            v->flam_left = 0;
            v->gain *= 0.62f;
            {
                uint16_t saved_delay = v->delay;
                uint8_t saved_burst_left = v->burst_left;
                uint16_t saved_burst_timer = v->burst_timer;

                drums2_restrike(v);
                v->delay = saved_delay;
                v->burst_left = saved_burst_left;
                v->burst_timer = saved_burst_timer;
            }
        }
    }

    /* CLAP multi-flam: restart the noise envelope at each burst; final tail
     * uses clap_tail_coef precomputed with vdec * tscale at note-on. */
    if (v->clap_on && v->burst_left > 0u) {
        if (v->burst_timer > eff_frames) {
            v->burst_timer -= (uint16_t)eff_frames;
        } else {
            v->burst_left--;
            v->noise_raw = 1.0f;
            if (v->burst_left == 0u) {
                v->noise_coef = v->clap_tail_coef;
                v->noise_coef32 = v->clap_tail_coef32;
            } else {
                v->burst_timer = v->burst_spacing;
            }
        }
    }

#if PLAY
    if (v->body_on && v->body_raw >= 1.5e-5f)
        env_block(&v->body_raw, v->body_coef, v->body_coef32, eff_frames,
                  &v->body_amp, &v->body_step);
    else {
        v->body_raw = 0.0f;
        v->body_amp = 0.0f;
        v->body_step = 0.0f;
    }

    if (v->noise_on && (v->burst_left != 0u || v->noise_raw >= 1.5e-5f))
        env_block(&v->noise_raw, v->noise_coef, v->noise_coef32, eff_frames,
                  &v->noise_amp, &v->noise_step);
    else {
        v->noise_raw = 0.0f;
        v->noise_amp = 0.0f;
        v->noise_step = 0.0f;
    }
#else
    if (v->body_on)
        env_block(&v->body_raw, v->body_coef, v->body_coef32, eff_frames,
                  &v->body_amp, &v->body_step);
    else {
        v->body_amp = 0.0f;
        v->body_step = 0.0f;
    }

    if (v->noise_on)
        env_block(&v->noise_raw, v->noise_coef, v->noise_coef32, eff_frames,
                  &v->noise_amp, &v->noise_step);
    else {
        v->noise_amp = 0.0f;
        v->noise_step = 0.0f;
    }
#endif

    if (v->fm_on) {
        float a = v->fm_idx;

        v->fm_idx *= drm_pow_block(v->fm_coef, v->fm_coef32, eff_frames);
        if (v->fm_idx < 1.0e-5f) v->fm_idx = 0.0f;
        v->fm_idx_start = a;
        v->fm_step = (v->fm_idx - a) * ((eff_frames == ENGINE_BLOCK_FRAMES) ? (1.0f / (float)ENGINE_BLOCK_FRAMES)
                                                                            : dsp_lut_recip((float)eff_frames));
    }

    /* DRIFT: one slow per-voice detune update per block. */
    if (v->drift_on) {
        v->drift_ph += v->drift_inc * eff_frames;
        v->drift_semis = v->drift_amt * 0.35f *
                         dsp_sine_u32(v->drift_ph);
    } else {
        v->drift_semis = 0.0f;
    }

    if (v->rattle_on) {
        v->rattle_ph += v->rattle_inc * (float)eff_frames;
        if (v->rattle_ph >= 1.0f) v->rattle_ph -= 1.0f;
        v->rattle_gain = 1.0f - v->rattle_depth *
                         (0.5f + 0.5f * dsp_sine(v->rattle_ph));
    }

    /* Pitch: P ENV to the base, the CHAR dip/rebound, velocity, drift. */
#if PLAY
    if ((v->body_amp > 0.0f || v->body_step != 0.0f) &&
        (v->pitch_env > 0.0f || v->dip_env > 0.0f || v->drift_on ||
         v->body_inc_step != 0 || v->body_inc == 0u))
#endif
    {
        float e1 = v->pitch_env;
        float e2 = v->dip_env;
        float e1b, e2b, s0, s1;
        float f0, f1;

        if (e1 > 0.0f) {
            v->pitch_env *= drm_pow_block(v->pitch_coef, v->pitch_coef32, eff_frames);
            if (v->pitch_env < 1.0e-5f) v->pitch_env = 0.0f;
        }
        if (e2 > 0.0f) {
            v->dip_env *= drm_pow_block(v->dip_coef, v->dip_coef32, eff_frames);
            if (v->dip_env < 1.0e-5f) v->dip_env = 0.0f;
        }
        e1b = v->pitch_env;
        e2b = v->dip_env;

        s0 = v->p_env_semis * e1 - v->dip_semis * e2 +
             v->vel_pitch_amt + v->drift_semis;
        s1 = v->p_env_semis * e1b - v->dip_semis * e2b +
             v->vel_pitch_amt + v->drift_semis;

        f0 = v->tune * dsp_lut_exp2(s0 * (1.0f / 12.0f));
        f1 = (s1 == s0) ? f0 : (v->tune * dsp_lut_exp2(s1 * (1.0f / 12.0f)));
        if (f0 < 12.0f) f0 = 12.0f;
        if (f1 < 12.0f) f1 = 12.0f;
        if (f0 > v->sr * 0.45f) f0 = v->sr * 0.45f;
        if (f1 > v->sr * 0.45f) f1 = v->sr * 0.45f;

        {
            int32_t i0 = (int32_t)(f0 * v->inv_sr * DRM_TWO32);
            int32_t i1 = (int32_t)(f1 * v->inv_sr * DRM_TWO32);

            v->body_inc = (uint32_t)i0;
            v->body_inc_step = (eff_frames == 32u) ? ((i1 - i0) >> 5)
                             : (eff_frames == 64u) ? ((i1 - i0) >> 6)
                                                   : ((i1 - i0) / (int32_t)eff_frames);
        }
        if (v->body2_on) {
            float r = v->body2_ratio;
            float f0_2 = f0 * r;
            float f1_2 = f1 * r;
            float max_f = v->sr * 0.45f;
            int32_t j0, j1;

            if (f0_2 > max_f) f0_2 = max_f;
            if (f1_2 > max_f) f1_2 = max_f;
            j0 = (int32_t)(f0_2 * v->inv_sr * DRM_TWO32);
            j1 = (int32_t)(f1_2 * v->inv_sr * DRM_TWO32);

            v->body_inc2 = (uint32_t)j0;
            v->body_inc2_step = (eff_frames == 32u) ? ((j1 - j0) >> 5)
                              : (eff_frames == 64u) ? ((j1 - j0) >> 6)
                                                    : ((j1 - j0) / (int32_t)eff_frames);
        }
    }

    if (v->body_raw <= 0.0f && v->noise_raw <= 0.0f &&
        v->click_amp <= 0.0f && v->flam_left == 0u && v->delay == 0u &&
        v->burst_left == 0u)
        v->active = 0;
}

/* --------------------------------------------------------------- render --- */
#if !(defined(__arm__) && PLAY)
static const float sq_table[2] = { 1.0f, -1.0f };
#endif

static ENGINE_RAMFUNC_HI void drm_metal_add(drums2_voice_t *v,
                                            float *restrict dst,
                                            uint32_t frames,
                                            float body_gain, float pre_gain)
{
    uint32_t up0 = v->metal_ph[0], up2 = v->metal_ph[1];
    uint32_t up4 = v->metal_ph[2], up6 = v->metal_ph[3];
    uint32_t up8 = v->metal_ph[4], upa = v->metal_ph[5];
    const uint32_t mi0 = v->metal_inc[0], mi1 = v->metal_inc[1];
    const uint32_t mi2 = v->metal_inc[2], mi3 = v->metal_inc[3];
    const uint32_t mi4 = v->metal_inc[4], mi5 = v->metal_inc[5];
    const float ha = v->hat_a, hb = v->hat_b;
    float hp_s = v->hat_hp, bp_s = v->hat_bp;
    float amp = v->body_amp;
    const float amp_step = v->body_step;
    const float bgain = body_gain * pre_gain;

#if defined(__arm__) && PLAY
    (void)mi0; (void)mi1; (void)mi2; (void)mi3; (void)mi4; (void)mi5;
    if (frames > 0u) {
        const uint32_t *mi = v->metal_inc;
        const float inv6 = 0.16666667f;
        float ga = amp * bgain;
        const float gs = amp_step * bgain;
        float *p_dst = dst;
        uint32_t cnt = frames;
        int32_t s;
        float t0, t1;

        __asm__ volatile(
            "1:\n\t"
            "lsr %[s], %[u0], #31\n\t"
            "add %[s], %[s], %[u2], lsr #31\n\t"
            "add %[s], %[s], %[u4], lsr #31\n\t"
            "add %[s], %[s], %[u6], lsr #31\n\t"
            "add %[s], %[s], %[u8], lsr #31\n\t"
            "add %[s], %[s], %[ua], lsr #31\n\t"
            "rsb %[s], %[s], #3\n\t"
            "lsl %[s], %[s], #1\n\t"
            "vmov %[t0], %[s]\n\t"
            "vcvt.f32.s32 %[t0], %[t0]\n\t"
            "vmul.f32 %[t0], %[t0], %[inv6]\n\t"
            "vsub.f32 %[t0], %[t0], %[hps]\n\t"
            "vmul.f32 %[t1], %[ha], %[t0]\n\t"
            "vadd.f32 %[hps], %[hps], %[t1]\n\t"
            "vsub.f32 %[t0], %[t0], %[bps]\n\t"
            "vmul.f32 %[t1], %[hb], %[t0]\n\t"
            "vadd.f32 %[bps], %[bps], %[t1]\n\t"
            "vldr.f32 %[t0], [%[dst]]\n\t"
            "vmul.f32 %[t1], %[bps], %[ga]\n\t"
            "vadd.f32 %[t0], %[t0], %[t1]\n\t"
            "vadd.f32 %[ga], %[ga], %[gs]\n\t"
            "vstmia %[dst]!, {%[t0]}\n\t"
            "ldr %[s], [%[mi], #0]\n\t"
            "add %[u0], %[u0], %[s]\n\t"
            "ldr %[s], [%[mi], #4]\n\t"
            "add %[u2], %[u2], %[s]\n\t"
            "ldr %[s], [%[mi], #8]\n\t"
            "add %[u4], %[u4], %[s]\n\t"
            "ldr %[s], [%[mi], #12]\n\t"
            "add %[u6], %[u6], %[s]\n\t"
            "ldr %[s], [%[mi], #16]\n\t"
            "add %[u8], %[u8], %[s]\n\t"
            "ldr %[s], [%[mi], #20]\n\t"
            "add %[ua], %[ua], %[s]\n\t"
            "subs %[cnt], %[cnt], #1\n\t"
            "bne 1b\n\t"
            : [dst] "+r"(p_dst), [cnt] "+r"(cnt),
              [u0] "+r"(up0), [u2] "+r"(up2), [u4] "+r"(up4),
              [u6] "+r"(up6), [u8] "+r"(up8), [ua] "+r"(upa),
              [s] "=&r"(s), [hps] "+t"(hp_s), [bps] "+t"(bp_s),
              [ga] "+t"(ga), [t0] "=&t"(t0), [t1] "=&t"(t1)
            : [mi] "r"(mi), [ha] "t"(ha), [hb] "t"(hb),
              [gs] "t"(gs), [inv6] "t"(inv6)
            : "cc", "memory");
    }
    v->body_amp = amp + amp_step * (float)frames;
#else
    for (uint32_t i = 0; i < frames; i++) {
        float raw = (sq_table[up0 >> 31] + sq_table[up2 >> 31] +
                     sq_table[up4 >> 31] + sq_table[up6 >> 31] +
                     sq_table[up8 >> 31] + sq_table[upa >> 31]) *
                    0.16666667f;
        float hp = raw - hp_s;
        hp_s += ha * hp;
        bp_s += hb * (hp - bp_s);
        dst[i] += bp_s * amp * bgain;
        amp += amp_step;
        up0 += mi0; up2 += mi1; up4 += mi2;
        up6 += mi3; up8 += mi4; upa += mi5;
    }
    v->body_amp = amp;
#endif
    v->metal_ph[0] = up0; v->metal_ph[1] = up2;
    v->metal_ph[2] = up4; v->metal_ph[3] = up6;
    v->metal_ph[4] = up8; v->metal_ph[5] = upa;
    v->hat_hp = dsp_flushf(hp_s);
    v->hat_bp = dsp_flushf(bp_s);
}

static ENGINE_RAMFUNC_HI void drm_body_add(drums2_voice_t *v,
                                           float *restrict dst,
                                           uint32_t frames,
                                           float body_gain, float pre_gain)
{
    uint32_t ph = v->body_ph, inc = v->body_inc;
    int32_t inc_step = v->body_inc_step;
    uint32_t ph2 = v->body_ph2, inc2 = v->body_inc2;
    int32_t inc2_step = v->body_inc2_step;
    float amp = v->body_amp;
    const float amp_step = v->body_step;
    const float bgain = body_gain * pre_gain;
    float ga = amp * bgain;
    const float gs = amp_step * bgain;
    uint32_t i;

    if (v->metal_on) {
        drm_metal_add(v, dst, frames, body_gain, pre_gain);
        return;
    }
    if (v->fm_on) {
        const float fb_scale = 1073741824.0f * v->fm_fb;
        float idx = v->fm_idx_start, idx_step = v->fm_step;
        float fm_prev = v->fm_prev;

        for (i = 0; i < frames; i++) {
            float mod = dsp_sine_u32(ph2 + (uint32_t)(int32_t)(
                fm_prev * fb_scale));
            float turns = mod * idx * 0.15915494f;
            int whole = (int)turns;
            uint32_t mod_ph;

            fm_prev = mod;
            turns -= (float)whole;
            if (turns < 0.0f) turns += 1.0f;
            mod_ph = (uint32_t)(turns * 4294966784.0f);
            dst[i] += dsp_sine_u32(ph + mod_ph) * ga;
            ga += gs;
            ph += inc;
            inc = (uint32_t)((int32_t)inc + inc_step);
            ph2 += inc2;
            inc2 = (uint32_t)((int32_t)inc2 + inc2_step);
            idx += idx_step;
        }
        v->fm_idx_start = idx;
        v->fm_prev = fm_prev;
    } else if (v->body2_on && v->harm2x && v->harm2_amt > 0.0f) {
        const float b2lvl = v->body2_lvl;
        const float h2 = v->harm2_amt;

        for (i = 0; i < frames; i++) {
            float body = dsp_sine_u32(ph) * 0.72f +
                         dsp_sine_u32(ph2) * b2lvl +
                         dsp_sine_u32(ph << 1) * h2;
            dst[i] += body * ga;
            ga += gs;
            ph += inc;
            inc = (uint32_t)((int32_t)inc + inc_step);
            ph2 += inc2;
            inc2 = (uint32_t)((int32_t)inc2 + inc2_step);
        }
    } else if (v->body2_on) {
        const float b2lvl = v->body2_lvl;

#if defined(__arm__) && PLAY
        if (frames > 0u) {
            const float c72 = 0.72f;
            const float *tbl = dsp_sine_table;
            float *p_dst = dst;
            uint32_t cnt = frames;
            uint32_t t_idx;

            __asm__ volatile(
                "1:\n\t"
                "lsr %[idx], %[ph], #22\n\t"
                "add %[idx], %[tbl], %[idx], lsl #2\n\t"
                "vldmia %[idx], {s2, s3}\n\t"
                "ubfx %[idx], %[ph], #0, #22\n\t"
                "vmov s4, %[idx]\n\t"
                "vcvt.f32.u32 s4, s4, #22\n\t"
                "vsub.f32 s3, s3, s2\n\t"
                "vmul.f32 s3, s3, s4\n\t"
                "vadd.f32 s2, s2, s3\n\t"
                "lsr %[idx], %[ph2], #22\n\t"
                "add %[idx], %[tbl], %[idx], lsl #2\n\t"
                "vldmia %[idx], {s3, s4}\n\t"
                "ubfx %[idx], %[ph2], #0, #22\n\t"
                "vmov s5, %[idx]\n\t"
                "vcvt.f32.u32 s5, s5, #22\n\t"
                "vsub.f32 s4, s4, s3\n\t"
                "vmul.f32 s4, s4, s5\n\t"
                "vadd.f32 s3, s3, s4\n\t"
                "add %[ph], %[ph], %[inc]\n\t"
                "add %[inc], %[inc], %[istep]\n\t"
                "add %[ph2], %[ph2], %[inc2]\n\t"
                "add %[inc2], %[inc2], %[i2step]\n\t"
                "vmul.f32 s2, s2, %[c72]\n\t"
                "vmul.f32 s3, s3, %[b2]\n\t"
                "vldr.f32 s0, [%[dst]]\n\t"
                "vadd.f32 s2, s2, s3\n\t"
                "vmul.f32 s2, s2, %[ga]\n\t"
                "vadd.f32 %[ga], %[ga], %[gs]\n\t"
                "vadd.f32 s0, s0, s2\n\t"
                "vstmia %[dst]!, {s0}\n\t"
                "subs %[cnt], %[cnt], #1\n\t"
                "bne 1b\n\t"
                : [dst] "+r"(p_dst), [cnt] "+r"(cnt),
                  [ph] "+r"(ph), [inc] "+r"(inc),
                  [ph2] "+r"(ph2), [inc2] "+r"(inc2),
                  [idx] "=&r"(t_idx), [ga] "+t"(ga)
                : [tbl] "r"(tbl), [istep] "r"(inc_step),
                  [i2step] "r"(inc2_step), [gs] "t"(gs),
                  [c72] "t"(c72), [b2] "t"(b2lvl)
                : "s0", "s2", "s3", "s4", "s5", "cc", "memory");
        }
#else
        for (i = 0; i < frames; i++) {
            float body = dsp_sine_u32(ph) * 0.72f +
                         dsp_sine_u32(ph2) * b2lvl;
            dst[i] += body * ga;
            ga += gs;
            ph += inc;
            inc = (uint32_t)((int32_t)inc + inc_step);
            ph2 += inc2;
            inc2 = (uint32_t)((int32_t)inc2 + inc2_step);
        }
#endif
    } else if (v->harm2x) {
        const float h2 = v->harm2_amt;

#if defined(__arm__) && PLAY
        if (frames > 0u) {
            const float *tbl = dsp_sine_table;
            float *p_dst = dst;
            uint32_t cnt = frames;
            uint32_t t_idx, t_idx2;

            __asm__ volatile(
                "1:\n\t"
                "lsr %[idx], %[ph], #22\n\t"
                "add %[idx], %[tbl], %[idx], lsl #2\n\t"
                "vldmia %[idx], {s2, s3}\n\t"
                "ubfx %[idx], %[ph], #0, #22\n\t"
                "vmov s4, %[idx]\n\t"
                "vcvt.f32.u32 s4, s4, #22\n\t"
                "vsub.f32 s3, s3, s2\n\t"
                "vmul.f32 s3, s3, s4\n\t"
                "vadd.f32 s2, s2, s3\n\t"
                "lsl %[idx2], %[ph], #1\n\t"
                "lsr %[idx], %[idx2], #22\n\t"
                "add %[idx], %[tbl], %[idx], lsl #2\n\t"
                "vldmia %[idx], {s3, s4}\n\t"
                "ubfx %[idx], %[idx2], #0, #22\n\t"
                "vmov s5, %[idx]\n\t"
                "vcvt.f32.u32 s5, s5, #22\n\t"
                "vsub.f32 s4, s4, s3\n\t"
                "vmul.f32 s4, s4, s5\n\t"
                "vadd.f32 s3, s3, s4\n\t"
                "add %[ph], %[ph], %[inc]\n\t"
                "add %[inc], %[inc], %[istep]\n\t"
                "vmul.f32 s3, s3, %[h2]\n\t"
                "vldr.f32 s0, [%[dst]]\n\t"
                "vadd.f32 s2, s2, s3\n\t"
                "vmul.f32 s2, s2, %[ga]\n\t"
                "vadd.f32 %[ga], %[ga], %[gs]\n\t"
                "vadd.f32 s0, s0, s2\n\t"
                "vstmia %[dst]!, {s0}\n\t"
                "subs %[cnt], %[cnt], #1\n\t"
                "bne 1b\n\t"
                : [dst] "+r"(p_dst), [cnt] "+r"(cnt),
                  [ph] "+r"(ph), [inc] "+r"(inc),
                  [idx] "=&r"(t_idx), [idx2] "=&r"(t_idx2),
                  [ga] "+t"(ga)
                : [tbl] "r"(tbl), [istep] "r"(inc_step),
                  [gs] "t"(gs), [h2] "t"(h2)
                : "s0", "s2", "s3", "s4", "s5", "cc", "memory");
        }
#else
        for (i = 0; i < frames; i++) {
            float body = dsp_sine_u32(ph) +
                         dsp_sine_u32(ph << 1) * h2;
            dst[i] += body * ga;
            ga += gs;
            ph += inc;
            inc = (uint32_t)((int32_t)inc + inc_step);
        }
#endif
    } else {
#if defined(__arm__) && PLAY
        if (frames > 0u) {
            const float *tbl = dsp_sine_table;
            float *p_dst = dst;
            uint32_t cnt = frames;
            uint32_t t_idx;

            __asm__ volatile(
                "1:\n\t"
                "lsr %[idx], %[ph], #22\n\t"
                "add %[idx], %[tbl], %[idx], lsl #2\n\t"
                "vldmia %[idx], {s2, s3}\n\t"
                "ubfx %[idx], %[ph], #0, #22\n\t"
                "vmov s4, %[idx]\n\t"
                "vcvt.f32.u32 s4, s4, #22\n\t"
                "vsub.f32 s3, s3, s2\n\t"
                "vmul.f32 s3, s3, s4\n\t"
                "vadd.f32 s2, s2, s3\n\t"
                "add %[ph], %[ph], %[inc]\n\t"
                "add %[inc], %[inc], %[istep]\n\t"
                "vldr.f32 s0, [%[dst]]\n\t"
                "vmul.f32 s2, s2, %[ga]\n\t"
                "vadd.f32 %[ga], %[ga], %[gs]\n\t"
                "vadd.f32 s0, s0, s2\n\t"
                "vstmia %[dst]!, {s0}\n\t"
                "subs %[cnt], %[cnt], #1\n\t"
                "bne 1b\n\t"
                : [dst] "+r"(p_dst), [cnt] "+r"(cnt),
                  [ph] "+r"(ph), [inc] "+r"(inc),
                  [idx] "=&r"(t_idx), [ga] "+t"(ga)
                : [tbl] "r"(tbl), [istep] "r"(inc_step), [gs] "t"(gs)
                : "s0", "s2", "s3", "s4", "cc", "memory");
        }
#else
        for (i = 0; i < frames; i++) {
            dst[i] += dsp_sine_u32(ph) * ga;
            ga += gs;
            ph += inc;
            inc = (uint32_t)((int32_t)inc + inc_step);
        }
#endif
    }
    v->body_amp = amp + amp_step * (float)frames;
    v->body_ph = ph;
    v->body_inc = inc;
    v->body_ph2 = ph2;
    v->body_inc2 = inc2;
}

static ENGINE_RAMFUNC_HI void drm_noise_col_add(drums2_voice_t *v,
                                                float *restrict dst,
                                                uint32_t frames,
                                                float namp, float namp_step,
                                                float noise_gain,
                                                float rg)
{
    const float ca = v->col_a;
    const float ng_mul = noise_gain * rg;
    float col_z1 = v->col_z1;
    float col_z2 = v->col_z2;
    uint32_t rs = v->rng.state;

    namp *= ng_mul;
    namp_step *= ng_mul;
#if defined(__arm__) && PLAY
    if (frames > 0u) {
        const float scale = (1.0f / 2147483648.0f);
        float *p_dst = dst;
        uint32_t cnt = frames;
        float t0, t1;

        if (v->noise_hp) {
            __asm__ volatile(
                "1:\n\t"
                "eor %[rs], %[rs], %[rs], lsl #13\n\t"
                "eor %[rs], %[rs], %[rs], lsr #17\n\t"
                "eor %[rs], %[rs], %[rs], lsl #5\n\t"
                "vmov %[t0], %[rs]\n\t"
                "vcvt.f32.s32 %[t0], %[t0]\n\t"
                "vmul.f32 %[t0], %[t0], %[scale]\n\t"
                "vsub.f32 %[t1], %[t0], %[z1]\n\t"
                "vmul.f32 %[t1], %[ca], %[t1]\n\t"
                "vadd.f32 %[z1], %[z1], %[t1]\n\t"
                "vsub.f32 %[t1], %[z1], %[z2]\n\t"
                "vmul.f32 %[t1], %[ca], %[t1]\n\t"
                "vadd.f32 %[z2], %[z2], %[t1]\n\t"
                "vsub.f32 %[t0], %[t0], %[z2]\n\t"
                "vldr.f32 %[t1], [%[dst]]\n\t"
                "vmul.f32 %[t0], %[t0], %[namp]\n\t"
                "vadd.f32 %[t1], %[t1], %[t0]\n\t"
                "vstmia %[dst]!, {%[t1]}\n\t"
                "vadd.f32 %[namp], %[namp], %[nstep]\n\t"
                "subs %[cnt], %[cnt], #1\n\t"
                "bne 1b\n\t"
                : [dst] "+r"(p_dst), [cnt] "+r"(cnt), [rs] "+r"(rs),
                  [z1] "+t"(col_z1), [z2] "+t"(col_z2), [namp] "+t"(namp),
                  [t0] "=&t"(t0), [t1] "=&t"(t1)
                : [ca] "t"(ca), [nstep] "t"(namp_step), [scale] "t"(scale)
                : "cc", "memory");
        } else {
            __asm__ volatile(
                "1:\n\t"
                "eor %[rs], %[rs], %[rs], lsl #13\n\t"
                "eor %[rs], %[rs], %[rs], lsr #17\n\t"
                "eor %[rs], %[rs], %[rs], lsl #5\n\t"
                "vmov %[t0], %[rs]\n\t"
                "vcvt.f32.s32 %[t0], %[t0]\n\t"
                "vmul.f32 %[t0], %[t0], %[scale]\n\t"
                "vsub.f32 %[t1], %[t0], %[z1]\n\t"
                "vmul.f32 %[t1], %[ca], %[t1]\n\t"
                "vadd.f32 %[z1], %[z1], %[t1]\n\t"
                "vsub.f32 %[t1], %[z1], %[z2]\n\t"
                "vmul.f32 %[t1], %[ca], %[t1]\n\t"
                "vadd.f32 %[z2], %[z2], %[t1]\n\t"
                "vldr.f32 %[t1], [%[dst]]\n\t"
                "vmul.f32 %[t0], %[z2], %[namp]\n\t"
                "vadd.f32 %[t1], %[t1], %[t0]\n\t"
                "vstmia %[dst]!, {%[t1]}\n\t"
                "vadd.f32 %[namp], %[namp], %[nstep]\n\t"
                "subs %[cnt], %[cnt], #1\n\t"
                "bne 1b\n\t"
                : [dst] "+r"(p_dst), [cnt] "+r"(cnt), [rs] "+r"(rs),
                  [z1] "+t"(col_z1), [z2] "+t"(col_z2), [namp] "+t"(namp),
                  [t0] "=&t"(t0), [t1] "=&t"(t1)
                : [ca] "t"(ca), [nstep] "t"(namp_step), [scale] "t"(scale)
                : "cc", "memory");
        }
    }
#else
    if (v->noise_hp) {
        for (uint32_t i = 0; i < frames; i++) {
            rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5;
            float n = (float)(int32_t)rs * (1.0f / 2147483648.0f);
            col_z1 += ca * (n - col_z1);
            col_z2 += ca * (col_z1 - col_z2);
            dst[i] += (n - col_z2) * namp;
            namp += namp_step;
        }
    } else {
        for (uint32_t i = 0; i < frames; i++) {
            rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5;
            float n = (float)(int32_t)rs * (1.0f / 2147483648.0f);
            col_z1 += ca * (n - col_z1);
            col_z2 += ca * (col_z1 - col_z2);
            dst[i] += col_z2 * namp;
            namp += namp_step;
        }
    }
#endif
    v->rng.state = rs;
    v->col_z1 = dsp_flushf(col_z1);
    v->col_z2 = dsp_flushf(col_z2);
}

static ENGINE_RAMFUNC_HI void drm_noise_bp_add(drums2_voice_t *v,
                                               float *restrict dst,
                                               uint32_t frames,
                                               float namp, float namp_step,
                                               float noise_gain,
                                               float rg)
{
    const float a1 = v->noise_svc.a1;
    const float a2 = v->noise_svc.a2;
    const float a3 = v->noise_svc.a3;
    const float ng_mul = noise_gain * rg;
    float ic1 = v->noise_svf.ic1;
    float ic2 = v->noise_svf.ic2;
    uint32_t rs = v->rng.state;

    namp *= ng_mul;
    namp_step *= ng_mul;
#if defined(__arm__) && PLAY
    if (frames > 0u) {
        const float scale = (1.0f / 2147483648.0f);
        float *p_dst = dst;
        uint32_t cnt = frames;
        float t0, t1, t2, t3, t4;

        __asm__ volatile(
            "1:\n\t"
            "eor %[rs], %[rs], %[rs], lsl #13\n\t"
            "eor %[rs], %[rs], %[rs], lsr #17\n\t"
            "eor %[rs], %[rs], %[rs], lsl #5\n\t"
            "vmov %[t2], %[rs]\n\t"
            "vcvt.f32.s32 %[t2], %[t2]\n\t"
            "vmul.f32 %[t2], %[t2], %[scale]\n\t"
            "vsub.f32 %[t3], %[t2], %[ic2]\n\t"
            "vmul.f32 %[t0], %[a1], %[ic1]\n\t"
            "vmul.f32 %[t4], %[a2], %[t3]\n\t"
            "vadd.f32 %[t0], %[t0], %[t4]\n\t"
            "vmul.f32 %[t1], %[a2], %[ic1]\n\t"
            "vmul.f32 %[t4], %[a3], %[t3]\n\t"
            "vadd.f32 %[t1], %[t1], %[ic2]\n\t"
            "vadd.f32 %[t1], %[t1], %[t4]\n\t"
            "vldr.f32 %[t2], [%[dst]]\n\t"
            "vmul.f32 %[t4], %[t0], %[namp]\n\t"
            "vadd.f32 %[t2], %[t2], %[t4]\n\t"
            "vadd.f32 %[t0], %[t0], %[t0]\n\t"
            "vsub.f32 %[ic1], %[t0], %[ic1]\n\t"
            "vadd.f32 %[t1], %[t1], %[t1]\n\t"
            "vsub.f32 %[ic2], %[t1], %[ic2]\n\t"
            "vstmia %[dst]!, {%[t2]}\n\t"
            "vadd.f32 %[namp], %[namp], %[nstep]\n\t"
            "subs %[cnt], %[cnt], #1\n\t"
            "bne 1b\n\t"
            : [dst] "+r"(p_dst), [cnt] "+r"(cnt), [rs] "+r"(rs),
              [ic1] "+t"(ic1), [ic2] "+t"(ic2), [namp] "+t"(namp),
              [t0] "=&t"(t0), [t1] "=&t"(t1), [t2] "=&t"(t2),
              [t3] "=&t"(t3), [t4] "=&t"(t4)
            : [a1] "t"(a1), [a2] "t"(a2), [a3] "t"(a3),
              [nstep] "t"(namp_step), [scale] "t"(scale)
            : "cc", "memory");
    }
#else
    for (uint32_t i = 0; i < frames; i++) {
        rs ^= rs << 13;
        rs ^= rs >> 17;
        rs ^= rs << 5;
        float n = (float)(int32_t)rs * (1.0f / 2147483648.0f);
        float v3 = n - ic2;
        float v1 = a1 * ic1 + a2 * v3;
        float v2 = ic2 + a2 * ic1 + a3 * v3;

        ic1 = 2.0f * v1 - ic1;
        ic2 = 2.0f * v2 - ic2;
        dst[i] += v1 * namp;
        namp += namp_step;
    }
#endif
    v->rng.state = rs;
    v->noise_svf.ic1 = dsp_flushf(ic1);
    v->noise_svf.ic2 = dsp_flushf(ic2);
}

static ENGINE_RAMFUNC_HI void drm_drive_grit_out(drums2_voice_t *v,
                                                 const float *restrict src,
                                                 float *restrict out,
                                                 uint32_t frames, float gain)
{
    if (v->drive_on && v->grit_on) {
        const float dmul = 1.0f + 4.0f * v->drive;
        const float dk = v->drive * 0.148f;
        const float glvl = v->grit_levels;
        const float ginv = v->grit_inv_levels;
        const uint32_t ginc = v->grit_inc;
        uint32_t gph = v->grit_phase;
        float ghold = v->grit_hold;

        for (uint32_t i = 0; i < frames; i++) {
            float x = src[i] * dmul;

            if (x > 1.5f) x = 1.5f;
            if (x < -1.5f) x = -1.5f;
            x = x - dk * x * x * x;
            gph += ginc;
            if (gph < ginc) ghold = quantize_crush(x, glvl, ginv);
            out[i] += ghold * gain;
        }
        v->grit_phase = gph;
        v->grit_hold = ghold;
    } else if (v->drive_on) {
        const float dmul = 1.0f + 4.0f * v->drive;
        const float dk = v->drive * 0.148f;

#if defined(__arm__) && PLAY
        if (frames > 0u) {
            const float hi = 1.5f, lo = -1.5f;
            const float *p_src = src;
            float *p_out = out;
            uint32_t cnt = frames;
            float x, x2, x3, o;

            __asm__ volatile(
                "1:\n\t"
                "vldmia %[src]!, {%[x]}\n\t"
                "vmul.f32 %[x], %[x], %[dmul]\n\t"
                "vcmp.f32 %[x], %[hi]\n\t"
                "vmrs APSR_nzcv, fpscr\n\t"
                "it gt\n\t"
                "vmovgt.f32 %[x], %[hi]\n\t"
                "vcmp.f32 %[x], %[lo]\n\t"
                "vmrs APSR_nzcv, fpscr\n\t"
                "it lt\n\t"
                "vmovlt.f32 %[x], %[lo]\n\t"
                "vmul.f32 %[x2], %[x], %[x]\n\t"
                "vldr.f32 %[o], [%[out]]\n\t"
                "vmul.f32 %[x3], %[x2], %[x]\n\t"
                "vmul.f32 %[x3], %[x3], %[dk]\n\t"
                "vsub.f32 %[x], %[x], %[x3]\n\t"
                "vmul.f32 %[x], %[x], %[gain]\n\t"
                "vadd.f32 %[o], %[o], %[x]\n\t"
                "vstmia %[out]!, {%[o]}\n\t"
                "subs %[cnt], %[cnt], #1\n\t"
                "bne 1b\n\t"
                : [src] "+r"(p_src), [out] "+r"(p_out), [cnt] "+r"(cnt),
                  [x] "=&t"(x), [x2] "=&t"(x2), [x3] "=&t"(x3), [o] "=&t"(o)
                : [dmul] "t"(dmul), [dk] "t"(dk), [gain] "t"(gain),
                  [hi] "t"(hi), [lo] "t"(lo)
                : "cc", "memory");
        }
#else
        for (uint32_t i = 0; i < frames; i++) {
            float x = src[i] * dmul;

            if (x > 1.5f) x = 1.5f;
            if (x < -1.5f) x = -1.5f;
            out[i] += (x - dk * x * x * x) * gain;
        }
#endif
    } else {
        const float glvl = v->grit_levels;
        const float ginv = v->grit_inv_levels;
        const uint32_t ginc = v->grit_inc;
        uint32_t gph = v->grit_phase;
        float ghold = v->grit_hold;

        for (uint32_t i = 0; i < frames; i++) {
            gph += ginc;
            if (gph < ginc) ghold = quantize_crush(src[i], glvl, ginv);
            out[i] += ghold * gain;
        }
        v->grit_phase = gph;
        v->grit_hold = ghold;
    }
}

static ENGINE_RAMFUNC_HI void drm_render(void *state, float *restrict out,
                                         uint32_t frames, const float *p)
{
    drums2_voice_t *v = state;
    float body_gain = dsp_clampf(p[DRUM_PARAM_BODY_LVL], 0.0f, 1.0f);
    float noise_gain = dsp_clampf(p[DRUM_PARAM_NOISE_LVL], 0.0f, 1.0f);
    float click_gain = dsp_clampf(p[DRUM_PARAM_CLICK_LVL], 0.0f, 1.0f);
    const int fading = v->fading != 0u;
    float gain = v->gain;
    float fg = fading ? (v->fade_start * v->gain) : 0.0f;
    float fg_step = 0.0f;
    const int shaped = (v->drive_on || v->grit_on);

    if (fading && frames > 0u) {
        float inv_f = (frames == ENGINE_BLOCK_FRAMES)
                          ? (1.0f / (float)ENGINE_BLOCK_FRAMES)
                          : dsp_lut_recip((float)frames);
        fg_step = (v->fade - v->fade_start) * v->gain * inv_f;
    }

    if (v->delay > 0u) {
        uint32_t skip = v->delay;

        if (skip > frames) skip = frames;
        v->delay -= (uint16_t)skip;
        out += skip;
        frames -= skip;
        fg += fg_step * (float)skip;
        if (frames == 0u) return;
    }

    while (frames > 0u) {
        uint32_t n = frames > 32u ? 32u : frames;
        float amp = v->body_amp, amp_step = v->body_step;
        float namp = v->noise_amp, namp_step = v->noise_step;
        float camp = v->click_amp;
        int body_active = (v->body_on && (amp > 0.0f || amp_step != 0.0f));
        int noise_active = (v->noise_on && (namp > 0.0f || namp_step != 0.0f));
        int click_active = (v->click_on && camp > 0.0f);
        const int use_sbuf = (shaped || v->atk_left != 0u || fading);
        float sbuf[32];
        float fbuf[32];
        float *dst = out;
        float pre_gain = gain;

#if PLAY
        if (!body_active && !noise_active && !click_active) {
            out += n;
            frames -= n;
            fg += fg_step * (float)n;
            continue;
        }
#endif

        if (use_sbuf) {
            for (uint32_t i = 0; i < n; i++) sbuf[i] = 0.0f;
            dst = sbuf;
            pre_gain = 1.0f;
        }

        if (body_active)
            drm_body_add(v, dst, n, body_gain, pre_gain);

        if (click_active) {
            const float ca = v->click_a;
            const float cc = v->click_coef;
            const float cg = click_gain * pre_gain;
            float clp = v->click_lp;
            float cimp = v->click_impulse;
            uint32_t rs = v->rng.state;

            for (uint32_t i = 0; i < n; i++) {
                rs ^= rs << 13;
                rs ^= rs >> 17;
                rs ^= rs << 5;
                float nv = (float)(int32_t)rs * (1.0f / 2147483648.0f);
                clp += ca * (nv - clp);
                dst[i] += (clp + cimp) * camp * cg;
                cimp = 0.0f;
                camp *= cc;
            }
            v->rng.state = rs;
            v->click_lp = clp;
            v->click_impulse = 0.0f;
            if (camp < 1.0e-5f) camp = 0.0f;
            v->click_amp = camp;
        }

        if (noise_active) {
            float rg = pre_gain * (v->rattle_on ? v->rattle_gain : 1.0f);

            if (v->noise_bp)
                drm_noise_bp_add(v, dst, n, namp, namp_step, noise_gain, rg);
            else
                drm_noise_col_add(v, dst, n, namp, namp_step, noise_gain, rg);
            v->noise_amp = namp + namp_step * (float)n;
        }

        if (v->atk_left > 0u) {
            float atk_gain = v->atk_gain;
            const float atk_inc = v->atk_inc;
            uint16_t atk_left = v->atk_left;

            for (uint32_t i = 0; i < n && atk_left > 0u; i++) {
                sbuf[i] *= atk_gain;
                atk_gain += atk_inc;
                if (atk_gain >= 1.0f) {
                    atk_gain = 1.0f;
                    atk_left = 0u;
                } else {
                    atk_left--;
                }
            }
            v->atk_gain = atk_gain;
            v->atk_left = atk_left;
        }

        if (fading) {
            const float *fsrc = sbuf;

            if (shaped) {
                for (uint32_t i = 0; i < n; i++) fbuf[i] = 0.0f;
                drm_drive_grit_out(v, sbuf, fbuf, n, 1.0f);
                fsrc = fbuf;
            }
            for (uint32_t i = 0; i < n; i++) {
                out[i] += fsrc[i] * fg;
                fg += fg_step;
            }
        } else if (shaped) {
            drm_drive_grit_out(v, sbuf, out, n, gain);
        } else if (use_sbuf) {
            for (uint32_t i = 0; i < n; i++) out[i] += sbuf[i] * gain;
        }

        out += n;
        frames -= n;
    }
}

ENGINE_FLASHFUNC static engine_render_fn drums2_select_render(const void *state)
{
    (void)state;
    return drm_render;
}

static void drums2_render_block(void *state, float *restrict out,
                                uint32_t frames, const float *p)
{
    drm_render(state, out, frames, p);
}

static float drums2_level(const void *state)
{
    const drums2_voice_t *v = state;
    float l = v->body_amp;

    if (v->noise_amp > l) l = v->noise_amp;
    if (v->click_amp > l) l = v->click_amp;
    return l * v->fade;
}

static int drums2_done(const void *state)
{
    const drums2_voice_t *v = state;
    return !v->active || (v->fading && v->fade <= 0.0f);
}

static void drums2_set_param(float *params, int id, float value)
{
    if (id < 0 || id >= DRUMS2_PARAM_COUNT) return;
    /* MODEL only selects the sound.  Loading a model's default patch is the
     * UI's job (drum_model_defaults in drums2_models.h) so that loading a
     * project -- which writes parameters in id order -- is never surprised
     * by a model change overwriting the values that follow it. */
    if (id == DRUM_PARAM_MODEL) {
        value = dsp_clampf(fast_roundf(value), 0.0f,
                           (float)(DRUMS2_NUM_MODELS - 1));
    }
    params[id] = value;
}

static uint16_t drums2_voice_weight(const float *params)
{
    int m = (int)fast_roundf(params[DRUM_PARAM_MODEL]);
    uint16_t w;

    switch (m) {
    case DRUM_MODEL_KICK:    w = 30u; break;
    case DRUM_MODEL_SNARE:   w = 48u; break;
    case DRUM_MODEL_CLAP:    w = 34u; break;
    case DRUM_MODEL_C_HAT:   w = 58u; break;
    case DRUM_MODEL_O_HAT:   w = 58u; break;
    case DRUM_MODEL_TOM:     w = 30u; break;
    case DRUM_MODEL_RIM:     w = 28u; break;
    case DRUM_MODEL_FM_PERC: w = 42u; break;
    default:                 w = 42u; break;
    }
    /* Board = Renode x1.6: the constants above are Renode x2. */
    return (uint16_t)((w * 4u + 2u) / 5u);
}

#define DRUMS2_VTABLE(name_) {                                          \
    name_,                                                              \
    (uint16_t)sizeof(drums2_voice_t),                                   \
    (uint8_t)DRUMS2_PARAM_COUNT,                                        \
    drums2_param_info,                                                  \
    drums2_voice_init,                                                  \
    drums2_prepare,                                                     \
    drums2_select_render,                                               \
    drums2_note_on,                                                     \
    drums2_note_off,                                                    \
    drums2_render_block,                                                \
    drums2_level,                                                       \
    drums2_done,                                                        \
    drums2_set_param,                                                   \
    0,                          /* track_state_bytes: none */           \
    22,                                                                 \
    drums2_voice_weight,                                                \
    NULL,                       /* track_prepare */                     \
    NULL,                       /* prepare_ep */                        \
    NULL,                       /* render_voice */                      \
    NULL,                       /* retune: one-shot drums ignore glide */ \
    NULL,                       /* free_state: all state inline */        \
}

const engine_vtable_t engine_drums2 = DRUMS2_VTABLE("drums2");
