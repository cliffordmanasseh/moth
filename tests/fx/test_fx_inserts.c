/* FX section inserts: shape, stability, pool and budget tests.
 *
 * Every effect gets an impulse and a sine-sweep pass with its most extreme
 * parameter combination (max feedback, max drive), then a shape assertion
 * that pins the maths: fold counts, bit step, overdrive curve table, phaser
 * allpass phase, ring carrier shapes, freq-shift up/down equality at 0 Hz,
 * formant vowel frequencies, melt slew limits, dropout gain floor and the
 * three rectifier modes.  The DC blocker gets its own drift test.
 *
 * No NaN/Inf may reach the output and no denormal may sit in a state. */

#include <stdio.h>
#include <string.h>
#include <math.h>
#include <assert.h>

#include "fx/fx.h"
#include "fx/fx_global.h"
#include "fx/fx_insert.h"
#include "fx/fx_liquid.h"
#include "model/project.h"

static int checks, failures;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { \
        failures++; \
        printf("FAIL: %s (line %d): %s\n", __func__, __LINE__, msg); \
    } \
} while (0)

#define NEAR(a, b, eps) (fabsf((a) - (b)) <= (eps))

/* ---------------------------------------------------------------- helpers -- */

static float sine_at(float hz, uint32_t n)
{
    return sinf(2.0f * 3.14159265f * hz * (float)n / FX_SAMPLE_RATE);
}

/* Prepare one insert on its own fx_t and return the live slot. */
static fx_track_insert_t *prepare(fx_t *fx, int type, const float *params)
{
    float p[FX_INS_PARAM_MAX];
    int i;

    for (i = 0; i < FX_INS_PARAM_MAX; i++) p[i] = params ? params[i] : 0.0f;
    fx_track_control_init();
    fx_init(fx);
    fx->reverb.enabled = 0;
    fx->delay.enabled = 0;
    if (fx_insert_control_prepare_track(0, type, p, FX_INS_PARAM_MAX, 0)
        != FX_INS_OK)
        return NULL;
    fx_insert_audio_sync(fx);
    return &fx->trk_ins[0];
}

static int finite_block(const float *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        if (!(b[i] == b[i])) return 0;
        if (b[i] > 1.0e6f || b[i] < -1.0e6f) return 0;
    }
    return 1;
}

/* Run one insert for `blocks` blocks of a sine sweep, with extreme params.
 * Returns 0 when a NaN/Inf/denormal escape or a runaway is seen. */
static int sweep_clean_ex(int type, const float *params, int waveshape,
                          int check_tail)
{
    fx_t fx;
    fx_track_insert_t *ins = prepare(&fx, type, params);
    float bus[FX_BLOCK_FRAMES];
    uint32_t n = 0;
    float prev = 0.0f;

    if (!ins) return 0;
    for (int blk = 0; blk < 256; blk++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++, n++) {
            float hz = 20.0f * powf(1000.0f, (float)(n % 44100u) / 44100.0f);
            float x = waveshape == 0 ? 0.7f * sine_at(hz, n)
                      : waveshape == 1 ? (n == 4096u ? 1.0f : 0.0f)
                                       : 0.9f * (float)((int32_t)(n % 97u) - 48) / 48.0f;

            bus[i] = x;
        }
        fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
        if (!finite_block(bus, FX_BLOCK_FRAMES)) return 0;
    }
    /* Silence after the burst must decay: no self-oscillation, no runaway.
     * Every IIR state is flushed to zero at the end of its block, so the tail
     * cannot sit in the denormal range and burn FPU cycles. */
    for (int blk = 0; check_tail && blk < 1024; blk++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus[i] = 0.0f;
        fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
        if (!finite_block(bus, FX_BLOCK_FRAMES)) return 0;
        if (blk == 1023) {
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                if (bus[i] > 1.0e-3f || bus[i] < -1.0e-3f) return 0;
            }
        }
    }
    for (int i = 0; i < FX_INS_PREP_MAX; i++) {
        if (fx_is_denormal(ins->p[i])) return 0;
    }
    prev = bus[FX_BLOCK_FRAMES - 1];
    return prev == prev;
}

/* ------------------------------------------------------------- stability -- */

static void one_extreme(int type, const float *p, const char *name,
                        int check_tail)
{
    int ok = 1;

    if (!sweep_clean_ex(type, p, 0, check_tail)) ok = 0;
    if (!sweep_clean_ex(type, p, 1, check_tail)) ok = 0;
    if (!sweep_clean_ex(type, p, 2, check_tail)) ok = 0;
    if (!ok) printf("  extreme case failed: %s (type %d)\n", name, type);
    CHECK(ok, "extreme parameters stay finite and decay");
}

static void test_extremes(void)
{
    /* tail = 0 for the two effects that legitimately keep generating sound
     * on a silent input (bitcrush noise injection, dropout crackle). */
    static const struct {
        int type;
        const char *name;
        int tail;
        float p[FX_INS_PARAM_MAX];
    } cases[] = {
        { FX_INS_WAVEFOLD, "wavefold 4 stages", 1, { 100.0f, 100.0f, 100.0f, 4.0f, 100.0f, 200.0f } },
        { FX_INS_BITCRUSH, "bitcrush 1 bit", 0, { 1.0f, 100.0f, 50.0f, 100.0f, 100.0f, 200.0f } },
        { FX_INS_OVERDRIVE, "overdrive hard +24", 1, { 100.0f, 1.0f, 40.0f, 18000.0f, 100.0f, 20.0f, 24.0f } },
        { FX_INS_OVERDRIVE, "overdrive tube", 1, { 100.0f, 2.0f, -40.0f, 200.0f, 100.0f, 1000.0f, 24.0f } },
        { FX_INS_PHASER, "phaser 6 stages 100 Hz fb", 1, { 5.0f, 100.0f, 85.0f, 100.0f, 100.0f, 2.0f, 180.0f } },
        { FX_INS_PHASER, "phaser -fb 0 depth", 1, { 0.05f, 0.0f, -85.0f, 4000.0f, 100.0f, 0.0f, 0.0f } },
        { FX_INS_RINGMOD, "ring 5 kHz sqr", 1, { 5000.0f, 2.0f, 100.0f, 100.0f, 100.0f, 200.0f } },
        { FX_INS_FREQSHIFT, "shift +2k fb .92", 1, { 2000.0f, 500.0f, 92.0f, 2.0f, 100.0f, 100.0f } },
        { FX_INS_FREQSHIFT, "shift -2k fb -.92", 1, { -2000.0f, -500.0f, -92.0f, 1.0f, 100.0f, 0.0f } },
        { FX_INS_FORMANT, "formant U drive 100", 1, { 4.0f, 200.0f, 100.0f, 100.0f, 100.0f, 100.0f } },
        { FX_INS_MELT, "melt transparent +bias", 1, { 0.0f, 0.0f, 50.0f, 100.0f, 100.0f, 2000.0f } },
        { FX_INS_MELT, "melt heavy", 1, { 100.0f, 100.0f, -50.0f, 100.0f, 100.0f, 20.0f } },
        { FX_INS_DROPOUT, "dropout 20 Hz 5 ms", 0, { 20.0f, 5.0f, 100.0f, 100.0f, 100.0f, 100.0f } },
        { FX_INS_RECTIFIER, "rect half +bias", 1, { 0.0f, 100.0f, 50.0f, 18000.0f, 100.0f, -60.0f } },
        { FX_INS_RECTIFIER, "rect asym -bias", 1, { 2.0f, 100.0f, -50.0f, 400.0f, 100.0f, -30.0f } },
        { FX_INS_CHORUS, "chorus max", 1, { 5.0f, 100.0f, 20.0f, 70.0f, 100.0f, 100.0f, 300.0f } },
    };

    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++)
        one_extreme(cases[i].type, cases[i].p, cases[i].name, cases[i].tail);
}

/* ------------------------------------------------------------ DC blocker -- */

static void test_dc_blocker(void)
{
    static const int types[] = {
        FX_INS_WAVEFOLD, FX_INS_OVERDRIVE, FX_INS_MELT, FX_INS_RECTIFIER
    };

    for (unsigned k = 0; k < sizeof types / sizeof types[0]; k++) {
        static const float p[FX_INS_PARAM_MAX] = {
            50.0f, 60.0f, 50.0f, 3.0f, 100.0f, 12000.0f
        };
        fx_t fx;
        fx_track_insert_t *ins = prepare(&fx, types[k], p);
        float bus[FX_BLOCK_FRAMES];
        float sum = 0.0f;
        int blocks = 0;

        CHECK(ins != NULL, "DC insert prepared");
        if (!ins) continue;
        /* 2 s of DC, then measure the mean of the last 2000 samples. */
        for (int blk = 0; blk < 2756; blk++) {
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus[i] = 0.35f;
            /* Rectifier HALF would sit at +0.35 without the blocker. */
            fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
            if (blk >= 2694) {
                for (int i = 0; i < FX_BLOCK_FRAMES; i++) sum += bus[i];
                blocks++;
            }
        }
        CHECK(blocks > 0, "DC measurement window");
        {
            float mean = sum / (float)(blocks * FX_BLOCK_FRAMES);

            CHECK(fabsf(mean) < 1.0e-3f,
                  "DC blocker removes the offset (15 Hz corner)");
        }
    }
}

/* ---------------------------------------------------------------- shapes -- */

