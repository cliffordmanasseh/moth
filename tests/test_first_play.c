/* Regression tests for Issue #5 (first note missing on cold-boot PLAY) and
 * Issue #4 (playhead step helper, backward locate reset, finite song end).
 *
 * Built with -DPLAY=1 so SEQ_LA_BLOCK_FRAMES == 64 (the board block size),
 * matching the exact timing where 5 pre-roll blocks cross 1 tick above ~86 BPM.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "model/boundary.h"
#include "model/project.h"
#include "model/session.h"
#include "seq/lane.h"
#include "seq/lookahead.h"
#include "seq/rng.h"
#include "seq/seq.h"
#include "step_play.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

typedef struct {
    uint32_t block;
    uint32_t tick;
    uint8_t track;
    uint8_t note;
} note_ev_t;

static seq_la_t g_la;
static ses_t g_ses;
static step_play_t g_sp;
static uint32_t g_audio_block;
static note_ev_t g_evs[512];
static int g_nev;
static int g_hook_ses_tick;

static void tick_hook(void *user, seq_la_t *la, uint32_t block, uint32_t tick)
{
    (void)user;
    if (g_hook_ses_tick && (la->seq.running || g_ses.tr.running))
        ses_transport_tick(&g_ses, tick);
    step_play_run(&g_sp, la, proj_get(), block, tick);
}

static void drain_cb(void *user, const seq_event_t *ev)
{
    uint32_t blk = *(const uint32_t *)user;

    if (!ev) return;
    if ((ev->flags & SEQ_EVF_ON) && g_nev < 512) {
        g_evs[g_nev].block = blk;
        g_evs[g_nev].tick = seq_la_block_tick(&g_la, blk);
        g_evs[g_nev].track = ev->track;
        g_evs[g_nev].note = ev->note;
        g_nev++;
    }
}

static void set_step(int track, int step, int note)
{
    proj_pattern_t *pat =
        &proj_get()->track[track].pattern[proj_get()->track[track].active];
    seq_lane_step_t *cell = seq_lane_cell(&pat->lanes, 0, step);

    if (!cell) return;
    memset(cell, 0, sizeof *cell);
    cell->flags = SEQ_LANE_FLAG_ON;
    cell->note = (uint8_t)note;
    cell->velocity = 100;
    cell->length = 50;
    cell->chance = 100;
    cell->ratchet = 1;
    cell->action = SEQ_LANE_ACT_PLAY;
    pat->used = 1;
}

static void cold_boot(float bpm)
{
    seq_config_t sc;

    seq_lane_pool_init();
    proj_init(proj_get());
    ses_init(&g_ses);
    proj_set_session(&g_ses);

    seq_config_defaults(&sc);
    sc.sample_rate = 44100.0f;
    sc.bpm = bpm;
    sc.track_count = 16;
    sc.seed = 0x5EED1234u;
    seq_la_init(&g_la, &sc);
    step_play_init(&g_sp);
    seq_la_set_tick_hook(&g_la, tick_hook, NULL);
    seq_stop(&g_la.seq);

    /* Boot-time pre-roll pump while stopped, then audio advances before PLAY. */
    (void)seq_la_pump(&g_la, SEQ_LA_BLOCKS);
    g_audio_block = 100u;
    seq_la_audio_block(&g_la, g_audio_block);
    g_nev = 0;
    g_hook_ses_tick = 0;
}

/* Mirrors control_pendsv.c CMD_SEQ_START + ses_transport_tick. */
static void pendsv_start(uint32_t preempt_blocks)
{
    uint32_t audio = seq_la_audio_block_now(&g_la);

    seq_locate(&g_la.seq, 0u);
    seq_start(&g_la.seq);
    (void)ses_transport_start(&g_ses, g_la.seq.tick);
    step_play_stop(&g_sp, &g_la, audio);
    seq_la_start_ramp(&g_la, SEQ_LA_START_RAMP_ONS, SEQ_LA_START_RAMP_BLOCKS);
    step_play_start(&g_sp, &g_la, proj_get(), audio);
    if (preempt_blocks > 0u) {
        for (uint32_t k = 1u; k <= preempt_blocks; k++) {
            g_audio_block = audio + k;
            seq_la_audio_block(&g_la, g_audio_block);
        }
    }
    (void)seq_la_reset(&g_la, seq_la_audio_block_now(&g_la));
    ses_transport_tick(&g_ses, g_la.seq.tick);
}

