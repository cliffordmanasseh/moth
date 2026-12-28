#ifndef FX_INSERT_H
#define FX_INSERT_H

#include <stdint.h>
#include "fx/fx_types.h"
#include "fx/fx_params.h"
#include "fx/fx_liquid.h"

struct fx;

/* ------------------------------------------------------------ tiny states --
 * The ten tiny-RAM insert processors share one union per track of
 * <= 96 bytes.  The chorus is pooled: only its LFO and feedback state live
 * here, the ring buffer is in the CHORUS pool. */
typedef struct { float lp, dc_x1, dc_y1; } fx_ins_wavefold_state_t;
typedef struct { uint32_t rng; float phase, hold, lp; } fx_ins_bitcrush_state_t;
typedef struct { float lc, tone, dc_x1, dc_y1; } fx_ins_overdrive_state_t;
typedef struct {
    float y[6];        /* y_m[n-1] per stage                         */
    float u1;          /* u_1[n-1]                                   */
    float fb;          /* y_N[n-1]                                   */
    float ph;          /* LFO phase 0..1                             */
    float a;           /* allpass coefficient for the current block  */
} fx_ins_phaser_state_t;
typedef struct { float env, ph, tone; } fx_ins_ring_state_t;
typedef struct {
    float wI1[4], wI2[4];   /* I branch 2nd-order allpass w[n-1], w[n-2] */
    float wQ1[4], wQ2[4];   /* Q branch                                  */
    float x1, x2;           /* shared input history                      */
    float q_delay;          /* Q branch 1-sample delay                   */
    float osc_c, osc_s;     /* quadrature local oscillator               */
    float fb;               /* feedback sample                           */
} fx_ins_shift_state_t;
typedef struct {
    float ic1[3], ic2[3], env;
    float last_vowel, last_shift, last_k;
    float a1[3], a2[3], g2[3], gn_base[3];
} fx_ins_formant_state_t;
typedef struct { float y, hp, dc_x1, dc_y1; } fx_ins_melt_state_t;
typedef struct {
    uint32_t rng;
    uint32_t countdown;
    float gain, lp, hp;
    uint8_t dropping;
} fx_ins_drop_state_t;
typedef struct {
    float gate, env, tone, dc_x1, dc_y1;
    float q;            /* sub-octave flip-flop */
    uint8_t armed;      /* 1 after negative crossing, toggles q on positive */
} fx_ins_rect_state_t;
typedef struct { float osc_c, osc_s, lp; } fx_ins_chorus_state_t;
typedef struct { float lp, hp, lp2; } fx_ins_pool_state_t;

typedef union InsertTinyState {
    fx_ins_wavefold_state_t    wavefold;
    fx_ins_bitcrush_state_t   bitcrush;
    fx_ins_overdrive_state_t   overdrive;
    fx_ins_phaser_state_t  phaser;
    fx_ins_ring_state_t    ringmod;
    fx_ins_shift_state_t   freqshift;
    fx_ins_formant_state_t formant;
    fx_ins_melt_state_t    melt;
    fx_ins_drop_state_t    dropout;
    fx_ins_rect_state_t    rectifier;
    fx_ins_chorus_state_t  chorus;
    fx_ins_pool_state_t    pool;   /* pooled SLAP / RESONATOR filters */
    uint8_t _size[FX_INS_TINY_BYTES];
} InsertTinyState;

/* --------------------------------------------------------- per-track slot --
 * `p` holds the prepared coefficients (control context); `tiny` holds the
 * per-sample state (audio context). */
typedef struct {
    uint8_t type;          /* fx_ins_type_t                            */
    int8_t pool_slot;      /* -1 if none/unallocated                    */
    uint8_t bypass;        /* 1 = pass the bus through                  */
    uint8_t flags;         /* reserved                                  */
    float mix;             /* 0..1                                      */
    float p[FX_INS_PREP_MAX];
    uint32_t idx;          /* write index / hold counter / LFO          */
    uint32_t period;       /* delay samples or hold period              */
    uint32_t rng;          /* seeded per-track xorshift                 */
    /* Block-rate MOD overlay (INSERT D/W): added at process time.  The raw
     * base UI values and the P1/P2 modulation scratch live in fx_insert_mod.c,
     * outside this per-track state, so the 160-byte contract holds. */
    float mix_mod;
    InsertTinyState tiny;
} fx_track_insert_t;

/* Sink status: 0 ok, -1 pool full (the track keeps its previous state),
 * -2 bad argument.  Matches the fx_track_control_set() contract. */
enum {
    FX_INS_OK = 0,
    FX_INS_POOL_FULL = -1,
    FX_INS_BAD_ARG = -2
};

void fx_insert_init_all(struct fx *fx);
void fx_insert_control_init(void);
/* Control context.  Clamps/validates, releases the old pool slot, allocates
 * the new one (atomically: on POOL_FULL nothing changes) and publishes the
 * prepared shadow.  `p` is FX_INS_PARAM_MAX UI values. */
int fx_insert_control_prepare_track(int track, int type, const float *p,
                                    int n, int bypass);
void fx_insert_audio_sync(struct fx *fx);

void fx_insert_process_track(fx_track_insert_t *ins, float *restrict bus,
                             uint32_t frames);

/* Block-rate MOD overlay, audio thread only.  begin/value/commit once per
 * ENGINE block for a track whose insert has P1/P2 pins; clear when the last
 * pin leaves so the prepared base returns.  No allocation, no locks. */
void fx_insert_mod_begin(struct fx *fx, int track);
void fx_insert_mod_value(struct fx *fx, int track, int idx, float ui_value);
void fx_insert_mod_commit(struct fx *fx, int track);
void fx_insert_mod_clear(struct fx *fx, int track);
void fx_insert_mod_mix(struct fx *fx, int track, float mix_offset);
/* Base (unmodulated) UI value of one insert slot, audio-owned snapshot. */
float fx_insert_base_ui(const struct fx *fx, int track, int idx);
uint16_t fx_insert_weight(const fx_track_insert_t *ins);

/* Pool usage for the CAROUSEL_2 header (CHORUS included).  Returns 1 when
 * the type is pool-limited and writes *used / *cap when non-NULL. */
int fx_insert_pool_info(int type, int *used, int *cap);

/* Memory cost report: the union (per track) and each pool in bytes. */
size_t fx_insert_state_bytes(void);
size_t fx_insert_pool_bytes(void);

/* Test hooks: pure reference functions used by tests/fx/test_fx_inserts.c */
float fx_insert_tanh_ref(float x);
float fx_ins_sinefold_ref(float x);
int   fx_ins_fold_count(float g, float bias, int stages, float x);
float fx_ins_overdrive_curve_ref(int curve, float u);
float fx_ins_ring_carrier_ref(int shape, float phase);
float fx_ins_rect_ref(int mode, float x, float bias);
float fx_ins_allpass_coef_ref(float fc);
void  fx_ins_formant_ref(float vowel, float shift, float *f1, float *f2,
                         float *f3, float *g1, float *g2, float *g3);
int16_t *fx_insert_test_liquid_hist(int slot);
/* Audio-side Liquid state for the shadow-sync regression test. */
const fx_liquid_t *fx_insert_test_liquid(int slot);

#endif /* FX_INSERT_H */
