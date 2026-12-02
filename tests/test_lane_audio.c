/* Regression: the STEP/GEN lane grid must reach the engine.
 *
 * The lane player (step_play over seq/stepseq) is the only note source: a
 * pattern whose data lives only in proj_pattern_t.lanes must sound, with all
 * eight lanes, glide, ratchet pitch/slope, vibrato and the step actions.
 *
 * The harness follows the application's callback order: lookahead pump with
 * the lane tick hook, audio drain through seq_out, engine render, master FX.
 * It fails on a silent lane-only pattern, on a silent generator pattern, on
 * a non-finite sample, and on any non-determinism between two identical
 * runs.
 */

#include "engine.h"
#include "seq.h"
#include "lookahead.h"
#include "out.h"
#include "step_play.h"
#include "step_lane.h"
#include "model/project.h"
#include "seq/gen_unified.h"
#include "engine/engines/sample.h"
#include "fx/fx.h"
#include "fx/fx_global.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define BLK 32
#define BLOCKS 900

static engine_t s_engine;
static seq_la_t s_la;
static seq_out_state_t s_out;
static step_play_t s_play;
static fx_t s_fx;
static int s_ons, s_offs, s_bad;

static void drain_apply(void *user, const seq_event_t *ev)
{
    engine_t *e = user;

    if (!ev) return;
    if (ev->flags & SEQ_EVF_ON) s_ons++;
    else if (ev->flags & SEQ_EVF_OFF) s_offs++;
    seq_apply_event_state(e, ev, &s_out);
}

static void lane_tick(void *user, seq_la_t *la, uint32_t block, uint32_t tick)
{
    (void)user;
    step_play_run(&s_play, la, proj_get(), block, tick);
}

static void setup(proj_project_t *p)
{
    seq_config_t sc;
    engine_config_t ec;

    proj_init(p);
    seq_config_defaults(&sc);
    sc.sample_rate = 44100.0f;
    sc.bpm = 120.0f;
    sc.track_count = 16;
    if (seq_la_init(&s_la, &sc) != 0) {
        printf("lane-audio: seq_la_init failed\n");
        return;
    }
    engine_config_defaults(&ec);
    ec.max_voices = 32;
    ec.voice_budget = 2857u;
    if (engine_init(&s_engine, &ec) != 0) {
        printf("lane-audio: engine_init failed\n");
        return;
    }
    engine_flush_params(&s_engine);
    seq_out_state_init(&s_out);
    step_play_init(&s_play);
    seq_la_set_tick_hook(&s_la, lane_tick, NULL);
    fx_init(&s_fx);
    fx_global_init();
    s_ons = s_offs = s_bad = 0;
}

static void render(int blocks, uint32_t *hash, float *peak)
{
    float l[BLK], r[BLK];

    *peak = 0.0f;
    *hash = 2166136261u;
    for (int b = 0; b < blocks; b++) {
        uint32_t block = (uint32_t)b;

        seq_la_audio_block(&s_la, block);
        fx_global_audio_sync(&s_fx);
        (void)seq_la_pump_max(&s_la, SEQ_LA_BLOCKS, 8);
        (void)seq_la_drain_cb(&s_la, block, drain_apply, &s_engine, 256,
                              NULL);
        engine_render_raw(&s_engine, l, r, BLK);
        fx_master_process(&s_fx, l, r, BLK);
        for (int i = 0; i < BLK; i++) {
            float a = fabsf(l[i]), c = fabsf(r[i]);

            if (!isfinite(l[i]) || !isfinite(r[i])) s_bad = 1;
            if (a > *peak) *peak = a;
            if (c > *peak) *peak = c;
            {
                union { float f; uint32_t u; } v;
                v.f = l[i];
                *hash = (*hash ^ v.u) * 16777619u;
            }
        }
    }
}

