#ifndef COMPOSER_RANDOMIZE_ENGINE_H
#define COMPOSER_RANDOMIZE_ENGINE_H

/* The page-scoped RANDOMIZE / MUTATE engine.
 * Plain C11 with no libplay dependency, so the same code is
 * host-tested and runs on the board.
 *
 * Every page is a board of up to fifteen dial cells.  A cell filled through
 * ui_knob_slot_set_range() carries its declared min/max/step/kind, so the
 * generic walker can draw a new value inside the range the board itself
 * shows, and then applies it through the page's real knob dispatcher - the
 * same path a hand turn takes, so popups, commands, persistence and the
 * undo coalescing all follow.  Cells flagged UI_CELL_NO_RAND are skipped;
 * RAND/RANDOM action cells are applied through the engine's own
 * randomizer instead of being walked.
 *
 * RANDOMIZE draws uniformly inside each cell's declared range (with the
 * page's musical safety caps); MUTATE moves each cell by 10-20 % of its
 * range (one table step for a discrete selector).  Both are pure functions
 * of the seed the caller supplies, never rand().
 *
 * The undo callback is called exactly once per page, before the first edit;
 * the caller labels the step.  A page with nothing to change returns 0 and
 * calls no callback.
 */

#include <stdint.h>

#include "ui_mode.h"

typedef enum {
    UI_RAND_PAGE_NONE = 0,
    UI_RAND_PAGE_SOUND,
    UI_RAND_PAGE_FILTER,
    UI_RAND_PAGE_MIX,
    UI_RAND_PAGE_STEP,
    UI_RAND_PAGE_AUTOM,
    UI_RAND_PAGE_MOD,          /* the page's exposed knob board          */
    UI_RAND_PAGE_MOD_MATRIX,   /* existing pins: depth only, never add   */
    UI_RAND_PAGE_FX,
    UI_RAND_PAGE_SETTINGS,     /* inert by contract                      */
    UI_RAND_PAGE_SESSION,      /* CLIPS / PATTERNS / SONG: inert         */
    UI_RAND_PAGE_PROJECT       /* project overlay: inert                 */
} ui_rand_page_t;

/* Undo flavour the page used, so the caller pushes the matching snapshot. */
typedef enum {
    UI_RAND_UNDO_NONE = 0,
    UI_RAND_UNDO_PATTERN,
    UI_RAND_UNDO_TRACK,
    UI_RAND_UNDO_GLOBAL
} ui_rand_undo_t;

typedef struct {
    /* The active screen's real board: u1_knob_mode_slots/u1_knob_mode_turn
     * in the app.  Tests pass a page's own map/turn pair. */
    int (*map)(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
    int (*turn)(ui_ctx_t *c, int knob, int delta_steps, int shift);
    /* One undo snapshot, pushed before the first edit. */
    void (*undo_pat)(void *user, int track, uint32_t gid, const char *label);
    void (*undo_track)(void *user, int track, uint32_t gid, const char *label);
    void (*undo_global)(void *user, uint32_t gid, const char *label);
    /* Optional command-queued mod pin writer so the app routes through CMD_MOD. */
    int (*mod_pin_set)(int track, int pin, int src, int dest, int depth);
    void *user;
} ui_rand_ops_t;

/* Apply RANDOMIZE (mutate = 0) or MUTATE (mutate = 1) to one page.
 * `track` is the selected track, `lane` the AUTOM lane (-1 = none).
 * Returns 1 when the page changed, 0 when the page ignores the action
 * (settings/session/project/START carousel, or nothing to change).
 * undo_kind receives the snapshot the caller must push; it is filled before
 * any edit, and stays UI_RAND_UNDO_NONE when the result is 0. */
int ui_randomize_apply(ui_ctx_t *c, ui_rand_page_t page, int mutate,
                       int track, int lane, uint32_t seed,
                       const ui_rand_ops_t *ops, ui_rand_undo_t *undo_kind);

#endif /* COMPOSER_RANDOMIZE_ENGINE_H */
