/* Invariant tests for the engine fixes.
 *
 * These are deliberately not golden tests: they check musical and numerical
 * properties that must survive every future re-baseline.  The reference
 * levels and drum peaks below were measured from the earlier engine
 * (commit fbd4a7b) with the same note, velocity and analysis window.
 */
#include "engine.h"
#include "dsp.h"
#include "engine/engines/drums2.h"
#include "engine/engines/sample.h"
#include "engine/engines/wavetable.h"
#include "engine/env_ext.h"
#include "seq/mod/mod.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define SR           44100.0f
#define BLK          32
#define MAX_FRAMES   (2 * 44100)
#define PITCH_START  (44100 / 5)
#define PITCH_LEN    (2 * 44100 / 5)
#define LEVEL_START  (44100 / 5)
#define LEVEL_END    (4 * 44100 / 5)
#define REL_FRAME    (826 * BLK)   /* 0.5994 s, on a block boundary */

static int checks;
static int failures;

static void check(int cond, const char *what)
{
    checks++;
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void checkf(int cond, const char *what, float got, float want)
{
    checks++;
    if (!cond) {
        printf("FAIL: %s (got %.6f, want %.6f)\n", what,
               (double)got, (double)want);
        failures++;
    }
}

static uint32_t fbits(float x)
{
    union { float f; uint32_t u; } v;

    v.f = x;
    return v.u;
}

/* ------------------------------------------------------------- rendering --- */

static engine_t eng;
static float left[BLK], right[BLK];
static float mono[MAX_FRAMES];

typedef struct {
    int id;
    float value;
} param_set_t;

static int render_note(int type, int note, float velocity,
                       const param_set_t *ps, int np, int frames,
                       int release_frame)
{
    engine_config_t cfg;
    int b, i;

    engine_config_defaults(&cfg);
    cfg.max_voices = 16;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;               /* unlimited, allocation not under test */
    cfg.track_type[0] = (uint8_t)type;
    cfg.track_polyphony[0] = 8;
    cfg.track_volume[0] = 0.8f;
    cfg.track_pan[0] = 0.0f;
    if (engine_init(&eng, &cfg) != 0) return -1;
    for (i = 0; i < np; i++) engine_param(&eng, 0, ps[i].id, ps[i].value);
    for (b = 0; b < 16; b++) engine_render(&eng, left, right, BLK);
    if (engine_note_on(&eng, 0, note, velocity) != 0) return -1;

    for (b = 0; b * BLK < frames; b++) {
        if (release_frame >= 0 && b * BLK >= release_frame)
            engine_note_off(&eng, 0, note);
        engine_render(&eng, left, right, BLK);
        for (i = 0; i < BLK && b * BLK + i < frames; i++)
            mono[b * BLK + i] = 0.5f * (left[i] + right[i]);
    }
    return 0;
}

/* Render one drum model from its mockup default patch (plus optional
 * overrides).  The core moves params_target into params[] on the next block,
 * which render_note() already does. */
static int render_drum_model(int model, const param_set_t *extra, int np,
                             float velocity, int frames)
{
    param_set_t ps[DRUM_PARAM_COUNT + 16];
    float defs[DRUM_PARAM_COUNT];
    int d2 = engine_type_find("drums2");
    int i;

    if (d2 < 0 || np > 16) return -1;
    drum_model_defaults(model, defs);
    for (i = 0; i < DRUM_PARAM_COUNT; i++) {
        ps[i].id = i;
        ps[i].value = defs[i];
    }
    for (i = 0; i < np; i++) ps[DRUM_PARAM_COUNT + i] = extra[i];
    return render_note(d2, 36, velocity, ps, DRUM_PARAM_COUNT + np, frames, -1);
}

/* --------------------------------------------------------------- softclip --- */

static void test_softclip(void)
{
    float x;
    float prev = dsp_softclip(-3.0f);

    for (x = -3.0f; x <= 3.0f; x += 0.001f) {
        float y = dsp_softclip(x);
        float n = dsp_softclip(-x);

        check((fbits(n) ^ 0x80000000u) == fbits(y),
              "softclip: bit-exact odd symmetry");
        check(y >= prev, "softclip: monotonic");
        prev = y;
        check(fabsf(y) <= 1.0f, "softclip: bounded by 1");
        if (fabsf(x) <= 0.9f)
            check(fbits(y) == fbits(x), "softclip: linear below 0.9 knee");
    }
    checkf(dsp_softclip(0.9f) == 0.9f, "softclip: knee value", 0.9f, 0.9f);
    check(dsp_softclip(1.0f) > 0.9f && dsp_softclip(1.0f) < 1.0f,
          "softclip: above the knee and below the limit");
    checkf(dsp_softclip(1.5f) == 1.0f, "softclip: positive limit",
           1.0f, 1.0f);
    checkf(dsp_softclip(-1.5f) == -1.0f, "softclip: negative limit",
           -1.0f, -1.0f);
}

/* ------------------------------------------------------------------ pitch --- */

static float corr_at(const float *x, int n, float lag)
{
    int j = (int)lag;
    float frac = lag - (float)j;
    float sxy = 0.0f, sxx = 0.0f, syy = 0.0f;
    int i, m = n - j - 1;

    for (i = 0; i < m; i++) {
        float y = x[i + j] + (x[i + j + 1] - x[i + j]) * frac;
        float a = x[i];

        sxy += a * y;
        sxx += a * a;
        syy += y * y;
    }
    if (sxx <= 0.0f || syy <= 0.0f) return 0.0f;
    return sxy / sqrtf(sxx * syy);
}

static float estimate_f0(const float *x, int n, float expected)
{
    float mean = 0.0f, best = -2.0f, best_lag = 0.0f;
    float lo = 0.97f * SR / expected;
    float hi = 1.03f * SR / expected;
    int i, ilo = (int)lo, ihi = (int)hi;

    for (i = 0; i < n; i++) mean += x[i];
    mean /= (float)n;
    for (i = 0; i < n; i++) mono[PITCH_START + i] -= mean;

    for (i = ilo; i <= ihi; i++) {
        float c = corr_at(x, n, (float)i);

        if (c > best) {
            best = c;
            best_lag = (float)i;
        }
    }
    for (float lag = best_lag - 1.0f; lag <= best_lag + 1.0f; lag += 0.01f) {
        float c = corr_at(x, n, lag);

        if (c > best) {
            best = c;
            best_lag = lag;
        }
    }
    return SR / best_lag;
}

static void pitch_case(const char *name, int type,
                       const param_set_t *ps, int np, int note)
{
    char what[96];
    float expected = 440.0f * exp2f(((float)note - 69.0f) / 12.0f);
    float f0, cents;
    const float *x;

    if (render_note(type, note, 102.0f / 127.0f, ps, np, 44100, -1) != 0) {
        check(0, "pitch: render");
        return;
    }
    x = mono + PITCH_START;
    f0 = estimate_f0(x, PITCH_LEN, expected);
    cents = 1200.0f * log2f(f0 / expected);
    snprintf(what, sizeof what, "%s: note %d within 1 cent", name, note);
    checkf(fabsf(cents) <= 1.0f, what, cents, 0.0f);
}

static void test_pitch(void)
{
    int wt = engine_type_find("wavetable");
    int fm = engine_type_find("fm");
    static const int notes[4] = { 36, 48, 60, 72 };
    /* Pitch is measured with one oscillator and a flat amplitude envelope:
     * the default wavetable patch has a detuned second oscillator, which no
     * single-frequency pitch test can call "in tune". */
    const param_set_t wt_ps[] = {
        { 6, 0.0f },   /* o2_level = 0 */
        { 7, 0.0f },   /* sub_level = 0 */
        { 8, 0.0f },   /* noise_level = 0 */
        { 12, 0.0f },  /* detune = 0 */
        /* bypassed filter (the neutral default), no filter env */
        { 19, 18000.0f }, { 20, 0.5f }, { 22, 0.0f },
        { 15, 0.001f }, { 16, 0.001f }, { 17, 1.0f }, { 18, 0.1f }
    };
    const param_set_t fm_ps[] = {
        { 6, 0.0f },   /* modulator level = 0 */
        { 10, 0.001f }, { 14, 0.001f }, { 18, 1.0f }, { 22, 0.1f }
    };
    int i;

    for (i = 0; i < 4; i++) {
        pitch_case("wavetable", wt, wt_ps,
                   (int)(sizeof wt_ps / sizeof wt_ps[0]), notes[i]);
        pitch_case("fm", fm, fm_ps,
                   (int)(sizeof fm_ps / sizeof fm_ps[0]), notes[i]);
    }
}

/* ---------------------------------------------------------- DC/symmetry --- */

static void symmetry_case(const char *name, int type, int note, float velocity,
                          int start, int end)
{
    float mean = 0.0f, pos = 0.0f, neg = 0.0f, peak;
    char what[96];
    int i;

    if (render_note(type, note, velocity, NULL, 0, end, -1) != 0) {
        check(0, "symmetry: render");
        return;
    }
    for (i = start; i < end; i++) {
        float v = mono[i];

        mean += v;
        if (v > pos) pos = v;
        if (-v > neg) neg = -v;
    }
    mean /= (float)(end - start);
    peak = pos > neg ? pos : neg;
    check(peak > 1.0e-3f, "symmetry: signal is not silent");
    snprintf(what, sizeof what, "%s: mean below 1%% of peak", name);
    checkf(fabsf(mean) <= 0.01f * peak, what, mean, 0.0f);
    snprintf(what, sizeof what, "%s: negative peak at least 80%%", name);
    checkf(neg >= 0.8f * pos, what, neg, pos);
}

static void test_symmetry(void)
{
    int wt = engine_type_find("wavetable");
    int fm = engine_type_find("fm");
    int drums = engine_type_find("drums2");
    static const int drum_notes[4] = { 36, 38, 42, 46 };
    int i;

    symmetry_case("wavetable", wt, 60, 102.0f / 127.0f,
                  LEVEL_START, LEVEL_END);
    symmetry_case("fm", fm, 60, 102.0f / 127.0f, LEVEL_START, LEVEL_END);
    /* One-shot drum bodies: the first 50 ms contains the transient, so use
     * the body window for the polarity check.  The drum track is one model
     * now (MODEL parameter), so the default KICK patch is the case. */
    (void)drum_notes;
    (void)i;
    symmetry_case("drums", drums, 36, 115.0f / 127.0f, 2205, 22050);
}

/* --------------------------------------------------------------- envelope --- */

typedef struct {
    int attack, decay, sustain, release;
} env_ids_t;

static float env_rms(const float *x, int start, int len)
{
    float sum = 0.0f;
    int i;

    for (i = 0; i < len; i++) sum += x[start + i] * x[start + i];
    return sqrtf(sum / (float)len);
}

static int env_windows(const float *x, int frames, int win, float *env)
{
    int k, n = frames / win;

    for (k = 0; k < n; k++) env[k] = env_rms(x, k * win, win);
    return n;
}

static void env_case(const char *name, int type, const env_ids_t *ids,
                     const param_set_t *extra, int nextra)
{
    param_set_t ps[16];
    float env[512], steady, thr, est;
    int n, k, win, frames = 44100;
    char what[96];
    float expected = 440.0f * exp2f(((float)60 - 69.0f) / 12.0f);
    int i;

    win = (int)(2.0f * SR / expected + 0.5f);

    /* Attack: linear 0 -> 1, sustain 1. */
    for (i = 0; i < nextra; i++) ps[i] = extra[i];
    ps[nextra + 0] = (param_set_t){ ids->attack, 0.2f };
    ps[nextra + 1] = (param_set_t){ ids->decay, 0.001f };
    ps[nextra + 2] = (param_set_t){ ids->sustain, 1.0f };
    ps[nextra + 3] = (param_set_t){ ids->release, 0.2f };
    if (render_note(type, 60, 102.0f / 127.0f, ps, nextra + 4,
                    frames, -1) != 0) {
        check(0, "envelope: attack render");
        return;
    }
    n = env_windows(mono, frames, win, env);
    steady = 0.0f;
    for (k = n - 10; k < n; k++) steady += env[k];
    steady /= 10.0f;
    for (k = 0; k < n; k++) if (env[k] >= 0.5f * steady) break;
    est = ((float)(k * win) + 0.5f * (float)win) / SR / 0.5f;
    snprintf(what, sizeof what, "%s: attack time", name);
    checkf(fabsf(est - 0.2f) <= 0.05f * 0.2f + (float)BLK / SR,
           what, est, 0.2f);

    /* Decay: 1 -> 0.25 with a 1% threshold at the decay time. */
    ps[nextra + 0] = (param_set_t){ ids->attack, 0.001f };
    ps[nextra + 1] = (param_set_t){ ids->decay, 0.3f };
    ps[nextra + 2] = (param_set_t){ ids->sustain, 0.25f };
    if (render_note(type, 60, 102.0f / 127.0f, ps, nextra + 4,
                    frames, -1) != 0) {
        check(0, "envelope: decay render");
        return;
    }
    n = env_windows(mono, frames, win, env);
    steady = 0.0f;
    for (k = n - 10; k < n; k++) steady += env[k];
    steady /= 10.0f;
    thr = (0.25f + 0.01f * 0.75f) * (steady / 0.25f);
    for (k = 0; k < n; k++) if (env[k] <= thr) break;
    est = ((float)(k * win) + 0.5f * (float)win) / SR;
    snprintf(what, sizeof what, "%s: decay time", name);
    checkf(fabsf(est - 0.3f) <= 0.05f * 0.3f + (float)BLK / SR,
           what, est, 0.3f);

    /* Release: 1 -> 1% after note off. */
    ps[nextra + 0] = (param_set_t){ ids->attack, 0.001f };
    ps[nextra + 1] = (param_set_t){ ids->decay, 0.001f };
    ps[nextra + 2] = (param_set_t){ ids->sustain, 1.0f };
    ps[nextra + 3] = (param_set_t){ ids->release, 0.2f };
    if (render_note(type, 60, 102.0f / 127.0f, ps, nextra + 4,
                    frames, REL_FRAME) != 0) {
        check(0, "envelope: release render");
        return;
    }
    n = env_windows(mono, frames, win, env);
    steady = 0.0f;
    for (k = 20; k < 70; k++) steady += env[k];
    steady /= 50.0f;
    thr = 0.01f * steady;
    for (k = (REL_FRAME + win - 1) / win; k < n; k++)
        if (env[k] <= thr) break;
    est = ((float)(k * win) + 0.5f * (float)win -
           (float)REL_FRAME) / SR;
    snprintf(what, sizeof what, "%s: release time", name);
    checkf(fabsf(est - 0.2f) <= 0.05f * 0.2f + (float)BLK / SR,
           what, est, 0.2f);
}

/* Release regression sweep: time from note-off to 1 % of the steady level
 * (the same definition env_case() uses above), for one requested T_R.
 * Every engine's release is measured, not assumed: an engine may only set
 * its own release knob, so a regression on any one of them shows up here. */
static float measure_release(int type, const env_ids_t *ids,
                             const param_set_t *extra, int nextra,
                             float release, int *ok)
{
    /* One block per analysis window: the engines update their envelopes on
     * the block grid, so this measures the crossing to within half a block
     * (0.36 ms) instead of the two-period RMS window used by env_case()
     * above, which would be coarser than the 5 % tolerance for a 50 ms
     * release.  The threshold and tolerance are the project's definition:
     * 1 % of the steady level, 5 % + BLK. */
    static float env[MAX_FRAMES / BLK + 1];
    param_set_t ps[16];
    float steady, thr, est;
    int n, k, i;

    *ok = 0;
    for (i = 0; i < nextra; i++) ps[i] = extra[i];
    ps[nextra + 0] = (param_set_t){ ids->attack, 0.001f };
    ps[nextra + 1] = (param_set_t){ ids->decay, 0.001f };
    ps[nextra + 2] = (param_set_t){ ids->sustain, 1.0f };
    ps[nextra + 3] = (param_set_t){ ids->release, release };
    if (render_note(type, 60, 102.0f / 127.0f, ps, nextra + 4,
                    MAX_FRAMES, REL_FRAME) != 0)
        return 0.0f;
    n = 0;
    for (k = 0; k + BLK <= MAX_FRAMES; k += BLK) {
        float pk = 0.0f;

        for (i = 0; i < BLK; i++) {
            float a = fabsf(mono[k + i]);

            if (a > pk) pk = a;
        }
        env[n++] = pk;
    }
    steady = 0.0f;
    for (k = 20; k < 70; k++) steady += env[k];
    steady /= 50.0f;
    thr = 0.01f * steady;
    for (k = REL_FRAME / BLK; k < n; k++)
        if (env[k] <= thr) break;
    est = ((float)(k * BLK) + 0.5f * (float)BLK -
           (float)REL_FRAME) / SR;
    *ok = 1;
    return est;
}

static void release_expected(const char *name, int type, const env_ids_t *ids,
                             const param_set_t *extra, int nextra, float rel)
{
    char what[96];
    int ok;
    float est = measure_release(type, ids, extra, nextra, rel, &ok);

    if (!ok) {
        check(0, "release: render");
        return;
    }
    snprintf(what, sizeof what, "%s: release %.2f s", name, (double)rel);
    checkf(fabsf(est - rel) <= 0.05f * rel + (float)BLK / SR,
           what, est, rel);
}

static void test_envelopes(void)
{
    int wt = engine_type_find("wavetable");
    int fm = engine_type_find("fm");
    const env_ids_t wt_env = { 15, 16, 17, 18 };   /* amp ADSR */
    const env_ids_t fm_env = { 10, 14, 18, 22 };
    const param_set_t wt_extra[] = {
        { 6, 0.0f }, { 7, 0.0f }, { 8, 0.0f }, { 19, 18000.0f },
        { 20, 0.5f }, { 22, 0.0f }
    };
    const param_set_t fm_extra[] = { { 6, 0.0f } };
    static const float sweep[3] = { 0.05f, 0.2f, 1.0f };
    int i;

    env_case("wavetable", wt, &wt_env, wt_extra,
             (int)(sizeof wt_extra / sizeof wt_extra[0]));
    env_case("fm", fm, &fm_env, fm_extra,
             (int)(sizeof fm_extra / sizeof fm_extra[0]));
    for (i = 0; i < 3; i++) {
        release_expected("wavetable", wt, &wt_env, wt_extra,
                         (int)(sizeof wt_extra / sizeof wt_extra[0]),
                         sweep[i]);
        release_expected("fm", fm, &fm_env, fm_extra,
                         (int)(sizeof fm_extra / sizeof fm_extra[0]),
                         sweep[i]);
    }
}

/* --------------------------------------------------------------- aliasing --- */

#define ALIAS_N 16384
static float fft_re[ALIAS_N];
static float fft_im[ALIAS_N];

static void fft_radix2(float *re, float *im, int n)
{
    const float pi = 3.14159265358979f;
    int i, j, len;

    for (i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;

        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float tr = re[i], ti = im[i];

            re[i] = re[j];
            im[i] = im[j];
            re[j] = tr;
            im[j] = ti;
        }
    }
    for (len = 2; len <= n; len <<= 1) {
        float ang = -2.0f * pi / (float)len;
        float wr = cosf(ang), wi = sinf(ang);
        int half = len >> 1;

        for (i = 0; i < n; i += len) {
            float cr = 1.0f, ci = 0.0f;
            int k;

            for (k = 0; k < half; k++) {
                int a = i + k, b = a + half;
                float vr = re[b] * cr - im[b] * ci;
                float vi = re[b] * ci + im[b] * cr;
                float ur = re[a], ui = im[a];
                float nr;

                re[a] = ur + vr;
                im[a] = ui + vi;
                re[b] = ur - vr;
                im[b] = ui - vi;
                nr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = nr;
            }
        }
    }
}

