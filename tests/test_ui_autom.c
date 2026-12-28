/* AUTOM Big Type has the lane hero, four named values
 * (destination in words, resolution, mute, length) and the same
 * white + underline highlight as every other Big Type screen. */
#include <stdio.h>
#include <string.h>

#include "ui/bt/bt_core.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"
#include "mapping.h"

static int fails, checks;
#define CHECK(c, m) do { checks++; if (!(c)) { fails++; \
    printf("FAIL: %s (line %d)\n", m, __LINE__); } } while (0)

static int has(ui_dl_t *dl, const char *s, ui_role_t *role)
{
    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type == GFX_CMD_TEXT &&
            strcmp(dl->commands[i].data.text.text, s) == 0) {
            if (role) *role = dl->commands[i].role;
            return 1;
        }
    }
    return 0;
}

static int count_onink(ui_dl_t *dl, const char *const *vals, int n)
{
    int c = 0;

    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type != GFX_CMD_TEXT ||
            dl->commands[i].role != UI_ROLE_ON_INK)
            continue;
        for (int k = 0; k < n; k++)
            if (strcmp(dl->commands[i].data.text.text, vals[k]) == 0) {
                c++;
                break;
            }
    }
    return c;
}

static int has_box(ui_dl_t *dl, int x0, int y1)
{
    for (int i = 0; i < dl->count; i++) {
        gfx_cmd_t *g = &dl->commands[i];

        if (g->type == GFX_CMD_RECT && g->role == UI_ROLE_INK &&
            g->data.rect.x0 == x0 && g->data.rect.y1 == y1)
            return 1;
    }
    return 0;
}

static int has_hint(ui_dl_t *dl)
{
    static const char *const bad[] = {
        "EMPTY", "1/46", "KNOB 1 EDIT", "TAP RAMPS", "0 EV",
        "LANE 1/4", "PUSH OPEN"
    };

    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type != GFX_CMD_TEXT) continue;
        for (unsigned k = 0; k < sizeof bad / sizeof bad[0]; k++)
            if (strstr(dl->commands[i].data.text.text, bad[k]))
                return 1;
    }
    return 0;
}


static int ab_marks(ui_dl_t *dl)
{
    int n = 0;

    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *g = &dl->commands[i];

        if (g->type != GFX_CMD_RECT || g->role != UI_ROLE_INK) continue;
        if (g->data.rect.x0 == 0 && g->data.rect.x1 == 3 &&
            ((g->data.rect.y0 == 44 && g->data.rect.y1 == 62) ||
             (g->data.rect.y0 == 182 && g->data.rect.y1 == 200)))
            n++;
    }
    return n;
}

static int hero_box_above_header(ui_dl_t *dl)
{
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *g = &dl->commands[i];

        if (g->type != GFX_CMD_RECT || g->role != UI_ROLE_INK) continue;
        if (g->data.rect.x0 >= 8 && g->data.rect.x0 <= 60 &&
            g->data.rect.y1 >= 60 && g->data.rect.y0 < 24)
            return 1;
    }
    return 0;
}

static int hero_font(ui_dl_t *dl, const char *s)
{
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *g = &dl->commands[i];

        if (g->type == GFX_CMD_TEXT && strcmp(g->data.text.text, s) == 0)
            return g->data.text.font;
    }
    return -1;
}

static int curve_span(ui_dl_t *dl)
{
    /* The three faint full-width grid lines bound the lane curve. */
    int top = -1, bot = -1;

    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *g = &dl->commands[i];

        if (g->type != GFX_CMD_LINE || g->role != UI_ROLE_FAINT) continue;
        if (g->data.line.y0 != g->data.line.y1) continue;
        if (g->data.line.x0 < 14 || g->data.line.x1 < 300) continue;
        if (top < 0 || g->data.line.y0 < top) top = g->data.line.y0;
        if (bot < 0 || g->data.line.y0 > bot) bot = g->data.line.y0;
    }
    return bot - top;
}

static void render_curve(ui_dl_t *dl, float pv)
{
    static const ui_theme_t *t;
    bt_autom_view_t v;

    if (!t) t = ui_theme_bigtype();
    memset(&v, 0, sizeof v);
    v.track_num = "AUTOM";
    v.context = "T01";
    v.lane_str = "L01";
    v.lane_lbl = "LANE";
    for (int c = 0; c < 16; c++)
        v.curve_h[c] = (uint8_t)composer_autom_curve_h(pv);
    ui_dl_init(dl);
    bt_render_autom(dl, t, &v);
}

/* The ink bar in column 0: (15, 179-h)..(31, 179). */
static int curve_bar_h(ui_dl_t *dl)
{
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *g = &dl->commands[i];

        if (g->type != GFX_CMD_RECT || g->role != UI_ROLE_INK) continue;
        if (g->data.rect.x0 != 15 || g->data.rect.y1 != 179) continue;
        return 179 - g->data.rect.y0;
    }
    return -1;
}

static void render(ui_dl_t *dl, int sel, int lane_sel)
{
    static const ui_theme_t *t;
    bt_autom_view_t v;

    if (!t) t = ui_theme_bigtype();
    memset(&v, 0, sizeof v);
    v.track_num = "AUTOM";
    v.context = "T01";
    v.lane_str = "L03";
    v.lane_lbl = "LANE";
    v.lane_sel = lane_sel != 0;
    v.vals[0] = "WAVE POS";
    v.vals[1] = "1/32";
    v.vals[2] = "OFF";
    v.vals[3] = "4 BARS";
    v.lbls[0] = "DEST";
    v.lbls[1] = "RES";
    v.lbls[2] = "BYPASS";
    v.lbls[3] = "LENGTH";
    v.sel = sel;
    v.playhead_col = -1;
    ui_dl_init(dl);
    bt_render_autom(dl, t, &v);
}

