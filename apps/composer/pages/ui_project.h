#ifndef COMPOSER_UI_PROJECT_H
#define COMPOSER_UI_PROJECT_H

/* PROJECTS page: the SD project browser, opened with Shift+Save.
 *
 * Screen
 *   row 1   ACTIONS: NEW · SAVE AS · DELETE
 *   rows    the project list: name, size, date; the selected row is inverted
 *   hint    the gestures, or the dialog's question
 * Grid
 *   all 128 pads are the same list, 16 per row, so a tapped pad is the
 *   project at that index (16 rows worth of projects, 8 at a time).
 *
 * Gestures
 *   A / B            move one row (actions first, then the projects)
 *   encoder          scroll the list (8 rows at a time) and move the
 *                    highlight with it
 *   encoder push     run: NEW / SAVE AS / DELETE, or LOAD the
 *                    highlighted project
 *   Fill/Delete      hold + pad = delete that project
 *   Save             save as (opens the name editor)
 *   name editor      encoder picks the character, A/B move the cursor,
 *                    push or Save confirms, Fill cancels
 *
 * The page does no file I/O itself and never touches the SD card: the app
 * owns the audio-safe save/load path (its copy of the project must be
 * serialised with seq/model/engine, and SD writes must stop the sequencer).
 * It installs a small vtable, exactly like the SOUND/FX sinks; the host test
 * installs a fake one with an in-memory file list.  See ui_project_io_t.
 *
 * The mode only calls model/project.h for the current project (proj_get is
 * not used here: the app passes names and results back).
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "ui_mode.h"

#define UI_PROJECT_NAME 13      /* 8.3 name plus NUL, "PRJ01.PS2" */
#define UI_PROJECT_MAX  128     /* pads in the bank / entries we hold */
#define UI_PROJECT_ROWS 7       /* list rows on the screen */

typedef struct {
    char name[UI_PROJECT_NAME]; /* "PRJ07.PS2" */
    uint32_t size;              /* bytes */
    uint16_t date;              /* FAT date, 0 = unknown */
    uint16_t time;              /* FAT time, 0 = unknown */
} ui_project_entry_t;

/* Everything the page needs from the app.  Any function may be NULL; the
 * page then shows the action as unavailable instead of calling it. */
typedef struct {
    void *user;

    /* Fill out[] with up to max projects, sorted or not (the page sorts by
     * name).  Returns the count, or -1 when there is no usable SD card. */
    int (*list)(void *user, ui_project_entry_t *out, int max);

    /* Load one project into the running instrument.  0 = ok. */
    int (*load)(void *user, const char *name);

    /* Save the running project under `name` (save as).  0 = ok. */
    int (*save_as)(void *user, const char *name);

    /* Delete one file.  0 = ok. */
    int (*remove)(void *user, const char *name);

    /* Replace the running project with a new empty one (unsaved).  0 = ok. */
    int (*new_project)(void *user);

    /* 1 while the running project has changes that are not on the card. */
    int (*dirty)(void *user);

    /* Bumped on every project edit.  When provided, AUTOSAVE is a live
     * background snapshot: short idle debounce, immediate on STOP, and it
     * skips the card while the token does not move.  NULL keeps the old
     * two-minute safety timer (host fakes and older callers). */
    uint32_t (*change_gen)(void *user);

    /* Autosave.  Write the running project to AUTOSAVE.LIV with an
     * atomic write; 0 = started.  May be NULL, then autosave is off. */
    int (*autosave)(void *user);

    /* 1 while the user is turning knobs or pressing keys (may be NULL).  A
     * due live autosave waits until this drops: building the snapshot and
     * opening the file are long main-loop passes that cost knob and
     * encoder input. */
    int (*defer)(void *user);

    /* Completion of the background write (may be NULL for simple fakes):
     * save_active() = 1 while any project write is on the card;
     * autosave_result() = 1 last live snapshot committed, -1 failed,
     * 0 none/running.  The page keeps the change token pending until the
     * write really lands, then retries a failure by itself. */
    int (*save_active)(void *user);
    int (*autosave_result)(void *user);

    /* The project now lives in `name` (after a save-as or a load), so a
     * later quick save can go to the same file. */
    void (*saved)(void *user, const char *name);

    /* Seamless cue at next bar (while playing).  0 = ok. */
    int (*cue)(void *user, const char *name);
    void (*cue_cancel)(void *user);
    int (*cue_state)(void *user);
} ui_project_io_t;

