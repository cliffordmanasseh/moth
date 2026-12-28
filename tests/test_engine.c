#include "engine.h"
#include "dsp_comb2.h"
#include "engine_ui.h"
#include "engine/engines/fm.h"
#include "engine/engines/wavetable.h"
#include "engine/engines/drums2_models.h"
#include "engine/env_ext.h"

/* Mirrors model/project.h's PROJ_ENV_BYTES (the model is not linked here). */
#define PROJ_ENV_BYTES_TEST 128
#include "engine/engines/sample.h"
#include "render_core.h"
#include "script.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GOLDEN_PATH "tests/golden/hashes.txt"
#define FFT_N 16384

static const char *scripts[] = {
    "tests/scripts/wavetable_demo.txt",
    "tests/scripts/fm_demo.txt",
    "tests/scripts/drums_demo.txt",
    "tests/scripts/poly_demo.txt",
};
#define NSCRIPTS ((int)(sizeof scripts / sizeof scripts[0]))

static int failures;
static int checks;
static int update_golden;

static void check(int cond, const char *what)
{
    checks++;
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void check_name(int cond, const char *what, const char *name)
{
    checks++;
    if (!cond) {
        printf("FAIL: %s (%s)\n", what, name);
        failures++;
    }
}

static const char *base_name(const char *path)
{
    const char *p = strrchr(path, '/');
    return p ? p + 1 : path;
}

static void script_id(int i, char *out, size_t n)
{
    const char *base = base_name(scripts[i]);
    size_t len = strlen(base);
    if (len >= n) len = n - 1;
    memcpy(out, base, len);
    out[len] = '\0';
    {
        char *dot = strrchr(out, '.');
        if (dot) *dot = '\0';
    }
}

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

static void fft_radix2(float *re, float *im)
{
    const float pi = 3.14159265358979f;
    int i, j, len;

    for (i = 1, j = 0; i < FFT_N; i++) {
        int bit = FFT_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float tr = re[i];
            float ti = im[i];
            re[i] = re[j];
            im[i] = im[j];
            re[j] = tr;
            im[j] = ti;
        }
    }

    for (len = 2; len <= FFT_N; len <<= 1) {
        float ang = -2.0f * pi / (float)len;
        float wl_r = cosf(ang);
        float wl_i = sinf(ang);
        int half = len >> 1;
        for (i = 0; i < FFT_N; i += len) {
            float wr = 1.0f;
            float wi = 0.0f;
            for (j = 0; j < half; j++) {
                int a = i + j;
                int b = a + half;
                float vr = re[b] * wr - im[b] * wi;
                float vi = re[b] * wi + im[b] * wr;
                float ur = re[a];
                float ui = im[a];
                re[a] = ur + vr;
                im[a] = ui + vi;
                re[b] = ur - vr;
                im[b] = ui - vi;
                {
                    float nr = wr * wl_r - wi * wl_i;
                    wi = wr * wl_i + wi * wl_r;
                    wr = nr;
                }
            }
        }
    }
}

static float hann_window(int n)
{
    const float pi = 3.14159265358979f;
    return 0.5f - 0.5f * cosf(2.0f * pi * (float)n / (float)(FFT_N - 1));
}

typedef struct {
    script_t s;
    engine_t e;
    float *l;
    float *r;
    size_t frames;
} rendered_t;

static int render_file(const char *path, rendered_t *out, int raw)
{
    engine_config_t cfg;
    memset(out, 0, sizeof *out);
    if (script_load(path, &out->s) != 0) return -1;
    script_apply_initial(&out->s, &cfg);
    if (engine_init(&out->e, &cfg) != 0) return -1;
    out->frames = script_frames(&out->s);
    if (out->frames == 0) return -1;
    out->l = calloc(out->frames, sizeof *out->l);
    out->r = calloc(out->frames, sizeof *out->r);
    if (!out->l || !out->r) return -1;
    render_script(&out->e, &out->s, out->l, out->r, out->frames, raw);
    return 0;
}

static void free_rendered(rendered_t *r)
{
    free(r->l);
    free(r->r);
    memset(r, 0, sizeof *r);
}

/* 0 ok, 1 non-finite, 2 subnormal, 3 over full scale */
static int buffer_bad(const float *l, const float *r, size_t n, int peak)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (!isfinite(l[i]) || !isfinite(r[i])) return 1;
        if (fpclassify(l[i]) == FP_SUBNORMAL ||
            fpclassify(r[i]) == FP_SUBNORMAL) return 2;
        if (peak && (fabsf(l[i]) > 1.0f || fabsf(r[i]) > 1.0f)) return 3;
    }
    return 0;
}

static void test_api(void)
{
    engine_config_t cfg;
    engine_t e;
    float l[32], r[32];

    engine_config_defaults(&cfg);
    check(engine_init(NULL, &cfg) == -1, "engine_init(NULL) rejected");
    check(engine_init(&e, NULL) == -1, "engine_init(NULL cfg) rejected");

    engine_config_defaults(&cfg);
    cfg.max_voices = 0;
    check(engine_init(&e, &cfg) == -1, "pool 0 rejected");
    cfg.max_voices = ENGINE_MAX_VOICES + 1;
    check(engine_init(&e, &cfg) == -1, "pool too large rejected");
    engine_config_defaults(&cfg);
    cfg.sample_rate = 1000.0f;
    check(engine_init(&e, &cfg) == -1, "sample rate too low rejected");

    engine_config_defaults(&cfg);
    check(engine_init(&e, &cfg) == 0, "default init");
    check(engine_type_count() == 4, "four live engines registered");
    check(engine_type_find("wavetable") >= 0, "find wavetable");
    check(engine_type_find("subtractive") == -1, "the subtractive name is gone");
    check(engine_type_find("wave") == -1, "the wave name is gone");
    check(engine_type_find("fm") >= 0, "find fm");
    check(engine_type_find("drums2") >= 0, "find drums2");
    check(engine_type_find("sample") >= 0, "find sample");
    check(engine_type(ENGINE_ID_COUNT) == NULL, "no vtable past the table");
    check(engine_type_find("liquid") == -1, "the liquid engine name is gone");
    check(engine_type_find("rack") == -1, "the rack engine name is gone");
    check(engine_type_find("nope") == -1, "unknown engine rejected");
    /* The ids are exactly the table order. */
    for (int i = 0; i < engine_type_count(); i++) {
        check(engine_type(i) != NULL &&
              strcmp(engine_type_name(i), engine_type(i)->name) == 0,
              "engine id matches its table slot");
    }
    check(engine_note_on(&e, ENGINE_MAX_TRACKS, 60, 0.5f) == -1,
          "bad track rejected");
    check(engine_note_on(&e, 0, 200, 0.5f) == -1, "bad note rejected");
    engine_set_polyphony(&e, 0, 0);
    check(engine_note_on(&e, 0, 60, 0.5f) == -1, "poly 0 rejects note");
    engine_set_polyphony(&e, 0, 8);
    check(engine_note_on(&e, 0, 60, 0.5f) == 0, "note accepted");
    engine_render(&e, l, r, 32);
    check(engine_active_voices(&e) == 1, "one active voice");
    engine_note_off(&e, 0, 60);
    check(engine_active_voices(&e) == 1, "release keeps voice alive");
}

static int load_golden(uint64_t *hashes, int *found)
{
    FILE *f = fopen(GOLDEN_PATH, "r");
    char name[128];
    unsigned long long h;
    int i;

    memset(found, 0, (size_t)NSCRIPTS * sizeof found[0]);
    if (!f) return -1;
    while (fscanf(f, "%127s %llx", name, &h) == 2) {
        for (i = 0; i < NSCRIPTS; i++) {
            char id[128];
            script_id(i, id, sizeof id);
            if (strcmp(name, id) == 0) {
                hashes[i] = (uint64_t)h;
                found[i] = 1;
            }
        }
    }
    fclose(f);
    return 0;
}

static void test_golden(void)
{
    uint64_t hashes[NSCRIPTS];
    int found[NSCRIPTS];
    int i;

    memset(hashes, 0, sizeof hashes);
    memset(found, 0, sizeof found);

    if (!update_golden) {
        if (load_golden(hashes, found) != 0) {
            printf("FAIL: cannot read %s (run make golden)\n", GOLDEN_PATH);
            failures++;
            return;
        }
    }

    for (i = 0; i < NSCRIPTS; i++) {
        rendered_t r;
        char id[128];
        uint64_t h;
        script_id(i, id, sizeof id);
        if (render_file(scripts[i], &r, 0) != 0) {
            check_name(0, "render", id);
            continue;
        }
        h = hash_floats(r.l, r.r, r.frames);
        if (update_golden) {
            hashes[i] = h;
            found[i] = 1;
        } else {
            check_name(found[i], "golden hash present", id);
            if (found[i] && h != hashes[i]) {
                printf("FAIL: golden %s: expected %016llx got %016llx\n",
                       id, (unsigned long long)hashes[i],
                       (unsigned long long)h);
                failures++;
            }
        }
        free_rendered(&r);
    }

    if (update_golden) {
        FILE *f = fopen(GOLDEN_PATH, "w");
        if (!f) {
            printf("FAIL: cannot write %s\n", GOLDEN_PATH);
            failures++;
            return;
        }
        for (i = 0; i < NSCRIPTS; i++) {
            char id[128];
            script_id(i, id, sizeof id);
            fprintf(f, "%s %016llx\n", id, (unsigned long long)hashes[i]);
        }
        fclose(f);
        printf("golden: wrote %s\n", GOLDEN_PATH);
    }
}

static void test_finite(void)
{
    int i;
    for (i = 0; i < NSCRIPTS; i++) {
        rendered_t r;
        char id[128];
        int bad;

        script_id(i, id, sizeof id);
        if (render_file(scripts[i], &r, 0) != 0) {
            check_name(0, "render", id);
            continue;
        }
        bad = buffer_bad(r.l, r.r, r.frames, 1);
        check_name(bad == 0, "output finite, normal, <= 1.0", id);
        check_name(r.e.nonfinite == 0, "no repaired non-finite samples", id);
        free_rendered(&r);

        if (render_file(scripts[i], &r, 1) != 0) {
            check_name(0, "raw render", id);
            continue;
        }
        bad = buffer_bad(r.l, r.r, r.frames, 1);
        check_name(bad == 0, "unclipped output finite and in range", id);
        free_rendered(&r);
    }
}

static void test_determinism(void)
{
    rendered_t a, b;
    int i;
    for (i = 0; i < NSCRIPTS; i++) {
        char id[128];
        script_id(i, id, sizeof id);
        if (render_file(scripts[i], &a, 0) != 0 ||
            render_file(scripts[i], &b, 0) != 0) {
            check_name(0, "determinism render", id);
            continue;
        }
        check_name(a.frames == b.frames, "determinism frames", id);
        check_name(a.frames == b.frames &&
                   memcmp(a.l, b.l, a.frames * sizeof(float)) == 0 &&
                   memcmp(a.r, b.r, a.frames * sizeof(float)) == 0,
                   "determinism bit-identical", id);
        free_rendered(&a);
        free_rendered(&b);
    }
}

static void test_stealing(void)
{
    engine_config_t cfg;
    engine_t e;
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    float prev = 0.0f;
    float max_delta = 0.0f;
    int max_n = -1;
    int max_i = -1;
    int n, i;
    int fm = engine_type_find("fm");

    engine_config_defaults(&cfg);
    cfg.max_voices = 4;
    cfg.track_type[0] = (uint8_t)fm;
    cfg.track_polyphony[0] = 4;
    cfg.track_volume[0] = 0.8f;
    check(engine_init(&e, &cfg) == 0, "steal init");
    /* A pure sine carrier: level2 = 0 removes the modulator, so a stolen
     * voice without a fade would show up as a large step. */
    engine_param(&e, 0, 6, 0.0f);

    for (n = 0; n < 400; n++) {
        int note = 36 + (n % 12);
        (void)engine_note_on(&e, 0, note, 0.9f);
        if ((n & 1) != 0) engine_note_off(&e, 0, 36 + ((n + 6) % 12));
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        check(engine_used_voices(&e) <= 4, "steal: pool never overflows");
        check(engine_track_active(&e, 0) <= 4, "steal: track cap holds");
        for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) {
            check(isfinite(l[i]) && isfinite(r[i]), "steal: finite");
            if (n > 20) {
                float d = fabsf(l[i] - prev);
                if (d > max_delta) {
                    max_delta = d;
                    max_n = n;
                    max_i = i;
                }
            }
            prev = l[i];
        }
    }
    printf("steal: max sample-to-sample delta %.4f at block %d sample %d\n",
           (double)max_delta, max_n, max_i);
    check(max_delta < 0.20f, "steal: no click");
}

static void test_render_writes(void)
{
    engine_config_t cfg;
    engine_t a, b;
    float la[ENGINE_BLOCK_FRAMES], ra[ENGINE_BLOCK_FRAMES];
    float lb[ENGINE_BLOCK_FRAMES], rb[ENGINE_BLOCK_FRAMES];
    int blk, i;
    int bad = 0;

    engine_config_defaults(&cfg);
    cfg.max_voices = 8;
    cfg.track_polyphony[0] = 8;
    cfg.track_volume[0] = 0.8f;
    check(engine_init(&a, &cfg) == 0, "write test init a");
    check(engine_init(&b, &cfg) == 0, "write test init b");
    (void)engine_note_on(&a, 0, 60, 0.8f);
    (void)engine_note_on(&b, 0, 60, 0.8f);

    for (blk = 0; blk < 200; blk++) {
        memset(la, 0, sizeof la);
        memset(ra, 0, sizeof ra);
        for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) {
            lb[i] = 0.7f;
            rb[i] = -0.7f;
        }
        engine_render(&a, la, ra, ENGINE_BLOCK_FRAMES);
        engine_render(&b, lb, rb, ENGINE_BLOCK_FRAMES);
        if (memcmp(la, lb, sizeof la) != 0 ||
            memcmp(ra, rb, sizeof ra) != 0) {
            bad = 1;
        }
    }
    check(bad == 0, "engine_render writes, ignoring old buffer contents");

    bad = 0;
    for (blk = 0; blk < 50; blk++) {
        memset(la, 0, sizeof la);
        memset(ra, 0, sizeof ra);
        for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) {
            lb[i] = 0.7f;
            rb[i] = -0.7f;
        }
        engine_render_raw(&a, la, ra, ENGINE_BLOCK_FRAMES);
        engine_render_raw(&b, lb, rb, ENGINE_BLOCK_FRAMES);
        if (memcmp(la, lb, sizeof la) != 0 ||
            memcmp(ra, rb, sizeof ra) != 0) {
            bad = 1;
        }
    }
    check(bad == 0, "engine_render_raw writes, ignoring old buffer contents");
}

