/* Power-on splash.  See boot_splash.h. */
#include "boot_splash.h"
#include "ui/fonts.h"

#define W UI_SCREEN_W
#define H UI_SCREEN_H

/* Wordmark geometry, shared by the early (font-free) frame and the full
 * splash so the red dot never moves when the fonts arrive.  The dot is an
 * 8 x 8 square after MOTH, its bottom on the wordmark baseline (text top +
 * font ascent).  gfx_text_w() reads only the static width table, so the
 * early frame still issues no text command. */
#define MOTH_Y    70
#define DOT_SIZE  8
#define DOT_GAP   6

static int moth_x(int w_moth)
{
    return (W - (w_moth + DOT_GAP + DOT_SIZE)) / 2;   /* centre MOTH + dot */
}

static void moth_dot(ui_dl_t *dl, const ui_theme_t *t)
{
    const int w_moth = gfx_text_w(UI_FONT_BT_48, "MOTH");
    const int x0 = moth_x(w_moth) + w_moth + DOT_GAP;
    const int y1 = MOTH_Y + ui_fonts[ui_font_face(UI_FONT_BT_48)].ascent;

    gfx_rect(dl, x0, y1 - DOT_SIZE, x0 + DOT_SIZE, y1, t->red, UI_ROLE_NOW);
}

static void text_center(ui_dl_t *dl, int y, int font, uint32_t rgb,
                        const char *s, ui_role_t role)
{
    int w = gfx_text_w(font, s);
    gfx_text(dl, (W - w) / 2, y, font, rgb, s, role);
}

void boot_splash_draw_early(ui_dl_t *dl, const ui_theme_t *t)
{
    const int bar_w = 200, bar_h = 4;
    const int bar_x = (W - bar_w) / 2, bar_y = 170;

    ui_frame_begin(dl, t);                       /* full-screen paper */
    moth_dot(dl, t);
    gfx_rect(dl, bar_x, bar_y, bar_x + bar_w, bar_y + bar_h, t->faint,
             UI_ROLE_FAINT);
}

void boot_splash_draw(ui_dl_t *dl, const ui_theme_t *t, int pct,
                      const char *label, const char *version)
{
    const int bar_w = 200, bar_h = 4;
    const int bar_x = (W - bar_w) / 2, bar_y = 170;
    int fill;
    int w_moth;

    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;

    ui_frame_begin(dl, t);                       /* full-screen paper */

    /* Wordmark: MOTH in ink, one word, centred, with the red "now" dot. */
    w_moth = gfx_text_w(UI_FONT_BT_48, "MOTH");
    gfx_text(dl, moth_x(w_moth), MOTH_Y, UI_FONT_BT_48, t->ink, "MOTH",
             UI_ROLE_INK);

    /* Accent: the red "playing" dot, after the wordmark, on its baseline. */
    moth_dot(dl, t);

    /* Progress bar: grey track, ink fill. */
    gfx_rect(dl, bar_x, bar_y, bar_x + bar_w, bar_y + bar_h, t->faint,
             UI_ROLE_FAINT);
    fill = (bar_w * pct) / 100;
    if (fill > 0)
        gfx_rect(dl, bar_x, bar_y, bar_x + fill, bar_y + bar_h, t->ink,
                 UI_ROLE_INK);

    if (label && label[0])
        text_center(dl, bar_y + 14, UI_FONT_BT_9, t->grey, label,
                    UI_ROLE_GREY);
    if (version && version[0])
        text_center(dl, H - 18, UI_FONT_BT_8, t->grey, version, UI_ROLE_GREY);
}
