#ifndef FX_INSERT_INTERNAL_H
#define FX_INSERT_INTERNAL_H

/* Private to the insert module: only fx/fx_insert*.c and the files in
 * fx/inserts may include it.
 *
 *   fx/inserts/ins_<effect>.c  one file per insert: its prepare (UI values ->
 *                              ins->p[]), its sample loop, its pool buffer
 *                              and the helpers only it uses
 *   fx_insert_dispatch.c       type -> effect routing for prepare and process,
 *                              and the RAM entry point
 *   fx_insert.c                control side: pool ownership, the control ->
 *                              audio shadow, audio_sync, pool/cost reports
 *   fx_insert_mod.c            block-rate P1/P2 and D/W modulation
 *   fx_insert_dsp.h            inline helpers shared by several effects
 *
 * Adding an insert: add ins_<effect>.c with the two functions below, declare
 * them here and add a case to each switch in fx_insert_dispatch.c. */

#include "fx/fx_insert.h"
#include "fx/fx.h"
#include "fx/fx_liquid.h"
#include "fx/fx_shatter.h"

#if defined(__arm__)
#define FX_INS_SDRAM __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define FX_INS_SDRAM
#endif

/* Pool buffers and heavy instances, each defined in its effect's file. */
extern float fx_ins_slap_pool[FX_INS_SLAP_POOL_SLOTS][FX_INS_SLAP_BUF_FRAMES];
extern float fx_ins_reso_pool[FX_INS_RESO_POOL_SLOTS][FX_INS_RESO_BUF_FRAMES];
extern float fx_ins_chorus_pool[FX_INS_CHORUS_POOL_SLOTS][FX_INS_CHORUS_BUF_FRAMES];
extern fx_liquid_t fx_ins_heavy_liq[FX_INS_HEAVY_MAX];
extern fx_shatter_t fx_ins_heavy_sha[FX_INS_HEAVY_MAX];

/* Audio-owned base UI values and P1/P2 modulation scratch (defined in
 * fx_insert_mod.c; audio_sync refreshes them). */
extern float fx_ins_audio_ui[FX_MAX_TRACKS][FX_INS_PARAM_MAX];
extern uint8_t fx_ins_audio_ui_n[FX_MAX_TRACKS];
extern float fx_ins_mod_p[FX_MAX_TRACKS][2];
extern uint8_t fx_ins_mod_mask[FX_MAX_TRACKS];

/* fx_insert_dispatch.c: (re)derive ins->p[] / mix / period for ins->type. */
void fx_insert_prepare(fx_track_insert_t *ins, const float *p, int n);

/* Heavy-insert parameter mapping, used by the control-side shadow. */
void fx_ins_prepare_liquid_params(fx_liquid_params_t *lp, const float *p, int n);
void fx_ins_prepare_shatter_params(fx_shatter_params_t *sp, const float *p,
                                   int n);

/* Per-effect entry points (fx/inserts/ins_<effect>.c).  prepare runs after
 * the common defaults (p[] zeroed, period 0, mix from slot 4); process gets
 * the clamped wet `mix` and `dry_g` = 1 - mix. */
void fx_ins_reso_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_reso_process(fx_track_insert_t *ins, float *restrict bus,
                         uint32_t frames, float mix, float dry_g);
void fx_ins_slap_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_slap_process(fx_track_insert_t *ins, float *restrict bus,
                         uint32_t frames, float mix, float dry_g);
void fx_ins_liquid_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_liquid_process(fx_track_insert_t *ins, float *restrict bus,
                           uint32_t frames, float mix, float dry_g);
void fx_ins_shatter_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_shatter_process(fx_track_insert_t *ins, float *restrict bus,
                            uint32_t frames, float mix, float dry_g);
void fx_ins_chorus_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_chorus_process(fx_track_insert_t *ins, float *restrict bus,
                           uint32_t frames, float mix, float dry_g);
void fx_ins_wavefold_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_wavefold_process(fx_track_insert_t *ins, float *restrict bus,
                             uint32_t frames, float mix, float dry_g);
void fx_ins_bitcrush_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_bitcrush_process(fx_track_insert_t *ins, float *restrict bus,
                             uint32_t frames, float mix, float dry_g);
void fx_ins_overdrive_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_overdrive_process(fx_track_insert_t *ins, float *restrict bus,
                              uint32_t frames, float mix, float dry_g);
void fx_ins_phaser_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_phaser_process(fx_track_insert_t *ins, float *restrict bus,
                           uint32_t frames, float mix, float dry_g);
void fx_ins_ringmod_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_ringmod_process(fx_track_insert_t *ins, float *restrict bus,
                            uint32_t frames, float mix, float dry_g);
void fx_ins_freqshift_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_freqshift_process(fx_track_insert_t *ins, float *restrict bus,
                              uint32_t frames, float mix, float dry_g);
void fx_ins_formant_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_formant_process(fx_track_insert_t *ins, float *restrict bus,
                            uint32_t frames, float mix, float dry_g);
void fx_ins_melt_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_melt_process(fx_track_insert_t *ins, float *restrict bus,
                         uint32_t frames, float mix, float dry_g);
void fx_ins_dropout_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_dropout_process(fx_track_insert_t *ins, float *restrict bus,
                            uint32_t frames, float mix, float dry_g);
void fx_ins_rectifier_prepare(fx_track_insert_t *ins, const float *p, int n);
void fx_ins_rectifier_process(fx_track_insert_t *ins, float *restrict bus,
                              uint32_t frames, float mix, float dry_g);

#endif /* FX_INSERT_INTERNAL_H */