static void pendsv_stop(void)
{
    uint32_t audio = seq_la_audio_block_now(&g_la);

    seq_stop(&g_la.seq);
    seq_locate(&g_la.seq, 0u);
    ses_transport_stop(&g_ses, g_la.seq.tick);
    step_play_stop(&g_sp, &g_la, audio);
    seq_la_cancel_ramp(&g_la);
    (void)seq_la_reset(&g_la, audio);
}

/* Mirrors control_pendsv.c CMD_SEQ_LOCATE. */
static void pendsv_locate(uint32_t target_tick)
{
    uint32_t audio = seq_la_audio_block_now(&g_la);

    seq_locate(&g_la.seq, target_tick);
    seq_la_cancel_ramp(&g_la);
    if (g_la.seq.running) {
        step_play_stop(&g_sp, &g_la, audio);
        step_play_start(&g_sp, &g_la, proj_get(), audio);
    }
    (void)seq_la_reset(&g_la, seq_la_audio_block_now(&g_la));
}

static void run_blocks(int count)
{
    for (int i = 0; i < count; i++) {
        uint32_t blk = g_audio_block++;

        seq_la_audio_block(&g_la, blk);
        (void)seq_la_drain_cb(&g_la, blk, drain_cb, &blk, 256, NULL);
        if ((i & 1) == 1) {
            if (g_la.seq.running || g_ses.tr.running)
                ses_transport_tick(&g_ses, g_la.seq.tick);
            (void)seq_la_pump_max(&g_la, SEQ_LA_BLOCKS, 8);
        }
    }
}

static void test_cold_boot_first_play_and_spacing(void)
{
    /* 120 BPM (board PLAY=1, BLOCK=64): Play #1 and Play #2 must both emit
     * step 0 (note 60) and step 1 (note 64) with exact 24-tick spacing. */
    cold_boot(120.0f);
    set_step(0, 0, 60);
    set_step(0, 1, 64);

    pendsv_start(0u);
    CHECK(g_ses.live.tr[0].clip == 0, "ses_transport_start syncs live mirror immediately");
    CHECK(g_sp.has_lane[0] != 0, "step_play_start sees live lane on cold boot Play #1");
    run_blocks(130); /* ~188 ms: covers step 0 (0 ms) and step 1 (125 ms) */
    CHECK(g_nev == 2, "cold boot Play #1 emits both step 0 and step 1");
    CHECK(g_nev >= 2 && g_evs[0].note == 60 && g_evs[1].note == 64,
          "cold boot Play #1 note order is step 0 then step 1");
    CHECK(g_nev >= 2 && (g_evs[1].tick - g_evs[0].tick) == 24u,
          "cold boot Play #1 preserves exact 24-tick spacing");

    pendsv_stop();
    g_audio_block = 300u;
    seq_la_audio_block(&g_la, g_audio_block);
    g_nev = 0;

    pendsv_start(0u);
    run_blocks(130);
    CHECK(g_nev == 2, "Play #2 emits both step 0 and step 1");
    CHECK(g_nev >= 2 && (g_evs[1].tick - g_evs[0].tick) == 24u,
          "Play #2 preserves exact 24-tick spacing");

    /* Verify across tempos below and above the 86.1 BPM threshold. */
    cold_boot(80.0f);
    set_step(0, 0, 60);
    pendsv_start(0u);
    run_blocks(30);
    CHECK(g_nev == 1 && g_evs[0].note == 60, "cold boot Play #1 @ 80 BPM emits step 0");

    cold_boot(180.0f);
    set_step(0, 0, 60);
    set_step(0, 1, 67);
    pendsv_start(0u);
    run_blocks(100);
    CHECK(g_nev == 2 && g_evs[0].note == 60 && g_evs[1].note == 67,
          "cold boot Play #1 @ 180 BPM emits step 0 and step 1");
    CHECK(g_nev >= 2 && (g_evs[1].tick - g_evs[0].tick) == 24u,
          "cold boot Play #1 @ 180 BPM preserves 24-tick spacing");
}

