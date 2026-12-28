#ifndef MODEL_PROJECT_H
#define MODEL_PROJECT_H

/* Project data model v2: 16 tracks x 16 patterns, each a step-lane grid
 * with per-pattern automation lanes, plus the per-track mixer.  This is the storage/behaviour model;
 * the UI owns the editors, the sequencer evaluates the patterns.
 *
 * Lane cells and automation lanes are fixed-capacity arrays so nothing allocates in the audio
 * path.  The whole project lives in SDRAM on the board (one instance).
 *
 * Save format: the existing "PSYN" chunk container with a PRJ2 magic chunk,
 * per-track and per-pattern chunks (so a save buffer does not need 8 MB):
 *   P2HD  project header (tempo/scale/ts/launch/version)
 *   P2TR  track meta + mixer + sound params (one chunk per track)
 *   P2PT  one pattern (step lanes + automation) per chunk, id = track*16 + pattern
 *   P2ST/P2BA/P2PA/P2LA/P2XA/P2CA (and ...B)  the session model
 *         (model/session_file.h); the retired P2SC/P2SG song chunks are gone
 * A file without a current P2HD header is rejected.
 */

/* Every track's mix level on boot, NEW and factory reset (linear gain). */
#define PROJ_LEVEL_DEFAULT 0.8f

#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>

#include "engine.h"
#include "seq/gen_unified.h"
#include "seq/lane.h"
#include "seq/persist.h"

#define PROJ_TRACKS        16
#define PROJ_PATTERNS      16
/* Generator parameter slots (must match SEQ_GEN_MAX_PARAMS). */
#define PROJ_PPQN          96          /* ticks per quarter note */
#define PROJ_STEP_TICKS    24          /* one 16th note */
#define PROJ_BAR_TICKS     (PROJ_PPQN * 4)
#define PROJ_LANES         16          /* per track */
#define PROJ_LANE_EVENTS   64          /* per lane per pattern */
#define PROJ_PARAMS        64          /* engine params per track */
#define PROJ_FILTER_PARAMS DSP_FILTER_PARAMS /* FILTER page params per track */
#define PROJ_ENV_BYTES    128          /* engine extension blob per track
                                        * (the FM or wavetable envelope
                                        * table, versioned) */
#define PROJ_SAMPLE_NAME   32          /* SAMPLES/NAME.WAV per Sample track */
#define PROJ_PRESET_SLOTS  16          /* SOUND preset pads per track */
#define PROJ_DRUM_MODELS    8          /* drum MODEL choices             */
#define PROJ_DRUM_PARAMS   32          /* drum parameters per sound      */

/* A drum track's own sound for each MODEL: turning MODEL away stores the
 * sound under the model left, turning back restores it (P2DM). */
typedef struct {
    uint8_t valid;          /* 1 = this model has been played on the track */
    uint8_t pad[3];
    float v[PROJ_DRUM_PARAMS];
} proj_drum_sound_t;

typedef struct {
    proj_drum_sound_t model[PROJ_DRUM_MODELS];
} proj_drum_mem_t;

/* One SOUND preset pad.  The layout matches ui_sound.c's slot so the
 * UI bank can hand records to the project save/load without conversion. */
typedef struct {
    uint8_t used;
    uint8_t engine;
    uint16_t count;
    float v[ENGINE_MAX_PARAMS];
    /* The engine's per-track extension blob (the FM or wavetable envelope
     * table, whichever engine the track runs).  The engine's import()
     * sanitises it; a zero blob is the neutral default. */
    uint8_t env_ext[PROJ_ENV_BYTES];
    char name[16];          /* user label, empty = auto number */
} proj_preset_t;

typedef enum {
    PROJ_DEST_ENGINE = 0,   /* addr = engine param id */
    PROJ_DEST_LEVEL,
    PROJ_DEST_PAN,
    PROJ_DEST_SEND_A,
    PROJ_DEST_SEND_B,
    PROJ_DEST_TRACK_FX,     /* addr = track FX param */
    PROJ_DEST_MIDI_CC,      /* addr = CC number */
    PROJ_DEST_MASTER_FX,    /* addr = FX_PARAM_GLOB_* (reverb / delay); track-independent (W-14) */
    PROJ_DEST_LANE_PITCH,   /* addr = step lane 0..7; value 0.5 = no change, 0..1 = -24..+24 st */
} proj_dest_kind_t;

#define PROJ_DEST_KIND_LAST     PROJ_DEST_LANE_PITCH
#define PROJ_LANE_PITCH_ST      24      /* LANE PITCH range: +-24 semitones */

