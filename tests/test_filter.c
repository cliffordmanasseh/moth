/* FILTER page DSP: the per-track stage in isolation and through the engine.
 *
 * Every check uses an offline render (no board), the same strict float flags
 * as the firmware, and fixed settings: the comb teeth spacing is measured by
 * autocorrelation, the polarity shift by the sign of the one-period
 * correlation, the routing by pairwise difference, the damper by the tail
 * energy after key-off, and MORPH by the LP/BP/HP energy split. */

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "engine/dsp_filter.h"
#include "engine/engine.h"
#include "rt/fastmath.h"

static int checks, fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

#define N 4096
static float s_a[N];
static float s_b[N];

static void clear_buf(float *b)
{
    memset(b, 0, (size_t)N * sizeof(float));
}

static float rms(const float *b, int from, int to)
{
    float s = 0.0f;
    int i;

    if (to > N) to = N;
    for (i = from; i < to; i++) s += b[i] * b[i];
    return s > 0.0f ? fast_sqrtf(s / (float)(to - from)) : 0.0f;
}

static float diff_energy(const float *a, const float *b)
{
    float s = 0.0f;
    int i;

    for (i = 0; i < N; i++) {
        float d = a[i] - b[i];

        s += d * d;
    }
    return s;
}

static int all_finite(const float *b)
{
    for (int i = 0; i < N; i++)
        if (!isfinite(b[i])) return 0;
    return 1;
}

static void neutral(float *p)
{
    dsp_filter_defaults(p);
    p[DSP_FILTER_CUTOFF] = 100.0f;
    p[DSP_FILTER_RESON] = 0.0f;
    p[DSP_FILTER_MORPH] = 0.0f;
    p[DSP_FILTER_DRIVE] = 0.0f;
    p[DSP_FILTER_SVF_KEY] = 0.0f;
    p[DSP_FILTER_HICUT] = 100.0f;
    p[DSP_FILTER_GATE] = 0.0f;
    p[DSP_FILTER_COMB_MIX] = 0.0f;
    p[DSP_FILTER_AP_RES] = 0.0f;
    p[DSP_FILTER_PM] = 0.0f;
    p[DSP_FILTER_ROUTE] = 0.0f;
}

static void one_impulse(dsp_filter_t *f, float *p, float *out)
{
    memset(f, 0, sizeof *f);
    dsp_filter_init(f, 0, 44100.0f);
    dsp_filter_set_params(f, p);
    dsp_filter_set_note(f, 60);
    dsp_filter_set_gate(f, 1);
    clear_buf(out);
    out[0] = 1.0f;
    dsp_filter_process(f, out, N);
}

/* Autocorrelation at a lag; positive for a reinforced fundamental. */
static float acf(const float *b, int lag)
{
    float s = 0.0f;

    for (int i = 0; i + lag < N; i++) s += b[i] * b[i + lag];
    return s;
}

static void test_bypass(void)
{
    static dsp_filter_t f;
    static float p[DSP_FILTER_PARAMS];
    float in[N];

    neutral(p);
    for (int i = 0; i < N; i++) in[i] = sinf((float)i * 0.031f) * 0.5f;
    one_impulse(&f, p, s_a);
    /* one_impulse puts an impulse in; do the real bypass comparison. */
    memset(&f, 0, sizeof f);
    dsp_filter_init(&f, 0, 44100.0f);
    dsp_filter_set_params(&f, p);
    memcpy(s_a, in, sizeof in);
    dsp_filter_process(&f, s_a, N);
    CHECK(memcmp(s_a, in, sizeof in) == 0,
          "neutral defaults are a true bit-exact bypass");
}

static void test_comb_teeth(void)
{
    static dsp_filter_t f;
    static float p[DSP_FILTER_PARAMS];
    float period = 44100.0f / 261.625565f;

    neutral(p);
    p[DSP_FILTER_COMB_MIX] = 100.0f;
    p[DSP_FILTER_DECAY] = 65.0f;
    p[DSP_FILTER_COMB_KEY] = 0.0f;    /* pitch independent of the note */
    one_impulse(&f, p, s_a);
    CHECK(all_finite(s_a), "comb output is finite");

    {
        int best = 0;
        float bv = -1.0f;

        for (int lag = 40; lag < 400; lag++) {
            float v = acf(s_a, lag);

            if (v > bv) { bv = v; best = lag; }
        }
        CHECK(best >= (int)(period - 4.0f) && best <= (int)(period + 4.0f),
              "comb teeth spacing is the expected 261.6 Hz period");
    }

    /* COMB KEY: one octave up halves the delay. */
    p[DSP_FILTER_COMB_KEY] = 100.0f;
    dsp_filter_set_note(&f, 72);
    dsp_filter_set_params(&f, p);
    dsp_filter_set_gate(&f, 1);
    clear_buf(s_b);
    s_b[0] = 1.0f;
    dsp_filter_process(&f, s_b, N);
    {
        int best = 0;
        float bv = -1.0f;

        for (int lag = 20; lag < 200; lag++) {
            float v = acf(s_b, lag);

            if (v > bv) { bv = v; best = lag; }
        }
        CHECK(best >= (int)(period * 0.5f) - 4 &&
              best <= (int)(period * 0.5f) + 4,
              "COMB KEY tracks the note: +12 st halves the line");
    }
}

