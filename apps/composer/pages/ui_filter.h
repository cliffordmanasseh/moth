#ifndef COMPOSER_UI_FILTER_H
#define COMPOSER_UI_FILTER_H

/* FILTER page (Col 18 R5): the 3x5 SVF + COMB board.
 *
 * Row 1: CUTOFF   RES     MORPH    DRIVE    SVF KEY
 * Row 2: PITCH    DECAY   HI CUT   GATE     COMB MIX
 * Row 3: AP TUNE  AP RES  COMB KEY PM       ROUTE
 *
 * Every cell is one of the fifteen per-track filter parameters
 * (engine/dsp_filter.h); K0 and K5 are board knobs here, like the FM/WT
 * CORE pages.  The dashboard is the shared dial-tile renderer
 * (ui_mode_knob_board), black and white only.
 *
 * The page is a mode of its own, one page (1/1): the pad opens it directly,
 * PREV/NEXT do nothing, and SOUND keeps its own per-engine x/N walk.  The
 * values are per TRACK, not per engine, so switching engines leaves the
 * filter in place.
 */

#include "ui_mode.h"
#include "engine/dsp_filter.h"

typedef struct {
    float (*get)(void *user, int track, int id);
    void (*set)(void *user, int track, int id, float value);
} ui_filter_sinks_t;

void ui_filter_set_sinks(const ui_filter_sinks_t *sinks, void *user);

void ui_filter_enter(ui_ctx_t *c);
void ui_filter_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_filter_button(ui_ctx_t *c, int btn, bool down);
void ui_filter_encoder(ui_ctx_t *c, int delta);
void ui_filter_draw(ui_ctx_t *c);
void ui_filter_leds(ui_ctx_t *c, uint8_t led[8][16]);

int ui_filter_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int ui_filter_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

#endif /* COMPOSER_UI_FILTER_H */
