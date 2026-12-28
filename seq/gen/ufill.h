#ifndef SEQ_GEN_UFILL_H
#define SEQ_GEN_UFILL_H

/* Internal interface between the unified generator driver
 * (seq/gen_unified.h) and the 17 fill implementations.
 *
 * A generator does not run per step: it is called once when the grid is
 * filled (a source switch, a SEED/OCT RANGE/parameter change, a Steps change
 * or MUTATE) and writes whole cells into the 8-lane grid, 0..Steps-1 across
 * lanes 0..Voices-1.  Locked cells are skipped by the driver, so a fill never
 * has to look at SEQ_LANE_FLAG_LOCKED.
 *
 * Determinism: every random draw goes through u_rand(), which is
 * seq_rng_draw() on a key derived from (SEED knob, track, source).
 * The order of draws is fixed per generator.  Integer maths only for every
 * decision; float only for the continuous shapes (all single precision).
 * No allocation, no I/O, no locks.
 */

#include <stdint.h>

#include "lane.h"
#include "rng.h"
#include "gen_unified.h"
#include "harmony/scales.h"

/* Scratch space for the agent/field generators.  One static instance in the
 * unified driver (SDRAM): fills are serialised in the control context. */
typedef struct {
    float trail[SEQ_LANE_MAX_STEPS * SEQ_LANE_COUNT];   /* 8 KiB */
    uint8_t mark[SEQ_LANE_MAX_STEPS * SEQ_LANE_COUNT];  /* 2 KiB */
    uint8_t board[2][SEQ_LANE_COUNT * SEQ_LANE_STEPS];  /* 512 B */
    int16_t mel[SEQ_LANE_MAX_STEPS];                    /* 512 B */
} seq_ufill_scratch_t;

typedef struct {
    seq_lane_pattern_t *pat;
    const seq_ugen_state_t *st;
    int track;
    int lanes;                  /* Voices, 1..8                          */
    int steps;                  /* Steps, 1..256                         */
    int root;                   /* MIDI note of degree 0, 24..60         */
    int scale;                  /* unified scale index 0..9              */
    int oct_range;              /* 1..4 octaves above the root           */
    seq_scale_t scale_s;        /* the resolved scale, root 0            */
    uint32_t key;               /* RNG key for this fill                 */
    const float *algo;          /* the 7 algorithm values                */
    const float *energy;        /* conductor bus curve, NULL = none      */
    int energy_len;             /* curve length in steps                 */
    seq_ufill_scratch_t *scratch;
} seq_ufill_t;

/* A generator's fill entry point.  Returns the number of cells stamped. */
typedef int (*seq_ugen_fill_fn)(seq_ufill_t *f);

/* ---- helpers every generator shares ------------------------------------ */

/* One draw, addressed by (purpose, slot), so adding a draw cannot shift the
 * numbers another slot gets. */
uint32_t u_rand(seq_ufill_t *f, int purpose, int slot);

/* Parameter helpers for algo index `i`. */
int u_pct(seq_ufill_t *f, int i);
float u_val(seq_ufill_t *f, int i);
/* True with probability `prob` (0..100 %), drawn at (purpose, slot). */
int u_chance(seq_ufill_t *f, int prob, int purpose, int slot);
/* Algo index `i` rounded / clamped to [lo, hi]. */
int u_val_i(seq_ufill_t *f, int i, int lo, int hi);

/* A scale degree to a MIDI note: degree 0 is the root, negative degrees go
 * below, and the result is folded into the Oct Range window around the root
 * (seq_ugen_fold_note) so every generator obeys it without knowing it. */
int u_note(seq_ufill_t *f, int degree);
/* Write one cell.  Silently drops lane >= Voices, step >= Steps and locked
 * cells.  `note` is a MIDI note; `vel` 1..127; `len` percent 10..200.  The
 * note is folded into the common Oct Range window.  Generators never set a
 * ratchet or a glide: those are manual STEP-board settings. */
int u_put(seq_ufill_t *f, int lane, int step, int note, int vel, int len);
/* u_put() with a scale degree instead of a note. */
int u_put_deg(seq_ufill_t *f, int lane, int step, int degree, int vel,
              int len);
/* The conductor bus value at a step (0..1, 1 when no bus is bound). */
float u_energy(const seq_ufill_t *f, int step);

/* ---- the 17 generators ------------------------------------------------ */

/* Compact initializers for the 7-knob matrix.  UP = a numeric knob (its
 * `type` says how it is formatted), UPE = an enum with a name table. */
#define UP(n, s, t, lo, hi, d) \
    { n, s, NULL, (int16_t)(lo), (int16_t)(hi), (int16_t)(d), (uint8_t)(t), 0 }
#define UPE(n, s, names, d) \
    { n, s, names, 0, \
      (int16_t)(sizeof(names) / sizeof((names)[0]) - 1), (int16_t)(d), \
      SEQ_UGEN_ENUM, (uint8_t)(sizeof(names) / sizeof((names)[0])) }

/* Publish a normalised 0..1 curve to the Conductor bus.  `mask` is the four
 * group bits (Target Mask).  Called by the Conductor fill. */
void seq_ugen_bus_publish(int mask, const float *curve, int len);

extern const seq_ugen_gen_t seq_ugen_ants;
extern const seq_ugen_gen_t seq_ugen_arp;
extern const seq_ugen_gen_t seq_ugen_call;
extern const seq_ugen_gen_t seq_ugen_canon;
extern const seq_ugen_gen_t seq_ugen_conductor;
extern const seq_ugen_gen_t seq_ugen_eca;
extern const seq_ugen_gen_t seq_ugen_euclid;
extern const seq_ugen_gen_t seq_ugen_life;
extern const seq_ugen_gen_t seq_ugen_liquid;
extern const seq_ugen_gen_t seq_ugen_logistic;
extern const seq_ugen_gen_t seq_ugen_lsys;
extern const seq_ugen_gen_t seq_ugen_markov;
extern const seq_ugen_gen_t seq_ugen_mathseq;
extern const seq_ugen_gen_t seq_ugen_pattern;
extern const seq_ugen_gen_t seq_ugen_physics;
extern const seq_ugen_gen_t seq_ugen_shift;
extern const seq_ugen_gen_t seq_ugen_stepgen;

#endif /* SEQ_GEN_UFILL_H */