void ui_project_set_io(const ui_project_io_t *io);
/* Tell the page which file the running project came from (the boot resume
 * loads before the UI is installed), so it is highlighted and SAVE AS starts
 * from its name. */
void ui_project_set_current(const char *name);
/* The frame page selects the view: 0 = files, 1 = actions.  A page change
 * moves the cursor into that page's range so the inverted cell and PUSH
 * always name the same thing. */
void ui_project_set_page(ui_ctx_t *c, int page);

/* ------------------------------------------------------------ autosave ---
 *
 * The app calls ui_autosave_tick() once per UI frame (or per second), whether
 * or not the page is open.  With the app's change_gen callback (the board),
 * AUTOSAVE is a live background snapshot: about 1.5 s after the last edit,
 * immediately when the transport stops, and also while the transport runs —
 * the app builds it without stopping playback and writes the card in small
 * main-loop slices.  It skips the card while the change token is still and
 * retries quietly after a busy/failed write; the previous good snapshot
 * stays valid.  Without change_gen (host fakes) the old two-minute stopped-
 * only safety copy is kept.  The live file is internal (AUTOSAVE.LIV).
 */
#define UI_AUTOSAVE_PERIOD_MS 120000u   /* legacy timer without change_gen */
#define UI_AUTOSAVE_RETRY_MS   20000u
#define UI_AUTOSAVE_IDLE_MS     1500u   /* live: settle after the last edit  */
#define UI_AUTOSAVE_FAST_RETRY_MS 2500u /* live: quiet retry after a failure */

void ui_autosave_tick(ui_ctx_t *c, uint32_t now_ms);
/* now_ms of the last successful autosave, 0 = never. */
uint32_t ui_autosave_last_ms(void);
/* Force the timer (tests and "save now"). */
void ui_autosave_reset_timer(void);

void ui_project_enter(ui_ctx_t *c);
void ui_project_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_project_button(ui_ctx_t *c, int btn, bool down);
void ui_project_encoder(ui_ctx_t *c, int delta);
void ui_project_draw(ui_ctx_t *c);
void ui_project_leds(ui_ctx_t *c, uint8_t led[8][16]);
int  ui_project_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_project_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

/* The page's own state, for the frame and the tests. */
typedef enum {
    UI_PROJECT_PHASE_LIST = 0,  /* browsing (actions + list) */
    UI_PROJECT_PHASE_NAME,      /* the save-as name editor */
    UI_PROJECT_PHASE_CONFIRM,   /* a yes/no question on the carousel */
} ui_project_phase_t;

typedef enum {
    UI_PROJECT_ACT_NEW = 0,
    UI_PROJECT_ACT_SAVE_AS,
    UI_PROJECT_ACT_DELETE,
    UI_PROJECT_ACT_CUE,
    UI_PROJECT_ACT_COUNT
} ui_project_action_t;

int ui_project_count(void);
const ui_project_entry_t *ui_project_at(int index);
int ui_project_selected(void);         /* 0..count-1, or -1 */
int ui_project_action(void);           /* highlighted action, or -1 */
ui_project_phase_t ui_project_phase(void);
const char *ui_project_editor_name(void);
int ui_project_editor_cursor(void);
int ui_project_unsaved(void);
int ui_project_cue_state(void);
const char *ui_project_status(void);   /* last result line */
/* Re-scan the card (the frame calls this after a save/load). */
void ui_project_refresh(ui_ctx_t *c);
/* The card's file list changed outside the page (a background save
 * finished).  Only marks the list stale: the main loop's
 * ui_project_service() re-scans it, never in the middle of a page action
 * that holds a pointer into the list. */
void ui_project_files_changed(void);
void ui_project_service(void);
/* Test hook. */
void ui_project_reset(void);

#endif /* COMPOSER_UI_PROJECT_H */
