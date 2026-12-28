/* Unified STEP+GEN data side: determinism, ranges, fill-to-length, locks,
 * the SEED knob, the OCT RANGE fold, no generator ratchets/glides, MUTATE,
 * bar-boundary source switch, the Conductor bus and persistence.
 *
 * Run with: make test_gen_unified
 */

#include <stdio.h>
#include <string.h>

#include "model/project.h"
#include "seq/gen_unified.h"
#include "seq/lane.h"

static int s_fail;
static int s_checks;

#define CHECK(cond, msg)                                                    \
    do {                                                                    \
        s_checks++;                                                         \
        if (!(cond)) {                                                      \
            printf("FAIL: %s (line %d)\n", (msg), __LINE__);                \
            s_fail++;                                                       \
        }                                                                   \
    } while (0)

/* The project buffers are ~8 MB each: static, as on the board. */
static proj_project_t g_a;
static proj_project_t g_b;
static proj_project_t g_c;
static uint8_t g_buf[2 * 1024 * 1024];
static seq_lane_pattern_t g_pat[2];

static int count_on(const seq_lane_pattern_t *p, int lanes, int steps)
{
    int lane, step, n = 0;

    for (lane = 0; lane < lanes; lane++)
        for (step = 0; step < steps; step++) {
            const seq_lane_step_t *c = seq_lane_cell_const(p, lane, step);

            if (c && (c->flags & SEQ_LANE_FLAG_ON)) n++;
        }
    return n;
}

static int last_on_step(const seq_lane_pattern_t *p, int lanes, int steps)
{
    int lane, step, last = -1;

    for (lane = 0; lane < lanes; lane++)
        for (step = 0; step < steps; step++) {
            const seq_lane_step_t *c = seq_lane_cell_const(p, lane, step);

            if (c && (c->flags & SEQ_LANE_FLAG_ON) && step > last) last = step;
        }
    return last;
}

static int same_grid(const seq_lane_pattern_t *a, const seq_lane_pattern_t *b,
                     int lanes, int steps)
{
    int lane, step;

    for (lane = 0; lane < lanes; lane++)
        for (step = 0; step < steps; step++) {
            const seq_lane_step_t *x = seq_lane_cell_const(a, lane, step);
            const seq_lane_step_t *y = seq_lane_cell_const(b, lane, step);

            if (!x || !y || memcmp(x, y, sizeof *x) != 0) return 0;
        }
    return 1;
}

/* Fill `pat` with one generator, `steps` long and `voices` wide. */
static int fill_gen(int source, int lanes, int steps, uint32_t seed,
                    seq_lane_pattern_t *pat, int track)
{
    seq_ugen_job_t job;

    memset(&job, 0, sizeof job);
    seq_lane_pattern_release(pat);
    memset(pat, 0, sizeof *pat);
    pat->seed = seed;
    pat->steps = (uint16_t)steps;
    pat->zoom = SEQ_LANE_ZOOM_16;
    pat->playhead = SEQ_PH_FWD;
    pat->pages = 1;
    pat->page_base = -1;
    seq_ugen_defaults(&job.st);
    job.st.source = (uint8_t)source;
    job.st.voices = (uint8_t)lanes;
    job.st.seed = seed;
    seq_ugen_default_algo(source, job.st.algo);
    job.pat = pat;
    job.track = track;
    return seq_ugen_fill_job(&job);
}

static void test_determinism_and_span(void)
{
    int src, lane, step;

    for (src = 1; src < SEQ_UGEN_COUNT; src++) {
        int bytes_a, bytes_b, n;

        (void)bytes_b;

        bytes_a = fill_gen(src, 3, 40, 421u, &g_pat[0], 0);
        bytes_b = fill_gen(src, 3, 40, 421u, &g_pat[1], 0);
        CHECK(bytes_a > 0, "fill writes notes");
        CHECK(bytes_a == bytes_b, "same seed and params fill the same count");
        CHECK(same_grid(&g_pat[0], &g_pat[1], 3, 40),
              "same seed and params are bit-identical");
        n = count_on(&g_pat[0], 3, 40);
        CHECK(n > 0, "generator wrote at least one note");
        CHECK(last_on_step(&g_pat[0], 3, 40) >= 24,
              "fill reaches the last page (0..Steps-1, not 0..15)");
        for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
            for (step = 0; step < SEQ_LANE_MAX_STEPS; step++) {
                const seq_lane_step_t *c =
                    seq_lane_cell_const(&g_pat[0], lane, step);

                if (!c || !(c->flags & SEQ_LANE_FLAG_ON)) continue;
                CHECK(step < 40, "no note past Steps");
                CHECK(lane < 3, "no note above Voices");
                CHECK(c->note >= SEQ_LANE_NOTE_MIN &&
                          c->note <= SEQ_LANE_NOTE_MAX,
                      "note inside C1..C6");
                CHECK(c->velocity >= 1 && c->velocity <= 127,
                      "velocity in range");
                CHECK(c->length >= 10 && c->length <= 200,
                      "length in range");
                CHECK(c->ratchet >= 1 && c->ratchet <= 8,
                      "ratchet in range");
                CHECK(c->glide <= 100, "glide in range");
            }
        }
        /* A different seed must (in general) differ. */
        fill_gen(src, 3, 40, 907u, &g_pat[1], 0);
        CHECK(!same_grid(&g_pat[0], &g_pat[1], 3, 40),
              "a different seed fills differently");
    }
}

