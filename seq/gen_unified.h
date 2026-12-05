#ifndef SEQ_GEN_UNIFIED_H
#define SEQ_GEN_UNIFIED_H

/* Unified STEP + 17-generator engine.
 *
 * Every track stores a source (0 = STEP/MANUAL, 1..17 = a generator, in the
 * spec's carousel order) and, for a generator, the spec's 7 algorithm knobs
 * plus the five common knobs (Root, Scale, Voices, Seed, Oct Range).
 * A generator fills the track's 8-lane step grid directly, 0..Steps-1 across
 * lanes 0..Voices-1, skipping USER_LOCKed cells.  The Seed knob IS the fill
 * seed, and every generator's pitch output is folded into the Oct Range
 * window around the Root by the shared stamping path.
 *
 * This module is the data/generator side: it owns the parameter matrix, the
 * deterministic fill, MUTATE / RANDOMIZE / UNLOCK, the step-mode quick fill
 * and the Conductor's shared energy bus.  The UI drives it through
 * the functions below; the board/UI state is not in here.
 *
 * Persistence: the state lives in proj_track_t (P2UG chunk, project version
 * 6) and the grid lives in proj_pattern_t.lanes (16-step pages, P2LP/P2PD
 * chunks).  seq_ugen_sanitise() is the load-time range check.
 *
 * Determinism: every fill, mutate and randomise is a pure function of the
 * state's seed (the SEED knob value), the track index and the algorithm
 * values, all through seq/rng.h.  The same seed and the same state always
 * produce the same grid.
 *
 * Not the audio path: fills run in the control context (they touch a whole
 * pattern).  No malloc, no I/O, no locks.
 */

#include <stdint.h>

#include "lane.h"

#define SEQ_UGEN_COUNT 18           /* 0 STEP + 17 generators             */
#define SEQ_UGEN_PARAMS 7           /* Algo 1..7                          */
#define SEQ_UGEN_COMMON 5           /* Root, Scale, Voices, Seed, Oct     */
#define SEQ_UGEN_MAX_STEPS SEQ_LANE_MAX_STEPS
#define SEQ_UGEN_NO_ARM 0xFFu

/* The SEED knob: 0..999, one detent per value.  Every fill's RNG key is a
 * pure function of this value, the track and the algorithm values. */
#define SEQ_UGEN_SEED_MAX 999

/* The OCT RANGE knob: 1..4 octaves above the Root.  Every generated pitch is
 * folded (octave-wise, never clipped) into [root, root + range * 12]. */
#define SEQ_UGEN_OCT_MIN 1
#define SEQ_UGEN_OCT_MAX 4
#define SEQ_UGEN_ROOT_MIN SEQ_LANE_NOTE_MIN
#define SEQ_UGEN_ROOT_MAX 60

/* The 10 scales the GEN page offers, chosen from the 44 in
 * seq/harmony/scales.c.  seq_ugen_scale_type() maps to the scale table. */
#define SEQ_UGEN_SCALE_COUNT 10

typedef enum {
    SEQ_UGEN_I8 = 0,        /* integer, min..max                        */
    SEQ_UGEN_PCT,           /* 0..100 %, formatted with a %             */
    SEQ_UGEN_ENUM,          /* 0..nnames-1, formatted with a name       */
    SEQ_UGEN_SEMI,          /* semitones (signed)                       */
    SEQ_UGEN_STEPS,         /* steps                                    */
    SEQ_UGEN_BARS,          /* bars                                     */
    SEQ_UGEN_OCT            /* octaves (signed)                         */
} seq_ugen_ptype_t;

typedef struct {
    const char *name;       /* full label, e.g. "EVAP RATE"             */
    const char *short_name; /* 4-character knob label, e.g. "EVAP"      */
    uint8_t type;           /* seq_ugen_ptype_t                         */
    float min;
    float max;
    float def;
    const char *const *names; /* enum labels, NULL for numbers          */
    uint8_t nnames;
} seq_ugen_param_t;

