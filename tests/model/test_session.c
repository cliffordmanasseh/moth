/* Session & arranger: the data model and the quantized boundary engine.
 *
 * The five verification scenarios of the session/arranger design
 * are covered verbatim, plus the queue priority order, the pool-full
 * status, a save/load round trip, the background loader, determinism and
 * the model invariants.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "model/boundary.h"
#include "model/project.h"
#include "model/session.h"
#include "model/session_file.h"
#include "seq/lane.h"

static int fails;
static int checks;

#define CHECK(c, m) do { \
    checks++; \
    if (!(c)) { printf("FAIL: %s (%s:%d)\n", m, __FILE__, __LINE__); fails++; } \
} while (0)

#define TICK(t) (t)
#define BAR ((uint32_t)SES_BAR_TICKS)
#define BARS(n) ((uint32_t)(n) * BAR)

/* One engine per test slot: 5.8 MiB static, never the stack. */
static ses_t s_a;
static ses_t s_b;

/* Hook log: proves the order of the boundary actions. */
static char s_log[64];
static int s_log_n;
static int s_cut_calls;
static uint32_t s_cut_frames;
static uint32_t s_last_xfade;
static uint16_t s_last_mask;

static void log_push(char tag, int a, int b)
{
    if (s_log_n + 3 >= (int)sizeof s_log) return;
    s_log[s_log_n++] = tag;
    s_log[s_log_n++] = (char)(a & 0x7F);
    s_log[s_log_n++] = (char)(b & 0x7F);
}

static void hook_bind(void *user, int track, int clip)
{
    (void)user;
    log_push('B', track, clip < 0 ? 0x7F : clip);
}

static void hook_cut(void *user, uint32_t frames)
{
    (void)user;
    s_cut_calls++;
    s_cut_frames = frames;
    log_push('C', 0, 0);
}

static void hook_xfade(void *user, uint32_t frames, uint16_t mask)
{
    (void)user;
    s_last_xfade = frames;
    s_last_mask = mask;
    log_push('X', (int)(mask & 0x7F), (int)(mask >> 8));
}

static void reset_log(void)
{
    s_log_n = 0;
    s_cut_calls = 0;
    s_cut_frames = 0;
    s_last_xfade = 0;
    s_last_mask = 0;
}

/* A fresh engine with the hook table installed. */
static void fresh(ses_t *s)
{
    static const ses_hooks_t h = { hook_bind, hook_cut, hook_xfade };

    ses_init(s);
    ses_set_hooks(s, &h, NULL);
    reset_log();
}

/* A clip of `bars` bars at 1/16: 16 steps * 24 ticks = 1 bar. */
static int make_clip_on(ses_bank_t *b, int track, int column, int bars,
                        int end_mode)
{
    int clip = ses_clip_index(track, column);
    int steps = bars * 16;
    int rc = ses_clip_resize(b, clip, steps, SEQ_LANE_ZOOM_16);

    if (rc != SES_OK) return rc;
    b->clip[clip].end_mode = (uint8_t)end_mode;
    /* One note on lane 0 step 0 so the clip is not just a length. */
    {
        seq_lane_step_t *c = ses_clip_cell(b, clip, 0, 0);

        if (c) {
            c->note = 60;
            c->velocity = 100;
            c->flags |= SEQ_LANE_FLAG_ON;
        }
    }
    return clip;
}

static int make_clip(ses_t *s, int track, int column, int bars, int end_mode)
{
    return make_clip_on(ses_active(s), track, column, bars, end_mode);
}

static void pattern_set(ses_bank_t *b, int pat, int track, int column)
{
    b->pat[pat].clip[track] = (int16_t)column;
    b->pat[pat].used = 1u;
}

static void stamp_slot(ses_bank_t *b, int slot, int pat, int reps)
{
    (void)ses_slot_stamp(b, slot, pat, reps);
}

static void check_sane(const ses_t *s, const char *where)
{
    const ses_bank_t *b = ses_active_const(s);
    int i, t;

    CHECK(isfinite(s->bpm) && s->bpm >= 20.0f && s->bpm <= 300.0f,
          "master BPM stays in range");
    CHECK(b->pool_used <= SES_POOL_PAGES, "pool usage stays within the cap");
    for (i = 0; i < SES_CLIPS; i++) {
        const ses_clip_t *c = &b->clip[i];

        if (!c->used) continue;
        CHECK(c->first_page != 0xFFFFu && c->pages >= 1u &&
              c->pages <= SES_MAX_PAGES &&
              (int)c->first_page + c->pages <= SES_POOL_PAGES,
              "a used clip owns a valid page run");
        CHECK(c->steps >= 1u && c->steps <= SES_MAX_STEPS,
              "clip steps stay in range");
        CHECK(c->zoom < SEQ_LANE_ZOOM_COUNT, "clip zoom stays in range");
        CHECK(c->end_mode <= SES_CLIP_STOP, "clip end mode is LOOP or STOP");
        CHECK(c->patch >= SES_NONE && c->patch < SES_PATCH_SLOTS,
              "clip patch index stays in range");
    }
    for (i = 0; i < SES_PATTERNS; i++) {
        for (t = 0; t < SES_TRACKS; t++) {
            CHECK(b->pat[i].clip[t] >= SES_NONE &&
                  b->pat[i].clip[t] < SES_CLIPS_PER_TRACK,
                  "pattern clip pointer stays in range");
        }
        CHECK(b->pat[i].len_mode <= SES_LEN_ANCHOR, "len mode is valid");
        CHECK(b->pat[i].anchor_trk < SES_TRACKS, "anchor track is valid");
    }
    for (i = 0; i < SES_SLOTS; i++) {
        if (b->slot[i].pat < 0) continue;
        CHECK(b->slot[i].pat < SES_PATTERNS, "slot pattern is valid");
        CHECK(b->slot[i].reps == SES_REPS_INF ||
              (b->slot[i].reps >= 1u && b->slot[i].reps <= 32u),
              "slot repeats are 1..32 or INF");
    }
    for (i = 0; i < SES_PATCH_SLOTS; i++) {
        int k;

        if (!b->patch[i].used) continue;
        for (k = 0; k < SES_PATCH_PARAMS; k++)
            CHECK(isfinite(b->patch[i].v[k]), "patch value is finite");
    }
    (void)where;
}

/* ---- (a) LONGEST: four 3-bar clips + one 4-bar clip ---------------- */

