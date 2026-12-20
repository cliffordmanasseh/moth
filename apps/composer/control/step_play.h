#ifndef COMPOSER_STEP_PLAY_H
#define COMPOSER_STEP_PLAY_H

/* STEP/GEN lane playback: the control-context bridge from the project's
 * 8-lane pattern (proj_pattern_t.lanes) to the audio event FIFO.
 *
 * The STEP page and the GEN board both write the lane grid.  This module
 * owns one seq_stepseq_t per track (the core in seq/stepseq.h, which
 * implements the step-sequencer semantics) and advances it in the control
 * context from the sequencer clock's 96 PPQN tick.  Events are pushed into the lookahead FIFO with the block
 * being produced, so the audio callback still drains one ordered stream and
 * never reads sequencer state.
 *
 * Ownership rules:
 *   - only the control context calls these functions;
 *   - a track whose active pattern has at least one ON lane cell is played
 *     by its lanes; an empty grid is silent.
 *   - no malloc, no I/O, no floating point in the per-block path.
 */

#include <stdint.h>

#include "model/project.h"
#include "seq/lookahead.h"
#include "seq/stepseq.h"

#define STEP_PLAY_TRACKS PROJ_TRACKS

typedef struct {
    seq_stepseq_t ss[STEP_PLAY_TRACKS];
    const seq_lane_pattern_t *pat[STEP_PLAY_TRACKS];
    uint32_t seed[STEP_PLAY_TRACKS];
    uint32_t last_tick[STEP_PLAY_TRACKS];
    uint16_t scale_mask[STEP_PLAY_TRACKS];
    uint8_t bound[STEP_PLAY_TRACKS];
    uint8_t running[STEP_PLAY_TRACKS];
    uint8_t has_lane[STEP_PLAY_TRACKS];
    uint8_t check[STEP_PLAY_TRACKS];
    uint8_t transport;
    uint8_t armed;         /* transport START seen; run() may emit */
    uint32_t rescan;
    uint32_t emit_block;
    seq_la_t *emit_la;
} step_play_t;

/* The application's single instance, in cold SDRAM (.project_bss). */
step_play_t *step_play_global(void);

void step_play_init(step_play_t *sp);

/* Transport START: bind every track and start the lane clock at the
 * sequencer's current tick (`la->seq.tick`).  Call before `seq_la_reset()`
 * so the initial lookahead pre-roll advances from that tick with step 0
 * already scheduled. */
void step_play_start(step_play_t *sp, seq_la_t *la, proj_project_t *proj,
                     uint32_t block);

/* Transport STOP: release every lane voice at `block`. */
void step_play_stop(step_play_t *sp, seq_la_t *la, uint32_t block);

/* Per-produced-block entry point.  The app wraps it in a
 * seq_la_set_tick_hook callback so it can pass proj_get(); tests call it
 * directly.  `tick` is the 96 PPQN tick at the start of `block`. */
void step_play_run(step_play_t *sp, seq_la_t *la, proj_project_t *proj,
                   uint32_t block, uint32_t tick);

/* A lane edit happened on `track`: rescan its grid on the next block. */
void step_play_touch(step_play_t *sp, int track);

/* Scan `track`'s active grid now (control context).  Returns 1 when at
 * least one lane cell is ON and updates the cached flag. */
int step_play_scan_track(step_play_t *sp, const proj_project_t *proj,
                         int track);

/* 1 when the track's active pattern has at least one ON lane cell: the
 * lanes play the track.  Read by the debug telemetry block. */
int step_play_has_lane(const step_play_t *sp, int track);

/* Current step index (0..steps-1) of `track`'s lane sequencer while playing,
 * reflecting PLAYHEAD mode (FWD/REV/PP/RND/DRK/JMP) and ZOOM.  Returns -1
 * when `track` is stopped or has no active lane playback. */
int step_play_track_step(const step_play_t *sp, int track);

#endif /* COMPOSER_STEP_PLAY_H */