static void lane_cell(proj_pattern_t *pat, int lane, int step, int note,
                      int vel, int len, int glide, int vibrato, int action)
{
    seq_lane_step_t *c = seq_lane_cell(&pat->lanes, lane, step);

    if (!c) return;
    memset(c, 0, sizeof *c);
    c->flags = SEQ_LANE_FLAG_ON;
    c->note = (uint8_t)note;
    c->velocity = (uint8_t)vel;
    c->length = (uint8_t)len;
    c->chance = 100;
    c->ratchet = 1;
    c->glide = (uint8_t)glide;
    c->vibrato = (uint8_t)vibrato;
    c->action = (uint8_t)action;
}

static int test_lane_only(void)
{
    proj_project_t *p = proj_get();
    proj_pattern_t *pat;
    uint32_t h1 = 0, h2 = 0;
    float peak = 0.0f;
    float peak2 = 0.0f;
    int ons;

    setup(p);
    pat = &p->track[0].pattern[0];
    /* Data only in the lane model. */
    lane_cell(pat, 0, 0, 48, 100, 50, 0, 0, SEQ_LANE_ACT_PLAY);
    lane_cell(pat, 1, 1, 55, 90, 50, 0, 0, SEQ_LANE_ACT_PLAY);
    lane_cell(pat, 2, 2, 60, 80, 50, 25, 30, SEQ_LANE_ACT_PLAY);
    pat->lanes.steps = 4;
    pat->lanes.zoom = SEQ_LANE_ZOOM_16;
    pat->used = 1;
    seq_start(&s_la.seq);
    (void)seq_la_reset(&s_la, 0);
    step_play_start(&s_play, &s_la, p, seq_la_audio_block_now(&s_la));
    render(BLOCKS, &h1, &peak);
    ons = s_ons;
    s_ons = s_offs = 0;

    /* Identical seed and input must give the identical PCM. */
    setup(p);
    pat = &p->track[0].pattern[0];
    lane_cell(pat, 0, 0, 48, 100, 50, 0, 0, SEQ_LANE_ACT_PLAY);
    lane_cell(pat, 1, 1, 55, 90, 50, 0, 0, SEQ_LANE_ACT_PLAY);
    lane_cell(pat, 2, 2, 60, 80, 50, 25, 30, SEQ_LANE_ACT_PLAY);
    pat->lanes.steps = 4;
    pat->lanes.zoom = SEQ_LANE_ZOOM_16;
    seq_start(&s_la.seq);
    (void)seq_la_reset(&s_la, 0);
    step_play_start(&s_play, &s_la, p, seq_la_audio_block_now(&s_la));
    render(BLOCKS, &h2, &peak2);

    if (s_bad) {
        printf("lane-audio: non-finite sample in the lane case\n");
        return 1;
    }
    if (ons <= 0) {
        printf("lane-audio: the lane grid emitted no note-on\n");
        return 1;
    }
    if (!(peak > 1.0e-3f)) {
        printf("lane-audio: lane-only pattern is silent (peak %.6f)\n",
               (double)peak);
        return 1;
    }
    if (h1 != h2) {
        printf("lane-audio: lane playback is not deterministic\n");
        return 1;
    }
    printf("lane-audio: lane-only peak %.4f, %d note-ons, %d note-offs, "
           "hash %08x\n", (double)peak, ons, s_offs, h1);
    return 0;
}

