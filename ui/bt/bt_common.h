#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "ui/gfx.h"
#include "ui/theme.h"

/* Big Type shared widgets and value-takeover state machine.
 * Plain C11, no engine/ or libplay dependencies. */

typedef struct {
    bool active;
    bool ever_turned;
    uint32_t start_turn_ms;
    uint32_t last_turn_ms;
    uint32_t last_draw_ms;
    float prev_norm_01;
    float norm_01;
    bool has_ghost;
    float ghost_01;
    char param_name[24];
    char value_str[16];
    char neighbour_str[24];
} bt_value_takeover_t;

void bt_takeover_on_turn(bt_value_takeover_t *st, uint32_t now_ms,
                         const char *param, const char *value,
                         const char *neighbour, float norm_01);
void bt_takeover_tick(bt_value_takeover_t *st, uint32_t now_ms);
bool bt_takeover_should_draw(bt_value_takeover_t *st, uint32_t now_ms, bool dirty);

/* Baseline-aligned text helpers (SVG <text y="..."> is baseline). */
void bt_text(ui_dl_t *dl, int x, int baseline_y, int font, uint32_t rgb,
             const char *s, int tracking_px, ui_role_t role);
void bt_text_right(ui_dl_t *dl, int right_x, int baseline_y, int font,
                   uint32_t rgb, const char *s, int tracking_px, ui_role_t role);
void bt_text_center(ui_dl_t *dl, int cx, int baseline_y, int font, uint32_t rgb,
                    const char *s, int tracking_px, ui_role_t role);

/* Filled circle via thick zero-length line (safe EVE LINES primitive). */
void bt_dot(ui_dl_t *dl, int cx, int cy, int radius_px, uint32_t rgb, ui_role_t role);

/* Outlined rectangle using 4 lines (no polygons). */
void bt_rect_outline(ui_dl_t *dl, int x0, int y0, int x1, int y1,
                     uint32_t rgb, ui_role_t role);

/* Top header: left bold token + grey context + optional red play dot at (304, 18). */
void bt_frame_page(int page, int count);
/* The frame owns the REC mark.  Set once per built frame from the
 * app state; bt_header then shows a red REC + dot in the top-right corner
 * on every Big Type screen, so arming outside the REC view is visible. */
void bt_rec_mark(bool armed, bool recording);
/* Count-in beats left (0 = none), set once per frame.  While non-zero,
 * bt_header draws "COUNT-IN n" in place of every screen's context. */
void bt_count_in_mark(unsigned beats_left);
void bt_header(ui_dl_t *dl, const ui_theme_t *t, const char *left_tok,
               const char *context, bool playing, bool red_left);

/* Left edge marks (x=0, y=44/182, 3x18) + 3 bottom soft-key words (y=232).
 * The words are always PREV / PLAY (STOP while playing) / NEXT. */
void bt_keys(ui_dl_t *dl, const ui_theme_t *t,
             bool left_a_active, bool left_b_active,
             const char *bot_l, const char *bot_m, const char *bot_r,
             bool bot_l_red, bool bot_m_red, bool bot_r_red,
             bool bot_r_boxed);

/* The one footer every screen gets: clears the bottom strip, then draws
 * PREV / PLAY (STOP while playing) / NEXT.  ui_build() calls it last. */
void bt_footer(ui_dl_t *dl, const ui_theme_t *t);

/* The same three soft-key words, with the labels the caller really wires.
 * Only MIX uses this; the shared footer overrides it. */
void bt_keys_labeled(ui_dl_t *dl, const ui_theme_t *t,
                     const char *l, const char *m, const char *r,
                     bool l_red, bool m_red, bool r_red);

/* Horizontal fader/progress bar with optional 4x12 thumb. */
void bt_fader(ui_dl_t *dl, const ui_theme_t *t, int x, int y, int w,
              float norm_01, bool show_thumb);
