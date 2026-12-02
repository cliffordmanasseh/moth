/* Host tests for apps/composer/core/midi_io.c */
#include "midi_io.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

#define LOGN 4096
static struct { int port; midi_msg_t m; } g_log[LOGN];
static int g_n;

static int fake_send(int port, const midi_msg_t *m)
{
    if (g_n < LOGN) { g_log[g_n].port = port; g_log[g_n].m = *m; g_n++; }
    return 0;
}

static int count(midi_msg_type_t t, int port)
{
    int c = 0;
    for (int i = 0; i < g_n; i++)
        if (g_log[i].m.type == t && (port < 0 || g_log[i].port == port)) c++;
    return c;
}

static seq_event_t ev(int track, int note, int vel, int flags)
{
    seq_event_t e;
    memset(&e, 0, sizeof e);
    e.track = (uint8_t)track; e.note = (uint8_t)note;
    e.velocity = (uint8_t)vel; e.flags = (uint8_t)flags;
    return e;
}

static void test_note_out(void)
{
    midi_io_settings_t *s;
    seq_event_t e;

    midi_io_init(fake_send); g_n = 0;
    s = midi_io_settings();
    s->clock_out[0] = s->clock_out[1] = 0;
    s->send_transport = 0;
    s->out_ch[2] = 10;
    s->out_port[2] = 2u;                       /* DIN only */

    e = ev(2, 60, 100, SEQ_EVF_ON); midi_io_audio_note(&e);
    e = ev(3, 61, 100, SEQ_EVF_ON); midi_io_audio_note(&e);   /* no channel */
    midi_io_poll(0, 0, 0);
    CHECK(g_n == 1);
    CHECK(g_log[0].port == MIDI_IO_PORT_DIN);
    CHECK(g_log[0].m.type == MIDI_MSG_NOTE_ON);
    CHECK(g_log[0].m.channel == 9 && g_log[0].m.data1 == 60 && g_log[0].m.data2 == 100);

    /* channel changed while sounding: off goes to the old channel */
    s->out_ch[2] = 0;
    e = ev(2, 60, 0, SEQ_EVF_OFF); midi_io_audio_note(&e);
    midi_io_poll(0, 0, 0);
    CHECK(g_n == 2);
    CHECK(g_log[1].m.type == MIDI_MSG_NOTE_OFF && g_log[1].m.channel == 9);

    /* off for a note never sent: nothing */
    e = ev(2, 70, 0, SEQ_EVF_OFF); midi_io_audio_note(&e);
    midi_io_poll(0, 0, 0);
    CHECK(g_n == 2);

    /* all-off releases only what is sounding */
    s->out_ch[2] = 1;
    e = ev(2, 40, 90, SEQ_EVF_ON); midi_io_audio_note(&e);
    e = ev(2, 43, 90, SEQ_EVF_ON); midi_io_audio_note(&e);
    e = ev(2, 0, 0, SEQ_EVF_ALL_OFF); midi_io_audio_note(&e);
    midi_io_poll(0, 0, 0);
    CHECK(count(MIDI_MSG_NOTE_ON, -1) == 3);
    CHECK(count(MIDI_MSG_NOTE_OFF, -1) == 3);

    /* ring overflow is counted, never blocks */
    for (int i = 0; i < 300; i++) { e = ev(2, 50, 90, SEQ_EVF_ON); midi_io_audio_note(&e); }
    CHECK(midi_io_stat_dropped() == 300u - 256u);
    midi_io_poll(0, 0, 0);
}

static void test_cc_out(void)
{
    midi_io_settings_t *s;

    midi_io_init(fake_send); g_n = 0;
    s = midi_io_settings();
    s->clock_out[0] = s->clock_out[1] = 0;
    s->send_transport = 0;
    s->out_ch[4] = 7;
    s->out_port[4] = 1u;                       /* USB only */

    midi_io_send_cc(4, 74, 100);
    midi_io_send_cc(4, 1, 200);                /* clamped to 127 */
    midi_io_send_cc(5, 1, 50);                 /* no out channel */
    midi_io_poll(0, 0, 0);
    CHECK(g_n == 2);
    CHECK(g_log[0].port == MIDI_IO_PORT_USB);
    CHECK(g_log[0].m.type == MIDI_MSG_CC);
    CHECK(g_log[0].m.channel == 6 && g_log[0].m.data1 == 74 &&
          g_log[0].m.data2 == 100);
    CHECK(g_log[1].m.channel == 6 && g_log[1].m.data1 == 1 &&
          g_log[1].m.data2 == 127);

    /* an out-channel change between queue and poll uses the new channel */
    midi_io_send_cc(4, 7, 10);
    s->out_ch[4] = 0;
    midi_io_poll(0, 0, 0);
    CHECK(g_n == 2);

    /* ring overflow is counted, never blocks */
    s->out_ch[4] = 1;
    for (int i = 0; i < 100; i++) midi_io_send_cc(4, 11, i & 127);
    CHECK(midi_io_stat_cc_dropped() == 100u - 64u);
}