static int test_generator(void)
{
    proj_project_t *p = proj_get();
    uint32_t hash = 0;
    float peak = 0.0f;

    setup(p);
    /* An empty project has an empty lane grid: pressing PLAY must be
     * completely silent (no ghost melody). */
    seq_start(&s_la.seq);
    (void)seq_la_reset(&s_la, 0);
    step_play_start(&s_play, &s_la, p, seq_la_audio_block_now(&s_la));
    render(BLOCKS, &hash, &peak);
    if (s_bad || s_ons != 0 || peak > 1.0e-4f) {
        printf("lane-audio: empty grid was not silent (ons=%d peak %.6f)\n",
               s_ons, (double)peak);
        return 1;
    }
    if (step_play_has_lane(&s_play, 0)) {
        printf("lane-audio: an empty grid has lane cells\n");
        return 1;
    }

    /* Unified GEN fills lanes on demand and sounds deterministically. */
    setup(p);
    p->track[0].ugen.source = 7; /* EUCLID */
    p->track[0].ugen.voices = 1;
    if (seq_ugen_fill(p, 0, 0) <= 0) {
        printf("lane-audio: seq_ugen_fill produced no cells\n");
        return 1;
    }
    seq_start(&s_la.seq);
    (void)seq_la_reset(&s_la, 0);
    step_play_start(&s_play, &s_la, p, seq_la_audio_block_now(&s_la));
    render(BLOCKS, &hash, &peak);
    if (s_bad || !(peak > 1.0e-3f) || s_ons <= 0) {
        printf("lane-audio: unified GEN pattern is silent (ons=%d peak %.6f)\n",
               s_ons, (double)peak);
        return 1;
    }
    printf("lane-audio: empty silent ok, unified GEN peak %.4f, %d note-ons, "
           "hash %08x\n", (double)peak, s_ons, hash);
    return 0;
}

/* The STEP page's own store: a tap must write proj_pattern_t.lanes, the
 * block the lane player reads. */
static int test_step_page_store(void)
{
    proj_project_t *p = proj_get();
    proj_pattern_t *pat;
    const seq_lane_step_t *cell;
    uint32_t hash = 0;
    float peak = 0.0f;
    int ons;

    setup(p);
    pat = &p->track[0].pattern[0];
    step_lane_init();
    step_lane_enter(0, pat);
    /* One GEN cell first: this is what claims the track... */
    lane_cell(pat, 3, 4, 40, 90, 50, 0, 0, SEQ_LANE_ACT_PLAY);
    pat->lanes.steps = 16;
    /* ...then a tap on the STEP page.  It must reach the lane block. */
    if (step_lane_tap(0, pat, 0, 0, 0) != 1) {
        printf("lane-audio: step tap did not place a cell\n");
        return 1;
    }
    cell = seq_lane_cell_const(&pat->lanes, 0, 0);
    if (!cell || !(cell->flags & SEQ_LANE_FLAG_ON)) {
        printf("lane-audio: step tap wrote no lane cell\n");
        return 1;
    }
    seq_start(&s_la.seq);
    (void)seq_la_reset(&s_la, 0);
    step_play_start(&s_play, &s_la, p, seq_la_audio_block_now(&s_la));
    render(BLOCKS, &hash, &peak);
    ons = s_ons;
    if (s_bad) {
        printf("lane-audio: non-finite sample in the STEP page case\n");
        return 1;
    }
    if (ons <= 0 || !(peak > 1.0e-3f)) {
        printf("lane-audio: a STEP page tap is silent with lane data "
               "(peak %.6f, %d note-ons)\n", (double)peak, ons);
        return 1;
    }
    /* And the two stores agree on the note. */
    if (!step_play_has_lane(&s_play, 0)) {
        printf("lane-audio: STEP page lane cell is not on the track\n");
        return 1;
    }
    printf("lane-audio: STEP page peak %.4f, %d note-ons, hash %08x\n",
           (double)peak, ons, hash);
    return 0;
}

