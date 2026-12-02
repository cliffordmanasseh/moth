#include "fx/fx_insert_internal.h"

/* Audio-owned base UI values and P1/P2 modulation scratch.  SDRAM is fine:
 * they are touched once per block, never per sample. */
float fx_ins_audio_ui[FX_MAX_TRACKS][FX_INS_PARAM_MAX] FX_INS_SDRAM;
uint8_t fx_ins_audio_ui_n[FX_MAX_TRACKS] FX_INS_SDRAM;
float fx_ins_mod_p[FX_MAX_TRACKS][2];
uint8_t fx_ins_mod_mask[FX_MAX_TRACKS];

/* ------------------------------------------------------ block-rate MOD --- */
static int mod_track_ok(struct fx *fx, int track)
{
    return fx && track >= 0 && track < FX_MAX_TRACKS;
}

void fx_insert_mod_begin(struct fx *fx, int track)
{
    if (!mod_track_ok(fx, track)) return;
    fx_ins_mod_mask[track] = 0;
}

void fx_insert_mod_value(struct fx *fx, int track, int idx, float ui_value)
{
    if (!mod_track_ok(fx, track)) return;
    if (idx < 0 || idx > 1 || !(ui_value == ui_value)) return;
    fx_ins_mod_mask[track] |= (uint8_t)(1u << idx);
    fx_ins_mod_p[track][idx] = ui_value;
}

void fx_insert_mod_commit(struct fx *fx, int track)
{
    float tmp[FX_INS_PARAM_MAX];
    fx_track_insert_t *ins;
    int n;

    if (!mod_track_ok(fx, track)) return;
    if (fx_ins_mod_mask[track] == 0u) return;
    ins = &fx->trk_ins[track];
    if (ins->type == FX_INS_OFF) return;
    n = (int)fx_ins_audio_ui_n[track];
    if (n < 2) n = 2;
    if (n > FX_INS_PARAM_MAX) n = FX_INS_PARAM_MAX;
    for (int k = 0; k < FX_INS_PARAM_MAX; k++) tmp[k] = fx_ins_audio_ui[track][k];
    if (fx_ins_mod_mask[track] & 1u) tmp[0] = fx_ins_mod_p[track][0];
    if (fx_ins_mod_mask[track] & 2u) tmp[1] = fx_ins_mod_p[track][1];
    /* Re-derive this type's prepared coefficients from the base UI values
     * with the two modulated slots replaced.  Per block, only for a track
     * whose insert actually has a P1/P2 pin. */
    fx_insert_prepare(ins, tmp, n);
}

void fx_insert_mod_clear(struct fx *fx, int track)
{
    fx_track_insert_t *ins;

    if (!mod_track_ok(fx, track)) return;
    ins = &fx->trk_ins[track];
    fx_ins_mod_mask[track] = 0;
    ins->mix_mod = 0.0f;
    if (fx_ins_audio_ui_n[track] > 0u && ins->type != FX_INS_OFF)
        fx_insert_prepare(ins, fx_ins_audio_ui[track], (int)fx_ins_audio_ui_n[track]);
}

void fx_insert_mod_mix(struct fx *fx, int track, float mix_offset)
{
    if (!mod_track_ok(fx, track)) return;
    if (!(mix_offset == mix_offset)) mix_offset = 0.0f;
    if (mix_offset < -1.0f) mix_offset = -1.0f;
    if (mix_offset > 1.0f) mix_offset = 1.0f;
    fx->trk_ins[track].mix_mod = mix_offset;
}

float fx_insert_base_ui(const struct fx *fx, int track, int idx)
{
    (void)fx;
    if (track < 0 || track >= FX_MAX_TRACKS) return 0.0f;
    if (idx < 0 || idx >= FX_INS_PARAM_MAX) return 0.0f;
    if (fx_ins_audio_ui_n[track] <= (uint8_t)idx) return 0.0f;
    return fx_ins_audio_ui[track][idx];
}