/* Automation lanes play in steps: each event holds its value until the
 * next one.  `res` picks the lane's grid (how fine the steps can be): 1..6
 * = 1/128, 1/64, 1/32, 1/16, 1/8, 1/4 of a whole note; 0 (every lane saved
 * before RES existed) means 1/16.  The AUTOM pads, the recorded touches and
 * the screen all use this grid. */
#define PROJ_LANE_RES_COUNT   6
#define PROJ_LANE_RES_DEFAULT 4     /* 1/16 */

typedef struct proj_lane_event_s {
    uint16_t tick;
    uint16_t pad;
    float value;            /* 0..1 normalised */
} proj_lane_event_t;

/* A lane with no events emits nothing: the parameter keeps its own value. */
typedef struct proj_lane_s {
    uint8_t kind;           /* proj_dest_kind_t */
    uint8_t used;
    uint8_t sent_valid;
    uint8_t res;            /* 0 or 1..PROJ_LANE_RES_COUNT, see above */
    uint16_t addr;
    uint16_t count;
    float sent;             /* last value emitted (cleared on load) */
    proj_lane_event_t ev[PROJ_LANE_EVENTS];
} proj_lane_t;

typedef enum {
    PROJ_FOLLOW_STAY = 0,
    PROJ_FOLLOW_NEXT,
    PROJ_FOLLOW_PREV,
    PROJ_FOLLOW_RANDOM,
    PROJ_FOLLOW_FIRST,
} proj_follow_t;

typedef struct proj_pattern_s {
    uint32_t length;        /* ticks, 1 step .. 16 bars */
    uint8_t colour;
    uint8_t follow;
    uint8_t follow_n;       /* loops before the follow action */
    uint8_t follow_chance;  /* 0..100 */
    uint8_t used;
    uint8_t pad;
    uint16_t lane_mask;     /* bit i = lane i used */
    /* The step sequencer's lane grid: 8
     * monophonic voice lanes x 16 fully free-form events, plus the pattern's
     * playhead mode, step count N, zoom and RNG seed.  Saved inside P2PT, so
     * the chunk version tracks sizeof(proj_pattern_t). */
    seq_lane_pattern_t lanes;
    proj_lane_t lane[PROJ_LANES];
} proj_pattern_t;

typedef struct proj_track_s {
    uint8_t type;           /* engine track type id (0 = wavetable) */
    uint8_t engine;         /* engine_type index */
    uint8_t midi_ch;        /* 0..15, 0xFF = off */
    uint8_t colour;
    uint8_t active;         /* active pattern index */
    uint8_t muted;
    uint8_t soloed;
    uint8_t drum_lanes;     /* 8 or 16 for drum tracks */
    float level, pan, send_a, send_b, send_c;   /* level: 0..1 gain */
    uint8_t send_post;      /* 0 = sends taken before the fader, 1 = after (W-16) */
    /* Unified STEP+GEN state: source, armed
     * source, the seven Algo knobs, Root/Scale/Voices/SEED/OCT RANGE and the
     * fill seed.  Saved in P2UG; the grid itself is per pattern in
     * proj_pattern_t.lanes. */
    seq_ugen_state_t ugen;
    uint16_t param_count;
    uint16_t pad;
    float param[PROJ_PARAMS];
    /* Engine extension blob (FM envelope table): saved with the track in
     * the P2TR chunk, imported + sanitised by the engine on load. */
    uint8_t env_ext[PROJ_ENV_BYTES];
    /* The Sample engine's file and pool slot, saved with the track. */
    char sample_name[PROJ_SAMPLE_NAME];
    uint8_t sample_slot;
    uint8_t voice_mode;     /* 0 poly, 1 mono (SOUND VOICES) */
    uint8_t pad_sample[2];
    proj_pattern_t pattern[PROJ_PATTERNS];
} proj_track_t;

/* FILTER page values, exactly as the page shows them (the ranges are in
 * engine/dsp_filter.h).  Saved in the P2FL chunk, one record per track. */
typedef struct proj_filter_s {
    float v[PROJ_FILTER_PARAMS];
} proj_filter_t;

typedef enum {
    PROJ_LAUNCH_BEAT = 0,
    PROJ_LAUNCH_BAR,
    PROJ_LAUNCH_PATTERN,
} proj_launch_t;

