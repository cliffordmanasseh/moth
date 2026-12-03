#ifndef SEQ_OUT_H
#define SEQ_OUT_H

/* Sequencer → engine adapter: applies the events the lookahead drains to
 * the engine at the block boundary (seq_apply_event). */

#include <stdint.h>

#include "engine.h"
#include "lane.h"
#include "seq.h"

/* Per-lane voice: the step sequencer's lanes are monophonic and keep their
 * voice across a glide/legato step, so the adapter remembers the engine
 * handle (generation << 16 | slot) instead of releasing by note number. */
typedef struct {
    uint32_t handle;
    uint8_t active;
    uint8_t has_last;
    uint8_t last_note;
    uint8_t pending;    /* the note-on is deferred behind a steal fade (BUG_HUNT P5) */
    int16_t last_cents;
    int16_t bend;       /* LANE PITCH automation offset, cents */
} seq_out_lane_t;

/* Audio-owned adapter state: each lane's voice.  No field of seq_t is
 * written by the audio callback. */
typedef struct {
    seq_out_lane_t lane[SEQ_MAX_TRACKS][SEQ_LANE_COUNT];
} seq_out_state_t;

void seq_out_state_init(seq_out_state_t *st);

/* LANE PITCH automation: set lane `lane` (0..7) of `track` to `cents` of
 * extra pitch.  The sounding note bends at once and later notes of the lane
 * start with it.  Audio context only (the state is audio-owned). */
void seq_out_lane_bend(seq_out_state_t *st, engine_t *e, int track, int lane,
                       int16_t cents);
void seq_out_lane_bends_clear(seq_out_state_t *st);

/* Apply one event.  `st` is audio-owned. */
void seq_apply_event_state(engine_t *e, const seq_event_t *ev,
                           seq_out_state_t *st);

void seq_apply_event(seq_t *s, engine_t *e, const seq_event_t *ev);

#endif
