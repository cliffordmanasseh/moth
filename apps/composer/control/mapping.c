#include "mapping.h"
#include "rt/tempo.h"
#include "engine/engines/drums2_models.h"
#include "rt/fastmath.h"
#include "ui_cmd.h"
#include "rt/cmd.h"
#include "model/autom.h"
#include "model/boundary.h"
#include "model/session.h"
#include "engine/engine.h"
#include "engine/dsp_filter.h"
#include "engine/engines/fm.h"
#include "engine/engines/wavetable.h"
#include "engine/engines/sample.h"
#include "fx/fx.h"
#include "fx/fx_params.h"
#include "seq/lane.h"
#include <math.h>
#include <stdatomic.h>
#include <stddef.h>
#include "ui/ui_fmt.h"
#include <string.h>

static const uint8_t s_drum_notes[16] = {
    36, 38, 42, 46, 35, 37, 39, 40, 41, 43, 44, 45, 47, 48, 49, 50
};

static const uint8_t s_track_palette[16][3] = {
    {64, 16,  0}, {64, 40,  0}, {64, 60,  0}, {32, 64,  0},
    { 0, 64, 16}, { 0, 64, 48}, { 0, 48, 64}, { 0, 16, 64},
    {32,  0, 64}, {64,  0, 48}, {64,  0, 16}, {48, 24,  0},
    {24, 48,  0}, { 0, 48, 24}, { 0, 24, 48}, {36, 12, 56}
};

static const char *const s_mode_names[UI_MODE_COUNT] = {
    "STEP", "AUTOM", "SESSION", "MIX", "SOUND", "FILTER", "SONG",
    /* the five settings pages (col 18 R1..R5). */
    "MIDI", "SYNC", "REC SET", "DISPLAY", "SYSTEM"
};

static float clamp01(float x)
{
    if (!(x >= 0.0f)) return 0.0f;   /* also maps NaN ("no value") to 0 */
    if (x > 1.0f) return 1.0f;
    return x;
}

static void set_rgb(uint8_t dst[3], uint8_t r, uint8_t g, uint8_t b)
{
    dst[0] = r;
    dst[1] = g;
    dst[2] = b;
}

static void scale_rgb(uint8_t dst[3], const uint8_t src[3], int num, int den)
{
    for (int i = 0; i < 3; i++) {
        int v = ((int)src[i] * num + den / 2) / den;
        if (v < 0) v = 0;
        if (v > 64) v = 64;
        dst[i] = (uint8_t)v;
    }
}

void composer_mode_enter(composer_ui_state_t *st, int mode)
{
    if (!st) return;
    st->mode = mode;
    st->page = 0;
    st->page_count = 0;
    st->step_first = 0;
}

void composer_ui_state_init(composer_ui_state_t *st)
{
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->mode = UI_MODE_STEP;
    st->track = 0;
    st->track_type = 0;
    st->page = 0;
    st->page_count = 1;
    st->step_zoom = 3;
    st->step_held_row = -1;
    st->step_view_row = -1;
    st->step_held_col = -1;
    st->step_drum_vel_lane = -1;
    st->step_playhead_col = -1;
    st->autom_held_row = -1;
    st->autom_held_col = -1;
    st->autom_playhead_col = -1;
    memset(st->autom_col_row, 0xFF, sizeof st->autom_col_row);
    for (int i = 0; i < 16; i++) {
        st->track_vol[i] = (uint8_t)(PROJ_LEVEL_DEFAULT / MIX_LEVEL_FULL *
                                     127.0f + 0.5f);
    }
}

int composer_track_select(int col, int row)
{
    if (row < 0 || row > 7) return -1;
    if (col == 16) return row;
    if (col == 17) return 8 + row;
    return -1;
}

/* Side columns: col 18 is record, the five settings pages and FX. */
static const ui_side_slot_t s_side_col18[8] = {
    { UI_COL_DEST_REC,        -1,              "REC"      },  /* 18/R0 */
    { UI_COL_DEST_MODE,       UI_MODE_MIDI,    "MIDI"     },  /* 18/R1 */
    { UI_COL_DEST_MODE,       UI_MODE_SYNC,    "SYNC"     },  /* 18/R2 */
    { UI_COL_DEST_MODE,       UI_MODE_RECSETUP, "REC SET" },  /* 18/R3 */
    { UI_COL_DEST_MODE,       UI_MODE_DISPLAY, "DISPLAY"  },  /* 18/R4 */
    { UI_COL_DEST_MODE,       UI_MODE_SYSTEM,  "SYSTEM"   },  /* 18/R5 */
    { UI_COL_DEST_OV_FX,      -1,              "FX"       },  /* 18/R6 */
    { UI_COL_DEST_NONE,       -1,              ""         }   /* 18/R7 spare */
};

static const ui_side_slot_t s_side_col19[8] = {
    { UI_COL_DEST_MODE,        UI_MODE_STEP,    "STEP"     },
    { UI_COL_DEST_MODE,        UI_MODE_SOUND,   "SOUND"    },
    { UI_COL_DEST_MODE,        UI_MODE_FILTER,  "FILTER"   },
    { UI_COL_DEST_OV_MOD,      -1,              "MOD"      },
    { UI_COL_DEST_MODE,        UI_MODE_AUTOM,   "AUTOM"    },
    { UI_COL_DEST_MODE,        UI_MODE_MIX,     "MIX"      },
    { UI_COL_DEST_MODE,        UI_MODE_SESSION, "SESSION"  },
    { UI_COL_DEST_MODE,        UI_MODE_SONG,    "SONG"     }
};

/* The metronome click is on while the transport runs and METRO PLAY is set,
 * or while a recording pass runs and METRO REC is set.  main.c's loop and the
 * SETTINGS rows share this one expression (settings rows -> live behaviour). */
int composer_metronome_active(int playing, int recording, uint8_t flags)
{
    return ((playing && (flags & 1u)) || (recording && (flags & 2u))) ? 1 : 0;
}

composer_rec_press_t composer_rec_pad_toggle(composer_ui_state_t *st,
                                             int playing)
{
    if (!st) return COMPOSER_REC_PRESS_NONE;
    if (st->rec_count_in_remaining > 0u) {
        st->rec_count_in_remaining = 0u;
        st->rec_armed = 0u;
        return COMPOSER_REC_PRESS_CANCEL_COUNT_IN;
    }
    if (!playing) st->step_rec_active = 0;
    st->rec_armed = (uint8_t)!st->rec_armed;
    return st->rec_armed ? COMPOSER_REC_PRESS_ARMED
                         : COMPOSER_REC_PRESS_DISARMED;
}

int composer_fx_pad_toggle(int *open_flag)
{
    if (!open_flag) return 0;
    *open_flag = !*open_flag;
    return *open_flag;
}

int composer_side_slot(int col, int row, ui_side_slot_t *out)
{
    ui_side_slot_t s;

    if (row < 0 || row > 7 || (col != 18 && col != 19)) return -1;
    s = (col == 18) ? s_side_col18[row] : s_side_col19[row];
    if (out) *out = s;
    return 0;
}

const char *composer_mode_name(int mode)
{
    if (mode < 0 || mode >= UI_MODE_COUNT) return "STEP";
    return s_mode_names[mode];
}

int composer_is_drum_track(int track_type)
{
    return track_type == ENGINE_ID_DRUMS2;
}

int composer_is_sample_track(int track_type)
{
    return track_type == ENGINE_ID_SAMPLE;
}

int composer_picker_engine_count(void)
{
    return engine_type_count();
}

int composer_picker_engine_at(int picker_idx)
{
    if (picker_idx < 0 || picker_idx >= engine_type_count()) return 0;
    return picker_idx;
}

int composer_picker_engine_index(int engine_idx)
{
    if (engine_idx < 0 || engine_idx >= engine_type_count()) return 0;
    return engine_idx;
}

const char *composer_engine_display_name(int engine_idx)
{
    const engine_vtable_t *vt = engine_type(engine_idx);

    /* The drum engine is labelled DRUMS (its table name is drums2). */
    if (vt && vt->name && strcmp(vt->name, "drums2") == 0) return "drums";
    return engine_type_name(engine_idx);
}

int composer_scale_type_chromatic(void)
{
    int i = seq_scale_type_find("chromatic");

    return i >= 0 ? i : 0;
}

/* The sequencer always boots on CHROMATIC.  A project's saved scale
 * still applies when the project is loaded from PROJECT. */
void composer_boot_scale(seq_scale_t *scale)
{
    if (!scale) return;
    seq_scale_init(scale, 0, composer_scale_type_chromatic());
}

int composer_scale_apply(proj_project_t *p, int root, int type)
{
    int cnt = seq_scale_type_count();

    if (cnt < 1) return -1;
    root = ((root % 12) + 12) % 12;
    type = ((type % cnt) + cnt) % cnt;
    if (p) {
        p->scale_root = (uint8_t)root;
        p->scale_type = (uint8_t)type;
    }
    return type;
}

int composer_scale_pad_note(const seq_scale_t *scale, int octave,
                            int col, int row)
{
    int deg, note;

    if (col < 0 || col > 15 || row < 0 || row > 7) return -1;
    if (octave < 0) octave = 0;
    if (octave > 8) octave = 8;
    deg = col + (7 - row) * 3;
    note = (octave + 1) * 12 + seq_scale_degree(scale, deg);
    if (note < 0 || note > 127) return -1;
    return note;
}

int composer_scale_pad_class(const seq_scale_t *scale, int octave,
                             int col, int row)
{
    int note = composer_scale_pad_note(scale, octave, col, row);
    int root;

    if (note < 0) return 0;
    root = scale ? (int)(scale->root % 12u) : 0;
    if (note % 12 == root) return 2;
    if (!scale || seq_scale_is_note(scale, note)) return 1;
    return 0;
}

int composer_keys_drum_lane_for_note(int note)
{
    for (int i = 0; i < 16; i++) {
        if ((int)s_drum_notes[i] == note) return i;
    }
    return -1;
}

int composer_mix_select_pad_track(int row, int col)
{
    if (row != 2 || col < 0 || col >= PROJ_TRACKS) return -1;
    return col;
}

float composer_mix_fader_level_for_row(int row)
{
    switch (row) {
    case 4:  return 1.00f;
    case 5:  return 0.75f;
    case 6:  return 0.50f;
    case 7:  return 0.25f;
    default: return -1.0f;
    }
}

int composer_mix_track_audible(uint16_t mute_mask, uint16_t solo_mask,
                               uint16_t mom_mute_mask, int track)
{
    uint16_t bit, eff_mute;

    if (track < 0 || track > 15) return 0;
    bit = (uint16_t)(1u << track);
    if (solo_mask != 0 && (solo_mask & bit) == 0) return 0;
    eff_mute = (uint16_t)(mute_mask ^ mom_mute_mask);
    return (eff_mute & bit) == 0;
}

int composer_tap_tempo_step(uint32_t taps_ms[4], uint8_t *count,
                            uint32_t now_ms, float *out_bpm)
{
    uint32_t dt;
    uint8_t n;

    if (!taps_ms || !count) return -1;
    n = *count;
    dt = (n > 0u) ? (now_ms - taps_ms[n - 1u]) : 3000u;
    if (n == 0u || dt > 2000u) {
        taps_ms[0] = now_ms;
        *count = 1u;
        return 0;
    }
    if (dt < 50u) return -1;
    if (n < 4u) {
        taps_ms[n++] = now_ms;
    } else {
        taps_ms[0] = taps_ms[1];
        taps_ms[1] = taps_ms[2];
        taps_ms[2] = taps_ms[3];
        taps_ms[3] = now_ms;
    }
    *count = n;
    if (out_bpm) {
        uint32_t span = taps_ms[n - 1u] - taps_ms[0];
        float avg_ms = (float)span / (float)(n - 1u);
        float bpm = avg_ms > 0.0f ? (60000.0f / avg_ms) : 120.0f;
        bpm = moth_tempo_clamp(bpm);
        *out_bpm = bpm;
    }
    return 1;
}

float composer_tempo_nudge(float current_bpm, float delta_bpm)
{
    float b = current_bpm + delta_bpm;

    if (b < 20.0f) b = 20.0f;
    if (b > 300.0f) b = 300.0f;
    return b;
}

uint16_t composer_mute_mask_next(uint16_t current, uint16_t mask, int mode)
{
    if (mode == 1) return (uint16_t)(current | mask);
    if (mode == 2) return (uint16_t)(current & (uint16_t)~mask);
    return mask;
}

int composer_mute_mask_apply(proj_project_t *proj, seq_t *seq, uint16_t mask)
{
    int changed = 0;

    if (!proj) return 0;
    for (int t = 0; t < PROJ_TRACKS; t++) {
        uint8_t bit = (uint8_t)((mask >> t) & 1u);

        if (proj->track[t].muted == bit) continue;
        proj->track[t].muted = bit;
        if (seq) seq_set_mute(seq, t, bit);
        changed++;
    }
    return changed;
}

int composer_seq_mute_sync(seq_t *seq, uint16_t inaudible_mask)
{
    int changed = 0;

    if (!seq) return 0;
    for (int t = 0; t < PROJ_TRACKS; t++) {
        uint8_t m = (uint8_t)((inaudible_mask >> t) & 1u);

        if (seq->track[t].cfg.mute == m) continue;
        seq_set_mute(seq, t, m);
        changed++;
    }
    return changed;
}

void composer_track_colour(int track, uint8_t rgb[3])
{
    if (!rgb) return;
    if (track < 0 || track > 15) {
        set_rgb(rgb, 16, 16, 16);
        return;
    }
    set_rgb(rgb, s_track_palette[track][0], s_track_palette[track][1],
            s_track_palette[track][2]);
}

