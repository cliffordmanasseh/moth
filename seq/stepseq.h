#ifndef SEQ_STEPSEQ_H
#define SEQ_STEPSEQ_H

/* Step-sequencer core: lanes, the 11-mode playhead and the step actions.
 *
 * The lane data is the pattern block in seq/lane.h.  This module is the
 * runtime: one shared playhead over the pattern's N steps (1..16), 8
 * independent monophonic voice lanes, and the per-step actions.  It emits
 * ordinary seq_event_t note-ons/offs through seq_emit_fn, so it can feed the
 * existing lookahead/engine adapter unchanged:
 *
 *   - ev->lane carries the lane index + 1 (1..8).
 *   - ev->cents, lane_glide_ms (0..1000 ms) and lane_sample carry the
 *     step's pitch offset, glide and sample slot.
 *   - SEQ_EVF_SLIDE / SEQ_EVF_TIE on a note-on ask the adapter to retarget
 *     the lane's active voice instead of allocating a new one; the engine's
 *     per-voice cents ramp slews the pitch over the glide time.
 *
 * All randomness comes from the pattern seed through seq/rng.h's
 * counter-based draws, in a fixed order, so the same seed and pattern give
 * the same playback on the PC and on the board.  No malloc, no I/O.
 *
 * The caller (the control context) owns the object and calls advance() from
 * its tick loop.  Audio-path safe: only integer maths, no logs.
 */

#include <stdint.h>

#include "event.h"
#include "lane.h"
#include "types.h"

#define SEQ_STEPSEQ_MAX_EVENTS 32
extern volatile uint32_t g_stepseq_ev_dropped;

/* Event kinds in the pending scheduler. */
#define SEQ_LANE_EV_ON  0
#define SEQ_LANE_EV_OFF 1

/* seq_lane_ev_t.burst */
#define SEQ_LANE_BURST_CONT 0x80u
#define SEQ_LANE_BURST_LEFT 0x0Fu

typedef struct {
    uint32_t due;           /* absolute 96 PPQN tick                      */
    uint8_t kind;           /* SEQ_LANE_EV_ON / OFF                       */
    uint8_t lane;
    uint8_t note;
    uint8_t velocity;
    int16_t cents;
    uint16_t length;        /* note length in ticks                       */
    uint8_t flags;          /* SEQ_EVF_SLIDE / TIE / RATCHET on an on     */
    uint8_t glide;          /* 10 ms units                                */
    uint8_t burst;          /* bit 7: a ratchet repeat (not a step's own
                             * attack); bits 0-3: repeats still to fire  */
    uint8_t burst_step;     /* the step the burst belongs to              */
    uint16_t burst_gap;     /* ticks between repeats                      */
    int16_t burst_pitch;    /* cents added per repeat                     */
    int16_t burst_slope;    /* velocity change per repeat                 */
    uint8_t sample;         /* 1..64 = rack slot 0..63, 0 = track default */
    uint8_t glide_from;     /* glide link source note, 0 = own lane       */
} seq_lane_ev_t;
_Static_assert(sizeof(seq_lane_ev_t) == 24, "lane event stays 24 bytes");
_Static_assert(SEQ_LANE_MAX_STEPS <= 256, "burst_step is a uint8_t");
_Static_assert(8 - 1 <= SEQ_LANE_BURST_LEFT, "7 repeats left fit the burst byte");

typedef struct {
    float sample_rate;
    uint16_t scale_mask;    /* R-NOTE scale, 12-bit; 0 = C major          */
    uint8_t track;
    uint8_t pad;
    uint32_t seed;          /* 0 = use the pattern's seed                 */
} seq_stepseq_cfg_t;