static void test_decay_polarity(void)
{
    static dsp_filter_t f;
    static float p[DSP_FILTER_PARAMS];
    float period = 44100.0f / 261.625565f;
    int lag = (int)(period + 0.5f);

    neutral(p);
    p[DSP_FILTER_COMB_MIX] = 100.0f;
    p[DSP_FILTER_COMB_KEY] = 0.0f;
    p[DSP_FILTER_DECAY] = 65.0f;
    one_impulse(&f, p, s_a);
    CHECK(acf(s_a, lag) > 0.0f, "positive DECAY reinforces the fundamental");

    neutral(p);
    p[DSP_FILTER_COMB_MIX] = 100.0f;
    p[DSP_FILTER_COMB_KEY] = 0.0f;
    p[DSP_FILTER_DECAY] = -65.0f;
    one_impulse(&f, p, s_b);
    CHECK(acf(s_b, lag) < 0.0f,
          "negative DECAY inverts polarity: even harmonics cancel");
    CHECK(acf(s_b, lag * 2) > 0.0f,
          "negative DECAY reinforces the octave below");
    CHECK(acf(s_a, lag) > 0.0f && acf(s_b, lag) < 0.0f,
          "the two polarities are opposite at one period");
}

static void test_routes(void)
{
    static dsp_filter_t f;
    static float p[DSP_FILTER_PARAMS];

    neutral(p);
    p[DSP_FILTER_CUTOFF] = 55.0f;
    p[DSP_FILTER_RESON] = 40.0f;
    p[DSP_FILTER_COMB_MIX] = 80.0f;
    p[DSP_FILTER_DECAY] = 70.0f;
    p[DSP_FILTER_COMB_KEY] = 0.0f;
    /* SER and REV are two LTI blocks and therefore commute when nothing
     * modulates them; PM makes the comb time-varying, which is where the
     * order becomes audible (and is the only case that can differ). */
    p[DSP_FILTER_PM] = 60.0f;

    p[DSP_FILTER_ROUTE] = 0.0f;
    one_impulse(&f, p, s_a);
    p[DSP_FILTER_ROUTE] = 1.0f;
    one_impulse(&f, p, s_b);
    CHECK(diff_energy(s_a, s_b) > 1.0e-3f, "SER and REV render differently");

    p[DSP_FILTER_ROUTE] = 2.0f;
    one_impulse(&f, p, s_a);
    CHECK(diff_energy(s_a, s_b) > 1.0e-3f, "REV and PAR render differently");
    CHECK(all_finite(s_a), "PAR output is finite");
}

static void test_hicut_gate(void)
{
    static dsp_filter_t f;
    static float p[DSP_FILTER_PARAMS];
    float bright, dark;

    neutral(p);
    p[DSP_FILTER_COMB_MIX] = 100.0f;
    p[DSP_FILTER_DECAY] = 80.0f;
    p[DSP_FILTER_COMB_KEY] = 0.0f;
    p[DSP_FILTER_HICUT] = 100.0f;
    one_impulse(&f, p, s_a);
    bright = rms(s_a, 200, 2000);

    p[DSP_FILTER_HICUT] = 5.0f;      /* about 233 Hz */
    one_impulse(&f, p, s_b);
    dark = rms(s_b, 200, 2000);
    CHECK(dark < bright * 0.9f, "HI CUT damps the comb tail");

    /* GATE: the same line with the key up decays much faster. */
    neutral(p);
    p[DSP_FILTER_COMB_MIX] = 100.0f;
    p[DSP_FILTER_DECAY] = 85.0f;
    p[DSP_FILTER_COMB_KEY] = 0.0f;
    p[DSP_FILTER_GATE] = 100.0f;
    one_impulse(&f, p, s_a);
    memset(&f, 0, sizeof f);
    dsp_filter_init(&f, 0, 44100.0f);
    dsp_filter_set_params(&f, p);
    dsp_filter_set_gate(&f, 0);
    clear_buf(s_b);
    s_b[0] = 1.0f;
    dsp_filter_process(&f, s_b, N);
    CHECK(rms(s_b, 1200, 4000) < rms(s_a, 1200, 4000) * 0.5f,
          "GATE shortens the ring after key-off");
}

