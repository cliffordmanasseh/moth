#include "ui/backend_soft.h"
#include "ui/ui_fmt.h"
#include "rt/fastmath.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <assert.h>

static inline void put_pixel(uint8_t fb[UI_FB_H][UI_FB_W][3], int x, int y, uint8_t r, uint8_t g, uint8_t b) {
    if (x >= 0 && x < UI_FB_W && y >= 0 && y < UI_FB_H) {
        fb[y][x][0] = r;
        fb[y][x][1] = g;
        fb[y][x][2] = b;
    }
}

static inline void blend_pixel(uint8_t fb[UI_FB_H][UI_FB_W][3], int x, int y, uint8_t r, uint8_t g, uint8_t b, int alpha15) {
    if (alpha15 <= 0) return;
    if (alpha15 >= 15) {
        put_pixel(fb, x, y, r, g, b);
        return;
    }
    if (x >= 0 && x < UI_FB_W && y >= 0 && y < UI_FB_H) {
        int inv = 15 - alpha15;
        fb[y][x][0] = (uint8_t)((inv * fb[y][x][0] + alpha15 * r + 7) / 15);
        fb[y][x][1] = (uint8_t)((inv * fb[y][x][1] + alpha15 * g + 7) / 15);
        fb[y][x][2] = (uint8_t)((inv * fb[y][x][2] + alpha15 * b + 7) / 15);
    }
}

static void draw_rect(uint8_t fb[UI_FB_H][UI_FB_W][3], int x0, int y0, int x1, int y1, uint32_t rgb) {
    int min_x = x0 < x1 ? x0 : x1;
    int max_x = x0 < x1 ? x1 : x0;
    int min_y = y0 < y1 ? y0 : y1;
    int max_y = y0 < y1 ? y1 : y0;

    if (min_x < 0) min_x = 0;
    if (max_x > UI_FB_W) max_x = UI_FB_W;
    if (min_y < 0) min_y = 0;
    if (max_y > UI_FB_H) max_y = UI_FB_H;

    uint8_t r = (rgb >> 16) & 0xFF;
    uint8_t g = (rgb >> 8) & 0xFF;
    uint8_t b = rgb & 0xFF;

    for (int y = min_y; y < max_y; y++) {
        for (int x = min_x; x < max_x; x++) {
            fb[y][x][0] = r;
            fb[y][x][1] = g;
            fb[y][x][2] = b;
        }
    }
}

static void draw_line(uint8_t fb[UI_FB_H][UI_FB_W][3], int x0, int y0, int x1, int y1, uint32_t rgb) {
    uint8_t r = (rgb >> 16) & 0xFF;
    uint8_t g = (rgb >> 8) & 0xFF;
    uint8_t b = rgb & 0xFF;

    int dx = abs(x1 - x0);
    int dy = -abs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;

    int x = x0;
    int y = y0;

    while (1) {
        put_pixel(fb, x, y, r, g, b);
        if (x == x1 && y == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y += sy;
        }
    }
}

static void draw_disc(uint8_t fb[UI_FB_H][UI_FB_W][3], float cx, float cy, float radius, uint32_t rgb) {
    uint8_t r = (rgb >> 16) & 0xFF;
    uint8_t g = (rgb >> 8) & 0xFF;
    uint8_t b = rgb & 0xFF;

    int min_x = (int)fast_floorf(cx - radius);
    int max_x = (int)fast_ceilf(cx + radius);
    int min_y = (int)fast_floorf(cy - radius);
    int max_y = (int)fast_ceilf(cy + radius);

    if (min_x < 0) min_x = 0;
    if (max_x >= UI_FB_W) max_x = UI_FB_W - 1;
    if (min_y < 0) min_y = 0;
    if (max_y >= UI_FB_H) max_y = UI_FB_H - 1;

    float r2 = radius * radius;
    for (int y = min_y; y <= max_y; y++) {
        float dy = (float)y + 0.5f - cy;
        for (int x = min_x; x <= max_x; x++) {
            float dx = (float)x + 0.5f - cx;
            if (dx * dx + dy * dy <= r2) {
                fb[y][x][0] = r;
                fb[y][x][1] = g;
                fb[y][x][2] = b;
            }
        }
    }
}

static void draw_segment_thick(uint8_t fb[UI_FB_H][UI_FB_W][3], float x0, float y0, float x1, float y1, float radius, uint32_t rgb) {
    uint8_t r = (rgb >> 16) & 0xFF;
    uint8_t g = (rgb >> 8) & 0xFF;
    uint8_t b = rgb & 0xFF;

    float vx = x1 - x0;
    float vy = y1 - y0;
    float len = fast_sqrtf(vx * vx + vy * vy);
    if (len < 0.001f) {
        draw_disc(fb, x0, y0, radius, rgb);
        return;
    }

    draw_disc(fb, x0, y0, radius, rgb);
    draw_disc(fb, x1, y1, radius, rgb);

    float nx = -vy / len * radius;
    float ny = vx / len * radius;

    float p[4][2] = {
        { x0 + nx, y0 + ny },
        { x1 + nx, y1 + ny },
        { x1 - nx, y1 - ny },
        { x0 - nx, y0 - ny }
    };

    int min_y = (int)fast_floorf(fminf(fminf(p[0][1], p[1][1]), fminf(p[2][1], p[3][1])));
    int max_y = (int)fast_ceilf(fmaxf(fmaxf(p[0][1], p[1][1]), fmaxf(p[2][1], p[3][1])));

    if (min_y < 0) min_y = 0;
    if (max_y >= UI_FB_H) max_y = UI_FB_H - 1;

    for (int y = min_y; y <= max_y; y++) {
        float cy = (float)y + 0.5f;
        float x_left = 1e6f, x_right = -1e6f;
        int hit_count = 0;

        for (int i = 0; i < 4; i++) {
            int j = (i + 1) % 4;
            float y_a = p[i][1];
            float y_b = p[j][1];
            if ((y_a <= cy && y_b > cy) || (y_b <= cy && y_a > cy)) {
                float t = (cy - y_a) / (y_b - y_a);
                float cur_x = p[i][0] + t * (p[j][0] - p[i][0]);
                if (cur_x < x_left) x_left = cur_x;
                if (cur_x > x_right) x_right = cur_x;
                hit_count++;
            }
        }

        if (hit_count >= 2) {
            int sx0 = (int)fast_floorf(x_left);
            int sx1 = (int)fast_ceilf(x_right);
            if (sx0 < 0) sx0 = 0;
            if (sx1 >= UI_FB_W) sx1 = UI_FB_W - 1;
            for (int x = sx0; x <= sx1; x++) {
                fb[y][x][0] = r;
                fb[y][x][1] = g;
                fb[y][x][2] = b;
            }
        }
    }
}

