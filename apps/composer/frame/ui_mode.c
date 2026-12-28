#include "ui_mode.h"
#include "ui/ui_fmt.h"
#include "rt/fastmath.h"

/* Page commands the frame can call without knowing which page owns them.
 * RANDOMIZE/MUTATE and MOD are built on their own tasks; until then these
 * weak defaults do nothing, so the frame stays linkable. */
__attribute__((weak)) void ui_randomize_page(ui_ctx_t *c, int mutate)
{
    (void)c;
    (void)mutate;
}

__attribute__((weak)) int ui_mod_clear(ui_ctx_t *c)
{
    (void)c;
    return 0;
}

const int8_t ui_knob_ctx_order[13] = {
    1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14
};

void ui_knob_slot_clear(ui_knob_slot_t *s)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->label[0] = '-';
    s->value[0] = '-';
    s->field = -1;
}

void ui_knob_slot_init15(ui_knob_slot_t out[15])
{
    if (!out) return;
    for (int i = 0; i < 15; i++) ui_knob_slot_clear(&out[i]);
}

void ui_knob_slot_set(ui_knob_slot_t *s, const char *label, const char *value,
                      float norm, int field)
{
    int i;
    if (!s) return;
    memset(s, 0, sizeof *s);
    if (label && label[0]) {
        for (i = 0; i < (int)sizeof(s->label) - 1 && label[i]; i++) {
            unsigned char ch = (unsigned char)label[i];
            if (ch == '_') ch = ' ';
            else if (ch >= 'a' && ch <= 'z') ch = (unsigned char)(ch - 32);
            s->label[i] = (char)ch;
        }
        s->label[i] = '\0';
    } else {
        s->label[0] = '-';
    }
    ui_snprintf(s->value, sizeof s->value, "%s",
                (value && value[0]) ? value : "-");
    s->norm = ui_mode_clampf(norm, 0.0f, 1.0f);
    s->min = 0.0f;
    s->max = 1.0f;
    s->step = 0.0f;
    s->kind = UI_CELL_CONTINUOUS;
    s->flags = 0u;
    s->mapped = 1;
    s->field = (int8_t)field;
}

/* The one dial norm rule: position in the declared range.  A degenerate or
 * inverted range (max <= min) has no position, and the arc sits at the
 * bottom rather than inventing a middle. */
float ui_knob_norm_range(float value, float min, float max)
{
    if (!(max > min)) return 0.0f;
    return ui_mode_clampf((value - min) / (max - min), 0.0f, 1.0f);
}

float ui_knob_step_to_default(float v, float min, float max, float def,
                           float dnorm)
{
    float span = max - min, x;

    if (!(span > 0.0f) || dnorm == 0.0f) return v;
    def = ui_mode_clampf(def, min, max);
    x = ui_mode_clampf(v + dnorm * span, min, max);
    /* A fine turn (one or two detents) that would cross the default stops
     * exactly on it; a fast spin or a Shift step passes through. */
    if ((dnorm < 0.0f ? -dnorm : dnorm) <= 2.5f / 256.0f &&
        ((v < def && x > def) || (v > def && x < def)))
        x = def;
    return x;
}

/* Fill a slot from its raw value and its declared range: the board names the
 * range once, and the arc, the takeover bar and the pickup all read the
 * norm this computes. */
void ui_knob_slot_set_range(ui_knob_slot_t *s, const char *label,
                            const char *value, float raw, float min,
                            float max, int field)
{
    ui_knob_slot_set_range_full(s, label, value, raw, min, max, 0.0f,
                                UI_CELL_CONTINUOUS, field);
}

void ui_knob_slot_set_range_full(ui_knob_slot_t *s, const char *label,
                                 const char *value, float raw, float min,
                                 float max, float step, uint8_t kind,
                                 int field)
{
    ui_knob_slot_set(s, label, value, ui_knob_norm_range(raw, min, max),
                     field);
    s->min = min;
    s->max = max;
    s->step = step;
    s->kind = kind;
}

int ui_knob_ctx_index(int knob)
{
    for (int i = 0; i < 13; i++) {
        if (ui_knob_ctx_order[i] == knob) return i;
    }
    return -1;
}

