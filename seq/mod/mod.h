#ifndef SEQ_MOD_H
#define SEQ_MOD_H

/* MOD matrix: eight sources, sixteen pins per track, block-rate evaluation.
 *
 * This is the model half of the MOD matrix.  It is plain C11 and
 * host-testable: no libplay, no allocation, no I/O.
 *
 *   sources      L1 L2 L3 L4 E1 E2 STEP RAND          (8, fixed order)
 *   pins         16 per track, 4 bytes each            (16 x 16 x 4 = 1 KiB)
 *   destinations ENG(p) (engine param id), then MIX (4), then FX (4)
 *   rate         once per audio block, f_blk = fs / ENGINE_BLOCK_FRAMES
 *
 * The matrix is a process-wide singleton with static tables (the board has
 * exactly one sequencer and one audio path).  seq_init() resets it from the
 * seed and sample rate; project load then overlays the saved blob.
 *
 * Macros (M1-M4), Weather (WA-WC), cycle, liquid outputs, cross-track
 * vel/fired/conduct and the nine sequencer destinations are retired.  The
 * sequencer never reads this matrix: the audio side applies mod_eval_track() in the
 * audio block, and the UI only sends mod_cmd_* through the command ring.
 */

#include <stddef.h>
#include <stdint.h>

#include "engine.h"

#define MOD_SRC_COUNT       8
#define MOD_TRACKS          16
#define MOD_PINS_PER_TRACK  16
#define MOD_PIN_BYTES       4
#define MOD_MAX_PINS        (MOD_TRACKS * MOD_PINS_PER_TRACK)
#define MOD_BLOCK_FRAMES    ENGINE_BLOCK_FRAMES

/* ---------------------------------------------------------------- sources --- */

typedef enum {
    MOD_SRC_L1 = 0,
    MOD_SRC_L2,
    MOD_SRC_L3,
    MOD_SRC_L4,
    MOD_SRC_E1,
    MOD_SRC_E2,
    MOD_SRC_STEP,
    MOD_SRC_RAND
} mod_src_t;

/* An empty pin slot.  A pin's src is either one of the eight ids above or
 * this value; dest is a valid destination id or MOD_DEST_NONE. */
#define MOD_SRC_NONE 0xFFu

const char *mod_src_name(int src);      /* "L1" ... "RAND", "none"          */

/* ----------------------------------------------------------- destinations --- */

/* Stable destination id space.  Engine parameters keep the engine's own
 * parameter id (0..ENGINE_MAX_PARAMS-1), so a pin survives an engine switch
 * when the new engine has the same parameter id.  A pin whose parameter id
 * is absent on the new engine is INACTIVE BUT KEPT: it stays in the table
 * (bytes and all), contributes nothing (the destination is not in that
 * engine's list), and becomes live again if an engine with that id is
 * loaded.  mod_dest_index(type, pin.dest) < 0 is the test for it. */
#define MOD_DEST_ENGINE(p)  ((uint8_t)(p))

#define MOD_DEST_MIX_BASE   64u
#define MOD_DEST_VOLUME     (MOD_DEST_MIX_BASE + 0u)
#define MOD_DEST_PAN        (MOD_DEST_MIX_BASE + 1u)
#define MOD_DEST_SEND_A     (MOD_DEST_MIX_BASE + 2u)
#define MOD_DEST_SEND_B     (MOD_DEST_MIX_BASE + 3u)

#define MOD_DEST_FX_BASE    72u
#define MOD_DEST_INSERT_DW  (MOD_DEST_FX_BASE + 0u)
#define MOD_DEST_INSERT_P1  (MOD_DEST_FX_BASE + 1u)
#define MOD_DEST_INSERT_P2  (MOD_DEST_FX_BASE + 2u)
#define MOD_DEST_DUCK_THRS  (MOD_DEST_FX_BASE + 3u)
#define MOD_DEST_FLT_CUTOFF (MOD_DEST_FX_BASE + 4u)
#define MOD_DEST_FLT_RESO   (MOD_DEST_FX_BASE + 5u)

#define MOD_DEST_COUNT      (MOD_DEST_FX_BASE + 6u)  /* evaluation array */
#define MOD_DEST_NONE       0xFFu
#define MOD_DEST_MIX_COUNT  4
#define MOD_DEST_FX_COUNT   6