static void draw_strip(uint8_t fb[UI_FB_H][UI_FB_W][3], const int *xy, int n, int width_16th, uint32_t rgb) {
    if (n < 2 || !xy) return;
    float w = (float)width_16th / 16.0f;
    if (w < 1.0f) w = 1.0f;
    float radius = w * 0.5f;

    for (int i = 0; i < n - 1; i++) {
        float x0 = (float)xy[i * 2];
        float y0 = (float)xy[i * 2 + 1];
        float x1 = (float)xy[(i + 1) * 2];
        float y1 = (float)xy[(i + 1) * 2 + 1];
        draw_segment_thick(fb, x0, y0, x1, y1, radius, rgb);
    }
}

static void draw_poly(uint8_t fb[UI_FB_H][UI_FB_W][3], const int *xy, int n, bool hatch, uint32_t rgb) {
    if (n < 3 || !xy) return;

    uint8_t r = (rgb >> 16) & 0xFF;
    uint8_t g = (rgb >> 8) & 0xFF;
    uint8_t b = rgb & 0xFF;

    int min_y = xy[1], max_y = xy[1];
    for (int i = 1; i < n; i++) {
        if (xy[i * 2 + 1] < min_y) min_y = xy[i * 2 + 1];
        if (xy[i * 2 + 1] > max_y) max_y = xy[i * 2 + 1];
    }

    if (min_y < 0) min_y = 0;
    if (max_y >= UI_FB_H) max_y = UI_FB_H - 1;

    for (int y = min_y; y <= max_y; y++) {
        float cy = (float)y + 0.5f;
        float x_left = 1e6f, x_right = -1e6f;
        int hit_count = 0;

        for (int i = 0; i < n; i++) {
            int j = (i + 1) % n;
            float y_a = (float)xy[i * 2 + 1];
            float y_b = (float)xy[j * 2 + 1];
            if ((y_a <= cy && y_b > cy) || (y_b <= cy && y_a > cy)) {
                float t = (cy - y_a) / (y_b - y_a);
                float cur_x = (float)xy[i * 2] + t * (float)(xy[j * 2] - xy[i * 2]);
                if (cur_x < x_left) x_left = cur_x;
                if (cur_x > x_right) x_right = cur_x;
                hit_count++;
            }
        }

        if (hit_count >= 2) {
            int sx0 = (int)fast_ceilf(x_left);
            int sx1 = (int)fast_floorf(x_right);
            if (sx0 < 0) sx0 = 0;
            if (sx1 >= UI_FB_W) sx1 = UI_FB_W - 1;
            for (int x = sx0; x <= sx1; x++) {
                if (hatch) {
                    /* 45-degree hatch lines: width 1, pitch 4 */
                    if ((x + y) % 4 == 0) {
                        fb[y][x][0] = r;
                        fb[y][x][1] = g;
                        fb[y][x][2] = b;
                    }
                } else {
                    fb[y][x][0] = r;
                    fb[y][x][1] = g;
                    fb[y][x][2] = b;
                }
            }
        }
    }
}

/* Draw a NUL-terminated string of single-byte character codes with one font.
 * Unlike draw_text(), there is no UTF-8 remap: it serves explicit EVE
 * handles, where the handle decides the font. */
static void draw_text_cells(uint8_t fb[UI_FB_H][UI_FB_W][3], int x, int y,
                            const ui_font_t *f, const char *s,
                            int tracking_px, uint32_t rgb) {
    if (!f || !s) return;
    (void)tracking_px;

    uint8_t r = (rgb >> 16) & 0xFF;
    uint8_t g = (rgb >> 8) & 0xFF;
    uint8_t b = rgb & 0xFF;

    int cur_x = x;
    int glyph_bytes = f->stride * f->cell_h;

    for (int idx = 0; s[idx]; idx++) {
        int c = (unsigned char)s[idx];
        if (c > 127) continue;

        if (c >= f->first_char && c <= f->last_char) {
            int glyph_idx = c - f->first_char;
            const uint8_t *gdata = &f->glyphs[glyph_idx * glyph_bytes];

            for (int gy = 0; gy < f->cell_h; gy++) {
                int py = y + gy;
                if (py < 0 || py >= UI_FB_H) continue;

                for (int gx = 0; gx < f->cell_w; gx += 2) {
                    int byte_idx = gy * f->stride + (gx >> 1);
                    uint8_t byte = gdata[byte_idx];
                    int hi = (byte >> 4) & 0x0F;
                    int lo = byte & 0x0F;

                    if (hi > 0) blend_pixel(fb, cur_x + gx, py, r, g, b, hi);
                    if (lo > 0 && gx + 1 < f->cell_w) blend_pixel(fb, cur_x + gx + 1, py, r, g, b, lo);
                }
            }
        }
        cur_x += f->widths[c];
    }
}

static void draw_text(uint8_t fb[UI_FB_H][UI_FB_W][3], int x, int y, int font_id, const char *s, int tracking_px, uint32_t rgb) {
    if (font_id < 0 || font_id >= UI_FONT_COUNT || !s) return;
    (void)tracking_px;

    char enc[96];
    ui_font_encode(font_id, s, enc, (int)sizeof enc);
    draw_text_cells(fb, x, y, &ui_fonts[font_id], enc, 0, rgb);
}

/* Explicit handle text.  font_hint is 0..UI_FONT_COUNT-1 for a text font,
 * or -1 for a ROM handle the host cannot draw.  The board ignores the hint
 * and passes the handle to CMD_TEXT. */
static void draw_text_handle(uint8_t fb[UI_FB_H][UI_FB_W][3], int x, int y,
                             int font_hint, const char *s, uint32_t rgb) {
    const ui_font_t *f = NULL;

    if (font_hint >= 0 && font_hint < UI_FONT_COUNT)
        f = &ui_fonts[font_hint];

    if (f) draw_text_cells(fb, x, y, f, s, 0, rgb);
}

static bool get_text_ink_bbox(const gfx_cmd_t *cmd, int *x0, int *y0, int *x1, int *y1) {
    if (!cmd || cmd->type != GFX_CMD_TEXT) return false;
    int font_id = cmd->data.text.font;
    if (font_id < 0 || font_id >= UI_FONT_COUNT) return false;
    const ui_font_t *f = &ui_fonts[font_id];
    const char *s = cmd->data.text.text;
    int cur_x = cmd->data.text.x;
    int y = cmd->data.text.y;

    int min_x = 10000, max_x = -10000, min_y = 10000, max_y = -10000;
    int glyph_bytes = f->stride * f->cell_h;
    bool has_ink = false;

    char enc[96];
    ui_font_encode(cmd->data.text.font, s, enc, (int)sizeof enc);
    for (int idx = 0; enc[idx]; idx++) {
        int c = (unsigned char)enc[idx];
        if (c > 127) continue;

        if (c >= f->first_char && c <= f->last_char) {
            int glyph_idx = c - f->first_char;
            const uint8_t *gdata = &f->glyphs[glyph_idx * glyph_bytes];

            for (int gy = 0; gy < f->cell_h; gy++) {
                int py = y + gy;
                for (int gx = 0; gx < f->cell_w; gx += 2) {
                    int byte_idx = gy * f->stride + (gx >> 1);
                    uint8_t byte = gdata[byte_idx];
                    int hi = (byte >> 4) & 0x0F;
                    int lo = byte & 0x0F;
                    if (hi > 0) {
                        int px = cur_x + gx;
                        if (px < min_x) min_x = px;
                        if (px > max_x) max_x = px;
                        if (py < min_y) min_y = py;
                        if (py > max_y) max_y = py;
                        has_ink = true;
                    }
                    if (lo > 0 && gx + 1 < f->cell_w) {
                        int px = cur_x + gx + 1;
                        if (px < min_x) min_x = px;
                        if (px > max_x) max_x = px;
                        if (py < min_y) min_y = py;
                        if (py > max_y) max_y = py;
                        has_ink = true;
                    }
                }
            }
        }
        cur_x += f->widths[c];
    }

    if (!has_ink) return false;
    *x0 = min_x;
    *y0 = min_y;
    *x1 = max_x + 1;
    *y1 = max_y + 1;
    return true;
}

