#ifndef ENGINE_SAMPLE_NAMES_H
#define ENGINE_SAMPLE_NAMES_H

/* Canonical vocabulary for the two-page sampler and its
 * design mockup.  The engine, the TAPE RACK UI
 * and the two knob pages all match on these names, ids and tables, so they
 * live in one place and nothing re-derives them.
 *
 * Engine parameter ids are append-only: sample.c's engine_param_info[] lists
 * them in exactly this order, and the project stores values by id.  The
 * TARGET-SWITCHED envelope is the shared extension-table mechanism from
 * engine/env_ext.h: `env_slot` selects AMP (0) or PITCH (1), and the nine
 * `attack` .. `invert` parameters read/write that target through
 * smp_env_set()/smp_env_get() in the engine.
 *
 * PITCH is bipolar with a FIXED depth of +-12 semitones: the envelope's 0..1
 * value is scaled by 12 st (invert flips it to -12..0).  There is no depth
 * parameter.
 */

#include <stdint.h>

/* ------------------------------------------------------- parameter ids --- */
enum {
    /* PLAY & CHOP (14) */
    SMP_PARAM_SAMPLE = 0,       /* dense rack slot 0..63; only loaded slots */
    SMP_PARAM_SLICE,            /* 0 = off, 1..16 = fixed slice             */
    SMP_PARAM_TUNE,             /* -24..24 semitones                        */
    SMP_PARAM_FINE,             /* -100..100 cents                          */
    SMP_PARAM_START,            /* 0..0.95                                  */
    SMP_PARAM_END,              /* 0.05..1                                  */
    SMP_PARAM_REVERSE,          /* 0/1                                      */
    SMP_PARAM_LOOP_MODE,        /* SMP_LOOP_OFF/FWD/PPONG                   */
    SMP_PARAM_LEVEL,            /* 0..1                                     */
    SMP_PARAM_LOOP_START,       /* 0..0.9, inside the start..end region     */
    SMP_PARAM_LOOP_END,         /* 0.1..1                                   */
    SMP_PARAM_LOOP_XFADE,       /* 0..1                                     */
    SMP_PARAM_AUTO_SLICE,       /* SMP_AUTO_OFF/4/8/16/TRANS                */
    SMP_PARAM_ECO,              /* 0 = sinc, 1 = linear 9.5k-friendly       */

    /* SHAPE & ENV (10, target-switched) */
    SMP_PARAM_ATTACK,           /* s                                        */
    SMP_PARAM_DECAY,            /* s                                        */
    SMP_PARAM_SUSTAIN,          /* 0..1                                     */
    SMP_PARAM_RELEASE,          /* s                                        */
    SMP_PARAM_HOLD,             /* s, after attack, before decay            */
    SMP_PARAM_ATTACK_SNAP,      /* 0..1, 0.5 linear                         */
    SMP_PARAM_RELEASE_SNAP,     /* 0..1, 0.5 linear                         */
    SMP_PARAM_TIME_SCALE,       /* 0..1 knob -> 0.25x..4x (0.5 = 1x)        */
    SMP_PARAM_INVERT,           /* 0/1                                      */
    SMP_PARAM_ENV_SLOT,         /* 0 AMP, 1 PITCH (internal target select)  */

    /* SHAPE & ENV (5, not target-switched) */
    SMP_PARAM_VEL_AMP,          /* 0..1                                     */
    SMP_PARAM_VEL_START,        /* 0..1: velocity moves start forward       */
    SMP_PARAM_PAN,              /* 0..1 mapped -1..+1                       */
    SMP_PARAM_CHOKE,            /* 0..16                                    */
    SMP_PARAM_RAND,             /* 0..100, pure randomizer seed             */

    /* LOOP & GRAIN (5, append-only) */
    SMP_PARAM_GRAIN_SIZE,       /* 0 = OFF, 0.01..1.0 = 15..250 ms          */
    SMP_PARAM_GRAIN_SCAN,       /* -2..2x scan speed (0 = freeze)           */
    SMP_PARAM_GRAIN_SPRAY,      /* 0..1 position scatter                    */
    SMP_PARAM_GRAIN_JITTER,     /* 0..1 pitch scatter (+-12 st)             */
    SMP_PARAM_GRAIN_SHAPE,      /* 0..1 window shape / duty                 */

    SMP_PARAM_COUNT
};

/* --------------------------------------------------------------- tables --- */
enum { SMP_LOOP_OFF = 0, SMP_LOOP_FWD, SMP_LOOP_PPONG };
enum {
    SMP_AUTO_OFF = 0,           /* leave the current markers alone          */
    SMP_AUTO_4EQ,               /* 4 equal slices                           */
    SMP_AUTO_8EQ,               /* 8 equal slices                           */
    SMP_AUTO_16EQ,              /* 16 equal slices                          */
    SMP_AUTO_TRANS              /* transient detection (max 16)             */
};
enum { SMP_ENV_AMP = 0, SMP_ENV_PITCH, SMP_ENV_TARGETS };

#define SMP_LOOP_MODE_COUNT 3
#define SMP_AUTO_SLICE_COUNT 5

#endif /* ENGINE_SAMPLE_NAMES_H */
