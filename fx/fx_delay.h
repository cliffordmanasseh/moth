#ifndef FX_DELAY_H
#define FX_DELAY_H

#include <stdint.h>
#include "fx/fx_types.h"
#include "fx/fx_math.h"

#define FX_DELAY_MAX_FRAMES 88200 /* 2.0 s at 44.1 kHz */

typedef enum {
    FX_DELAY_SYNC_FREE = 0,
    FX_DELAY_SYNC_1_32,
    FX_DELAY_SYNC_1_16T,
    FX_DELAY_SYNC_1_16,
    FX_DELAY_SYNC_1_16D,
    FX_DELAY_SYNC_1_8T,
    FX_DELAY_SYNC_1_8,
    FX_DELAY_SYNC_1_8D,
    FX_DELAY_SYNC_1_4T,
    FX_DELAY_SYNC_1_4,
    FX_DELAY_SYNC_1_4D,
    FX_DELAY_SYNC_1_2T,
    FX_DELAY_SYNC_1_2,
    FX_DELAY_SYNC_1_2D,
    FX_DELAY_SYNC_1_1,
    FX_DELAY_SYNC_COUNT
} fx_delay_sync_t;

typedef struct {
    float time_ms;        /* 1.0 to 2000.0 ms (free mode), default 375.0 */
    uint8_t sync_div;     /* fx_delay_sync_t */
    float bpm;            /* rt/tempo.h range, default 120.0 */
    float feedback;       /* 0.0 to 1.1 (0% to 110%), default 0.4 */
    float hpf_hz;         /* 20.0 to 2000.0 Hz, default 100.0 */
    float lpf_hz;         /* 500.0 to 20000.0 Hz, default 8000.0 */
    float sat_drive;      /* 0.0 to 1.0 (saturation amount), default 0.2 */
    float wow_depth;      /* 0.0 to 1.0 (pitch wow), default 0.1 */
    float mix;            /* 0.0 to 1.0, default 0.3 */
    uint8_t pingpong;     /* 1 = ping-pong (cross-feed), 0 = mono delay */
} fx_delay_params_t;

/* Large ping-pong lines are allocated separately (SDRAM on the board).
 * L and R are interleaved as one 32-bit word per frame (low half = L,
 * high half = R): one SDRAM transaction per frame instead of two. */
typedef struct {
    uint32_t buf[FX_DELAY_MAX_FRAMES];
} fx_delay_lines_t;

typedef struct {
    uint8_t enabled;
    fx_delay_lines_t *lines;
    uint32_t wr_pos;

    /* Feedback filters */
    fx_onepole_t fb_hp_l, fb_hp_r;
    fx_onepole_t fb_lp_l, fb_lp_r;

    /* Wow LFO: quadrature phasor, renormalised once per block */
    float lfo_c;
    float lfo_s;
    float lfo_cos;
    float lfo_sin;
    float wow_amplitude;

    /* Prepared parameters */
    float delay_samples;  /* Nominal delay length */
    float feedback;
    float hpf_alpha;
    float lpf_alpha;
    float sat_drive;
    float mix;
    uint8_t pingpong;
    float prev_l;         /* Half-rate upsample history */
    float prev_r;
} fx_delay_t;

void fx_delay_params_default(fx_delay_params_t *p);
void fx_delay_init(fx_delay_t *st);
void fx_delay_attach(fx_delay_t *st, fx_delay_lines_t *lines);
void fx_delay_prepare(fx_delay_t *st, const fx_delay_params_t *p);

void fx_delay_copy_prepared(fx_delay_t *dst, const fx_delay_t *src);
void fx_delay_process(fx_delay_t *st,
                      const float *restrict in_l, const float *restrict in_r,
                      float *restrict out_l, float *restrict out_r,
                      uint32_t frames);

/* Helper to compute exact delay samples for a tempo sync division */
float fx_delay_calc_sync_samples(fx_delay_sync_t div, float bpm);

#endif /* FX_DELAY_H */