static void render_side_columns(const composer_ui_state_t *st,
                                uint8_t rgb[8][20][3])
{
    for (int t = 0; t < 16; t++) {
        int r = t & 7;
        int c = 16 + (t >> 3);
        const uint8_t *tc = s_track_palette[t];
        int audible = composer_mix_track_audible(st->mix_mute_mask,
                                                 st->mix_solo_mask,
                                                 st->mix_mom_mute_mask, t);
        int sounding = ((st->track_sounding_mask >> t) & 1u) != 0;

        if (!audible && t == st->track) {
            /* The selection must stay visible on a muted (or non-soloed)
             * track: dim white, not the muted track colour (BUG_HUNT 45). */
            set_rgb(rgb[r][c], 24, 24, 24);
        } else if (!audible) {
            scale_rgb(rgb[r][c], tc, 3, 20); /* muted = 15% */
        } else if (t == st->track) {
            if ((st->rec_recording || st->rec_count_in_remaining > 0u) &&
                st->blink_phase) {
                set_rgb(rgb[r][c], 64, 0, 0);
            } else if (st->rec_armed && !st->rec_recording &&
                       !st->step_rec_active) {
                set_rgb(rgb[r][c], 48, 8, 8);
            } else if (st->step_rec_active && st->blink_phase) {
                set_rgb(rgb[r][c], 64, 16, 16);
            } else {
                set_rgb(rgb[r][c], 64, 64, 64); /* selected = full white */
            }
        } else if (sounding) {
            set_rgb(rgb[r][c], tc[0], tc[1], tc[2]);
        } else {
            scale_rgb(rgb[r][c], tc, 1, 2);
        }
    }

    for (int r = 0; r < 8; r++) {
        for (int col = 18; col <= 19; col++) {
            ui_side_slot_t slot;
            int active = 0;

            if (composer_side_slot(col, r, &slot) != 0) continue;
            if (slot.kind == UI_COL_DEST_NONE) {
                /* The settings pads and the spare 18/R7 pad are
                 * empty in this branch: dark and inert. */
                set_rgb(rgb[r][col], 0, 0, 0);
                continue;
            }
            if (slot.kind == UI_COL_DEST_REC) {
                /* Arm is visible on every screen. */
                if ((st->rec_recording || st->rec_count_in_remaining > 0u) &&
                    st->blink_phase) {
                    set_rgb(rgb[r][col], 64, 0, 0);
                } else if (st->rec_recording ||
                           st->rec_count_in_remaining > 0u) {
                    set_rgb(rgb[r][col], 32, 0, 0);
                } else if (st->rec_armed || st->step_rec_active) {
                    set_rgb(rgb[r][col], 20, 2, 2);
                } else {
                    set_rgb(rgb[r][col], 14, 18, 22);
                }
                continue;
            }
            if (st->active_col_ov != UI_COL_DEST_NONE) {
                active = ((uint8_t)slot.kind == st->active_col_ov);
            } else {
                active = (slot.kind == UI_COL_DEST_MODE &&
                          (int)slot.mode == st->mode);
            }
            if (active) {
                set_rgb(rgb[r][col], 64, 64, 64);
            } else {
                set_rgb(rgb[r][col], 14, 18, 22);
            }
        }
    }
}

static void render_mix_leds(const composer_ui_state_t *st,
                            uint8_t rgb[8][20][3])
{
    for (int c = 0; c < 16; c++) {
        const uint8_t *tc = s_track_palette[c];
        uint16_t bit = (uint16_t)(1u << c);
        int muted = (st->mix_mute_mask & bit) != 0;
        int staged = (st->mix_staged_mute_mask & bit) != 0;
        int solo = (st->mix_solo_mask & bit) != 0;
        int mom = (st->mix_mom_mute_mask & bit) != 0;
        int audible = composer_mix_track_audible(st->mix_mute_mask,
                                                 st->mix_solo_mask,
                                                 st->mix_mom_mute_mask, c);
        int bars = (st->track_vol[c] * 4 + 63) / 127;
        if (st->track_vol[c] > 0 && bars < 1) bars = 1;
        if (bars > 4) bars = 4;

        /* Row 0: mute (Shift+tap staged blinks) */
        if (staged) {
            if (st->blink_phase) set_rgb(rgb[0][c], 64, 64, 64);
            else set_rgb(rgb[0][c], 48, 24, 0);
        } else if (muted) {
            scale_rgb(rgb[0][c], tc, 3, 20);
        } else {
            scale_rgb(rgb[0][c], tc, 1, 2);
        }

        /* Row 1: solo */
        if (solo) set_rgb(rgb[1][c], 64, 48, 0);
        else set_rgb(rgb[1][c], 6, 6, 3);

        /* Row 2: track select (tap focuses the track).  Dim in the track
         * colour; the selected track keeps the bright red marker. */
        if (c == st->track) set_rgb(rgb[2][c], 64, 4, 4);
        else scale_rgb(rgb[2][c], tc, 1, 4);

        /* Row 3: momentary mute */
        if (mom) set_rgb(rgb[3][c], 64, 64, 64);
        else set_rgb(rgb[3][c], 6, 6, 6);

        /* Rows 4..7: fader / meter (row 7 low .. row 4 high) */
        for (int r = 4; r <= 7; r++) {
            int level_idx = 8 - r; /* 1..4 from bottom to top */
            if (level_idx <= bars) {
                if (!audible) {
                    scale_rgb(rgb[r][c], tc, 3, 20);
                } else if (c == st->track && level_idx == bars) {
                    set_rgb(rgb[r][c], 64, 64, 64);
                } else if (((st->track_sounding_mask >> c) & 1u) &&
                           level_idx == bars) {
                    set_rgb(rgb[r][c], 64, 64, 64);
                } else {
                    scale_rgb(rgb[r][c], tc, 3, 4);
                }
            } else {
                set_rgb(rgb[r][c], 3, 3, 3);
            }
        }
    }
}

int composer_step_ticks_per_col(int zoom)
{
    static const int s_zoom_ticks[7] = { 3, 6, 12, 24, 48, 96, 384 };

    if (zoom < 0) zoom = 0;
    if (zoom > 6) zoom = 6;
    return s_zoom_ticks[zoom];
}

int composer_autom_length_move(int length, int delta_bars)
{
    int nl;

    if (delta_bars > 16) delta_bars = 16;
    if (delta_bars < -16) delta_bars = -16;
    nl = length + delta_bars * (int)PROJ_BAR_TICKS;
    if (nl < (int)PROJ_STEP_TICKS) nl = (int)PROJ_STEP_TICKS;
    if (nl > 16 * (int)PROJ_BAR_TICKS) nl = 16 * (int)PROJ_BAR_TICKS;
    return nl;
}

int composer_step_page_count(const composer_ui_state_t *st,
                             const proj_pattern_t *pat)
{
    int step_ticks = composer_step_ticks_per_col(st ? (int)st->step_zoom : 3);
    uint32_t pticks = (uint32_t)step_ticks * 16u;
    uint32_t len = (pat && pat->length > 0u) ? pat->length : 384u;
    int pages = (int)((len + pticks - 1u) / pticks);

    return pages > 0 ? pages : 1;
}

/* ----------------------------------------------------- Undo & Record --- */

/* Undo core: a 32-entry ring of typed snapshots.
 *
 *  - PATTERN: the old project pattern (the original behaviour).
 *  - TRACK:   project track metadata + the engine track state + the
 *             sequencer track config + the FX send block.  Covers mixer,
 *             sound parameters, engine choice, generator choice/params and
 *             track FX amount (the caller supplies the extra comp state via
 *             the project mirror).
 *  - GLOBAL:  tempo/scale/header, sections, song and the four macros.
 *
 * The live engine/seq/fx pointers are attached once at boot.  The core never
 * runs in the audio callback.  Group ids coalesce a knob sweep; without a
 * group id a same-track edit inside COMPOSER_UNDO_COALESCE_MS is folded into
 * the previous entry. */
#define COMPOSER_UNDO_CAP 32
#define COMPOSER_UNDO_COALESCE_MS 350u

enum {
    U3_UNDO_PATTERN = 0,
    U3_UNDO_TRACK = 1,
    U3_UNDO_GLOBAL = 2
};

/* User-editable subset of engine_track_t.  Live audio-ISR fields (active,
 * render_active, filt.comb.line/dirty, filt_held, filt_key_notes, mod_on,
 * params_eff, mod_volume/pan, gain ramps) are NEVER copied back on undo. */
typedef struct {
    uint8_t valid;
    uint8_t type;
    uint8_t polyphony;
    uint8_t polyphony_base;
    float volume;
    float pan;
    float params[ENGINE_MAX_PARAMS];
} u3_eng_track_snap_t;

typedef struct {
    uint8_t meta[offsetof(proj_track_t, pattern)];
    u3_eng_track_snap_t eng;
    seq_track_cfg_t cfg;
    /* The whole per-track MOD setup (pins, LFOs, ENVs, STEP, RAND): a
     * preset load imports all of it, so its undo must restore all of it. */
    mod_track_preset_t mod;
    /* Base send levels only; audio-ISR-owned *_mod fields stay live. */
    float send_a;
    float send_b;
    float send_c;
    uint8_t post_fader;
    uint8_t send_pad[3];
    /* The FILTER page values live on the project, not on the track; include
     * them so a FILTER RANDOMIZE (or any filter edit) is undoable too. */
    proj_filter_t filter;
    uint8_t extra[COMPOSER_UNDO_TRACK_EXTRA_MAX];
} u3_track_state_t;

/* A track snapshot shares the slot union with a pattern; it must not make
 * the undo ring (project SDRAM) any larger. */
_Static_assert(sizeof(u3_track_state_t) <= sizeof(proj_pattern_t),
               "track undo state fits in the pattern-sized undo slot");

typedef struct {
    uint16_t version;
    float tempo;
    uint8_t scale_root, scale_type, ts_num, ts_den;
    uint8_t launch, count_in, rec_quantise, metronome_flags, metronome_level;
    /* The audio-owned master-FX value array.  Snapshotted so FX
     * parameter edits and APPLY ALL are undoable like project edits. */
    float fx[COMPOSER_UNDO_FX_MAX];
    uint8_t fx_count;
} u3_global_state_t;

typedef union {
    proj_pattern_t pat;
    u3_track_state_t track;
    u3_global_state_t global;
} u3_data_t;

typedef struct {
    uint8_t used;
    uint8_t kind;
    uint8_t track;
    uint8_t pat_idx;
    uint32_t group_id;
    uint32_t stamp_ms;
    char label[24];
    uint8_t extra_pages;
    int16_t extra_idx[SEQ_LANE_MAX_PAGES - 1];
    u3_data_t d;
} composer_undo_slot_t;

typedef struct {
    composer_undo_slot_t slots[COMPOSER_UNDO_CAP];
    uint8_t ring_start;
    uint8_t undo_len;
    uint8_t redo_len;
    uint8_t pad;
} composer_undo_ring_t;

#if defined(__arm__)
#define U3_PROJ_SDRAM __attribute__((section(".project_bss"), aligned(16)))
#else
#define U3_PROJ_SDRAM
#endif

#define U3_UNDO_EXTRA_PAGES 64

static composer_undo_ring_t g_u3_undo U3_PROJ_SDRAM;
static u3_data_t s_u3_swap_tmp U3_PROJ_SDRAM;
static seq_lane_page_t s_u3_pages[U3_UNDO_EXTRA_PAGES] U3_PROJ_SDRAM;
static uint8_t s_u3_page_used[U3_UNDO_EXTRA_PAGES];
static struct engine *s_u3_engine;
static composer_undo_fx_get_fn s_u3_fx_get;
static composer_undo_fx_set_fn s_u3_fx_set;
static seq_t *s_u3_seq;
static struct fx *s_u3_fx;
static uint32_t (*s_u3_now)(void);
static composer_undo_extra_get_fn s_u3_extra_get;
static composer_undo_extra_set_fn s_u3_extra_set;
static size_t s_u3_extra_size;

/* Exclusion between main loop and PendSV (0xF0) for the undo ring.
 * On MK66, BASEPRI_MAX=0xF0 masks only PendSV while leaving audio DMA (0x60),
 * SysTick (0x20), UART4 (0x40), USB (0x70) and PORTE (0x80) unmasked, and
 * restoring the previous BASEPRI is nesting-safe inside app_sd.c's mask.
 * On host/sim, an atomic spinlock enables concurrent multi-thread tests. */
#if defined(__arm__) && !defined(SIM_BUILD)
static inline uint32_t u3_undo_lock(void)
{
    uint32_t prev;

    __asm volatile("mrs %0, basepri" : "=r"(prev) :: "memory");
    __asm volatile("msr basepri_max, %0" :: "r"(0xF0u) : "memory");
    __asm volatile("dsb 0xf" ::: "memory");
    return prev;
}

static inline void u3_undo_unlock(uint32_t prev)
{
    __asm volatile("msr basepri, %0" :: "r"(prev) : "memory");
    __asm volatile("dsb 0xf" ::: "memory");
}
#else
static atomic_flag s_u3_undo_flag = ATOMIC_FLAG_INIT;

static inline uint32_t u3_undo_lock(void)
{
    while (atomic_flag_test_and_set_explicit(&s_u3_undo_flag,
                                             memory_order_acquire)) {
    }
    return 0u;
}

static inline void u3_undo_unlock(uint32_t prev)
{
    (void)prev;
    atomic_flag_clear_explicit(&s_u3_undo_flag, memory_order_release);
}
#endif

void composer_undo_attach(struct engine *eng, seq_t *seq, struct fx *fx)
{
    uint32_t lk = u3_undo_lock();

    s_u3_engine = eng;
    s_u3_seq = seq;
    s_u3_fx = fx;
    u3_undo_unlock(lk);
}


