#ifndef COMPOSER_STEP_LANE_H
#define COMPOSER_STEP_LANE_H

/* STEP page lane model: 8 voice lanes x up to 256 steps, per track, held in
 * 16-step pages like the unified lane core (seq/lane.h).  The page shows one
 * 16-step page at a time and the sequencer's pattern length follows STEPS,
 * so "1..infinity" is the core's 256-step cap.
 *
 * The pad grid is the lane grid (8 rows x 16 columns of pads, one page of
 * the pattern at a time) and the 3x5 dial board edits either the new-step
 * defaults (Brush: no pad selected) or exactly one step (Step Lock: a pad
 * selected with a hold or Shift+tap).  Nothing else on this page touches
 * the pads: the old pitch grid, audition keyboard, chord entry and
 * hold-column velocity views are gone.
 *
 * Storage is this module's SDRAM lane view (`s_lane`) backed directly by
 * `proj_pattern_t.lanes` (the sequencer's authoritative lane storage).
 * Every edit writes `pat->lanes` directly.
 *
 * All per-step fields (note, velocity, length, glide or sample rack slot
 * on sample tracks, ratchet, ratchet slope/pitch/rate, nudge, chance,
 * action) plus the step rate, steps and playhead live directly in
 * `proj_pattern_t.lanes`.
 *
 * RATE vs ZOOM.  The step rate (`pat->lanes.zoom`, mirrored in `rate`) is
 * how long one stored step plays; ZOOM is only how many stored steps one
 * pad column shows.  Turning ZOOM never changes the tempo or the sound:
 *  - a coarser ZOOM blurs k = zoom / rate steps into one column: the column
 *    lights when any of its steps has a note; a tap on a lit column clears
 *    all of that row's notes in it, a tap on a dark one places a note on the
 *    column's first step;
 *  - a finer ZOOM than the rate refines the storage (each step becomes f
 *    steps, notes keep their time and length), so the gaps can be filled;
 *  - an empty pattern simply takes the ZOOM as its rate (triplets).
 * The STEP page's pad API (pad, publish, page view, cursor, copy/paste,
 * play position, STEPS knob) is in view columns; the cell API (cell, on,
 * locked, commit, steps) stays in stored steps.
 */

#include <stdint.h>
#include <stddef.h>

#include "model/project.h"
#include "seq/harmony/scales.h"

#define STEP_LANES 8
#define STEP_PAGE_STEPS 16
#define STEP_MAX_STEPS 256

typedef enum {
    STEP_PARAM_NOTE = 0,
    STEP_PARAM_VEL,
    STEP_PARAM_LEN,
    STEP_PARAM_GLIDE,     /* SAMPLE slot 1..64 on a sample track      */
    STEP_PARAM_ZOOM,      /* track-global                             */
    STEP_PARAM_RATCH,
    STEP_PARAM_RSLOPE,
    STEP_PARAM_RPITCH,
    STEP_PARAM_RRATE,     /* RATCH RATE: AUTO or 1/64..1 BAR (was VIB) */
    STEP_PARAM_STEPS,     /* track-global                             */
    STEP_PARAM_NUDGE,
    STEP_PARAM_SCALE,     /* track-global LOCK / CHROMATIC (was HUMAN) */
    STEP_PARAM_CHANCE,
    STEP_PARAM_ACTION,
    STEP_PARAM_PLAYHEAD,  /* track-global                             */
    STEP_PARAM_COUNT
} step_param_t;

enum {
    STEP_KIND_RANGE = 0,   /* one unit per detent, linear range         */
    STEP_KIND_DISCRETE,    /* one index per detent, index/(count-1)     */
    STEP_KIND_BIPOLAR      /* bottom = min, centre = half               */
};

typedef struct {
    const char *label;      /* dial-board label, <= 11 chars          */
    const char *abbr;       /* on-panel abbreviation, <= 4 chars      */
    int16_t min;
    int16_t max;
    int16_t def;
    uint8_t kind;
    uint8_t global;         /* column 5: track-global, ignores the step */
    int8_t shift_step;      /* NOTE: 12, everything else 1            */
} step_param_info_t;

const step_param_info_t *step_param_info(int param);
int step_zoom_count(void);
const char *step_zoom_name(int zoom);
int step_zoom_ticks(int zoom);

typedef struct {
    uint16_t on;
    uint16_t lock;                 /* bit per param: value is a step lock */
    int16_t v[STEP_PARAM_COUNT];
    uint8_t link;                  /* 0, or STEP_LINK_ON | source lane    */
    uint8_t link_pad;
} step_lane_cell_t;