static float alias_db(const float *x, float f0)
{
    float mean = 0.0f, total = 0.0f, harm = 0.0f;
    int i, k, bins = ALIAS_N / 2 + 1;
    int mask[ALIAS_N / 2 + 1];

    for (i = 0; i < ALIAS_N; i++) mean += x[i];
    mean /= (float)ALIAS_N;
    for (i = 0; i < ALIAS_N; i++) {
        float w = 0.5f - 0.5f * cosf(6.28318530717959f * (float)i /
                                     (float)(ALIAS_N - 1));

        fft_re[i] = (x[i] - mean) * w;
        fft_im[i] = 0.0f;
    }
    fft_radix2(fft_re, fft_im, ALIAS_N);
    for (i = 0; i < bins; i++) {
        float p = fft_re[i] * fft_re[i] + fft_im[i] * fft_im[i];

        total += p;
        mask[i] = 0;
    }
    for (k = 1; ; k++) {
        float fk = f0 * (float)k;
        int c, lo, hi;

        if (fk >= 22050.0f) break;
        c = (int)(fk * (float)ALIAS_N / 44100.0f + 0.5f);
        lo = c - 6;
        hi = c + 6;
        if (lo < 0) lo = 0;
        if (hi >= bins) hi = bins - 1;
        for (i = lo; i <= hi; i++) mask[i] = 1;
    }
    for (i = 0; i < bins; i++)
        if (mask[i]) harm += fft_re[i] * fft_re[i] + fft_im[i] * fft_im[i];
    return 10.0f * log10f((total - harm) / (total + 1.0e-30f));
}

static void alias_case_limit(const char *name, int type, int note,
                             const param_set_t *ps, int np, float limit)
{
    float f0 = 440.0f * exp2f(((float)note - 69.0f) / 12.0f);
    char what[96];

    if (render_note(type, note, 127.0f / 127.0f, ps, np, 44100, -1) != 0) {
        check(0, "alias: render");
        return;
    }
    snprintf(what, sizeof what, "%s: note %d alias below %.0f dB", name, note,
             (double)limit);
#ifdef ALIAS_VERBOSE
    printf("alias %-18s note %3d: %6.1f dB\n", name, note,
           (double)alias_db(mono + 4410, f0));
#endif
    checkf(alias_db(mono + 4410, f0) <= limit, what,
           alias_db(mono + 4410, f0), limit);
}

static void test_alias(void)
{
    int wt = engine_type_find("wavetable");
    static const int notes[4] = { 72, 84, 96, 103 };
    /* One oscillator, flat amp: the band-limited frame is the only source of
     * content, so anything above Nyquist is aliasing.  The limit is -28 dB:
     * the old engine's SVF (removed with the wavetable filter) was left open
     * at 18 kHz by this test and its gentle rolloff supplied the last ~0.7 dB
     * at notes 96/103; the filterless engine measures -29.3 dB. */
    const param_set_t saw_ps[] = {
        { 1, 0.67f }, { 6, 0.0f }, { 7, 0.0f }, { 8, 0.0f },
        { 12, 0.0f }, { 15, 0.001f }, { 16, 0.001f }, { 17, 1.0f },
        { 18, 0.1f }
    };
    const param_set_t pwm_ps[] = {
        { 0, 1.0f }, { 1, 0.8f }, { 6, 0.0f }, { 7, 0.0f }, { 8, 0.0f },
        { 12, 0.0f }, { 15, 0.001f }, { 16, 0.001f }, { 17, 1.0f },
        { 18, 0.1f }
    };
    int i;

    for (i = 0; i < 4; i++) {
        alias_case_limit("wavetable saw", wt, notes[i], saw_ps,
                         (int)(sizeof saw_ps / sizeof saw_ps[0]), -28.0f);
        alias_case_limit("wavetable pwm", wt, notes[i], pwm_ps,
                         (int)(sizeof pwm_ps / sizeof pwm_ps[0]), -28.0f);
    }
}

/* ------------------------------------------------------------ level/drums --- */

static float rms_db(int start, int end)
{
    float sum = 0.0f;
    int i;

    for (i = start; i < end; i++) sum += mono[i] * mono[i];
    return 20.0f * log10f(sqrtf(sum / (float)(end - start)));
}

static void open_level_case(const char *name, const param_set_t *ps, int np)
{
    char what[96];
    float db;

    if (render_note(engine_type_find("wavetable"), 60, 102.0f / 127.0f,
                    ps, np, 52920, 48510) != 0) {
        check(0, "open level: render");
        return;
    }
    db = rms_db(LEVEL_START, LEVEL_END);
    snprintf(what, sizeof what, "%s: open-filter level is sane", name);
    checkf(db > -40.0f && db < -6.0f, what, db, -23.0f);
}

static void test_open_level(void)
{
    /* The wavetable engine is new, so there is no earlier reference level to
     * hold: check a sane absolute level for three open-filter patches. */
    const param_set_t saw[] = {
        { 1, 0.67f }, { 6, 0.0f },
        { 15, 0.001f }, { 16, 0.001f }, { 17, 1.0f }, { 18, 0.1f }
    };
    const param_set_t pwm[] = {
        { 0, 1.0f }, { 1, 0.8f }, { 6, 0.0f },
        { 15, 0.001f }, { 16, 0.001f }, { 17, 1.0f }, { 18, 0.1f }
    };
    const param_set_t mix[] = {
        { 15, 0.001f }, { 16, 0.001f }, { 17, 1.0f }, { 18, 0.1f }
    };

    open_level_case("saw", saw, (int)(sizeof saw / sizeof saw[0]));
    open_level_case("pwm", pwm, (int)(sizeof pwm / sizeof pwm[0]));
    open_level_case("default mix", mix, (int)(sizeof mix / sizeof mix[0]));
}

static void level_case(const char *name, int type, float ref_db)
{
    float db;
    char what[96];

    if (render_note(type, 60, 102.0f / 127.0f, NULL, 0, 52920, 48510) != 0) {
        check(0, "level: render");
        return;
    }
    db = rms_db(LEVEL_START, LEVEL_END);
    snprintf(what, sizeof what, "%s: level within 1 dB of pre-O2", name);
    checkf(fabsf(db - ref_db) <= 1.0f, what, db, ref_db);
}