static void test_chord_stealing(void)
{
    engine_config_t cfg;
    engine_t e;
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    float prev = 0.0f;
    float max_delta = 0.0f;
    int n, b, i;
    int fm = engine_type_find("fm");
    char label[64];

    /* Case 1: a track at its cap gets a four-note chord in one block. */
    engine_config_defaults(&cfg);
    cfg.max_voices = 8;
    cfg.track_type[0] = (uint8_t)fm;
    cfg.track_polyphony[0] = 4;
    cfg.track_volume[0] = 0.8f;
    check(engine_init(&e, &cfg) == 0, "chord init 1");
    engine_param(&e, 0, 6, 0.0f);   /* level2 = 0: pure sine carrier */
    for (n = 60; n < 64; n++) (void)engine_note_on(&e, 0, n, 0.9f);
    for (b = 0; b < 100; b++) {
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
    }
    prev = l[ENGINE_BLOCK_FRAMES - 1];
    for (n = 70; n < 74; n++) (void)engine_note_on(&e, 0, n, 0.9f);
    for (b = 0; b < 10; b++) {
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) {
            float d = fabsf(l[i] - prev);
            if (d > max_delta) max_delta = d;
            prev = l[i];
        }
    }
    for (n = 70; n < 74; n++) {
        snprintf(label, sizeof label, "chord note %d", n);
        check_name(engine_note_active(&e, 0, n), "chord note active", label);
    }
    check(engine_track_active(&e, 0) <= 4, "chord track cap holds");
    check(engine_used_voices(&e) <= 8, "chord pool cap holds");
    check(max_delta < 0.20f, "chord steal has no click");

    /* Case 2: the pool is full on another track, then a four-note chord
     * arrives on an empty track. */
    engine_config_defaults(&cfg);
    cfg.max_voices = 8;
    cfg.track_type[0] = (uint8_t)fm;
    cfg.track_type[1] = (uint8_t)fm;
    cfg.track_polyphony[0] = 8;
    cfg.track_polyphony[1] = 8;
    cfg.track_volume[0] = 0.8f;
    cfg.track_volume[1] = 0.8f;
    check(engine_init(&e, &cfg) == 0, "chord init 2");
    engine_param(&e, 0, 6, 0.0f);
    engine_param(&e, 1, 6, 0.0f);
    for (n = 40; n < 48; n++) (void)engine_note_on(&e, 1, n, 0.9f);
    for (b = 0; b < 100; b++) {
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
    }
    prev = l[ENGINE_BLOCK_FRAMES - 1];
    max_delta = 0.0f;
    for (n = 80; n < 84; n++) (void)engine_note_on(&e, 0, n, 0.9f);
    for (b = 0; b < 10; b++) {
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) {
            float d = fabsf(l[i] - prev);
            if (d > max_delta) max_delta = d;
            prev = l[i];
        }
    }
    for (n = 80; n < 84; n++) {
        snprintf(label, sizeof label, "pool chord note %d", n);
        check_name(engine_note_active(&e, 0, n), "pool chord note active",
                   label);
    }
    check(engine_track_active(&e, 0) <= 8, "pool chord track cap holds");
    check(engine_used_voices(&e) <= 8, "pool chord pool cap holds");
    check(max_delta < 0.20f, "pool chord steal has no click");
}

static void test_track_caps(void)
{
    engine_config_t cfg;
    engine_t e;
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    int n, t;
    int fm = engine_type_find("fm");

    engine_config_defaults(&cfg);
    cfg.max_voices = 32;
    for (t = 0; t < 4; t++) {
        cfg.track_type[t] = (uint8_t)fm;
        cfg.track_polyphony[t] = 3;
        cfg.track_volume[t] = 0.5f;
    }
    check(engine_init(&e, &cfg) == 0, "caps init");

    for (n = 0; n < 240; n++) {
        t = n % 4;
        (void)engine_note_on(&e, t, 48 + (n % 12), 0.8f);
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        check(engine_used_voices(&e) <= 32, "caps: pool never overflows");
        for (t = 0; t < 4; t++) {
            check(engine_track_active(&e, t) <= 3, "caps: per-track cap holds");
        }
    }
}

static void test_engine_ui_getters(void)
{
    float params[ENGINE_MAX_PARAMS];
    float env[4];
    int type, i;

    for (type = 0; type < engine_type_count(); type++) {
        const engine_vtable_t *vt = engine_type(type);

        for (i = 0; i < ENGINE_MAX_PARAMS; i++) params[i] = 0.0f;
        for (i = 0; i < (int)vt->param_count; i++)
            params[i] = vt->param_info[i].def;
        if (type == engine_type_find("drums2")) {
            /* no full ADSR: the drum engine has one per model */
            check(engine_env_shape(type, params, 0, env) == -1,
                  "engine without ADSR reports no shape");
        } else {
            check(engine_env_shape(type, params, 0, env) == 0,
                  "engine env shape exists");
        }
        if (type == engine_type_find("fm")) {
            for (i = 0; i < 4; i++)
                check(engine_env_shape(type, params, i, env) == 0,
                      "FM operator envelope");
        }
    }

    check(engine_ui_fm_algo(0) != NULL &&
          engine_ui_fm_algo(0)->carriers == 1u,
          "FM algorithm 0 is one carrier chain");
    check(engine_ui_fm_algo(7)->carriers == 0x0Fu,
          "FM algorithm 7 is additive");
    check(engine_ui_fm_algo(8) != NULL &&
          engine_ui_fm_algo(8)->carriers == 8u,
          "FM algorithm 8 is the reversed chain");
    check(engine_ui_fm_algo(15) != NULL &&
          engine_ui_fm_algo(15)->carriers == 5u,
          "FM algorithm 15 is a cross-feeding pair");
    check(engine_ui_fm_algo(16) == NULL, "FM algorithm bounds");
    check(fm_algorithm_count() == 16, "sixteen FM algorithms");
    for (i = 0; i < 4; i++) {
        int id = engine_ui_fm_op_param(i, 0);
        const engine_param_info_t *pi = engine_param_info(
            engine_type_find("fm"), id);

        check(pi != NULL, "FM operator param exists");
    }

    /* Drums / drums2 names and choke. */
    check(engine_ui_drums_model(36) == 0 &&
          engine_ui_drums_model(38) == 1 &&
          engine_ui_drums_model(42) == 2 &&
          engine_ui_drums_model(46) == 3, "drum note -> model map");
    check(strcmp(engine_ui_drums_model_name(0), "KICK") == 0,
          "drum model name");
    check(engine_ui_drums2_choke(DRUM_MODEL_C_HAT) == 1 &&
          engine_ui_drums2_choke(DRUM_MODEL_O_HAT) == 1 &&
          engine_ui_drums2_choke(DRUM_MODEL_KICK) == 0,
          "drums2 hat choke group");
    check(engine_ui_drums2_model_count() == 8, "drums2 eight models");
    check(strcmp(engine_ui_drums2_model_name(DRUM_MODEL_FM_PERC),
                 "FM PERC") == 0, "drums2 model id name");
    check(strcmp(engine_ui_drums2_model_short_name(DRUM_MODEL_C_HAT),
                 "CHAT") == 0, "drums2 model short name");
    check(strcmp(engine_ui_drums2_harm_label(DRUM_MODEL_KICK),
                 "Overtones") == 0, "drums2 harm label");
    check(strcmp(engine_ui_drums2_char_label(DRUM_MODEL_CLAP),
                 "Multi-Flam") == 0, "drums2 char label");
    {
        const engine_vtable_t *dvt = engine_type(engine_type_find("drums2"));
        static const char *const names[DRUM_PARAM_COUNT] = {
            "tune", "p_env", "p_dec", "harm", "model", "body_lvl",
            "click_lvl", "noise_lvl", "char", "drive", "body_dec",
            "click_tone", "noise_dec", "noise_col", "tight", "atk",
            "body_snap", "noise_snap", "flam", "trig", "vel_lvl",
            "vel_pitch", "vel_click", "vel_dec", "accent", "human",
            "drift", "grit", "rand"
        };

        check(dvt && dvt->param_count == 29, "drums2 has 29 parameters");
        for (int k = 0; k < DRUM_PARAM_COUNT && dvt; k++) {
            check(dvt->param_info[k].id == k &&
                  strcmp(dvt->param_info[k].name, names[k]) == 0,
                  "drums2 canonical parameter name and id");
            check(strcmp(drum_params[k].name, names[k]) == 0,
                  "drums2 shared table matches the engine table");
        }
    }

    /* A live sample voice reports its playhead position (the pool sample is
     * the setup the voice plays). */
    {
        int16_t pcm[2048];

        sample_pool_reset();
        for (i = 0; i < 2048; i++) pcm[i] = (int16_t)((i - 1024) * 20);
        check(sample_pool_add(pcm, 2048, 1, 44100.0f, 60) >= 0,
              "sample pool add");

        /* Sample playhead getter: a live voice reports a position in 0..1
         * and advances with render blocks. */
        {
            engine_t se;
            engine_config_t scfg;
            float p0 = -1.0f, p1 = -1.0f;
            float sl[32], sr[32];

            engine_config_defaults(&scfg);
            scfg.max_voices = 4;
            check(engine_init(&se, &scfg) == 0, "playhead engine init");
            engine_set_type(&se, 0, engine_type_find("sample"));
            check(engine_note_on(&se, 0, 60, 1.0f) == 0,
                  "playhead note on");
            engine_render(&se, sl, sr, 32);
            check(engine_ui_sample_playhead(&se, 0, &p0) == 0 &&
                  p0 >= 0.0f && p0 <= 1.0f, "sample playhead reports 0..1");
            engine_render(&se, sl, sr, 32);
            check(engine_ui_sample_playhead(&se, 0, &p1) == 0 && p1 >= p0,
                  "sample playhead advances");
            check(engine_ui_sample_playhead(&se, 1, &p1) == -1,
                  "idle track has no playhead");
        }
    }
}

static void test_param_ranges(void)
{
    int type;
    int p;
    for (type = 0; type < engine_type_count(); type++) {
        const engine_vtable_t *vt = engine_type(type);
        for (p = 0; p < (int)vt->param_count; p++) {
            const engine_param_info_t *info = &vt->param_info[p];
            int which;
            for (which = 0; which < 2; which++) {
                engine_config_t cfg;
                engine_t e;
                float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
                float v = which ? info->max : info->min;
                int b;
                int bad = 0;

                engine_config_defaults(&cfg);
                cfg.max_voices = 4;
                cfg.track_type[0] = (uint8_t)type;
                cfg.track_polyphony[0] = 4;
                cfg.track_volume[0] = 0.5f;
                if (engine_init(&e, &cfg) != 0) {
                    check_name(0, "param init", info->name);
                    continue;
                }
                engine_param(&e, 0, info->id, v);
                (void)engine_note_on(&e, 0, 60, 0.8f);
                for (b = 0; b < 8; b++) {
                    engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
                    if (buffer_bad(l, r, ENGINE_BLOCK_FRAMES, 1) != 0) bad = 1;
                }
                engine_note_off(&e, 0, 60);
                for (b = 0; b < 8; b++) {
                    engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
                    if (buffer_bad(l, r, ENGINE_BLOCK_FRAMES, 1) != 0) bad = 1;
                }
                check_name(bad == 0, "param extreme finite", info->name);
            }
        }
    }
}

static void test_type_switch(void)
{
    engine_config_t cfg;
    engine_t e;
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    int b;
    int bad = 0;

    engine_config_defaults(&cfg);
    cfg.max_voices = 8;
    cfg.track_polyphony[0] = 8;
    check(engine_init(&e, &cfg) == 0, "switch init");
    (void)engine_note_on(&e, 0, 60, 0.8f);
    for (b = 0; b < 16; b++) engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);

    engine_set_type(&e, 0, engine_type_find("fm"));
    (void)engine_note_on(&e, 0, 64, 0.8f);
    for (b = 0; b < 64; b++) {
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        if (buffer_bad(l, r, ENGINE_BLOCK_FRAMES, 1) != 0) bad = 1;
    }

    engine_set_type(&e, 0, ENGINE_ID_DRUMS2);
    (void)engine_note_on(&e, 0, 36, 0.8f);
    for (b = 0; b < 64; b++) {
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        if (buffer_bad(l, r, ENGINE_BLOCK_FRAMES, 1) != 0) bad = 1;
    }
    check(bad == 0, "type switch finite");
    check(e.nonfinite == 0, "type switch no repaired samples");
}

static void test_fm_spectrum(void)
{
    engine_config_t cfg;
    engine_t e;
    static float re[FFT_N];
    static float im[FFT_N];
    float bl[ENGINE_BLOCK_FRAMES], br[ENGINE_BLOCK_FRAMES];
    const int skip = 4096;
    int b, i, n;
    int high_start;
    float high = 0.0f;
    float total = 0.0f;
    float db;

    engine_config_defaults(&cfg);
    cfg.max_voices = 1;
    cfg.track_type[0] = (uint8_t)engine_type_find("fm");
    cfg.track_polyphony[0] = 1;
    cfg.track_volume[0] = 0.8f;
    check(engine_init(&e, &cfg) == 0, "fm spectrum init");
    engine_param(&e, 0, 0, 0.0f);    /* algorithm 0 */
    engine_param(&e, 0, 2, 2.0f);    /* ratio 2 */
    engine_param(&e, 0, 6, 0.5f);    /* level 2: moderate */
    engine_param(&e, 0, 7, 0.0f);    /* level 3: silent */
    engine_param(&e, 0, 8, 0.0f);    /* level 4: silent */
    engine_param(&e, 0, 9, 0.0f);   /* no feedback */
    (void)engine_note_on(&e, 0, 60, 0.9f);

    memset(re, 0, sizeof re);
    for (b = 0; b < skip + FFT_N; b += ENGINE_BLOCK_FRAMES) {
        engine_render(&e, bl, br, ENGINE_BLOCK_FRAMES);
        for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) {
            n = b + i;
            if (n >= skip) {
                re[n - skip] = bl[i] * hann_window(n - skip);
            }
        }
    }

    memset(im, 0, sizeof im);
    fft_radix2(re, im);
    high_start = (int)(15000.0f * (float)FFT_N / cfg.sample_rate + 0.5f);
    for (i = 1; i <= FFT_N / 2; i++) {
        float mag = re[i] * re[i] + im[i] * im[i];
        total += mag;
        if (i >= high_start) high += mag;
    }
    db = 10.0f * log10f((high + 1.0e-30f) / (total + 1.0e-30f));
    printf("fm spectrum: energy above 15 kHz %.1f dB\n", (double)db);
    check(db < -40.0f, "fm: >15 kHz energy below -40 dB");
}

static void test_fm_algorithms(void)
{
    engine_config_t cfg;
    engine_t a, b;
    float la[ENGINE_BLOCK_FRAMES], ra[ENGINE_BLOCK_FRAMES];
    float lb[ENGINE_BLOCK_FRAMES], rb[ENGINE_BLOCK_FRAMES];
    int blk, i;
    int diff = 0;
    int fm = engine_type_find("fm");

    engine_config_defaults(&cfg);
    cfg.max_voices = 1;
    cfg.track_type[0] = (uint8_t)fm;
    cfg.track_polyphony[0] = 1;
    cfg.track_volume[0] = 0.8f;
    check(engine_init(&a, &cfg) == 0, "fm alg init a");
    check(engine_init(&b, &cfg) == 0, "fm alg init b");
    engine_param(&a, 0, 0, 0.0f);    /* algorithm 0: 4 -> 3 -> 2 -> 1 */
    engine_param(&a, 0, 9, 0.8f);
    engine_param(&b, 0, 0, 8.0f);    /* algorithm 8: 1 -> 2 -> 3 -> 4 */
    engine_param(&b, 0, 9, 0.8f);
    (void)engine_note_on(&a, 0, 60, 0.9f);
    (void)engine_note_on(&b, 0, 60, 0.9f);

    for (blk = 0; blk < 100; blk++) {
        engine_render(&a, la, ra, ENGINE_BLOCK_FRAMES);
        engine_render(&b, lb, rb, ENGINE_BLOCK_FRAMES);
        for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) {
            if (la[i] != lb[i]) diff = 1;
        }
    }
    check(diff != 0, "alg 0 and alg 8 differ with feedback");
}


/* FM envelope extension persistence: set a full set of values, export the
 * versioned blob, import it into another track and compare every field.
 * A wrong version and an out-of-range blob must land neutral / clamped
 * (the load sanitiser), and reset must clear the table. */
