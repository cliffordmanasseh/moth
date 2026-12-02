/* BITCRUSH: bit-depth and sample-rate reduction with jitter and noise. */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

void fx_ins_bitcrush_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float bits = ins_clampf(ins_pv(p, n, 0, 8.0f), 1.0f, 16.0f);
    float ds = ins_clampf(ins_pv(p, n, 1, 35.0f) * 0.01f, 0.0f, 1.0f);
    float levels = dsp_lut_exp2(bits - 1.0f);
    ins->p[0] = levels;
    ins->p[1] = 1.0f / levels;
    ins->p[2] = ins_clampf(ins_pv(p, n, 2, 0.0f) * 0.01f, 0.0f, 0.5f);
    ins->p[3] = ins_clampf(ins_pv(p, n, 3, 0.0f) * 0.01f, 0.0f, 0.5f);
    ins->p[4] = dsp_lut_exp2(-4.0f * ds);            /* 1 .. 1/16 */
    ins->p[5] = ins_onepole(ins_pv(p, n, 5, 12000.0f));
}

void fx_ins_bitcrush_process(fx_track_insert_t *ins, float *restrict bus,
                             uint32_t frames, float mix, float dry_g)
{
    const float q = ins->p[0];
    const float inv_q = ins->p[1];
    const float jitter = ins->p[2];
    const float noise = ins->p[3];
    const float inc = ins->p[4];
    const float alpha = ins->p[5];
    uint32_t rng = ins->rng;
    float phase = ins->tiny.bitcrush.phase;
    float hold = ins->tiny.bitcrush.hold;
    float lp = ins->tiny.bitcrush.lp;
    for (uint32_t i = 0; i < frames; i++) {
        float x = bus[i];
        float step = inc;

        if (jitter > 0.0f) {
            float r = fx_prng_uniform(&rng) * 2.0f - 1.0f;
            step *= 1.0f + jitter * r;
        }
        phase += step;
        if (phase >= 1.0f) {
            uint32_t wraps = (uint32_t)phase;

            phase -= (float)wraps;
            {
                float s = x * q;
                int32_t qi = (int32_t)(s >= 0.0f ? (s + 0.5f) : (s - 0.5f));
                hold = (float)qi * inv_q;
            }
            if (noise > 0.0f)
                hold += noise * (fx_prng_uniform(&rng) * 2.0f - 1.0f);
        }
        lp += alpha * (hold - lp);
        bus[i] = dry_g * x + mix * lp;
    }
    ins->rng = rng;
    ins->tiny.bitcrush.phase = phase;
    ins->tiny.bitcrush.hold = fx_flush_denormal(hold);
    ins->tiny.bitcrush.lp = fx_flush_denormal(lp);
}