typedef struct {
    const seq_lane_pattern_t *pat;  /* bound pattern (NULL = silent)      */
    uint32_t seed;
    uint32_t rng_key;
    uint32_t draw;          /* monotonic RNG slot                          */
    uint32_t tick;          /* next tick to process                        */
    uint32_t window_end;    /* end tick of the current step                 */
    uint32_t step_ticks;    /* one step, from the zoom                      */
    uint32_t bpm_milli;     /* current tempo in mBPM (for beat-synced glide) */
    uint32_t steps_fired;   /* debug/UI: steps entered since start          */
    uint32_t dropped;       /* pending-queue overflow                       */
    uint16_t scale_mask;
    uint8_t track;
    uint8_t running;
    uint16_t n;             /* N, 1..SEQ_LANE_MAX_STEPS                    */
    uint16_t zoom;
    uint16_t mode;
    uint8_t cur;            /* step in the current window                   */
    uint8_t next;           /* step of the next window (already drawn)      */
    uint8_t have_next;
    uint8_t drunk;
    uint8_t first;          /* DRUNK plays its start position first         */
    uint16_t pos;           /* cursor into seq[] for modes FWD..2F-1B       */
    uint8_t seq[2 * SEQ_LANE_MAX_STEPS]; /* the mode's order for this N    */
    uint16_t seq_len;
    uint8_t jump;           /* JUMP target for the next draw, 0xFF = none   */
    uint8_t bag[SEQ_LANE_MAX_STEPS];
    uint16_t bag_n;
    uint8_t sound;          /* bit i: lane i has a note sounding            */
    int8_t sound_note[SEQ_LANE_COUNT];
    uint8_t played[SEQ_LANE_COUNT]; /* note each lane last played (after
                                       OCT/R-NOTE), 0 = none: glide links */
    uint8_t nev;
    seq_lane_ev_t ev[SEQ_STEPSEQ_MAX_EVENTS];
} seq_stepseq_t;

/* Defaults: C major for R-NOTE, 120 BPM is irrelevant (the caller advances
 * ticks), seed from the pattern. */
void seq_stepseq_cfg_defaults(seq_stepseq_cfg_t *cfg);

/* Bind a pattern.  Re-reads N, the zoom, the playhead mode and the seed;
 * does not start the clock.  A NULL pattern leaves the object silent. */
void seq_stepseq_bind(seq_stepseq_t *ss, const seq_lane_pattern_t *pat,
                      const seq_stepseq_cfg_t *cfg);

/* Start at an absolute 96 PPQN tick (0 = pattern start).  Every sounding
 * lane is released first, then the playhead is reset. */
void seq_stepseq_start(seq_stepseq_t *ss, uint32_t tick,
                       seq_emit_fn emit, void *user);
void seq_stepseq_stop(seq_stepseq_t *ss, seq_emit_fn emit, void *user);

/* Advance the clock by `ticks` and emit every due event through `emit`
 * (NULL is allowed for a silent run).  `ticks` is the control context's
 * elapsed 96 PPQN ticks since the last call; any value is accepted, and a
 * long jump processes the intermediate steps in order. */
void seq_stepseq_advance(seq_stepseq_t *ss, uint32_t ticks, seq_emit_fn emit,
                         void *user);

/* Update the tempo (in milli-BPM, e.g. 120000 = 120.0 BPM) for beat-synced
 * per-step glide conversion. */
void seq_stepseq_set_bpm_milli(seq_stepseq_t *ss, uint32_t bpm_milli);

/* The playhead step the UI draws now, 0..N-1. */
int seq_stepseq_step(const seq_stepseq_t *ss);

/* The current window's length in ticks (one step at the bound zoom). */
uint32_t seq_stepseq_step_ticks(const seq_stepseq_t *ss);

/* The exact order of one cycle for the deterministic modes (FWD, REV, PING,
 * PING+, ODD/EVN, IN-OUT, OUT-IN, 2F-1B).  Returns the number of entries or
 * -1 for DRUNK/SHUF/RAND.  `out` must hold at least 4*SEQ_LANE_STEPS bytes.
 * Used by the tests and by the PLAYHEAD overlay's graph. */
int seq_ph_order(int mode, int n, uint8_t *out, int cap);

#endif /* SEQ_STEPSEQ_H */
