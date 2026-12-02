/* Accuracy of engine/dsp_lut.h against libm (host). */
#include <math.h>
#include <stdio.h>
#include "dsp_lut.h"
#include "sine_table.h"

static int fails;

static void report(const char *name, double err, double limit)
{
    int ok = err < limit;

    if (!ok) fails++;
    printf("%-26s max error %.3g (limit %.3g) %s\n", name, err, limit, ok ? "ok" : "FAIL");
}

int main(void)
{
    double e;
    int i;

    e = 0.0;
    for (i = 0; i <= 200000; i++) {
        float x = -40.0f + 80.0f * (float)i / 200000.0f;
        double r = exp2((double)x);
        double d = fabs((double)dsp_lut_exp2(x) - r) / r;
        if (d > e) e = d;
    }
    report("exp2 [-40, 40] (rel)", e, 3e-6);

    e = 0.0;
    for (i = 0; i <= 200000; i++) {
        float x = -20.0f + 40.0f * (float)i / 200000.0f;
        double r = exp((double)x);
        double d = fabs((double)dsp_lut_exp(x) - r) / r;
        if (d > e) e = d;
    }
    report("exp [-20, 20] (rel)", e, 3e-6);

    e = 0.0;
    for (i = 1; i <= 200000; i++) {
        float x = 1e-4f + 2000.0f * (float)i / 200000.0f;
        double d = fabs((double)dsp_lut_log2(x) - log2((double)x));
        if (d > e) e = d;
    }
    report("log2 (abs)", e, 4e-6);

    e = 0.0;
    for (i = 1; i <= 2000; i++) {
        float a = 0.05f * (float)i, b = -2.0f + 4.0f * (float)(i % 97) / 96.0f;
        double r = pow((double)a, (double)b);
        double d = fabs((double)dsp_lut_pow(a, b) - r) / r;
        if (d > e) e = d;
    }
    report("pow (rel)", e, 2e-5);

    e = 0.0;
    for (i = 1; i <= 200000; i++) {
        float x = 1e-3f + 100.0f * (float)i / 200000.0f;
        double r = 1.0 / (double)x;
        double d = fabs((double)dsp_lut_recip(x) - r) / r;
        if (d > e) e = d;
    }
    report("recip (rel)", e, 5e-6);

    e = 0.0;
    for (i = 0; i <= 200000; i++) {
        float x = -50.0f + 100.0f * (float)i / 200000.0f;
        double d1 = fabs((double)dsp_lut_sin(x) - sin((double)x));
        double d2 = fabs((double)dsp_lut_cos(x) - cos((double)x));
        if (d1 > e) e = d1;
        if (d2 > e) e = d2;
    }
    report("sin/cos [-50, 50] (abs)", e, 8e-6);

    e = 0.0;
    for (i = 0; i <= 400; i++) {
        for (int k = 0; k <= 400; k++) {
            float y = -2.0f + 4.0f * (float)i / 400.0f, x = -2.0f + 4.0f * (float)k / 400.0f;
            if (x == 0.0f && y == 0.0f) continue;
            double d = fabs((double)dsp_lut_atan2(y, x) - atan2((double)y, (double)x));
            if (d > 3.14) d = fabs(d - 6.283185307);
            if (d > e) e = d;
        }
    }
    report("atan2 (abs, rad)", e, 3e-6);

    e = 0.0;
    for (i = 0; i <= 46000; i++) {
        float w = 0.46f * (float)i / 46000.0f;
        double r = tan(3.14159265358979 * (double)w);
        double d = r > 1e-6 ? fabs((double)dsp_lut_tanpi(w) - r) / r : fabs((double)dsp_lut_tanpi(w) - r);
        if (d > e) e = d;
    }
    report("tan(pi w) w <= 0.46 (rel)", e, 2e-4);

    /* dsp_sine_table4096 is rebuilt at init from its quarter wave; check the
     * rebuild against libm and the symmetry the fold assumes. */
    dsp_sine_table4096_init();
    e = 0.0;
    for (i = 0; i < DSP_SINE_TABLE4096_SIZE; i++) {
        double r = sin(6.283185307179586 * (double)i / (double)DSP_SINE_TABLE4096_SIZE);
        double d = fabs((double)dsp_sine_table4096[i] - r);
        if (d > e) e = d;
    }
    report("sine 4096 (abs)", e, 1e-6);

    {
        int bad = 0;

        /* Every pair folds by odd symmetry except the half turn itself,
         * where sin(pi) rounds to 1.2e-16 rather than 0. */
        for (i = 1; i < DSP_SINE_TABLE4096_SIZE / 2; i++)
            if (dsp_sine_table4096[DSP_SINE_TABLE4096_SIZE - i] !=
                -dsp_sine_table4096[i]) bad++;
        printf("%-26s %d bad %s\n", "sine 4096 odd symmetry", bad,
               bad ? "FAIL" : "ok");
        if (bad) fails++;
    }

    printf("%s\n", fails ? "DSP LUT TEST FAILED" : "dsp_lut: all ok");
    return fails ? 1 : 0;
}