static void test_audio_isr_preemption_and_stopped_resize(void)
{
    /* Audio ISR preempting 4 blocks during CMD_SEQ_START must not skip step 0. */
    cold_boot(120.0f);
    set_step(0, 0, 60);
    pendsv_start(4u);
    run_blocks(25);
    CHECK(g_nev == 1 && g_evs[0].note == 60,
          "step 0 fires despite 4-block audio ISR preemption during start");

    /* Stopped STEPS 16 -> 8 edit before Play #2 must not skip step 0. */
    pendsv_stop();
    proj_get()->track[0].pattern[proj_get()->track[0].active].lanes.steps = 8;
    g_audio_block = 250u;
    seq_la_audio_block(&g_la, g_audio_block);
    g_nev = 0;

    pendsv_start(0u);
    run_blocks(25);
    CHECK(g_nev == 1 && g_evs[0].note == 60,
          "step 0 fires on Play #2 after stopped STEPS resize");
}

static void test_backward_locate_resets_step_play(void)
{
    cold_boot(120.0f);
    set_step(0, 0, 60);
    pendsv_start(0u);
    /* Advance well past step 0 (~400 ms, > 3 steps). */
    run_blocks(280);
    CHECK(g_nev == 1, "initial step 0 fired before locate");

    /* Locate back to tick 0 while playing: step_play must re-arm and fire
     * step 0 immediately instead of freezing until tick catches up. */
    g_nev = 0;
    pendsv_locate(0u);
    run_blocks(25);
    CHECK(g_nev == 1 && g_evs[0].note == 60,
          "backward CMD_SEQ_LOCATE to 0 immediately fires step 0");
}

static void test_step_play_track_step_helper(void)
{
    proj_pattern_t *pat;
    int seen[4];
    int n_seen = 0;

    cold_boot(120.0f);
    pat = &proj_get()->track[0].pattern[proj_get()->track[0].active];
    pat->lanes.steps = 16;
    pat->lanes.playhead = SEQ_PH_REV;
    set_step(0, 15, 60);
    set_step(0, 14, 62);

    CHECK(step_play_track_step(&g_sp, 0) == -1,
          "step_play_track_step returns -1 while stopped");
    pendsv_start(0u);
    CHECK(step_play_track_step(&g_sp, 1) == -1,
          "step_play_track_step returns -1 for empty track");

    /* Step through 4 steps and capture the actual REV playhead positions. */
    seen[n_seen++] = step_play_track_step(&g_sp, 0);
    for (int k = 0; k < 3; k++) {
        run_blocks(90); /* ~130 ms = slightly over one 16th-note step */
        seen[n_seen++] = step_play_track_step(&g_sp, 0);
    }
    CHECK(seen[0] == 15 && seen[1] == 14 && seen[2] == 13 && seen[3] == 12,
          "step_play_track_step follows SEQ_PH_REV (15, 14, 13, 12)");

    pendsv_stop();
    CHECK(step_play_track_step(&g_sp, 0) == -1,
          "step_play_track_step returns -1 again after STOP");
}

static void test_finite_song_end_stops_session(void)
{
    uint8_t was_running;

    cold_boot(120.0f);
    /* Stamp slot 0 with pattern 0, 1 repeat (finite 1-bar song = 384 ticks). */
    CHECK(ses_cmd_slot_stamp(&g_ses, 0, 0, 1) == SES_OK,
          "stamp finite 1-repeat song slot");
    pendsv_start(0u);
    CHECK(g_ses.tr.running == 1u, "finite song starts running");

    was_running = g_ses.tr.running;
    /* 1 bar @ 120 BPM = 2.0 s = ~1380 blocks of 64 frames; run 1500 blocks. */
    run_blocks(1500);
    CHECK(was_running == 1u && g_ses.tr.running == 0u,
          "finite song clears ses.tr.running on SES_EV_SONG_END");
}

