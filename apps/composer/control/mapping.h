#ifndef COMPOSER_MAPPING_H
#define COMPOSER_MAPPING_H

#include <stddef.h>
#include <stdint.h>
#include "seq.h"
#include "model/project.h"

struct engine;
struct fx;

/* Main grid: 8 rows x 16 cols (row 0 top .. row 7 bottom, col 0 .. 15).
 * Side columns (cols 16..19):
 *   col 16 = tracks 1..8, col 17 = tracks 9..16,
 *   col 18 = record/settings/FX, col 19 = sections. */

typedef enum {
    UI_MODE_STEP = 0,
    UI_MODE_AUTOM,
    UI_MODE_SESSION,       /* CLIPS page 1, PATTERNS page 2 */
    UI_MODE_MIX,
    UI_MODE_SOUND,
    UI_MODE_FILTER,
    UI_MODE_SONG,
    /* Settings pages: column 18 R1..R5. */
    UI_MODE_MIDI,
    UI_MODE_SYNC,
    UI_MODE_RECSETUP,
    UI_MODE_DISPLAY,
    UI_MODE_SYSTEM,
    UI_MODE_COUNT
} ui_mode_t;

#define STEP_PAD_LOCKED   0x10u
#define STEP_PAD_SELECTED 0x20u
#define STEP_ROW_ROOT     0x01u      /* the row holds the scale's root note */
#define STEP_ROW_DEAD     0x02u      /* the row is outside C1..C6           */

