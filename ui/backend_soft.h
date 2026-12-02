#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "ui/gfx.h"

#define UI_FB_W 320
#define UI_FB_H 240

void ui_backend_soft_render(const ui_dl_t *dl, uint8_t fb[UI_FB_H][UI_FB_W][3]);
/* Same renderer without the design-rule text guard. */
void ui_backend_soft_render_unchecked(const ui_dl_t *dl,
                                      uint8_t fb[UI_FB_H][UI_FB_W][3]);
bool ui_backend_soft_write_ppm(const uint8_t fb[UI_FB_H][UI_FB_W][3], const char *path);

/* Generic text-box guard: asserts on text containment, row non-overlap, and bar/tick/rule non-intersection */
bool ui_backend_soft_validate_guard(const ui_dl_t *dl, const char **err_out);
/* Big Type layout check: text ink boxes keep a >= 3 px gap from each other and do not
 * overlap graph/waveform/grid strips (strips wider and taller than 12 px). */
bool ui_backend_soft_validate_bt_gaps(const ui_dl_t *dl, const char **err_out);
/* Widget rect check: no two text/rect items of different widgets
 * intersect.  A rect drawn before a text may carry it as a badge (inverted
 * cell, paper backdrop) when it contains the text ink; rects may nest.
 * Everything else — text over text, rect over text, partial rect overlaps —
 * is a drawing bug.  Lines and strips are out of scope here. */
bool ui_backend_soft_validate_widget_rects(const ui_dl_t *dl, const char **err_out);
/* FLASH B: the font-consolidation overflow rule.  Every text ink box must
 * stay on the 320x240 panel and inside its own layout box, no two texts may
 * overlap, and a dial label/value (the 53x10 text boxes inside a 59 px knob
 * tile) must stay inside that tile.  Run on every screen by rect_sweep and
 * the Big Type suite. */
bool ui_backend_soft_validate_text_fit(const ui_dl_t *dl, const char **err_out);

/* Palette validation: every pixel must be a theme token or an anti-aliased blend of exactly two tokens (no pure black, no color outside theme) */
bool ui_backend_soft_validate_palette(const uint8_t fb[UI_FB_H][UI_FB_W][3], const ui_theme_t *t, const char **err_out);

/* Contrast validation: for every text draw, the median background colour under its box and the text colour have WCAG contrast >= 4.5:1 (>= 3:1 for >= 18px or now/write states) */
bool ui_backend_soft_validate_contrast(const ui_dl_t *dl, uint8_t fb[UI_FB_H][UI_FB_W][3], const char **err_out);
