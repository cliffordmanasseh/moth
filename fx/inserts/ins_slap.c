/* SLAP: short slapback delay with tone, low/high cut and saturation (pooled). */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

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
    if (ins->pool_slot < 0 || ins->pool_slot >= FX_INS_SLAP_POOL_SLOTS)
        return;
    float *buf = fx_ins_slap_pool[ins->pool_slot];
    const uint32_t ds = ins->period;
    const float fb = ins->p[0];
    const float tone = ins->p[1];
    const float a_hp = ins->p[2], a_lp2 = ins->p[3], sat = ins->p[4];
    uint32_t w = ins->idx;
    float lp = ins->tiny.pool.lp;
    float hp = ins->tiny.pool.hp, lp2 = ins->tiny.pool.lp2;
    for (uint32_t i = 0; i < frames; i++) {
        float x = bus[i];
        uint32_t r = (w + FX_INS_SLAP_BUF_FRAMES - ds) &
                     (FX_INS_SLAP_BUF_FRAMES - 1u);
        float d = buf[r];
        hp += a_hp * (d - hp);              /* LOW CUT: remove the lows   */
        d -= hp;
        lp2 += a_lp2 * (d - lp2);           /* HIGH CUT                   */
        d = lp2;
        if (sat > 0.0f) {                   /* SAT: bounded soft clip     */
            float ad = d < 0.0f ? -d : d;

            d = d * (1.0f + sat) / ((1.0f + sat * ad) * (1.0f + 0.5f * sat));
        }
        lp += tone * (d - lp);
        buf[w] = fx_flush_denormal(x + fb * lp);
        w = (w + 1u) & (FX_INS_SLAP_BUF_FRAMES - 1u);
        bus[i] = dry_g * x + mix * d;
    }
    ins->idx = w;
    ins->tiny.pool.lp = fx_flush_denormal(lp);
    ins->tiny.pool.hp = fx_flush_denormal(hp);
    ins->tiny.pool.lp2 = fx_flush_denormal(lp2);
}