void composer_undo_set_fx_io(composer_undo_fx_get_fn get,
                             composer_undo_fx_set_fn set)
{
    uint32_t lk = u3_undo_lock();

    s_u3_fx_get = get;
    s_u3_fx_set = set;
    u3_undo_unlock(lk);
}

void composer_undo_set_clock(uint32_t (*now_ms)(void))
{
    uint32_t lk = u3_undo_lock();

    s_u3_now = now_ms;
    u3_undo_unlock(lk);
}

void composer_undo_set_track_extra(composer_undo_extra_get_fn get,
                                   composer_undo_extra_set_fn set,
                                   size_t size)
{
    uint32_t lk = u3_undo_lock();

    /* A blob that does not fit is not snapshotted at all: a clamped size
     * made the app's get/set refuse it, so nothing was ever restored. */
    s_u3_extra_get = get;
    s_u3_extra_set = set;
    s_u3_extra_size = size <= sizeof(((u3_track_state_t *)0)->extra) ? size : 0u;
    u3_undo_unlock(lk);
}

static uint32_t u3_now_ms(void)
{
    return s_u3_now ? s_u3_now() : 0u;
}

static void u3_copy_label(char *dst, size_t cap, const char *src)
{
    size_t i = 0;

    if (!dst || cap == 0u) return;
    if (!src) src = "EDIT";
    for (; src[i] && i + 1u < cap; i++) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

static int u3_page_alloc(void)
{
    for (int i = 0; i < U3_UNDO_EXTRA_PAGES; i++) {
        if (!s_u3_page_used[i]) {
            s_u3_page_used[i] = 1u;
            return i;
        }
    }
    return -1;
}

static void u3_slot_free_pages(composer_undo_slot_t *slot)
{
    if (!slot) return;
    for (int i = 0; i < (int)slot->extra_pages && i < SEQ_LANE_MAX_PAGES - 1; i++) {
        int idx = (int)slot->extra_idx[i];
        if (idx >= 0 && idx < U3_UNDO_EXTRA_PAGES)
            s_u3_page_used[idx] = 0u;
        slot->extra_idx[i] = -1;
    }
    slot->extra_pages = 0u;
}

static void u3_drop_redo_pages(void)
{
    for (int i = 0; i < (int)g_u3_undo.redo_len; i++) {
        int ri = ((int)g_u3_undo.ring_start + (int)g_u3_undo.undo_len + i) &
                 (COMPOSER_UNDO_CAP - 1);
        u3_slot_free_pages(&g_u3_undo.slots[ri]);
    }
    g_u3_undo.redo_len = 0u;
}

static void u3_capture_pat_cells(const proj_pattern_t *src,
                                 proj_pattern_t *dst,
                                 int16_t extra_idx[SEQ_LANE_MAX_PAGES - 1],
                                 uint8_t *extra_pages)
{
    int steps = (int)src->lanes.steps;
    int npages;

    if (steps < 1) steps = SEQ_LANE_STEPS;
    if (steps > SEQ_LANE_MAX_STEPS) steps = SEQ_LANE_MAX_STEPS;
    npages = (steps + SEQ_LANE_STEPS - 1) / SEQ_LANE_STEPS;

    *dst = *src;
    /* Undo snapshots never own seq/lane.c pool grants directly. */
    dst->lanes.pages = 1u;
    dst->lanes.page_base = -1;
    dst->lanes.grant = 0u;

    for (int l = 0; l < SEQ_LANE_COUNT; l++) {
        for (int s = 0; s < SEQ_LANE_STEPS; s++) {
            const seq_lane_step_t *c = seq_lane_cell_const(&src->lanes, l, s);
            if (c) dst->lanes.step[l][s] = *c;
            else seq_lane_defaults(&dst->lanes.step[l][s]);
        }
    }

    *extra_pages = 0u;
    for (int p = 0; p < SEQ_LANE_MAX_PAGES - 1; p++)
        extra_idx[p] = -1;

    for (int p = 1; p < npages; p++) {
        int pi = u3_page_alloc();
        if (pi < 0) break;
        extra_idx[p - 1] = (int16_t)pi;
        *extra_pages = (uint8_t)p;
        for (int l = 0; l < SEQ_LANE_COUNT; l++) {
            for (int col = 0; col < SEQ_LANE_STEPS; col++) {
                const seq_lane_step_t *c =
                    seq_lane_cell_const(&src->lanes, l, p * SEQ_LANE_STEPS + col);
                if (c) s_u3_pages[pi].cell[l][col] = *c;
                else seq_lane_defaults(&s_u3_pages[pi].cell[l][col]);
            }
        }
    }
}

static composer_undo_slot_t *u3_alloc_slot(void)
{
    int idx;

    if ((int)g_u3_undo.undo_len < COMPOSER_UNDO_CAP) {
        idx = ((int)g_u3_undo.ring_start + (int)g_u3_undo.undo_len) &
              (COMPOSER_UNDO_CAP - 1);
        g_u3_undo.undo_len++;
    } else {
        idx = (int)g_u3_undo.ring_start;
        g_u3_undo.ring_start = (uint8_t)((g_u3_undo.ring_start + 1u) &
                                         (COMPOSER_UNDO_CAP - 1u));
    }
    u3_slot_free_pages(&g_u3_undo.slots[idx]);
    return &g_u3_undo.slots[idx];
}

static int u3_slot_top(void)
{
    if (g_u3_undo.undo_len == 0u) return -1;
    return ((int)g_u3_undo.ring_start + (int)g_u3_undo.undo_len - 1) &
           (COMPOSER_UNDO_CAP - 1);
}

/* A new edit always drops the redo stack, even when it is coalesced. */
static int u3_should_coalesce(uint8_t kind, int track, uint32_t group_id)
{
    composer_undo_slot_t *top;
    int ti = u3_slot_top();

    u3_drop_redo_pages();
    if (ti < 0) return 0;
    top = &g_u3_undo.slots[ti];
    if (!top->used || top->kind != kind) return 0;
    if (kind != U3_UNDO_GLOBAL && (int)top->track != track) return 0;
    if (group_id != 0u) return top->group_id == group_id;
    if (!s_u3_now) return 0;
    return (uint32_t)(u3_now_ms() - top->stamp_ms) <=
           COMPOSER_UNDO_COALESCE_MS;
}

void composer_undo_init(void)
{
    uint32_t lk = u3_undo_lock();

    memset(&g_u3_undo, 0, sizeof g_u3_undo);
    memset(&s_u3_swap_tmp, 0, sizeof s_u3_swap_tmp);
    memset(s_u3_page_used, 0, sizeof s_u3_page_used);
    u3_undo_unlock(lk);
}

void composer_undo_push(int track, int pat_idx, const proj_pattern_t *before,
                        uint32_t group_id, const char *label)
{
    composer_undo_slot_t *slot;
    uint32_t lk;

    if (!before || track < 0 || track >= PROJ_TRACKS ||
        pat_idx < 0 || pat_idx >= PROJ_PATTERNS) {
        return;
    }
    lk = u3_undo_lock();
    ses_undo_clear();
    if (group_id != 0u) {
        for (int i = 0; i < (int)g_u3_undo.undo_len; i++) {
            int si = ((int)g_u3_undo.ring_start + i) & (COMPOSER_UNDO_CAP - 1);
            const composer_undo_slot_t *s = &g_u3_undo.slots[si];
            if (s->used && s->kind == U3_UNDO_PATTERN &&
                s->group_id == group_id && (int)s->track == track &&
                (int)s->pat_idx == pat_idx) {
                u3_undo_unlock(lk);
                return;
            }
        }
    }
    u3_drop_redo_pages();
    slot = u3_alloc_slot();
    memset(slot, 0, sizeof *slot);
    slot->used = 1u;
    slot->kind = U3_UNDO_PATTERN;
    slot->track = (uint8_t)track;
    slot->pat_idx = (uint8_t)pat_idx;
    slot->group_id = group_id;
    slot->stamp_ms = u3_now_ms();
    u3_copy_label(slot->label, sizeof slot->label, label);
    u3_capture_pat_cells(before, &slot->d.pat,
                         slot->extra_idx, &slot->extra_pages);
    u3_undo_unlock(lk);
}

static uint8_t u3_engine_track_type(const engine_track_t *et)
{
    uint8_t etype = et->type;

    if (et->vt && et->vt != engine_type(etype)) {
        int ntypes = engine_type_count();

        for (int ti = 0; ti < ntypes; ti++) {
            if (engine_type(ti) == et->vt) {
                etype = (uint8_t)ti;
                break;
            }
        }
    }
    return etype;
}

static void u3_capture_track(u3_track_state_t *st, proj_project_t *proj,
                             int track)
{
    proj_track_t *meta;

    memset(st, 0, sizeof *st);
    if (!proj || track < 0 || track >= PROJ_TRACKS) return;
    memcpy(st->meta, &proj->track[track], sizeof st->meta);
    meta = (proj_track_t *)(void *)st->meta;
    if (meta->engine == (uint8_t)ENGINE_ID_FM)
        (void)fm_env_export(track, meta->env_ext, PROJ_ENV_BYTES);
    else if (meta->engine == (uint8_t)ENGINE_ID_WAVETABLE)
        (void)wt_env_export(track, meta->env_ext, PROJ_ENV_BYTES);
    else if (meta->engine == (uint8_t)ENGINE_ID_SAMPLE)
        (void)smp_env_export(track, meta->env_ext, PROJ_ENV_BYTES);
    st->filter = proj->filter[track];
    if (s_u3_engine) {
        const engine_track_t *et = &s_u3_engine->tracks[track];

        st->eng.valid = 1u;
        st->eng.type = u3_engine_track_type(et);
        st->eng.polyphony = et->polyphony;
        st->eng.polyphony_base = et->polyphony_base;
        st->eng.volume = et->volume_target;
        st->eng.pan = et->pan_target;
        memcpy(st->eng.params, et->params_target, sizeof st->eng.params);
    }
    if (s_u3_seq) {
        st->cfg = s_u3_seq->track[track].cfg;
        (void)mod_track_export(track, &st->mod);
    }
    if (s_u3_fx) {
        st->send_a = s_u3_fx->trk_sends[track].send_a;
        st->send_b = s_u3_fx->trk_sends[track].send_b;
        st->send_c = s_u3_fx->trk_sends[track].send_c;
        st->post_fader = s_u3_fx->trk_sends[track].post_fader;
    }
    if (s_u3_extra_get && s_u3_extra_size)
        s_u3_extra_get(track, st->extra, s_u3_extra_size);
}

void composer_undo_push_track(int track, uint32_t group_id, const char *label)
{
    proj_project_t *proj = proj_get();
    composer_undo_slot_t *slot;
    uint32_t lk;

    if (!proj || track < 0 || track >= PROJ_TRACKS) return;
    lk = u3_undo_lock();
    ses_undo_clear();
    if (u3_should_coalesce(U3_UNDO_TRACK, track, group_id)) {
        u3_undo_unlock(lk);
        return;
    }
    slot = u3_alloc_slot();
    memset(slot, 0, sizeof *slot);
    slot->used = 1u;
    slot->kind = U3_UNDO_TRACK;
    slot->track = (uint8_t)track;
    slot->pat_idx = 0xFFu;
    slot->group_id = group_id;
    slot->stamp_ms = u3_now_ms();
    u3_copy_label(slot->label, sizeof slot->label, label);
    u3_capture_track(&slot->d.track, proj, track);
    u3_undo_unlock(lk);
}

static void u3_capture_global(u3_global_state_t *g, proj_project_t *p)
{
    memset(g, 0, sizeof *g);
    if (!p) return;
    g->version = p->version;
    g->tempo = p->tempo;
    g->scale_root = p->scale_root;
    g->scale_type = p->scale_type;
    g->ts_num = p->ts_num;
    g->ts_den = p->ts_den;
    g->launch = p->launch;
    g->count_in = p->count_in;
    g->rec_quantise = p->rec_quantise;
    g->metronome_flags = p->metronome_flags;
    g->metronome_level = p->metronome_level;
    if (s_u3_fx_get) {
        int n = s_u3_fx_get(g->fx, COMPOSER_UNDO_FX_MAX);

        if (n > 0) g->fx_count = (uint8_t)n;
    }
}

void composer_undo_push_global(uint32_t group_id, const char *label)
{
    proj_project_t *proj = proj_get();
    composer_undo_slot_t *slot;
    uint32_t lk;

    if (!proj) return;
    lk = u3_undo_lock();
    ses_undo_clear();
    if (u3_should_coalesce(U3_UNDO_GLOBAL, -1, group_id)) {
        u3_undo_unlock(lk);
        return;
    }
    slot = u3_alloc_slot();
    memset(slot, 0, sizeof *slot);
    slot->used = 1u;
    slot->kind = U3_UNDO_GLOBAL;
    slot->track = 0xFFu;
    slot->pat_idx = 0xFFu;
    slot->group_id = group_id;
    slot->stamp_ms = u3_now_ms();
    u3_copy_label(slot->label, sizeof slot->label, label);
    u3_capture_global(&slot->d.global, proj);
    u3_undo_unlock(lk);
}

static void u3_restore_track_state(const u3_track_state_t *st,
                                   proj_project_t *proj, int track)
{
    if (!proj || track < 0 || track >= PROJ_TRACKS) return;
    memcpy(&proj->track[track], st->meta, sizeof st->meta);
    proj->filter[track] = st->filter;
    if (proj->track[track].engine == (uint8_t)ENGINE_ID_FM)
        (void)fm_env_import(track, proj->track[track].env_ext, PROJ_ENV_BYTES);
    else if (proj->track[track].engine == (uint8_t)ENGINE_ID_WAVETABLE)
        (void)wt_env_import(track, proj->track[track].env_ext, PROJ_ENV_BYTES);
    else if (proj->track[track].engine == (uint8_t)ENGINE_ID_SAMPLE)
        (void)smp_env_import(track, proj->track[track].env_ext, PROJ_ENV_BYTES);
    if (s_u3_engine && st->eng.valid) {
        engine_track_t *et = &s_u3_engine->tracks[track];
        uint8_t cur_type = u3_engine_track_type(et);
        uint8_t base = st->eng.polyphony_base ? st->eng.polyphony_base : 8u;
        uint8_t poly = st->eng.polyphony ? st->eng.polyphony : base;

        if (st->eng.type != cur_type)
            engine_set_type(s_u3_engine, track, (int)st->eng.type);
        if (base > ENGINE_MAX_VOICES) base = ENGINE_MAX_VOICES;
        if (poly > ENGINE_MAX_VOICES) poly = ENGINE_MAX_VOICES;
        et->polyphony_base = base;
        et->polyphony = poly;
        et->volume_target = st->eng.volume;
        et->volume = st->eng.volume;
        et->pan_target = st->eng.pan;
        et->pan = st->eng.pan;
        s_u3_engine->gain_dirty[track] = 1u;
        memcpy(et->params_target, st->eng.params, sizeof et->params_target);
        memcpy(et->params, st->eng.params, sizeof et->params);
        et->param_dirty_mask = 0ull;
        et->param_epoch++;
        if (et->type == ENGINE_ID_FM)
            fm_bind_track_slot(et->params, et->params_target, track);
        if (et->vt && et->vt->track_prepare)
            et->vt->track_prepare(et->track_state, et->params,
                                  s_u3_engine->sample_rate);
        s_u3_engine->params_dirty[track] = 0u;
        engine_filter_apply(s_u3_engine, track, proj->filter[track].v);
    }
    if (s_u3_fx) {
        s_u3_fx->trk_sends[track].send_a = st->send_a;
        s_u3_fx->trk_sends[track].send_b = st->send_b;
        s_u3_fx->trk_sends[track].send_c = st->send_c;
        s_u3_fx->trk_sends[track].post_fader = st->post_fader;
    }
    if (s_u3_extra_set && s_u3_extra_size)
        s_u3_extra_set(track, st->extra, s_u3_extra_size);
    if (s_u3_seq) {
        s_u3_seq->track[track].cfg = st->cfg;
        (void)mod_track_import(track, &st->mod);
    }
}

static void u3_restore_global_state(const u3_global_state_t *g,
                                    proj_project_t *p)
{
    if (!p) return;
    p->version = g->version;
    p->tempo = g->tempo;
    p->scale_root = g->scale_root;
    p->scale_type = g->scale_type;
    p->ts_num = g->ts_num;
    p->ts_den = g->ts_den;
    p->launch = g->launch;
    p->count_in = g->count_in;
    p->rec_quantise = g->rec_quantise;
    p->metronome_flags = g->metronome_flags;
    p->metronome_level = g->metronome_level;
    if (s_u3_seq) {
        seq_set_tempo(s_u3_seq, p->tempo);
        seq_scale_init(&s_u3_seq->scale, p->scale_root, p->scale_type);
    }
    if (g->fx_count && s_u3_fx_set)
        (void)s_u3_fx_set(g->fx, (int)g->fx_count, p->tempo);
}

/* Swap one slot with the live state (undo and redo both use it). */
static void u3_swap_slot(composer_undo_slot_t *slot, proj_project_t *proj)
{
    if (slot->kind == U3_UNDO_PATTERN) {
        ses_t *ses = proj_get_session();
        int ses_attached = (ses != NULL && ses->live.attached != 0u);
        int pidx = (int)slot->pat_idx;
        proj_pattern_t *live;
        int16_t cur_extra_idx[SEQ_LANE_MAX_PAGES - 1];
        uint8_t cur_extra_pages = 0u;
        int cur_steps, want_steps, want_npages;
        uint8_t live_pages;
        int16_t live_base;
        uint16_t live_grant;

        if (ses_attached) {
            int a = (int)proj->track[slot->track].active;
            if (a >= 0 && a < PROJ_PATTERNS) pidx = a;
        }
        live = &proj->track[slot->track].pattern[pidx];
        cur_steps = (int)live->lanes.steps;
        want_steps = (int)slot->d.pat.lanes.steps;
        if (want_steps < 1) want_steps = SEQ_LANE_STEPS;
        if (want_steps > SEQ_LANE_MAX_STEPS) want_steps = SEQ_LANE_MAX_STEPS;
        want_npages = (want_steps + SEQ_LANE_STEPS - 1) / SEQ_LANE_STEPS;

        /* Capture live state (including session clip cells) for redo/swap. */
        u3_capture_pat_cells(live, &s_u3_swap_tmp.pat,
                             cur_extra_idx, &cur_extra_pages);

        /* Restore metadata onto live, preserving its seq/lane.c pool grant.
         * Mark the track's automation busy while rewriting live lanes so the
         * audio DMA ISR skips reading torn lane events. */
        atomic_fetch_or_explicit(&proj_autom_busy_mask,
                                 1u << (unsigned)slot->track,
                                 memory_order_release);
        live_pages = live->lanes.pages;
        live_base = live->lanes.page_base;
        live_grant = live->lanes.grant;
        *live = slot->d.pat;
        live->lanes.pages = live_pages;
        live->lanes.page_base = live_base;
        live->lanes.grant = live_grant;
        atomic_fetch_and_explicit(&proj_autom_busy_mask,
                                  ~(1u << (unsigned)slot->track),
                                  memory_order_release);

        if (ses_attached) {
            if (want_steps != cur_steps) {
                proj_autom_bump();
                ses_live_sync(ses);
                {
                    int a = (int)proj->track[slot->track].active;
                    if (a >= 0 && a < PROJ_PATTERNS)
                        live = &proj->track[slot->track].pattern[a];
                }
            }
        } else {
            (void)seq_lane_pattern_resize(&live->lanes, want_steps);
        }

        /* Write restored cells through seq_lane_cell() so a live session
         * mirror updates its underlying clip storage. */
        for (int l = 0; l < SEQ_LANE_COUNT; l++) {
            for (int s = 0; s < SEQ_LANE_STEPS; s++) {
                seq_lane_step_t *dst = seq_lane_cell(&live->lanes, l, s);
                if (dst) *dst = slot->d.pat.lanes.step[l][s];
            }
        }
        for (int p = 1; p < want_npages; p++) {
            int pi = (p - 1 < (int)slot->extra_pages)
                   ? (int)slot->extra_idx[p - 1] : -1;
            for (int l = 0; l < SEQ_LANE_COUNT; l++) {
                for (int col = 0; col < SEQ_LANE_STEPS; col++) {
                    seq_lane_step_t *dst =
                        seq_lane_cell(&live->lanes, l, p * SEQ_LANE_STEPS + col);
                    if (!dst) continue;
                    if (pi >= 0 && pi < U3_UNDO_EXTRA_PAGES)
                        *dst = s_u3_pages[pi].cell[l][col];
                    else
                        seq_lane_defaults(dst);
                }
            }
        }

        u3_slot_free_pages(slot);
        slot->d.pat = s_u3_swap_tmp.pat;
        slot->extra_pages = cur_extra_pages;
        for (int p = 0; p < SEQ_LANE_MAX_PAGES - 1; p++)
            slot->extra_idx[p] = cur_extra_idx[p];

        proj_autom_bump();
    } else if (slot->kind == U3_UNDO_TRACK) {
        u3_capture_track(&s_u3_swap_tmp.track, proj, slot->track);
        u3_restore_track_state(&slot->d.track, proj, slot->track);
        slot->d.track = s_u3_swap_tmp.track;
    } else if (slot->kind == U3_UNDO_GLOBAL) {
        u3_capture_global(&s_u3_swap_tmp.global, proj);
        u3_restore_global_state(&slot->d.global, proj);
        slot->d.global = s_u3_swap_tmp.global;
    }
}

int composer_undo_apply(proj_project_t *proj, int *out_track,
                        char *out_label, size_t label_cap)
{
    int top;
    uint32_t gid;
    uint32_t lk;

    if (!proj) return 0;
    lk = u3_undo_lock();
    if (g_u3_undo.undo_len == 0u) {
        u3_undo_unlock(lk);
        return 0;
    }
    top = u3_slot_top();
    gid = g_u3_undo.slots[top].group_id;
    if (out_track) *out_track = (int)g_u3_undo.slots[top].track;
    if (out_label) u3_copy_label(out_label, label_cap, g_u3_undo.slots[top].label);

    do {
        int ui = u3_slot_top();
        composer_undo_slot_t *s = &g_u3_undo.slots[ui];
        if (!s->used) break;
        if (s->kind == U3_UNDO_TRACK && (int)s->track >= PROJ_TRACKS) break;
        u3_swap_slot(s, proj);
        g_u3_undo.undo_len--;
        g_u3_undo.redo_len++;
    } while (gid != 0u && g_u3_undo.undo_len > 0u &&
             g_u3_undo.slots[u3_slot_top()].group_id == gid);

    u3_undo_unlock(lk);
    return 1;
}

int composer_redo_apply(proj_project_t *proj, int *out_track,
                        char *out_label, size_t label_cap)
{
    int first;
    uint32_t gid;
    uint32_t lk;

    if (!proj) return 0;
    lk = u3_undo_lock();
    if (g_u3_undo.redo_len == 0u) {
        u3_undo_unlock(lk);
        return 0;
    }
    first = ((int)g_u3_undo.ring_start + (int)g_u3_undo.undo_len) &
            (COMPOSER_UNDO_CAP - 1);
    gid = g_u3_undo.slots[first].group_id;
    if (out_track) *out_track = (int)g_u3_undo.slots[first].track;
    if (out_label) u3_copy_label(out_label, label_cap, g_u3_undo.slots[first].label);

    do {
        int ri = ((int)g_u3_undo.ring_start + (int)g_u3_undo.undo_len) &
                 (COMPOSER_UNDO_CAP - 1);
        composer_undo_slot_t *s = &g_u3_undo.slots[ri];
        if (!s->used) break;
        if (s->kind == U3_UNDO_TRACK && (int)s->track >= PROJ_TRACKS) break;
        u3_swap_slot(s, proj);
        g_u3_undo.undo_len++;
        g_u3_undo.redo_len--;
    } while (gid != 0u && g_u3_undo.redo_len > 0u &&
             g_u3_undo.slots[((int)g_u3_undo.ring_start +
                              (int)g_u3_undo.undo_len) &
                             (COMPOSER_UNDO_CAP - 1)].group_id == gid);

    u3_undo_unlock(lk);
    return 1;
}

int composer_undo_count(void)
{
    uint32_t lk = u3_undo_lock();
    int n = (int)g_u3_undo.undo_len;

    u3_undo_unlock(lk);
    return n;
}

int composer_redo_count(void)
{
    uint32_t lk = u3_undo_lock();
    int n = (int)g_u3_undo.redo_len;

    u3_undo_unlock(lk);
    return n;
}

uint32_t composer_rec_quantise_grid_ticks(uint8_t rec_quantise)
{
    switch (rec_quantise) {
    case REC_QUANT_32:  return 12u;
    case REC_QUANT_16:  return 24u;
    case REC_QUANT_16T: return 16u;
    case REC_QUANT_8:   return 48u;
    default:            return 0u;
    }
}

const char *composer_rec_quantise_name(uint8_t rec_quantise)
{
    switch (rec_quantise) {
    case REC_QUANT_32:  return "1/32";
    case REC_QUANT_16:  return "1/16";
    case REC_QUANT_16T: return "1/16T";
    case REC_QUANT_8:   return "1/8";
    default:            return "OFF";
    }
}

void composer_rec_quantise_tick(uint32_t raw_tick, uint32_t pat_len,
                                uint8_t rec_quantise,
                                uint32_t *out_tick, int8_t *out_micro)
{
    uint32_t len = pat_len > 0u ? pat_len : (16u * PROJ_STEP_TICKS);
    uint32_t rt = raw_tick % len;
    uint32_t grid = composer_rec_quantise_grid_ticks(rec_quantise);

    if (grid > 0u) {
        uint32_t q = ((rt + grid / 2u) / grid) * grid;
        if (q >= len) q %= len;
        if (out_tick) *out_tick = q;
        if (out_micro) *out_micro = 0;
        return;
    }
    {
        uint32_t step_idx = (rt + (PROJ_STEP_TICKS / 2u)) / PROJ_STEP_TICKS;
        uint32_t step_tick = step_idx * PROJ_STEP_TICKS;
        int32_t micro = (int32_t)rt - (int32_t)step_tick;

        if (step_tick >= len) step_tick %= len;
        if (micro < -23) micro = -23;
        if (micro > 23) micro = 23;
        if (out_tick) *out_tick = step_tick;
        if (out_micro) *out_micro = (int8_t)micro;
    }
}

static uint32_t rec_lane_ticks(const proj_pattern_t *pat)
{
    uint32_t t = pat ? seq_lane_zoom_ticks(pat->lanes.zoom) : PROJ_STEP_TICKS;

    return t > 0u ? t : (uint32_t)PROJ_STEP_TICKS;
}

static void rec_lane_set_len(seq_lane_step_t *lc, uint32_t dur,
                             uint32_t step_ticks)
{
    uint32_t len32;

    if (!lc || step_ticks == 0u) return;
    len32 = (dur * 32u + step_ticks / 2u) / step_ticks;
    if (len32 < 3u) len32 = 3u;
    if (len32 > (uint32_t)SEQ_LANE_LEN32_MAX) len32 = (uint32_t)SEQ_LANE_LEN32_MAX;
    seq_lane_set_length_32(lc, (int)len32);
}

void composer_rec_replace_sweep(proj_pattern_t *pat, uint32_t from_tick,
                                uint32_t to_tick, uint32_t pat_len)
{
    uint32_t len, a, b, ticks;
    int s, lane, steps;

    if (!pat) return;
    len = pat_len > 0u ? pat_len : (pat->length > 0u ? pat->length : 384u);
    a = from_tick % len;
    b = to_tick % len;
    if (a == b) return;

    ticks = rec_lane_ticks(pat);
    steps = (int)pat->lanes.steps;
    if (steps < 1) steps = 1;
    if (steps > SEQ_LANE_MAX_STEPS) steps = SEQ_LANE_MAX_STEPS;
    for (s = 0; s < steps; s++) {
        uint32_t st = ((uint32_t)s * ticks) % len;
        int in_range = (b > a) ? (st >= a && st < b) : (st >= a || st < b);

        if (!in_range) continue;
        for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
            seq_lane_step_t *lc = seq_lane_cell(&pat->lanes, lane, s);

            if (lc) lc->flags &= (uint8_t)~SEQ_LANE_FLAG_ON;
        }
    }
}

