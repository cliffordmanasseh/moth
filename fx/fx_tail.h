#ifndef FX_TAIL_H
#define FX_TAIL_H

/* Master tail handling for the dual-song deck handoff
 * (the session model's Tail Mode).
 *
 * Tail Mode RING does nothing: the master reverb/delay buffers keep their
 * feedback and decay naturally into the incoming song.
 *
 * Tail Mode CUT needs a clickless result:
 *   - the wet returns (reverb + delay) get a linear 5 ms fade to zero,
 *   - while they are muted, the large lines and the reverb tank are zeroed
 *     in bounded chunks (one chunk per audio block) so no single block pays
 *     for ~470 KB of clearing,
 *   - when the flush completes the state (write positions, filter memory,
 *     LFO phase, tank indices) is reset and the returns unmute: with every
 *     buffer zeroed the unmute is silent.
 *
 * The control context only sets a request flag (lock-free); the audio
 * thread starts and advances the cut at block boundaries.  The audio path
 * does no allocation, no I/O and no locks.
 */

#include <stdatomic.h>
#include <stdint.h>

#define FX_TAIL_CUT_MS     5u       /* the spec's fade length             */
#define FX_TAIL_FLUSH_BYTES 16384u  /* bytes cleared per block (~470 KB / 16 KB = 30 blocks) */

/* Private to fx_t; kept here so tests can see the state. */
typedef struct {
    _Atomic uint32_t req_frames;    /* control -> audio: start a cut        */
    uint32_t fade_len;              /* frames of the fade                   */
    uint32_t fade_pos;
    uint32_t flush_pos;             /* bytes cleared so far                 */
    uint32_t flush_total;           /* bytes to clear                       */
    uint8_t active;                 /* fade or flush in progress            */
    uint8_t flushing;
} fx_tail_t;

struct fx;

void fx_tail_init(fx_tail_t *t);

/* Control context: ask the audio thread for a CUT over `frames` (the spec
 * uses 5 ms = 220 frames at 44.1 kHz). */
void fx_tail_request(fx_tail_t *t, uint32_t frames);

/* Audio block, start: consume a pending request and mute the two send buses
 * while a cut is running, so the flushed lines cannot be re-fed. */
void fx_tail_gate(struct fx *fx);

/* Audio block, mix stage: apply the return fade and flush one chunk.  Called
 * from fx_master_process before the returns are mixed. */
void fx_tail_block(struct fx *fx, uint32_t frames);

/* The current return gain, 1.0 when no cut is running. */
float fx_tail_gain(const fx_tail_t *t);
int fx_tail_active(const fx_tail_t *t);
int fx_tail_flushing(const fx_tail_t *t);

#endif /* FX_TAIL_H */
