/* OVERDRIVE: low-cut, four clip curves, tone and output gain. */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

static inline float ins_soft_pade(float u)
{
    if (u > 3.0f) u = 3.0f;
    if (u < -3.0f) u = -3.0f;
    return u * (27.0f + u * u) / (27.0f + 9.0f * u * u);
}

float fx_ins_overdrive_curve_ref(int curve, float u)
{
    float soft;

    if (u > 3.0f) u = 3.0f;
    if (u < -3.0f) u = -3.0f;
    soft = u * (27.0f + u * u) / (27.0f + 9.0f * u * u);
    switch (curve) {
    case 1:
        if (u > 1.0f) u = 1.0f;
        if (u < -1.0f) u = -1.0f;
        return u;
    case 2:
        if (u >= 0.0f) return soft;
        return u / (1.0f - 0.5f * u);
    case 3: {
        float a = u < 0.0f ? -u : u;
        float f = a * (27.0f + a * a) / (27.0f + 9.0f * a * a);
        return f - 0.5f;
    }
    default:
        return soft;
    }
}

void fx_ins_overdrive_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float drv = ins_clampf(ins_pv(p, n, 0, 40.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[0] = 1.0f + 19.0f * drv;
    ins->p[1] = ins_clampf(ins_pv(p, n, 2, 0.0f) * 0.01f, -0.4f, 0.4f);
    ins->p[2] = ins_clampf(ins_pv(p, n, 1, 0.0f), 0.0f, 3.0f);
    ins->p[3] = ins_onepole(ins_pv(p, n, 3, 7000.0f));
    ins->p[4] = ins_onepole(ins_pv(p, n, 5, 60.0f));
    ins->p[5] = fx_db_to_lin(ins_clampf(ins_pv(p, n, 6, 0.0f), -12.0f, 24.0f));
}

void fx_ins_overdrive_process(fx_track_insert_t *ins, float *restrict bus,
                              uint32_t frames, float mix, float dry_g)
{
    const float g = ins->p[0];
    const float bias = ins->p[1];
    const int curve = (int)ins->p[2];
    const float tone = ins->p[3];
    const float lowcut = ins->p[4];
    const float wet_g = mix * ins->p[5];
    float lc = ins->tiny.overdrive.lc;
    float tp = ins->tiny.overdrive.tone;
    float x1 = ins->tiny.overdrive.dc_x1;
    float y1 = ins->tiny.overdrive.dc_y1;
    switch (curve) {
    case 1:
        for (uint32_t i = 0; i < frames; i++) {
            float x = bus[i];
            float u, v;

            lc += lowcut * (x - lc);
            u = g * (x - lc) + bias;
            if (u > 1.0f) u = 1.0f;
            if (u < -1.0f) u = -1.0f;
            tp += tone * (u - tp);
            v = ins_dc_block(tp, &x1, &y1);
            bus[i] = dry_g * x + wet_g * v;
        }
        break;
    case 2:
        for (uint32_t i = 0; i < frames; i++) {
            float x = bus[i];
            float u, y, v;

            lc += lowcut * (x - lc);
            u = g * (x - lc) + bias;
            if (u >= 0.0f) {
                y = ins_soft_pade(u);
            } else {
                float d = 1.0f - 0.5f * u;
                y = u / d;
            }
            tp += tone * (y - tp);
            v = ins_dc_block(tp, &x1, &y1);
            bus[i] = dry_g * x + wet_g * v;
        }
        break;
    case 3:
        for (uint32_t i = 0; i < frames; i++) {
            float x = bus[i];
            float u, a, y, v;

            lc += lowcut * (x - lc);
            u = g * (x - lc) + bias;
            a = u < 0.0f ? -u : u;
            y = ins_soft_pade(a) - 0.5f;
            tp += tone * (y - tp);
            v = ins_dc_block(tp, &x1, &y1);
            bus[i] = dry_g * x + wet_g * v;
        }
        break;
    default:
        for (uint32_t i = 0; i < frames; i++) {
            float x = bus[i];
            float u, y, v;

            lc += lowcut * (x - lc);
            u = g * (x - lc) + bias;
            y = ins_soft_pade(u);
            tp += tone * (y - tp);
            v = ins_dc_block(tp, &x1, &y1);
            bus[i] = dry_g * x + wet_g * v;
        }
        break;
    }
    ins->tiny.overdrive.lc = fx_flush_denormal(lc);
    ins->tiny.overdrive.tone = fx_flush_denormal(tp);
    ins->tiny.overdrive.dc_x1 = x1;
    ins->tiny.overdrive.dc_y1 = y1;
}