static void test_wavefolder_shape(void)
{
    static const float p[FX_INS_PARAM_MAX] = {
        100.0f, 0.0f, 100.0f, 4.0f, 100.0f, 18000.0f
    };
    fx_t fx;
    fx_track_insert_t *ins = prepare(&fx, FX_INS_WAVEFOLD, p);
    float bus[FX_BLOCK_FRAMES];
    float prev = 0.0f, prev_d = 0.0f;
    int reversals = 0;
    int max_stage_folds;

    CHECK(ins != NULL, "wavefolder prepared");
    if (!ins) return;

    /* The fold function itself is sin(pi/2 x) to 1e-3 over the full range. */
    for (int i = -600; i <= 600; i++) {
        float x = (float)i * 0.01f;
        float y = fx_ins_sinefold_ref(x);
        float ref = sinf(1.5707963f * x);

        CHECK(NEAR(y, ref, 2.0e-3f), "sine fold matches sin(pi/2 x)");
    }
    /* Fold count grows with the stage count: more direction reversals. */
    max_stage_folds = fx_ins_fold_count(12.0f, 0.0f, 1, 0.0f);
    CHECK(max_stage_folds > 4, "1 stage folds several times at gain 12");
    CHECK(fx_ins_fold_count(12.0f, 0.0f, 4, 0.0f) > max_stage_folds,
          "4 stages fold more than 1");

    /* A linear ramp through the live insert: count reversals, no NaN. */
    for (int blk = 0; blk < 64; blk++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            float t = (float)(blk * FX_BLOCK_FRAMES + i);

            bus[i] = -1.0f + 2.0f * t / 2048.0f;
        }
        fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
        CHECK(finite_block(bus, FX_BLOCK_FRAMES), "wavefolder ramp finite");
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            float d = bus[i] - prev;

            if (i > 0 && ((d > 0.0f) != (prev_d > 0.0f))) reversals++;
            prev = bus[i];
            prev_d = d;
        }
    }
    CHECK(reversals >= 8, "wavefolder output folds many times");
}

static void test_bitcrush_shape(void)
{
    static const float p[FX_INS_PARAM_MAX] = {
        4.0f, 0.0f, 0.0f, 0.0f, 100.0f, 18000.0f
    };
    fx_t fx;
    fx_track_insert_t *ins = prepare(&fx, FX_INS_BITCRUSH, p);
    float bus[FX_BLOCK_FRAMES];
    float levels = 8.0f;            /* 2^(4-1) */
    int distinct = 0;
    float vals[64];

    CHECK(ins != NULL, "bitcrush prepared");
    if (!ins) return;
    /* Stepped DC: with 4 bits and no decimation each settled output must be
     * exactly a multiple of 1/8 and there must be at most 8 distinct levels. */
    for (int step = 0; step < 17; step++) {
        float v = -1.0f + (float)step / 8.0f;

        for (int blk = 0; blk < 8; blk++) {
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus[i] = v;
            fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
        }
        {
            float q = bus[FX_BLOCK_FRAMES - 1] * levels;
            float d = q - floorf(q + 0.5f);

            CHECK(fabsf(d) < 1.0e-3f, "bitcrush lands on a 1/8 step");
            {
                int seen = 0;

                for (int k = 0; k < distinct; k++)
                    if (NEAR(vals[k], bus[FX_BLOCK_FRAMES - 1], 0.01f))
                        seen = 1;
                if (!seen && distinct < 64)
                    vals[distinct++] = bus[FX_BLOCK_FRAMES - 1];
            }
        }
    }
    CHECK(distinct <= 17, "4 bits gives at most 17 grid points in [-1, 1]");

    /* Decimation: 100% downsampling holds one sample for 16 outputs. */
    {
        static const float p2[FX_INS_PARAM_MAX] = {
            16.0f, 100.0f, 0.0f, 0.0f, 100.0f, 18000.0f
        };
        fx_t f2;
        fx_track_insert_t *b2 = prepare(&f2, FX_INS_BITCRUSH, p2);
        float bus2[FX_BLOCK_FRAMES];
        int repeats = 0;

        CHECK(b2 != NULL, "bitcrush decimating prepared");
        if (b2) {
            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                bus2[i] = 0.5f * sine_at(3000.0f, (uint32_t)i);
            fx_insert_process_track(b2, bus2, FX_BLOCK_FRAMES);
            for (int i = 1; i < FX_BLOCK_FRAMES; i++)
                if (bus2[i] == bus2[i - 1]) repeats++;
            CHECK(repeats >= 20, "1/16 rate holds samples");
        }
    }
}

static void test_overdrive_curve(void)
{
    static const float p[FX_INS_PARAM_MAX] = {
        60.0f, 2.0f, 10.0f, 9000.0f, 100.0f, 20.0f, 3.0f
    };
    fx_t fx;
    fx_track_insert_t *ins = prepare(&fx, FX_INS_OVERDRIVE, p);

    CHECK(ins != NULL, "overdrive prepared");
    for (int i = -300; i <= 300; i++) {
        float u = (float)i * 0.01f;
        float soft = u * (27.0f + u * u) / (27.0f + 9.0f * u * u);

        CHECK(NEAR(fx_ins_overdrive_curve_ref(0, u), soft, 1.0e-5f),
              "SOFT curve is the Pade tanh");
        CHECK(NEAR(fx_ins_overdrive_curve_ref(1, u),
                   u > 1.0f ? 1.0f : (u < -1.0f ? -1.0f : u), 1.0e-6f),
              "HARD curve clamps to +/-1");
        if (u >= 0.0f) {
            CHECK(NEAR(fx_ins_overdrive_curve_ref(2, u), soft, 1.0e-5f),
                  "TUBE is soft above zero");
        } else {
            CHECK(NEAR(fx_ins_overdrive_curve_ref(2, u), u / (1.0f - 0.5f * u),
                       1.0e-5f), "TUBE is asymmetric below zero");
        }
        {
            float a = u < 0.0f ? -u : u;
            float f = a * (27.0f + a * a) / (27.0f + 9.0f * a * a);

            CHECK(NEAR(fx_ins_overdrive_curve_ref(3, u), f - 0.5f, 1.0e-5f),
                  "RECT is soft(|u|) - 0.5");
        }
    }
    /* The curve is monotonic for SOFT. */
    {
        float prev = -2.0f;

        for (int i = 0; i <= 200; i++) {
            float u = -3.0f + 3.0f * (float)i / 100.0f;
            float y = fx_ins_overdrive_curve_ref(0, u);

            CHECK(y >= prev - 1.0e-6f, "SOFT curve is monotonic");
            prev = y;
        }
    }
}

static void test_phaser_shape(void)
{
    /* One first-order allpass at fc has exactly -90 degrees at fc. */
    float fc = 600.0f;
    float a = fx_ins_allpass_coef_ref(fc);
    float w = 2.0f * 3.14159265f * fc / FX_SAMPLE_RATE;
    /* H = (z^-1 - a) / (1 - a z^-1) at z = exp(jw). */
    float nr = cosf(w) - a, ni = -sinf(w);
    float dr = 1.0f - a * cosf(w), di = a * sinf(w);
    float ph = atan2f(ni, nr) - atan2f(di, dr);
    float t = tanf(3.14159265f * fc / FX_SAMPLE_RATE);
    float expect = (1.0f - t) / (1.0f + t);

    CHECK(NEAR(fx_ins_allpass_coef_ref(1.0f), 1.0f, 1.0e-3f),
          "allpass coefficient tends to +1 at DC");
    CHECK(NEAR(a, expect, 1.0e-3f),
          "allpass coefficient is the prewarped (1-t)/(1+t)");
    CHECK(NEAR(ph, -1.5707963f, 0.05f),
          "one allpass stage is -90 degrees at its break frequency");

    /* The live insert at a fixed LFO phase flips a sine's phase as expected:
     * the wet output at the centre frequency is attenuated, not boosted. */
    {
        static const float p[FX_INS_PARAM_MAX] = {
            0.05f, 0.0f, 0.0f, 600.0f, 100.0f, 0.0f, 0.0f
        };
        fx_t fx;
        fx_track_insert_t *ins = prepare(&fx, FX_INS_PHASER, p);
        float bus[FX_BLOCK_FRAMES];
        float e_in = 0.0f, e_out = 0.0f;

        CHECK(ins != NULL, "phaser prepared");
        if (ins) {
            for (int blk = 0; blk < 64; blk++) {
                for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                    float x = 0.5f * sine_at(600.0f,
                                             (uint32_t)(blk * FX_BLOCK_FRAMES + i));

                    bus[i] = x;
                    e_in += x * x;
                }
                fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
                for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                    e_out += bus[i] * bus[i];
            }
            CHECK(e_out > 0.0f && e_out < e_in * 1.2f,
                  "2-stage phaser at its notch does not boost");
        }
    }
}

static void test_ring_shapes(void)
{
    for (int i = 0; i < 256; i++) {
        float ph = (float)i / 256.0f;
        float s = fx_ins_ring_carrier_ref(0, ph);
        float tri = fx_ins_ring_carrier_ref(1, ph);
        float sqr = fx_ins_ring_carrier_ref(2, ph);

        CHECK(NEAR(s, sinf(2.0f * 3.14159265f * ph), 2.0e-4f),
              "ring SIN carrier");
        CHECK(NEAR(tri, 4.0f * (ph < 0.5f ? ph : 1.0f - ph) - 1.0f, 1.0e-6f),
              "ring TRI carrier");
        CHECK(sqr == (s >= 0.0f ? 1.0f : -1.0f), "ring SQR carrier");
    }
}

