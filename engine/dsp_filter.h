#ifndef ENGINE_DSP_FILTER_H
#define ENGINE_DSP_FILTER_H

/* FILTER page: one per-TRACK stage after the engine's source output.
 *
 *    input -> DRIVE -> SVF (stage 1) -> COMB (stage 2) -> track bus
 *
 * ROUTE picks the order:
 *   SER  SVF -> COMB
 *   REV  COMB -> SVF
 *   PAR  SVF in parallel with the COMB's wet output (summed; the comb's
 *        dry path is not added twice)
 *
 * Both stages are per track, as the spec's ranges and the ROUTE control
 * require; the voice budget is untouched because this runs after the voice
 * mix.  The comb line is the only large allocation and lives in SDRAM.
 *
 * Values are the displayed page values (the exact ranges in the mock-up),
 * so the project file stores what the user sees:
 *   cutoff 0..100 (20 * 1000^(v/100) Hz), res 0..100 %, morph 0..100,
 *   drive 0..100 %, svf_key 0..100 %, pitch -24..+36 st,
 *   decay -100..+100 (bipolar feedback), hicut 0..100 (200 * 100^(v/100)),
 *   gate 0..100 %, comb_mix 0..100 %, ap_tune 0..100 (100 * 200^(v/100)),
 *   ap_res 0..100 %, comb_key 0..100 %, pm 0..100 %, route 0..2.
 */

#include <stdint.h>
#include "dsp.h"
#include "dsp_comb2.h"

#define DSP_FILTER_PARAMS 15

enum {
    DSP_FILTER_CUTOFF = 0,
    DSP_FILTER_RESON,
    DSP_FILTER_MORPH,
    DSP_FILTER_DRIVE,
    DSP_FILTER_SVF_KEY,
    DSP_FILTER_PITCH,
    DSP_FILTER_DECAY,
    DSP_FILTER_HICUT,
    DSP_FILTER_GATE,
    DSP_FILTER_COMB_MIX,
    DSP_FILTER_AP_TUNE,
    DSP_FILTER_AP_RES,
    DSP_FILTER_COMB_KEY,
    DSP_FILTER_PM,
    DSP_FILTER_ROUTE
};

enum {
    DSP_FILTER_ROUTE_SER = 0,
    DSP_FILTER_ROUTE_REV = 1,
    DSP_FILTER_ROUTE_PAR = 2
};

typedef struct {
    float p[DSP_FILTER_PARAMS];
    int note;               /* last note-on on the track, C4 = 60      */
    uint8_t key_down;       /* 1 while at least one key is held        */
    uint8_t bypass;         /* neutral settings: input passes untouched*/
    uint8_t route;
    uint8_t prepared;
    float sr;

    dsp_svf_t svf;
    dsp_svf_coeff_t sc;
    float morph;
    float drive;            /* blend 0..1                              */
    float drive_k;
    float drive_norm;

    dsp_comb2_t comb;
    float comb_mix;
    float comb_delay;
    float comb_fb;
    float comb_damp;
    float comb_ap_a;
    float comb_ap_mix;
    float comb_pm;
} dsp_filter_t;

/* Neutral defaults: a true bypass, so existing sounds and golden renders do
 * not change until the user turns a FILTER knob. */
void dsp_filter_defaults(float p[DSP_FILTER_PARAMS]);
void dsp_filter_clamp(float p[DSP_FILTER_PARAMS]);

/* slot is the track index 0..15; each owns one SDRAM line. */
void dsp_filter_init(dsp_filter_t *f, int slot, float sr);
void dsp_filter_reset(dsp_filter_t *f);

void dsp_filter_set_params(dsp_filter_t *f, const float p[DSP_FILTER_PARAMS]);
void dsp_filter_set_note(dsp_filter_t *f, int note);
void dsp_filter_set_gate(dsp_filter_t *f, int key_down);

/* Per-sample loop; may be called for every used track every block. */
void dsp_filter_process(dsp_filter_t *f, float *restrict buf, uint32_t frames);

#endif /* ENGINE_DSP_FILTER_H */
