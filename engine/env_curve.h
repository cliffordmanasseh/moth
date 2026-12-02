#ifndef ENGINE_ENV_CURVE_H
#define ENGINE_ENV_CURVE_H

/* Envelope curve: the ONE evaluation function the FM engine and the FM
 * ENVELOPE page overlay both call.
 *
 * A note's envelope is a pure function of time: this file holds the
 * maths, so the picture and the sound can never differ.  Plain C11,
 * float only, dsp_lut tables (no libm), no allocation: the engine calls
 * it at block rate, the UI at frame rate.
 *
 *   STRETCH   k = 2^(4*(m-0.5)), scales T_pre/T_A/T_D/T_R only.
 *   SNAP      gamma(s) = 2^(4*(s-0.5)) for the attack (tau^gamma);
 *             the falling segments use g_rel = 1/gamma so s < 0.5 is
 *             snappy for attack and release alike:
 *               decay   e = S + (1-S)*(1-tau)^g_rel
 *               release e = L*(1-tau)^g_rel   (L = level at note-off)
 *   HOLD      after the attack, before the decay: the envelope stays at
 *             the peak for t_h seconds.  t_h = 0 (the zero-initialised
 *             default every other engine keeps) is bit-identical to the
 *             original A-D-S-R form.
 *   INVERT    unipolar: e' = 1-e;  bipolar: e' = -e (direction flip).
 */

#include <stdint.h>

typedef struct {
    float t_pre;    /* s, 0..0.5                                     */
    float t_a;      /* s, 0.001..4                                   */
    float t_d;      /* s, 0.001..8                                   */
    float t_r;      /* s, 0.001..8                                   */
    float t_h;      /* s, 0..5: peak hold after attack               */
    float s;        /* sustain 0..1                                  */
    float s_atk;    /* attack snap 0..1, 0.5 = straight              */
    float s_rel;    /* release snap 0..1, 0.5 = straight            */
} env_curve_t;

/* STRETCH knob 0..1 -> time multiplier 0.25x..4x (0.5 = 1x). */
float env_stretch_k(float m);

/* Normalised segments, tau 0..1. */
float env_seg_attack(float tau, float s_atk);
float env_seg_decay(float tau, float sus, float s_rel);
float env_seg_release(float tau, float level, float s_rel);

/* Apply stretch m to the times (clamped to their ranges), in place. */
void env_curve_prime(env_curve_t *c, float m);

/* The envelope value at t seconds after note-on.  rel_t < 0 while the
 * key is held; after note-off it is the seconds since note-off and
 * rel_level the level the envelope had at that moment. */
float env_eval(const env_curve_t *c, float t, float rel_t, float rel_level);

/* INVERT: unipolar targets mirror top to bottom, bipolar ones flip
 * direction about zero. */
float env_eval_invert(float e, int invert, int bipolar);

#endif /* ENGINE_ENV_CURVE_H */
