#ifndef SEQ_H
#define SEQ_H

/* Sequencer clock: the 96 PPQN transport.  The step lanes (seq/stepseq.h,
 * driven through the lookahead's tick hook) produce every note; this core
 * keeps time, tempo, transport, mutes and the scale, feeds the MOD matrix
 * its bar events and queues the control events (track all-notes-off).
 *
 * All storage is inside seq_t (no malloc).  seq_process_block() runs once
 * per audio block in the control context's lookahead.
 */

#include <stdint.h>

#include "event.h"
#include "mod/mod.h"
#include "rng.h"
#include "types.h"

#if PLAY
#define SEQ_BLOCK_FRAMES 64
#else
#define SEQ_BLOCK_FRAMES 32
#endif

typedef struct {
    float sample_rate;
    float bpm;
    uint32_t seed;
    int track_count;
    seq_scale_t scale;
} seq_config_t;

typedef struct {
    seq_track_cfg_t cfg;
} seq_track_t;

typedef struct {
    float sample_rate;
    uint32_t bpm_milli;
    uint64_t tick_num;          /* ticks per frame = tick_num / tick_den    */
    uint64_t tick_den;
    uint64_t frac;
    uint64_t frame;
    uint32_t tick;
    uint32_t mod_bar;           /* last bar sent to the MOD source events */
    uint32_t seed;
    int ntracks;
    int running;
    seq_scale_t scale;
    seq_track_t track[SEQ_MAX_TRACKS];
    seq_event_t ctrl[16];
    uint16_t ctrl_count;
    uint32_t dropped;
} seq_t;

/* ---------------------------------------------------------------- setup --- */
void seq_config_defaults(seq_config_t *cfg);
int seq_init(seq_t *s, const seq_config_t *cfg);
void seq_start(seq_t *s);
void seq_stop(seq_t *s);
void seq_panic(seq_t *s);

/* ---------------------------------------------------------------- clock --- */
void seq_set_tempo(seq_t *s, float bpm);

/* Silent fast-forward to an absolute 96 PPQN tick.  START locates to 0,
 * SPP to sixteenths*24, CONTINUE keeps the position. */
void seq_locate(seq_t *s, uint32_t tick);

/* Advance the clock by one block and emit the queued control events. */
void seq_process_block(seq_t *s, uint32_t frames, seq_emit_fn emit,
                       void *user);

/* --------------------------------------------------------------- tracks --- */
void seq_set_mute(seq_t *s, int track, int mute);
/* Queue an all-notes-off control event for the track. */
void seq_track_notes_off(seq_t *s, int track);

#endif
