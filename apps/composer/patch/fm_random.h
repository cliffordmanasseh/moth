#ifndef COMPOSER_FM_RANDOM_H
#define COMPOSER_FM_RANDOM_H

/* FM patch randomizer: the FM ENVELOPE page's K14 (RANDOM).  A small,
 * seeded, UI-layer RNG (xorshift32) turns one step into one complete new
 * FM patch: algorithm, harmonic ratios for operators 2..4, modulator
 * levels, light feedback and musical operator-amp envelopes, with a rare
 * short pitch blip on one modulator or the global pitch.  Pure maths on
 * the seed and the current state: no engine call, no allocation, no
 * rand(), and the same seed with the same step count gives the same
 * patch, on the PC and on the board (the determinism rule).
 *
 * The caller (ui_sound.c) writes the patch through the normal
 * parameter-change path, so the sound, the FM core page, saved projects
 * and the X/Y macro all follow, and it applies the envelope parts
 * through the FM envelope extension (fm.h).
 */

#include <stdint.h>

typedef struct {
    int algorithm;         /* 0..15                                     */
    float ratio[3];        /* new ratios of operators 2..4             */
    float level[4];        /* resulting operator levels: modulators are
                            * random, carriers keep their current level
                            * (guard: the first carrier is lifted to 0.7
                            * when no carrier is audible)              */
    float feedback;        /* 0..0.3, mostly exactly 0                 */
    float adsr[4][4];      /* OP1..OP4 amp attack/decay/sustain/release */
    float atk_snap[4];     /* 0..1, weight near the middle             */
    float rel_snap[4];     /* 0..1, weight near the middle             */
    int pitch_target;      /* -1 = leave pitch envelopes alone, else
                            * 0..2 = OP2..OP4 PITCH, 3 = GLOBAL PITCH.
                            * OP1 PITCH is never touched (the fundamental
                            * carrier keeps its sustained pitch).       */
    float pitch_adsr[4];   /* the blip: attack ~1 ms, short decay, S 0  */
} fm_rand_patch_t;

/* Draw one complete patch.  *seed advances (xorshift32); the algorithm is
 * one of the sixteen (and, through fm_xy.h, its carrier mask drives the
 * level rules); cur_level[] are the current operator levels (the
 * carriers keep them).  When prev is not NULL the draw repeats (at most
 * four times, then one field is forced) until the patch differs from
 * it, so the same patch never comes up twice in a row. */
void fm_random_patch(uint32_t *seed,
                     const float cur_level[4],
                     const fm_rand_patch_t *prev, fm_rand_patch_t *out);

#endif /* COMPOSER_FM_RANDOM_H */
