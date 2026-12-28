#ifndef FX_SHATTER_H
#define FX_SHATTER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FX_SHATTER_MAX_SHARDS   16
#define FX_SHATTER_ECO_SHARDS   8
#define FX_SHATTER_MAX_MODES    3
#define FX_SHATTER_BLOCK        32u
#define FX_SHATTER_HIST_FRAMES  4096u
#define FX_SHATTER_SNAP_SLOTS   4u
#define FX_SHATTER_SNAP_FRAMES  2048u

typedef enum {
    FX_SHATTER_MAT_GLASS = 0,
    FX_SHATTER_MAT_CERAMIC = 1,
    FX_SHATTER_MAT_METAL = 2,
    FX_SHATTER_MAT_WOOD = 3,
    FX_SHATTER_MAT_ROCK = 4,
    FX_SHATTER_MAT_COUNT
} fx_shatter_material_t;

typedef enum {
    FX_SHATTER_SCALE_MINOR_PENT = 0,
    FX_SHATTER_SCALE_MAJOR_PENT = 1,
    FX_SHATTER_SCALE_OCTAVE = 2,
    FX_SHATTER_SCALE_CHORD = 3,
    FX_SHATTER_SCALE_TRACK = 4,
    FX_SHATTER_SCALE_COUNT
} fx_shatter_scale_t;

typedef enum {
    FX_SHATTER_PRESET_GLINT = 0,
    FX_SHATTER_PRESET_SHATTERED_DRUMS = 1,
    FX_SHATTER_PRESET_CRYSTAL_HIT = 2,
    FX_SHATTER_PRESET_WIND_CHIMES = 3,
    FX_SHATTER_PRESET_MARIMBA_SCATTER = 4,
    FX_SHATTER_PRESET_ROCKFALL = 5,
    FX_SHATTER_PRESET_DEBRIS = 6,
    FX_SHATTER_PRESET_COUNT
} fx_shatter_preset_t;

typedef struct {
    fx_shatter_material_t material;
    fx_shatter_scale_t scale;
    uint8_t root_note;      /* MIDI root note (default 60 = C) */
    uint8_t oct_min;        /* Min MIDI octave (default 7 -> C7) */
    uint8_t oct_max;        /* Max MIDI octave (default 9 -> B9) */
    uint8_t eco;            /* 0 = 16 shards, 1 = 8 shards */
    uint8_t freeze;         /* 1 = stop new fractures/bounces */
    uint8_t max_shards;     /* 0 = default (eco?8:16), else explicit cap 1..16 */
    float mix;              /* [0, 1], 0 = bit-exact bypass */
    float shatter;          /* [0, 1], 0 = silent wet, 1 = max shards + 40 ms spread */
    float glint;            /* [0, 1], 0 = input slice, 1 = 0.5 ms click */
    float bounce;           /* [0, 1], 0 = off, >0 -> restitution e in [0.3, 0.85] */
    float scatter;          /* [0, 1], pan width, timing jitter, slight pitch drift */
    float slice_ms;         /* [5, 40] ms, default 12 */
    float length;           /* [0.25, 2.0], ring time multiplier, default 1.0 */
    float threshold;        /* [0.05, 0.95], onset detector sensitivity */
    float rate;             /* [0, 20] Hz, synthetic trigger rate (0 = input only) */
    float rate_jitter;      /* [0, 1], timing jitter on synthetic rate */
} fx_shatter_params_t;

typedef struct {
    float c1;               /* 2 * r * cos(w) */
    float r2;               /* r * r */
    float y1;
    float y2;
    float gain;
    float f_hz;
    float t60;
} fx_shatter_modal_t;

typedef struct {
    uint8_t active;
    uint8_t num_modes;
    uint8_t snap_slot;
    uint8_t is_rock;
    uint16_t delay_samples;     /* initial fracture spread countdown */
    uint16_t exc_pos;           /* current position in slice/click playback */
    uint16_t exc_len;           /* slice length in samples */
    uint16_t slice_offset;      /* offset inside snapshot buffer */
    uint16_t click_len;         /* click duration in samples (<= 0.5 ms) */
    uint8_t ex_silent;          /* 1 = guaranteed zero excitation this block (uses struct pad) */
    uint32_t bounce_timer;      /* samples until next bounce */
    float bounce_dt_ms;         /* current bounce interval in ms */
    float exc_amp;              /* current excitation amplitude */
    float energy;               /* current bounce energy */
    float pan_l;
    float pan_r;
    float base_f0_hz;           /* locked fundamental Hz */
    float f0_hz;                /* current (with optional drift) Hz */
    float ring_scale;           /* per-shard size-linked ring scale */
    fx_shatter_modal_t modes[FX_SHATTER_MAX_MODES];
} fx_shatter_shard_t;

typedef struct {
    float sr;
    float inv_sr;
    float cached_sr;
    float c_fast;
    float c_slow;
    uint32_t lock_samples;
    uint32_t rng;
    float env_fast;
    float env_slow;
    float prev_ratio;
    uint32_t refractory;
    uint32_t rate_timer;
    uint32_t fractures_total;
    uint32_t hist_pos;
    uint8_t snap_next;
    uint16_t snap_len[FX_SHATTER_SNAP_SLOTS];
    int16_t hist[FX_SHATTER_HIST_FRAMES];
    int16_t snap[FX_SHATTER_SNAP_SLOTS][FX_SHATTER_SNAP_FRAMES];
    fx_shatter_params_t params;
    fx_shatter_shard_t shards[FX_SHATTER_MAX_SHARDS];
} fx_shatter_t;

void fx_shatter_init(fx_shatter_t *fx, float sr, uint32_t seed);
void fx_shatter_reset_runtime(fx_shatter_t *fx, uint32_t seed);
void fx_shatter_set_preset(fx_shatter_t *fx, fx_shatter_preset_t preset, int is_send);
/* The preset's parameter set on its own (no instance needed). */
void fx_shatter_preset_params(fx_shatter_params_t *p, fx_shatter_preset_t preset, int is_send);
void fx_shatter_trigger(fx_shatter_t *fx, float energy, uint8_t note_override);
void fx_shatter_process(fx_shatter_t *fx,
                        const float *in_l, const float *in_r,
                        float *out_l, float *out_r,
                        uint32_t frames);

/* Hot inner loops in ENGINE_FLASHFUNC (zero bl/vdiv/vsqrt) */
void fx_shatter_glass_render(fx_shatter_t *restrict fx,
                             const float (*restrict ex_buf)[FX_SHATTER_BLOCK],
                             float *restrict wet_l,
                             float *restrict wet_r,
                             uint32_t frames);

void fx_shatter_modal_render(fx_shatter_t *restrict fx,
                             const float (*restrict ex_buf)[FX_SHATTER_BLOCK],
                             float *restrict wet_l,
                             float *restrict wet_r,
                             uint32_t frames);

/* Exposed for unit tests */
float fx_shatter_snap_hz(fx_shatter_scale_t scale, uint8_t root_note,
                         uint8_t oct_min, uint8_t oct_max, float u_norm);

#ifdef __cplusplus
}
#endif

#endif /* FX_SHATTER_H */
