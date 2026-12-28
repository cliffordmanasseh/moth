/* SLAP: short slapback delay with tone, low/high cut and saturation (pooled). */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

#include <string.h>

/* Shared SDRAM pool (long buffers, slow memory is fine for a delay tap). */
float fx_ins_slap_pool[FX_INS_SLAP_POOL_SLOTS][FX_INS_SLAP_BUF_FRAMES] FX_INS_SDRAM;

void fx_ins_slap_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float ms = ins_clampf(ins_pv(p, n, 0, 80.0f), 5.0f, 180.0f);
    float fb = ins_clampf(ins_pv(p, n, 1, 25.0f) * 0.01f, 0.0f, 0.85f);
    uint32_t ds = (uint32_t)(ms * (FX_SAMPLE_RATE * 0.001f) + 0.5f);
    ins->p[0] = fb;
    ins->p[1] = ins_onepole(ins_pv(p, n, 3, 12000.0f));
    ins->p[2] = ins_onepole(ins_pv(p, n, 4, 20.0f));       /* LOW CUT  */
    ins->p[3] = ins_onepole(ins_pv(p, n, 5, 18000.0f));    /* HIGH CUT */
    ins->p[4] = 4.0f * ins_clampf(ins_pv(p, n, 6, 0.0f) * 0.01f, 0.0f, 1.0f);  /* SAT */
    if (ds < 1u) ds = 1u;
    if (ds >= FX_INS_SLAP_BUF_FRAMES) ds = FX_INS_SLAP_BUF_FRAMES - 1u;
    ins->period = ds;
    ins->mix = ins_clampf(ins_pv(p, n, 2, 40.0f) * 0.01f, 0.0f, 1.0f);
}

void fx_ins_slap_process(fx_track_insert_t *ins, float *restrict bus,
                         uint32_t frames, float mix, float dry_g)
{
    if (ins->pool_slot < 0 || ins->pool_slot >= FX_INS_SLAP_POOL_SLOTS ||
        frames == 0u)
        return;
    float *buf = fx_ins_slap_pool[ins->pool_slot];
    const uint32_t mask = FX_INS_SLAP_BUF_FRAMES - 1u;
    const uint32_t ds = ins->period;
    const float fb = ins->p[0];
    const float tone = ins->p[1];
    const float a_hp = ins->p[2], a_lp2 = ins->p[3], sat = ins->p[4];
    const float sat_p1 = 1.0f + sat;
    const float sat_hp = 1.0f + 0.5f * sat;
    uint32_t w = ins->idx & mask;
    float lp = ins->tiny.pool.lp;
    float hp = ins->tiny.pool.hp, lp2 = ins->tiny.pool.lp2;
    float rd[FX_BLOCK_FRAMES], wr[FX_BLOCK_FRAMES];
    float *p_bus = bus;
    uint32_t rem = frames;

    /* Stage contiguous SDRAM reads/writes through stack SRAM chunks (n <= ds)
     * to avoid interleaved per-sample SDRAM stalls and wrap masks. */
    while (rem > 0u) {
        uint32_t n = rem;
        uint32_t r, first;

        if (n > FX_BLOCK_FRAMES) n = FX_BLOCK_FRAMES;
        if (n > ds) n = ds;
        r = (w + FX_INS_SLAP_BUF_FRAMES - ds) & mask;
        first = FX_INS_SLAP_BUF_FRAMES - r;
        if (first >= n) {
            memcpy(rd, buf + r, n * sizeof(float));
        } else {
            memcpy(rd, buf + r, first * sizeof(float));
            memcpy(rd + first, buf, (n - first) * sizeof(float));
        }

        if (sat > 0.0f) {
            for (uint32_t i = 0; i < n; i++) {
                float x = p_bus[i];
                float d = rd[i];
                float ad;

                hp += a_hp * (d - hp);          /* LOW CUT  */
                d -= hp;
                lp2 += a_lp2 * (d - lp2);       /* HIGH CUT */
                d = lp2;
                ad = d < 0.0f ? -d : d;         /* SAT      */
                d = d * sat_p1 / ((1.0f + sat * ad) * sat_hp);
                lp += tone * (d - lp);
                wr[i] = fx_flush_denormal(x + fb * lp);
                p_bus[i] = dry_g * x + mix * d;
            }
        } else {
            for (uint32_t i = 0; i < n; i++) {
                float x = p_bus[i];
                float d = rd[i];

                hp += a_hp * (d - hp);          /* LOW CUT  */
                d -= hp;
                lp2 += a_lp2 * (d - lp2);       /* HIGH CUT */
                d = lp2;
                lp += tone * (d - lp);
                wr[i] = fx_flush_denormal(x + fb * lp);
                p_bus[i] = dry_g * x + mix * d;
            }
        }

        first = FX_INS_SLAP_BUF_FRAMES - w;
        if (first >= n) {
            memcpy(buf + w, wr, n * sizeof(float));
        } else {
            memcpy(buf + w, wr, first * sizeof(float));
            memcpy(buf, wr + first, (n - first) * sizeof(float));
        }
        w = (w + n) & mask;
        p_bus += n;
        rem -= n;
    }
    ins->idx = w;
    ins->tiny.pool.lp = fx_flush_denormal(lp);
    ins->tiny.pool.hp = fx_flush_denormal(hp);
    ins->tiny.pool.lp2 = fx_flush_denormal(lp2);
}
