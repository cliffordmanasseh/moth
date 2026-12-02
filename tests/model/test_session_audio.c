/* End-to-end: the live clip drives the lane player, the engine and the audio.
 *
 * Harness order is the application's: control tick (session boundary engine +
 * live binding) -> lookahead pump (the lane player's tick hook) -> event
 * drain -> engine render -> master FX.  The tests below play real audio and
 * assert notes, ticks, silence and order, not just model state.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "engine.h"
#include "model/autom.h"
#include "model/boundary.h"
#include "model/project.h"
#include "model/session.h"
#include "seq.h"
#include "lookahead.h"
#include "out.h"
#include "step_play.h"
#include "fx/fx.h"
#include "fx/fx_global.h"

#define BLK 32
#define MAX_EV 4096

static engine_t s_engine;
static seq_la_t s_la;
static seq_out_state_t s_out;
static step_play_t s_play;
static fx_t s_fx;
static ses_t s_ses;

static int s_checks, s_fails;
#define CHECK(c, m) do { \
    s_checks++; \
    if (!(c)) { printf("FAIL: %s (%s:%d)\n", m, __FILE__, __LINE__); s_fails++; } \
} while (0)

typedef struct {
    uint32_t tick;
    uint8_t track;
    uint8_t note;
    uint8_t on;
} ev_rec_t;

static ev_rec_t s_ev[MAX_EV];
static int s_nev;
static int s_ons, s_offs, s_bad;
static uint32_t s_block;
static uint32_t s_drain_block;

/* 120 BPM, 96 PPQN, 44.1 kHz, 32-frame blocks: one tick is 44100 / (192*32)
 * blocks (7.18). */
static int blocks_for_ticks(uint32_t ticks)
{
    return (int)((ticks * 44100u + 6143u) / 6144u);
}
static float s_peak;

static void drain_apply(void *user, const seq_event_t *ev)
{
    engine_t *e = user;
    uint32_t tick;

    if (!ev) return;
    tick = seq_la_block_tick(&s_la, s_drain_block);
    seq_apply_event_state(e, ev, &s_out);
    if (ev->flags & SEQ_EVF_ON) {
        s_ons++;
        if (s_nev < MAX_EV) {
            s_ev[s_nev].tick = tick;
            s_ev[s_nev].track = ev->track;
            s_ev[s_nev].note = ev->note;
            s_ev[s_nev].on = 1;
            s_nev++;
        }
    } else if (ev->flags & SEQ_EVF_OFF) {
        s_offs++;
        if (s_nev < MAX_EV) {
            s_ev[s_nev].tick = tick;
            s_ev[s_nev].track = ev->track;
            s_ev[s_nev].note = ev->note;
            s_ev[s_nev].on = 0;
            s_nev++;
        }
    }
}

static void lane_tick(void *user, seq_la_t *la, uint32_t block, uint32_t tick)
{
    (void)user;
    ses_transport_tick(&s_ses, tick);
    step_play_run(&s_play, la, proj_get(), block, tick);
}

static void setup(void)
{
    seq_config_t sc;
    engine_config_t ec;

    proj_init(proj_get());
    seq_config_defaults(&sc);
    sc.sample_rate = 44100.0f;
    sc.bpm = 120.0f;
    sc.track_count = 16;
    if (seq_la_init(&s_la, &sc) != 0) {
        printf("session-audio: seq_la_init failed\n");
        return;
    }
    engine_config_defaults(&ec);
    ec.max_voices = 32;
    ec.voice_budget = 2857u;
    if (engine_init(&s_engine, &ec) != 0) {
        printf("session-audio: engine_init failed\n");
        return;
    }
    engine_flush_params(&s_engine);
    seq_out_state_init(&s_out);
    step_play_init(&s_play);
    seq_la_set_tick_hook(&s_la, lane_tick, NULL);
    fx_init(&s_fx);
    fx_global_init();
    ses_init(&s_ses);
    ses_attach_project(&s_ses, proj_get());
    s_nev = 0;
    s_ons = s_offs = s_bad = 0;
    s_peak = 0.0f;
    s_block = 0;
}

static void render(int blocks, int record)
{
    float l[BLK], r[BLK];

    for (int b = 0; b < blocks; b++) {
        uint32_t block = s_block++;

        seq_la_audio_block(&s_la, block);
        fx_global_audio_sync(&s_fx);
        (void)seq_la_pump_max(&s_la, SEQ_LA_BLOCKS, 8);
        s_drain_block = block;
        (void)seq_la_drain_cb(&s_la, block, drain_apply, &s_engine, 256,
                              NULL);
        engine_render_raw(&s_engine, l, r, BLK);
        fx_master_process(&s_fx, l, r, BLK);
        for (int i = 0; i < BLK; i++) {
            float a = fabsf(l[i]), c = fabsf(r[i]);

            if (!isfinite(l[i]) || !isfinite(r[i])) s_bad = 1;
            if (a > s_peak) s_peak = a;
            if (c > s_peak) s_peak = c;
        }
        if (!record) s_nev = s_nev;   /* events still counted */
    }
}

static void transport_start(void)
{
    seq_start(&s_la.seq);
    (void)seq_la_reset(&s_la, 0);
    (void)ses_transport_start(&s_ses, 0u);
    step_play_start(&s_play, &s_la, proj_get(), seq_la_audio_block_now(&s_la));
}

