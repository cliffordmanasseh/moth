#pragma once

#include "ui/gfx.h"

/* Render display list using libplay hal_ui backend */
void ui_backend_hal_render(const ui_dl_t *dl);

/* Non-blocking chunked display-list streaming: call begin(), then call step()
 * with a per-pass command budget until it returns 1. */
void ui_backend_hal_begin(const ui_dl_t *dl);
int  ui_backend_hal_step(const ui_dl_t *dl, int max_cmds);
int  ui_backend_hal_active(void);
void ui_backend_hal_abort(void);

/* Apply EVE PWM backlight brightness (10..100%). */
void ui_backend_hal_set_brightness(int pct);