typedef struct composer_ui_state_s {
    int mode;                       /* ui_mode_t 0..7 */
    int track;                      /* selected track 0..15 */
    int track_type;                 /* engine type of selected track */
    uint8_t blink_phase;            /* 1 = bright half of blink, 0 = dim */
    uint8_t rec_armed;              /* LIVE REC toggled */
    uint8_t rec_recording;          /* playing && rec_armed */
    uint8_t playing;                /* transport playing */
    int page;                       /* current page (0-based) */
    int page_count;                 /* total pages (>=1) */
    int16_t step_first;             /* STEP: first step on the pads (any) */
    uint8_t step_paged;             /* 1: a generator pages the pads by 16 */
    int zoom;                       /* zoom index */
    int hl_index;                   /* highlighted item on current screen */

    /* Track mixer state across 16 tracks */
    uint8_t track_vol[16];          /* 0..127 track level */
    uint16_t track_sounding_mask;   /* currently active voices per track */
    uint16_t track_has_content;     /* tracks with pattern notes */

    uint16_t mix_mute_mask;
    uint16_t mix_solo_mask;
    uint16_t mix_mom_mute_mask;
    uint16_t mix_staged_mute_mask;  /* Shift+tap mutes staged for release */

    uint8_t held_main_pads[8][16];  /* >0 while pad (row,col) is held */

    /* Drum lane selected by the last kit hit (MIX CHOKE group owner). */
    int drum_last_lane;             /* 0..15 */

    /* STEP mode state */
    uint8_t step_zoom;              /* 0=1/128 1=1/64 2=1/32 3=1/16 4=1/8 5=1/4 6=1bar */
    int8_t step_pitch_scroll;       /* synth scroll or drum lane bank (0/8) */
    int8_t step_held_row;           /* 0..7 or -1 */
    int8_t step_view_row;           /* last touched row (hero), -1 */
    int8_t step_held_col;           /* 0..15 or -1 */
    int8_t step_drum_vel_lane;      /* -1 normal view, 0..15 velocity view */
    uint16_t step_drum_mute_mask;   /* 16-bit drum lane mute mask */
    uint8_t step_mono_edit;         /* 0 poly/chord, 1 mono edit */
    int8_t step_playhead_col;       /* 0..15 on page or -1 */
    uint16_t step_out_above;        /* col mask: notes above visible rows */
    uint16_t step_out_below;        /* col mask: notes below visible rows */
    uint16_t step_grid_mask[8];     /* row 0..7 active note column mask */
    uint16_t step_lock_mask[8];     /* row 0..7 locked/FX note column mask */
    uint8_t step_sample_slot[8][16]; /* 0 = track colour, 1..64 = sample slot+1 */
    /* Both STEP views: what each pad shows.  0 = no note, else the lane + 1
     * in bits 0..3 (its colour), STEP_PAD_LOCKED for a locked step,
     * STEP_PAD_SELECTED for a single- or multi-selected pad. */
    uint8_t step_pad[8][16];
    uint16_t step_sel_count;        /* 0=BRUSH, 1=LOCK, >1=MULTI-SELECT */
    uint8_t step_view;              /* STEP_VIEW_LANES / STEP_VIEW_PIANO */
    uint8_t step_row_flags[8];      /* PIANO: STEP_ROW_ROOT / STEP_ROW_DEAD */
    uint8_t step_vel_bars[16];      /* column velocities 0..127 for bars */
    uint8_t step_hl_lock_param;     /* selected engine param idx for lock */

    /* Recording & Undo state */
    uint8_t rec_replace;            /* 0 = OVERDUB, 1 = REPLACE */
    uint8_t rec_quantise;           /* 0=OFF, 1=1/32, 2=1/16, 3=1/16T, 4=1/8 */
    uint8_t rec_count_in;           /* 0..2 bars */
    uint8_t rec_count_in_remaining; /* remaining beats while counting in */
    uint8_t rec_looper_active;      /* recording into empty pattern */
    uint8_t step_rec_active;        /* stopped + LIVE REC from STEP */
    uint8_t rec_last_tick_valid;    /* replace-sweep tick initialised */
    uint32_t rec_looper_start_tick; /* start tick when looper began */
    uint32_t rec_last_tick;         /* last rel tick seen in live replace */
    uint32_t step_rec_cursor;       /* tick offset for Step Record */

    /* AUTOM mode state */
    uint8_t autom_lane;             /* selected lane 0..15 */
    uint8_t autom_dest_idx;         /* destination cursor in dest catalogue */
    int8_t autom_held_row;          /* held grid pad row 0..7 or -1 */
    int8_t autom_held_col;          /* held grid pad col 0..15 or -1 */
    uint8_t autom_menu_open;        /* 0=normal, 1=lane menu */
    uint8_t autom_menu_idx;         /* 0..AUTOM_MENU_COUNT-1 in lane menu */
    int8_t autom_playhead_col;      /* 0..15 on current page or -1 */
    uint16_t autom_event_mask;      /* 16-bit col mask of explicit events */
    uint8_t autom_col_row[16];      /* 0..7 quantized curve row or 0xFF */
    float autom_col_val[16];        /* 0..1 evaluated value per col */
    uint8_t active_col_ov;          /* ui_col_dest_t active overlay or 0 */
} composer_ui_state_t;

typedef enum {
    UI_COL_DEST_NONE = 0,
    UI_COL_DEST_MODE,
    UI_COL_DEST_OV_MOD,
    UI_COL_DEST_OV_FX,
    UI_COL_DEST_REC
} ui_col_dest_t;

typedef struct {
    ui_col_dest_t kind;
    int8_t mode;          /* UI_MODE_* when kind == UI_COL_DEST_MODE, else -1 */
    const char *name;     /* short name for col 18/19 pad */
} ui_side_slot_t;

void composer_ui_state_init(composer_ui_state_t *st);
/* Enter a mode: the frame page starts at page 0 on every screen. */
void composer_mode_enter(composer_ui_state_t *st, int mode);

/* Side columns (cols 16..19). */
int composer_track_select(int col, int row);
int composer_side_slot(int col, int row, ui_side_slot_t *out);

/* Bold pad layout:
 *   col 19: STEP SOUND FILTER MOD AUTOM MIX SESSION SONG
 *   col 18: REC MIDI SYNC REC-SET DISPLAY SYSTEM FX ---
 * The old column-18 editor pads and the separate CLIPS/PATTERNS pads are
 * gone.  SESSION is one mode with two pages: CLIPS (1/2) and PATTERNS
 * (2/2); SONG keeps its own pad and is a single page.  Column 18 R1..R5 are
 * the five settings pages; R7 is spare and stays dark. */
