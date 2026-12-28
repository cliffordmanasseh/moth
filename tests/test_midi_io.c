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

static int idx_of(midi_msg_type_t t, int note)
{
    for (int i = 0; i < g_n; i++)
        if (g_log[i].m.type == t && g_log[i].m.data1 == note) return i;
    return -1;
}

static void lane_ev(int track, int note, int flags, int lane)
{
    seq_event_t e = ev(track, note, 100, flags);
    e.lane = (uint8_t)lane;
    midi_io_audio_note(&e);
}

/* A SLIDE / TIE step moves the lane voice: the sequencer cancels the old
 * note's off, so MIDI out has to release it (after the new note-on, so a
 * mono synth glides). */
static void test_lane_legato(void)
{
    midi_io_settings_t *s;

    midi_io_init(fake_send); g_n = 0;
    s = midi_io_settings();
    s->clock_out[0] = s->clock_out[1] = 0;
    s->send_transport = 0;
    s->out_ch[1] = 3;
    s->out_port[1] = 2u;

    lane_ev(1, 60, SEQ_EVF_ON, 1);
    lane_ev(1, 67, SEQ_EVF_ON | SEQ_EVF_SLIDE, 1);   /* no off for 60 */
    lane_ev(1, 67, SEQ_EVF_OFF, 1);
    midi_io_poll(0, 0, 0);
    CHECK(count(MIDI_MSG_NOTE_ON, -1) == 2);
    CHECK(count(MIDI_MSG_NOTE_OFF, -1) == 2);
    CHECK(idx_of(MIDI_MSG_NOTE_OFF, 60) > idx_of(MIDI_MSG_NOTE_ON, 67));
    CHECK(idx_of(MIDI_MSG_NOTE_OFF, 67) > idx_of(MIDI_MSG_NOTE_OFF, 60));

    /* TIE into the same pitch carries the note: no re-attack */
    g_n = 0;
    lane_ev(1, 62, SEQ_EVF_ON, 2);
    lane_ev(1, 62, SEQ_EVF_ON | SEQ_EVF_TIE, 2);
    lane_ev(1, 62, SEQ_EVF_OFF, 2);
    midi_io_poll(0, 0, 0);
    CHECK(count(MIDI_MSG_NOTE_ON, -1) == 1);
    CHECK(count(MIDI_MSG_NOTE_OFF, -1) == 1);

    /* a released lane note never cuts another lane's same pitch */
    g_n = 0;
    lane_ev(1, 50, SEQ_EVF_ON, 3);
    lane_ev(1, 50, SEQ_EVF_OFF, 3);
    lane_ev(1, 50, SEQ_EVF_ON, 4);
    lane_ev(1, 55, SEQ_EVF_ON | SEQ_EVF_SLIDE, 3);
    midi_io_poll(0, 0, 0);
    CHECK(count(MIDI_MSG_NOTE_OFF, -1) == 1);       /* lane 3's own off */

    /* a slide whose new note's channel is off still releases the old */
    g_n = 0;
    lane_ev(1, 40, SEQ_EVF_ON, 5);
    midi_io_poll(0, 0, 0);
    s->out_ch[1] = 0;
    lane_ev(1, 43, SEQ_EVF_OFF, 6);                 /* queued: offs pass */
    s->out_ch[1] = 3;
    lane_ev(1, 43, SEQ_EVF_ON | SEQ_EVF_TIE, 5);
    s->out_ch[1] = 0;
    midi_io_poll(0, 0, 0);
    CHECK(idx_of(MIDI_MSG_NOTE_OFF, 40) >= 0);
    CHECK(count(MIDI_MSG_NOTE_ON, -1) == 1);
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

/* Slaved to a port (or with clock_out disabled on a port): clock and
 * transport never echo back to the master or leak onto a muted port.
 * Short backward locates (< 1 beat) restart the clock grid immediately.
 * External START while already playing releases notes and re-emits START. */
static void test_transport_and_locate(void)
{
    midi_io_settings_t *s;
    midi_msg_t m;
    seq_event_t e;

    midi_io_init(fake_send); g_n = 0;
    s = midi_io_settings();
    s->clock_src = MIDI_IO_SRC_USB;
    midi_io_poll(0, 0, 1);
    for (uint32_t t = 1; t <= 24; t++) midi_io_poll(0, t, 1);
    midi_io_poll(0, 25, 0);
    CHECK(count(MIDI_MSG_START, MIDI_IO_PORT_USB) == 0);
    CHECK(count(MIDI_MSG_STOP, MIDI_IO_PORT_USB) == 0);
    CHECK(count(MIDI_MSG_CLOCK, MIDI_IO_PORT_USB) == 0);
    CHECK(count(MIDI_MSG_START, MIDI_IO_PORT_DIN) == 1);
    CHECK(count(MIDI_MSG_STOP, MIDI_IO_PORT_DIN) == 1);
    CHECK(count(MIDI_MSG_CLOCK, MIDI_IO_PORT_DIN) == 7);

    /* INT with USB clock out disabled: transport also respects clock_out[] */
    g_n = 0;
    s->clock_src = MIDI_IO_SRC_INT;
    s->clock_out[MIDI_IO_PORT_USB] = 0;
    s->clock_out[MIDI_IO_PORT_DIN] = 1;
    midi_io_poll(0, 0, 1);
    midi_io_poll(0, 0, 0);
    CHECK(count(MIDI_MSG_START, MIDI_IO_PORT_USB) == 0);
    CHECK(count(MIDI_MSG_STOP, MIDI_IO_PORT_USB) == 0);
    CHECK(count(MIDI_MSG_START, MIDI_IO_PORT_DIN) == 1);
    CHECK(count(MIDI_MSG_STOP, MIDI_IO_PORT_DIN) == 1);

    /* short backward locate (48 -> 0, <= 96 ticks): 13 clocks over 0..48 */
    midi_io_init(fake_send); g_n = 0;
    midi_io_poll(0, 0, 1);
    for (uint32_t t = 1; t <= 48; t++) midi_io_poll(0, t, 1);
    g_n = 0;
    for (uint32_t t = 0; t <= 48; t++) midi_io_poll(0, t, 1);
    CHECK(count(MIDI_MSG_CLOCK, MIDI_IO_PORT_USB) == 13);

    /* external START while already playing: releases notes & emits START */
    midi_io_init(fake_send); g_n = 0;
    s = midi_io_settings();
    s->clock_src = MIDI_IO_SRC_USB;
    s->out_ch[0] = 1;
    s->out_port[0] = 2u;
    midi_io_poll(0, 0, 1);
    e = ev(0, 60, 100, SEQ_EVF_ON); midi_io_audio_note(&e);
    midi_io_poll(0, 24, 1);
    g_n = 0;
    memset(&m, 0, sizeof m);
    m.type = MIDI_MSG_START;
    midi_io_feed_in(MIDI_IO_PORT_USB, &m, 1000u);
    CHECK(midi_io_take_transport(NULL) == MIDI_IO_XPORT_START);
    midi_io_poll(1000u, 0, 1);
    CHECK(count(MIDI_MSG_NOTE_OFF, MIDI_IO_PORT_DIN) == 1);
    CHECK(count(MIDI_MSG_START, MIDI_IO_PORT_DIN) == 1);
    CHECK(count(MIDI_MSG_START, MIDI_IO_PORT_USB) == 0);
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

/* Clock loss (>500 ms) or clock_src switch clears period, running state,
 * and last-BPM cache so relocking restores tempo and snaps to a new BPM. */
static void test_clock_reset_and_switch(void)
{
    midi_io_settings_t *s;
    midi_msg_t m;
    uint32_t now = 1000u;
    float bpm = 0.0f;

    midi_io_init(fake_send); g_n = 0;
    s = midi_io_settings();
    s->clock_src = MIDI_IO_SRC_DIN;
    memset(&m, 0, sizeof m);

    /* 1) Lock to 120 BPM, lose clock, relock to 120 BPM -> must emit tempo */
    m.type = MIDI_MSG_CLOCK;
    for (int i = 0; i < 24; i++) { midi_io_feed_in(MIDI_IO_PORT_DIN, &m, now); now += 20833u; }
    CHECK(midi_io_ext_locked());
    CHECK(midi_io_ext_tempo(now, 0, &bpm) == 1 && fabsf(bpm - 120.0f) < 0.5f);

    now += 600000u;
    midi_io_poll(now, 0, 0);
    CHECK(!midi_io_ext_locked());
    CHECK(midi_io_ext_bpm() == 0.0f);

    for (int i = 0; i < 24; i++) { midi_io_feed_in(MIDI_IO_PORT_DIN, &m, now); now += 20833u; }
    CHECK(midi_io_ext_locked());
    bpm = 0.0f;
    CHECK(midi_io_ext_tempo(now, 0, &bpm) == 1 && fabsf(bpm - 120.0f) < 0.5f);

    /* 2) Lose clock, reconnect 160 BPM master -> snaps immediately after 24 clocks */
    now += 600000u;
    midi_io_poll(now, 0, 0);
    for (int i = 0; i < 24; i++) { midi_io_feed_in(MIDI_IO_PORT_DIN, &m, now); now += 15625u; }
    CHECK(midi_io_ext_locked());
    CHECK(fabsf(midi_io_ext_bpm() - 160.0f) < 0.5f);

    /* 3) Switch clock_src DIN -> USB while running: resets lock, period, running */
    m.type = MIDI_MSG_START;
    midi_io_feed_in(MIDI_IO_PORT_DIN, &m, now);
    m.type = MIDI_MSG_CLOCK;
    for (int i = 0; i < 16; i++) { midi_io_feed_in(MIDI_IO_PORT_DIN, &m, now); now += 15625u; }
    s->clock_src = MIDI_IO_SRC_USB;
    CHECK(!midi_io_ext_locked());
    CHECK(midi_io_ext_bpm() == 0.0f);
    for (int i = 0; i < 24; i++) { midi_io_feed_in(MIDI_IO_PORT_USB, &m, now); now += 17857u; } /* 140 BPM */
    CHECK(midi_io_ext_locked());
    bpm = 0.0f;
    CHECK(midi_io_ext_tempo(now, 0, &bpm) == 1 && fabsf(bpm - 140.0f) < 0.5f);
}

/* Main-loop stalls batch multiple 0xF8 clocks together; measured BPM must
 * stay unbiased instead of drifting slow when short burst intervals drop. */
static void test_clock_in_stall_bias(void)
{
    midi_io_settings_t *s;
    midi_msg_t m;
    const uint32_t per = 20833u;               /* 120.00 BPM */
    uint32_t t = 10000u;

    midi_io_init(fake_send); g_n = 0;
    s = midi_io_settings();
    s->clock_src = MIDI_IO_SRC_DIN;
    memset(&m, 0, sizeof m);
    m.type = MIDI_MSG_CLOCK;

    /* 1) One 25 ms main-loop stall per beat (2 clocks popped 10 us apart) */
    for (int i = 0; i < 240; i++) {
        uint32_t ideal = t + (uint32_t)i * per;
        int phase = i % 24;
        uint32_t seen = ideal;
        if (phase == 22) seen = ideal + per + 100u;       /* delayed to next clock */
        else if (phase == 23) seen = ideal + 110u;        /* popped 10 us later    */
        midi_io_feed_in(MIDI_IO_PORT_DIN, &m, seen);
    }
    CHECK(midi_io_ext_locked());
    CHECK(fabsf(midi_io_ext_bpm() - 120.0f) < 0.2f);

    /* 2) 100 ms SD stall: 5 clocks drained back-to-back with identical ISR ts */
    uint32_t base = t + 240u * per;
    for (int i = 0; i < 5; i++)
        midi_io_feed_in(MIDI_IO_PORT_DIN, &m, base + 4u * per);
    CHECK(fabsf(midi_io_ext_bpm() - 120.0f) < 0.2f);
    for (int i = 5; i < 29; i++)
        midi_io_feed_in(MIDI_IO_PORT_DIN, &m, base + (uint32_t)i * per);
    CHECK(fabsf(midi_io_ext_bpm() - 120.0f) < 0.2f);

    /* 3) Tempo change 120 -> 150 BPM settles within one beat (24 intervals) */
    uint32_t cur = base + 28u * per;
    for (int i = 0; i < 24; i++) {
        cur += 16667u;                         /* 150.00 BPM */
        midi_io_feed_in(MIDI_IO_PORT_DIN, &m, cur);
    }
    CHECK(fabsf(midi_io_ext_bpm() - 150.0f) < 0.2f);

    /* 4) 32-bit microsecond counter wrap stays accurate */
    midi_io_init(fake_send);
    s = midi_io_settings();
    s->clock_src = MIDI_IO_SRC_USB;
    cur = 0xFFFF0000u;
    for (int i = 0; i < 32; i++) {
        midi_io_feed_in(MIDI_IO_PORT_USB, &m, cur);
        cur += per;
    }
    CHECK(midi_io_ext_locked());
    CHECK(fabsf(midi_io_ext_bpm() - 120.0f) < 0.2f);
}

int main(void)
{
    test_note_out();
    test_lane_legato();
    test_cc_out();
    test_clock_out();
    test_transport_and_locate();
    test_clock_in();
    test_clock_reset_and_switch();
    test_clock_in_stall_bias();
    printf("test_midi_io: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
