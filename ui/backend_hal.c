#include "ui/backend_hal.h"
#include "ui/fonts.h"
#include <hal_ui.h>
#include <hal_eve_cmd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

static int16_t s_pending_pwm = -1;

void ui_backend_hal_set_brightness(int pct)
{
    int duty;

    if (pct < 10) pct = 10;
    if (pct > 100) pct = 100;
    duty = (pct * 127 + 50) / 100;
    if (duty < 13) duty = 13;
    s_pending_pwm = (int16_t)duty;
}

/* The EVE display list lives in 8 KiB of RAM_DL = 2048 words.  A frame
 * that writes past the end faults the coprocessor: it stops draining the
 * command FIFO and the sender would spin forever (the frozen-window twin
 * bug).  hal_ui_begin()'s fixed overhead (clear + font binds) plus the
 * swap epilogue is <= ~120 words, so 1900 words of graphics commands is
 * the hard ceiling.  The dial pages are built for ~1300 words; this is
 * the emergency net: past the budget the rest of the frame is dropped
 * (a partial drawing, never a stall or a faulted chip). */
#define UI_DL_WORD_BUDGET 1900

/* Exact RAM_DL word cost of one command as hal_ui.c / EVE expands it. */
static int dl_cmd_words(const gfx_cmd_t *cmd) {
    if (!cmd) return 0;
    switch (cmd->type) {
        case GFX_CMD_RECT:
            return 3;                          /* batched VERTEX2F x2 (+ COLOR_RGB) */
        case GFX_CMD_LINE:
            return 3;                          /* batched VERTEX2F x2 (+ COLOR_RGB) */
        case GFX_CMD_STRIP: {
            int n = cmd->data.strip.count;
            if (n < 2) n = 2;
            return n + 5;                      /* width, COLOR, BEGIN, n, END, width */
        }
        case GFX_CMD_POLY:
            /* backend_hal draws polygons as their outline (n lines). */
            return cmd->data.poly.count * 5;
        case GFX_CMD_TEXT:
        case GFX_CMD_TEXT_HANDLE: {
            const char *s = (cmd->type == GFX_CMD_TEXT)
                ? cmd->data.text.text : cmd->data.text_handle.text;
            size_t len = s ? strlen(s) : 0;
            return 4 + (int)len;               /* COLOR, BEGIN/END, per-glyph VERTEX2II */
        }
        case GFX_CMD_BITMAP:
            return 8;
        default:
            return 0;
    }
}

static int dl_budget_warned;

static int s_stream_idx = 0;
static int s_stream_words = 0;
static uint8_t s_stream_active = 0;
static uint8_t s_batch_prim = 0;       /* 0 = none, 1 = RECTS, 2 = LINES */
static uint32_t s_batch_rgb = 0xFFFFFFFFu;
static int s_batch_lw = 16;

static uint32_t eve_v2f(int x, int y)
{
    uint32_t ux = ((uint32_t)(x * 16)) & 0x7FFFu;
    uint32_t uy = ((uint32_t)(y * 16)) & 0x7FFFu;
    return 0x40000000u | (ux << 15) | uy;
}

static void batch_end(void)
{
    if (!s_batch_prim) return;
    eve_cmdb_word(0x21000000u);        /* END */
    s_batch_prim = 0;
    if (s_batch_lw != 16) {
        eve_cmdb_word(0x0E000000u | 16u); /* LINE_WIDTH 1 px */
        s_batch_lw = 16;
    }
}

static void batch_color(uint32_t rgb)
{
    rgb &= 0xFFFFFFu;
    if (rgb != s_batch_rgb) {
        eve_cmdb_word(0x04000000u | rgb); /* COLOR_RGB */
        s_batch_rgb = rgb;
    }
}

/* Handles 1..14 are custom Big Type fonts; hal_ui_text() clamps them to 20.
 * Emit the same CMD_TEXT sequence without that clamp, and elide redundant
 * COLOR_RGB via batch_color(). */
static void ui_eve_text(int x, int y, int handle, uint32_t rgb, const char *s)
{
    if (!s || !s[0]) return;
    if (handle >= 16 && handle <= 31) {
        /* Keep parity with hal_ui_text handle range, using batch_color(). */
    }
    batch_color(rgb);
    eve_cmdb_word(0xFFFFFF0Cu);                      /* CMD_TEXT */
    eve_cmdb_word(((uint32_t)(uint16_t)y << 16) | (uint16_t)x);
    eve_cmdb_word((uint32_t)handle);
    eve_cmdb_str(s);
}