static void test_ranges(void)
{
    int src, i;
    proj_project_t *p = &g_a;

    proj_init(p);
    for (src = 1; src < SEQ_UGEN_COUNT; src++) {
        seq_ugen_state_t *st = &p->track[0].ugen;

        (void)seq_ugen_set_source(p, 0, 0, src, 1);
        CHECK(seq_ugen_source(p, 0) == src, "source getter");
        CHECK(seq_ugen_armed(p, 0) == SEQ_UGEN_NO_ARM, "no arm after a switch");
        CHECK(seq_ugen_state(p, 0) == &p->track[0].ugen, "state accessor");
        for (i = 0; i < SEQ_UGEN_PARAMS; i++) {
            const seq_ugen_param_t *pi = seq_ugen_param(src, i);
            float v;

            CHECK(pi != NULL, "every generator has 7 descriptors");
            if (!pi) continue;
            v = seq_ugen_set_param(p, 0, i, pi->min - 1000.0f);
            CHECK(v == pi->min, "algo clamps to min");
            v = seq_ugen_set_param(p, 0, i, pi->max + 1000.0f);
            CHECK(v == pi->max, "algo clamps to max");
            if (pi->type == SEQ_UGEN_ENUM)
                CHECK(pi->nnames >= 2 && pi->max == (float)(pi->nnames - 1),
                      "enum max matches its name table");
        }
        CHECK(seq_ugen_set_param(p, 0, 7, 255.0f) == 1.0f &&
                  p->track[0].ugen.scale == SEQ_UGEN_SCALE_CHROMATIC,
              "SCALE knob sets CHROM");
        CHECK(seq_ugen_set_param(p, 0, 7, 0.0f) == 0.0f &&
                  p->track[0].ugen.scale == SEQ_UGEN_SCALE_LOCK,
              "SCALE knob sets LOCK");
        CHECK(seq_ugen_set_param(p, 0, 8, 0.0f) == 1.0f, "voices floor");
        CHECK(seq_ugen_set_param(p, 0, 8, 99.0f) == 8.0f, "voices ceiling");
        CHECK(seq_ugen_set_param(p, 0, 9, -5.0f) == 0.0f, "seed floor");
        CHECK(seq_ugen_set_param(p, 0, 9, 5000.0f) ==
                  (float)SEQ_UGEN_SEED_MAX, "seed ceiling");
        CHECK(seq_ugen_set_param(p, 0, 9, 421.0f) == 421.0f,
              "seed takes a 0..999 value");
        CHECK(seq_ugen_set_param(p, 0, 10, 0.0f) ==
                  (float)SEQ_UGEN_OCT_MIN, "oct range floor");
        CHECK(seq_ugen_set_param(p, 0, 10, 9.0f) ==
                  (float)SEQ_UGEN_OCT_MAX, "oct range ceiling");
        CHECK(seq_ugen_common(SEQ_UGEN_P_SEED) != NULL &&
                  seq_ugen_common(SEQ_UGEN_P_OCT) != NULL,
              "SEED and OCT RANGE are the two new common knobs");
        seq_ugen_sanitise(st);
        CHECK(st->oct_range >= SEQ_UGEN_OCT_MIN &&
                  st->oct_range <= SEQ_UGEN_OCT_MAX,
              "sanitise keeps OCT RANGE in 1..4");
        CHECK(st->seed <= SEQ_UGEN_SEED_MAX, "sanitise keeps the seed 0..999");
    }
}

