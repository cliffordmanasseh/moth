#ifndef ENGINE_WAVETABLE_TABLE_H
#define ENGINE_WAVETABLE_TABLE_H

/* Generated wavetable frames (tools/gen_wavetables.py -> wavetable_table.c).
 *
 * Twenty tables (eight formula tables, then twelve imported ones), each a
 * small set of single-cycle frames.  Every frame is
 * stored once per band group: a group holds the frame resynthesised from
 * only the harmonics that stay below Nyquist at the top of its octave band
 * (per-frame mip by harmonic truncation), so a high note reads a shorter,
 * duller table and never aliases.  The group length is a power of two and
 * the array carries one wrapped endpoint, so the read is one shift and one
 * linear interpolation, exactly like dsp_mip_read().
 *
 * int16 frames use the shared 1/16384 scale; a frame peaks at 0.98, so a
 * position crossfade never clips.
 */

#include <stdint.h>

#include "osc_table.h"          /* DSP_MIP_BANDS */

#define WT_TABLES     20
#define WT_BAND_GROUPS 7

typedef struct {
    const int16_t *data;        /* 2^shift + 1 samples              */
    uint8_t shift;             /* log2 of the cycle length          */
} wt_band_t;

typedef struct {
    wt_band_t band[WT_BAND_GROUPS];
} wt_frame_t;

typedef struct {
    const wt_frame_t *frame;    /* frames[0 .. count-1]              */
    uint8_t count;
} wt_table_t;

extern const wt_table_t wt_tables[WT_TABLES];
/* dsp_mip_band(hz) index 0..9 -> band group 0..6. */
extern const uint8_t wt_band_group[DSP_MIP_BANDS];

#endif /* ENGINE_WAVETABLE_TABLE_H */
