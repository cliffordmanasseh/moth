#ifndef FX_GLOBAL_H
#define FX_GLOBAL_H

/* Audio-owned master FX parameter state (GAP: CMD_PARAM_SET FX domain).
 *
 * The FX page owns a display shadow and never writes the live fx_t from the
 * UI context.  Every edit is sent as
 *     CMD_PARAM_SET, domain = CMD_DOMAIN_FX, scope = CMD_SCOPE_GLOBAL,
 *     a = FX_PARAM_GLOB_* address, value = the page's display value
 * and the audio context applies it here.  fx_global_apply_values() runs the
 * same reverb/delay prepare calls as fx_init, so the audio
 * thread sees a coherent chain.
 *
 * The value array uses the units of fx/fx_params.c (the page's units), not
 * the normalised engine units.  Project save/load stores this array in the P2FX chunk.
 */

#include <stdint.h>

#include "fx/fx.h"
#include "fx/fx_params.h"

void fx_global_init(void);

/* Control-context prepare + audio block-start sync.
 *
 * fx_global_control_* run in the control context (PendSV/main, never the
 * audio ISR).  They prepare a shadow fx_t in SDRAM and publish a sequence.
 * fx_global_audio_sync() runs at block start in the audio callback and only
 * copies the prepared coefficients (no expf/cosf/prepare) when the sequence
 * changed. */
int fx_global_control_set(int addr, float value, float bpm);
/* The command ring's global scope (rt/cmd.h CMD_SCOPE_GLOBAL). */
#define FX_SCOPE_CMD_GLOBAL 0xFF
int fx_global_control_set_scoped(int scope, int addr, float value, float bpm);
int fx_global_control_apply_all(float bpm);
int fx_global_control_set_values(const float *v, int n, float bpm);
void fx_global_audio_sync(fx_t *fx);

/* Per-track FX control state (ducker + insert).  Returns 0 on success,
 * -1 when refused (pool full: SLAP 4, RESO 8, heavy 2), -2 on bad arg. */
void fx_track_control_init(void);
int fx_track_control_set(int track, int addr, float value);
float fx_track_control_get(int track, int addr);
/* The value a per-track control starts with (its descriptor default). */
float fx_track_control_default(int track, int addr);
const float *fx_track_values(void);
int fx_track_values_apply(const float *vals, int count);
void fx_track_control_reset_count(void);
uint32_t fx_track_control_set_count(void);
int fx_track_insert_heavy_count(void);
/* Pool usage for ins_type. Returns 1 if pool-limited (SLAP/RESO/LIQUID/SHATTER),
 * 0 otherwise; writes *used and *cap when non-NULL. */
int fx_track_insert_pool_info(int ins_type, int *used, int *cap);
int fx_track_can_set_insert(int track, int ins_type);
void fx_track_audio_sync(fx_t *fx);

/* Apply the current audio-owned values (after a load). */
int fx_global_apply(fx_t *fx, float bpm);

/* Read-only view for save/load and diagnostics. */
const float *fx_global_values(void);
/* The values the global controls start with (the DSP defaults). */
const float *fx_global_default_values(void);
int fx_global_value_count(void);
int fx_global_set_values(const float *v, int n);

/* Return codes of the control setters (fx_track_control_set() and friends). */
enum {
    FX_CMD_OK = 0,
    FX_CMD_POOL_FULL = -1,
    FX_CMD_BAD_ARG = -2
};

#endif /* FX_GLOBAL_H */
