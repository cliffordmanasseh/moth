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
static note_ev_t g_evs[128];
static int g_nev;

static void tick_hook(void *user, seq_la_t *la, uint32_t block, uint32_t tick)
{
    (void)user;
    step_play_run(&g_sp, la, proj_get(), block, tick);
}

static void drain_cb(void *user, const seq_event_t *ev)
{
    uint32_t blk = *(const uint32_t *)user;

    if (!ev) return;
    if ((ev->flags & SEQ_EVF_ON) && g_nev < 128) {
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

int main(void)
{
    CHECK(SEQ_LA_BLOCK_FRAMES == 64u, "test compiled with PLAY=1 (64-frame blocks)");
    test_cold_boot_first_play_and_spacing();
    test_audio_isr_preemption_and_stopped_resize();
    test_backward_locate_resets_step_play();
    test_step_play_track_step_helper();
    test_finite_song_end_stops_session();
    printf("test_first_play: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
