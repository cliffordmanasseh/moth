/* tests/tools/render_e7_demos.c - Render Shatter v2 audio demos */

#include "fx/fx_shatter.h"
#include "host/wav.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR 44100u
#define PI 3.14159265358979323846f

static uint32_t g_rng = 0x12345678u;

static float demo_rand(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return (float)(g_rng >> 8) * (1.0f / 16777216.0f);
}

static void save_normalized(const char *path, float *l, float *r, uint32_t frames)
{
    double sum = 0.0;
    float peak = 0.0f;
    for (uint32_t i = 0; i < frames; i++) {
        sum += (double)l[i] * (double)l[i] + (double)r[i] * (double)r[i];
        float al = fabsf(l[i]);
        float ar = fabsf(r[i]);
        if (al > peak) peak = al;
        if (ar > peak) peak = ar;
    }
    float rms = sqrtf((float)sum / (2.0f * (float)frames));
    float target_rms = 0.12589f; /* -18 dBFS */
    float gain = (rms > 1e-9f) ? (target_rms / rms) : 1.0f;
    if (peak * gain > 0.90f) {
        gain = 0.90f / peak;
    }
    for (uint32_t i = 0; i < frames; i++) {
        l[i] *= gain;
        r[i] *= gain;
    }

    wav_writer_t w;
    if (wav_open(&w, path, SR) != 0) {
        fprintf(stderr, "Failed to open %s\n", path);
        return;
    }
    wav_write(&w, l, r, frames);
    wav_close(&w);

    double sum2 = 0.0;
    float peak2 = 0.0f;
    for (uint32_t i = 0; i < frames; i++) {
        sum2 += (double)l[i] * (double)l[i] + (double)r[i] * (double)r[i];
        float al = fabsf(l[i]);
        float ar = fabsf(r[i]);
        if (al > peak2) peak2 = al;
        if (ar > peak2) peak2 = ar;
    }
    float rms2 = sqrtf((float)sum2 / (2.0f * (float)frames));
    printf("Wrote %-44s RMS=%5.1f dBFS  peak=%5.1f dBFS\n",
           path,
           (double)(20.0f * log10f(rms2 + 1e-12f)),
           (double)(20.0f * log10f(peak2 + 1e-12f)));
}

static void gen_drum_loop(float *l, float *r, uint32_t frames)
{
    memset(l, 0, frames * sizeof(float));
    memset(r, 0, frames * sizeof(float));
    uint32_t step = SR / 4u; /* 120 BPM 8th notes */
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t pos = i % step;
        uint32_t idx = i / step;
        float t = (float)pos / (float)SR;
        float s = 0.0f;
        if ((idx % 4u) == 0u) {
            /* Kick */
            float f = 52.0f + 120.0f * expf(-t * 35.0f);
            s = 0.7f * expf(-t * 14.0f) * sinf(2.0f * PI * f * t);
        } else if ((idx % 4u) == 2u) {
            /* Snare */
            float n = (demo_rand() * 2.0f - 1.0f);
            s = 0.5f * expf(-t * 22.0f) * (0.45f * sinf(2.0f * PI * 190.0f * t) + 0.55f * n);
        } else {
            /* Hat */
            float n = (demo_rand() * 2.0f - 1.0f);
            s = 0.25f * expf(-t * 50.0f) * n;
        }
        l[i] = s;
        r[i] = s;
    }
}

static void gen_pluck_arp(float *l, float *r, uint32_t frames)
{
    static const uint8_t notes[8] = { 48, 55, 60, 63, 67, 63, 60, 55 };
    memset(l, 0, frames * sizeof(float));
    memset(r, 0, frames * sizeof(float));
    uint32_t step = (uint32_t)(0.375f * (float)SR);
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t pos = i % step;
        uint32_t idx = (i / step) % 8u;
        float t = (float)pos / (float)SR;
        float f = 440.0f * powf(2.0f, ((float)notes[idx] - 69.0f) / 12.0f);
        float s = 0.5f * expf(-t * 8.0f) * (sinf(2.0f * PI * f * t) + 0.35f * sinf(4.0f * PI * f * t));
        l[i] = s;
        r[i] = s;
    }
}

static void render_glint_reference(void)
{
    uint32_t frames = 12u * SR;
    float *in_l = (float *)calloc(frames, sizeof(float));
    float *in_r = (float *)calloc(frames, sizeof(float));
    float *out_l = (float *)calloc(frames, sizeof(float));
    float *out_r = (float *)calloc(frames, sizeof(float));

    fx_shatter_t fx;
    fx_shatter_init(&fx, (float)SR, 0x71A75321u);
    fx_shatter_set_preset(&fx, FX_SHATTER_PRESET_GLINT, 1);
    fx_shatter_process(&fx, in_l, in_r, out_l, out_r, frames);

    save_normalized("build/reports/e7/glint_reference_match.wav", out_l, out_r, frames);
    free(in_l); free(in_r); free(out_l); free(out_r);
}