typedef enum {
    MOD_DEST_KIND_ENGINE = 0,
    MOD_DEST_KIND_MIX,
    MOD_DEST_KIND_FX
} mod_dest_kind_t;

/* Ordered list for one engine type: its parameters in param-table order
 * (real names from engine_param_info), then MIX, then FX. */
int mod_dest_count(int engine_type);
int mod_dest_id(int engine_type, int index);          /* MOD_DEST_NONE bad  */
const char *mod_dest_name(int engine_type, int index);
int mod_dest_kind(int engine_type, int index);
int mod_dest_index(int engine_type, int dest_id);     /* -1 = absent        */
/* Last index whose kind is MIX/FX; useful for the UI window. */
int mod_dest_kind_first(int engine_type, int kind);

/* ------------------------------------------------------------------ pins --- */

typedef enum {
    MOD_CURVE_LIN = 0,
    MOD_CURVE_SQR,
    MOD_CURVE_CUB
} mod_curve_t;

typedef enum {
    MOD_POL_BIP = 0,   /* -1..+1                                             */
    MOD_POL_UNI = 1    /* 0..1, u = 0.5 (s + 1)                              */
} mod_pol_t;

#define MOD_PIN_CURVE_MASK  0x03u
#define MOD_PIN_POL_SHIFT   2
#define MOD_PIN_POL_MASK    0x04u
#define MOD_PIN_MUTE_MASK   0x08u

typedef struct {
    uint8_t src;    /* MOD_SRC_* or MOD_SRC_NONE                           */
    uint8_t dest;   /* MOD_DEST_* or MOD_DEST_NONE                         */
    int8_t depth;   /* -100..+100                                          */
    uint8_t flags;  /* curve:0-1, polarity:2, muted:3                      */
} mod_pin_t;

_Static_assert(sizeof(mod_pin_t) == MOD_PIN_BYTES, "a pin is four bytes");
_Static_assert(MOD_DEST_FX_BASE + MOD_DEST_FX_COUNT <= 256, "dest fits u8");
_Static_assert(ENGINE_MAX_PARAMS <= MOD_DEST_MIX_BASE, "engine ids below MIX");

static inline int mod_pin_used(const mod_pin_t *p)
{
    return p && p->src != MOD_SRC_NONE && p->dest != MOD_DEST_NONE;
}
static inline int mod_pin_curve(const mod_pin_t *p)
{
    return p->flags & MOD_PIN_CURVE_MASK;
}
static inline int mod_pin_polarity(const mod_pin_t *p)
{
    return (p->flags & MOD_PIN_POL_MASK) ? MOD_POL_UNI : MOD_POL_BIP;
}
static inline int mod_pin_muted(const mod_pin_t *p)
{
    return (p->flags & MOD_PIN_MUTE_MASK) ? 1 : 0;
}

/* A pin is active when it is used, unmuted and (for an engine destination)
 * the current engine type has that parameter id.  UI/LED read this. */
int mod_pin_active(int track, int engine_type, int slot);
uint16_t mod_active_track_mask(void);

/* Copy/restore one track's pin table (undo snapshots, tests).  The restore
 * sanitises every pin and recomputes the used count. */
int mod_pins_copy(int track, mod_pin_t out[MOD_PINS_PER_TRACK]);
int mod_pins_restore(int track, const mod_pin_t in[MOD_PINS_PER_TRACK]);

/* ------------------------------------------------------------------- LFOs --- */

typedef enum {
    MOD_LFO_TRI = 0,
    MOD_LFO_SAW,
    MOD_LFO_SQR,
    MOD_LFO_SH,
    MOD_LFO_RND,
    MOD_LFO_SINE,       /* appended: saved shape indices 0..4 keep meaning */
    MOD_LFO_SHAPE_COUNT
} mod_lfo_shape_t;

typedef enum {
    MOD_RATE_SYNC = 0,
    MOD_RATE_HZ
} mod_rate_mode_t;

typedef enum {
    MOD_RETRIG_FREE = 0,
    MOD_RETRIG_NOTE,
    MOD_RETRIG_BAR
} mod_retrig_t;

typedef enum {
    MOD_SCOPE_GLOBAL = 0,
    MOD_SCOPE_TRACK
} mod_scope_t;