static int find_ev(int track, uint32_t min_tick, uint32_t max_tick, int note,
                   uint32_t *out_tick)
{
    for (int i = 0; i < g_nev; i++) {
        if ((int)g_evs[i].track != track) continue;
        if (g_evs[i].tick < min_tick || g_evs[i].tick > max_tick) continue;
        if (note >= 0 && (int)g_evs[i].note != note) continue;
        if (out_tick) *out_tick = g_evs[i].tick;
        return (int)g_evs[i].note;
    }
    return -1;
}

/* seq-6: step events must fire on the exact due tick (0, 24, 96), with zero
 * 1-tick lag relative to metronome / automation / MIDI clock. */
static void test_zero_tick_lag(void)
{
    uint32_t start_blk, t_at = 9999u;

    /* 120 BPM: step 0 at tick 0, step 1 at tick 24, step 4 (beat 1) at 96. */
    cold_boot(120.0f);
    set_step(0, 0, 60);
    set_step(0, 1, 64);
    set_step(0, 4, 67);
    start_blk = g_audio_block;
    pendsv_start(0u);
    run_blocks(400);
    CHECK(g_nev >= 3 && g_evs[0].note == 60 && g_evs[0].tick == 0u &&
          g_evs[0].block == start_blk,
          "seq-6: 120 BPM step 0 fires at tick 0 on start block (0-tick lag)");
    CHECK(g_nev >= 3 && g_evs[1].note == 64 && g_evs[1].tick == 24u,
          "seq-6: 120 BPM step 1 fires at tick 24");
    CHECK(g_nev >= 3 && g_evs[2].note == 67 && g_evs[2].tick == 96u,
          "seq-6: 120 BPM beat 1 (step 4) fires at tick 96");

    /* 20 BPM (1 tick ~= 21.5 blocks = 31 ms): step 0 must still fire at tick 0. */
    cold_boot(20.0f);
    set_step(0, 0, 60);
    start_blk = g_audio_block;
    pendsv_start(0u);
    run_blocks(40);
    CHECK(g_nev >= 1 && g_evs[0].note == 60 && g_evs[0].tick == 0u &&
          g_evs[0].block == start_blk,
          "seq-6: 20 BPM step 0 fires at tick 0 on start block (not +31 ms late)");

    /* Unmuting a track right on a step boundary (tick 48) fires at tick 48. */
    cold_boot(120.0f);
    set_step(0, 0, 60);
    set_step(1, 2, 72);
    g_la.seq.track[1].cfg.mute = 1;
    pendsv_start(0u);
    for (int i = 0; i < 220; i++) {
        uint32_t blk = g_audio_block++;

        seq_la_audio_block(&g_la, blk);
        (void)seq_la_drain_cb(&g_la, blk, drain_cb, &blk, 256, NULL);
        if (g_la.seq.tick == 48u && g_la.seq.track[1].cfg.mute)
            g_la.seq.track[1].cfg.mute = 0;
        (void)seq_la_pump_max(&g_la, SEQ_LA_BLOCKS, 1);
    }
    CHECK(find_ev(1, 48u, 48u, 72, &t_at) == 72 && t_at == 48u,
          "seq-6: unmuting on step boundary fires note at exact tick 48");
}

static void set_clip_step(ses_bank_t *b, int clip, int step, int note)
{
    seq_lane_step_t *cell = ses_clip_cell(b, clip, 0, step);

    if (!cell) return;
    memset(cell, 0, sizeof *cell);
    cell->flags = SEQ_LANE_FLAG_ON;
    cell->note = (uint8_t)note;
    cell->velocity = 100;
    cell->length = 50;
    cell->chance = 100;
    cell->ratchet = 1;
    cell->action = SEQ_LANE_ACT_PLAY;
}

/* seq-5 part A: clip transitions and unmutes must align phase to clip_start
 * (not global tick), so incoming patterns/clips start at step 0 and
 * SES_CLIP_STOP clips play Bar 1 instead of their silent rest zone. */