static int test_sample_lane_slot(void)
{
    static int16_t s0[1024], s1[1024];
    proj_project_t *p = proj_get();
    proj_pattern_t *pat;
    uint32_t h0 = 0, h1 = 0;
    float p0 = 0.0f, p1 = 0.0f;

    sample_pool_reset();
    for (int i = 0; i < 1024; i++) {
        s0[i] = (int16_t)(((i & 63) < 32) ? 12000 : -12000);
        s1[i] = (int16_t)(((i & 15) < 8) ? 12000 : -12000);
    }
    if (sample_pool_add(s0, 1024u, 1u, 44100.0f, 60u) != 0 ||
        sample_pool_add(s1, 1024u, 1u, 44100.0f, 60u) != 1) {
        printf("lane-audio: sample_pool_add failed\n");
        return 1;
    }

    for (int run = 0; run < 2; run++) {
        seq_lane_step_t *lc;

        setup(p);
        p->track[0].engine = (uint8_t)ENGINE_ID_SAMPLE;
        p->track[0].type = (uint8_t)ENGINE_ID_SAMPLE;
        p->track[0].param[SMP_PARAM_SAMPLE] = 0.0f;
        engine_set_type(&s_engine, 0, ENGINE_ID_SAMPLE);
        engine_param(&s_engine, 0, SMP_PARAM_SAMPLE, 0.0f);
        engine_flush_params(&s_engine);
        pat = &p->track[0].pattern[0];
        lane_cell(pat, 0, 0, 60, 100, 50, 0, 0, SEQ_LANE_ACT_PLAY);
        lc = seq_lane_cell(&pat->lanes, 0, 0);
        if (run == 1 && lc) {
            lc->flags |= SEQ_LANE_FLAG_SAMPLE;
            lc->glide = 1u;
        }
        pat->lanes.steps = 4;
        pat->lanes.zoom = SEQ_LANE_ZOOM_16;
        pat->used = 1;
        seq_start(&s_la.seq);
        (void)seq_la_reset(&s_la, 0);
        step_play_start(&s_play, &s_la, p, seq_la_audio_block_now(&s_la));
        render(256, run == 0 ? &h0 : &h1, run == 0 ? &p0 : &p1);
        if (s_bad) {
            printf("lane-audio: non-finite sample in sample-slot run %d\n",
                   run);
            return 1;
        }
    }
    if (!(p0 > 1.0e-3f) || !(p1 > 1.0e-3f) || h0 == h1) {
        printf("lane-audio: per-step sample slot lock did not switch samples "
               "(p0=%.4f h0=%08x, p1=%.4f h1=%08x)\n",
               (double)p0, h0, (double)p1, h1);
        return 1;
    }
    printf("lane-audio: sample slot 0 peak %.4f (%08x), slot 1 lock peak %.4f "
           "(%08x)\n", (double)p0, h0, (double)p1, h1);
    return 0;
}

static int test_scale_change_keeps_playhead(void)
{
    proj_project_t *p = proj_get();
    proj_pattern_t *pat;
    uint32_t fired_before;
    uint16_t mask_before;

    setup(p);
    pat = &p->track[0].pattern[0];
    lane_cell(pat, 0, 0, 60, 100, 50, 0, 0, SEQ_LANE_ACT_PLAY);
    lane_cell(pat, 0, 1, 62, 100, 50, 0, 0, SEQ_LANE_ACT_PLAY);
    lane_cell(pat, 0, 2, 64, 100, 50, 0, 0, SEQ_LANE_ACT_PLAY);
    lane_cell(pat, 0, 3, 65, 100, 50, 0, 0, SEQ_LANE_ACT_PLAY);
    pat->lanes.steps = 16;
    pat->lanes.zoom = SEQ_LANE_ZOOM_16;
    pat->used = 1;

    seq_start(&s_la.seq);
    (void)seq_la_reset(&s_la, 0);
    step_play_start(&s_play, &s_la, p, seq_la_audio_block_now(&s_la));

    {
        uint32_t h = 0;
        float pk = 0.0f;

        render(BLOCKS, &h, &pk);
    }
    fired_before = s_play.ss[0].steps_fired;
    mask_before = s_play.scale_mask[0];
    if (fired_before < 2u) {
        printf("lane-audio: expected steps_fired >= 2, got %u\n",
               (unsigned)fired_before);
        return 1;
    }

    seq_scale_init(&s_la.seq.scale, 2, 1);
    step_play_run(&s_play, &s_la, p, seq_la_audio_block_now(&s_la),
                  s_play.last_tick[0] + 1u);
    if (s_play.ss[0].steps_fired < fired_before ||
        s_play.scale_mask[0] == mask_before) {
        printf("lane-audio: scale change reset playhead or missed mask "
               "(before=%u after=%u mask %04x->%04x)\n",
               (unsigned)fired_before, (unsigned)s_play.ss[0].steps_fired,
               mask_before, s_play.scale_mask[0]);
        return 1;
    }
    printf("lane-audio: scale change preserved playhead (fired=%u, mask %04x->%04x)\n",
           (unsigned)s_play.ss[0].steps_fired, mask_before,
           s_play.scale_mask[0]);
    return 0;
}