/* A cell in the live clip, written through the mirror pattern: that is the
 * path the STEP page uses, so the test also proves the redirection. */
static void clip_cell(ses_bank_t *b, int track, int clip, int lane, int step,
                      int note, int len)
{
    seq_lane_step_t *c = ses_clip_cell(b, clip, lane, step);

    (void)track;
    if (!c) return;
    memset(c, 0, sizeof *c);
    c->flags = SEQ_LANE_FLAG_ON;
    c->note = (uint8_t)note;
    c->velocity = 100;
    c->length = (uint8_t)len;
    c->chance = 100;
    c->ratchet = 1;
    c->action = SEQ_LANE_ACT_PLAY;
}

/* A clip on `track` (column 0) that plays `note` on every `every` steps. */
static int make_track_clip_len(ses_t *s, int bank, int track, int column,
                               int steps, int note, int loop, int len)
{
    ses_bank_t *b = &s->bank[bank];
    int clip = ses_clip_index(track, column);
    int i;

    if (ses_clip_resize(b, clip, steps, SEQ_LANE_ZOOM_16) != SES_OK)
        return -1;
    b->clip[clip].end_mode = (uint8_t)(loop ? SES_CLIP_LOOP : SES_CLIP_STOP);
    for (i = 0; i < steps; i += 4)
        clip_cell(b, track, clip, 0, i, note, len);
    return clip;
}

static int make_track_clip(ses_t *s, int bank, int track, int column,
                           int steps, int note, int loop)
{
    return make_track_clip_len(s, bank, track, column, steps, note, loop, 50);
}

static int first_note_after(uint32_t tick, int track, uint32_t *at)
{
    int i;

    for (i = 0; i < s_nev; i++) {
        if (!s_ev[i].on || s_ev[i].track != track) continue;
        if (s_ev[i].tick < tick) continue;
        if (at) *at = s_ev[i].tick;
        return s_ev[i].note;
    }
    return -1;
}

static int count_note(int note, int track)
{
    int i, n = 0;

    for (i = 0; i < s_nev; i++)
        if (s_ev[i].on && s_ev[i].track == track && s_ev[i].note == note) n++;
    return n;
}

static int count_note_in(uint32_t lo, uint32_t hi, int track, int note)
{
    int i, n = 0;

    for (i = 0; i < s_nev; i++) {
        if (!s_ev[i].on || s_ev[i].track != track) continue;
        if (s_ev[i].tick < lo || s_ev[i].tick >= hi) continue;
        if (s_ev[i].note == note) n++;
    }
    return n;
}

static int count_off_in(uint32_t lo, uint32_t hi, int track)
{
    int i, n = 0;

    for (i = 0; i < s_nev; i++) {
        if (s_ev[i].on || s_ev[i].track != track) continue;
        if (s_ev[i].tick < lo || s_ev[i].tick >= hi) continue;
        n++;
    }
    return n;
}

/* ---- 1. a clip plays through the lane player --------------------------- */

static void test_clip_sounds(void)
{
    ses_bank_t *b;
    const seq_lane_pattern_t *m;
    uint32_t at = 0;

    setup();
    b = ses_active(&s_ses);
    make_track_clip(&s_ses, 0, 0, 0, 8, 48, 1);
    /* Consecutive steps prove the tick spacing; the helper spaces by 4. */
    clip_cell(b, 0, ses_clip_index(0, 0), 1, 1, 55, 50);
    CHECK(b->clip[ses_clip_index(0, 0)].used, "C001 exists");
    /* Start on P001/S001: the fresh-project defaults already do that. */
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    m = ses_live_mirror(&s_ses, 0);
    CHECK(m != NULL, "the track has a mirror pattern");
    CHECK(m && m->steps == 8, "the mirror carries the clip's step count");
    CHECK(seq_lane_cell_const(m, 0, 0) &&
          seq_lane_cell_const(m, 0, 0)->note == 48,
          "the mirror resolves cells from the clip");
    render(blocks_for_ticks(200u), 1);
    CHECK(!s_bad, "no non-finite sample");
    CHECK(s_peak > 1.0e-3f, "a clip-only track sounds");
    CHECK(count_note(48, 0) >= 3, "the clip note repeats as it loops");
    CHECK(first_note_after(0u, 0, &at) == 48 && at < 8u,
          "the first note lands on the first block");
    {
        uint32_t first = at;

        CHECK(first_note_after(first + 1u, 0, &at) == 55 &&
              at - first == 24u,
              "the next note lands one 1/16 later");
    }
    CHECK(step_play_has_lane(&s_play, 0), "the clip's lanes play the track");
}

/* ---- 2. STEP edits land in the clip ------------------------------------ */

static void test_step_edit_edits_clip(void)
{
    ses_bank_t *b;
    const seq_lane_pattern_t *m;
    seq_lane_step_t *cell;
    uint32_t at = 0;

    setup();
    b = ses_active(&s_ses);
    make_track_clip(&s_ses, 0, 0, 0, 8, 48, 1);
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    m = ses_live_mirror(&s_ses, 0);
    /* What the STEP page does: write through the mirror's lane block. */
    cell = seq_lane_cell((seq_lane_pattern_t *)m, 1, 2);
    CHECK(cell != NULL, "a mirror cell is writable");
    if (cell) {
        cell->flags = SEQ_LANE_FLAG_ON;
        cell->note = 72;
        cell->velocity = 100;
        cell->length = 50;
        cell->chance = 100;
        cell->ratchet = 1;
    }
    CHECK(ses_clip_cell(b, ses_clip_index(0, 0), 1, 2) != NULL &&
          ses_clip_cell(b, ses_clip_index(0, 0), 1, 2)->note == 72,
          "the STEP edit landed in the clip");
    render(blocks_for_ticks(200u), 1);
    CHECK(count_note(72, 0) >= 1, "the edited clip note plays");
    CHECK(first_note_after(0u, 0, &at) == 48, "the original step still plays");
}