/* metronome_flags bits 0/1 (METRO PLAY / METRO REC) gated by transport
 * and recording state.  main.c uses this for the click; the host test pins
 * the same truth table. */
int composer_metronome_active(int playing, int recording, uint8_t flags);

/* The REC pad (column 18 R0) is the only record control.  This one body
 * applies the arm/count-in/step-rec state machine; app_input.c adds the live
 * pass side effects and the status text.  Returns what the press did. */
typedef enum {
    COMPOSER_REC_PRESS_NONE = 0,
    COMPOSER_REC_PRESS_ARMED,
    COMPOSER_REC_PRESS_DISARMED,
    COMPOSER_REC_PRESS_CANCEL_COUNT_IN
} composer_rec_press_t;

composer_rec_press_t composer_rec_pad_toggle(composer_ui_state_t *st,
                                             int playing);

/* The FX pad (column 18 R6) toggles the FX section overlay.  Returns the new
 * open state. */
int composer_fx_pad_toggle(int *open_flag);

const char *composer_mode_name(int mode);

/* Track / engine predicates & user-facing engine picker helpers. */
int composer_is_drum_track(int track_type);
int composer_is_sample_track(int track_type);
int composer_picker_engine_count(void);
int composer_picker_engine_at(int picker_idx);
int composer_picker_engine_index(int engine_idx);
const char *composer_engine_display_name(int engine_idx);

/* SOUND's audition keyboard grid (rows 2..7, row 7 = lowest).
 * Isomorphic, +3 scale degrees per row, locked to the project scale.
 * Returns MIDI note 0..127, or -1 if outside grid / >127. */
int composer_scale_pad_note(const seq_scale_t *scale, int octave,
                            int col, int row);
/* Pad highlight class: 2 = scale root, 1 = in scale, 0 = out of scale. */
int composer_scale_pad_class(const seq_scale_t *scale, int octave,
                             int col, int row);

int composer_keys_drum_lane_for_note(int note);

/* Chromatic is the default project scale; the scale table index is not 0. */
int composer_scale_type_chromatic(void);
#define COMPOSER_HAS_BOOT_SCALE 1
/* The sequencer always boots on CHROMATIC.  A project's saved scale still
 * applies when the project is loaded. */
void composer_boot_scale(seq_scale_t *scale);
/* One owner for a scale change: stores root/type in the project header so
 * the setting survives a project reload.  root wraps 0..11; type wraps the
 * seq_scale_type_count() table.  Returns the applied type, or -1 when the
 * scale table is empty. */
int composer_scale_apply(proj_project_t *p, int root, int type);

/* The MIX PAN readout.  One encoder detent is 0.01 pan, so the display
 * has 100 steps per side; the old -50..50 rounding hid a detent. */
#define COMPOSER_HAS_MIX_PAN_TEXT 1
void composer_pan_text(float pan, char *out, size_t cap);

/* Track level full scale: the MIX VOL knob, the fader pads, MIDI CC7 and the
 * LEVEL automation lane all map 0..1 onto 0..MIX_LEVEL_FULL gain.  100 % is
 * unity gain (0 dB).  The knob used 0.80 here (top = -1.9 dB) while the
 * LEVEL lane already played its 0..1 value as gain. */
#define MIX_LEVEL_FULL 1.0f

/* The MIX fader readout: "77% -9.6dB" (linear 0..MIX_LEVEL_FULL).  Also the popup
 * value for a fader-pad tap, so the pad and the readout share one format. */
void composer_level_text(float linear, char *out, size_t cap);

/* MIX helpers. */
/* Row 2 is TRACK SELECT: a tap on a track column focuses that track.  One
 * mapping for the pad handler and the host test; -1 for any other pad. */