static float sine_rms(float hz, float morph)
{
    static dsp_filter_t f;
    static float p[DSP_FILTER_PARAMS];

    neutral(p);
    p[DSP_FILTER_CUTOFF] = 50.0f;    /* about 632 Hz */
    p[DSP_FILTER_MORPH] = morph;
    dsp_filter_init(&f, 0, 44100.0f);
    dsp_filter_set_params(&f, p);
    for (int i = 0; i < N; i++)
        s_a[i] = sinf(6.28318531f * hz * (float)i / 44100.0f);
    dsp_filter_process(&f, s_a, N);
    return rms(s_a, 1000, N);
}

static void test_morph(void)
{
    float lp_low = sine_rms(150.0f, 0.0f);
    float lp_high = sine_rms(4000.0f, 0.0f);
    float hp_low = sine_rms(150.0f, 100.0f);
    float hp_high = sine_rms(4000.0f, 100.0f);

    CHECK(lp_low > lp_high * 2.0f, "MORPH 0 is a low-pass");
    CHECK(hp_high > hp_low * 2.0f, "MORPH 100 is a high-pass");
}

static void test_stability(void)
{
    static dsp_filter_t f;
    static float p[DSP_FILTER_PARAMS];

    neutral(p);
    p[DSP_FILTER_CUTOFF] = 70.0f;
    p[DSP_FILTER_RESON] = 100.0f;
    p[DSP_FILTER_DRIVE] = 100.0f;
    p[DSP_FILTER_COMB_MIX] = 100.0f;
    p[DSP_FILTER_DECAY] = 100.0f;
    p[DSP_FILTER_GATE] = 0.0f;
    p[DSP_FILTER_AP_RES] = 100.0f;
    p[DSP_FILTER_AP_TUNE] = 100.0f;
    p[DSP_FILTER_PM] = 100.0f;
    p[DSP_FILTER_ROUTE] = 1.0f;
    one_impulse(&f, p, s_a);
    CHECK(all_finite(s_a), "RES 100 / DECAY 100 / PM 100 stays finite");
    CHECK(rms(s_a, 0, N) < 40.0f, "the feedback guards bound the level");
    for (int i = 0; i < N; i++) {
        if (s_a[i] > 32.0f || s_a[i] < -32.0f) {
            CHECK(0, "the line write guard holds the peak");
            break;
        }
    }
}

static void test_engine_stage(void)
{
    static engine_t e;
    static engine_config_t cfg;
    static float p[DSP_FILTER_PARAMS];
    static float l1[1024], r1[1024], l2[1024], r2[1024];
    uint32_t budget;

    engine_config_defaults(&cfg);
    cfg.max_voices = 8;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.track_polyphony[0] = 4;
    if (engine_init(&e, &cfg) != 0) { CHECK(0, "engine init"); return; }
    engine_set_type(&e, 0, ENGINE_ID_WAVETABLE);
    engine_note_on(&e, 0, 60, 0.9f);
    engine_render_raw(&e, l1, r1, 1024);

    engine_note_on(&e, 0, 60, 0.9f);
    neutral(p);
    p[DSP_FILTER_CUTOFF] = 55.0f;
    p[DSP_FILTER_RESON] = 60.0f;
    p[DSP_FILTER_COMB_MIX] = 90.0f;
    p[DSP_FILTER_DECAY] = 70.0f;
    engine_filter_apply(&e, 0, p);
    budget = e.budget_used;
    engine_render_raw(&e, l2, r2, 1024);
    CHECK(e.budget_used == budget,
          "the FILTER stage does not change the voice budget");
    {
        float d = 0.0f;

        for (int i = 0; i < 1024; i++) {
            float x = l1[i] - l2[i];

            d += x * x;
        }
        CHECK(d > 1.0e-4f, "the per-track stage changes the engine output");
        CHECK(isfinite(l2[0]) && isfinite(r2[1023]),
              "engine output stays finite with the filter active");
    }
}