static void test_clip_start_phase(void)
{
    ses_bank_t *b;
    uint32_t at = 0u;
    int t0_c0, t0_c1, t1_c1;

    /* 1) Song transition: Slot 0 = 3-bar P001 (1152 ticks), Slot 1 = 4-bar P002
     *    (T0 = 64-step LOOP clip, T1 = 16-step SES_CLIP_STOP clip). */
    cold_boot(120.0f);
    g_hook_ses_tick = 1;
    b = ses_active(&g_ses);
    t0_c0 = ses_clip_index(0, 0);
    t0_c1 = ses_clip_index(0, 1);
    t1_c1 = ses_clip_index(1, 1);

    CHECK(ses_clip_resize(b, t0_c0, 48, SEQ_LANE_ZOOM_16) == SES_OK,
          "seq-5: resize P001 T0 clip to 48 steps (3 bars)");
    set_clip_step(b, t0_c0, 0, 48);

    CHECK(ses_clip_resize(b, t0_c1, 64, SEQ_LANE_ZOOM_16) == SES_OK,
          "seq-5: resize P002 T0 clip to 64 steps (4 bars)");
    b->clip[t0_c1].end_mode = SES_CLIP_LOOP;
    set_clip_step(b, t0_c1, 0, 72);
    set_clip_step(b, t0_c1, 48, 76);

    CHECK(ses_clip_resize(b, t1_c1, 16, SEQ_LANE_ZOOM_16) == SES_OK,
          "seq-5: resize P002 T1 clip to 16 steps (SES_CLIP_STOP)");
    b->clip[t1_c1].end_mode = SES_CLIP_STOP;
    set_clip_step(b, t1_c1, 0, 60);
    set_clip_step(b, t1_c1, 1, 62);

    b->pat[0].used = 1u;
    b->pat[0].clip[0] = 0;
    b->pat[0].clip[1] = SES_NONE;
    b->pat[1].used = 1u;
    b->pat[1].clip[0] = 1;
    b->pat[1].clip[1] = 1;
    b->pat[1].len_mode = SES_LEN_LONGEST;
    CHECK(ses_cmd_slot_stamp(&g_ses, 0, 0, 1) == SES_OK, "seq-5: S001 = P001 x1");
    CHECK(ses_cmd_slot_stamp(&g_ses, 1, 1, SES_REPS_INF) == SES_OK,
          "seq-5: S002 = P002 xINF");

    pendsv_start(0u);
    /* Run past Slot 0 (1152 ticks) + 2 bars of Slot 1 (768 ticks) = ~1920 ticks.
     * At 120 BPM, 64-frame blocks: 1 tick ~= 3.59 blocks -> 7100 blocks. */
    run_blocks(7100);
    CHECK(find_ev(0, 1152u, 1160u, -1, &at) == 72 && at == 1152u,
          "seq-5: 64-step clip after 3-bar slot starts at step 0 (note 72, tick 1152)");
    CHECK(find_ev(1, 1152u, 1160u, 60, &at) == 60 && at == 1152u,
          "seq-5: 16-step SES_CLIP_STOP clip plays step 0 on Bar 1 (tick 1152)");
    CHECK(find_ev(1, 1176u, 1180u, 62, &at) == 62 && at == 1176u,
          "seq-5: 16-step SES_CLIP_STOP clip plays step 1 on Bar 1 (tick 1176)");
    CHECK(find_ev(1, 1536u, 1900u, -1, NULL) == -1,
          "seq-5: 16-step SES_CLIP_STOP clip rests during Bar 2 of 4-bar pattern");

    /* 2) Quantized BAR clip launch at Bar 2 (tick 384). */
    cold_boot(120.0f);
    g_hook_ses_tick = 1;
    b = ses_active(&g_ses);
    t0_c0 = ses_clip_index(0, 0);
    t0_c1 = ses_clip_index(0, 1);
    CHECK(ses_clip_resize(b, t0_c0, 16, SEQ_LANE_ZOOM_16) == SES_OK,
          "seq-5: 16-step C001");
    set_clip_step(b, t0_c0, 0, 48);
    CHECK(ses_clip_resize(b, t0_c1, 32, SEQ_LANE_ZOOM_16) == SES_OK,
          "seq-5: 32-step C002");
    set_clip_step(b, t0_c1, 0, 70);
    set_clip_step(b, t0_c1, 2, 71);
    set_clip_step(b, t0_c1, 16, 74);
    set_clip_step(b, t0_c1, 18, 75);
    b->pat[0].clip[0] = 0;

    pendsv_start(0u);
    run_blocks(700); /* ~tick 195, mid Bar 1 */
    CHECK(ses_cmd_swap_quant(&g_ses, SES_QUANT_BAR) == SES_OK, "seq-5: BAR quant");
    CHECK(ses_cmd_clip_launch(&g_ses, 0, 1, 0) == SES_OK, "seq-5: queue C002");
    run_blocks(900); /* crosses Bar 2 (tick 384) */
    CHECK(find_ev(0, 384u, 390u, -1, &at) == 70 && at == 384u,
          "seq-5: 32-step clip launched at Bar 2 starts at step 0 (note 70, not 74)");

    /* 3) Unmute mid-clip at tick 432 (clip_start 384 -> clip step 2 = note 71). */
    cold_boot(120.0f);
    g_hook_ses_tick = 1;
    b = ses_active(&g_ses);
    t0_c0 = ses_clip_index(0, 0);
    t0_c1 = ses_clip_index(0, 1);
    (void)ses_clip_resize(b, t0_c0, 16, SEQ_LANE_ZOOM_16);
    set_clip_step(b, t0_c0, 0, 48);
    (void)ses_clip_resize(b, t0_c1, 32, SEQ_LANE_ZOOM_16);
    set_clip_step(b, t0_c1, 0, 70);
    set_clip_step(b, t0_c1, 2, 71);
    set_clip_step(b, t0_c1, 18, 75);
    b->pat[0].clip[0] = 0;

    pendsv_start(0u);
    run_blocks(700);
    (void)ses_cmd_swap_quant(&g_ses, SES_QUANT_BAR);
    (void)ses_cmd_clip_launch(&g_ses, 0, 1, 0);
    g_la.seq.track[0].cfg.mute = 1;
    for (int i = 0; i < 1100; i++) {
        uint32_t blk = g_audio_block++;

        seq_la_audio_block(&g_la, blk);
        (void)seq_la_drain_cb(&g_la, blk, drain_cb, &blk, 256, NULL);
        if (g_la.seq.tick == 432u && g_la.seq.track[0].cfg.mute)
            g_la.seq.track[0].cfg.mute = 0;
        (void)seq_la_pump_max(&g_la, SEQ_LA_BLOCKS, 1);
    }
    CHECK(find_ev(0, 432u, 436u, -1, &at) == 71 && at == 432u,
          "seq-5: unmute mid-clip aligns to (tick - clip_start) step 2 (note 71, not 75)");
}