static void test_steps_and_locks(void)
{
    proj_project_t *p = &g_a;
    seq_lane_pattern_t *pat = &p->track[0].pattern[0].lanes;
    seq_ugen_state_t *st = &p->track[0].ugen;
    int granted, i;

    proj_init(p);
    (void)seq_ugen_set_source(p, 0, 0, 7, 1);      /* EUCLID */
    granted = seq_ugen_set_steps(p, 0, 0, 48);
    CHECK(granted == 48, "Steps grows to 48");
    CHECK(pat->steps == 48, "pattern steps stored");
    CHECK(pat->pages == 3, "48 steps hold three 16-step pages");
    CHECK(pat->grant != 0u, "pool granted a page run");
    CHECK(count_on(pat, st->voices, pat->steps) > 0, "fill after resize");
    CHECK(seq_ugen_set_steps(p, 0, 0, SEQ_LANE_MAX_STEPS) ==
              SEQ_LANE_MAX_STEPS,
          "Steps reaches the 256 cap");
    CHECK(seq_ugen_set_steps(p, 0, 0, 9999) == SEQ_LANE_MAX_STEPS,
          "Steps clamps to 256");

    /* USER_LOCK: find an ON cell, lock it, then hammer every action. */
    {
        int lane = -1, step = -1, l, s;
        seq_lane_step_t before;

        for (l = 0; l < st->voices && lane < 0; l++)
            for (s = 0; s < pat->steps; s++) {
                const seq_lane_step_t *c = seq_lane_cell_const(pat, l, s);

                if (c && (c->flags & SEQ_LANE_FLAG_ON)) {
                    lane = l;
                    step = s;
                    break;
                }
            }
        CHECK(lane >= 0, "found a cell to lock");
        seq_ugen_set_lock(p, 0, 0, lane, step, 1);
        before = *seq_lane_cell_const(pat, lane, step);
        CHECK(seq_ugen_get_lock(p, 0, 0, lane, step) == 1, "lock set");
        /* Every action that restamps: SEED turns, MUTATE, RANDOMIZE. */
        for (i = 0; i < 3; i++)
            (void)seq_ugen_set_param(p, 0, SEQ_UGEN_P_SEED + 7,
                                     (float)(421 + i));
        (void)seq_ugen_mutate(p, 0, 0);
        (void)seq_ugen_randomize(p, 0, 0);
        {
            const seq_lane_step_t *after =
                seq_lane_cell_const(pat, lane, step);

            CHECK(after != NULL, "locked cell still addressable");
            if (after) {
                CHECK((after->flags & SEQ_LANE_FLAG_ON) ==
                          (before.flags & SEQ_LANE_FLAG_ON),
                      "locked ON flag survives a SEED turn/mutate/randomize");
                CHECK(after->note == before.note &&
                          after->velocity == before.velocity &&
                          after->length == before.length,
                      "locked note/velocity/length survive every pass");
                CHECK(after->flags & SEQ_LANE_FLAG_LOCKED,
                      "locked flag itself survives");
            }
        }
    }
    seq_lane_pattern_release(pat);
}

static void test_mutate_fraction(void)
{
    proj_project_t *p = &g_a;
    seq_lane_pattern_t *pat = &p->track[0].pattern[0].lanes;
    int total, changed = 0, lane, step, r;

    proj_init(p);
    (void)seq_ugen_set_source(p, 0, 0, 1, 1);
    (void)seq_ugen_set_param(p, 0, 8, 4.0f);        /* Voices = 4 */
    CHECK(seq_ugen_set_steps(p, 0, 0, 64) == 64, "64 steps for mutate");
    total = 64 * 4;
    /* A byte-exact snapshot of ON, note and velocity. */
    {
        uint8_t snap[SEQ_LANE_MAX_STEPS * SEQ_LANE_COUNT * 3];

        for (lane = 0; lane < 4; lane++)
            for (step = 0; step < 64; step++) {
                const seq_lane_step_t *c =
                    seq_lane_cell_const(pat, lane, step);
                int i = (lane * SEQ_LANE_MAX_STEPS + step) * 3;

                snap[i] = c ? (uint8_t)((c->flags & SEQ_LANE_FLAG_ON) ? 1 : 0)
                            : 0;
                snap[i + 1] = c ? c->note : 0;
                snap[i + 2] = c ? c->velocity : 0;
            }
        r = seq_ugen_mutate(p, 0, 0);
        for (lane = 0; lane < 4; lane++)
            for (step = 0; step < 64; step++) {
                const seq_lane_step_t *c =
                    seq_lane_cell_const(pat, lane, step);
                int i = (lane * SEQ_LANE_MAX_STEPS + step) * 3;

                if (!c) continue;
                if ((uint8_t)((c->flags & SEQ_LANE_FLAG_ON) ? 1 : 0) !=
                        snap[i] ||
                    c->note != snap[i + 1] || c->velocity != snap[i + 2])
                    changed++;
            }
        CHECK(r == changed, "MUTATE reports the cells it changed");
        CHECK(changed >= (total * 18) / 100 && changed <= (total * 20) / 100,
              "MUTATE perturbs 18..20 % of the unlocked steps");
    }
    seq_lane_pattern_release(pat);
}

static void test_bar_switch(void)
{
    proj_project_t *p = &g_a;

    proj_init(p);
    CHECK(seq_ugen_set_source(p, 0, 0, 9, 0) == 0,
          "arming while stopped queues the source");
    CHECK(p->track[0].ugen.armed == 9, "armed source stored");
    CHECK(seq_ugen_armed(p, 0) == 9, "armed getter");
    CHECK(p->track[0].ugen.source == 0, "source unchanged while armed");
    CHECK(seq_ugen_tick(p, 0, 0, 1, 3, 0) == 0,
          "no switch mid-bar");
    CHECK(seq_ugen_tick(p, 0, 0, 1, 16, 0) == 1,
          "switch on a bar boundary (play_col % 16 == 0)");
    CHECK(p->track[0].ugen.source == 9, "armed source became active");
    CHECK(p->track[0].ugen.armed == SEQ_UGEN_NO_ARM, "arm cleared");
    CHECK(count_on(&p->track[0].pattern[0].lanes, 3,
                   p->track[0].pattern[0].lanes.steps) > 0,
          "switch filled the grid");

    (void)seq_ugen_set_source(p, 0, 0, 3, 0);
    CHECK(seq_ugen_tick(p, 0, 0, 1, 7, 1) == 1,
          "switch on a loop wrap");
    CHECK(p->track[0].ugen.source == 3, "wrap switch took effect");

    CHECK(seq_ugen_set_source(p, 0, 0, 12, 1) == 1,
          "immediate switch while stopped");
    CHECK(p->track[0].ugen.source == 12, "immediate switch active");
    CHECK(p->track[0].ugen.armed == SEQ_UGEN_NO_ARM,
          "immediate switch clears an arm");
    seq_lane_pattern_release(&p->track[0].pattern[0].lanes);
}