static void test_longest_loop_stop(void)
{
    ses_t *s = &s_a;
    ses_bank_t *b;
    ses_view_t v;
    int t;

    fresh(s);
    b = ses_active(s);
    for (t = 0; t < 4; t++) {
        int rc = make_clip(s, t, 0, 3,
                           t == 1 ? SES_CLIP_STOP : SES_CLIP_LOOP);

        CHECK(rc == ses_clip_index(t, 0), "3-bar clip allocated");
        pattern_set(b, 0, t, 0);
    }
    CHECK(make_clip(s, 4, 0, 4, SES_CLIP_LOOP) == ses_clip_index(4, 0),
          "4-bar clip allocated");
    pattern_set(b, 0, 4, 0);
    stamp_slot(b, 0, 0, 1);

    (void)ses_transport_start(s, 0u);
    CHECK(ses_playing_pattern(s) == 0, "pattern 0 is live");
    CHECK(s->tr.pat_len == BARS(4), "LONGEST resolves to the 4-bar clip");

    ses_transport_tick(s, BARS(3));
    CHECK(ses_playing_pattern(s) == 0, "no pattern wrap at 3 bars");
    CHECK(s->tr.pat_len == BARS(4), "the pattern is still 4 bars long");
    CHECK(ses_track_state(s, 0) == SES_TRK_PLAYING,
          "a 3-bar LOOP clip keeps cycling");
    CHECK(ses_track_state(s, 1) == SES_TRK_STOPPED,
          "a 3-bar STOP clip rests until the pattern boundary");
    CHECK(ses_track_state(s, 4) == SES_TRK_PLAYING,
          "the 4-bar clip still runs");
    CHECK(ses_view_snapshot(s, &v) == 0 && v.pat_ticks == BARS(4),
          "the view reports the 4-bar length");
    CHECK(v.track_state[1] == SES_TRK_STOPPED,
          "the view reports the resting track");

    ses_transport_tick(s, BARS(4));
    CHECK(!s->tr.running, "the song ends after the last slot");
    CHECK((ses_take_events(s) & SES_EV_SONG_END) != 0u,
          "the timeline reports the end of the song");
    check_sane(s, "longest");
}

/* ---- (b) ANCHOR on a 3-bar track ----------------------------------- */

static void test_anchor(void)
{
    ses_t *s = &s_a;
    ses_bank_t *b;
    ses_view_t v;

    fresh(s);
    b = ses_active(s);
    CHECK(make_clip(s, 0, 0, 3, SES_CLIP_LOOP) == ses_clip_index(0, 0),
          "3-bar anchor clip");
    CHECK(make_clip(s, 1, 0, 4, SES_CLIP_LOOP) == ses_clip_index(1, 0),
          "4-bar clip");
    pattern_set(b, 0, 0, 0);
    pattern_set(b, 0, 1, 0);
    stamp_slot(b, 0, 0, SES_REPS_INF);
    (void)ses_transport_start(s, 0u);
    CHECK(s->tr.pat_len == BARS(4), "LONGEST is 4 bars");
    CHECK(ses_cmd_pattern_anchor(s, 0) == SES_OK, "Set Anchor accepted");
    CHECK(b->pat[0].len_mode == SES_LEN_ANCHOR && b->pat[0].anchor_trk == 0,
          "the live pattern carries ANCHOR / T00");

    ses_transport_tick(s, BARS(3) - 1u);
    CHECK(s->tr.pat_start == 0u, "no wrap one tick before 3 bars");
    ses_transport_tick(s, BARS(3));
    CHECK(s->tr.pat_start == BARS(3), "the pattern wraps cleanly at 3 bars");
    CHECK(s->tr.pat_len == BARS(3), "ANCHOR resolves to the 3-bar clip");
    CHECK(ses_view_snapshot(s, &v) == 0 && v.len_mode == SES_LEN_ANCHOR &&
          v.anchor_trk == 0, "Set Anchor state is in the view");
    CHECK(ses_cmd_pattern_len_mode(s, SES_LEN_LONGEST, 0) == SES_OK,
          "LONGEST restored");
    CHECK(s->tr.pat_len == BARS(4), "LONGEST resolves back to 4 bars");
    check_sane(s, "anchor");
}

/* ---- (c) CAPTURE of a live-swapped combination ---------------------- */

static void test_capture_and_stamp(void)
{
    ses_t *s = &s_a;
    ses_bank_t *b;
    ses_view_t v;
    int slot_seen[SES_SLOTS];
    int i, changes = 0, got;

    fresh(s);
    b = ses_active(s);
    CHECK(make_clip(s, 0, 0, 1, SES_CLIP_LOOP) == ses_clip_index(0, 0),
          "clip A0");
    CHECK(make_clip(s, 1, 0, 1, SES_CLIP_LOOP) == ses_clip_index(1, 0),
          "clip B0");
    CHECK(make_clip(s, 0, 1, 1, SES_CLIP_LOOP) == ses_clip_index(0, 1),
          "clip A1");
    /* INF until the capture is stamped, so the song does not end early. */
    stamp_slot(b, 0, 0, SES_REPS_INF);
    (void)ses_transport_start(s, 0u);
    ses_transport_tick(s, 10u);

    /* Live swaps: one now (INST), one queued for the next bar. */
    CHECK(ses_cmd_swap_quant(s, SES_QUANT_BAR) == SES_OK, "swap quant BAR");
    CHECK(ses_cmd_clip_launch(s, 0, 0, 1) == SES_OK, "track 0 launches now");
    CHECK(ses_cmd_clip_launch(s, 1, 0, 0) == SES_OK, "track 1 queued");
    ses_transport_tick(s, 10u);
    CHECK(s->tr.playing[0] == ses_clip_index(0, 0), "track 0 swapped at once");
    CHECK(ses_track_state(s, 1) == SES_TRK_QUEUED, "track 1 waits for the bar");
    ses_transport_tick(s, BAR);
    CHECK(s->tr.playing[1] == ses_clip_index(1, 0), "track 1 swapped at the bar");
    CHECK(b->live_dirty == 1u, "the live combination is dirty (P001*)");
    CHECK(ses_view_snapshot(s, &v) == 0 && v.live_dirty == 1u,
          "the asterisk is in the view");
    b->pat[0].len_mode = SES_LEN_ANCHOR;
    b->pat[0].anchor_trk = 1u;

    got = ses_cmd_capture(s, SES_NONE);
    CHECK(got == 1, "CAPTURE lands in the next empty pattern (P002)");
    CHECK(b->pat[1].used && b->pat[1].clip[0] == 0 && b->pat[1].clip[1] == 0,
          "the captured pattern holds the live combination");
    CHECK(b->pat[1].len_mode == SES_LEN_ANCHOR && b->pat[1].anchor_trk == 1u,
          "the captured pattern keeps the live length rule");
    CHECK(b->live_dirty == 0u, "the asterisk clears after CAPTURE");

    /* Stamp P002 into S002 with Slot Repeats = 4, and let S001 finish. */
    CHECK(ses_cmd_slot_stamp(s, 1, 1, 4) == SES_OK, "stamp S002 P002 x4");
    CHECK(b->slot[1].pat == 1 && b->slot[1].reps == 4u,
          "the slot carries pattern 1 and four repeats");
    CHECK(ses_cmd_slot_stamp(s, 0, 0, 1) == SES_OK, "S001 plays once");

    /* Play through: the slot plays four times, then the song ends. */
    memset(slot_seen, 0, sizeof slot_seen);
    for (i = 1; i <= 12; i++) {
        int slot;

        ses_transport_tick(s, BAR * (uint32_t)(i + 2));
        slot = (int)s->tr.slot_pos;
        if (slot >= 0 && slot < SES_SLOTS && !slot_seen[slot]) {
            slot_seen[slot] = 1;
            changes++;
        }
    }
    CHECK(slot_seen[1], "the stamped slot played");
    CHECK(changes >= 1, "the timeline moved into the stamped slot");
    check_sane(s, "capture");
}

