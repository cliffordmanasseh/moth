#ifndef COMPOSER_WT_RANDOM_H
#define COMPOSER_WT_RANDOM_H

/* Wavetable ENVELOPES page randomizer (K14).
 *
 * The knob's travel maps to an integer step S in 0..100, and the patch is a
 * PURE FUNCTION of S: a deterministic PRNG seeded with S picks the two
 * wavetables, a musical interval for O2 TUNE, the routing, the X-Mod depth,
 * the unison spread, both source levels and the envelope shapes.  Turning
 * back to a step reproduces that step's patch exactly, on the PC and on the
 * board, with no `rand()` and no state carried between draws (the
 * determinism rule).  S = 0 is "leave the patch alone" and is handled by the
 * caller.
 *
 * The patch keeps the sound audible: O1 LEVEL has a hard floor of 0.65 and
 * the amp envelope is drawn with a sustain that is never zero, so every step
 * is a playable sound.
 */

#include <stdint.h>

typedef struct {
    int o1_table;          /* 0..WT_TABLES-1: any wavetable, formula or imported */
    int o2_table;
    int o2_tune_st;        /* musical interval, -12..+24 semitones          */
    int routing;           /* 0 FREE, 1 SYNC, 2 RING, 3 X-FM               */
    float xmod;            /* 0..1                                         */
    float unison;          /* 0..1                                         */
    float o1_level;        /* >= 0.65 (hard floor)                         */
    float o2_level;
    float amp_adsr[4];     /* GLOBAL AMP attack/decay/sustain/release      */
    int env_target;        /* WTENV_GLOBAL_PITCH .. WTENV_XMOD_DEPTH,
                            * -1 = no modulation envelope                 */
    float env_adsr[4];
    int vel_source;        /* 0..3, -1 = velocity untouched                */
    float vel;             /* sensitivity 0..1                             */
} wt_rand_patch_t;

/* Draw the patch for step S (1..100).  Pure: same S, same patch. */
void wt_random_patch(int step, wt_rand_patch_t *out);

#endif /* COMPOSER_WT_RANDOM_H */
