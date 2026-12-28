#ifndef ENGINE_SINE_TABLE_H
#define ENGINE_SINE_TABLE_H

#include "ram.h"

#define DSP_SINE_TABLE_SIZE 1024

/* The 4096-entry nearest-index table is rebuilt at init from a quarter wave
 * of DSP_SINE_QUARTER_MAX + 1 points, so only the quarter is in flash. */
#define DSP_SINE_TABLE4096_SIZE 4096
#define DSP_SINE_QUARTER_MAX 1024
#define DSP_SINE_QUARTER_SIZE (DSP_SINE_QUARTER_MAX + 1)
#define DSP_SINE_HALF_TURN_AT 2048

extern const float dsp_sine_table[DSP_SINE_TABLE_SIZE + 1];
extern const float dsp_note_hz[128];

#if !(defined(__arm__) && PLAY)
extern const float dsp_sine_quarter[DSP_SINE_QUARTER_SIZE];

/* Cleared by the startup; dsp_sine_table4096_init() fills it before the
 * first render.  engine_init() calls it, so every user of the engine and
 * every host test sees the same table. */
extern float dsp_sine_table4096[DSP_SINE_TABLE4096_SIZE];
void dsp_sine_table4096_init(void);
#endif

#endif
