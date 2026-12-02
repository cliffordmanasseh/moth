#ifndef COMPOSER_UI_SESSION_H
#define COMPOSER_UI_SESSION_H

/* SESSION + SONG pages of the session/arranger model.
 *
 * SESSION is one mode with two pages: CLIPS (page 1/2) and PATTERNS
 * (page 2/2).  SONG has two of its own (page 1/2 the arrangement, page 2/2
 * the knob board).  PREV/NEXT flips the page; the header, the pad grammar
 * and the dial board stay exactly as each section was.  SONG keeps its own
 * side pad (19/R7).
 *
 * The main 8x16 pads are 128 Clips for the focused track, 128 Patterns, or
 * the 128-slot Song timeline.  Columns 16/17 are the T01-T16 track selectors.
 * The screen is the shared 3x5 dial board; there are no full-screen
 * parameter overlays.  The UI only reads session_view.h and only writes
 * through session_view_send().
 */

#include "ui_mode.h"

typedef enum {
    UI_SESSION_PAGE_CLIPS = 0,
    UI_SESSION_PAGE_PATTERNS,
    UI_SESSION_PAGE_COUNT
} ui_session_page_t;

/* SONG has two pages: the arrangement view (16 tracks over the timeline,
 * A/B move the track and the view follows it) and the knob board. */
typedef enum {
    UI_SONG_PAGE_ARRANGE = 0,
    UI_SONG_PAGE_KNOBS,
    UI_SONG_PAGE_COUNT
} ui_song_page_t;

/* The frame calls this after PREV/NEXT changed c->page on SESSION or SONG:
 * the page's temporary cursor (the PATTERNS track list) resets. */
void ui_session_page_changed(ui_ctx_t *c);

/* A small number that changes when a playhead on the visible SESSION/SONG
 * view moves to a new drawn position; 0 while stopped.  The frame mixes it
 * into the redraw signature so the playhead animates. */
uint32_t ui_session_anim_sig(const ui_ctx_t *c);

/* PATTERNS: the track-list cursor below the knobs, -1 = on the knobs.
 * Host tests only: the board image never reads it. */
#if !defined(__arm__)
int ui_session_pattern_row(void);
#endif

/* The section shown by a SESSION page index (frame page 0 or 1). */
ui_session_page_t ui_session_page_from(int page);

void ui_session_enter(ui_ctx_t *c);
void ui_session_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_session_button(ui_ctx_t *c, int btn, bool down);
void ui_session_encoder(ui_ctx_t *c, int delta);
void ui_session_draw(ui_ctx_t *c);
void ui_session_leds(ui_ctx_t *c, uint8_t led[8][16]);
int  ui_session_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_session_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

/* LED grammar for the three sections, including cols 16/17.  app_leds.c
 * calls this instead of the generic 8x16 mode writer. */
void ui_session_rgb(ui_ctx_t *c, uint8_t rgb[8][20][3]);

/* Inspection for the host test and the screenshot harness. */
int ui_session_clip_sel(void);
int ui_session_brush_pat(void);
void ui_session_set_selection(int clip, int pattern, int brush, int reps);
int ui_session_last_knob(void);
/* The top value popup text for one populated slot, or "" when the slot is
 * dimmed.  The popup reads the same map the tile draws. */
void ui_session_popup_text(ui_ctx_t *c, int knob, char *out, size_t cap);

#ifdef SIM_BUILD
/* Simulator test harness only: the page's local selection state. */
const void *ui_session_sim_state(size_t *n);
#endif

#endif /* COMPOSER_UI_SESSION_H */
