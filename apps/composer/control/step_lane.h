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
 * on sample tracks, ratchet, ratchet slope/pitch, vibrato, nudge, humanize,
 * chance, action) plus zoom, steps and playhead live directly in
 * `proj_pattern_t.lanes`.
 */

#include <stdint.h>
#include <stddef.h>

#include "model/project.h"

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
    STEP_PARAM_VIB,
    STEP_PARAM_STEPS,     /* track-global                             */
    STEP_PARAM_NUDGE,
    STEP_PARAM_HUMAN,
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
} step_lane_cell_t;

typedef struct {
    step_lane_cell_t cell[STEP_LANES][STEP_MAX_STEPS];
    step_lane_cell_t brush;
    uint16_t steps;
    uint8_t zoom;
    uint8_t playhead;
    int8_t sel_lane;               /* -1 = Brush                          */
    int8_t sel_step;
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
/* Clamp + step a value by `detents` through the real dial path. */
int step_lane_step_value(int param, int value, int detents, int shift,
                         int is_sample);

int step_lane_value(int track, int lane, int step, int param);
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
typedef void (*step_lane_undo_fn)(void *user, const proj_pattern_t *pat);
typedef struct {
    uint8_t down;
    uint8_t dragged;
    uint8_t paint;          /* 1 place, 2 erase */
    int8_t lane;
    int8_t col;             /* absolute step index */
    uint32_t ms;
} step_lane_gesture_t;
int step_lane_pad(step_lane_gesture_t *g, int track, proj_pattern_t *pat,
                  int lane, int step, int down, uint32_t now_ms, int shift,
                  int is_sample, step_lane_undo_fn undo, void *user);

int step_lane_select(int track, int lane, int step);
void step_lane_clear_selection(int track);
int step_lane_selected(int track, int *lane, int *step);
/* STEPS knob: the pattern length follows the track-global step count. */
void step_lane_set_steps(int track, proj_pattern_t *pat, int steps);

int step_lane_on(int track, int lane, int step);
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
int step_lane_page_count(int track);
int step_lane_zoom(int track);
int step_lane_playhead(int track);

/* Copy/Paste for STEP mode:
 * - If a step is selected, copies/pastes that single step (returns 1).
 * - If no step is selected, copies/pastes the active 16-step page (returns 2).
 * - Paste returns 0 if clipboard is empty, -1 if a single step was copied but
 *   no target step is selected. */
int step_lane_copy(int track, int page);
int step_lane_paste(int track, proj_pattern_t *pat, int page, int is_sample,
                    void (*undo)(void *user, const proj_pattern_t *pat),
                    void *user);

/* Playhead column for the frame being drawn: 1 on success. */
int step_lane_play_pos(int track, uint32_t play_tick, int *page, int *col);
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
    uint8_t lane_count[STEP_PAGE_STEPS];   /* 0..8 notes in the column   */
    uint8_t lock_col[STEP_PAGE_STEPS];
    int8_t play_col;              /* -1 when stopped / not on this page   */
    int8_t sel_col;
    int8_t sel_lane;
    step_page_cell_t cell[15];
    int steps;
    const char *bot_l;            /* "BRUSH" or "LOCK V2 S07"            */
    char mode[20];
    const char *bot_m;
    const char *bot_r;
} step_page_view_t;

void step_lane_page_view(step_page_view_t *v, int track, int page,
                         uint32_t play_tick, int playing, int hl_knob);

#endif /* COMPOSER_STEP_LANE_H */