/* SYNC divisions: 8 BAR, 4 BAR, 2 BAR, 1 BAR, 1/2, 1/4, 1/8, 1/16, 1/32.
 * D_beats is the cycle length in beats (32 down to 1/8). */
#define MOD_LFO_SYNC_COUNT 9
/* UI ranges (the sink clamps every edit to these). */
#define MOD_LFO_RATE_MIN        0.1f
#define MOD_LFO_RATE_MAX        20.0f
#define MOD_LFO_FADE_MAX_MS     4000u
#define MOD_ENV_ATTACK_MIN_MS   1.0f
#define MOD_ENV_ATTACK_MAX_MS   4000.0f
#define MOD_ENV_DECAY_MIN_MS    5.0f
#define MOD_ENV_DECAY_MAX_MS    6000.0f
#define MOD_ENV_RELEASE_MIN_MS  5.0f
#define MOD_ENV_RELEASE_MAX_MS  6000.0f
#define MOD_STEP_DIVIDER_MAX    8u
#define MOD_STEP_SMOOTH_MAX_MS  200.0f
#define MOD_RAND_SLEW_MAX_MS    200.0f
/* What an LFO boots with, and what PUSH (reset) on RATE returns to:
 * L1 0.25 Hz, L2 0.5 Hz, L3 and L4 1.0 Hz; SYNC division 5 (1/4). */
#define MOD_LFO_BOOT_SYNC_DIV   5u
static inline float mod_lfo_boot_rate_hz(int lfo)
{
    return 0.25f * (float)(1u << (lfo <= 0 ? 0 : (lfo < 3 ? lfo : 2)));
}
float mod_lfo_sync_beats(int index);
const char *mod_lfo_sync_name(int index);
int mod_lfo_sync_index_from_beats(float beats);   /* nearest, for the UI    */

typedef struct {
    uint8_t shape;      /* mod_lfo_shape_t                                 */
    uint8_t rate_mode;  /* mod_rate_mode_t                                 */
    uint8_t sync_div;   /* 0..MOD_LFO_SYNC_COUNT-1                         */
    uint8_t retrig;     /* mod_retrig_t                                    */
    uint8_t scope;      /* mod_scope_t                                     */
    uint8_t pad;
    uint16_t fade_ms;   /* 0..4000                                         */
    float rate_hz;      /* 0.1..20 (HZ mode)                               */
    float phase_off;    /* 0..1 (theta = phase + phase_off)                */
} mod_lfo_cfg_t;

/* ------------------------------------------------------------- envelopes --- */

typedef enum {
    MOD_ENV_LIN = 0,
    MOD_ENV_EXP,
    MOD_ENV_LOG
} mod_env_shape_t;

typedef enum {
    MOD_TRIG_RETRIG = 0,
    MOD_TRIG_LEGATO,
    MOD_TRIG_BAR
} mod_env_trig_t;

#define MOD_ENV_LOOP_OFF 0
#define MOD_ENV_LOOP_AD  1

typedef struct {
    float a_ms;         /* 1..4000                                         */
    float d_ms;         /* 5..6000                                         */
    float s;            /* 0..1                                            */
    float r_ms;         /* 5..6000                                         */
    uint8_t shape;      /* mod_env_shape_t                                 */
    uint8_t trig;       /* mod_env_trig_t                                  */
    uint8_t loop;       /* MOD_ENV_LOOP_*                                  */
    uint8_t pad;
} mod_env_cfg_t;

/* ---------------------------------------------------------- STEP and RAND --- */

typedef enum {
    MOD_STEP_FWD = 0,
    MOD_STEP_REV,
    MOD_STEP_TRI
} mod_step_dir_t;

typedef struct {
    uint8_t dir;        /* mod_step_dir_t                                  */
    uint8_t divider;    /* 1..8                                            */
    uint16_t pad;
    float smooth_ms;    /* 0..200                                          */
} mod_step_cfg_t;

typedef enum {
    MOD_RAND_FREE = 0,
    MOD_RAND_LOCKED
} mod_rand_seed_mode_t;

typedef struct {
    uint8_t trig;       /* mod_rand_trig_t: STEP / NOTE / BAR              */
    uint8_t seed_mode;  /* mod_rand_seed_mode_t                            */
    uint16_t pad;
    float slew_ms;      /* 0..200                                          */
} mod_rand_cfg_t;

