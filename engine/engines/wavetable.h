#ifndef ENGINE_WAVETABLE_H
#define ENGINE_WAVETABLE_H

#include "engine.h"

/* Wavetable engine: two wavetable oscillators, a sine sub, shaped noise and
 * four routing interactions (FREE/SYNC/RING/X-FM), straight into the amp
 * envelopes.  Parameter names that the shared UI finds by name ("amp_attack",
 * "amp_release", the ENV page's ADSRs) keep their spelling.
 *
 * The SOUND window has three pages: START (engine selector), CORE (the
 * 15-knob source board) and ENV (the envelope page).  There is no filter
 * section: a common filter for every engine comes later as its own section,
 * so the engine is oscillators -> mixer -> envelopes.
 */
enum {
    /* CORE page: sources, mixing, interaction (page 1) */
    WT_O1_TABLE = 0,   /* discrete 0..19 BASIC/PWM/ANLG/VOCAL/GLASS/FOLD/RESO/CRUSH + 12 imported*/
    WT_O1_POS,         /* 0..1 wavetable position, frame crossfade */
    WT_O2_TABLE,
    WT_O2_POS,
    WT_ROUTING,        /* discrete 0..3 FREE/SYNC/RING/X-FM */
    WT_O1_LEVEL,
    WT_O2_LEVEL,
    WT_SUB_LEVEL,      /* clean sine sub, 0.5 f0 */
    WT_NOISE_LEVEL,
    WT_UNISON,         /* 0 = off, (0,0.5) = 3, >= 0.5 = 5 pointers */
    WT_O1_TUNE,        /* coarse semitones -24..+24 */
    WT_O2_TUNE,
    WT_DETUNE,         /* symmetric cents 0..50: osc1 down, osc2 up */
    WT_NOISE_COLOR,    /* 0..1: LP .. flat .. HP, exponential cutoff */
    WT_XMOD,           /* routing depth: drive / sweep / ring mix / FM index */

    /* ENV page: GLOBAL AMP's ADSR, the engine's one amp envelope */
    WT_A_ATTACK,
    WT_A_DECAY,
    WT_A_SUSTAIN,
    WT_A_RELEASE,

    /* ENV page registration: the UI writes the track's own index here through
     * the normal parameter path, so wt_track_prepare() finds the track's
     * extension slot and the write doubles as the epoch poke that rebuilds the
     * cache after an extension edit.  Unit "internal" keeps it off the knob
     * pages.  Kept last. */
    WT_ENV_SLOT,
    WT_PARAM_COUNT
};

/* ------------------------------------------------------- ENVELOPES page ---
 *
 * Nine targets, each with its own complete set of values: a full ADSR plus
 * the shape fields (pre-delay, attack/release snap, stretch, invert).  The
 * extension cannot be engine parameters (ENGINE_MAX_PARAMS is 37 and only
 * one id is free), so every value lives in an engine-owned per-track table
 * (wavetable.c, wt_envx[]), packed to 16-bit millisecond words and bytes.
 * The UI talks to it through wt_env_set()/wt_env_get(); a cleared table is
 * the neutral default, so nothing changes the sound until a knob moves.
 *
 * GLOBAL AMP is the exception: its ADSR is the engine's own amp envelope
 * (amp_attack .. amp_release), which already defaults to a playable
 * 5 ms / 300 ms / 75 % / 250 ms shape; the page reuses those parameters and
 * only its shape fields live in the extension.  Every other target is a
 * modulation destination:
 *
 *   GLOBAL PITCH   bipolar, fixed +-12 semitones scaled by the envelope
 *   O1/O2 POS      unipolar, added to the position knob (reaches the last
 *                  frame at 1.0)
 *   O1/O2 PITCH    bipolar, fixed +-12 semitones
 *   SUB/NOISE      unipolar level envelope, multiplies the source gain
 *   X-MOD DEPTH    bipolar, added to the X-Mod knob (clamped 0..1)
 *
 * The envelopes advance once per 32-frame block, never per sample.
 */
#define WTENV_TARGETS 9

enum {
    WTENV_GLOBAL_AMP = 0,
    WTENV_GLOBAL_PITCH,
    WTENV_O1_POS,
    WTENV_O2_POS,
    WTENV_O1_PITCH,
    WTENV_O2_PITCH,
    WTENV_SUB_LEVEL,
    WTENV_NOISE_LEVEL,
    WTENV_XMOD_DEPTH
};

/* Targets 1..8 have their own envelope state; GLOBAL AMP is the amp ADSR. */
#define WTENV_STATES (WTENV_TARGETS - 1)

/* Per-source velocity, row 3 of its page. */
enum { WTENV_VEL_O1 = 0, WTENV_VEL_O2, WTENV_VEL_SUB, WTENV_VEL_NOISE,
       WTENV_VEL_COUNT };

/* The stored blob: one version byte plus the packed table.  A track is one
 * engine, so the project's per-track extension block holds whichever
 * engine's blob applies; import() sanitises every field and lands neutral on
 * a wrong version or size. */
#define WT_ENV_BLOB_VERSION 2u
#define WT_ENV_BLOB_BYTES   128

/* Write one field of one target's envelope in user units (clamped and
 * quantised to the stored range); reads answer the current value. */
void wt_env_set(int track, int target, int field, float value);
float wt_env_get(int track, int target, int field);

/* Per-source amplitude velocity 0..1 (0 = off, the neutral default). */
void wt_env_set_vel(int track, int source, float value);
float wt_env_get_vel(int track, int source);

/* Back to neutral: every target off, snaps linear, stretch 1x, no velocity. */
void wt_env_reset(int track);
void wt_env_reset_all(void);

/* Persistence: 0 on success, -1 on a bad blob (the track lands neutral). */
int wt_env_export(int track, uint8_t *buf, int len);
int wt_env_import(int track, const uint8_t *buf, int len);

#ifdef SIM_BUILD
/* Simulator test harness only: the live envelope extension for a track. */
const void *wt_env_sim_state(int track, size_t *n);
#endif


extern const engine_vtable_t engine_wavetable;

#endif /* ENGINE_WAVETABLE_H */
