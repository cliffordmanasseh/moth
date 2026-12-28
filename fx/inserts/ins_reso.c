/* RESONATOR: tuned feedback comb with optional chord taps (pooled). */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

/* Shared SDRAM pool (long buffers, slow memory is fine for a delay tap). */
float fx_ins_reso_pool[FX_INS_RESO_POOL_SLOTS][FX_INS_RESO_BUF_FRAMES] FX_INS_SDRAM;

void fx_ins_reso_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    /* CHORD: precomputed 2^(-st/12) period multipliers for the 5 chord modes
     * ({0,0}, {7,0}, {3,7}, {4,7}, {5,7}) and their tap normalisations. */
    static const float chord_mul[5][2] = {
        { 0.0f,        0.0f        },
        { 0.66741993f, 0.0f        },   /* +7 st */
        { 0.84089642f, 0.66741993f },   /* +3, +7 st */
        { 0.79370053f, 0.66741993f },   /* +4, +7 st */
        { 0.74915354f, 0.66741993f },   /* +5, +7 st */
    };
    static const float chord_norm[5] = {
        1.0f, 0.5f, 1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f
    };

    float hz = ins_clampf(ins_pv(p, n, 0, 220.0f), 50.0f, 2000.0f);
    float fb = ins_clampf(ins_pv(p, n, 1, 70.0f) * 0.01f, 0.0f, 0.98f);
    uint32_t ds = (uint32_t)(FX_SAMPLE_RATE / hz + 0.5f);
    int ch;

    ins->p[0] = fb;
    /* damp 0% -> alpha 1.0 (bright/undamped), 100% -> alpha 0.02 (dark) */
    ins->p[1] = 1.0f - 0.98f * ins_clampf(ins_pv(p, n, 3, 50.0f) * 0.01f, 0.0f, 1.0f);
    if (ins_pv(p, n, 4, 0.0f) >= 0.5f) {
        ins->p[0] = 0.9995f;        /* Freeze: near-lossless hold */
        ins->p[1] = 1.0f;           /* Undamped: preserve frozen timbre */
    }
    if (ds < 16u) ds = 16u;
    if (ds >= FX_INS_RESO_BUF_FRAMES) ds = FX_INS_RESO_BUF_FRAMES - 1u;
    ins->period = ds;
    ins->mix = ins_clampf(ins_pv(p, n, 2, 50.0f) * 0.01f, 0.0f, 1.0f);

    ch = (int)(ins_pv(p, n, 5, 1.0f) + 0.5f);
    if (ch < 0) ch = 0;
    if (ch > 4) ch = 4;
    {
        float dsf = (float)ds;
        float m0 = chord_mul[ch][0];
        float m1 = chord_mul[ch][1];

        if (m0 > 0.0f) {
            float d2 = dsf * m0;
            ins->p[2] = d2 < 8.0f ? 8.0f : d2;
        } else {
            ins->p[2] = 0.0f;
        }
        if (m1 > 0.0f) {
            float d3 = dsf * m1;
            ins->p[3] = d3 < 8.0f ? 8.0f : d3;
        } else {
            ins->p[3] = 0.0f;
        }
        ins->p[4] = chord_norm[ch];                             /* tap normalisation */
        ins->p[5] = (ins_clampf(ins_pv(p, n, 6, 50.0f) * 0.01f, 0.0f, 1.0f) - 0.5f) * 2.0f; /* BRIGHT -1..+1 */
    }
}