static void test_level(void)
{
    int wt = engine_type_find("wavetable");
    int fm = engine_type_find("fm");
    float db;

    /* The FM reference moved with the 4-op rework (no velocity amount, so
     * the default patch is louder); the wavetable engine is new, so it only
     * has to sit at a sane absolute level. */
    level_case("fm", fm, -18.9551f);
    if (render_note(wt, 60, 102.0f / 127.0f, NULL, 0, 52920, 48510) == 0) {
        db = rms_db(LEVEL_START, LEVEL_END);
        checkf(db > -40.0f && db < -6.0f, "wavetable: sane absolute level",
               db, -23.0f);
    } else {
        check(0, "wavetable: level render");
    }
}

typedef struct {
    float peak;
    float decay;
} drum_metric_t;

static drum_metric_t drum_metrics(const float *x, int frames)
{
    static float env[1024];
    drum_metric_t m = { 0.0f, 0.0f };
    int n = frames / 64, k, kmax = 0;

    for (k = 0; k < n; k++) {
        float pk = 0.0f;

        for (int i = 0; i < 64; i++) {
            float a = fabsf(x[k * 64 + i]);

            if (a > pk) pk = a;
        }
        env[k] = pk;
        if (pk > m.peak) {
            m.peak = pk;
            kmax = k;
        }
    }
    for (k = kmax; k < n; k++) if (env[k] <= 0.01f * m.peak) break;
    m.decay = (float)(k - kmax) * 64.0f / SR;
    return m;
}

static void test_drums(void)
{
    /* One 30-parameter drum voice per track.  The old note->instrument
     * peak/decay pins described the removed kit engine; test_drums2() below
     * covers every model in depth, this keeps the two global promises. */
    int d2 = engine_type_find("drums2");
    int m;

    check(d2 >= 0, "drums: drums2 exists");
    if (d2 < 0) return;

    for (m = 0; m < DRUM_MODEL_COUNT; m++) {
        drum_metric_t met;
        float db;

        if (render_drum_model(m, NULL, 0, 115.0f / 127.0f, 52920) != 0) {
            check(0, "drums: model render");
            continue;
        }
        met = drum_metrics(mono, 52920);
        check(met.peak > 0.02f, "drums: default model is audible");
        db = 20.0f * log10f(met.peak);
        checkf(db <= -0.1f, "drums: default model below -0.1 dBFS", db, -0.1f);
    }
}

/* ------------------------------------------------------------- drums2 invariants --- */

static float drm2_estimate_f0(const float *x, int n, float expected)
{
    float best = -2.0f, best_lag = 0.0f;
    float lo = 0.95f * SR / expected;
    float hi = 1.05f * SR / expected;
    int ilo = (int)lo, ihi = (int)hi;

    for (int i = ilo; i <= ihi; i++) {
        float c = corr_at(x, n, (float)i);
        if (c > best) {
            best = c;
            best_lag = (float)i;
        }
    }
    for (float lag = best_lag - 1.0f; lag <= best_lag + 1.0f; lag += 0.01f) {
        float c = corr_at(x, n, lag);
        if (c > best) {
            best = c;
            best_lag = lag;
        }
    }
    return SR / best_lag;
}

static float drm2_measure_decay(const float *x, int frames)
{
    float pk = 0.0f;
    for (int i = 0; i < frames; i++) {
        float a = fabsf(x[i]);
        if (a > pk) pk = a;
    }
    float thresh = 0.01f * pk;
    int last_above = 0;
    for (int i = 0; i < frames; i++) {
        if (fabsf(x[i]) >= thresh) last_above = i;
    }
    return (float)last_above / SR;
}

