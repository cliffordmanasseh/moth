/* RECTIFIER: half/full/diode rectifier with gate and sub-octave. */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

/* Rectifier decision, shared with the shape test. */
static inline float ins_rect_eval(int mode, float x, float bias)
{
    switch (mode) {
    case 1: {
        float r = x + bias;

        return r < 0.0f ? -r : r;
    }
    case 2:
        return x >= 0.0f ? x : -0.35f * x;
    default: {
        float r = x + bias;

        return r < 0.0f ? 0.0f : r;
    }
    }
}

float fx_ins_rect_ref(int mode, float x, float bias)
{
    return ins_rect_eval(mode, x, bias);
}

void fx_ins_rectifier_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float gate_db = ins_clampf(ins_pv(p, n, 5, -60.0f), -60.0f, 0.0f);
    ins->p[0] = ins_clampf(ins_pv(p, n, 0, 0.0f), 0.0f, 2.0f);
    ins->p[1] = ins_clampf(ins_pv(p, n, 1, 0.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[2] = ins_clampf(ins_pv(p, n, 2, 0.0f) * 0.01f, -0.5f, 0.5f);
    ins->p[3] = ins_onepole(ins_pv(p, n, 3, 8000.0f));
    ins->p[4] = (gate_db <= -59.9f) ? 0.0f : fx_db_to_lin(gate_db);
    ins->p[5] = ins_onepole(200.0f);                 /* gate detector */
}

void fx_ins_rectifier_process(fx_track_insert_t *ins, float *restrict bus,
                              uint32_t frames, float mix, float dry_g)
{
    const int mode = (int)ins->p[0];
    const float sub = ins->p[1];
    const float one_m_sub = 1.0f - sub;
    const float bias = ins->p[2];
    const float tone = ins->p[3];
    const float thresh = ins->p[4];
    const float gatt = ins->p[5];
    float gate = ins->tiny.rectifier.gate;
    float env = ins->tiny.rectifier.env;
    float tp = ins->tiny.rectifier.tone;
    float x1 = ins->tiny.rectifier.dc_x1;
    float y1 = ins->tiny.rectifier.dc_y1;
    float q = ins->tiny.rectifier.q;
    uint8_t armed = ins->tiny.rectifier.armed;

    if (q == 0.0f) q = 1.0f;
    for (uint32_t i = 0; i < frames; i++) {
        float x = bus[i];
        float ax = x < 0.0f ? -x : x;
        float xg, r, sw;

        env += gatt * (ax - env);
        if (thresh > 0.0f) {
            float t = env >= thresh ? 1.0f : 0.0f;

            gate += gatt * (t - gate);
        } else {
            gate = 1.0f;
        }
        xg = x * gate;
        r = ins_rect_eval(mode, xg, bias);
        /* True f/2 sub-octave flip-flop with +/-0.002 hysteresis: arm on
         * negative half-cycle, toggle q on the next positive zero crossing. */
        if (xg < -0.002f) {
            armed = 1u;
        } else if (xg > 0.002f && armed) {
            q = -q;
            armed = 0u;
        }
        sw = one_m_sub * r + sub * (q * env);
        tp += tone * (sw - tp);
        {
            float v = ins_dc_block(tp, &x1, &y1);
            bus[i] = dry_g * x + mix * v;
        }
    }
    ins->tiny.rectifier.gate = fx_flush_denormal(gate);
    ins->tiny.rectifier.env = fx_flush_denormal(env);
    ins->tiny.rectifier.tone = fx_flush_denormal(tp);
    ins->tiny.rectifier.dc_x1 = x1;
    ins->tiny.rectifier.dc_y1 = y1;
    ins->tiny.rectifier.q = q;
    ins->tiny.rectifier.armed = armed;
}
