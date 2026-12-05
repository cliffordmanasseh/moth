/* The GEN half of the unified STEP page.  See gen_board_page.h.
 *
 * The dial board is the same shared board SOUND / FILTER / STEP use
 * (ui_mode_knob_board), so every tile, arc, font and gap is identical.  This
 * file only fills the fifteen GEN slots and owns the SOURCE carousel screen
 * that Shift+PREV opens.
 *
 * Black board, white ink, red only where it is earned: the active source
 * marker, the ARMED marker and the playhead.  Exactly the four BT faces.
 */

#include "gen_board_page.h"

#include "step_lane.h"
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
#define BAR_STEP   19
#define BAR_W      12

/* The carousel: five cartridges of the eighteen-source rack, the focused one
 * lifted and solid ink.  The rack slides under the fixed focus one tile per
 * encoder detent; there is no idle animation. */
#define CAR_VISIBLE 5
#define CAR_TILE_W  56
#define CAR_TILE_H  92
#define CAR_GAP     5
#define CAR_X0      10
#define CAR_Y       68
#define CAR_LIFT    8

static void draw_mini_bar(ui_dl_t *dl, const ui_theme_t *t,
                          const gen_page_view_t *v)
{
    int col;

    for (col = 0; col < STEP_PAGE_STEPS; col++) {
        int x = BAR_X + col * BAR_STEP;
        int n = 0, lane, h;
        int in_range = v->page * STEP_PAGE_STEPS + col < v->steps;

        for (lane = 0; lane < GEN_LANES; lane++)
            if (v->note_mask[lane] & (uint16_t)(1u << col)) n++;
        h = 2 + n;
        if (h > 7) h = 7;
        if (!in_range) {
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
        for (lane = 0; lane < GEN_LANES; lane++) {
            if (v->lock_mask[lane] & (uint16_t)(1u << col)) {
                bt_dot(dl, x + BAR_W - 2, BAR_Y0 - 1, 2, t->red,
                       UI_ROLE_NOW);
                break;
            }
        }
    }
}

/* One cartridge.  Focused: solid ink body, on-ink internals, lifted. */
static void draw_cartridge(ui_dl_t *dl, const ui_theme_t *t, int x, int y,
                           int idx, int focus, int source, int armed)
{
    int x1 = x + CAR_TILE_W - 1;
    int y1 = y + CAR_TILE_H - 1;
    int sel = (idx == focus);
    uint32_t fg = sel ? t->onInk : (idx == source ? t->ink : t->grey);
    ui_role_t role = sel ? UI_ROLE_ON_INK
                    : (idx == source ? UI_ROLE_INK : UI_ROLE_GREY);
    char num[4];
    const char *ab = gen_board_source_abbr(idx);
    int abf = gfx_text_w(UI_FONT_BT_18, ab) <= CAR_TILE_W - 8
              ? UI_FONT_BT_18 : UI_FONT_BT_11;

    if (sel) {
        gfx_rect(dl, x, y, x1, y1, t->ink, UI_ROLE_INK);
    } else {
        bt_rect_outline(dl, x, y, x1, y1, t->grey, UI_ROLE_GREY);
    }
    /* The label stripe and the two spool holes: the cartridge grammar the
     * TAPE RACK established. */
    gfx_rect(dl, x + 2, y + 2, x1 - 2, y + 5,
             sel ? t->onInk : (idx == source ? t->red : t->reach),
             sel ? UI_ROLE_ON_INK
             : (idx == source ? UI_ROLE_NOW : UI_ROLE_REACH));
    bt_dot(dl, x + 12, y + 15, 2, fg, role);
    bt_dot(dl, x + 23, y + 15, 2, fg, role);
    bt_text_center(dl, (x + x1) / 2, y + 52, abf, fg, ab, 0, role);
    ui_snprintf(num, sizeof num, "%02d", idx + 1);
    bt_text_center(dl, (x + x1) / 2, y1 - 6, UI_FONT_BT_9, fg, num, 0, role);
    if (idx == source) {
        /* The active source keeps a solid red plate at the tile's foot, the
         * spec's ACTIVE badge, made from the same grammar. */
        gfx_rect(dl, x + 2, y1 - 3, x1 - 2, y1 - 1, t->red, UI_ROLE_NOW);
    }
    if (idx == armed)
        bt_dot(dl, x1 - 6, y + 9, 3, t->red, UI_ROLE_NOW);
}

static void draw_carousel(ui_dl_t *dl, const ui_theme_t *t,
                          const gen_page_view_t *v)
{
    char ctx[32];
    char info[48];
    int first = v->focus - CAR_VISIBLE / 2;
    int i;

    if (first < 0) first = 0;
    if (first > GEN_SOURCES - CAR_VISIBLE) first = GEN_SOURCES - CAR_VISIBLE;

    ui_snprintf(ctx, sizeof ctx, "%02d/%d", v->focus + 1, GEN_SOURCES);
    ui_frame_begin(dl, t);
    bt_header(dl, t, "SOURCE", ctx, v->playing != 0, false);
    gfx_rect(dl, 14, 44, 308, 45, t->faint, UI_ROLE_FAINT);

    for (i = 0; i < CAR_VISIBLE; i++) {
        int idx = first + i;
        int x = CAR_X0 + i * (CAR_TILE_W + CAR_GAP);
        int y = CAR_Y - (idx == v->focus ? CAR_LIFT : 0);

        draw_cartridge(dl, t, x, y, idx, v->focus, v->source, v->armed);
    }

    /* Info strip: the focused source by name, then the commit state. */
    bt_text_center(dl, 160, 182, UI_FONT_BT_18, t->ink,
                   gen_board_source_name(v->focus), 0, UI_ROLE_INK);
    if (v->focus == v->armed)
        ui_snprintf(info, sizeof info, "ARMED \xc2\xb7 BAR BOUNDARY");
    else if (v->focus == v->source)
        ui_snprintf(info, sizeof info, "ACTIVE");
    else if (v->playing)
        ui_snprintf(info, sizeof info, "PUSH: ARM  \xc2\xb7  SHIFT+PUSH: NOW");
    else
        ui_snprintf(info, sizeof info, "PUSH: COMMIT");
    bt_text_center(dl, 160, 200, UI_FONT_BT_9,
                   (v->focus == v->armed) ? t->red : t->grey, info, 0,
                   (v->focus == v->armed) ? UI_ROLE_NOW : UI_ROLE_GREY);
    bt_text_center(dl, 160, 214, UI_FONT_BT_9, t->faint,
                   "TURN: FOCUS  \xc2\xb7  SHIFT+PREV: BACK", 0,
                   UI_ROLE_FAINT);
    bt_keys(dl, t, true, false, "PREV", "PLAY", "NEXT", false, false, false,
            false);
}

void gen_board_view(gen_page_view_t *v, int track, int page,
                    uint32_t play_tick, int playing, int hl_knob)
{
    gen_page_t *pg = gen_board_page(0);
    ui_knob_slot_t slots[GEN_PARAM_COUNT];
    int i, lane, col, pc;

    if (!v) return;
    memset(v, 0, sizeof *v);
    pc = step_lane_page_count(track);
    if (pc < 1) pc = 1;
    if (page < 0) page = 0;
    if (page >= pc) page = pc - 1;
    v->source = gen_board_source(track);
    if (v->source < 0) v->source = 0;
    v->armed = gen_board_armed(track);
    v->focus = pg->focus;
    v->car_open = pg->car_open;
    v->playing = (uint8_t)(playing ? 1 : 0);
    v->page = page;
    v->pages = pc;
    v->steps = step_lane_cols(track);
    v->active = (hl_knob >= 0 && hl_knob < GEN_PARAM_COUNT)
        ? (uint8_t)hl_knob : 0xFF;
    v->play_col = -1;
    if (playing) {
        int pp = 0, cc = 0;

        if (step_lane_play_pos(track, play_tick, &pp, &cc) && pp == page)
            v->play_col = (int8_t)cc;
    }
    (void)gen_board_knob_map(track, slots);
    for (i = 0; i < GEN_PARAM_COUNT; i++) {
        ui_snprintf(v->label[i], sizeof v->label[i], "%s", slots[i].label);
        ui_snprintf(v->value[i], sizeof v->value[i], "%s", slots[i].value);
        v->norm[i] = slots[i].norm;
        v->global[i] = (uint8_t)((i % 5) == 4);
    }
    for (lane = 0; lane < GEN_LANES; lane++) {
        for (col = 0; col < STEP_PAGE_STEPS; col++) {
            int vcol = page * STEP_PAGE_STEPS + col;   /* view column */

            if (step_lane_col_on(track, lane, vcol))
                v->note_mask[lane] |= (uint16_t)(1u << col);
            if (step_lane_col_user_locked(track, lane, vcol)) {
                v->lock_mask[lane] |= (uint16_t)(1u << col);
                v->lock_n++;
            }
        }
    }
    v->bot_l = (v->source == GEN_SRC_STEP) ? "STEP" : "GEN";
}

void gen_board_page_draw(ui_dl_t *dl, const ui_theme_t *t,
                         const gen_page_view_t *v)
{
    ui_knob_slot_t slots[15];
    char hero[24];
    int i, active = -1;

    if (!dl || !t || !v) return;

    if (v->car_open) {
        draw_carousel(dl, t, v);
        return;
    }

    ui_frame_begin(dl, t);
    bt_frame_page(v->page + 1, v->pages > 0 ? v->pages : 1);
    bt_header(dl, t, "STEP", v->context, v->playing != 0, v->active != 0xFF);

    for (i = 0; i < GEN_PARAM_COUNT; i++) {
        ui_knob_slot_set(&slots[i], v->label[i], v->value[i], v->norm[i], i);
        if ((int)v->active == i) active = i;
    }
    if (v->source == GEN_SRC_STEP)
        ui_snprintf(hero, sizeof hero, "STEP");
    else
        ui_snprintf(hero, sizeof hero, "SRC %02d %s", v->source,
                    gen_board_source_name(v->source));
    ui_mode_knob_board(dl, t, slots, active, hero, NULL);

    /* The ARMED state is the one thing the shared sub-header cannot show
     * (it belongs to the source, not to a knob): red, right, same row. */
    if (v->armed >= 0 && active < 0) {
        char ab[18];

        ui_snprintf(ab, sizeof ab, "ARMED %s", gen_board_source_abbr(v->armed));
        bt_text_right(dl, 304, 35, UI_FONT_BT_9, t->red, ab, 0, UI_ROLE_NOW);
    }

    draw_mini_bar(dl, t, v);
    bt_keys(dl, t, true, false, "PREV", "PLAY", "NEXT", false, false, false,
            false);
}
