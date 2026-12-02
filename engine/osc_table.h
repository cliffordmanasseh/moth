#ifndef OSC_TABLE_H
#define OSC_TABLE_H

#include <stdint.h>

#include "ram.h"

/* Octave-band convention shared by the wavetable engine: band i covers
 * (32 * 2^(i-1), 32 * 2^i] Hz, and each band group stores only the
 * harmonics that stay below Nyquist at the top of its band. */

#define DSP_MIP_BANDS 10

/* int16 frames are scaled by 1/16384; a frame peaks at 0.98, so a position
 * crossfade never clips. */
#define DSP_MIP_SCALE (1.0f / 16384.0f)

/* First octave whose top note is at or above hz.  Inline: this runs from
 * the per-block prepare paths in SRAM and must not become a flash veneer. */
ENGINE_INLINE int dsp_mip_band(float hz)
{
    /* Band i covers (32 * 2^(i-1), 32 * 2^i]: read it from the float's
     * exponent instead of scanning a table (same result for every hz > 0). */
    union { float f; uint32_t u; } b = { hz };
    int e, band;

    if (!(hz > 32.0f)) return 0;
    e = (int)((b.u >> 23) & 0xFFu) - 127;         /* floor(log2(hz)) */
    band = e - 4 - ((b.u & 0x7FFFFFu) == 0u ? 1 : 0);
    if (band > DSP_MIP_BANDS - 1) band = DSP_MIP_BANDS - 1;
    return band;
}

#endif /* OSC_TABLE_H */
