#ifndef COMPOSER_GEN_BOARD_PAGE_H
#define COMPOSER_GEN_BOARD_PAGE_H

/* The GEN half of the unified STEP page: the shared 3x5 dial board, and the
 * full-screen 18-cartridge SOURCE carousel that Shift+PREV opens.  The pads
 * and the mini-bar stay STEP's; this file draws the board or the carousel. */

#include "ui/gfx.h"
#include "ui/theme.h"
#include "gen_board.h"

typedef struct {
    char context[26];               /* "T01  GEN 07 EUCLID"            */
    int source;                     /* 0..17                           */
    int armed;                      /* -1 = none                       */
    int focus;
    uint8_t car_open;
    uint8_t playing;
    int page;
    int pages;
    int steps;
    int8_t play_col;
    uint8_t active;                 /* highlighted knob, 0xFF none     */
    char label[GEN_PARAM_COUNT][12];
    char value[GEN_PARAM_COUNT][8];
    float norm[GEN_PARAM_COUNT];
    uint8_t global[GEN_PARAM_COUNT];
    uint16_t note_mask[GEN_LANES];
    uint16_t lock_mask[GEN_LANES];
    uint8_t lock_n;                 /* USER_LOCK cells on this page    */
    const char *bot_l;
} gen_page_view_t;

void gen_board_view(gen_page_view_t *v, int track, int page,
                    uint32_t play_tick, int playing, int hl_knob);
void gen_board_page_draw(ui_dl_t *dl, const ui_theme_t *t,
                         const gen_page_view_t *v);

/* The STEP/GEN view crosses gen_board.c (writer) and app_screen.c (reader):
 * stamp it per translation unit (see abi_stamp.h). */
#include "abi_stamp.h"
COMPOSER_ABI_STAMP(composer_abi_gen_view,
    COMPOSER_ABI_TERM(sizeof(gen_page_view_t), 1000183u) ^
    COMPOSER_ABI_TERM(offsetof(gen_page_view_t, label), 1000193u) ^
    COMPOSER_ABI_TERM(offsetof(gen_page_view_t, value), 1000199u) ^
    COMPOSER_ABI_TERM(offsetof(gen_page_view_t, norm), 1000211u) ^
    COMPOSER_ABI_TERM(offsetof(gen_page_view_t, lock_mask), 1000213u) ^
    COMPOSER_ABI_TERM(sizeof(gen_page_t), 1000219u));

#endif /* COMPOSER_GEN_BOARD_PAGE_H */