static void test_fm_env_blob(void)
{
    uint8_t blob[PROJ_ENV_BYTES_TEST];
    uint8_t bad[PROJ_ENV_BYTES_TEST];
    int t, f, op;

    fm_env_reset_all();
    for (t = 0; t < FMENV_TARGETS; t++) {
        for (f = FMENV_A; f <= FMENV_R; f++) {
            if (fm_env_adr_index(t) >= 0)
                fm_env_set(0, t, f, 0.01f + 0.02f * (float)(t + f));
        }
        fm_env_set(0, t, FMENV_PRE, 0.02f * (float)(t + 1));
        fm_env_set(0, t, FMENV_ATK_SNAP, 0.1f + 0.05f * (float)t);
        fm_env_set(0, t, FMENV_REL_SNAP, 0.9f - 0.05f * (float)t);
        fm_env_set(0, t, FMENV_STRETCH, 0.5f + 0.1f * (float)t);
        fm_env_set(0, t, FMENV_INVERT, (float)(t & 1));
    }
    for (op = 0; op < 4; op++)
        fm_env_set_op_vel(0, op, 0.2f + 0.2f * (float)op);

    check(fm_env_export(0, blob, (int)sizeof blob) == 0, "env export");
    check(fm_env_import(3, blob, (int)sizeof blob) == 0, "env import");
    for (t = 0; t < FMENV_TARGETS; t++) {
        for (f = FMENV_A; f <= FMENV_INVERT; f++) {
            if (f <= FMENV_R && fm_env_adr_index(t) < 0) continue;
            check(fm_env_get(3, t, f) == fm_env_get(0, t, f),
                  "env round trip field");
        }
        check(fm_env_get(3, t, FMENV_INVERT) == (float)(t & 1),
              "env round trip invert");
    }
    for (op = 0; op < 4; op++)
        check(fm_env_get_op_vel(3, op) == fm_env_get_op_vel(0, op),
              "env round trip op velocity");

    /* Wrong version: neutral, and the call reports the bad blob. */
    memcpy(bad, blob, sizeof bad);
    bad[0] = 0x7Fu;
    check(fm_env_import(4, bad, (int)sizeof bad) != 0, "env bad version");
    check(fm_env_get(4, FMENV_GLOBAL_PITCH, FMENV_PRE) == 0.0f &&
          fm_env_get(4, 0, FMENV_ATK_SNAP) == 0.5f &&
          fm_env_get_op_vel(4, 0) == 0.0f, "env bad version is neutral");

    /* Out-of-range fields are clamped by the load sanitiser. */
    memcpy(bad, blob, sizeof bad);
    bad[0] = FM_ENV_BLOB_VERSION;
    bad[1 + 32] = 0xFFu;
    bad[1 + 33] = 0xFFu;
    check(fm_env_import(5, bad, (int)sizeof bad) == 0, "env import clamped");
    check(fm_env_get(5, 0, FMENV_PRE) <= FMENV_PRE_MAX + 0.001f,
          "env pre-delay clamped on load");

    fm_env_reset(5);
    check(fm_env_get(5, FMENV_GLOBAL_AMP, FMENV_PRE) == 0.0f,
          "env reset clears");
    fm_env_reset_all();
}

/* Peak |left| of one rendered block. */
static float block_peak(engine_t *e)
{
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    float pk = 0.0f;
    int i;

    for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) l[i] = r[i] = 0.0f;
    engine_render(e, l, r, ENGINE_BLOCK_FRAMES);
    for (i = 0; i < ENGINE_BLOCK_FRAMES; i++)
        if (fabsf(l[i]) > pk) pk = fabsf(l[i]);
    return pk;
}

/* First-block peak of a note on `track` of an FM engine whose GLOBAL AMP
 * attack was edited AFTER the engine (and its track cache) was built, the
 * way the ENVELOPES page does it: fm_env_set, then the unchanged env_slot
 * write of ui_sound_env_commit.  No other parameter moves. */
static float fm_first_block_after_edit(int track, float global_attack)
{
    engine_config_t cfg;
    engine_t e;
    int fm = engine_type_find("fm");
    float pk;

    fm_env_reset_all();
    engine_config_defaults(&cfg);
    cfg.max_voices = 8;
    engine_init(&e, &cfg);
    engine_set_type(&e, track, fm);
    (void)block_peak(&e);                   /* cache built and bound */
    if (global_attack > 0.0f)
        fm_env_set(track, FMENV_GLOBAL_AMP, FMENV_A, global_attack);
    engine_param(&e, track, engine_ui_param_id(fm, "env_slot"), (float)track);
    (void)block_peak(&e);
    engine_note_on(&e, track, 60, 1.0f);
    pk = block_peak(&e);
    fm_env_reset_all();
    return pk;
}

/* The ENVELOPES page's GLOBAL AMP edit reaches the next note without any
 * other parameter moving (the env_slot write was a no-op when unchanged). */
static void test_fm_env_edit_applies(void)
{
    float plain = fm_first_block_after_edit(2, 0.0f);
    float slow = fm_first_block_after_edit(2, 2.0f);

    check(plain > 1.0e-3f, "fm env edit: the plain note sounds");
    check(slow < plain * 0.1f,
          "fm env edit: a 2 s GLOBAL AMP attack quiets the first block");
}

/* Touching GLOBAL AMP's attack alone on a cleared table seeds a held
 * envelope (sustain 100 %), so the note sustains instead of blipping. */
static void test_fm_env_global_seed(void)
{
    engine_config_t cfg;
    engine_t e;
    int fm = engine_type_find("fm");
    int blk;
    float late = 0.0f, ref = 0.0f;

    fm_env_reset_all();
    check(fm_env_get(0, FMENV_GLOBAL_AMP, FMENV_S) == 0.0f,
          "global amp starts cleared");
    fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_A, 0.01f);
    check(fm_env_get(0, FMENV_GLOBAL_AMP, FMENV_S) == 1.0f,
          "first global amp edit seeds sustain 100%");
    check(fabsf(fm_env_get(0, FMENV_GLOBAL_AMP, FMENV_D) - 0.40f) < 1.0e-3f &&
          fabsf(fm_env_get(0, FMENV_GLOBAL_AMP, FMENV_R) - 0.30f) < 1.0e-3f,
          "first global amp edit seeds the operator default D/R");
    check(fabsf(fm_env_get(0, FMENV_GLOBAL_AMP, FMENV_A) - 0.01f) < 1.0e-3f,
          "the edited field keeps its value");
    /* An engaged envelope is not re-seeded by a later edit. */
    fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_S, 0.5f);
    fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_D, 0.1f);
    check(fabsf(fm_env_get(0, FMENV_GLOBAL_AMP, FMENV_S) - 0.5f) < 0.01f,
          "an engaged global amp keeps its sustain");

    /* Turned off (A 0, S 0) and engaged again by an ATK edit: the decay
     * and release set earlier survive. */
    fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_D, 0.7f);
    fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_R, 1.2f);
    fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_A, 0.0f);
    fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_S, 0.0f);
    fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_A, 0.05f);
    check(fabsf(fm_env_get(0, FMENV_GLOBAL_AMP, FMENV_R) - 1.2f) < 1.0e-3f &&
          fabsf(fm_env_get(0, FMENV_GLOBAL_AMP, FMENV_D) - 0.7f) < 1.0e-3f &&
          fm_env_get(0, FMENV_GLOBAL_AMP, FMENV_S) == 1.0f,
          "re-engaging global amp keeps the earlier D/R");

    /* Sound: attack-only edit sustains like the neutral envelope. */
    for (int pass = 0; pass < 2; pass++) {
        fm_env_reset_all();
        if (pass) fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_A, 0.01f);
        engine_config_defaults(&cfg);
        cfg.max_voices = 8;
        engine_init(&e, &cfg);
        engine_set_type(&e, 0, fm);
        engine_note_on(&e, 0, 60, 1.0f);
        for (blk = 0; blk < 200; blk++) {
            float pk = block_peak(&e);

            if (blk == 150) {
                if (pass) late = pk;
                else ref = pk;
            }
        }
    }
    check(ref > 1.0e-3f && late > ref * 0.9f,
          "attack-only global amp edit sustains (no blip)");
    fm_env_reset_all();
}

/* fm_done never reaps a voice while an engaged GLOBAL AMP envelope is still
 * in its release, even after every operator envelope has finished. */
static void test_fm_done_global_release(void)
{
    engine_config_t cfg;
    engine_t e;
    int fm = engine_type_find("fm");
    int blk, alive_mid = 0, alive_end = 1;

    fm_env_reset_all();
    fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_S, 1.0f);
    fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_R, 4.0f);     /* 4 s release */
    engine_config_defaults(&cfg);
    cfg.max_voices = 8;
    engine_init(&e, &cfg);
    engine_set_type(&e, 0, fm);
    engine_note_on(&e, 0, 60, 1.0f);
    for (blk = 0; blk < 20; blk++) (void)block_peak(&e);
    engine_note_off(&e, 0, 60);
    /* The operators' 0.3 s release is over after ~420 blocks; the global
     * release runs to ~5500. */
    for (blk = 0; blk < 7000; blk++) {
        (void)block_peak(&e);
        if (blk == 1500) alive_mid = engine_active_voices(&e) > 0;
    }
    alive_end = engine_active_voices(&e) > 0;
    check(alive_mid, "fm voice alive while the global amp still releases");
    check(!alive_end, "fm voice freed after the global amp release");
    fm_env_reset_all();
}

/* The wavetable ENVELOPES edits use the same env_slot/rev channel: on
 * track 0 the env_slot write is always the unchanged default 0. */
static void test_wt_env_edit_applies(void)
{
    engine_config_t cfg;
    engine_t e;
    int wt = engine_type_find("wavetable");
    int slot = engine_ui_param_id(wt, "env_slot");
    float pk[2];

    for (int pass = 0; pass < 2; pass++) {
        wt_env_reset_all();
        engine_config_defaults(&cfg);
        cfg.max_voices = 8;
        engine_init(&e, &cfg);
        engine_set_type(&e, 0, wt);
        (void)block_peak(&e);
        if (pass) wt_env_set(0, WTENV_GLOBAL_AMP, ENVX_PRE, 0.1f);
        engine_param(&e, 0, slot, 0.0f);
        (void)block_peak(&e);
        engine_note_on(&e, 0, 60, 1.0f);
        (void)block_peak(&e);
        pk[pass] = block_peak(&e);
    }
    check(pk[0] > 1.0e-3f && pk[1] < 1.0e-4f,
          "wt env edit on track 0 reaches the next note");
    wt_env_reset_all();
}

/* Sum |left| over the first 12 blocks of a note on track `track` of engine
 * `type`.  Before the note: `attack_names` (if any) are set to 0.2 s and the
 * cache is built; then, when `edit` is set, ONE envelope-shape extension
 * field is changed and committed only by the unchanged env_slot write
 * (ui_sound_env_commit) - no ADSR knob moves. */
static double shape_edit_energy(int type, int track, const char *const *attack_names,
                                void (*edit)(int track))
{
    engine_config_t cfg;
    engine_t e;
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    double sum = 0.0;
    int slot = engine_ui_param_id(type, "env_slot");

    engine_config_defaults(&cfg);
    cfg.max_voices = 8;
    engine_init(&e, &cfg);
    engine_set_type(&e, track, type);
    engine_param(&e, track, slot, (float)track);
    for (int k = 0; attack_names && attack_names[k]; k++)
        engine_param(&e, track, engine_ui_param_id(type, attack_names[k]), 0.2f);
    engine_flush_params(&e);
    (void)block_peak(&e);
    if (edit) edit(track);
    engine_param(&e, track, slot, (float)track);     /* unchanged value */
    (void)block_peak(&e);
    engine_note_on(&e, track, 60, 1.0f);
    for (int b = 0; b < 12; b++) {
        for (int i = 0; i < ENGINE_BLOCK_FRAMES; i++) l[i] = r[i] = 0.0f;
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        for (int i = 0; i < ENGINE_BLOCK_FRAMES; i++) sum += fabs((double)l[i]);
    }
    return sum;
}

static void wt_snap_edit(int track)
{
    wt_env_set(track, WTENV_GLOBAL_AMP, ENVX_ATK_SNAP, 0.05f);
}

static void fm_snap_edit(int track)
{
    for (int op = 0; op < 4; op++)
        fm_env_set(track, FMENV_OP1_AMP + op, FMENV_ATK_SNAP, 0.05f);
}

/* Owner-confirmed bug: an envelope-SHAPE edit (PRE-DLY, ATK/REL SNAP,
 * STRETCH, INVERT, extension ADSR) did nothing until an ADSR knob turned,
 * because the env_slot commit rewrote an unchanged value and the track
 * cache was never rebuilt.  The shape-only edit must change the sound on
 * the next note, on track 0 (env_slot default 0) and on another track. */
static void test_env_shape_edit_rebuilds(void)
{
    static const char *const wt_atk[] = { "amp_attack", NULL };
    static const char *const fm_atk[] = {
        "attack1", "attack2", "attack3", "attack4", NULL
    };
    int wt = engine_type_find("wavetable");
    int fm = engine_type_find("fm");
    int smp = engine_type_find("sample");

    for (int track = 0; track < 4; track += 3) {
        double a, b;

        wt_env_reset_all();
        a = shape_edit_energy(wt, track, wt_atk, NULL);
        b = shape_edit_energy(wt, track, wt_atk, wt_snap_edit);
        check(a > (double)0.01f && fabs(a - b) > a * (double)0.05f,
              "wt ATK SNAP edit committed by env_slot alone changes the sound");
        wt_env_reset_all();

        fm_env_reset_all();
        a = shape_edit_energy(fm, track, fm_atk, NULL);
        b = shape_edit_energy(fm, track, fm_atk, fm_snap_edit);
        check(a > (double)0.01f && fabs(a - b) > a * (double)0.05f,
              "fm ATK SNAP edit committed by env_slot alone changes the sound");
        fm_env_reset_all();
    }
    /* The sample engine's env_slot is its TARGET selector and its shape
     * values are ordinary parameters: the unchanged write stays a no-op. */
    {
        engine_config_t cfg;
        engine_t e1, e2;
        float l1[ENGINE_BLOCK_FRAMES], r1[ENGINE_BLOCK_FRAMES];
        float l2[ENGINE_BLOCK_FRAMES], r2[ENGINE_BLOCK_FRAMES];
        int slot = engine_ui_param_id(smp, "env_slot");
        int same = 1;

        engine_config_defaults(&cfg);
        cfg.max_voices = 4;
        cfg.track_type[0] = (uint8_t)smp;
        engine_init(&e1, &cfg);
        engine_init(&e2, &cfg);
        engine_param(&e2, 0, slot, 0.0f);
        engine_note_on(&e1, 0, 60, 1.0f);
        engine_note_on(&e2, 0, 60, 1.0f);
        for (int b = 0; b < 8; b++) {
            engine_render(&e1, l1, r1, ENGINE_BLOCK_FRAMES);
            engine_render(&e2, l2, r2, ENGINE_BLOCK_FRAMES);
            for (int i = 0; i < ENGINE_BLOCK_FRAMES; i++)
                if (l1[i] != l2[i] || r1[i] != r2[i]) same = 0;
        }
        check(same, "sample: an unchanged env_slot write is still a no-op");
    }
}

/* Wavetable ENVELOPES page persistence: every target's field set, exported,
 * imported into another track and compared; a wrong version lands neutral,
 * an out-of-range blob is clamped, and reset clears the table. */
