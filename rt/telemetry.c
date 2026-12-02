#include "telemetry.h"

#include <string.h>

static uint32_t fbits(float f)
{
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    return u;
}

static float bitsf(uint32_t u)
{
    float f;

    memcpy(&f, &u, sizeof f);
    return f;
}

static void pack(const telemetry_snapshot_t *s, uint32_t *w)
{
    int i;

    memset(w, 0, TELEM_WORDS * sizeof w[0]);
    w[0] = s->bar;
    w[1] = s->beat;
    w[2] = s->tick;
    w[3] = fbits(s->bpm);
    w[4] = fbits(s->cpu_pct);
    w[5] = fbits(s->bits_per_bar);
    w[6] = fbits(s->chaos);
    w[7] = fbits(s->master_peak);
    for (i = 0; i < 4; i++)
        w[8 + i] = (uint32_t)s->playhead[i * 4] |
                    ((uint32_t)s->playhead[i * 4 + 1] << 8) |
                    ((uint32_t)s->playhead[i * 4 + 2] << 16) |
                    ((uint32_t)s->playhead[i * 4 + 3] << 24);
    for (i = 0; i < 8; i++)
        w[12 + i] = (uint32_t)s->fired[i * 2] |
                    ((uint32_t)s->fired[i * 2 + 1] << 16);
    for (i = 0; i < 4; i++)
        w[20 + i] = (uint32_t)s->voices[i * 4] |
                    ((uint32_t)s->voices[i * 4 + 1] << 8) |
                    ((uint32_t)s->voices[i * 4 + 2] << 16) |
                    ((uint32_t)s->voices[i * 4 + 3] << 24);
    w[24] = s->log_head;
    for (i = 0; i < 32; i++)
        w[25 + i] = (uint32_t)s->canvas[i * 4] |
                    ((uint32_t)s->canvas[i * 4 + 1] << 8) |
                    ((uint32_t)s->canvas[i * 4 + 2] << 16) |
                    ((uint32_t)s->canvas[i * 4 + 3] << 24);
    for (i = 0; i < 8; i++)
        w[57 + i] = (uint32_t)s->watch_addr[i * 2] |
                    ((uint32_t)s->watch_addr[i * 2 + 1] << 16);
    for (i = 0; i < 16; i++) w[65 + i] = fbits(s->watch_value[i]);
    w[81] = s->watch_count;
    for (i = 0; i < 16; i++) w[82 + i] = fbits(s->track_peak[i]);
    w[98] = s->underruns;
    w[99] = s->lane_playhead;
}

static void unpack(const uint32_t *w, telemetry_snapshot_t *s)
{
    int i;

    memset(s, 0, sizeof *s);
    s->bar = w[0];
    s->beat = w[1];
    s->tick = w[2];
    s->bpm = bitsf(w[3]);
    s->cpu_pct = bitsf(w[4]);
    s->bits_per_bar = bitsf(w[5]);
    s->chaos = bitsf(w[6]);
    s->master_peak = bitsf(w[7]);
    for (i = 0; i < 4; i++) {
        s->playhead[i * 4] = (uint8_t)(w[8 + i] & 0xFFu);
        s->playhead[i * 4 + 1] = (uint8_t)((w[8 + i] >> 8) & 0xFFu);
        s->playhead[i * 4 + 2] = (uint8_t)((w[8 + i] >> 16) & 0xFFu);
        s->playhead[i * 4 + 3] = (uint8_t)((w[8 + i] >> 24) & 0xFFu);
    }
    for (i = 0; i < 8; i++) {
        s->fired[i * 2] = (uint16_t)(w[12 + i] & 0xFFFFu);
        s->fired[i * 2 + 1] = (uint16_t)((w[12 + i] >> 16) & 0xFFFFu);
    }
    for (i = 0; i < 4; i++) {
        s->voices[i * 4] = (uint8_t)(w[20 + i] & 0xFFu);
        s->voices[i * 4 + 1] = (uint8_t)((w[20 + i] >> 8) & 0xFFu);
        s->voices[i * 4 + 2] = (uint8_t)((w[20 + i] >> 16) & 0xFFu);
        s->voices[i * 4 + 3] = (uint8_t)((w[20 + i] >> 24) & 0xFFu);
    }
    s->log_head = w[24];
    for (i = 0; i < 32; i++) {
        s->canvas[i * 4] = (uint8_t)(w[25 + i] & 0xFFu);
        s->canvas[i * 4 + 1] = (uint8_t)((w[25 + i] >> 8) & 0xFFu);
        s->canvas[i * 4 + 2] = (uint8_t)((w[25 + i] >> 16) & 0xFFu);
        s->canvas[i * 4 + 3] = (uint8_t)((w[25 + i] >> 24) & 0xFFu);
    }
    for (i = 0; i < 8; i++) {
        s->watch_addr[i * 2] = (uint16_t)(w[57 + i] & 0xFFFFu);
        s->watch_addr[i * 2 + 1] = (uint16_t)((w[57 + i] >> 16) & 0xFFFFu);
    }
    for (i = 0; i < 16; i++) s->watch_value[i] = bitsf(w[65 + i]);
    s->watch_count = (uint8_t)w[81];
    for (i = 0; i < 16; i++) s->track_peak[i] = bitsf(w[82 + i]);
    s->underruns = w[98];
    s->lane_playhead = (uint8_t)w[99];
}

void telemetry_init(telemetry_t *t)
{
    int i;

    if (!t) return;
    atomic_store_explicit(&t->seq, 0u, memory_order_relaxed);
    for (i = 0; i < TELEM_WORDS; i++)
        atomic_store_explicit(&t->word[i], 0u, memory_order_relaxed);
}

void telemetry_publish(telemetry_t *t, const telemetry_snapshot_t *s)
{
    uint32_t words[TELEM_WORDS];
    uint32_t token;
    int i;

    if (!t || !s) return;
    token = atomic_load_explicit(&t->seq, memory_order_relaxed);
    atomic_store_explicit(&t->seq, token + 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    pack(s, words);
    for (i = 0; i < TELEM_WORDS; i++)
        atomic_store_explicit(&t->word[i], words[i], memory_order_relaxed);
    atomic_store_explicit(&t->seq, token + 2u, memory_order_release);
}

int telemetry_read(const telemetry_t *t, telemetry_snapshot_t *s)
{
    int tries;

    if (!t || !s) return -1;
    for (tries = 0; tries < 64; tries++) {
        uint32_t s1 = atomic_load_explicit(&t->seq, memory_order_acquire);
        uint32_t words[TELEM_WORDS];
        uint32_t s2;
        int i;

        if (s1 & 1u) continue;
        for (i = 0; i < TELEM_WORDS; i++)
            words[i] = atomic_load_explicit(&t->word[i],
                                            memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        s2 = atomic_load_explicit(&t->seq, memory_order_acquire);
        if (s1 == s2) {
            unpack(words, s);
            return 0;
        }
    }
    return -1;
}
