#include "gen_unified.h"

#include <string.h>

#pragma GCC optimize("Os")

#include "gen/ufill.h"
#include "types.h"
#include "rt/fastmath.h"

/* Unified STEP+GEN data side: the 18-source registry, the per-track state,
 * the deterministic fill, the GEN actions and the Conductor's bus.
 *
 * Determinism: the fill RNG key is a pure function of (the SEED knob, track,
 * source), so the same state always gives the same grid.  MUTATE and
 * RANDOMIZE pick a new SEED knob value first, which is what makes a second
 * press different while a replay stays bit-identical.
 */

#if defined(__arm__)
#define SEQ_UGEN_SDRAM __attribute__((section(".project_bss"), aligned(16)))
#else
#define SEQ_UGEN_SDRAM
#endif

/* One fill's field scratch (Ants, Life, Liquid). */
static seq_ufill_scratch_t s_scratch SEQ_UGEN_SDRAM;

/* The Conductor bus, one curve per target group. */
typedef struct {
    float curve[SEQ_UGEN_BUS_GROUPS][SEQ_LANE_MAX_STEPS];
    uint16_t len[SEQ_UGEN_BUS_GROUPS];
    uint8_t valid;              /* bit g: group g has a curve              */
} seq_ugen_bus_t;

static seq_ugen_bus_t s_bus SEQ_UGEN_SDRAM;

/* The 10 scales, as seq/harmony/scales.c type ids (see the report):
 * major, natural minor, dorian, phrygian, lydian, mixolydian, harmonic
 * minor, pentatonic major, pentatonic minor, blues minor. */
static const uint8_t s_scale_type[SEQ_UGEN_SCALE_COUNT] = {
    0, 1, 4, 5, 6, 7, 2, 9, 10, 11
};

static const char *const s_scale_names[SEQ_UGEN_SCALE_COUNT] = {
    "MAJOR", "MINOR", "DORIAN", "PHRYG", "LYDIAN", "MIXO",
    "HARM MIN", "PENTA MAJ", "PENTA MIN", "BLUES"
};

static const seq_ugen_param_t s_root_param = {
    "ROOT", "ROOT", SEQ_UGEN_SEMI, 24.0f, 60.0f, 48.0f, NULL, 0
};
/* Per-track SCALE: lock to the project scale (SETTINGS) or chromatic. */
static const char *const s_scale_lock_names[2] = { "LOCK", "CHROM" };
static const seq_ugen_param_t s_scale_param = {
    "SCALE", "SCAL", SEQ_UGEN_ENUM, 0.0f, 1.0f, 0.0f, s_scale_lock_names, 2
};
static const seq_ugen_param_t s_voices_param = {
    "VOICES", "VOIC", SEQ_UGEN_I8, 1.0f, 8.0f, 3.0f, NULL, 0
};
static const seq_ugen_param_t s_seed_param = {
    "SEED", "SEED", SEQ_UGEN_I8, 0.0f, (float)SEQ_UGEN_SEED_MAX, 1.0f, NULL, 0
};
static const seq_ugen_param_t s_oct_param = {
    "OCT RANGE", "OCT", SEQ_UGEN_I8, (float)SEQ_UGEN_OCT_MIN,
    (float)SEQ_UGEN_OCT_MAX, 2.0f, NULL, 0
};

/* STEP (source 0): the Algo row is not used; the descriptors keep the UI's
 * 7-knob row well-defined. */
static const seq_ugen_param_t s_no_param = {
    "N/A", "--", SEQ_UGEN_I8, 0.0f, 0.0f, 0.0f, NULL, 0
};

static const seq_ugen_gen_t s_step_gen = {
    "step", "STEP", "MANUAL", "8-lane poly step sequencer",
    { s_no_param, s_no_param, s_no_param, s_no_param, s_no_param, s_no_param,
      s_no_param },
    NULL, NULL
};

