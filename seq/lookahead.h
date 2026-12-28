#ifndef SEQ_LOOKAHEAD_H
#define SEQ_LOOKAHEAD_H

/* Control-context sequencer.
 *
 * OWNERSHIP:
 * Only the control context owns and may touch `la->seq`.  Every UI or MIDI
 * change to the sequencer (mute, chaos, dice, edits, clock) goes through the
 * command ring into the control context.  The audio context only drains
 * events via `seq_la_drain()` and updates `la->audio`.
 *
 * The control context runs ahead of the audio callback by SEQ_LA_BLOCKS.
 * It publishes a single-producer/single-consumer event FIFO; the audio
 * callback only pops the events due in the block it is rendering.  If the
 * control context falls behind, the audio never waits: it renders without new
 * events and counts seq_late.
 *
 * EVENT MEMORY:
 * The FIFO stores a compact `seq_la_event_t` (block, epoch and the note
 * fields); `seq_la_drain()` expands it back into a `seq_event_t` for the
 * engine adapter, so the audio callback never reads `seq_t`.
 *
 * SIZING BOUND:
 * 16 tracks x 8-note chord candidates = 128 note-ons per block.
 * Previous note-offs from earlier blocks = 128 note-offs.
 * Worst-case unratcheted events per block = 256.
 * Across the lookahead window (SEQ_LA_BLOCKS = 4 blocks ahead + 1 in flight):
 * 5 x 256 = 1280 events.  Ratchets (up to 4x) increase this further.
 * SEQ_LA_FIFO is 2048 (power of 2 for 1-cycle AND indexing and wrap safety).
 * SEQ_LA_OFF_HEADROOM reserves 256 entries exclusively for note-offs, so a
 * note-off can never be dropped (at most 16 tracks x 8 notes = 128 notes can
 * ever sound concurrently).
 */

#include <stdatomic.h>
#include <stdint.h>

#include "seq.h"

#define SEQ_LA_BLOCKS 4
#define SEQ_LA_FIFO 2048
#define SEQ_LA_OFF_HEADROOM 256
/* First-play ramp: two note-ons per 64-frame block for ~186 ms.  The first
 * callback therefore starts at most four voices instead of every track's
 * downbeat at once; the rest follow within 3-15 ms.  Long enough to cover a
 * transport whose first event lands after the initial control pump. */
#define SEQ_LA_START_RAMP_ONS 2u
#define SEQ_LA_START_RAMP_BLOCKS 128u
#if PLAY
#define SEQ_LA_BLOCK_FRAMES 64
#else
#define SEQ_LA_BLOCK_FRAMES 32
#endif

/* Per-block ring (tick_at_block): power of 2 covering one in flight plus
 * SEQ_LA_BLOCKS, so LA_RING_IDX folds to a single-cycle AND and stays
 * wrap-safe at 2^32. */
#define SEQ_LA_SNAPSHOTS 8

_Static_assert(SEQ_LA_FIFO >= (SEQ_LA_BLOCKS + 1) * 256,
               "Lookahead FIFO size must cover worst-case chords across window");
_Static_assert((SEQ_LA_FIFO & (SEQ_LA_FIFO - 1)) == 0,
               "Lookahead FIFO size must be a power of 2");
_Static_assert(SEQ_LA_SNAPSHOTS >= (SEQ_LA_BLOCKS + 1),
               "Snapshot ring must cover lookahead window plus block in flight");
_Static_assert((SEQ_LA_SNAPSHOTS & (SEQ_LA_SNAPSHOTS - 1)) == 0,
               "Snapshot ring size must be a power of 2");
_Static_assert(SEQ_LA_OFF_HEADROOM >= SEQ_MAX_TRACKS * SEQ_MAX_CANDIDATES,
               "Headroom must guarantee note-offs are never dropped");

/* Compact FIFO entry. */
typedef struct {
    uint32_t block;
    uint32_t epoch;
    uint16_t length_ticks;
    int16_t cents;
    uint16_t sample_offset;
    uint16_t lane_glide_ms;     /* lane slide time, ms                  */
    uint8_t track;
    uint8_t note;
    uint8_t velocity;
    uint8_t flags;
    uint8_t lane;               /* step-sequencer lane + 1, 0 = legacy */
    uint8_t lane_sample;        /* 1..64 = rack slot 0..63, 0 = track default */
    uint8_t lane_glide_from;    /* glide link source note, 0 = none       */
} seq_la_event_t;