bool ui_backend_soft_validate_bt_gaps(const ui_dl_t *dl, const char **err_out) {
    if (!dl) return true;
    static char err_buf[256];
    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type != GFX_CMD_TEXT) continue;
        int ax0, ay0, ax1, ay1;
        if (!get_text_ink_bbox(&dl->commands[i], &ax0, &ay0, &ax1, &ay1)) continue;
        for (int j = i + 1; j < dl->count; j++) {
            if (dl->commands[j].type != GFX_CMD_TEXT) continue;
            int bx0, by0, bx1, by1;
            if (!get_text_ink_bbox(&dl->commands[j], &bx0, &by0, &bx1, &by1)) continue;
            if (ax0 < bx1 + 3 && bx0 < ax1 + 3 && ay0 < by1 && by0 < ay1) {
                ui_snprintf(err_buf, sizeof(err_buf),
                         "Text '%s' [%d..%d,%d..%d] is < 3 px from text '%s' [%d..%d,%d..%d]",
                         dl->commands[i].data.text.text, ax0, ax1, ay0, ay1,
                         dl->commands[j].data.text.text, bx0, bx1, by0, by1);
                if (err_out) *err_out = err_buf;
                return false;
            }
        }
        for (int j = 0; j < dl->count; j++) {
            if (dl->commands[j].type != GFX_CMD_STRIP) continue;
            const gfx_cmd_t *c = &dl->commands[j];
            int sx0 = 100000, sy0 = 100000, sx1 = -100000, sy1 = -100000;
            for (int k = 0; k < c->data.strip.count; k++) {
                int x = c->data.strip.xy[k * 2], y = c->data.strip.xy[k * 2 + 1];
                if (x < sx0) sx0 = x;
                if (x > sx1) sx1 = x;
                if (y < sy0) sy0 = y;
                if (y > sy1) sy1 = y;
            }
            if (sx1 - sx0 <= 12 || sy1 - sy0 <= 12) continue;
            if (ax0 < sx1 && sx0 < ax1 && ay0 < sy1 && sy0 < ay1) {
                ui_snprintf(err_buf, sizeof(err_buf),
                         "Text '%s' [%d..%d,%d..%d] overlaps graph/waveform [%d..%d,%d..%d]",
                         c == NULL ? "" : dl->commands[i].data.text.text, ax0, ax1, ay0, ay1,
                         sx0, sx1, sy0, sy1);
                if (err_out) *err_out = err_buf;
                return false;
            }
        }
    }
    return true;
}

