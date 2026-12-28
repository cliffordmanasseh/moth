#ifndef FX_LIQUID_H
#define FX_LIQUID_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FX_LIQUID_NUM_RESONATORS 12
#define FX_LIQUID_NUM_GRAINS     16
#define FX_LIQUID_RADIUS_CLASSES 50
#define FX_LIQUID_HIST_FRAMES    65536u
#define FX_LIQUID_GRAIN_SCRATCH  136u

typedef enum {
    FX_LIQ_MODE_RESONATE = 0,
    FX_LIQ_MODE_DISSOLVE = 1
} fx_liquid_mode_t;

typedef enum {
    FX_LIQ_SRC_INPUT = 0,
    FX_LIQ_SRC_NOISE = 1,
    FX_LIQ_SRC_INPUT_NOISE = 2
} fx_liquid_source_t;

typedef enum {
    FX_LIQ_LOCK_OFF = 0,
    FX_LIQ_LOCK_OCTAVE = 1,
    FX_LIQ_LOCK_SCALE = 2,
    FX_LIQ_LOCK_CHORD = 3
} fx_liquid_lock_t;

typedef enum {
    FX_LIQ_BROOK = 0,
    FX_LIQ_RAIN_ON_GLASS = 1,
    FX_LIQ_BUBBLING_DRUMS = 2,
    FX_LIQ_PITCHED_POND = 3,
    FX_LIQ_GURGLE_BASS = 4,
    FX_LIQ_DISS_DROPLETS = 5,
    FX_LIQ_DISS_FIZZ = 6,
    FX_LIQ_DISS_MELT = 7,
    FX_LIQ_DISS_SCALE_RAIN = 8,
    FX_LIQ_PRESET_COUNT
} fx_liquid_preset_t;

typedef struct {
    float rate;             /* base births per second [0.5, 400.0] */
    float r_min;            /* min bubble radius in metres [0.0005, 0.025] */
    float r_max;            /* max bubble radius in metres [0.0005, 0.025] */
    float gamma;            /* radius power-law exponent [0.0, 6.0] */
    float alpha;            /* amplitude vs radius exponent [0.0, 3.0] */
    float beta;             /* random amplitude shaping D = u^beta [0.0, 20.0] */
    float xi;               /* chirp rise factor [0.0, 2.0] */
    float follow;           /* input-driven birth density [0.0, 1.0] */
    float mix;              /* dry/wet mix [0.0, 1.0] (0.0 = bit-exact bypass) */
    float width;            /* stereo pan width [0.0, 1.0] */
    float impact;           /* optional impact click [0.0, 1.0], capped at -24 dB */
    fx_liquid_source_t source;
    fx_liquid_lock_t lock;
    uint8_t root_note;      /* MIDI root note for pitch lock (default 60 = C4) */
    uint8_t tempo_sync;     /* 0 = free, 1 = tempo-synced quantized births */
    uint8_t freeze;         /* 0 = normal, 1 = stop new births while active ring out */
    float bpm;              /* tempo for tempo_sync (rt/tempo.h range) */
    float births_per_beat;  /* birth rate when tempo_sync = 1 */
    float swing;            /* tempo grid swing [0.0, 1.0] */
    float jitter;           /* Dissolve max history lookback in seconds [0.02, 0.9] */
    fx_liquid_mode_t mode;  /* Resonate or Dissolve */
    uint16_t lock_mask;     /* pitch classes (bit n = root + n semitones) the lock snaps to; 0 = built-in set */
    float damp_mul;         /* resonator damping multiplier (0 = 1.0)        */
} fx_liquid_params_t;

typedef struct {
    uint32_t phase_q12;
    uint32_t inc_q12;
    uint32_t read_pos;
    float rate_ratio;
    float drate_per_block;
    float max_rate;
    float env;
    float env_peak;
    float decay_per_sample;
    float pan_l;
    float pan_r;
    uint16_t age;
    uint16_t atk_samples;
    uint8_t active;
} fx_liquid_grain_t;

