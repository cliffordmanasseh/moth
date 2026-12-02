#ifndef MOD_AUDIO_H
#define MOD_AUDIO_H

/* Block-rate MOD application.
 *
 * The MOD evaluator produces one normalised offset M_d in [-1, +1] per
 * destination per track, once per ENGINE_BLOCK_FRAMES.  This layer applies
 *
 *     v_eff = clamp(v_base + M_d, 0, 1)
 *
 * in normalised parameter space, then maps back to the destination's real
 * units.  The user's base value is never overwritten: engine params keep
 * params/params_target, the mixer strip keeps its stored sends, the insert
 * keeps its prepared base coefficients and the ducker keeps its prepared
 * threshold.  The UI keeps displaying the base; engine_modulated_*() is the
 * optional read-only snapshot.
 *
 * Rules:
 *  - ENGINE enums (ENGINE_PARAM_DISCRETE) are excluded: a normalised offset
 *    cannot be quantised without wobbling between values every block.
 *  - Every destination is slewed with a one-pole at block rate
 *    (MOD_AUDIO_SLEW).  A pin appearing or disappearing therefore glides
 *    instead of stepping, and a cleared pin returns to the base.
 *  - A track with no pins does no work: the evaluator returns 0 and the
 *    engine/fx state stays bit-identical to a build without MOD.
 *
 * Audio-thread only: no allocation, no locks, no I/O.
 */

#include <stdatomic.h>
#include <stdint.h>

#include "engine.h"
#include "fx/fx.h"

#define MOD_AUDIO_TRACKS       ENGINE_MAX_TRACKS
#define MOD_AUDIO_MAX_PINS     16

/* Engine destinations use the engine's own stable param ids (0..36). */
#define MOD_AUDIO_ENGINE_MAX   ENGINE_MAX_PARAMS
#define MOD_AUDIO_VOLUME       MOD_AUDIO_ENGINE_MAX
#define MOD_AUDIO_PAN          (MOD_AUDIO_VOLUME + 1)
#define MOD_AUDIO_SEND_A       (MOD_AUDIO_VOLUME + 2)
#define MOD_AUDIO_SEND_B       (MOD_AUDIO_VOLUME + 3)
#define MOD_AUDIO_INS_MIX      (MOD_AUDIO_VOLUME + 4)
#define MOD_AUDIO_INS_P1       (MOD_AUDIO_VOLUME + 5)
#define MOD_AUDIO_INS_P2       (MOD_AUDIO_VOLUME + 6)
#define MOD_AUDIO_DUCK_THRS    (MOD_AUDIO_VOLUME + 7)
#define MOD_AUDIO_FLT_CUTOFF   (MOD_AUDIO_VOLUME + 8)
#define MOD_AUDIO_FLT_RESO     (MOD_AUDIO_VOLUME + 9)
#define MOD_AUDIO_DEST_COUNT   (MOD_AUDIO_VOLUME + 10)

/* Per-block one-pole: 0.25 of the remaining distance (about 3 ms at 44.1 kHz
 * with 32-frame blocks).  The same coefficient the engine uses for its base
 * parameter smoothing. */
#define MOD_AUDIO_SLEW         0.25f
#define MOD_AUDIO_EPS          1.0e-5f
/* The smooth state is Q15: 16 x 45 x 2 B instead of 2.9 KiB of float.  The
 * slew/first-order maths runs in float once per block; only storage is Q15. */
#define MOD_AUDIO_Q15          32768.0f
#define MOD_AUDIO_QLSB         (1.0f / MOD_AUDIO_Q15)

/* Static cost model: see rt/mod_budget.h. */
#include "rt/mod_budget.h"

/* Returns the number of active (unmuted) pins for `track` and fills `out`
 * with the accumulated, clamped M_d per destination.  It must not allocate
 * or lock.  0 means "no pins" and the apply layer does nothing at all. */
typedef int (*mod_audio_eval_fn)(void *user, int track,
                                 float out[MOD_AUDIO_DEST_COUNT]);

/* Block-prep mode (see mod_audio_prep_*): the evaluator runs in the
 * control context one 128-frame callback (4 blocks) ahead and publishes one
 * frame per block; the audio hook only applies it.  Targets are stored as
 * Q15 (the slew state already is), 1.5 KiB per frame. */