bool ui_backend_soft_validate_widget_rects(const ui_dl_t *dl, const char **err_out) {
    if (!dl) return true;
    static char err_buf[256];

    /* Item bbox: RECT by coordinates, TEXT by ink bbox, normalised. */
    int idx[UI_DL_MAX_COMMANDS], n = 0;
    int bx0[UI_DL_MAX_COMMANDS], by0[UI_DL_MAX_COMMANDS],
        bx1[UI_DL_MAX_COMMANDS], by1[UI_DL_MAX_COMMANDS];
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *c = &dl->commands[i];
        int x0, y0, x1, y1;
        if (c->type == GFX_CMD_RECT) {
            x0 = c->data.rect.x0 < c->data.rect.x1 ? c->data.rect.x0 : c->data.rect.x1;
            x1 = c->data.rect.x0 < c->data.rect.x1 ? c->data.rect.x1 : c->data.rect.x0;
            y0 = c->data.rect.y0 < c->data.rect.y1 ? c->data.rect.y0 : c->data.rect.y1;
            y1 = c->data.rect.y0 < c->data.rect.y1 ? c->data.rect.y1 : c->data.rect.y0;
        } else if (c->type == GFX_CMD_TEXT) {
            if (!get_text_ink_bbox(c, &x0, &y0, &x1, &y1)) continue;
        } else {
            continue;
        }
        idx[n] = i;
        bx0[n] = x0; by0[n] = y0; bx1[n] = x1; by1[n] = y1;
        n++;
    }

    for (int a = 0; a < n; a++) {
        for (int b = a + 1; b < n; b++) {
            const gfx_cmd_t *ca = &dl->commands[idx[a]];
            const gfx_cmd_t *cb = &dl->commands[idx[b]];
            bool a_text = ca->type == GFX_CMD_TEXT;
            bool b_text = cb->type == GFX_CMD_TEXT;

            if (!(bx0[a] < bx1[b] && bx0[b] < bx1[a] &&
                  by0[a] < by1[b] && by0[b] < by1[a]))
                continue; /* disjoint */

            /* Backdrop exception: a rect drawn before a text may carry it
             * (badge / inverted cell) when the rect contains the text ink. */
            if (!a_text && b_text && idx[a] < idx[b] &&
                bx0[a] <= bx0[b] + 1 && bx1[b] <= bx1[a] + 1 &&
                by0[a] <= by0[b] + 1 && by1[b] <= by1[a] + 1)
                continue;
            if (!b_text && a_text && idx[b] < idx[a] &&
                bx0[b] <= bx0[a] + 1 && bx1[a] <= bx1[b] + 1 &&
                by0[b] <= by0[a] + 1 && by1[a] <= by1[b] + 1)
                continue;
            /* Eraser exception: a rect drawn after a text may cover it
             * completely (the 1 s toast wipes the bottom third of a
             * finished page before drawing its own texts). */
            if (!a_text && b_text && idx[a] > idx[b] &&
                bx0[a] <= bx0[b] && bx1[b] <= bx1[a] &&
                by0[a] <= by0[b] && by1[b] <= by1[a])
                continue;
            if (!b_text && a_text && idx[b] > idx[a] &&
                bx0[b] <= bx0[a] && bx1[a] <= bx1[b] &&
                by0[b] <= by0[a] && by1[a] <= by1[b])
                continue;
            /* Two rects may nest (paper backdrop, cell in a panel). */
            if (!a_text && !b_text) {
                bool a_in_b = bx0[b] <= bx0[a] && bx1[a] <= bx1[b] &&
                              by0[b] <= by0[a] && by1[a] <= by1[b];
                bool b_in_a = bx0[a] <= bx0[b] && bx1[b] <= bx1[a] &&
                              by0[a] <= by0[b] && by1[b] <= by1[a];
                if (a_in_b || b_in_a) continue;
                /* Tile-corner exception: the shared dial board erases its
                 * 3 px rounded corners with 2x2 paper rects, which overlap
                 * the tile edge by one pixel by design. */
                if ((bx1[a] - bx0[a]) <= 2 && (by1[a] - by0[a]) <= 2)
                    continue;
                if ((bx1[b] - bx0[b]) <= 2 && (by1[b] - by0[b]) <= 2)
                    continue;
                /* Banner exception (the 1 s toast): a full-width, tall
                 * rect drawn after the page wipes whatever crosses its
                 * edge before drawing its own content. */
                if ((bx1[a] - bx0[a]) >= 296 && (by1[a] - by0[a]) >= 60 &&
                    idx[a] > idx[b])
                    continue;
                if ((bx1[b] - bx0[b]) >= 296 && (by1[b] - by0[b]) >= 60 &&
                    idx[b] > idx[a])
                    continue;
                /* Fader/progress exception: a small thumb marker drawn
                 * after the thin rule (height <= 4) it straddles.  The
                 * bt_fader thumb crosses both the track and the fill
                 * rects by design. */
                bool a_rule = (by1[a] - by0[a]) <= 4;
                bool b_rule = (by1[b] - by0[b]) <= 4;
                bool a_thumb = !a_rule && (bx1[a] - bx0[a]) <= 8 &&
                               (by1[a] - by0[a]) <= 16;
                bool b_thumb = !b_rule && (bx1[b] - bx0[b]) <= 8 &&
                               (by1[b] - by0[b]) <= 16;
                if (a_rule && b_thumb && idx[b] > idx[a] &&
                    by0[a] >= by0[b] && by1[a] <= by1[b])
                    continue;
                if (b_rule && a_thumb && idx[a] > idx[b] &&
                    by0[b] >= by0[a] && by1[b] <= by1[a])
                    continue;
            }

            /* Banner separation: a full-width opaque banner drawn after
             * the rect and at/before the text hides the rect from it
             * (the toast draws its texts over the wiped area). */
            {
                int i_text = a_text ? idx[a] : idx[b];
                int i_rect = a_text ? idx[b] : idx[a];
                int tx0 = a_text ? bx0[a] : bx0[b];
                int ty0 = a_text ? by0[a] : by0[b];
                int tx1 = a_text ? bx1[a] : bx1[b];
                int ty1 = a_text ? by1[a] : by1[b];
                bool separated = false;

                for (int k = i_rect + 1; k <= i_text; k++) {
                    const gfx_cmd_t *m = &dl->commands[k];
                    int mx0, my0, mx1, my1;

                    if (m->type != GFX_CMD_RECT) continue;
                    mx0 = m->data.rect.x0 < m->data.rect.x1
                              ? m->data.rect.x0 : m->data.rect.x1;
                    mx1 = m->data.rect.x0 < m->data.rect.x1
                              ? m->data.rect.x1 : m->data.rect.x0;
                    my0 = m->data.rect.y0 < m->data.rect.y1
                              ? m->data.rect.y0 : m->data.rect.y1;
                    my1 = m->data.rect.y0 < m->data.rect.y1
                              ? m->data.rect.y1 : m->data.rect.y0;
                    if ((mx1 - mx0) >= 296 && (my1 - my0) >= 60 &&
                        mx0 <= tx0 && tx1 <= mx1 && my0 <= ty0 && ty1 <= my1) {
                        separated = true;
                        break;
                    }
                }
                if (separated) continue;
            }

            ui_snprintf(err_buf, sizeof(err_buf),
                     "%s '%s' [%d..%d, %d..%d] intersects %s '%s' [%d..%d, %d..%d]",
                     a_text ? "text" : "rect",
                     a_text ? ca->data.text.text : "",
                     bx0[a], bx1[a], by0[a], by1[a],
                     b_text ? "text" : "rect",
                     b_text ? cb->data.text.text : "",
                     bx0[b], bx1[b], by0[b], by1[b]);
            if (err_out) *err_out = err_buf;
            return false;
        }
    }
    return true;
}

/* FLASH B text-fit rule: on-panel, inside the layout box, no two text inks
 * overlap, and dial text stays inside its 59 px knob tile.  Bounding boxes
 * are computed once per text; the pair test then runs on the cached boxes
 * (the sweep draws thousands of display lists). */
