#pragma once

#include <stdint.h>
#include <stdbool.h>

/* Colour tokens.  Every screen draws with the Big Type theme
 * (ui_theme_bigtype(): white ink on black paper, one red for "now"); a draw
 * names the role of its colour so the host checks can enforce the rules. */

typedef enum {
    UI_ROLE_PAPER = 0,   /* background canvas */
    UI_ROLE_INK,         /* primary text, rules, borders, active elements */
    UI_ROLE_GREY,        /* secondary text, units, inactive elements */
    UI_ROLE_FAINT,       /* gridlines, cell borders, subtle dividers */
    UI_ROLE_REACH,       /* modulation range, spread hatched bands */
    UI_ROLE_SPLIT,       /* F-band cell dividers, touched track background */
    UI_ROLE_ON_INK,      /* text/indicators rendered on top of ink */
    UI_ROLE_TRACK,       /* optional track color strip */
    UI_ROLE_NOW,         /* strictly for: playhead, live value, recording, selected F-key */
    UI_ROLE_WRITE,       /* writing modes: learn banner (redBg background, white text) */
    UI_ROLE_COUNT
} ui_role_t;

#define UI_CONTENT_X 32
#define UI_CONTENT_W (320 - UI_CONTENT_X)

typedef struct {
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
    uint8_t mux_ch;
    bool is_left;
} ui_key_pos_t;

typedef struct {
    bool inverted;
    bool track_strip;     /* default: false; 3 px track color strip in header */
    uint32_t paper;
    uint32_t ink;
    uint32_t grey;
    uint32_t faint;
    uint32_t red;         /* now only */
    uint32_t redT;        /* now text / muted live */
    uint32_t redBg;       /* now background / badge / active F */
    uint32_t reach;
    uint32_t split;
    uint32_t onInk;
    uint32_t softInk;  /* softened ink (72% on dark) for hairline dials */
    uint32_t deepInk;  /* ink dimmed toward paper: dial track arcs */
    uint32_t track_colors[16];
    ui_key_pos_t keys[5]; /* physical order: left-top(0), left-mid(3), bot-L(7), bot-M(8), bot-R(9) */
} ui_theme_t;

const ui_theme_t *ui_theme_bigtype(void);

/* Rule validator: asserts color belongs to theme and red is only used with UI_ROLE_NOW. */
bool ui_theme_validate_color(const ui_theme_t *t, uint32_t rgb, ui_role_t role);
