/* LIQUID: the Liquid bubble resonator as a per-track insert (heavy pool). */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

#include <string.h>

/* Heavy pool: max 2 instances, shared with SHATTER (a track that switches
 * LIQUID <-> SHATTER keeps its slot). */
fx_liquid_t fx_ins_heavy_liq[FX_INS_HEAVY_MAX] FX_INS_SDRAM;

void fx_ins_prepare_liquid_params(fx_liquid_params_t *lp, const float *p, int n)
{
    memset(lp, 0, sizeof(*lp));
    lp->mode = FX_LIQ_MODE_RESONATE;
    lp->source = FX_LIQ_SRC_INPUT; /* Input only: no noise generation */
    lp->lock = FX_LIQ_LOCK_OFF;
    lp->root_note = 60;
    lp->r_min = 0.0012f;
    lp->r_max = 0.0090f;
    lp->gamma = 1.6f;
    lp->alpha = 0.8f;
    lp->beta = 2.0f;
    lp->xi = 0.35f + 0.65f * ins_clampf(ins_pv(p, n, 0, 50.0f) * 0.01f, 0.0f, 1.0f);
    lp->rate = 6.0f + 90.0f * ins_clampf(ins_pv(p, n, 1, 40.0f) * 0.01f, 0.0f, 1.0f);
    lp->follow = 1.0f;
    lp->width = 0.0f; /* Mono track bus */
    lp->impact = 0.0f;
    lp->jitter = 0.25f;
    lp->bpm = 120.0f;
    lp->births_per_beat = 4.0f;
    lp->mix = ins_clampf(ins_pv(p, n, 2, 50.0f) * 0.01f, 0.0f, 1.0f);
    /* FX section board slots. */
    lp->root_note = (uint8_t)ins_clampf(ins_pv(p, n, 3, 60.0f), 0.0f, 127.0f);
    lp->lock = ins_pv(p, n, 4, 0.0f) >= 0.5f ? FX_LIQ_LOCK_SCALE
                                             : FX_LIQ_LOCK_OFF;
    lp->jitter = 0.02f + 0.88f * ins_clampf(ins_pv(p, n, 6, 25.0f) * 0.01f, 0.0f, 1.0f);
    {   /* SCALE / CHORD lock, GRAIN SZ, RES CLD, DAMPING, FREEZE */
        static const uint16_t scale_mask[6] = {
            0x05AD,     /* minor   0 2 3 5 7 8 10  */
            0x0AB5,     /* major   0 2 4 5 7 9 11  */
            0x06AD,     /* dorian  0 2 3 5 7 9 10  */
            0x04A9,     /* minor pentatonic 0 3 5 7 10 */
            0x0AD5,     /* lydian  0 2 4 6 7 9 11  */
            0x05AB      /* phrygian 0 1 3 5 7 8 10 */
        };
        static const uint16_t chord_mask[5] = {
            0,          /* OFF */
            0x0091,     /* TRI  0 4 7        */
            0x0491,     /* 7TH  0 4 7 10     */
            0x0495,     /* 9TH  0 2 4 7 10   */
            0x0081      /* 5TH  0 7          */
        };
        int sc = (int)(ins_pv(p, n, 7, 0.0f) + 0.5f);
        int ch = (int)(ins_pv(p, n, 8, 1.0f) + 0.5f);
        float ms = ins_clampf(ins_pv(p, n, 9, 95.0f), 15.0f, 350.0f);
        float rmax = 0.0005f + (ms - 15.0f) * (0.0245f / 335.0f);

        if (sc < 0) sc = 0;
        if (sc > 5) sc = 5;
        if (ch < 0) ch = 0;
        if (ch > 4) ch = 4;
        if (lp->lock != FX_LIQ_LOCK_OFF) {
            lp->lock_mask = ch ? chord_mask[ch] : scale_mask[sc];
            lp->lock = ch ? FX_LIQ_LOCK_CHORD : FX_LIQ_LOCK_SCALE;
        }
        lp->r_max = rmax;
        lp->r_min = rmax * 0.15f < 0.0005f ? 0.0005f : rmax * 0.15f;
        lp->damp_mul = 0.4f + 1.6f * ins_clampf(ins_pv(p, n, 10, 40.0f) * 0.01f, 0.0f, 1.0f);
        lp->freeze = ins_pv(p, n, 11, 0.0f) >= 0.5f ? 1u : 0u;
    }
}

void fx_ins_liquid_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    /* Store P1/P2/mix in ins->p[] without touching live fx_ins_heavy_liq[]
     * (control prepare must never race with the audio thread). */
    ins->p[0] = 0.35f + 0.65f * ins_clampf(ins_pv(p, n, 0, 50.0f) * 0.01f,
                                           0.0f, 1.0f);
    ins->p[1] = 6.0f + 90.0f * ins_clampf(ins_pv(p, n, 1, 40.0f) * 0.01f,
                                          0.0f, 1.0f);
    ins->mix = ins_clampf(ins_pv(p, n, 2, 50.0f) * 0.01f, 0.0f, 1.0f);
}

void fx_ins_liquid_process(fx_track_insert_t *ins, float *restrict bus,
                           uint32_t frames, float mix, float dry_g)
{
    fx_liquid_t *liq;

    (void)dry_g;
    if (mix <= 0.0f || ins->pool_slot < 0 ||
        ins->pool_slot >= FX_INS_HEAVY_MAX)
        return;
    liq = &fx_ins_heavy_liq[ins->pool_slot];
    liq->params.xi = ins->p[0];
    liq->params.rate = ins->p[1];
    liq->params.mix = mix;
    fx_liquid_process_mono(liq, bus, bus, frames);
}