static void render_drums_suite(void)
{
    uint32_t seg = 2u * SR;
    uint32_t frames = 4u * seg;
    float *in_l = (float *)calloc(frames, sizeof(float));
    float *in_r = (float *)calloc(frames, sizeof(float));
    float *out_l = (float *)calloc(frames, sizeof(float));
    float *out_r = (float *)calloc(frames, sizeof(float));

    gen_drum_loop(in_l, in_r, frames);
    /* Segment 0: dry */
    memcpy(out_l, in_l, seg * sizeof(float));
    memcpy(out_r, in_r, seg * sizeof(float));

    fx_shatter_t fx;
    static const fx_shatter_preset_t presets[3] = {
        FX_SHATTER_PRESET_SHATTERED_DRUMS,
        FX_SHATTER_PRESET_CRYSTAL_HIT,
        FX_SHATTER_PRESET_DEBRIS
    };
    for (int k = 0; k < 3; k++) {
        fx_shatter_init(&fx, (float)SR, 0x100u + (uint32_t)k);
        fx_shatter_set_preset(&fx, presets[k], 0);
        fx.params.mix = 0.65f;
        fx_shatter_process(&fx, &in_l[(uint32_t)(k + 1) * seg], &in_r[(uint32_t)(k + 1) * seg],
                           &out_l[(uint32_t)(k + 1) * seg], &out_r[(uint32_t)(k + 1) * seg], seg);
    }

    save_normalized("build/reports/e7/shattered_drums_suite.wav", out_l, out_r, frames);
    free(in_l); free(in_r); free(out_l); free(out_r);
}

static void render_materials_hit(void)
{
    uint32_t seg = (uint32_t)(1.5f * (float)SR);
    uint32_t frames = 5u * seg;
    float *in_l = (float *)calloc(frames, sizeof(float));
    float *in_r = (float *)calloc(frames, sizeof(float));
    float *out_l = (float *)calloc(frames, sizeof(float));
    float *out_r = (float *)calloc(frames, sizeof(float));

    for (int m = 0; m < FX_SHATTER_MAT_COUNT; m++) {
        fx_shatter_t fx;
        fx_shatter_init(&fx, (float)SR, 0x2000u + (uint32_t)m);
        fx.params.material = (fx_shatter_material_t)m;
        fx.params.mix = 1.0f;
        fx.params.shatter = 0.65f;
        fx.params.glint = 0.90f;
        fx.params.bounce = 0.50f;
        fx.params.scatter = 0.70f;
        fx.params.oct_min = (m == FX_SHATTER_MAT_GLASS) ? 7u : 5u;
        fx.params.oct_max = (m == FX_SHATTER_MAT_GLASS) ? 9u : 7u;
        fx_shatter_trigger(&fx, 1.0f, 0u);
        fx_shatter_process(&fx, &in_l[(uint32_t)m * seg], &in_r[(uint32_t)m * seg],
                           &out_l[(uint32_t)m * seg], &out_r[(uint32_t)m * seg], seg);
    }

    save_normalized("build/reports/e7/materials_hit.wav", out_l, out_r, frames);
    free(in_l); free(in_r); free(out_l); free(out_r);
}

static void render_marimba_scatter(void)
{
    uint32_t frames = 6u * SR;
    float *in_l = (float *)calloc(frames, sizeof(float));
    float *in_r = (float *)calloc(frames, sizeof(float));
    float *out_l = (float *)calloc(frames, sizeof(float));
    float *out_r = (float *)calloc(frames, sizeof(float));

    gen_pluck_arp(in_l, in_r, frames);
    fx_shatter_t fx;
    fx_shatter_init(&fx, (float)SR, 0x33445566u);
    fx_shatter_set_preset(&fx, FX_SHATTER_PRESET_MARIMBA_SCATTER, 0);
    fx.params.mix = 0.70f;
    fx_shatter_process(&fx, in_l, in_r, out_l, out_r, frames);

    save_normalized("build/reports/e7/marimba_scatter_pluck.wav", out_l, out_r, frames);
    free(in_l); free(in_r); free(out_l); free(out_r);
}

static void render_texture(const char *path, fx_shatter_preset_t preset, uint32_t seed)
{
    uint32_t frames = 6u * SR;
    float *in_l = (float *)calloc(frames, sizeof(float));
    float *in_r = (float *)calloc(frames, sizeof(float));
    float *out_l = (float *)calloc(frames, sizeof(float));
    float *out_r = (float *)calloc(frames, sizeof(float));

    fx_shatter_t fx;
    fx_shatter_init(&fx, (float)SR, seed);
    fx_shatter_set_preset(&fx, preset, 1);
    fx_shatter_process(&fx, in_l, in_r, out_l, out_r, frames);

    save_normalized(path, out_l, out_r, frames);
    free(in_l); free(in_r); free(out_l); free(out_r);
}

int main(void)
{
    render_glint_reference();
    render_drums_suite();
    render_materials_hit();
    render_marimba_scatter();
    render_texture("build/reports/e7/wind_chimes_texture.wav", FX_SHATTER_PRESET_WIND_CHIMES, 0x55667788u);
    render_texture("build/reports/e7/rockfall_texture.wav", FX_SHATTER_PRESET_ROCKFALL, 0x99AABBCCu);
    return 0;
}
