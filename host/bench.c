#define _POSIX_C_SOURCE 200809L

#include "engine.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdlib.h>

#define BENCH_BLOCK   32
#define BENCH_WARMUP  32
#define BENCH_BLOCKS  256

static int find_param(int type, const char *name)
{
    const engine_vtable_t *vt = engine_type(type);
    int i;
    if (!vt) return -1;
    for (i = 0; i < (int)vt->param_count; i++) {
        if (strcmp(vt->param_info[i].name, name) == 0) {
            return (int)vt->param_info[i].id;
        }
    }
    return -1;
}

static void set_drum_bench_params(engine_t *e, int type)
{
    /* The drum engine is drums2; its kit DECAY is the one body control. */
    int id = find_param(type, "decay");

    if (id >= 0) engine_param(e, 0, id, 1.0f);
}

static int render_bad(engine_t *e)
{
    float left[BENCH_BLOCK];
    float right[BENCH_BLOCK];
    int i;
    engine_render(e, left, right, BENCH_BLOCK);
    for (i = 0; i < BENCH_BLOCK; i++) {
        if (!isfinite(left[i]) || !isfinite(right[i])) return 1;
    }
    return 0;
}

static void bench_one(int type, int voices)
{
    engine_config_t cfg;
    engine_t engine;
    float left[BENCH_BLOCK];
    float right[BENCH_BLOCK];
    struct timespec t0, t1;
    uint64_t ns;
    int b, i;
    int bad = 0;

    engine_config_defaults(&cfg);
    cfg.max_voices = ENGINE_MAX_VOICES;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.track_type[0] = (uint8_t)type;
    cfg.track_polyphony[0] = (uint8_t)ENGINE_MAX_VOICES;
    cfg.track_volume[0] = 0.8f;
    cfg.seed = 1u;

    if (engine_init(&engine, &cfg) != 0) {
        printf("%-12s %4d  engine_init failed\n", engine_type_name(type),
               voices);
        return;
    }
    if (type == engine_type_find("drums2")) {
        set_drum_bench_params(&engine, type);
    }

    for (i = 0; i < voices; i++) {
        int note = 36 + (i % 60);
        (void)engine_note_on(&engine, 0, note, 0.9f);
    }
    for (b = 0; b < BENCH_WARMUP; b++) {
        if (render_bad(&engine)) bad = 1;
    }

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (b = 0; b < BENCH_BLOCKS; b++) {
        engine_render(&engine, left, right, BENCH_BLOCK);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);

    ns = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ull +
         (uint64_t)(t1.tv_nsec - t0.tv_nsec);

    {
        double ns_block = (double)ns / (double)BENCH_BLOCKS;
        double ns_voice = ns_block / (double)voices;
        printf("%-12s %4d  %10.1f  %10.2f%s\n",
               engine_type_name(type), voices, ns_block, ns_voice,
               bad ? "  NONFINITE" : "");
    }
}

int main(void)
{
    static const int counts[] = { 1, 8, 32, 128 };
    int type;
    int c;

    printf("Moth host benchmark, %.0f Hz, %d-frame blocks\n",
           (double)44100.0f, BENCH_BLOCK);
    printf("host wall-clock ns; board cycles come from flash request S01\n\n");
    printf("%-12s %4s  %10s  %10s\n",
           "engine", "voi", "ns/block", "ns/voice");
    for (type = 0; type < engine_type_count(); type++) {
        for (c = 0; c < (int)(sizeof counts / sizeof counts[0]); c++) {
            bench_one(type, counts[c]);
        }
    }
    return 0;
}