/* seq-15 part 2: editing pat->seed while a track is already bound must
 * recompute ss->rng_key so live randomness immediately uses the new seed. */
static void test_live_seed_updates_rng_key(void)
{
    proj_pattern_t *pat;
    uint32_t key_before;
    uint8_t notes_after_live[8];
    uint8_t notes_fresh[8];
    int n_live = 0, n_fresh = 0, match = 1;

    cold_boot(120.0f);
    pat = &proj_get()->track[0].pattern[proj_get()->track[0].active];
    pat->lanes.steps = 8;
    pat->lanes.seed = 1u;
    for (int s = 0; s < 8; s++) {
        seq_lane_step_t *cell = seq_lane_cell(&pat->lanes, 0, s);

        memset(cell, 0, sizeof *cell);
        cell->flags = SEQ_LANE_FLAG_ON;
        cell->note = 60;
        cell->velocity = 100;
        cell->length = 50;
        cell->chance = 100;
        cell->ratchet = 1;
        cell->action = SEQ_LANE_ACT_R_NOTE;
    }
    pat->used = 1;

    pendsv_start(0u);
    key_before = g_sp.ss[0].rng_key;
    CHECK(key_before == seq_rng_key(1u, 0u, 0u, 0u),
          "seq-15: initial rng_key matches seed 1");

    /* Live seed edit while bound (same pattern pointer, before any mirror
     * switch): step_play_run -> bind_track fast path must recompute rng_key. */
    pat = &proj_get()->track[0].pattern[proj_get()->track[0].active];
    pat->lanes.seed = 9999u;
    step_play_run(&g_sp, &g_la, proj_get(), g_audio_block, g_la.seq.tick);
    CHECK(g_sp.pat[0] == &pat->lanes,
          "seq-15: track remained bound to same pattern pointer");
    CHECK(g_sp.ss[0].seed == 9999u &&
          g_sp.ss[0].rng_key == seq_rng_key(9999u, 0u, 0u, 0u) &&
          g_sp.ss[0].rng_key != key_before,
          "seq-15: live seed edit on bound track updates ss.rng_key");

    /* Restarting playback on the bound pattern (without mirror switch) must
     * emit the exact same R-NOTE sequence as a fresh cold boot with seed 9999. */
    {
        uint32_t audio = seq_la_audio_block_now(&g_la);

        seq_stop(&g_la.seq);
        seq_locate(&g_la.seq, 0u);
        step_play_stop(&g_sp, &g_la, audio);
        seq_start(&g_la.seq);
        step_play_start(&g_sp, &g_la, proj_get(), audio);
        (void)seq_la_reset(&g_la, audio);
    }
    g_nev = 0;
    for (int i = 0; i < 700; i++) {
        uint32_t blk = g_audio_block++;

        seq_la_audio_block(&g_la, blk);
        (void)seq_la_drain_cb(&g_la, blk, drain_cb, &blk, 256, NULL);
        if ((i & 1) == 1)
            (void)seq_la_pump_max(&g_la, SEQ_LA_BLOCKS, 8);
    }
    for (int i = 0; i < g_nev && n_live < 8; i++)
        if (g_evs[i].track == 0) notes_after_live[n_live++] = g_evs[i].note;

    cold_boot(120.0f);
    pat = &proj_get()->track[0].pattern[proj_get()->track[0].active];
    pat->lanes.steps = 8;
    pat->lanes.seed = 9999u;
    for (int s = 0; s < 8; s++) {
        seq_lane_step_t *cell = seq_lane_cell(&pat->lanes, 0, s);

        memset(cell, 0, sizeof *cell);
        cell->flags = SEQ_LANE_FLAG_ON;
        cell->note = 60;
        cell->velocity = 100;
        cell->length = 50;
        cell->chance = 100;
        cell->ratchet = 1;
        cell->action = SEQ_LANE_ACT_R_NOTE;
    }
    pat->used = 1;
    pendsv_start(0u);
    run_blocks(700);
    for (int i = 0; i < g_nev && n_fresh < 8; i++)
        if (g_evs[i].track == 0) notes_fresh[n_fresh++] = g_evs[i].note;

    if (n_live != 8 || n_fresh != 8) match = 0;
    for (int i = 0; i < 8 && match; i++)
        if (notes_after_live[i] != notes_fresh[i]) match = 0;
    CHECK(match, "seq-15: edited seed playback matches fresh seed-9999 sequence");
}