static void test_conductor_bus(void)
{
    proj_project_t *p = &g_a;
    int s, found = 0;

    proj_init(p);
    seq_ugen_bus_clear();
    (void)seq_ugen_set_source(p, 0, 0, 5, 1);       /* CONDUCTOR */
    CHECK(seq_ugen_set_param(p, 0, 6, 1.0f) == 1.0f,
          "Target Mask accepts group 0");
    (void)seq_ugen_set_param(p, 0, 1, 4.0f);        /* 4 bars */
    CHECK(seq_ugen_set_steps(p, 0, 0, 64) == 64, "conductor gets 64 steps");
    for (s = 0; s < 64; s++) {
        if (seq_ugen_bus_energy(0, (uint32_t)s) > 0.0f) found++;
    }
    CHECK(found > 0, "conductor published energy to its group");
    CHECK(seq_ugen_bus_energy(1, 0) == 0.0f,
          "a track outside the mask hears nothing");
    {
        float curve[64];

        CHECK(seq_ugen_bus_curve(0, curve, 64) == 64,
              "bus curve has the fill's length");
        CHECK(curve[0] >= 0.0f && curve[0] <= 1.0f,
              "bus curve is normalised");
    }
    /* #F reaches every group. */
    (void)seq_ugen_set_param(p, 0, 6, 15.0f);
    CHECK(seq_ugen_bus_energy(2, 4) >= 0.0f, "mask #F publishes everywhere");
    seq_ugen_bus_clear();
    CHECK(seq_ugen_bus_energy(0, 0) == 0.0f, "bus clear drops the curve");
    seq_lane_pattern_release(&p->track[0].pattern[0].lanes);
}

static void test_persistence(void)
{
    proj_project_t *p = &g_a;
    proj_project_t *q = &g_b;
    seq_ugen_state_t *st = &p->track[3].ugen;
    int n, lane, step;

    proj_init(p);
    p->tempo = 131.0f;
    p->track[3].active = 2;
    p->track[3].pattern[2].used = 1;
    (void)seq_ugen_set_source(p, 3, 2, 9, 1);       /* LIQUID */
    st->voices = 5;
    st->scale = SEQ_UGEN_SCALE_CHROMATIC;
    st->oct_range = 3;
    st->seed = 421u;
    (void)seq_ugen_set_steps(p, 3, 2, 40);
    /* Lock one cell so the lock flag round-trips too. */
    seq_ugen_set_lock(p, 3, 2, 0, 3, 1);
    CHECK(seq_ugen_set_source(p, 3, 2, 12, 0) == 0,
          "arm RANDOM source for the round trip");
    CHECK(p->track[3].ugen.armed == 12, "armed before save");

    n = proj_save(p, g_buf, sizeof g_buf);
    CHECK(n > 0, "project saves");
    proj_init(q);
    CHECK(proj_load(q, g_buf, (size_t)n) == 2, "project loads");
    CHECK(q->version == 14, "v14 project header");
    CHECK(q->tempo == 131.0f, "header round-trips");
    CHECK(q->track[3].ugen.source == 9, "source round-trips");
    CHECK(q->track[3].ugen.armed == 12, "armed source round-trips");
    CHECK(q->track[3].ugen.voices == 5 &&
              q->track[3].ugen.scale == SEQ_UGEN_SCALE_CHROMATIC &&
              q->track[3].ugen.oct_range == 3, "common knobs round-trip");
    CHECK(q->track[3].ugen.seed == 421u, "SEED knob round-trips");
    CHECK(memcmp(q->track[3].ugen.algo, st->algo,
                 sizeof st->algo) == 0, "the seven Algo values round-trip");
    CHECK(q->track[3].pattern[2].lanes.steps == 40,
          "Steps round-trips past one page");
    CHECK(q->track[3].pattern[2].lanes.pages == 3,
          "the page grant is rebuilt on load");
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
        for (step = 0; step < 40; step++) {
            const seq_lane_step_t *a =
                seq_lane_cell_const(&p->track[3].pattern[2].lanes, lane, step);
            const seq_lane_step_t *b =
                seq_lane_cell_const(&q->track[3].pattern[2].lanes, lane, step);

            CHECK(a && b && memcmp(a, b, sizeof *a) == 0,
                  "every lane cell round-trips, including page 1 and 2");
        }
    CHECK(seq_ugen_get_lock(q, 3, 2, 0, 3) == 1,
          "USER_LOCK round-trips");

    /* Sanitised load: a file with out-of-range SEED/OCT RANGE clamps on
     * load instead of being trusted. */
    st->seed = 99999u;
    st->oct_range = 0u;
    n = proj_save(p, g_buf, sizeof g_buf);
    CHECK(n > 0, "sanitised load: project saves");
    proj_init(q);
    CHECK(proj_load(q, g_buf, (size_t)n) == 2, "sanitised load: project loads");
    CHECK(q->track[3].ugen.seed == (uint32_t)SEQ_UGEN_SEED_MAX &&
              q->track[3].ugen.oct_range == SEQ_UGEN_OCT_MIN,
          "sanitised load: SEED and OCT RANGE are clamped");

    seq_lane_pattern_release(&p->track[3].pattern[2].lanes);
    proj_lane_pool_release_all(q);
    proj_init(q);
}