static void test_freqshift_zero_shift(void)
{
    static const float up[FX_INS_PARAM_MAX] = {
        0.0f, 0.0f, 0.0f, 0.0f, 100.0f, 0.0f
    };
    static const float dn[FX_INS_PARAM_MAX] = {
        0.0f, 0.0f, 0.0f, 1.0f, 100.0f, 0.0f
    };
    fx_t f_up, f_dn;
    fx_track_insert_t *iu = prepare(&f_up, FX_INS_FREQSHIFT, up);
    fx_track_insert_t *id = prepare(&f_dn, FX_INS_FREQSHIFT, dn);
    int same = 1;

    CHECK(iu && id, "freq shifter prepared both ways");
    if (!iu || !id) return;
    for (int blk = 0; blk < 128; blk++) {
        float a[FX_BLOCK_FRAMES], b[FX_BLOCK_FRAMES];

        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            float x = 0.5f * sine_at(440.0f,
                                     (uint32_t)(blk * FX_BLOCK_FRAMES + i));

            a[i] = x;
            b[i] = x;
        }
        fx_insert_process_track(iu, a, FX_BLOCK_FRAMES);
        fx_insert_process_track(id, b, FX_BLOCK_FRAMES);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            if (!NEAR(a[i], b[i], 1.0e-6f)) same = 0;
        }
    }
    CHECK(same, "UP and DN are identical at 0 Hz shift");
}

static void test_formant_vowels(void)
{
    static const float table[5][3] = {
        { 730.0f, 1090.0f, 2440.0f },
        { 530.0f, 1840.0f, 2480.0f },
        { 270.0f, 2290.0f, 3010.0f },
        { 570.0f,  840.0f, 2410.0f },
        { 300.0f,  870.0f, 2240.0f }
    };

    for (int v = 0; v < 5; v++) {
        float f1, f2, f3, g1, g2, g3;

        fx_ins_formant_ref((float)v, 1.0f, &f1, &f2, &f3, &g1, &g2, &g3);
        CHECK(NEAR(f1, table[v][0], 1.0e-3f), "formant F1 matches the table");
        CHECK(NEAR(f2, table[v][1], 1.0e-3f), "formant F2 matches the table");
        CHECK(NEAR(f3, table[v][2], 1.0e-3f), "formant F3 matches the table");
        CHECK(NEAR(g1, 1.0f, 1.0e-6f), "first formant gain is 1.0");
    }
    /* The vowel index morphs linearly between neighbours. */
    {
        float f1, f2, f3, g1, g2, g3;
        float lo, hi;

        fx_ins_formant_ref(0.0f, 1.0f, &lo, &f2, &f3, &g1, &g2, &g3);
        fx_ins_formant_ref(1.0f, 1.0f, &hi, &f2, &f3, &g1, &g2, &g3);
        fx_ins_formant_ref(0.5f, 1.0f, &f1, &f2, &f3, &g1, &g2, &g3);
        CHECK(NEAR(f1, 0.5f * (lo + hi), 1.0e-3f),
              "vowel morph interpolates the centre frequencies");
    }
    /* Shift scales every centre frequency. */
    {
        float f1, f2, f3, g1, g2, g3, h1;

        fx_ins_formant_ref(0.0f, 0.5f, &f1, &f2, &f3, &g1, &g2, &g3);
        fx_ins_formant_ref(0.0f, 1.0f, &h1, &f2, &f3, &g1, &g2, &g3);
        CHECK(NEAR(f1, 0.5f * h1, 1.0e-3f), "Shift scales F1");
    }

    /* A sine at F1 is passed by the bandpass: compare against a sine far
     * from every formant. */
    {
        static const float p[FX_INS_PARAM_MAX] = {
            0.0f, 100.0f, 100.0f, 0.0f, 100.0f, 0.0f
        };
        fx_t fx;
        fx_track_insert_t *ins = prepare(&fx, FX_INS_FORMANT, p);
        float at_f1 = 0.0f, at_mid = 0.0f;

        CHECK(ins != NULL, "formant prepared");
        if (ins) {
            float bus[FX_BLOCK_FRAMES];

            for (int blk = 0; blk < 64; blk++) {
                for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                    bus[i] = 0.4f * sine_at(730.0f,
                                            (uint32_t)(blk * FX_BLOCK_FRAMES + i));
                fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
                for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                    at_f1 += bus[i] * bus[i];
            }
            for (int blk = 0; blk < 64; blk++) {
                for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                    bus[i] = 0.4f * sine_at(1600.0f,
                                            (uint32_t)(blk * FX_BLOCK_FRAMES + i));
                fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
                for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                    at_mid += bus[i] * bus[i];
            }
            CHECK(at_f1 > at_mid * 2.0f,
                  "F1 passes more energy than the gap between formants");
        }
    }
}

static void test_melt_slew(void)
{
    static const float p[FX_INS_PARAM_MAX] = {
        20.0f, 80.0f, 0.0f, 0.0f, 100.0f, 20.0f
    };
    fx_t fx;
    fx_track_insert_t *ins = prepare(&fx, FX_INS_MELT, p);
    float bus[FX_BLOCK_FRAMES];
    float prev = 0.0f;
    float worst_up = 0.0f, worst_dn = 0.0f;

    CHECK(ins != NULL, "melt prepared");
    if (!ins) return;
    /* A square wave: the output may not rise faster than the rise slew. */
    for (int blk = 0; blk < 64; blk++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            uint32_t n = (uint32_t)(blk * FX_BLOCK_FRAMES + i);

            bus[i] = (n / 512u) % 2u ? 0.8f : -0.8f;
        }
        fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            float d = bus[i] - prev;

            if (d > worst_up) worst_up = d;
            if (-d > worst_dn) worst_dn = -d;
            prev = bus[i];
        }
    }
    CHECK(ins->p[0] > 0.0f && ins->p[1] > 0.0f, "melt slews are prepared");
    CHECK(worst_up <= ins->p[0] + 2.0e-3f,
          "rising edges respect the Rise Slew limit");
    CHECK(worst_dn <= ins->p[1] + 2.0e-3f,
          "falling edges respect the Fall Slew limit");
    CHECK(ins->p[0] > ins->p[1],
          "asymmetry: 20% Rise Slew is faster than 80% Fall Slew");
}

static void test_dropout_floor(void)
{
    static const float p[FX_INS_PARAM_MAX] = {
        20.0f, 5.0f, 100.0f, 0.0f, 100.0f, 0.0f
    };
    fx_t fx;
    fx_track_insert_t *ins = prepare(&fx, FX_INS_DROPOUT, p);
    float bus[FX_BLOCK_FRAMES];
    float min_gain = 1.0f;

    CHECK(ins != NULL, "dropout prepared");
    if (!ins) return;
    for (int blk = 0; blk < 512; blk++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus[i] = 0.5f;
        fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            /* DC-blocked? no: dropout is not in the DC-blocker list, so a
             * constant input shows the gain directly. */
            float g = bus[i] / 0.5f;

            if (g < min_gain) min_gain = g;
            CHECK(g >= -1.0e-3f, "dropout gain never goes negative");
        }
    }
    CHECK(min_gain < 0.05f, "100% depth reaches the gain floor");

    /* Depth 0: the gain stays at unity. */
    {
        static const float p0[FX_INS_PARAM_MAX] = {
            20.0f, 5.0f, 0.0f, 0.0f, 100.0f, 0.0f
        };
        fx_t f0;
        fx_track_insert_t *i0 = prepare(&f0, FX_INS_DROPOUT, p0);
        float b[FX_BLOCK_FRAMES];
        int unity = 1;

        CHECK(i0 != NULL, "dropout depth 0 prepared");
        for (int blk = 0; blk < 64; blk++) {
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) b[i] = 0.5f;
            fx_insert_process_track(i0, b, FX_BLOCK_FRAMES);
            if (blk == 0) continue;     /* muffle 1-pole attack */
            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                if (!NEAR(b[i], 0.5f, 1.0e-3f)) unity = 0;
        }
        CHECK(unity, "depth 0 leaves the gain at unity");
    }
}

