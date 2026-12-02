#ifndef FX_PARAMS_H
#define FX_PARAMS_H

#include <stdint.h>
#include "model/param.h"

/* Per-track FX parameters.
 *
 * The first four are the send controls.  The ducker is a 14-parameter
 * compressor / ducker: THRESHOLD, RATIO, ATTACK, RELEASE,
 * KNEE, DETECTOR, HOLD, MODE, SC SOURCE, SC TRACK, SC HPF, SC LPF, MAKEUP,
 * DRY/WET.  Four shorthand ids from the legacy TRACK FX page (ON, SRC,
 * DEPTH, REL) are kept ahead of them: they configure the same ducker
 * (ON = enable, SRC = SC TRACK, DEPTH = trigger depth, REL = RELEASE) and
 * are what the existing page writes.
 *
 * The insert exposes FX_PARAM_TRK_INS_P1..P15: a per-type parameter map of
 * up to 15 entries (the 3 x 5 dial board). */
enum {
    FX_PARAM_TRK_SEND_A = 0,
    FX_PARAM_TRK_SEND_B,
    FX_PARAM_TRK_SEND_A_PRE,
    FX_PARAM_TRK_SEND_B_PRE,
    /* Per-track ducker: legacy shorthands, then the 14 board parameters. */
    FX_PARAM_TRK_DUCK_ON,        /* 0/1: enable                                */
    FX_PARAM_TRK_DUCK_SRC,       /* 0..15: SC TRACK                           */
    FX_PARAM_TRK_DUCK_DEPTH,     /* 0..1: trigger depth (DUCK mode)            */
    FX_PARAM_TRK_DUCK_REL,       /* 10..1000 ms: RELEASE                      */
    FX_PARAM_TRK_DUCK_THRESH,    /* -48..0 dB                                  */
    FX_PARAM_TRK_DUCK_RATIO,     /* 1..20 :1                                   */
    FX_PARAM_TRK_DUCK_ATTACK,    /* 1..100 ms                                  */
    FX_PARAM_TRK_DUCK_KNEE,      /* 0..18 dB                                   */
    FX_PARAM_TRK_DUCK_DETECTOR,  /* PEAK / RMS                                 */
    FX_PARAM_TRK_DUCK_HOLD,      /* 0..200 ms                                  */
    FX_PARAM_TRK_DUCK_MODE,      /* COMP / DUCK                                */
    FX_PARAM_TRK_DUCK_SC_SOURCE, /* NONE / TRK / TRIG                          */
    FX_PARAM_TRK_DUCK_SC_TRACK,  /* 0..15                                      */
    FX_PARAM_TRK_DUCK_SC_HPF,    /* 20..2000 Hz                                */
    FX_PARAM_TRK_DUCK_SC_LPF,    /* 500..18000 Hz                              */
    FX_PARAM_TRK_DUCK_MAKEUP,    /* 0..24 dB                                   */
    FX_PARAM_TRK_DUCK_MIX,       /* 0..100 %                                   */
    /* Per-track insert effect */
    FX_PARAM_TRK_INS_TYPE,
    FX_PARAM_TRK_INS_BYPASS,     /* 0/1                                        */
    FX_PARAM_TRK_INS_P1,
    FX_PARAM_TRK_INS_P2,
    FX_PARAM_TRK_INS_P3,
    FX_PARAM_TRK_INS_P4,
    FX_PARAM_TRK_INS_P5,
    FX_PARAM_TRK_INS_P6,
    FX_PARAM_TRK_INS_P7,
    FX_PARAM_TRK_INS_P8,
    FX_PARAM_TRK_INS_P9,
    FX_PARAM_TRK_INS_P10,
    FX_PARAM_TRK_INS_P11,
    FX_PARAM_TRK_INS_P12,
    FX_PARAM_TRK_INS_P13,
    FX_PARAM_TRK_INS_P14,
    FX_PARAM_TRK_INS_P15,
    FX_PARAM_TRK_COUNT
};

#define FX_INS_PARAM_MAX 15

