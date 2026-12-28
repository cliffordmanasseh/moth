#ifndef ENGINE_SAMPLE_H
#define ENGINE_SAMPLE_H

#include <stdint.h>
#include <stddef.h>
#include "../engine.h"
#include "../ram.h"
#include "sample_names.h"

/* On composer PLAY=1 builds (ENGINE_TABLES_SRAM), sample_select_render()
 * always selects sample_linear_render() / sample_grain_render() and the mixer
 * folds stereo sources to mono, so s_sinc_table (4 KiB Flash+SRAM),
 * sample_sinc_render(), and the true-stereo scratch/render path are unused.
 * Host/ASM test builds keep them compiled. */
#if PLAY && defined(ENGINE_TABLES_SRAM)
#define SAMPLE_ENABLE_SINC_STEREO 0
#else
#define SAMPLE_ENABLE_SINC_STEREO 1
#endif

#define SAMPLE_MAX_SLICES       16
#define SAMPLE_POOL_MAX_SAMPLES 64
#define SAMPLE_OVERVIEW_COLS    128
#define SMP_ENV_BLOB_BYTES      48
#define SMP_ENV_BLOB_VERSION    1u

/* -------------------------------------------------------- sample pool API --- */

typedef struct {
    uint32_t start;
    uint32_t end;
} sample_slice_t;

typedef struct {
    int16_t *pcm;               /* full-rate PCM, NULL when ECO            */
    int16_t *pcm_dec;           /* 2:1 halfband-decimated PCM              */
    uint32_t frames;            /* full-rate frame count                   */
    uint32_t dec_frames;        /* decimated frame count                   */
    uint8_t channels;           /* 1 = mono, 2 = stereo                    */
    uint8_t root_note;          /* default 60 (Middle C)                   */
    uint8_t in_use;
    uint8_t eco;                /* 1 = only pcm_dec is resident            */
    uint32_t words;             /* allocated pool words for this entry     */
    float sample_rate;          /* source sample rate                      */
    uint8_t slice_count;        /* 1..SAMPLE_MAX_SLICES valid markers      */
    uint8_t auto_applied;       /* SMP_AUTO_* the markers came from        */
    uint8_t trans_count;        /* detected transient markers (1..16)      */
    uint8_t pad2;
    uint32_t trans_starts[SAMPLE_MAX_SLICES];
    sample_slice_t slices[SAMPLE_MAX_SLICES];
    uint8_t overview[SAMPLE_OVERVIEW_COLS];
} sample_entry_t;

/* Reset the sample pool memory and entries */
void sample_pool_reset(void);

/* Number of samples currently in the pool */
int sample_pool_count(void);

/* Memory budget for the browser/rack display (bytes). */
uint32_t sample_pool_bytes_used(void);
uint32_t sample_pool_bytes_total(void);

/* Get sample entry pointer by ID (NULL if invalid or unused) */
const sample_entry_t *sample_pool_get(int id);
/* Mutable entry for the sample editor; NULL if invalid or unused. */
sample_entry_t *sample_pool_get_mut(int id);
/* Rebuild the 2:1 decimated copy after an in-place PCM edit. */
int sample_pool_rebuild_dec(int id);

/* Remove a slot and shift every later entry down (dense rack compaction).
 * Repacks the SDRAM pool; control context only.  Returns the new count. */
int sample_pool_remove(int slot);

/* Per-slot ECO: 1 keeps only the decimated copy (moves it to the front and
 * repacks); 0 cannot restore full rate without the source file. */
int sample_pool_set_eco(int id, int eco);

/* Build the transient marker table once, at load/edit time (control
 * context).  model/sample_edit.c's TRANS slicing shares this detector. */
int sample_pool_detect_transients(int id, uint32_t *starts, int max_slices);

/* UI playhead: current source position of one sample voice, in frames of the
 * buffer the voice is actually reading (decimated when ECO/sinc is active).
 * Returns 0, or -1 for a done/invalid voice.  Read-only, control context. */
int sample_voice_playhead(const void *voice_state, uint32_t *out_pos,
                          uint32_t *out_frames);

/* Add sample PCM to the pool (appends at the dense slot N).
 * Builds the 2:1 halfband-decimated copy and the transient markers.
 * Returns sample ID (>= 0) or -1 on error. */
int sample_pool_add(const int16_t *pcm, uint32_t frames, uint8_t channels,
                    float sr, uint8_t root_note);

/* Install into a specific dense pool id (0..63). */
int sample_pool_add_at(int id, const int16_t *pcm, uint32_t frames,
                       uint8_t channels, float sr, uint8_t root_note);

/* Configure slices for a sample */
int sample_pool_auto_slice(int id, int count);

/* Build the 128-bin peak overview table for UI waveform rendering. */
void sample_pool_build_overview(int id);

/* Compute the active region [out_start, out_end) in full-rate frames using the
 * 3-level hierarchy: global START..END -> CHOP/SLICE inside START..END. */
void sample_compute_slice_bounds(const sample_entry_t *e,
                                 float start_p, float end_p,
                                 int auto_slice, int slice_sel,
                                 uint32_t *out_start, uint32_t *out_end,
                                 int *out_slice_count);

/* ---------------------------------------------- envelope extension table --- */

/* Per-track packed envelope table, both targets (AMP, PITCH), shared with
 * the UI/index vocabulary in engine/env_ext.h.  A zeroed table other than
 * `ver` means "mockup defaults"; smp_env_ensure() fills them lazily. */
void smp_env_reset(int track);
void smp_env_set(int track, int target, int field, float value);
float smp_env_get(int track, int target, int field);
int smp_env_export(int track, uint8_t *buf, int len);
int smp_env_import(int track, const uint8_t *buf, int len);
#ifdef SIM_BUILD
/* Simulator test harness only: the live envelope table for a track. */
const void *smp_env_sim_state(int track, size_t *n);
#endif

/* ------------------------------------------------------ engine parameters --- */

#if SAMPLE_ENABLE_SINC_STEREO
/* 8-tap polyphase windowed-sinc filter table (4 KB in SRAM, 4096-byte aligned) */
extern _Alignas(16) const int16_t s_sinc_table[256][8];

/* True stereo rendering interface (the tests and the asm bench call it; the
 * mixer path folds stereo sources to the track's mono bus). */
void sample_render_stereo(void *state, float *restrict out_l, float *restrict out_r,
                          uint32_t frames, const float *params);

/* Direct leaf sinc render loop in .ramfunc (target <= 20 cycles/sample) */
void sample_sinc_render(void *state, float *restrict out, uint32_t frames,
                        const float *params);
#endif

/* VTable for engine registration */
extern const engine_vtable_t engine_sample;

#endif /* ENGINE_SAMPLE_H */
