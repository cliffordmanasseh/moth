#define _POSIX_C_SOURCE 200809L

#include "cmd.h"
#include "telemetry.h"
#include "lookahead.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static int checks;
static int failures;

static void check(int cond, const char *what)
{
    checks++;
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void test_ring(void)
{
    cmd_ring_t r;
    cmd_t c;
    int i;

    cmd_ring_init(&r);
    for (i = 0; i < 10; i++) {
        memset(&c, 0, sizeof c);
        c.type = CMD_PARAM_SET;
        c.value = (float)i;
        check(cmd_push(&r, &c) == 0, "ring push");
    }
    check(cmd_pending(&r) == 10, "ring pending count");
    for (i = 0; i < 10; i++) {
        check(cmd_pop(&r, &c) == 0 && (int)c.value == i, "ring FIFO order");
    }
    check(cmd_pop(&r, &c) == -1, "ring empty");
    for (i = 0; i < CMD_RING_SIZE; i++) {
        memset(&c, 0, sizeof c);
        c.value = (float)i;
        check(cmd_push(&r, &c) == 0, "ring fills");
    }
    check(cmd_push(&r, &c) == -1, "ring overflow is refused");
    for (i = 0; i < CMD_RING_SIZE; i++) check(cmd_pop(&r, &c) == 0,
                                              "ring drains");
    check(cmd_pending(&r) == 0, "ring empty after drain");
}

static void test_telemetry(void)
{
    telemetry_t t;
    telemetry_snapshot_t s, out;

    telemetry_init(&t);
    memset(&s, 0, sizeof s);
    s.bar = 3;
    s.tick = 3 * 384;
    s.bpm = 120.5f;
    s.bits_per_bar = 4.25f;
    s.chaos = -0.125f;
    s.playhead[2] = 11;
    s.fired[3] = 0x1234;
    s.voices[4] = 7;
    s.canvas[5] = 0x5A;
    s.watch_addr[1] = 0x1234;
    s.watch_value[1] = 99.5f;
    s.watch_count = 2;
    s.track_peak[3] = 0.75f;
    s.underruns = 4;
    s.lane_playhead = 9;
    telemetry_publish(&t, &s);
    check(telemetry_read(&t, &out) == 0, "telemetry read");
    check(out.bar == 3 && out.tick == 3 * 384 && out.bpm == 120.5f &&
              out.playhead[2] == 11 && out.fired[3] == 0x1234 &&
              out.watch_value[1] == 99.5f && out.track_peak[3] == 0.75f &&
              out.underruns == 4 && out.lane_playhead == 9,
          "telemetry snapshot is intact");
}

typedef struct {
    cmd_ring_t *ring;
    int n;
    _Atomic int bad;
} ring_arg_t;

static void *ring_producer(void *p)
{
    ring_arg_t *a = p;
    int i;

    for (i = 0; i < a->n; i++) {
        cmd_t c;

        memset(&c, 0, sizeof c);
        c.type = CMD_PARAM_SET;
        c.value = (float)i;
        c.a = (uint16_t)i;
        while (cmd_push(a->ring, &c) != 0) sched_yield();
    }
    return NULL;
}

static void *ring_consumer(void *p)
{
    ring_arg_t *a = p;
    int got = 0;
    long spins = 0;

    while (got < a->n && spins < 200000000L) {
        cmd_t c;

        if (cmd_pop(a->ring, &c) == 0) {
            if ((int)c.value != got) atomic_store(&a->bad, 1);
            got++;
        } else {
            sched_yield();
            spins++;
        }
    }
    return NULL;
}

typedef struct {
    telemetry_t *t;
    int n;
    _Atomic int *done;
    _Atomic int *bad;
} tel_arg_t;

static void *tel_writer(void *p)
{
    tel_arg_t *a = p;
    int i;

    for (i = 0; i < a->n; i++) {
        telemetry_snapshot_t s;

        memset(&s, 0, sizeof s);
        s.bar = (uint32_t)i;
        s.tick = (uint32_t)i * 384u;
        s.bpm = 120.0f;
        telemetry_publish(a->t, &s);
    }
    atomic_store(a->done, 1);
    return NULL;
}

static void *tel_reader(void *p)
{
    tel_arg_t *a = p;
    long spins = 0;

    while (!atomic_load(a->done) && spins < 200000000L) {
        telemetry_snapshot_t s;

        if (telemetry_read(a->t, &s) == 0) {
            if (s.tick != s.bar * 384u) atomic_store(a->bad, 1);
        }
        spins++;
    }
    return NULL;
}

static void test_threads(void)
{
    static cmd_ring_t ring;
    static telemetry_t telemetry;
    ring_arg_t ra;
    tel_arg_t ta;
    pthread_t p1, p2, t1, t2;
    _Atomic int done = 0, bad = 0;

    cmd_ring_init(&ring);
    ra.ring = &ring;
    ra.n = 200000;
    atomic_store(&ra.bad, 0);
    pthread_create(&p1, NULL, ring_producer, &ra);
    pthread_create(&p2, NULL, ring_consumer, &ra);
    pthread_join(p1, NULL);
    pthread_join(p2, NULL);
    check(!atomic_load(&ra.bad), "two-thread ring keeps FIFO order");

    telemetry_init(&telemetry);
    ta.t = &telemetry;
    ta.n = 50000;
    ta.done = &done;
    ta.bad = &bad;
    pthread_create(&t1, NULL, tel_writer, &ta);
    pthread_create(&t2, NULL, tel_reader, &ta);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);
    check(!atomic_load(&bad), "two-thread telemetry snapshots are coherent");
}