static void test_seed_knob(void)
{
    proj_project_t *p = &g_a;
    int src;

    for (src = 1; src < SEQ_UGEN_COUNT; src++) {
        seq_ugen_state_t *st = &p->track[0].ugen;
        seq_lane_pattern_t snap;
        seq_lane_pattern_t *real = &p->track[0].pattern[0].lanes;
        int lane, step;

        proj_init(p);
        (void)seq_ugen_set_source(p, 0, 0, src, 1);
        (void)seq_ugen_set_steps(p, 0, 0, 16);
        memset(&snap, 0, sizeof snap);
        snap.steps = 16;
        snap.pages = 1;
        snap.page_base = -1;
        (void)seq_ugen_set_param(p, 0, SEQ_UGEN_P_SEED + 7, 421.0f);
        CHECK(st->seed == 421u, "SEED knob stores the value");
        for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
            for (step = 0; step < 16; step++) {
                const seq_lane_step_t *c = seq_lane_cell_const(real, lane, step);
                seq_lane_step_t *d = seq_lane_cell(&snap, lane, step);

                if (c && d) *d = *c;
            }
        /* Same seed again: byte-identical restamp. */
        (void)seq_ugen_set_param(p, 0, SEQ_UGEN_P_SEED + 7, 421.0f);
        CHECK(same_grid(real, &snap, 3, 16),
              "SEED: the same seed restamps bit-identically");
        /* A different seed restamps differently. */
        (void)seq_ugen_set_param(p, 0, SEQ_UGEN_P_SEED + 7, 907.0f);
        CHECK(st->seed == 907u, "SEED: a new value is stored");
        CHECK(!same_grid(real, &snap, 3, 16),
              "SEED: a different seed restamps differently");
        /* Seed 0 is a real value, not "derive from elsewhere". */
        (void)seq_ugen_set_param(p, 0, SEQ_UGEN_P_SEED + 7, 0.0f);
        CHECK(st->seed == 0u, "SEED 0 is a real seed value");
        CHECK(!same_grid(real, &snap, 3, 16),
              "SEED: 0 is not the old value's grid");
        seq_lane_pattern_release(real);
    }
}

static void test_oct_range(void)
{
    static const int roots[3] = { 0, 5, 11 };    /* project root pitch classes */
    static const int octs[4] = { 1, 2, 3, 4 };
    static const uint32_t seeds[3] = { 0u, 137u, 421u };
    int src, ri, oi, si;

    /* The fold itself: octave-wise, never a clip. */
    CHECK(seq_ugen_fold_note(48, 1, 47) == 59, "fold: one below root -> B3");
    CHECK(seq_ugen_fold_note(48, 1, 36) == 48, "fold: an octave below -> root");
    CHECK(seq_ugen_fold_note(48, 1, 61) == 49, "fold: one above -> C#3");
    CHECK(seq_ugen_fold_note(48, 1, 60) == 60, "fold: the top stays");
    CHECK(seq_ugen_fold_note(48, 1, 84) == 60, "fold: C6 -> the window top");
    CHECK(seq_ugen_fold_note(48, 2, 84) == 72, "fold: C6 -> 2 OCT top");
    CHECK(seq_ugen_fold_note(48, 4, 24) == 48, "fold: C1 -> the root");

    for (src = 1; src < SEQ_UGEN_COUNT; src++) {
        for (ri = 0; ri < 3; ri++) {
            for (oi = 0; oi < 4; oi++) {
                for (si = 0; si < 3; si++) {
                    seq_ugen_job_t job;
                    seq_lane_pattern_t *pat = &g_pat[0];
                    /* The fill's root is the project root in octave 3. */
                    int lo = SEQ_UGEN_ROOT_BASE + roots[ri];
                    int hi = lo + octs[oi] * 12;
                    int lane, step, bad = 0;

                    if (hi > SEQ_LANE_NOTE_MAX) hi = SEQ_LANE_NOTE_MAX;
                    memset(&job, 0, sizeof job);
                    seq_lane_pattern_release(pat);
                    memset(pat, 0, sizeof *pat);
                    pat->steps = 32;
                    pat->zoom = SEQ_LANE_ZOOM_16;
                    pat->pages = 1;
                    pat->page_base = -1;
                    seq_ugen_defaults(&job.st);
                    job.st.source = (uint8_t)src;
                    job.st.voices = 4;
                    job.scale_root = (uint8_t)roots[ri];
                    job.st.oct_range = (uint8_t)octs[oi];
                    job.st.seed = seeds[si];
                    seq_ugen_default_algo(src, job.st.algo);
                    job.pat = pat;
                    job.track = 0;
                    CHECK(seq_ugen_fill_job(&job) >= 0, "oct: fill runs");
                    for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
                        for (step = 0; step < 32; step++) {
                            const seq_lane_step_t *c =
                                seq_lane_cell_const(pat, lane, step);

                            if (!c || !(c->flags & SEQ_LANE_FLAG_ON))
                                continue;
                            if (c->note < lo || c->note > hi) bad++;
                        }
                    CHECK(bad == 0,
                          "OCT RANGE bounds every generated pitch (all 17)");
                    seq_lane_pattern_release(pat);
                }
            }
        }
    }
}

