#ifndef COMPOSER_UI_POPUP_H
#define COMPOSER_UI_POPUP_H

/* The knob popup: a compact bar over the top rows of any Big Type page.
 * It shows the name of the parameter a knob (or the clicky encoder) is
 * changing and that parameter's value in its own unit.  Both strings come
 * from the same ui_*_knob_map() slot the dial tile draws, so the popup and
 * the tile can never disagree.  It appears on a turn and expires one second
 * after the last movement (bt_takeover_tick owns the clock); no idle
 * animation. */

#include <stdint.h>
#include <stddef.h>

#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/bt/bt_common.h"

/* Resolve the popup text for one physical knob of the current screen.
 * Returns 1 when the knob is on the current map, 0 when it is blank (the
 * takeover's captured strings are then the fallback). */
int ui_popup_text(int shift, int knob, const bt_value_takeover_t *k,
                  char *name, size_t ncap, char *value, size_t vcap);

/* Build the popup into the frame when it is visible.  Called after the page
 * so the bar sits over its top rows.  Looks at g_bt_takeover (a knob turn or
 * the clicky encoder); draws nothing when it is inactive.  `captured` may
 * point to the slot just drawn by ui_mode_knob_board_band() so the popup
 * reuses it with zero extra u1_knob_mode_slots() rebuilds. */
void ui_popup_build(ui_dl_t *dl, uint32_t now_ms);
void ui_popup_build_captured(ui_dl_t *dl, uint32_t now_ms,
                             const ui_knob_slot_t *captured);

/* True when g_u1_knob_slots already holds a fresh snapshot for `(shift,
 * last_turn_ms)` on the current screen (app_knobs.c). */
int u1_knob_slots_fresh_for_popup(int shift, uint32_t last_turn_ms);

/* The pure drawing step, for the real-path tests. */
void ui_popup_draw(ui_dl_t *dl, const ui_theme_t *t,
                   const char *name, const char *value);

#endif /* COMPOSER_UI_POPUP_H */
