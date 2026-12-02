#include <stdint.h>
#include "rt/fastmath.h"
#include "fx/fx_types.h"
#include "fx/fx_math.h"
#include "fx/fx_comp.h"
#include "fx/fx_sends.h"
#include "fx/fx_reverb.h"
#include "fx/fx_delay.h"

/* 1. Track Compressor: limit <= 12 */
FX_RAMFUNC void fx_comp_render(float *restrict bus, float step, float gain, int n)
{
    for (int i = 0; i < n; i++) {
        gain += step;
        bus[i] *= gain;
    }
}

/* 2. Sends (per track): limit <= 4 */
FX_RAMFUNC float fx_sends_render(const float *restrict bus, float gain, int n)
{
    float acc = 0.0f;
    __asm__ volatile (
        "1:\n"
        "  vldmia %[bus]!, {s1}\n"
        "  vmla.f32 %[acc], s1, %[gain]\n"
        "  subs %[n], #1\n"
        "  bne 1b\n"
        : [bus] "+r" (bus), [acc] "+t" (acc), [n] "+r" (n)
        : [gain] "t" (gain)
        : "s1", "cc", "memory"
    );
    return acc;
}

/* 3. Reverb Tank Loop: 4-line Hadamard FDN.  Float mirror of the audio
 *    path for the static loop-cost tool (the board uses fp16). */
FX_RAMFUNC void fx_reverb_render(fx_reverb_t *st, const float *restrict in,
                                 float *restrict out_l, float *restrict out_r, int n)
{
    const float damp_alpha = st->damp_alpha;
    const float lowcut_alpha = st->lowcut_alpha;
    const float g0 = st->g_line[0], g1 = st->g_line[1];
    const float g2 = st->g_line[2], g3 = st->g_line[3];
    float s0 = st->damp0, s1 = st->damp1, s2 = st->damp2, s3 = st->damp3;
    fx_reverb_lines_t *lines = st->lines;
    float *line = lines->buf_line;
    uint32_t i0 = st->idx_line0, i1 = st->idx_line1;
    uint32_t i2 = st->idx_line2, i3 = st->idx_line3;

    for (int i = 0; i < n; i++) {
        float in_samp = fx_onepole_hp_step(&st->lowcut_l, in[i], lowcut_alpha);

        /* Allpass 1..4 diffusers */
        float d1 = -0.75f * in_samp + lines->buf_diff1[st->idx_diff1];
        lines->buf_diff1[st->idx_diff1] = in_samp + 0.75f * d1;
        st->idx_diff1 = (st->idx_diff1 + 1 < FX_REVERB_DIFF1_LEN) ? (st->idx_diff1 + 1) : 0;

        float d2 = -0.75f * d1 + lines->buf_diff2[st->idx_diff2];
        lines->buf_diff2[st->idx_diff2] = d1 + 0.75f * d2;
        st->idx_diff2 = (st->idx_diff2 + 1 < FX_REVERB_DIFF2_LEN) ? (st->idx_diff2 + 1) : 0;

        float d3 = -0.625f * d2 + lines->buf_diff3[st->idx_diff3];
        lines->buf_diff3[st->idx_diff3] = d2 + 0.625f * d3;
        st->idx_diff3 = (st->idx_diff3 + 1 < FX_REVERB_DIFF3_LEN) ? (st->idx_diff3 + 1) : 0;

        float diff_out = -0.625f * d3 + lines->buf_diff4[st->idx_diff4];
        lines->buf_diff4[st->idx_diff4] = d3 + 0.625f * diff_out;
        st->idx_diff4 = (st->idx_diff4 + 1 < FX_REVERB_DIFF4_LEN) ? (st->idx_diff4 + 1) : 0;

        float d_l0 = line[FX_RV_OFF_L0 + i0];
        float d_l1 = line[FX_RV_OFF_L1 + i1];
        float d_l2 = line[FX_RV_OFF_L2 + i2];
        float d_l3 = line[FX_RV_OFF_L3 + i3];

        s0 += damp_alpha * (d_l0 - s0);
        s1 += damp_alpha * (d_l1 - s1);
        s2 += damp_alpha * (d_l2 - s2);
        s3 += damp_alpha * (d_l3 - s3);

        float sum_l = s0 + s2;
        float sum_r = s1 + s3;

        out_l[i] = 0.6f * sum_l;
        out_r[i] = 0.6f * sum_r;

        float a = s0 + s1, b = s0 - s1;
        float c = s2 + s3, d = s2 - s3;

        line[FX_RV_OFF_L0 + i0] = g0 * (a + c) + diff_out;
        line[FX_RV_OFF_L1 + i1] = g1 * (b + d) - diff_out;
        line[FX_RV_OFF_L2 + i2] = g2 * (a - c) + diff_out;
        line[FX_RV_OFF_L3 + i3] = g3 * (b - d) - diff_out;

        if (++i0 >= FX_REVERB_FDN0_LEN) i0 = 0;
        if (++i1 >= FX_REVERB_FDN1_LEN) i1 = 0;
        if (++i2 >= FX_REVERB_FDN2_LEN) i2 = 0;
        if (++i3 >= FX_REVERB_FDN3_LEN) i3 = 0;
    }
    st->damp0 = s0;
    st->damp1 = s1;
    st->damp2 = s2;
    st->damp3 = s3;
}

/* 4. Delay: limit <= 50 */
FX_RAMFUNC void fx_delay_render(int16_t *restrict buf, uint32_t wr, uint32_t del,
                                float fb, float hp_a, float lp_a, float mix,
                                const float *restrict in, float *restrict out, int n)
{
    float hp_s = 0.0f;
    float lp_s = 0.0f;
    for (int i = 0; i < n; i++) {
        uint32_t rd = (wr >= del) ? (wr - del) : (wr + FX_DELAY_MAX_FRAMES - del);
        float y = (float)buf[rd] * (1.0f / 32768.0f);
        float fb_s = y * fb;
        hp_s += hp_a * (fb_s - hp_s);
        fb_s -= hp_s;
        lp_s += lp_a * (fb_s - lp_s);
        float w = in[i] + fx_softclip(lp_s);
        buf[wr] = (int16_t)(w * 32767.0f);
        wr++;
        if (wr >= FX_DELAY_MAX_FRAMES) wr = 0;
        out[i] = in[i] + mix * y;
    }
}
