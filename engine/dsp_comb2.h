#ifndef ENGINE_DSP_COMB2_H
#define ENGINE_DSP_COMB2_H

/* FILTER page stage 2: a per-TRACK feedback delay-line resonator.
 *
 * Clean-room design from the filter-section design
 * and public literature (Karplus-Strong / Moorer comb resonators with a
 * one-pole loop damper, a Schroeder allpass for dispersion, and a
 * feed-forward delay modulation).
 *
 * One line per track, never per voice: the spec's GATE, DECAY and HI CUT
 * are properties of the line, shared by every note the track plays.  The
 * buffer lives in SDRAM (32 KiB per track, 512 KiB for all sixteen), so the
 * SRAM voice budget is untouched.  Everything else is float, and the inner
 * loop is a block-rate coefficient prep plus a per-sample loop that the
 * board build places in .ramfunc.
 *
 * Stability guards: the feedback magnitude is clamped to 0.98, the GATE
 * damper only ever reduces it, the allpass poles stay inside 0.98 and the
 * line write is hard-bounded at +/-16 (a final guard, far above any musical
 * level).  Denormals are flushed at every feedback store.
 */

#include <stdint.h>
#include "dsp.h"

/* 8192 samples = 186 ms at 44.1 kHz, i.e. a lowest comb pitch of about
 * 5.4 Hz.  Sixteen lines are 512 KiB of the 32 MiB SDRAM. */
#define DSP_COMB2_LINE 8192u

typedef struct {
    float *line;
    uint32_t size;
    uint32_t mask;
    uint32_t w;
    float sr;
    float inv_size;
    float delay;        /* fractional loop length in samples          */
    float fb;           /* signed feedback, |fb| <= 0.98              */
    float damp;         /* one-pole loop low-pass coefficient 0..1    */
    float ap_a;         /* first-order allpass coefficient            */
    float ap_mix;       /* 0 = bypass, 1 = both allpass sections      */
    float pm_depth;     /* delay modulation depth in samples          */
    float mix;          /* 0 = dry, 1 = wet                           */
    float lp;           /* damper state                               */
    float ap1x, ap1y;   /* allpass section 1 state                    */
    float ap2x, ap2y;   /* allpass section 2 state                    */
    uint8_t active;     /* 0 = the engine skips the whole loop        */
    uint8_t prepared;
    uint8_t dirty;      /* written since the last clear: an engine switch skips the 32 KiB clear when not */
    uint16_t pad;
} dsp_comb2_t;

/* Bind one SDRAM line.  len must be a power of two. */
void dsp_comb2_init(dsp_comb2_t *c, float *line, uint32_t len, float sr);
void dsp_comb2_reset(dsp_comb2_t *c);

/* Prepared clean line (block-prep pipeline).  A reset of a written line is
 * a 32 KiB SDRAM clear, about 600,000 cycles on the board (W-09).  With the
 * spare enabled, one extra DSP_COMB2_LINE line circulates: a reset swaps the
 * prepared clean spare into the comb in O(1) and hands the written line back
 * to be cleared by the control context in bounded chunks.  If no clean spare
 * is ready (miss), the reset clears inline exactly as before.
 *
 * Exactly one spare is in circulation: it is either ready (clean), waiting
 * (dirty) or being cleared by the service.  The claim is an atomic exchange,
 * so resets from several contexts are safe; only one context may call the
 * service.
 *
 * enable: once at boot, before audio starts (clears the spare inline).
 * service: control context; clears up to max_floats samples, returns 1
 *          while work remains, 0 when idle.
 * pending: any context; 1 while a dirty spare waits for the service. */
void dsp_comb2_spare_enable(void);
int  dsp_comb2_spare_service(uint32_t max_floats);
int  dsp_comb2_spare_pending(void);
int  dsp_comb2_spare_ready(void);

typedef struct {
    uint32_t hits;      /* resets served by the prepared spare        */
    uint32_t misses;    /* resets of a written line that cleared inline */
} dsp_comb2_spare_stats_t;

void dsp_comb2_spare_stats(dsp_comb2_spare_stats_t *out);
/* Tests only: forget the spare (back to the inline clear). */
void dsp_comb2_spare_disable(void);

/* Block-rate coefficient preparation (one copy in .ramfunc; called once per
 * track block by the FILTER stage). */
void dsp_comb2_prepare(dsp_comb2_t *c, float delay, float fb, float damp,
                       float ap_a, float ap_mix, float pm_depth, float mix);

/* Process one block in place.  The caller has already checked `active`; a
 * zero MIX is a true bypass and the engine skips the call entirely. */
void dsp_comb2_process(dsp_comb2_t *c, float *restrict buf, uint32_t frames);

#endif /* ENGINE_DSP_COMB2_H */
