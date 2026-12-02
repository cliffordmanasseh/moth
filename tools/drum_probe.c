/* Drum engine audition and cost probe.
 *
 *   ./build/drum_probe render build/reports/drums
 *   ./build/drum_probe bench
 *
 * "render" writes one 2 s WAV per model using the model's default patch, then
 * prints peak/RMS/duration.  "bench" reports host ns per sample for eight
 * simultaneous voices of each model with a retrigger every 8 blocks.
 */
#define _POSIX_C_SOURCE 200809L

#include "engine.h"
#include "engine/engines/drums2.h"
#include "engine/engines/drums2_models.h"
#include "host/wav.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define SR 44100.0f
#define BLK 32
#define RENDER_SECONDS 2
#define RENDER_FRAMES ((uint32_t)(SR * (float)RENDER_SECONDS))

static int engine_for(int model, int voices, engine_t *e)
{
    engine_config_t cfg;
    int i;
    float defs[DRUM_PARAM_COUNT];

    engine_config_defaults(&cfg);
    cfg.sample_rate = SR;
    cfg.max_voices = 32;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.track_type[0] = (uint8_t)engine_type_find("drums2");
    cfg.track_polyphony[0] = (uint8_t)voices;
    cfg.track_volume[0] = 1.0f;
    cfg.track_pan[0] = 0.0f;
    cfg.seed = 0x5EED1234u;
    if (engine_init(e, &cfg) != 0) return -1;

    drum_model_defaults(model, defs);
    for (i = 0; i < DRUM_PARAM_COUNT; i++)
        engine_param(e, 0, i, defs[i]);
    /* The core moves params_target -> params[] in the next block. */
    for (i = 0; i < 4; i++) {
        float scratch_l[32], scratch_r[32];

        engine_render(e, scratch_l, scratch_r, 32);
    }
    return 0;
}

static int render_model(int model, const char *dir)
{
    engine_t e;
    wav_writer_t w;
    char path[512];
    const drum_model_desc_t *md = drum_model_desc(model);
    uint32_t pos = 0;
    double sum = 0.0;
    float peak = 0.0f;
    float l[BLK], r[BLK];
    int ok = 1;

    if (engine_for(model, 4, &e) != 0) return -1;
    snprintf(path, sizeof path, "%s/%d_%s.wav", dir, model, md->short_name);
    if (wav_open(&w, path, (uint32_t)SR) != 0) return -1;

    (void)engine_note_on(&e, 0, 36, 0.9f);
    while (pos < RENDER_FRAMES) {
        uint32_t n = RENDER_FRAMES - pos;

        if (n > BLK) n = BLK;
        engine_render(&e, l, r, n);
        if (wav_write(&w, l, r, n) != 0) ok = 0;
        for (uint32_t i = 0; i < n; i++) {
            float a = fabsf(l[i]);
            float b = fabsf(r[i]);

            if (a > peak) peak = a;
            if (b > peak) peak = b;
            if (!isfinite(l[i]) || !isfinite(r[i])) ok = 0;
            sum += (double)l[i] * (double)l[i];
        }
        pos += n;
    }
    if (wav_close(&w) != 0) ok = 0;

    double rms = sqrt(sum / (double)RENDER_FRAMES);
    printf("%-8s %-12s peak %7.2f dBFS  rms %7.2f dBFS  %6.3f s  %s\n",
           md->id_name, path,
           (double)(20.0f * log10f(peak > 1e-9f ? peak : 1e-9f)),
           (double)(20.0f * log10f((float)rms)),
           (double)RENDER_FRAMES / (double)SR,
           (ok && peak > 0.001f) ? "ok" : "FAIL");
    return (ok && peak > 0.001f) ? 0 : -1;
}

static uint64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void bench_model(int model)
{
    engine_t e;
    float l[BLK], r[BLK];
    uint64_t t0, t1;
    int b, i;
    const int blocks = 512;
    float defs[DRUM_PARAM_COUNT];

    if (engine_for(model, 8, &e) != 0) return;
    for (i = 0; i < 8; i++) (void)engine_note_on(&e, 0, 36, 0.9f);
    for (b = 0; b < 32; b++) engine_render(&e, l, r, BLK);

    t0 = now_ns();
    for (b = 0; b < blocks; b++) {
        if ((b % 8) == 0)
            for (i = 0; i < 8; i++) (void)engine_note_on(&e, 0, 36, 0.9f);
        engine_render(&e, l, r, BLK);
    }
    t1 = now_ns();
    drum_model_defaults(model, defs);
    printf("%-8s 8 voices  %8.2f ns/block  %7.3f ns/voice/sample  weight %u\n",
           drum_model_desc(model)->id_name,
           (double)(t1 - t0) / (double)blocks,
           (double)(t1 - t0) / ((double)blocks * (double)BLK * 8),
           (unsigned)engine_drums2.voice_weight(defs));
}

int main(int argc, char **argv)
{
    int m;
    int bad = 0;

    if (argc >= 2 && strcmp(argv[1], "render") == 0) {
        const char *dir = (argc >= 3) ? argv[2] : "build/reports/drums";

        for (m = 0; m < DRUM_MODEL_COUNT; m++)
            if (render_model(m, dir) != 0) bad = 1;
        return bad;
    }
    if (argc >= 2 && strcmp(argv[1], "bench") == 0) {
        printf("host bench, 8 voices, retrigger every 8 blocks (board is "
               "slower; the weight column is the vtable budget)\n");
        for (m = 0; m < DRUM_MODEL_COUNT; m++) bench_model(m);
        return 0;
    }
    fprintf(stderr, "usage: %s render [dir] | bench\n", argv[0]);
    return 1;
}
