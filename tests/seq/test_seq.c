/* The sequencer clock: tempo, tick rate, transport, locate, mutes and the
 * control events.  The lanes (test_stepseq, test_lane_audio) make the
 * notes; this covers the clock they run on. */

#include "seq.h"
#include "lookahead.h"
#include "rt/tempo.h"

#include <stdio.h>
#include <string.h>

static int checks, fails;

#define CHECK(c, m) do { checks++; if (!(c)) { fails++; \
    printf("FAIL: %s (line %d)\n", (m), __LINE__); } } while (0)

static int s_all_off[SEQ_MAX_TRACKS];
static int s_events;

static void count_emit(void *user, const seq_event_t *ev)
{
    (void)user;
    s_events++;
    if ((ev->flags & SEQ_EVF_ALL_OFF) && ev->track < SEQ_MAX_TRACKS)
        s_all_off[ev->track]++;
}

static void init(seq_t *s, float bpm)
{
    seq_config_t cfg;

    seq_config_defaults(&cfg);
    cfg.bpm = bpm;
    cfg.sample_rate = 44100.0f;
    CHECK(seq_init(s, &cfg) == 0, "seq_init");
}

static void test_tick_rate(void)
{
    static seq_t s;
    int b;

    init(&s, 120.0f);
    /* 120 BPM at 96 PPQN = 192 ticks per second. */
    for (b = 0; b < 44100 / 32; b++) seq_process_block(&s, 32, NULL, NULL);
    CHECK(s.tick >= 191 && s.tick <= 192, "120 BPM runs 192 ticks a second");
    CHECK(s.frame == (uint64_t)(44100 / 32) * 32u, "frames advance per block");
}

static void test_tempo_range(void)
{
    static seq_t s;

    init(&s, 120.0f);
    seq_set_tempo(&s, 5.0f);
    CHECK(s.bpm_milli == (uint32_t)(MOTH_TEMPO_MIN * 1000.0f),
          "tempo clamps to the minimum");
    seq_set_tempo(&s, 1000.0f);
    CHECK(s.bpm_milli == (uint32_t)(MOTH_TEMPO_MAX * 1000.0f),
          "tempo clamps to the maximum");
    seq_set_tempo(&s, 0.0f / 0.0f);
    CHECK(s.bpm_milli == (uint32_t)(MOTH_TEMPO_MIN * 1000.0f),
          "NaN tempo lands on the minimum");
}

static void test_transport(void)
{
    static seq_t s;
    uint32_t t;
    int i;

    init(&s, 120.0f);
    for (i = 0; i < 100; i++) seq_process_block(&s, 32, NULL, NULL);
    t = s.tick;
    CHECK(t > 0, "a running clock ticks");
    memset(s_all_off, 0, sizeof s_all_off);
    seq_stop(&s);
    s_events = 0;
    seq_process_block(&s, 32, count_emit, NULL);
    CHECK(s.tick == t, "a stopped clock holds its tick");
    CHECK(s_events == SEQ_MAX_TRACKS && s_all_off[0] == 1 &&
              s_all_off[15] == 1,
          "STOP sends one all-notes-off per track");
    s_events = 0;
    seq_process_block(&s, 32, count_emit, NULL);
    CHECK(s_events == 0, "the control events go out once");
    seq_start(&s);
    seq_process_block(&s, 4096, NULL, NULL);
    CHECK(s.tick > t, "START resumes the clock");
}

static void test_locate(void)
{
    static seq_t s;
    mod_env_cfg_t ec;
    float mout[MOD_DEST_COUNT];

    init(&s, 133.0f);
    /* seq-14 part 2: cold-boot Bar 0 must fire mod_bar() on first block. */
    memset(&ec, 0, sizeof ec);
    ec.a_ms = 0.0f;
    ec.d_ms = 50.0f;
    ec.s = 0.7f;
    ec.r_ms = 50.0f;
    ec.shape = MOD_ENV_LIN;
    ec.trig = MOD_TRIG_BAR;
    (void)mod_env_cfg_set(0, 0, &ec);
    seq_process_block(&s, 32, NULL, NULL);
    mod_eval_track(0, mout);
    CHECK(mod_source(0, MOD_SRC_E1) > 0.0f,
          "seq-14: cold-boot Bar 0 triggers mod_bar()");

    seq_stop(&s);
    seq_locate(&s, 384u);
    CHECK(s.tick == 384u, "locate lands on the tick");
    CHECK(s.running == 0, "locate keeps the transport state");
    seq_locate(&s, 0u);
    CHECK(s.tick == 0u && s.frame == 0u, "locate to 0 rewinds");

    /* Play #2 after locate(0) must also fire Bar 0 consistently. */
    seq_start(&s);
    seq_process_block(&s, 32, NULL, NULL);
    mod_eval_track(0, mout);
    CHECK(mod_source(0, MOD_SRC_E1) > 0.0f,
          "seq-14: locate(0) re-arms Bar 0 mod_bar()");

    /* seq-9 part B: O(1) locate handles max MIDI SPP (393192) at 20 BPM. */
    seq_set_tempo(&s, 20.0f);
    seq_locate(&s, 393192u);
    CHECK(s.tick == 393192u && s.frac == 0u,
          "seq-9: O(1) locate lands on max MIDI SPP tick");
    CHECK(s.frame == ((uint64_t)393192u * s.tick_den) / s.tick_num,
          "seq-9: O(1) locate computes exact frame");
}

