#include "ui/theme.h"

static const ui_theme_t theme_bigtype = {
    .inverted = true,
    .track_strip = false,
    .paper  = 0x000000,
    .ink    = 0xFFFFFF,
    .grey   = 0x8E8E93,
    .faint  = 0x2C2C30,
    .red    = 0xFF3B30,
    .redT   = 0xFF3B30,
    .redBg  = 0xFF3B30,
    .reach  = 0x6C6C70,
    .split  = 0x4A4A4F,
    .onInk  = 0x000000,
    .softInk = 0xB8B8BD,   /* dial hairlines: white at ~72% */
    .deepInk = 0x3A3A3E,   /* dial track: a shade darker than split */
    .track_colors = {
        0xE53935, 0xFB8C00, 0xFDD835, 0x7CB342,
        0x00897B, 0x039BE5, 0x1E88E5, 0x5E35B1,
        0x8E24AA, 0xD81B60, 0x6D4C41, 0x546E7A,
        0x00ACC1, 0x43A047, 0x3949AB, 0xF4511E
    },
    .keys = {
        { .x = 0,   .y = 44,  .w = 32,  .h = 18, .mux_ch = 0, .is_left = true  },
        { .x = 0,   .y = 182, .w = 32,  .h = 18, .mux_ch = 3, .is_left = true  },
        { .x = 0,   .y = 220, .w = 110, .h = 20, .mux_ch = 7, .is_left = false },
        { .x = 110, .y = 220, .w = 98,  .h = 20, .mux_ch = 8, .is_left = false },
        { .x = 208, .y = 220, .w = 112, .h = 20, .mux_ch = 9, .is_left = false },
    }
};

const ui_theme_t *ui_theme_bigtype(void) {
    return &theme_bigtype;
}

bool ui_theme_validate_color(const ui_theme_t *t, uint32_t rgb, ui_role_t role) {
    if (!t) return false;

    /* Is the color one of the red variants? */
    bool is_red = (rgb == t->red || rgb == t->redT || rgb == t->redBg);

    /* Rule 1: Red means "now" or "write" only */
    if (is_red && role != UI_ROLE_NOW && role != UI_ROLE_WRITE) {
        return false;
    }
    if (role == UI_ROLE_NOW) {
        /* Allowed colors for UI_ROLE_NOW: red, redT, redBg, or text drawn on redBg (e.g. 0xFFFFFF or onInk) */
        if (is_red || rgb == 0xFFFFFF || rgb == t->onInk) {
            return true;
        }
        return false;
    }
    if (role == UI_ROLE_WRITE) {
        /* Allowed colors for UI_ROLE_WRITE: redBg background, white text */
        if (rgb == t->redBg || rgb == 0xFFFFFF) {
            return true;
        }
        return false;
    }

    /* Rule 2: No colour outside the theme tokens */
    if (role == UI_ROLE_TRACK) {
        for (int i = 0; i < 16; i++) {
            if (rgb == t->track_colors[i]) return true;
        }
    }

    if (rgb == t->paper || rgb == t->ink || rgb == t->grey ||
        rgb == t->faint || rgb == t->reach || rgb == t->split ||
        rgb == t->onInk || rgb == t->softInk || rgb == t->deepInk ||
        rgb == 0xFFFFFF) {
        return true;
    }

    return false;
}
