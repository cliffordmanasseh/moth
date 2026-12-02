#ifndef MODEL_AUTOM_H
#define MODEL_AUTOM_H

/* Automation lanes backend.  Lane definitions and events live in
 * proj_pattern_t (model/project.h); this module evaluates one pattern's lanes
 * at a 96-PPQN tick with an O(1) cursor per lane (one step per audio block),
 * records touch-latched knob moves and generates lane shapes.
 *
 * The caller (main.c / the UI) supplies an emit callback that turns a lane
 * destination into the actual parameter write.  Cost is one cursor step plus
 * one emit per active lane per block; no allocation.
 */

#include <stdint.h>
#include <stddef.h>

#include "model/project.h"

#define AUTOM_TRACKS PROJ_TRACKS
#define AUTOM_LANES  PROJ_LANES

typedef void (*autom_emit_fn)(void *user, int track, int kind, uint16_t addr,
                              float value);

typedef struct {
    const proj_pattern_t *pat;      /* pattern the cursors belong to */
    uint16_t idx[AUTOM_LANES];      /* per-lane event cursor (SRAM) */
    uint16_t mask_seen;             /* lanes whose cursor was initialised */
    uint32_t last_tick;             /* loop-wrap detector (one per track) */
} autom_track_state_t;

typedef struct {
    autom_track_state_t track[AUTOM_TRACKS];
} autom_state_t;

void autom_reset(autom_state_t *a);

/* Evaluate one track's pattern at `tick` (0..pattern length) and emit the
 * lanes whose value changed.  Returns the number of emitted lanes. */
int autom_eval_track(autom_state_t *a, int track, proj_pattern_t *pat,
                     uint32_t tick, autom_emit_fn emit, void *user);

/* Evaluate all tracks of a project using each track's active pattern. */
int autom_eval_project(autom_state_t *a, proj_project_t *p,
                       uint32_t tick, autom_emit_fn emit, void *user);

/* ---------------------------------------------------- SRAM event window ---
 * The audio callback evaluates automation once per 32-frame block from a
 * small SRAM window instead of walking the SDRAM lane data.  The window keeps
 * the current and next event of up to AUTOM_WIN_LANES active lanes per track;
 * it refills only when the active pattern changes or an automation edit bumps
 * proj_autom_rev.  Lanes beyond the window are not evaluated on the audio
 * path (they remain available through autom_eval_project for the UI/host).
 */
#define AUTOM_WIN_LANES 4

typedef struct {
    int16_t cur_val;            /* Q15 0..32767 */
    int16_t next_val;
    int16_t sent;               /* last emitted value */
    uint16_t addr;
    uint16_t cur_tick;
    uint16_t next_tick;         /* 0xFFFF = no next event */
    uint8_t lane;               /* index in proj_pattern_t.lane[] */
    uint8_t kind;               /* proj_dest_kind_t */
    uint8_t pad0;
    uint8_t idx;                /* next event to read */
    uint8_t sent_valid;
    uint8_t pad;
} autom_win_lane_t;

typedef struct {
    const proj_pattern_t *pat;
    uint32_t rev;
    uint32_t last_tick;
    uint32_t pat_length;
    uint16_t lane_mask;         /* bit i = window slot i used */
    uint8_t count;
    uint8_t all_sent;
} autom_win_track_t;

typedef struct {
    const proj_project_t *proj;
    uint32_t rev_seen;
    uint16_t active_mask;
    uint16_t pad;
    autom_win_track_t track[AUTOM_TRACKS];
    autom_win_lane_t lane[AUTOM_TRACKS][AUTOM_WIN_LANES];
} autom_win_t;

void autom_win_reset(autom_win_t *w);

/* Evaluate the window at the sequencer tick.  Returns the number of emitted
 * lanes.  Call once per 32-frame block from the audio context (engine and FX
 * are audio-owned). */
int autom_win_eval(autom_win_t *w, proj_project_t *p, uint32_t tick,
                   autom_emit_fn emit, void *user);

/* ---- live bypass ----------------------------------------------------------
 * Twisting a parameter that a lane of the track's active pattern automates
 * (while not recording) bypasses that destination on the track: the player
 * stops sending it, so the twisted value stays.  Keyed by destination
 * (kind, addr), not by lane slot, so the bypass cannot leak onto a different
 * lane that happens to use the same slot in another pattern.  Runtime only,
 * not saved; a project load, a cue swap, a new project or the AUTOM page's
 * BYPASS cell re-engages it. */
/* Set/clear one destination's bypass; returns 1 when it changed (the audio
 * window refills, so a re-engaged lane sends its value at once), 0 when it
 * was already in that state, and -1 when the track's 16-entry table is
 * full.  Control context only: the table is read from the audio callback
 * and has one writer. */
int autom_bypass_set(int track, int kind, uint16_t addr, int on);
int autom_bypassed(int track, int kind, uint16_t addr);
void autom_bypass_clear_all(void);

/* Touch-latch recording: remove events in (window_start, tick] (wrapping at
 * the loop if window_start > tick; just `tick` when they are equal) and add
 * (tick, value).  window_start is the pass's previous touch, which stays.  The lane must
 * exist.  The caller snaps `tick` to the lane's RES grid. */
int autom_touch(proj_lane_t *lane, uint32_t tick, float value,
                uint32_t window_start);

typedef enum {
    AUTOM_SHAPE_SINE = 0,
    AUTOM_SHAPE_TRI,
    AUTOM_SHAPE_RAMP,
    AUTOM_SHAPE_SQUARE,
    AUTOM_SHAPE_RANDOM,
    AUTOM_SHAPE_SMOOTH,
} autom_shape_t;

/* Fill a lane (clears it first) with `repeats` shapes over length ticks,
 * values in [lo, hi], at up to AUTOM_GEN_POINTS points.  Deterministic for a
 * given seed.  Returns the number of events. */
#define AUTOM_GEN_POINTS 33
int autom_generate(proj_lane_t *lane, uint32_t length, int repeats,
                   float lo, float hi, int shape, uint32_t seed);

#endif /* MODEL_AUTOM_H */