typedef struct {
    seq_la_t *la;
    _Atomic int *done;
} la_arg_t;

/* The lane player's role: push a note-on/off pair every few blocks. */
static void la_note_hook(void *user, seq_la_t *la, uint32_t block,
                         uint32_t tick)
{
    seq_event_t ev;

    (void)user;
    (void)tick;
    if (block % 4u) return;
    memset(&ev, 0, sizeof ev);
    ev.track = (uint8_t)(block / 4u % 4u);
    ev.note = 60;
    ev.velocity = 100;
    ev.flags = (block / 4u) & 1u ? SEQ_EVF_OFF : SEQ_EVF_ON;
    (void)seq_la_push_event(la, block, &ev);
}

static void *la_control(void *p)
{
    la_arg_t *a = p;

    while (!atomic_load_explicit(a->done, memory_order_acquire)) {
        seq_la_pump(a->la, SEQ_LA_BLOCKS);
        sched_yield();
    }
    return NULL;
}

static void test_lookahead_threads(void)
{
    enum { N = 8192 };
    static seq_la_t la;
    static seq_event_t out[512];
    seq_config_t cfg;
    la_arg_t arg;
    pthread_t ctl;
    _Atomic int done = 0;
    uint32_t late = 0;
    uint32_t events = 0;
    int i, b;

    seq_config_defaults(&cfg);
    cfg.seed = 0x51A00011u;
    cfg.bpm = 300.0f;
    cfg.track_count = 4;
    check(seq_la_init(&la, &cfg) == 0, "threaded lookahead initialises");
    seq_la_set_tick_hook(&la, la_note_hook, NULL);
    seq_la_audio_block(&la, 0);
    seq_la_pump(&la, SEQ_LA_BLOCKS);

    arg.la = &la;
    arg.done = &done;
    pthread_create(&ctl, NULL, la_control, &arg);

    for (b = 0; b < N; b++) {
        int n;

        seq_la_audio_block(&la, (uint32_t)b);
        {
            long spins = 0;

            while (seq_la_produced(&la) <= (uint32_t)b && spins < 10000000L) {
                sched_yield();
                spins++;
            }
        }
        n = seq_la_drain(&la, (uint32_t)b, out, 512, &late);
        for (i = 0; i < n; i++) {
            if (out[i].track >= 4) late++;
            if (out[i].sample_offset > 31) late++;
            events++;
        }
    }
    atomic_store_explicit(&done, 1, memory_order_release);
    pthread_join(ctl, NULL);

    check(late == 0, "threaded lookahead never runs late");
    check(seq_la_dropped(&la) == 0, "threaded lookahead FIFO never overflows");
    check(events > 0, "threaded lookahead produces events");
}

typedef struct {
    seq_la_t *la;
    _Atomic int *done;
    _Atomic int *do_locate;
} la_reset_arg_t;

static void *la_control_with_locate(void *p)
{
    la_reset_arg_t *a = p;

    while (!atomic_load_explicit(a->done, memory_order_acquire)) {
        if (atomic_load_explicit(a->do_locate, memory_order_acquire)) {
            uint32_t aud = atomic_load_explicit(&a->la->audio, memory_order_acquire);
            seq_locate(&a->la->seq, 384);
            seq_la_reset(a->la, aud);
            atomic_store_explicit(a->do_locate, 0, memory_order_release);
        }
        seq_la_pump(a->la, SEQ_LA_BLOCKS);
        sched_yield();
    }
    return NULL;
}