static void test_wt_env_blob(void)
{
    uint8_t blob[WT_ENV_BLOB_BYTES];
    uint8_t bad[WT_ENV_BLOB_BYTES];
    int t, f, s;

    wt_env_reset_all();
    for (t = 0; t < WTENV_TARGETS; t++) {
        wt_env_set(0, t, ENVX_A, 0.01f + 0.02f * (float)t);
        wt_env_set(0, t, ENVX_D, 0.02f + 0.03f * (float)t);
        wt_env_set(0, t, ENVX_S, 0.1f + 0.05f * (float)t);
        wt_env_set(0, t, ENVX_R, 0.03f + 0.02f * (float)t);
        wt_env_set(0, t, ENVX_PRE, 0.004f * (float)(t + 1));
        wt_env_set(0, t, ENVX_ATK_SNAP, 0.1f + 0.05f * (float)t);
        wt_env_set(0, t, ENVX_REL_SNAP, 0.9f - 0.05f * (float)t);
        wt_env_set(0, t, ENVX_STRETCH, 0.5f + 0.1f * (float)t);
        wt_env_set(0, t, ENVX_INVERT, (float)(t & 1));
    }
    for (s = 0; s < WTENV_VEL_COUNT; s++)
        wt_env_set_vel(0, s, 0.2f + 0.2f * (float)s);

    check(wt_env_export(0, blob, (int)sizeof blob) == 0, "wt env export");
    check(wt_env_import(3, blob, (int)sizeof blob) == 0, "wt env import");
    for (t = 0; t < WTENV_TARGETS; t++) {
        for (f = ENVX_A; f <= ENVX_INVERT; f++)
            check(wt_env_get(3, t, f) == wt_env_get(0, t, f),
                  "wt env round trip field");
        check(wt_env_get(3, t, ENVX_INVERT) == (float)(t & 1),
              "wt env round trip invert");
    }
    for (s = 0; s < WTENV_VEL_COUNT; s++)
        check(wt_env_get_vel(3, s) == wt_env_get_vel(0, s),
              "wt env round trip velocity");

    /* A wrong version is rejected and lands neutral. */
    memcpy(bad, blob, sizeof bad);
    bad[0] = 0x7Fu;
    check(wt_env_import(4, bad, (int)sizeof bad) != 0, "wt env bad version");
    check(wt_env_get(4, WTENV_O1_POS, ENVX_PRE) == 0.0f &&
          wt_env_get(4, 0, ENVX_ATK_SNAP) == 0.5f &&
          wt_env_get(4, 0, ENVX_STRETCH) == 1.0f &&
          wt_env_get_vel(4, 0) == 0.0f, "wt env bad version is neutral");

    /* Out-of-range stored fields are clamped by the load sanitiser. */
    memcpy(bad, blob, sizeof bad);
    bad[0] = WT_ENV_BLOB_VERSION;
    memset(bad + 1, 0xFF, sizeof bad - 1);
    check(wt_env_import(5, bad, (int)sizeof bad) == 0, "wt env import clamped");
    check(wt_env_get(5, 0, ENVX_PRE) <= ENVX_PRE_MAX + 0.001f &&
          wt_env_get(5, 0, ENVX_STRETCH) <= ENVX_STRETCH_MAX + 0.01f &&
          wt_env_get(5, 0, ENVX_ATK_SNAP) <= ENVX_SNAP_MAX + 0.001f,
          "wt env fields clamped on load");

    wt_env_reset(5);
    check(wt_env_get(5, WTENV_GLOBAL_PITCH, ENVX_A) == 0.0f &&
          wt_env_get(5, WTENV_SUB_LEVEL, ENVX_S) == 0.0f,
          "wt env reset clears");
    wt_env_reset_all();
}

/* The ENVELOPES page must actually shape the sound: a GLOBAL PITCH envelope
 * moves the zero-crossing rate of a sine-ish patch, and the amp pre-delay
 * holds the first block silent.  Neutral defaults are covered by the
 * golden hashes. */
static void test_wt_env_sound(void)
{
    engine_config_t cfg;
    engine_t e;
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    int wt = engine_type_find("wavetable");
    int id_table, id_pos, id_pitch, id_env_slot;
    double zc_neutral = 0.0, zc_env = 0.0;
    float peak_pre = 0.0f;
    int i, blk;

    check(wt >= 0, "wt engine for env sound");
    if (wt < 0) return;
    id_table = engine_ui_param_id(wt, "o1_table");
    id_pos = engine_ui_param_id(wt, "o1_pos");
    id_pitch = engine_ui_param_id(wt, "o1_tune");
    id_env_slot = engine_ui_param_id(wt, "env_slot");
    check(id_env_slot >= 0, "wt env_slot exposed");

    for (int pass = 0; pass < 2; pass++) {
        double zc = 0.0;
        int prev = 0, sign_changes = 0;

        wt_env_reset_all();
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_A, 0.002f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_D, 0.05f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_S, 0.0f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_R, 0.05f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_INVERT, (float)pass);

        engine_config_defaults(&cfg);
        cfg.max_voices = 8;
        check(engine_init(&e, &cfg) == 0, "wt env engine init");
        engine_set_type(&e, 0, wt);
        engine_param(&e, 0, id_table, 0.0f);      /* BASIC */
        engine_param(&e, 0, id_pos, 0.0f);        /* sine */
        engine_param(&e, 0, id_pitch, 0.0f);
        engine_param(&e, 0, id_env_slot, 0.0f);
        engine_flush_params(&e);
        engine_note_on(&e, 0, 57, 1.0f);
        for (blk = 0; blk < 40; blk++) {
            for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) l[i] = r[i] = 0.0f;
            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
            for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) {
                int sgn = l[i] > 0.0f;

                if (sgn != prev) { sign_changes++; prev = sgn; }
            }
        }
        zc = (double)sign_changes;
        if (pass == 0) zc_neutral = zc;
        else zc_env = zc;
    }
    check(zc_neutral > 0 && zc_neutral != zc_env,
          "wt global pitch envelope changes the zero-crossing rate");

    /* Amp pre-delay: the first block is silent, later blocks are not. */
    {
        float peak_late = 0.0f;

        wt_env_reset_all();
        wt_env_set(0, WTENV_GLOBAL_AMP, ENVX_PRE, 0.1f);   /* 100 ms */
        engine_config_defaults(&cfg);
        cfg.max_voices = 8;
        check(engine_init(&e, &cfg) == 0, "wt env delay engine init");
        engine_set_type(&e, 0, wt);
        engine_param(&e, 0, id_env_slot, 0.0f);
        engine_flush_params(&e);
        engine_note_on(&e, 0, 60, 1.0f);
        for (blk = 0; blk < 200; blk++) {
            float pk = 0.0f;

            for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) l[i] = r[i] = 0.0f;
            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
            for (i = 0; i < ENGINE_BLOCK_FRAMES; i++)
                if (fast_fabsf(l[i]) > pk) pk = fast_fabsf(l[i]);
            if (blk == 1) peak_pre = pk;
            if (blk == 190) peak_late = pk;
        }
        check(peak_pre < 1.0e-4f, "wt amp pre-delay holds the voice silent");
        check(peak_late > 1.0e-3f, "wt amp sounds after the pre-delay");
        (void)peak_pre;
    }
    wt_env_reset_all();
}
/* The pitch envelopes move the phase increments once per block; the engine
 * ramps each increment per sample, so a fast pitch envelope is a glide and
 * not a staircase.  Measured as the cycle-to-cycle pitch step: at a block
 * boundary it must stay in the same range as inside a block (a stepped
 * increment jumps by ~32x the slope once per block). */
static void test_wt_pitch_smooth(void)
{
    engine_config_t cfg;
    engine_t e;
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    int wt = engine_type_find("wavetable");
    int id_slot, prevsign = 0, b, i;
    double last = -1.0, lastiv = 0.0, maxb = 0.0, maxi = 0.0;
    long lastcross = -1;

    check(wt >= 0, "wt engine for the pitch ramp");
    if (wt < 0) return;
    id_slot = engine_ui_param_id(wt, "env_slot");
    wt_env_reset_all();
    wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_A, 0.03f);
    wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_D, 0.03f);
    wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_S, 0.0f);
    wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_R, 0.5f);
    engine_config_defaults(&cfg);
    cfg.max_voices = 4;
    check(engine_init(&e, &cfg) == 0, "pitch ramp engine init");
    engine_set_type(&e, 0, wt);
    engine_param(&e, 0, id_slot, 0.0f);
    engine_flush_params(&e);
    engine_note_on(&e, 0, 69, 1.0f);
    for (b = 0; b < 200; b++) {
        for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) l[i] = r[i] = 0.0f;
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) {
            long smp = (long)b * ENGINE_BLOCK_FRAMES + i;
            int sg = l[i] > 0.0f;

            if (sg != prevsign) {
                double t = (double)smp * (double)(1.0f / 44100.0f);

                if (last >= 0 && lastiv > 0 && t > (double)0.004f &&
                    t < (double)0.06f) {
                    double iv = t - last;
                    double cents = (double)1200.0f * log(iv / lastiv) /
                                   log((double)2.0f);
                    int boundary = ((lastcross / ENGINE_BLOCK_FRAMES) !=
                                    (smp / ENGINE_BLOCK_FRAMES));

                    if (boundary) {
                        if (fabs(cents) > maxb) maxb = fabs(cents);
                    } else if (fabs(cents) > maxi) {
                        maxi = fabs(cents);
                    }
                    lastiv = iv;
                } else if (last >= 0) {
                    lastiv = t - last;
                }
                last = t;
                prevsign = sg;
                lastcross = smp;
            }
        }
    }
    check(maxi > (double)1.0f, "the pitch envelope really moves the pitch");
    check(maxb <= (double)4.0f * maxi + (double)5.0f,
          "no per-block pitch staircase (the increment ramps)");
    wt_env_reset_all();
}

/* ------------------------------------------------ per-note pitch offset ---
 * engine_note_on_cents() moves a voice's fundamental by 2^(cents/1200).  The
 * pitch is measured with a narrow-lag normalised autocorrelation: the search
 * window is +-7% around the period the offset predicts, so an octave error
 * cannot happen, and the refinement is 0.002 samples (~0.02 cents). */
#define CENTS_SR 44100.0f
#define CENTS_SKIP 2048
#define CENTS_LEN 4096
#define DRUM_LEN 8192

static int16_t s_cents_pcm[32768];

static float cents_corr(const float *x, int n, float lag)
{
    int i0 = (int)lag;
    float frac = lag - (float)i0;
    float num = 0.0f, e0 = 0.0f, e1 = 0.0f;
    int i;

    for (i = 0; i + i0 + 1 < n; i++) {
        float a = x[i];
        float b = x[i + i0] + frac * (x[i + i0 + 1] - x[i + i0]);

        num += a * b;
        e0 += a * a;
        e1 += b * b;
    }
    return num / (sqrtf(e0 * e1) + 1.0e-12f);
}

static float cents_hz(const float *x, int n, float expect)
{
    float period = CENTS_SR / expect;
    float best = -2.0f, bestlag = period, lag;

    for (lag = period * 0.93f; lag <= period * 1.075f; lag += 0.02f) {
        float c = cents_corr(x, n, lag);

        if (c > best) {
            best = c;
            bestlag = lag;
        }
    }
    for (lag = bestlag - 0.02f; lag <= bestlag + 0.02f; lag += 0.002f) {
        float c = cents_corr(x, n, lag);

        if (c > best) {
            best = c;
            bestlag = lag;
        }
    }
    return bestlag > 1.0f ? CENTS_SR / bestlag : 0.0f;
}

/* Positive-going zero crossings, interpolated: the drum body is a decaying
 * sine, so the crossing interval is the period with no FFT window cost. */
static float cross_hz(const float *x, int n)
{
    float t_first = -1.0f, t_last = -1.0f;
    int count = 0, i;

    for (i = 1; i < n; i++) {
        if (x[i - 1] <= 0.0f && x[i] > 0.0f) {
            float t = (float)(i - 1) + (-x[i - 1]) / (x[i] - x[i - 1]);

            if (count == 0) t_first = t;
            t_last = t;
            count++;
        }
    }
    if (count < 3 || t_last <= t_first) return 0.0f;
    return (float)(count - 1) * CENTS_SR / (t_last - t_first);
}

static void cents_render(engine_t *e, int note, int16_t cents, float *out,
                         int len)
{
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    int i, n, skip = CENTS_SKIP;

    (void)engine_note_on_cents(e, 0, note, 0.9f, cents);
    for (i = 0; i < skip; i += ENGINE_BLOCK_FRAMES)
        engine_render(e, l, r, ENGINE_BLOCK_FRAMES);
    for (n = 0; n < len; n += ENGINE_BLOCK_FRAMES) {
        engine_render(e, l, r, ENGINE_BLOCK_FRAMES);
        for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) out[n + i] = l[i];
    }
}

static int cents_engine(engine_t *e, const char *name)
{
    engine_config_t cfg;
    int type = engine_type_find(name);
    int i;

    if (type < 0) return -1;
    engine_config_defaults(&cfg);
    cfg.max_voices = 4;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.track_type[0] = (uint8_t)type;
    cfg.track_polyphony[0] = 4;
    if (engine_init(e, &cfg) != 0) return -1;
    if (strcmp(name, "fm") == 0) {
        /* Algorithm 0 with only the carrier audible: a pure sine at f0. */
        int fm = engine_type_find("fm");

        engine_param(e, 0, engine_ui_param_id(fm, "algorithm"), 0.0f);
        engine_param(e, 0, engine_ui_param_id(fm, "ratio1"), 1.0f);
        engine_param(e, 0, engine_ui_param_id(fm, "level1"), 1.0f);
        engine_param(e, 0, engine_ui_param_id(fm, "level2"), 0.0f);
        engine_param(e, 0, engine_ui_param_id(fm, "level3"), 0.0f);
        engine_param(e, 0, engine_ui_param_id(fm, "level4"), 0.0f);
        engine_param(e, 0, engine_ui_param_id(fm, "feedback"), 0.0f);
    } else if (strcmp(name, "wavetable") == 0) {
        /* One oscillator: no detuned partner, sub or noise. */
        engine_param(e, 0, WT_O2_LEVEL, 0.0f);
        engine_param(e, 0, WT_SUB_LEVEL, 0.0f);
        engine_param(e, 0, WT_NOISE_LEVEL, 0.0f);
        engine_param(e, 0, WT_UNISON, 0.0f);
        engine_param(e, 0, WT_DETUNE, 0.0f);
    } else if (strcmp(name, "sample") == 0) {
        /* The synthetic 440 Hz sine at root 69, looped so the measured
         * window has a constant amplitude. */
        engine_param(e, 0, SMP_PARAM_SAMPLE, 0.0f);
        engine_param(e, 0, SMP_PARAM_ATTACK, 0.001f);
        engine_param(e, 0, SMP_PARAM_DECAY, 0.001f);
        engine_param(e, 0, SMP_PARAM_SUSTAIN, 1.0f);
        engine_param(e, 0, SMP_PARAM_LEVEL, 1.0f);
        engine_param(e, 0, SMP_PARAM_LOOP_MODE, 0.0f);
        /* The sampler's PITCH target defaults to the mockup's pitch envelope
         * (a slow 12-semitone fall, audible in a 46 ms measurement window).
         * Neutralise it: this test measures the note's own pitch. */
        for (i = ENVX_A; i <= ENVX_HOLD; i++)
            smp_env_set(0, SMP_ENV_PITCH, i, 0.0f);
    }
    engine_flush_params(e);
    return 0;
}

/* ------------------------------------------------ voice retarget / glide ---
 * engine_voice_retarget() keeps a live voice and slews its per-note pitch
 * offset over glide_ms, block by block.  The ramp must land on the target
 * note, not just start moving, and no second voice may be allocated.  Every
 * pitched engine inherits it through the optional retune hook. */