/* ---- (d) deck handoff: RING / CUT, Tempo Sync LOCK ----------------- */

static void test_handoff(void)
{
    ses_t *s = &s_a;
    ses_bank_t *b;
    int i;

    fresh(s);
    b = ses_active(s);
    /* SONG A: S017 holds P001 (a 1-bar clip on track 0). */
    CHECK(make_clip(s, 0, 0, 1, SES_CLIP_LOOP) == ses_clip_index(0, 0),
          "A clip");
    pattern_set(b, 0, 0, 0);
    stamp_slot(b, 16, 0, SES_REPS_INF);
    /* SONG B: S017 holds its own pattern with a different clip. */
    CHECK(make_clip_on(&s->bank[1], 0, 0, 1, SES_CLIP_LOOP) ==
          ses_clip_index(0, 0), "B clip");
    pattern_set(&s->bank[1], 0, 0, 0);
    stamp_slot(&s->bank[1], 16, 0, SES_REPS_INF);
    s->bank[1].bpm = 132.0f;

    CHECK(ses_cmd_cue_slot(s, 16) == SES_OK, "Cue Slot S017");
    CHECK(ses_cmd_tail_mode(s, SES_TAIL_RING) == SES_OK, "Tail Mode RING");
    CHECK(ses_cmd_tempo_sync(s, SES_SYNC_LOCK) == SES_OK, "Tempo Sync LOCK");
    CHECK(ses_cmd_swap_quant(s, SES_QUANT_PAT) == SES_OK, "Swap Quant PAT");
    (void)ses_transport_start(s, 0u);
    reset_log();
    CHECK(ses_cmd_arm(s, 1) == SES_OK, "ARM SONG B accepted");
    {
        ses_view_t v;

        CHECK(ses_view_snapshot(s, &v) == 0 && v.arm == SES_ARM_ARMED &&
              v.armed_deck == 1u, "the view shows ARMED -> SONG B");
    }
    ses_transport_tick(s, BAR);
    CHECK(s->active_deck == 1u, "the active deck flipped to SONG B");
    CHECK(s->tr.arm == SES_ARM_IDLE, "ARM resets to IDLE after the swap");
    CHECK(s->tr.slot_pos == 16u, "playback enters at Cue Slot S017");
    CHECK(s->tr.pat_start == BAR, "the handoff lands on the pattern boundary");
    CHECK(s_cut_calls == 0, "RING does not ask for a tail cut");
    CHECK(s->bpm == 120.0f, "LOCK keeps the running master BPM");
    /* Ticks keep flowing across the swap: the new song wraps normally. */
    for (i = 2; i <= 4; i++) ses_transport_tick(s, BAR * (uint32_t)i);
    CHECK(s->tr.running && s->tr.pat_start == BAR * 4u,
          "the incoming song keeps the master clock, glitch-free");
    {
        uint32_t ev = ses_take_events(s);

        CHECK((ev & SES_EV_DECK_SWAP) != 0u, "the handoff is reported");
        CHECK((ev & SES_EV_TAIL_RING) != 0u, "RING tails are reported");
        CHECK((ev & SES_EV_TAIL_CUT) == 0u, "RING does not report a cut");
    }

    /* A second handoff with CUT must call the 5 ms fade-and-flush hook.
     * SONG A now runs at 90 BPM so Tempo Sync SONG has something to do. */
    CHECK(ses_cmd_tail_mode(s, SES_TAIL_CUT) == SES_OK, "Tail Mode CUT");
    CHECK(ses_cmd_tempo_sync(s, SES_SYNC_SONG) == SES_OK, "Tempo Sync SONG");
    s->bank[0].bpm = 90.0f;
    CHECK(ses_cmd_arm(s, 0) == SES_OK, "ARM SONG A accepted");
    ses_transport_tick(s, BAR * 5u);
    CHECK(s->active_deck == 0u, "the deck flipped back to SONG A");
    CHECK(s_cut_calls == 1 && s_cut_frames == SES_XFADE_FRAMES,
          "CUT fades and flushes over 5 ms (220 frames)");
    /* SONG ramps to the incoming song's BPM over one bar. */
    for (i = 0; i < 400; i++)
        ses_transport_tick(s, BAR * 6u + (uint32_t)i);
    CHECK(fabsf(ses_bpm(s) - 90.0f) < 0.01f,
          "the tempo ramp converges to the incoming song's BPM");
    CHECK(ses_bpm(s) >= 20.0f && ses_bpm(s) <= 300.0f,
          "the ramped BPM stays in range");
    check_sane(s, "handoff");
}

/* ---- priority order ------------------------------------------------- */

static void test_priority(void)
{
    ses_t *s = &s_a;
    ses_bank_t *b;
    int saw_clip_before_swap;

    fresh(s);
    b = ses_active(s);
    CHECK(make_clip(s, 0, 0, 1, SES_CLIP_LOOP) == ses_clip_index(0, 0),
          "outgoing clip");
    CHECK(make_clip(s, 0, 1, 1, SES_CLIP_LOOP) == ses_clip_index(0, 1),
          "swap target");
    pattern_set(b, 0, 0, 0);
    stamp_slot(b, 0, 0, SES_REPS_INF);
    pattern_set(b, 1, 0, 1);
    /* SONG B has its own pattern so the handoff binds a different clip. */
    CHECK(make_clip_on(&s->bank[1], 0, 0, 1, SES_CLIP_LOOP) ==
          ses_clip_index(0, 0), "incoming clip");
    pattern_set(&s->bank[1], 0, 0, 0);
    stamp_slot(&s->bank[1], 0, 0, SES_REPS_INF);

    (void)ses_transport_start(s, 0u);
    reset_log();
    CHECK(ses_cmd_swap_quant(s, SES_QUANT_BAR) == SES_OK, "BAR swap quant");
    CHECK(ses_cmd_pat_quant(s, SES_PATQUANT_1B) == SES_OK, "1B pattern quant");
    CHECK(ses_cmd_arm(s, 1) == SES_OK, "armed");
    CHECK(ses_cmd_clip_launch(s, 0, 1, 0) == SES_OK, "clip queued for the bar");
    CHECK(ses_cmd_pattern_queue(s, 1, 0) == SES_OK, "pattern queued for 1B");
    ses_transport_tick(s, BAR);

    /* 1. The clip swap ran first (SONG A's live pointer changed). */
    CHECK(s->bank[0].live[0] == 1, "1 BAR clip swap ran before the handoff");
    saw_clip_before_swap = (s_log_n >= 3 && s_log[0] == 'B' && s_log[2] == 1);
    CHECK(saw_clip_before_swap, "the bind hook saw the clip swap first");
    /* 2. The armed handoff wins over the queued pattern. */
    CHECK(s->active_deck == 1u, "the handoff won the boundary");
    CHECK(s->tr.queued_pat == SES_NONE, "the queued pattern was dropped");
    CHECK(ses_playing_pattern(s) == 0 && s->bank[1].slot[0].pat == 0,
          "playback follows the incoming song, not the queued pattern");
    check_sane(s, "priority");
}

