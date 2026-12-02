/* BUG_HUNT P12: on the board build (PLAY=1) the reverb input was decimated to
 * 22.05 kHz with a bare two-sample average.  Everything between 11 and 22 kHz
 * folded into the audible range (hats, bright saws), which the tail turned into
 * a bit-crushed wash.  A 15 kHz tone must come out far quieter than a 3 kHz
 * tone of the same level once the half-band decimator is used. */
#include "fx/fx.h"
#include "fx/fx_reverb.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int checks, failures;

#define CHECK(c, m) do { checks++; if (!(c)) { failures++; \
    printf("FAIL: %s (line %d)\n", m, __LINE__); } } while (0)

static double tone_rms(float hz)
{
    static fx_reverb_t rev;
    fx_reverb_params_t p;
    static float in[FX_BLOCK_FRAMES], ol[FX_BLOCK_FRAMES], orr[FX_BLOCK_FRAMES];
    double acc = 0.0;
    long n = 0;
    uint32_t t = 0;

    fx_reverb_params_default(&p);
    p.mix = 1.0f;
    fx_reverb_init(&rev);
    fx_reverb_prepare(&rev, &p);
    for (int b = 0; b < 400; b++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++, t++)
            in[i] = 0.5f * sinf(6.2831853f * hz * (float)t / 44100.0f);
        fx_reverb_process(&rev, in, in, ol, orr, FX_BLOCK_FRAMES);
        if (b >= 200)
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                acc += (double)ol[i] * (double)ol[i] + (double)orr[i] * (double)orr[i];
                n += 2;
            }
    }
    return sqrt(acc / (double)n);
}

static void last_block_halves(double *first, double *second)
{
    static fx_reverb_t rev;
    fx_reverb_params_t p;
    static float in[FX_BLOCK_FRAMES], ol[FX_BLOCK_FRAMES], orr[FX_BLOCK_FRAMES];
    uint32_t t = 0;
    double a = 0.0, b = 0.0;

    fx_reverb_params_default(&p);
    p.mix = 1.0f;
    fx_reverb_init(&rev);
    fx_reverb_prepare(&rev, &p);
    for (int blk = 0; blk < 400; blk++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++, t++)
            in[i] = 0.5f * sinf(6.2831853f * 3000.0f * (float)t / 44100.0f);
        fx_reverb_process(&rev, in, in, ol, orr, FX_BLOCK_FRAMES);
    }
    for (int i = 0; i < FX_BLOCK_FRAMES / 2; i++) {
        a += (double)ol[i] * (double)ol[i];
        b += (double)ol[i + FX_BLOCK_FRAMES / 2] * (double)ol[i + FX_BLOCK_FRAMES / 2];
    }
    *first = sqrt(a / (double)(FX_BLOCK_FRAMES / 2));
    *second = sqrt(b / (double)(FX_BLOCK_FRAMES / 2));
}

#define IMG_CAP 32768

static double tone_level(const float *x, int n, double hz)
{
    const double two_pi = (double)2.0f * acos((double)-1.0f);
    double re = 0.0, im = 0.0, wsum = 0.0;

    for (int i = 0; i < n; i++) {
        double w = (double)0.5 - (double)0.5 * cos(two_pi * (double)i / (double)(n - 1));
        double ph = two_pi * hz * (double)i / (double)44100.0f;

        re += w * (double)x[i] * cos(ph);
        im -= w * (double)x[i] * sin(ph);
        wsum += w;
    }
    return (double)2.0f * sqrt(re * re + im * im) / wsum;
}

static double image_ratio(void)
{
    static fx_reverb_t rev;
    fx_reverb_params_t p;
    static float in[FX_BLOCK_FRAMES], ol[FX_BLOCK_FRAMES], orr[FX_BLOCK_FRAMES];
    static float cap[IMG_CAP];
    uint32_t t = 0;
    int pos = 0;

    fx_reverb_params_default(&p);
    p.predelay_ms = 0.0f;
    p.decay_s = 2.0f;
    p.damping_hz = 10000.0f;
    p.lowcut_hz = 20.0f;
    p.mod_depth = 0.0f;
    p.mix = 1.0f;
    fx_reverb_init(&rev);
    fx_reverb_prepare(&rev, &p);
    for (int blk = 0; blk < 400 + IMG_CAP / FX_BLOCK_FRAMES; blk++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++, t++)
            in[i] = 0.5f * sinf(6.2831853f * 5500.0f * (float)t / 44100.0f);
        fx_reverb_process(&rev, in, in, ol, orr, FX_BLOCK_FRAMES);
        if (blk >= 400)
            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                cap[pos++] = ol[i];
    }
    double lo = tone_level(cap, IMG_CAP, 5500.0);
    double hi = tone_level(cap, IMG_CAP, 16550.0);

    printf("5.5 kHz level %.6f, 16.55 kHz image %.6f, ratio %.4f\n", lo, hi, hi / lo);
    return hi / lo;
}

int main(void)
{
#if !PLAY
    printf("test_reverb_play must be built with -DPLAY=1\n");
    return 1;
#endif
    double lo = tone_rms(3000.0f), hi = tone_rms(15000.0f);
    double alias = tone_rms(19000.0f);
    double h0, h1;

    CHECK(lo > (double)1.0e-4f, "a 3 kHz tone reaches the reverb output");
    CHECK(hi < (double)0.15f * lo,
          "a 15 kHz tone is attenuated at least 16 dB before the half-rate tank");
    printf("3 kHz rms %.5f, 15 kHz rms %.5f, ratio %.3f\n", lo, hi, hi / lo);

    CHECK(alias < (double)0.02f * lo,
          "a 19 kHz tone folds back at least 34 dB below a 3 kHz tone");
    printf("19 kHz rms %.5f, ratio %.4f\n", alias, alias / lo);

    last_block_halves(&h0, &h1);
    CHECK(h0 > (double)1.0e-4f, "the first half of a 64-frame block has reverb");
    CHECK(h1 > (double)0.5f * h0,
          "the second half of a 64-frame block has reverb too (no half-block gap)");
    printf("64-frame block halves rms %.5f %.5f\n", h0, h1);

    double img = image_ratio();
    CHECK(img < (double)0.10f,
          "a 5.5 kHz tone has no 16.55 kHz image stronger than -20 dB");
    printf("test_reverb_play: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
