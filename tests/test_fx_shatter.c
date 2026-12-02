/* tests/test_fx_shatter.c - Shatter v2 unit tests */

#include "fx/fx_shatter.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR 44100.0f
#define PI 3.14159265358979323846f

static int g_pass = 0;
static int g_fail = 0;

static void check(int cond, const char *name)
{
    if (cond) {
        g_pass++;
    } else {
        g_fail++;
        fprintf(stderr, "FAIL: %s\n", name);
    }
}

static float rms_db(const float *buf, uint32_t n)
{
    double sum = 0.0;
    for (uint32_t i = 0; i < n; i++) {
        sum += (double)buf[i] * (double)buf[i];
    }
    float r = sqrtf((float)(sum / (double)n));
    if (r < 1e-12f) return -240.0f;
    return 20.0f * log10f(r);
}

static void test_mix0_and_shatter0_dry(void)
{
    fx_shatter_t fx;
    fx_shatter_init(&fx, SR, 0x11223344u);

    float in_l[256], in_r[256], out_l[256], out_r[256];
    for (int i = 0; i < 256; i++) {
        in_l[i] = 0.4f * sinf(2.0f * PI * 440.0f * (float)i / SR);
        in_r[i] = 0.4f * cosf(2.0f * PI * 330.0f * (float)i / SR);
    }

    fx.params.mix = 0.0f;
    fx_shatter_process(&fx, in_l, in_r, out_l, out_r, 256u);
    check(memcmp(in_l, out_l, sizeof(in_l)) == 0
       && memcmp(in_r, out_r, sizeof(in_r)) == 0,
          "mix=0 is bit-exact dry");

    fx_shatter_init(&fx, SR, 0x11223344u);
    fx.params.mix = 1.0f;
    fx.params.shatter = 0.0f;
    fx.params.rate = 5.0f;
    fx_shatter_process(&fx, in_l, in_r, out_l, out_r, 256u);
    check(memcmp(in_l, out_l, sizeof(in_l)) == 0
       && memcmp(in_r, out_r, sizeof(in_r)) == 0,
          "shatter=0 is bit-exact dry (no silent wet, no wash)");
}

static void test_no_wash_after_hit(void)
{
    fx_shatter_t fx;
    fx_shatter_init(&fx, SR, 0xCAFEBABEu);
    fx_shatter_set_preset(&fx, FX_SHATTER_PRESET_SHATTERED_DRUMS, 1);
    fx.params.rate = 0.0f;

    /* 50 ms drum hit + 5 s silence */
    uint32_t hit_n = 2205u;
    uint32_t sil_n = (uint32_t)(5.0f * SR);
    uint32_t total = hit_n + sil_n;
    float *in_l = (float *)calloc(total, sizeof(float));
    float *in_r = (float *)calloc(total, sizeof(float));
    float *out_l = (float *)calloc(total, sizeof(float));
    float *out_r = (float *)calloc(total, sizeof(float));

    for (uint32_t i = 0; i < hit_n; i++) {
        float env = expf(-(float)i / (0.010f * SR));
        float s = env * sinf(2.0f * PI * 180.0f * (float)i / SR);
        in_l[i] = s;
        in_r[i] = s;
    }

    fx_shatter_process(&fx, in_l, in_r, out_l, out_r, total);
    float tail_l = rms_db(&out_l[total - 44100u], 44100u);
    float tail_r = rms_db(&out_r[total - 44100u], 44100u);
    check(tail_l < -90.0f && tail_r < -90.0f, "no wash: last 1s of 5s silence < -90 dB");

    free(in_l); free(in_r); free(out_l); free(out_r);
}

static void test_single_hit_decay_per_material(void)
{
    static const float max_t60[FX_SHATTER_MAT_COUNT] = {
        0.080f, /* GLASS ~60ms */
        0.220f, /* CERAMIC ~150ms */
        0.420f, /* METAL ~300ms */
        0.090f, /* WOOD ~60ms */
        0.045f  /* ROCK ~22ms */
    };

    for (int m = 0; m < FX_SHATTER_MAT_COUNT; m++) {
        fx_shatter_t fx;
        fx_shatter_init(&fx, SR, 0x1000u + (uint32_t)m);
        fx.params.material = (fx_shatter_material_t)m;
        fx.params.mix = 1.0f;
        fx.params.shatter = 0.01f; /* 1 shard */
        fx.params.glint = 1.0f;
        fx.params.bounce = 0.0f;
        fx.params.rate = 0.0f;
        fx.params.length = 1.0f;

        uint32_t wait_n = (uint32_t)(max_t60[m] * 2.0f * SR);
        uint32_t meas_n = 4410u;
        uint32_t total = wait_n + meas_n;
        float *in_l = (float *)calloc(total, sizeof(float));
        float *in_r = (float *)calloc(total, sizeof(float));
        float *out_l = (float *)calloc(total, sizeof(float));
        float *out_r = (float *)calloc(total, sizeof(float));

        fx_shatter_trigger(&fx, 1.0f, 69u);
        fx_shatter_process(&fx, in_l, in_r, out_l, out_r, total);

        float db = fmaxf(rms_db(&out_l[wait_n], meas_n), rms_db(&out_r[wait_n], meas_n));
        char msg[96];
        snprintf(msg, sizeof(msg), "material %d returns to < -90 dB (got %.1f dB)", m, (double)db);
        check(db < -90.0f, msg);

        free(in_l); free(in_r); free(out_l); free(out_r);
    }
}