/* audio-16: PM must never wrap read pointer past write head into stale ring audio. */
static void test_comb_pm_clamp(void)
{
    static float line[DSP_COMB2_LINE];
    dsp_comb2_t c;
    float buf[4] = { -1.0f, 0.0f, 0.0f, 0.0f };
    uint32_t i;

    dsp_comb2_init(&c, line, DSP_COMB2_LINE, 44100.0f);
    for (i = 0; i < DSP_COMB2_LINE; i++) line[i] = 10.0f;
    c.w = 500u;
    /* Clear recent 200 samples behind write head; leave stale +10.0 ahead of w. */
    for (i = 1; i <= 200u; i++) line[(c.w - i) & c.mask] = 0.0f;
    dsp_comb2_prepare(&c, 84.28f, 0.5f, 1.0f, 0.0f, 0.0f, 88.2f, 1.0f);
    dsp_comb2_process(&c, buf, 1u);
    CHECK(fabsf(buf[0]) < 1.0e-3f,
          "comb PM clamps delay >= 1.0 (never reads stale audio ahead of w)");
}

/* audio-17: track FILTER comb resonator tail must ring after last dry voice ends. */
static void test_comb_tail_rings(void)
{
    static engine_t e;
    engine_config_t cfg;
    float p[DSP_FILTER_PARAMS];
    float l[64], r[64];
    int b, ended = 0;
    float tail_rms = 0.0f;

    engine_config_defaults(&cfg);
    cfg.max_voices = 8;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.track_type[0] = (uint8_t)engine_type_find("drums2");
    cfg.track_polyphony[0] = 4;
    if (engine_init(&e, &cfg) != 0) { CHECK(0, "comb tail init"); return; }

    /* Short clicky kick into high-decay comb with GATE=0. */
    engine_param(&e, 0, 10, 0.02f); /* short BODY DEC */
    engine_param(&e, 0, 12, 0.02f); /* short NOISE DEC */
    neutral(p);
    p[DSP_FILTER_COMB_MIX] = 100.0f;
    p[DSP_FILTER_DECAY] = 95.0f;
    p[DSP_FILTER_GATE] = 0.0f;
    engine_filter_apply(&e, 0, p);
    engine_flush_params(&e);

    engine_note_on(&e, 0, 36, 1.0f);
    for (b = 0; b < 80; b++) {
        engine_render_raw(&e, l, r, 64);
        if (engine_active_voices(&e) == 0 && !ended) {
            ended = 1;
            /* Next block after dry voice finishes must still ring! */
            engine_render_raw(&e, l, r, 64);
            tail_rms = rms(l, 0, 64);
            break;
        }
    }
    CHECK(ended == 1, "dry drum voice finished");
    CHECK(tail_rms > 1.0e-3f,
          "track FILTER comb tail rings smoothly after last dry voice finishes");
}

/* audio-7 pt 1: dsp_tanh_approx matches Pade [3/2] cleanly with odd symmetry
 * and exact +/-1 saturation beyond +/-3 (both PLAY=0 and PLAY=1 paths). */
static void test_tanh_approx(void)
{
    float max_err = 0.0f;

    CHECK(dsp_tanh_approx(3.5f) == 1.0f, "dsp_tanh_approx saturates at +1.0");
    CHECK(dsp_tanh_approx(-3.5f) == -1.0f, "dsp_tanh_approx saturates at -1.0");
    CHECK(dsp_tanh_approx(0.0f) == 0.0f, "dsp_tanh_approx(0) == 0");
    for (int i = -3000; i <= 3000; i++) {
        float x = (float)i * 0.001f;
        float x2 = x * x;
        float ref = x * (27.0f + x2) / (27.0f + 9.0f * x2);
        float y = dsp_tanh_approx(x);
        float e = fabsf(y - ref);

        if (e > max_err) max_err = e;
        if (i > 0 && fabsf(y + dsp_tanh_approx(-x)) > 1.0e-7f) {
            CHECK(0, "dsp_tanh_approx odd symmetry");
            return;
        }
    }
    CHECK(max_err <= 3.0e-4f, "dsp_tanh_approx matches Pade [3/2] within 3e-4");
}

int main(void)
{
    test_bypass();
    test_comb_teeth();
    test_decay_polarity();
    test_routes();
    test_hicut_gate();
    test_morph();
    test_stability();
    test_engine_stage();
    test_comb_pm_clamp();
    test_comb_tail_rings();
    test_tanh_approx();
    printf("filter dsp: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