static void test_drums2(void)
{
    int d2 = engine_type_find("drums2");
    check(d2 >= 0, "drums2 engine found");
    if (d2 < 0) return;

    /* 1. Every model: default patch, non-silent, finite, denormal-free,
     *    bit-identical on a second render. */
    for (int m = 0; m < DRUM_MODEL_COUNT; m++) {
        float mono1[4096], mono2[4096];
        float pk = 0.0f;
        int nonfinite = 0, denorm = 0, ident = 1;
        char what[80];

        render_drum_model(m, NULL, 0, 0.9f, 4096);
        memcpy(mono1, mono, sizeof mono1);
        render_drum_model(m, NULL, 0, 0.9f, 4096);
        memcpy(mono2, mono, sizeof mono2);

        for (int i = 0; i < 4096; i++) {
            float a = fabsf(mono1[i]);

            if (a > pk) pk = a;
            if (!isfinite(mono1[i])) nonfinite = 1;
            if (a > 0.0f && a < 1.0e-20f) denorm = 1;
            if (fbits(mono1[i]) != fbits(mono2[i])) ident = 0;
        }
        snprintf(what, sizeof what, "drums2 model %d: non-silent", m);
        check(pk > 0.01f, what);
        snprintf(what, sizeof what, "drums2 model %d: finite", m);
        check(!nonfinite, what);
        snprintf(what, sizeof what, "drums2 model %d: no denormal", m);
        check(!denorm, what);
        snprintf(what, sizeof what, "drums2 model %d: deterministic", m);
        check(ident, what);
    }

    /* 2. Tune: KICK body alone settles on TUNE (CHAR 0 removes the sub). */
    {
        static const float tunes[3] = { 60.0f, 200.0f, 500.0f };

        for (int k = 0; k < 3; k++) {
            param_set_t ps[] = {
                { DRUM_PARAM_TUNE, tunes[k] },
                { DRUM_PARAM_P_ENV, 0.0f },
                { DRUM_PARAM_CHAR, 0.0f },
                { DRUM_PARAM_HARM, 0.0f },
                { DRUM_PARAM_CLICK_LVL, 0.0f },
                { DRUM_PARAM_NOISE_LVL, 0.0f },
                { DRUM_PARAM_DRIVE, 0.0f },
                { DRUM_PARAM_BODY_DEC, 1.0f },
                { DRUM_PARAM_BODY_SNAP, 0.5f },
                { DRUM_PARAM_VEL_PITCH, 0.0f },
                { DRUM_PARAM_HUMAN, 0.0f },
                { DRUM_PARAM_DRIFT, 0.0f },
                { DRUM_PARAM_GRIT, 0.0f }
            };
            float f0, cents;
            char what[96];

            render_drum_model(DRUM_MODEL_KICK, ps,
                              (int)(sizeof ps / sizeof ps[0]), 0.9f, 44100);
            f0 = drm2_estimate_f0(mono + PITCH_START, PITCH_LEN, tunes[k]);
            cents = 1200.0f * log2f(f0 / tunes[k]);
            snprintf(what, sizeof what, "drums2 kick settles to %.0f Hz",
                     (double)tunes[k]);
            checkf(fabsf(cents) <= 40.0f, what, cents, 0.0f);
        }
    }

    /* 3. Decay: BODY DEC is the -40 dB time at SNAP 0.5 (gamma 1). */
    {
        float want = 0.30f;
        param_set_t ps[] = {
            { DRUM_PARAM_TUNE, 80.0f },
            { DRUM_PARAM_P_ENV, 0.0f },
            { DRUM_PARAM_CHAR, 0.0f },
            { DRUM_PARAM_HARM, 0.0f },
            { DRUM_PARAM_CLICK_LVL, 0.0f },
            { DRUM_PARAM_NOISE_LVL, 0.0f },
            { DRUM_PARAM_DRIVE, 0.0f },
            { DRUM_PARAM_BODY_DEC, want },
            { DRUM_PARAM_BODY_SNAP, 0.5f },
            { DRUM_PARAM_TIGHT, 0.5f },
            { DRUM_PARAM_HUMAN, 0.0f },
            { DRUM_PARAM_DRIFT, 0.0f },
            { DRUM_PARAM_GRIT, 0.0f }
        };
        float got;

        render_drum_model(DRUM_MODEL_KICK, ps,
                          (int)(sizeof ps / sizeof ps[0]), 0.9f, 52920);
        got = drm2_measure_decay(mono, 52920);
        checkf(fabsf(got - want) <= 0.15f * want,
               "drums2 body decay within 15% of BODY DEC", got, want);
    }

    /* 4. Cross-track choke: O-HAT and C-HAT share group 1 even on two
     *    different tracks, and the fade is complete in <= 2 ms. */
    {
        engine_config_t cfg;
        float defs[DRUM_PARAM_COUNT];
        int i;

        engine_config_defaults(&cfg);
        cfg.max_voices = 8;
        cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
        cfg.track_type[0] = (uint8_t)d2;
        cfg.track_type[1] = (uint8_t)d2;
        cfg.track_polyphony[0] = 4;
        cfg.track_polyphony[1] = 4;
        cfg.track_volume[0] = 0.8f;
        cfg.track_volume[1] = 0.8f;
        check(engine_init(&eng, &cfg) == 0, "drums2 choke init");

        drum_model_defaults(DRUM_MODEL_O_HAT, defs);
        for (i = 0; i < DRUM_PARAM_COUNT; i++)
            engine_param(&eng, 0, i, defs[i]);
        drum_model_defaults(DRUM_MODEL_C_HAT, defs);
        for (i = 0; i < DRUM_PARAM_COUNT; i++)
            engine_param(&eng, 1, i, defs[i]);
        for (i = 0; i < 4; i++) engine_render(&eng, left, right, BLK);

        engine_note_on(&eng, 0, 36, 0.8f);
        for (i = 0; i < 64; i++) engine_render(&eng, left, right, BLK);
        engine_note_on(&eng, 1, 36, 0.8f);
        for (i = 0; i < 3; i++) engine_render(&eng, left, right, BLK);

        {
            drums2_voice_t *oh = (drums2_voice_t *)eng.voices[0].state;

            check(oh->fade == 0.0f || oh->fade < 0.01f,
                  "drums2 O-HAT choked by C-HAT on another track");
        }
        engine_all_notes_off(&eng);
    }

    /* 5. GATE: note-off releases; ONE-SHOT and CHOKE ignore it. */
    {
        engine_config_t cfg;
        int i;

        engine_config_defaults(&cfg);
        cfg.max_voices = 4;
        cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
        cfg.track_type[0] = (uint8_t)d2;
        cfg.track_polyphony[0] = 4;
        cfg.track_volume[0] = 0.8f;
        engine_init(&eng, &cfg);
        engine_param(&eng, 0, DRUM_PARAM_TRIG, (float)DRUM_TRIG_GATE);
        engine_param(&eng, 0, DRUM_PARAM_BODY_DEC, 2.0f);
        for (i = 0; i < 4; i++) engine_render(&eng, left, right, BLK);

        engine_note_on(&eng, 0, 36, 0.9f);
        for (i = 0; i < 8; i++) engine_render(&eng, left, right, BLK);
        engine_note_off(&eng, 0, 36);
        for (i = 0; i < 8; i++) engine_render(&eng, left, right, BLK);
        check(engine_active_voices(&eng) == 0,
              "drums2 GATE: note-off releases the voice");

        engine_param(&eng, 0, DRUM_PARAM_TRIG, (float)DRUM_TRIG_ONE_SHOT);
        for (i = 0; i < 4; i++) engine_render(&eng, left, right, BLK);
        engine_note_on(&eng, 0, 36, 0.9f);
        engine_note_off(&eng, 0, 36);
        for (i = 0; i < 8; i++) engine_render(&eng, left, right, BLK);
        check(engine_active_voices(&eng) > 0,
              "drums2 ONE-SHOT ignores note-off");
        engine_all_notes_off(&eng);
    }

    /* 6. Accent adds +3 dB (+-1 dB) on notes at velocity >= 0.9.  A low
     *    track volume keeps the drum-bus ceiling out of the measurement. */
    {
        engine_config_t cfg;
        float defs[DRUM_PARAM_COUNT];
        float peaks[2];
        static const float vels[2] = { 0.7f, 0.95f };
        float delta;

        for (int k = 0; k < 2; k++) {
            float pk = 0.0f;

            engine_config_defaults(&cfg);
            cfg.max_voices = 4;
            cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
            cfg.track_type[0] = (uint8_t)d2;
            cfg.track_polyphony[0] = 4;
            cfg.track_volume[0] = 0.30f;
            engine_init(&eng, &cfg);
            drum_model_defaults(DRUM_MODEL_KICK, defs);
            defs[DRUM_PARAM_ACCENT] = 1.0f;
            defs[DRUM_PARAM_VEL_LVL] = 0.0f;
            defs[DRUM_PARAM_VEL_CLICK] = 0.0f;
            defs[DRUM_PARAM_CLICK_LVL] = 0.0f;
            defs[DRUM_PARAM_NOISE_LVL] = 0.0f;
            defs[DRUM_PARAM_DRIVE] = 0.0f;
            defs[DRUM_PARAM_HUMAN] = 0.0f;
            defs[DRUM_PARAM_GRIT] = 0.0f;
            defs[DRUM_PARAM_VEL_PITCH] = 0.0f;
            for (int i = 0; i < DRUM_PARAM_COUNT; i++)
                engine_param(&eng, 0, i, defs[i]);
            for (int i = 0; i < 4; i++) engine_render(&eng, left, right, BLK);
            engine_note_on(&eng, 0, 36, vels[k]);
            for (int b = 0; b < 8; b++) {
                engine_render_raw(&eng, left, right, BLK);
                for (int i = 0; i < BLK; i++) {
                    float a = fabsf(left[i]);

                    if (a > pk) pk = a;
                }
            }
            peaks[k] = pk;
            engine_all_notes_off(&eng);
        }
        /* VEL LVL is 0 here, so the whole rise is the accent. */
        delta = 20.0f * log10f(peaks[1] / peaks[0]);
        checkf(fabsf(delta - 3.0f) <= 1.0f,
               "drums2 accent peak delta within +-1 dB of +3 dB", delta, 3.0f);
    }

    /* 7. Extreme patches: every parameter at min and at max, every model,
     *    finite and below +6 dBFS raw; the max patch is audible. */
    {
        engine_config_t cfg;
        int nonfinite = 0, silent_max = 0;
        float max_pre = 0.0f;

        engine_config_defaults(&cfg);
        cfg.max_voices = 4;
        cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
        cfg.track_type[0] = (uint8_t)d2;
        cfg.track_polyphony[0] = 4;
        cfg.track_volume[0] = 1.0f;
        engine_init(&eng, &cfg);

        for (int m = 0; m < DRUM_MODEL_COUNT; m++) {
            for (int side = 0; side < 2; side++) {
                float pk = 0.0f;

                for (int id = 0; id < DRUM_PARAM_COUNT; id++) {
                    const drum_param_desc_t *dd = drum_param_desc(id);
                    float v;

                    if (id == DRUM_PARAM_MODEL) v = (float)m;
                    else if (id == DRUM_PARAM_RAND) v = 0.0f;
                    else v = side ? dd->max : dd->min;
                    engine_param(&eng, 0, id, v);
                }
                for (int b = 0; b < 4; b++) engine_render(&eng, left, right, BLK);
                engine_note_on(&eng, 0, 36, 0.95f);
                for (int b = 0; b < 344; b++) {
                    engine_render_raw(&eng, left, right, BLK);
                    for (int i = 0; i < BLK; i++) {
                        float a = fabsf(left[i]);
                        float c = fabsf(right[i]);

                        if (!isfinite(left[i]) || !isfinite(right[i]))
                            nonfinite = 1;
                        if (a > max_pre) max_pre = a;
                        if (c > max_pre) max_pre = c;
                        if (a > pk) pk = a;
                    }
                }
                if (side == 1 && pk < 0.02f) silent_max = 1;
                engine_all_notes_off(&eng);
                for (int b = 0; b < 4; b++) engine_render(&eng, left, right, BLK);
            }
        }
        check(!nonfinite, "drums2 extreme patches: finite");
        checkf(max_pre < 2.0f, "drums2 extreme patches: peak below +6 dBFS",
               max_pre, 2.0f);
        check(!silent_max, "drums2 extreme patches: max patch is audible");
    }

    /* 8. Random sweep with all 30 parameters, 300 patches per model. */
    {
        engine_config_t cfg;
        dsp_rng_t rng;
        int nonfinite = 0;
        float max_pre = 0.0f;

        engine_config_defaults(&cfg);
        cfg.max_voices = 4;
        cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
        cfg.track_type[0] = (uint8_t)d2;
        cfg.track_polyphony[0] = 4;
        cfg.track_volume[0] = 1.0f;
        engine_init(&eng, &cfg);
        dsp_rng_seed(&rng, 0x12345678u);

        for (int m = 0; m < DRUM_MODEL_COUNT; m++) {
            for (int s = 0; s < 300; s++) {
                for (int id = 0; id < DRUM_PARAM_COUNT; id++) {
                    const drum_param_desc_t *dd = drum_param_desc(id);
                    float v;

                    if (id == DRUM_PARAM_MODEL) v = (float)m;
                    else if (id == DRUM_PARAM_RAND) v = 0.0f;
                    else v = dd->min + (dd->max - dd->min) *
                             dsp_rng_unipolar(&rng);
                    engine_param(&eng, 0, id, v);
                }
                for (int b = 0; b < 4; b++) engine_render(&eng, left, right, BLK);
                engine_note_on(&eng, 0, 36, 0.95f);
                for (int b = 0; b < 8; b++) {
                    engine_render_raw(&eng, left, right, BLK);
                    for (int i = 0; i < BLK; i++) {
                        float a = fabsf(left[i]);
                        float c = fabsf(right[i]);

                        if (!isfinite(left[i]) || !isfinite(right[i]))
                            nonfinite = 1;
                        if (a > max_pre) max_pre = a;
                        if (c > max_pre) max_pre = c;
                    }
                }
                engine_all_notes_off(&eng);
            }
        }
        check(!nonfinite, "drums2 sweep: 2400 patches finite");
        checkf(max_pre < 2.0f, "drums2 sweep: peak below +6 dBFS raw",
               max_pre, 2.0f);
    }

    /* 9. The zero positions really are zero: HUMAN, FLAM, GRIT and DRIFT at
     *    0 must not change the render, and each must do something at 1.0. */
    {
        param_set_t zero[] = {
            { DRUM_PARAM_HUMAN, 0.0f }, { DRUM_PARAM_FLAM, 0.0f },
            { DRUM_PARAM_GRIT, 0.0f }, { DRUM_PARAM_DRIFT, 0.0f }
        };
        param_set_t one[] = {
            { DRUM_PARAM_HUMAN, 0.0f }, { DRUM_PARAM_FLAM, 0.0f },
            { DRUM_PARAM_GRIT, 0.0f }, { DRUM_PARAM_DRIFT, 0.0f }
        };
        float base[8192], alt[8192];
        int same = 1, diff;

        render_drum_model(DRUM_MODEL_KICK, zero, 4, 0.9f, 8192);
        memcpy(base, mono, sizeof base);
        render_drum_model(DRUM_MODEL_KICK, zero, 4, 0.9f, 8192);
        for (int i = 0; i < 8192; i++)
            if (fbits(base[i]) != fbits(mono[i])) same = 0;
        check(same, "drums2: HUMAN/FLAM/GRIT/DRIFT 0 leaves the render unchanged");

        for (int k = 0; k < 4; k++) {
            one[k].id = zero[k].id;
            one[k].value = (k == 1) ? 0.05f : 1.0f;
            render_drum_model(DRUM_MODEL_KICK, one, 4, 0.9f, 8192);
            memcpy(alt, mono, sizeof alt);
            diff = 0;
            for (int i = 0; i < 8192; i++)
                if (fbits(base[i]) != fbits(alt[i])) diff++;
            {
                char what[80];

                snprintf(what, sizeof what, "drums2: %s changes the sound",
                         k == 0 ? "HUMAN" : k == 1 ? "FLAM" :
                         k == 2 ? "GRIT" : "DRIFT");
                check(diff > 8, what);
            }
            one[k].value = 0.0f;
        }
    }

    /* 10. Peak staging: default patches stay below -1 dBFS at track volume
     *     0.8 (the engine's soft ceiling is the hard guarantee). */
    {
        for (int m = 0; m < DRUM_MODEL_COUNT; m++) {
            float pk = 0.0f;

            render_drum_model(m, NULL, 0, 1.0f, 22050);
            for (int i = 0; i < 22050; i++) {
                float a = fabsf(mono[i]);

                if (a > pk) pk = a;
            }
            checkf(20.0f * log10f(pk) <= -0.1f,
                   "drums2 default peak below -0.1 dBFS", 20.0f * log10f(pk),
                   -0.1f);
        }
    }

    /* 11. Voice isolation: a wavetable track is bit-identical with and
     *     without drum hits on another track. */
    {
        int sub_type = engine_type_find("wavetable");
        check(sub_type >= 0, "wavetable engine found for isolation test");

        engine_config_t cfg;
        engine_config_defaults(&cfg);
        cfg.max_voices = 16;
        cfg.seed = 0x12345678;
        cfg.track_type[0] = (uint8_t)sub_type;
        cfg.track_polyphony[0] = 8;
        cfg.track_volume[0] = 1.0f;
        cfg.track_pan[0] = -1.0f;
        cfg.track_type[1] = (uint8_t)d2;
        cfg.track_polyphony[1] = 8;
        cfg.track_volume[1] = 1.0f;
        cfg.track_pan[1] = 1.0f;

        float sub_only[4096];
        {
            engine_t e1;

            engine_init(&e1, &cfg);
            for (int b = 0; b < 16; b++) engine_render(&e1, left, right, BLK);
            engine_note_on(&e1, 0, 60, 0.8f);
            engine_note_on(&e1, 0, 64, 0.75f);
            engine_note_on(&e1, 0, 67, 0.85f);
            for (int b = 0; b < 4096 / BLK; b++) {
                engine_render(&e1, left, right, BLK);
                for (int i = 0; i < BLK; i++) sub_only[b * BLK + i] = left[i];
            }
        }
        {
            engine_t e2;
            float sub_interleaved[4096];

            engine_init(&e2, &cfg);
            for (int b = 0; b < 16; b++) engine_render(&e2, left, right, BLK);
            for (int n = 35; n <= 50; n++) engine_note_on(&e2, 1, n, 0.8f);
            for (int b = 0; b < 32; b++) engine_render(&e2, left, right, BLK);
            engine_all_notes_off(&e2);
            for (int b = 0; b < 32; b++) engine_render(&e2, left, right, BLK);
            engine_note_on(&e2, 0, 60, 0.8f);
            engine_note_on(&e2, 0, 64, 0.75f);
            engine_note_on(&e2, 0, 67, 0.85f);
            for (int b = 0; b < 4096 / BLK; b++) {
                if (b == 10) engine_note_on(&e2, 1, 36, 0.9f);
                if (b == 20) engine_note_on(&e2, 1, 38, 0.85f);
                if (b == 30) engine_note_on(&e2, 1, 42, 0.7f);
                if (b == 40) engine_note_on(&e2, 1, 46, 0.8f);
                if (b == 42) engine_note_on(&e2, 1, 42, 0.7f);
                engine_render(&e2, left, right, BLK);
                for (int i = 0; i < BLK; i++)
                    sub_interleaved[b * BLK + i] = left[i];
            }
            {
                int diff = 0;

                for (int i = 0; i < 4096; i++)
                    if (sub_only[i] != sub_interleaved[i]) diff++;
                check(diff == 0, "drums2: wavetable track output is "
                      "bit-identical with and without drum hits");
            }
        }
    }
}

static float drm2_band_ratio_db(const float *buf, float hi_lo, float hi_hi)
{
    static float re[4096], im[4096];
    const int N = 4096;
    float e_low = 0.0f, e_hi = 0.0f;

    for (int i = 0; i < N; i++) {
        float w = 0.5f - 0.5f * cosf(6.2831853f * (float)i / (float)(N - 1));
        re[i] = buf[i] * w;
        im[i] = 0.0f;
    }
    for (int i = 1, j = 0; i < N; i++) {
        int bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }
    for (int len = 2; len <= N; len <<= 1) {
        float ang = -6.2831853f / (float)len;
        float wr_step = cosf(ang), wi_step = sinf(ang);
        for (int i = 0; i < N; i += len) {
            float wr = 1.0f, wi = 0.0f;
            for (int j = 0; j < len / 2; j++) {
                float ur = re[i + j], ui = im[i + j];
                float vr = re[i + j + len / 2] * wr - im[i + j + len / 2] * wi;
                float vi = re[i + j + len / 2] * wi + im[i + j + len / 2] * wr;
                float nwr = wr * wr_step - wi * wi_step;
                re[i + j] = ur + vr;
                im[i + j] = ui + vi;
                re[i + j + len / 2] = ur - vr;
                im[i + j + len / 2] = ui - vi;
                wi = wr * wi_step + wi * wr_step;
                wr = nwr;
            }
        }
    }
    for (int k = 1; k < N / 2; k++) {
        float f = (float)k * SR / (float)N;
        float p = re[k] * re[k] + im[k] * im[k];
        if (f < 250.0f) e_low += p;
        else if (f >= hi_lo && f <= hi_hi) e_hi += p;
    }
    return 10.0f * log10f((e_hi + 1.0e-30f) / (e_low + 1.0e-30f));
}