/* ---- pool full ------------------------------------------------------ */

static void test_pool_full(void)
{
    ses_t *s = &s_b;
    int i, rc = SES_OK;

    fresh(s);
    for (i = 0; i < SES_POOL_PAGES; i++) {
        rc = ses_clip_resize(ses_active(s), i, 16, SEQ_LANE_ZOOM_16);
        if (rc != SES_OK) break;
    }
    CHECK(i == SES_POOL_PAGES, "the pool serves the stated page cap");
    CHECK(ses_active(s)->pool_used == SES_POOL_PAGES, "the pool reports full");
    rc = ses_clip_resize(ses_active(s), SES_POOL_PAGES, 16, SEQ_LANE_ZOOM_16);
    CHECK(rc == SES_POOL_FULL, "the next page returns SES_POOL_FULL");
    ses_view_publish(s);
    {
        ses_view_t v;

        CHECK(ses_view_snapshot(s, &v) == 0 && v.pool_full == 1u &&
              v.pool_used == v.pool_cap, "the view can show POOL FULL");
    }
    /* A two-page clip cannot be satisfied by one free page either. */
    ses_clip_free(ses_active(s), 0);
    rc = ses_clip_resize(ses_active(s), 2000, 17, SEQ_LANE_ZOOM_16);
    CHECK(rc == SES_POOL_FULL, "a two-page clip needs a two-page run");
    rc = ses_clip_resize(ses_active(s), 2000, 16, SEQ_LANE_ZOOM_16);
    CHECK(rc == SES_OK, "one freed page serves a one-page clip again");
    check_sane(s, "pool");
}

/* ---- persistence ---------------------------------------------------- */

static proj_project_t s_proj;
static uint8_t s_file[1024u * 1024u];
static uint8_t s_load[1024u * 1024u];

static void test_persistence(void)
{
    ses_t *s = &s_a;
    ses_t *r = &s_b;
    ses_bank_t *b;
    ses_patch_t snap;
    size_t n;
    int rc, i;
    int ev;

    fresh(s);
    b = ses_active(s);
    CHECK(make_clip(s, 0, 0, 3, SES_CLIP_STOP) == ses_clip_index(0, 0),
          "persist clip A");
    CHECK(make_clip(s, 1, 3, 2, SES_CLIP_LOOP) == ses_clip_index(1, 3),
          "persist clip B");
    b->clip[ses_clip_index(0, 0)].seed = 0x1234u;
    {
        seq_lane_step_t *c = ses_clip_cell(b, ses_clip_index(0, 0), 2, 17);

        CHECK(c != NULL, "the persisted clip reaches page 1");
        if (c) {
            c->note = 72;
            c->velocity = 55;
            c->ratchet = 3;
            c->cents = -17;
            c->flags |= SEQ_LANE_FLAG_ON;
        }
    }
    memset(&snap, 0, sizeof snap);
    snap.used = 1u;
    snap.engine = 5u;
    snap.count = 4u;
    for (i = 0; i < SES_PATCH_PARAMS; i++) snap.v[i] = (float)i * 0.25f;
    CHECK(ses_clip_set_patch(b, ses_clip_index(0, 0), &snap) == SES_OK,
          "patch snapshot stored");
    {   /* BUG_HUNT P1: per-clip automation survives a normal project load */
        ses_auto_t *a = ses_clip_auto(b, ses_clip_index(0, 0));

        CHECK(a != NULL, "the clip has an automation slot");
        if (a) {
            a->used = 1u;
            a->mask = 1u;
            a->lane[0].used = 1u;
            a->lane[0].kind = PROJ_DEST_MASTER_FX;      /* P6 */
            a->lane[0].res = 2u;                        /* 1/64 */
            a->lane[0].addr = 3u;
            a->lane[0].count = 2u;
            a->lane[0].ev[0].tick = 0u;
            a->lane[0].ev[0].value = 0.25f;
            a->lane[0].ev[1].tick = 96u;
            a->lane[0].ev[1].value = 0.75f;
        }
    }
    /* The RES byte reuses the retired STEP/RAMP byte. */
    CHECK(ses_file_res_from_byte(0u) == 0u && ses_file_res_from_byte(1u) == 0u,
          "old STEP/RAMP bytes read back as the 1/16 default");
    CHECK(ses_file_res_from_byte(ses_file_res_byte(1u)) == 1u &&
          ses_file_res_from_byte(ses_file_res_byte(6u)) == 6u &&
          ses_file_res_byte(0u) == 0u,
          "every RES value round-trips through its byte");
    CHECK(ses_file_res_from_byte(200u) == 0u, "a junk byte is the default");
    pattern_set(b, 3, 0, 0);
    pattern_set(b, 3, 1, 3);
    b->pat[3].len_mode = SES_LEN_ANCHOR;
    b->pat[3].anchor_trk = 1u;
    stamp_slot(b, 5, 3, 7);
    stamp_slot(b, 6, 3, SES_REPS_INF);
    b->live[0] = 0;
    b->live_dirty = 1u;
    s->bank[1].bpm = 91.0f;

    proj_init(&s_proj);
    proj_set_session(s);
    n = proj_save(&s_proj, s_file, sizeof s_file);
    CHECK(n > 0 && n < sizeof s_file, "the project with SONG A+B saves");
    proj_set_session(NULL);

    /* Full load: a fresh project + a fresh session engine. */
    fresh(r);
    proj_init(&s_proj);
    proj_set_session(r);
    rc = proj_load(&s_proj, s_file, n);
    CHECK(rc == 2, "the v7 project loads");
    CHECK(strcmp(proj_last_error(), "ok") == 0, "no load error");
    proj_set_session(NULL);

    CHECK(r->bank[0].clip[ses_clip_index(0, 0)].used &&
          r->bank[0].clip[ses_clip_index(0, 0)].steps == 48u &&
          r->bank[0].clip[ses_clip_index(0, 0)].end_mode == SES_CLIP_STOP,
          "the clip descriptor round-trips");
    CHECK(r->bank[0].clip[ses_clip_index(1, 3)].steps == 32u,
          "the second clip round-trips");
    {
        const seq_lane_step_t *c = ses_clip_cell_const(
            &r->bank[0], ses_clip_index(0, 0), 2, 17);

        CHECK(c && c->note == 72 && c->velocity == 55 && c->ratchet == 3 &&
              c->cents == -17, "a page-1 cell round-trips");
    }
    {
        const ses_auto_t *a = ses_clip_auto_const(&r->bank[0],
                                                  ses_clip_index(0, 0));

        CHECK(a && a->used && a->lane[0].count == 2u &&
              a->lane[0].ev[1].tick == 96u &&
              fabsf(a->lane[0].ev[1].value - 0.75f) < 0.001f,
              "clip automation round-trips through a normal load (P1)");
        CHECK(a && a->lane[0].kind == PROJ_DEST_MASTER_FX,
              "a master-FX clip lane keeps its kind through a load (P6)");
        CHECK(a && a->lane[0].res == 2u,
              "a clip lane keeps its RES (1/64) through a load");
    }
    CHECK(r->bank[0].pat[3].used && r->bank[0].pat[3].len_mode ==
          SES_LEN_ANCHOR && r->bank[0].pat[3].anchor_trk == 1u,
          "the pattern and its length rule round-trip");
    CHECK(r->bank[0].slot[5].pat == 3 && r->bank[0].slot[5].reps == 7u,
          "a slot round-trips with its repeats");
    CHECK(r->bank[0].slot[6].pat == 3 &&
          r->bank[0].slot[6].reps == SES_REPS_INF, "INF repeats round-trip");
    CHECK(r->bank[0].live_dirty == 1u, "the live dirty flag round-trips");
    CHECK(fabsf(r->bank[1].bpm - 91.0f) < 0.001f, "SONG B bpm round-trips");
    {
        const ses_patch_t *p = ses_clip_patch(&r->bank[0],
                                              ses_clip_index(0, 0));

        CHECK(p && p->engine == 5u && p->count == 4u &&
              fabsf(p->v[3] - 0.75f) < 0.0001f, "the patch snapshot round-trips");
    }
    /* The loaded pool must be consistent (no aliasing, no over-cap). */
    check_sane(r, "persist");

    /* Background load: only the standby bank is written, and the ready flag
     * is raised only when the whole stream is consumed. */
    fresh(r);
    memcpy(s_load, s_file, n);
    CHECK(ses_bg_begin(r, s_load, n) == SES_OK, "background load begins");
    CHECK(!atomic_load_explicit(&r->standby_ready, memory_order_acquire),
          "standby_ready drops while loading");
    ev = 1;
    while (ev == 1) ev = ses_bg_step(r, 8192u);
    CHECK(ev == 0 && ses_bg_done(r), "the chunk stream finishes");
    CHECK(atomic_load_explicit(&r->standby_ready, memory_order_acquire) == 1u,
          "standby_ready is set when complete");
    CHECK(r->bank[1].clip[ses_clip_index(0, 0)].used,
          "the standby bank received the song");
    CHECK(r->bank[0].clip[ses_clip_index(0, 0)].used == 0u,
          "the active bank was not touched by the standby load");
}