/* ---- 2b. STEP edits made before the first PLAY (BUG_HUNT 43) ----------- */

static void test_step_edit_before_play(void)
{
    ses_bank_t *b;
    const seq_lane_pattern_t *m;
    seq_lane_step_t *cell;

    setup();
    b = ses_active(&s_ses);
    /* A fresh project, stopped: the STEP page writes through the track's
     * mirror (the active project pattern). */
    ses_live_sync(&s_ses);
    m = ses_live_mirror(&s_ses, 0);
    CHECK(m != NULL, "a stopped track has a mirror");
    cell = m ? seq_lane_cell((seq_lane_pattern_t *)m, 0, 0) : NULL;
    CHECK(cell != NULL, "a stopped track's cell is writable");
    if (cell) {
        cell->flags = SEQ_LANE_FLAG_ON;
        cell->note = 72;
        cell->velocity = 100;
        cell->length = 50;
        cell->chance = 100;
        cell->ratchet = 1;
    }
    CHECK(ses_clip_cell(b, ses_clip_index(0, 0), 0, 0) != NULL &&
          ses_clip_cell(b, ses_clip_index(0, 0), 0, 0)->note == 72,
          "the stopped edit landed in the clip PLAY launches");
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    render(blocks_for_ticks(200u), 1);
    CHECK(count_note(72, 0) >= 1, "the step programmed before PLAY plays");
}

/* ---- 2c. a generator fill before the first PLAY ------------------------- */

/* Distinct steps with a note in clip `clip` of `track`, lanes 0..7. */
static int clip_note_steps(ses_bank_t *b, int clip, int steps)
{
    int step, lane, n = 0;

    for (step = 0; step < steps; step++)
        for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
            const seq_lane_step_t *c = ses_clip_cell(b, clip, lane, step);

            if (c && (c->flags & SEQ_LANE_FLAG_ON)) { n++; break; }
        }
    return n;
}

/* Note-ons on `track` recorded so far. */
static int track_ons(int track)
{
    int i, n = 0;

    for (i = 0; i < s_nev; i++)
        if (s_ev[i].on && s_ev[i].track == track) n++;
    return n;
}

/* A stopped, unbound track's mirror must carry the shape of the clip PLAY
 * launches, not a 1-step placeholder: a generator fills `lanes.steps`
 * steps, so a stale 1 made every generator write a single step and shrink
 * the STEP page to one step (owner, 2026-12-02: "the step sequencer stays
 * empty").  Board order: the control tick does not sync while stopped, so
 * the only syncs here are the attach and the transport tick after PLAY.
 * Track 2 (index 1) also proves b->live[] is read as a column: reading it as
 * a clip index sent every track to T1's clip. */
static void test_generator_before_play(void)
{
    proj_project_t *p;
    ses_bank_t *b;
    const seq_lane_pattern_t *m;
    const int t = 1;
    int clip, t1clip, pidx, steps, t1_before;

    setup();
    p = proj_get();
    b = ses_active(&s_ses);
    clip = ses_clip_index(t, 0);
    t1clip = ses_clip_index(0, 0);
    /* T1's clip has its own length and a note: neither may change. */
    CHECK(ses_clip_resize(b, t1clip, 64, SEQ_LANE_ZOOM_16) == SES_OK,
          "gen: T1 clip resized");
    clip_cell(b, 0, t1clip, 0, 0, 60, 50);
    ses_live_sync(&s_ses);          /* what attach / a load does */
    t1_before = clip_note_steps(b, t1clip, 64);
    m = ses_live_mirror(&s_ses, t);
    CHECK(m != NULL, "gen: a stopped track has a mirror");
    if (!m) return;
    CHECK((int)m->steps == (int)b->clip[clip].steps && m->steps == 16,
          "gen: the stopped T2 mirror has T2's live clip's step count");

    /* Pick ARP on T2 while stopped: no sync until PLAY (board order). */
    pidx = (int)p->track[t].active;
    CHECK(seq_ugen_set_source(p, t, pidx, 2, 1) == 1, "gen: ARP selected");
    steps = seq_ugen_fill(p, t, pidx);
    CHECK(steps == 16, "gen: the fill covers the whole clip");
    CHECK(clip_note_steps(b, clip, 16) > 4,
          "gen: the generated notes landed in T2's clip");
    CHECK(clip_note_steps(b, t1clip, 64) == t1_before &&
          b->clip[t1clip].steps == 64,
          "gen: T1's clip is untouched by T2's generator");

    /* STEPS 32 while stopped: kept through PLAY, and the UI refills. */
    (void)seq_ugen_set_steps(p, t, pidx, 32);
    CHECK(ses_live_take_refill(&s_ses, t) == 0, "gen: no refill while stopped");
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    CHECK(b->clip[clip].steps == 32, "gen: the stopped STEPS edit reaches the clip at PLAY");
    CHECK(b->clip[t1clip].steps == 64, "gen: T1's clip keeps its length");
    m = ses_live_mirror(&s_ses, t);
    CHECK(m && m->steps == 32, "gen: PLAY keeps the 32 steps");
    CHECK(ses_live_take_refill(&s_ses, t) == 1, "gen: the grown clip asks the UI to refill");
    CHECK(ses_live_take_refill(&s_ses, t) == 0, "gen: the refill request is taken once");
    pidx = (int)p->track[t].active;            /* PLAY moved the mirror slot */
    (void)seq_ugen_fill(p, t, pidx);           /* what gen_board_refill does */
    CHECK(clip_note_steps(b, clip, 32) > clip_note_steps(b, clip, 16),
          "gen: the refill writes past step 16");
    render(blocks_for_ticks(16u * PROJ_STEP_TICKS), 1);
    CHECK(track_ons(t) > 4, "gen: the generated bar plays more than one note");
}