typedef struct proj_project_s {
    uint16_t version;       /* 2 */
    float tempo;            /* BPM */
    /* Marks a buffer that proj_init() has set up, so a loader never frees
     * lane-page grants read from uninitialised SDRAM. */
    uint32_t lane_pool_magic;
    uint8_t scale_root;     /* 0..11 */
    uint8_t scale_type;
    uint8_t ts_num, ts_den;
    uint8_t launch;         /* proj_launch_t */
    uint8_t count_in;       /* bars */
    uint8_t rec_quantise;   /* 0 off, else 1/32..1/8 enum */
    /* Bit 0 = click while playing, bit 1 = while recording. */
    uint8_t metronome_flags;
    uint8_t metronome_level;    /* 0..100 */
    uint8_t pad;
    proj_track_t track[PROJ_TRACKS];
    proj_filter_t filter[PROJ_TRACKS];   /* FILTER page per track (P2FL) */
    proj_drum_mem_t drum_mem[PROJ_TRACKS]; /* drum sound per MODEL (P2DM) */
    uint16_t pad2;
    uint8_t pad3[3];
} proj_project_t;

/* Bumped by every automation-lane edit (add/remove/event/clear/thin/touch).
 * The audio-side automation window watches it and refills on change. */
extern _Atomic uint32_t proj_autom_rev;
extern _Atomic uint32_t proj_autom_busy_mask;
/* Out-of-line atomic revision/busy helpers for control-context automation
 * edits (avoid duplicating ldrex/strex loops across flash call sites). */
void proj_autom_bump(void);
uint32_t proj_autom_busy_enter(const void *ptr);
void proj_autom_busy_leave(uint32_t mask);

/* Two project buffers (SDRAM): the active one and the background-load one.
 * A setlist project switch loads into the back buffer and swaps pointers at
 * a bar; call proj_get() again after a swap. */
proj_project_t *proj_get(void);
proj_project_t *proj_back(void);
void proj_init(proj_project_t *p);

/* Unified STEP+GEN: mark a buffer as initialised and free every pattern's
 * 16-step page grant.  Loaders call the release before proj_init() on a
 * buffer they know; a buffer whose magic is absent is left alone, so
 * uninitialised SDRAM can never free the wrong pages. */
#define PROJ_LANE_POOL_MAGIC 0x4C414E45u
void proj_lane_pool_release_all(proj_project_t *p);

/* Background project load from an in-memory file (the caller streams it from
 * SD into `buf`): parse/load in bounded steps from the control loop, then
 * swap the active/back pointers at a bar boundary.  The source buffer must
 * stay valid until proj_bg_done(). */
int proj_bg_begin(const void *buf, size_t len);
int proj_bg_step(size_t max_bytes);     /* 1 = more, 0 = done, -1 = error */
int proj_bg_done(void);
int proj_bg_try_swap(uint32_t tick);    /* swaps only when done and tick%bar==0 */
int proj_bg_try_swap_block(uint32_t prev_tick, uint32_t cur_tick);
int proj_bg_try_swap_now(void);         /* swaps immediately when done */
/* Main-context CUE finish helpers: take the staged MODS chunk pointer (still
 * inside the caller's source buffer) and restore any staged P2RK rack chunk. */
const void *proj_bg_take_mods(size_t *len_out);
int proj_bg_has_rack(void);
int proj_bg_apply_rack(void);
int proj_bg_last_had_fx(void);
int proj_bg_last_had_trkfx(void);

/* Tracks / patterns. */
proj_track_t *proj_track(proj_project_t *p, int track);
proj_pattern_t *proj_pattern(proj_project_t *p, int track, int pattern);
int proj_pattern_set_length(proj_pattern_t *pat, uint32_t ticks);

/* Bind a Sample track to a library file/pool slot. */
int proj_track_set_sample(proj_track_t *tr, const char *name, int slot);
/* TAPE RACK compaction: remap every sample-id reference after `removed`
 * shifts out (equal -> 0, greater -> id-1).  Track `sample` params, lane
 * sample steps and SOUND presets are covered.  Returns the references moved. */
int proj_remap_sample_refs(int removed);
void proj_pattern_clear(proj_pattern_t *pat);
/* CLEAR on STEP/GEN: drop every lane cell (including the GEN
 * user locks) but keep the pattern's length, playhead, zoom, seed and
 * automation lanes. */
void proj_pattern_clear_steps(proj_pattern_t *pat);
int proj_pattern_has_lanes(const proj_pattern_t *pat);