static void test_clock_out(void)
{
    midi_io_settings_t *s;
    seq_event_t e;

    midi_io_init(fake_send); g_n = 0;
    s = midi_io_settings();
    s->out_ch[0] = 1;

    midi_io_poll(0, 0, 1);                      /* start at 0 */
    CHECK(count(MIDI_MSG_START, -1) == 2);      /* USB + DIN */
    CHECK(count(MIDI_MSG_CLOCK, -1) == 2);      /* tick 0 clock on both */

    g_n = 0;
    for (uint32_t t = 1; t <= 96; t++) midi_io_poll(0, t, 1);
    CHECK(count(MIDI_MSG_CLOCK, MIDI_IO_PORT_USB) == 24);  /* one beat */

    /* stop: STOP + note-off for a sounding note */
    e = ev(0, 64, 100, SEQ_EVF_ON); midi_io_audio_note(&e);
    midi_io_poll(0, 97, 1);
    g_n = 0;
    midi_io_poll(0, 97, 0);
    CHECK(count(MIDI_MSG_STOP, -1) == 2);
    CHECK(count(MIDI_MSG_NOTE_OFF, -1) == 2);   /* USB + DIN */

    /* start mid-song: SPP (sixteenths) then CONTINUE */
    g_n = 0;
    midi_io_poll(0, 24u * 10u + 5u, 1);
    CHECK(count(MIDI_MSG_SONG_POSITION, -1) == 2);
    CHECK(count(MIDI_MSG_CONTINUE, -1) == 2);
    for (int i = 0; i < g_n; i++)
        if (g_log[i].m.type == MIDI_MSG_SONG_POSITION) CHECK(g_log[i].m.value == 10);

    /* locate backwards restarts the grid; no burst */
    g_n = 0;
    midi_io_poll(0, 1000, 1);
    int burst = count(MIDI_MSG_CLOCK, MIDI_IO_PORT_USB);
    CHECK(burst <= 8);
    g_n = 0;
    midi_io_poll(0, 8, 1);
    midi_io_poll(0, 12, 1);
    CHECK(count(MIDI_MSG_CLOCK, MIDI_IO_PORT_USB) >= 1);
}

static void test_clock_in(void)
{
    midi_io_settings_t *s;
    midi_msg_t m;
    uint32_t now = 1000, spp;
    float bpm = 0.0f;
    const uint32_t per = 20833u;               /* 120 bpm F8 interval */

    midi_io_init(fake_send); g_n = 0;
    s = midi_io_settings();
    s->clock_src = MIDI_IO_SRC_DIN;
    memset(&m, 0, sizeof m);

    /* clocks on the other port are swallowed but ignored */
    m.type = MIDI_MSG_CLOCK;
    for (int i = 0; i < 48; i++) { CHECK(midi_io_feed_in(MIDI_IO_PORT_USB, &m, now) == 1); now += per; }
    CHECK(!midi_io_ext_locked());

    /* notes are not consumed */
    m.type = MIDI_MSG_NOTE_ON;
    CHECK(midi_io_feed_in(MIDI_IO_PORT_DIN, &m, now) == 0);

    m.type = MIDI_MSG_START;
    midi_io_feed_in(MIDI_IO_PORT_DIN, &m, now);
    CHECK(midi_io_take_transport(&spp) == MIDI_IO_XPORT_START && spp == 0);
    CHECK(midi_io_take_transport(NULL) == MIDI_IO_XPORT_NONE);

    m.type = MIDI_MSG_CLOCK;
    for (int i = 0; i < 96; i++) {
        uint32_t jitter = (i & 1) ? 900u : 0u;   /* poll-loop jitter */
        midi_io_feed_in(MIDI_IO_PORT_DIN, &m, now + jitter);
        now += per;
    }
    CHECK(midi_io_ext_locked());
    CHECK(fabsf(midi_io_ext_bpm() - 120.0f) < 1.0f);

    /* in phase: plain tempo; behind by 8 ticks: a little faster */
    CHECK(midi_io_ext_tempo(now, 96u * 4u, &bpm) == 1);
    CHECK(fabsf(bpm - 120.0f) < 1.0f);
    CHECK(midi_io_ext_tempo(now + 30000u, 96u * 4u - 8u, &bpm) == 1);
    CHECK(bpm > 121.0f && bpm < 125.0f);
    /* rate limit */
    CHECK(midi_io_ext_tempo(now + 30001u, 0, &bpm) == 0);

    /* SPP + CONTINUE */
    m.type = MIDI_MSG_STOP; midi_io_feed_in(MIDI_IO_PORT_DIN, &m, now);
    CHECK(midi_io_take_transport(NULL) == MIDI_IO_XPORT_STOP);
    m.type = MIDI_MSG_SONG_POSITION; m.value = 32;
    midi_io_feed_in(MIDI_IO_PORT_DIN, &m, now);
    m.type = MIDI_MSG_CONTINUE; midi_io_feed_in(MIDI_IO_PORT_DIN, &m, now);
    CHECK(midi_io_take_transport(&spp) == MIDI_IO_XPORT_CONTINUE && spp == 32u * 24u);

    /* clock lost after 0.5 s */
    midi_io_poll(now + 600000u, 0, 0);
    CHECK(!midi_io_ext_locked());

    /* internal source: no external tempo */
    s->clock_src = MIDI_IO_SRC_INT;
    CHECK(midi_io_ext_tempo(now + 900000u, 0, &bpm) == 0);
}

int main(void)
{
    test_note_out();
    test_cc_out();
    test_clock_out();
    test_clock_in();
    printf("test_midi_io: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