int composer_mix_select_pad_track(int row, int col);
float composer_mix_fader_level_for_row(int row);
int composer_mix_track_audible(uint16_t mute_mask, uint16_t solo_mask,
                               uint16_t mom_mute_mask, int track);
int composer_tap_tempo_step(uint32_t taps_ms[4], uint8_t *count,
                            uint32_t now_ms, float *out_bpm);
/* Tempo nudge and atomic mute-group mask.  The mask commands are the
 * backend for Shift+tap staged mutes and for scripted performance changes:
 * mode 0 replaces, 1 adds (OR), 2 removes (AND NOT).  apply returns the
 * number of tracks whose mute bit changed. */
float composer_tempo_nudge(float current_bpm, float delta_bpm);
uint16_t composer_mute_mask_next(uint16_t current, uint16_t mask, int mode);
int composer_mute_mask_apply(proj_project_t *proj, seq_t *seq, uint16_t mask);
/* CMD_MUTE_AUDIBLE: every track's sequencer mute = its bit; no project write.
 * Returns how many tracks changed (0: nothing to refresh). */
int composer_seq_mute_sync(seq_t *seq, uint16_t inaudible_mask);

/* STEP helpers. */
#define COMPOSER_STEP_HELD_ROWS 4  /* VELOCITY, CHANCE, RATCHET, NUDGE */

int composer_step_ticks_per_col(int zoom);
int composer_autom_length_move(int length, int delta_bars);
int composer_step_page_count(const composer_ui_state_t *st,
                             const proj_pattern_t *pat);

/* Recording & 16-level Undo/Redo helpers. */
enum {
    REC_QUANT_OFF = 0,
    REC_QUANT_32,
    REC_QUANT_16,
    REC_QUANT_16T,
    REC_QUANT_8,
    REC_QUANT_COUNT
};

void composer_undo_init(void);
void composer_undo_attach(struct engine *eng, seq_t *seq, struct fx *fx);
void composer_undo_set_clock(uint32_t (*now_ms)(void));
void composer_undo_push(int track, int pat_idx, const proj_pattern_t *before,
                        uint32_t group_id, const char *label);
/* Snapshot a track's project meta + live engine/seq/FX state, or the
 * project header/sections/song/macros.  Push BEFORE the edit. */
void composer_undo_push_track(int track, uint32_t group_id, const char *label);
void composer_undo_push_global(uint32_t group_id, const char *label);
/* Optional app state that lives outside proj_track_t/engine/seq/fx, e.g. the
 * prepared track-compressor params.  The blob is copied at push and handed
 * back at restore; `size` must be <= 96. */
typedef void (*composer_undo_extra_get_fn)(int track, void *out, size_t cap);
typedef void (*composer_undo_extra_set_fn)(int track, const void *in, size_t size);
void composer_undo_set_track_extra(composer_undo_extra_get_fn get,
                                   composer_undo_extra_set_fn set,
                                   size_t size);
/* Optional master-FX accessors (app supplies fx_global_values/set).  Kept as
 * callbacks so mapping.c has no link dependency on fx_global.c in host
 * tests.  get returns the value count, or 0 when FX is unavailable. */
#define COMPOSER_UNDO_FX_MAX 64
typedef int (*composer_undo_fx_get_fn)(float *out, int cap);
typedef int (*composer_undo_fx_set_fn)(const float *v, int n, float bpm);
void composer_undo_set_fx_io(composer_undo_fx_get_fn get,
                             composer_undo_fx_set_fn set);
int composer_undo_apply(proj_project_t *proj, int *out_track,
                        char *out_label, size_t label_cap);
int composer_redo_apply(proj_project_t *proj, int *out_track,
                        char *out_label, size_t label_cap);
int composer_undo_count(void);
int composer_redo_count(void);

uint32_t composer_rec_quantise_grid_ticks(uint8_t rec_quantise);
const char *composer_rec_quantise_name(uint8_t rec_quantise);
void composer_rec_quantise_tick(uint32_t raw_tick, uint32_t pat_len,
                                uint8_t rec_quantise,
                                uint32_t *out_tick, int8_t *out_micro);