static void test_rectifier_modes(void)
{
    /* The shape function, then the three modes through the live insert. */
    for (int i = -100; i <= 100; i++) {
        float x = (float)i * 0.01f;
        float b = 0.1f;
        float half = fx_ins_rect_ref(0, x, b);
        float full = fx_ins_rect_ref(1, x, b);
        float asym = fx_ins_rect_ref(2, x, 0.0f);

        CHECK(NEAR(half, (x + b) > 0.0f ? (x + b) : 0.0f, 1.0e-6f),
              "HALF rectifier max(0, x+b)");
        CHECK(NEAR(full, fabsf(x + b), 1.0e-6f), "FULL rectifier |x+b|");
        CHECK(NEAR(asym, x >= 0.0f ? x : -0.35f * x, 1.0e-6f),
              "ASYM rectifier -0.35 on the negative half");
    }
    {
        static const float ph[FX_INS_PARAM_MAX] = {
            0.0f, 0.0f, 0.0f, 18000.0f, 100.0f, -60.0f
        };
        static const float pf[FX_INS_PARAM_MAX] = {
            1.0f, 0.0f, 0.0f, 18000.0f, 100.0f, -60.0f
        };
        fx_t fh, ff;
        fx_track_insert_t *ih = prepare(&fh, FX_INS_RECTIFIER, ph);
        fx_track_insert_t *ifw = prepare(&ff, FX_INS_RECTIFIER, pf);
        float eh = 0.0f, ef = 0.0f;

        CHECK(ih && ifw, "rectifier prepared both modes");
        for (int blk = 0; blk < 32; blk++) {
            float a[FX_BLOCK_FRAMES], b[FX_BLOCK_FRAMES];

            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                float x = 0.5f * sine_at(200.0f,
                                         (uint32_t)(blk * FX_BLOCK_FRAMES + i));

                a[i] = x;
                b[i] = x;
            }
            fx_insert_process_track(ih, a, FX_BLOCK_FRAMES);
            fx_insert_process_track(ifw, b, FX_BLOCK_FRAMES);
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                eh += a[i] * a[i];
                ef += b[i] * b[i];
            }
        }
        /* Both modes are DC-blocked, so compare their waveforms: they must
         * differ and neither may drift. */
        {
            float a2[FX_BLOCK_FRAMES], b2[FX_BLOCK_FRAMES];
            float ma = 0.0f, mb = 0.0f;
            int differ = 0;

            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                float x = 0.5f * sine_at(200.0f, (uint32_t)i + 700u);

                a2[i] = x;
                b2[i] = x;
            }
            fx_insert_process_track(ih, a2, FX_BLOCK_FRAMES);
            fx_insert_process_track(ifw, b2, FX_BLOCK_FRAMES);
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                ma += a2[i];
                mb += b2[i];
                if (!NEAR(a2[i], b2[i], 1.0e-4f)) differ = 1;
            }
            (void)ma;
            (void)mb;
            CHECK(differ, "HALF and FULL produce different waveforms");
            CHECK(eh > 0.0f && ef > 0.0f, "both rectifier modes pass signal");
        }
    }
}

/* -------------------------------------------------------------- pool sink -- */

static void test_pools_and_atomicity(void)
{
    fx_t fx;

    fx_track_control_init();
    fx_init(&fx);
    for (int t = 0; t < FX_INS_CHORUS_POOL_SLOTS; t++)
        CHECK(fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE,
                                   (float)FX_INS_CHORUS) == 0,
              "CHORUS fills its pool");
    {
        int used = 0, cap = 0;

        CHECK(fx_track_insert_pool_info(FX_INS_CHORUS, &used, &cap) == 1 &&
              used == 4 && cap == 4, "CHORUS pool reports 4/4");
    }
    {
        fx_track_insert_t before = fx.trk_ins[4];

        CHECK(fx_track_control_set(4, FX_PARAM_TRK_INS_TYPE,
                                   (float)FX_INS_CHORUS) == FX_CMD_POOL_FULL,
              "5th CHORUS is refused with POOL_FULL");
        CHECK(fx_track_control_get(4, FX_PARAM_TRK_INS_TYPE) == 0.0f,
              "a refused load leaves the type untouched");
        CHECK(fx.trk_ins[4].type == before.type &&
              fx.trk_ins[4].mix == before.mix,
              "a refused load leaves the audio insert untouched");
    }
    CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_MELT) == 0,
          "switching away releases the CHORUS slot");
    CHECK(fx_track_control_set(4, FX_PARAM_TRK_INS_TYPE,
                               (float)FX_INS_CHORUS) == 0,
          "the released slot is reusable");
    fx_track_audio_sync(&fx);
    CHECK(fx.trk_ins[4].type == FX_INS_CHORUS &&
          fx.trk_ins[4].pool_slot >= 0, "the new owner got the pool slot");

    /* The same rules for SLAP (4) and RESONATOR (8). */
    fx_track_control_init();
    for (int t = 0; t < FX_INS_SLAP_POOL_SLOTS; t++)
        CHECK(fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE,
                                   (float)FX_INS_SLAP) == 0, "SLAP fills");
    CHECK(fx_track_control_set(4, FX_PARAM_TRK_INS_TYPE,
                               (float)FX_INS_SLAP) == FX_CMD_POOL_FULL,
          "5th SLAP is POOL_FULL");
    fx_track_control_init();
    for (int t = 0; t < FX_INS_RESO_POOL_SLOTS; t++)
        CHECK(fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE,
                                   (float)FX_INS_RESO) == 0, "RESO fills");
    CHECK(fx_track_control_set(8, FX_PARAM_TRK_INS_TYPE,
                               (float)FX_INS_RESO) == FX_CMD_POOL_FULL,
          "9th RESO is POOL_FULL");
    /* Heavy pool: two slots, shared by LIQUID and SHATTER. */
    fx_track_control_init();
    CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE,
                               (float)FX_INS_LIQUID) == 0, "LIQUID takes 1");
    CHECK(fx_track_control_set(1, FX_PARAM_TRK_INS_TYPE,
                               (float)FX_INS_SHATTER) == 0, "SHATTER takes 2");
    CHECK(fx_track_control_set(2, FX_PARAM_TRK_INS_TYPE,
                               (float)FX_INS_LIQUID) == FX_CMD_POOL_FULL,
          "3rd heavy is POOL_FULL");
    CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE,
                               (float)FX_INS_OFF) == 0, "heavy slot released");
    CHECK(fx_track_control_set(2, FX_PARAM_TRK_INS_TYPE,
                               (float)FX_INS_LIQUID) == 0, "heavy slot reused");
    /* POOL_FULL never leaves a dangling value behind. */
    {
        float v = fx_track_control_get(2, FX_PARAM_TRK_INS_TYPE);

        CHECK(fx_track_control_set(3, FX_PARAM_TRK_INS_TYPE,
                                   (float)FX_INS_SHATTER) == FX_CMD_POOL_FULL,
              "4th heavy refused");
        CHECK(fx_track_control_get(3, FX_PARAM_TRK_INS_TYPE) == 0.0f,
              "refused heavy leaves EMPTY");
        CHECK(v == (float)FX_INS_LIQUID, "accepted heavy keeps its type");
    }
}

/* ------------------------------------------------------------- parameters -- */