static void test_kick_spectral_purity(void)
{
    static const float ktunes[6] = { 42.0f, 44.0f, 48.0f, 50.0f, 52.0f, 60.0f };
    float defs[DRUM_PARAM_COUNT];

    drum_model_defaults(DRUM_MODEL_KICK, defs);
    checkf(defs[DRUM_PARAM_GRIT] == 0.0f,
           "drums2 kick default GRIT is 0.0", defs[DRUM_PARAM_GRIT], 0.0f);

    /* Clean kicks across 42..60 Hz: pass 0 = single/harm0, 1 = body2_on,
     * 2 = harm2x active (2nd harmonic <= 120 Hz, well below 500 Hz). */
    for (int pass = 0; pass < 3; pass++) {
        for (int ti = 0; ti < 6; ti++) {
            param_set_t ps[] = {
                { DRUM_PARAM_TUNE, ktunes[ti] },
                { DRUM_PARAM_P_ENV, 0.0f },
                { DRUM_PARAM_HARM, (pass == 2) ? 0.24f : 0.0f },
                { DRUM_PARAM_CHAR, (pass == 1) ? 0.58f : 0.0f },
                { DRUM_PARAM_BODY_LVL, 1.0f },
                { DRUM_PARAM_CLICK_LVL, 0.0f },
                { DRUM_PARAM_NOISE_LVL, 0.0f },
                { DRUM_PARAM_DRIVE, 0.0f },
                { DRUM_PARAM_BODY_DEC, 1.0f },
                { DRUM_PARAM_BODY_SNAP, 0.5f },
                { DRUM_PARAM_ATK, 0.0f },
                { DRUM_PARAM_HUMAN, 0.0f },
                { DRUM_PARAM_DRIFT, 0.0f },
                { DRUM_PARAM_GRIT, 0.0f }
            };
            float db;
            char what[96];

            check(render_drum_model(DRUM_MODEL_KICK, ps,
                                    (int)(sizeof ps / sizeof ps[0]), 1.0f,
                                    6615 + 4096) == 0,
                  "drums2 kick spectral render ok");
            db = drm2_band_ratio_db(mono + 6615, 500.0f, 22050.0f);
            snprintf(what, sizeof what,
                     "drums2 kick %.0fHz (pass %d) >500Hz < -85 dBc",
                     (double)ktunes[ti], pass);
            checkf(db < -85.0f, what, db, -85.0f);
        }
    }

    /* Default kick with CLICK=0, NOISE=0, DRIVE=0: no hidden tail GRIT buzz. */
    {
        param_set_t ps[] = {
            { DRUM_PARAM_CLICK_LVL, 0.0f },
            { DRUM_PARAM_NOISE_LVL, 0.0f },
            { DRUM_PARAM_DRIVE, 0.0f }
        };
        float db;

        render_drum_model(DRUM_MODEL_KICK, ps,
                          (int)(sizeof ps / sizeof ps[0]), 0.9f, 6615 + 4096);
        db = drm2_band_ratio_db(mono + 6615, 500.0f, 22050.0f);
        checkf(db < -85.0f,
               "drums2 default kick (DRIVE=0) >500Hz < -85 dBc", db, -85.0f);
    }

    /* Low GRIT (10%) rate-reduction deadzone: no 10.4 kHz ZOH alias. */
    {
        param_set_t ps[] = {
            { DRUM_PARAM_TUNE, 52.0f },
            { DRUM_PARAM_P_ENV, 0.0f },
            { DRUM_PARAM_HARM, 0.0f },
            { DRUM_PARAM_CHAR, 0.0f },
            { DRUM_PARAM_BODY_LVL, 1.0f },
            { DRUM_PARAM_CLICK_LVL, 0.0f },
            { DRUM_PARAM_NOISE_LVL, 0.0f },
            { DRUM_PARAM_DRIVE, 0.0f },
            { DRUM_PARAM_BODY_DEC, 1.0f },
            { DRUM_PARAM_BODY_SNAP, 0.5f },
            { DRUM_PARAM_ATK, 0.0f },
            { DRUM_PARAM_HUMAN, 0.0f },
            { DRUM_PARAM_DRIFT, 0.0f },
            { DRUM_PARAM_GRIT, 0.10f }
        };
        float db;

        render_drum_model(DRUM_MODEL_KICK, ps,
                          (int)(sizeof ps / sizeof ps[0]), 1.0f, 1764 + 4096);
        db = drm2_band_ratio_db(mono + 1764, 9500.0f, 11500.0f);
        checkf(db < -75.0f,
               "drums2 GRIT=10% has no 10.4kHz ZOH alias (< -75 dBc)",
               db, -75.0f);
    }
}

