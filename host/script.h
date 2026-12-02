#ifndef HOST_SCRIPT_H
#define HOST_SCRIPT_H

/* A small text event script for host rendering and tests.
 *
 * Grammar (one command per line, # starts a comment):
 *
 *   rate 44100
 *   duration 2.0
 *   seed 1
 *   pool 128
 *   track 1 engine wavetable
 *   track 1 volume 0.8
 *   track 1 pan 0.0
 *   track 1 poly 8
 *   track 1 param 8 1200
 *   0.000 note_on  1 60 100
 *   0.500 note_off 1 60
 *   1.000 param    1 8 400
 *   1.000 engine   1 fm
 *   1.000 volume   1 0.7
 *   1.000 pan      1 -0.5
 *   1.000 poly     1 4
 *   1.000 lane_on  1 0 60 100   (track, lane, note, velocity: a lane voice)
 *   1.500 glide    1 0 67 400   (slide that voice to note 67 over 400 ms)
 *   2.000 lane_off 1 0
 *   1.000 filter   1 0 35      (FILTER page value: id 0 = CUTOFF, 1 = RESON, 3 = DRIVE)
 *
 * Times are seconds.  Events are applied at 32-frame block boundaries, the
 * same block size the engine uses internally.
 */

#include "engine.h"

#define SCRIPT_MAX_EVENTS 16384

typedef enum {
    SCRIPT_NOTE_ON = 0,
    SCRIPT_NOTE_OFF,
    SCRIPT_PARAM,
    SCRIPT_ENGINE,
    SCRIPT_VOLUME,
    SCRIPT_PAN,
    SCRIPT_POLY,
    SCRIPT_FILTER,
    SCRIPT_LANE_ON,
    SCRIPT_LANE_GLIDE,
    SCRIPT_LANE_OFF
} script_event_type_t;

typedef struct {
    float time;
    uint32_t order;
    uint8_t type;
    uint8_t track;
    uint8_t note;
    uint8_t id;
    float velocity;
    float value;
} script_event_t;

typedef struct {
    engine_config_t cfg;
    float duration;
    int event_count;
    script_event_t events[SCRIPT_MAX_EVENTS];
} script_t;

int script_load(const char *path, script_t *s);
void script_apply_initial(const script_t *s, engine_config_t *cfg);
size_t script_frames(const script_t *s);
size_t script_event_sample(const script_event_t *ev, float sample_rate);

#endif
