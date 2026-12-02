#ifndef MODEL_PLAY_H
#define MODEL_PLAY_H

/* Per-track pattern launch and follow (the STEP/PATTERNS side).
 *
 * This module is **launch-only**.  It never schedules notes: the
 * sequencer's pattern generator plays the notes of the project patterns.
 * `play_advance(pl, seq_tick)` is called from the control context with the
 * sequencer's 96-PPQN tick; it updates `proj_project_t.track[].active` (and
 * at the launch quantum, so the next
 * `seq_pattern_sync_all()` makes the sequencer adopt the new pattern.
 *
 * All state is fixed-size; no allocation.
 */

#include <stdint.h>

#include "model/project.h"

typedef struct {
    uint8_t active;             /* pattern index */
    uint8_t queued;             /* 0xFF = none */
    uint8_t follow_count;
    uint32_t last_cycle;        /* pattern cycle seen by follow */
} play_track_t;

typedef struct {
    proj_project_t *p;
    uint32_t tick;              /* last sequencer tick seen */
    uint32_t last_tick;
    uint32_t rng;
    uint8_t running;
    uint8_t started;
    uint8_t pad;
    play_track_t track[PROJ_TRACKS];
} play_t;

void play_init(play_t *pl, proj_project_t *p);
void play_set_project(play_t *pl, proj_project_t *p);
void play_set_running(play_t *pl, int running);

/* Queue a pattern for a track; it switches on the project's launch quantum
 * (beat / bar / pattern end).  -1 cancels a queued switch. */
int play_queue_pattern(play_t *pl, int track, int pattern);

/* Switch a track immediately (Shift+pad "launch now"), bypassing the launch
 * quantum.  Updates the project's active pattern so the sequencer adopts it
 * on the next pattern sync. */
int play_launch_now(play_t *pl, int track, int pattern);

/* Advance the launch state to the sequencer tick.  Call from the control
 * context after the sequencer pump; O(tracks) and no allocation. */
void play_advance(play_t *pl, uint32_t tick);

#endif /* MODEL_PLAY_H */