/* Automation lanes (per pattern). */
proj_lane_t *proj_lane_get(proj_pattern_t *pat, int lane);
proj_lane_t *proj_lane_find(proj_pattern_t *pat, int kind, uint16_t addr);
int proj_lane_add(proj_pattern_t *pat, int kind, uint16_t addr);
/* Ticks per grid step of a lane (24 = 1/16 for res 0 or out of range). */
uint32_t proj_lane_res_ticks(const proj_lane_t *lane);
uint32_t proj_lane_res_ticks_of(int res);
/* The finest RES whose grid fits PROJ_LANE_EVENTS over `pattern_len` ticks,
 * and the clamp every writer of `res` applies (a new lane, a reset, a paste,
 * a longer pattern).  Returns the lane's res after the clamp. */
int proj_lane_res_finest(uint32_t pattern_len);
int proj_lane_res_fit(proj_lane_t *lane, uint32_t pattern_len);
int proj_lane_remove(proj_pattern_t *pat, int lane);
int proj_lane_event_add(proj_lane_t *lane, uint16_t tick, float value);
float proj_lane_value(const proj_lane_t *lane, uint16_t tick);
int proj_lane_clear(proj_lane_t *lane);
int proj_lane_thin(proj_lane_t *lane, float tolerance);

/* The session model (model/session.h) is stored in the same container.  The
 * app installs its engine once at boot; without one the P2S* chunks are
 * simply not written (host model tests stay independent). */
struct ses_s;
void proj_set_session(struct ses_s *s);
struct ses_s *proj_get_session(void);

/* Optional preset-bank and MIDI-settings I/O.  The model does not know
 * the UI bank or the MIDI module; main installs these callbacks.  When they
 * are NULL the P2PS/P2MI chunks are omitted, so v2 files without them still
 * load. */
typedef int (*proj_preset_get_fn)(void *user, int track, int slot,
                                  proj_preset_t *out);
typedef int (*proj_preset_set_fn)(void *user, int track, int slot,
                                  const proj_preset_t *in);
typedef size_t (*proj_midi_get_fn)(void *user, void *buf, size_t cap);
typedef int (*proj_midi_set_fn)(void *user, const void *buf, size_t len);
/* Master FX value blob (fx_global_values(), 38 floats). */
typedef size_t (*proj_fx_get_fn)(void *user, void *buf, size_t cap);
typedef int (*proj_fx_set_fn)(void *user, const void *buf, size_t len);
/* P2TX: per-track FX values (16 x FX_PARAM_TRK_COUNT floats). */
/* P2TX payload v2: 16 tracks x 36 FX values (4 sends, 16 ducker, 16 insert
 * slots incl. P1..P15), 4 bytes each.  The chunk id was bumped from 'P2TX'
 * to 'P2T2' with the FX section redesign, so an older file's 12-value rows
 * are skipped instead of being reinterpreted. */
#define PROJ_TRKFX_COUNT 38u
#define PROJ_TRKFX_BYTES (16u * PROJ_TRKFX_COUNT * sizeof(float))
typedef size_t (*proj_trkfx_get_fn)(void *user, void *buf, size_t cap);
typedef int (*proj_trkfx_set_fn)(void *user, const void *buf, size_t len);
/* P2UI: opaque UI settings (<= 32 bytes).  A file may carry any length; a
 * non-zero return from `set` is a warning, never a load failure. */
typedef size_t (*proj_ui_get_fn)(void *user, void *buf, size_t cap);
typedef int (*proj_ui_set_fn)(void *user, const void *buf, size_t len);
void proj_set_preset_io(proj_preset_get_fn get, proj_preset_set_fn set,
                        void *user);
void proj_set_midi_io(proj_midi_get_fn get, proj_midi_set_fn set, void *user);
void proj_set_fx_io(proj_fx_get_fn get, proj_fx_set_fn set, void *user);
void proj_set_trkfx_io(proj_trkfx_get_fn get, proj_trkfx_set_fn set,
                       void *user);
void proj_set_ui_io(proj_ui_get_fn get, proj_ui_set_fn set, void *user);

/* Save/load v2.  Returns the bytes written or <= 0 on error. */
size_t proj_save(const proj_project_t *p, void *buf, size_t cap);
int proj_load(proj_project_t *p, const void *buf, size_t len);
/* Human-readable result of the last proj_load: "ok", "not a project",
 * "newer project version", "older project version" or "no project
 * header".  Never NULL. */
const char *proj_last_error(void);

/* Append the project chunks to an existing PSYN container (the project
 * file also carries the MOD and engine chunks).  Only used patterns are
 * written; unused ones reload with their defaults. */
int proj_add_chunks(seq_persist_writer_t *w, const proj_project_t *p);

/* Project file name helper (SD): "PRJ%02d.PS2". */
void proj_file_name(int index, char *out, size_t cap);

#endif /* MODEL_PROJECT_H */