/* A glide link from another lane (seq/lane.h SEQ_LANE_FLAG_LINK). */
#define STEP_LINK_ON 0x80u

typedef struct {
    step_lane_cell_t cell[STEP_LANES][STEP_MAX_STEPS];
    step_lane_cell_t brush;
    uint32_t sel_mask[STEP_LANES][STEP_MAX_STEPS / 32];
    uint16_t sel_count;            /* 0 = Brush, 1 = Lock, >1 = Multi-Select */
    uint16_t steps;                /* stored steps, at `rate`             */
    uint8_t zoom;                  /* view: page zoom index (4BAR..1/128) */
    uint8_t rate;                  /* storage: seq_lane_zoom_t            */
    uint8_t playhead;
    int8_t sel_lane;               /* anchor lane (-1 = Brush)            */
    int16_t sel_step;              /* anchor step 0..STEP_MAX_STEPS-1     */
} step_lane_track_t;

void step_lane_init(void);
step_lane_track_t *step_lane_track(int track);
/* Forget the cached lane view (undo, project load, pattern switch): the next
 * enter() rebuilds it from that track's pattern. */
void step_lane_invalidate(void);
void step_lane_enter(int track, proj_pattern_t *pat);
int step_lane_zoom_to_seq(int zoom);
void step_lane_commit_cell(int track, proj_pattern_t *pat, int lane, int step,
                           int is_sample);

/* The one dial norm rule: the value's position in its declared range.
 * Discrete uses index/(count-1); bipolar's bottom is min. */
float step_lane_norm(int param, int value, int is_sample);
void step_lane_format(char *out, size_t cap, int param, int value,
                      int is_sample);
/* Wide popup formatter: shows live ms alongside beat-synced glide ("2 ST · 250MS"),
 * falls back to step_lane_format() for all other parameters. */
void step_lane_format_popup(char *out, size_t cap, int track, int param,
                            int value, int is_sample, uint32_t bpm_milli);
/* Clamp + step a value by `detents` through the real dial path.
 * `fine` enables 1/32-step precision on LENGTH (Hold Encoder + Twist);
 * `shift` + `fine` (or `shift` on K3) steps ±1 whole step on LENGTH. */
int step_lane_step_value_ex(int param, int value, int detents, int shift,
                            int fine, int is_sample);
int step_lane_step_value(int param, int value, int detents, int shift,
                         int is_sample);

int step_lane_value(int track, int lane, int step, int param);
/* Selection-aware value query: sets *mixed = 1 when sel_count > 1 and
 * selected ON notes disagree on `param` (returning the anchor cell's value). */
int step_lane_sel_value(int track, int param, int *mixed);
typedef void (*step_lane_undo_fn)(void *user, const proj_pattern_t *pat);
/* Apply a knob/encoder turn across BRUSH, single Step Lock, or Multi-Select
 * (relative for NOTE/VEL/LEN/NUDGE/RSLOPE/RPITCH, absolute for GLIDE/SAMPLE/
 * RATCH/RRATE/CHANCE/ACTION).  Calls `undo` at most once right before the
 * first cell actually mutates.  Returns 1 if anything changed. */
int step_lane_apply_delta(int track, proj_pattern_t *pat, int param,
                          int detents, int shift, int fine, int is_sample,
                          step_lane_undo_fn undo, void *user);
int step_lane_sel_count(int track);
int step_lane_is_selected(int track, int lane, int step);
int step_lane_rate_ticks(int track);
/* The value of one specific cell (no brush/selection indirection). */
int step_lane_at(int track, int lane, int step, int param);
int step_lane_set(int track, proj_pattern_t *pat, int param, int value,
                  int is_sample);
/* Update only the track's sample brush (1..64) without altering existing steps. */
void step_lane_set_sample_brush(int track, int slot_1based);
/* Tap: place with the brush defaults when empty, erase when present.
 * Returns 1 placed, 2 erased, 0 no-op. */
int step_lane_tap(int track, proj_pattern_t *pat, int lane, int step,
                  int is_sample);
/* Pad gesture (tap places/erases, hold >= 350 ms selects, a second pad on
 * the same lane paints).  The callback runs before each mutation so the app
 * can snapshot the pattern for undo.  Returns 1 placed, 2 erased, 3 selected,
 * 0 nothing. */
typedef struct {
    uint8_t down;
    uint8_t dragged;
    uint8_t paint;          /* 1 place, 2 erase */
    int8_t lane;            /* pad row (the lane in LANES view)        */
    int16_t col;            /* absolute step index (0..STEP_MAX_STEPS-1) */
    uint8_t pair;           /* a second note pad is held: link pending */
    int8_t lane2;
    int16_t col2;
    uint8_t shift_sel;      /* pad pressed while Shift was held        */
    uint8_t shift_was_sel;  /* first Shift pad was already selected    */
    uint8_t shift_boxed;    /* second pad formed a Shift marquee box   */
    uint32_t ms;
    uint32_t ms2;
} step_lane_gesture_t;