bool ui_backend_soft_validate_text_fit(const ui_dl_t *dl, const char **err_out) {
    static char err_buf[256];
    int bx0[UI_DL_MAX_COMMANDS], by0[UI_DL_MAX_COMMANDS];
    int bx1[UI_DL_MAX_COMMANDS], by1[UI_DL_MAX_COMMANDS];
    int idx[UI_DL_MAX_COMMANDS];
    int n = 0;

    if (!dl) return true;

    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *c = &dl->commands[i];
        int ix0, iy0, ix1, iy1;
        int box_x, box_y, box_x1, box_y1;

        if (c->type != GFX_CMD_TEXT) continue;
        if (!get_text_ink_bbox(c, &ix0, &iy0, &ix1, &iy1)) continue;

        if (ix0 < 0 || iy0 < 0 || ix1 > UI_FB_W || iy1 > UI_FB_H) {
            ui_snprintf(err_buf, sizeof(err_buf),
                        "Text '%s' [%d..%d,%d..%d] leaves the %dx%d panel",
                        c->data.text.text, ix0, ix1, iy0, iy1,
                        UI_FB_W, UI_FB_H);
            if (err_out) *err_out = err_buf;
            return false;
        }
        box_x = c->data.text.box_x;
        box_y = c->data.text.box_y;
        box_x1 = box_x + c->data.text.box_w;
        box_y1 = box_y + c->data.text.box_h;
        if (ix0 < box_x - 1 || ix1 > box_x1 + 1 ||
            iy0 < box_y - 1 || iy1 > box_y1 + 1) {
            ui_snprintf(err_buf, sizeof(err_buf),
                        "Text '%s' ink [%d..%d,%d..%d] overflows box "
                        "[%d..%d,%d..%d]",
                        c->data.text.text, ix0, ix1, iy0, iy1,
                        box_x, box_x1, box_y, box_y1);
            if (err_out) *err_out = err_buf;
            return false;
        }
        /* Dial tile: ui_mode_knob_cell_ draws a 59 px wide, >= 45 px tall
         * tile and a 53x10 label/value box 3 px inside it. */
        if (c->data.text.box_w == 53 && c->data.text.box_h == 10) {
            for (int k = 0; k < dl->count; k++) {
                const gfx_cmd_t *r = &dl->commands[k];
                int rx0, rx1, ry0, ry1;

                if (r->type != GFX_CMD_RECT) continue;
                rx0 = r->data.rect.x0 < r->data.rect.x1
                          ? r->data.rect.x0 : r->data.rect.x1;
                rx1 = r->data.rect.x0 < r->data.rect.x1
                          ? r->data.rect.x1 : r->data.rect.x0;
                ry0 = r->data.rect.y0 < r->data.rect.y1
                          ? r->data.rect.y0 : r->data.rect.y1;
                ry1 = r->data.rect.y0 < r->data.rect.y1
                          ? r->data.rect.y1 : r->data.rect.y0;
                if (rx1 - rx0 != 59 || ry1 - ry0 < 45) continue;
                if (box_x < rx0 || box_x1 > rx1 ||
                    box_y < ry0 || box_y1 > ry1)
                    continue;
                if (ix0 < rx0 || ix1 > rx1 || iy0 < ry0 || iy1 > ry1) {
                    ui_snprintf(err_buf, sizeof(err_buf),
                                "Dial text '%s' [%d..%d,%d..%d] leaves its "
                                "59 px tile [%d..%d,%d..%d]",
                                c->data.text.text, ix0, ix1, iy0, iy1,
                                rx0, rx1, ry0, ry1);
                    if (err_out) *err_out = err_buf;
                    return false;
                }
                break;
            }
        }
        if (n < UI_DL_MAX_COMMANDS) {
            idx[n] = i;
            bx0[n] = ix0; by0[n] = iy0;
            bx1[n] = ix1; by1[n] = iy1;
            n++;
        }
    }
    for (int a = 0; a < n; a++) {
        for (int b = a + 1; b < n; b++) {
            if (bx0[a] < bx1[b] && bx0[b] < bx1[a] &&
                by0[a] < by1[b] && by0[b] < by1[a]) {
                /* Opaque badge / panel drawn between the two texts hides the
                 * earlier one where they intersect (e.g. the BUSY badge over
                 * a right-aligned context line). */
                int covered = 0;

                for (int k = idx[a] + 1; k < idx[b] && !covered; k++) {
                    const gfx_cmd_t *r = &dl->commands[k];
                    int rx0, rx1, ry0, ry1;

                    if (r->type != GFX_CMD_RECT) continue;
                    rx0 = r->data.rect.x0 < r->data.rect.x1
                              ? r->data.rect.x0 : r->data.rect.x1;
                    rx1 = r->data.rect.x0 < r->data.rect.x1
                              ? r->data.rect.x1 : r->data.rect.x0;
                    ry0 = r->data.rect.y0 < r->data.rect.y1
                              ? r->data.rect.y0 : r->data.rect.y1;
                    ry1 = r->data.rect.y0 < r->data.rect.y1
                              ? r->data.rect.y1 : r->data.rect.y0;
                    if (rx0 <= bx0[b] && bx1[b] <= rx1 &&
                        ry0 <= by0[b] && by1[b] <= ry1)
                        covered = 1;
                }
                if (covered) continue;
                ui_snprintf(err_buf, sizeof(err_buf),
                            "Text '%s' [%d..%d,%d..%d] overlaps text '%s' "
                            "[%d..%d,%d..%d]",
                            dl->commands[idx[a]].data.text.text,
                            bx0[a], bx1[a], by0[a], by1[a],
                            dl->commands[idx[b]].data.text.text,
                            bx0[b], bx1[b], by0[b], by1[b]);
                if (err_out) *err_out = err_buf;
                return false;
            }
        }
    }
    return true;
}