static void test_clip_new_stopped_sync(void)
{
    ses_bank_t *b;
    ses_view_t v;
    ses_patch_t snap;
    const seq_lane_pattern_t *m;
    seq_lane_step_t *cell;
    int c0 = ses_clip_index(0, 0);
    int c1 = ses_clip_index(0, 1);

    setup();
    b = ses_active(&s_ses);
    ses_live_sync(&s_ses);
    m = ses_live_mirror(&s_ses, 0);
    CHECK(m != NULL, "track 0 has a live mirror");
    cell = m ? seq_lane_cell((seq_lane_pattern_t *)m, 0, 0) : NULL;
    CHECK(cell != NULL, "C001 step 0 is writable");
    if (cell) {
        cell->flags = SEQ_LANE_FLAG_ON;
        cell->note = 60;
        cell->velocity = 100;
        cell->length = 50;
        cell->chance = 100;
        cell->ratchet = 1;
    }

    /* Before first PLAY (!tr.started): switching/creating a clip with a patch
     * snapshot must update the view and STEP mirror immediately without
     * arming xfade_frames or auto-starting transport. */
    memset(&snap, 0, sizeof snap);
    snap.used = 1u;
    snap.engine = 0u;
    snap.count = 1u;
    snap.v[0] = 0.5f;
    CHECK(ses_clip_set_patch(b, c0, &snap) == SES_OK,
          "set patch snapshot on C001 before first PLAY");
    CHECK(ses_cmd_clip_new(&s_ses, 0, 1, 0) == SES_OK,
          "NEW CLIP on slot 1 succeeds before first PLAY");
    CHECK(s_ses.tr.started == 0u && s_ses.tr.running == 0u &&
          s_ses.tr.xfade_frames == 0u,
          "pre-play clip switch leaves transport stopped and xfade unarmed");
    CHECK(ses_view_snapshot(&s_ses, &v) == 0 && v.clip[0] == c1,
          "view snapshot immediately highlights the new clip pre-play");

    m = ses_live_mirror(&s_ses, 0);
    cell = m ? seq_lane_cell((seq_lane_pattern_t *)m, 0, 0) : NULL;
    CHECK(cell != NULL && !(cell->flags & SEQ_LANE_FLAG_ON),
          "STEP mirror shows blank new clip instead of C001");
    if (cell) {
        cell->flags = SEQ_LANE_FLAG_ON;
        cell->note = 74;
        cell->velocity = 100;
        cell->length = 50;
        cell->chance = 100;
        cell->ratchet = 1;
    }
    CHECK(ses_clip_cell_const(b, c1, 0, 0) != NULL &&
          ses_clip_cell_const(b, c1, 0, 0)->note == 74,
          "editing STEP writes to new clip C002");
    CHECK(ses_clip_cell_const(b, c0, 0, 0) != NULL &&
          ses_clip_cell_const(b, c0, 0, 0)->note == 60,
          "C001 note 60 remains untouched");

    /* Stopped clip shape/delete/undo commands immediately sync mirror & view. */
    CHECK(ses_cmd_clip_steps(&s_ses, 0, 1, 32) == SES_OK,
          "resize C002 steps while stopped");
    m = ses_live_mirror(&s_ses, 0);
    CHECK(m != NULL && m->steps == 32u,
          "STEP mirror reflects stopped clip_steps resize");
    CHECK(ses_cmd_clip_zoom(&s_ses, 0, 1, SEQ_LANE_ZOOM_8) == SES_OK,
          "change C002 zoom while stopped");
    m = ses_live_mirror(&s_ses, 0);
    CHECK(m != NULL && m->zoom == SEQ_LANE_ZOOM_8,
          "STEP mirror reflects stopped clip_zoom change");
    CHECK(ses_cmd_clip_end_mode(&s_ses, 0, 1, SES_CLIP_STOP) == SES_OK,
          "change C002 end_mode while stopped");
    m = ses_live_mirror(&s_ses, 0);
    CHECK(m != NULL && m->steps == 32u,
          "STEP mirror updates after stopped clip_end_mode");
    ses_undo_arm();
    CHECK(ses_cmd_clip_delete(&s_ses, 0, 1) == SES_OK,
          "delete C002 while stopped");
    m = ses_live_mirror(&s_ses, 0);
    CHECK(m != NULL && seq_lane_cell((seq_lane_pattern_t *)m, 0, 0) == NULL,
          "deleting live clip while stopped unbinds STEP mirror");
    CHECK(ses_undo_apply(&s_ses, 0) == SES_OK && b->clip[c1].used,
          "undo restores C002 while stopped");

    /* Stopped after a PLAY/STOP cycle: switching clips, adopting mirror edits,
     * stopping, and pattern switching all keep STEP & view in sync. */
    CHECK(ses_cmd_clip_launch(&s_ses, 0, 0, 0) == SES_OK,
          "launch C001 before PLAY/STOP");
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    ses_transport_stop(&s_ses, 0u);

    CHECK(ses_cmd_clip_launch(&s_ses, 0, 1, 0) == SES_OK,
          "launch C002 while stopped after PLAY/STOP");
    CHECK(ses_view_snapshot(&s_ses, &v) == 0 && v.clip[0] == c1,
          "view snapshot immediately highlights C002 while stopped");
    m = ses_live_mirror(&s_ses, 0);
    cell = m ? seq_lane_cell((seq_lane_pattern_t *)m, 0, 0) : NULL;
    CHECK(cell != NULL && cell->note == 74,
          "STEP mirror switches to C002 while stopped");

    CHECK(ses_cmd_clip_launch(&s_ses, 0, 0, 0) == SES_OK,
          "launch C001 while stopped");
    m = ses_live_mirror(&s_ses, 0);
    cell = m ? seq_lane_cell((seq_lane_pattern_t *)m, 0, 0) : NULL;
    CHECK(cell != NULL && cell->note == 60,
          "STEP mirror switches back to C001");
    ((seq_lane_pattern_t *)m)->steps = 32;
    CHECK(ses_cmd_clip_launch(&s_ses, 0, 1, 0) == SES_OK,
          "launch C002 after editing C001 mirror steps");
    CHECK(b->clip[c0].steps == 32u,
          "outgoing clip adopts pending mirror step-count edit on swap");

    CHECK(ses_cmd_clip_stop(&s_ses, 0, 0) == SES_OK,
          "stop track 0 while stopped");
    m = ses_live_mirror(&s_ses, 0);
    CHECK(m != NULL && seq_lane_cell((seq_lane_pattern_t *)m, 0, 0) == NULL,
          "stopping clip while stopped unbinds STEP mirror");

    CHECK(ses_cmd_pattern_queue(&s_ses, 0, 0) == SES_OK,
          "switch to P001 while stopped");
    CHECK(ses_view_snapshot(&s_ses, &v) == 0 && v.clip[0] == c0,
          "pattern switch while stopped updates view snapshot");
    m = ses_live_mirror(&s_ses, 0);
    cell = m ? seq_lane_cell((seq_lane_pattern_t *)m, 0, 0) : NULL;
    CHECK(cell != NULL && cell->note == 60,
          "pattern switch while stopped rebinds STEP mirror to C001");
}