/* seq-18 part 1: rotated_scale bit-rotation must match reference rotation for
 * every root (0..25), mask (incl. 0 and high-bit fallback), and chromatic. */
static uint16_t ref_rotated_scale(uint16_t mask, uint8_t root_raw)
{
    uint16_t out = 0u;
    int root = (int)root_raw % 12;

    if (!mask) return 0x0AB5u;
    for (int i = 0; i < 12; i++) {
        int rel = (i - root + 12) % 12;

        if (mask & (uint16_t)(1u << rel)) out |= (uint16_t)(1u << i);
    }
    return out ? out : mask;
}

static void test_rotated_scale_exact(void)
{
    static const uint16_t masks[] = { 0x0000u, 0x0AB5u, 0x0295u, 0x0001u,
                                      0x0800u, 0x0FFFu, 0x1000u, 0xF001u };
    int ok = 1;

    cold_boot(120.0f);
    set_step(0, 0, 60);
    set_step(1, 0, 60);
    proj_get()->track[1].ugen.scale = SEQ_UGEN_SCALE_CHROMATIC;
    pendsv_start(0u);

    for (size_t mi = 0; mi < sizeof(masks) / sizeof(masks[0]); mi++) {
        for (uint8_t root = 0; root < 26; root++) {
            uint16_t want = ref_rotated_scale(masks[mi], root);

            g_la.seq.scale.mask = masks[mi];
            g_la.seq.scale.root = root;
            step_play_run(&g_sp, &g_la, proj_get(), g_audio_block, 0u);
            if (g_sp.scale_mask[0] != want || g_sp.ss[0].scale_mask != want ||
                g_sp.scale_mask[1] != 0x0FFFu || g_sp.ss[1].scale_mask != 0x0FFFu)
                ok = 0;
        }
    }
    CHECK(ok, "seq-18: rotated_scale matches exact reference for all roots/masks + CHROM");
}

