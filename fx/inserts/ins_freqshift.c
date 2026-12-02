/* FREQSHIFT: Hilbert-pair frequency shifter (up / down / both). */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

#define FS_CI0 0.6923878f
#define FS_CI1 0.9360654f
#define FS_CI2 0.9882295f
#define FS_CI3 0.9987488f

#define FS_CQ0 0.4021921f
#define FS_CQ1 0.8561711f
#define FS_CQ2 0.9722910f
#define FS_CQ3 0.9952885f

#define FS_CHUNK_FRAMES 32u

void fx_ins_freqshift_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float sh = ins_clampf(ins_pv(p, n, 0, 50.0f), -2000.0f, 2000.0f);
    float fine = ins_clampf(ins_pv(p, n, 1, 0.0f), -500.0f, 500.0f);
    float inc = (sh + fine) * (6.28318530f / FX_SAMPLE_RATE);

    ins->p[0] = inc;
    ins->p[1] = ins_clampf(ins_pv(p, n, 2, 0.0f) * 0.01f, -0.92f, 0.92f);
    ins->p[2] = ins_clampf(ins_pv(p, n, 3, 0.0f), 0.0f, 2.0f);
    ins->p[3] = ins_clampf(ins_pv(p, n, 5, 0.0f) * 0.01f, 0.0f, 1.0f);
    /* Cache quadrature step (cos, sin) per prepare instead of per block. */
    ins->p[4] = dsp_lut_cos_inl(inc);
    ins->p[5] = dsp_lut_sin_inl(inc);
}