static void test_sample(void)
{
    int smp = engine_type_find("sample");
    check(smp >= 0, "sample engine found");
    if (smp < 0) return;

    sample_pool_reset();
    /* The sampler's PITCH target defaults to the mockup's pitch envelope.
     * These invariants measure a flat sample, so neutralise it. */
    for (int ef = ENVX_A; ef <= ENVX_HOLD; ef++)
        smp_env_set(0, SMP_ENV_PITCH, ef, 0.0f);

    /* 1. Create a full-band harmonic sample for aliasing test:
     * 440 Hz root note 69, 1.0 second, 44100 Hz, harmonics up to 19.8 kHz (k=1..45). */
    static int16_t rich_pcm[44100];
    for (int i = 0; i < 44100; i++) {
        float t = (float)i / 44100.0f;
        float s = 0.0f;
        for (int k = 1; k <= 45; k++) {
            s += (1.0f / (float)k) * sinf(6.28318530717959f * 440.0f * (float)k * t);
        }
        rich_pcm[i] = (int16_t)(s * 6000.0f);
    }
    int id_rich = sample_pool_add(rich_pcm, 44100, 1, 44100.0f, 69);
    check(id_rich >= 0, "sample: add full-band sample");

    /* 2. Create a pure sine wave at 440 Hz (-6 dBFS, amp 16384) */
    static int16_t sine_pcm[44100];
    for (int i = 0; i < 44100; i++) {
        float t = (float)i / 44100.0f;
        float s = sinf(6.28318530717959f * 440.0f * t);
        sine_pcm[i] = (int16_t)(s * 16384.0f);
    }
    int id_sine = sample_pool_add(sine_pcm, 44100, 1, 44100.0f, 69);
    check(id_sine >= 0, "sample: add sine sample");

    /* 3. Create a step/discontinuity loop test sample */
    static int16_t loop_pcm[1000];
    for (int i = 0; i < 1000; i++) {
        float ramp = -20000.0f + 40000.0f * ((float)i / 1000.0f);
        loop_pcm[i] = (int16_t)ramp;
    }
    int id_loop = sample_pool_add(loop_pcm, 1000, 1, 44100.0f, 60);
    check(id_loop >= 0, "sample: add loop sample");

    /* 4. Create a 16-slice drum test sample */
    static int16_t slice_pcm[16000];
    for (int s = 0; s < 16; s++) {
        float f_slice = 200.0f + 100.0f * (float)s;
        for (int i = 0; i < 1000; i++) {
            float t = (float)i / 44100.0f;
            slice_pcm[s * 1000 + i] = (int16_t)(sinf(6.28318530717959f * f_slice * t) * 20000.0f);
        }
    }
    int id_slice = sample_pool_add(slice_pcm, 16000, 1, 44100.0f, 60);
    check(id_slice >= 0, "sample: add slice sample");

    /* --- Invariant 1: Alias <= -50 dB at +3 st, +7 st, and +11.9 st --- */
    {
        /* +3 st */
        const param_set_t ps_3[] = {
            { SMP_PARAM_SAMPLE, (float)id_sine },
            { SMP_PARAM_TUNE, 3.0f },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
            { SMP_PARAM_RELEASE, 0.1f },
        };
        render_note(smp, 69, 1.0f, ps_3, (int)(sizeof ps_3 / sizeof ps_3[0]), 44100, -1);
        float f0_3 = 440.0f * exp2f(3.0f / 12.0f);
        float adb_3 = alias_db(mono + 4410, f0_3);
        checkf(adb_3 <= -50.0f, "sample: alias <= -50 dB at +3 st", adb_3, -50.0f);

        /* +7 st */
        const param_set_t ps_7[] = {
            { SMP_PARAM_SAMPLE, (float)id_sine },
            { SMP_PARAM_TUNE, 7.0f },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
            { SMP_PARAM_RELEASE, 0.1f },
        };
        render_note(smp, 69, 1.0f, ps_7, (int)(sizeof ps_7 / sizeof ps_7[0]), 44100, -1);
        float f0_7 = 440.0f * exp2f(7.0f / 12.0f);
        float adb_7 = alias_db(mono + 4410, f0_7);
        checkf(adb_7 <= -50.0f, "sample: alias <= -50 dB at +7 st", adb_7, -50.0f);

        /* +11.9 st */
        const param_set_t ps_119[] = {
            { SMP_PARAM_SAMPLE, (float)id_sine },
            { SMP_PARAM_TUNE, 11.9f },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
            { SMP_PARAM_RELEASE, 0.1f },
        };
        render_note(smp, 69, 1.0f, ps_119, (int)(sizeof ps_119 / sizeof ps_119[0]), 44100, -1);
        float f0_119 = 440.0f * exp2f(11.9f / 12.0f);
        float adb_119 = alias_db(mono + 4410, f0_119);
        checkf(adb_119 <= -50.0f, "sample: alias <= -50 dB at +11.9 st", adb_119, -50.0f);
    }

    /* --- Invariant 1b: Level flat to 15 kHz at +7 st (no dullness) --- */
    {
        /* 10 kHz tone played at +7 st results in 14.983 kHz (< 15 kHz) */
        static int16_t tone10k_pcm[44100];
        for (int i = 0; i < 44100; i++) {
            float t = (float)i / 44100.0f;
            float s = sinf(6.28318530717959f * 10000.0f * t);
            tone10k_pcm[i] = (int16_t)(s * 16384.0f);
        }
        int id_10k = sample_pool_add(tone10k_pcm, 44100, 1, 44100.0f, 69);
        check(id_10k >= 0, "sample: add 10 kHz tone sample");

        /* Root level */
        const param_set_t ps_root[] = {
            { SMP_PARAM_SAMPLE, (float)id_10k },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
            { SMP_PARAM_LEVEL, 1.0f },
        };
        render_note(smp, 69, 1.0f, ps_root, (int)(sizeof ps_root / sizeof ps_root[0]), 44100, -1);
        float db_root = rms_db(4410, 22050);

        /* +7 st level (14.983 kHz) */
        const param_set_t ps_7st[] = {
            { SMP_PARAM_SAMPLE, (float)id_10k },
            { SMP_PARAM_TUNE, 7.0f },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
            { SMP_PARAM_LEVEL, 1.0f },
        };
        render_note(smp, 69, 1.0f, ps_7st, (int)(sizeof ps_7st / sizeof ps_7st[0]), 44100, -1);
        float db_7st = rms_db(4410, 22050);

        float roll_off = fabsf(db_7st - db_root);
        checkf(roll_off <= 0.5f, "sample: level flat to 15 kHz at +7 st (<= 0.5 dB roll-off)", roll_off, 0.5f);
    }

    /* --- Invariant 1c: Non-dyadic ratio sidebands <= -60 dB (5 kHz at ratio 1.0123) --- */
    {
        static int16_t sine5k_pcm[44100];
        for (int i = 0; i < 44100; i++) {
            float t = (float)i / 44100.0f;
            float s = sinf(6.28318530717959f * 5000.0f * t);
            sine5k_pcm[i] = (int16_t)(s * 16384.0f);
        }
        int id_5k = sample_pool_add(sine5k_pcm, 44100, 1, 44100.0f, 60);
        check(id_5k >= 0, "sample: add 5 kHz sine sample");

        /* ratio 1.0123 -> delta_st = 12 * log2(1.0123) = 0.211756 st */
        const param_set_t ps_10123[] = {
            { SMP_PARAM_SAMPLE, (float)id_5k },
            { SMP_PARAM_TUNE, 0.211756f },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
            { SMP_PARAM_LEVEL, 1.0f },
        };
        render_note(smp, 60, 1.0f, ps_10123, (int)(sizeof ps_10123 / sizeof ps_10123[0]), 44100, -1);

        /* 16384-point Hann FFT of steady-state audio */
        float mean = 0.0f;
        for (int i = 0; i < ALIAS_N; i++) mean += mono[4410 + i];
        mean /= (float)ALIAS_N;
        for (int i = 0; i < ALIAS_N; i++) {
            float w = 0.5f - 0.5f * cosf(6.28318530717959f * (float)i / (float)(ALIAS_N - 1));
            fft_re[i] = (mono[4410 + i] - mean) * w;
            fft_im[i] = 0.0f;
        }
        fft_radix2(fft_re, fft_im, ALIAS_N);

        /* Fundamental at ~5061.5 Hz */
        float f0 = 5000.0f * 1.0123f;
        int bin0 = (int)(f0 * (float)ALIAS_N / 44100.0f + 0.5f);
        float p0 = 0.0f;
        for (int b = bin0 - 3; b <= bin0 + 3; b++) {
            float p = fft_re[b] * fft_re[b] + fft_im[b] * fft_im[b];
            if (p > p0) p0 = p;
        }

        /* Check sidebands at multiples of 1378.125 Hz (block rate = 44100 / 32) */
        float max_sb_db = -120.0f;
        for (int k = -6; k <= 6; k++) {
            if (k == 0) continue;
            float fsb = f0 + (float)k * (44100.0f / 32.0f);
            if (fsb < 50.0f || fsb > 21000.0f) continue;
            int bsb = (int)(fsb * (float)ALIAS_N / 44100.0f + 0.5f);
            float psb = 0.0f;
            for (int b = bsb - 3; b <= bsb + 3; b++) {
                if (b >= 0 && b < ALIAS_N / 2) {
                    float p = fft_re[b] * fft_re[b] + fft_im[b] * fft_im[b];
                    if (p > psb) psb = p;
                }
            }
            float sb_db = 10.0f * log10f((psb > 1e-12f ? psb : 1e-12f) / (p0 > 1e-12f ? p0 : 1e-12f));
            if (sb_db > max_sb_db) max_sb_db = sb_db;
        }
        checkf(max_sb_db <= -60.0f, "sample: non-dyadic ratio 1.0123 1378 Hz sidebands <= -60 dB", max_sb_db, -60.0f);
    }

    /* --- Invariant 2: Pitch +/- 1 cent --- */
    {
        const param_set_t ps[] = {
            { SMP_PARAM_SAMPLE, (float)id_sine },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
            { SMP_PARAM_RELEASE, 0.1f },
        };
        render_note(smp, 69, 1.0f, ps, (int)(sizeof ps / sizeof ps[0]), 44100, -1);
        float f0 = estimate_f0(mono + PITCH_START, PITCH_LEN, 440.0f);
        float cents = 1200.0f * log2f(f0 / 440.0f);
        checkf(fabsf(cents) <= 1.0f, "sample: pitch within 1 cent at root", cents, 0.0f);

        render_note(smp, 81, 1.0f, ps, (int)(sizeof ps / sizeof ps[0]), 44100, -1);
        f0 = estimate_f0(mono + PITCH_START, PITCH_LEN, 880.0f);
        cents = 1200.0f * log2f(f0 / 880.0f);
        checkf(fabsf(cents) <= 1.0f, "sample: pitch within 1 cent at +12 st", cents, 0.0f);

        render_note(smp, 57, 1.0f, ps, (int)(sizeof ps / sizeof ps[0]), 44100, -1);
        f0 = estimate_f0(mono + PITCH_START, PITCH_LEN, 220.0f);
        cents = 1200.0f * log2f(f0 / 220.0f);
        checkf(fabsf(cents) <= 1.0f, "sample: pitch within 1 cent at -12 st", cents, 0.0f);

        const param_set_t ps_tune[] = {
            { SMP_PARAM_SAMPLE, (float)id_sine },
            { SMP_PARAM_TUNE, 3.0f },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
            { SMP_PARAM_RELEASE, 0.1f },
        };
        float expected = 440.0f * exp2f(3.0f / 12.0f);
        render_note(smp, 69, 1.0f, ps_tune, (int)(sizeof ps_tune / sizeof ps_tune[0]), 44100, -1);
        f0 = estimate_f0(mono + PITCH_START, PITCH_LEN, expected);
        cents = 1200.0f * log2f(f0 / expected);
        checkf(fabsf(cents) <= 1.0f, "sample: pitch within 1 cent with tune", cents, 0.0f);
    }

    /* --- Invariant 3: Level +/- 0.5 dB at root note --- */
    {
        const param_set_t ps[] = {
            { SMP_PARAM_SAMPLE, (float)id_sine },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
            { SMP_PARAM_RELEASE, 0.1f },
            { SMP_PARAM_LEVEL, 1.0f },
        };
        render_note(smp, 69, 1.0f, ps, (int)(sizeof ps / sizeof ps[0]), 44100, -1);
        float db = rms_db(LEVEL_START, LEVEL_END);
        float err = fabsf(db - (-13.9794f));
        checkf(err <= 0.5f, "sample: level within 0.5 dB at root note", db, -13.9794f);
    }

    /* --- Invariant 4: No clicks at loop points (crossfade) --- */
    {
        const param_set_t ps_no_xfade[] = {
            { SMP_PARAM_SAMPLE, (float)id_loop },
            { SMP_PARAM_LOOP_MODE, 1.0f },
            { SMP_PARAM_LOOP_XFADE, 0.0f },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
            { SMP_PARAM_LEVEL, 1.0f },
        };
        render_note(smp, 60, 1.0f, ps_no_xfade, (int)(sizeof ps_no_xfade / sizeof ps_no_xfade[0]), 10000, -1);
        float max_jump_raw = 0.0f;
        for (int i = 1; i < 10000; i++) {
            float d = fabsf(mono[i] - mono[i - 1]);
            if (d > max_jump_raw) max_jump_raw = d;
        }
        check(max_jump_raw > 0.3f, "sample: loop without xfade has discontinuity");

        const param_set_t ps_xfade[] = {
            { SMP_PARAM_SAMPLE, (float)id_loop },
            { SMP_PARAM_LOOP_MODE, 1.0f },
            { SMP_PARAM_LOOP_XFADE, 0.1f },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
        };
        render_note(smp, 60, 1.0f, ps_xfade, (int)(sizeof ps_xfade / sizeof ps_xfade[0]), 10000, -1);
        float max_jump_xfade = 0.0f;
        for (int i = 1; i < 10000; i++) {
            float d = fabsf(mono[i] - mono[i - 1]);
            if (d > max_jump_xfade) max_jump_xfade = d;
        }
        checkf(max_jump_xfade <= 0.05f, "sample: no clicks at loop points with crossfade", max_jump_xfade, 0.05f);
    }

    /* --- Invariant 5: 16 slices per sample, the SLICE knob picks one --- */
    {
        int all_slices_ok = 1;
        for (int s = 0; s < 16; s++) {
            int note = 60;
            const param_set_t ps_one[] = {
                { SMP_PARAM_SAMPLE, (float)id_slice },
                { SMP_PARAM_SLICE, (float)(s + 1) },
                { SMP_PARAM_ATTACK, 0.001f },
                { SMP_PARAM_SUSTAIN, 1.0f },
            };
            render_note(smp, note, 1.0f, ps_one, (int)(sizeof ps_one / sizeof ps_one[0]), 1000, -1);
            float f_expected = 200.0f + 100.0f * (float)s;
            float f_est = estimate_f0(mono + 64, 512, f_expected);
            float cents = 1200.0f * log2f(f_est / f_expected);
            if (fabsf(cents) > 5.0f) {
                all_slices_ok = 0;
            }
        }
        check(all_slices_ok, "sample: SLICE 1..16 each play their own chunk");
    }

    /* --- Invariant 5b: overview populated + START..END -> CHOP -> SLICE --- */
    {
        const sample_entry_t *e_sine = sample_pool_get(id_sine);
        int nz = 0;

        for (int col = 0; col < SAMPLE_OVERVIEW_COLS; col++)
            if (e_sine && e_sine->overview[col] > 0) nz++;
        check(nz == SAMPLE_OVERVIEW_COLS,
              "sample: 128-bin peak overview populated on load");

        const param_set_t ps_s1[] = {
            { SMP_PARAM_SAMPLE, (float)id_slice },
            { SMP_PARAM_START, 0.25f },
            { SMP_PARAM_END, 0.75f },
            { SMP_PARAM_AUTO_SLICE, (float)SMP_AUTO_4EQ },
            { SMP_PARAM_SLICE, 1.0f },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
        };
        render_note(smp, 60, 1.0f, ps_s1, (int)(sizeof ps_s1 / sizeof ps_s1[0]), 1000, -1);
        float f1 = estimate_f0(mono + 64, 512, 600.0f);

        const param_set_t ps_s4[] = {
            { SMP_PARAM_SAMPLE, (float)id_slice },
            { SMP_PARAM_START, 0.25f },
            { SMP_PARAM_END, 0.75f },
            { SMP_PARAM_AUTO_SLICE, (float)SMP_AUTO_4EQ },
            { SMP_PARAM_SLICE, 4.0f },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
        };
        render_note(smp, 60, 1.0f, ps_s4, (int)(sizeof ps_s4 / sizeof ps_s4[0]), 1000, -1);
        float f4 = estimate_f0(mono + 64, 512, 1200.0f);

        check(fabsf(f1 - 600.0f) < 20.0f && fabsf(f4 - 1200.0f) < 20.0f,
              "sample: CHOP/SLICE operate inside global START..END");
    }

    /* --- Invariant 5c: 2-grain granular freeze, one-shot, and scatter --- */
    {
        /* 1. Freeze (SCAN = 0) sustains finite non-zero audio past sample end. */
        engine_config_t cfg;
        engine_config_defaults(&cfg);
        cfg.max_voices = 4;
        cfg.track_type[0] = (uint8_t)smp;
        cfg.track_polyphony[0] = 4;
        cfg.track_volume[0] = 0.9f;
        engine_init(&eng, &cfg);
        engine_param(&eng, 0, SMP_PARAM_SAMPLE, (float)id_sine);
        engine_param(&eng, 0, SMP_PARAM_GRAIN_SIZE, 0.25f);
        engine_param(&eng, 0, SMP_PARAM_GRAIN_SCAN, 0.0f);
        engine_param(&eng, 0, SMP_PARAM_ATTACK, 0.001f);
        engine_param(&eng, 0, SMP_PARAM_SUSTAIN, 1.0f);
        engine_flush_params(&eng);
        engine_note_on(&eng, 0, 60, 1.0f);

        float pk = 0.0f;
        int finite_ok = 1;
        for (int b = 0; b < 200; b++) {
            engine_render(&eng, left, right, BLK);
            for (int i = 0; i < BLK; i++) {
                if (!isfinite(left[i]) || !isfinite(right[i])) finite_ok = 0;
                float a = fabsf(left[i]);
                if (b > 150 && a > pk) pk = a;
            }
        }
        check(finite_ok && pk > 0.01f && engine_active_voices(&eng) == 1,
              "sample grain: SCAN=0 freezes cleanly and stays active");

        /* 2. One-shot (LOOP=OFF, SCAN=1.0) completes after scanning region. */
        engine_init(&eng, &cfg);
        engine_param(&eng, 0, SMP_PARAM_SAMPLE, (float)id_sine);
        engine_param(&eng, 0, SMP_PARAM_LOOP_MODE, (float)SMP_LOOP_OFF);
        engine_param(&eng, 0, SMP_PARAM_START, 0.0f);
        engine_param(&eng, 0, SMP_PARAM_END, 0.1f);
        engine_param(&eng, 0, SMP_PARAM_GRAIN_SIZE, 0.2f);
        engine_param(&eng, 0, SMP_PARAM_GRAIN_SCAN, 1.0f);
        engine_param(&eng, 0, SMP_PARAM_ATTACK, 0.001f);
        engine_param(&eng, 0, SMP_PARAM_SUSTAIN, 1.0f);
        engine_flush_params(&eng);
        engine_note_on(&eng, 0, 60, 1.0f);
        for (int b = 0; b < 400; b++) {
            engine_render(&eng, left, right, BLK);
            for (int i = 0; i < BLK; i++)
                if (!isfinite(left[i]) || !isfinite(right[i])) finite_ok = 0;
        }
        check(finite_ok && engine_active_voices(&eng) == 0,
              "sample grain: LOOP=OFF one-shot finishes after scanning");

        /* 3. SPRAY + JITTER + SHAPE with LOOP=PPONG stay finite & bounded. */
        engine_init(&eng, &cfg);
        engine_param(&eng, 0, SMP_PARAM_SAMPLE, (float)id_rich);
        engine_param(&eng, 0, SMP_PARAM_LOOP_MODE, (float)SMP_LOOP_PPONG);
        engine_param(&eng, 0, SMP_PARAM_GRAIN_SIZE, 0.35f);
        engine_param(&eng, 0, SMP_PARAM_GRAIN_SCAN, 1.5f);
        engine_param(&eng, 0, SMP_PARAM_GRAIN_SPRAY, 0.5f);
        engine_param(&eng, 0, SMP_PARAM_GRAIN_JITTER, 0.5f);
        engine_param(&eng, 0, SMP_PARAM_GRAIN_SHAPE, 0.75f);
        engine_flush_params(&eng);
        engine_note_on(&eng, 0, 60, 1.0f);
        float max_amp = 0.0f;
        for (int b = 0; b < 200; b++) {
            engine_render(&eng, left, right, BLK);
            for (int i = 0; i < BLK; i++) {
                if (!isfinite(left[i]) || !isfinite(right[i])) finite_ok = 0;
                if (fabsf(left[i]) > max_amp) max_amp = fabsf(left[i]);
            }
        }
        check(finite_ok && max_amp > 0.01f && max_amp < 4.0f,
              "sample grain: SPRAY+JITTER+SHAPE finite and bounded");

        /* 4. Grain 1 fires cleanly at SHAPE=1.0 (duty=0.25) and mid-note shrink stays bounded. */
        engine_init(&eng, &cfg);
        engine_param(&eng, 0, SMP_PARAM_SAMPLE, (float)id_sine);
        engine_param(&eng, 0, SMP_PARAM_LOOP_MODE, (float)SMP_LOOP_FWD);
        engine_param(&eng, 0, SMP_PARAM_GRAIN_SIZE, 0.01f); /* ~17 ms -> ~765 frames */
        engine_param(&eng, 0, SMP_PARAM_GRAIN_SCAN, 1.0f);
        engine_param(&eng, 0, SMP_PARAM_GRAIN_SHAPE, 1.0f); /* duty = 0.25 */
        engine_param(&eng, 0, SMP_PARAM_ATTACK, 0.001f);
        engine_param(&eng, 0, SMP_PARAM_SUSTAIN, 1.0f);
        engine_flush_params(&eng);
        engine_note_on(&eng, 0, 60, 1.0f);
        float g1_pk = 0.0f;
        for (int b = 0; b < 30; b++) {
            if (b == 20) {
                /* Narrow region mid-note while grain_scan is far ahead. */
                engine_param(&eng, 0, SMP_PARAM_START, 0.0f);
                engine_param(&eng, 0, SMP_PARAM_END, 0.02f);
                engine_flush_params(&eng);
            }
            engine_render(&eng, left, right, BLK);
            for (int i = 0; i < BLK; i++) {
                if (!isfinite(left[i]) || !isfinite(right[i])) finite_ok = 0;
                /* Blocks 12..17 are Grain 1's first cycle (Grain 0 silent at duty=0.25). */
                if (b >= 12 && b <= 17 && fabsf(left[i]) > g1_pk) g1_pk = fabsf(left[i]);
            }
        }
        check(finite_ok && g1_pk > 0.01f,
              "sample grain: Grain 1 fires at duty=0.25 and mid-note shrink is safe");
    }

    /* --- Invariant 6: Choke groups cut within <= 2 ms --- */
    {
        engine_config_t cfg;
        engine_config_defaults(&cfg);
        cfg.max_voices = 8;
        cfg.track_type[0] = (uint8_t)smp;
        cfg.track_polyphony[0] = 8;
        cfg.track_volume[0] = 0.8f;
        engine_init(&eng, &cfg);

        engine_param(&eng, 0, SMP_PARAM_SAMPLE, (float)id_sine);
        engine_param(&eng, 0, SMP_PARAM_CHOKE, 1.0f);
        engine_param(&eng, 0, SMP_PARAM_ATTACK, 0.001f);
        engine_param(&eng, 0, SMP_PARAM_SUSTAIN, 1.0f);

        engine_note_on(&eng, 0, 60, 1.0f);
        for (int b = 0; b < 100; b++) engine_render(&eng, left, right, BLK);
        check(engine_active_voices(&eng) == 1, "choke: voice 1 active");

        engine_note_on(&eng, 0, 62, 1.0f);
        for (int b = 0; b < 4; b++) engine_render(&eng, left, right, BLK);
        check(engine_active_voices(&eng) == 1, "choke: voice 1 silenced within 2 ms");
    }

    /* --- Invariant 7: Cross-engine isolation --- */
    {
        engine_config_t cfg;
        engine_config_defaults(&cfg);
        cfg.max_voices = 16;
        int sub = engine_type_find("wavetable");
        cfg.track_type[0] = (uint8_t)sub;
        cfg.track_type[1] = (uint8_t)smp;
        cfg.track_polyphony[0] = 8;
        cfg.track_polyphony[1] = 8;
        cfg.track_volume[0] = 1.0f;
        cfg.track_pan[0] = -1.0f;
        cfg.track_volume[1] = 1.0f;
        cfg.track_pan[1] = 1.0f;

        engine_init(&eng, &cfg);
        engine_note_on(&eng, 0, 60, 0.8f);
        float sub_alone[1024];
        for (int b = 0; b < 32; b++) {
            engine_render(&eng, left, right, BLK);
            for (int i = 0; i < BLK; i++) sub_alone[b * BLK + i] = left[i];
        }

        engine_init(&eng, &cfg);
        engine_param(&eng, 1, SMP_PARAM_SAMPLE, (float)id_rich);
                engine_param(&eng, 1, SMP_PARAM_CHOKE, 2.0f);
        engine_flush_params(&eng);
        engine_note_on(&eng, 0, 60, 0.8f);
        engine_note_on(&eng, 1, 64, 0.9f);

        float sub_with_sample[1024];
        for (int b = 0; b < 32; b++) {
            if (b == 8) engine_note_on(&eng, 1, 67, 0.9f);
            engine_render(&eng, left, right, BLK);
            for (int i = 0; i < BLK; i++) sub_with_sample[b * BLK + i] = left[i];
        }

        int bit_ident = 1;
        for (int i = 0; i < 1024; i++) {
            if (fbits(sub_alone[i]) != fbits(sub_with_sample[i])) {
                bit_ident = 0;
                break;
            }
        }
        check(bit_ident, "sample: cross-engine wavetable bit-identical");
    }

    /* --- Invariant 8: Stereo-to-mono fold during copy --- */
    {
        static int16_t stereo_pcm[2048];
        for (int i = 0; i < 1024; i++) {
            stereo_pcm[i * 2]     = 10000; /* L */
            stereo_pcm[i * 2 + 1] = 20000; /* R */
        }
        int id_stereo = sample_pool_add(stereo_pcm, 1024, 2, 44100.0f, 60);
        check(id_stereo >= 0, "sample: add stereo sample");

        const param_set_t ps_stereo[] = {
            { SMP_PARAM_SAMPLE, (float)id_stereo },
            { SMP_PARAM_ATTACK, 0.001f },
            { SMP_PARAM_SUSTAIN, 1.0f },
            { SMP_PARAM_LEVEL, 1.0f },
        };
        render_note(smp, 60, 1.0f, ps_stereo, (int)(sizeof ps_stereo / sizeof ps_stereo[0]), 256, -1);
        /* Expected mono level: (10000 + 20000) / 2 = 15000 / 32768 * 0.8 * sqrt(0.5) */
        float expected_val = (15000.0f / 32768.0f) * 0.8f * sqrtf(0.5f);
        float err = fabsf(mono[128] - expected_val);
        checkf(err <= 0.01f, "sample: stereo folded to (L+R)/2 mono", mono[128], expected_val);
    }

    /* --- Invariant 9: True stereo channel separation --- */
    {
        static int16_t dual_pcm[2048];
        for (int i = 0; i < 1024; i++) {
            dual_pcm[i * 2]     = 16384; /* L = 0.5 */
            dual_pcm[i * 2 + 1] = 0;     /* R = 0.0 */
        }
        int id_dual = sample_pool_add(dual_pcm, 1024, 2, 44100.0f, 60);
        check(id_dual >= 0, "sample: add stereo dual sample");

        const engine_vtable_t *vt = &engine_sample;
        _Alignas(16) uint8_t vstate[ENGINE_MAX_VOICE_BYTES];
        vt->init(vstate, 44100.0f, 1);

        float p[SMP_PARAM_COUNT] = { 0 };
        p[SMP_PARAM_SAMPLE] = (float)id_dual;
        p[SMP_PARAM_ATTACK] = 0.001f;
        p[SMP_PARAM_SUSTAIN] = 1.0f;
        p[SMP_PARAM_LEVEL] = 1.0f;

        vt->note_on(vstate, NULL, p, 60, 1.0f, 0);

        float out_l[32] = { 0 };
        float out_r[32] = { 0 };
        /* Render 2 blocks: block 0 completes attack, block 1 is full sustain */
        vt->prepare(vstate, 32, p);
        sample_render_stereo(vstate, out_l, out_r, 32, p);
        vt->prepare(vstate, 32, p);
        sample_render_stereo(vstate, out_l, out_r, 32, p);

        float max_l = 0.0f, max_r = 0.0f;
        for (int i = 0; i < 32; i++) {
            if (fabsf(out_l[i]) > max_l) max_l = fabsf(out_l[i]);
            if (fabsf(out_r[i]) > max_r) max_r = fabsf(out_r[i]);
        }
        checkf(max_l > 0.45f, "sample: true stereo L channel active", max_l, 0.5f);
        checkf(max_r == 0.0f, "sample: true stereo R channel silent (complete separation)", max_r, 0.0f);
    }

    /* --- Invariant 10: the drum engine is eight models, no kit/sample --- */
    {
        check(DRUM_MODEL_COUNT == 8, "drums2: eight models");
        check(strcmp(drum_model_desc(DRUM_MODEL_C_HAT)->id_name, "C-HAT") == 0,
              "drums2: C-HAT id name");
        check(strcmp(drum_model_desc(DRUM_MODEL_FM_PERC)->id_name,
                     "FM PERC") == 0, "drums2: FM PERC id name");
        for (int m = 0; m < DRUM_MODEL_COUNT; m++) {
            float defs[DRUM_PARAM_COUNT];

            drum_model_defaults(m, defs);
            check(defs[DRUM_PARAM_MODEL] == (float)m,
                  "drums2: model defaults carry the model id");
            check(defs[DRUM_PARAM_BODY_DEC] > 0.0f &&
                  defs[DRUM_PARAM_NOISE_DEC] > 0.0f,
                  "drums2: model defaults have positive decays");
        }
        check(drum_param_desc(DRUM_PARAM_BODY_LVL) != NULL,
              "drums2: canonical parameter exists");
        check(drum_param_desc(DRUM_PARAM_COUNT) == NULL,
              "drums2: parameter table is exactly 30");
    }
}