typedef struct {
    float ic1eq;
    float ic2eq;
    float g;
    float k;
    float a1;
    float a2;
    float a3;
    float f_hz;
    float df_per_4;
    float f_max;
    float gain;
    float decay_per_sample;
    float pan_l;
    float pan_r;
    float ping_amp;
    float ping_decay;
    uint8_t active;
} fx_liquid_res_t;

typedef struct {
    float sr;
    float inv_sr;
    uint32_t rng;
    float env;
    float birth_accum;
    float sync_phase;
    uint32_t sync_step;
    uint32_t births_total;
    float last_birth_hz;
    float cached_r_min;
    float cached_r_max;
    float cached_gamma;
    float cached_alpha;
    float class_r[FX_LIQUID_RADIUS_CLASSES];
    float class_cdf[FX_LIQUID_RADIUS_CLASSES];
    float class_f0[FX_LIQUID_RADIUS_CLASSES];
    float class_d[FX_LIQUID_RADIUS_CLASSES];
    float class_r_pow_alpha[FX_LIQUID_RADIUS_CLASSES];
    fx_liquid_params_t params;
    fx_liquid_res_t res[FX_LIQUID_NUM_RESONATORS];
    fx_liquid_grain_t grains[FX_LIQUID_NUM_GRAINS];
    int16_t *hist;
    uint32_t write_pos;
} fx_liquid_t;

void fx_liquid_init(fx_liquid_t *fx, float sr, uint32_t seed);
/* Initialise an instance on a caller-owned history without touching
 * the engine's s_liquid_hist, and reset only the runtime state on reuse. */
void fx_liquid_init_slot(fx_liquid_t *fx, float sr, uint32_t seed,
                         int16_t *hist);
void fx_liquid_reset_runtime(fx_liquid_t *fx, uint32_t seed);
/* The engine-owned history buffer (never cleared by an insert). */
int16_t *fx_liquid_engine_hist(void);

/* Recompute the radius class tables after changing r_min/r_max/gamma/alpha.
 * Control context only: uses logf/expf/powf.  The audio block path calls
 * this only if the cached values changed, so commit the class tables with
 * the params (fx_sendc_prepare does). */
void fx_liquid_rebuild_classes(fx_liquid_t *fx);
void fx_liquid_set_preset(fx_liquid_t *fx, fx_liquid_preset_t preset, int is_send);
void fx_liquid_process(fx_liquid_t *fx,
                       const float *in_l, const float *in_r,
                       float *out_l, float *out_r,
                       uint32_t frames);
void fx_liquid_process_mono(fx_liquid_t *fx,
                            const float *in, float *out,
                            uint32_t frames);

/* Hot inner loop in .ramfunc (zero bl/vdiv/vsqrt). */
void fx_liquid_resonate_render(fx_liquid_t *restrict fx,
                               const float *restrict ex_buf,
                               const float *restrict in_l,
                               const float *restrict in_r,
                               float *restrict out_l,
                               float *restrict out_r,
                               uint32_t frames,
                               float dry_g,
                               float wet_g);

#if !PLAY
/* Dissolve mode is unreachable on PLAY=1 board builds (ins_liquid.c hardcodes
 * FX_LIQ_MODE_RESONATE).  For fx_liquid_dissolve_render, passing scratch == NULL
 * stages 2 grains at a time directly from fx->hist into a 544-byte SRAM pair buffer. */
void fx_liquid_dissolve_render(fx_liquid_t *restrict fx,
                               const int16_t (*restrict scratch)[FX_LIQUID_GRAIN_SCRATCH],
                               const float *restrict in_l,
                               const float *restrict in_r,
                               float *restrict out_l,
                               float *restrict out_r,
                               uint32_t frames,
                               float dry_g,
                               float wet_g);

uint16_t fx_liquid_dissolve_weight(int stereo);
#endif

/* Helpers exposed for unit tests */
float fx_liquid_f0(float r_m);
float fx_liquid_damping(float r_m);
uint16_t fx_liquid_weight(int stereo);

#ifdef __cplusplus
}
#endif

#endif /* FX_LIQUID_H */