void fx_ins_reso_process(fx_track_insert_t *ins, float *restrict bus,
                         uint32_t frames, float mix, float dry_g)
{
    if (ins->pool_slot < 0 || ins->pool_slot >= FX_INS_RESO_POOL_SLOTS ||
        frames == 0u)
        return;

    float *buf = fx_ins_reso_pool[ins->pool_slot];
    const uint32_t mask = FX_INS_RESO_BUF_FRAMES - 1u;
    const uint32_t ds = ins->period;
    uint32_t ds2 = (uint32_t)ins->p[2];
    uint32_t ds3 = (uint32_t)ins->p[3];
    const float fb = ins->p[0];
    const float damp = ins->p[1];
    const float one_m_damp = 1.0f - damp;
    const float norm = ins->p[4] > 0.0f ? ins->p[4] : 1.0f;
    const float bright = ins->p[5];
    /* mix * (d + bright * (d - lpw)) == mix_d * d - mix_lpw * lpw */
    const float mix_d = mix * (1.0f + bright);
    const float mix_lpw = mix * bright;
    uint32_t w = ins->idx & mask;
    uint32_t r1 = (w - ds) & mask;
    float lp = ins->tiny.pool.lp;
    float lpw = ins->tiny.pool.lp2;
    float *p_bus = bus;
    uint32_t rem = frames;

    if (ds2 == 0u && ds3 != 0u) {
        ds2 = ds3;
        ds3 = 0u;
    }

    if (ds2 == 0u) {
        /* 1 tap (unison): no extra SDRAM reads, no tap-normalisation multiply. */
        while (rem > 0u) {
            uint32_t n = rem;
            uint32_t nw = FX_INS_RESO_BUF_FRAMES - w;
            uint32_t n1 = FX_INS_RESO_BUF_FRAMES - r1;
            float *pw = buf + w;
            const float *pr1 = buf + r1;

            if (nw < n) n = nw;
            if (n1 < n) n = n1;
            for (uint32_t i = 0; i < n; i++) {
                float x = p_bus[i];
                float d = pr1[i];

                lp = lp * one_m_damp + d * damp;
                pw[i] = fx_flush_denormal(x + fb * lp);
                lpw = lpw * 0.85f + d * 0.15f;
                p_bus[i] = dry_g * x + mix_d * d - mix_lpw * lpw;
            }
            w = (w + n) & mask;
            r1 = (r1 + n) & mask;
            p_bus += n;
            rem -= n;
        }
    } else if (ds3 == 0u) {
        /* 2 taps (fifth): linear chunks with zero per-sample wrap masking. */
        uint32_t r2 = (w - ds2) & mask;

        while (rem > 0u) {
            uint32_t n = rem;
            uint32_t nw = FX_INS_RESO_BUF_FRAMES - w;
            uint32_t n1 = FX_INS_RESO_BUF_FRAMES - r1;
            uint32_t n2 = FX_INS_RESO_BUF_FRAMES - r2;
            float *pw = buf + w;
            const float *pr1 = buf + r1;
            const float *pr2 = buf + r2;

            if (nw < n) n = nw;
            if (n1 < n) n = n1;
            if (n2 < n) n = n2;
            for (uint32_t i = 0; i < n; i++) {
                float x = p_bus[i];
                float d = (pr1[i] + pr2[i]) * norm;

                lp = lp * one_m_damp + d * damp;
                pw[i] = fx_flush_denormal(x + fb * lp);
                lpw = lpw * 0.85f + d * 0.15f;
                p_bus[i] = dry_g * x + mix_d * d - mix_lpw * lpw;
            }
            w = (w + n) & mask;
            r1 = (r1 + n) & mask;
            r2 = (r2 + n) & mask;
            p_bus += n;
            rem -= n;
        }
    } else {
        /* 3 taps (triad): linear chunks with zero per-sample wrap masking. */
        uint32_t r2 = (w - ds2) & mask;
        uint32_t r3 = (w - ds3) & mask;

        while (rem > 0u) {
            uint32_t n = rem;
            uint32_t nw = FX_INS_RESO_BUF_FRAMES - w;
            uint32_t n1 = FX_INS_RESO_BUF_FRAMES - r1;
            uint32_t n2 = FX_INS_RESO_BUF_FRAMES - r2;
            uint32_t n3 = FX_INS_RESO_BUF_FRAMES - r3;
            float *pw = buf + w;
            const float *pr1 = buf + r1;
            const float *pr2 = buf + r2;
            const float *pr3 = buf + r3;

            if (nw < n) n = nw;
            if (n1 < n) n = n1;
            if (n2 < n) n = n2;
            if (n3 < n) n = n3;
            for (uint32_t i = 0; i < n; i++) {
                float x = p_bus[i];
                float d = (pr1[i] + pr2[i] + pr3[i]) * norm;

                lp = lp * one_m_damp + d * damp;
                pw[i] = fx_flush_denormal(x + fb * lp);
                lpw = lpw * 0.85f + d * 0.15f;
                p_bus[i] = dry_g * x + mix_d * d - mix_lpw * lpw;
            }
            w = (w + n) & mask;
            r1 = (r1 + n) & mask;
            r2 = (r2 + n) & mask;
            r3 = (r3 + n) & mask;
            p_bus += n;
            rem -= n;
        }
    }

    ins->idx = w;
    ins->tiny.pool.lp = fx_flush_denormal(lp);
    ins->tiny.pool.lp2 = fx_flush_denormal(lpw);
}