static void test_no_ratch_or_glide(void)
{
    static const uint32_t seeds[2] = { 3u, 907u };
    int src, si, lane, step, bad = 0;

    for (src = 1; src < SEQ_UGEN_COUNT; src++) {
        for (si = 0; si < 2; si++) {
            (void)fill_gen(src, 4, 32, seeds[si], &g_pat[0], 0);
            for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
                for (step = 0; step < 32; step++) {
                    const seq_lane_step_t *c =
                        seq_lane_cell_const(&g_pat[0], lane, step);

                    if (!c || !(c->flags & SEQ_LANE_FLAG_ON)) continue;
                    if (c->ratchet != 1u || c->glide != 0u) bad++;
                }
            seq_lane_pattern_release(&g_pat[0]);
        }
    }
    CHECK(bad == 0, "generators never set a ratchet or a glide");
}

/* Every generator varies velocity from note to note (default knobs, two
 * seeds), and the same seed gives the same velocities. */
static void test_velocity_varies(void)
{
    static const uint32_t seeds[2] = { 3u, 421u };
    int src, si, lane, step;

    for (src = 1; src < SEQ_UGEN_COUNT; src++) {
        for (si = 0; si < 2; si++) {
            uint8_t seen[128];
            int distinct = 0, notes = 0;
            char msg[96];

            memset(seen, 0, sizeof seen);
            (void)fill_gen(src, 4, 32, seeds[si], &g_pat[0], 0);
            (void)fill_gen(src, 4, 32, seeds[si], &g_pat[1], 0);
            for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
                for (step = 0; step < 32; step++) {
                    const seq_lane_step_t *c =
                        seq_lane_cell_const(&g_pat[0], lane, step);

                    if (!c || !(c->flags & SEQ_LANE_FLAG_ON)) continue;
                    notes++;
                    if (!seen[c->velocity & 127u]) distinct++;
                    seen[c->velocity & 127u] = 1;
                }
            snprintf(msg, sizeof msg, "%s seed %u: %d notes, %d velocities",
                     seq_ugen_source_name(src), (unsigned)seeds[si], notes,
                     distinct);
            CHECK(notes < 2 || distinct >= 2, msg);
            CHECK(same_grid(&g_pat[0], &g_pat[1], 4, 32), msg);
            seq_lane_pattern_release(&g_pat[0]);
            seq_lane_pattern_release(&g_pat[1]);
        }
    }
}

static void test_invariants(void)
{
    static const int steps_list[4] = { 1, 16, 17, SEQ_LANE_MAX_STEPS };
    int src, li, lanes;

    seq_lane_pool_init();
    for (src = 1; src < SEQ_UGEN_COUNT; src++) {
        for (li = 0; li < 4; li++) {
            for (lanes = 1; lanes <= 8; lanes += 7) {
                int steps = steps_list[li];
                int lane, step;

                (void)fill_gen(src, lanes, steps, 42u + (uint32_t)src,
                               &g_pat[0], 0);
                CHECK(g_pat[0].steps == (uint16_t)steps,
                      "invariant fill keeps Steps");
                for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
                    for (step = 0; step < SEQ_LANE_MAX_STEPS; step++) {
                        const seq_lane_step_t *c =
                            seq_lane_cell_const(&g_pat[0], lane, step);

                        if (!c || !(c->flags & SEQ_LANE_FLAG_ON)) continue;
                        CHECK(step < steps, "invariant: inside Steps");
                        CHECK(lane < lanes, "invariant: inside Voices");
                        CHECK(c->note >= SEQ_LANE_NOTE_MIN &&
                                  c->note <= SEQ_LANE_NOTE_MAX,
                              "invariant: playable note");
                        CHECK(c->note >= 48 && c->note <= 72,
                              "invariant: inside the default 2 OCT window");
                        CHECK(c->velocity >= 1 && c->velocity <= 127,
                              "invariant: velocity");
                        CHECK(c->length >= 10 && c->length <= 200,
                              "invariant: length");
                        CHECK(c->ratchet == 1 && c->glide == 0,
                              "invariant: no generator ratchet/glide");
                    }
                seq_lane_pattern_release(&g_pat[0]);
                CHECK(seq_lane_pool_used() == 0,
                      "invariant: every page released");
            }
        }
    }
}

