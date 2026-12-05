#include "model/project.h"
#include "seq/gen_unified.h"
#include "seq/harmony/scales.h"
#include "seq/rng.h"
#include "rt/fastmath.h"

#include <string.h>

#pragma GCC optimize("Os")

#if defined(__arm__)
#define SEQ_UGEN_SDRAM __attribute__((section(".project_bss"), aligned(16)))
#else
#define SEQ_UGEN_SDRAM
#endif

static uint16_t s_mut_idx[SEQ_LANE_MAX_STEPS * SEQ_LANE_COUNT] SEQ_UGEN_SDRAM;

static float clampf(float v, float lo, float hi)
{
    if (!(v == v)) return lo;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* ---- project wrappers ------------------------------------------------- */

static const seq_ugen_state_t *state_of(const struct proj_project_s *p,
                                        int track)
{
    if (!p || track < 0 || track >= PROJ_TRACKS) return NULL;
    return &p->track[track].ugen;
}

const seq_ugen_state_t *seq_ugen_state(const struct proj_project_s *p,
                                       int track)
{
    return state_of(p, track);
}

int seq_ugen_source(const struct proj_project_s *p, int track)
{
    const seq_ugen_state_t *st = state_of(p, track);

    return st ? (int)st->source : -1;
}

int seq_ugen_armed(const struct proj_project_s *p, int track)
{
    const seq_ugen_state_t *st = state_of(p, track);

    return st ? (int)st->armed : -1;
}

static seq_ugen_state_t *state_edit(struct proj_project_s *p, int track)
{
    if (!p || track < 0 || track >= PROJ_TRACKS) return NULL;
    return &p->track[track].ugen;
}

static seq_lane_pattern_t *pattern_of(struct proj_project_s *p, int track,
                                      int pattern)
{
    if (!p || track < 0 || track >= PROJ_TRACKS) return NULL;
    if (pattern < 0 || pattern >= PROJ_PATTERNS) return NULL;
    return &p->track[track].pattern[pattern].lanes;
}

static const seq_lane_pattern_t *pattern_of_const(
    const struct proj_project_s *p, int track, int pattern)
{
    if (!p || track < 0 || track >= PROJ_TRACKS) return NULL;
    if (pattern < 0 || pattern >= PROJ_PATTERNS) return NULL;
    return &p->track[track].pattern[pattern].lanes;
}

/* The project scale, or chromatic when the track's SCALE is CHROM. */
void seq_ugen_job_scale(const struct proj_project_s *p,
                        const seq_ugen_state_t *st, seq_ugen_job_t *job)
{
    if (!job) return;
    job->use_global = 1u;
    job->scale_root = (uint8_t)(p ? p->scale_root % 12u : 0u);
    job->scale_type = (uint8_t)(
        (!p || (st && st->scale == SEQ_UGEN_SCALE_CHROMATIC))
            ? seq_scale_type_find("chromatic") : (int)p->scale_type);
}

int seq_ugen_fill(struct proj_project_s *p, int track, int pattern)
{
    seq_ugen_job_t job;
    seq_ugen_state_t *st = state_edit(p, track);
    seq_lane_pattern_t *pat = pattern_of(p, track, pattern);

    if (!st || !pat) return -1;
    job.st = *st;
    job.pat = pat;
    job.track = track;
    seq_ugen_job_scale(p, st, &job);
    if (seq_ugen_fill_job(&job) < 0) return -1;
    /* The seed lives in the state; the fill never derives a new one. */
    /* Keep the pattern's Steps as the state asked for (resize clamped it to
     * the pages the pool could grant). */
    return (int)pat->steps;
}

int seq_ugen_set_steps(struct proj_project_s *p, int track, int pattern,
                       int steps)
{
    seq_lane_pattern_t *pat = pattern_of(p, track, pattern);
    seq_ugen_state_t *st = state_edit(p, track);
    int granted, lanes, s;

    if (!pat || !st) return -1;
    granted = seq_lane_pattern_resize(pat, steps);
    pat->steps = (uint16_t)granted;
    /* Default the new cells so a later page never contains stale garbage. */
    for (lanes = 0; lanes < SEQ_LANE_COUNT; lanes++)
        for (s = 0; s < granted; s++) {
            seq_lane_step_t *c = seq_lane_cell(pat, lanes, s);

            if (c && !(c->flags & SEQ_LANE_FLAG_LOCKED) &&
                !(c->flags & SEQ_LANE_FLAG_ON))
                seq_lane_defaults(c);
        }
    if (st->source != 0) (void)seq_ugen_fill(p, track, pattern);
    else pat->steps = (uint16_t)granted;
    return granted;
}

static void next_seed(seq_ugen_state_t *st)
{
    /* The SEED knob stays in 0..999.  MUTATE advances it by one so a second
     * press perturbs from a different key while a replay stays identical. */
    st->seed = (st->seed + 1u) % ((uint32_t)SEQ_UGEN_SEED_MAX + 1u);
}

static int mutate_cells(struct proj_project_s *p, int track, int pattern,
                        int *out_count)
{
    seq_ugen_state_t *st = state_edit(p, track);
    seq_lane_pattern_t *pat = pattern_of(p, track, pattern);
    seq_scale_t sc;
    uint16_t total = 0;
    int i, n, lane, step, changed = 0, base;
    uint32_t key;

    if (!st || !pat) return -1;
    if (st->source == 0) return 0;
    next_seed(st);
    key = seq_rng_key(st->seed, (uint32_t)track + 1u, 0x4D555441u, 0u);
    {
        seq_ugen_job_t js;
        int root = SEQ_UGEN_ROOT_BASE + (int)(p->scale_root % 12u);

        seq_ugen_job_scale(p, st, &js);
        seq_scale_init(&sc, 0, (int)js.scale_type);
        base = root;
    }

    for (lane = 0; lane < st->voices; lane++)
        for (step = 0; step < pat->steps; step++) {
            const seq_lane_step_t *c = seq_lane_cell_const(pat, lane, step);
            int idx;

            if (!c || (c->flags & SEQ_LANE_FLAG_LOCKED)) continue;
            if (total >= SEQ_LANE_MAX_STEPS * SEQ_LANE_COUNT) break;
            idx = lane * SEQ_LANE_MAX_STEPS + step;
            s_mut_idx[total++] = (uint16_t)idx;
        }
    if (total == 0) return 0;
    /* Exactly 19 % of the unlocked cells: within the spec's 18..20 %. */
    n = ((int)total * 19 + 50) / 100;
    if (n < 1) n = 1;
    if (n > (int)total) n = total;

    /* A Fisher-Yates shuffle of the index list from the fresh seed, so the
     * chosen set does not depend on which cells happen to be ON. */
    for (i = (int)total - 1; i > 0; i--) {
        int j = (int)(seq_rng_draw(key, SEQ_R_U_MUTATE, (uint32_t)i) %
                      (uint32_t)(i + 1));
        uint16_t t = s_mut_idx[i];

        s_mut_idx[i] = s_mut_idx[j];
        s_mut_idx[j] = t;
    }
    for (i = 0; i < n; i++) {
        int idx = s_mut_idx[i];
        int l = idx / SEQ_LANE_MAX_STEPS;
        int s = idx % SEQ_LANE_MAX_STEPS;
        seq_lane_step_t *c = seq_lane_cell(pat, l, s);
        uint32_t r = seq_rng_draw(key, SEQ_R_U_MUTATE,
                                  (uint32_t)(SEQ_LANE_MAX_STEPS + i));

        if (!c) continue;
        if ((c->flags & SEQ_LANE_FLAG_ON) && (r & 0xFFu) < 115u) {
            c->flags &= (uint8_t)~SEQ_LANE_FLAG_ON;
            changed++;
        } else {
            int deg = (int)(r % 10u) - 2;
            int note = seq_ugen_fold_note(base, st->oct_range,
                                          base + seq_scale_degree(&sc, deg));

            seq_lane_defaults(c);
            c->flags |= SEQ_LANE_FLAG_ON;
            c->note = (uint8_t)note;
            c->velocity = (uint8_t)(75 + (r >> 8) % 46u);
            c->length = 75;
            c->ratchet = 1;
            c->glide = 0;
            changed++;
        }
    }
    if (out_count) *out_count = changed;
    return changed;
}

int seq_ugen_mutate(struct proj_project_s *p, int track, int pattern)
{
    int n = 0;

    if (mutate_cells(p, track, pattern, &n) < 0) return -1;
    return n;
}

int seq_ugen_randomize(struct proj_project_s *p, int track, int pattern)
{
    seq_ugen_state_t *st = state_edit(p, track);
    uint32_t key, old_seed;
    int i, source, voices;

    if (!st) return -1;
    old_seed = st->seed;
    key = seq_rng_key(old_seed, (uint32_t)track + 1u, SEQ_R_U_PATCH, 0u);

    /* Musically bounded: any generator but never STEP, 1..6 lanes, and every
     * numeric value inside the middle 60 % of its range.  Root and Scale are
     * the player's, so they stay.  The seed is fresh, in 0..999. */
    source = 1 + (int)(seq_rng_draw(key, SEQ_R_U_PATCH, 0u) %
                       (uint32_t)(SEQ_UGEN_COUNT - 1));
    st->source = (uint8_t)source;
    st->armed = SEQ_UGEN_NO_ARM;
    voices = 1 + (int)(seq_rng_draw(key, SEQ_R_U_PATCH, 1u) % 6u);
    st->voices = (uint8_t)voices;
    st->seed = seq_rng_draw(key, SEQ_R_U_PATCH, 2u) %
               ((uint32_t)SEQ_UGEN_SEED_MAX + 1u);
    if (st->seed == old_seed)
        st->seed = (old_seed + 1u) % ((uint32_t)SEQ_UGEN_SEED_MAX + 1u);
    for (i = 0; i < SEQ_UGEN_PARAMS; i++) {
        const seq_ugen_param_t *pi = seq_ugen_param(source, i);
        uint32_t r = seq_rng_draw(key, SEQ_R_U_PATCH, (uint32_t)(8 + i));

        if (!pi) continue;
        if (pi->type == SEQ_UGEN_ENUM) {
            st->algo[i] = (float)(r % (uint32_t)(pi->nnames ? pi->nnames : 1));
        } else {
            float span = pi->max - pi->min;
            float v = pi->min + span * (0.2f + 0.6f * (float)(r & 0xFFFFu) /
                                                   65535.0f);

            st->algo[i] = clampf(v, pi->min, pi->max);
            if (pi->type == SEQ_UGEN_I8 || pi->type == SEQ_UGEN_STEPS ||
                pi->type == SEQ_UGEN_BARS || pi->type == SEQ_UGEN_OCT)
                st->algo[i] = fast_roundf(st->algo[i]);
        }
    }
    seq_ugen_sanitise(st);
    return seq_ugen_fill(p, track, pattern);
}

int seq_ugen_set_source(struct proj_project_s *p, int track, int pattern,
                        int source, int immediate)
{
    seq_ugen_state_t *st = state_edit(p, track);

    if (!st || source < 0 || source >= SEQ_UGEN_COUNT) return -1;
    if (immediate) {
        if (st->source != (uint8_t)source && source != 0)
            seq_ugen_default_algo(source, st->algo);
        st->source = (uint8_t)source;
        st->armed = SEQ_UGEN_NO_ARM;
        if (source == 0) {
            /* STEP keeps the grid exactly as the generator left it: the
             * manual board edits whatever is there. */
            seq_ugen_bus_clear();
            return 1;
        }
        /* No wipe here: the caller applies the first fill at the loop wrap
         * (or immediately when stopped), so switching never loses the grid
         * before the new source has produced its own. */
        (void)pattern;
        return 1;
    }
    if (source == st->source) {
        st->armed = SEQ_UGEN_NO_ARM;
        return 1;
    }
    st->armed = (uint8_t)source;
    return 0;
}

int seq_ugen_tick(struct proj_project_s *p, int track, int pattern,
                  int playing, uint32_t play_col, int loop_wrapped)
{
    seq_ugen_state_t *st = state_edit(p, track);
    int fire;

    if (!st) return -1;
    if (!playing) return 0;
    if (st->armed != SEQ_UGEN_NO_ARM && st->armed != st->source) {
        fire = (play_col % 16u) == 0u || loop_wrapped;
        if (!fire) return 0;
        if (st->source != st->armed && st->armed != 0)
            seq_ugen_default_algo(st->armed, st->algo);
        st->source = st->armed;
        st->armed = SEQ_UGEN_NO_ARM;
        if (st->source == 0) {
            seq_ugen_bus_clear();
            return 1;
        }
        (void)seq_ugen_fill(p, track, pattern);
        return 1;
    }
    /* A selected generator's data stays fixed across loops.  New data only
     * comes from a SEED turn / MUTATE / RANDOMIZE / another GEN knob turn. */
    return 0;
}

float seq_ugen_set_param_p(struct proj_project_s *p, int track, int pattern,
                           int id, float value)
{
    seq_ugen_state_t *st = state_edit(p, track);
    const seq_ugen_param_t *pi;
    int idx;
    float v;

    if (!st) return -1.0f;
    if (id >= 0 && id < SEQ_UGEN_PARAMS) {
        pi = seq_ugen_param(st->source, id);
        if (!pi) return -1.0f;
        v = clampf(value, pi->min, pi->max);
        if (pi->type == SEQ_UGEN_ENUM || pi->type == SEQ_UGEN_I8 ||
            pi->type == SEQ_UGEN_STEPS || pi->type == SEQ_UGEN_BARS ||
            pi->type == SEQ_UGEN_OCT)
            v = fast_roundf(v);
        st->algo[id] = v;
    } else {
        idx = id - SEQ_UGEN_PARAMS;
        pi = seq_ugen_common(idx);
        if (!pi) return -1.0f;
        v = clampf(value, pi->min, pi->max);
        switch (idx) {
        case SEQ_UGEN_P_ROOT: st->root = (uint8_t)fast_roundf(v); break;
        case SEQ_UGEN_P_SCALE:
            v = fast_roundf(v);
            st->scale = v >= 1.0f ? (uint8_t)SEQ_UGEN_SCALE_CHROMATIC
                                  : (uint8_t)SEQ_UGEN_SCALE_LOCK;
            break;
        case SEQ_UGEN_P_VOICES: st->voices = (uint8_t)fast_roundf(v); break;
        case SEQ_UGEN_P_SEED: st->seed = (uint32_t)fast_roundf(v); break;
        case SEQ_UGEN_P_OCT: st->oct_range = (uint8_t)fast_roundf(v); break;
        default: return -1.0f;
        }
    }
    seq_ugen_sanitise(st);
    if (st->source != 0) (void)seq_ugen_fill(p, track, pattern);
    return v;
}

float seq_ugen_set_param(struct proj_project_s *p, int track, int id,
                         float value)
{
    if (!p || track < 0 || track >= PROJ_TRACKS) return -1.0f;
    return seq_ugen_set_param_p(p, track, p->track[track].active, id, value);
}

void seq_ugen_set_lock(struct proj_project_s *p, int track, int pattern,
                       int lane, int step, int locked)
{
    seq_lane_pattern_t *pat = pattern_of(p, track, pattern);
    seq_lane_step_t *c;

    if (!pat) return;
    c = seq_lane_cell(pat, lane, step);
    if (!c) return;
    if (locked) c->flags |= SEQ_LANE_FLAG_LOCKED;
    else c->flags &= (uint8_t)~SEQ_LANE_FLAG_LOCKED;
}

int seq_ugen_get_lock(const struct proj_project_s *p, int track, int pattern,
                      int lane, int step)
{
    const seq_lane_pattern_t *pat = pattern_of_const(p, track, pattern);
    const seq_lane_step_t *c;

    if (!pat) return 0;
    c = seq_lane_cell_const(pat, lane, step);
    return c && (c->flags & SEQ_LANE_FLAG_LOCKED) ? 1 : 0;
}

/* ---- STEP mode helpers ------------------------------------------------ */
