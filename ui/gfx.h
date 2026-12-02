#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "ui/theme.h"
#include "ui/fonts.h"

#define UI_SCREEN_W 320
#define UI_SCREEN_H 240
#define UI_DL_MAX_COMMANDS 1024
#define UI_MAX_POINTS 72

typedef enum {
    GFX_CMD_NONE = 0,
    GFX_CMD_RECT,
    GFX_CMD_LINE,
    GFX_CMD_STRIP,
    GFX_CMD_POLY,
    GFX_CMD_TEXT,
    GFX_CMD_BITMAP,
    GFX_CMD_TEXT_HANDLE
} gfx_cmd_type_t;

typedef enum {
    UI_ALIGN_LEFT = 0,
    UI_ALIGN_RIGHT,
    UI_ALIGN_CENTER
} ui_align_t;

typedef struct {
    gfx_cmd_type_t type;
    ui_role_t role;
    uint32_t rgb;
    union {
        struct {
            int x0, y0, x1, y1;
        } rect;
        struct {
            int x0, y0, x1, y1;
            int width_16th;
        } line;
        struct {
            int count;
            int width_16th;  /* width in 1/16th of a pixel */
            int xy[UI_MAX_POINTS * 2];
        } strip;
        struct {
            int count;
            bool hatch;      /* 45-degree hatch fill for spread band */
            int xy[UI_MAX_POINTS * 2];
        } poly;
        struct {
            int x, y;
            int font;
            int tracking_px;
            int box_x, box_y, box_w, box_h;
            char text[64];
        } text;
        struct {
            int x, y;
            uint32_t src;
            int w, h, fmt;
        } bitmap;
        struct {
            int x, y;
            int handle;
            int font_hint;
            char text[64];
        } text_handle;
    } data;
} gfx_cmd_t;

typedef struct ui_dl_s {
    gfx_cmd_t commands[UI_DL_MAX_COMMANDS];
    int count;
} ui_dl_t;

void ui_dl_init(ui_dl_t *dl);
void ui_frame_begin(ui_dl_t *dl, const ui_theme_t *t);
/* Nearest integer for cold UI geometry (same result as fast_lroundf).  One
 * out-of-line copy in gfx.c: at -Os the inline version lands as a local
 * symbol in every UI module that rounds a coordinate, which is a dozen
 * identical copies of the same 170 bytes. */
long gfx_lroundf(float v);

void gfx_rect(ui_dl_t *dl, int x0, int y0, int x1, int y1, uint32_t rgb, ui_role_t role);
void gfx_line(ui_dl_t *dl, int x0, int y0, int x1, int y1, uint32_t rgb, ui_role_t role);
void gfx_strip(ui_dl_t *dl, const int *xy, int n, int width_16th_px, uint32_t rgb, ui_role_t role);
void gfx_text(ui_dl_t *dl, int x, int y, int font, uint32_t rgb, const char *s, ui_role_t role);
void gfx_text_track(ui_dl_t *dl, int x, int y, int font, uint32_t rgb, const char *s, int tracking_px, ui_role_t role);
void gfx_text_box(ui_dl_t *dl, int box_x, int box_y, int box_w, int box_h, ui_align_t align, int font, uint32_t rgb, const char *s, ui_role_t role);
void gfx_text_box_track(ui_dl_t *dl, int box_x, int box_y, int box_w, int box_h, ui_align_t align, int font, uint32_t rgb, const char *s, int tracking_px, ui_role_t role);
/* Text with an explicit EVE font handle; font_hint is the matching ui_fonts[]
 * id (or -1 for a ROM handle, which the host renderer cannot draw). */
void gfx_text_handle(ui_dl_t *dl, int x, int y, int handle, int font_hint,
                     uint32_t rgb, const char *s, ui_role_t role);

/* Estimate EVE RAM_DL entry count (hardware limit 2048; page budget <= 1900) */
size_t ui_dl_eve_entries(const ui_dl_t *dl);

/* Validate display list commands: check theme colors and red usage */
bool ui_dl_validate_roles(const ui_dl_t *dl, const ui_theme_t *t, const char **err_out);

/* Validate font glyph coverage: every character must exist in font without fallback */
bool ui_dl_validate_glyphs(const ui_dl_t *dl, const char **err_out);

/* Safely truncate UTF-8 string codepoint by codepoint until it fits max_w */
void ui_truncate_utf8(char *s, int max_w, int font_id);