static void test_gen_to_gen_switch_defaults(void)
{
    proj_project_t *p = &g_a;
    const seq_ugen_state_t *st;
    int i;

    proj_init(p);
    /* Immediate switch: ECA (6) -> COND (5) must reset algo to COND defaults. */
    (void)seq_ugen_set_source(p, 0, 0, 6, 1);
    (void)seq_ugen_fill(p, 0, 0);
    (void)seq_ugen_set_source(p, 0, 0, 5, 1);
    st = seq_ugen_state(p, 0);
    CHECK(st && st->source == 5, "ECA -> COND switches source");
    for (i = 0; i < SEQ_UGEN_PARAMS; i++) {
        const seq_ugen_param_t *pi = seq_ugen_param(5, i);

        CHECK(st && pi && st->algo[i] == pi->def,
              "ECA -> COND resets algo to COND defaults");
    }

    /* Armed switch on bar wrap: CALL (3) -> COND (5) must reset algo too. */
    (void)seq_ugen_set_source(p, 0, 0, 3, 1);
    (void)seq_ugen_fill(p, 0, 0);
    CHECK(seq_ugen_set_source(p, 0, 0, 5, 0) == 0, "CALL -> COND arms switch");
    CHECK(seq_ugen_tick(p, 0, 0, 1, 16u, 0) == 1, "armed COND commits on bar");
    st = seq_ugen_state(p, 0);
    CHECK(st && st->source == 5 && st->algo[1] == 1.0f &&
              st->algo[2] == 90.0f && st->algo[3] == 20.0f,
          "armed CALL -> COND resets algo to COND defaults");
    seq_lane_pattern_release(&p->track[0].pattern[0].lanes);
}

static int count_used_lanes(const proj_pattern_t *pat)
{
    int used = 0;
    for (int l = 0; l < SEQ_LANE_COUNT; l++) {
        for (int s = 0; s < (int)pat->lanes.steps; s++) {
            const seq_lane_step_t *c = seq_lane_cell_const(&pat->lanes, l, s);
            if (c && (c->flags & SEQ_LANE_FLAG_ON)) {
                used++;
                break;
            }
        }
    }
    return used;
}

static void test_call_cond_canon_voices(void)
{
    proj_project_t *p = &g_a;
    proj_pattern_t *pat;

    /* CALL (source 3): VOICES=2 -> 2 lanes, VOICES=8 -> all 8 lanes. */
    proj_init(p);
    pat = &p->track[0].pattern[0];
    (void)seq_ugen_set_source(p, 0, 0, 3, 1);
    (void)seq_ugen_set_param_p(p, 0, 0, SEQ_UGEN_P_VOICES + 7, 2.0f);
    (void)seq_ugen_fill(p, 0, 0);
    CHECK(count_used_lanes(pat) == 2, "CALL with VOICES=2 uses 2 lanes");
    (void)seq_ugen_set_param_p(p, 0, 0, SEQ_UGEN_P_VOICES + 7, 8.0f);
    (void)seq_ugen_fill(p, 0, 0);
    CHECK(count_used_lanes(pat) == 8, "CALL with VOICES=8 fills all 8 lanes");

    /* CONDUCTOR (source 5): VOICES=8 reaches all 8 lanes at peak energy. */
    proj_init(p);
    pat = &p->track[0].pattern[0];
    (void)seq_ugen_set_source(p, 0, 0, 5, 1);
    (void)seq_ugen_set_param_p(p, 0, 0, SEQ_UGEN_P_VOICES + 7, 8.0f);
    (void)seq_ugen_fill(p, 0, 0);
    CHECK(count_used_lanes(pat) >= 7, "COND with VOICES=8 fills >4 lanes (reaches peak)");

    /* CANON (source 4): VOICES=8 on 16-step pattern fills >4 lanes. */
    proj_init(p);
    pat = &p->track[0].pattern[0];
    (void)seq_ugen_set_source(p, 0, 0, 4, 1);
    (void)seq_ugen_set_param_p(p, 0, 0, SEQ_UGEN_P_VOICES + 7, 8.0f);
    (void)seq_ugen_fill(p, 0, 0);
    CHECK(count_used_lanes(pat) >= 6, "CANON with VOICES=8 fills >4 lanes on 16 steps");

    seq_lane_pattern_release(&pat->lanes);
}