int composer_rec_live_note_on(const composer_ui_state_t *st, proj_pattern_t *pat,
                              uint32_t rel_tick,
                              uint8_t pitch, uint8_t vel,
                              uint32_t *out_note_tick)
{
    uint32_t pat_len, qtick, grid, dur, ticks;
    int8_t micro = 0;

    if (!st || !pat || pitch > 127u) return -1;
    pat_len = pat->length > 0u ? pat->length : (16u * PROJ_STEP_TICKS);
    ticks = rec_lane_ticks(pat);
    grid = composer_rec_quantise_grid_ticks(st->rec_quantise);
    if (grid > 0u) {
        composer_rec_quantise_tick(rel_tick, pat_len, st->rec_quantise,
                                   &qtick, &micro);
        dur = grid;
    } else {
        /* REC_QUANT_OFF: snap to the pattern's own zoom step ticks so 1/8
         * and 1/4 zoom compute accurate micro-nudge (midi-5). */
        uint32_t rt = rel_tick % pat_len;
        uint32_t step_idx = (rt + ticks / 2u) / ticks;
        uint32_t step_tick = step_idx * ticks;
        int32_t m = (int32_t)rt - (int32_t)step_tick;
        int32_t half = (int32_t)(ticks / 2u);

        if (step_tick >= pat_len) step_tick %= pat_len;
        if (m < -half) m = -half;
        if (m > half) m = half;
        if (m < -127) m = -127;
        if (m > 127) m = 127;
        qtick = step_tick;
        micro = (int8_t)m;
        dur = ticks;
    }
    {
        uint32_t max_steps = pat->lanes.steps > 0u
                             ? (uint32_t)pat->lanes.steps : 1u;
        uint32_t step_u = (qtick + ticks / 2u) / ticks;
        int32_t rel_qtick = (int32_t)qtick;

        /* Outside looper mode, wrap loop-end quantised ticks onto step 0
         * with negative nudge instead of corrupting a N-step pattern into
         * N+1 steps (midi-5). */
        if (!st->rec_looper_active && step_u >= max_steps) {
            step_u %= max_steps;
            rel_qtick -= (int32_t)pat_len;
        }
        if (step_u < SEQ_LANE_MAX_STEPS) {
            int step_i = (int)step_u;
            int lp = (int)pitch;
            int lane = -1, l;

            if (lp < SEQ_LANE_NOTE_MIN) lp = SEQ_LANE_NOTE_MIN;
            if (lp > SEQ_LANE_NOTE_MAX) lp = SEQ_LANE_NOTE_MAX;
            if (st->rec_looper_active && step_i >= (int)pat->lanes.steps)
                (void)seq_lane_pattern_resize(&pat->lanes, step_i + 1);
            if (step_i < (int)pat->lanes.steps) {
                for (l = 0; l < SEQ_LANE_COUNT; l++) {
                    const seq_lane_step_t *lc =
                        seq_lane_cell_const(&pat->lanes, l, step_i);
                    if (lc && (lc->flags & SEQ_LANE_FLAG_ON) &&
                        (int)lc->note == lp) {
                        lane = l;
                        break;
                    }
                }
                if (lane < 0) {
                    for (l = 0; l < SEQ_LANE_COUNT; l++) {
                        const seq_lane_step_t *lc =
                            seq_lane_cell_const(&pat->lanes, l, step_i);
                        if (lc && !(lc->flags & SEQ_LANE_FLAG_ON)) {
                            lane = l;
                            break;
                        }
                    }
                }
                if (lane >= 0) {
                    seq_lane_step_t *lc =
                        seq_lane_cell(&pat->lanes, lane, step_i);
                    if (lc) {
                        int nudge_val = (rel_qtick - step_i * (int)ticks +
                                         (int)micro) * 100 / (int)ticks;
                        seq_lane_defaults(lc);
                        lc->flags = SEQ_LANE_FLAG_ON;
                        lc->note = (uint8_t)lp;
                        lc->velocity = (vel > 0u)
                            ? (vel > 127u ? 127u : vel) : 100u;
                        rec_lane_set_len(lc, dur, ticks);
                        if (nudge_val < -50) nudge_val = -50;
                        if (nudge_val > 50) nudge_val = 50;
                        lc->nudge = (int8_t)nudge_val;
                    }
                }
            }
        }
        pat->used = 1;
    }
    if (out_note_tick) *out_note_tick = qtick;
    return 0;
}

