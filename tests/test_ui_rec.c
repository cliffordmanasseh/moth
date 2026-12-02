/* REC armed is a shared header mark, not the REC view's secret.
 * Arming live rec or STEP REC (the REC pad on any screen) used to
 * write "REC LIVE" into g_status, a string no Big Type screen
 * ever draws, so nothing on screen changed.  ui_build() now calls
 * bt_rec_mark() once per frame and bt_header draws a red REC + corner dot
 * (hollow while armed, filled while recording) on every screen. */
#include <stdio.h>
#include <string.h>

#include "ui/bt/bt_common.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"

static int fails, checks;
#define CHECK(c, m) do { checks++; if (!(c)) { fails++; \
    printf("FAIL: %s (line %d)\n", m, __LINE__); } } while (0)

static void render(ui_dl_t *dl)
{
    static const ui_theme_t *t;

    if (!t) t = ui_theme_bigtype();
    ui_dl_init(dl);
    ui_frame_begin(dl, t);
    bt_header(dl, t, "SOUND", "T01 · SUB", false, false);
}

static void render_named(ui_dl_t *dl, const char *left, const char *ctx)
{
    static const ui_theme_t *t;

    if (!t) t = ui_theme_bigtype();
    ui_dl_init(dl);
    ui_frame_begin(dl, t);
    bt_header(dl, t, left, ctx, false, false);
}

/* Every header text must end left of the corner mark (x 270) -- the mark is
 * drawn on top of the header, so a long screen name must not run under it. */
static int header_clears_mark(ui_dl_t *dl)
{
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *g = &dl->commands[i];
        int x1;

        if (g->type != GFX_CMD_TEXT || g->data.text.y >= 24) continue;
        if (strcmp(g->data.text.text, "REC") == 0) continue;  /* the mark */
        x1 = g->data.text.x + gfx_text_w(g->data.text.font,
                                         g->data.text.text);
        if (x1 > 270) return 0;
    }
    return 1;
}

static int has(ui_dl_t *dl, const char *s)
{
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *g = &dl->commands[i];

        if (g->type == GFX_CMD_TEXT && strcmp(g->data.text.text, s) == 0)
            return 1;
    }
    return 0;
}

static int corner_rec(ui_dl_t *dl, int *y_top)
{
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *g = &dl->commands[i];

        if (g->type != GFX_CMD_TEXT) continue;
        if (strcmp(g->data.text.text, "REC") != 0) continue;
        if (g->role != UI_ROLE_NOW) continue;
        if (g->data.text.x < 270 || g->data.text.y > 6) continue;
        if (y_top) *y_top = g->data.text.y;
        return 1;
    }
    return 0;
}

static int has_strip(ui_dl_t *dl, int n_points, ui_role_t role)
{
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *g = &dl->commands[i];

        if (g->type != GFX_CMD_STRIP || g->role != role) continue;
        if (g->data.strip.count == n_points) return 1;
    }
    return 0;
}