/* The spec's carousel order (source 1..17). */
static const seq_ugen_gen_t *const s_gen[SEQ_UGEN_COUNT] = {
    &s_step_gen,
    &seq_ugen_ants,
    &seq_ugen_arp,
    &seq_ugen_call,
    &seq_ugen_canon,
    &seq_ugen_conductor,
    &seq_ugen_eca,
    &seq_ugen_euclid,
    &seq_ugen_life,
    &seq_ugen_liquid,
    &seq_ugen_logistic,
    &seq_ugen_lsys,
    &seq_ugen_markov,
    &seq_ugen_mathseq,
    &seq_ugen_pattern,
    &seq_ugen_physics,
    &seq_ugen_shift,
    &seq_ugen_stepgen
};

static int clamp_i(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static float clampf(float v, float lo, float hi)
{
    if (!(v == v)) return lo;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

int seq_ugen_source_count(void)
{
    return SEQ_UGEN_COUNT;
}

const seq_ugen_gen_t *seq_ugen_gen(int source)
{
    if (source < 0 || source >= SEQ_UGEN_COUNT) return NULL;
    return s_gen[source];
}

const char *seq_ugen_source_name(int source)
{
    const seq_ugen_gen_t *g = seq_ugen_gen(source);

    return g ? g->name : "?";
}

const seq_ugen_param_t *seq_ugen_param(int source, int idx)
{
    const seq_ugen_gen_t *g = seq_ugen_gen(source);

    if (!g || idx < 0 || idx >= SEQ_UGEN_PARAMS) return NULL;
    return &g->param[idx];
}

const seq_ugen_param_t *seq_ugen_common(int id)
{
    switch (id) {
    case 0: return &s_root_param;
    case 1: return &s_scale_param;
    case 2: return &s_voices_param;
    case 3: return &s_seed_param;
    case 4: return &s_oct_param;
    default: return NULL;
    }
}

int seq_ugen_scale_type(int index)
{
    if (index < 0 || index >= SEQ_UGEN_SCALE_COUNT) return 0;
    return s_scale_type[index];
}

int seq_ugen_scale_index_for_type(int scale_type)
{
    int i;

    for (i = 0; i < SEQ_UGEN_SCALE_COUNT; i++)
        if (s_scale_type[i] == scale_type) return i;
    return 0;
}

const char *seq_ugen_scale_name(int index)
{
    if (index < 0 || index >= SEQ_UGEN_SCALE_COUNT) index = 0;
    return s_scale_names[index];
}

void seq_ugen_default_algo(int source, float out[SEQ_UGEN_PARAMS])
{
    int i;

    for (i = 0; i < SEQ_UGEN_PARAMS; i++) {
        const seq_ugen_param_t *pi = seq_ugen_param(source, i);

        out[i] = pi ? pi->def : 0.0f;
    }
}

void seq_ugen_defaults(seq_ugen_state_t *st)
{
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->source = 0;
    st->armed = SEQ_UGEN_NO_ARM;
    st->voices = 3;
    st->root = 48;              /* C3 */
    st->scale = 0;              /* major */
    st->oct_range = 2;
    st->seed = 1u;
    /* STEP has no algorithm; the first generator engaged fills these in. */
    seq_ugen_default_algo(st->source, st->algo);
}

void seq_ugen_sanitise(seq_ugen_state_t *st)
{
    int i;

    if (!st) return;
    if (st->source >= SEQ_UGEN_COUNT) st->source = 0;
    if (st->armed != SEQ_UGEN_NO_ARM && st->armed >= SEQ_UGEN_COUNT)
        st->armed = SEQ_UGEN_NO_ARM;
    /* Drop an arm that is already the active source. */
    if (st->armed == st->source) st->armed = SEQ_UGEN_NO_ARM;
    st->voices = (uint8_t)clamp_i(st->voices, 1, SEQ_LANE_COUNT);
    st->root = (uint8_t)clamp_i(st->root, SEQ_UGEN_ROOT_MIN,
                                SEQ_UGEN_ROOT_MAX);
    st->scale = st->scale == SEQ_UGEN_SCALE_CHROMATIC
        ? (uint8_t)SEQ_UGEN_SCALE_CHROMATIC : (uint8_t)SEQ_UGEN_SCALE_LOCK;
    st->oct_range = (uint8_t)clamp_i(st->oct_range, SEQ_UGEN_OCT_MIN,
                                     SEQ_UGEN_OCT_MAX);
    if (st->len_var > 100u) st->len_var = 100u;
    for (i = 0; i < SEQ_UGEN_PARAMS; i++) {
        const seq_ugen_param_t *pi = seq_ugen_param(st->source, i);

        if (!pi || st->source == 0u) {
            /* The Algo row belongs to a generator; STEP keeps whatever was
             * there (zero after a fresh project) untouched. */
            if (!(st->algo[i] == st->algo[i])) st->algo[i] = 0.0f;
            continue;
        }
        st->algo[i] = clampf(st->algo[i], pi->min, pi->max);
        if (pi->type == SEQ_UGEN_ENUM || pi->type == SEQ_UGEN_I8 ||
            pi->type == SEQ_UGEN_STEPS || pi->type == SEQ_UGEN_BARS ||
            pi->type == SEQ_UGEN_OCT)
            st->algo[i] = fast_roundf(st->algo[i]);
    }
    if (st->seed > SEQ_UGEN_SEED_MAX) st->seed = SEQ_UGEN_SEED_MAX;
}

int seq_ugen_fold_note(int root, int oct_range, int note)
{
    int lo, hi;

    lo = clamp_i(root, SEQ_UGEN_ROOT_MIN, SEQ_UGEN_ROOT_MAX);
    if (oct_range < SEQ_UGEN_OCT_MIN) oct_range = SEQ_UGEN_OCT_MIN;
    if (oct_range > SEQ_UGEN_OCT_MAX) oct_range = SEQ_UGEN_OCT_MAX;
    hi = lo + oct_range * 12;
    if (hi > SEQ_LANE_NOTE_MAX) hi = SEQ_LANE_NOTE_MAX;
    note = clamp_i(note, SEQ_LANE_NOTE_MIN, SEQ_LANE_NOTE_MAX);
    while (note < lo) note += 12;
    while (note > hi) note -= 12;
    return clamp_i(note, SEQ_LANE_NOTE_MIN, SEQ_LANE_NOTE_MAX);
}

/* ---- fill ------------------------------------------------------------- */

void seq_ugen_bus_clear(void)
{
    memset(&s_bus, 0, sizeof s_bus);
}

void seq_ugen_bus_publish(int mask, const float *curve, int len)
{
    int g, i;

    if (!curve || len <= 0) {
        seq_ugen_bus_clear();
        return;
    }
    if (len > SEQ_LANE_MAX_STEPS) len = SEQ_LANE_MAX_STEPS;
    for (g = 0; g < SEQ_UGEN_BUS_GROUPS; g++) {
        if (!(mask & (1 << g))) {
            /* A new curve replaces the old one, group by group. */
            s_bus.len[g] = 0;
            s_bus.valid &= (uint8_t)~(1u << g);
            continue;
        }
        for (i = 0; i < len; i++)
            s_bus.curve[g][i] = clampf(curve[i], 0.0f, 1.0f);
        s_bus.len[g] = (uint16_t)len;
        s_bus.valid |= (uint8_t)(1u << g);
    }
}

float seq_ugen_bus_energy(int track, uint32_t step)
{
    int g = track & (SEQ_UGEN_BUS_GROUPS - 1);

    if (!(s_bus.valid & (uint8_t)(1u << g)) || s_bus.len[g] == 0) return 0.0f;
    return s_bus.curve[g][step % s_bus.len[g]];
}

int seq_ugen_bus_curve(int group, float *out, int cap)
{
    int i, n;

    if (!out || cap <= 0 || group < 0 || group >= SEQ_UGEN_BUS_GROUPS)
        return 0;
    if (!(s_bus.valid & (uint8_t)(1u << group))) return 0;
    n = s_bus.len[group];
    if (n > cap) n = cap;
    for (i = 0; i < n; i++) out[i] = s_bus.curve[group][i];
    return n;
}

/* Fill the job's grid from its state.  Public through the job wrapper so the
 * tests can run a generator without a whole project. */
int seq_ugen_fill_job(seq_ugen_job_t *job)
{
    seq_ufill_t f;
    const seq_ugen_gen_t *gen;
    int lane, step, written = 0;
    uint32_t seed;
    int legacy_scale;

    if (!job || !job->pat) return -1;
    /* A legacy job (no project scale) still names one of the 10 scales. */
    legacy_scale = clamp_i(job->st.scale, 0, SEQ_UGEN_SCALE_COUNT - 1);
    seq_ugen_sanitise(&job->st);
    if (job->st.source == 0 || job->st.source >= SEQ_UGEN_COUNT) return 0;
    gen = seq_ugen_gen(job->st.source);
    if (!gen || !gen->fill) return 0;

    seed = job->st.seed;                /* 0..SEQ_UGEN_SEED_MAX, 0 is real */
    job->st.seed = seed;

    /* Make sure the pattern can hold Steps, then clear every unlocked cell
     * in the generated span.  Lanes above Voices are cleared too: the
     * generator owns the grid while it is engaged. */
    seq_lane_pattern_resize(job->pat, job->pat->steps);
    job->st.voices = (uint8_t)clamp_i(job->st.voices, 1, SEQ_LANE_COUNT);

    memset(&f, 0, sizeof f);
    f.pat = job->pat;
    f.st = &job->st;
    f.track = clamp_i(job->track, 0, SEQ_MAX_TRACKS - 1);
    f.lanes = job->st.voices;
    f.steps = job->pat->steps;
    f.root = job->st.root;
    f.scale = job->st.scale;
    f.oct_range = job->st.oct_range;
    f.key = seq_rng_key(seed, (uint32_t)f.track + 1u,
                        (uint32_t)job->st.source, 0u);
    f.algo = job->st.algo;
    f.scratch = &s_scratch;
    if (job->use_global) {
        f.root = SEQ_UGEN_ROOT_BASE + (int)(job->scale_root % 12u);
        seq_scale_init(&f.scale_s, 0, (int)job->scale_type);
    } else {
        seq_scale_init(&f.scale_s, 0, seq_ugen_scale_type(legacy_scale));
    }
    if (job->st.source != 5) {          /* everybody but Conductor listens */
        int g = f.track & (SEQ_UGEN_BUS_GROUPS - 1);

        if ((s_bus.valid & (uint8_t)(1u << g)) && s_bus.len[g]) {
            f.energy = s_bus.curve[g];
            f.energy_len = s_bus.len[g];
        }
    }

    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        int granted = job->pat->pages * SEQ_LANE_STEPS;

        if (granted > SEQ_LANE_MAX_STEPS) granted = SEQ_LANE_MAX_STEPS;
        for (step = 0; step < granted; step++) {
            seq_lane_step_t *c = seq_lane_cell(job->pat, lane, step);

            if (!c || (c->flags & SEQ_LANE_FLAG_LOCKED)) continue;
            seq_lane_defaults(c);
        }
    }

    written = gen->fill(&f);
    if (job->st.len_var > 0u) {
        int lv = (int)job->st.len_var;

        for (lane = 0; lane < f.lanes && lane < SEQ_LANE_COUNT; lane++) {
            for (step = 0; step < f.steps && step < SEQ_LANE_MAX_STEPS; step++) {
                seq_lane_step_t *c = seq_lane_cell(job->pat, lane, step);
                uint32_t r;
                int base, delta, nl;

                if (!c || !(c->flags & SEQ_LANE_FLAG_ON) ||
                    (c->flags & SEQ_LANE_FLAG_LOCKED))
                    continue;
                r = seq_rng_draw(f.key, SEQ_R_U_GEN,
                                 (uint32_t)(lane * SEQ_LANE_MAX_STEPS + step + 4096));
                base = (int)c->length;
                delta = ((int)(r % 201u) - 100) * base * lv / 10000;
                nl = clamp_i(base + delta, 10, 200);
                c->length = (uint8_t)nl;
            }
        }
    }
    return written;
}

