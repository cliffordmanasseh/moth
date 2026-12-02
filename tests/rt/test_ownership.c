/* Ownership/TSAN test: main sends sequencer commands, the control thread
 * owns seq_t, and the audio thread owns the engine and the event FIFO
 * consumer side.  The only main write to seq_t is a save while the control
 * section is excluded (the board masks PendSV; the host uses the same
 * mutex).  Expected: no TSAN reports. */
#define _POSIX_C_SOURCE 200809L

#include "engine.h"
#include "seq.h"
#include "lookahead.h"
#include "out.h"
#include "model.h"
#include "cmd.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static seq_la_t la;
static engine_t eng;
static seq_out_state_t out_state;
static cmd_ring_t ring;
static pthread_mutex_t seq_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint32_t ack_count;
static _Atomic int stop_threads;
static _Atomic uint32_t late_count;
static uint8_t save_buf[512 * 1024];

static int handle_cmd(const cmd_t *c)
{
    uint32_t audio = atomic_load_explicit(&la.audio, memory_order_acquire);

    switch (c->type) {
    case CMD_SEQ_START:
        seq_start(&la.seq);
        (void)seq_la_reset(&la, audio);
        break;
    case CMD_SEQ_STOP:
        seq_stop(&la.seq);
        (void)seq_la_reset(&la, audio);
        break;
    case CMD_SEQ_TEMPO:
        seq_set_tempo(&la.seq, c->value);
        break;
    case CMD_SEQ_LOCATE:
        seq_locate(&la.seq, ((uint32_t)c->b << 16) | c->a);
        (void)seq_la_reset(&la, audio);
        break;
    case CMD_TRACK_MUTE:
        seq_set_mute(&la.seq, c->scope, c->a ? 1 : 0);
        break;
    default:
        return -1;
    }
    return 0;
}

static void *control_main(void *arg)
{
    (void)arg;
    while (!atomic_load_explicit(&stop_threads, memory_order_relaxed)) {
        cmd_t c;

        uint32_t processed = 0;

        pthread_mutex_lock(&seq_lock);
        while (cmd_pop(&ring, &c) == 0) {
            (void)handle_cmd(&c);
            processed++;
        }
        (void)seq_la_pump(&la, SEQ_LA_BLOCKS);
        if (processed)
            atomic_fetch_add_explicit(&ack_count, processed,
                                      memory_order_release);
        pthread_mutex_unlock(&seq_lock);
        sched_yield();
    }
    return NULL;
}

static void *audio_main(void *arg)
{
    seq_event_t evs[64];
    float left[32], right[32];
    uint32_t block;

    (void)arg;
    for (block = 0; block < 512u; block++) {
        int i, n;
        uint32_t late = 0;

        seq_la_audio_block(&la, block);
        n = seq_la_drain(&la, block, evs, 64, &late);
        for (i = 0; i < n; i++)
            seq_apply_event_state(&eng, &evs[i], &out_state);
        if (late) atomic_fetch_add_explicit(&late_count, late,
                                            memory_order_relaxed);
        engine_render(&eng, left, right, 32);
        if ((block & 7u) == 0u) sched_yield();
    }
    return NULL;
}

static int push_cmd(uint8_t type, uint8_t scope, uint16_t a, uint16_t b,
                    float value)
{
    cmd_t c;

    memset(&c, 0, sizeof c);
    c.type = type;
    c.scope = scope;
    c.a = a;
    c.b = b;
    c.value = value;
    return cmd_push(&ring, &c);
}

static int wait_ack(uint32_t sent)
{
    uint32_t spins = 0;

    while ((int32_t)(atomic_load_explicit(&ack_count, memory_order_acquire) -
                     sent) < 0) {
        if (++spins > 10000000u) return -1;
        sched_yield();
    }
    return 0;
}

int main(void)
{
    seq_config_t sc;
    engine_config_t ec;
    pthread_t control, audio;
    uint32_t sent = 0;
    int i, failures = 0;
    size_t saved = 0;

    seq_config_defaults(&sc);
    sc.seed = 0x12345678u;
    sc.bpm = 112.0f;
    sc.track_count = 2;
    if (seq_la_init(&la, &sc) != 0) return 1;
    engine_config_defaults(&ec);
    ec.voice_budget = ENGINE_BUDGET_UNLIMITED;
    ec.max_voices = 8;
    ec.track_type[0] = 0;
    ec.track_type[1] = 0;
    ec.track_polyphony[0] = 2;
    ec.track_polyphony[1] = 2;
    if (engine_init(&eng, &ec) != 0) return 1;
    proj_init(proj_get());
    cmd_ring_init(&ring);
    seq_out_state_init(&out_state);

    if (pthread_create(&control, NULL, control_main, NULL) != 0) return 1;
    if (pthread_create(&audio, NULL, audio_main, NULL) != 0) return 1;

    for (i = 0; i < 10; i++) {
        if (push_cmd(CMD_SEQ_START, 0, 0, 0, 0.0f) != 0) failures++;
        sent++;
        if (wait_ack(sent) != 0) failures++;

        if (push_cmd(CMD_SEQ_TEMPO, 0, 0, 0,
                     112.0f + (float)i * 0.5f) != 0) failures++;
        sent++;
        if (wait_ack(sent) != 0) failures++;

        if (push_cmd(CMD_TRACK_MUTE, (uint8_t)(i & 15), 1, 0,
                     0.0f) != 0) failures++;
        sent++;
        if (wait_ack(sent) != 0) failures++;

        if (push_cmd(CMD_TRACK_MUTE, (uint8_t)(i & 15), 0, 0,
                     0.0f) != 0) failures++;
        sent++;
        if (wait_ack(sent) != 0) failures++;

        if ((i % 5) == 4) {
            if (push_cmd(CMD_SEQ_STOP, 0, 0, 0, 0.0f) != 0) failures++;
            sent++;
            if (wait_ack(sent) != 0) failures++;

            pthread_mutex_lock(&seq_lock);
            saved = project_file_save(&eng, proj_get(), save_buf,
                                      sizeof save_buf);
            pthread_mutex_unlock(&seq_lock);
            if (saved == 0) failures++;
        }
    }

    if (push_cmd(CMD_SEQ_STOP, 0, 0, 0, 0.0f) != 0) failures++;
    sent++;
    if (wait_ack(sent) != 0) failures++;

    atomic_store_explicit(&stop_threads, 1, memory_order_relaxed);
    pthread_join(control, NULL);
    pthread_join(audio, NULL);

    printf("ownership: commands sent=%u ack=%u saved=%u late=%u failures=%d\n",
           sent, (unsigned)atomic_load(&ack_count), (unsigned)saved,
           (unsigned)atomic_load(&late_count), failures);
    return failures ? 1 : 0;
}