int composer_rec_live_note_off(proj_pattern_t *pat, uint32_t start_note_tick,
                               uint8_t pitch, uint32_t dur_ticks)
{
    uint32_t max_len;
    uint32_t dur;
    int found = 0;

    if (!pat) return -1;
    max_len = pat->length > 0u ? pat->length : (16u * PROJ_STEP_TICKS);
    dur = dur_ticks < 12u ? 12u : dur_ticks;
    if (dur > max_len) dur = max_len;

    {
        uint32_t ticks = rec_lane_ticks(pat);
        uint32_t step_u = (start_note_tick + ticks / 2u) / ticks;

        if (pat->lanes.steps > 0u && step_u >= (uint32_t)pat->lanes.steps)
            step_u %= (uint32_t)pat->lanes.steps;
        if (step_u < (uint32_t)pat->lanes.steps &&
            step_u < SEQ_LANE_MAX_STEPS) {
            int lp = (int)pitch;
            int l;

            if (lp < SEQ_LANE_NOTE_MIN) lp = SEQ_LANE_NOTE_MIN;
            if (lp > SEQ_LANE_NOTE_MAX) lp = SEQ_LANE_NOTE_MAX;
            for (l = 0; l < SEQ_LANE_COUNT; l++) {
                seq_lane_step_t *lc =
                    seq_lane_cell(&pat->lanes, l, (int)step_u);
                if (lc && (lc->flags & SEQ_LANE_FLAG_ON) &&
                    (int)lc->note == lp) {
                    rec_lane_set_len(lc, dur, ticks);
                    found = 1;
                    break;
                }
            }
        }
    }
    return found ? 0 : -1;
}

uint32_t composer_rec_looper_finish(composer_ui_state_t *st,
                                    proj_pattern_t *pat, uint32_t end_tick)
{
    uint32_t elapsed, bars, max_tick = 0u, new_len;

    if (!st || !pat) return 0u;
    /* The latest recorded note: each ON cell's step tick plus its nudge,
     * which is where the live note landed before it snapped to the step. */
    {
        uint32_t ticks = rec_lane_ticks(pat);
        int steps = (int)pat->lanes.steps, s, l;

        if (steps > SEQ_LANE_MAX_STEPS) steps = SEQ_LANE_MAX_STEPS;
        for (s = 0; s < steps; s++) {
            for (l = 0; l < SEQ_LANE_COUNT; l++) {
                const seq_lane_step_t *lc =
                    seq_lane_cell_const(&pat->lanes, l, s);
                int32_t t;

                if (!lc || !(lc->flags & SEQ_LANE_FLAG_ON)) continue;
                t = (int32_t)((uint32_t)s * ticks) +
                    (int32_t)lc->nudge * (int32_t)ticks / 100;
                if (t > 0 && (uint32_t)t > max_tick) max_tick = (uint32_t)t;
            }
        }
    }
    elapsed = (end_tick > st->rec_looper_start_tick)
        ? (end_tick - st->rec_looper_start_tick)
        : (uint32_t)PROJ_BAR_TICKS;
    bars = (elapsed + (PROJ_BAR_TICKS / 2u)) / PROJ_BAR_TICKS;
    if (bars < 1u) bars = 1u;
    while (bars < 16u && (bars * PROJ_BAR_TICKS) <= max_tick) {
        bars++;
    }
    if (bars > 16u) bars = 16u;
    new_len = bars * PROJ_BAR_TICKS;

    (void)proj_pattern_set_length(pat, new_len);
    {
        uint32_t ticks = rec_lane_ticks(pat);
        int want = (int)((new_len + ticks / 2u) / ticks);
        int got, l, s;

        if (want < 1) want = 1;
        if (want > SEQ_LANE_MAX_STEPS) want = SEQ_LANE_MAX_STEPS;
        got = seq_lane_pattern_resize(&pat->lanes, want);
        for (s = got; s < SEQ_LANE_STEPS; s++) {
            for (l = 0; l < SEQ_LANE_COUNT; l++)
                pat->lanes.step[l][s].flags &= (uint8_t)~SEQ_LANE_FLAG_ON;
        }
    }
    st->rec_looper_active = 0u;
    return new_len;
}

static void autom_upper_copy(char *dst, size_t cap, const char *src)
{
    size_t i = 0;

    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    while (src[i] && i + 1 < cap) {
        char ch = src[i];
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        else if (ch == '_') ch = ' ';
        dst[i++] = ch;
    }
    dst[i] = '\0';
}

static void autom_fmt_fixed1(char *buf, size_t cap, float v)
{
    int tenths = (int)(v >= 0.0f ? (v * 10.0f + 0.5f) : (v * 10.0f - 0.5f));
    int whole = tenths / 10;
    int frac = tenths % 10;

    if (frac < 0) frac = -frac;
    if (tenths < 0 && whole == 0) {
        ui_snprintf(buf, cap, "-0.%d", frac);
    } else {
        ui_snprintf(buf, cap, "%d.%d", whole, frac);
    }
}

static void autom_lane_erase_range(proj_lane_t *lane, uint16_t t0, uint16_t t1)
{
    int w = 0;

    if (!lane || lane->count == 0u) return;
    for (int i = 0; i < (int)lane->count; i++) {
        uint16_t t = lane->ev[i].tick;
        if (t >= t0 && t < t1) continue;
        lane->ev[w++] = lane->ev[i];
    }
    if (w != (int)lane->count) {
        lane->count = (uint16_t)w;
        proj_autom_bump();
    }
}

/* The engine parameters an AUTOM lane may write: every one except the
 * engine's internal plumbing (env_slot). */
static int autom_eng_count(const engine_vtable_t *vt)
{
    int n = 0;

    for (int i = 0; vt && i < (int)vt->param_count; i++)
        if (!engine_param_is_internal(&vt->param_info[i])) n++;
    return n;
}

static const engine_param_info_t *autom_eng_at(const engine_vtable_t *vt,
                                               int idx)
{
    for (int i = 0; vt && i < (int)vt->param_count; i++) {
        if (engine_param_is_internal(&vt->param_info[i])) continue;
        if (idx-- == 0) return &vt->param_info[i];
    }
    return NULL;
}

/* The fixed (non-engine) destinations, in picker order.  Names are spelled
 * out in full: the picker row is wide and the AUTOM DEST cell fits the text
 * to its width.  TRACK_FX 0/1 are the track compressor, 16.. the track
 * filter (see autom_apply.h). */
static const struct {
    uint8_t kind;
    uint16_t addr;
    const char *name;
} s_fixed_dests[] = {
    { PROJ_DEST_LEVEL,    0,  "MIXER LEVEL" },
    { PROJ_DEST_PAN,      0,  "MIXER PAN" },
    { PROJ_DEST_SEND_A,   0,  "SEND A (REVERB)" },
    { PROJ_DEST_SEND_B,   0,  "SEND B (DELAY)" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_CUTOFF,   "FILTER CUTOFF" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_RESON,    "FILTER RESONANCE" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_MORPH,    "FILTER MORPH" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_DRIVE,    "FILTER DRIVE" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_SVF_KEY,  "FILTER KEY TRACKING" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_PITCH,    "COMB PITCH" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_DECAY,    "COMB DECAY" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_HICUT,    "COMB HIGH CUT" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_GATE,     "COMB GATE" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_COMB_MIX, "COMB MIX" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_AP_TUNE,  "ALL-PASS TUNE" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_AP_RES,   "ALL-PASS RESONANCE" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_COMB_KEY, "COMB KEY TRACKING" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_PM,       "COMB PHASE MOD" },
    { PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_ROUTE,    "FILTER ROUTING" },
    { PROJ_DEST_TRACK_FX, 0,  "COMPRESSOR THRESHOLD" },
    { PROJ_DEST_TRACK_FX, 1,  "COMPRESSOR RATIO" },
    { PROJ_DEST_MASTER_FX, FX_PARAM_GLOB_REV_MIX,      "REVERB MIX" },
    { PROJ_DEST_MASTER_FX, FX_PARAM_GLOB_REV_DECAY,    "REVERB DECAY" },
    { PROJ_DEST_MASTER_FX, FX_PARAM_GLOB_REV_SIZE,     "REVERB SIZE" },
    { PROJ_DEST_MASTER_FX, FX_PARAM_GLOB_DEL_MIX,      "DELAY MIX" },
    { PROJ_DEST_MASTER_FX, FX_PARAM_GLOB_DEL_FEEDBACK, "DELAY FEEDBACK" },
    { PROJ_DEST_LANE_PITCH, 0, "LANE 1 PITCH" },
    { PROJ_DEST_LANE_PITCH, 1, "LANE 2 PITCH" },
    { PROJ_DEST_LANE_PITCH, 2, "LANE 3 PITCH" },
    { PROJ_DEST_LANE_PITCH, 3, "LANE 4 PITCH" },
    { PROJ_DEST_LANE_PITCH, 4, "LANE 5 PITCH" },
    { PROJ_DEST_LANE_PITCH, 5, "LANE 6 PITCH" },
    { PROJ_DEST_LANE_PITCH, 6, "LANE 7 PITCH" },
    { PROJ_DEST_LANE_PITCH, 7, "LANE 8 PITCH" },
    { PROJ_DEST_MIDI_CC,  1,  "MIDI OUT CC 1 MOD WHEEL" },
    { PROJ_DEST_MIDI_CC,  74, "MIDI OUT CC 74 CUTOFF" },
};
#define AUTOM_FIXED_DESTS ((int)(sizeof s_fixed_dests / sizeof s_fixed_dests[0]))

