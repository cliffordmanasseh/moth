#include "model/sample_edit.h"

#include <string.h>

#include "engine/engines/sample.h"

static float absf(float v)
{
    return v < 0.0f ? -v : v;
}

static int16_t sat16(float v)
{
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)(v >= 0.0f ? (v + 0.5f) : (v - 0.5f));
}

static int finish(int id)
{
    return sample_pool_rebuild_dec(id);
}

int sample_edit_normalize(int id, float peak)
{
    sample_entry_t *e = sample_pool_get_mut(id);
    uint32_t i, n;
    float maxv = 0.0f;
    float gain;

    if (!e || !e->pcm || e->frames == 0) return -1;
    if (peak <= 0.0f) peak = 0.98f;
    if (peak > 1.0f) peak = 1.0f;
    n = e->frames * (uint32_t)e->channels;
    for (i = 0; i < n; i++) {
        float v = (float)e->pcm[i];
        if (absf(v) > maxv) maxv = absf(v);
    }
    if (maxv < 1.0f) return 0;
    gain = (peak * 32767.0f) / maxv;
    for (i = 0; i < n; i++) e->pcm[i] = sat16((float)e->pcm[i] * gain);
    return finish(id);
}

int sample_edit_reverse(int id)
{
    sample_entry_t *e = sample_pool_get_mut(id);
    uint32_t a, b, ch;

    if (!e || !e->pcm || e->frames < 2 || e->channels == 0) return -1;
    for (a = 0, b = e->frames - 1; a < b; a++, b--) {
        for (ch = 0; ch < e->channels; ch++) {
            int16_t t = e->pcm[a * e->channels + ch];
            e->pcm[a * e->channels + ch] = e->pcm[b * e->channels + ch];
            e->pcm[b * e->channels + ch] = t;
        }
    }
    return finish(id);
}

int sample_edit_slice_equal(int id, int count)
{
    if (count < 1 || count > SAMPLE_MAX_SLICES) return -1;
    return sample_pool_auto_slice(id, count);
}

int sample_edit_slice_add(int id, uint32_t frame)
{
    sample_entry_t *e = sample_pool_get_mut(id);
    uint32_t starts[SAMPLE_MAX_SLICES];
    int count, i, at;

    if (!e || frame == 0 || frame >= e->frames) return -1;
    count = e->slice_count;
    if (count < 1) count = 1;
    if (count >= SAMPLE_MAX_SLICES) return -1;
    for (i = 0; i < count; i++) starts[i] = e->slices[i].start;
    starts[0] = 0;
    at = 1;
    while (at < count && starts[at] < frame) at++;
    if (at < count && starts[at] == frame) return 0;
    for (i = count; i > at; i--) starts[i] = starts[i - 1];
    starts[at] = frame;
    return sample_edit_slice_manual(id, starts, count + 1);
}

int sample_edit_slice_clear(int id)
{
    sample_entry_t *e = sample_pool_get_mut(id);
    uint32_t starts = 0;

    if (!e || e->frames == 0) return -1;
    return sample_edit_slice_manual(id, &starts, 1);
}

int sample_edit_slice_manual(int id, const uint32_t *starts, int count)
{
    sample_entry_t *e = sample_pool_get_mut(id);
    int i;

    if (!e || !starts || count < 1 || count > SAMPLE_MAX_SLICES) return -1;
    if (starts[0] != 0) return -1;
    for (i = 0; i < count; i++) {
        if (starts[i] >= e->frames) return -1;
        if (i > 0 && starts[i] <= starts[i - 1]) return -1;
    }
    for (i = 0; i < count; i++) {
        uint32_t end = (i + 1 < count) ? starts[i + 1] : e->frames;

        e->slices[i].start = starts[i];
        e->slices[i].end = end;
    }
    e->slice_count = (uint8_t)count;
    return 0;
}

int sample_edit_slice_transient(int id, int max_slices, float threshold)
{
    sample_entry_t *e = sample_pool_get_mut(id);
    uint32_t starts[SAMPLE_MAX_SLICES];
    int count;

    (void)threshold;
    if (!e || !e->pcm || e->frames < 128u) return -1;
    count = sample_pool_detect_transients(id, starts, max_slices);
    if (count < 1) return -1;
    return sample_edit_slice_manual(id, starts, count);
}