static void test_voice_retarget(void)
{
    static const char *names[3] = { "fm", "wavetable", "sample" };
    float out[CENTS_LEN];
    int n;

    memset(s_cents_pcm, 0, sizeof s_cents_pcm);
    for (n = 0; n < 32768; n++) {
        float t = (float)n / CENTS_SR;

        s_cents_pcm[n] = (int16_t)(sinf(6.28318530717959f * 440.0f * t) *
                                   0.9f * 32767.0f);
    }
    if (sample_pool_count() == 0)
        check(sample_pool_add(s_cents_pcm, 32768, 1, CENTS_SR, 69) >= 0,
              "retarget: sine sample pool");

    for (n = 0; n < 3; n++) {
        engine_t e;
        uint32_t h;
        float f0, fmid, f1;
        int b, skip;

        if (cents_engine(&e, names[n]) != 0) {
            check(0, "retarget: engine init");
            continue;
        }
        h = engine_note_on_lane_cents(&e, 0, 60, 0.9f, 0);
        check(h != ENGINE_VOICE_NONE, "retarget: lane note-on returns a handle");
        check(engine_voice_alive(&e, h), "retarget: the handle is alive");
        for (b = 0; b < CENTS_SKIP / ENGINE_BLOCK_FRAMES; b++) {
            float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];

            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        }
        for (b = 0; b < CENTS_LEN; b += ENGINE_BLOCK_FRAMES) {
            float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
            int i;

            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
            for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) out[b + i] = l[i];
        }
        f0 = cents_hz(out, CENTS_LEN, 261.63f / (261.63f / 261.63f));

        /* Glide an octave up over 300 ms (13230 samples). */
        check(engine_voice_retarget(&e, h, 72, 0, 300) == 0,
              "retarget: glide accepted");
        skip = 2048;
        for (b = 0; b < skip; b += ENGINE_BLOCK_FRAMES) {
            float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];

            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        }
        for (b = 0; b < CENTS_LEN; b += ENGINE_BLOCK_FRAMES) {
            float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
            int i;

            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
            for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) out[b + i] = l[i];
        }
        fmid = cents_hz(out, CENTS_LEN, 300.0f);
        for (b = 0; b < 12000; b += ENGINE_BLOCK_FRAMES) {
            float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];

            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        }
        for (b = 0; b < CENTS_LEN; b += ENGINE_BLOCK_FRAMES) {
            float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
            int i;

            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
            for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) out[b + i] = l[i];
        }
        f1 = cents_hz(out, CENTS_LEN, 523.25f);
        {
            char what[120];

            snprintf(what, sizeof what,
                     "%s: glide starts at the old note (%.1f Hz)", names[n],
                     (double)f0);
            check(f0 > 240.0f && f0 < 290.0f, what);
            snprintf(what, sizeof what,
                     "%s: glide passes through the middle (%.1f Hz)",
                     names[n], (double)fmid);
            check(fmid > f0 * 1.08f && fmid < 523.25f * 0.92f, what);
            snprintf(what, sizeof what,
                     "%s: glide reaches the new note (%.1f Hz)", names[n],
                     (double)f1);
            check(fabsf(f1 / 523.25f - 1.0f) < 0.02f, what);
        }
        check(engine_active_voices(&e) == 1,
              "retarget: still exactly one voice");
        check(engine_voice_alive(&e, h), "retarget: the handle survived");
        engine_voice_release(&e, h);
        for (b = 0; b < 44100; b += ENGINE_BLOCK_FRAMES) {
            float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];

            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        }
        check(engine_active_voices(&e) == 0,
              "retarget: voice release ends the voice");
    }
}

static void test_note_cents(void)
{
    static const char *names[3] = { "fm", "wavetable", "sample" };
    static const int16_t offsets[5] = { 0, 100, -100, 1200, -1200 };
    _Static_assert(DRUM_LEN >= CENTS_LEN, "out holds both CENTS_LEN and DRUM_LEN");
    static float out[DRUM_LEN];
    float base = 440.0f * exp2f((60.0f - 69.0f) / 12.0f);
    char what[128];
    int n, k, i;

    for (i = 0; i < 32768; i++) {
        float t = (float)i / CENTS_SR;

        s_cents_pcm[i] = (int16_t)(sinf(6.28318530717959f * 440.0f * t) *
                                   12000.0f);
    }
    sample_pool_reset();
    check(sample_pool_add(s_cents_pcm, 32768, 1, CENTS_SR, 69) >= 0,
          "cents: sine sample pool");

    for (n = 0; n < 3; n++) {
        for (k = 0; k < 5; k++) {
            engine_t e;
            float expect, hz, off;

            if (cents_engine(&e, names[n]) != 0) {
                check(0, "cents: engine init");
                continue;
            }
            expect = base * exp2f((float)offsets[k] * (1.0f / 1200.0f));
            cents_render(&e, 60, offsets[k], out, CENTS_LEN);
            hz = cents_hz(out, CENTS_LEN, expect);
            off = 1200.0f * log2f(hz / expect);
            snprintf(what, sizeof what,
                     "%s: %+d cents lands within 3 cents (%.2f off)",
                     names[n], (int)offsets[k], (double)off);
            check(fabsf(off) <= 3.0f, what);
        }

        /* cents == 0 takes exactly the old path: bit-identical output. */
        {
            engine_t a, b;
            float la[ENGINE_BLOCK_FRAMES], ra[ENGINE_BLOCK_FRAMES];
            float lb[ENGINE_BLOCK_FRAMES], rb[ENGINE_BLOCK_FRAMES];
            int blk, same = 1;

            if (cents_engine(&a, names[n]) != 0 ||
                cents_engine(&b, names[n]) != 0) {
                check(0, "cents: bit-neutral init");
                continue;
            }
            (void)engine_note_on(&a, 0, 60, 0.9f);
            (void)engine_note_on_cents(&b, 0, 60, 0.9f, 0);
            for (blk = 0; blk < 200; blk++) {
                engine_render(&a, la, ra, ENGINE_BLOCK_FRAMES);
                engine_render(&b, lb, rb, ENGINE_BLOCK_FRAMES);
                if (memcmp(la, lb, sizeof la) != 0 ||
                    memcmp(ra, rb, sizeof ra) != 0)
                    same = 0;
            }
            snprintf(what, sizeof what, "%s: 0 cents is bit-identical",
                     names[n]);
            check(same, what);
        }

        /* The note-on boundary clamps +-32767 to +-ENGINE_CENTS_MAX. */
        {
            engine_t e;
            int vi, found = 0;
            float hz, expect;

            if (cents_engine(&e, names[n]) != 0) {
                check(0, "cents: clamp init");
                continue;
            }
            cents_render(&e, 60, 32767, out, CENTS_LEN);
            for (vi = 0; vi < (int)e.max_voices; vi++) {
                if (e.voices[vi].active) {
                    found = 1;
                    snprintf(what, sizeof what,
                             "%s: +32767 clamps to +%d cents", names[n],
                             (int)ENGINE_CENTS_MAX);
                    check(e.voices[vi].cents == ENGINE_CENTS_MAX, what);
                }
            }
            check(found, "cents: clamped voice exists");
            expect = base * exp2f((float)ENGINE_CENTS_MAX *
                                  (1.0f / 1200.0f));
            hz = cents_hz(out, CENTS_LEN, expect);
            snprintf(what, sizeof what, "%s: +32767 plays two octaves up",
                     names[n]);
            check(fabsf(1200.0f * log2f(hz / expect)) <= 3.0f, what);

            if (cents_engine(&e, names[n]) != 0) {
                check(0, "cents: negative clamp init");
                continue;
            }
            (void)engine_note_on_cents(&e, 0, 60, 0.9f, -32767);
            found = 0;
            for (vi = 0; vi < (int)e.max_voices; vi++) {
                if (e.voices[vi].active) {
                    found = 1;
                    snprintf(what, sizeof what,
                             "%s: -32767 clamps to -%d cents", names[n],
                             (int)ENGINE_CENTS_MAX);
                    check(e.voices[vi].cents == -ENGINE_CENTS_MAX, what);
                }
            }
            check(found, "cents: negative clamped voice exists");
        }
    }

    /* Drums: the offset tunes the whole hit (TUNE x multiplier).  A kick
     * with no harmonics, pitch envelope, click, noise or drift is a decaying
     * sine at DRUM_PARAM_TUNE. */
    {
        static const int16_t doff[3] = { 0, 1200, -1200 };
        float f[3];
        int d;

        for (d = 0; d < 3; d++) {
            engine_t e;
            engine_config_t cfg;

            engine_config_defaults(&cfg);
            cfg.max_voices = 4;
            cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
            cfg.track_type[0] = (uint8_t)engine_type_find("drums2");
            cfg.track_polyphony[0] = 4;
            check(engine_init(&e, &cfg) == 0, "cents: drums init");
            engine_param(&e, 0, DRUM_PARAM_MODEL, 0.0f);
            engine_param(&e, 0, DRUM_PARAM_TUNE, 52.0f);
            engine_param(&e, 0, DRUM_PARAM_P_ENV, 0.0f);
            engine_param(&e, 0, DRUM_PARAM_HARM, 0.0f);
            engine_param(&e, 0, DRUM_PARAM_CHAR, 0.0f);
            engine_param(&e, 0, DRUM_PARAM_BODY_LVL, 1.0f);
            engine_param(&e, 0, DRUM_PARAM_CLICK_LVL, 0.0f);
            engine_param(&e, 0, DRUM_PARAM_NOISE_LVL, 0.0f);
            engine_param(&e, 0, DRUM_PARAM_BODY_DEC, 2.0f);
            engine_param(&e, 0, DRUM_PARAM_BODY_SNAP, 0.5f);
            engine_param(&e, 0, DRUM_PARAM_VEL_PITCH, 0.0f);
            engine_param(&e, 0, DRUM_PARAM_HUMAN, 0.0f);
            engine_param(&e, 0, DRUM_PARAM_DRIFT, 0.0f);
            engine_param(&e, 0, DRUM_PARAM_GRIT, 0.0f);
            engine_param(&e, 0, DRUM_PARAM_DRIVE, 0.0f);
            engine_flush_params(&e);
            cents_render(&e, 36, doff[d], out, DRUM_LEN);
            f[d] = cross_hz(out, DRUM_LEN);
        }
        printf("drum cents: %.1f Hz at 0, %.1f at +1200, %.1f at -1200\n",
               (double)f[0], (double)f[1], (double)f[2]);
        check(f[0] > 40.0f && f[0] < 70.0f, "cents: drums plain hit is a kick");
        check(fabsf(f[1] / f[0] - 2.0f) < 0.05f,
              "cents: drums +1200 tunes the hit an octave up");
        check(fabsf(f[2] / f[0] - 0.5f) < 0.05f,
              "cents: drums -1200 tunes the hit an octave down");
    }

    /* No NaN/denormal at either extreme, all engines. */
    {
        engine_t e;
        float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
        int b, bad = 0;

        if (cents_engine(&e, "wavetable") == 0) {
            (void)engine_note_on_cents(&e, 0, 60, 1.0f, 32767);
            (void)engine_note_on_cents(&e, 0, 72, 1.0f, -32767);
            for (b = 0; b < 200; b++) {
                engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
                if (buffer_bad(l, r, ENGINE_BLOCK_FRAMES, 0) != 0) bad = 1;
            }
            check(bad == 0 && e.nonfinite == 0,
                  "cents: extremes stay finite (no NaN, no denormal)");
        }
    }
    /* Put the sampler's PITCH envelope back to the engine default. */
    smp_env_reset(0);
}

static void test_drum_notes(void)
{
    int m;
    for (m = 0; m < DRUM_MODEL_COUNT; m++) {
        engine_config_t cfg;
        engine_t e;
        float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
        float peak = 0.0f;
        float defs[DRUM_PARAM_COUNT];
        int b, i, k;
        int bad = 0;

        engine_config_defaults(&cfg);
        cfg.max_voices = 4;
        cfg.track_type[0] = (uint8_t)engine_type_find("drums2");
        cfg.track_polyphony[0] = 4;
        cfg.track_volume[0] = 0.8f;
        check(engine_init(&e, &cfg) == 0, "drum init");
        drum_model_defaults(m, defs);
        for (k = 0; k < DRUM_PARAM_COUNT; k++)
            engine_param(&e, 0, k, defs[k]);
        for (b = 0; b < 8; b++) engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        (void)engine_note_on(&e, 0, 36, 1.0f);
        for (b = 0; b < 44100 / ENGINE_BLOCK_FRAMES * 4; b++) {
            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
            for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) {
                float a = fabsf(l[i]);
                if (a > peak) peak = a;
                if (!isfinite(l[i]) || !isfinite(r[i])) bad = 1;
            }
        }
        check(bad == 0, "drum model finite");
        check(peak > 0.001f, "drum model makes sound");
        check(peak <= 1.0f, "drum model stays within full scale");
        check(engine_active_voices(&e) == 0, "drum one-shot finishes");
    }
}

/* MIX PAN is the one pan: the drum engine has no pan parameter. */
static void test_drum_has_no_pan(void)
{
    check(engine_ui_param_id(engine_type_find("drums2"), "pan") < 0,
          "drums have no pan parameter (MIX PAN places them)");
    check(engine_ui_param_id(engine_type_find("sample"), "pan") < 0,
          "the sampler has no pan parameter (MIX PAN places it)");
}

/* The deterministic randomizer: the same model+seed always gives the same
 * patch, different models differ, and seed 0 leaves the patch alone.  This is
 * the mockup's Mulberry32 port (drums2_models.c). */
static void test_drum_randomizer(void)
{
    float a[DRUM_PARAM_COUNT], b[DRUM_PARAM_COUNT], c[DRUM_PARAM_COUNT];
    float keep[DRUM_PARAM_COUNT];
    int i, same, diff;

    drum_model_defaults(DRUM_MODEL_SNARE, a);
    memcpy(keep, a, sizeof a);
    drum_randomize(DRUM_MODEL_SNARE, 0, a);
    same = 1;
    for (i = 0; i < DRUM_PARAM_COUNT; i++)
        if (a[i] != keep[i]) same = 0;
    check(same, "randomizer: seed 0 leaves the patch alone");

    drum_randomize(DRUM_MODEL_SNARE, 7, a);
    drum_model_defaults(DRUM_MODEL_SNARE, b);
    drum_randomize(DRUM_MODEL_SNARE, 7, b);
    same = 1;
    for (i = 0; i < DRUM_PARAM_COUNT; i++)
        if (a[i] != b[i]) same = 0;
    check(same, "randomizer: same model+seed gives the same patch");

    drum_model_defaults(DRUM_MODEL_KICK, c);
    drum_randomize(DRUM_MODEL_KICK, 7, c);
    diff = 0;
    for (i = 0; i < DRUM_PARAM_COUNT; i++)
        if (a[i] != c[i]) diff++;
    check(diff > 10, "randomizer: different models differ");

    drum_model_defaults(DRUM_MODEL_SNARE, b);
    drum_randomize(DRUM_MODEL_SNARE, 8, b);
    diff = 0;
    for (i = 0; i < DRUM_PARAM_COUNT; i++)
        if (a[i] != b[i]) diff++;
    check(diff > 0, "randomizer: a different seed differs");

    drum_randomize(DRUM_MODEL_SNARE, 99, a);
    check(a[DRUM_PARAM_TUNE] >= 30.0f && a[DRUM_PARAM_TUNE] <= 900.0f,
          "randomizer: tune in range");
    check(a[DRUM_PARAM_P_ENV] >= -12.0f && a[DRUM_PARAM_P_ENV] <= 48.0f,
          "randomizer: pitch env in range");
    check(a[DRUM_PARAM_P_DEC] >= 0.008f && a[DRUM_PARAM_P_DEC] <= 0.4f,
          "randomizer: pitch decay in range");
    check(a[DRUM_PARAM_BODY_DEC] >= 0.02f && a[DRUM_PARAM_BODY_DEC] <= 1.5f,
          "randomizer: body decay in range");
    check(a[DRUM_PARAM_NOISE_DEC] >= 0.02f && a[DRUM_PARAM_NOISE_DEC] <= 1.4f,
          "randomizer: noise decay in range");
    check(a[DRUM_PARAM_TIGHT] >= 0.25f && a[DRUM_PARAM_TIGHT] <= 0.75f,
          "randomizer: tight in range");
    check(a[DRUM_PARAM_GRIT] >= 0.0f && a[DRUM_PARAM_GRIT] <= 0.75f,
          "randomizer: grit in range");
    check(a[DRUM_PARAM_MODEL] == (float)DRUM_MODEL_SNARE,
          "randomizer: model untouched");
    check(a[DRUM_PARAM_ATK] == keep[DRUM_PARAM_ATK] &&
          a[DRUM_PARAM_FLAM] == keep[DRUM_PARAM_FLAM] &&
          a[DRUM_PARAM_HUMAN] == keep[DRUM_PARAM_HUMAN],
          "randomizer: dynamics untouched (mockup behaviour)");

    /* The generated patch is playable and finite. */
    {
        engine_config_t cfg;
        engine_t e;
        float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
        float peak = 0.0f;
        int bad = 0, b2, k;

        engine_config_defaults(&cfg);
        cfg.max_voices = 4;
        cfg.track_type[0] = (uint8_t)engine_type_find("drums2");
        cfg.track_polyphony[0] = 4;
        cfg.track_volume[0] = 0.8f;
        check(engine_init(&e, &cfg) == 0, "randomizer: engine init");
        for (k = 0; k < DRUM_PARAM_COUNT; k++) engine_param(&e, 0, k, a[k]);
        for (b2 = 0; b2 < 8; b2++)
            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        (void)engine_note_on(&e, 0, 36, 0.9f);
        for (b2 = 0; b2 < 128; b2++) {
            engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
            for (i = 0; i < ENGINE_BLOCK_FRAMES; i++) {
                float v = fabsf(l[i]);
                if (v > peak) peak = v;
                if (!isfinite(l[i])) bad = 1;
            }
        }
        check(bad == 0 && peak > 0.001f && peak <= 1.0f,
              "randomizer: randomized patch is audible and finite");
    }
}

