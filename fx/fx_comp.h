#ifndef FX_COMP_H
#define FX_COMP_H

#include <stdint.h>
#include "fx/fx_types.h"
#include "fx/fx_math.h"

typedef enum {
    FX_COMP_DET_PEAK = 0,
    FX_COMP_DET_RMS  = 1
} fx_comp_detector_t;

typedef enum {
    FX_COMP_SC_NONE    = 0,
    FX_COMP_SC_TRACK   = 1,
    FX_COMP_SC_TRIGGER = 2
} fx_comp_sc_source_t;

/* DUCKER mode: COMP = level compressor, DUCK = note-triggered
 * ducking from the SC track. */
typedef enum {
    FX_COMP_MODE_COMP = 0,
    FX_COMP_MODE_DUCK = 1
} fx_comp_mode_t;

typedef struct {
    uint8_t enabled;      /* 0 = off (default), 1 = on */
    float threshold_db;   /* -60.0 to 0.0 dB, default -12.0 */
    float ratio;          /* 1.0 to 20.0, default 4.0 */
    float knee_db;        /* 0.0 to 20.0 dB, default 6.0 */
    float attack_ms;      /* 0.1 to 200.0 ms, default 10.0 */
    float release_ms;     /* 10.0 to 1000.0 ms, default 100.0 */
    float makeup_db;      /* 0.0 to 24.0 dB, default 0.0 */
    float mix;            /* 0.0 to 1.0, default 1.0 */
    uint8_t detector;     /* fx_comp_detector_t */
    uint8_t sc_source;    /* fx_comp_sc_source_t */
    uint8_t sc_track_idx; /* 0 to 15 */
    uint8_t mode;         /* fx_comp_mode_t */
    float sc_hpf_hz;      /* 20.0 to 2000.0 Hz, default 80.0 */
    float sc_lpf_hz;      /* 500.0 to 18000.0 Hz, default 18000.0 */
    float hold_ms;        /* 0.0 to 200.0 ms, default 0.0 */
    float trigger_depth;  /* 0.0 to 1.0, default 1.0 */
    float trigger_att_ms; /* 0.5 to 50.0 ms, default 5.0 */
    float trigger_dec_ms; /* 10.0 to 500.0 ms, default 80.0 */
} fx_comp_params_t;

typedef struct {
    /* Ballistics state */
    float env_db;           /* Current gain reduction in dB (>= 0.0) */
    float gain_curr;        /* Current interpolated linear gain */

    /* Sidechain filter state */
    fx_onepole_t sc_hpf;

    /* Prepared coefficients for current block */
    float threshold_db;
    /* Block-rate MOD overlay: DUCK THRS.  Added to threshold_db at process
     * time; the prepared base stays intact and the UI keeps showing it. */
    float threshold_mod_db;
    float slope;            /* 1.0 - 1.0 / ratio */
    float knee_db;
    float half_knee;
    float inv_two_knee;
    float alpha_attack;
    float alpha_release;
    float makeup_lin;
    float mix;
    float sc_hpf_alpha;
    float sc_lpf_alpha;
    float sc_lpf;
    int32_t hold_ctr;
    int32_t hold_rem;
    uint8_t detector;
    uint8_t sc_source;
    uint8_t sc_track_idx;
    uint8_t mode;

    /* Trigger sidechain state */
    float trigger_env;
    float trigger_alpha_att;
    float trigger_alpha_dec;
    float trigger_att8;     /* (1 - alpha_att)^8 */
    float trigger_dec8;     /* (1 - alpha_dec)^8 */
    float trigger_depth;
    int32_t trigger_offset; /* Sample offset in current block or -1 */
    uint8_t trigger_state;  /* 0 = idle, 1 = attack, 2 = decay */
    uint8_t enabled;        /* 0 = off, 1 = on */
} fx_track_comp_t;

void fx_comp_params_default(fx_comp_params_t *p);
void fx_track_comp_init(fx_track_comp_t *st);
void fx_track_comp_prepare(fx_track_comp_t *st, const fx_comp_params_t *p);

void fx_track_comp_copy_prepared(fx_track_comp_t *dst, const fx_track_comp_t *src);
void fx_track_comp_trigger(fx_track_comp_t *st, uint32_t offset_in_block);
void fx_track_comp_process(fx_track_comp_t *st, float *restrict bus,
                           const float *sc, uint32_t frames);

/* Per-track note-triggered ducker. */
void fx_track_duck_prepare(fx_track_comp_t *st, uint8_t enabled,
                           uint8_t src_track, float depth, float release_ms);
void fx_track_duck_trigger(fx_track_comp_t *st, uint32_t offset_in_block);
void fx_track_duck_process(fx_track_comp_t *st, float *restrict bus,
                           uint32_t frames);
void fx_track_duck_process_sc(fx_track_comp_t *st, float *restrict bus,
                              const float *sc, uint32_t frames);
uint16_t fx_track_duck_weight(const fx_track_comp_t *st);
/* MOD overlay, audio thread only: dB offset added to the ducker threshold. */
void fx_duck_mod_threshold(fx_track_comp_t *st, float db_offset);

/* Return cycle weight for budget calculation: 0 if disabled, 17/33/40 if enabled */
uint16_t fx_track_comp_weight(const fx_track_comp_t *comp);

/* Direct static characteristic formula for testing */
float fx_comp_static_curve(float x_db, float threshold_db, float ratio, float knee_db);

#endif /* FX_COMP_H */
