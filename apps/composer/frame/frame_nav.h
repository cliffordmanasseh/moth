#ifndef COMPOSER_FRAME_NAV_H
#define COMPOSER_FRAME_NAV_H

/* The frame: one page-navigation mechanism for every screen.
 * PREV/NEXT call frame_page_step(); a screen that has no pages returns 0 and
 * the key does nothing.  No screen may interpret PREV/NEXT as a value edit. */

#include "ui_mode.h"

typedef enum {
    FRAME_SCREEN_NONE = 0,
    FRAME_SCREEN_STEP,
    FRAME_SCREEN_SOUND,
    FRAME_SCREEN_AUTOM,
    FRAME_SCREEN_SESSION,
    FRAME_SCREEN_SONG,
    FRAME_SCREEN_MIX,
    FRAME_SCREEN_MASTERFX,
    FRAME_SCREEN_PROJECT,
    FRAME_SCREEN_FILTER,
    FRAME_SCREEN_MOD,
    FRAME_SCREEN_MIDI,
    FRAME_SCREEN_SYNC,
    FRAME_SCREEN_RECSETUP,
    FRAME_SCREEN_DISPLAY,
    FRAME_SCREEN_SYSTEM,
    FRAME_SCREEN_COUNT
} frame_screen_t;

frame_screen_t frame_screen_from(int mode, int overlay);
int frame_page_count(frame_screen_t screen, const ui_ctx_t *c);
/* Returns 1 when the screen has pages and the page changed, 0 otherwise. */
int frame_page_step(frame_screen_t screen, ui_ctx_t *c, int dir);

#endif /* COMPOSER_FRAME_NAV_H */
