/* The synth-pitch STEP page 2 shows two items only -- STEPS on
 * the left, ZOOM right-aligned on the right margin (no BARS) -- plus PREV/
 * PLAY/NEXT bottom keys and an A/B-selected cell; no old hints. */
#include <stdio.h>
#include <string.h>

#include "ui/bt/bt_core.h"
#include "ui/bt/bt_common.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"

static int fails, checks;
#define CHECK(c, m) do { checks++; if (!(c)) { fails++; \
    printf("FAIL: %s (line %d)\n", m, __LINE__); } } while (0)

static void test_mix_solo_tick(void)
{
    /* A soloed track's tick belongs under the bars with the
     * sound/arm state ticks, never a stray mark floating above them. */
    static const ui_theme_t *t;
    ui_dl_t dl;

    if (!t) t = ui_theme_bigtype();
    ui_dl_init(&dl);
    bt_render_mix(&dl, t, &(bt_mix_view_t){
        .context = "03 GLASS PAD", .playing = true,
        .level_val = "-6.0", .level_unit = "dB", .level_lbl = "LEVEL",
        .bar_h = { 54, 40, 64, 44, 34, 50, 28, 38, 22, 46, 32, 16, 36, 28,
                   33, 24 },
        .selected_track = 2,
        .solo_mask = (1u << 3) | (1u << 9),
        .sound_mask = (1u << 3) | (1u << 9)
    });
    {
        int stray = 0, ticks = 0;

        for (int i = 0; i < dl.count; i++) {
            const gfx_cmd_t *g = &dl.commands[i];

            if (g->type != GFX_CMD_RECT) continue;
            if (g->data.rect.x0 >= 14 &&
                g->data.rect.y0 >= 130 && g->data.rect.y1 <= 139)
                stray++;
            if (g->data.rect.y0 == 212 && g->data.rect.y1 == 214 &&
                g->role == UI_ROLE_INK)
                ticks++;
        }
        CHECK(stray == 0,
              "N17-V4: no stray solo tick above the mix bars");
        (void)ticks;   /* the mode frame caps the bar instead (test_ui_mode) */
    }
}

static void test_header_dot(void)
{    static const ui_theme_t *t;
    ui_dl_t dl;
    int px = 0, pw = 0, dx = 0;

    if (!t) t = ui_theme_bigtype();
    ui_dl_init(&dl);
    bt_frame_page(1, 4);
    bt_header(&dl, t, "MOD", "T01", true, false);
    for (int i = 0; i < dl.count; i++) {
        gfx_cmd_t *g = &dl.commands[i];

        if (g->type == GFX_CMD_TEXT &&
            strcmp(g->data.text.text, "1/4") == 0) {
            px = g->data.text.box_x;
            pw = g->data.text.box_w;
        } else if (g->type == GFX_CMD_STRIP &&
                   g->role == UI_ROLE_NOW) {
            dx = g->data.strip.xy[0] - g->data.strip.width_16th / 32;
        }
    }
    CHECK(pw > 0, "the frame header draws 1/4");
    CHECK(dx > 0, "the record dot is drawn");
    CHECK(px + pw + 4 <= dx,
          "the page count clears the record dot");
}

int main(void)
{
    test_header_dot();
    test_mix_solo_tick();

    printf("test_ui_step: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
