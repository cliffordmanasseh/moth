#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

#include "fx/fx_liquid.h"
#include "host/wav.h"

#define DEMO_SR 44100u

static void normalize_dbfs(float *l, float *r, uint32_t n, float target_rms_db)
{
    double sum_sq = 0.0;
    float max_pk = 0.0f;
    for (uint32_t i = 0; i < n; i++) {
        sum_sq += (double)l[i] * (double)l[i] + (double)r[i] * (double)r[i];
        float al = fabsf(l[i]);
        float ar = fabsf(r[i]);
        if (al > max_pk) max_pk = al;
        if (ar > max_pk) max_pk = ar;
    }
    float rms = (float)sqrt(sum_sq / (double)(n * 2u));
    if (rms < 1e-9f) return;
    float target_rms = powf(10.0f, target_rms_db / 20.0f);
    float gain = target_rms / rms;
    float max_allowed = powf(10.0f, -1.0f / 20.0f);
    if (max_pk * gain > max_allowed) {
        gain = max_allowed / max_pk;
    }
    for (uint32_t i = 0; i < n; i++) {
        l[i] *= gain;
        r[i] *= gain;
    }
}

static void save_stereo_wav(const char *path, float *l, float *r, uint32_t n)
{
    normalize_dbfs(l, r, n, -16.0f);
    double sum_sq = 0.0;
    float pk = 0.0f;
    for (uint32_t i = 0; i < n; i++) {
        sum_sq += (double)l[i] * (double)l[i] + (double)r[i] * (double)r[i];
        float al = fabsf(l[i]);
        float ar = fabsf(r[i]);
        if (al > pk) pk = al;
        if (ar > pk) pk = ar;
    }
    wav_writer_t w;
    if (wav_open(&w, path, DEMO_SR) != 0) exit(1);
    wav_write(&w, l, r, n);
    wav_close(&w);
    float rms_db = 20.0f * log10f((float)sqrt(sum_sq / (double)(n * 2u)) + 1e-12f);
    float pk_db = 20.0f * log10f(pk + 1e-12f);
    printf("wrote %-36s  rms=%6.2f dBFS  peak=%6.2f dBFS\n",
           path, (double)rms_db, (double)pk_db);
}

