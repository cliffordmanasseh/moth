/* WAVEFOLD: 1-4 stage sine wavefolder. */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

/* sin(pi/2 * x): odd, period 4.  The argument is reflected into [0, 1] with
 * the sign of the (2, 4) half, then a degree-7 odd polynomial (error < 1e-5
 * on [0, 1]).  Branch-free: two conditional selects per stage. */
static inline float ins_sinefold(float x)
{
    float ax = x < 0.0f ? -x : x;
    int32_t n = (int32_t)(ax * 0.25f);
    float m = ax - 4.0f * (float)n;                /* [0, 4) */
    float flip = m > 2.0f ? -1.0f : 1.0f;

    m = 2.0f - (m > 2.0f ? m - 2.0f : 2.0f - m);   /* [0, 2] */
    m = 1.0f - (m > 1.0f ? m - 1.0f : 1.0f - m);   /* [0, 1] */
    {
        float m2 = m * m;
        float s = m * (1.5707963f + m2 * (-0.6459641f +
                  m2 * (0.07969263f + m2 * (-0.004681754f))));

        s *= flip;
        return x < 0.0f ? -s : s;
    }
}

float fx_ins_sinefold_ref(float x)
{
    return ins_sinefold(x);
}

static inline float ins_fold_stages(float u, int stages)
{
    switch (stages) {
    case 4: u = ins_sinefold(u); /* fall through */
    case 3: u = ins_sinefold(u); /* fall through */
    case 2: u = ins_sinefold(u); /* fall through */
    case 1: u = ins_sinefold(u); break;
    default: break;
    }
    return u;
}

/* Number of direction reversals of the K-stage folder over
 * x in [-1, 1] at the given drive: used by the fold-count test. */
int fx_ins_fold_count(float g, float bias, int stages, float x)
{
    float u = g * x + bias;
    int n = 0;
    float prev = u;

    for (int k = 0; k < stages; k++) {
        u = ins_sinefold(prev);
        prev = u;
    }
    /* Count the extrema of the composite by sampling a fine ramp. */
    {
        float last = 0.0f, lastd = 0.0f;
        for (int i = 0; i <= 4096; i++) {
            float xi = -1.0f + 2.0f * (float)i / 4096.0f;
            float ui = g * xi + bias;
            for (int k = 0; k < stages; k++) ui = ins_sinefold(ui);
            float d = ui - last;
            if (i > 0 && ((d > 0.0f) != (lastd > 0.0f))) n++;
            lastd = d;
            last = ui;
        }
    }
    return n;
}

void fx_ins_wavefold_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float fold = ins_clampf(ins_pv(p, n, 0, 40.0f) * 0.01f, 0.0f, 1.0f);
    float drv = ins_clampf(ins_pv(p, n, 2, 30.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[0] = 1.0f + 11.0f * drv;                 /* pre-drive 1..12 */
    ins->p[1] = ins_clampf(ins_pv(p, n, 1, 0.0f) * 0.01f, -1.0f, 1.0f) * 0.5f;
    ins->p[2] = (float)(int)(ins_clampf(ins_pv(p, n, 3, 2.0f), 1.0f, 4.0f) + 0.5f);
    ins->p[3] = 0.05f + 1.95f * fold;                /* Fold: drive scale */
    ins->p[4] = ins_onepole(ins_pv(p, n, 5, 12000.0f));
}

void fx_ins_wavefold_process(fx_track_insert_t *ins, float *restrict bus,
                             uint32_t frames, float mix, float dry_g)
{
    const float g = ins->p[0];
    const float bias = ins->p[1];
    const int stages = (int)ins->p[2];
    const float fold = ins->p[3];
    const float alpha = ins->p[4];
    float lp = ins->tiny.wavefold.lp;
    float x1 = ins->tiny.wavefold.dc_x1;
    float y1 = ins->tiny.wavefold.dc_y1;
    for (uint32_t i = 0; i < frames; i++) {
        float x = bus[i];
        float u = ins_fold_stages(g * fold * x + bias, stages);
        lp += alpha * (u - lp);
        {
            float y = ins_dc_block(lp, &x1, &y1);
            bus[i] = dry_g * x + mix * y;
        }
    }
    ins->tiny.wavefold.lp = fx_flush_denormal(lp);
    ins->tiny.wavefold.dc_x1 = x1;
    ins->tiny.wavefold.dc_y1 = y1;
}
