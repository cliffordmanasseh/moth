/* The sequencer clock: tempo, tick rate, transport, locate, mutes and the
 * control events.  The lanes (test_stepseq, test_lane_audio) make the
 * notes; this covers the clock they run on. */

#include "seq.h"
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

    init(&s, 133.0f);
    seq_stop(&s);
    seq_locate(&s, 384u);
    CHECK(s.tick == 384u, "locate lands on the tick");
    CHECK(s.running == 0, "locate keeps the transport state");
    seq_locate(&s, 0u);
    CHECK(s.tick == 0u && s.frame == 0u, "locate to 0 rewinds");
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

int main(void)
{
    test_tick_rate();
    test_tempo_range();
    test_transport();
    test_locate();
    test_mute();
    printf("test_seq: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
