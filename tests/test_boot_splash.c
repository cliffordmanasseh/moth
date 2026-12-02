/* Host test for apps/composer/core/boot_splash.c: layout fits the screen, colour
 * roles are valid, the bar grows with progress.  --shots DIR writes PPMs. */
#include "boot_splash.h"
#include "ui/backend_soft.h"
#include "ui/fonts.h"

#include <stdio.h>
#include <string.h>

static int g_fail, g_checks;
#define CHECK(c, m) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s: %s\n", #c, m); } } while (0)

static uint8_t fb[UI_FB_H][UI_FB_W][3];

static int lit_cols(int y)          /* ink pixels on a row (bar fill) */
{
    int n = 0;
    for (int x = 0; x < UI_FB_W; x++)
        if (fb[y][x][0] > 200 && fb[y][x][1] > 200 && fb[y][x][2] > 200) n++;
    return n;
}

typedef struct { int x0, y0, x1, y1; } bbox_t;

/* Bounding box of white (ink) or red pixels above the progress bar. */
static bbox_t find_box(int red)
{
    bbox_t b = { UI_FB_W, UI_FB_H, -1, -1 };
    for (int y = 0; y < 160; y++)
        for (int x = 0; x < UI_FB_W; x++) {
            const uint8_t *p = fb[y][x];
            int hit = red ? (p[0] > 200 && p[1] < 100 && p[2] < 100)
                          : (p[0] > 200 && p[1] > 200 && p[2] > 200);
            if (!hit) continue;
            if (x < b.x0) b.x0 = x;
            if (y < b.y0) b.y0 = y;
            if (x > b.x1) b.x1 = x;
            if (y > b.y1) b.y1 = y;
        }
    return b;
}

int main(int argc, char **argv)
{
    static ui_dl_t dl;
    const char *dir = (argc > 2 && strcmp(argv[1], "--shots") == 0) ? argv[2] : NULL;
    const ui_theme_t *t = ui_theme_bigtype();
    const int pcts[] = { 0, 45, 100 };
    const char *labels[] = { "STARTING", "SOUNDS", "READY" };
    int prev = -1;

    /* the wordmark plus the red dot must fit the width */
    int w = gfx_text_w(UI_FONT_BT_48, "MOTH") + 14;
    CHECK(w < UI_SCREEN_W - 16, "wordmark too wide");

    for (int i = 0; i < 3; i++) {
        const char *err = NULL;
        char path[256];

        ui_dl_init(&dl);
        boot_splash_draw(&dl, t, pcts[i], labels[i], "V0.1 BETA");
        CHECK(ui_dl_validate_roles(&dl, t, &err), err ? err : "roles");
        CHECK(ui_backend_soft_validate_guard(&dl, &err), err ? err : "guard");
        CHECK(ui_dl_eve_entries(&dl) < 400, "display list too big");
        ui_backend_soft_render(&dl, fb);
        int fill = lit_cols(171);
        CHECK(fill >= prev, "bar must grow");
        prev = fill;
        if (dir) {
            snprintf(path, sizeof path, "%s/boot_%03d.ppm", dir, pcts[i]);
            CHECK(ui_backend_soft_write_ppm(fb, path), "ppm");
        }
    }
    CHECK(prev >= 190, "bar full at 100 %");

    /* Font-free early frame: no text commands, no font ids, valid roles. */
    {
        const char *err = NULL;
        int has_text = 0;

        ui_dl_init(&dl);
        boot_splash_draw_early(&dl, t);
        CHECK(dl.count >= 3, "early frame draws background, dot, bar");
        CHECK(ui_dl_validate_roles(&dl, t, &err), err ? err : "early roles");
        CHECK(ui_backend_soft_validate_guard(&dl, &err), err ? err : "early guard");
        for (int j = 0; j < dl.count; j++) {
            gfx_cmd_type_t tp = dl.commands[j].type;
            if (tp == GFX_CMD_TEXT || tp == GFX_CMD_TEXT_HANDLE)
                has_text = 1;
        }
        CHECK(has_text == 0, "early frame has no text or font ids");
    }

    /* The red dot sits on the MOTH baseline, just right of the wordmark,
     * and does not move between the early frame and the full splash. */
    {
        bbox_t ink, dot, early;

        ui_dl_init(&dl);
        boot_splash_draw(&dl, t, 45, "SOUNDS", "V0.1 BETA");
        ui_backend_soft_render(&dl, fb);
        ink = find_box(0);
        dot = find_box(1);
        CHECK(ink.x1 >= 0 && dot.x1 >= 0, "wordmark and dot drawn");
        CHECK(dot.y1 == ink.y1, "dot bottom on the MOTH baseline");
        CHECK(dot.x0 > ink.x1 && dot.x0 - ink.x1 <= 10,
              "dot just right of the wordmark");
        CHECK(dot.y0 >= ink.y0, "dot inside the wordmark band");

        ui_dl_init(&dl);
        boot_splash_draw_early(&dl, t);
        ui_backend_soft_render(&dl, fb);
        early = find_box(1);
        CHECK(early.x0 == dot.x0 && early.y0 == dot.y0 &&
              early.x1 == dot.x1 && early.y1 == dot.y1,
              "early dot at the same place as the splash dot");
    }
    printf("test_boot_splash: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