/* Saved lanes keep their (kind, addr).  The old "FILT CUT" id (TRACK_FX 2)
 * now drives the track filter cutoff, so it reads as that destination. */
static uint16_t autom_canon_addr(int kind, uint16_t addr)
{
    if (kind == PROJ_DEST_TRACK_FX && addr == 2u)
        return (uint16_t)(16u + DSP_FILTER_CUTOFF);
    return addr;
}

/* Full names for engine parameters whose id name is abbreviated. */
static const struct { const char *name, *label; } s_eng_long[] = {
    { "o1_table",   "OSC 1 TABLE" },
    { "o1_pos",     "OSC 1 POSITION" },
    { "o1_level",   "OSC 1 LEVEL" },
    { "o1_tune",    "OSC 1 TUNE" },
    { "o2_table",   "OSC 2 TABLE" },
    { "o2_pos",     "OSC 2 POSITION" },
    { "o2_level",   "OSC 2 LEVEL" },
    { "o2_tune",    "OSC 2 TUNE" },
    { "routing",    "OSC ROUTING" },
    { "xmod",       "CROSS MOD" },
    { "fine",       "FINE TUNE" },
    { "eco",        "ECO MODE" },
    { "loop_xfade", "LOOP CROSSFADE" },
    { "vel_amp",    "VELOCITY TO LEVEL" },
    { "vel_start",  "VELOCITY TO START" },
    { "choke",      "CHOKE GROUP" },
    { "rand",       "RANDOM SEED" },
    /* drums: the page labels say "Vel -> Level" / "Pitch Env" */
    { "p_env",      "PITCH ENVELOPE" },
    { "vel_lvl",    "VELOCITY TO LEVEL" },
    { "vel_pitch",  "VELOCITY TO PITCH" },
    { "vel_click",  "VELOCITY TO CLICK" },
    { "vel_dec",    "VELOCITY TO DECAY" },
};

static void autom_engine_label(int track_type, const engine_param_info_t *pi,
                               char *buf, size_t cap)
{
    const char *nm = pi->name;
    size_t n;

    for (unsigned i = 0; i < sizeof s_eng_long / sizeof s_eng_long[0]; i++) {
        if (strcmp(nm, s_eng_long[i].name) == 0) {
            ui_snprintf(buf, cap, "%s", s_eng_long[i].label);
            return;
        }
    }
    if (track_type == ENGINE_ID_DRUMS2) {
        const drum_param_desc_t *d = drum_param_desc((int)pi->id);

        if (d && d->label) {
            autom_upper_copy(buf, cap, d->label);
            return;
        }
    }
    /* FM operator parameters: "attack3" -> "OP 3 ATTACK". */
    n = strlen(nm);
    if (track_type == ENGINE_ID_FM && n > 1 && n < 16 &&
        nm[n - 1] >= '1' && nm[n - 1] <= '4') {
        char word[16];

        memcpy(word, nm, n - 1);
        word[n - 1] = '\0';
        autom_upper_copy(word, sizeof word, word);
        ui_snprintf(buf, cap, "OP %c %s", nm[n - 1], word);
        return;
    }
    autom_upper_copy(buf, cap, nm);
}

/* Pad rows (top 0 .. bottom 7) as lane values.  Most destinations spread
 * the rows evenly over 0..1.  LANE PITCH puts musical intervals on the rows
 * instead, so "no change" (0.5) is one tap away:
 *     +24 +12 +7 +5 0 -7 -12 -24 semitones.
 * Ramps between rows and the encoder still give every value in between. */
static const int8_t s_lane_pitch_rows[8] = { 24, 12, 7, 5, 0, -7, -12, -24 };

float composer_autom_row_value(int kind, int row)
{
    if (row < 0) row = 0;
    if (row > 7) row = 7;
    if (kind == PROJ_DEST_LANE_PITCH)
        return 0.5f + (float)s_lane_pitch_rows[row] /
                      (2.0f * (float)PROJ_LANE_PITCH_ST);
    return (float)(7 - row) / 7.0f;
}

int composer_autom_value_row(int kind, float v)
{
    int r;

    v = clamp01(v);
    if (kind == PROJ_DEST_LANE_PITCH) {
        int best = 0;
        float bd = 2.0f;

        for (r = 0; r < 8; r++) {
            float d = fast_fabsf(composer_autom_row_value(kind, r) - v);

            if (d < bd) { bd = d; best = r; }
        }
        return best;
    }
    r = 7 - (int)(v * 7.0f + 0.5f);
    if (r < 0) r = 0;
    if (r > 7) r = 7;
    return r;
}

int composer_autom_dest_count(int track_type)
{
    return autom_eng_count(engine_type(track_type)) + AUTOM_FIXED_DESTS;
}

int composer_autom_dest_at(int track_type, int idx, int *out_kind,
                           uint16_t *out_addr, const char **out_name)
{
    const engine_vtable_t *vt = engine_type(track_type);
    int eng_n = autom_eng_count(vt);
    int total = eng_n + AUTOM_FIXED_DESTS;

    if (idx < 0 || idx >= total) return -1;
    if (idx < eng_n) {
        const engine_param_info_t *pi = autom_eng_at(vt, idx);

        if (!pi) return -1;
        if (out_kind) *out_kind = PROJ_DEST_ENGINE;
        if (out_addr) *out_addr = (uint16_t)pi->id;
        if (out_name) *out_name = pi->name;
        return 0;
    }
    idx -= eng_n;
    if (out_kind) *out_kind = (int)s_fixed_dests[idx].kind;
    if (out_addr) *out_addr = s_fixed_dests[idx].addr;
    if (out_name) *out_name = s_fixed_dests[idx].name;
    return 0;
}

int composer_autom_find_dest_idx(int track_type, int kind, uint16_t addr)
{
    int cnt = composer_autom_dest_count(track_type);

    addr = autom_canon_addr(kind, addr);
    for (int i = 0; i < cnt; i++) {
        int k = 0;
        uint16_t a = 0;
        if (composer_autom_dest_at(track_type, i, &k, &a, NULL) == 0 &&
            k == kind && a == addr) {
            return i;
        }
    }
    return 0;
}

const char *composer_autom_dest_label(int track_type, int kind, uint16_t addr,
                                      char *buf, size_t cap)
{
    if (!buf || cap == 0) return "";
    addr = autom_canon_addr(kind, addr);
    if (kind == PROJ_DEST_ENGINE) {
        const engine_param_info_t *pi = engine_param_info(track_type, (int)addr);
        if (pi && pi->name) {
            autom_engine_label(track_type, pi, buf, cap);
            return buf;
        }
        ui_snprintf(buf, cap, "PARAM %u", (unsigned)addr);
        return buf;
    }
    for (int i = 0; i < AUTOM_FIXED_DESTS; i++) {
        if (s_fixed_dests[i].kind == kind && s_fixed_dests[i].addr == addr) {
            ui_snprintf(buf, cap, "%s", s_fixed_dests[i].name);
            return buf;
        }
    }
    if (kind == PROJ_DEST_MIDI_CC) {
        ui_snprintf(buf, cap, "MIDI OUT CC %u", (unsigned)addr);
        return buf;
    }
    ui_snprintf(buf, cap, "LANE %u", (unsigned)addr);
    return buf;
}

void composer_autom_format_val(int track_type, int kind, uint16_t addr,
                               float norm, char *buf, size_t cap)
{
    float n = clamp01(norm);

    if (!buf || cap == 0) return;
    if (isnan(norm)) {
        ui_snprintf(buf, cap, "---");
        return;
    }
    switch (kind) {
    case PROJ_DEST_ENGINE: {
        const engine_param_info_t *pi = engine_param_info(track_type, (int)addr);
        if (!pi) {
            ui_snprintf(buf, cap, "%d%%", (int)(n * 100.0f + 0.5f));
            return;
        }
        float v = pi->min + n * (pi->max - pi->min);
        if (pi->kind == ENGINE_PARAM_DISCRETE) {
            ui_snprintf(buf, cap, "%d", (int)(v + 0.5f));
            return;
        }
        if (pi->unit && strcmp(pi->unit, "Hz") == 0) {
            int hz = (int)(v + 0.5f);
            if (hz >= 1000) {
                autom_fmt_fixed1(buf, cap, (float)hz * 0.001f);
                size_t l = strlen(buf);
                if (l + 3 < cap) ui_snprintf(buf + l, cap - l, "KHZ");
            } else {
                ui_snprintf(buf, cap, "%dHZ", hz);
            }
        } else if (pi->unit && strcmp(pi->unit, "s") == 0) {
            if (v < 1.0f) {
                ui_snprintf(buf, cap, "%dMS", (int)(v * 1000.0f + 0.5f));
            } else {
                autom_fmt_fixed1(buf, cap, v);
                size_t l = strlen(buf);
                if (l + 2 < cap) ui_snprintf(buf + l, cap - l, "S");
            }
        } else if (fast_fabsf(pi->max - pi->min) <= 1.01f &&
                   pi->min >= -0.01f && pi->max <= 1.01f) {
            ui_snprintf(buf, cap, "%d%%", (int)(v * 100.0f + 0.5f));
        } else {
            autom_fmt_fixed1(buf, cap, v);
        }
        return;
    }
    case PROJ_DEST_LEVEL: {
        float vol = n * MIX_LEVEL_FULL;
        if (vol <= 0.001f) {
            ui_snprintf(buf, cap, "-INF");
        } else {
            float db = 20.0f * fast_log10f(vol);
            autom_fmt_fixed1(buf, cap, db);
            size_t l = strlen(buf);
            if (l + 3 < cap) ui_snprintf(buf + l, cap - l, "DB");
        }
        return;
    }
    case PROJ_DEST_PAN: {
        float pan = n * 2.0f - 1.0f;
        if (fast_fabsf(pan) < 0.03f) ui_snprintf(buf, cap, "C");
        else if (pan < 0.0f) ui_snprintf(buf, cap, "L%d", (int)(-pan * 50.0f + 0.5f));
        else ui_snprintf(buf, cap, "R%d", (int)(pan * 50.0f + 0.5f));
        return;
    }
    case PROJ_DEST_MIDI_CC:
        ui_snprintf(buf, cap, "%d", (int)(n * 127.0f + 0.5f));
        return;
    case PROJ_DEST_LANE_PITCH: {
        /* Semitones with one decimal: "0ST", "+7.0ST", "-12.5ST". */
        float st = (n - 0.5f) * (2.0f * (float)PROJ_LANE_PITCH_ST);
        int tenths = (int)(st >= 0.0f ? st * 10.0f + 0.5f : st * 10.0f - 0.5f);
        int a = tenths < 0 ? -tenths : tenths;

        if (tenths == 0) ui_snprintf(buf, cap, "0ST");
        else ui_snprintf(buf, cap, "%c%d.%dST", tenths < 0 ? '-' : '+',
                         a / 10, a % 10);
        return;
    }
    case PROJ_DEST_TRACK_FX:
        if (addr == 0u) {               /* compressor threshold, -48..0 dB */
            ui_snprintf(buf, cap, "%dDB", (int)(-48.0f + 48.0f * n - 0.5f));
            return;
        }
        if (addr == 1u) {               /* compressor ratio, 1..20 :1 */
            ui_snprintf(buf, cap, "%d:1", (int)(1.0f + 19.0f * n + 0.5f));
            return;
        }
        ui_snprintf(buf, cap, "%d%%", (int)(n * 100.0f + 0.5f));
        return;
    default:
        ui_snprintf(buf, cap, "%d%%", (int)(n * 100.0f + 0.5f));
        return;
    }
}

static const proj_lane_t *autom_sel_lane(const composer_ui_state_t *st,
                                         const proj_pattern_t *pat)
{
    const proj_lane_t *l;

    if (!st || !pat) return NULL;
    l = &pat->lane[st->autom_lane & 15];
    return l->used ? l : NULL;
}

int composer_autom_col_ticks(const composer_ui_state_t *st,
                             const proj_pattern_t *pat)
{
    return (int)proj_lane_res_ticks(autom_sel_lane(st, pat));
}

int composer_autom_page_count(const composer_ui_state_t *st,
                              const proj_pattern_t *pat)
{
    uint32_t pticks = (uint32_t)composer_autom_col_ticks(st, pat) * 16u;
    uint32_t len = (pat && pat->length > 0u) ? pat->length : 384u;
    int pages = (int)((len + pticks - 1u) / pticks);

    return pages > 0 ? pages : 1;
}

const char *composer_autom_res_name(int res)
{
    static const char *const k_names[PROJ_LANE_RES_COUNT] = {
        "1/128", "1/64", "1/32", "1/16", "1/8", "1/4"
    };

    if (res < 1 || res > PROJ_LANE_RES_COUNT) res = PROJ_LANE_RES_DEFAULT;
    return k_names[res - 1];
}