static void test_glint1_glass_timbre(void)
{
    fx_shatter_t fx;
    fx_shatter_init(&fx, SR, 0x42424242u);
    fx.params.material = FX_SHATTER_MAT_GLASS;
    fx.params.mix = 1.0f;
    fx.params.shatter = 0.01f; /* 1 shard */
    fx.params.glint = 1.0f;
    fx.params.bounce = 0.0f;
    fx.params.rate = 0.0f;
    fx.params.scatter = 0.0f;
    fx.params.oct_min = 8u;
    fx.params.oct_max = 8u;

    uint32_t N = 4096u;
    float in_l[4096] = {0}, in_r[4096] = {0};
    float out_l[4096] = {0}, out_r[4096] = {0};

    fx_shatter_trigger(&fx, 1.0f, 69u); /* A8 = 7040 Hz */
    fx_shatter_process(&fx, in_l, in_r, out_l, out_r, N);

    /* Measure 1 ms smoothed envelope (like E7_1_ping_analysis.py) */
    float env[4096];
    uint32_t win = 44u;
    float max_e = 0.0f;
    uint32_t max_idx = 0u;
    for (uint32_t i = 0; i < N; i++) {
        float s = 0.0f;
        uint32_t j0 = (i > win / 2u) ? (i - win / 2u) : 0u;
        uint32_t j1 = (i + win / 2u < N) ? (i + win / 2u) : N;
        for (uint32_t j = j0; j < j1; j++) {
            float m = 0.5f * (fabsf(out_l[j]) + fabsf(out_r[j]));
            s += m;
        }
        env[i] = s / (float)(j1 - j0);
        if (env[i] > max_e) {
            max_e = env[i];
            max_idx = i;
        }
    }

    uint32_t i10 = max_idx, i90 = 0u;
    while (i10 > 0u && env[i10] > 0.1f * max_e) i10--;
    i90 = i10;
    while (i90 < max_idx && env[i90] < 0.9f * max_e) i90++;
    float rise_ms = (float)(i90 - i10) * 1000.0f / SR;

    uint32_t id = max_idx;
    while (id < N - 1u && env[id] > 0.1f * max_e) id++;
    float dec_ms = (float)(id - max_idx) * 1000.0f / SR;

    check(rise_ms <= 2.0f, "glint=1 glass 10-90% attack <= 2 ms");
    check(dec_ms >= 14.0f && dec_ms <= 26.0f, "glint=1 glass -20dB decay ~20 ms [14..26 ms]");

    /* DFT check: single dominant peak >= 20 dB above other peaks (> 12 bins away) */
    float mag[512];
    float pk_val = 0.0f;
    int pk_bin = 0;
    for (int k = 1; k < 512; k++) {
        float re = 0.0f, im = 0.0f;
        for (uint32_t n = 0; n < 1024u; n++) {
            float s = 0.5f * (out_l[n] + out_r[n]);
            float ang = 2.0f * PI * (float)k * (float)n / 1024.0f;
            re += s * cosf(ang);
            im -= s * sinf(ang);
        }
        mag[k] = sqrtf(re * re + im * im);
        if (mag[k] > pk_val) {
            pk_val = mag[k];
            pk_bin = k;
        }
    }
    float second_val = 0.0f;
    for (int k = 1; k < 512; k++) {
        if (abs(k - pk_bin) > 8 && mag[k] > second_val) {
            second_val = mag[k];
        }
    }
    float peak_margin_db = 20.0f * log10f((pk_val + 1e-12f) / (second_val + 1e-12f));
    check(peak_margin_db >= 20.0f, "glint=1 glass single dominant peak >= 20 dB above others");
}

static void test_scale_lock_cents(void)
{
    static const uint8_t min_pent[5] = { 0, 3, 5, 7, 10 };
    for (int i = 0; i <= 20; i++) {
        float u = (float)i / 20.0f;
        float f = fx_shatter_snap_hz(FX_SHATTER_SCALE_MINOR_PENT, 60u, 7u, 9u, u);
        float midi = 69.0f + 12.0f * log2f(f / 440.0f);
        int m_round = (int)(midi + 0.5f);
        float cents = fabsf(midi - (float)m_round) * 100.0f;
        int pc = m_round % 12;
        int in_scale = 0;
        for (int k = 0; k < 5; k++) {
            if (pc == min_pent[k]) in_scale = 1;
        }
        check(cents <= 1.0f && in_scale, "scale-locked pitch within +/-1 cent of minor pentatonic");
    }
}