static void render_cmd(const gfx_cmd_t *cmd)
{
    switch (cmd->type) {
        case GFX_CMD_RECT: {
            int x0 = cmd->data.rect.x0, y0 = cmd->data.rect.y0;
            int x1 = cmd->data.rect.x1, y1 = cmd->data.rect.y1;
            if (x1 < x0) { int t = x0; x0 = x1; x1 = t; }
            if (y1 < y0) { int t = y0; y0 = y1; y1 = t; }
            if (s_batch_prim != 1u) {
                batch_end();
                eve_cmdb_word(0x1F000009u); /* BEGIN(RECTS) */
                s_batch_prim = 1u;
            }
            batch_color(cmd->rgb);
            eve_cmdb_word(eve_v2f(x0, y0));
            eve_cmdb_word(eve_v2f(x1, y1));
            break;
        }
        case GFX_CMD_LINE: {
            int lw = cmd->data.line.width_16th > 16
                ? cmd->data.line.width_16th : 16;
            if (lw > 4095) lw = 4095;
            if (s_batch_prim != 2u || s_batch_lw != lw) {
                batch_end();
                if (lw != 16) {
                    eve_cmdb_word(0x0E000000u | (uint32_t)lw); /* LINE_WIDTH */
                    s_batch_lw = lw;
                }
                eve_cmdb_word(0x1F000003u); /* BEGIN(LINES) */
                s_batch_prim = 2u;
            }
            batch_color(cmd->rgb);
            eve_cmdb_word(eve_v2f(cmd->data.line.x0, cmd->data.line.y0));
            eve_cmdb_word(eve_v2f(cmd->data.line.x1, cmd->data.line.y1));
            break;
        }
        case GFX_CMD_STRIP: {
            int n = cmd->data.strip.count;
            const int *xy = cmd->data.strip.xy;
            int lw = cmd->data.strip.width_16th;

            batch_end();
            if (!xy || n < 2) break;
            if (lw < 1) lw = 1;
            else if (lw > 4095) lw = 4095;
            if (lw != 16) eve_cmdb_word(0x0E000000u | (uint32_t)lw);
            batch_color(cmd->rgb);
            eve_cmdb_word(0x1F000004u); /* BEGIN(LINE_STRIP) */
            for (int i = 0; i < n; i++)
                eve_cmdb_word(eve_v2f(xy[i * 2], xy[i * 2 + 1]));
            eve_cmdb_word(0x21000000u); /* END */
            if (lw != 16) eve_cmdb_word(0x0E000000u | 16u);
            break;
        }
        case GFX_CMD_POLY:
            /* EVE polygon fills use EDGE_STRIP + scissor, the prime suspect in
             * an observed coprocessor fault.  On the board, draw every polygon as
             * its outline (the host renderer still shows the designed fill or
             * hatch, and the layout tests are unchanged). */
            {
                int n = cmd->data.poly.count;
                const int *p = cmd->data.poly.xy;
                batch_end();
                s_batch_rgb = 0xFFFFFFFFu;
                for (int k = 0; k < n; k++) {
                    int k2 = (k + 1) % n;
                    hal_ui_line(p[k * 2], p[k * 2 + 1], p[k2 * 2], p[k2 * 2 + 1], cmd->rgb);
                }
            }
            break;
        case GFX_CMD_TEXT: {
            int font_id = cmd->data.text.font;
            int handle = 0;
            batch_end();
            if (font_id >= 0 && font_id < UI_FONT_COUNT) {
                handle = ui_fonts[font_id].handle;
            }
            {
                /* EVE draws single-byte codes inside the font's
                 * [first_char..last_char]; never pass UTF-8 through. */
                char enc[96];
                ui_font_encode(font_id, cmd->data.text.text, enc, (int)sizeof enc);
                if (enc[0])
                    ui_eve_text(cmd->data.text.x, cmd->data.text.y, handle,
                                cmd->rgb, enc);
            }
            break;
        }
        case GFX_CMD_BITMAP:
            batch_end();
            s_batch_rgb = 0xFFFFFFFFu;
            hal_ui_bitmap(cmd->data.bitmap.x, cmd->data.bitmap.y,
                          cmd->data.bitmap.src, cmd->data.bitmap.w,
                          cmd->data.bitmap.h, cmd->data.bitmap.fmt,
                          cmd->rgb);
            break;
        case GFX_CMD_TEXT_HANDLE: {
            /* An explicit EVE handle, not a ui_fonts[] id: backend_hal
             * sends the handle and hal_ui_text emits CMD_TEXT with it. */
            const char *s = cmd->data.text_handle.text;
            char enc[64];
            int hint = cmd->data.text_handle.font_hint;
            batch_end();
            if (hint >= 0 && hint < UI_FONT_COUNT) {
                ui_font_encode(hint, s, enc, (int)sizeof enc);
                s = enc;
            }
            if (s[0])
                ui_eve_text(cmd->data.text_handle.x,
                            cmd->data.text_handle.y,
                            cmd->data.text_handle.handle,
                            cmd->rgb, s);
            break;
        }
        default:
            break;
    }
}

