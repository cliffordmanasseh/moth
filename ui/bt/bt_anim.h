#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "ui/gfx.h"
#include "ui/theme.h"

/* Big Type motion & toast helpers. */

/* Toast: slides up 8 px while fading in over 100 ms, holds, fades out 150 ms. */
typedef struct {
    uint32_t start_ms;
    uint32_t hold_ms;
    bool active;
    char headline[32];
    char detail[40];
} bt_toast_anim_t;

void bt_toast_anim_trigger(bt_toast_anim_t *ta, uint32_t now_ms, uint32_t hold_ms,
                           const char *headline, const char *detail);
bool bt_toast_anim_eval(const bt_toast_anim_t *ta, uint32_t now_ms,
                        int *out_y_offset, float *out_bright);
void bt_toast_draw_animated(ui_dl_t *dl, const ui_theme_t *t,
                            const bt_toast_anim_t *ta, uint32_t now_ms);