static void test_mute(void)
{
    static seq_t s;

    init(&s, 120.0f);
    memset(s_all_off, 0, sizeof s_all_off);
    seq_set_mute(&s, 3, 1);
    seq_process_block(&s, 32, count_emit, NULL);
    CHECK(s.track[3].cfg.mute == 1 && s_all_off[3] == 1,
          "mute releases the track's notes");
    seq_set_mute(&s, 3, 0);
    CHECK(s.track[3].cfg.mute == 0, "unmute");
    seq_set_mute(&s, 99, 1);
    CHECK(s.ctrl_count == 0, "a bad track is ignored");
}

typedef struct {
    int fired;
    uint8_t track;
    uint8_t note;
} hook_note_t;

static void hook_emit_note(void *user, seq_la_t *la, uint32_t block,
                           uint32_t tick)
{
    hook_note_t *hn = user;

    (void)tick;
    if (!hn->fired) {
        seq_event_t ev;

        memset(&ev, 0, sizeof ev);
        ev.track = hn->track;
        ev.note = hn->note;
        ev.velocity = 100;
        ev.flags = SEQ_EVF_ON;
        ev.lane = 1;
        (void)seq_la_push_event(la, block, &ev);
        hn->fired = 1;
    }
}

/* seq-1 & seq-21: seq_la_reset must not queue duplicate ALL_OFFs in seq.ctrl[]
 * that flush after tick_hook's block-0 NOTE_ON or overflow seq.ctrl after
 * seq_stop(); queued ctrl events must flush before tick_hook; drain late check
 * must be 32-bit wrap-safe. */
static void test_lookahead_reset_order(void)
{
    static seq_la_t la;
    seq_config_t cfg;
    seq_event_t evs[64];
    hook_note_t hn;
    uint32_t late = 0;
    int n, i, off_before = 0, on_seen = 0, off_after = 0;

    seq_config_defaults(&cfg);
    cfg.bpm = 120.0f;
    cfg.sample_rate = 44100.0f;
    CHECK(seq_la_init(&la, &cfg) == 0, "seq_la_init");

    hn.fired = 0;
    hn.track = 0;
    hn.note = 64;
    seq_la_set_tick_hook(&la, hook_emit_note, &hn);

    /* Reset at block 10: block 10 must get track-0 ALL_OFF before NOTE_ON,
     * and ZERO ALL_OFF after NOTE_ON in the same block. */
    seq_la_audio_block(&la, 10u);
    CHECK(seq_la_reset(&la, 10u) == 0, "seq_la_reset");
    n = seq_la_drain(&la, 10u, evs, 64, &late);
    CHECK(n == SEQ_MAX_TRACKS + 1, "reset block emits 16 ALL_OFF + 1 NOTE_ON");
    for (i = 0; i < n; i++) {
        if (evs[i].track == 0 && (evs[i].flags & SEQ_EVF_ON))
            on_seen++;
        else if (evs[i].track == 0 && (evs[i].flags & SEQ_EVF_ALL_OFF)) {
            if (on_seen) off_after++;
            else off_before++;
        }
    }
    CHECK(off_before == 1 && on_seen == 1 && off_after == 0,
          "seq-1: ALL_OFF precedes tick_hook NOTE_ON and none follows it");

    /* seq_stop() fills seq.ctrl[16]; seq_la_reset() must not overflow dropped. */
    seq_stop(&la.seq);
    CHECK(seq_la_reset(&la, 11u) == 0, "reset after stop");
    CHECK(la.seq.dropped == 0u, "seq-1: stop+reset does not overflow seq.ctrl");

    /* Queued mute (seq.ctrl[]) flushes before tick_hook on the same block. */
    {
        uint32_t next_blk = seq_la_produced(&la);

        hn.fired = 0;
        hn.track = 2;
        hn.note = 67;
        seq_set_mute(&la.seq, 2, 1);
        seq_la_audio_block(&la, next_blk);
        (void)seq_la_pump_max(&la, SEQ_LA_BLOCKS, 4);
        /* Drain blocks before next_blk, then check next_blk. */
        (void)seq_la_drain(&la, next_blk - 1u, evs, 64, &late);
        n = seq_la_drain(&la, next_blk, evs, 64, &late);
    }
    off_before = on_seen = off_after = 0;
    for (i = 0; i < n; i++) {
        if (evs[i].track == 2 && (evs[i].flags & SEQ_EVF_ON))
            on_seen++;
        else if (evs[i].track == 2 && (evs[i].flags & SEQ_EVF_ALL_OFF)) {
            if (on_seen) off_after++;
            else off_before++;
        }
    }
    CHECK(off_before == 1 && on_seen == 1 && off_after == 0,
          "seq-1: queued mute ALL_OFF flushes before tick_hook NOTE_ON");

    /* seq-21: wrap-safe late check when produced wraps past 0xFFFFFFFF -> 0. */
    atomic_store_explicit(&la.produced, 0u, memory_order_release);
    late = 0;
    (void)seq_la_drain(&la, 0xFFFFFFFFu, evs, 64, &late);
    CHECK(late == 0u, "seq-21: produced=0 ahead of block=0xFFFFFFFF is not late");
    atomic_store_explicit(&la.produced, 0xFFFFFFFFu, memory_order_release);
    late = 0;
    (void)seq_la_drain(&la, 0u, evs, 64, &late);
    CHECK(late == 1u, "seq-21: produced=0xFFFFFFFF behind block=0 is late");
}

int main(void)
{
    test_tick_rate();
    test_tempo_range();
    test_transport();
    test_locate();
    test_mute();
    test_lookahead_reset_order();
    printf("test_seq: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