typedef struct seq_ugen_gen {
    const char *key;        /* "ants" (stable id, tests, saving)        */
    const char *name;       /* "ANTS"                                   */
    const char *tag;        /* "TRAIL"                                  */
    const char *desc;
    seq_ugen_param_t param[SEQ_UGEN_PARAMS];
    /* Filled by gen_unified.c; opaque to the UI. */
    int (*fill)(void *f);
    void (*reserved)(void);
} seq_ugen_gen_t;

/* The persisted per-track generator state (proj_track_t.ugen). */
typedef struct {
    uint8_t source;         /* 0 STEP, 1..17 generator                   */
    uint8_t armed;          /* SEQ_UGEN_NO_ARM or a queued source        */
    uint8_t voices;         /* 1..8 lanes                                */
    uint8_t root;           /* legacy per-track root (fills now take the
                             * project root, see seq_ugen_job_t)          */
    uint8_t scale;          /* SEQ_UGEN_SCALE_LOCK / _CHROMATIC          */
    uint8_t oct_range;      /* 1..4 octaves above the root               */
    uint8_t pad;            /* bit 0: a source has been chosen           */
    uint8_t len_var;        /* 0..100 % note length randomization        */
    uint32_t seed;          /* 0..SEQ_UGEN_SEED_MAX (the SEED knob)      */
    float algo[SEQ_UGEN_PARAMS];
} seq_ugen_state_t;

/* ---- descriptors ------------------------------------------------------- */

int seq_ugen_source_count(void);            /* 18 */
/* NULL for an out-of-range source. */
const seq_ugen_gen_t *seq_ugen_gen(int source);
const char *seq_ugen_source_name(int source);   /* "STEP", "ANTS", ...   */

/* The 7 per-generator knobs (idx 0..6).  source 0 has Algo 1..7 = "n/a". */
const seq_ugen_param_t *seq_ugen_param(int source, int idx);
const seq_ugen_param_t *seq_ugen_common(int id);

/* Scale index 0..9 -> the seq/harmony/scales.c type id, and back (a type
 * that is not one of the ten maps to major). */
int seq_ugen_scale_type(int index);
int seq_ugen_scale_index_for_type(int scale_type);
const char *seq_ugen_scale_name(int index);

/* ---- state ------------------------------------------------------------- */

void seq_ugen_defaults(seq_ugen_state_t *st);
/* Clamp source, armed, voices, root, scale, oct range, seed and every algo
 * value to range. */
void seq_ugen_sanitise(seq_ugen_state_t *st);
/* A default algo set for a generator (the spec's defaults). */
void seq_ugen_default_algo(int source, float out[SEQ_UGEN_PARAMS]);

/* The Oct Range fold: move `note` by whole octaves until it lies inside
 * [root, root + range * 12] (upper bound capped at the playable C6).  This is
 * a musical fold, not a clip, so a pitch below the root comes back as the
 * same scale step an octave up.  Deterministic, no state. */
int seq_ugen_fold_note(int root, int oct_range, int note);

/* ---- one fill (pattern + state, no project) --------------------------- */

typedef struct {
    seq_ugen_state_t st;
    seq_lane_pattern_t *pat;
    int track;              /* 0..15, selects the bus group / RNG key     */
    /* The project scale, resolved by the caller (seq/ never reads the
     * project).  use_global = 0 keeps the legacy st.root / st.scale index. */
    uint8_t use_global;
    uint8_t scale_root;     /* 0..11                                      */
    uint8_t scale_type;     /* seq/harmony scale type (chromatic if CHROM) */
} seq_ugen_job_t;

/* One global scale (SETTINGS ROOT/SCALE); each track only chooses to lock
 * its notes to it or to play chromatic.  Stored in seq_ugen_state_t.scale:
 * every older per-track scale index loads as LOCK. */
#define SEQ_UGEN_SCALE_LOCK      0u
#define SEQ_UGEN_SCALE_CHROMATIC 0xFFu
/* The register the project root sits in for generator fills (C3). */
#define SEQ_UGEN_ROOT_BASE       48

/* Fill 0..Steps-1 across 0..Voices-1, skipping USER_LOCK cells.  Grows the
 * pattern's pages as needed.  Returns the number of cells written, or -1. */
int seq_ugen_fill_job(seq_ugen_job_t *job);

/* ---- project/track API (what the UI calls) ---------------------------- */