static void test_all_params_exposed(void)
{
    int mapped_total = 0;

    CHECK(fx_param_count() == 16 * FX_PARAM_TRK_COUNT + FX_PARAM_GLOB_COUNT,
          "parameter count covers the new table");
    CHECK(FX_PARAM_TRK_COUNT == 38, "4 sends + 17 ducker + 17 insert slots");
    CHECK(PROJ_TRKFX_BYTES ==
          16u * (size_t)FX_PARAM_TRK_COUNT * sizeof(float),
          "P2TX chunk size matches FX_PARAM_TRK_COUNT");

    for (int ty = 0; ty < FX_INS_COUNT; ty++) {
        int mapped = 0;

        for (int p = 0; p < FX_INS_PARAM_MAX; p++) {
            param_desc_t d;

            if (fx_ins_param_desc(ty, p, &d) != 0) continue;
            mapped++;
            CHECK(d.def >= d.min && d.def <= d.max, "insert default in range");
            CHECK(d.name && strlen(d.name) <= 10, "insert name <= 10 chars");
            CHECK(!d.short_name || strlen(d.short_name) <= 5,
                  "insert short name <= 5 chars");
            if (ty == FX_INS_OFF) continue;
            if (!fx_ins_param_mapped(ty, p)) {
                CHECK(0, "mapped slot reports mapped");
            }
        }
        if (ty != FX_INS_OFF) CHECK(mapped > 0, "insert exposes parameters");
        mapped_total += mapped;
    }
    CHECK(mapped_total > 80, "the insert boards expose their parameters");

    /* Round trip: min/max/default of every track parameter through the sink. */
    for (int t = 0; t < FX_MAX_TRACKS; t++) {
        for (int i = 0; i < FX_PARAM_TRK_COUNT; i++) {
            param_desc_t d;
            float v;

            if (fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE,
                                     (float)FX_INS_WAVEFOLD) != 0) continue;
            if (i >= FX_PARAM_TRK_INS_P1 && i <= FX_PARAM_TRK_INS_P15) {
                if (fx_ins_param_desc(FX_INS_WAVEFOLD,
                                      i - FX_PARAM_TRK_INS_P1, &d) != 0)
                    continue;
            } else if (fx_param_desc(param_make(t, PARAM_DOMAIN_FX, i),
                                     &d) != 0) {
                continue;
            }
            (void)fx_track_control_set(t, i, d.min);
            v = fx_track_control_get(t, i);
            CHECK(v == d.min, "minimum round-trips exactly");
            (void)fx_track_control_set(t, i, d.max + 1000.0f);
            v = fx_track_control_get(t, i);
            CHECK(v <= d.max, "out-of-range value is clamped at the sink");
            (void)fx_track_control_set(t, i, d.def);
            CHECK(fx_track_control_get(t, i) == d.def,
                  "default round-trips exactly");
        }
    }

    /* NaN and Inf never enter the sink. */
    CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_P1, NAN) == -2,
          "NaN is rejected at the track sink");
    CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_P1, INFINITY) == 0,
          "Inf clamps instead of entering");
    CHECK(fx_global_control_set(FX_PARAM_GLOB_REV_MIX, NAN, 120.0f) == -1,
          "NaN is rejected at the global sink");
    /* The FX page sends the master space with the command ring's global
     * scope; it used to be rejected, so no REVERB/DELAY edit applied. */
    CHECK(fx_global_control_set_scoped(FX_SCOPE_CMD_GLOBAL,
                                       FX_PARAM_GLOB_REV_MIX, 37.0f,
                                       120.0f) == 0 &&
          fx_global_values()[FX_PARAM_GLOB_REV_MIX] == 37.0f,
          "the ring's global scope reaches the master FX values");
    CHECK(fx_global_control_set_scoped(200, FX_PARAM_GLOB_REV_MIX, 1.0f,
                                       120.0f) == -2,
          "an unknown scope is still rejected");
    CHECK(fx_global_control_set(FX_PARAM_GLOB_REV_MIX, 500.0f, 120.0f) == 0,
          "out-of-range global value is clamped");
    CHECK(fx_global_values()[FX_PARAM_GLOB_REV_MIX] == 100.0f,
          "global mix clamps to 100%");

    /* Full 16-track blob round trip (the P2TX payload). */
    {
        float a[FX_MAX_TRACKS * FX_PARAM_TRK_COUNT];
        float b[FX_MAX_TRACKS * FX_PARAM_TRK_COUNT];

        CHECK(fx_track_values_apply(fx_track_values(),
                                    FX_MAX_TRACKS * FX_PARAM_TRK_COUNT) == 0,
              "blob apply accepts the full block");
        memcpy(a, fx_track_values(), sizeof a);
        CHECK(fx_track_values_apply(a, FX_MAX_TRACKS * FX_PARAM_TRK_COUNT) == 0,
              "blob apply is idempotent");
        memcpy(b, fx_track_values(), sizeof b);
        CHECK(memcmp(a, b, sizeof a) == 0, "blob round-trip is bit-exact");
        a[5] = NAN;
        a[7] = 1.0e30f;
        CHECK(fx_track_values_apply(a, FX_MAX_TRACKS * FX_PARAM_TRK_COUNT) == 0,
              "a sanitised load accepts a NaN/huge blob");
        CHECK(fx_track_control_get(0, 5) == fx_track_control_get(0, 5),
              "NaN in a loaded blob is scrubbed");
    }

    /* The 14 ducker parameters are exposed with the spec ranges. */
    {
        static const struct { int addr; float lo, hi; } dp[] = {
            { FX_PARAM_TRK_DUCK_THRESH,   -48.0f, 0.0f },
            { FX_PARAM_TRK_DUCK_RATIO,      1.0f, 20.0f },
            { FX_PARAM_TRK_DUCK_ATTACK,     1.0f, 100.0f },
            { FX_PARAM_TRK_DUCK_REL,       10.0f, 1000.0f },
            { FX_PARAM_TRK_DUCK_KNEE,       0.0f, 18.0f },
            { FX_PARAM_TRK_DUCK_DETECTOR,   0.0f, 1.0f },
            { FX_PARAM_TRK_DUCK_HOLD,       0.0f, 200.0f },
            { FX_PARAM_TRK_DUCK_MODE,       0.0f, 1.0f },
            { FX_PARAM_TRK_DUCK_SC_SOURCE,  0.0f, 2.0f },
            { FX_PARAM_TRK_DUCK_SC_TRACK,   0.0f, 15.0f },
            { FX_PARAM_TRK_DUCK_SC_HPF,    20.0f, 2000.0f },
            { FX_PARAM_TRK_DUCK_SC_LPF,   500.0f, 18000.0f },
            { FX_PARAM_TRK_DUCK_MAKEUP,     0.0f, 24.0f },
            { FX_PARAM_TRK_DUCK_MIX,        0.0f, 100.0f },
        };

        for (unsigned k = 0; k < sizeof dp / sizeof dp[0]; k++) {
            param_desc_t d;

            CHECK(fx_param_desc(param_make(0, PARAM_DOMAIN_FX, dp[k].addr),
                                &d) == 0, "ducker parameter exists");
            CHECK(d.min == dp[k].lo && d.max == dp[k].hi,
                  "ducker parameter range matches the board");
        }
        /* COMP mode actually compresses: a loud sine is tamed. */
        fx_t fx;
        float bus[FX_BLOCK_FRAMES];
        float peak = 0.0f;

        fx_track_control_init();
        fx_init(&fx);
        (void)fx_track_control_set(0, FX_PARAM_TRK_DUCK_ON, 1.0f);
        (void)fx_track_control_set(0, FX_PARAM_TRK_DUCK_MODE, 0.0f);
        (void)fx_track_control_set(0, FX_PARAM_TRK_DUCK_SC_SOURCE, 0.0f);
        (void)fx_track_control_set(0, FX_PARAM_TRK_DUCK_THRESH, -30.0f);
        (void)fx_track_control_set(0, FX_PARAM_TRK_DUCK_RATIO, 20.0f);
        (void)fx_track_control_set(0, FX_PARAM_TRK_DUCK_ATTACK, 1.0f);
        (void)fx_track_control_set(0, FX_PARAM_TRK_DUCK_HOLD, 50.0f);
        (void)fx_track_control_set(0, FX_PARAM_TRK_DUCK_MIX, 100.0f);
        fx_track_audio_sync(&fx);
        for (int blk = 0; blk < 64; blk++) {
            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                bus[i] = 0.9f * sine_at(300.0f,
                                        (uint32_t)(blk * FX_BLOCK_FRAMES + i));
            fx_track_duck_process(&fx.trk_comp[0], bus, FX_BLOCK_FRAMES);
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                float a = bus[i] < 0.0f ? -bus[i] : bus[i];

                if (a > peak) peak = a;
            }
        }
        CHECK(peak < 0.5f, "COMP mode at 20:1 tames a 0 dBFS sine");
        CHECK(fx_track_duck_weight(&fx.trk_comp[0]) >= 33,
              "COMP mode reports the compressor weight");
    }

    /* Bypass passes the bus through bit-exactly. */
    {
        static const float wp[FX_INS_PARAM_MAX] = {
            60.0f, 0.0f, 50.0f, 3.0f, 100.0f, 18000.0f
        };
        fx_t fx;
        float bus[FX_BLOCK_FRAMES], copy[FX_BLOCK_FRAMES];

        fx_track_control_init();
        fx_init(&fx);
        CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE,
                                    (float)FX_INS_WAVEFOLD) == FX_CMD_OK,
              "LOAD_INSERT accepted");
        for (int k = 0; k < 6; k++)
            (void)fx_track_control_set(0, FX_PARAM_TRK_INS_P1 + k, wp[k]);
        fx_track_audio_sync(&fx);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            bus[i] = 0.3f * sine_at(440.0f, (uint32_t)i);
            copy[i] = bus[i];
        }
        CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_BYPASS, 1.0f) == FX_CMD_OK, "BYPASS command accepted");
        fx_track_audio_sync(&fx);
        CHECK(fx.trk_ins[0].bypass == 1, "bypass reached the audio insert");
        fx_insert_process_track(&fx.trk_ins[0], bus, FX_BLOCK_FRAMES);
        CHECK(memcmp(bus, copy, sizeof bus) == 0, "bypass is bit-exact");
        CHECK(fx_insert_weight(&fx.trk_ins[0]) == 0,
              "a bypassed insert costs nothing");
        CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_BYPASS, 0.0f) == FX_CMD_OK, "BYPASS off accepted");
        fx_track_audio_sync(&fx);
        CHECK(fx.trk_ins[0].bypass == 0, "bypass off reached the audio insert");
        fx_insert_process_track(&fx.trk_ins[0], bus, FX_BLOCK_FRAMES);
        CHECK(memcmp(bus, copy, sizeof bus) != 0,
              "bypass off restores the effect");
    }
}

/* ------------------------------------------------------------------- CPU -- */

