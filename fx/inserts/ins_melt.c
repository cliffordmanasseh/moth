/* MELT: slew-rate limiter with bias and DC-blocked output. */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

void fx_ins_melt_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float rise = ins_clampf(ins_pv(p, n, 0, 50.0f) * 0.01f, 0.0f, 1.0f);
    float fall = ins_clampf(ins_pv(p, n, 1, 50.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[0] = 2.0f * dsp_lut_pow(0.001f, rise);
    ins->p[1] = 2.0f * dsp_lut_pow(0.001f, fall);
    ins->p[2] = ins_clampf(ins_pv(p, n, 2, 0.0f) * 0.01f, -0.5f, 0.5f);
    ins->p[3] = 1.0f + 15.0f * ins_clampf(ins_pv(p, n, 3, 20.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[4] = ins_onepole(ins_pv(p, n, 5, 120.0f));
}

void fx_ins_melt_process(fx_track_insert_t *ins, float *restrict bus,
                         uint32_t frames, float mix, float dry_g)
{
    const float rise = ins->p[0];
    const float fall = ins->p[1];
    const float bias = ins->p[2];
    const float g = ins->p[3];
    const float hp_a = ins->p[4];
    float y = ins->tiny.melt.y;
    float hp = ins->tiny.melt.hp;
    float x1 = ins->tiny.melt.dc_x1;
    float y1 = ins->tiny.melt.dc_y1;
    for (uint32_t i = 0; i < frames; i++) {
        float x = bus[i];
        float u = g * x + bias;
        float d = u - y;

        if (d > rise) d = rise;
        else if (d < -fall) d = -fall;
        y += d;
        hp += hp_a * (y - hp);
        {
            float v = ins_dc_block(y - hp, &x1, &y1);
            bus[i] = dry_g * x + mix * v;
        }
    }
    ins->tiny.melt.y = fx_flush_denormal(y);
    ins->tiny.melt.hp = fx_flush_denormal(hp);
    ins->tiny.melt.dc_x1 = x1;
    ins->tiny.melt.dc_y1 = y1;
}