bool ui_backend_soft_validate_guard(const ui_dl_t *dl, const char **err_out) {    if (!dl) return true;

    /* 1. Text ink bounding box stays inside its box */
    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type != GFX_CMD_TEXT) continue;
        int ix0, iy0, ix1, iy1;
        if (!get_text_ink_bbox(&dl->commands[i], &ix0, &iy0, &ix1, &iy1)) continue;

        int bx0 = dl->commands[i].data.text.box_x;
        int by0 = dl->commands[i].data.text.box_y;
        int bx1 = bx0 + dl->commands[i].data.text.box_w;
        int by1 = by0 + dl->commands[i].data.text.box_h;

        if (ix0 < bx0 - 1 || ix1 > bx1 + 1 || iy0 < by0 - 1 || iy1 > by1 + 1) {
            static char err_buf[256];
            ui_snprintf(err_buf, sizeof(err_buf),
                     "Text '%s' ink [%d..%d, %d..%d] overflows box [%d..%d, %d..%d]",
                     dl->commands[i].data.text.text, ix0, ix1, iy0, iy1, bx0, bx1, by0, by1);
            if (err_out) *err_out = err_buf;
            return false;
        }
    }

    /* 2. No two text boxes in the same widget row overlap */
    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type != GFX_CMD_TEXT) continue;
        int ix0_i, iy0_i, ix1_i, iy1_i;
        if (!get_text_ink_bbox(&dl->commands[i], &ix0_i, &iy0_i, &ix1_i, &iy1_i)) continue;

        for (int j = i + 1; j < dl->count; j++) {
            if (dl->commands[j].type != GFX_CMD_TEXT) continue;
            int ix0_j, iy0_j, ix1_j, iy1_j;
            if (!get_text_ink_bbox(&dl->commands[j], &ix0_j, &iy0_j, &ix1_j, &iy1_j)) continue;

            /* If text j is drawn on top of an opaque overlay container drawn at k (i < k < j),
             * text i (from the base page) is occluded by the container. */
            bool occluded = false;
            for (int k = i + 1; k < j; k++) {
                if (dl->commands[k].type == GFX_CMD_RECT) {
                    int rx0 = dl->commands[k].data.rect.x0 < dl->commands[k].data.rect.x1 ? dl->commands[k].data.rect.x0 : dl->commands[k].data.rect.x1;
                    int rx1 = dl->commands[k].data.rect.x0 < dl->commands[k].data.rect.x1 ? dl->commands[k].data.rect.x1 : dl->commands[k].data.rect.x0;
                    int ry0 = dl->commands[k].data.rect.y0 < dl->commands[k].data.rect.y1 ? dl->commands[k].data.rect.y0 : dl->commands[k].data.rect.y1;
                    int ry1 = dl->commands[k].data.rect.y0 < dl->commands[k].data.rect.y1 ? dl->commands[k].data.rect.y1 : dl->commands[k].data.rect.y0;
                    if ((rx1 - rx0 >= 40) && (ry1 - ry0 >= 20) &&
                        (rx0 <= ix0_j && ix1_j <= rx1 && ry0 <= iy0_j && iy1_j <= ry1)) {
                        occluded = true;
                        break;
                    }
                }
            }
            if (occluded) continue;

            bool row_overlap = (iy0_i < iy1_j) && (iy0_j < iy1_i);
            bool col_overlap = (ix0_i < ix1_j) && (ix0_j < ix1_i);
            if (row_overlap && col_overlap) {
                static char err_buf[256];
                ui_snprintf(err_buf, sizeof(err_buf),
                         "Text '%s' ink [%d..%d, %d..%d] overlaps '%s' ink [%d..%d, %d..%d] in same row",
                         dl->commands[i].data.text.text, ix0_i, ix1_i, iy0_i, iy1_i,
                         dl->commands[j].data.text.text, ix0_j, ix1_j, iy0_j, iy1_j);
                if (err_out) *err_out = err_buf;
                return false;
            }
        }
    }

    /* 3. No text bounding box intersects a bar, tick, hit square, or rule rectangle drawn in the same cell */
    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type != GFX_CMD_TEXT) continue;
        int ix0, iy0, ix1, iy1;
        if (!get_text_ink_bbox(&dl->commands[i], &ix0, &iy0, &ix1, &iy1)) continue;

        int bx0 = dl->commands[i].data.text.box_x;
        int by0 = dl->commands[i].data.text.box_y;
        int bx1 = bx0 + dl->commands[i].data.text.box_w;
        int by1 = by0 + dl->commands[i].data.text.box_h;

        for (int k = 0; k < dl->count; k++) {
            int rx0, ry0, rx1, ry1;
            bool is_hit_square = false;
            bool is_bar = false;

            if (dl->commands[k].type == GFX_CMD_RECT) {
                int rw = abs(dl->commands[k].data.rect.x1 - dl->commands[k].data.rect.x0);
                int rh = abs(dl->commands[k].data.rect.y1 - dl->commands[k].data.rect.y0);
                /* Exclude large background containers/fills (e.g. >= 16x12) */
                if (rw >= 16 && rh >= 12) continue;
                rx0 = dl->commands[k].data.rect.x0 < dl->commands[k].data.rect.x1 ? dl->commands[k].data.rect.x0 : dl->commands[k].data.rect.x1;
                rx1 = dl->commands[k].data.rect.x0 < dl->commands[k].data.rect.x1 ? dl->commands[k].data.rect.x1 : dl->commands[k].data.rect.x0;
                ry0 = dl->commands[k].data.rect.y0 < dl->commands[k].data.rect.y1 ? dl->commands[k].data.rect.y0 : dl->commands[k].data.rect.y1;
                ry1 = dl->commands[k].data.rect.y0 < dl->commands[k].data.rect.y1 ? dl->commands[k].data.rect.y1 : dl->commands[k].data.rect.y0;

                /* Exclude background rectangles drawn before text that contain the text (e.g. badges, chips) */
                if (k < i && rx0 <= ix0 + 1 && ix1 <= rx1 + 1 && ry0 <= iy0 + 1 && iy1 <= ry1 + 1) continue;

                if (rw == 5 && rh == 5) {
                    is_hit_square = true;
                }
                if (rh == 2 && rw >= 2 && rw <= 32 && rx1 <= 168 && ry0 >= 20 && ry1 <= 168) {
                    is_bar = true;
                }
            } else if (dl->commands[k].type == GFX_CMD_LINE) {
                int lh = abs(dl->commands[k].data.line.y1 - dl->commands[k].data.line.y0);
                /* Exclude full graph coordinate gridlines (e.g. spanning > 50 px vertically) */
                if (lh > 50) continue;
                /* Exclude intentional strikethrough lines through muted track items */
                if (dl->commands[k].role == UI_ROLE_GREY &&
                    dl->commands[k].data.line.y0 == dl->commands[k].data.line.y1 &&
                    abs(dl->commands[k].data.line.y0 - (iy0 + iy1) / 2) <= 2) {
                    continue;
                }
                rx0 = dl->commands[k].data.line.x0 < dl->commands[k].data.line.x1 ? dl->commands[k].data.line.x0 : dl->commands[k].data.line.x1;
                rx1 = (dl->commands[k].data.line.x0 < dl->commands[k].data.line.x1 ? dl->commands[k].data.line.x1 : dl->commands[k].data.line.x0) + 1;
                ry0 = dl->commands[k].data.line.y0 < dl->commands[k].data.line.y1 ? dl->commands[k].data.line.y0 : dl->commands[k].data.line.y1;
                ry1 = (dl->commands[k].data.line.y0 < dl->commands[k].data.line.y1 ? dl->commands[k].data.line.y1 : dl->commands[k].data.line.y0) + 1;
            } else {
                continue;
            }

            /* If text i and bar k are separated by an opaque container (overlay), they are on different layers */
            bool separated = false;
            int min_idx = i < k ? i : k;
            int max_idx = i < k ? k : i;
            for (int c = min_idx + 1; c < max_idx; c++) {
                if (dl->commands[c].type == GFX_CMD_RECT) {
                    int cx0 = dl->commands[c].data.rect.x0 < dl->commands[c].data.rect.x1 ? dl->commands[c].data.rect.x0 : dl->commands[c].data.rect.x1;
                    int cx1 = dl->commands[c].data.rect.x0 < dl->commands[c].data.rect.x1 ? dl->commands[c].data.rect.x1 : dl->commands[c].data.rect.x0;
                    int cy0 = dl->commands[c].data.rect.y0 < dl->commands[c].data.rect.y1 ? dl->commands[c].data.rect.y0 : dl->commands[c].data.rect.y1;
                    int cy1 = dl->commands[c].data.rect.y0 < dl->commands[c].data.rect.y1 ? dl->commands[c].data.rect.y1 : dl->commands[c].data.rect.y0;
                    if ((cx1 - cx0 >= 40) && (cy1 - cy0 >= 20)) {
                        if (min_idx == i) {
                            if ((ix0 < cx1 && cx0 < ix1 && iy0 < cy1 && cy0 < iy1) &&
                                (rx0 >= cx0 && rx1 <= cx1 && ry0 >= cy0 && ry1 <= cy1)) {
                                separated = true;
                                break;
                            }
                        } else {
                            if ((rx0 < cx1 && cx0 < rx1 && ry0 < cy1 && cy0 < ry1) &&
                                (ix0 >= cx0 && ix1 <= cx1 && iy0 >= cy0 && iy1 <= cy1)) {
                                separated = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (separated) continue;

            /* Check hit squares against text box and ink */
            if (is_hit_square) {
                if ((bx0 < rx1 && rx0 < bx1 && by0 < ry1 && ry0 < by1) ||
                    (ix0 < rx1 && rx0 < ix1 && iy0 < ry1 && ry0 < iy1)) {
                    static char err_buf[256];
                    ui_snprintf(err_buf, sizeof(err_buf),
                             "Hit square [%d..%d, %d..%d] overlaps text '%s' [box: %d..%d, %d..%d, ink: %d..%d, %d..%d]",
                             rx0, rx1, ry0, ry1, dl->commands[i].data.text.text, bx0, bx1, by0, by1, ix0, ix1, iy0, iy1);
                    if (err_out) *err_out = err_buf;
                    return false;
                }
            }

            /* Check level bars in kit/instrument grid cells: must have >= 3 px gap from text ink and not overlap box */
            if (is_bar && (rx1 <= 168 && ry0 >= 20 && ry1 <= 168)) {
                if (rx0 < bx1 && bx0 < rx1 && ry0 < by1 && by0 < ry1) {
                    static char err_buf[256];
                    ui_snprintf(err_buf, sizeof(err_buf),
                             "Level bar [%d..%d, %d..%d] overlaps text '%s' box [%d..%d, %d..%d]",
                             rx0, rx1, ry0, ry1, dl->commands[i].data.text.text, bx0, bx1, by0, by1);
                    if (err_out) *err_out = err_buf;
                    return false;
                }
                if (rx0 < ix1 && ix0 < rx1 && (ry0 < iy1 + 3 && iy0 < ry1)) {
                    static char err_buf[256];
                    ui_snprintf(err_buf, sizeof(err_buf),
                             "Level bar [%d..%d, %d..%d] touches text '%s' ink [%d..%d, %d..%d]",
                             rx0, rx1, ry0, ry1, dl->commands[i].data.text.text, ix0, ix1, iy0, iy1);
                    if (err_out) *err_out = err_buf;
                    return false;
                }
            }

            if (ix0 < rx1 && rx0 < ix1 && iy0 < ry1 && ry0 < iy1) {
                static char err_buf[256];
                ui_snprintf(err_buf, sizeof(err_buf),
                         "Text '%s' ink [%d..%d, %d..%d] intersects bar/tick/rule [%d..%d, %d..%d]",
                         dl->commands[i].data.text.text, ix0, ix1, iy0, iy1, rx0, rx1, ry0, ry1);
                if (err_out) *err_out = err_buf;
                return false;
            }
        }
    }

    return true;
}

static int get_theme_tokens(const ui_theme_t *t, uint32_t tokens[32]) {
    int n = 0;
    tokens[n++] = t->paper;
    tokens[n++] = t->ink;
    tokens[n++] = t->grey;
    tokens[n++] = t->faint;
    tokens[n++] = t->red;
    tokens[n++] = t->redT;
    tokens[n++] = t->redBg;
    tokens[n++] = t->reach;
    tokens[n++] = t->split;
    tokens[n++] = t->onInk;
    tokens[n++] = 0xFFFFFF; /* White on redBg / badges */
    tokens[n++] = 0x77756F; /* Touched reach token */
    tokens[n++] = 0x8F8C86; /* Touched reach token (light) */
    for (int i = 0; i < 16; i++) {
        tokens[n++] = t->track_colors[i];
    }
    return n;
}

bool ui_backend_soft_validate_palette(const uint8_t fb[UI_FB_H][UI_FB_W][3], const ui_theme_t *t, const char **err_out) {
    if (!fb || !t) return false;

    static uint8_t palette_set[1 << 21]; /* 2 MiB bitset for all 2^24 RGB colors */
    static const ui_theme_t *cached_theme = NULL;

    if (cached_theme != t) {
        memset(palette_set, 0, sizeof(palette_set));
        uint32_t tokens[32];
        int n_tokens = get_theme_tokens(t, tokens);

        /* Mark all tokens and all 2-token alpha blends (continuous s=0..255 plus +/-1 rounding) in the bitset */
        for (int i = 0; i < n_tokens; i++) {
            uint32_t c1 = tokens[i];
            int r1 = (c1 >> 16) & 0xFF, g1 = (c1 >> 8) & 0xFF, b1 = c1 & 0xFF;

            for (int j = i; j < n_tokens; j++) {
                uint32_t c2 = tokens[j];
                int r2 = (c2 >> 16) & 0xFF, g2 = (c2 >> 8) & 0xFF, b2 = c2 & 0xFF;

                for (int s = 0; s <= 255; s++) {
                    int r = (r1 * (255 - s) + r2 * s + 127) / 255;
                    int g = (g1 * (255 - s) + g2 * s + 127) / 255;
                    int b = (b1 * (255 - s) + b2 * s + 127) / 255;

                    for (int dr = -1; dr <= 1; dr++) {
                        int vr = r + dr;
                        if (vr < 0 || vr > 255) continue;
                        for (int dg = -1; dg <= 1; dg++) {
                            int vg = g + dg;
                            if (vg < 0 || vg > 255) continue;
                            for (int db = -1; db <= 1; db++) {
                                int vb = b + db;
                                if (vb < 0 || vb > 255) continue;
                                uint32_t rgb = ((uint32_t)vr << 16) | ((uint32_t)vg << 8) | (uint32_t)vb;
                                palette_set[rgb >> 3] |= (uint8_t)(1 << (rgb & 7));
                            }
                        }
                    }
                }
            }
        }
        cached_theme = t;
    }

    /* Check every pixel in framebuffer */
    for (int y = 0; y < UI_FB_H; y++) {
        for (int x = 0; x < UI_FB_W; x++) {
            uint32_t r = fb[y][x][0];
            uint32_t g = fb[y][x][1];
            uint32_t b = fb[y][x][2];
            uint32_t rgb = (r << 16) | (g << 8) | b;

            /* Specifically check pure black (0,0,0) in light mode */
            if (!t->inverted && rgb == 0x000000) {
                static char err_buf[256];
                ui_snprintf(err_buf, sizeof(err_buf),
                         "Pixel at (%d, %d) is pure black (0,0,0), uninitialised paper background", x, y);
                if (err_out) *err_out = err_buf;
                return false;
            }

            if (!(palette_set[rgb >> 3] & (1 << (rgb & 7)))) {
                static char err_buf[256];
                ui_snprintf(err_buf, sizeof(err_buf),
                         "Pixel at (%d, %d) color #%06X is not a theme token or valid 2-token blend",
                         x, y, rgb);
                if (err_out) *err_out = err_buf;
                return false;
            }
        }
    }
    return true;
}

static float srgb_to_lin(float c) {
    return (c <= 0.04045f) ? (c / 12.92f) : fast_powf((c + 0.055f) / 1.055f, 2.4f);
}

static float calc_lum(uint32_t rgb) {
    float r = srgb_to_lin((float)((rgb >> 16) & 0xFF) / 255.0f);
    float g = srgb_to_lin((float)((rgb >> 8) & 0xFF) / 255.0f);
    float b = srgb_to_lin((float)(rgb & 0xFF) / 255.0f);
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

static int compare_floats(const void *a, const void *b) {
    float fa = *(const float *)a;
    float fb = *(const float *)b;
    return (fa > fb) - (fa < fb);
}

bool ui_backend_soft_validate_contrast(const ui_dl_t *dl, uint8_t fb[UI_FB_H][UI_FB_W][3], const char **err_out) {
    (void)fb;
    if (!dl) return false;

    if (dl->count == 0 ||
        dl->commands[0].type != GFX_CMD_RECT ||
        dl->commands[0].data.rect.x0 != 0 ||
        dl->commands[0].data.rect.y0 != 0 ||
        dl->commands[0].data.rect.x1 != UI_SCREEN_W ||
        dl->commands[0].data.rect.y1 != UI_SCREEN_H ||
        dl->commands[0].role != UI_ROLE_PAPER) {
        if (err_out) *err_out = "Display list must begin with ui_frame_begin() clearing to paper";
        return false;
    }

    static uint8_t temp_fb[UI_FB_H][UI_FB_W][3];
    memset(temp_fb, 0, sizeof(temp_fb));

    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];
        if (cmd->type != GFX_CMD_TEXT) {
            switch (cmd->type) {
                case GFX_CMD_RECT:
                    draw_rect(temp_fb, cmd->data.rect.x0, cmd->data.rect.y0,
                              cmd->data.rect.x1, cmd->data.rect.y1, cmd->rgb);
                    break;
                case GFX_CMD_LINE:
                    draw_line(temp_fb, cmd->data.line.x0, cmd->data.line.y0,
                              cmd->data.line.x1, cmd->data.line.y1, cmd->rgb);
                    break;
                case GFX_CMD_STRIP:
                    draw_strip(temp_fb, cmd->data.strip.xy, cmd->data.strip.count,
                               cmd->data.strip.width_16th, cmd->rgb);
                    break;
                case GFX_CMD_POLY:
                    draw_poly(temp_fb, cmd->data.poly.xy, cmd->data.poly.count,
                              cmd->data.poly.hatch, cmd->rgb);
                    break;
                default:
                    break;
            }
            continue;
        }

        int bx0 = cmd->data.text.box_x;
        int by0 = cmd->data.text.box_y;
        int bx1 = bx0 + cmd->data.text.box_w;
        int by1 = by0 + cmd->data.text.box_h;

        if (cmd->data.text.box_w <= 0 || cmd->data.text.box_h <= 0) {
            get_text_ink_bbox(cmd, &bx0, &by0, &bx1, &by1);
        }

        if (bx0 < 0) bx0 = 0;
        if (by0 < 0) by0 = 0;
        if (bx1 > UI_FB_W) bx1 = UI_FB_W;
        if (by1 > UI_FB_H) by1 = UI_FB_H;

        int total_px = (bx1 - bx0) * (by1 - by0);
        if (total_px > 0) {
            static float lum_buf[UI_FB_W * UI_FB_H];
            int num_samples = 0;
            for (int y = by0; y < by1; y++) {
                for (int x = bx0; x < bx1; x++) {
                    uint32_t rgb = ((uint32_t)temp_fb[y][x][0] << 16) |
                                   ((uint32_t)temp_fb[y][x][1] << 8) |
                                   (uint32_t)temp_fb[y][x][2];
                    lum_buf[num_samples++] = calc_lum(rgb);
                }
            }

            qsort(lum_buf, num_samples, sizeof(float), compare_floats);
            float med_lum = lum_buf[num_samples / 2];

            float text_lum = calc_lum(cmd->rgb);
            float contrast = (text_lum > med_lum) ? ((text_lum + 0.05f) / (med_lum + 0.05f))
                                                  : ((med_lum + 0.05f) / (text_lum + 0.05f));

            int font_id = cmd->data.text.font;
            int font_sz = (font_id >= 0 && font_id < UI_FONT_COUNT) ? ui_fonts[font_id].size : 12;
            bool is_large = (font_sz >= 18);
            bool is_accent = (cmd->role == UI_ROLE_NOW || cmd->role == UI_ROLE_WRITE || cmd->role == UI_ROLE_FAINT);
            float req = (is_large || is_accent) ? 3.0f : 4.5f;

            if (contrast < req - 0.05f) {
                static char err_buf[256];
                ui_snprintf(err_buf, sizeof(err_buf),
                         "Text '%s' contrast %.2D:1 below required %.1D:1 (font %s, size %d px)",
                         cmd->data.text.text, ui_fix(contrast, 2), ui_fix(req, 1),
                         (font_id >= 0 && font_id < UI_FONT_COUNT) ? ui_fonts[font_id].name : "unknown",
                         font_sz);
                if (err_out) *err_out = err_buf;
                return false;
            }
        }

        draw_text(temp_fb, cmd->data.text.x, cmd->data.text.y,
                  cmd->data.text.font, cmd->data.text.text,
                  cmd->data.text.tracking_px, cmd->rgb);
    }
    return true;
}

static void render_commands(const ui_dl_t *dl,
                            uint8_t fb[UI_FB_H][UI_FB_W][3]) {
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];
        switch (cmd->type) {
            case GFX_CMD_RECT:
                draw_rect(fb, cmd->data.rect.x0, cmd->data.rect.y0,
                          cmd->data.rect.x1, cmd->data.rect.y1, cmd->rgb);
                break;
            case GFX_CMD_LINE:
                draw_line(fb, cmd->data.line.x0, cmd->data.line.y0,
                          cmd->data.line.x1, cmd->data.line.y1, cmd->rgb);
                break;
            case GFX_CMD_STRIP:
                draw_strip(fb, cmd->data.strip.xy, cmd->data.strip.count,
                           cmd->data.strip.width_16th, cmd->rgb);
                break;
            case GFX_CMD_POLY:
                draw_poly(fb, cmd->data.poly.xy, cmd->data.poly.count,
                          cmd->data.poly.hatch, cmd->rgb);
                break;
            case GFX_CMD_TEXT:
                draw_text(fb, cmd->data.text.x, cmd->data.text.y,
                          cmd->data.text.font, cmd->data.text.text,
                          cmd->data.text.tracking_px, cmd->rgb);
                break;
            case GFX_CMD_TEXT_HANDLE:
                draw_text_handle(fb, cmd->data.text_handle.x,
                                 cmd->data.text_handle.y,
                                 cmd->data.text_handle.font_hint,
                                 cmd->data.text_handle.text, cmd->rgb);
                break;
            default:
                break;
        }
    }
}