/* ------------------------------------------------------------------- API --- */

/* Lifecycle.  mod_init() clears every pin and restores the defaults; it is
 * called from seq_init().  sample_rate sets f_blk = fs / MOD_BLOCK_FRAMES. */
void mod_init(float sample_rate, uint32_t seed);
void mod_reset_runtime(void);          /* stages/phases to rest, config kept */
void mod_set_bpm(float bpm);
void mod_set_sample_rate(float sample_rate);
float mod_block_rate(void);

/* Events from the caller (control or audio thread, same thread as evaluate).
 * They only touch source state; no command, no lock. */
/* Block-prep mode: with deferral on, mod_note_on/off and
 * mod_track_all_notes_off only queue the event (lock-free, from the audio
 * ISR); the evaluation context applies the queue in order at its next
 * mod_block()/mod_eval_track().  Turning deferral off drains the queue.
 * A full queue (64 events between two evaluations) drops and counts. */
void mod_defer_events(int on);
void mod_events_apply(void);            /* evaluator context: drain now */
int mod_events_pending(void);
uint32_t mod_events_dropped(void);

void mod_note_on(int track);
void mod_note_off(int track);
void mod_track_all_notes_off(int track);
void mod_bar(void);
void mod_step(int track, int step_idx, int steps);

/* Once per audio block, before the per-track calls: advances the GLOBAL-scope
 * LFO phases (shared by every track). */
void mod_block(void);

/* Once per track per block: advances that track's RAND/STEP/env/LFO state and
 * fills out[dest_id] with M_d, clamped to -1..+1.  The array is cleared first
 * (MOD_DEST_COUNT floats).  Pins whose destination is absent on the track's
 * engine still contribute to their id but are never read by the applier; see
 * the destination rule above. */
void mod_eval_track(int track, float out[MOD_DEST_COUNT]);

/* The per-block value of one source on one track, [-1, +1] (last evaluated
 * block).  Envelopes and STEP are unipolar sources emitted as 2v-1. */
float mod_source(int track, int src);

/* Read-only view for the UI (seqlock: retries until it sees a stable copy).
 * Only configuration is copied; per-block runtime state is not published. */
typedef struct {
    mod_pin_t pin[MOD_TRACKS][MOD_PINS_PER_TRACK];
    mod_lfo_cfg_t lfo[MOD_TRACKS][4];
    mod_env_cfg_t env[MOD_TRACKS][2];
    mod_step_cfg_t step[MOD_TRACKS];
    mod_rand_cfg_t rnd[MOD_TRACKS];
    uint8_t npins[MOD_TRACKS];
    uint8_t pad[2];
} mod_view_t;

void mod_view_get(mod_view_t *out);

/* --------------------------------------------------------- command sink --- */
/* The UI never mutates live structs.  Every edit is one MOD_CMD::* message
 * (rt/cmd.h CMD_MOD: domain = mod_cmd_kind_t, scope = track, index = pin /
 * lfo / env index, a/b = payload words, value = float payload).  The sink
 * consumer applies it with mod_cmd_apply().  Return codes: */
#define MOD_OK           0
#define MOD_ERR         -1
#define MOD_SLOTS_FULL  -2

typedef enum {
    MOD_CMD_PIN_SET = 0,   /* index = slot or 0xFF first free; a = src;
                            * b = dest id; value = depth                  */
    MOD_CMD_PIN_CLEAR,     /* index = slot                                 */
    MOD_CMD_PIN_MUTE,      /* index = slot; a = 0/1                        */
    MOD_CMD_PIN_DEPTH,     /* index = slot; value = -100..+100             */
    MOD_CMD_PIN_CURVE,     /* index = slot; a = mod_curve_t                */
    MOD_CMD_PIN_POLARITY,  /* index = slot; a = mod_pol_t                  */
    MOD_CMD_LFO,           /* index = lfo; a = mod_lfo_param_t; b = int;
                            * value = float                               */
    MOD_CMD_ENV,           /* scope = track; index = env 0/1;
                            * a = mod_env_param_t; b int; value float     */
    MOD_CMD_STEP,          /* scope = track; a = mod_step_param_t; b int;
                            * value float                                 */
    MOD_CMD_RAND,          /* scope = track; a = mod_rand_param_t; b int;
                            * value float                                 */
    MOD_CMD_COUNT
} mod_cmd_kind_t;