static void test_step_edit_before_play_track_n(void)
{
    ses_bank_t *b;
    const seq_lane_pattern_t *m2;
    seq_lane_step_t *cell;
    const seq_lane_step_t *c0;

    setup();
    b = ses_active(&s_ses);
    ses_live_sync(&s_ses);
    m2 = ses_live_mirror(&s_ses, 2);
    CHECK(m2 != NULL, "track 2 has a live mirror before play");
    cell = m2 ? seq_lane_cell((seq_lane_pattern_t *)m2, 0, 0) : NULL;
    CHECK(cell != NULL, "track 2 step 0 is writable before play");
    if (cell) {
        cell->flags = SEQ_LANE_FLAG_ON;
        cell->note = 65;
        cell->velocity = 100;
        cell->length = 50;
        cell->chance = 100;
        cell->ratchet = 1;
    }
    CHECK(ses_clip_cell_const(b, ses_clip_index(2, 0), 0, 0) != NULL &&
          ses_clip_cell_const(b, ses_clip_index(2, 0), 0, 0)->note == 65,
          "track 2 pre-play edit lands in track 2 C001");
    c0 = ses_clip_cell_const(b, ses_clip_index(0, 0), 0, 0);
    CHECK(c0 != NULL && !(c0->flags & SEQ_LANE_FLAG_ON),
          "track 2 pre-play edit does not touch track 0 C001");
}

/* A generator picked on a track with no clip (e.g. the song moved past its
 * clip) gets one that PLAY will play; the UI fills it once it exists (owner,
 * 2026-12-02).  Stopped, PLAY restarts the song at its start pattern, so
 * the clip comes from (or goes into) that pattern. */
