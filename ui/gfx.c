#include "ui/gfx.h"
#include <string.h>
#include "ui/ui_fmt.h"
#include "rt/fastmath.h"

long gfx_lroundf(float v) {
    return (long)fast_roundf(v);
}

void ui_dl_init(ui_dl_t *dl) {
    if (!dl) return;
    dl->count = 0;
}

void ui_frame_begin(ui_dl_t *dl, const ui_theme_t *t) {
    if (!dl || !t) return;
    gfx_rect(dl, 0, 0, UI_SCREEN_W, UI_SCREEN_H, t->paper, UI_ROLE_PAPER);
}

void gfx_rect(ui_dl_t *dl, int x0, int y0, int x1, int y1, uint32_t rgb, ui_role_t role) {
    if (!dl || dl->count >= UI_DL_MAX_COMMANDS) return;
    gfx_cmd_t *cmd = &dl->commands[dl->count++];
    cmd->type = GFX_CMD_RECT;
    cmd->role = role;
    cmd->rgb = rgb;
    cmd->data.rect.x0 = x0;
    cmd->data.rect.y0 = y0;
    cmd->data.rect.x1 = x1;
    cmd->data.rect.y1 = y1;
}

void gfx_line(ui_dl_t *dl, int x0, int y0, int x1, int y1, uint32_t rgb, ui_role_t role) {
    if (!dl || dl->count >= UI_DL_MAX_COMMANDS) return;
    gfx_cmd_t *cmd = &dl->commands[dl->count++];
    cmd->type = GFX_CMD_LINE;
    cmd->role = role;
    cmd->rgb = rgb;
    cmd->data.line.x0 = x0;
    cmd->data.line.y0 = y0;
    cmd->data.line.x1 = x1;
    cmd->data.line.y1 = y1;
    cmd->data.line.width_16th = 16;
}

void gfx_strip(ui_dl_t *dl, const int *xy, int n, int width_16th_px, uint32_t rgb, ui_role_t role) {
    if (!dl || dl->count >= UI_DL_MAX_COMMANDS || !xy || n <= 0) return;
    if (n > UI_MAX_POINTS) n = UI_MAX_POINTS;
    gfx_cmd_t *cmd = &dl->commands[dl->count++];
    cmd->type = GFX_CMD_STRIP;
    cmd->role = role;
    cmd->rgb = rgb;
    cmd->data.strip.count = n;
    cmd->data.strip.width_16th = width_16th_px;
    memcpy(cmd->data.strip.xy, xy, (size_t)n * 2 * sizeof(int));
}

void gfx_text(ui_dl_t *dl, int x, int y, int font, uint32_t rgb, const char *s, ui_role_t role) {
    gfx_text_track(dl, x, y, font, rgb, s, 0, role);
}

void gfx_text_track(ui_dl_t *dl, int x, int y, int font, uint32_t rgb, const char *s, int tracking_px, ui_role_t role) {
    if (!dl || dl->count >= UI_DL_MAX_COMMANDS || !s) return;
    font = ui_font_face(font);
    int tw = gfx_text_w_track(font, s, tracking_px);
    int th = (font >= 0 && font < UI_FONT_COUNT) ? ui_fonts[font].cell_h : 16;
    /* Display fonts (>= 40 px) bake negative tracking into the advance table, so the
     * last glyph's ink may overhang its advance by up to 4 px; widen the box to match. */
    int pad = (th >= 37) ? 6 : 2;
    gfx_text_box_track(dl, x, y, tw + pad, th, UI_ALIGN_LEFT, font, rgb, s, tracking_px, role);
}

void gfx_text_box(ui_dl_t *dl, int box_x, int box_y, int box_w, int box_h, ui_align_t align, int font, uint32_t rgb, const char *s, ui_role_t role) {
    gfx_text_box_track(dl, box_x, box_y, box_w, box_h, align, font, rgb, s, 0, role);
}

void gfx_text_box_track(ui_dl_t *dl, int box_x, int box_y, int box_w, int box_h, ui_align_t align, int font, uint32_t rgb, const char *s, int tracking_px, ui_role_t role) {
    if (!dl || dl->count >= UI_DL_MAX_COMMANDS || !s) return;
    font = ui_font_face(font);
#ifdef UI_FONT_COVERAGE
    /* Host-only glyph inventory (tools/font_cover.c); never in the board. */
    extern void ui_font_cover_note(int font, const char *text);
    ui_font_cover_note(font, s);
#endif
    int x = box_x;
    if (align != UI_ALIGN_LEFT) {
        int tw = gfx_text_w_track(font, s, tracking_px);

        if (align == UI_ALIGN_RIGHT) {
            x = box_x + box_w - tw;
        } else if (align == UI_ALIGN_CENTER) {
            x = box_x + (box_w - tw) / 2;
        }
    }
    int th = (font >= 0 && font < UI_FONT_COUNT) ? ui_fonts[font].cell_h : 16;
    int y = (box_h >= th) ? (box_y + (box_h - th) / 2) : box_y;

    gfx_cmd_t *cmd = &dl->commands[dl->count++];
    cmd->type = GFX_CMD_TEXT;
    cmd->role = role;
    cmd->rgb = rgb;
    cmd->data.text.x = x;
    cmd->data.text.y = y;
    cmd->data.text.font = font;
    cmd->data.text.tracking_px = tracking_px;
    cmd->data.text.box_x = box_x;
    cmd->data.text.box_y = box_y;
    cmd->data.text.box_w = box_w;
    cmd->data.text.box_h = box_h;
    strncpy(cmd->data.text.text, s, sizeof(cmd->data.text.text) - 1);
    cmd->data.text.text[sizeof(cmd->data.text.text) - 1] = '\0';
}

