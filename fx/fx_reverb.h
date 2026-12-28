#ifndef FX_REVERB_H
#define FX_REVERB_H

#include <stdint.h>
#include "fx/fx_types.h"
#include "fx/fx_math.h"

#define FX_REVERB_PREDELAY_MAX  4410    /* 200 ms at 22.05 kHz */
#define FX_REVERB_DIFF1_LEN      105
#define FX_REVERB_DIFF2_LEN       79
#define FX_REVERB_DIFF3_LEN      281
#define FX_REVERB_DIFF4_LEN      205

/* 4-line Hadamard FDN, mutually prime lengths at 22.05 kHz.  Total 8,384
 * half-float samples (16.8 KB) instead of the Dattorro tank's 16,700
 * (33.4 KB).  The lines share one flat uint16_t array so the tank loop keeps
 * a single base pointer, as the old mod1..del4 layout did. */
#define FX_REVERB_FDN0_LEN      1487
#define FX_REVERB_FDN1_LEN      1861
#define FX_REVERB_FDN2_LEN      2287
#define FX_REVERB_FDN3_LEN      2749
#define FX_REVERB_FDN_TOTAL     (FX_REVERB_FDN0_LEN + FX_REVERB_FDN1_LEN + \
                                 FX_REVERB_FDN2_LEN + FX_REVERB_FDN3_LEN)

#define FX_RV_OFF_L0   0u
#define FX_RV_END_L0   (FX_RV_OFF_L0 + FX_REVERB_FDN0_LEN)
#define FX_RV_OFF_L1   FX_RV_END_L0
#define FX_RV_END_L1   (FX_RV_OFF_L1 + FX_REVERB_FDN1_LEN)
#define FX_RV_OFF_L2   FX_RV_END_L1
#define FX_RV_END_L2   (FX_RV_OFF_L2 + FX_REVERB_FDN2_LEN)
#define FX_RV_OFF_L3   FX_RV_END_L2
#define FX_RV_END_L3   (FX_RV_OFF_L3 + FX_REVERB_FDN3_LEN)

typedef struct {
    float predelay_ms;    /* 0.0 to 200.0 ms, default 20.0 */
    float decay_s;        /* 0.1 to 20.0 s (RT60), default 2.0 */
    float damping_hz;     /* 500.0 to 18000.0 Hz, default 6000.0 */
    float size;           /* 0.5 to 1.5, default 1.0 */
    float mod_depth;      /* 0.0 to 1.0, default 0.3 */
    float mod_rate_hz;    /* 0.1 to 5.0 Hz, default 1.0 */
    float width;          /* 0.0 to 1.0, default 1.0 */
    float lowcut_hz;      /* 20.0 to 500.0 Hz, default 80.0 */
    float mix;            /* 0.0 to 1.0, default 0.3 */
} fx_reverb_params_t;

/* Large delay lines are allocated separately (SDRAM on the board).  The
 * float FDN line is a bench mirror only; the audio path uses the half-float
 * tank below. */
typedef struct {
    float buf_predelay[FX_REVERB_PREDELAY_MAX];
#if !PLAY
    float buf_diff1[FX_REVERB_DIFF1_LEN];
    float buf_diff2[FX_REVERB_DIFF2_LEN];
    float buf_diff3[FX_REVERB_DIFF3_LEN];
    float buf_diff4[FX_REVERB_DIFF4_LEN];

    float buf_line[FX_REVERB_FDN_TOTAL];
#endif
} fx_reverb_lines_t;

/* The tank (diffusers and the 4 FDN lines: 9,054 samples) lives in SRAM on
 * the board as IEEE half floats: uncached SDRAM on this 16-bit bus costs
 * ~20-25 cycles per access, and 18 KB of float does not fit in SRAM.  The
 * Cortex-M4 FPU converts half <-> single in one instruction (VCVTB).  Half
 * precision keeps the error ~66 dB below the signal at any level and cannot
 * clip (max 65504), so the tank does not depend on the master volume that
 * scales the sends.  Only the predelay stays in SDRAM. */
typedef struct {
    uint16_t diff1[FX_REVERB_DIFF1_LEN];
#if !PLAY
    uint16_t diff2[FX_REVERB_DIFF2_LEN];
#endif
    uint16_t diff3[FX_REVERB_DIFF3_LEN];
#if !PLAY
    uint16_t diff4[FX_REVERB_DIFF4_LEN];
#endif
    uint16_t line[FX_REVERB_FDN_TOTAL];
} fx_reverb_tank_t;

typedef struct {
    uint8_t enabled;
    fx_reverb_lines_t *lines;
    fx_reverb_tank_t *tk;

    /* Buffer indices (idx_line* are stored unbiased 0..LEN-1 and biased into
     * flat offsets during fx_reverb_process). */
    uint16_t idx_predelay;
    uint16_t idx_diff1, idx_diff3;
#if !PLAY
    uint16_t idx_diff2, idx_diff4;
#endif
    uint16_t idx_line0, idx_line1, idx_line2, idx_line3;

    /* Filter states */
    fx_onepole_t lowcut_l;
#if !PLAY
    fx_onepole_t lowcut_r;
#endif
    float damp0, damp1, damp2, damp3;

    /* Modulation state: quadrature phasor, stepped & renormalised per block */
    float lfo_c;
    float lfo_s;
    float lfo_cos;      /* per-half-sample step cos(w) */
    float lfo_sin;      /* per-half-sample step sin(w) */
    float lfo_cos_blk;  /* 16-half-sample block step cos(16*w) */
    float lfo_sin_blk;  /* 16-half-sample block step sin(16*w) */
    float mod_depth_samples;

    /* Prepared parameters */
    uint16_t predelay_samples;
    uint16_t fdn_len[4];  /* Size-scaled active tap length for each FDN line */
    float g_line[4];      /* 0.5 * per-line RT60 gain */
    float damp_alpha;
    float lowcut_alpha;
    float width;
    float mix;

    /* Double-buffered (2 x 16) decimator and interpolator FIR histories so all
     * symmetric halfband tap reads use constant offsets (vldr sX, [r_base, #imm])
     * with zero per-tap (c + k) & 15 modulo arithmetic. */
    float fir_dec_l[32];
#if !PLAY
    float fir_dec_r[16];
#endif
    uint8_t fir_dec_idx;

    float fir_int_l[32];
    float fir_int_r[32];
    uint8_t fir_int_idx;
} fx_reverb_t;

void fx_reverb_params_default(fx_reverb_params_t *p);
void fx_reverb_init(fx_reverb_t *st);
void fx_reverb_attach(fx_reverb_t *st, fx_reverb_lines_t *lines);
void fx_reverb_prepare(fx_reverb_t *st, const fx_reverb_params_t *p);

void fx_reverb_copy_prepared(fx_reverb_t *dst, const fx_reverb_t *src);
void fx_reverb_process(fx_reverb_t *st,
                       const float *restrict in_l, const float *restrict in_r,
                       float *restrict out_l, float *restrict out_r,
                       uint32_t frames);

size_t fx_reverb_memory_bytes(void);

#endif /* FX_REVERB_H */