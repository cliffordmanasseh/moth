#ifndef COMPOSER_SMP_RANDOM_H
#define COMPOSER_SMP_RANDOM_H

/* Sampling SHAPE & ENV randomizer (the RAND knob).
 *
 * The knob's travel is an integer step S in 0..100 and the patch is a PURE
 * FUNCTION of S plus the (deterministic) rack shape: a seeded PRNG picks a
 * loaded tape, a slice, tune, start/end, reverse, loop, eco, both envelope
 * shapes and the velocity depths.  Turning back to a step reproduces that
 * step exactly on the PC and on the board -- no rand(), no carried state.
 * S = 0 is "leave the patch alone" and is handled by the caller.
 *
 * The patch stays audible: the amp envelope's sustain never falls below
 * 0.45 and the level is untouched, so every step is a playable sound.
 */

#include <stdint.h>

typedef struct {
    int slot;               /* loaded rack slot 0..count-1               */
    int slice;              /* 0 = off, 1..16                            */
    float tune;             /* -7..+7 semitones                         */
    float fine;             /* -20..+20 cents                           */
    float start;            /* 0..0.35                                  */
    float end;              /* 0.65..1                                  */
    int reverse;            /* 0/1                                      */
    int loop_mode;          /* 0 OFF, 1 FWD                             */
    int eco;                /* 0/1                                      */
    float amp_attack;
    float amp_decay;
    float amp_sustain;      /* >= 0.45                                  */
    float amp_release;
    float amp_hold;
    int pitch_on;           /* 0 = leave the pitch target neutral        */
    float pitch_attack;
    float pitch_decay;
    float pitch_sustain;
    float pitch_release;
    float vel_amp;          /* 0.25..0.85                                */
    float vel_start;        /* 0..0.45                                  */
} smp_rand_patch_t;

/* Draw the patch for step S (1..100).  `slot_slices[i]` is the slice count
 * of loaded slot i (0/1 = no slices); `count` is the dense rack size.  Pure:
 * the same inputs always give the same patch. */
void smp_random_patch(int step, const uint8_t *slot_slices, int count,
                      smp_rand_patch_t *out);

#endif /* COMPOSER_SMP_RANDOM_H */