/* step_lane_pad() / step_roll_pad() results beyond 0..3. */
enum {
    STEP_PAD_LINKED = 4,     /* the later note now glides from the earlier */
    STEP_PAD_UNLINKED,       /* the pair was linked: the glide is removed  */
    STEP_PAD_RELINKED,       /* the later note glided from another note    */
    STEP_PAD_NOT_NEXT,       /* another note sits between them in the lane */
    STEP_PAD_SAME_STEP,      /* both notes are on one step                 */
    STEP_PAD_FULL,           /* PIANO: all eight lanes are used there      */
    STEP_PAD_NO_GLIDE        /* sample tracks have no glide                */
};
/* Holding two note pads together for this long links them. */
#define STEP_LINK_HOLD_MS 500u

/* Link (or unlink) two notes: the later one glides from the earlier one.
 * The first link moves the later note into the earlier note's lane when
 * that lane is free on its step; otherwise it stays in its lane and glides
 * from the other lane (one note can feed several).  Returns a STEP_PAD_*. */
int step_lane_link(int track, proj_pattern_t *pat, int lane_a, int step_a,
                   int lane_b, int step_b, int is_sample);
/* The lane a note glides from (its own lane for a plain glide), or -1. */
int step_lane_glide_src(int track, int lane, int step);

int step_lane_pad(step_lane_gesture_t *g, int track, proj_pattern_t *pat,
                  int lane, int step, int down, uint32_t now_ms, int shift,
                  int is_sample, step_lane_undo_fn undo, void *user);

int step_lane_select(int track, int lane, int step);

/* ---- views: LANES (rows = voice lanes) or PIANO (rows = scale notes) ---- */
enum { STEP_VIEW_LANES = 0, STEP_VIEW_PIANO = 1 };
/* The default for tracks not toggled yet (the DISPLAY setting). */
void step_lane_set_view_default(int view);
/* Or read it live from the settings (main installs ui_settings_step_view). */
void step_lane_set_view_default_source(int (*fn)(void));
/* The track's view; drum tracks open in LANES. */
int step_lane_view(int track, int is_drum);
/* Shift+VIEW: flip this track's view.  Returns the new view. */
int step_lane_toggle_view(int track, int is_drum);
/* PIANO rows: the MIDI note of pad row 0 (top) .. 7, or -1 when the row is
 * outside C1..C6.  The rows follow the project scale. */
int step_roll_row_note(int track, int row);
/* Scroll the PIANO rows by `rows` scale notes (+ = up). */
void step_roll_scroll(int track, int rows);
/* The scale's root note in a row (lit dimly), 1 or 0. */
int step_roll_row_is_root(int track, int row);
/* The lane holding `note` on `step`, or -1. */
int step_roll_lane_of(int track, int step, int note);
/* "C3-G3": the visible PIANO range. */
void step_roll_range(int track, char *out, size_t cap);
/* PIANO pad gesture: same results as step_lane_pad().  A tap on an empty
 * pad places the row's note in a free lane (the lane whose last note is
 * nearest in pitch); the rest works like LANES, on the note under the pad. */
int step_roll_pad(step_lane_gesture_t *g, int track, proj_pattern_t *pat,
                  int row, int step, int down, uint32_t now_ms, int shift,
                  int is_sample, step_lane_undo_fn undo, void *user);
void step_lane_clear_selection(int track);
int step_lane_selected(int track, int *lane, int *step);
/* STEPS knob: the pattern length follows the track-global step count. */
void step_lane_set_steps(int track, proj_pattern_t *pat, int steps);

int step_lane_on(int track, int lane, int step);

/* The track's note set: the project scale (SETTINGS ROOT/SCALE) when its
 * SCALE is LOCK, chromatic when CHROM. */
int step_lane_chromatic(int track);
void step_lane_track_scale(int track, seq_scale_t *sc);
int step_lane_locked(int track, int lane, int step);

/* ---- GEN mode: USER_LOCK and direct cell writes --------------------------
 * The unified STEP page's generator fills the lane grid itself, so it needs
 * a way past the brush/selection indirection.  USER_LOCK is the free bit 15
 * of the cell's lock word (only 15 parameters exist), which keeps the lane
 * record's size and the saved pattern untouched. */
#define STEP_LANE_USER_LOCK 0x8000u