static void test_all_notes_off(void)
{
    engine_config_t cfg;
    engine_t e;
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    int b;

    engine_config_defaults(&cfg);
    cfg.max_voices = 8;
    cfg.track_polyphony[0] = 8;
    cfg.track_polyphony[1] = 8;
    check(engine_init(&e, &cfg) == 0, "all-notes-off init");
    (void)engine_note_on(&e, 0, 60, 0.8f);
    (void)engine_note_on(&e, 1, 64, 0.8f);
    for (b = 0; b < 10; b++) engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
    check(engine_track_active(&e, 0) == 1, "track 0 note active");
    check(engine_track_active(&e, 1) == 1, "track 1 note active");

    engine_track_all_notes_off(&e, 0);
    for (b = 0; b < 44100 / ENGINE_BLOCK_FRAMES; b++) {
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
    }
    check(engine_track_active(&e, 0) == 0, "track 0 all notes off");
    check(engine_track_active(&e, 1) == 1, "track 1 is unaffected");

    engine_all_notes_off(&e);
    for (b = 0; b < 44100 / ENGINE_BLOCK_FRAMES; b++) {
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
    }
    check(engine_active_voices(&e) == 0, "all notes off");
}

static int find_param_id(int type, const char *name)
{
    const engine_vtable_t *vt = engine_type(type);
    int i;

    for (i = 0; i < (int)vt->param_count; i++)
        if (strcmp(vt->param_info[i].name, name) == 0) return i;
    return -1;
}

static void test_budget(void)
{
    engine_config_t cfg;
    engine_t e, f;
    int wt = engine_type_find("wavetable");
    int fm = engine_type_find("fm");
    int i, b;

    engine_config_defaults(&cfg);
    cfg.max_voices = 16;
    cfg.voice_budget = ENGINE_VOICE_BUDGET_DEFAULT;
    cfg.track_type[0] = (uint8_t)wt;
    cfg.track_polyphony[0] = 32;
    check(engine_init(&e, &cfg) == 0, "budget init");
    for (i = 0; i < 24; i++) engine_note_on(&e, 0, 36 + i, 0.8f);
    check(engine_active_voices(&e) == 16, "all-wavetable budget gives 16");
    check(engine_budget_used(&e) <= 2450u, "wavetable budget respected");

    engine_config_defaults(&cfg);
    cfg.max_voices = 16;
    cfg.voice_budget = ENGINE_VOICE_BUDGET_DEFAULT;
    cfg.track_type[0] = (uint8_t)fm;
    cfg.track_polyphony[0] = 32;
    check(engine_init(&e, &cfg) == 0, "fm budget init");
    for (i = 0; i < 24; i++) engine_note_on(&e, 0, 36 + i, 0.8f);
    check(engine_active_voices(&e) == 16, "all-FM budget gives 16");
    check(engine_budget_used(&e) <= 2450u, "FM budget respected");

    engine_config_defaults(&cfg);
    cfg.max_voices = 64;
    cfg.voice_budget = ENGINE_VOICE_BUDGET_DEFAULT;
    cfg.track_type[0] = (uint8_t)wt;
    cfg.track_polyphony[0] = 32;
    check(engine_init(&e, &cfg) == 0, "plain budget init");
    for (i = 0; i < 24; i++) engine_note_on(&e, 0, 36 + i, 0.8f);
    check(engine_active_voices(&e) == 24, "plain voices fill the note count below 64 slots");
    check(engine_budget_used(&e) <= 2450u, "plain budget respected");

    /* Two identical stress runs make the same allocation choices. */
    for (b = 0; b < 2; b++) {
        engine_t *x = b ? &f : &e;

        engine_config_defaults(&cfg);
        cfg.max_voices = 16;
        cfg.voice_budget = ENGINE_VOICE_BUDGET_DEFAULT;
        for (i = 0; i < 16; i++) {
            cfg.track_type[i] = (uint8_t)(i % 3 == 0 ? fm : wt);
            cfg.track_polyphony[i] = 4;
            cfg.track_volume[i] = 0.5f;
        }
        check(engine_init(x, &cfg) == 0, "stress init");
        for (i = 0; i < 512; i++) {
            int tr = i % 16;

            if (i & 1) engine_note_off(x, tr, 36 + (i % 24));
            else engine_note_on(x, tr, 36 + (i % 24), 0.7f);
            engine_render(x, (float[32]){0}, (float[32]){0}, 32);
            if (engine_budget_used(x) > 2450u ||
                engine_active_voices(x) > 64)
                break;
        }
        check(i == 512, "16-track stress stays inside budget and slots");
    }
    check(engine_budget_used(&e) == engine_budget_used(&f) &&
              engine_active_voices(&e) == engine_active_voices(&f),
          "cycle budget is deterministic");
    (void)wt;
}

static void test_trim_budget(void)
{
    engine_config_t cfg;
    engine_t e;
    int wt = engine_type_find("wavetable");
    int i;

    engine_config_defaults(&cfg);
    cfg.max_voices = 16;
    cfg.voice_budget = ENGINE_VOICE_BUDGET_DEFAULT;
    cfg.track_type[0] = (uint8_t)wt;
    cfg.track_polyphony[0] = 32;
    check(engine_init(&e, &cfg) == 0, "trim init");
    for (i = 0; i < 16; i++) engine_note_on(&e, 0, 36 + i, 0.8f);
    check(engine_budget_used(&e) > 400u, "trim starts over budget");

    e.voice_budget = 400;
    engine_trim_budget(&e);
    check(engine_active_voices(&e) < 16, "trim removes voices");
    for (i = 0; i < 8; i++)
        engine_render(&e, (float[32]){0}, (float[32]){0}, 32);
    check(engine_budget_used(&e) <= 400u, "trim fits the new budget");

    i = engine_active_voices(&e);
    e.voice_budget = 0;
    engine_note_on(&e, 0, 60, 0.8f);
    check(engine_active_voices(&e) == i, "zero budget rejects new notes");
    e.voice_budget = ENGINE_BUDGET_UNLIMITED;
    engine_note_on(&e, 0, 60, 0.8f);
    check(engine_active_voices(&e) == i + 1, "unlimited budget admits a note");
}

static void test_modes(void)
{
    engine_config_t cfg;
    engine_t e;
    float l[32], r[32];
    int wt = engine_type_find("wavetable");
    int uni = find_param_id(wt, "unison");
    int route = find_param_id(wt, "routing");
    int i, b, bad = 0;

    check(uni >= 0 && route >= 0, "wavetable exposes the spread modes");
    engine_config_defaults(&cfg);
    cfg.track_type[0] = (uint8_t)wt;
    cfg.track_polyphony[0] = 8;
    check(engine_init(&e, &cfg) == 0, "unison init");
    engine_param(&e, 0, uni, 1.0f);
    for (i = 0; i < 8; i++) engine_note_on(&e, 0, 48 + i * 3, 0.9f);
    for (b = 0; b < 16; b++) {
        engine_render(&e, l, r, 32);
        if (buffer_bad(l, r, 32, 0)) bad = 1;
    }
    check(!bad && engine_active_voices(&e) > 0,
          "unison mode renders finite chords");

    bad = 0;
    check(engine_init(&e, &cfg) == 0, "x-fm init");
    engine_param(&e, 0, route, 3.0f);
    for (i = 0; i < 8; i++) engine_note_on(&e, 0, 48 + i * 3, 0.9f);
    for (b = 0; b < 16; b++) {
        engine_render(&e, l, r, 32);
        if (buffer_bad(l, r, 32, 0)) bad = 1;
    }
    check(!bad, "x-fm mode renders finite chords");
}

static void test_block_sizes(void)
{
    static const size_t sizes[] = { 1, 7, 32, 33, 100 };
    engine_config_t cfg;
    engine_t e;
    int i;
    float l[128], r[128];

    engine_config_defaults(&cfg);
    check(engine_init(&e, &cfg) == 0, "block init");
    (void)engine_note_on(&e, 0, 60, 0.8f);
    for (i = 0; i < (int)(sizeof sizes / sizeof sizes[0]); i++) {
        size_t n = sizes[i];
        memset(l, 0, sizeof l);
        memset(r, 0, sizeof r);
        engine_render(&e, l, r, n);
        check(buffer_bad(l, r, n, 1) == 0, "odd block size finite");
    }
}

static void test_combined_32(void)
{
    static int16_t pcm[512];
    engine_config_t cfg;
    engine_t e;
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    int t, b, bad = 0;

    sample_pool_reset();
    for (t = 0; t < 512; t++) pcm[t] = (int16_t)((t - 256) * 100);
    check(sample_pool_add(pcm, 512, 1, 44100.0f, 60) >= 0,
          "combined sample pool");
    engine_config_defaults(&cfg);
    cfg.max_voices = 32;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    check(engine_init(&e, &cfg) == 0, "combined engine init");
    for (t = 0; t < 16; t++) {
        int ty = t % 8;

        engine_set_type(&e, t, ty);
        engine_set_polyphony(&e, t, 4);
    }
    for (t = 0; t < 16; t++) {
        int note = (t % 8 == 2 || t % 8 == 4 || t % 8 == 5) ? 36 : 48 + t;

        (void)engine_note_on(&e, t, note, 0.7f);
        (void)engine_note_on(&e, t, note + 4, 0.6f);
    }
    for (b = 0; b < 400; b++) {
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        if (buffer_bad(l, r, ENGINE_BLOCK_FRAMES, 0) != 0) bad = 1;
    }
    check(bad == 0 && e.nonfinite == 0,
          "32 voices across all 7 engines: finite, no denorm/NaN");
}

/* W-09: an engine switch must not clear a 32 KiB comb line that was never
 * written (about 600,000 cycles in SDRAM on the board). */
static void test_comb_reset_skips_clean_line(void)
{
    static float line[1024];
    dsp_comb2_t c;

    dsp_comb2_init(&c, line, 1024u, 44100.0f);
    check(line[7] == 0.0f, "comb init clears the line once");
    line[7] = 3.0f;                      /* a sentinel no process call wrote */
    dsp_comb2_reset(&c);
    check(line[7] == 3.0f, "reset leaves a never-written line alone");
    c.dirty = 1u;                        /* what a process call sets */
    dsp_comb2_reset(&c);
    check(line[7] == 0.0f, "reset clears a written line");
}

/* Master gain smoothing must snap to any target within epsilon so float32
 * rounding never stalls before reaching a non-zero target and permanently
 * disables the 4x unrolled steady-state fast path. */
static void test_master_gain_snap(void)
{
    static const float targets[] = {
        0.0f, 0.01f, 0.05f, 0.25f, 0.42f, 0.50f, 0.78f, 0.80f, 1.0f
    };
    float l[64], r[64];
    size_t ti, i;

    /* Prove the raw float32 recurrence stalls below 0.50f without snapping. */
    {
        float g = 0.25f;

        for (i = 0; i < 100000u; i++)
            g += (0.50f - g) * ENGINE_MASTER_GAIN_ALPHA;
        check(g != 0.50f, "raw float32 smoothing stalls before 0.50f");
    }

    /* Sweep transitions (up and down) across all targets at 64-frame blocks. */
    for (ti = 0; ti < sizeof targets / sizeof targets[0]; ti++) {
        float start = (ti == 0u) ? 0.25f : targets[ti - 1u];
        float target = targets[ti];
        float g = start;
        float sg = 0.0f;
        int fast = 0;
        int blocks = 0;

        while (blocks < 200) {
            for (i = 0; i < 64u; i++) {
                l[i] = 0.25f;
                r[i] = -0.50f;
            }
            fast = engine_master_gain_block(l, r, 64u, &g, target, 2.0f, &sg);
            if (fast) break;
            blocks++;
        }
        check(fast == 1, "steady-state fast path re-engages after volume move");
        check(g == target, "master gain snaps exactly to target");
        check(sg == target * 2.0f, "block makeup gain matches target * makeup");
        check(l[0] == 0.25f * target * 2.0f && r[63] == -0.50f * target * 2.0f,
              "steady-state fast path applies exact constant gain");
    }

    /* Ramp back down from 1.0f to 0.25f and then to 0.0f. */
    {
        float g = 1.0f;
        float sg = 0.0f;
        int fast = 0, b;

        for (b = 0; b < 200 && !fast; b++) {
            for (i = 0; i < 64u; i++) { l[i] = 0.5f; r[i] = 0.5f; }
            fast = engine_master_gain_block(l, r, 64u, &g, 0.25f, 2.0f, &sg);
        }
        check(fast == 1 && g == 0.25f, "downward ramp 1.0 -> 0.25 re-engages fast path");

        fast = 0;
        for (b = 0; b < 200 && !fast; b++) {
            for (i = 0; i < 64u; i++) { l[i] = 0.5f; r[i] = 0.5f; }
            fast = engine_master_gain_block(l, r, 64u, &g, 0.0f, 2.0f, &sg);
        }
        check(fast == 1 && g == 0.0f, "downward ramp 0.25 -> 0.0 snaps to exact zero");
    }
}