int composer_autom_res_finest(uint32_t pat_len)
{
    return proj_lane_res_finest(pat_len);
}

int composer_autom_res_step(proj_lane_t *lane, uint32_t pat_len, int delta)
{
    int r, lo;

    if (!lane) return PROJ_LANE_RES_DEFAULT;
    r = (lane->res >= 1 && lane->res <= PROJ_LANE_RES_COUNT)
        ? (int)lane->res : PROJ_LANE_RES_DEFAULT;
    lo = composer_autom_res_finest(pat_len);
    r += delta;
    if (r < lo) r = lo;
    if (r > PROJ_LANE_RES_COUNT) r = PROJ_LANE_RES_COUNT;
    if ((uint8_t)r != lane->res) {
        lane->res = (uint8_t)r;
        proj_autom_bump();
    }
    return r;
}

proj_lane_t *composer_autom_ensure_lane(composer_ui_state_t *st,
                                        proj_pattern_t *pat)
{
    int slot, kind = PROJ_DEST_ENGINE;
    uint16_t addr = 0;
    proj_lane_t *lane;

    if (!st || !pat) return NULL;
    slot = (int)st->autom_lane & 15;
    lane = proj_lane_get(pat, slot);
    if (lane && lane->used) return lane;

    if (composer_autom_dest_at(st->track_type, (int)st->autom_dest_idx,
                               &kind, &addr, NULL) != 0) {
        kind = PROJ_DEST_ENGINE;
        addr = 0;
    }
    for (int i = 0; i < PROJ_LANES; i++) {
        if (pat->lane[i].used && pat->lane[i].kind == (uint8_t)kind &&
            pat->lane[i].addr == addr) {
            st->autom_lane = (uint8_t)i;
            return &pat->lane[i];
        }
    }
    if (!lane) return NULL;
    memset(lane, 0, sizeof *lane);
    lane->used = 1;
    lane->kind = (uint8_t)kind;
    lane->addr = addr;
    lane->res = PROJ_LANE_RES_DEFAULT;
    (void)proj_lane_res_fit(lane, pat->length);
    pat->lane_mask |= (uint16_t)(1u << slot);
    pat->used = 1;
    proj_autom_bump();
    return lane;
}

int composer_autom_curve_h(float pv)
{
    if (!(pv >= 0.0f)) return 0;   /* negative or NaN: no bar */
    if (pv > 1.0f) pv = 1.0f;
    return 4 + (int)(pv * 103.0f + 0.5f);
}

void composer_autom_sync_view(composer_ui_state_t *st, const proj_pattern_t *pat,
                              uint32_t play_tick)
{
    int st_ticks, page_ticks, page_cnt;
    uint32_t pat_len, page_start;
    const proj_lane_t *lane = NULL;

    if (!st) return;
    st_ticks = composer_autom_col_ticks(st, pat);
    if (st_ticks < 1) st_ticks = PROJ_STEP_TICKS;
    page_ticks = 16 * st_ticks;
    page_cnt = composer_autom_page_count(st, pat);
    st->page_count = page_cnt;
    if (st->page < 0) st->page = 0;
    if (st->page >= page_cnt) st->page = page_cnt - 1;

    pat_len = (pat && pat->length > 0u) ? pat->length : (16u * PROJ_STEP_TICKS);
    page_start = (uint32_t)st->page * (uint32_t)page_ticks;

    st->autom_playhead_col = -1;
    if (st->playing && pat_len > 0u) {
        uint32_t rel = play_tick % pat_len;
        if (rel >= page_start && rel < page_start + (uint32_t)page_ticks) {
            st->autom_playhead_col = (int8_t)((rel - page_start) / (uint32_t)st_ticks);
        }
    }

    st->autom_event_mask = 0;
    memset(st->autom_col_row, 0xFF, sizeof st->autom_col_row);
    for (int c = 0; c < 16; c++) st->autom_col_val[c] = NAN;

    if (!pat) return;
    lane = &pat->lane[st->autom_lane & 15];
    if (lane->used) {
        st->autom_dest_idx = (uint8_t)composer_autom_find_dest_idx(
            st->track_type, (int)lane->kind, lane->addr);
    }

    if (!lane->used) return;

    for (int i = 0; i < (int)lane->count; i++) {
        uint32_t t = (uint32_t)lane->ev[i].tick;
        if (t >= page_start && t < page_start + (uint32_t)page_ticks) {
            int col = (int)((t - page_start) / (uint32_t)st_ticks);
            if (col >= 0 && col < 16) {
                st->autom_event_mask |= (uint16_t)(1u << col);
            }
        }
    }

    for (int c = 0; c < 16; c++) {
        uint32_t t = page_start + (uint32_t)c * (uint32_t)st_ticks;
        if (t >= pat_len || t > 0xFFFFu) continue;
        float v = proj_lane_value(lane, (uint16_t)t);
        if (!isnan(v)) {
            v = clamp01(v);
            st->autom_col_val[c] = v;
            st->autom_col_row[c] =
                (uint8_t)composer_autom_value_row((int)lane->kind, v);
        }
    }
}

int composer_autom_tap_pad(composer_ui_state_t *st, proj_pattern_t *pat,
                           int col, int row, int delete_held)
{
    int st_ticks, has_ev = 0, existing_row = -1;
    uint32_t t0, t1, pat_len;
    proj_lane_t *lane;

    if (!st || !pat || col < 0 || col > 15 || row < 0 || row > 7) return 0;
    /* Resolve the lane first: it may switch to an existing lane of the same
     * destination, whose RES is the grid this tap lands on. */
    if (!delete_held) (void)composer_autom_ensure_lane(st, pat);
    st_ticks = composer_autom_col_ticks(st, pat);
    pat_len = pat->length > 0u ? pat->length : (16u * PROJ_STEP_TICKS);
    t0 = (uint32_t)(st->page * 16 + col) * (uint32_t)st_ticks;
    if (t0 >= pat_len || t0 > 0xFFFFu) return 0;
    t1 = t0 + (uint32_t)st_ticks;
    if (t1 > 0xFFFFu) t1 = 0xFFFFu;

    lane = proj_lane_get(pat, (int)st->autom_lane & 15);
    if (lane && lane->used) {
        for (int i = 0; i < (int)lane->count; i++) {
            uint16_t tk = lane->ev[i].tick;
            if (tk >= (uint16_t)t0 && tk < (uint16_t)t1) {
                has_ev = 1;
                existing_row = composer_autom_value_row((int)lane->kind,
                                                        lane->ev[i].value);
                break;
            }
        }
    }

    if (has_ev && (delete_held || existing_row == row)) {
        autom_lane_erase_range(lane, (uint16_t)t0, (uint16_t)t1);
        composer_autom_sync_view(st, pat, 0u);
        return 2;
    }
    if (delete_held) return 0;

    lane = composer_autom_ensure_lane(st, pat);
    if (!lane) return 0;
    autom_lane_erase_range(lane, (uint16_t)t0, (uint16_t)t1);
    if (proj_lane_event_add(lane, (uint16_t)t0,
                            composer_autom_row_value((int)lane->kind, row)) != 0) {
        return 0;
    }
    pat->used = 1;
    composer_autom_sync_view(st, pat, 0u);
    return 1;
}

int composer_autom_draw_ramp(composer_ui_state_t *st, proj_pattern_t *pat,
                             int col_a, int row_a, int col_b, int row_b)
{
    int st_ticks, c0, c1, wrote = 0;
    uint32_t pat_len;
    float v0, v1;
    proj_lane_t *lane;

    if (!st || !pat) return 0;
    if (col_a < 0 || col_a > 15 || col_b < 0 || col_b > 15) return 0;
    if (row_a < 0 || row_a > 7 || row_b < 0 || row_b > 7) return 0;

    lane = composer_autom_ensure_lane(st, pat);
    if (!lane) return 0;

    if (col_a <= col_b) {
        c0 = col_a; c1 = col_b;
        v0 = composer_autom_row_value((int)lane->kind, row_a);
        v1 = composer_autom_row_value((int)lane->kind, row_b);
    } else {
        c0 = col_b; c1 = col_a;
        v0 = composer_autom_row_value((int)lane->kind, row_b);
        v1 = composer_autom_row_value((int)lane->kind, row_a);
    }
    st_ticks = composer_autom_col_ticks(st, pat);
    pat_len = pat->length > 0u ? pat->length : (16u * PROJ_STEP_TICKS);

    for (int c = c0; c <= c1; c++) {
        uint32_t t0 = (uint32_t)(st->page * 16 + c) * (uint32_t)st_ticks;
        uint32_t t1 = t0 + (uint32_t)st_ticks;
        float frac = (c1 > c0) ? (float)(c - c0) / (float)(c1 - c0) : 0.0f;
        float v = clamp01(v0 + (v1 - v0) * frac);

        if (t0 >= pat_len || t0 > 0xFFFFu) continue;
        if (t1 > 0xFFFFu) t1 = 0xFFFFu;
        autom_lane_erase_range(lane, (uint16_t)t0, (uint16_t)t1);
        if (proj_lane_event_add(lane, (uint16_t)t0, v) == 0) wrote++;
    }
    pat->used = 1;
    composer_autom_sync_view(st, pat, 0u);
    return wrote;
}

int composer_autom_lane_delete_all_patterns(proj_project_t *proj, int track,
                                            int lane_idx)
{
    int removed = 0;

    if (!proj || track < 0 || track >= PROJ_TRACKS ||
        lane_idx < 0 || lane_idx >= PROJ_LANES) {
        return 0;
    }
    proj_track_t *pt = proj_track(proj, track);
    if (!pt) return 0;

    const proj_lane_t *ref = &pt->pattern[pt->active].lane[lane_idx];
    uint8_t kind = ref->kind;
    uint16_t addr = ref->addr;
    int match_dest = ref->used != 0;

    for (int p = 0; p < PROJ_PATTERNS; p++) {
        proj_pattern_t *pat = &pt->pattern[p];
        if (match_dest) {
            for (int l = 0; l < PROJ_LANES; l++) {
                if (pat->lane[l].used && pat->lane[l].kind == kind &&
                    pat->lane[l].addr == addr) {
                    if (proj_lane_remove(pat, l) == 0) removed++;
                }
            }
        } else if (pat->lane[lane_idx].used) {
            if (proj_lane_remove(pat, lane_idx) == 0) removed++;
        }
    }
    return removed;
}

int composer_autom_lane_copy(const proj_lane_t *src, proj_lane_t *clipboard)
{
    if (!src || !clipboard || !src->used) return -1;
    *clipboard = *src;
    return 0;
}

int composer_autom_lane_paste(proj_lane_t *dst, const proj_lane_t *clipboard)
{
    if (!dst || !clipboard || !clipboard->used) return -1;
    dst->count = clipboard->count;
    dst->res = clipboard->res;
    /* The caller clamps res to the destination pattern (proj_lane_res_fit). */
    memcpy(dst->ev, clipboard->ev, sizeof dst->ev);
    dst->used = 1;
    proj_autom_bump();
    return 0;
}

/* The eight STEP lane colours, the same in LANES and PIANO: red, orange,
 * yellow, green, cyan, blue, purple, pink.  Sample tracks keep colouring a
 * note by its sample slot. */
static const uint8_t s_lane_palette[8][3] = {
    {64,  0,  0}, {64, 22,  0}, {52, 48,  0}, { 0, 64,  0},
    { 0, 52, 52}, { 0, 12, 64}, {36,  0, 64}, {64,  6, 30}
};

void composer_lane_colour(int lane, uint8_t rgb[3])
{
    const uint8_t *c = s_lane_palette[lane & 7];

    set_rgb(rgb, c[0], c[1], c[2]);
}

static void render_step_leds(const composer_ui_state_t *st,
                           uint8_t rgb[8][20][3])
{
    /* LANES: 8 voice lanes x 16 steps.  PIANO: 8 pitch rows of the project
     * scale x 16 steps.  A note takes its lane's colour (a sample track's
     * note its sample slot's), the held/selected pad is white, the playhead
     * scanline is red and a locked step is brighter.  PIANO lights the
     * root-note rows dimly and leaves rows outside C1..C6 dark. */
    int piano = st->step_view == 1u;

    for (int r = 0; r < 8; r++) {
        uint8_t rf = piano ? st->step_row_flags[r] : 0u;

        for (int c = 0; c < 16; c++) {
            uint8_t pad = st->step_pad[r][c];
            int on = (pad & 0x0Fu) != 0u;
            int lock = (pad & STEP_PAD_LOCKED) != 0u ||
                       (!piano && ((st->step_lock_mask[r] >> c) & 1u));
            int selected = ((pad & STEP_PAD_SELECTED) != 0u) ||
                           (st->step_held_row == r && st->step_held_col == c);
            int play_col = (c == st->step_playhead_col);

            if (rf & STEP_ROW_DEAD) {
                set_rgb(rgb[r][c], 0, 0, 0);
            } else if (selected) {
                if (play_col) set_rgb(rgb[r][c], 64, 24, 24);
                else set_rgb(rgb[r][c], 64, 64, 64);
            } else if (on && play_col) {
                set_rgb(rgb[r][c], 64, 64, 64);
            } else if (on) {
                int lane = (int)(pad & 0x0Fu) - 1;
                uint8_t sslot = st->step_sample_slot[lane & 7][c];
                const uint8_t *sc = (sslot > 0u)
                    ? s_track_palette[(sslot - 1u) & 15u]
                    : s_lane_palette[lane & 7];
                if (lock) {
                    scale_rgb(rgb[r][c], sc, 1, 1);
                } else {
                    scale_rgb(rgb[r][c], sc, 3, 4);
                }
            } else if (play_col) {
                set_rgb(rgb[r][c], 20, 4, 4);
            } else if (lock) {
                set_rgb(rgb[r][c], 16, 2, 2);
            } else if (rf & STEP_ROW_ROOT) {
                set_rgb(rgb[r][c], 8, 8, 10);
            } else if ((c & 3) == 0) {
                set_rgb(rgb[r][c], 4, 4, 5);
            } else {
                set_rgb(rgb[r][c], 2, 2, 2);
            }
        }
    }
}