void ui_backend_hal_abort(void) {
    s_stream_active = 0;
    s_stream_idx = 0;
    s_stream_words = 0;
    s_batch_prim = 0;
    s_batch_rgb = 0xFFFFFFFFu;
    s_batch_lw = 16;
}

int ui_backend_hal_active(void) {
    return s_stream_active != 0;
}

void ui_backend_hal_begin(const ui_dl_t *dl) {
    if (!dl || dl->count == 0) {
        s_stream_active = 0;
        return;
    }
    if (s_stream_active) {
        batch_end();
        hal_ui_end();
        s_stream_active = 0;
    }

    int start_idx = 0;
    if (dl->commands[0].type == GFX_CMD_RECT &&
        dl->commands[0].data.rect.x0 == 0 &&
        dl->commands[0].data.rect.y0 == 0 &&
        dl->commands[0].data.rect.x1 == UI_SCREEN_W &&
        dl->commands[0].data.rect.y1 == UI_SCREEN_H) {
        hal_ui_begin(dl->commands[0].rgb);
        start_idx = 1;
    } else {
        hal_ui_begin(0x000000);
    }
    if (!hal_ui_dl_active()) {
        s_stream_active = 0;
        return;
    }

    s_stream_idx = start_idx;
    s_stream_words = 0;
    s_stream_active = 1;
    s_batch_prim = 0;
    s_batch_rgb = 0xFFFFFFu;
    s_batch_lw = 16;
}

int ui_backend_hal_step(const ui_dl_t *dl, int max_cmds) {
    if (!s_stream_active) return 1;
    if (!dl || dl->count == 0) {
        batch_end();
        hal_ui_end();
        s_stream_active = 0;
        return 1;
    }

    int end = dl->count;
    if (max_cmds > 0 && s_stream_idx + max_cmds < end) {
        end = s_stream_idx + max_cmds;
    }

    int budget_hit = 0;
    for (; s_stream_idx < end; s_stream_idx++) {
        const gfx_cmd_t *cmd = &dl->commands[s_stream_idx];

        s_stream_words += dl_cmd_words(cmd);
        if (s_stream_words > UI_DL_WORD_BUDGET) {
            /* Over the RAM_DL budget: stop rather than fault the chip.
             * hal_ui_end() below still closes and swaps the partial
             * list, so the panel keeps updating. */
            if (!dl_budget_warned) {
                dl_budget_warned = 1;
#ifdef SIM_BUILD
                fprintf(stderr, "ui: DL budget hit at command %d/%d -- "
                        "rest of frame dropped\n", s_stream_idx, dl->count);
#endif
            }
            budget_hit = 1;
            break;
        }
        render_cmd(cmd);
    }

    if (!budget_hit && s_stream_idx < dl->count) {
        return 0;
    }

    batch_end();
    if (s_pending_pwm >= 0 && hal_ui_dl_active()) {
        eve_cmdb_word(0xFFFFFF1Au);                 /* CMD_MEMWRITE */
        eve_cmdb_word(0x003020D4u);                 /* REG_PWM_DUTY */
        eve_cmdb_word(4u);
        eve_cmdb_word((uint32_t)s_pending_pwm);
        s_pending_pwm = -1;
    }
    hal_ui_end();
    s_stream_active = 0;
    return 1;
}

void ui_backend_hal_render(const ui_dl_t *dl) {
    if (!dl || dl->count == 0) return;
    ui_backend_hal_begin(dl);
    (void)ui_backend_hal_step(dl, 0);
}