/* Regression tests for sample engine fixes (audio-2, 11, 15, 18, 26, race-3). */
static void test_sample_bugfixes(void)
{
    static int16_t ramp_pcm[2048];
    static int16_t sine_pcm[2000];
    float l[64], r[64], prev[64];
    engine_config_t cfg;
    engine_t e;
    int smp = engine_type_find("sample");
    int i, b, sid_ramp, sid_sine;

    for (i = 0; i < 2048; i++)
        ramp_pcm[i] = (int16_t)(-16000 + (i * 32000) / 2047);
    for (i = 0; i < 2000; i++)
        sine_pcm[i] = (int16_t)(18000.0f * sinf(2.0f * 3.14159265f * 441.0f * (float)i / 44100.0f));

    /* audio-2: FWD (LOOP_END=1.0), FWD+XFADE, and P-PONG must not lock at play_end-1. */
    for (int mode = 0; mode < 3; mode++) {
        float max_diff = 0.0f;

        sample_pool_reset();
        sid_ramp = sample_pool_add(ramp_pcm, 2048, 1, 44100.0f, 60);
        smp_env_reset(0);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_A, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_HOLD, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_D, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_S, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_R, 0.0f);
        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)smp;
        engine_init(&e, &cfg);
        engine_param(&e, 0, SMP_PARAM_SAMPLE, (float)sid_ramp);
        engine_param(&e, 0, SMP_PARAM_LOOP_MODE, (mode == 2) ? (float)SMP_LOOP_PPONG : (float)SMP_LOOP_FWD);
        engine_param(&e, 0, SMP_PARAM_LOOP_START, 0.0f);
        engine_param(&e, 0, SMP_PARAM_LOOP_END, (mode == 0) ? 1.0f : 0.95f);
        engine_param(&e, 0, SMP_PARAM_LOOP_XFADE, (mode == 1) ? 0.25f : 0.0f);
        engine_param(&e, 0, SMP_PARAM_SUSTAIN, 1.0f);
        engine_flush_params(&e);
        engine_note_on(&e, 0, 60, 1.0f);
        /* Advance past play_end (2048 samples = 32 x 64-frame blocks). */
        for (b = 0; b < 40; b++) engine_render(&e, l, r, 64);
        memcpy(prev, l, sizeof prev);
        engine_render(&e, l, r, 64);
        for (i = 0; i < 64; i++) {
            float d = fabsf(l[i] - prev[i]);
            if (d > max_diff) max_diff = d;
        }
        check(max_diff > 0.01f, "sample loop keeps advancing past play_end (not buzz-locked)");
    }

    /* audio-18: REVERSE=1 in FWD and P-PONG loop starts at positive tail of ramp. */
    for (int lm = SMP_LOOP_FWD; lm <= SMP_LOOP_PPONG; lm++) {
        sample_pool_reset();
        sid_ramp = sample_pool_add(ramp_pcm, 2048, 1, 44100.0f, 60);
        smp_env_reset(0);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_A, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_HOLD, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_D, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_S, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_R, 0.0f);
        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)smp;
        engine_init(&e, &cfg);
        engine_param(&e, 0, SMP_PARAM_SAMPLE, (float)sid_ramp);
        engine_param(&e, 0, SMP_PARAM_LOOP_MODE, (float)lm);
        engine_param(&e, 0, SMP_PARAM_LOOP_START, 0.0f);
        engine_param(&e, 0, SMP_PARAM_LOOP_END, 1.0f);
        engine_param(&e, 0, SMP_PARAM_LOOP_XFADE, 0.0f);
        engine_param(&e, 0, SMP_PARAM_REVERSE, 1.0f);
        engine_param(&e, 0, SMP_PARAM_ATTACK, 0.001f);
        engine_param(&e, 0, SMP_PARAM_SUSTAIN, 1.0f);
        engine_flush_params(&e);
        engine_note_on(&e, 0, 60, 1.0f);
        engine_render(&e, l, r, 64);
        check(l[32] > 0.05f, "sample REVERSE loop reads descending from end of ramp");
    }

    /* audio-11: note-off must not jump pitch (+8st) or 4x-spike inverted AMP. */
    {
        float sus_peak = 0.0f, rel_peak = 0.0f;
        int zc_before = 0, zc_after = 0;

        sample_pool_reset();
        sid_sine = sample_pool_add(sine_pcm, 2000, 1, 44100.0f, 60);
        smp_env_reset(0);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_A, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_HOLD, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_D, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_S, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_R, 0.5f);
        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)smp;
        engine_init(&e, &cfg);
        engine_param(&e, 0, SMP_PARAM_SAMPLE, (float)sid_sine);
        engine_param(&e, 0, SMP_PARAM_LOOP_MODE, (float)SMP_LOOP_FWD);
        engine_param(&e, 0, SMP_PARAM_LOOP_START, 0.0f);
        engine_param(&e, 0, SMP_PARAM_LOOP_END, 1.0f);
        engine_param(&e, 0, SMP_PARAM_LOOP_XFADE, 0.0f);
        engine_param(&e, 0, SMP_PARAM_ATTACK, 0.001f);
        engine_param(&e, 0, SMP_PARAM_HOLD, 0.0f);
        engine_param(&e, 0, SMP_PARAM_DECAY, 0.02f);
        engine_param(&e, 0, SMP_PARAM_SUSTAIN, 0.72f);
        engine_param(&e, 0, SMP_PARAM_RELEASE, 0.50f);
        engine_flush_params(&e);
        engine_note_on(&e, 0, 60, 1.0f);
        for (b = 0; b < 20; b++) engine_render(&e, l, r, 64);
        {
            float last = 0.0f;
            for (b = 0; b < 20; b++) {
                engine_render(&e, l, r, 64);
                for (i = 0; i < 64; i++) {
                    if (last <= 0.0f && l[i] > 0.0f) zc_before++;
                    last = l[i];
                }
            }
            engine_note_off(&e, 0, 60);
            last = 0.0f;
            for (b = 0; b < 20; b++) {
                engine_render(&e, l, r, 64);
                for (i = 0; i < 64; i++) {
                    if (last <= 0.0f && l[i] > 0.0f) zc_after++;
                    last = l[i];
                }
            }
        }
        check(zc_before >= 10 && abs(zc_after - zc_before) <= 1,
              "sample note-off does not jump pitch from AMP rel_level");

        /* AMP INVERT=1 release continuity (no 4x jump). */
        smp_env_reset(0);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_A, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_HOLD, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_D, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_S, 0.0f);
        smp_env_set(0, SMP_ENV_PITCH, ENVX_R, 0.0f);
        engine_init(&e, &cfg);
        engine_param(&e, 0, SMP_PARAM_SAMPLE, (float)sid_sine);
        engine_param(&e, 0, SMP_PARAM_LOOP_MODE, (float)SMP_LOOP_FWD);
        engine_param(&e, 0, SMP_PARAM_LOOP_START, 0.0f);
        engine_param(&e, 0, SMP_PARAM_LOOP_END, 1.0f);
        engine_param(&e, 0, SMP_PARAM_LOOP_XFADE, 0.0f);
        engine_param(&e, 0, SMP_PARAM_ATTACK, 0.001f);
        engine_param(&e, 0, SMP_PARAM_HOLD, 0.0f);
        engine_param(&e, 0, SMP_PARAM_DECAY, 0.02f);
        engine_param(&e, 0, SMP_PARAM_SUSTAIN, 0.80f);
        engine_param(&e, 0, SMP_PARAM_RELEASE, 0.50f);
        engine_param(&e, 0, SMP_PARAM_INVERT, 1.0f);
        engine_flush_params(&e);
        engine_note_on(&e, 0, 60, 1.0f);
        for (b = 0; b < 30; b++) engine_render(&e, l, r, 64);
        for (i = 0; i < 64; i++) if (fabsf(l[i]) > sus_peak) sus_peak = fabsf(l[i]);
        engine_note_off(&e, 0, 60);
        engine_render(&e, l, r, 64);
        for (i = 0; i < 64; i++) if (fabsf(l[i]) > rel_peak) rel_peak = fabsf(l[i]);
        check(sus_peak > 0.01f && rel_peak < sus_peak * 1.5f,
              "sample AMP INVERT release does not jump 4x on note-off");
    }

    /* audio-26 & race-3: live env param edit applies, and ECO switch is crash-free. */
    {
        sample_pool_reset();
        sid_sine = sample_pool_add(sine_pcm, 2000, 1, 44100.0f, 60);
        smp_env_reset(0);
        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)smp;
        engine_init(&e, &cfg);
        engine_param(&e, 0, SMP_PARAM_SAMPLE, (float)sid_sine);
        engine_param(&e, 0, SMP_PARAM_LOOP_MODE, (float)SMP_LOOP_FWD);
        engine_param(&e, 0, SMP_PARAM_RELEASE, 0.50f);
        engine_flush_params(&e);
        engine_note_on(&e, 0, 60, 1.0f);
        engine_render(&e, l, r, 32);
        engine_param(&e, 0, SMP_PARAM_RELEASE, 0.01f);
        for (b = 0; b < 64; b++) engine_render(&e, l, r, 32);
        check(smp_env_get(0, SMP_ENV_AMP, ENVX_R) < 0.05f,
              "sample live RELEASE edit applies to sounding voice");
        check(sample_pool_set_eco(sid_sine, 1) == 0, "sample ECO switch succeeds");
        engine_render(&e, l, r, 32);
        check(e.nonfinite == 0, "sample ECO switch mid-voice is crash-free and finite");
    }

    smp_env_reset(0);
    sample_pool_reset();
}

static int s_hook_calls;
static void test_silent_hook(void *user, uint32_t frames)
{
    (void)user;
    (void)frames;
    s_hook_calls++;
}

/* Regression tests for audio-12, 13, 14, 21, 24, 25, 27, 28. */
static void test_engine_dsp_bugfixes(void)
{
    static engine_t e, e2;
    engine_config_t cfg;
    float l1[64], r1[64], l2[64], r2[64];
    int wt = engine_type_find("wavetable");
    int fm = engine_type_find("fm");
    int drm = engine_type_find("drums2");
    int i, b;

    /* audio-12: decay-only (A=0, D=200ms, S=0) WT & FM pitch env must engage. */
    {
        float max_d_wt = 0.0f, max_d_fm = 0.0f;

        wt_env_reset_all();
        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)wt;
        engine_init(&e, &cfg);
        engine_init(&e2, &cfg);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_A, 0.0f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_D, 0.2f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_S, 0.0f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_R, 0.05f);
        engine_flush_params(&e2);
        engine_note_on(&e, 0, 60, 1.0f);
        engine_note_on(&e2, 0, 60, 1.0f);
        for (b = 0; b < 8; b++) {
            engine_render(&e, l1, r1, 32);
            engine_render(&e2, l2, r2, 32);
            for (i = 0; i < 32; i++) {
                float d = fabsf(l1[i] - l2[i]);
                if (d > max_d_wt) max_d_wt = d;
            }
        }
        check(max_d_wt > 0.02f, "WT decay-only (A=0, D>0, S=0) extension env engages");
        wt_env_reset_all();

        fm_env_reset_all();
        cfg.track_type[0] = (uint8_t)fm;
        engine_init(&e, &cfg);
        engine_init(&e2, &cfg);
        fm_env_set(0, FMENV_GLOBAL_PITCH, FMENV_A, 0.0f);
        fm_env_set(0, FMENV_GLOBAL_PITCH, FMENV_D, 0.2f);
        fm_env_set(0, FMENV_GLOBAL_PITCH, FMENV_S, 0.0f);
        fm_env_set(0, FMENV_GLOBAL_PITCH, FMENV_R, 0.05f);
        engine_flush_params(&e2);
        engine_note_on(&e, 0, 60, 1.0f);
        engine_note_on(&e2, 0, 60, 1.0f);
        for (b = 0; b < 8; b++) {
            engine_render(&e, l1, r1, 32);
            engine_render(&e2, l2, r2, 32);
            for (i = 0; i < 32; i++) {
                float d = fabsf(l1[i] - l2[i]);
                if (d > max_d_fm) max_d_fm = d;
            }
        }
        check(max_d_fm > 0.02f, "FM decay-only (A=0, D>0, S=0) extension env engages");
        fm_env_reset_all();
    }

    /* audio-13: engine_set_type mid-note fades smoothly without reading foreign xc. */
    {
        float rms_wt = 0.0f, rms_fm = 0.0f;

        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)wt;
        engine_init(&e, &cfg);
        engine_note_on(&e, 0, 60, 1.0f);
        for (b = 0; b < 8; b++) engine_render(&e, l1, r1, 32);
        engine_set_type(&e, 0, fm);
        engine_render(&e, l1, r1, 32);
        for (i = 0; i < 32; i++) rms_wt += l1[i] * l1[i];
        check(rms_wt > 1.0e-5f && e.nonfinite == 0,
              "WT->FM engine_set_type fades smoothly (no hard-cut or foreign xc read)");

        engine_init(&e, &cfg);
        engine_set_type(&e, 0, fm);
        engine_note_on(&e, 0, 60, 1.0f);
        for (b = 0; b < 8; b++) engine_render(&e, l1, r1, 32);
        engine_set_type(&e, 0, wt);
        engine_render(&e, l1, r1, 32);
        for (i = 0; i < 32; i++) rms_fm += l1[i] * l1[i];
        check(rms_fm > 1.0e-5f && e.nonfinite == 0,
              "FM->WT engine_set_type fades smoothly (no hard-cut or foreign xc read)");
    }

    /* audio-14: voice_victim uses budget deficit, and failed note_on doesn't leak filt_key_notes. */
    {
        engine_config_defaults(&cfg);
        cfg.max_voices = 8;
        cfg.voice_budget = 4000;
        cfg.track_type[0] = (uint8_t)wt;
        cfg.track_polyphony[0] = 1;
        engine_init(&e, &cfg);
        engine_param(&e, 0, WT_UNISON, 0.0f);
        engine_flush_params(&e);
        check(engine_note_on(&e, 0, 60, 1.0f) == 0, "MONO WT first note succeeds");
        engine_param(&e, 0, WT_UNISON, 0.8f);
        engine_flush_params(&e);
        check(engine_note_on(&e, 0, 64, 1.0f) == 0,
              "MONO WT note succeeds after raising UNISON weight");

        /* max_voices full of light drums with ample budget admits heavy WT note. */
        engine_config_defaults(&cfg);
        cfg.max_voices = 4;
        cfg.voice_budget = 4000;
        cfg.track_type[0] = (uint8_t)drm;
        cfg.track_type[1] = (uint8_t)wt;
        cfg.track_polyphony[0] = 4;
        cfg.track_polyphony[1] = 4;
        engine_init(&e, &cfg);
        for (i = 0; i < 4; i++) engine_note_on(&e, 0, 36 + i, 0.8f);
        check(engine_note_on(&e, 1, 60, 1.0f) == 0,
              "heavy WT note steals light drum when max_voices full and budget ample");

        /* Rejected note must not leak filt_key_notes. */
        e.voice_budget = 10; /* too small for any WT voice */
        check(engine_note_on(&e, 1, 72, 1.0f) == -1, "over-budget note rejected");
        check((e.tracks[1].filt_held[72 >> 5] & (1u << (72 & 31))) == 0u,
              "rejected note does not leak filt_held / filt_key_notes");
    }

    /* audio-21: low FM high-mod & Drums2 FM_PERC max pitch stay finite (no float->int32 overflow). */
    {
        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)fm;
        cfg.track_type[1] = (uint8_t)drm;
        engine_init(&e, &cfg);
        engine_param(&e, 0, 0, 13.0f); /* multi-mod alg 13 */
        engine_param(&e, 0, 5, 1.0f);
        engine_param(&e, 0, 6, 1.0f);
        engine_param(&e, 0, 7, 1.0f);
        engine_param(&e, 0, 8, 1.0f);
        engine_param(&e, 0, 9, 1.0f);  /* max feedback */
        engine_param(&e, 1, 4, 7.0f);  /* FM_PERC */
        engine_param(&e, 1, 0, 900.0f);/* max TUNE */
        engine_param(&e, 1, 1, 48.0f); /* max P_ENV */
        engine_param(&e, 1, 3, 1.0f);  /* max HARM (ratio 8.0) */
        engine_flush_params(&e);
        engine_note_on(&e, 0, 24, 1.0f);
        engine_note_on(&e, 1, 36, 1.0f);
        for (b = 0; b < 8; b++) engine_render(&e, l1, r1, 32);
        check(e.nonfinite == 0, "high-mod FM and max-pitch Drums2 FM_PERC stay finite");
    }

    /* audio-24: WT_LOOP saves v->inc_s so unison sub follows pitch env cleanly. */
    {
        float max_d = 0.0f;

        wt_env_reset_all();
        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)wt;
        engine_init(&e, &cfg);
        engine_init(&e2, &cfg);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_A, 0.05f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_D, 0.2f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_S, 0.5f);
        engine_param(&e, 0, WT_O1_LEVEL, 0.0f);
        engine_param(&e, 0, WT_O2_LEVEL, 0.0f);
        engine_param(&e, 0, WT_SUB_LEVEL, 1.0f);
        engine_param(&e, 0, WT_UNISON, 0.0f);
        engine_param(&e2, 0, WT_O1_LEVEL, 0.0f);
        engine_param(&e2, 0, WT_O2_LEVEL, 0.0f);
        engine_param(&e2, 0, WT_SUB_LEVEL, 1.0f);
        engine_param(&e2, 0, WT_UNISON, 0.4f); /* enters wt_free_fallback */
        engine_flush_params(&e);
        engine_flush_params(&e2);
        engine_note_on(&e, 0, 60, 1.0f);
        engine_note_on(&e2, 0, 60, 1.0f);
        for (b = 0; b < 16; b++) {
            engine_render(&e, l1, r1, 32);
            engine_render(&e2, l2, r2, 32);
            for (i = 0; i < 32; i++) {
                float d = fabsf(l1[i] - l2[i]);
                if (d > max_d) max_d = d;
            }
        }
        check(max_d < 1.0e-3f, "WT_LOOP unison sub matches mono sub under pitch env");
        wt_env_reset_all();
    }

    /* audio-25: FM GLOBAL_AMP attack + OP1 attack produces non-zero block 0. */
    {
        float pk0 = 0.0f;

        fm_env_reset_all();
        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)fm;
        engine_init(&e, &cfg);
        fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_A, 0.005f);
        fm_env_set(0, FMENV_GLOBAL_AMP, FMENV_S, 1.0f);
        engine_param(&e, 0, 10, 0.005f); /* OP1 attack 5 ms */
        engine_flush_params(&e);
        engine_note_on(&e, 0, 60, 1.0f);
        engine_render(&e, l1, r1, 32);
        for (i = 0; i < 32; i++) if (fabsf(l1[i]) > pk0) pk0 = fabsf(l1[i]);
        check(pk0 > 1.0e-4f, "FM GLOBAL_AMP + OP1 attack renders non-zero block 0");
        fm_env_reset_all();
    }

    /* audio-27: engine_mod_clear restores unmodulated WT pitch on sustained voice. */
    {
        int zc_base = 0, zc_mod = 0, zc_clr = 0;
        float last;

        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)wt;
        engine_init(&e, &cfg);
        engine_param(&e, 0, WT_O2_LEVEL, 0.0f);
        engine_param(&e, 0, WT_A_SUSTAIN, 1.0f);
        engine_flush_params(&e);
        engine_note_on(&e, 0, 69, 1.0f); /* 440 Hz */
        for (b = 0; b < 8; b++) engine_render(&e, l1, r1, 32);
        last = 0.0f;
        for (b = 0; b < 32; b++) {
            engine_render(&e, l1, r1, 32);
            for (i = 0; i < 32; i++) { if (last <= 0.0f && l1[i] > 0.0f) zc_base++; last = l1[i]; }
        }
        engine_mod_begin(&e, 0);
        engine_param_mod(&e, 0, WT_O1_TUNE, 12.0f);
        for (b = 0; b < 4; b++) engine_render(&e, l1, r1, 32);
        last = 0.0f;
        for (b = 0; b < 32; b++) {
            engine_render(&e, l1, r1, 32);
            for (i = 0; i < 32; i++) { if (last <= 0.0f && l1[i] > 0.0f) zc_mod++; last = l1[i]; }
        }
        engine_mod_clear(&e, 0);
        for (b = 0; b < 4; b++) engine_render(&e, l1, r1, 32);
        last = 0.0f;
        for (b = 0; b < 32; b++) {
            engine_render(&e, l1, r1, 32);
            for (i = 0; i < 32; i++) { if (last <= 0.0f && l1[i] > 0.0f) zc_clr++; last = l1[i]; }
        }
        check(zc_mod > zc_base + 5 && abs(zc_clr - zc_base) <= 1,
              "engine_mod_clear restores unmodulated pitch on sustained WT voice");
    }

    /* audio-28: idle track gain_dirty clears and block_hook runs while silent. */
    {
        engine_config_defaults(&cfg);
        engine_init(&e, &cfg);
        s_hook_calls = 0;
        engine_set_block_hook(&e, test_silent_hook, NULL);
        engine_set_volume(&e, 3, 0.5f);
        for (b = 0; b < 200; b++) engine_render(&e, l1, r1, 32);
        check(e.gain_dirty[3] == 0, "idle track gain_dirty clears while silent");
        check(s_hook_calls == 200, "block_hook keeps running while silent");
    }
}

