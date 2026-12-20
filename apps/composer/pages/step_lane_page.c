/* STEP page: the shared 3x5 dial board and the slim 16-step mini-bar.
 *
 * The board is not drawn here: SOUND, FILTER, TRACK FX, the shared Shift map
 * and this page all call ui_mode_knob_board()/ui_mode_knob_cell_(), so a STEP
 * tile is the same tile, arc, font and spacing as a SOUND tile.  This file
 * only fills the fifteen slots from the lane view and adds the STEP-only
 * piece: the 16-step mini-bar under the board.
 *
 * Black board, white ink, red only for the playhead column and the lock dots:
 * the same accent grammar as the rest of the firmware.  Four BT faces.
 */

#include "step_lane_page.h"

#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/fonts.h"
#include "ui/ui_fmt.h"
#include "ui/bt/bt_common.h"
#include "ui_mode.h"

/* The mini-bar lives between the shared board (last tile ends at y 212)
 * and the PREV / PLAY / NEXT footer (baseline 232). */
#define BAR_X      6
#define BAR_Y0     216
#define BAR_Y1     223
#define BAR_STEP   19          /* 16 * 19 = 304, inside x 6..315       */
#define BAR_W      12

static void draw_mini_bar(ui_dl_t *dl, const ui_theme_t *t,
                          const step_page_view_t *v)
{
    int col;

    for (col = 0; col < STEP_PAGE_STEPS; col++) {
        int x = BAR_X + col * BAR_STEP;
        int n = v->lane_count[col];
        int h = 2 + n;
        int in_range = v->first + col < v->steps;

        if (h > 7) h = 7;
        if (!in_range) {
            /* Beyond STEPS: a hairline only, so the page never promises a
             * step the pattern does not play. */
            gfx_rect(dl, x, BAR_Y1 - 1, x + BAR_W, BAR_Y1, t->faint,
                     UI_ROLE_FAINT);
            continue;
        }
        gfx_rect(dl, x, BAR_Y1 - 7, x + BAR_W, BAR_Y1, t->faint,
                 UI_ROLE_FAINT);
        if (col == (int)v->play_col) {
            gfx_rect(dl, x, BAR_Y0, x + BAR_W, BAR_Y1, t->red, UI_ROLE_NOW);
        } else if (n > 0) {
            gfx_rect(dl, x, BAR_Y1 - h, x + BAR_W, BAR_Y1, t->ink,
                     UI_ROLE_INK);
        }
        if (v->lock_col[col])
            bt_dot(dl, x + BAR_W - 2, BAR_Y0 - 1, 2, t->red, UI_ROLE_NOW);
        /* PIANO: the column has notes the eight rows do not show (above,
         * below or outside the scale). */
        if (v->piano && ((v->out_above | v->out_below | v->out_scale) >> col) & 1u)
            gfx_rect(dl, x, BAR_Y0 - 2, x + 3, BAR_Y0 - 1, t->grey,
                     UI_ROLE_GREY);
        if (col == (int)v->sel_col || ((v->sel_col_mask >> col) & 1u))
            gfx_rect(dl, x, BAR_Y1 + 1, x + BAR_W, BAR_Y1 + 2, t->ink,
                     UI_ROLE_INK);
    }
}

void step_lane_page_draw(ui_dl_t *dl, const ui_theme_t *t,
                         const step_page_view_t *v)
{
    ui_knob_slot_t slots[15];
    int i, active = -1;

    if (!dl || !t || !v) return;
    ui_frame_begin(dl, t);
    /* NEXT/PREV scroll one step: the header context names the steps on
     * the pads ("S05-20"), so no page counter. */
    bt_frame_page(1, 1);
    bt_header(dl, t, "STEP", v->context ? v->context : "", v->playing != 0,
              v->sel_count > 0 || v->sel_lane >= 0);

    for (i = 0; i < STEP_PARAM_COUNT && i < 15; i++) {
        ui_knob_slot_set(&slots[i], v->cell[i].label, v->cell[i].value,
                         v->cell[i].norm, i);
        if (v->cell[i].active) active = i;
    }
    /* The one shared board: same tiles, dial arcs, fonts, spacing and
     * sub-header as SOUND.  The active knob gets the same treatment the
     * SOUND page gives it. */
    {
        char hero[32];

        if (v->piano) {
            if (v->sel_count > 1u)
                ui_snprintf(hero, sizeof hero, "PIANO %s \xc2\xb7 SEL %u",
                            v->range, (unsigned)v->sel_count);
            else
                ui_snprintf(hero, sizeof hero, "PIANO %s \xc2\xb7 %s",
                            v->range, v->bot_l ? v->bot_l : "BRUSH");
        } else {
            ui_snprintf(hero, sizeof hero, "%s", v->bot_l ? v->bot_l : "BRUSH");
        }
        ui_mode_knob_board(dl, t, slots, active, hero, NULL);
    }

    draw_mini_bar(dl, t, v);
    bt_keys(dl, t, true, false, "PREV", "PLAY", "NEXT", false, false, false,
            false);
}