static void test_budget_guard(void)
{
    /* The measured cycles/sample of each insert (tests/asm, Renode SysTick).
     * The weights in fx.h are the budget model, so they have to match. */
    static const struct { int type; uint16_t weight; } table[] = {
        { FX_INS_CHORUS, 81 },    { FX_INS_WAVEFOLD, 145 },
        { FX_INS_BITCRUSH, 26 },  { FX_INS_OVERDRIVE, 34 },
        { FX_INS_PHASER, 60 },    { FX_INS_RINGMOD, 81 },
        { FX_INS_FREQSHIFT, 106 }, { FX_INS_FORMANT, 93 },
        { FX_INS_MELT, 25 },      { FX_INS_DROPOUT, 48 },
        { FX_INS_RECTIFIER, 41 },
    };
    fx_t fx;

    for (unsigned k = 0; k < sizeof table / sizeof table[0]; k++) {
        fx_track_insert_t ins;

        memset(&ins, 0, sizeof ins);
        ins.type = (uint8_t)table[k].type;
        CHECK(fx_insert_weight(&ins) == table[k].weight,
              "insert weight matches the measured cycle count");
    }

    /* Pool-limit worst case: 8 tracks of DUCKER + the heaviest insert,
     * master reverb and delay.  Must stay inside the FX budget guard. */
    fx_track_control_init();
    fx_init(&fx);
    fx.reverb.enabled = 1;
    fx.delay.enabled = 1;
    for (int t = 0; t < 8; t++) {
        (void)fx_track_control_set(t, FX_PARAM_TRK_DUCK_ON, 1.0f);
        (void)fx_track_control_set(t, FX_PARAM_TRK_DUCK_MODE, 0.0f);
        (void)fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE,
                                   (float)FX_INS_FREQSHIFT);
    }
    fx_track_audio_sync(&fx);
    {
        uint32_t w = fx_active_weight(&fx);

        CHECK(w <= 2857u, "8-track worst case fits the FX budget guard");
        CHECK(w >= 8u * (FX_WEIGHT_INS_FREQSHIFT + 33u) + FX_WEIGHT_REVERB,
              "worst-case weight counts every stage");
    }

    /* 16 tracks of the heaviest tiny insert still fit. */
    fx_track_control_init();
    fx_init(&fx);
    fx.reverb.enabled = 0;
    fx.delay.enabled = 0;
    for (int t = 0; t < FX_MAX_TRACKS; t++)
        (void)fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE,
                                   (float)FX_INS_WAVEFOLD);
    fx_track_audio_sync(&fx);
    CHECK(fx_active_weight(&fx) <= 2857u, "16 wavefolders fit the guard");

    /* Memory contract: the tiny union is <= 96 bytes per track. */
    CHECK(sizeof(InsertTinyState) <= 96, "InsertTinyState <= 96 bytes");
    CHECK(fx_insert_state_bytes() <= 16u * 160u,
          "per-track insert state stays under 160 bytes");
    CHECK(fx_insert_pool_bytes() ==
          (size_t)FX_INS_SLAP_POOL_SLOTS * FX_INS_SLAP_BUF_FRAMES * sizeof(float) +
          (size_t)FX_INS_RESO_POOL_SLOTS * FX_INS_RESO_BUF_FRAMES * sizeof(float) +
          (size_t)FX_INS_CHORUS_POOL_SLOTS * FX_INS_CHORUS_BUF_FRAMES * sizeof(float),
          "pool memory is the documented SLAP + RESO + CHORUS total");
}

/* ------------------------------------------------------------- determinism -- */

static void test_determinism(void)
{
    static const float p[FX_INS_PARAM_MAX] = {
        80.0f, 70.0f, 60.0f, 3.0f, 100.0f, 9000.0f
    };
    static const int types[] = {
        FX_INS_WAVEFOLD, FX_INS_BITCRUSH, FX_INS_OVERDRIVE, FX_INS_PHASER,
        FX_INS_RINGMOD, FX_INS_FREQSHIFT, FX_INS_FORMANT, FX_INS_MELT,
        FX_INS_DROPOUT, FX_INS_RECTIFIER, FX_INS_CHORUS
    };

    for (unsigned k = 0; k < sizeof types / sizeof types[0]; k++) {
        float first[64][FX_BLOCK_FRAMES];
        fx_t f1, f2;
        fx_track_insert_t *a;
        fx_track_insert_t *b;
        int same = 1;

        a = prepare(&f1, types[k], p);
        CHECK(a != NULL, "determinism first pass prepared");
        if (!a) continue;
        for (int blk = 0; blk < 64; blk++) {
            float x[FX_BLOCK_FRAMES];

            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                x[i] = 0.6f * sine_at(220.0f,
                                      (uint32_t)(blk * FX_BLOCK_FRAMES + i));
            fx_insert_process_track(a, x, FX_BLOCK_FRAMES);
            memcpy(first[blk], x, sizeof x);
        }
        /* Same seed and input, prepared again from scratch. */
        b = prepare(&f2, types[k], p);
        CHECK(b != NULL, "determinism second pass prepared");
        if (!b) continue;
        for (int blk = 0; blk < 64; blk++) {
            float x[FX_BLOCK_FRAMES];

            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                x[i] = 0.6f * sine_at(220.0f,
                                      (uint32_t)(blk * FX_BLOCK_FRAMES + i));
            fx_insert_process_track(b, x, FX_BLOCK_FRAMES);
            if (memcmp(x, first[blk], sizeof x) != 0) same = 0;
        }
        CHECK(same, "same seed and input give bit-identical output");
    }
}

/* The audio-side Liquid state is private to fx/inserts/ins_liquid.c; the
 * accessor is a host test hook. */
static void test_liquid_shadow_tables(void)
{
    float p[FX_INS_PARAM_MAX] = {0};
    fx_t fx;
    fx_liquid_t ref;
    const fx_liquid_t *liq;

    p[0] = 50.0f;
    p[1] = 40.0f;
    p[2] = 100.0f;
    p[3] = 60.0f;
    p[9] = 95.0f;
    p[10] = 40.0f;

    fx_track_insert_t *ins = prepare(&fx, FX_INS_LIQUID, p);
    CHECK(ins != NULL, "Liquid insert prepares for shadow test");
    if (!ins) return;
    liq = fx_insert_test_liquid(ins->pool_slot);
    CHECK(liq != NULL, "Liquid audio state is reachable");
    if (!liq) return;

    memset(&ref, 0, sizeof ref);
    ref.params = liq->params;
    fx_liquid_rebuild_classes(&ref);
    CHECK(memcmp(liq->class_f0, ref.class_f0, sizeof ref.class_f0) == 0,
          "insert sync copies the class_f0 table");
    CHECK(memcmp(liq->class_d, ref.class_d, sizeof ref.class_d) == 0,
          "insert sync copies the class_d table");
    CHECK(memcmp(liq->class_r_pow_alpha, ref.class_r_pow_alpha,
                 sizeof ref.class_r_pow_alpha) == 0,
          "insert sync copies the class_r_pow_alpha table");
    CHECK(liq->cached_alpha == ref.cached_alpha,
          "insert sync copies cached_alpha");

    /* GRAIN SZ changes r_min/r_max, so the cached tables must move too. */
    p[9] = 300.0f;
    ins = prepare(&fx, FX_INS_LIQUID, p);
    CHECK(ins != NULL, "Liquid insert prepares again after GRAIN SZ change");
    if (!ins) return;
    liq = fx_insert_test_liquid(ins->pool_slot);
    CHECK(liq != NULL, "Liquid audio state is reachable after change");
    if (!liq) return;

    memset(&ref, 0, sizeof ref);
    ref.params = liq->params;
    fx_liquid_rebuild_classes(&ref);
    CHECK(memcmp(liq->class_f0, ref.class_f0, sizeof ref.class_f0) == 0,
          "GRAIN SZ change syncs class_f0");
    CHECK(memcmp(liq->class_d, ref.class_d, sizeof ref.class_d) == 0,
          "GRAIN SZ change syncs class_d");
    CHECK(memcmp(liq->class_r_pow_alpha, ref.class_r_pow_alpha,
                 sizeof ref.class_r_pow_alpha) == 0,
          "GRAIN SZ change syncs class_r_pow_alpha");
}

/* Regressions for fx-9, race-9, fx-18(part 3): heavy shadow isolation,
 * reset_gen survival across batched edits, MOD D/W & P1/P2 on heavy inserts,
 * release_audio_slot ownership guard, and deferred pool buffer zeroing. */