/* Insert types.  The id is what a project stores. */
typedef enum {
    FX_INS_OFF = 0,
    FX_INS_RESO,
    FX_INS_SLAP,
    FX_INS_LIQUID,
    FX_INS_SHATTER,
    FX_INS_CHORUS,
    FX_INS_WAVEFOLD,
    FX_INS_BITCRUSH,
    FX_INS_OVERDRIVE,
    FX_INS_PHASER,
    FX_INS_RINGMOD,
    FX_INS_FREQSHIFT,
    FX_INS_FORMANT,
    FX_INS_MELT,
    FX_INS_DROPOUT,
    FX_INS_RECTIFIER,
    FX_INS_COUNT
} fx_ins_type_t;

#define FX_INS_HEAVY_MAX 2

/* The ten tiny-RAM states live in one union of <= 96 bytes per track; the
 * chorus keeps a pooled ring buffer and only its LFO in the union. */
#define FX_INS_TINY_BYTES 96
#define FX_INS_PREP_MAX   8

/* Pool sizes.  SLAP and RESONATOR buffers live in SDRAM;
 * CHORUS is 4 x 4 KiB of float in SRAM (measured headroom allows it). */
#define FX_INS_SLAP_POOL_SLOTS  4
#define FX_INS_SLAP_BUF_FRAMES  8192u
#define FX_INS_RESO_POOL_SLOTS  8
#define FX_INS_RESO_BUF_FRAMES  1024u
#define FX_INS_CHORUS_POOL_SLOTS 4
#define FX_INS_CHORUS_BUF_FRAMES 1024u

static inline int fx_ins_is_heavy(int type)
{
    return type == FX_INS_LIQUID || type == FX_INS_SHATTER;
}

/* Pooled types: SLAP, RESO, CHORUS. */
static inline int fx_ins_is_pooled(int type)
{
    return type == FX_INS_SLAP || type == FX_INS_RESO ||
           type == FX_INS_CHORUS;
}

enum {
    FX_PARAM_GLOB_REV_PREDELAY = 0,
    FX_PARAM_GLOB_REV_DECAY,
    FX_PARAM_GLOB_REV_DAMP,
    FX_PARAM_GLOB_REV_SIZE,
    FX_PARAM_GLOB_REV_MOD_DEPTH,
    FX_PARAM_GLOB_REV_MOD_RATE,
    FX_PARAM_GLOB_REV_WIDTH,
    FX_PARAM_GLOB_REV_LOWCUT,
    FX_PARAM_GLOB_REV_MIX,

    FX_PARAM_GLOB_DEL_TIME,
    FX_PARAM_GLOB_DEL_SYNC,
    FX_PARAM_GLOB_DEL_FEEDBACK,
    FX_PARAM_GLOB_DEL_HPF,
    FX_PARAM_GLOB_DEL_LPF,
    FX_PARAM_GLOB_DEL_SAT,
    FX_PARAM_GLOB_DEL_WOW,
    FX_PARAM_GLOB_DEL_MIX,
    FX_PARAM_GLOB_DEL_PINGPONG,

    /* Ducker on the reverb return, keyed by the note-ons of one track (W-15). */
    FX_PARAM_GLOB_REV_DUCK_ON,       /* 0/1                                  */
    FX_PARAM_GLOB_REV_DUCK_TRACK,    /* 0..15: the key track                 */
    FX_PARAM_GLOB_REV_DUCK_DEPTH,    /* 0..100 %                             */
    FX_PARAM_GLOB_REV_DUCK_REL,      /* 20..1000 ms                          */

    FX_PARAM_GLOB_COUNT
};

#ifdef SIM_BUILD
#include <stddef.h>
/* Simulator test harness only: the stored global and per-track values. */
const float *fx_sim_glob(size_t *n);
const float *fx_sim_trk(size_t *n);
#endif

/* Look up an FX parameter descriptor by address */
int fx_param_desc(param_addr_t addr, param_desc_t *out);

/* Look up a per-insert-type descriptor for FX_PARAM_TRK_INS_P1..P15
 * (p_idx = 0..14).  Returns 0 on success, -1 if out of range or unpopulated
 * (an unpopulated slot is a dimmed "-" tile on the dial board). */
int fx_ins_param_desc(int ins_type, int p_idx, param_desc_t *out);

/* True when the insert type has a descriptor for slot p_idx. */
int fx_ins_param_mapped(int ins_type, int p_idx);

/* Total number of distinct FX parameter addresses */
int fx_param_count(void);

#endif /* FX_PARAMS_H */