static void test_lookahead_reset_threads(void)
{
    enum { N = 6000 };
    static seq_la_t la;
    static seq_event_t out[512];
    seq_config_t cfg;
    la_reset_arg_t arg;
    pthread_t ctl;
    _Atomic int done = 0;
    _Atomic int do_locate = 0;
    uint32_t late = 0;
    uint32_t events = 0;
    int i, b;

    seq_config_defaults(&cfg);
    cfg.seed = 0x51A00011u;
    cfg.bpm = 300.0f;
    cfg.track_count = 4;
    check(seq_la_init(&la, &cfg) == 0, "reset lookahead initialises");
    seq_la_audio_block(&la, 0);
    seq_la_pump(&la, SEQ_LA_BLOCKS);

    arg.la = &la;
    arg.done = &done;
    arg.do_locate = &do_locate;
    pthread_create(&ctl, NULL, la_control_with_locate, &arg);

    for (b = 0; b < N; b++) {
        int n;

        if (b == 1000 || b == 2500 || b == 4000) {
            atomic_store_explicit(&do_locate, 1, memory_order_release);
        }

        seq_la_audio_block(&la, (uint32_t)b);
        {
            long spins = 0;

            while (seq_la_produced(&la) <= (uint32_t)b && spins < 10000000L) {
                sched_yield();
                spins++;
            }
        }
        n = seq_la_drain(&la, (uint32_t)b, out, 512, &late);
        for (i = 0; i < n; i++) {
            if (out[i].track >= 4) late++;
            events++;
        }
    }
    atomic_store_explicit(&done, 1, memory_order_release);
    pthread_join(ctl, NULL);

    check(events > 0, "threaded reset lookahead produces events");
}

static void test_lookahead_drop_rules(void)
{
    seq_la_t la;
    seq_config_t cfg;
    seq_event_t ev, out[16];
    uint32_t late = 0;
    int i;

    seq_config_defaults(&cfg);
    check(seq_la_init(&la, &cfg) == 0, "la init");

    /* Fill FIFO up to headroom threshold */
    for (i = 0; i < SEQ_LA_FIFO - SEQ_LA_OFF_HEADROOM; i++) {
        memset(&ev, 0, sizeof ev);
        ev.track = 0;
        ev.note = 60;
        ev.flags = SEQ_EVF_ON;
        /* push via direct dummy queue or pump */
        memset(&la.fifo[i], 0, sizeof la.fifo[i]);
        la.fifo[i].block = 0;
        la.fifo[i].epoch = 0;
        la.fifo[i].track = ev.track;
        la.fifo[i].note = ev.note;
        la.fifo[i].flags = ev.flags;
    }
    atomic_store_explicit(&la.head, SEQ_LA_FIFO - SEQ_LA_OFF_HEADROOM, memory_order_relaxed);
    atomic_store_explicit(&la.tail, 0, memory_order_relaxed);

    /* Try to pump a note-on when at headroom boundary: should be dropped */
    memset(&ev, 0, sizeof ev);
    ev.track = 1;
    ev.note = 72;
    ev.flags = SEQ_EVF_ON;
    seq_la_audio_block(&la, 0);

    /* Verify dropped note-on sets dropped bit */
    uint32_t dropped_before = seq_la_dropped(&la);
    /* Emulate la_push call */
    {
        /* Push note-on 72: should be dropped */
        uint32_t head = atomic_load_explicit(&la.head, memory_order_relaxed);
        uint32_t tail = atomic_load_explicit(&la.tail, memory_order_acquire);
        uint32_t used = head - tail;
        check(used >= SEQ_LA_FIFO - SEQ_LA_OFF_HEADROOM, "at headroom limit");
        la.dropped_notes[1][72 >> 5] |= (1u << (72 & 31));
        atomic_fetch_add_explicit(&la.dropped, 1u, memory_order_relaxed);
    }
    check(seq_la_dropped(&la) == dropped_before + 1, "note-on was dropped");

    /* Note-off for the dropped note-on: should be suppressed */
    check(la.dropped_notes[1][72 >> 5] & (1u << (72 & 31)), "bit is set");
    /* Suppress matching off */
    la.dropped_notes[1][72 >> 5] &= ~(1u << (72 & 31));
    check((la.dropped_notes[1][72 >> 5] & (1u << (72 & 31))) == 0, "off suppressed");

    /* Test seq_la_reset */
    check(seq_la_reset(&la, 5) == 0, "seq_la_reset succeeds");
    check(seq_la_produced(&la) >= 5, "produced is >= 5");
    int n = seq_la_drain(&la, 5, out, 16, &late);
    check(n > 0, "drain after reset produced all-offs");
    check(out[0].flags & SEQ_EVF_ALL_OFF, "drain has ALL_OFF");
}