#define MOD_PREP_HORIZON 4u     /* blocks prepared ahead of the audio      */
#define MOD_PREP_SLOTS   4u     /* ring, power of two, >= MOD_PREP_HORIZON */
#define MOD_PREP_CATCHUP 8u     /* missed blocks still evaluated (LFO time) */

typedef struct {
    _Atomic uint32_t published;     /* block + 1 when ready, 0 = writing  */
    uint16_t mask;                  /* tracks the evaluator found pins on */
    uint8_t type[MOD_AUDIO_TRACKS]; /* engine type the pins were read for */
    int16_t q[MOD_AUDIO_TRACKS][MOD_AUDIO_DEST_COUNT];
} mod_prep_frame_t;

typedef struct {
    engine_t *engine;
    fx_t *fx;
    mod_audio_eval_fn eval;
    void *eval_user;

    int16_t slew[MOD_AUDIO_TRACKS][MOD_AUDIO_DEST_COUNT];
    uint8_t had_pins[MOD_AUDIO_TRACKS];
    uint8_t ins_p_was[MOD_AUDIO_TRACKS];
    uint8_t flt_was[MOD_AUDIO_TRACKS];
    uint8_t cached_type[MOD_AUDIO_TRACKS];
    uint8_t cache_valid[MOD_AUDIO_TRACKS];
    uint16_t had_pins_mask;
    float duck_min, duck_max;
    uint32_t blocks;
    /* CPU cap.  `cycles` (a free-running counter, NULL = no cap) bounds the
     * time one block spends in the MOD pass: once more than `cap` counts have
     * passed, the remaining tracks wait and the next block starts with the
     * first track that was not served (`rr`), so every track is reached.  A
     * full 16 x 16 pin matrix costs more than the audio block on the board;
     * without the cap it starves USB and the main loop (BUG_HUNT P7). */
    uint32_t (*cycles)(void);
    uint32_t cap;
    uint8_t rr;
    uint32_t capped;            /* blocks that hit the cap (telemetry) */
    /* Block-prep mode. */
    uint8_t prep_on;
    uint32_t prep_next;         /* next block to evaluate (prep context)  */
    uint32_t prep_hits;         /* audio blocks served by a frame         */
    uint32_t prep_misses;       /* audio blocks with no frame: held       */
    mod_prep_frame_t frame[MOD_PREP_SLOTS];
} mod_audio_t;

/* About 28% of one 32-sample block at 180 MHz / 44.1 kHz (130,560 cycles). */
#define MOD_AUDIO_CAP_CYCLES   36000u

void mod_audio_init(mod_audio_t *m, engine_t *e, fx_t *fx);
void mod_audio_set_eval(mod_audio_t *m, mod_audio_eval_fn fn, void *user);

/* engine_render block hook.  `user` is the mod_audio_t. */
void mod_audio_block(void *user, uint32_t frames);

/* Block-prep mode.  enable: at boot, before audio starts (also turns on
 * mod_defer_events so the MOD run state has one owner, the prep context).
 * run: prep context only; evaluates up to max_blocks blocks, returns 1
 * while blocks up to the horizon remain.  pending: any context.
 * Rules: the audio hook never evaluates in this mode; a block without a
 * published frame keeps the values already applied (counted in
 * prep_misses).  Note-triggered MOD lands 1..MOD_PREP_HORIZON blocks
 * later than in the direct mode (0.7..2.9 ms at 44.1 kHz). */
void mod_audio_prep_enable(mod_audio_t *m, int on);
int  mod_audio_prep_run(mod_audio_t *m, uint32_t max_blocks);
int  mod_audio_prep_pending(const mod_audio_t *m);

/* Clear every overlay and slew state (engine/project switch). */
void mod_audio_reset(mod_audio_t *m);

/* Read-only per-track snapshot for the UI (normalised offsets actually
 * applied this block).  The base value is what the pages edit. */
void mod_audio_snapshot(const mod_audio_t *m, int track,
                        float out[MOD_AUDIO_DEST_COUNT]);

#endif
