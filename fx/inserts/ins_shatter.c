/* SHATTER: the Shatter glass/modal engine as a per-track insert (heavy pool). */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

#include <string.h>

/* Heavy pool: max 2 instances, shared with LIQUID (a track that switches
 * LIQUID <-> SHATTER keeps its slot). */
fx_shatter_t fx_ins_heavy_sha[FX_INS_HEAVY_MAX] FX_INS_SDRAM;

void fx_ins_prepare_shatter_params(fx_shatter_params_t *sp, const float *p,
                                   int n)
{
    float shards;

    memset(sp, 0, sizeof(*sp));
    sp->material = FX_SHATTER_MAT_GLASS;
    sp->scale = FX_SHATTER_SCALE_MINOR_PENT;
    sp->root_note = 60;
    sp->oct_min = 7;
    sp->oct_max = 9;
    sp->eco = 1; /* 8 shards for bounded CPU */
    sp->freeze = 0;
    sp->shatter = ins_clampf(ins_pv(p, n, 0, 50.0f) * 0.01f, 0.0f, 1.0f);
    sp->glint = 0.35f;
    sp->bounce = 0.4f;
    sp->scatter = 0.25f;
    sp->slice_ms = 12.0f;
    sp->length = 0.25f + 1.75f * ins_clampf(ins_pv(p, n, 1, 50.0f) * 0.01f, 0.0f, 1.0f);
    sp->threshold = 0.35f;
    sp->rate = 0.0f; /* Input only: no synthetic/noise triggers */
    sp->rate_jitter = 0.0f;
    sp->mix = ins_clampf(ins_pv(p, n, 2, 50.0f) * 0.01f, 0.0f, 1.0f);
    /* FX section board slots. */
    sp->root_note = (uint8_t)ins_clampf(ins_pv(p, n, 3, 60.0f), 0.0f, 127.0f);
    sp->bounce = 0.15f + 0.7f * ins_clampf(ins_pv(p, n, 4, 35.0f) * 0.01f, 0.0f, 1.0f);
    shards = ins_clampf(ins_pv(p, n, 5, 8.0f), 1.0f, 8.0f);
    sp->eco = 1u; /* always bounded to <= 8 shards on insert */
    sp->max_shards = (uint8_t)(shards + 0.5f);
    sp->scatter = ins_clampf(ins_pv(p, n, 6, 25.0f) * 0.01f, 0.0f, 1.0f);
    sp->glint = ins_clampf(ins_pv(p, n, 7, 35.0f) * 0.01f, 0.0f, 1.0f);
    sp->freeze = ins_pv(p, n, 8, 0.0f) >= 0.5f ? 1u : 0u;
    {   /* PRESET = the character (register, slice, trigger level); MATERIAL and
         * SCALE are explicit; the other knobs above override the preset's own. */
        fx_shatter_params_t pr;
        int pst = (int)(ins_pv(p, n, 10, 0.0f) + 0.5f);
        int mat = (int)(ins_pv(p, n, 9, 0.0f) + 0.5f);
        int scl = (int)(ins_pv(p, n, 11, 0.0f) + 0.5f);

        if (pst < 0) pst = 0;
        if (pst >= FX_SHATTER_PRESET_COUNT) pst = FX_SHATTER_PRESET_COUNT - 1;
        if (mat < 0) mat = 0;
        if (mat >= FX_SHATTER_MAT_COUNT) mat = FX_SHATTER_MAT_COUNT - 1;
        if (scl < 0) scl = 0;
        if (scl >= FX_SHATTER_SCALE_COUNT) scl = FX_SHATTER_SCALE_COUNT - 1;
        fx_shatter_preset_params(&pr, (fx_shatter_preset_t)pst, 0);
        sp->oct_min = pr.oct_min;
        sp->oct_max = pr.oct_max;
        sp->slice_ms = pr.slice_ms;
        sp->threshold = pr.threshold;
        sp->material = (fx_shatter_material_t)mat;
        sp->scale = (fx_shatter_scale_t)scl;
    }
}

void fx_ins_shatter_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    /* Store P1/P2/mix in ins->p[] without touching live fx_ins_heavy_sha[]
     * (control prepare must never race with the audio thread). */
    ins->p[0] = ins_clampf(ins_pv(p, n, 0, 50.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[1] = 0.25f + 1.75f * ins_clampf(ins_pv(p, n, 1, 50.0f) * 0.01f,
                                           0.0f, 1.0f);
    ins->mix = ins_clampf(ins_pv(p, n, 2, 50.0f) * 0.01f, 0.0f, 1.0f);
}

void fx_ins_shatter_process(fx_track_insert_t *ins, float *restrict bus,
                            uint32_t frames, float mix, float dry_g)
{
    fx_shatter_t *sha;
    float tmp_l[FX_SHATTER_BLOCK], tmp_r[FX_SHATTER_BLOCK];
    uint32_t pos = 0u;

    (void)dry_g;
    if (mix <= 0.0f || ins->pool_slot < 0 ||
        ins->pool_slot >= FX_INS_HEAVY_MAX)
        return;
    sha = &fx_ins_heavy_sha[ins->pool_slot];
    sha->params.shatter = ins->p[0];
    sha->params.length = ins->p[1];
    sha->params.mix = mix;
    while (pos < frames) {
        uint32_t n = frames - pos;

        if (n > FX_SHATTER_BLOCK) n = FX_SHATTER_BLOCK;
        fx_shatter_process(sha, &bus[pos], &bus[pos], tmp_l, tmp_r, n);
        for (uint32_t i = 0; i < n; i++) {
            bus[pos + i] = 0.5f * (tmp_l[i] + tmp_r[i]);
        }
        pos += n;
    }
}