int main(void)
{
    ui_dl_t dl;
    int y_top = -1;

    bt_rec_mark(false, false);
    render(&dl);
    CHECK(!corner_rec(&dl, NULL),
          "rec off: the header carries no REC mark");

    bt_rec_mark(true, false);
    render(&dl);
    CHECK(corner_rec(&dl, &y_top),
          "O3: REC armed draws in the top-right header corner");
    CHECK(y_top >= 0 && y_top <= 4,
          "the REC mark sits above the header baseline");
    CHECK(has_strip(&dl, 13, UI_ROLE_NOW) && !has_strip(&dl, 2, UI_ROLE_NOW),
          "armed and not recording: hollow ring, no filled dot");

    bt_rec_mark(true, true);
    render(&dl);
    CHECK(corner_rec(&dl, NULL),
          "O4: while recording the REC mark stays up");
    CHECK(has_strip(&dl, 2, UI_ROLE_NOW),
          "recording: the dot is filled");
    CHECK(has(&dl, "SOUND") && has(&dl, "T01 · SUB"),
          "the header still names the screen behind the mark");

    bt_rec_mark(false, false);
    render(&dl);
    CHECK(!corner_rec(&dl, NULL) && !has_strip(&dl, 13, UI_ROLE_NOW) &&
          !has_strip(&dl, 2, UI_ROLE_NOW),
          "disarming clears the mark");

    /* Count-in: the old full-screen REC view is gone.  Every screen keeps
     * its page and bt_header swaps the context for the beats left, so
     * STEP, AUTOM, GEN and SESSION (own contexts) all show it too. */
    {
        static const struct { const char *left, *ctx; } pages[] = {
            { "STEP", "T01  \xc2\xb7  LANE" },
            { "AUTOM", "T01" },
            { "SONG", "// SONG - S001" },
            { "REC SET", "T16" }
        };

        bt_rec_mark(true, false);
        for (unsigned i = 0; i < sizeof pages / sizeof pages[0]; i++) {
            bt_count_in_mark(8u);
            render_named(&dl, pages[i].left, pages[i].ctx);
            CHECK(has(&dl, pages[i].left) && has(&dl, "COUNT-IN 8"),
                  "count-in: the page name stays, the header shows beats left");
            CHECK(!has(&dl, pages[i].ctx),
                  "count-in: the page context yields to the count");
            CHECK(header_clears_mark(&dl) && corner_rec(&dl, NULL),
                  "count-in text stays clear of the REC corner mark");
            bt_count_in_mark(0u);
            render_named(&dl, pages[i].left, pages[i].ctx);
            CHECK(has(&dl, pages[i].ctx) && !has(&dl, "COUNT-IN 8"),
                  "count-in over: the page context comes back");
        }
        bt_rec_mark(false, false);
    }

    /* The shared footer shows only the three transport keys: no undo/redo
     * legend (removed when the footer was simplified). */
    {
        ui_dl_t fdl;
        static const ui_theme_t *t;
        int sh_text = 0;

        if (!t) t = ui_theme_bigtype();
        ui_dl_init(&fdl);
        bt_keys(&fdl, t, true, false, NULL, NULL, NULL,
                false, false, false, false);
        CHECK(has(&fdl, "PREV") && has(&fdl, "PLAY") && has(&fdl, "NEXT"),
              "the three transport keys stay on the footer");
        for (int i = 0; i < fdl.count; i++) {
            const gfx_cmd_t *g = &fdl.commands[i];

            if (g->type == GFX_CMD_TEXT &&
                strncmp(g->data.text.text, "SH+", 3) == 0)
                sh_text++;
        }
        CHECK(sh_text == 0, "the footer carries no SH+ undo/redo legend");
    }

    /* While playing the middle word is STOP, and the shared footer clears
     * any page-specific bottom hint before it draws. */
    {
        ui_dl_t fdl;
        const ui_theme_t *t = ui_theme_bigtype();
        int covered = 0;

        ui_dl_init(&fdl);
        bt_header(&fdl, t, "SONG", "// SONG - S001", true, false);
        bt_text(&fdl, 10, 232, UI_FONT_BT_9, t->ink, "A/B ROW", 0,
                UI_ROLE_INK);
        bt_footer(&fdl, t);
        CHECK(has(&fdl, "STOP") && has(&fdl, "PREV") && has(&fdl, "NEXT"),
              "the playing footer says PREV / STOP / NEXT");
        CHECK(!has(&fdl, "PLAY"), "no PLAY word while the transport runs");
        for (int i = 0; i < fdl.count; i++) {
            const gfx_cmd_t *g = &fdl.commands[i];

            if (g->type == GFX_CMD_RECT && g->role == UI_ROLE_PAPER &&
                g->data.rect.y0 <= 220 &&
                g->data.rect.y1 >= UI_SCREEN_H)
                covered = 1;
        }
        CHECK(covered, "the footer clears the bottom strip first");
        bt_header(&fdl, t, "", "", false, false);
    }

    /* The mark is one shared call site (ui_build -> bt_rec_mark -> header).
     * Arm it and draw the header of eight screens: the red REC corner mark
     * must be there every time, and no screen name may run under it. */
    {
        static const struct {
            const char *left;
            const char *ctx;
        } screens[] = {
            { "SOUND", "T01 \xc2\xb7 SUB" },
            { "STEP", "T01 \xc2\xb7 16/16" },
            { "MIX", "FIELD 3/9" },
            { "TRACK FX", "T01 \xc2\xb7 SENDS" },
            { "AUTOM", "T01 \xc2\xb7 L01" },
            { "GEN", "T01 \xc2\xb7 STEP PAT" },
            { "MOD", "DEST 9-16 OF 24" },
            { "SETTINGS", "SYSTEM" }
        };

        bt_rec_mark(true, true);
        for (unsigned i = 0; i < sizeof screens / sizeof screens[0]; i++) {
            render_named(&dl, screens[i].left, screens[i].ctx);
            CHECK(corner_rec(&dl, NULL),
                  "REC mark on every screen's header");
            CHECK(header_clears_mark(&dl),
                  "the screen name never runs under the REC mark");
        }
    }
    bt_rec_mark(false, false);

    printf("test_ui_rec: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