static int count_lane_mask(const seq_lane_pattern_t *pat)
{
    int mask = 0;

    if (!pat) return 0;
    for (int lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        for (int step = 0; step < (int)pat->steps; step++) {
            const seq_lane_step_t *c = seq_lane_cell_const(pat, lane, step);

            if (c && (c->flags & SEQ_LANE_FLAG_ON)) {
                mask |= (1 << lane);
                break;
            }
        }
    }
    return mask;
}

static int test_cond_gen_audio(void)
{
    static const int prev_sources[3] = { 0, 6, 3 }; /* STEP, ECA, CALL */
    proj_project_t *p = proj_get();

    for (int si = 0; si < 3; si++) {
        int prev = prev_sources[si];
        uint32_t hash = 0;
        float peak = 0.0f;
        int mask, bits = 0;

        setup(p);
        if (prev != 0) {
            (void)seq_ugen_set_source(p, 0, 0, prev, 1);
            (void)seq_ugen_fill(p, 0, 0);
        }
        if (seq_ugen_set_source(p, 0, 0, 5, 1) <= 0) {
            printf("lane-audio: failed switch %d -> COND\n", prev);
            return 1;
        }
        if (p->track[0].ugen.algo[1] != 1.0f ||
            p->track[0].ugen.algo[2] != 90.0f ||
            p->track[0].ugen.algo[3] != 20.0f) {
            printf("lane-audio: switch %d -> COND kept stale algo "
                   "(cyc=%.1f peak=%.1f floor=%.1f)\n", prev,
                   (double)p->track[0].ugen.algo[1],
                   (double)p->track[0].ugen.algo[2],
                   (double)p->track[0].ugen.algo[3]);
            return 1;
        }
        if (seq_ugen_fill(p, 0, 0) <= 0) {
            printf("lane-audio: COND fill produced no cells (from %d)\n", prev);
            return 1;
        }
        mask = count_lane_mask(&p->track[0].pattern[0].lanes);
        for (int b = 0; b < SEQ_LANE_COUNT; b++)
            if (mask & (1 << b)) bits++;
        if (bits < 2) {
            printf("lane-audio: COND used only %d lane(s) (mask=0x%02x, from %d)\n",
                   bits, mask, prev);
            return 1;
        }
        seq_start(&s_la.seq);
        (void)seq_la_reset(&s_la, 0);
        step_play_start(&s_play, &s_la, p, seq_la_audio_block_now(&s_la));
        render(BLOCKS, &hash, &peak);
        if (s_bad || s_ons <= 0 || !(peak > 0.01f)) {
            printf("lane-audio: COND silent from %d (ons=%d peak=%.6f bad=%d)\n",
                   prev, s_ons, (double)peak, s_bad);
            return 1;
        }
        printf("lane-audio: COND from src %d lanes=0x%02x (%d) ons=%d peak=%.4f\n",
               prev, mask, bits, s_ons, (double)peak);
    }
    return 0;
}

/* BUG_HUNT P5: a lane note that has to steal a voice (its engine handle is 0
 * until the steal fade ends) must still be released by its OFF. */