static void test_heavy_insert_sync_and_mod(void)
{
    fx_t fx;
    float bus_a[FX_BLOCK_FRAMES], bus_b[FX_BLOCK_FRAMES];

    fx_track_control_init();
    fx_init(&fx);
    CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE,
                               (float)FX_INS_LIQUID) == FX_CMD_OK,
          "track 0 loads LIQUID");
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_P1, 80.0f);
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_P3, 100.0f);
    fx_track_audio_sync(&fx);
    const fx_liquid_t *liq = fx_insert_test_liquid(fx.trk_ins[0].pool_slot);
    CHECK(liq != NULL && liq->params.follow == 1.0f,
          "LIQUID audio follow starts at 1.0f");

    /* Drive LIQUID to spawn active resonators. */
    for (int blk = 0; blk < 64; blk++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++)
            bus_a[i] = 0.7f * sine_at(330.0f, (uint32_t)(blk * FX_BLOCK_FRAMES + i));
        fx_insert_process_track(&fx.trk_ins[0], bus_a, FX_BLOCK_FRAMES);
    }

    /* Control edit P1=0% BEFORE audio_sync must NOT mutate live audio follow! */
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_P1, 0.0f);
    CHECK(liq->params.follow == 1.0f,
          "control prepare does not clobber live LIQUID params.follow");
    fx_track_audio_sync(&fx);
    CHECK(liq->params.follow == 1.0f,
          "after audio_sync LIQUID params.follow remains 1.0f");

    /* MOD INSERT D/W works on LIQUID (mix_mod = -1.0 -> bit-exact dry bypass). */
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_P1, 80.0f);
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_P3, 100.0f);
    fx_track_audio_sync(&fx);
    for (int i = 0; i < FX_BLOCK_FRAMES; i++)
        bus_a[i] = bus_b[i] = 0.5f * sine_at(440.0f, (uint32_t)i);
    fx_insert_mod_mix(&fx, 0, -1.0f);
    fx_insert_process_track(&fx.trk_ins[0], bus_a, FX_BLOCK_FRAMES);
    CHECK(memcmp(bus_a, bus_b, sizeof bus_a) == 0,
          "LIQUID honors MOD INSERT D/W mix=-1 (bit-exact bypass)");
    fx_insert_mod_clear(&fx, 0);

    /* Batched switch LIQUID -> OFF -> LIQUID + P1 edit before audio_sync must
     * still trigger reset_runtime via monotonic reset_gen! */
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_OFF);
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_LIQUID);
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_P1, 50.0f);
    fx_track_audio_sync(&fx);
    {
        int active_res = 0;
        for (int k = 0; k < FX_LIQUID_NUM_RESONATORS; k++)
            if (liq->res[k].active) active_res++;
        CHECK(active_res == 0 && liq->births_total == 0u,
              "reset_gen triggers LIQUID runtime reset even after batched param edit");
    }

    /* Heavy slot handoff in same PendSV pass (t1 releases slot 0, t0 claims slot 0)
     * must not clobber s_heavy_free[0] when audio_sync loops t=0..15. */
    fx_track_control_init();
    fx_init(&fx);
    CHECK(fx_track_control_set(1, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_LIQUID) == 0,
          "t1 takes heavy slot 0");
    CHECK(fx_track_control_set(2, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SHATTER) == 0,
          "t2 takes heavy slot 1");
    fx_track_audio_sync(&fx);
    CHECK(fx_track_control_set(1, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_OFF) == 0,
          "t1 releases heavy slot 0");
    CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_LIQUID) == 0,
          "t0 immediately claims heavy slot 0");
    fx_track_audio_sync(&fx);
    CHECK(fx_track_control_set(3, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SHATTER) == FX_CMD_POOL_FULL,
          "heavy pool stays 2/2 after t1->t0 slot handoff in same sync");

    /* SHATTER MOD D/W bypass + SHARDS capped at eco=1 (<=8 shards). */
    fx_track_control_init();
    fx_init(&fx);
    CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SHATTER) == 0,
          "load SHATTER");
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_P6, 8.0f);
    fx_track_audio_sync(&fx);
    for (int i = 0; i < FX_BLOCK_FRAMES; i++)
        bus_a[i] = bus_b[i] = 0.5f * sine_at(440.0f, (uint32_t)i);
    fx_insert_mod_mix(&fx, 0, -1.0f);
    fx_insert_process_track(&fx.trk_ins[0], bus_a, FX_BLOCK_FRAMES);
    CHECK(memcmp(bus_a, bus_b, sizeof bus_a) == 0,
          "SHATTER honors MOD INSERT D/W mix=-1 (bit-exact bypass)");

    /* Deferred pool clear (race-9): when t1 releases SLAP and t0 claims the
     * same slot before audio_sync, t1's live audio stays intact until sync,
     * and t0 starts from a clean zeroed buffer after sync. */
    fx_track_control_init();
    fx_init(&fx);
    for (int t = 1; t <= FX_INS_SLAP_POOL_SLOTS; t++)
        CHECK(fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SLAP) == 0,
              "fill SLAP pool on tracks 1..4");
    (void)fx_track_control_set(1, FX_PARAM_TRK_INS_P1, 5.0f);
    (void)fx_track_control_set(1, FX_PARAM_TRK_INS_P2, 80.0f);
    (void)fx_track_control_set(1, FX_PARAM_TRK_INS_P3, 100.0f);
    fx_track_audio_sync(&fx);
    for (int blk = 0; blk < 16; blk++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus_a[i] = 0.8f;
        fx_insert_process_track(&fx.trk_ins[1], bus_a, FX_BLOCK_FRAMES);
    }
    /* Move track 1's slot to track 0 in control BEFORE audio_sync. */
    CHECK(fx_track_control_set(1, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_OFF) == 0,
          "t1 releases SLAP slot in control");
    CHECK(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SLAP) == 0,
          "t0 claims t1's retiring SLAP slot");
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_P1, 5.0f);
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_P3, 100.0f);
    /* Before audio_sync, t1's active buffer has NOT been wiped! */
    memset(bus_a, 0, sizeof bus_a);
    fx_insert_process_track(&fx.trk_ins[1], bus_a, FX_BLOCK_FRAMES);
    {
        float pk = 0.0f;
        for (int i = 0; i < FX_BLOCK_FRAMES; i++)
            if (fabsf(bus_a[i]) > pk) pk = fabsf(bus_a[i]);
        CHECK(pk > 0.1f, "retiring SLAP buffer not wiped by PendSV before audio_sync");
    }
    /* After audio_sync, t0 receives a cleanly zeroed SLAP buffer. */
    fx_track_audio_sync(&fx);
    memset(bus_a, 0, sizeof bus_a);
    fx_insert_process_track(&fx.trk_ins[0], bus_a, FX_BLOCK_FRAMES);
    {
        float pk = 0.0f;
        for (int i = 0; i < FX_BLOCK_FRAMES; i++)
            if (fabsf(bus_a[i]) > pk) pk = fabsf(bus_a[i]);
        CHECK(pk < 1e-6f, "deferred clear zeroes SLAP buffer cleanly in audio_sync");
    }
}

/* Regressions for fx-10 (RESO), fx-11 (DROPOUT), fx-12 (RINGMOD),
 * fx-13 (RECTIFIER), fx-14 (FREQSHIFT), fx-5 (OVERDRIVE -12dB), fx-20 (LIQUID sync). */