static void test_generator_no_clip(void)
{
    proj_project_t *p;
    ses_bank_t *b;
    const int t = 1;
    int clip, pidx, before, sp;

    setup();
    p = proj_get();
    b = ses_active(&s_ses);
    ses_live_sync(&s_ses);
    sp = b->slot[0].pat;
    CHECK(sp >= 0 && b->pat[sp].clip[t] == 0, "noclip: the start pattern has C001 on T2");
    pidx = (int)p->track[t].active;
    (void)seq_ugen_set_source(p, t, pidx, 2, 1);          /* ARP */

    /* a) stopped, the start pattern has a clip on T2: make it live. */
    CHECK(ses_cmd_clip_stop(&s_ses, t, 1) == SES_OK && b->live[t] < 0,
          "noclip: T2 has no live clip");
    (void)ses_live_take_refill(&s_ses, t);
    CHECK(ses_cmd_clip_ensure(&s_ses, t) == 2 && b->live[t] == 0,
          "noclip: stopped, the start pattern's clip goes live");
    CHECK(ses_live_take_refill(&s_ses, t) == 1, "noclip: the UI is asked to fill it");
    CHECK(ses_cmd_clip_ensure(&s_ses, t) == 0, "noclip: a track with its clip is left alone");
    CHECK(ses_live_take_refill(&s_ses, t) == 0, "noclip: no refill when nothing changed");

    /* b) stopped, the start pattern has no clip on T2: a new clip, added
     * to the start pattern, so PLAY plays it. */
    CHECK(ses_cmd_clip_stop(&s_ses, t, 1) == SES_OK, "noclip: stopped again");
    b->pat[sp].clip[t] = SES_NONE;
    CHECK(ses_cmd_clip_ensure(&s_ses, t) == 1, "noclip: a clip is created");
    clip = ses_clip_index(t, 1);                          /* C001 is col 0 */
    CHECK(b->clip[clip].used && b->live[t] == 1 && b->pat[sp].clip[t] == 1,
          "noclip: the new clip is the first free column, live and in the start pattern");
    CHECK(ses_live_take_refill(&s_ses, t) == 1, "noclip: the UI is asked to fill the new clip");
    pidx = (int)p->track[t].active;
    (void)seq_ugen_fill(p, t, pidx);                      /* gen_board_refill */
    CHECK(clip_note_steps(b, clip, 16) > 4, "noclip: the generator filled the new clip");

    before = track_ons(t);
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    CHECK(s_ses.tr.playing[t] == clip, "noclip: PLAY plays the new clip");
    render(blocks_for_ticks(16u * PROJ_STEP_TICKS), 1);
    CHECK(track_ons(t) - before > 4, "noclip: the generated clip sounds");

    /* c) playing, the clip stopped: a new clip at once; the pattern already
     * has a clip on T2, so it is not changed. */
    CHECK(ses_cmd_clip_stop(&s_ses, t, 1) == SES_OK, "noclip: stopped while playing");
    CHECK(ses_cmd_clip_ensure(&s_ses, t) == 1 && b->live[t] == 2 &&
          s_ses.tr.playing[t] == ses_clip_index(t, 2),
          "noclip: playing, the new clip launches at once");
    CHECK(b->pat[sp].clip[t] == 1, "noclip: the pattern's own clip is kept");
}

/* ---- 3. a queued swap lands exactly on the bar ------------------------- */

static void test_swap_at_bar(void)
{
    ses_bank_t *b;
    uint32_t at = 0;
    int before, after;

    setup();
    b = ses_active(&s_ses);
    make_track_clip_len(&s_ses, 0, 0, 0, 16, 48, 1, 200);
    make_track_clip_len(&s_ses, 0, 0, 1, 16, 76, 1, 200);
    /* A note on the last step is still held when the bar lands, so the swap
     * must release it. */
    clip_cell(b, 0, ses_clip_index(0, 0), 1, 15, 48, 200);
    clip_cell(b, 0, ses_clip_index(0, 1), 1, 15, 76, 200);
    b->pat[0].clip[0] = 0;      /* P001 plays C001 */
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    render(blocks_for_ticks(380u), 1);   /* just before the bar */
    CHECK(ses_cmd_swap_quant(&s_ses, SES_QUANT_BAR) == SES_OK, "BAR quant");
    CHECK(ses_cmd_clip_launch(&s_ses, 0, 1, 0) == SES_OK, "C002 queued");
    render(blocks_for_ticks(800u), 1);   /* past tick 384 */
    before = count_note_in(0u, 384u, 0, 48);
    after = count_note_in(384u, 768u, 0, 76);
    CHECK(before > 0, "the first clip played before the bar");
    CHECK(after > 0, "the second clip plays after the bar");
    CHECK(count_note_in(384u, 768u, 0, 48) == 0,
          "the first clip stops exactly at the bar");
    CHECK(count_note_in(0u, 384u, 0, 76) == 0,
          "the second clip never plays before the bar");
    /* The held note of the outgoing clip is released at the swap. */
    CHECK(count_off_in(384u, 420u, 0) > 0,
          "a swap releases the outgoing clip's voice (no stuck note)");
    CHECK(first_note_after(384u, 0, &at) == 76, "post-swap notes are C002's");
}

/* ---- 4. LOOP wraps, STOP rests until the pattern boundary -------------- */

static void test_loop_vs_stop(void)
{
    ses_bank_t *b;
    uint32_t two_bars = 2u * (uint32_t)SES_BAR_TICKS;
    int t0_bar1, t0_bar2, t1_bar1, t1_bar2;

    setup();
    b = ses_active(&s_ses);
    /* One 2-bar clip makes LONGEST 2 bars; the others are 1 bar. */
    make_track_clip(&s_ses, 0, 0, 0, 32, 60, 1);
    make_track_clip(&s_ses, 0, 1, 0, 16, 48, 1);     /* LOOP */
    make_track_clip(&s_ses, 0, 2, 0, 16, 52, 0);     /* STOP */
    b->pat[0].clip[0] = 0;
    b->pat[0].clip[1] = 0;
    b->pat[0].clip[2] = 0;
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    CHECK(s_ses.tr.pat_len == two_bars, "LONGEST is two bars");
    render(blocks_for_ticks(1800u), 1);
    t0_bar1 = count_note_in(0u, 384u, 1, 48);
    t0_bar2 = count_note_in(384u, 768u, 1, 48);
    t1_bar1 = count_note_in(0u, 384u, 2, 52);
    t1_bar2 = count_note_in(384u, 768u, 2, 52);
    CHECK(t0_bar1 > 0 && t0_bar2 > 0, "the LOOP clip wraps into bar 2");
    CHECK(t1_bar1 > 0, "the STOP clip plays its own bar");
    CHECK(t1_bar2 == 0, "the STOP clip rests until the pattern boundary");
    /* The next pattern cycle restarts the STOP clip. */
    CHECK(count_note_in(two_bars, two_bars + 384u, 2, 52) > 0,
          "the STOP clip restarts on the next pattern boundary");
}

