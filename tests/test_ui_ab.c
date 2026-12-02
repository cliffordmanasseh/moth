/* On STEP and AUTOM the inverted cell follows A/B; NEXT/PREV only
 * page and leave the selection alone. */
#include <stdio.h>
#include <string.h>

#include "frame_nav.h"
#include "ui_mode.h"
#include "ui/bt/bt_core.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"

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

static void render_autom(ui_dl_t *dl, int sel, int lane_sel)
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
    v.vals[1] = "1/16";
    v.vals[2] = "OFF";
    v.vals[3] = "4 BARS";
    v.lbls[0] = "DEST";
    v.lbls[1] = "RES";
    v.lbls[2] = "MUTE";
    v.lbls[3] = "LENGTH";
    v.sel = sel;
    v.playhead_col = -1;
    ui_dl_init(dl);
    bt_render_autom(dl, t, &v);
}

int main(void)
{
    static const char *const autom_vals[5] = {
        "L03", "WAVE POS", "1/16", "OFF", "4 BARS"
    };
    ui_dl_t before, after;
    ui_role_t role;
    ui_ctx_t c;

    /* AUTOM: A/B visit LANE, DEST, RES, MUTE, LENGTH in order. */
    for (int sel = -1; sel < 4; sel++) {
        render_autom(&after, sel, sel < 0);
        CHECK(count_onink(&after, autom_vals, 5) == 1,
              "exactly one AUTOM value is inverted");
        if (sel < 0)
            CHECK(has(&after, "L03", &role) && role == UI_ROLE_ON_INK,
                  "AUTOM lane is inverted when selected");
        else if (sel == 0)
            CHECK(has(&after, "WAVE POS", &role) &&
                  role == UI_ROLE_ON_INK,
                  "AUTOM destination is inverted when selected");
        else if (sel == 2)
            CHECK(has(&after, "OFF", &role) && role == UI_ROLE_ON_INK,
                  "AUTOM shape is inverted when selected");
    }

    /* AUTOM: NEXT/PREV page, the inverted cell stays. */
    memset(&c, 0, sizeof c);
    c.step_pages = 3;
    c.hl = 2;
    render_autom(&before, c.hl - 1, 0);
    CHECK(has(&before, "1/16", &role) && role == UI_ROLE_ON_INK,
          "AUTOM starts on the selected value");
    CHECK(frame_page_step(FRAME_SCREEN_AUTOM, &c, 1) == 1 && c.page == 1,
          "AUTOM NEXT pages");
    CHECK(c.hl == 2, "AUTOM NEXT does not move the selection");
    render_autom(&after, c.hl - 1, 0);
    CHECK(has(&after, "1/16", &role) && role == UI_ROLE_ON_INK,
          "AUTOM NEXT leaves the inverted cell where it was");
    CHECK(count_onink(&after, autom_vals, 5) == 1,
          "AUTOM NEXT: exactly one value stays inverted");
    CHECK(frame_page_step(FRAME_SCREEN_AUTOM, &c, -1) == 1 && c.page == 0,
          "AUTOM PREV pages back");
    CHECK(c.hl == 2, "AUTOM PREV does not move the selection");

    printf("test_ui_ab: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