/* seq-5 pt B: multi-tick catch-up pumps at fast tempos (260/290 BPM) crossing
 * a song pattern boundary must call ses_transport_tick() inside the lookahead
 * tick_hook so the new pattern's Step 0 downbeat note is never dropped. */
static void test_seq5b_fast_tempo_song_transition(void)
{
    static const float bpms[2] = { 260.0f, 290.0f };

    for (int bi = 0; bi < 2; bi++) {
        ses_bank_t *b;
        int t0_c0, t0_c1;
        int n60 = 0, n72 = 0;

        cold_boot(bpms[bi]);
        g_hook_ses_tick = 1;
        b = ses_active(&g_ses);
        t0_c0 = ses_clip_index(0, 0);
        t0_c1 = ses_clip_index(0, 1);
        CHECK(ses_clip_resize(b, t0_c0, 16, SEQ_LANE_ZOOM_16) == SES_OK, "seq-5b c0");
        set_clip_step(b, t0_c0, 0, 60);
        CHECK(ses_clip_resize(b, t0_c1, 16, SEQ_LANE_ZOOM_16) == SES_OK, "seq-5b c1");
        set_clip_step(b, t0_c1, 0, 72);
        b->pat[0].used = 1u;
        b->pat[0].clip[0] = 0;
        b->pat[1].used = 1u;
        b->pat[1].clip[0] = 1;
        CHECK(ses_cmd_slot_stamp(&g_ses, 0, 0, 1) == SES_OK, "seq-5b stamp slot 0");
        CHECK(ses_cmd_slot_stamp(&g_ses, 1, 1, 1) == SES_OK, "seq-5b stamp slot 1");
        CHECK(ses_cmd_play_mode(&g_ses, SES_PLAY_SONG) == SES_OK, "seq-5b SONG mode");

        /* Mirror main.c step_play_hook: ses_transport_tick runs per block inside tick_hook. */
        pendsv_start(0u);
        for (int i = 0; i < 1200; i++) {
            uint32_t blk = g_audio_block++;
            seq_la_audio_block(&g_la, blk);
            (void)seq_la_drain_cb(&g_la, blk, drain_cb, &blk, 256, NULL);
            if ((i & 3) == 3)
                (void)seq_la_pump_max(&g_la, SEQ_LA_BLOCKS, 8);
        }
        for (int i = 0; i < g_nev; i++) {
            if (g_evs[i].note == 60) n60++;
            if (g_evs[i].note == 72) n72++;
        }
        CHECK(n60 >= 1 && n72 >= 1,
              "seq-5b: fast-tempo multi-tick pump fires P002 Step 0 downbeat (note 72)");
    }
}

int main(void)
{
    CHECK(SEQ_LA_BLOCK_FRAMES == 64u, "test compiled with PLAY=1 (64-frame blocks)");
    test_cold_boot_first_play_and_spacing();
    test_audio_isr_preemption_and_stopped_resize();
    test_backward_locate_resets_step_play();
    test_step_play_track_step_helper();
    test_finite_song_end_stops_session();
    test_zero_tick_lag();
    test_clip_start_phase();
    test_live_seed_updates_rng_key();
    test_rotated_scale_exact();
    test_seq5b_fast_tempo_song_transition();
    printf("test_first_play: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