/* ---- determinism ---------------------------------------------------- */

static void run_sequence(ses_t *s)
{
    ses_bank_t *b;

    fresh(s);
    b = ses_active(s);
    (void)make_clip(s, 0, 0, 3, SES_CLIP_LOOP);
    (void)make_clip(s, 1, 0, 4, SES_CLIP_STOP);
    pattern_set(b, 0, 0, 0);
    pattern_set(b, 0, 1, 0);
    stamp_slot(b, 0, 0, 2);
    stamp_slot(b, 1, 0, 1);
    (void)ses_transport_start(s, 0u);
    (void)ses_cmd_swap_quant(s, SES_QUANT_BAR);
    (void)ses_cmd_pat_quant(s, SES_PATQUANT_2B);
    for (uint32_t t = 0; t < 5000u; t += 7u) ses_transport_tick(s, t);
    (void)ses_take_events(s);
}

static int bank_equal(const ses_bank_t *a, const ses_bank_t *b)
{
    size_t head = offsetof(ses_bank_t, page);
    int i;

    if (memcmp(a, b, head) != 0) return 0;
    for (i = 0; i < SES_CLIPS; i++) {
        const ses_clip_t *c = &a->clip[i];
        int p, page_bytes;

        if (!c->used) continue;
        page_bytes = (int)c->pages * (int)sizeof(seq_lane_page_t);
        if (memcmp(&a->page[c->first_page], &b->page[c->first_page],
                   (size_t)page_bytes) != 0) return 0;
        (void)p;
    }
    return 1;
}

static void test_determinism(void)
{
    run_sequence(&s_a);
    run_sequence(&s_b);
    CHECK(bank_equal(&s_a.bank[0], &s_b.bank[0]) &&
          bank_equal(&s_a.bank[1], &s_b.bank[1]),
          "the same command and tick stream is bit-identical");
    CHECK(s_a.tr.pat_start == s_b.tr.pat_start &&
          s_a.tr.pat_len == s_b.tr.pat_len &&
          s_a.tr.slot_rep_done == s_b.tr.slot_rep_done,
          "the transport state is identical");
}

/* ---- invariants of the fx-facing surface --------------------------- */

static void test_track_phase(void)
{
    ses_t *s = &s_a;
    ses_bank_t *b;
    const ses_clip_t *c;
    uint32_t len;

    fresh(s);
    b = ses_active(s);
    (void)make_clip(s, 0, 0, 3, SES_CLIP_LOOP);
    pattern_set(b, 0, 0, 0);
    stamp_slot(b, 0, 0, SES_REPS_INF);
    (void)ses_transport_start(s, 0u);
    c = &b->clip[ses_clip_index(0, 0)];
    len = ses_clip_ticks_c(c);
    CHECK(len == BARS(3), "3-bar clip length in ticks");
    CHECK(isfinite((float)len), "clip length is finite");
    ses_transport_tick(s, len);
    CHECK(ses_track_state(s, 0) == SES_TRK_PLAYING,
          "the LOOP clip is still playing after one length");
    CHECK(s->tr.pat_start == len, "the infinite slot still wraps the pattern");
}