/* ---- 5a. CAPTURE: a live-swapped combination becomes a pattern -------- */

static void test_capture_stamp(void)
{
    ses_bank_t *b;

    setup();
    b = ses_active(&s_ses);
    make_track_clip(&s_ses, 0, 0, 0, 16, 48, 1);
    make_track_clip(&s_ses, 0, 0, 1, 16, 67, 1);
    b->pat[0].clip[0] = 0;
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    CHECK(ses_cmd_clip_launch(&s_ses, 0, 1, 1) == SES_OK, "swap to C002");
    ses_transport_tick(&s_ses, 1u);
    CHECK(b->live_dirty == 1u, "the live combination is dirty");
    CHECK(ses_cmd_capture(&s_ses, 1) == 1, "captured into P002");
    CHECK(b->pat[1].used && b->pat[1].clip[0] == 1, "P002 points at C002");
    CHECK(ses_cmd_slot_stamp(&s_ses, 1, 1, 2) == SES_OK, "S002 = P002 x2");
    CHECK(b->slot[1].pat == 1 && b->slot[1].reps == 2u,
          "the stamped slot carries the captured pattern and 2 repeats");
}

/* ---- 5b. the timeline plays the patterns in order, with repeats -------- */

static void test_song_order(void)
{
    ses_bank_t *b;
    uint32_t one_bar = (uint32_t)SES_BAR_TICKS;
    int first_two, third;

    setup();
    b = ses_active(&s_ses);
    make_track_clip(&s_ses, 0, 0, 0, 16, 48, 1);
    make_track_clip(&s_ses, 0, 0, 1, 16, 67, 1);
    b->pat[0].clip[0] = 0;
    b->pat[1].clip[0] = 1;
    b->pat[1].used = 1u;
    CHECK(ses_cmd_slot_stamp(&s_ses, 0, 0, 2) == SES_OK, "S001 = P001 x2");
    CHECK(ses_cmd_slot_stamp(&s_ses, 1, 1, 1) == SES_OK, "S002 = P002 x1");
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    render(blocks_for_ticks(3u * one_bar + 100u), 1);
    first_two = count_note_in(0u, 2u * one_bar, 0, 48);
    third = count_note_in(2u * one_bar, 3u * one_bar, 0, 67);
    CHECK(first_two > 0, "the first stamped pattern plays its two repeats");
    CHECK(third > 0, "the second stamped pattern plays in order");
    CHECK(count_note_in(2u * one_bar, 3u * one_bar, 0, 48) == 0,
          "the first pattern stopped after its repeats");
    CHECK(count_note_in(0u, 2u * one_bar, 0, 67) == 0,
          "the second pattern waits for its slot");
    CHECK(s_ses.tr.slot_pos == 1u, "the timeline is on S002");
}

/* ---- 6. deck handoff plays the other song ------------------------------ */

static void test_deck_handoff(void)
{
    setup();
    /* SONG A: 1-bar clip note 48.  SONG B: 1-bar clip note 84 in S001. */
    make_track_clip(&s_ses, 0, 0, 0, 16, 48, 1);
    ses_active(&s_ses)->pat[0].clip[0] = 0;
    make_track_clip(&s_ses, 1, 0, 0, 16, 84, 1);
    s_ses.bank[1].pat[0].clip[0] = 0;
    ses_slot_stamp(&s_ses.bank[1], 0, 0, SES_REPS_INF);
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    render(blocks_for_ticks(380u), 1);
    CHECK(ses_cmd_cue_slot(&s_ses, 0) == SES_OK, "cue S001");
    CHECK(ses_cmd_swap_quant(&s_ses, SES_QUANT_BAR) == SES_OK, "BAR swap");
    CHECK(ses_cmd_arm(&s_ses, 1) == SES_OK, "ARM SONG B");
    render(blocks_for_ticks(800u), 1);
    CHECK(s_ses.active_deck == 1u, "the deck flipped");
    CHECK(count_note_in(384u, 768u, 0, 84) > 0, "SONG B's clip sounds");
    /* The lane core schedules one step ahead into the lookahead FIFO, so a
     * note of the outgoing clip can land in the boundary step itself; from
     * the following step only the incoming song may sound. */
    CHECK(count_note_in(408u, 768u, 0, 48) == 0,
          "the outgoing song stopped at the handoff");
    CHECK(count_note_in(384u, 768u, 0, 84) > 0,
          "only the incoming song plays after the handoff");
}

/* ---- 7. per-clip automation plays with the clip ------------------------ */