int main(void)
{
    ui_dl_t dl;
    ui_role_t role = UI_ROLE_FAINT;
    composer_ui_state_t st;

    render(&dl, 0, 1);
    CHECK(ab_marks(&dl) == 2, "N18: the A/B marks are drawn");
    CHECK(!hero_box_above_header(&dl),
          "S1: the LANE hero box stays below the header");
    render(&dl, 0, 0);
    CHECK(has(&dl, "AUTOM", NULL), "header names AUTOM");
    CHECK(has(&dl, "L03", NULL) && has(&dl, "LANE", NULL),
          "hero is the lane name");
    /* Space goes to function.  The old BT_72 hero ate y 24..117 (39 %
     * of the function area) while the curve was 48 px; the hero shrinks to
     * BT_40 and the curve grows to ~110 px. */
    CHECK(hero_font(&dl, "L03") == UI_FONT_BT_40,
          "A1: the lane hero is BT_40, not BT_72");
    CHECK(curve_span(&dl) >= 100,
          "A1: the lane curve is at least 100 px tall");
    CHECK(has(&dl, "WAVE POS", &role) && role == UI_ROLE_ON_INK,
          "destination is in words and black on the inverted cell");
    CHECK(has(&dl, "1/32", NULL) && has(&dl, "OFF", NULL) &&
          has(&dl, "4 BARS", NULL), "resolution, bypass and length are values");
    CHECK(has(&dl, "DEST", NULL) && has(&dl, "RES", NULL) &&
          has(&dl, "BYPASS", NULL) && has(&dl, "LENGTH", NULL),
          "every value has a label");
    CHECK(has_box(&dl, 12, 204), "the selected value box is white");
    {
        static const char *const vals[5] = {
            "L03", "WAVE POS", "1/32", "OFF", "4 BARS"
        };

        CHECK(count_onink(&dl, vals, 5) == 1,
              "exactly one value cell is inverted");
    }
    /* bt_footer() owns PREV/PLAY/NEXT at y>=220; bt_render_autom() keeps
     * its inverted label box strictly above it (ui-5). */
    CHECK(has_box(&dl, 12, 219) && !has_box(&dl, 12, 223),
          "selected label box stays above bt_footer (y<220)");
    CHECK(!has_hint(&dl), "no old hint text or destination index");

    render(&dl, -1, 1);
    CHECK(has(&dl, "LANE", &role) && role == UI_ROLE_ON_INK,
          "lane label is black on the inverted cell");
    CHECK(has(&dl, "L03", &role) && role == UI_ROLE_ON_INK,
          "the lane hero is inside the inverted cell");
    CHECK(has_box(&dl, 12, 69), "A1: the shrunk lane hero box is white");
    {
        static const char *const vals[5] = {
            "L03", "WAVE POS", "1/32", "OFF", "4 BARS"
        };

        CHECK(count_onink(&dl, vals, 5) == 1,
              "exactly one value cell is inverted");
    }
    CHECK(!has_box(&dl, 12, 208), "no bottom value is selected");

    render(&dl, 2, 0);
    CHECK(has(&dl, "OFF", &role) && role == UI_ROLE_ON_INK,
          "the encoder edits exactly the selected value");
    CHECK(has(&dl, "WAVE POS", &role) && role == UI_ROLE_INK,
          "unselected destination is a white value");
    {
        static const char *const vals[5] = {
            "L03", "WAVE POS", "1/32", "OFF", "4 BARS"
        };

        CHECK(count_onink(&dl, vals, 5) == 1,
              "exactly one value cell is inverted");
    }

    memset(&st, 0, sizeof st);
    st.mode = UI_MODE_AUTOM;
    CHECK(composer_nav_row_count(&st, 0) == 5,
          "AUTOM exposes the lane plus four values");
    CHECK(composer_nav_item_kind(&st, 0, 4) == COMPOSER_ITEM_NUMBER,
          "LENGTH is an editable number");

    /* App half: the value -> bar height map.  A full-scale lane event
     * must draw a bar of at least 100 px inside the 107 px band; the old
     * 48 px band would leave it at 48 and fail here. */
    CHECK(composer_autom_curve_h(1.0f) == 107,
          "A1: a full-scale value is 107 px");
    CHECK(composer_autom_curve_h(1.0f) - 4 >= 100,
          "A1: a full-scale bar keeps at least 100 px of curve");
    CHECK(composer_autom_curve_h(0.5f) >= 55 &&
          composer_autom_curve_h(0.5f) <= 57,
          "A1: half scale is about half the band");
    CHECK(composer_autom_curve_h(0.0f) == 4,
          "A1: a zero value is a 4 px stub");
    CHECK(composer_autom_curve_h(-0.2f) == 0 &&
          composer_autom_curve_h(2.0f) == 107,
          "A1: out-of-range values clamp (no bar below zero)");
    render_curve(&dl, 1.0f);
    CHECK(curve_bar_h(&dl) == 107,
          "A1: the drawn full-scale bar is 107 px, not a short stub");
    render_curve(&dl, 0.5f);
    CHECK(curve_bar_h(&dl) >= 55 && curve_bar_h(&dl) <= 57,
          "A1: the drawn half-scale bar is about half the band");

    printf("test_ui_autom: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
