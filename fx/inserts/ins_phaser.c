/* PHASER: 2-6 first-order allpass stages swept by a sine LFO. */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

/* First-order allpass coefficient for a break at fc, with the recurrence
 * y[n] = -a u[n] + u[n-1] + a y[n-1].  The design's literal
 * (t - 1) / (t + 1) puts the -90 degree point at the *reflected* frequency
 * tan(w/2) = 1/t; the reciprocal prewarp below keeps the break at fc, which
 * is what "modulate break frequency f_c" requires. */
float fx_ins_allpass_coef_ref(float fc)
{
    float w = fc * (1.0f / FX_SAMPLE_RATE);
    float t;

    if (w < 0.0001f) w = 0.0001f;
    if (w > 0.46f) w = 0.46f;
    t = dsp_lut_tanpi(w);
    return (1.0f - t) / (1.0f + t);
}

void fx_ins_phaser_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float rate = ins_clampf(ins_pv(p, n, 0, 0.5f), 0.05f, 5.0f);
    ins->p[0] = rate * (1.0f / FX_SAMPLE_RATE);
    ins->p[1] = ins_clampf(ins_pv(p, n, 1, 50.0f) * 0.01f, 0.0f, 1.0f) * 3.0f;
    ins->p[2] = ins_clampf(ins_pv(p, n, 2, 40.0f) * 0.01f, -0.85f, 0.85f);
    ins->p[3] = ins_clampf(ins_pv(p, n, 3, 600.0f), 100.0f, 4000.0f);
    ins->p[4] = (float)(2 + 2 * (int)(ins_clampf(ins_pv(p, n, 5, 1.0f), 0.0f, 2.0f) + 0.5f));
    ins->p[5] = ins_clampf(ins_pv(p, n, 6, 90.0f), 0.0f, 180.0f);
}

void fx_ins_phaser_process(fx_track_insert_t *ins, float *restrict bus,
                           uint32_t frames, float mix, float dry_g)
{
    const float inc = ins->p[0];
    const float depth_oct = ins->p[1];
    const float fb = ins->p[2];
    const float center = ins->p[3];
    const int stages = (int)ins->p[4];
    float ph = ins->tiny.phaser.ph;
    float lfo = dsp_lut_sin_inl(2.0f * 3.14159265f * ph);
    float fc = center * dsp_lut_exp2(depth_oct * lfo);

    if (fc < 20.0f) fc = 20.0f;
    if (fc > FX_SAMPLE_RATE * 0.45f) fc = FX_SAMPLE_RATE * 0.45f;
    {
        const float a = fx_ins_allpass_coef_ref(fc);
        const float half_mix = 0.5f * mix;
        const float x_gain = dry_g + half_mix;
        float u1 = ins->tiny.phaser.u1;
        float fbp = ins->tiny.phaser.fb;
        float ys[6];

        ins->tiny.phaser.a = a;
        for (int m = 0; m < 6; m++) ys[m] = ins->tiny.phaser.y[m];
        for (uint32_t i = 0; i < frames; i++) {
            float x = bus[i];
            float u = x + fb * fbp;     /* u_1[n] */
            float u1n = u;
            float prev = u1;            /* u_1[n-1] */
            float y = 0.0f;

            for (int m = 0; m < stages; m++) {
                float ym1 = ys[m];

                y = prev + a * (ym1 - u);
                prev = ym1;             /* u_{m+1}[n-1] */
                ys[m] = y;
                u = y;
            }
            u1 = u1n;
            fbp = y;
            bus[i] = x_gain * x + half_mix * y;
        }
        for (int m = 0; m < 6; m++)
            ins->tiny.phaser.y[m] = fx_flush_denormal(ys[m]);
        ins->tiny.phaser.u1 = fx_flush_denormal(u1);
        ins->tiny.phaser.fb = fx_flush_denormal(fbp);
    }
    ph += inc * (float)frames;
    if (ph >= 1.0f) ph -= (float)(uint32_t)ph;
    ins->tiny.phaser.ph = ph;
}