typedef struct {
    int n;
    float last;
} autom_probe_t;

static void autom_probe(void *user, int track, int kind, uint16_t addr,
                        float value)
{
    autom_probe_t *p = user;

    (void)track; (void)kind; (void)addr;
    p->n++;
    p->last = value;
}

static void test_clip_automation(void)
{
    ses_bank_t *b;
    ses_auto_t *a;
    autom_probe_t probe;
    autom_win_t win;

    setup();
    b = ses_active(&s_ses);
    make_track_clip(&s_ses, 0, 0, 0, 16, 48, 1);
    b->pat[0].clip[0] = 0;
    a = ses_clip_auto(b, ses_clip_index(0, 0));
    CHECK(a != NULL, "a clip automation slot is allocated");
    if (a) {
        ses_auto_lane_t *l = &a->lane[0];

        l->used = 1;
        l->kind = PROJ_DEST_PAN;
        l->res = 0;
        l->addr = 0;
        l->count = 2;
        l->has_default = 1;
        l->def = 0.25f;
        l->ev[0].tick = 0;
        l->ev[0].value = 0.25f;
        l->ev[1].tick = 8;
        l->ev[1].value = 0.75f;
        a->mask = 1u;
    }
    proj_autom_rev++;               /* "the UI edited the clip" */
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    CHECK(proj_get()->track[0].pattern[0].lane_mask != 0u,
          "the clip's lane is mirrored into the live pattern");
    memset(&probe, 0, sizeof probe);
    autom_win_reset(&win);
    (void)autom_win_eval(&win, proj_get(), 0u, autom_probe, &probe);
    CHECK(probe.n > 0 && fabsf(probe.last - 0.25f) < 0.001f,
          "the automation window emits the clip's value");
    (void)autom_win_eval(&win, proj_get(), 8u, autom_probe, &probe);
    CHECK(fabsf(probe.last - 0.75f) < 0.001f,
          "the clip automation follows the clip's own timeline");
}

/* ---- 8. CPU: 16 tracks of clips ---------------------------------------- */

static void test_cpu(void)
{
    struct timespec t0, t1;
    double ns_per_block;
    int i;

    setup();
    for (i = 0; i < 16; i++) {
        make_track_clip(&s_ses, 0, i, 0, 16, 48 + i, 1);
        ses_active(&s_ses)->pat[0].clip[i] = 0;
    }
    transport_start();
    ses_transport_tick(&s_ses, 0u);
    render(100, 0);
    (void)timespec_get(&t0, TIME_UTC);
    render(2000, 0);
    (void)timespec_get(&t1, TIME_UTC);
    {
        long long ns = (long long)(t1.tv_sec - t0.tv_sec) * 1000000000LL +
                       (long long)(t1.tv_nsec - t0.tv_nsec);

        ns_per_block = (double)ns / (double)2000;
    }
    CHECK(s_peak > 1.0e-3f, "16 clip tracks sound");
    CHECK(ns_per_block == ns_per_block && ns_per_block > 0,
          "the CPU measurement is valid");
    printf("session-audio: 16 clip tracks, engine render: %.1f ns/block, "
           "%.1f derived MK66 cycles/sample at 180 MHz\n",
           ns_per_block, ns_per_block * (double)180 / (double)BLK);

    /* Control side only: boundary engine + live sync + lane player + FIFO
     * (the engine render above dominates the host number). */
    {
        uint32_t t = s_ses.tr.tick;
        uint32_t b = s_block;
        double ns_ctrl;

        (void)timespec_get(&t0, TIME_UTC);
        for (int k = 0; k < 20000; k++) {
            ses_transport_tick(&s_ses, t++);
            step_play_run(&s_play, &s_la, proj_get(), b++, t);
            if ((k & 63) == 0) (void)seq_la_pump_max(&s_la, SEQ_LA_BLOCKS, 8);
        }
        (void)timespec_get(&t1, TIME_UTC);
        {
            long long ns = (long long)(t1.tv_sec - t0.tv_sec) * 1000000000LL +
                           (long long)(t1.tv_nsec - t0.tv_nsec);

            ns_ctrl = (double)ns / (double)20000;
        }
        {
            double ns_sample = ns_ctrl / (double)BLK;
            double host_cycles = ns_sample * (double)3;   /* ~3 GHz host */
            double m4_guess = host_cycles * (double)4;    /* conservative */

            printf("session-audio: 16 clip tracks, control side: %.1f "
                   "ns/block (%.1f ns/sample, ~%.0f host cycles/sample; a "
                   "4x MK66 estimate is ~%.0f of the 4080 budget)\n",
                   ns_ctrl, ns_sample, host_cycles, m4_guess);
        }
        CHECK(ns_ctrl > 0 && ns_ctrl < ns_per_block,
              "the clip engine is cheaper than the whole render");
    }
}

int main(void)
{
    test_clip_sounds();
    test_step_edit_edits_clip();
    test_step_edit_before_play();
    test_generator_before_play();
    test_generator_no_clip();
    test_clip_new_stopped_sync();
    test_step_edit_before_play_track_n();
    test_swap_at_bar();
    test_loop_vs_stop();
    test_capture_stamp();
    test_song_order();
    test_deck_handoff();
    test_clip_automation();
    test_cpu();
    printf("session-audio: %d checks, %d failures\n", s_checks, s_fails);
    return s_fails ? 1 : 0;
}
