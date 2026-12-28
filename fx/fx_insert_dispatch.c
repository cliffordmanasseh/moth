/* Insert type -> effect routing.  Each effect lives in fx/inserts/. */
#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

#include <string.h>

float fx_ins_onepole(float fc)
{
    if (fc < 1.0f) fc = 1.0f;
    if (fc > FX_SAMPLE_RATE * 0.45f) fc = FX_SAMPLE_RATE * 0.45f;
    return 1.0f - dsp_lut_exp((-2.0f * 3.14159265f / FX_SAMPLE_RATE) * fc);
}

void fx_insert_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    const float mix = ins_pv(p, n, 4, 100.0f) * 0.01f;

    memset(ins->p, 0, sizeof ins->p);
    ins->period = 0u;
    ins->mix = ins_clampf(mix, 0.0f, 1.0f);

    switch (ins->type) {
    case FX_INS_RESO:      fx_ins_reso_prepare(ins, p, n); break;
    case FX_INS_SLAP:      fx_ins_slap_prepare(ins, p, n); break;
    case FX_INS_LIQUID:    fx_ins_liquid_prepare(ins, p, n); break;
    case FX_INS_SHATTER:   fx_ins_shatter_prepare(ins, p, n); break;
    case FX_INS_CHORUS:    fx_ins_chorus_prepare(ins, p, n); break;
    case FX_INS_WAVEFOLD:  fx_ins_wavefold_prepare(ins, p, n); break;
    case FX_INS_BITCRUSH:  fx_ins_bitcrush_prepare(ins, p, n); break;
    case FX_INS_OVERDRIVE: fx_ins_overdrive_prepare(ins, p, n); break;
    case FX_INS_PHASER:    fx_ins_phaser_prepare(ins, p, n); break;
    case FX_INS_RINGMOD:   fx_ins_ringmod_prepare(ins, p, n); break;
    case FX_INS_FREQSHIFT: fx_ins_freqshift_prepare(ins, p, n); break;
    case FX_INS_FORMANT:   fx_ins_formant_prepare(ins, p, n); break;
    case FX_INS_MELT:      fx_ins_melt_prepare(ins, p, n); break;
    case FX_INS_DROPOUT:   fx_ins_dropout_prepare(ins, p, n); break;
    case FX_INS_RECTIFIER: fx_ins_rectifier_prepare(ins, p, n); break;
    default: break;
    }
}

/* The sample loops live in flash: together they are far more than the
 * 64 KiB SRAM_L window can hold next to the rest of the RAM code.  The RAM
 * entry point (fx_insert_process_track) reaches this router through a
 * pointer, so the audio path makes one flash call per block plus one call
 * into the effect. */
static void ins_process_flash(fx_track_insert_t *ins, float *restrict bus,
                              uint32_t frames)
{
    float mix = ins->mix + ins->mix_mod;

    if (mix < 0.0f) mix = 0.0f;
    if (mix > 1.0f) mix = 1.0f;
    const float dry_g = 1.0f - mix;

    switch (ins->type) {
    case FX_INS_RESO:      fx_ins_reso_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_SLAP:      fx_ins_slap_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_LIQUID:    fx_ins_liquid_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_SHATTER:   fx_ins_shatter_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_CHORUS:    fx_ins_chorus_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_WAVEFOLD:  fx_ins_wavefold_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_BITCRUSH:  fx_ins_bitcrush_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_OVERDRIVE: fx_ins_overdrive_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_PHASER:    fx_ins_phaser_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_RINGMOD:   fx_ins_ringmod_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_FREQSHIFT: fx_ins_freqshift_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_FORMANT:   fx_ins_formant_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_MELT:      fx_ins_melt_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_DROPOUT:   fx_ins_dropout_process(ins, bus, frames, mix, dry_g); break;
    case FX_INS_RECTIFIER: fx_ins_rectifier_process(ins, bus, frames, mix, dry_g); break;
    default: break;
    }
}

static void (*volatile s_ins_fn)(fx_track_insert_t *, float *restrict,
                                 uint32_t) = ins_process_flash;

FX_RAMFUNC void fx_insert_process_track(fx_track_insert_t *ins,
                                        float *restrict bus, uint32_t frames)
{
    if (!ins || !bus || ins->type == FX_INS_OFF || ins->bypass || frames == 0u)
        return;
    s_ins_fn(ins, bus, frames);
}
