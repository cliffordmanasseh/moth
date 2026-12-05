#ifndef ENGINE_DRUMS2_H
#define ENGINE_DRUMS2_H

#include "../engine.h"
#include "../dsp.h"
#include "drums2_models.h"

/* One drum sound per track.  The 30-parameter control surface is the
 * mockup's unified CORE/DYNAMICS block (drums2_models.h): the same knobs
 * exist for all eight models and MODEL selects the sound.  There is no kit,
 * no instrument slot and no per-model parameter table any more; a kit is
 * eight tracks.  Notes only trigger the sound (velocity drives the matrix in
 * the DYNAMICS page); the note number does not select a model.
 *
 * Voice layout (three layers summed, each skipped when its level is zero):
 *   BODY  pitched oscillator(s) at TUNE, P ENV/P DEC, HARM, B DEC/B SNP
 *   CLICK short filtered noise transient, C TON/C LVL
 *   NOISE coloured noise, N COL/N DEC/N SNP
 * CHAR is the model's second macro (sub-punch, wire tension, flam count,
 * metal ring, head tension, shell ring, FM chaos).  Global DRIVE, TIGHT,
 * ATK, FLAM, HUMAN, DRIFT, GRIT, velocity matrix, ACCENT and TRIG are
 * applied here.  The "pan" parameter id is reserved and ignored: the
 * track's MIX PAN is the one pan control.
 */

#define DRUMS2_NUM_MODELS DRUM_MODEL_COUNT
#define DRUMS2_PARAM_COUNT DRUM_PARAM_COUNT

typedef struct {
    float sr;
    float inv_sr;
    uint8_t model;
    uint8_t trig;
    uint8_t choke_group;
    uint8_t active;
    uint8_t fading;
    uint8_t body_on;
    uint8_t body2_on;
    uint8_t click_on;
    uint8_t noise_on;
    uint8_t metal_on;
    uint8_t fm_on;
    uint8_t grit_on;
    uint8_t drive_on;
    uint8_t drift_on;
    uint8_t noise_bp;
    uint8_t noise_hp;
    uint8_t shape_body;
    uint8_t shape_noise;
    uint8_t harm2x;
    uint8_t rattle_on;
    uint8_t clap_on;

    uint16_t delay;             /* HUMAN timing offset, samples            */
    uint16_t flam_left;         /* samples until the ghost strike           */
    uint16_t burst_left;
    uint16_t burst_timer;
    uint16_t burst_spacing;
    uint16_t atk_left;
    uint16_t atk_left0;

    float gain;
    float drive;
    float drift_amt;
    float drift_semis;
    float fade;
    float fade_step;

    /* BODY envelope: raw exponential, shaped by the snap exponent. */
    float body_raw;
    float body_coef;
    float body_coef32;
    float body_gamma;
    float body_amp;
    float body_step;

    /* NOISE envelope (same scheme). */
    float noise_raw;
    float noise_coef;
    float noise_coef32;
    float noise_gamma;
    float noise_amp;
    float noise_step;

    /* CLICK envelope. */
    float click_amp;
    float click_coef;
    float click_amp0;

    /* Global attack ramp. */
    float atk_gain;
    float atk_inc;

    /* Pitch: P ENV, the model's CHAR dip/rebound, velocity and drift. */
    float pitch_env;
    float pitch_coef;
    float pitch_coef32;
    float p_env_semis;
    float dip_env;
    float dip_coef;
    float dip_coef32;
    float dip_semis;
    float vel_pitch_amt;
    float tune;
    uint32_t body_ph;
    uint32_t body_inc;
    int32_t body_inc_step;
    uint32_t body_ph2;
    uint32_t body_inc2;
    int32_t body_inc2_step;
    float body2_lvl;
    float body2_ratio;
    float harm2_amt;

    /* FM PERC. */
    float fm_idx;
    float fm_idx0;
    float fm_idx_start;
    float fm_coef;
    float fm_coef32;
    float fm_step;
    float fm_fb;
    float fm_prev;

    /* Six-oscillator metal (hats). */
    uint32_t metal_ph[6];
    uint32_t metal_inc[6];
    float metal_amt;
    float hat_hp;
    float hat_bp;
    float hat_a;
    float hat_b;

    /* Noise / click filters. */
    dsp_svf_t noise_svf;
    dsp_svf_coeff_t noise_svc;
    float click_a;
    float click_lp;
    float col_a;
    float col_z1;
    float col_z2;
    float click_impulse;
    float rattle_ph;
    float rattle_inc;
    float rattle_depth;
    float rattle_gain;

    /* GRIT. */
    float grit_hold;
    float grit_levels;
    float grit_inv_levels;
    uint32_t grit_phase;
    uint32_t grit_inc;

    /* DRIFT. */
    uint32_t drift_ph;
    uint32_t drift_inc;

    dsp_rng_t rng;
} drums2_voice_t;

extern const engine_vtable_t engine_drums2;

#endif /* ENGINE_DRUMS2_H */