/* The two pages' extremes must stay finite and inside the output limit, in
 * every combination that is reachable from the knobs. */
static void test_sample_modes(void)
{
    static int16_t pcm[4096];
    int smp = engine_type_find("sample");
    int slots[4];
    int i, lo, blk;

    sample_pool_reset();
    for (i = 0; i < 4096; i++)
        pcm[i] = (int16_t)((i * 53) & 0x7FFF);
    for (i = 0; i < 4; i++) slots[i] = sample_pool_add(pcm, 4096, 1, 44100.0f, 60);
    check(slots[0] >= 0 && slots[3] >= 0, "sample modes: four slots");

    {
        for (lo = 0; lo < 8; lo++) {
            const param_set_t ps[] = {
                { SMP_PARAM_SAMPLE, (float)slots[lo & 3] },
                { SMP_PARAM_SLICE, (lo & 1) ? 0.0f : 16.0f },
                { SMP_PARAM_TUNE, (lo & 2) ? 24.0f : -24.0f },
                { SMP_PARAM_FINE, (lo & 4) ? 100.0f : -100.0f },
                { SMP_PARAM_START, (lo & 1) ? 0.0f : 0.95f },
                { SMP_PARAM_END, (lo & 1) ? 1.0f : 0.05f },
                { SMP_PARAM_REVERSE, (float)(lo & 1) },
                { SMP_PARAM_LOOP_MODE, (float)(lo % 3) },
                { SMP_PARAM_LOOP_START, 0.0f },
                { SMP_PARAM_LOOP_END, 1.0f },
                { SMP_PARAM_LOOP_XFADE, 1.0f },
                { SMP_PARAM_AUTO_SLICE, (float)(lo % 5) },
                { SMP_PARAM_ECO, (float)(lo & 1) },
                { SMP_PARAM_LEVEL, (lo & 2) ? 1.0f : 0.0f },
                { SMP_PARAM_VEL_AMP, (lo & 4) ? 1.0f : 0.0f },
                { SMP_PARAM_VEL_START, (float)(lo & 1) },
                { SMP_PARAM_CHOKE, 16.0f },
            };
            int note = 36 + (lo * 7) % 60;

            render_note(smp, note, (lo & 1) ? 0.0f : 1.0f, ps,
                        (int)(sizeof ps / sizeof ps[0]), 512, 256);
            for (i = 0; i < 512; i++) {
                if (!isfinite(mono[i])) {
                    check(0, "sample modes: finite");
                    break;
                }
                if (fabsf(mono[i]) > 1.0f) {
                    check(0, "sample modes: output limit");
                    break;
                }
            }
        }
    }
    /* Pitch envelope at full depth stays finite too. */
    smp_env_set(0, SMP_ENV_PITCH, ENVX_A, 0.001f);
    smp_env_set(0, SMP_ENV_PITCH, ENVX_D, 0.05f);
    smp_env_set(0, SMP_ENV_PITCH, ENVX_S, 0.0f);
    for (blk = 0; blk < 3; blk++) {
        const param_set_t ps[] = {
            { SMP_PARAM_SAMPLE, (float)slots[0] },
        };

        render_note(smp, 84, 1.0f, ps, (int)(sizeof ps / sizeof ps[0]), 256, -1);
        for (i = 0; i < 256; i++) {
            if (!isfinite(mono[i])) {
                check(0, "sample modes: pitch env finite");
                break;
            }
        }
    }
    for (i = ENVX_A; i <= ENVX_HOLD; i++)
        smp_env_set(0, SMP_ENV_PITCH, i, 0.0f);

    /* MIX PAN is the one pan for a sample track: engine_set_pan moves the
     * L/R balance. */
    {
        engine_config_t cfg;
        float lp[2], rp[2];
        static const float set[2] = { 1.0f, -1.0f };     /* MIX pan */

        for (int k = 0; k < 2; k++) {
            engine_config_defaults(&cfg);
            cfg.max_voices = 4;
            cfg.track_type[0] = (uint8_t)smp;
            cfg.track_polyphony[0] = 4;
            cfg.track_volume[0] = 1.0f;
            engine_init(&eng, &cfg);
            engine_param(&eng, 0, SMP_PARAM_SAMPLE, (float)slots[0]);
            engine_param(&eng, 0, SMP_PARAM_LEVEL, 1.0f);
            engine_set_pan(&eng, 0, set[k]);
            engine_flush_params(&eng);
            engine_note_on(&eng, 0, 60, 1.0f);
            lp[k] = rp[k] = 0.0f;
            for (blk = 0; blk < 16; blk++) {
                engine_render(&eng, left, right, BLK);
                for (i = 0; i < BLK; i++) {
                    if (fabsf(left[i]) > lp[k]) lp[k] = fabsf(left[i]);
                    if (fabsf(right[i]) > rp[k]) rp[k] = fabsf(right[i]);
                }
            }
        }
        checkf(rp[0] > lp[0] * 4.0f, "sample: MIX PAN right places the voice right",
               rp[0], lp[0]);
        checkf(lp[1] > rp[1] * 4.0f, "sample: MIX PAN left places the voice left",
               lp[1], rp[1]);
    }

    /* AUTO-SLICE recomputes the current sample's markers from the knob. */
    {
        static const int want[4] = { 4, 8, 16, -1 };
        int id = slots[3];

        for (i = 0; i < 4; i++) {
            const param_set_t ps[] = {
                { SMP_PARAM_SAMPLE, (float)id },
                { SMP_PARAM_AUTO_SLICE, (float)(i + 1) },
                { SMP_PARAM_START, 0.0f },
                { SMP_PARAM_END, 1.0f },
            };

            sample_pool_get_mut(id)->auto_applied = 0xFFu;
            render_note(smp, 60, 1.0f, ps,
                        (int)(sizeof ps / sizeof ps[0]), 128, -1);
            if (want[i] > 0)
                check(sample_pool_get(id)->slice_count == want[i],
                      "sample: AUTO-SLICE equal count");
            else
                check(sample_pool_get(id)->slice_count >= 2,
                      "sample: AUTO-SLICE transient markers");
        }
    }
}