struct proj_project_s;

/* Common ids for seq_ugen_set_param. */
#define SEQ_UGEN_P_ROOT   0
#define SEQ_UGEN_P_SCALE  1
#define SEQ_UGEN_P_VOICES 2
#define SEQ_UGEN_P_SEED   3
#define SEQ_UGEN_P_OCT    4

/* The track's persisted state (source, armed, voices, root, scale, seed,
 * algo).  Read-only for the UI; NULL on a bad track. */
const seq_ugen_state_t *seq_ugen_state(const struct proj_project_s *p,
                                       int track);
/* The active source (0..17) and the armed source (SEQ_UGEN_NO_ARM when
 * none).  -1 on a bad track. */
int seq_ugen_source(const struct proj_project_s *p, int track);
/* Resolve the project scale into a fill job (model/gen_unified.c). */
void seq_ugen_job_scale(const struct proj_project_s *p,
                        const seq_ugen_state_t *st, seq_ugen_job_t *job);
int seq_ugen_armed(const struct proj_project_s *p, int track);

/* Set one knob: id 0..6 = Algo 1..7, id 7..11 = common (7 + the constant
 * above).  Clamps to the declared range and refills the track's active
 * pattern (a GEN knob turn regenerates).  A SEED turn restamps
 * every unlocked cell deterministically from the new seed.  Returns the
 * clamped value, or -1.0f on bad arguments.  The _p forms take the pattern
 * the page is showing. */
float seq_ugen_set_param(struct proj_project_s *p, int track, int id,
                         float value);
float seq_ugen_set_param_p(struct proj_project_s *p, int track, int pattern,
                           int id, float value);

/* Commit a source now (immediate = stopped or Shift+click) or arm it for the
 * next bar boundary.  Immediate switches and fills; arming only stores it.
 * Returns 1 on a switch, 0 on a queued arm, -1 on bad arguments. */
int seq_ugen_set_source(struct proj_project_s *p, int track, int pattern,
                        int source, int immediate);
/* Bar-boundary handoff: when armed and (play_col % 16 == 0 or the playhead
 * wrapped), switch and fill.  Call once per transport tick from the UI.
 * Returns 1 when the switch happened, 0 otherwise. */
int seq_ugen_tick(struct proj_project_s *p, int track, int pattern,
                  int playing, uint32_t play_col, int loop_wrapped);

/* The three hardware/GEN actions.  seq_ugen_fill / randomize / clear_locks
 * return Steps on success, mutate returns the number of cells it changed;
 * all return -1 on bad arguments.  FILL has no reseed path: the SEED knob is
 * the seed. */
int seq_ugen_fill(struct proj_project_s *p, int track, int pattern);
int seq_ugen_mutate(struct proj_project_s *p, int track, int pattern);
int seq_ugen_randomize(struct proj_project_s *p, int track, int pattern);

/* Steps knob range 1..256: resizes the page grant and refills.  Returns the
 * granted step count. */
int seq_ugen_set_steps(struct proj_project_s *p, int track, int pattern,
                       int steps);

/* USER_LOCK access for the pad tap / parameter lock in GEN mode. */
void seq_ugen_set_lock(struct proj_project_s *p, int track, int pattern,
                       int lane, int step, int locked);
int seq_ugen_get_lock(const struct proj_project_s *p, int track, int pattern,
                      int lane, int step);

/* ---- the Conductor's shared energy bus -------------------------------- */

/* Tracks listen in groups: mask bit b of a Conductor's Target Mask covers
 * every track with (track & 3) == b; #F = all four groups.  A listener never
 * reads another track's grid, only this bus. */
#define SEQ_UGEN_BUS_GROUPS 4

/* The curve the most recent Conductor fill published for `group`, or 0 when
 * none.  Out of range returns 0. */
float seq_ugen_bus_energy(int track, uint32_t step);
/* Copy a group's curve (normalised 0..1).  Returns the number of steps. */
int seq_ugen_bus_curve(int group, float *out, int cap);
/* Forget every published curve (project load / source change to STEP). */
void seq_ugen_bus_clear(void);

#endif /* SEQ_GEN_UNIFIED_H */