int ui_mode_clamp(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

float ui_mode_clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

const ui_theme_t *ui_mode_theme_bt(const ui_ctx_t *c)
{
    return (c && c->theme) ? c->theme : ui_theme_bigtype();
}

void ui_mode_rule(ui_dl_t *dl, const ui_theme_t *t, int y)
{
    if (!dl || !t) return;
    gfx_rect(dl, UI_MODE_X, y, UI_MODE_RIGHT, y + 1, t->faint, UI_ROLE_FAINT);
}

void ui_mode_name(ui_dl_t *dl, const ui_theme_t *t, int x, int y, const char *s)
{
    if (!dl || !t) return;
    gfx_text(dl, x, y > 0 ? y - 1 : 0, UI_FONT_BT_11, t->grey, s, UI_ROLE_GREY);
}

void ui_mode_value(ui_dl_t *dl, const ui_theme_t *t, int x, int y, const char *s)
{
    if (!dl || !t) return;
    gfx_text(dl, x, y, UI_FONT_VALUE, t->ink, s, UI_ROLE_INK);
}

void ui_mode_hint(ui_dl_t *dl, const ui_theme_t *t, int y, const char *s)
{
    static const int centers[3] = { 55, 159, 263 };
    char parts[3][48];
    int count = 0;
    int pos = 0;
    int xs[3];
    int ws[3];
    int y_top;

    (void)y;
    if (!dl || !t || !s || !s[0]) return;
    y_top = 232 - ui_fonts[UI_FONT_BT_8].ascent;
    while (s[pos] && count < 3) {
        int len = 0;
        while (s[pos] == ' ') pos++;
        if (!s[pos]) break;
        while (s[pos] && !(s[pos] == ' ' && s[pos + 1] == ' ')) {
            if (len < (int)sizeof(parts[0]) - 1) parts[count][len++] = s[pos];
            pos++;
        }
        parts[count][len] = '\0';
        ws[count] = gfx_text_w(UI_FONT_BT_8, parts[count]);
        count++;
    }
    if (count <= 0) return;
    if (count == 1) {
        int x = 160 - ws[0] / 2;
        if (x < UI_MODE_X) x = UI_MODE_X;
        gfx_text(dl, x, y_top, UI_FONT_BT_8, t->grey, parts[0], UI_ROLE_GREY);
        return;
    }
    for (int i = 0; i < count; i++) {
        int ci = (count == 2 && i == 1) ? 2 : i;
        xs[i] = centers[ci] - ws[i] / 2;
    }
    if (xs[0] < UI_MODE_X) xs[0] = UI_MODE_X;
    if (xs[count - 1] + ws[count - 1] > UI_MODE_RIGHT)
        xs[count - 1] = UI_MODE_RIGHT - ws[count - 1];
    if (count == 3) {
        if (xs[1] + ws[1] + 6 > xs[2]) xs[1] = xs[2] - ws[1] - 6;
        if (xs[1] < xs[0] + ws[0] + 6) xs[1] = xs[0] + ws[0] + 6;
    } else if (xs[1] < xs[0] + ws[0] + 6) {
        xs[1] = xs[0] + ws[0] + 6;
    }
    for (int i = 0; i < count; i++)
        gfx_text(dl, xs[i], y_top, UI_FONT_BT_8, t->grey, parts[i], UI_ROLE_GREY);
}

void ui_mode_busy_badge(ui_dl_t *dl, const ui_theme_t *t)
{
    int w = gfx_text_w(UI_FONT_BT_8, "BUSY");
    int x0 = UI_MODE_RIGHT - w - 10;

    if (!dl || !t) return;
    gfx_rect(dl, x0, 22, UI_MODE_RIGHT, 32, t->ink, UI_ROLE_INK);
    gfx_text(dl, x0 + 4, 23, UI_FONT_BT_8, t->onInk, "BUSY", UI_ROLE_ON_INK);
}

void ui_mode_copy_fit(char *out, int cap, const char *src, int font_id, int max_w)
{
    int i = 0;

    if (!out || cap <= 0) return;
    if (!src) {
        out[0] = '\0';
        return;
    }
    while (i < cap - 1 && src[i]) {
        out[i] = src[i];
        i++;
    }
    out[i] = '\0';
    if (max_w > 0) ui_truncate_utf8(out, max_w, font_id);
}

/* True when every codepoint in `s` has a populated glyph in `font_id` so
 * uppercase-only display faces (BT_72/BT_40) never drop lowercase or symbol
 * strings and silently draw blank (pages-8). */
static int font_has_all_glyphs(int font_id, const char *s)
{
    const ui_font_t *f;
    const char *p = s;

    font_id = ui_font_face(font_id);
    if (font_id < 0 || font_id >= UI_FONT_COUNT || !s) return 0;
    f = &ui_fonts[font_id];
    while (*p) {
        int c = ui_font_remap_char(font_id, ui_font_decode_utf8(&p));
        if (c < f->first_char || c > f->last_char || f->widths[c] == 0)
            return 0;
    }
    return 1;
}

static void upper_ascii_copy(char *out, int cap, const char *src)
{
    int i = 0;

    if (!out || cap <= 0) return;
    if (!src) {
        out[0] = '\0';
        return;
    }
    while (i < cap - 1 && src[i]) {
        char ch = src[i];
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
        out[i++] = ch;
    }
    out[i] = '\0';
}

/* Fit `val` into the largest font in `fonts[0..nfonts-1]` alongside optional
 * `unit` (leaving room right up to `right_x`) and draw both baseline-aligned at
 * `base_y`. */
static void draw_fitted_value(ui_dl_t *dl, const ui_theme_t *t,
                              const int *fonts, int nfonts,
                              const char *val, const char *unit,
                              int unit_font, int unit_gap,
                              int left_x, int tight_x, int right_x,
                              int min_avail, int base_y, int clamp_unit,
                              int selected)
{
    char buf[64];
    char up[64];
    int has_u = (unit && unit[0]);
    int uw = has_u ? gfx_text_w(unit_font, unit) : 0;
    int small_f = fonts[nfonts - 1];
    int hfont = small_f;
    int vx = left_x;
    int vw = 0;
    const char *chosen = val;
    int i;

    upper_ascii_copy(up, (int)sizeof up, val);
    for (i = 0; i < nfonts; i++) {
        int f = fonts[i];
        int cx = (f >= UI_FONT_BT_40) ? tight_x : left_x;
        int avail = right_x - cx - (has_u ? (uw + unit_gap) : 0);
        const char *cand = (f >= UI_FONT_BT_40) ? up : val;
        int w;

        if (f >= UI_FONT_BT_40 && !font_has_all_glyphs(f, cand)) continue;
        w = gfx_text_w(f, cand);
        if (w <= avail) {
            hfont = f;
            vx = cx;
            vw = w;
            chosen = cand;
            break;
        }
    }
    if (i == nfonts) {
        int avail = right_x - left_x - (has_u ? (uw + unit_gap) : 0);
        ui_mode_copy_fit(buf, (int)sizeof(buf), val, small_f,
                         avail > min_avail ? avail : min_avail);
        vw = gfx_text_w(small_f, buf);
    } else {
        ui_mode_copy_fit(buf, (int)sizeof(buf), chosen, hfont, 0);
    }
    if (selected) {
        gfx_rect(dl, left_x - 2, base_y - ui_fonts[hfont].ascent - 2,
                 right_x + 2, base_y + 3, t->ink, UI_ROLE_INK);
    }
    gfx_text(dl, vx, base_y - ui_fonts[hfont].ascent, hfont,
             selected ? t->onInk : t->ink, buf,
             selected ? UI_ROLE_ON_INK : UI_ROLE_INK);
    if (has_u && (!clamp_unit || vx + vw + unit_gap + uw <= right_x)) {
        ui_mode_copy_fit(buf, (int)sizeof(buf), unit, unit_font, uw + 4);
        gfx_text(dl, vx + vw + unit_gap, base_y - ui_fonts[unit_font].ascent,
                 unit_font, selected ? t->onInk : t->grey, buf,
                 selected ? UI_ROLE_ON_INK : UI_ROLE_GREY);
    }
}

void ui_mode_hero(ui_dl_t *dl, const ui_theme_t *t, const char *value,
                  const char *unit, const char *name, const char *context)
{
    static const int hero_fonts[3] = {
        UI_FONT_BT_72, UI_FONT_BT_40, UI_FONT_BT_18
    };
    char buf[64];
    int max_w;

    if (!dl || !t) return;
    if (value && value[0]) {
        draw_fitted_value(dl, t, hero_fonts, 3, value, unit,
                          UI_FONT_BT_22, 8, UI_MODE_X, 10, UI_MODE_RIGHT,
                          16, 96, 0, 0);
    }

    max_w = UI_MODE_RIGHT - UI_MODE_X;
    if (name && name[0]) {
        ui_mode_copy_fit(buf, (int)sizeof(buf), name, UI_FONT_BT_11, max_w);
        gfx_text(dl, UI_MODE_X, 105, UI_FONT_BT_11, t->ink, buf, UI_ROLE_INK);
    }
    if (context && context[0]) {
        ui_mode_copy_fit(buf, (int)sizeof(buf), context, UI_FONT_BT_9, max_w);
        gfx_text(dl, UI_MODE_X, 121, UI_FONT_BT_9, t->grey, buf, UI_ROLE_GREY);
    }
    ui_mode_rule(dl, t, 136);
}

/* Rule E list: a 4-row window that always contains the selected option.
 * `items` are the visible labels, n is 1..4 rows, sel is the selected slot
 * in the window.  The selected row is inverted; the others are grey. */
void ui_mode_choice_window(ui_dl_t *dl, const ui_theme_t *t,
                           const char *const items[4], int n, int sel)
{
    static const int row_y[4] = { 142, 160, 178, 196 };
    char buf[64];
    int i;

    if (!dl || !t || !items || n <= 0) return;
    if (n > 4) n = 4;
    if (sel < 0) sel = 0;
    if (sel >= n) sel = n - 1;
    for (i = 0; i < n; i++) {
        const char *s = items[i];
        int y = row_y[i];

        if (!s || !s[0]) continue;
        ui_mode_copy_fit(buf, (int)sizeof buf, s,
                         i == sel ? UI_FONT_BT_13 : UI_FONT_BT_11,
                         UI_MODE_RIGHT - UI_MODE_X - 16);
        if (i == sel) {
            gfx_rect(dl, UI_MODE_X - 4, y - 4, UI_MODE_RIGHT, y + 13,
                     t->ink, UI_ROLE_INK);
            gfx_text(dl, UI_MODE_X, y, UI_FONT_BT_13, t->onInk, buf,
                     UI_ROLE_ON_INK);
        } else {
            gfx_text(dl, UI_MODE_X, y, UI_FONT_BT_11, t->grey, buf,
                     UI_ROLE_GREY);
        }
    }
}

void ui_mode_neighbours(ui_dl_t *dl, const ui_theme_t *t,
                        const ui_mode_row_t prev[2], const ui_mode_row_t next[2])
{
    static const int row_y[4] = { 141, 156, 178, 195 };
    static const int row_font[4] = {
        UI_FONT_BT_9, UI_FONT_BT_11, UI_FONT_BT_11, UI_FONT_BT_9
    };
    char buf[64];
    int i;

    if (!dl || !t) return;
    gfx_rect(dl, UI_MODE_X, 173, UI_MODE_RIGHT, 174, t->faint, UI_ROLE_FAINT);

    for (i = 0; i < 4; i++) {
        const ui_mode_row_t *r = (i < 2)
            ? (prev ? &prev[i] : NULL)
            : (next ? &next[i - 2] : NULL);
        int font = row_font[i];
        int val_w = 0;
        int name_max = UI_MODE_RIGHT - UI_MODE_X;
        uint32_t vcol = (i == 1 || i == 2) ? t->ink : t->grey;
        ui_role_t vrole = (i == 1 || i == 2) ? UI_ROLE_INK : UI_ROLE_GREY;

        if (!r || !r->name || !r->name[0]) continue;
        if (r->value && r->value[0]) {
            ui_mode_copy_fit(buf, (int)sizeof(buf), r->value, font,
                             (UI_MODE_RIGHT - UI_MODE_X) / 2);
            val_w = gfx_text_w(font, buf);
            gfx_text(dl, UI_MODE_RIGHT - val_w, row_y[i], font, vcol, buf, vrole);
            name_max = (UI_MODE_RIGHT - val_w - 8) - UI_MODE_X;
        }
        if (name_max > 8) {
            ui_mode_copy_fit(buf, (int)sizeof(buf), r->name, font, name_max);
            gfx_text(dl, UI_MODE_X, row_y[i], font, t->grey, buf, UI_ROLE_GREY);
        }
    }
}

void ui_mode_cells(ui_dl_t *dl, const ui_theme_t *t,
                   const ui_mode_cell_t *cells, int count)
{
    static const int val_fonts[1] = {
        UI_FONT_BT_13
    };
    char buf[64];
    int col_w;
    int i;

    if (!dl || !t || !cells || count <= 0) return;
    if (count > 4) count = 4;
    col_w = (UI_MODE_RIGHT - UI_MODE_X) / count;

    for (i = 0; i < count; i++) {
        int cx = UI_MODE_X + i * col_w;
        int max_w = col_w - 6;
        const char *val = cells[i].value;
        const char *name = cells[i].name;

        if (val && val[0]) {
            draw_fitted_value(dl, t, val_fonts, 1, val, cells[i].unit,
                              UI_FONT_BT_8, 6, cx, cx, cx + max_w,
                              8, 174, 1, cells[i].selected);
        }
        if (name && name[0]) {
            int nw;
            ui_mode_copy_fit(buf, (int)sizeof(buf), name, UI_FONT_BT_9, max_w - 4);
            nw = gfx_text_w(UI_FONT_BT_9, buf);
            if (cells[i].active) {
                gfx_rect(dl, cx - 2, 183, cx + nw + 4, 197, t->ink, UI_ROLE_INK);
                gfx_text(dl, cx + 1, 184, UI_FONT_BT_9, t->onInk, buf, UI_ROLE_ON_INK);
            } else {
                gfx_text(dl, cx, 184, UI_FONT_BT_9, t->grey, buf, UI_ROLE_GREY);
            }
        }
    }
}

void ui_mode_value_page(ui_dl_t *dl, const ui_theme_t *t,
                        const ui_mode_cell_t *cells, int count, int selected)
{
    ui_mode_cell_t tmp[4];
    int i;

    if (!dl || !t || !cells || count <= 0) return;
    if (count > 4) count = 4;
    if (selected < 0 || selected >= count) selected = 0;
    for (i = 0; i < count; i++) {
        tmp[i] = cells[i];
        tmp[i].selected = (i == selected);
        tmp[i].active = (i == selected);
    }
    ui_mode_cells(dl, t, tmp, count);
}

void ui_mode_choice(ui_dl_t *dl, const ui_theme_t *t, const char *title,
                    const char *const *labels, int count, int selected)
{
    ui_mode_cell_t cells[3];
    char ctx[64];
    int idx[3];
    int n = 0;

    if (!dl || !t || !title || !labels || count <= 0) return;
    selected = ui_mode_clamp(selected, 0, count - 1);
    ui_snprintf(ctx, sizeof ctx, "%02d / %02d · TURN PICKS · PUSH OK",
                selected + 1, count);
    ui_mode_hero(dl, t, labels[selected], NULL, title, ctx);
    idx[n++] = selected > 0 ? selected - 1 : count - 1;
    idx[n++] = selected;
    idx[n++] = (selected + 1) % count;
    for (int i = 0; i < 3; i++) {
        cells[i].name = i == 1 ? "SELECT" : (i == 0 ? "PREV" : "NEXT");
        cells[i].value = labels[idx[i]];
        cells[i].unit = "";
        cells[i].active = i == 1;
        cells[i].selected = 0;
    }
    ui_mode_cells(dl, t, cells, 3);
    ui_mode_hint(dl, t, 224, "TURN PICKS  PUSH OK  A/B CANCEL");
}

void ui_mode_choice_list(ui_dl_t *dl, const ui_theme_t *t, const char *title,
                         const char *pos_str, const char *const items[4],
                         int active_slot)
{
    static const int row_y[4] = { 62, 96, 130, 164 };
    char buf[64];
    int i;

    if (!dl || !t) return;
    gfx_rect(dl, 8, 28, 312, 214, t->paper, UI_ROLE_PAPER);
    if (title && title[0]) {
        ui_mode_copy_fit(buf, (int)sizeof(buf), title, UI_FONT_BT_9, 200);
        gfx_text(dl, UI_MODE_X, 34, UI_FONT_BT_9, t->grey, buf, UI_ROLE_GREY);
    }
    if (pos_str && pos_str[0]) {
        int pw;
        ui_mode_copy_fit(buf, (int)sizeof(buf), pos_str, UI_FONT_BT_9, 88);
        pw = gfx_text_w(UI_FONT_BT_9, buf);
        gfx_text(dl, UI_MODE_RIGHT - pw, 34, UI_FONT_BT_9, t->grey, buf, UI_ROLE_GREY);
    }
    ui_mode_rule(dl, t, 48);

    for (i = 0; i < 4; i++) {
        int y = row_y[i];
        int is_sel = (i == active_slot);
        if (!items || !items[i] || !items[i][0]) continue;
        if (is_sel)
            gfx_rect(dl, UI_MODE_X, y - 4, UI_MODE_RIGHT, y + 20, t->ink, UI_ROLE_INK);
        ui_mode_copy_fit(buf, (int)sizeof(buf), items[i],
                         is_sel ? UI_FONT_BT_13 : UI_FONT_BT_11,
                         UI_MODE_RIGHT - UI_MODE_X - 16);
        gfx_text(dl, UI_MODE_X + 8, is_sel ? (y + 1) : (y + 2),
                 is_sel ? UI_FONT_BT_13 : UI_FONT_BT_11,
                 is_sel ? t->onInk : t->grey, buf,
                 is_sel ? UI_ROLE_ON_INK : UI_ROLE_GREY);
    }
}

/* --- Rotary-dial tile (the one place every knob board draws a cell) -----
 * Mock-up look: the parameter label centred at the top (small light grey,
 * uppercase), a small hairline 270-degree arc gauge in the middle with clear
 * space around it -- a dark grey track arc plus a soft light-grey value arc
 * of the same 1 px stroke from the minimum end to the current value, with a
 * 1 px round dot at the start/end of the value arc -- and the value text
 * centred at the bottom.  Cells are dark rounded tiles on the dark panel;
 * unused cells show an empty dark tile.  Black and white only: no accent
 * colours.
 *
 * The arc points come from the deterministic fast_sinf/fast_cosf LUTs
 * (rt/fastmath.h), so the PC twin and the board build the same display
 * list.  EVE budget: a full 15-dial page must stay far below the 2048-word
 * RAM_DL, so the ring is 13 points (22.5 degrees per segment, visually the
 * same hairline at r = 6..9 px), the rounded-corner erases are only drawn
 * on the selected tile (the only place the eye sees them: faint-on-panel
 * corners are invisible), and the value arc is a prefix of the same
 * points.  Measured: a 15-dial page is ~1300 DL words (~5.2 KB) with the
 * takeover overlay on top, against the 1900-word frame budget in
 * ui/backend_hal.c. */

#define KNOB_ARC_PTS 13
#define KNOB_ARC_A0   2.35619449f   /* 135 degrees: the minimum end */
#define KNOB_ARC_SWEEP 4.71238898f  /* 270 degrees, clockwise on screen */

static const int8_t k_knob_arc_r6[KNOB_ARC_PTS][2] = {
    {  -4,   4 }, {  -6,   2 }, {  -6,   0 }, {  -6,  -2 },
    {  -4,  -4 }, {  -2,  -6 }, {   0,  -6 }, {   2,  -6 },
    {   4,  -4 }, {   6,  -2 }, {   6,   0 }, {   6,   2 },
    {   4,   4 },
};
static const int8_t k_knob_arc_r7[KNOB_ARC_PTS][2] = {
    {  -5,   5 }, {  -6,   3 }, {  -7,   0 }, {  -6,  -3 },
    {  -5,  -5 }, {  -3,  -6 }, {   0,  -7 }, {   3,  -6 },
    {   5,  -5 }, {   6,  -3 }, {   7,   0 }, {   6,   3 },
    {   5,   5 },
};
static const int8_t k_knob_arc_r9[KNOB_ARC_PTS][2] = {
    {  -6,   6 }, {  -8,   3 }, {  -9,   0 }, {  -8,  -3 },
    {  -6,  -6 }, {  -3,  -8 }, {   0,  -9 }, {   3,  -8 },
    {   6,  -6 }, {   8,  -3 }, {   9,   0 }, {   8,   3 },
    {   6,   6 },
};

/* The arc's integer points: theta_i = A0 + i/(N-1) * SWEEP, y-down screen
 * coordinates, so the ring opens at the bottom. */
static void knob_arc_pts(int cx, int cy, int r, int n, int xy[])
{
    const int8_t (*lut)[2] = NULL;
    int i;

    if (n == KNOB_ARC_PTS) {
        if (r == 6) lut = k_knob_arc_r6;
        else if (r == 7) lut = k_knob_arc_r7;
        else if (r == 9) lut = k_knob_arc_r9;
    }
    if (lut) {
        for (i = 0; i < KNOB_ARC_PTS; i++) {
            xy[i * 2] = cx + lut[i][0];
            xy[i * 2 + 1] = cy + lut[i][1];
        }
        return;
    }
    for (i = 0; i < n; i++) {
        float a = KNOB_ARC_A0 +
                  KNOB_ARC_SWEEP * (float)i / (float)(KNOB_ARC_PTS - 1);
        xy[i * 2] = cx + (int)gfx_lroundf(fast_cosf(a) * (float)r);
        xy[i * 2 + 1] = cy + (int)gfx_lroundf(fast_sinf(a) * (float)r);
    }
}

/* A small round dot: a 1-pixel strip with round caps, on the exact arc
 * point (a zero-length strip is not guaranteed to rasterise on EVE, so the
 * second point steps 1 px in x). */
static void knob_dot(ui_dl_t *dl, int x, int y, int width_16th,
                     uint32_t rgb, ui_role_t role)
{
    int xy[4] = { x, y, x + 1, y };

    gfx_strip(dl, xy, 2, width_16th, rgb, role);
}

static void knob_cell_draw(ui_dl_t *dl, const ui_theme_t *t, int k,
                           const ui_knob_slot_t *slot, int x0, int y0, int cw,
                           int ch, int selected, int draw_bg)
{
    char buf[16];
    int x1 = x0 + cw;
    int y1 = y0 + ch;
    int mapped = slot && slot->mapped;
    int fixed = mapped && (k == 0 || k == 5);
    int has_dial = slot && (mapped || fixed);
    uint32_t lbl_col = selected ? t->ink : t->softInk;
    ui_role_t lbl_role = selected ? UI_ROLE_INK : UI_ROLE_GREY;
    int r, ring_w, dot_w;
    int cx = x0 + cw / 2;
    int cy = y0 + 14 + (ch - 28) / 2;
    int xy[KNOB_ARC_PTS * 2];

    /* The tile: dark and rounded (3 px corners erased back to the panel).
     * Selected cells get a 1 px ink border instead of the old full-ink
     * takeover, so the dial stays the star.  When called from the board
     * loops, unselected backgrounds are emitted in one batched rect pass
     * beforehand so backend_hal.c packs all 14 rects into a single BEGIN. */
    if (selected) {
        gfx_rect(dl, x0, y0, x1, y1, t->ink, UI_ROLE_INK);
        gfx_rect(dl, x0 + 1, y0 + 1, x1 - 1, y1 - 1, t->faint, UI_ROLE_FAINT);
        gfx_rect(dl, x0, y0, x0 + 2, y0 + 2, t->paper, UI_ROLE_PAPER);
        gfx_rect(dl, x1 - 2, y0, x1, y0 + 2, t->paper, UI_ROLE_PAPER);
        gfx_rect(dl, x0, y1 - 2, x0 + 2, y1, t->paper, UI_ROLE_PAPER);
        gfx_rect(dl, x1 - 2, y1 - 2, x1, y1, t->paper, UI_ROLE_PAPER);
    } else if (draw_bg) {
        gfx_rect(dl, x0, y0, x1, y1, t->faint, UI_ROLE_FAINT);
    }

    if (!has_dial) {
        /* Unpopulated FX slots carry a dimmed em dash; every other blank
         * cell keeps its old empty tile (value "-"). */
        if (slot && slot->value[0] && strcmp(slot->value, "-") != 0) {
            ui_mode_copy_fit(buf, (int)sizeof(buf), slot->value,
                             UI_FONT_BT_9, cw - 6);
            gfx_text_box(dl, x0 + 3, y1 - 13, cw - 6, 10, UI_ALIGN_CENTER,
                         UI_FONT_BT_9, t->softInk, buf, UI_ROLE_GREY);
        }
        return;
    }

    /* Label centred at the top, value centred at the bottom. */
    ui_mode_copy_fit(buf, (int)sizeof(buf),
                     (slot->label[0]) ? slot->label : "-", UI_FONT_BT_8,
                     cw - 6);
    gfx_text_box(dl, x0 + 3, y0 + 3, cw - 6, 10, UI_ALIGN_CENTER,
                 UI_FONT_BT_8, lbl_col, buf, lbl_role);
    ui_mode_copy_fit(buf, (int)sizeof(buf),
                     (slot->value[0]) ? slot->value : "-", UI_FONT_BT_9,
                     cw - 6);
    gfx_text_box(dl, x0 + 3, y1 - 13, cw - 6, 10, UI_ALIGN_CENTER,
                 UI_FONT_BT_9, lbl_col, buf, lbl_role);

    /* The gauge ring: small and thin, centred in the band the label and
     * value leave free.  Split track/value at m-1 so we never overdraw the
     * covered part of the track (ui-13, saves ~90-180 RAM_DL words/frame). */
    if (ch >= 48) {
        r = 9; ring_w = 16;
    } else if (ch >= 40) {
        r = 7; ring_w = 16;
    } else {
        r = 6; ring_w = 16;
    }
    dot_w = 16;
    knob_arc_pts(cx, cy, r, KNOB_ARC_PTS, xy);

    if (mapped) {
        float n = ui_mode_clampf(slot->norm, 0.0f, 1.0f);
        int m = 1 + (int)(n * (float)(KNOB_ARC_PTS - 1) + 0.5f);

        if (m < 2) m = 2;
        if (m > KNOB_ARC_PTS) m = KNOB_ARC_PTS;
        if (m < KNOB_ARC_PTS)
            gfx_strip(dl, &xy[(m - 1) * 2], KNOB_ARC_PTS - m + 1, ring_w,
                      t->deepInk, UI_ROLE_SPLIT);
        gfx_strip(dl, xy, m, dot_w, t->softInk, UI_ROLE_GREY);
    } else {
        gfx_strip(dl, xy, KNOB_ARC_PTS, ring_w, t->deepInk, UI_ROLE_SPLIT);
    }
    if (slot->has_ghost) {
        float gn = ui_mode_clampf(slot->ghost_norm, 0.0f, 1.0f);
        float a = KNOB_ARC_A0 + KNOB_ARC_SWEEP * gn;

        knob_dot(dl, cx + (int)gfx_lroundf(fast_cosf(a) * (float)r),
                 cy + (int)gfx_lroundf(fast_sinf(a) * (float)r),
                 32, t->red, UI_ROLE_NOW);
    }
}

void ui_mode_knob_cell_(ui_dl_t *dl, const ui_theme_t *t, int k,
                        const ui_knob_slot_t *slot, int x0, int y0, int cw,
                        int ch, int selected, int compact)
{
    (void)compact;
    knob_cell_draw(dl, t, k, slot, x0, y0, cw, ch, selected, 1);
}

/* The board: the mock-up's own header row (bank/section left in white, the
 * selected parameter's note right) and the 15 dial tiles at the physical
 * knob positions.  The Big Type hero is gone: the dials are the star, and
 * the active cell's value already shows in its tile.  The firmware header
 * above still carries the screen name, the engine and the A/B button
 * indicator marks at the left edge, and the PREV PLAY NEXT footer is drawn
 * by the caller. */
void ui_mode_knob_board(ui_dl_t *dl, const ui_theme_t *t,
                        const ui_knob_slot_t slots[15], int active_knob,
                        const char *hero_context, const char *hint)
{
    ui_mode_knob_board_rows(dl, t, slots, active_knob, hero_context, hint, 3);
}

void ui_mode_knob_board_rows(ui_dl_t *dl, const ui_theme_t *t,
                             const ui_knob_slot_t slots[15], int active_knob,
                             const char *hero_context, const char *hint,
                             int rows)
{
    if (rows < 1) rows = 1;
    if (rows > 3) rows = 3;
    ui_mode_knob_board_band(dl, t, slots, active_knob, hero_context, hint,
                            0, rows - 1);
}

static ui_knob_slot_t *s_cap_slot;
static int8_t s_cap_knob = -1;
static uint8_t s_cap_hit;

void ui_mode_knob_capture_begin(int knob, ui_knob_slot_t *out)
{
    s_cap_knob = (out && knob >= 0 && knob < 15) ? (int8_t)knob : -1;
    s_cap_slot = out;
    s_cap_hit = 0;
}

int ui_mode_knob_capture_take(void)
{
    int hit = (int)s_cap_hit;

    s_cap_knob = -1;
    s_cap_slot = NULL;
    s_cap_hit = 0;
    return hit;
}

void ui_mode_knob_board_band(ui_dl_t *dl, const ui_theme_t *t,
                             const ui_knob_slot_t slots[15], int active_knob,
                             const char *hero_context, const char *hint,
                             int first_row, int last_row)
{
    const ui_knob_slot_t *act =
        (slots && active_knob >= 0 && active_knob < 15)
        ? &slots[active_knob] : NULL;
    char buf[48];
    int k;

    if (!dl || !t || !slots) return;
    if (s_cap_slot && s_cap_knob >= 0 && s_cap_knob < 15) {
        *s_cap_slot = slots[s_cap_knob];
        s_cap_hit = 1;
    }

    if (hero_context && hero_context[0]) {
        ui_mode_copy_fit(buf, (int)sizeof(buf), hero_context,
                         UI_FONT_BT_11, 120);
        gfx_text(dl, UI_MODE_X, 34, UI_FONT_BT_11, t->ink, buf,
                 UI_ROLE_INK);
    }
    if (act && act->has_ghost) {
        int gp = ui_mode_clamp((int)(act->ghost_norm * 100.0f + 0.5f), 0, 100);
        char pbuf[20];
        int pw;

        ui_snprintf(pbuf, sizeof pbuf, "PICKUP %02d%%", gp);
        pw = gfx_text_w(UI_FONT_BT_9, pbuf);
        gfx_text(dl, UI_MODE_RIGHT - pw, 35, UI_FONT_BT_9, t->red, pbuf,
                 UI_ROLE_NOW);
    } else if (act) {
        ui_snprintf(buf, (int)sizeof(buf), "%s  %s",
                    (act->label[0]) ? act->label : "-",
                    (act->value[0]) ? act->value : "-");
        ui_mode_copy_fit(buf, (int)sizeof(buf), buf, UI_FONT_BT_9, 150);
        {
            int cw = gfx_text_w(UI_FONT_BT_9, buf);
            gfx_text(dl, UI_MODE_RIGHT - cw, 35, UI_FONT_BT_9, t->grey, buf,
                     UI_ROLE_GREY);
        }
    }
    ui_mode_rule(dl, t, 46);

    if (first_row < 0) first_row = 0;
    if (last_row > 2) last_row = 2;
    /* Pass 1: emit all unselected tile backgrounds contiguously so
     * backend_hal.c batches them into one BEGIN(RECTS) (ui-13). */
    for (k = first_row * 5; k <= last_row * 5 + 4; k++) {
        if (k == active_knob) continue;
        int x0 = 6 + (k % 5) * 62;
        int y0 = 50 + (k / 5) * 55;
        gfx_rect(dl, x0, y0, x0 + 59, y0 + 52, t->faint, UI_ROLE_FAINT);
    }
    for (k = first_row * 5; k <= last_row * 5 + 4; k++) {
        knob_cell_draw(dl, t, k, &slots[k],
                       6 + (k % 5) * 62, 50 + (k / 5) * 55, 59, 52,
                       k == active_knob, 0);
    }
    if (hint && hint[0]) ui_mode_hint(dl, t, 224, hint);
}

void ui_mode_knob_overlay(ui_dl_t *dl, const ui_theme_t *t,
                          const ui_knob_slot_t slots[15], int active_knob,
                          int show_hero, int shift_held,
                          const char *hero_unit, const char *hero_context)
{
    int k;

    (void)hero_unit;
    if (!dl || !t || !slots) return;

    if (show_hero) {
        ui_mode_knob_board(dl, t, slots, active_knob, hero_context,
                           shift_held ? "SHIFT 10%  TURN TO EDIT"
                                      : "TURN TO EDIT  SHIFT 10%");
        return;
    }
    for (k = 0; k < 15; k++) {
        if (k == active_knob) continue;
        int x0 = 6 + (k % 5) * 62;
        int y0 = 30 + (k / 5) * 58;
        gfx_rect(dl, x0, y0, x0 + 59, y0 + 54, t->faint, UI_ROLE_FAINT);
    }
    for (k = 0; k < 15; k++) {
        knob_cell_draw(dl, t, k, &slots[k],
                       6 + (k % 5) * 62, 30 + (k / 5) * 58, 59, 54,
                       k == active_knob, 0);
    }
    ui_mode_hint(dl, t, 224,
                 shift_held ? "KNOB MAP  SHIFT LAYER 10%"
                            : "KNOB MAP  PRIMARY LAYER  SHIFT 10%");
}