typedef enum {
    MOD_LFO_P_SHAPE = 0,
    MOD_LFO_P_RATE_MODE,
    MOD_LFO_P_SYNC,
    MOD_LFO_P_RATE_HZ,
    MOD_LFO_P_PHASE,
    MOD_LFO_P_RETRIG,
    MOD_LFO_P_FADE,
    MOD_LFO_P_SCOPE
} mod_lfo_param_t;

typedef enum {
    MOD_ENV_P_ATTACK = 0,
    MOD_ENV_P_DECAY,
    MOD_ENV_P_SUSTAIN,
    MOD_ENV_P_RELEASE,
    MOD_ENV_P_SHAPE,
    MOD_ENV_P_TRIG,
    MOD_ENV_P_LOOP
} mod_env_param_t;

typedef enum {
    MOD_STEP_P_DIR = 0,
    MOD_STEP_P_DIVIDER,
    MOD_STEP_P_SMOOTH
} mod_step_param_t;

typedef enum {
    MOD_RAND_P_TRIG = 0,
    MOD_RAND_P_SEED_MODE,
    MOD_RAND_P_SLEW
} mod_rand_param_t;

int mod_cmd_apply(int track, int kind, int index, int a, int b, float value);

/* Direct control-context helpers (used by the sink and by tests).  Same
 * validation as the commands; they return MOD_* and never allocate. */
int mod_pin_set(int track, int slot, int src, int dest, int depth);
int mod_pin_clear(int track, int slot);
int mod_lfo_cfg_set(int track, int lfo, const mod_lfo_cfg_t *cfg);
int mod_env_cfg_set(int track, int env, const mod_env_cfg_t *cfg);
int mod_step_cfg_set(int track, const mod_step_cfg_t *cfg);
int mod_rand_cfg_set(int track, const mod_rand_cfg_t *cfg);

/* Per-track MOD snapshot for synth presets (pins + 4 LFOs + 2 ENVs + STEP +
 * RAND).  184 bytes, plain-old-data. */
typedef struct {
    mod_pin_t pin[MOD_PINS_PER_TRACK];
    mod_lfo_cfg_t lfo[4];
    mod_env_cfg_t env[2];
    mod_step_cfg_t step;
    mod_rand_cfg_t rnd;
} mod_track_preset_t;

_Static_assert(sizeof(mod_track_preset_t) == 184, "mod_track_preset_t size");

void mod_track_preset_defaults(mod_track_preset_t *out);
int mod_track_export(int track, mod_track_preset_t *out);
int mod_track_import(int track, const mod_track_preset_t *in);

/* ------------------------------------------------------------ persistence --- */
/* Plain-old-data snapshot, little-endian host layout shared by the board and
 * the host; the caller writes it as the MODS chunk.  Version 2 makes the
 * four LFOs per-track; mod_load() also upgrades v1 blobs. */
#define MOD_SAVED_VERSION 2u

typedef struct {
    uint16_t version;
    uint16_t size;
    mod_pin_t pin[MOD_TRACKS][MOD_PINS_PER_TRACK];
    mod_lfo_cfg_t lfo[MOD_TRACKS][4];
    mod_env_cfg_t env[MOD_TRACKS][2];
    mod_step_cfg_t step[MOD_TRACKS];
    mod_rand_cfg_t rnd[MOD_TRACKS];
} mod_saved_t;

_Static_assert(sizeof(mod_pin_t) == 4, "pin size");
_Static_assert(offsetof(mod_saved_t, pin) == 4, "mod_saved_t header");

size_t mod_save(void *buf, size_t cap);          /* 0 on error              */
int mod_load(const void *buf, size_t size);      /* MOD_OK / MOD_ERR        */
size_t mod_saved_size(void);
void mod_sanitize(void);                         /* clamp live config       */

/* --------------------------------------------------------------- defaults --- */
void mod_defaults(void);    /* called by mod_init(); exposed for tests       */

#ifdef SIM_BUILD
#include <stddef.h>
/* Simulator test harness only: the MOD configuration block. */
const void *mod_sim_cfg(size_t *n);
#endif

#endif /* SEQ_MOD_H */