typedef struct seq_la_s {
    seq_t seq;
    /* Tick at the start of the block the control context produced.  The
     * audio side uses it for automation; one slot per block in flight. */
    uint32_t tick_at_block[SEQ_LA_SNAPSHOTS];
    seq_la_event_t fifo[SEQ_LA_FIFO];
    _Atomic uint32_t head;
    _Atomic uint32_t tail;
    _Atomic uint32_t produced;      /* blocks the control context has run */
    _Atomic uint32_t audio;         /* block the audio side is rendering  */
    _Atomic uint32_t dropped;       /* FIFO overflow                      */
    _Atomic uint32_t epoch;         /* bumped by seq_la_reset()           */
    uint32_t late;                  /* audio-owned underrun count         */
    uint32_t dropped_notes[SEQ_MAX_TRACKS][4]; /* 128 bits per track       */
    /* Startup note ramp (audio-owned): after a transport start, at most
     * `ramp_ons` note-ons enter the engine per block for `ramp_blocks`
     * blocks.  The rest stay in the FIFO and drain on later blocks, so the
     * first rendered callback does not allocate the whole arrangement's
     * voices in one block.  Event order is preserved: once the budget is
     * spent, the remaining events of the block (including note-offs) wait
     * for the next block instead of overtaking a deferred note-on. */
    volatile uint16_t ramp_ons;
    volatile uint16_t ramp_blocks;
    volatile uint16_t ramp_used;
    volatile uint8_t ramp_on;
    volatile uint8_t ramp_deferred;
    volatile uint8_t ramp_has_from;
    uint8_t ramp_pad;
    volatile uint32_t ramp_from;    /* absolute tail of the deferred run */
    /* Control-context hook run once per produced block, before the clock
     * advances.  The step-sequencer lane player uses it to advance its own
     * clock and push lane events with the same block numbers, so the audio
     * callback sees one ordered stream. */
    void (*tick_hook)(void *user, struct seq_la_s *la, uint32_t block,
                      uint32_t tick);
    void *tick_user;
} seq_la_t;

int seq_la_init(seq_la_t *la, const seq_config_t *cfg);
void seq_la_audio_block(seq_la_t *la, uint32_t block);

/* Install the per-block control hook (NULL removes it).  Control context. */
typedef void (*seq_la_tick_fn)(void *user, seq_la_t *la, uint32_t block,
                               uint32_t tick);
void seq_la_set_tick_hook(seq_la_t *la, seq_la_tick_fn fn, void *user);

/* Push one externally produced event at `block` (the step-sequencer lane
 * player).  Control context only; uses the FIFO's drop accounting. */
int seq_la_push_event(seq_la_t *la, uint32_t block, const seq_event_t *ev);

/* Block the audio side is rendering now. */
uint32_t seq_la_audio_block_now(const seq_la_t *la);

/* Control context.  Runs until produced > audio + ahead; returns the number
 * of blocks it ran, so the caller can measure the burst.  seq_la_pump_max()
 * bounds a catch-up burst so a backlog cannot hold the control context for
 * hundreds of milliseconds. */
int seq_la_pump(seq_la_t *la, uint32_t ahead);
int seq_la_pump_max(seq_la_t *la, uint32_t ahead, int max_blocks);

/* Audio context.  Pops every event due at `block`; returns the count.  A
 * short FIFO increments *late (when non-NULL) and is never waited on.  The
 * array form copies into `out`; the callback form expands one event at a
 * time, so the audio callback does not need a 64-event stack array and is
 * not capped at 64 events per block. */
typedef void (*seq_la_drain_fn)(void *user, const seq_event_t *ev);

int seq_la_drain(seq_la_t *la, uint32_t block, seq_event_t *out, int max,
                 uint32_t *late);
int seq_la_drain_cb(seq_la_t *la, uint32_t block, seq_la_drain_fn fn,
                    void *user, int max, uint32_t *late);

/* Discards queued events, sends note-offs for notes already sounding,
 * sets produced = block and re-pumps.  Called on START, STOP, SPP.
 * Runs ONLY in the control (producer) context. */
int seq_la_reset(seq_la_t *la, uint32_t block);

/* Arm the startup note ramp: at most `ons_per_block` note-ons are delivered
 * per block for `blocks` blocks; the rest stay queued in order.  A reset or
 * another arm replaces it.  Called by the control context on transport
 * start, before seq_la_reset(); the fields it sets are read in the audio
 * context. */
void seq_la_start_ramp(seq_la_t *la, uint32_t ons_per_block, uint32_t blocks);
/* Disarm it (STOP, LOCATE, a clip handoff). */
void seq_la_cancel_ramp(seq_la_t *la);

uint32_t seq_la_produced(const seq_la_t *la);

/* 96-PPQN tick at the start of `block` (0 when the producer is behind). */
uint32_t seq_la_block_tick(const seq_la_t *la, uint32_t block);
uint32_t seq_la_dropped(const seq_la_t *la);

#endif