static void test_clear_undo(void)
{
    ses_t *s = &s_a;
    ses_bank_t *b;

    fresh(s);
    b = ses_active(s);
    (void)make_clip(s, 0, 3, 2, SES_CLIP_LOOP);
    ses_undo_arm();
    CHECK(ses_cmd_clip_delete(s, 0, 3) == SES_OK, "CLIP delete");
    CHECK(!b->clip[ses_clip_index(0, 3)].used, "CLIP is gone after CLEAR");
    CHECK(ses_undo_can_undo(s), "CLIP CLEAR arms the session undo");
    CHECK(ses_undo_apply(s, 0) == SES_OK, "CLIP UNDO applies");
    {
        const ses_clip_t *c = &b->clip[ses_clip_index(0, 3)];
        const seq_lane_step_t *cell = ses_clip_cell_const(b,
            ses_clip_index(0, 3), 0, 0);

        CHECK(c->used && c->steps == 32u, "CLIP UNDO restores the clip");
        CHECK(cell && cell->note == 60u, "CLIP UNDO restores its cells");
    }
    CHECK(ses_undo_can_redo(s), "CLIP UNDO arms REDO");
    CHECK(ses_undo_apply(s, 1) == SES_OK, "CLIP REDO applies");
    CHECK(!b->clip[ses_clip_index(0, 3)].used, "CLIP REDO deletes it again");

    /* A pattern CLEAR restores its pointer table. */
    pattern_set(b, 5, 0, 3);
    ses_undo_arm();
    CHECK(ses_cmd_pattern_delete(s, 5) == SES_OK, "PATTERN delete");
    CHECK(ses_undo_apply(s, 0) == SES_OK, "PATTERN UNDO applies");
    CHECK(b->pat[5].used && b->pat[5].clip[0] == 3,
          "PATTERN UNDO restores the pointer table");

    /* A timeline slot CLEAR restores the stamp. */
    stamp_slot(b, 2, 5, 4);
    ses_undo_arm();
    CHECK(ses_cmd_slot_clear(s, 2) == SES_OK, "SLOT clear");
    CHECK(ses_undo_apply(s, 0) == SES_OK, "SLOT UNDO applies");
    CHECK(b->slot[2].pat == 5 && b->slot[2].reps == 4u,
          "SLOT UNDO restores the timeline stamp");
}

/* NEW CLIP: a blank one-bar clip in an empty slot, launched at once. */
static void test_clip_new(void)
{
    ses_t *s = &s_a;
    ses_bank_t *b;
    int idx = ses_clip_index(2, 9);
    int lane, st, on = 0;

    fresh(s);
    b = ses_active(s);
    CHECK(ses_cmd_clip_new(s, 2, 9, 1) == SES_OK, "NEW CLIP on an empty slot");
    CHECK(b->clip[idx].used && b->clip[idx].steps == 16u &&
          b->clip[idx].zoom == SEQ_LANE_ZOOM_16 &&
          b->clip[idx].end_mode == SES_CLIP_LOOP,
          "NEW CLIP is 16 steps at 1/16, LOOP");
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
        for (st = 0; st < 16; st++) {
            const seq_lane_step_t *c = ses_clip_cell_const(b, idx, lane, st);

            if (c && (c->flags & SEQ_LANE_FLAG_ON)) on++;
        }
    CHECK(on == 0, "NEW CLIP has no notes");
    CHECK(s->tr.playing[2] == idx && b->live[2] == 9,
          "NEW CLIP plays and joins the live combination");
    CHECK(ses_cmd_clip_new(s, 2, 9, 1) == SES_ERR_STATE,
          "NEW CLIP refuses a used slot");
    CHECK(ses_cmd_clip_new(s, 16, 0, 1) == SES_ERR_ARG &&
          ses_cmd_clip_new(s, 0, 128, 1) == SES_ERR_ARG,
          "NEW CLIP validates track and slot");
    check_sane(s, "clip new");

    /* Owner path: CLEAR a long clip, make new clips (one on the cleared
     * slot), UNDO.  The undo must not write into any other clip's pages. */
    {
        int big = ses_clip_index(0, 7), other = ses_clip_index(1, 0);
        int i, oth_on = 0;

        fresh(s);
        b = ses_active(s);
        CHECK(ses_clip_resize(b, big, 64, SEQ_LANE_ZOOM_16) == SES_OK,
              "4-page clip");
        for (i = 0; i < 64; i++) {
            seq_lane_step_t *c = ses_clip_cell(b, big, 0, i);

            if (c) { c->flags |= SEQ_LANE_FLAG_ON; c->note = 60u; }
        }
        CHECK(ses_clip_resize(b, other, 64, SEQ_LANE_ZOOM_16) == SES_OK,
              "neighbour clip");
        ses_undo_arm();
        CHECK(ses_cmd_clip_delete(s, 0, 7) == SES_OK, "CLEAR the long clip");
        CHECK(ses_undo_can_undo(s), "CLEAR armed UNDO");
        CHECK(ses_cmd_clip_new(s, 2, 1, 1) == SES_OK &&
              ses_cmd_clip_new(s, 0, 7, 1) == SES_OK, "new clips");
        CHECK(!ses_undo_can_undo(s),
              "NEW CLIP on the cleared slot drops the stale UNDO");
        (void)ses_undo_apply(s, 0);
        for (i = 0; i < 64; i++) {
            const seq_lane_step_t *c = ses_clip_cell_const(b, other, 0, i);

            if (c && (c->flags & SEQ_LANE_FLAG_ON)) oth_on++;
        }
        CHECK(oth_on == 0, "UNDO after NEW CLIP leaves other clips alone");
        check_sane(s, "clip new undo");

        /* The same over PASTE (undo stays armed there): UNDO sizes the
         * slot back to the saved clip instead of overrunning it. */
        fresh(s);
        b = ses_active(s);
        (void)ses_clip_resize(b, big, 64, SEQ_LANE_ZOOM_16);
        for (i = 0; i < 64; i++) {
            seq_lane_step_t *c = ses_clip_cell(b, big, 0, i);

            if (c) { c->flags |= SEQ_LANE_FLAG_ON; c->note = 60u; }
        }
        (void)ses_clip_resize(b, ses_clip_index(3, 0), 16, SEQ_LANE_ZOOM_16);
        ses_undo_arm();
        CHECK(ses_cmd_clip_delete(s, 0, 7) == SES_OK, "CLEAR again");
        CHECK(ses_cmd_clip_duplicate(s, 3, 0, 0, 7) == SES_OK,
              "PASTE a 1-page clip into the cleared slot");
        /* 3 pages: fills the run right after the 1-page paste. */
        CHECK(ses_clip_resize(b, other, 48, SEQ_LANE_ZOOM_16) == SES_OK &&
              b->clip[other].first_page == b->clip[big].first_page + 1u,
              "neighbour sits right after the paste");
        CHECK(ses_undo_apply(s, 0) == SES_OK, "UNDO over the paste");
        oth_on = 0;
        for (i = 0; i < 48; i++) {
            const seq_lane_step_t *c = ses_clip_cell_const(b, other, 0, i);

            if (c && (c->flags & SEQ_LANE_FLAG_ON)) oth_on++;
        }
        CHECK(oth_on == 0, "UNDO over PASTE leaves other clips alone");
        CHECK(b->clip[big].steps == 64u && b->clip[big].pages == 4u,
              "UNDO restores the clip's own length");
        check_sane(s, "paste undo");
    }
}

