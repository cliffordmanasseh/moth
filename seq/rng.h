#ifndef SEQ_RNG_H
#define SEQ_RNG_H

/* Counter-based randomness.
 *
 * There is no per-track RNG stream.  Every random decision is a pure function
 * of its address:
 *
 *     k = seq_rng_key(seed, track, step, cycle)     once per track step
 *     r = seq_rng_draw(k, purpose, slot)            one finalising round
 *
 * so adding a feature with a new purpose cannot shift the numbers another
 * feature draws, latching is just a different `cycle` term, and the PC and
 * the board agree bit for bit because everything here is integer.  Cold
 * paths that have no key use seq_hash(), which is the same two stages in one
 * call.
 *
 * Probabilities are Q0.32 integers: p_q32 = p * 2^32.  Decisions compare a
 * uint32 against that, never a float.
 */

#include <stdint.h>

/* Draw purposes.  The numbers are part of every saved fill and pattern:
 * a purpose keeps its value forever, so the values are explicit. */
typedef enum {
    SEQ_R_MOD = 17,
    /* Step-sequencer lanes (seq/stepseq.c): the playhead walk/bag, and the
     * per-step chance, note, velocity and timing draws. */
    SEQ_R_PLAYHEAD = 26,
    SEQ_R_LANE_CHANCE = 27,
    SEQ_R_LANE_NOTE = 28,
    SEQ_R_LANE_VEL = 29,
    SEQ_R_LANE_TIME = 30,
    /* Unified STEP+GEN fills (seq/gen_unified.c): the generator fill, MUTATE
     * and the patch RANDOMIZE. */
    SEQ_R_U_GEN = 31,
    SEQ_R_U_MUTATE = 33,
    SEQ_R_U_PATCH = 34
} seq_purpose_t;


uint32_t seq_rng_key(uint32_t seed, uint32_t track, uint32_t step,
                     uint32_t cycle);
uint32_t seq_rng_draw(uint32_t key, uint32_t purpose, uint32_t slot);
uint32_t seq_hash(uint32_t seed, uint32_t track, uint32_t purpose,
                  uint32_t step, uint32_t cycle, uint32_t slot);
uint32_t seq_q32(float p);
int seq_chance(uint32_t r, uint32_t p_q32);

/* Deterministic next seed, used by dice and by the demo's track seeds. */
uint32_t seq_next_seed(uint32_t seed, uint32_t n);

#endif