static int test_stolen_lane_note_released(void)
{
    proj_project_t *p = proj_get();
    seq_event_t on1, on2, off2;
    float l[BLK], r[BLK], peak = 0.0f;
    int b, fails = 0;

    setup(p);
    engine_set_type(&s_engine, 0, engine_type_find("wavetable"));
    engine_set_polyphony(&s_engine, 0, 1);              /* one voice: the 2nd note steals */
    memset(&on1, 0, sizeof on1);
    on1.track = 0; on1.note = 60; on1.velocity = 100; on1.flags = SEQ_EVF_ON; on1.lane = 1;
    on2 = on1; on2.note = 67; on2.lane = 2;
    off2 = on2; off2.flags = SEQ_EVF_OFF;
    seq_apply_event_state(&s_engine, &on1, &s_out);
    engine_render_raw(&s_engine, l, r, BLK);
    seq_apply_event_state(&s_engine, &on2, &s_out);     /* steals: deferred, no handle */
    for (b = 0; b < 60; b++) engine_render_raw(&s_engine, l, r, BLK);   /* fade ends, note 67 sounds */
    seq_apply_event_state(&s_engine, &off2, &s_out);
    for (b = 0; b < 1500; b++) engine_render_raw(&s_engine, l, r, BLK); /* release tail */
    for (b = 0; b < 8; b++) {
        int i;

        engine_render_raw(&s_engine, l, r, BLK);
        for (i = 0; i < BLK; i++) {
            if (fabsf(l[i]) > peak) peak = fabsf(l[i]);
        }
    }
    if (peak > 0.001f) {
        printf("lane-audio: FAIL stolen lane note still sounding (peak %.4f)\n", (double)peak);
        fails++;
    }
    return fails;
}

/* Step 0 must fire on PLAY even when the track was already bound (e.g. after
 * idle ticks while stopped or a STOP -> PLAY restart). */
static int test_restart_fires_step_zero(void)
{
    proj_project_t *p = proj_get();
    proj_pattern_t *pat;
    uint32_t hash = 0;
    float peak = 0.0f;

    setup(p);
    pat = &p->track[0].pattern[0];
    pat->lanes.steps = 16;
    pat->lanes.zoom = SEQ_LANE_ZOOM_16;
    pat->used = 1;
    /* Only step 0 is ON. */
    lane_cell(pat, 0, 0, 60, 100, 50, 0, 0, SEQ_LANE_ACT_PLAY);

    /* Simulate stopped idle block binding the track before PLAY. */
    step_play_run(&s_play, &s_la, p, 0, 0);

    /* First PLAY (pre-bound). */
    seq_locate(&s_la.seq, 0u);
    seq_start(&s_la.seq);
    step_play_stop(&s_play, &s_la, 0);
    (void)seq_la_reset(&s_la, 0);
    step_play_start(&s_play, &s_la, p, seq_la_audio_block_now(&s_la));
    render(40, &hash, &peak); /* ~29 ms: before step 1 at 125 ms */
    if (s_ons != 1 || !(peak > 1.0e-3f)) {
        printf("lane-audio: FAIL pre-bound PLAY missed step 0 (ons=%d peak=%.4f)\n",
               s_ons, (double)peak);
        return 1;
    }

    /* STOP -> PLAY restart must also fire step 0. */
    seq_stop(&s_la.seq);
    seq_locate(&s_la.seq, 0u);
    step_play_stop(&s_play, &s_la, 0);
    seq_la_audio_block(&s_la, 0);
    seq_start(&s_la.seq);
    (void)seq_la_reset(&s_la, 0);
    step_play_start(&s_play, &s_la, p, seq_la_audio_block_now(&s_la));
    s_ons = 0;
    peak = 0.0f;
    render(40, &hash, &peak);
    if (s_ons != 1 || !(peak > 1.0e-3f)) {
        printf("lane-audio: FAIL STOP->PLAY missed step 0 (ons=%d peak=%.4f)\n",
               s_ons, (double)peak);
        return 1;
    }
    return 0;
}

int main(void)
{
    int fails = 0;

    fails += test_stolen_lane_note_released();
    fails += test_restart_fires_step_zero();

    fails += test_lane_only();
    fails += test_generator();
    fails += test_step_page_store();
    fails += test_sample_lane_slot();
    fails += test_scale_change_keeps_playhead();
    fails += test_cond_gen_audio();
    printf("lane-audio: %s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