void composer_rec_replace_sweep(proj_pattern_t *pat, uint32_t from_tick,
                                uint32_t to_tick, uint32_t pat_len);
int composer_rec_live_note_on(const composer_ui_state_t *st, proj_pattern_t *pat,
                              uint32_t rel_tick,
                              uint8_t pitch, uint8_t vel,
                              uint32_t *out_note_tick);
int composer_rec_live_note_off(proj_pattern_t *pat, uint32_t start_note_tick,
                               uint8_t pitch, uint32_t dur_ticks);
uint32_t composer_rec_looper_finish(composer_ui_state_t *st,
                                    proj_pattern_t *pat, uint32_t end_tick);

/* AUTOM mode helpers. */
enum {
    AUTOM_MENU_MUTE = 0,
    AUTOM_MENU_CLEAR,
    AUTOM_MENU_DELETE,
    AUTOM_MENU_COPY,
    AUTOM_MENU_PASTE,
    AUTOM_MENU_DEFAULT,
    AUTOM_MENU_LOCK,
    AUTOM_MENU_COUNT
};

int composer_autom_dest_count(int track_type);
int composer_autom_dest_at(int track_type, int idx, int *out_kind,
                           uint16_t *out_addr, const char **out_name);
int composer_autom_find_dest_idx(int track_type, int kind, uint16_t addr);
const char *composer_autom_dest_label(int track_type, int kind, uint16_t addr,
                                      char *buf, size_t cap);
void composer_autom_format_val(int track_type, int kind, uint16_t addr,
                               float norm, char *buf, size_t cap);
proj_lane_t *composer_autom_ensure_lane(composer_ui_state_t *st,
                                        proj_pattern_t *pat);
/* The AUTOM grid follows the selected lane's RES: ticks per pad column
 * (an unused lane shows the 1/16 default). */
int composer_autom_col_ticks(const composer_ui_state_t *st,
                             const proj_pattern_t *pat);
int composer_autom_page_count(const composer_ui_state_t *st,
                              const proj_pattern_t *pat);
/* "1/16" etc. for a lane RES value (0 = the 1/16 default). */
const char *composer_autom_res_name(int res);
/* Step a lane's RES by `delta` (+ = coarser).  The finest grid is limited so
 * one pass over the pattern fits the lane's event store.  Returns the new
 * res. */
int composer_autom_res_step(proj_lane_t *lane, uint32_t pat_len, int delta);
/* The finest RES (1..PROJ_LANE_RES_COUNT) whose grid still fits the lane's
 * events over `pat_len` ticks. */
int composer_autom_res_finest(uint32_t pat_len);
void composer_autom_sync_view(composer_ui_state_t *st, const proj_pattern_t *pat,
                              uint32_t play_tick);
/* Pad row (0 top .. 7 bottom) <-> lane value for a destination kind. */
float composer_autom_row_value(int kind, int row);
int composer_autom_value_row(int kind, float v);
/* STEP lane colour 0..7 (LED scale 0..64). */
void composer_lane_colour(int lane, uint8_t rgb[3]);
int composer_autom_tap_pad(composer_ui_state_t *st, proj_pattern_t *pat,
                           int col, int row, int delete_held);
int composer_autom_draw_ramp(composer_ui_state_t *st, proj_pattern_t *pat,
                             int col_a, int row_a, int col_b, int row_b);
/* The lane menu may materialise an empty lane when MUTE is turned; until
 * then the cell says NO DATA. */
#define COMPOSER_HAS_AUTOM_LANE_MENU 1
proj_lane_t *composer_autom_menu_lane(composer_ui_state_t *st,
                                      proj_pattern_t *pat);
/* A lane value 0..1 -> the curve bar height in px (4..107).  No event
 * (or a value outside 0..1) returns 0: the column stays empty. */
int composer_autom_curve_h(float pv);

int composer_autom_fine_adjust(composer_ui_state_t *st, proj_pattern_t *pat,
                               int col, float norm_val);
