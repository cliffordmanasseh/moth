/* RINGMOD: ring modulator with envelope FM and a sub-octave carrier. */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

static inline float ins_ring_carrier(int shape, float ph)
{
    if (ph < 0.0f) ph += 1.0f;
    if (ph >= 1.0f) ph -= (float)(int32_t)ph;
    if (shape == 1) {                /* triangle: -1 at 0, +1 at 1/2 */
        float t = ph < 0.5f ? ph : 1.0f - ph;

        return 4.0f * t - 1.0f;
    }
    {
        float s = dsp_lut_sin_inl(2.0f * 3.14159265f * ph);

        if (shape == 2) return s >= 0.0f ? 1.0f : -1.0f;
        return s;
    }
}

float fx_ins_ring_carrier_ref(int shape, float phase)
{
    return ins_ring_carrier(shape, phase);
}

void fx_ins_ringmod_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float f = ins_clampf(ins_pv(p, n, 0, 440.0f), 10.0f, 5000.0f);
    ins->p[0] = f;
    ins->p[1] = ins_clampf(ins_pv(p, n, 1, 0.0f), 0.0f, 2.0f);
    ins->p[2] = ins_clampf(ins_pv(p, n, 2, 0.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[3] = ins_clampf(ins_pv(p, n, 3, 0.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[4] = ins_onepole(ins_pv(p, n, 5, 9000.0f));
    ins->p[5] = ins_onepole(30.0f);
}

void fx_ins_ringmod_process(fx_track_insert_t *ins, float *restrict bus,
                            uint32_t frames, float mix, float dry_g)
{
    const float fc_inc = ins->p[0] * (1.0f / FX_SAMPLE_RATE);
    const int shape = (int)ins->p[1];
    const float beta = ins->p[2];
    const float beta_inc = beta * (2000.0f / FX_SAMPLE_RATE);
    const float sub = ins->p[3];
    const float one_m_sub = 1.0f - sub;
    const float tone = ins->p[4];
    const float ea = ins->p[5];
    float env = ins->tiny.ringmod.env;
    float ph = ins->tiny.ringmod.ph;
    float tp = ins->tiny.ringmod.tone;
    const float min_inc = 10.0f / FX_SAMPLE_RATE;
    const float max_inc = 0.45f;

    /* Wrap ph in [0, 2) so 0.5 * ph spans a full [0, 1) sub-octave cycle
     * (wrapping at 1.0 confined 0.5 * ph to [0, 0.5), half-wave rectifying
     * the sub carrier).  Skip the second carrier evaluation when sub == 0. */
    for (uint32_t i = 0; i < frames; i++) {
        float x = bus[i];
        float inc = fc_inc;
        float car;

        if (beta > 0.0f) {
            float ax = x < 0.0f ? -x : x;

            env += ea * (ax - env);
            inc = fc_inc + beta_inc * env;
            if (inc < min_inc) inc = min_inc;
            if (inc > max_inc) inc = max_inc;
        }
        ph += inc;
        if (ph >= 2.0f) ph -= 2.0f;
        car = ins_ring_carrier(shape, ph);
        if (sub > 0.0f) {
            float csub = ins_ring_carrier(shape, 0.5f * ph);

            car = one_m_sub * car + sub * csub;
        }
        tp += tone * (x * car - tp);
        bus[i] = dry_g * x + mix * tp;
    }
    ins->tiny.ringmod.env = fx_flush_denormal(env);
    ins->tiny.ringmod.ph = ph;
    ins->tiny.ringmod.tone = fx_flush_denormal(tp);
}
