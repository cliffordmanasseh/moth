#ifndef RT_METRO_SCHED_H
#define RT_METRO_SCHED_H

/* Metronome scheduling that must be exact and host-testable.
 *
 * Two defects lived in the app's inline arithmetic:
 *   1. a count-in of `bars` bars at `ts_num` beats per bar clicked
 *      bars*ts_num-1 times, because the last beat started the transport
 *      instead of clicking;
 *   2. the downbeat of a fresh PLAY was silent: the click fired only when
 *      the beat number changed and the stopped loop already reported beat 0.
 *
 * This module owns both edges in plain C (no libplay, no allocation, no
 * float).  The caller keeps the millisecond timing and the audio trigger.
 */

#include <stdint.h>

typedef struct {
    uint32_t remaining;      /* clicks still to come after the immediate one */
    uint32_t beats_per_bar;
    uint8_t  active;         /* a count-in is armed */
    uint8_t  pad[3];
} metro_countin_t;

typedef struct {
    uint32_t last_beat;
    uint8_t  was_playing;
    uint8_t  pad[3];
} metro_play_t;

void metro_countin_reset(metro_countin_t *c);
int  metro_countin_active(const metro_countin_t *c);

/* Arm a count-in.  Writes the accent flag for the immediate first click and
 * returns the number of clicks that will sound (bars*ts_num), including the
 * first one. */
uint32_t metro_countin_start(metro_countin_t *c, uint8_t bars, uint8_t ts_num,
                             int *accent);

/* One beat elapsed.  Returns 1 for a click (with *accent), 0 when the
 * transport must start now, -1 when the count-in is idle. */
int metro_countin_tick(metro_countin_t *c, int *accent);

void metro_play_init(metro_play_t *p);

/* One audio block.  Returns 1 when the click must fire, with *accent set on
 * a bar start.  A stopped -> playing edge always clicks the current beat,
 * so a fresh PLAY marks beat 0 (the old code skipped it). */
int metro_play_beat(metro_play_t *p, int enabled, int playing, uint32_t beat,
                    uint32_t beats_per_bar, int *accent);

#endif /* RT_METRO_SCHED_H */
