/* CHORUS: quadrature-LFO stereo-spread chorus, mono out (pooled, fast SRAM). */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

/* CHORUS: 4 x 4 KiB of float in fast SRAM (measured headroom allows it; the
 * 1-sample read + write per sample would suffer in SDRAM). */
float fx_ins_chorus_pool[FX_INS_CHORUS_POOL_SLOTS][FX_INS_CHORUS_BUF_FRAMES];

void fx_ins_chorus_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float rate = ins_clampf(ins_pv(p, n, 0, 0.6f), 0.05f, 5.0f);
    float depth = ins_clampf(ins_pv(p, n, 1, 40.0f) * 0.01f, 0.0f, 1.0f);
    float ms = ins_clampf(ins_pv(p, n, 2, 8.0f), 1.0f, 20.0f);
    float inc = 2.0f * 3.14159265f * rate / FX_SAMPLE_RATE;
    ins->p[0] = inc;
    ins->p[1] = depth * 0.006f * FX_SAMPLE_RATE;   /* <= 265 samples */
    ins->p[2] = ms * 0.001f * FX_SAMPLE_RATE;
    /* d0 + D must stay inside the ring: 1024 - 3 samples of headroom. */
    if (ins->p[1] > 500.0f) ins->p[1] = 500.0f;
    if (ins->p[2] < ins->p[1] + 2.0f) ins->p[2] = ins->p[1] + 2.0f;
    if (ins->p[2] > (float)FX_INS_CHORUS_BUF_FRAMES - 3.0f - ins->p[1])
        ins->p[2] = (float)FX_INS_CHORUS_BUF_FRAMES - 3.0f - ins->p[1];
    ins->p[3] = ins_clampf(ins_pv(p, n, 3, 20.0f) * 0.01f, 0.0f, 0.7f);
    ins->p[4] = ins_clampf(ins_pv(p, n, 5, 60.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[5] = ins_onepole(ins_pv(p, n, 6, 9000.0f));
    ins->p[6] = dsp_lut_cos_inl(inc);
    ins->p[7] = dsp_lut_sin_inl(inc);
}

void fx_ins_chorus_process(fx_track_insert_t *ins, float *restrict bus,
                           uint32_t frames, float mix, float dry_g)
{
    if (ins->pool_slot < 0 || ins->pool_slot >= FX_INS_CHORUS_POOL_SLOTS)
        return;
    float *buf = fx_ins_chorus_pool[ins->pool_slot];
    const float inc = ins->p[0];
    const float depth = ins->p[1];
    const float d0 = ins->p[2];
    const float fb = ins->p[3];
    const float width = ins->p[4];
    const float tone = ins->p[5];
    const float cs = ins->p[6];
    const float sn = ins->p[7];
    float oc = ins->tiny.chorus.osc_c;
    float os = ins->tiny.chorus.osc_s;
    float lp = ins->tiny.chorus.lp;
    uint32_t w = ins->idx;

    if (oc == 0.0f && os == 0.0f) { oc = 1.0f; os = 0.0f; }
    for (uint32_t i = 0; i < frames; i++) {
        float x = bus[i];
        float nc = oc * cs - os * sn;
        float ns = os * cs + oc * sn;
        float dl, dr, y;
        float rl, rr, fl, yl, yr;

        oc = nc;
        os = ns;
        dl = d0 + depth * os;
        dr = d0 + depth * ((1.0f - width) * os + width * oc);
        if (dl < 1.0f) dl = 1.0f;
        if (dr < 1.0f) dr = 1.0f;
        rl = (float)w - dl;
        rr = (float)w - dr;
        if (rl < 0.0f) rl += (float)FX_INS_CHORUS_BUF_FRAMES;
        if (rr < 0.0f) rr += (float)FX_INS_CHORUS_BUF_FRAMES;
        if (rl < 0.0f) rl = 0.0f;
        if (rr < 0.0f) rr = 0.0f;
        if (rl >= (float)FX_INS_CHORUS_BUF_FRAMES)
            rl -= (float)FX_INS_CHORUS_BUF_FRAMES;
        if (rr >= (float)FX_INS_CHORUS_BUF_FRAMES)
            rr -= (float)FX_INS_CHORUS_BUF_FRAMES;
        {
            uint32_t i0 = (uint32_t)rl;
            uint32_t i1 = (i0 + 1u) & (FX_INS_CHORUS_BUF_FRAMES - 1u);
            float f = rl - (float)i0;
            yl = buf[i0] + f * (buf[i1] - buf[i0]);
        }
        {
            uint32_t i0 = (uint32_t)rr;
            uint32_t i1 = (i0 + 1u) & (FX_INS_CHORUS_BUF_FRAMES - 1u);
            float f = rr - (float)i0;
            yr = buf[i0] + f * (buf[i1] - buf[i0]);
        }
        y = 0.5f * (yl + yr);
        lp += tone * (y - lp);
        fl = x + fb * lp;
        if (fl > 4.0f) fl = 4.0f;
        if (fl < -4.0f) fl = -4.0f;
        buf[w] = fx_flush_denormal(fl);
        w = (w + 1u) & (FX_INS_CHORUS_BUF_FRAMES - 1u);
        bus[i] = dry_g * x + mix * y;
        (void)inc;
    }
    /* Renormalise the quadrature LFO once per block. */
    {
        float norm = oc * oc + os * os;

        if (norm < 1.0e-12f) {
            oc = 1.0f;
            os = 0.0f;
        } else {
            float inv = fx_fast_rsqrt(norm);
            oc *= inv;
            os *= inv;
        }
    }
    ins->idx = w;
    ins->tiny.chorus.osc_c = oc;
    ins->tiny.chorus.osc_s = os;
    ins->tiny.chorus.lp = fx_flush_denormal(lp);
}
