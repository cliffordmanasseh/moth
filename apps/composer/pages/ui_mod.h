#ifndef COMPOSER_UI_MOD_H
#define COMPOSER_UI_MOD_H

/* MOD page: the 8 x 8 pad pin-matrix and the context-aware 3 x 5 board.
 *
 * Pads (8 x 16 grid)
 *   columns 0..7   sources L1 L2 L3 L4 E1 E2 STEP RAND
 *   columns 16..17 tracks T01..T16 (16 = T01..T08, 17 = T09..T16)
 *   columns 8..13  dark
 *   rows 0..7      an eight-row window over the active track's ordered
 *                  destination list (named engine params, then MIX, then FX)
 *
 *   tap empty cell  patch Source -> Destination at +35 % and focus it
 *   tap patched     focus the pin
 *   Shift + tap     remove the pin
 *   A / B           scroll the destination window up / down
 *
 * OLED pages (NEXT / BACK, no auto-flip)
 *   MATRIX  the labelled 8 x 8 grid, header TXX ENGINE // MOD MATRIX and
 *           SLOTS X/16, 8 row names, scrollbar, focused cell in red and a
 *           one-line focused-pin summary.  This is the default view.
 *   KNOBS   the shared 3 x 5 dial board (ui_mode_knob_board):
 *           Row 1  DEPTH | CURVE | POLARITY | PIN STATE | -
 *           Row 2-3 adapt to the focused source: LFO, E1/E2, STEP or RAND.
 *
 * Encoder: MATRIX turn = scroll Y, click = open KNOBS.  KNOBS behaves like
 * every other dial board (turn edits, push selects/toggles, Shift+push
 * resets).  A / B scroll Y on both pages; PREV is BACK on KNOBS and the
 * existing way to SOUND on MATRIX; NEXT opens KNOBS from MATRIX.
 *
 * The page reads a modv_view_t snapshot and writes only through
 * mod_view_send(); it never mutates live model state.
 */

#include <stdint.h>
#include <stdbool.h>

#include "ui_mode.h"
#include "mod_view.h"

void ui_mod_enter(ui_ctx_t *c);
void ui_mod_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_mod_button(ui_ctx_t *c, int btn, bool down);
void ui_mod_encoder(ui_ctx_t *c, int delta);
void ui_mod_draw(ui_ctx_t *c);
void ui_mod_leds(ui_ctx_t *c, uint8_t led[8][16]);

int ui_mod_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int ui_mod_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

/* CLEAR (the VIEW button) removes the focused pin on either OLED page.
 * Returns 1 when a pin was removed, 0 when the page had nothing to clear. */
int ui_mod_clear(ui_ctx_t *c);

/* The frame still counts one MOD screen; the two OLED views switch with
 * NEXT/BACK and never with the page counter. */
int ui_mod_matrix_pages(const ui_ctx_t *c);

#define UI_MOD_PAGE_MATRIX 0
#define UI_MOD_PAGE_KNOBS  1
int ui_mod_page(void);
/* Track-column LED byte (T01..T16); the frame maps it to cols 16/17. */
/* Follow the frame's selected track (the MOD page has no track pads). */
void ui_mod_set_track(int track);

/* Inspection helpers for the frame and the tests. */
int ui_mod_active_track(void);
int ui_mod_scroll(void);
int ui_mod_focus_src(void);
int ui_mod_focus_dest(void);
int ui_mod_row_name(const ui_ctx_t *c, int row, char *out, int cap);
/* Left and right halves of the page header, exactly as drawn. */
int ui_mod_header_text(const ui_ctx_t *c, char *left, int lcap,
                       char *right, int rcap);

#endif /* COMPOSER_UI_MOD_H */