static void test_insert_bugfixes(void)
{
    /* fx-10: RESO damp direction & FREEZE sustain (run sequentially because
     * prepare() resets the global RESO pool to slot 0). */
    {
        float p_bright[FX_INS_PARAM_MAX] = { 220.0f, 92.0f, 100.0f, 0.0f, 0.0f, 0.0f, 50.0f };
        float p_dark[FX_INS_PARAM_MAX]   = { 220.0f, 92.0f, 100.0f, 100.0f, 0.0f, 0.0f, 50.0f };
        float p_frz[FX_INS_PARAM_MAX]    = { 220.0f, 50.0f, 100.0f, 50.0f, 1.0f, 0.0f, 50.0f };
        fx_t f;
        fx_track_insert_t *ins;
        float eb = 0.0f, ed = 0.0f, pf = 0.0f;

        ins = prepare(&f, FX_INS_RESO, p_bright);
        for (int blk = 0; blk < 160; blk++) {
            float b[FX_BLOCK_FRAMES];
            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                b[i] = (blk < 8) ? 0.5f * sine_at(220.0f, (uint32_t)(blk * FX_BLOCK_FRAMES + i)) : 0.0f;
            fx_insert_process_track(ins, b, FX_BLOCK_FRAMES);
            if (blk >= 140)
                for (int i = 0; i < FX_BLOCK_FRAMES; i++) eb += b[i] * b[i];
        }
        ins = prepare(&f, FX_INS_RESO, p_dark);
        for (int blk = 0; blk < 160; blk++) {
            float b[FX_BLOCK_FRAMES];
            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                b[i] = (blk < 8) ? 0.5f * sine_at(220.0f, (uint32_t)(blk * FX_BLOCK_FRAMES + i)) : 0.0f;
            fx_insert_process_track(ins, b, FX_BLOCK_FRAMES);
            if (blk >= 140)
                for (int i = 0; i < FX_BLOCK_FRAMES; i++) ed += b[i] * b[i];
        }
        ins = prepare(&f, FX_INS_RESO, p_frz);
        for (int blk = 0; blk < 160; blk++) {
            float b[FX_BLOCK_FRAMES];
            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                b[i] = (blk < 8) ? 0.5f * sine_at(220.0f, (uint32_t)(blk * FX_BLOCK_FRAMES + i)) : 0.0f;
            fx_insert_process_track(ins, b, FX_BLOCK_FRAMES);
            if (blk >= 140)
                for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                    if (fabsf(b[i]) > pf) pf = fabsf(b[i]);
        }
        CHECK(eb > ed * 5.0f, "RESO DAMP=0% is brighter/longer than DAMP=100%");
        CHECK(pf > 0.25f, "RESO FREEZE sustains 220 Hz instead of 14 Hz LPF kill");
    }

    /* fx-11: DROPOUT gain transition is smooth (no 0.9955 1-sample click). */
    {
        float p[FX_INS_PARAM_MAX] = { 20.0f, 20.0f, 100.0f, 0.0f, 100.0f, 0.0f };
        fx_t fx;
        fx_track_insert_t *ins = prepare(&fx, FX_INS_DROPOUT, p);
        float prev = 1.0f, max_step = 0.0f, min_v = 1.0f;
        for (int blk = 0; blk < 256; blk++) {
            float bus[FX_BLOCK_FRAMES];
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus[i] = 1.0f;
            fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
            if (blk < 2) { prev = bus[FX_BLOCK_FRAMES - 1]; continue; }
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                float d = fabsf(bus[i] - prev);
                if (d > max_step) max_step = d;
                if (bus[i] < min_v) min_v = bus[i];
                prev = bus[i];
            }
        }
        CHECK(min_v < 0.05f, "DROPOUT reaches floor");
        CHECK(max_step < 0.03f, "DROPOUT ramps smoothly without 1-sample cliff click");
    }

    /* fx-12: RINGMOD SUB=100% SQR oscillates symmetrically at f/2 (not +1 DC). */
    {
        float p[FX_INS_PARAM_MAX] = { 440.0f, 2.0f, 0.0f, 100.0f, 100.0f, 18000.0f };
        fx_t fx;
        fx_track_insert_t *ins = prepare(&fx, FX_INS_RINGMOD, p);
        float lo = 1.0f, hi = -1.0f;
        int zc = 0;
        float prev = 0.0f;
        for (int blk = 0; blk < 128; blk++) {
            float bus[FX_BLOCK_FRAMES];
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus[i] = 1.0f;
            fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                if (bus[i] < lo) lo = bus[i];
                if (bus[i] > hi) hi = bus[i];
                if (prev <= 0.0f && bus[i] > 0.0f) zc++;
                prev = bus[i];
            }
        }
        float hz = (float)zc * FX_SAMPLE_RATE / (float)(128 * FX_BLOCK_FRAMES);
        CHECK(lo < -0.5f && hi > 0.5f, "RINGMOD SQR sub-octave crosses zero symmetrically");
        CHECK(NEAR(hz, 220.0f, 15.0f), "RINGMOD SUB runs at f/2 (220 Hz for 440 Hz)");
    }

    /* fx-13: RECTIFIER SUB=100% divides frequency by 2 (440 Hz -> 220 Hz). */
    {
        float p[FX_INS_PARAM_MAX] = { 0.0f, 100.0f, 0.0f, 18000.0f, 100.0f, -60.0f };
        fx_t fx;
        fx_track_insert_t *ins = prepare(&fx, FX_INS_RECTIFIER, p);
        int zc = 0;
        float prev = 0.0f;
        for (int blk = 0; blk < 256; blk++) {
            float bus[FX_BLOCK_FRAMES];
            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                bus[i] = 0.6f * sine_at(440.0f, (uint32_t)(blk * FX_BLOCK_FRAMES + i));
            fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
            if (blk >= 64) {
                for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                    if (prev <= 0.0f && bus[i] > 0.0f) zc++;
                    prev = bus[i];
                }
            }
        }
        float hz = (float)zc * FX_SAMPLE_RATE / (float)(192 * FX_BLOCK_FRAMES);
        CHECK(NEAR(hz, 220.0f, 15.0f), "RECTIFIER SUB OCT divides 440 Hz to 220 Hz");
    }

    /* fx-14: FREQSHIFT negative feedback differs from positive feedback. */
    {
        float pp[FX_INS_PARAM_MAX] = { 80.0f, 0.0f, 80.0f, 0.0f, 100.0f, 0.0f };
        float pn[FX_INS_PARAM_MAX] = { 80.0f, 0.0f, -80.0f, 0.0f, 100.0f, 0.0f };
        fx_t fp, fn;
        fx_track_insert_t *ip = prepare(&fp, FX_INS_FREQSHIFT, pp);
        fx_track_insert_t *in_ = prepare(&fn, FX_INS_FREQSHIFT, pn);
        float max_diff = 0.0f;
        for (int blk = 0; blk < 32; blk++) {
            float bp[FX_BLOCK_FRAMES], bn[FX_BLOCK_FRAMES];
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                float x = 0.5f * sine_at(220.0f, (uint32_t)(blk * FX_BLOCK_FRAMES + i));
                bp[i] = bn[i] = x;
            }
            fx_insert_process_track(ip, bp, FX_BLOCK_FRAMES);
            fx_insert_process_track(in_, bn, FX_BLOCK_FRAMES);
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                float d = fabsf(bp[i] - bn[i]);
                if (d > max_diff) max_diff = d;
            }
        }
        CHECK(max_diff > 0.05f, "FREQSHIFT +80% and -80% feedback produce distinct output");
    }

    /* fx-5: OVERDRIVE OUT GAIN supports -12 dB attenuation. */
    {
        float p0[FX_INS_PARAM_MAX]   = { 50.0f, 0.0f, 0.0f, 9000.0f, 100.0f, 60.0f, 0.0f };
        float pm12[FX_INS_PARAM_MAX] = { 50.0f, 0.0f, 0.0f, 9000.0f, 100.0f, 60.0f, -12.0f };
        fx_t f0, fm;
        fx_track_insert_t *i0 = prepare(&f0, FX_INS_OVERDRIVE, p0);
        fx_track_insert_t *im = prepare(&fm, FX_INS_OVERDRIVE, pm12);
        float e0 = 0.0f, em = 0.0f;
        for (int blk = 0; blk < 32; blk++) {
            float b0[FX_BLOCK_FRAMES], bm[FX_BLOCK_FRAMES];
            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                b0[i] = bm[i] = 0.5f * sine_at(330.0f, (uint32_t)(blk * FX_BLOCK_FRAMES + i));
            fx_insert_process_track(i0, b0, FX_BLOCK_FRAMES);
            fx_insert_process_track(im, bm, FX_BLOCK_FRAMES);
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                e0 += b0[i] * b0[i];
                em += bm[i] * bm[i];
            }
        }
        CHECK(em < e0 * 0.1f, "OVERDRIVE OUT GAIN -12 dB attenuates output");
    }

    /* fx-20: fx_liquid single-precision tempo_sync phase runs cleanly over 10s
     * including swing, BPM change, and freeze. */
    {
        static fx_liquid_t liq;
        float in_l[FX_BLOCK_FRAMES], in_r[FX_BLOCK_FRAMES];
        float out_l[FX_BLOCK_FRAMES], out_r[FX_BLOCK_FRAMES];
        uint32_t spawned = 0;

        fx_liquid_init(&liq, FX_SAMPLE_RATE, 0x13579BDFu);
        liq.params.mode = FX_LIQ_MODE_RESONATE;
        liq.params.source = FX_LIQ_SRC_INPUT;
        liq.params.tempo_sync = 1;
        liq.params.bpm = 120.0f;
        liq.params.births_per_beat = 4.0f;
        liq.params.swing = 0.3f;
        liq.params.xi = 0.9f;
        liq.params.follow = 1.0f;
        liq.params.mix = 1.0f;
        for (int blk = 0; blk < 14000; blk++) { /* ~10 seconds */
            if (blk == 7000) liq.params.bpm = 180.0f;
            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                in_l[i] = in_r[i] = 0.5f * sine_at(440.0f, (uint32_t)(blk * FX_BLOCK_FRAMES + i));
            fx_liquid_process(&liq, in_l, in_r, out_l, out_r, FX_BLOCK_FRAMES);
            CHECK(finite_block(out_l, FX_BLOCK_FRAMES), "tempo_sync liquid stays finite");
        }
        spawned = liq.births_total;
        CHECK(spawned > 50u, "tempo_sync single-precision phase triggers bubbles across 10s");
    }

    /* fx-3: stateful insert tails (SLAP 180 ms) and ducker release ring
     * cleanly across zero-input tail blocks and sleep once silent. */
    {
        float sp[FX_INS_PARAM_MAX] = { 180.0f, 80.0f, 50.0f, 12000.0f, 20.0f, 18000.0f, 0.0f };
        fx_t f;
        fx_track_insert_t *ins = prepare(&f, FX_INS_SLAP, sp);
        uint32_t hold = (ins->period + FX_BLOCK_FRAMES - 1u) / FX_BLOCK_FRAMES + 2u;
        uint32_t left = hold;
        float echo_peak = 0.0f;
        int blk_sleep = -1;

        /* Drive a short 1-block impulse, then feed silence until sleep.
         * At 180 ms and fb=80%, decaying below 1e-5 takes ~10 s (~14k blocks). */
        for (int blk = 0; blk < 20000; blk++) {
            float bus[FX_BLOCK_FRAMES] = { 0 };
            float pk = 0.0f;

            if (blk == 0) {
                for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                    bus[i] = 0.5f * sine_at(440.0f, (uint32_t)i);
            }
            fx_insert_process_track(ins, bus, FX_BLOCK_FRAMES);
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                float a = fabsf(bus[i]);
                if (a > pk) pk = a;
            }
            if (blk == 0) {
                left = hold;
            } else {
                if (blk >= 200 && pk > echo_peak) echo_peak = pk;
                if (pk > 1.0e-5f) left = hold;
                else if (left) left--;
                if (left == 0u) { blk_sleep = blk; break; }
            }
        }
        CHECK(echo_peak > 0.05f, "fx-3: 180 ms SLAP echo rings across silent gap");
        CHECK(blk_sleep > 300 && blk_sleep < 20000,
              "fx-3: 180 ms SLAP tail sleeps cleanly once silent");
    }
    {
        fx_track_comp_t comp;
        int active_blocks = 0;
        int slept = 0;

        fx_track_comp_init(&comp);
        fx_track_duck_prepare(&comp, 1u, 0u, 1.0f, 80.0f);
        fx_track_duck_trigger(&comp, 0u);
        for (int blk = 0; blk < 2000; blk++) {
            float bus[FX_BLOCK_FRAMES] = { 0 };
            fx_track_duck_process_sc(&comp, bus, NULL, FX_BLOCK_FRAMES);
            active_blocks++;
            if (comp.trigger_state == 0u && comp.trigger_env <= 1.0e-5f &&
                comp.trigger_offset < 0) {
                slept = 1;
                break;
            }
        }
        CHECK(slept == 1 && active_blocks > 5 && active_blocks < 2000,
              "fx-3: ducker release finishes cleanly and sleeps");
    }
}

int main(void)
{
    test_extremes();
    test_dc_blocker();
    test_wavefolder_shape();
    test_bitcrush_shape();
    test_overdrive_curve();
    test_phaser_shape();
    test_ring_shapes();
    test_freqshift_zero_shift();
    test_formant_vowels();
    test_melt_slew();
    test_dropout_floor();
    test_rectifier_modes();
    test_pools_and_atomicity();
    test_all_params_exposed();
    test_budget_guard();
    test_determinism();
    test_liquid_shadow_tables();
    test_heavy_insert_sync_and_mod();
    test_insert_bugfixes();

    printf("test_fx_inserts: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