/* Regression tests for audio-15 (drums2 fade), audio-22 (HARM), audio-23 (FLAM/CLAP/HUMAN). */
static void test_drums2_bugfixes(void)
{
    static engine_t e, e2;
    engine_config_t cfg;
    float l1[64], r1[64], l2[64], r2[64];
    int drm = engine_type_find("drums2");
    int i, b;

    /* audio-22: Kick (CHAR=0.58) and Tom HARM must be audible alongside body2. */
    {
        float max_d_kick = 0.0f, max_d_tom = 0.0f;

        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)drm;
        engine_init(&e, &cfg);
        engine_init(&e2, &cfg);
        engine_param(&e, 0, DRUM_PARAM_HUMAN, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_CHAR, 0.58f);
        engine_param(&e, 0, DRUM_PARAM_HARM, 0.0f);
        engine_param(&e2, 0, DRUM_PARAM_HUMAN, 0.0f);
        engine_param(&e2, 0, DRUM_PARAM_CHAR, 0.58f);
        engine_param(&e2, 0, DRUM_PARAM_HARM, 1.0f);
        engine_flush_params(&e);
        engine_flush_params(&e2);
        engine_note_on(&e, 0, 36, 1.0f);
        engine_note_on(&e2, 0, 36, 1.0f);
        for (b = 0; b < 32; b++) {
            engine_render(&e, l1, r1, 64);
            engine_render(&e2, l2, r2, 64);
            for (i = 0; i < 64; i++) {
                float d = fabsf(l1[i] - l2[i]);
                if (d > max_d_kick) max_d_kick = d;
            }
        }
        check(max_d_kick > 0.05f, "drums2 Kick HARM is audible when CHAR > 0.01");

        engine_init(&e, &cfg);
        engine_init(&e2, &cfg);
        engine_param(&e, 0, DRUM_PARAM_MODEL, (float)DRUM_MODEL_TOM);
        engine_param(&e, 0, DRUM_PARAM_HUMAN, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_HARM, 0.0f);
        engine_param(&e2, 0, DRUM_PARAM_MODEL, (float)DRUM_MODEL_TOM);
        engine_param(&e2, 0, DRUM_PARAM_HUMAN, 0.0f);
        engine_param(&e2, 0, DRUM_PARAM_HARM, 1.0f);
        engine_flush_params(&e);
        engine_flush_params(&e2);
        engine_note_on(&e, 0, 48, 1.0f);
        engine_note_on(&e2, 0, 48, 1.0f);
        for (b = 0; b < 32; b++) {
            engine_render(&e, l1, r1, 64);
            engine_render(&e2, l2, r2, 64);
            for (i = 0; i < 64; i++) {
                float d = fabsf(l1[i] - l2[i]);
                if (d > max_d_tom) max_d_tom = d;
            }
        }
        check(max_d_tom > 0.05f, "drums2 Tom HARM is audible alongside body2");
    }

    /* audio-23 pt 1: FLAM > 15 ms keeps click transient on ghost strike. */
    {
        float pk1 = 0.0f, pk2 = 0.0f;

        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)drm;
        engine_init(&e, &cfg);
        engine_param(&e, 0, DRUM_PARAM_HUMAN, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_BODY_LVL, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_NOISE_LVL, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_CLICK_LVL, 1.0f);
        engine_param(&e, 0, DRUM_PARAM_FLAM, 0.030f);
        engine_flush_params(&e);
        engine_note_on(&e, 0, 36, 1.0f);
        for (b = 0; b < 70; b++) {
            engine_render(&e, l1, r1, 32);
            for (i = 0; i < 32; i++) {
                float a = fabsf(l1[i]);
                if (b < 20 && a > pk1) pk1 = a;
                if (b >= 38 && a > pk2) pk2 = a;
            }
        }
        check(pk1 > 0.05f && pk2 > 0.02f, "drums2 FLAM=30ms ghost hit retains click transient");
    }

    /* audio-23 pt 2: CLAP final tail respects TIGHT and VEL_DEC. */
    {
        float e_long = 0.0f, e_short = 0.0f;

        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)drm;
        engine_init(&e, &cfg);
        engine_init(&e2, &cfg);
        engine_param(&e, 0, DRUM_PARAM_MODEL, (float)DRUM_MODEL_CLAP);
        engine_param(&e, 0, DRUM_PARAM_HUMAN, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_BODY_LVL, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_CLICK_LVL, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_NOISE_LVL, 1.0f);
        engine_param(&e, 0, DRUM_PARAM_NOISE_DEC, 0.40f);
        engine_param(&e, 0, DRUM_PARAM_TIGHT, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_VEL_DEC, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_VEL_LVL, 0.0f);

        engine_param(&e2, 0, DRUM_PARAM_MODEL, (float)DRUM_MODEL_CLAP);
        engine_param(&e2, 0, DRUM_PARAM_HUMAN, 0.0f);
        engine_param(&e2, 0, DRUM_PARAM_BODY_LVL, 0.0f);
        engine_param(&e2, 0, DRUM_PARAM_CLICK_LVL, 0.0f);
        engine_param(&e2, 0, DRUM_PARAM_NOISE_LVL, 1.0f);
        engine_param(&e2, 0, DRUM_PARAM_NOISE_DEC, 0.40f);
        engine_param(&e2, 0, DRUM_PARAM_TIGHT, 1.0f);
        engine_param(&e2, 0, DRUM_PARAM_VEL_DEC, 1.0f);
        engine_param(&e2, 0, DRUM_PARAM_VEL_LVL, 0.0f);
        engine_flush_params(&e);
        engine_flush_params(&e2);
        engine_note_on(&e, 0, 39, 1.0f);
        engine_note_on(&e2, 0, 39, 0.2f);
        for (b = 0; b < 450; b++) {
            engine_render(&e, l1, r1, 32);
            engine_render(&e2, l2, r2, 32);
            if (b >= 250) {
                for (i = 0; i < 32; i++) {
                    e_long += l1[i] * l1[i];
                    e_short += l2[i] * l2[i];
                }
            }
        }
        check(e_long > 0.1f && e_short < e_long * 0.05f,
              "drums2 CLAP tail decay scales with TIGHT and VEL_DEC");
    }

    /* audio-23 pt 3: HUMAN delay preserves initial transient peak. */
    {
        float pk_ref = 0.0f, pk_min_human = 1e9f;

        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)drm;
        engine_init(&e, &cfg);
        engine_param(&e, 0, DRUM_PARAM_HUMAN, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_BODY_DEC, 0.025f);
        engine_param(&e, 0, DRUM_PARAM_CLICK_LVL, 0.8f);
        engine_flush_params(&e);
        engine_note_on(&e, 0, 36, 1.0f);
        for (b = 0; b < 12; b++) {
            engine_render(&e, l1, r1, 32);
            for (i = 0; i < 32; i++) if (fabsf(l1[i]) > pk_ref) pk_ref = fabsf(l1[i]);
        }

        engine_init(&e2, &cfg);
        engine_param(&e2, 0, DRUM_PARAM_HUMAN, 1.0f);
        engine_param(&e2, 0, DRUM_PARAM_BODY_DEC, 0.025f);
        engine_param(&e2, 0, DRUM_PARAM_CLICK_LVL, 0.8f);
        engine_flush_params(&e2);
        for (int n = 0; n < 8; n++) {
            float pk = 0.0f;
            engine_note_on(&e2, 0, 36, 1.0f);
            for (b = 0; b < 24; b++) {
                engine_render(&e2, l2, r2, 32);
                for (i = 0; i < 32; i++) if (fabsf(l2[i]) > pk) pk = fabsf(l2[i]);
            }
            if (pk < pk_min_human) pk_min_human = pk;
        }
        check(pk_ref > 0.1f && pk_min_human > pk_ref * 0.55f,
              "drums2 HUMAN delay preserves transient peak");
    }

    /* audio-15: retrigger on 64-frame block fades smoothly instead of hard-zeroing. */
    {
        float last_s = 0.0f, jump = 0.0f, fade_pk = 0.0f;

        engine_config_defaults(&cfg);
        cfg.track_type[0] = (uint8_t)drm;
        engine_init(&e, &cfg);
        engine_param(&e, 0, DRUM_PARAM_HUMAN, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_ATK, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_CLICK_LVL, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_NOISE_LVL, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_DRIVE, 0.0f);
        engine_param(&e, 0, DRUM_PARAM_VEL_LVL, 1.0f);
        engine_flush_params(&e);
        engine_note_on(&e, 0, 36, 1.0f);
        for (b = 0; b < 3; b++) engine_render(&e, l1, r1, 64);
        last_s = l1[63];
        /* Retrigger quietly so the fading old voice dominates sample 0..31. */
        engine_note_on(&e, 0, 36, 0.01f);
        engine_render(&e, l1, r1, 64);
        jump = fabsf(l1[0] - last_s);
        for (i = 0; i < 32; i++) if (fabsf(l1[i]) > fade_pk) fade_pk = fabsf(l1[i]);
        check(fabsf(last_s) > 0.05f && fade_pk > 0.05f && jump < 0.08f,
              "drums2 64-frame retrigger renders smooth fade without hard cut");
        check(engine_active_voices(&e) == 1,
              "drums2 faded voice is reaped after fade block");
    }
}

static int g_bus_tail_calls;
static float g_bus_tail_max_in;

static void bus_tail_cb(void *user, int track, const float *bus,
                        float *left, float *right, uint32_t frames,
                        float gl, float gr, float dl, float dr)
{
    (void)track; (void)gl; (void)gr; (void)dl; (void)dr;
    engine_t *ep = user;
    uint32_t k;

    g_bus_tail_calls++;
    for (k = 0; k < frames; k++) {
        float a = fabsf(bus[k]);
        if (a > g_bus_tail_max_in) g_bus_tail_max_in = a;
        left[k] += 0.25f;
        right[k] += 0.25f;
    }
    if (g_bus_tail_calls >= 3)
        engine_set_bus_tail(ep, track, 0);
}

/* fx-3: engine_set_bus_tail keeps bus_mix running on a zeroed bus with no
 * active voices, then sleeps cleanly once cleared. */
static void test_bus_tail(void)
{
    static engine_t e;
    engine_config_t cfg;
    float l[32], r[32];

    engine_config_defaults(&cfg);
    engine_init(&e, &cfg);
    engine_flush_params(&e);
    engine_set_bus_mix(&e, bus_tail_cb, &e);
    g_bus_tail_calls = 0;
    g_bus_tail_max_in = 0.0f;

    engine_set_bus_tail(&e, 0, 1);
    for (int b = 0; b < 6; b++)
        engine_render_raw(&e, l, r, 32);

    check(g_bus_tail_calls == 3,
          "engine_set_bus_tail keeps bus_mix alive until cleared then sleeps");
    check(g_bus_tail_max_in == 0.0f,
          "bus_tail-only pass feeds a zeroed track bus");
    check(l[0] == 0.0f && r[0] == 0.0f,
          "slept track after bus_tail clear outputs silence");
}

/* race-14 pt 2: engine_flush_track_params flushes only the target track. */
static void test_flush_track_params_single(void)
{
    static engine_t e;
    engine_config_t cfg;
    float old_vol0, old_vol1;

    engine_config_defaults(&cfg);
    engine_init(&e, &cfg);
    engine_flush_params(&e);
    old_vol0 = e.tracks[0].volume;
    old_vol1 = e.tracks[1].volume;
    engine_set_volume(&e, 0, 0.25f);
    engine_set_volume(&e, 1, 0.35f);
    engine_flush_track_params(&e, 0);
    check(fabsf(e.tracks[0].volume - 0.25f) < 1e-6f &&
          e.params_dirty[0] == 0,
          "engine_flush_track_params snaps target track 0");
    check(fabsf(e.tracks[1].volume - old_vol1) < 1e-6f &&
          old_vol0 != 0.25f,
          "engine_flush_track_params leaves track 1 un-flushed");
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--update-golden") == 0) {
        update_golden = 1;
    }

    test_api();
    test_comb_reset_skips_clean_line();
    test_bus_tail();
    test_flush_track_params_single();
    test_master_gain_snap();
    test_sample_bugfixes();
    test_engine_dsp_bugfixes();
    test_drums2_bugfixes();
    test_golden();
    test_finite();
    test_determinism();
    test_render_writes();
    test_stealing();
    test_chord_stealing();
    test_track_caps();
    test_param_ranges();
    test_engine_ui_getters();
    test_type_switch();
    test_fm_spectrum();
    test_fm_algorithms();
    test_fm_env_blob();
    test_fm_env_edit_applies();
    test_fm_env_global_seed();
    test_fm_done_global_release();
    test_wt_env_edit_applies();
    test_env_shape_edit_rebuilds();
    test_wt_env_blob();
    test_wt_env_sound();
    test_wt_pitch_smooth();
    test_note_cents();
    test_voice_retarget();
    test_drum_notes();
    test_drum_has_no_pan();
    test_drum_randomizer();
    test_all_notes_off();
    test_block_sizes();
    test_modes();
    test_budget();
    test_trim_budget();
    test_combined_32();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