static void test_physics_models_and_life_torus(void)
{
    int model, trig;

    /* seq-16: PHYSICS emits notes for all 3 models x 3 TRIG modes at default
     * GRAVITY=60 (both 16-step and 32-step patterns). */
    for (model = 0; model <= 2; model++) {
        for (trig = 0; trig <= 2; trig++) {
            seq_ugen_job_t job;
            int steps;

            for (steps = 16; steps <= 32; steps += 16) {
                memset(&job, 0, sizeof job);
                seq_lane_pattern_release(&g_pat[0]);
                memset(&g_pat[0], 0, sizeof g_pat[0]);
                g_pat[0].steps = (uint16_t)steps;
                g_pat[0].zoom = SEQ_LANE_ZOOM_16;
                g_pat[0].pages = 1;
                g_pat[0].page_base = -1;
                seq_ugen_defaults(&job.st);
                job.st.source = 15; /* PHYSICS */
                job.st.voices = 3;
                job.st.seed = 42u;
                seq_ugen_default_algo(15, job.st.algo);
                job.st.algo[0] = (float)model;
                job.st.algo[6] = (float)trig;
                job.pat = &g_pat[0];
                (void)seq_ugen_fill_job(&job);
                {
                    char msg[96];
                    int cnt = count_on(&g_pat[0], 3, steps);
                    snprintf(msg, sizeof msg,
                             "PHYSICS m=%d trig=%d steps=%d emits notes (%d)",
                             model, trig, steps, cnt);
                    CHECK(cnt > 0, msg);
                }
                seq_lane_pattern_release(&g_pat[0]);
            }
        }
    }

    /* seq-16: LIFE 3-voice TORUS must remain bit-identical after an 8-voice
     * LIFE fill dirties rows 3..7 of s_scratch.board[0..1]. */
    (void)fill_gen(8, 3, 48, 42u, &g_pat[0], 0);
    (void)fill_gen(8, 8, 48, 907u, &g_pat[1], 0);
    (void)fill_gen(8, 3, 48, 42u, &g_pat[1], 0);
    CHECK(same_grid(&g_pat[0], &g_pat[1], 3, 48),
          "LIFE 3-voice TORUS deterministic after 8-voice fill");
    seq_lane_pattern_release(&g_pat[0]);
    seq_lane_pattern_release(&g_pat[1]);
}

static void test_ants_long_and_evap(void)
{
    seq_ugen_job_t job;
    int n0, n1;

    /* seq-19: ANTS at max size (colony=8, voices=8, steps=256) stays valid
     * and deterministic. */
    memset(&job, 0, sizeof job);
    seq_lane_pattern_release(&g_pat[0]);
    memset(&g_pat[0], 0, sizeof g_pat[0]);
    g_pat[0].steps = SEQ_LANE_MAX_STEPS;
    g_pat[0].zoom = SEQ_LANE_ZOOM_16;
    g_pat[0].pages = 1;
    g_pat[0].page_base = -1;
    seq_ugen_defaults(&job.st);
    job.st.source = 1; /* ANTS */
    job.st.voices = 8;
    job.st.seed = 421u;
    seq_ugen_default_algo(1, job.st.algo);
    job.st.algo[0] = 8.0f; /* COLONY = 8 */
    job.pat = &g_pat[0];
    n0 = seq_ugen_fill_job(&job);
    CHECK(n0 > 0 && count_on(&g_pat[0], 8, SEQ_LANE_MAX_STEPS) > 0,
          "ANTS max colony/voices/steps emits notes");

    seq_lane_pattern_release(&g_pat[1]);
    memset(&g_pat[1], 0, sizeof g_pat[1]);
    g_pat[1].steps = SEQ_LANE_MAX_STEPS;
    g_pat[1].zoom = SEQ_LANE_ZOOM_16;
    g_pat[1].pages = 1;
    g_pat[1].page_base = -1;
    job.pat = &g_pat[1];
    n1 = seq_ugen_fill_job(&job);
    CHECK(n0 == n1 && same_grid(&g_pat[0], &g_pat[1], 8, SEQ_LANE_MAX_STEPS),
          "ANTS max size is deterministic");

    /* EVAP knob variation still works across colonies. */
    job.st.algo[1] = 0.0f;
    (void)seq_ugen_fill_job(&job);
    CHECK(count_on(&g_pat[1], 8, SEQ_LANE_MAX_STEPS) > 0,
          "ANTS with EVAP=0 emits notes");
    job.st.algo[1] = 100.0f;
    (void)seq_ugen_fill_job(&job);
    CHECK(count_on(&g_pat[1], 8, SEQ_LANE_MAX_STEPS) > 0,
          "ANTS with EVAP=100 emits notes");

    seq_lane_pattern_release(&g_pat[0]);
    seq_lane_pattern_release(&g_pat[1]);
}

int main(void)
{
    memset(&g_a, 0, sizeof g_a);
    memset(&g_b, 0, sizeof g_b);
    memset(&g_c, 0, sizeof g_c);
    seq_lane_pool_init();

    test_determinism_and_span();
    test_ranges();
    test_steps_and_locks();
    test_mutate_fraction();
    test_bar_switch();
    test_conductor_bus();
    test_persistence();
    test_seed_knob();
    test_oct_range();
    test_no_ratch_or_glide();
    test_velocity_varies();
    test_invariants();
    test_gen_to_gen_switch_defaults();
    test_call_cond_canon_voices();
    test_physics_models_and_life_torus();
    test_ants_long_and_evap();

    printf("unified gen: %d checks, %d failures\n", s_checks, s_fail);
    return s_fail ? 1 : 0;
}