void gfx_text_handle(ui_dl_t *dl, int x, int y, int handle, int font_hint,
                     uint32_t rgb, const char *s, ui_role_t role)
{
    if (!dl || dl->count >= UI_DL_MAX_COMMANDS || !s) return;
    gfx_cmd_t *cmd = &dl->commands[dl->count++];

    cmd->type = GFX_CMD_TEXT_HANDLE;
    cmd->role = role;
    cmd->rgb = rgb;
    cmd->data.text_handle.x = x;
    cmd->data.text_handle.y = y;
    cmd->data.text_handle.handle = handle;
    cmd->data.text_handle.font_hint = font_hint;
    strncpy(cmd->data.text_handle.text, s,
            sizeof(cmd->data.text_handle.text) - 1);
    cmd->data.text_handle.text[sizeof(cmd->data.text_handle.text) - 1] = '\0';
}

size_t ui_dl_eve_entries(const ui_dl_t *dl) {
    if (!dl) return 0;
    /* Exact RAM_DL words as backend_hal.c/hal_ui.c expand them: the
     * hardware limit is 2048 words (8 KiB RAM_DL) and the frame budget in
     * ui/backend_hal.c is 1900 words of commands, so a page estimate must
     * be truthful.  hal_ui_begin()'s fixed overhead (clear + up to ~20
     * CMD_SETFONT2 binds) is counted as 96 words. */
    size_t entries = 96;

    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];
        switch (cmd->type) {
            case GFX_CMD_RECT:
                /* COLOR, BEGIN, 2x VERTEX2F, END */
                entries += 5;
                break;
            case GFX_CMD_LINE:
                entries += (cmd->data.line.width_16th > 16) ? 7 : 5;
                break;
            case GFX_CMD_STRIP: {
                int n = cmd->data.strip.count;

                if (n < 2) n = 2;
                entries += (size_t)n + 5;
                break;
            }
            case GFX_CMD_POLY:
                /* Drawn as its outline on the board: n lines. */
                entries += 5 * (size_t)cmd->data.poly.count;
                break;
            case GFX_CMD_TEXT: {
                const char *s = cmd->data.text.text;
                size_t len = s ? strlen(s) : 0;

                entries += 4 + (len + 4u) / 4u;
                break;
            }
            case GFX_CMD_BITMAP:
                entries += 8;
                break;
            case GFX_CMD_TEXT_HANDLE: {
                const char *s = cmd->data.text_handle.text;
                size_t len = s ? strlen(s) : 0;

                entries += 4 + (len + 4u) / 4u;
                break;
            }
            default:
                break;
        }
    }
    return entries;
}

bool ui_dl_validate_roles(const ui_dl_t *dl, const ui_theme_t *t, const char **err_out) {
    if (!dl || !t) return false;
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];
        if (!ui_theme_validate_color(t, cmd->rgb, cmd->role)) {
            if (err_out) {
                if ((cmd->rgb == t->red || cmd->rgb == t->redT || cmd->rgb == t->redBg) &&
                    cmd->role != UI_ROLE_NOW && cmd->role != UI_ROLE_WRITE) {
                    *err_out = "Red color used with non-NOW/non-WRITE role (red means NOW or WRITE only)";
                } else {
                    *err_out = "Color is not a valid theme token";
                }
            }
            return false;
        }
    }
    return true;
}

bool ui_dl_validate_glyphs(const ui_dl_t *dl, const char **err_out) {
    if (!dl) return true;
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];
        if (cmd->type != GFX_CMD_TEXT) continue;
        int font_id = cmd->data.text.font;
        if (font_id < 0 || font_id >= UI_FONT_COUNT) {
            if (err_out) *err_out = "Invalid font ID in text command";
            return false;
        }
        const ui_font_t *f = &ui_fonts[font_id];
        const char *s = cmd->data.text.text;
        while (*s) {
            const char *orig = s;
            int c = ui_font_remap_char(font_id, ui_font_decode_utf8(&s));
            if (c < 0) {
                static char err_buf[256];
                ui_snprintf(err_buf, sizeof(err_buf),
                         "Text '%s' contains unsupported character at byte offset %ld",
                         cmd->data.text.text, (long)(orig - cmd->data.text.text));
                if (err_out) *err_out = err_buf;
                return false;
            }
            if (c < f->first_char || c > f->last_char || f->widths[c] == 0) {
                static char err_buf[256];
                ui_snprintf(err_buf, sizeof(err_buf),
                         "Text '%s' glyph index %d outside font '%s' range [%d..%d] or unpopulated",
                         cmd->data.text.text, c, f->name, f->first_char, f->last_char);
                if (err_out) *err_out = err_buf;
                return false;
            }
            if (c != 32) {
                int glyph_bytes = f->stride * f->cell_h;
                const uint8_t *gdata = &f->glyphs[(c - f->first_char) * glyph_bytes];
                bool has_ink = false;
                for (int b = 0; b < glyph_bytes; b++) {
                    if (gdata[b] != 0) {
                        has_ink = true;
                        break;
                    }
                }
                if (!has_ink) {
                    static char err_buf[256];
                    ui_snprintf(err_buf, sizeof(err_buf),
                             "Text '%s' glyph index %d in font '%s' has zero lit pixels",
                             cmd->data.text.text, c, f->name);
                    if (err_out) *err_out = err_buf;
                    return false;
                }
            }
        }
    }
    return true;
}

void ui_truncate_utf8(char *s, int max_w, int font_id) {
    if (!s) return;
    while (s[0] && gfx_text_w(font_id, s) > max_w) {
        int len = strlen(s);
        while (len > 0 && ((unsigned char)s[len - 1] & 0xC0) == 0x80) {
            len--;
        }
        if (len > 0) {
            len--;
        }
        s[len] = '\0';
    }
}