/* ------------------------------------------------------------------- main --- */

/* ------------------------------------------------- voice retarget invariants ---
 * The step sequencer's glide drives the per-voice cents ramp at
 * block rate.  Sweeping a voice across the whole note range must never emit
 * NaN/Inf or a denormal, and a released handle must leave no voice behind. */
static void test_retarget_invariants(void)
{
    static const char *names[2] = { "wavetable", "fm" };

    for (int n = 0; n < 2; n++) {
        engine_config_t cfg;
        uint32_t h;
        int nonfinite = 0, denorm = 0, peak_ok = 0;
        float pk = 0.0f;

        engine_config_defaults(&cfg);
        cfg.max_voices = 8;
        cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
        cfg.track_type[0] = (uint8_t)engine_type_find(names[n]);
        cfg.track_polyphony[0] = 8;
        if (cfg.track_type[0] == (uint8_t)-1) cfg.track_type[0] = 0;
        if (engine_init(&eng, &cfg) != 0) continue;
        engine_flush_params(&eng);
        h = engine_note_on_lane_cents(&eng, 0, 84, 0.9f, 0);
        check(h != ENGINE_VOICE_NONE, "retarget invariants: handle");
        /* Glide all the way down, then back up. */
        for (int b = 0; b < 600; b++) {
            engine_render(&eng, left, right, BLK);
            for (int i = 0; i < BLK; i++) {
                float a = fabsf(left[i]);

                if (a > pk) pk = a;
                if (!isfinite(left[i]) || !isfinite(right[i])) nonfinite = 1;
                if (a > 0.0f && a < 1.0e-20f) denorm = 1;
            }
            if (b == 100)
                (void)engine_voice_retarget(&eng, h, 24, 0, 400);
            if (b == 400)
                (void)engine_voice_retarget(&eng, h, 84, 0, 400);
        }
        check(!nonfinite, "retarget invariants: finite across the range");
        check(!denorm, "retarget invariants: no denormal");
        check(pk > 0.001f, "retarget invariants: the voice still sounds");
        peak_ok = engine_active_voices(&eng) == 1;
        check(peak_ok, "retarget invariants: still one voice");
        engine_voice_release(&eng, h);
        for (int b = 0; b < 4410; b++) engine_render(&eng, left, right, BLK);
        {
            char what[80];

            snprintf(what, sizeof what,
                     "%s: retarget invariants: release ends the voice",
                     names[n]);
            check(engine_active_voices(&eng) == 0, what);
        }
    }

    /* Glide duration accuracy (Issue #2 engine fix): both retarget and
     * glide_from must scale blocks by ENGINE_BLOCK_FRAMES (32 host / 64 PLAY)
     * and support long synced glides up to 0xFFFF blocks (e.g. 12,000 ms for
     * 4 bars at 80 BPM / 48,000 ms for 4 bars at 20 BPM on PLAY). */
    {
        static const uint16_t ms_cases[4] = { 100u, 250u, 1000u, 12000u };
        float gl[ENGINE_BLOCK_FRAMES], gr[ENGINE_BLOCK_FRAMES];
        engine_config_t cfg;

        engine_config_defaults(&cfg);
        cfg.sample_rate = SR;
        cfg.max_voices = 8;
        cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
        cfg.track_type[0] = (uint8_t)engine_type_find("wavetable");
        cfg.track_polyphony[0] = 8;
        check(engine_init(&eng, &cfg) == 0, "glide duration: init");
        engine_flush_params(&eng);

        for (int ci = 0; ci < 4; ci++) {
            uint16_t target_ms = ms_cases[ci];
            uint32_t h = engine_note_on_lane_cents(&eng, 0, 48, 0.9f, 0);
            uint32_t slot = h & 0xFFFFu;
            uint32_t want_blocks =
                (uint32_t)(((uint64_t)44100u * (uint64_t)target_ms) /
                           (uint64_t)ENGINE_BLOCK_FRAMES) / 1000u;
            uint32_t got_blocks;
            float actual_ms;

            check(h != ENGINE_VOICE_NONE, "glide duration: retarget handle");
            check(engine_voice_retarget(&eng, h, 60, 0, target_ms) == 0,
                  "glide duration: retarget ok");
            got_blocks = eng.voices[slot].cents_blocks;
            check(got_blocks == want_blocks,
                  "glide duration: retarget block count matches ENGINE_BLOCK_FRAMES");

            /* Render short cases to completion and verify elapsed ms. */
            if (target_ms <= 1000u) {
                uint32_t rendered = 0u;
                while (eng.voices[slot].cents_blocks > 0u && rendered < 4000u) {
                    engine_render(&eng, gl, gr, ENGINE_BLOCK_FRAMES);
                    rendered++;
                }
                actual_ms = (float)(rendered * ENGINE_BLOCK_FRAMES) *
                            1000.0f / SR;
                checkf(fabsf(actual_ms - (float)target_ms) <= 2.0f,
                       "glide duration: retarget elapsed ms within 2 ms",
                       actual_ms, (float)target_ms);
                check(eng.voices[slot].pitch_applied == 0,
                      "glide duration: retarget lands on target cents");
            }
            engine_voice_release(&eng, h);
            engine_all_notes_off(&eng);
            for (int b = 0; b < 64; b++)
                engine_render(&eng, gl, gr, ENGINE_BLOCK_FRAMES);

            /* Same check for engine_voice_glide_from(). */
            h = engine_note_on_lane_cents(&eng, 0, 60, 0.9f, 0);
            slot = h & 0xFFFFu;
            check(h != ENGINE_VOICE_NONE, "glide duration: glide_from handle");
            check(engine_voice_glide_from(&eng, h, 48, 0, target_ms) == 0,
                  "glide duration: glide_from ok");
            got_blocks = eng.voices[slot].cents_blocks;
            check(got_blocks == want_blocks,
                  "glide duration: glide_from block count matches ENGINE_BLOCK_FRAMES");
            if (target_ms <= 1000u) {
                uint32_t rendered = 0u;
                while (eng.voices[slot].cents_blocks > 0u && rendered < 4000u) {
                    engine_render(&eng, gl, gr, ENGINE_BLOCK_FRAMES);
                    rendered++;
                }
                actual_ms = (float)(rendered * ENGINE_BLOCK_FRAMES) *
                            1000.0f / SR;
                checkf(fabsf(actual_ms - (float)target_ms) <= 2.0f,
                       "glide duration: glide_from elapsed ms within 2 ms",
                       actual_ms, (float)target_ms);
                check(eng.voices[slot].pitch_applied == 0,
                      "glide duration: glide_from lands on target cents");
            }
            engine_voice_release(&eng, h);
            engine_all_notes_off(&eng);
            for (int b = 0; b < 64; b++)
                engine_render(&eng, gl, gr, ENGINE_BLOCK_FRAMES);
        }

        /* Max uint16_t glide (65535 ms) clamps cleanly to <= 0xFFFF blocks
         * without 32-bit overflow (> 0x7FFF, exercising widened clamp). */
        {
            uint32_t h = engine_note_on_lane_cents(&eng, 0, 48, 0.9f, 0);
            uint32_t slot = h & 0xFFFFu;
            uint32_t raw =
                (uint32_t)(((uint64_t)44100u * 65535ull) /
                           (uint64_t)ENGINE_BLOCK_FRAMES) / 1000u;
            uint16_t want = raw > 0xFFFFu ? 0xFFFFu : (uint16_t)raw;

            check(engine_voice_retarget(&eng, h, 60, 0, 65535u) == 0,
                  "glide duration: 65535 ms retarget ok");
            check(eng.voices[slot].cents_blocks == want &&
                  eng.voices[slot].cents_blocks > 0x7FFFu,
                  "glide duration: widened 0xFFFF clamp active");
            engine_all_notes_off(&eng);
        }
    }
}

/* MOD: every source and destination stays finite, clamped and denormal-free
 * under extreme settings.  The block-rate applier may add M_d to a
 * 0..1 base, so [-1,1] is the contract. */
static void test_mod_matrix(void)
{
    float out[MOD_DEST_COUNT];
    mod_lfo_cfg_t lc;
    mod_env_cfg_t ec;
    int t, i, d;

    mod_init(SR, 0x51A7u);
    mod_set_bpm(300.0f);
    memset(&lc, 0, sizeof lc);
    lc.shape = (uint8_t)MOD_LFO_RND;
    lc.rate_mode = (uint8_t)MOD_RATE_HZ;
    lc.rate_hz = MOD_LFO_RATE_MAX;
    lc.fade_ms = MOD_LFO_FADE_MAX_MS;
    lc.retrig = (uint8_t)MOD_RETRIG_NOTE;
    for (t = 0; t < MOD_TRACKS; t++)
        for (i = 0; i < 4; i++) (void)mod_lfo_cfg_set(t, i, &lc);
    memset(&ec, 0, sizeof ec);
    ec.a_ms = MOD_ENV_ATTACK_MIN_MS;
    ec.d_ms = MOD_ENV_DECAY_MAX_MS;
    ec.s = 0.0f;
    ec.r_ms = MOD_ENV_RELEASE_MAX_MS;
    ec.shape = (uint8_t)MOD_ENV_EXP;
    ec.trig = (uint8_t)MOD_TRIG_LEGATO;
    ec.loop = MOD_ENV_LOOP_AD;
    for (t = 0; t < MOD_TRACKS; t++)
        for (i = 0; i < 2; i++) (void)mod_env_cfg_set(t, i, &ec);

    for (i = 0; i < 1200; i++) {
        if ((i % 3) == 0)
            for (t = 0; t < MOD_TRACKS; t++) mod_note_on(t);
        if ((i % 11) == 0)
            for (t = 0; t < MOD_TRACKS; t++) mod_note_off(t);
        if ((i % 96) == 0) mod_bar();
        (void)mod_block();
        for (t = 0; t < MOD_TRACKS; t++) {
            if ((i % 5) == 0) mod_step(t, i % 16, 16);
            mod_eval_track(t, out);
            for (d = 0; d < (int)MOD_DEST_COUNT; d++) {
                float v = out[d];

                if (!isfinite(v) || v < -1.0f || v > 1.0f ||
                    (v != 0.0f && fabsf(v) < 1e-30f)) {
                    check(0, "MOD destination finite, clamped, no denormal");
                    return;
                }
            }
            for (d = 0; d < MOD_SRC_COUNT; d++) {
                float v = mod_source(t, d);

                if (!isfinite(v) || v < -1.0f || v > 1.0f ||
                    (v != 0.0f && fabsf(v) < 1e-30f)) {
                    check(0, "MOD source finite, in range, no denormal");
                    return;
                }
            }
        }
    }
    check(1, "MOD extreme settings stay finite, clamped and denormal-free");
}

int main(void)
{
    test_softclip();
    test_pitch();
    test_symmetry();
    test_envelopes();
    test_alias();
    test_level();
    test_open_level();
    test_drums();
    test_drums2();
    test_kick_spectral_purity();
    test_sample();
    test_sample_modes();
    test_retarget_invariants();
    test_mod_matrix();

    printf("%d invariant checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
