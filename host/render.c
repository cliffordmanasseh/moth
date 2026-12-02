#include "engine.h"
#include "render_core.h"
#include "script.h"
#include "wav.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t hash_floats(const float *l, const float *r, size_t n)
{
    uint64_t h = 1469598103934665603ULL;
    size_t i;
    for (i = 0; i < n; i++) {
        uint32_t bits;
        memcpy(&bits, &l[i], sizeof bits);
        h ^= bits;
        h *= 1099511628211ULL;
        memcpy(&bits, &r[i], sizeof bits);
        h ^= bits;
        h *= 1099511628211ULL;
    }
    return h;
}

static void usage(const char *argv0)
{
    fprintf(stderr, "usage: %s <script.txt> -o <out.wav> [--raw]\n", argv0);
}

int main(int argc, char **argv)
{
    const char *script_path = NULL;
    const char *wav_path = NULL;
    int raw = 0;
    script_t script;
    engine_config_t cfg;
    engine_t engine;
    float *left;
    float *right;
    size_t frames;
    size_t i;
    float peak = 0.0f;
    uint64_t hash;
    wav_writer_t wav;
    int arg;

    for (arg = 1; arg < argc; arg++) {
        if (strcmp(argv[arg], "-o") == 0 && arg + 1 < argc) {
            wav_path = argv[++arg];
        } else if (strcmp(argv[arg], "--raw") == 0) {
            raw = 1;
        } else if (!script_path) {
            script_path = argv[arg];
        } else {
            usage(argv[0]);
            return 2;
        }
    }
    if (!script_path || !wav_path) {
        usage(argv[0]);
        return 2;
    }

    if (script_load(script_path, &script) != 0) return 1;
    script_apply_initial(&script, &cfg);
    if (engine_init(&engine, &cfg) != 0) {
        fprintf(stderr, "render: engine_init failed\n");
        return 1;
    }

    frames = script_frames(&script);
    if (frames == 0) {
        fprintf(stderr, "render: empty script\n");
        return 1;
    }
    left = calloc(frames, sizeof *left);
    right = calloc(frames, sizeof *right);
    if (!left || !right) {
        fprintf(stderr, "render: out of memory\n");
        free(left);
        free(right);
        return 1;
    }

    render_script(&engine, &script, left, right, frames, raw);

    for (i = 0; i < frames; i++) {
        float a = fabsf(left[i]);
        float b = fabsf(right[i]);
        if (a > peak) peak = a;
        if (b > peak) peak = b;
        if (!isfinite(left[i]) || !isfinite(right[i])) {
            fprintf(stderr, "render: non-finite sample at %zu\n", i);
            free(left);
            free(right);
            return 1;
        }
    }
    hash = hash_floats(left, right, frames);

    if (wav_open(&wav, wav_path, (uint32_t)script.cfg.sample_rate) != 0) {
        free(left);
        free(right);
        return 1;
    }
    if (wav_write(&wav, left, right, frames) != 0 ||
        wav_close(&wav) != 0) {
        fprintf(stderr, "render: WAV write failed\n");
        free(left);
        free(right);
        return 1;
    }

    printf("rendered %s: %zu frames, peak %.4f, hash %016llx, voices %d\n",
           wav_path, frames, (double)peak,
           (unsigned long long)hash, engine_active_voices(&engine));

    free(left);
    free(right);
    return 0;
}
