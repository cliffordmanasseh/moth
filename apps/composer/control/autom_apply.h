#ifndef COMPOSER_AUTOM_APPLY_H
#define COMPOSER_AUTOM_APPLY_H

/* Automation playback: turn one lane destination (kind, addr) and a
 * normalised 0..1 value into the parameter write the UI would do.
 *
 * Header-only so the board's audio-context adapter (main.c, .ramfunc)
 * inlines it and makes no new flash call, and so the host tests can drive
 * the exact same code.  Writes that must not run in the audio context
 * (master reverb/delay, the track compressor) are left in the ctx's
 * value/dirty arrays for the control context; MIDI out is returned to the
 * caller. */

#include <stdint.h>

#include "engine/engine.h"
#include "engine/dsp_filter.h"
#include "fx/fx.h"
#include "fx/fx_params.h"
#include "model/project.h"
#include "rt/fastmath.h"
#include "seq/out.h"

/* Track compressor destinations: TRACK_FX addr 0/1 (the old COMP THR /
 * COMP RAT ids, kept so saved lanes keep their meaning). */
#define AUTOM_TRK_COMP_THRESH  0u
#define AUTOM_TRK_COMP_RATIO   1u
/* TRACK_FX addr 2 was the old "FILT CUT" destination; it now means the
 * track filter cutoff (16 + DSP_FILTER_CUTOFF). */
#define AUTOM_TRK_FILT_CUT_OLD 2u
#define AUTOM_TRK_FILTER_BASE  16u

typedef struct {
    engine_t *eng;
    fx_t *fx;
    volatile float *fxa_val;        /* [32] master FX, control context     */
    volatile uint32_t *fxa_dirty;
    volatile float (*fxt_val)[2];   /* [FX_MAX_TRACKS][2] compressor        */
    volatile uint32_t *fxt_dirty;   /* bit 2*track + (0 thresh, 1 ratio)    */
    seq_out_state_t *out;           /* step-lane voices (LANE PITCH); may be NULL */
} autom_apply_ctx_t;

enum {
    AUTOM_APPLY_NONE = 0,
    AUTOM_APPLY_MIDI_CC,            /* *out_cc = 0..127 for CC number addr  */
    AUTOM_APPLY_CONTROL             /* a control-context value is pending   */
};

/* The track-filter id a TRACK_FX address drives, or -1. */
static inline int autom_trk_filter_id(uint16_t addr)
{
    if (addr == AUTOM_TRK_FILT_CUT_OLD) return DSP_FILTER_CUTOFF;
    if (addr >= AUTOM_TRK_FILTER_BASE &&
        addr < AUTOM_TRK_FILTER_BASE + DSP_FILTER_PARAMS)
        return (int)(addr - AUTOM_TRK_FILTER_BASE);
    return -1;
}

static inline int autom_apply_core(const autom_apply_ctx_t *cx, int track,
                                   int kind, uint16_t addr, float value,
                                   int *out_cc)
{
    engine_t *e = cx->eng;

    if (track < 0 || track >= ENGINE_MAX_TRACKS) return AUTOM_APPLY_NONE;
    if (!(value >= 0.0f)) value = 0.0f;     /* also catches NaN */
    if (value > 1.0f) value = 1.0f;
    switch (kind) {
    case PROJ_DEST_ENGINE: {
        const engine_vtable_t *vt = e->tracks[track].vt;
        const engine_param_info_t *pi;
        float v;

        if (!vt || addr >= vt->param_count ||
            engine_param_is_internal(&vt->param_info[addr]))
            break;
        pi = &vt->param_info[addr];
        v = pi->min + (pi->max - pi->min) * value;
        if (pi->kind == ENGINE_PARAM_DISCRETE)
            v = (float)(int)(v + 0.5f);
        engine_param(e, track, (int)addr, v);
        break;
    }
    case PROJ_DEST_LEVEL:
        engine_set_volume(e, track, value);
        break;
    case PROJ_DEST_PAN:
        engine_set_pan(e, track, value * 2.0f - 1.0f);
        break;
    case PROJ_DEST_SEND_A:
        cx->fx->trk_sends[track].send_a = value;
        break;
    case PROJ_DEST_SEND_B:
        cx->fx->trk_sends[track].send_b = value;
        break;
    case PROJ_DEST_MIDI_CC:
        if (addr > 127u) break;
        if (out_cc) *out_cc = (int)(value * 127.0f + 0.5f);
        return AUTOM_APPLY_MIDI_CC;
    case PROJ_DEST_MASTER_FX: {
        float v;

        if (addr >= 32u) break;
        switch ((int)addr) {
        case FX_PARAM_GLOB_REV_DECAY:   /* EXP curve, as on the FX page */
            v = 0.1f * fast_exp2f(value * 7.643856f);   /* 0.1 .. 20 s */
            break;
        case FX_PARAM_GLOB_REV_SIZE:     v = 50.0f + 100.0f * value; break;
        case FX_PARAM_GLOB_DEL_FEEDBACK: v = 110.0f * value;         break;
        default:                         v = 100.0f * value;         break;
        }
        cx->fxa_val[addr] = v;
        *cx->fxa_dirty |= 1u << addr;
        return AUTOM_APPLY_CONTROL;
    }
    case PROJ_DEST_TRACK_FX: {
        int fid = autom_trk_filter_id(addr);

        if (fid >= 0) {
            float lo = (fid == DSP_FILTER_PITCH) ? -24.0f
                     : (fid == DSP_FILTER_DECAY ? -100.0f : 0.0f);
            float hi = (fid == DSP_FILTER_PITCH) ? 36.0f
                     : (fid == DSP_FILTER_ROUTE ? 2.0f : 100.0f);
            float v = lo + (hi - lo) * value;

            if (fid == DSP_FILTER_ROUTE) v = (float)(int)(v + 0.5f);
            engine_filter_param(e, track, fid, v);
        } else if (addr == AUTOM_TRK_COMP_THRESH ||
                   addr == AUTOM_TRK_COMP_RATIO) {
            int w = (int)addr;

            if (track >= FX_MAX_TRACKS) break;
            /* THRESH -48..0 dB, RATIO 1..20 :1 (fx_params.h). */
            cx->fxt_val[track][w] = w == 0 ? -48.0f + 48.0f * value
                                           : 1.0f + 19.0f * value;
            *cx->fxt_dirty |= 1u << (2 * track + w);
            return AUTOM_APPLY_CONTROL;
        }
        break;
    }
    case PROJ_DEST_LANE_PITCH: {
        /* 0..1 -> -24..+24 semitones, smooth (no snap): 0.5 = no change. */
        float c = (value - 0.5f) * (2.0f * 100.0f * (float)PROJ_LANE_PITCH_ST);
        int32_t ci = (int32_t)(c >= 0.0f ? c + 0.5f : c - 0.5f);

        if (addr > 7u || !cx->out) break;
        seq_out_lane_bend(cx->out, e, track, (int)addr, (int16_t)ci);
        break;
    }
    default:
        break;
    }
    return AUTOM_APPLY_NONE;
}

#endif