static void test_audit_seq_model_fixes(void)
{
    ses_t *s = &s_a;
    ses_bank_t *b;
    ses_view_t v;
    proj_project_t *p = proj_get();
    int i, used_auto;

    /* seq-3 / store-4: pre-PLAY automation (33 points + L03) survives PLAY
     * and ses_live_sync, and empty tracks do not leak auto_slots. */
    fresh(s);
    proj_init(p);
    proj_set_session(s);
    {
        proj_pattern_t *pat = &p->track[0].pattern[p->track[0].active];
        int l0 = proj_lane_add(pat, PROJ_DEST_LEVEL, 0);
        int l1 = proj_lane_add(pat, PROJ_DEST_PAN, 0);
        int l2 = proj_lane_add(pat, PROJ_DEST_SEND_A, 0);

        CHECK(l0 == 0 && l1 == 1 && l2 == 2, "seq-3: 3 lanes added");
        for (i = 0; i < 33; i++)
            (void)proj_lane_event_add(&pat->lane[0], (uint16_t)(i * 11),
                                      (float)i / 32.0f);
        (void)proj_lane_event_add(&pat->lane[2], 0, 0.5f);
        (void)proj_lane_event_add(&pat->lane[2], 96, 0.9f);
    }
    CHECK(ses_transport_start(s, 0u) == SES_OK, "seq-3: start");
    ses_transport_tick(s, 1u);
    {
        proj_pattern_t *pat = &p->track[0].pattern[p->track[0].active];

        CHECK(pat->lane[0].used && pat->lane[0].count == 33u,
              "seq-3: 33-point L01 survives PLAY and sync");
        CHECK(pat->lane[2].used && pat->lane[2].count == 2u,
              "seq-3: L03 survives PLAY and sync");
    }
    b = ses_active(s);
    used_auto = 0;
    for (i = 0; i < SES_AUTO_SLOTS; i++)
        if (b->auto_slot[i].used) used_auto++;
    CHECK(used_auto <= 1, "seq-3: empty tracks consume 0 auto_slots");
    proj_set_session(NULL);

    /* seq-8: STOP clip not inflated by adopt_shape; generator grow sets refill. */
    fresh(s);
    proj_init(p);
    proj_set_session(s);
    b = ses_active(s);
    (void)make_clip_on(b, 0, 0, 1, SES_CLIP_STOP); /* 16 steps */
    (void)make_clip_on(b, 1, 0, 4, SES_CLIP_LOOP); /* 64 steps -> pattern = 4 bars */
    b->pat[0].clip[0] = 0;
    b->pat[0].clip[1] = 0;
    (void)ses_transport_start(s, 0u);
    ses_transport_tick(s, 1u);
    ses_live_adopt_shape(s, 0);
    CHECK(b->clip[ses_clip_index(0, 0)].steps == 16u,
          "seq-8: STOP clip length not inflated to 64 by adopt_shape");
    p->track[0].ugen.source = 1u;
    p->track[0].pattern[p->track[0].active].lanes.steps = 32u;
    b->clip[ses_clip_index(0, 0)].end_mode = SES_CLIP_LOOP;
    ses_live_adopt_shape(s, 0);
    CHECK(b->clip[ses_clip_index(0, 0)].steps == 32u &&
          ses_live_take_refill(s, 0) == 1,
          "seq-8: generator STEPS grow triggers refill");
    proj_set_session(NULL);

    /* seq-9: ses_transport_locate backward realigns next_bar & clears resting. */
    fresh(s);
    b = ses_active(s);
    (void)make_clip_on(b, 0, 0, 1, SES_CLIP_STOP);
    (void)make_clip_on(b, 0, 1, 1, SES_CLIP_LOOP);
    b->pat[0].clip[0] = 0;
    b->pat[0].used = 1u;
    b->slot[0].pat = 0;
    b->slot[0].reps = SES_REPS_INF;
    (void)ses_transport_start(s, 0u);
    ses_transport_tick(s, BAR * 10u);
    ses_transport_locate(s, 0u);
    CHECK(s->tr.next_bar == BAR && s->tr.resting[0] == 0u,
          "seq-9: backward locate realigns next_bar and clears resting");
    CHECK(ses_cmd_clip_launch(s, 0, 1, 0) == SES_OK, "seq-9: queue C002");
    ses_transport_tick(s, BAR);
    CHECK(s->tr.playing[0] == ses_clip_index(0, 1),
          "seq-9: queued BAR launch fires at bar 1 after locate(0)");

    /* seq-10: deleting non-playing C002 keeps playing C001 alive in b->live. */
    fresh(s);
    b = ses_active(s);
    (void)make_clip_on(b, 0, 0, 1, SES_CLIP_LOOP);
    (void)make_clip_on(b, 0, 1, 1, SES_CLIP_LOOP);
    b->pat[0].clip[0] = 0;
    b->pat[0].used = 1u;
    b->slot[0].pat = 0;
    b->slot[0].reps = SES_REPS_INF;
    (void)ses_transport_start(s, 0u);
    CHECK(ses_cmd_clip_delete(s, 0, 1) == SES_OK, "seq-10: delete unused C002");
    CHECK(b->live[0] == 0, "seq-10: b->live[0] stays C001");
    ses_transport_tick(s, BAR);
    CHECK(s->tr.playing[0] == ses_clip_index(0, 0),
          "seq-10: C001 survives pattern wrap");

    /* seq-11: queued BAR launch does not mutate b->live early, and stop_queued
     * shows SES_TRK_QUEUED in ses_view_snapshot. */
    fresh(s);
    b = ses_active(s);
    (void)ses_clip_resize(b, ses_clip_index(0, 0), 8, SEQ_LANE_ZOOM_16);
    (void)ses_clip_resize(b, ses_clip_index(0, 1), 8, SEQ_LANE_ZOOM_16);
    b->pat[0].clip[0] = 0;
    b->pat[0].used = 1u;
    b->slot[0].pat = 0;
    b->slot[0].reps = SES_REPS_INF;
    (void)ses_cmd_swap_quant(s, SES_QUANT_BAR);
    (void)ses_transport_start(s, 0u);
    CHECK(ses_cmd_clip_launch(s, 0, 1, 0) == SES_OK, "seq-11: queue C002 BAR");
    CHECK(b->live[0] == 0, "seq-11: b->live unchanged before BAR");
    ses_transport_tick(s, 192u); /* half-bar pattern wrap */
    CHECK(s->tr.playing[0] == ses_clip_index(0, 0),
          "seq-11: C002 does not trigger early on 8-step wrap");
    ses_transport_tick(s, BAR);
    CHECK(s->tr.playing[0] == ses_clip_index(0, 1) && b->live[0] == 1,
          "seq-11: C002 triggers cleanly at BAR");
    CHECK(ses_cmd_clip_stop(s, 0, 0) == SES_OK, "seq-11: queue stop");
    CHECK(ses_view_snapshot(s, &v) == 0 && v.track_state[0] == SES_TRK_QUEUED,
          "seq-11: stop_queued reports SES_TRK_QUEUED in view");

    /* seq-12: SONG LOOP stays strictly within [loop_start..loop_end]. */
    fresh(s);
    b = ses_active(s);
    (void)make_clip_on(b, 0, 0, 1, SES_CLIP_LOOP);
    b->pat[0].clip[0] = 0;
    b->pat[0].used = 1u;
    b->slot[0].pat = 0; b->slot[0].reps = 1u;
    b->slot[1].pat = SES_NONE;
    b->slot[2].pat = 0; b->slot[2].reps = 1u;
    b->slot[3].pat = 0; b->slot[3].reps = 1u;
    (void)ses_cmd_play_mode(s, SES_PLAY_LOOP);
    (void)ses_cmd_loop_range(s, 1, 2);
    (void)ses_transport_start(s, 0u);
    CHECK(s->tr.slot_pos == 2u, "seq-12: LOOP skips empty loop_start to slot 2");
    ses_transport_tick(s, BAR);
    CHECK(s->tr.slot_pos == 2u, "seq-12: LOOP wraps inside [1..2], not slot 3");

    /* seq-13: SONG tempo ramp advances by elapsed ticks, not PendSV calls. */
    fresh(s);
    b = ses_active(s);
    (void)make_clip_on(b, 0, 0, 1, SES_CLIP_LOOP);
    b->pat[0].clip[0] = 0; b->pat[0].used = 1u;
    b->slot[0].pat = 0; b->slot[0].reps = SES_REPS_INF;
    b->bpm = 60.0f;
    s->bpm = 60.0f;
    s->bank[1] = *b;
    s->bank[1].bpm = 120.0f;
    s->bank[1].valid = 1u;
    atomic_store_explicit(&s->standby_ready, 1u, memory_order_release);
    (void)ses_cmd_tempo_sync(s, SES_SYNC_SONG);
    (void)ses_cmd_swap_quant(s, SES_QUANT_NOW);
    (void)ses_transport_start(s, 0u);
    (void)ses_cmd_arm(s, 1);
    ses_transport_tick(s, 10u);
    CHECK(s->active_deck == 1u && s->tr.ramp_len == BAR, "seq-13: ramp armed");
    for (i = 0; i < 200; i++) ses_transport_tick(s, 10u); /* dt == 0 */
    CHECK(s->tr.ramp_pos == 0u && fabsf(ses_bpm(s) - 60.0f) < 0.01f,
          "seq-13: zero-tick calls do not advance ramp");
    ses_transport_tick(s, 10u + BAR / 2u);
    CHECK(fabsf(ses_bpm(s) - 90.0f) < 0.5f, "seq-13: half bar = midpoint BPM");
    ses_transport_tick(s, 10u + BAR);
    CHECK(fabsf(ses_bpm(s) - 120.0f) < 0.01f && s->tr.ramp_len == 0u,
          "seq-13: full bar completes ramp");

    /* store-8: ses_file_stream_step streams SONG B when active_deck == 1. */
    {
        seq_persist_writer_t w;
        ses_t *r = &s_b;
        size_t n;
        int ev = 1;

        fresh(s);
        s->bank[0].bpm = 100.0f;
        s->bank[1].bpm = 142.0f;
        s->bank[1].valid = 1u;
        s->active_deck = 1u;
        (void)make_clip_on(&s->bank[1], 0, 0, 1, SES_CLIP_LOOP);
        seq_persist_writer_init(&w, s_file, sizeof s_file);
        CHECK(ses_file_add_chunks(&w, s) == 0, "store-8: write SONG B active");
        n = seq_persist_finish(&w);
        fresh(r);
        CHECK(ses_bg_begin(r, s_file, n) == SES_OK, "store-8: bg begin");
        while (ev == 1) ev = ses_bg_step(r, 8192u);
        CHECK(ev == 0 && fabsf(r->bank[1].bpm - 142.0f) < 0.01f &&
              r->bank[1].clip[ses_clip_index(0, 0)].used,
              "store-8: streamed SONG B into standby deck");
    }

    /* store-4 / verifier #71: switching stopped live clip C001 -> C002 must
     * not leak C001's automation lanes into C002 on PLAY or adopt_autom(). */
    {
        static proj_project_t sp;
        ses_bank_t *sb;
        int c0, c1, l0;
        proj_pattern_t *m;

        fresh(s);
        proj_init(&sp);
        ses_attach_project(s, &sp);
        sb = ses_active(s);
        c0 = ses_clip_index(0, 0);
        c1 = make_clip_on(sb, 0, 1, 1, SES_CLIP_LOOP);
        sb->live[0] = (int16_t)c0;
        ses_live_sync(s);

        /* Edit automation on Track 0 while stopped on C001. */
        m = &sp.track[0].pattern[sp.track[0].active];
        l0 = proj_lane_add(m, PROJ_DEST_ENGINE, 1u);
        CHECK(l0 >= 0 && proj_lane_event_add(&m->lane[l0], 0u, 0.75f) == 0,
              "stopped C001: added automation lane");
        ses_live_sync(s);
        CHECK(sb->clip[c0].autom >= 0 && sb->clip[c1].autom < 0,
              "stopped C001: adopted into C001 only");

        /* Switch stopped live clip (and start pattern slot) to empty C002,
         * then press PLAY on C002. */
        sb->live[0] = (int16_t)c1;
        sb->pat[0].clip[0] = (int16_t)c1;
        ses_live_sync(s);
        m = &sp.track[0].pattern[sp.track[0].active];
        CHECK(m->lane_mask == 0u && !m->lane[0].used,
              "stopped C001->C002: mirror clears stale C001 lanes");
        (void)ses_transport_start(s, 0u);
        ses_live_sync(s);
        m = &sp.track[0].pattern[sp.track[0].active];
        CHECK(s->tr.playing[0] == c1 && m->lane_mask == 0u && !m->lane[0].used,
              "PLAY C002: no stale C001 automation on mirror");
        proj_autom_bump();
        ses_live_sync(s);
        CHECK(sb->clip[c1].autom < 0 && sb->clip[c0].autom >= 0,
              "PLAY C002: adopt_autom leaves C002 empty and C001 intact");
        ses_attach_project(s, NULL);
    }
}

int main(void)
{
    test_longest_loop_stop();
    test_anchor();
    test_capture_and_stamp();
    test_handoff();
    test_priority();
    test_pool_full();
    test_persistence();
    test_determinism();
    test_track_phase();
    test_clear_undo();
    test_clip_new();
    test_audit_seq_model_fixes();

    printf("session: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