void ui_backend_soft_render(const ui_dl_t *dl, uint8_t fb[UI_FB_H][UI_FB_W][3]) {
    if (!dl) return;

    /* Enforce ui_frame_begin() */
    if (dl->count == 0 ||
        dl->commands[0].type != GFX_CMD_RECT ||
        dl->commands[0].data.rect.x0 != 0 ||
        dl->commands[0].data.rect.y0 != 0 ||
        dl->commands[0].data.rect.x1 != UI_SCREEN_W ||
        dl->commands[0].data.rect.y1 != UI_SCREEN_H ||
        dl->commands[0].role != UI_ROLE_PAPER) {
        fprintf(stderr, "SOFT BACKEND ASSERTION FAILED: display list must begin with ui_frame_begin() clearing to paper\n");
        assert(false && "Display list must begin with ui_frame_begin() clearing to paper");
    }

    const char *guard_err = NULL;
    if (!ui_backend_soft_validate_guard(dl, &guard_err)) {
        fprintf(stderr, "SOFT BACKEND TEXT-BOX GUARD ASSERTION FAILED: %s\n", guard_err);
        assert(!guard_err);
    }

    render_commands(dl, fb);
}

/* The same renderer loop without the design-rule guard, for shots that
 * deliberately overlap or overflow text boxes. */
void ui_backend_soft_render_unchecked(const ui_dl_t *dl,
                                      uint8_t fb[UI_FB_H][UI_FB_W][3]) {
    if (!dl) return;
    render_commands(dl, fb);
}

bool ui_backend_soft_write_ppm(const uint8_t fb[UI_FB_H][UI_FB_W][3], const char *path) {
    if (!fb || !path) return false;
    FILE *f = fopen(path, "wb");
    if (!f) return false;

    fprintf(f, "P6\n%d %d\n255\n", UI_FB_W, UI_FB_H);
    size_t written = fwrite(fb, 1, UI_FB_W * UI_FB_H * 3, f);
    fclose(f);
    return written == (size_t)(UI_FB_W * UI_FB_H * 3);
}