void fx_ins_freqshift_process(fx_track_insert_t *ins, float *restrict bus,
                              uint32_t frames, float mix, float dry_g)
{
    if (frames == 0u) return;

    const float inc = ins->p[0];
    const float fb = ins->p[1];
    const int mode = (int)ins->p[2];
    float cs = ins->p[4];
    float sn = ins->p[5];
    float oc = ins->tiny.freqshift.osc_c;
    float os = ins->tiny.freqshift.osc_s;
    float fbp = ins->tiny.freqshift.fb;
    float x1 = ins->tiny.freqshift.x1;
    float x2 = ins->tiny.freqshift.x2;
    float qd = ins->tiny.freqshift.q_delay;

    float i1_0 = ins->tiny.freqshift.wI1[0], i1_1 = ins->tiny.freqshift.wI1[1];
    float i1_2 = ins->tiny.freqshift.wI1[2], i1_3 = ins->tiny.freqshift.wI1[3];
    float i2_0 = ins->tiny.freqshift.wI2[0], i2_1 = ins->tiny.freqshift.wI2[1];
    float i2_2 = ins->tiny.freqshift.wI2[2], i2_3 = ins->tiny.freqshift.wI2[3];

    if (cs == 0.0f && sn == 0.0f) {
        cs = dsp_lut_cos_inl(inc);
        sn = dsp_lut_sin_inl(inc);
    }
    if (oc == 0.0f && os == 0.0f) { oc = 1.0f; os = 0.0f; }

    if (mode == 2) {
        /* BOTH = yI * oc: the Q allpass chain is unused, cutting work in half. */
        if (fb == 0.0f) {
            for (uint32_t i = 0; i < frames; i++) {
                float x = bus[i];
                float t0, yI, nc, ns;

                yI = FS_CI0 * (x + i2_0) - x2;
                t0 = i2_0; i2_0 = i1_0; i1_0 = yI;
                yI = FS_CI1 * (yI + i2_1) - t0;
                t0 = i2_1; i2_1 = i1_1; i1_1 = yI;
                yI = FS_CI2 * (yI + i2_2) - t0;
                t0 = i2_2; i2_2 = i1_2; i1_2 = yI;
                yI = FS_CI3 * (yI + i2_3) - t0;
                i2_3 = i1_3; i1_3 = yI;

                x2 = x1;
                x1 = x;
                bus[i] = dry_g * x + mix * (yI * oc);
                nc = oc * cs - os * sn;
                ns = os * cs + oc * sn;
                oc = nc;
                os = ns;
            }
            fbp = 0.0f;
        } else {
            for (uint32_t i = 0; i < frames; i++) {
                float x = bus[i];
                float in_i = x + fb * fbp;
                float t0, yI, y, nc, ns;

                yI = FS_CI0 * (in_i + i2_0) - x2;
                t0 = i2_0; i2_0 = i1_0; i1_0 = yI;
                yI = FS_CI1 * (yI + i2_1) - t0;
                t0 = i2_1; i2_1 = i1_1; i1_1 = yI;
                yI = FS_CI2 * (yI + i2_2) - t0;
                t0 = i2_2; i2_2 = i1_2; i1_2 = yI;
                yI = FS_CI3 * (yI + i2_3) - t0;
                i2_3 = i1_3; i1_3 = yI;

                x2 = x1;
                x1 = in_i;
                y = yI * oc;
                fbp = ins_clampf(fb * y, -8.0f, 8.0f);
                bus[i] = dry_g * x + mix * y;
                nc = oc * cs - os * sn;
                ns = os * cs + oc * sn;
                oc = nc;
                os = ns;
            }
        }
    } else {
        float q1_0 = ins->tiny.freqshift.wQ1[0], q1_1 = ins->tiny.freqshift.wQ1[1];
        float q1_2 = ins->tiny.freqshift.wQ1[2], q1_3 = ins->tiny.freqshift.wQ1[3];
        float q2_0 = ins->tiny.freqshift.wQ2[0], q2_1 = ins->tiny.freqshift.wQ2[1];
        float q2_2 = ins->tiny.freqshift.wQ2[2], q2_3 = ins->tiny.freqshift.wQ2[3];

        /* Flipping (os, sn) sign turns UP (yI*oc - q*os) into DN (yI*oc + q*os)
         * identically with zero per-sample mode branches. */
        if (mode == 1) {
            os = -os;
            sn = -sn;
        }

        if (fb == 0.0f) {
            /* Zero-feedback fast path: split I and Q passes over a 32-sample
             * chunk so each pass stays completely inside Cortex-M4F VFP regs. */
            float tmpI[FS_CHUNK_FRAMES];
            uint32_t off;

            for (off = 0; off < frames; off += FS_CHUNK_FRAMES) {
                uint32_t n = frames - off;
                float *p_bus = bus + off;
                float ix1 = x1, ix2 = x2;

                if (n > FS_CHUNK_FRAMES) n = FS_CHUNK_FRAMES;
                for (uint32_t i = 0; i < n; i++) {
                    float x = p_bus[i];
                    float t0, yI;

                    yI = FS_CI0 * (x + i2_0) - ix2;
                    t0 = i2_0; i2_0 = i1_0; i1_0 = yI;
                    yI = FS_CI1 * (yI + i2_1) - t0;
                    t0 = i2_1; i2_1 = i1_1; i1_1 = yI;
                    yI = FS_CI2 * (yI + i2_2) - t0;
                    t0 = i2_2; i2_2 = i1_2; i1_2 = yI;
                    yI = FS_CI3 * (yI + i2_3) - t0;
                    i2_3 = i1_3; i1_3 = yI;

                    ix2 = ix1;
                    ix1 = x;
                    tmpI[i] = yI;
                }
                for (uint32_t i = 0; i < n; i++) {
                    float x = p_bus[i];
                    float t0, yQ, q, y, nc, ns;

                    yQ = FS_CQ0 * (x + q2_0) - x2;
                    t0 = q2_0; q2_0 = q1_0; q1_0 = yQ;
                    yQ = FS_CQ1 * (yQ + q2_1) - t0;
                    t0 = q2_1; q2_1 = q1_1; q1_1 = yQ;
                    yQ = FS_CQ2 * (yQ + q2_2) - t0;
                    t0 = q2_2; q2_2 = q1_2; q1_2 = yQ;
                    yQ = FS_CQ3 * (yQ + q2_3) - t0;
                    q2_3 = q1_3; q1_3 = yQ;

                    x2 = x1;
                    x1 = x;
                    q = qd;
                    qd = yQ;
                    y = tmpI[i] * oc - q * os;
                    p_bus[i] = dry_g * x + mix * y;
                    nc = oc * cs - os * sn;
                    ns = os * cs + oc * sn;
                    oc = nc;
                    os = ns;
                }
            }
            fbp = 0.0f;
        } else {
            for (uint32_t i = 0; i < frames; i++) {
                float x = bus[i];
                float in_i = x + fb * fbp;
                float t0, yI, yQ, q, y, nc, ns;

                yI = FS_CI0 * (in_i + i2_0) - x2;
                t0 = i2_0; i2_0 = i1_0; i1_0 = yI;
                yI = FS_CI1 * (yI + i2_1) - t0;
                t0 = i2_1; i2_1 = i1_1; i1_1 = yI;
                yI = FS_CI2 * (yI + i2_2) - t0;
                t0 = i2_2; i2_2 = i1_2; i1_2 = yI;
                yI = FS_CI3 * (yI + i2_3) - t0;
                i2_3 = i1_3; i1_3 = yI;

                yQ = FS_CQ0 * (in_i + q2_0) - x2;
                t0 = q2_0; q2_0 = q1_0; q1_0 = yQ;
                yQ = FS_CQ1 * (yQ + q2_1) - t0;
                t0 = q2_1; q2_1 = q1_1; q1_1 = yQ;
                yQ = FS_CQ2 * (yQ + q2_2) - t0;
                t0 = q2_2; q2_2 = q1_2; q1_2 = yQ;
                yQ = FS_CQ3 * (yQ + q2_3) - t0;
                q2_3 = q1_3; q1_3 = yQ;

                x2 = x1;
                x1 = in_i;
                q = qd;
                qd = yQ;
                y = yI * oc - q * os;
                fbp = ins_clampf(fb * y, -8.0f, 8.0f);
                bus[i] = dry_g * x + mix * y;
                nc = oc * cs - os * sn;
                ns = os * cs + oc * sn;
                oc = nc;
                os = ns;
            }
        }

        if (mode == 1) os = -os;

        ins->tiny.freqshift.wQ1[0] = fx_flush_denormal(q1_0);
        ins->tiny.freqshift.wQ1[1] = fx_flush_denormal(q1_1);
        ins->tiny.freqshift.wQ1[2] = fx_flush_denormal(q1_2);
        ins->tiny.freqshift.wQ1[3] = fx_flush_denormal(q1_3);
        ins->tiny.freqshift.wQ2[0] = fx_flush_denormal(q2_0);
        ins->tiny.freqshift.wQ2[1] = fx_flush_denormal(q2_1);
        ins->tiny.freqshift.wQ2[2] = fx_flush_denormal(q2_2);
        ins->tiny.freqshift.wQ2[3] = fx_flush_denormal(q2_3);
    }

    {
        float norm = oc * oc + os * os;

        if (norm < 1.0e-12f) { oc = 1.0f; os = 0.0f; }
        else {
            float inv = fx_fast_rsqrt(norm);

            oc *= inv;
            os *= inv;
        }
    }

    ins->tiny.freqshift.wI1[0] = fx_flush_denormal(i1_0);
    ins->tiny.freqshift.wI1[1] = fx_flush_denormal(i1_1);
    ins->tiny.freqshift.wI1[2] = fx_flush_denormal(i1_2);
    ins->tiny.freqshift.wI1[3] = fx_flush_denormal(i1_3);
    ins->tiny.freqshift.wI2[0] = fx_flush_denormal(i2_0);
    ins->tiny.freqshift.wI2[1] = fx_flush_denormal(i2_1);
    ins->tiny.freqshift.wI2[2] = fx_flush_denormal(i2_2);
    ins->tiny.freqshift.wI2[3] = fx_flush_denormal(i2_3);
    ins->tiny.freqshift.osc_c = oc;
    ins->tiny.freqshift.osc_s = os;
    ins->tiny.freqshift.fb = fx_flush_denormal(fbp);
    ins->tiny.freqshift.x1 = fx_flush_denormal(x1);
    ins->tiny.freqshift.x2 = fx_flush_denormal(x2);
    ins->tiny.freqshift.q_delay = fx_flush_denormal(qd);
}
