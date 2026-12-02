#ifndef ENGINE_ENV_EXT_H
#define ENGINE_ENV_EXT_H

/* The shared vocabulary of the two envelope pages (FM ENVELOPE and the
 * wavetable ENVELOPES): the field order the UIs step in, the user-unit
 * ranges they print, and the target polarity rule.  The maths itself is
 * engine/env_curve.c -- one implementation, called by the engines and the
 * overlays.
 *
 * fm.h's FMENV_* and wavetable.h's WTENV_* use these field numbers; the
 * engines keep their own packed storage because the FM table's byte layout
 * is a shipped format.
 */

/* Field order (fm.h FMENV_* and wavetable.h WTENV_* alias these). */
enum {
    ENVX_A = 0,             /* attack, s                                    */
    ENVX_D,                 /* decay, s                                     */
    ENVX_S,                 /* sustain, 0..1                                */
    ENVX_R,                 /* release, s                                   */
    ENVX_PRE,               /* pre-delay after note-on, s                   */
    ENVX_ATK_SNAP,          /* attack curvature, 0..1, 0.5 linear           */
    ENVX_REL_SNAP,          /* decay/release curvature, 0.5 neutral         */
    ENVX_STRETCH,           /* time scale, 0.25x .. 4x, 1 neutral           */
    ENVX_INVERT,            /* polarity flip, 0/1                           */
    ENVX_HOLD,              /* hold at the peak after attack, s (0 = off)   */
    ENVX_FIELD_COUNT
};

/* User-unit ranges the UIs step in and print. */
#define ENVX_A_MIN       0.0f
#define ENVX_A_MAX       4.0f
#define ENVX_D_MIN       0.001f
#define ENVX_D_MAX       8.0f
#define ENVX_S_MIN       0.0f
#define ENVX_S_MAX       1.0f
#define ENVX_R_MIN       0.001f
#define ENVX_R_MAX       8.0f
#define ENVX_PRE_MIN     0.0f
#define ENVX_PRE_MAX     0.5f
#define ENVX_SNAP_MIN    0.0f
#define ENVX_SNAP_MAX    1.0f
#define ENVX_STRETCH_MIN 0.25f
#define ENVX_STRETCH_MAX 4.0f
#define ENVX_HOLD_MIN    0.0f
#define ENVX_HOLD_MAX    5.0f
#define ENVX_VEL_MAX     1.0f

#endif /* ENGINE_ENV_EXT_H */
