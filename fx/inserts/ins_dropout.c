/* DROPOUT: random tape-style dropouts with muffle and crackle. */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

/* Fixed 44.1 kHz filter constants hoisted out of per-block process().
 * DROP_GAIN_A uses tau = 1.5 ms (3*tau = 4.5 ms to -26 dB): smooth clickless
 * gain transitions (~0.015 max step) while still reaching the gain floor on
 * the shortest 5 ms dropout. */
#define DROP_A_OPEN  0.72261816f  /* 1 - exp(-2*pi*9000 / 44100) */
#define DROP_A_MUF   0.05539150f  /* 1 - exp(-2*pi*400  / 44100) */
#define DROP_GAIN_A  0.01500364f  /* 1 - exp(-1 / (0.0015 * 44100)) */

void fx_ins_dropout_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float rate = ins_clampf(ins_pv(p, n, 0, 4.0f), 0.0f, 20.0f);
    float len_ms = ins_clampf(ins_pv(p, n, 1, 60.0f), 5.0f, 250.0f);
    float lfull = len_ms * (0.001f * FX_SAMPLE_RATE);
    float lmin = 0.5f * lfull;
    ins->p[0] = rate * (1.0f / FX_SAMPLE_RATE);      /* per-sample prob */
    ins->p[1] = lmin;
    ins->p[2] = lfull;                               /* 1.5L - 0.5L span */
    ins->p[3] = ins_clampf(ins_pv(p, n, 2, 70.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[4] = ins_clampf(ins_pv(p, n, 3, 20.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[4] = ins->p[4] * ins->p[4];               /* p_dust ~ C^2 */
    ins->p[5] = ins_clampf(ins_pv(p, n, 5, 50.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[6] = DROP_A_OPEN;
    ins->p[7] = DROP_A_MUF;
}

void fx_ins_dropout_process(fx_track_insert_t *ins, float *restrict bus,
                            uint32_t frames, float mix, float dry_g)
{
    const float prob = ins->p[0];
    const float lmin = ins->p[1];
    const float lspan = ins->p[2];
    const float depth = ins->p[3];
    const float crackle = ins->p[4];
    const float muffle = ins->p[5];
    const float a_open = ins->p[6];
    const float muf_scale = (ins->p[7] - a_open) * muffle;
    const float crackle_g = crackle * 0.5f;
    uint32_t rng = ins->rng;
    uint32_t cd = ins->tiny.dropout.countdown;
    uint8_t dropping = ins->tiny.dropout.dropping;
    float gain = ins->tiny.dropout.gain;
    float lp = ins->tiny.dropout.lp;
    float hp = ins->tiny.dropout.hp;
    const float ga = DROP_GAIN_A;
    for (uint32_t i = 0; i < frames; i++) {
        float x = bus[i];
        float target = 1.0f;
        float alpha;

        if (dropping) {
            if (cd == 0u) {
                dropping = 0;
            } else {
                cd--;
                target = 1.0f - depth;
            }
        } else if (prob > 0.0f) {
            uint32_t r = fx_xorshift32(&rng);
            float u = (float)(r >> 8) * (1.0f / 16777216.0f);

            if (u < prob) {
                float v = (float)(r & 0xFFFFu) * (1.0f / 65536.0f);

                cd = (uint32_t)(lmin + v * lspan + 0.5f);
                dropping = 1;
                target = 1.0f - depth;
            }
        }
        gain += ga * (target - gain);
        alpha = a_open + muf_scale * (1.0f - gain);
        lp += alpha * (x - lp);
        {
            float y = lp * gain;

            /* sparse bipolar crackle through a 1-pole HPF */
            if (crackle > 0.0f) {
                uint32_t r = fx_xorshift32(&rng);
                float u = (float)(r >> 8) * (1.0f / 16777216.0f);

                if (u < crackle) {
                    float s = (r & 0x10000u) ? 1.0f : -1.0f;

                    hp += 0.35f * (s - hp);
                    y += (s - hp) * crackle_g;
                } else {
                    hp += 0.35f * (0.0f - hp);
                }
            }
            bus[i] = dry_g * x + mix * y;
        }
    }
    ins->rng = rng;
    ins->tiny.dropout.countdown = cd;
    ins->tiny.dropout.dropping = dropping;
    ins->tiny.dropout.gain = fx_flush_denormal(gain);
    ins->tiny.dropout.lp = fx_flush_denormal(lp);
    ins->tiny.dropout.hp = fx_flush_denormal(hp);
}