int main(void)
{
    const uint32_t n4 = DEMO_SR * 4u;
    const uint32_t n6 = DEMO_SR * 6u;
    float *in_l = (float *)calloc(n6, sizeof(float));
    float *in_r = (float *)calloc(n6, sizeof(float));
    float *out_l = (float *)calloc(n6, sizeof(float));
    float *out_r = (float *)calloc(n6, sizeof(float));
    if (!in_l || !in_r || !out_l || !out_r) return 1;

    /* 1. brook.wav (noise source) */
    {
        fx_liquid_t fx;
        fx_liquid_init(&fx, (float)DEMO_SR, 0xB0010001u);
        fx_liquid_set_preset(&fx, FX_LIQ_BROOK, 1);
        fx_liquid_process(&fx, in_l, in_r, out_l, out_r, n4);
        save_stereo_wav("build/reports/e6/brook.wav", out_l, out_r, n4);
    }

    /* 2. rain_on_glass.wav (noise source) */
    {
        fx_liquid_t fx;
        fx_liquid_init(&fx, (float)DEMO_SR, 0xB0020002u);
        fx_liquid_set_preset(&fx, FX_LIQ_RAIN_ON_GLASS, 1);
        fx_liquid_process(&fx, in_l, in_r, out_l, out_r, n4);
        save_stereo_wav("build/reports/e6/rain_on_glass.wav", out_l, out_r, n4);
    }

    /* 3. bubbling_drums.wav (2s dry drum loop, then 4s through bubbling_drums) */
    {
        uint32_t step = DEMO_SR / 4u; /* 120 BPM 16th-ish hit */
        uint32_t rng = 0x55AA1234u;
        for (uint32_t i = 0; i < n6; i++) {
            uint32_t idx = i / step;
            float t = (float)(i % step) / (float)DEMO_SR;
            float s = 0.0f;
            if ((idx % 4u) == 0u) {
                /* Kick */
                float f = 55.0f + 130.0f * expf(-t * 45.0f);
                s = sinf(2.0f * 3.14159265f * f * t) * expf(-t * 14.0f) * 0.8f;
            } else if ((idx % 4u) == 2u) {
                /* Snare */
                rng = rng * 1664525u + 1013904223u;
                float n = ((float)(int32_t)rng / 2147483648.0f);
                s = (sinf(2.0f * 3.14159265f * 185.0f * t) * 0.4f + n * 0.5f) * expf(-t * 22.0f);
            } else {
                /* Hat */
                rng = rng * 1664525u + 1013904223u;
                float n = ((float)(int32_t)rng / 2147483648.0f);
                s = n * 0.3f * expf(-t * 45.0f);
            }
            in_l[i] = s;
            in_r[i] = s;
        }
        uint32_t split = DEMO_SR * 2u;
        memcpy(out_l, in_l, split * sizeof(float));
        memcpy(out_r, in_r, split * sizeof(float));

        fx_liquid_t fx;
        fx_liquid_init(&fx, (float)DEMO_SR, 0xB0030003u);
        fx_liquid_set_preset(&fx, FX_LIQ_BUBBLING_DRUMS, 0);
        fx.params.mix = 0.55f;
        fx_liquid_process(&fx, &in_l[split], &in_r[split], &out_l[split], &out_r[split], n6 - split);
        save_stereo_wav("build/reports/e6/bubbling_drums.wav", out_l, out_r, n6);
    }

    /* 4. pitched_pond.wav (pad through pitched_pond, octave lock) */
    {
        for (uint32_t i = 0; i < n4; i++) {
            float t = (float)i / (float)DEMO_SR;
            float env = (t < 0.2f) ? (t / 0.2f) : (t > 3.5f ? (4.0f - t) / 0.5f : 1.0f);
            float pad = (sinf(2.0f * 3.14159265f * 261.63f * t) * 0.45f +
                         sinf(2.0f * 3.14159265f * 392.00f * t) * 0.30f +
                         sinf(2.0f * 3.14159265f * 523.25f * t) * 0.25f) * env * 0.5f;
            in_l[i] = pad;
            in_r[i] = pad;
        }
        fx_liquid_t fx;
        fx_liquid_init(&fx, (float)DEMO_SR, 0xB0040004u);
        fx_liquid_set_preset(&fx, FX_LIQ_PITCHED_POND, 0);
        fx.params.mix = 0.5f;
        fx_liquid_process(&fx, in_l, in_r, out_l, out_r, n4);
        save_stereo_wav("build/reports/e6/pitched_pond.wav", out_l, out_r, n4);
    }

    /* 6 & 7. dissolve_droplets.wav and dissolve_scale_rain.wav (synth/vocal-like line) */
    {
        for (uint32_t i = 0; i < n4; i++) {
            float t = (float)i / (float)DEMO_SR;
            float note_f = (t < 1.0f) ? 261.63f : (t < 2.0f) ? 329.63f : (t < 3.0f) ? 392.00f : 523.25f;
            float local_t = fmodf(t, 1.0f);
            float env = (local_t < 0.03f) ? (local_t / 0.03f) : expf(-(local_t - 0.03f) * 3.5f);
            float vib = 1.0f + 0.006f * sinf(2.0f * 3.14159265f * 5.5f * t);
            float s = (sinf(2.0f * 3.14159265f * note_f * vib * t) * 0.55f +
                       sinf(2.0f * 3.14159265f * note_f * 2.0f * vib * t) * 0.25f +
                       sinf(2.0f * 3.14159265f * note_f * 3.0f * vib * t) * 0.12f) * env * 0.6f;
            in_l[i] = s;
            in_r[i] = s;
        }
        fx_liquid_t fx;
        fx_liquid_init(&fx, (float)DEMO_SR, 0xD1010001u);
        fx_liquid_set_preset(&fx, FX_LIQ_DISS_DROPLETS, 0);
        fx.params.mix = 0.55f;
        fx_liquid_process(&fx, in_l, in_r, out_l, out_r, n4);
        save_stereo_wav("build/reports/e6/dissolve_droplets.wav", out_l, out_r, n4);

        fx_liquid_init(&fx, (float)DEMO_SR, 0xD1020002u);
        fx_liquid_set_preset(&fx, FX_LIQ_DISS_SCALE_RAIN, 0);
        fx.params.mix = 0.60f;
        fx_liquid_process(&fx, in_l, in_r, out_l, out_r, n4);
        save_stereo_wav("build/reports/e6/dissolve_scale_rain.wav", out_l, out_r, n4);
    }

    free(in_l);
    free(in_r);
    free(out_l);
    free(out_r);
    return 0;
}
