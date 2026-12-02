#ifndef COMPOSER_BOOT_SPLASH_H
#define COMPOSER_BOOT_SPLASH_H
/* Power-on splash: wordmark, progress bar and a short stage label, drawn in
 * the big-type style with the app's own fonts (they are loaded before the
 * first boot stage).  Pure drawing into a ui_dl_t, so the host can render
 * and test it. */
#include "ui/gfx.h"
#include "ui/theme.h"

/* Font-free early splash (black + red dot + empty progress bar), safe to
 * render immediately after hal_display_init() before ui_fonts_load(). */
void boot_splash_draw_early(ui_dl_t *dl, const ui_theme_t *t);

/* pct 0..100; label: short, upper case (e.g. "LOADING PROJECT"); version may be NULL. */
void boot_splash_draw(ui_dl_t *dl, const ui_theme_t *t, int pct,
                      const char *label, const char *version);

#endif
