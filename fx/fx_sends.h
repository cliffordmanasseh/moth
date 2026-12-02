#ifndef FX_SENDS_H
#define FX_SENDS_H

#include <stdint.h>
#include "fx/fx_types.h"

struct fx;

typedef struct {
    float send_a;       /* 0.0 to 1.0, default 0.0 */
    float send_b;       /* 0.0 to 1.0, default 0.0 */
    float send_c;       /* 0.0 to 1.0, default 0.0 (shared send) */
    float pan;          /* -1.0 to 1.0, default 0.0 */
    /* Block-rate MOD overlay: added to the stored base at mix time, so the
     * project/UI value never changes.  Cleared when the pin goes away. */
    float send_a_mod;
    float send_b_mod;
    float pan_mod;
    uint8_t pre_comp_a; /* 0 = post-comp, 1 = pre-comp */
    uint8_t pre_comp_b; /* 0 = post-comp, 1 = pre-comp */
    uint8_t pre_comp_c; /* 0 = post-comp, 1 = pre-comp */
    uint8_t post_fader; /* 0 = sends ignore the track fader, 1 = sends follow it (W-16) */
} fx_track_sends_t;

static inline float fx_sends_eff(float v)
{
    if (!(v == v)) return 0.0f;
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

void fx_sends_default(fx_track_sends_t *s);

/* Accumulate one track's bus into the stereo send buses A and B */
void fx_sends_accumulate(float ga_l, float ga_r,
                         float gb_l, float gb_r,
                         const float *restrict bus,
                         float *restrict send_a_l,
                         float *restrict send_a_r,
                         float *restrict send_b_l,
                         float *restrict send_b_r,
                         uint32_t frames);

/* Fused per-track dry mix + sends: reads the track bus once and writes the
 * dry left/right mix with the engine's exact gain-ramp expressions, while
 * accumulating this track's send A/B gains.  bus_pre is the pre-compressor
 * copy when the track compressor is on (send buses choose pre or post);
 * pass bus when it is off.  Bit-exact with the old separate mix loop plus
 * fx_sends_accumulate_track(). */
void fx_sends_mix_track(struct fx *fx, int track,
                        const float *restrict bus,
                        const float *restrict bus_pre,
                        float *restrict left, float *restrict right,
                        uint32_t frames,
                        float gl, float gr, float dl, float dr);

#endif /* FX_SENDS_H */
