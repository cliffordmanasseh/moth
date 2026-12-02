/* Block-prep pipeline: the generic runner (rt/block_prep.c) and its first
 * job, the prepared clean comb line (engine/dsp_comb2.c) that takes the
 * 32 KiB SDRAM clear out of the engine switch in the audio ISR (W-09). */
#include "block_prep.h"
#include "dsp_comb2.h"
#include "dsp_filter.h"
#include "engine.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;

static void check(int cond, const char *what)
{
    checks++;
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

/* ---------------------------------------------------------------- runner */

static uint32_t s_clock;
static uint32_t fake_clock(void) { return s_clock; }

typedef struct { uint32_t left, calls, last_budget; } fake_job_t;

static int fake_run(void *user, uint32_t budget)
{
    fake_job_t *j = user;
    uint32_t n = j->left < budget ? j->left : budget;

    j->calls++;
    j->last_budget = budget;
    j->left -= n;
    s_clock += n * 10u;
    return j->left != 0u;
}

static int fake_pending(void *user)
{
    return ((fake_job_t *)user)->left != 0u;
}

static void test_runner(void)
{
    block_prep_t bp;
    fake_job_t j = { 25u, 0u, 0u };
    int i;

    block_prep_init(&bp, fake_clock);
    check(block_prep_add(&bp, NULL, NULL, NULL, 1u) != 0, "add rejects NULL job");
    check(block_prep_add(&bp, fake_run, fake_pending, &j, 0u) != 0,
          "add rejects a zero budget");
    check(block_prep_add(&bp, fake_run, fake_pending, &j, 10u) == 0, "add job");
    for (i = 1; i < BLOCK_PREP_MAX_JOBS; i++)
        check(block_prep_add(&bp, fake_run, fake_pending, &j, 1u) == 0,
              "fill the job table");
    check(block_prep_add(&bp, fake_run, fake_pending, &j, 1u) != 0,
          "job table is bounded");

    block_prep_init(&bp, fake_clock);
    (void)block_prep_add(&bp, fake_run, fake_pending, &j, 10u);
    check(block_prep_pending(&bp) == 1, "pending while the job has work");
    check(block_prep_run(&bp) == 1 && j.left == 15u && j.last_budget == 10u,
          "one run does at most one budget of work");
    check(bp.cycles_last == 100u && bp.cycles_max == 100u && bp.runs == 1u,
          "prep time is measured per run");
    check(block_prep_run(&bp) == 1 && j.left == 5u, "second slice");
    check(block_prep_run(&bp) == 0 && j.left == 0u, "last slice finishes");
    check(bp.cycles_last == 50u && bp.cycles_max == 100u, "peak is kept");
    check(block_prep_pending(&bp) == 0, "idle after the work is done");
    check(block_prep_run(&bp) == 0 && j.calls == 3u && bp.runs == 3u,
          "an idle run calls no job and is not counted");
    block_prep_mark(&bp);
    check(bp.cycles_max == 0u, "mark resets the peak (MX)");
}

/* ------------------------------------------------------------ comb spare */

static float s_line_a[DSP_COMB2_LINE], s_line_b[DSP_COMB2_LINE];

static void fill(float *l, float v)
{
    for (uint32_t i = 0; i < DSP_COMB2_LINE; i++) l[i] = v;
}

static int all_zero(const float *l)
{
    for (uint32_t i = 0; i < DSP_COMB2_LINE; i++)
        if (l[i] != 0.0f) return 0;
    return 1;
}

static void test_spare_swap(void)
{
    dsp_comb2_t a, b;
    dsp_comb2_spare_stats_t st;
    float *old;
    int runs;

    dsp_comb2_spare_enable();
    dsp_comb2_init(&a, s_line_a, DSP_COMB2_LINE, 44100.0f);
    dsp_comb2_init(&b, s_line_b, DSP_COMB2_LINE, 44100.0f);
    check(dsp_comb2_spare_ready() && !dsp_comb2_spare_pending(),
          "enabled spare starts clean and ready");

    fill(a.line, 1.0f);
    a.dirty = 1u;
    old = a.line;
    dsp_comb2_reset(&a);
    check(a.line != old && all_zero(a.line),
          "a written reset swaps in the clean spare (no inline clear)");
    check(old[123] == 1.0f, "the written line is not cleared in the reset");
    check(!dsp_comb2_spare_ready() && dsp_comb2_spare_pending(),
          "after a hit the written line waits for the prep context");
    dsp_comb2_spare_stats(&st);
    check(st.hits == 1u && st.misses == 0u, "hit counted");

    /* Miss: a second written reset before the prep ran clears inline. */
    fill(b.line, 2.0f);
    b.dirty = 1u;
    old = b.line;
    dsp_comb2_reset(&b);
    check(b.line == old && all_zero(b.line), "miss falls back to the inline clear");
    dsp_comb2_spare_stats(&st);
    check(st.hits == 1u && st.misses == 1u, "miss counted");

    /* A never-written line is still left alone (W-09) and is no miss. */
    b.line[7] = 3.0f;
    dsp_comb2_reset(&b);
    check(b.line[7] == 3.0f, "clean reset does not touch the line");
    dsp_comb2_spare_stats(&st);
    check(st.misses == 1u, "clean reset is not a miss");

    /* The prep context clears the spare in bounded slices. */
    runs = 0;
    while (dsp_comb2_spare_service(512u)) {
        runs++;
        check(!dsp_comb2_spare_ready(), "not ready until the last slice");
        if (runs > 64) break;
    }
    runs++;
    check(runs == (int)(DSP_COMB2_LINE / 512u), "16 slices of 512 samples");
    check(dsp_comb2_spare_ready() && !dsp_comb2_spare_pending(),
          "spare published as ready");
    check(all_zero(s_line_a), "spare cleared (the line a gave up)");
    check(dsp_comb2_spare_service(512u) == 0, "idle service does nothing");

    /* Next written reset is a hit again and gets the line just cleared. */
    fill(b.line, 4.0f);
    b.dirty = 1u;
    dsp_comb2_reset(&b);
    check(b.line == s_line_a && all_zero(b.line),
          "the recycled line comes back clean");
    dsp_comb2_spare_stats(&st);
    check(st.hits == 2u, "second hit");

    /* Only DSP_COMB2_LINE-sized lines take part. */
    {
        static float small[1024];
        dsp_comb2_t c;

        while (dsp_comb2_spare_service(DSP_COMB2_LINE)) {}
        dsp_comb2_init(&c, small, 1024u, 44100.0f);
        small[5] = 1.0f;
        c.dirty = 1u;
        dsp_comb2_reset(&c);
        check(c.line == small && small[5] == 0.0f,
              "a smaller line clears inline");
    }
    dsp_comb2_spare_disable();
}

/* ------------------------------------------- engine switch, bit-exact */

#define SW_BLOCK 32u
#define SW_BLOCKS 120
static engine_t s_e;
static float s_out[2][2][SW_BLOCKS * SW_BLOCK];

/* Render a comb-heavy track, switch its engine mid-note, keep rendering.
 * The spare variant runs the prep slice between blocks, as PendSV does. */
static void run_switch(int spare, float *outl, float *outr, uint32_t *hits)
{
    engine_config_t cfg;
    int t = 0, b;
    int wt = engine_type_find("wavetable");
    int fm = engine_type_find("fm");

    engine_config_defaults(&cfg);
    cfg.sample_rate = 44100.0f;
    (void)engine_init(&s_e, &cfg);
    if (spare) dsp_comb2_spare_enable();
    else dsp_comb2_spare_disable();
    engine_set_type(&s_e, t, wt);
    engine_filter_param(&s_e, t, DSP_FILTER_COMB_MIX, 100.0f);
    engine_filter_param(&s_e, t, DSP_FILTER_DECAY, 90.0f);
    engine_flush_params(&s_e);
    (void)engine_note_on(&s_e, t, 48, 1.0f);
    for (b = 0; b < SW_BLOCKS; b++) {
        if (b == 40) {
            engine_set_type(&s_e, t, fm);
            (void)engine_note_on(&s_e, t, 55, 1.0f);
        }
        if (b == 80) {          /* switch back: a second written reset */
            engine_set_type(&s_e, t, wt);
            (void)engine_note_on(&s_e, t, 60, 1.0f);
        }
        engine_render_raw(&s_e, outl + b * SW_BLOCK, outr + b * SW_BLOCK,
                          SW_BLOCK);
        if (spare) (void)dsp_comb2_spare_service(512u);
    }
    if (hits) {
        dsp_comb2_spare_stats_t st;

        dsp_comb2_spare_stats(&st);
        *hits = st.hits;
    }
    dsp_comb2_spare_disable();
}

static void test_switch_bit_exact(void)
{
    uint32_t hits = 0u;
    size_t n = SW_BLOCKS * SW_BLOCK;
    float e = 0.0f;
    size_t i;

    check(engine_type_find("wavetable") >= 0 && engine_type_find("fm") >= 0,
          "engines present");
    run_switch(0, s_out[0][0], s_out[0][1], NULL);
    run_switch(1, s_out[1][0], s_out[1][1], &hits);
    for (i = 0; i < n; i++) e += fabsf(s_out[0][0][i]);
    check(e > 1.0f, "the reference render is not silent");
    check(hits == 2u, "both written switches used the prepared spare");
    check(memcmp(s_out[0], s_out[1], sizeof s_out[0]) == 0,
          "prepared-spare switch is bit-identical to the inline clear");
}

int main(void)
{
    test_runner();
    test_spare_swap();
    test_switch_bit_exact();
    printf("test_block_prep: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