static void test_bounce_physics(void)
{
    fx_shatter_t fx;
    fx_shatter_init(&fx, SR, 0x99887766u);
    fx.params.material = FX_SHATTER_MAT_GLASS;
    fx.params.mix = 1.0f;
    fx.params.shatter = 0.01f; /* 1 shard */
    fx.params.glint = 1.0f;
    fx.params.bounce = 0.60f;
    fx.params.scatter = 0.0f; /* zero jitter for exact timing check */
    fx.params.rate = 0.0f;

    fx_shatter_trigger(&fx, 1.0f, 69u);
    /* Force known dt0 = 80 ms for exact geometric verification */
    float e_rest = 0.30f + 0.60f * 0.55f; /* 0.63 */
    fx.shards[0].bounce_dt_ms = 80.0f;
    fx.shards[0].bounce_timer = (uint32_t)(80.0f * 0.001f * SR);

    uint32_t total = (uint32_t)(0.5f * SR);
    float *in_l = (float *)calloc(total, sizeof(float));
    float *in_r = (float *)calloc(total, sizeof(float));
    float *out_l = (float *)calloc(total, sizeof(float));
    float *out_r = (float *)calloc(total, sizeof(float));

    fx_shatter_process(&fx, in_l, in_r, out_l, out_r, total);

    /* Check peak around t=0 and t=80ms: energy ratio should be ~e_rest^2 */
    float p0 = 0.0f, p1 = 0.0f;
    for (uint32_t i = 0; i < 200u; i++) {
        float v = fabsf(out_l[i]) + fabsf(out_r[i]);
        if (v > p0) p0 = v;
    }
    uint32_t t1_idx = (uint32_t)(80.0f * 0.001f * SR);
    for (uint32_t i = t1_idx - 64u; i < t1_idx + 200u; i++) {
        float v = fabsf(out_l[i]) + fabsf(out_r[i]);
        if (v > p1) p1 = v;
    }
    float meas_db = 20.0f * log10f((p1 + 1e-12f) / (p0 + 1e-12f));
    float exp_db = 20.0f * log10f(e_rest * e_rest);
    char bmsg[96];
    snprintf(bmsg, sizeof(bmsg), "bounce energy decays by e^2 (+/-0.5 dB: got %.2f vs %.2f)",
             (double)meas_db, (double)exp_db);
    check(fabsf(meas_db - exp_db) <= 0.5f, bmsg);

    free(in_l); free(in_r); free(out_l); free(out_r);
}

static void test_stability_and_determinism(void)
{
    uint32_t total = (uint32_t)(5.0f * SR);
    float *in_l = (float *)calloc(total, sizeof(float));
    float *in_r = (float *)calloc(total, sizeof(float));
    float *out_l1 = (float *)calloc(total, sizeof(float));
    float *out_r1 = (float *)calloc(total, sizeof(float));
    float *out_l2 = (float *)calloc(total, sizeof(float));
    float *out_r2 = (float *)calloc(total, sizeof(float));

    fx_shatter_t fx1, fx2;
    fx_shatter_init(&fx1, SR, 0xDEADBEEFu);
    fx_shatter_init(&fx2, SR, 0xDEADBEEFu);
    fx_shatter_set_preset(&fx1, FX_SHATTER_PRESET_GLINT, 1);
    fx_shatter_set_preset(&fx2, FX_SHATTER_PRESET_GLINT, 1);

    fx_shatter_process(&fx1, in_l, in_r, out_l1, out_r1, total);
    fx_shatter_process(&fx2, in_l, in_r, out_l2, out_r2, total);

    int finite_ok = 1;
    float peak = 0.0f;
    for (uint32_t i = 0; i < total; i++) {
        if (!isfinite(out_l1[i]) || !isfinite(out_r1[i])) finite_ok = 0;
        if (fabsf(out_l1[i]) > peak) peak = fabsf(out_l1[i]);
        if (fabsf(out_r1[i]) > peak) peak = fabsf(out_r1[i]);
    }
    check(finite_ok && peak <= 2.0f, "5s glint run finite and bounded");
    check(memcmp(out_l1, out_l2, total * sizeof(float)) == 0
       && memcmp(out_r1, out_r2, total * sizeof(float)) == 0,
          "same seed -> bit-identical output");

    free(in_l); free(in_r); free(out_l1); free(out_r1); free(out_l2); free(out_r2);
}

int main(void)
{
    test_mix0_and_shatter0_dry();
    test_no_wash_after_hit();
    test_single_hit_decay_per_material();
    test_glint1_glass_timbre();
    test_scale_lock_cents();
    test_bounce_physics();
    test_stability_and_determinism();

    printf("test_fx_shatter: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