static void render_autom_leds(const composer_ui_state_t *st,
                            uint8_t rgb[8][20][3])
{
    const uint8_t *tc = s_track_palette[st->track & 15];

    for (int c = 0; c < 16; c++) {
        int cr = st->autom_col_row[c] <= 7u ? (int)st->autom_col_row[c] : -1;
        int has_ev = ((st->autom_event_mask >> c) & 1u) != 0;
        int play_col = (c == st->autom_playhead_col);

        for (int r = 0; r < 8; r++) {
            int held = (st->autom_held_col == c && st->autom_held_row == r);

            if (held) {
                set_rgb(rgb[r][c], 64, 64, 64);
            } else if (cr >= 0 && r == cr) {
                if (has_ev) {
                    if (play_col) set_rgb(rgb[r][c], 64, 64, 64);
                    else set_rgb(rgb[r][c], tc[0], tc[1], tc[2]);
                } else {
                    if (play_col) set_rgb(rgb[r][c], 36, 36, 40);
                    else scale_rgb(rgb[r][c], tc, 1, 3);
                }
            } else if (cr >= 0 && r > cr) {
                if (play_col) scale_rgb(rgb[r][c], tc, 1, 4);
                else scale_rgb(rgb[r][c], tc, 1, 8);
            } else if (play_col) {
                set_rgb(rgb[r][c], 12, 12, 16);
            } else if ((c & 3) == 0) {
                set_rgb(rgb[r][c], 4, 4, 5);
            } else {
                set_rgb(rgb[r][c], 2, 2, 2);
            }
        }
    }
}

static void render_coming_leds(const composer_ui_state_t *st,
                               uint8_t rgb[8][20][3])
{
    const uint8_t *tc = s_track_palette[st->track & 15];

    for (int r = 0; r < 8; r++) {
        for (int c = 0; c < 16; c++) {
            set_rgb(rgb[r][c], 2, 2, 2);
        }
    }
    scale_rgb(rgb[3][7], tc, 1, 2);
    scale_rgb(rgb[3][8], tc, 1, 2);
    scale_rgb(rgb[4][7], tc, 1, 2);
    scale_rgb(rgb[4][8], tc, 1, 2);
}

void composer_render_leds(const composer_ui_state_t *st, uint8_t rgb[8][20][3])
{
    if (!rgb) return;
    memset(rgb, 0, sizeof(uint8_t) * 8u * 20u * 3u);
    if (!st) return;

    render_side_columns(st, rgb);

    if (st->mode == UI_MODE_STEP) {
        render_step_leds(st, rgb);
    } else if (st->mode == UI_MODE_AUTOM) {
        render_autom_leds(st, rgb);
    } else if (st->mode == UI_MODE_MIX) {
        render_mix_leds(st, rgb);
    } else {
        render_coming_leds(st, rgb);
    }
}

composer_skey_action_t composer_skey_action(int key, int shift)
{
    (void)shift;
    switch (key) {
    case 0: return COMPOSER_SKEY_HL_PREV;    /* A/B: highlight, Shift or not */
    case 1: return COMPOSER_SKEY_HL_NEXT;
    case 2: return COMPOSER_SKEY_TRANSPORT;  /* PLAY: Shift has no alias */
    case 3: return COMPOSER_SKEY_PAGE_PREV;   /* Shift+PREV goes home: no tap tempo */
    case 4: return COMPOSER_SKEY_PAGE_NEXT;   /* Shift+NEXT pages */
    default: return COMPOSER_SKEY_HL_PREV;
    }
}

void composer_knob_wake_init(composer_knob_wake_t w[15])
{
    if (!w) return;
    memset(w, 0, sizeof(composer_knob_wake_t) * 15u);
}

void composer_knob_wake_stats_init(composer_knob_wake_stats_t *st)
{
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->last_knob = -1;
}

void composer_knob_wake_record(composer_knob_wake_stats_t *st, int knob)
{
    if (!st || knob < 0 || knob >= 15) return;
    st->wake_by_steps[knob]++;
    st->last_knob = (int8_t)knob;
}

void composer_knob_wake_pack_0x42(const composer_knob_wake_stats_t *st,
                                  volatile uint32_t out_misc[4])
{
    uint32_t w1 = 0u;
    uint32_t sum_s = 0u;
    uint32_t lk = 15u, lp = 0u;

    if (!out_misc) return;
    if (st) {
        for (int i = 0; i < 15; i++) {
            uint32_t cs = st->wake_by_steps[i];
            sum_s += cs;
            if (cs > 3u) cs = 3u;
            w1 |= cs << (unsigned)(i * 2);
        }
        if (st->last_knob >= 0 && st->last_knob < 15) {
            lk = (uint32_t)st->last_knob & 0xFu;
            lp = 2u;              /* the only wake path left: steps */
        }
    }
    if (sum_s > 255u) sum_s = 255u;
    out_misc[0] = 0u;             /* retired touch wake counts */
    out_misc[1] = w1;
    out_misc[2] = 0u;             /* retired stuck-touch counts */
    out_misc[3] = (sum_s << 8) | (lk << 24) | (lp << 28) | (1u << 31);
}

int composer_nav_row_count(const composer_ui_state_t *st, int track_type)
{
    (void)track_type;
    if (!st) return 1;
    if (st->mode == UI_MODE_STEP) {
        /* The lane board is all fifteen cells. */
        return 15;
    }
    if (st->mode == UI_MODE_AUTOM) {
        return 5;
    }
    if (st->mode == UI_MODE_MIX) return 5;   /* VOL, PAN, SEND A, SEND B, SEND FADER */
    if (st->mode == UI_MODE_SESSION || st->mode == UI_MODE_SONG) return 15;
    return 1;
}

composer_item_kind_t composer_nav_item_kind(const composer_ui_state_t *st,
                                            int track_type, int hl)
{
    static const composer_item_kind_t autom_main_k[5] = {
        COMPOSER_ITEM_CHOICE, COMPOSER_ITEM_CHOICE,
        COMPOSER_ITEM_NUMBER, COMPOSER_ITEM_BOOL,     /* RES, BYPASS */
        COMPOSER_ITEM_NUMBER
    };

    (void)track_type;
    if (hl < 0) return COMPOSER_ITEM_NUMBER;
    if (!st) return COMPOSER_ITEM_NUMBER;
    if (st->mode == UI_MODE_STEP) {
        /* Every lane cell is a number; the encoder walks the step cursor,
         * not the board (see u1_nav_adjust). */
        return COMPOSER_ITEM_NUMBER;
    }
    if (st->mode == UI_MODE_AUTOM) {
        return hl < 5 ? autom_main_k[hl] : COMPOSER_ITEM_NUMBER;
    }
    if (st->mode == UI_MODE_MIX) {
        /* VOL, PAN, SEND A, SEND B are numeric; SEND FADER (PRE/POST) is bool. */
        return hl == 4 ? COMPOSER_ITEM_BOOL : COMPOSER_ITEM_NUMBER;
    }
    if (st->mode == UI_MODE_SESSION || st->mode == UI_MODE_SONG) {
        return COMPOSER_ITEM_NUMBER;
    }
    return COMPOSER_ITEM_NUMBER;
}

int composer_ui_cmd_sink(void *user, int op, int a, int b, int c_flag,
                         float value)
{
    cmd_ring_t *ring = (cmd_ring_t *)user;
    cmd_t cmd;

    if (!ring) return -1;
    memset(&cmd, 0, sizeof cmd);
    switch (op) {
    case UI_CMD_PLAY_LAUNCH:
        if (a < 0 || a >= PROJ_TRACKS || b < 0 || b >= PROJ_PATTERNS)
            return -1;
        cmd.type = CMD_PLAY_LAUNCH;
        cmd.scope = (uint8_t)a;
        cmd.a = (uint16_t)b;
        cmd.b = c_flag ? CMD_PLAY_NOW : 0u;
        break;
    case UI_CMD_SESSION: {
        int packed = (int)(value + 0.5f);

        if (a < 0 || a >= UI_SES_COUNT) return -1;
        cmd.scope = (uint8_t)(b < 0 ? 0 : (b > 15 ? 15 : b));
        cmd.index = 0;
        cmd.a = (uint16_t)c_flag;
        cmd.b = (uint16_t)packed;
        switch (a) {
        case UI_SES_CLIP_LAUNCH: cmd.type = CMD_SES_CLIP_LAUNCH; break;
        case UI_SES_CLIP_STOP: cmd.type = CMD_SES_CLIP_STOP; break;
        case UI_SES_CLIP_DELETE: cmd.type = CMD_SES_CLIP_DELETE; break;
        case UI_SES_CLIP_DUPLICATE: cmd.type = CMD_SES_CLIP_DUPLICATE; break;
        case UI_SES_CLIP_END_MODE: cmd.type = CMD_SES_CLIP_END_MODE; break;
        case UI_SES_CLIP_STEPS: cmd.type = CMD_SES_CLIP_STEPS; break;
        case UI_SES_CLIP_ZOOM: cmd.type = CMD_SES_CLIP_ZOOM; break;
        case UI_SES_CAPTURE: cmd.type = CMD_SES_CAPTURE; break;
        case UI_SES_PAT_QUEUE: cmd.type = CMD_SES_PAT_QUEUE; break;
        case UI_SES_PAT_DELETE: cmd.type = CMD_SES_PAT_DELETE; break;
        case UI_SES_PAT_DUPLICATE: cmd.type = CMD_SES_PAT_DUPLICATE; break;
        case UI_SES_PAT_LEN_MODE: cmd.type = CMD_SES_PAT_LEN_MODE; break;
        case UI_SES_PAT_ANCHOR: cmd.type = CMD_SES_PAT_ANCHOR; break;
        case UI_SES_SLOT_STAMP:
            cmd.type = CMD_SES_SLOT_STAMP;
            cmd.a = (uint16_t)c_flag;               /* slot 1..128        */
            cmd.b = (uint16_t)(packed & 0xFF);      /* pattern            */
            cmd.index = (uint8_t)((packed >> 8) & 0xFF);  /* reps        */
            break;
        case UI_SES_SLOT_CLEAR: cmd.type = CMD_SES_SLOT_CLEAR; break;
        case UI_SES_LOOP_RANGE: cmd.type = CMD_SES_LOOP_RANGE; break;
        case UI_SES_PLAY_MODE: cmd.type = CMD_SES_PLAY_MODE; break;
        case UI_SES_CUE_SLOT: cmd.type = CMD_SES_CUE_SLOT; break;
        case UI_SES_SWAP_QUANT: cmd.type = CMD_SES_SWAP_QUANT; break;
        case UI_SES_PAT_QUANT: cmd.type = CMD_SES_PAT_QUANT; break;
        case UI_SES_TAIL_MODE: cmd.type = CMD_SES_TAIL_MODE; break;
        case UI_SES_TEMPO_SYNC: cmd.type = CMD_SES_TEMPO_SYNC; break;
        case UI_SES_ARM: cmd.type = CMD_SES_ARM; break;
        case UI_SES_FOCUS: cmd.type = CMD_SES_FOCUS; break;
        case UI_SES_CLIP_NEW: cmd.type = CMD_SES_CLIP_NEW; break;
        default: return -1;
        }
        break;
    }
    case UI_CMD_TEMPO_NUDGE:
        cmd.type = CMD_TEMPO_NUDGE;
        cmd.value = value;
        break;
    case UI_CMD_MUTE_GROUP:
        if (b < 0 || b > CMD_MUTE_AUDIBLE) return -1;
        cmd.type = CMD_MUTE_GROUP;
        cmd.a = (uint16_t)(a & 0xFFFF);
        cmd.b = (uint16_t)b;
        break;
    default:
        return -1;
    }
    return cmd_push(ring, &cmd);
}

/* ------------------------------------------------------- MIX PAN --- */

void composer_pan_text(float pan, char *out, size_t cap)
{
    int pct;

    if (!out || cap == 0) return;
    if (pan < -1.0f) pan = -1.0f;
    if (pan > 1.0f) pan = 1.0f;
    pct = (int)(fast_fabsf(pan) * 100.0f + 0.5f);
    if (pct <= 0) ui_snprintf(out, cap, "C");
    else ui_snprintf(out, cap, "%c%d", pan < 0.0f ? 'L' : 'R', pct);
}

/* The MIX fader readout: dB and percent of the track's 0..MIX_LEVEL_FULL range.
 * One formatter for the screen popup and any other readout, so the number
 * the pad writes and the number the popup shows cannot drift. */
void composer_level_text(float linear, char *out, size_t cap)
{
    float db;
    int pct, t;

    if (!out || cap == 0) return;
    if (!isfinite(linear) || linear < 0.0f) linear = 0.0f;
    pct = (int)(linear / MIX_LEVEL_FULL * 100.0f + 0.5f);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (linear <= 0.001f) {
        ui_snprintf(out, cap, "%d%% -INF", pct);
        return;
    }
    db = 20.0f * fast_log10f(linear);
    t = (int)(db * 10.0f + (db >= 0.0f ? 0.5f : -0.5f));
    ui_snprintf(out, cap, "%d%% %s%d.%ddB", pct, t < 0 ? "-" : "",
                (t < 0 ? -t : t) / 10, (t < 0 ? -t : t) % 10);
}