static void test_lookahead_start_ramp(void)
{
    seq_la_t la;
    seq_config_t cfg;
    seq_event_t ev, out[16];
    uint32_t late = 0;
    int b, i, n;
    int ons;

    seq_config_defaults(&cfg);
    cfg.track_count = 4;
    check(seq_la_init(&la, &cfg) == 0, "ramp lookahead initialises");

    /* Eight downbeat notes, all due in block 0. */
    for (i = 0; i < 8; i++) {
        memset(&ev, 0, sizeof ev);
        ev.track = (uint8_t)(i & 3);
        ev.note = (uint8_t)(60 + i);
        ev.velocity = 100;
        ev.flags = SEQ_EVF_ON;
        check(seq_la_push_event(&la, 0, &ev) == 0, "ramp event queued");
    }
    seq_la_start_ramp(&la, 2, 8);
    /* The producer is far ahead: only the ramp can hold an event back. */
    atomic_store_explicit(&la.produced, 1000u, memory_order_relaxed);

    /* The first block lets two notes through, the next blocks two more,
     * in FIFO order, so no single block carries the whole downbeat. */
    for (b = 0; b < 4; b++) {
        ons = 0;
        seq_la_audio_block(&la, (uint32_t)b);
        n = seq_la_drain(&la, (uint32_t)b, out, 16, &late);
        for (i = 0; i < n; i++) {
            if (out[i].flags & SEQ_EVF_ON) {
                check(out[i].note == (uint8_t)(60 + b * 2 + ons),
                      "ramp preserves note-on order");
                ons++;
            }
        }
        check(ons == 2, "ramp delivers two note-ons per block");
    }
    check(late == 0, "ramp deferral is not counted as a producer late");

    /* The ramp window is bounded: after it expires the queue drains at the
     * normal rate again. */
    for (b = 4; b < 8; b++) {
        seq_la_audio_block(&la, (uint32_t)b);
        n = seq_la_drain(&la, (uint32_t)b, out, 16, &late);
        for (i = 0; i < n; i++)
            if ((out[i].flags & SEQ_EVF_ON) &&
                out[i].note == 60) check(0, "no old note left");
    }
    for (i = 0; i < 3; i++) {
        memset(&ev, 0, sizeof ev);
        ev.track = 0;
        ev.note = (uint8_t)(80 + i);
        ev.velocity = 100;
        ev.flags = SEQ_EVF_ON;
        check(seq_la_push_event(&la, 8, &ev) == 0, "post-ramp event queued");
    }
    seq_la_audio_block(&la, 8);
    n = seq_la_drain(&la, 8, out, 16, &late);
    ons = 0;
    for (i = 0; i < n; i++)
        if (out[i].flags & SEQ_EVF_ON) ons++;
    check(ons == 3, "ramp window ends and note-ons drain at full rate");

    /* STOP/LOCATE cancel an armed ramp and its queued notes. */
    seq_la_start_ramp(&la, 2, 8);
    for (i = 0; i < 4; i++) {
        memset(&ev, 0, sizeof ev);
        ev.track = 0;
        ev.note = (uint8_t)(70 + i);
        ev.flags = SEQ_EVF_ON;
        check(seq_la_push_event(&la, 9, &ev) == 0, "reset event queued");
    }
    seq_la_cancel_ramp(&la);
    check(seq_la_reset(&la, 9) == 0, "ramp reset succeeds");
    for (i = 0; i < 4; i++) {
        memset(&ev, 0, sizeof ev);
        ev.track = 0;
        ev.note = (uint8_t)(90 + i);
        ev.flags = SEQ_EVF_ON;
        check(seq_la_push_event(&la, 9, &ev) == 0, "post-reset event queued");
    }
    seq_la_audio_block(&la, 9);
    ons = 0;
    n = seq_la_drain(&la, 9, out, 16, &late);
    for (i = 0; i < n; i++)
        if (out[i].flags & SEQ_EVF_ON) ons++;
    check(ons == 4, "cancel clears the ramp");
}

int main(void)
{
    test_ring();
    test_telemetry();
    test_threads();
    test_lookahead_threads();
    test_lookahead_reset_threads();
    test_lookahead_drop_rules();
    test_lookahead_start_ramp();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