int step_lane_user_locked(int track, int lane, int step);
/* The cell itself, for a generator fill (NULL when out of range). */
step_lane_cell_t *step_lane_cell(int track, int lane, int step);
/* Write every changed cell into the pattern in one pass (the generator marks
 * cells directly, then calls this once). */
void step_lane_gen_commit(int track, proj_pattern_t *pat, int is_sample);
int step_lane_steps(int track);
/* ---- view columns (ZOOM) ------------------------------------------------ */
/* Stored steps per pad column (>= 1). */
int step_lane_view_k(int track);
/* Pad columns the pattern spans at the current ZOOM. */
int step_lane_cols(int track);
/* Any note / any user lock among the column's steps in this lane. */
int step_lane_col_on(int track, int lane, int col);
int step_lane_col_user_locked(int track, int lane, int col);
/* The selection as a (lane, column) pair; select by column picks the first
 * note in the column (or its first step when the column is empty). */
int step_lane_selected_col(int track, int *lane, int *col);
int step_lane_select_col(int track, int lane, int col);
/* The ZOOM a turn to `want` lands on (unreachable values are skipped in the
 * turn's direction), or -1.  *rewrites is set when that ZOOM must rewrite
 * the pattern (a refine, or an empty pattern's new rate): push undo first. */
int step_lane_zoom_target(int track, int want, int *rewrites);
int step_lane_page_count(int track);
/* The pads show 16 columns from any first column (NEXT/PREV move one):
 * `first` clamped to 0..cols-16 (0 when the pattern fits on the pads). */
int step_lane_clamp_first(int track, int first);
int step_lane_zoom(int track);
int step_lane_playhead(int track);

/* Copy/Paste for STEP mode:
 * - If a step is selected, copies/pastes that single step (returns 1).
 * - If no step is selected, copies/pastes the 16 steps on the pads, from
 *   step `first` (returns 2).
 * - Paste returns 0 if clipboard is empty, -1 if a single step was copied but
 *   no target step is selected. */
int step_lane_copy(int track, int first);
int step_lane_paste(int track, proj_pattern_t *pat, int first, int is_sample,
                    void (*undo)(void *user, const proj_pattern_t *pat),
                    void *user);

/* Live sequencer step source (main installs step_play_track_step wrapper so
 * the STEP playhead honors all 11 PLAYHEAD modes instead of linear tick math). */
void step_lane_set_play_step_source(int (*fn)(int track));

/* Playhead column for the frame being drawn: 1 on success. */
int step_lane_play_pos(int track, uint32_t play_tick, int *page, int *col);
/* The column under the playhead (0..cols-1), or -1. */
int step_lane_play_step(int track, uint32_t play_tick);
/* Publish the lane view into the frame state (LEDs + mini-bar). */
struct composer_ui_state_s;
void step_lane_publish(struct composer_ui_state_s *st, int track, int play_tick);

/* ---- the idle page view (3x5 board + slim mini-bar) --------------------- */
typedef struct {
    const char *label;            /* full dial label, shared board         */
    const char *abbr;
    char value[12];
    float norm;
    uint8_t global;
    uint8_t locked;
    uint8_t active;
} step_page_cell_t;

typedef struct {
    const char *context;          /* "T01 · LOCK V3 S05"                  */
    uint8_t playing;
    int page;
    int pages;
    int first;                    /* first step on the pads               */
    uint8_t lane_count[STEP_PAGE_STEPS];   /* 0..8 notes in the column   */
    uint8_t piano;                /* PIANO view                           */
    uint16_t out_above;           /* PIANO: col has notes above the rows  */
    uint16_t out_below;           /* ... below the rows                   */
    uint16_t out_scale;           /* ... outside the scale                */
    char range[12];               /* PIANO: "C3-G3"                       */
    uint8_t lock_col[STEP_PAGE_STEPS];
    int8_t play_col;              /* -1 when stopped / not on this page   */
    int8_t sel_col;
    int8_t sel_lane;
    uint16_t sel_count;           /* 0=BRUSH, 1=LOCK, >1=MULTI-SELECT     */
    uint16_t sel_col_mask;        /* bit col: any note in col is selected */
    step_page_cell_t cell[15];
    int steps;
    const char *bot_l;            /* "BRUSH" or "LOCK V2 S07"            */
    char mode[20];
    const char *bot_m;
    const char *bot_r;
} step_page_view_t;

/* The board and mini-bar for the 16 steps from step `first`. */
void step_lane_page_view(step_page_view_t *v, int track, int first,
                         uint32_t play_tick, int playing, int hl_knob);

#endif /* COMPOSER_STEP_LANE_H */
