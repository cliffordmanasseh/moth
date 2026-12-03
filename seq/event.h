#ifndef SEQ_EVENT_H
#define SEQ_EVENT_H

/* The event the sequencer hands to the engine (and later to MIDI).
 *
 * The layout is the one fixed by the sequencer design: sample_offset exists so
 * sub-block timing can be added without changing the format.  The engine
 * applies events at 32-frame block boundaries today.
 *
 * A lane note's pitch shape and sample slot travel as event fields, so the
 * audio context never reads seq_t.
 */

#include <stdint.h>

#define SEQ_EVF_ON      0x01u
#define SEQ_EVF_OFF     0x02u
#define SEQ_EVF_ACCENT  0x04u
#define SEQ_EVF_SLIDE   0x08u
#define SEQ_EVF_TIE     0x10u
#define SEQ_EVF_RATCHET 0x20u
#define SEQ_EVF_ALL_OFF 0x40u  /* one event closes every note on a track */
#define SEQ_EVF_LEARNED 0x80u

typedef struct {
    uint8_t track;
    uint8_t note;
    uint8_t velocity;
    uint8_t sample_offset;      /* 0..31 within the 32-frame block       */
    int16_t cents;              /* per-note pitch offset, 0 = plain note  */
    uint16_t length_ticks;
    uint8_t flags;
    /* Step-sequencer lane as lane + 1 (1..8); 0 marks a non-lane event, so
     * a default-initialised event is never mistaken for lane 0. */
    uint8_t lane;
    /* Lane pitch shape and sample slot.  A non-lane event leaves them 0. */
    uint16_t lane_glide_ms;     /* 0..1000 ms, 0 = no slide              */
    uint8_t lane_vibrato;       /* 0..100 %, 0 = off                     */
    uint8_t lane_sample;        /* 1..64 = rack slot 0..63, 0 = track default */
    /* A glide link from another lane: the MIDI note the slide starts from,
     * 0 = slide from this lane's own previous note. */
    uint8_t lane_glide_from;
    uint8_t lane_pad;
} seq_event_t;

/* The sequencer's event sink (defined here so the step-sequencer core does
 * not have to include all of seq.h). */
typedef void (*seq_emit_fn)(void *user, const seq_event_t *ev);

#endif