int composer_autom_lane_delete_all_patterns(proj_project_t *proj, int track,
                                            int lane_idx);
int composer_autom_lane_copy(const proj_lane_t *src, proj_lane_t *clipboard);
int composer_autom_lane_paste(proj_lane_t *dst, const proj_lane_t *clipboard);

/* Track / drum palettes & unified 20x8 pad-LED renderer (0..64 channel scale). */
void composer_track_colour(int track, uint8_t rgb[3]);
void composer_drum_lane_colour(int lane, uint8_t rgb[3]);
void composer_render_leds(const composer_ui_state_t *st, uint8_t rgb[8][20][3]);

/* K1 knob wake state machine (all 15 knobs).
 * A resting knob earns its wake from movement: >= 3 same-direction steps
 * within 350 ms; it stays awake for 1200 ms after the last accepted step. */
enum {
    COMPOSER_KNOB_WAKE_WIN_MS = 350u,
    COMPOSER_KNOB_HOLD_MS = 1200u
};

typedef struct {
    uint8_t  awake;
    int8_t   pending_dir;
    uint8_t  pending_steps;
    uint32_t first_step_ms;
    uint32_t last_active_ms;
    int8_t   last_dir;         /* direction of the last accepted step */
    uint8_t  rev_seen;         /* an opposite step was seen recently ... */
    uint32_t rev_ms;           /* ... at this time (oscillation = jitter) */
    uint8_t  woke;             /* 1 when this poll woke the knob */
} composer_knob_wake_t;

typedef struct {
    uint32_t wake_by_steps[15];
    int8_t   last_knob;        /* 0..14, or -1 if none yet */
} composer_knob_wake_stats_t;

/* The Shift map for the five screen keys, one table.  A short
 * Shift+NEXT pages like Shift+A/B.  LAUNCH is on right button 2 (Patterns). */
typedef enum {
    COMPOSER_SKEY_HL_PREV = 0,
    COMPOSER_SKEY_HL_NEXT,
    COMPOSER_SKEY_PAGE_PREV,
    COMPOSER_SKEY_PAGE_NEXT,
    COMPOSER_SKEY_TRANSPORT,
    COMPOSER_SKEY_TAP_TEMPO
} composer_skey_action_t;

/* key: 0 = A, 1 = B, 2 = PLAY, 3 = PREV, 4 = NEXT. */
#define COMPOSER_HAS_SHIFT_MAP 1
composer_skey_action_t composer_skey_action(int key, int shift);

void composer_knob_wake_init(composer_knob_wake_t w[15]);
void composer_knob_wake_stats_init(composer_knob_wake_stats_t *st);
void composer_knob_wake_record(composer_knob_wake_stats_t *st, int knob);
/* The 0x42 layout predates the knob-touch removal: the retired touch/stuck
 * words stay zero, and bit 30 (touch enabled) is always zero. */
void composer_knob_wake_pack_0x42(const composer_knob_wake_stats_t *st,
                                  volatile uint32_t out_misc[4]);

/* Encoder Rule E item classification shared across modes and host tests.
 * Matches ui_param_kind_t values: 0=NUMBER, 1=BOOL, 2=CHOICE, 3=LIST, 4=ACTION. */
typedef enum {
    COMPOSER_ITEM_NUMBER = 0,
    COMPOSER_ITEM_BOOL   = 1,
    COMPOSER_ITEM_CHOICE = 2,
    COMPOSER_ITEM_LIST   = 3,
    COMPOSER_ITEM_ACTION = 4
} composer_item_kind_t;

int composer_nav_row_count(const composer_ui_state_t *st, int track_type);
composer_item_kind_t composer_nav_item_kind(const composer_ui_state_t *st,
                                            int track_type, int hl);

/* Map the UI command ops (ui_cmd.h) onto a cmd_ring_t.
 * `user` is (cmd_ring_t *). Returns 0 on success, -1 on invalid op/args or full ring. */
int composer_ui_cmd_sink(void *user, int op, int a, int b, int c_flag, float value);

#endif
