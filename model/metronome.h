#ifndef MODEL_METRONOME_H
#define MODEL_METRONOME_H

/* Click voice mixed after the master FX.
 *
 * A short table-sine burst (accent = higher and louder) is triggered on the
 * beat.  The transport/count-in code calls metro_trigger(); the audio
 * callback calls metro_render() after fx_master_process() and before the
 * final clip.  Level is 0..1 (the project stores 0..100).
 *
 * Plain C, no allocation, no libm double.
 */

#include <stdint.h>

typedef struct {
    float sr;
    float phase;
    float inc;
    float env;
    float env_step;
    float level;
    uint8_t active;
    uint8_t pad[3];
} metro_t;

void metro_init(metro_t *m, float sample_rate);
void metro_set_level(metro_t *m, float level01);
void metro_trigger(metro_t *m, int accent);
void metro_render(metro_t *m, float *left, float *right, uint32_t frames);

#endif /* MODEL_METRONOME_H */
