/* The knob popup: one compact bar over the top rows of the page.  The name
 * is the dial tile's label and the value is the very same formatted string
 * the tile draws, read from the live slot map at frame time.  That is the
 * one guarantee: there is no second formatter to drift. */

#include "composer_internal.h"
#include "step_lane.h"
#include "gen_board.h"

#include "ui/ui_fmt.h"
#include "ui/fonts.h"
#include "ui/bt/bt_common.h"

#include <string.h>

#define POPUP_H 30

UI_SIZE static int ui_popup_format_slot(int knob, const ui_knob_slot_t *sl,
                                        const bt_value_takeover_t *k,
                                        char *name, size_t ncap,
                                        char *value, size_t vcap)
{
    if (!name || ncap == 0 || !value || vcap == 0) return 0;
    name[0] = '\0';
    value[0] = '\0';
    if (sl && sl->mapped) {
        ui_snprintf(name, ncap, "%s", sl->label);
        ui_snprintf(value, vcap, "%s", sl->value);
        if (knob >= 0 && knob < 15 &&
            u4_active_overlay() == U4_OV_NONE &&
            g_u1.mode == UI_MODE_STEP &&
            !gen_board_active(g_track) && !gen_board_carousel_open()) {
            int is_sample = composer_is_sample_track(track_type());
            int mixed = 0;
            int val = step_lane_sel_value(g_track, knob, &mixed);

            if (mixed) {
                char tmp[20];

                step_lane_format_popup(tmp, sizeof tmp, g_track, knob, val,
                                       is_sample, g_la.seq.bpm_milli);
                ui_snprintf(value, vcap, "~%s", tmp);
            } else if (knob == STEP_PARAM_GLIDE && !is_sample &&
                       seq_lane_glide_is_sync(val)) {
                step_lane_format_popup(value, vcap, g_track, knob, val, 0,
                                       g_la.seq.bpm_milli);
            }
        }
        return 1;
    }
    /* Blank cell, or no physical knob (the takeover still says what the
     * screen is). */
    if (k) {
        ui_snprintf(name, ncap, "%s", k->param_name);
        ui_snprintf(value, vcap, "%s", k->value_str);
    }
    return 0;
}

UI_SIZE int ui_popup_text(int shift, int knob, const bt_value_takeover_t *k,
                          char *name, size_t ncap, char *value, size_t vcap)
{
    const ui_knob_slot_t *sl = NULL;

    if (!name || ncap == 0 || !value || vcap == 0) return 0;
    if (knob >= 0 && knob < 15) {
        u1_knob_mode_slots(shift ? 1 : 0, g_u1_knob_slots);
        sl = &g_u1_knob_slots[knob];
    }
    return ui_popup_format_slot(knob, sl, k, name, ncap, value, vcap);
}

UI_SIZE void ui_popup_draw(ui_dl_t *dl, const ui_theme_t *t,
                           const char *name, const char *value)
{
    char nm[24];
    char val[24];
    int vf = UI_FONT_BT_18;
    int vw;
    int name_max;

    if (!dl || !t) return;
    ui_snprintf(nm, sizeof nm, "%s", name && name[0] ? name : "-");
    ui_snprintf(val, sizeof val, "%s", value && value[0] ? value : "-");

    /* Black bar, one grey hairline at its bottom edge: no red, no fill
     * animation, no second look. */
    gfx_rect(dl, 0, 0, UI_SCREEN_W, POPUP_H, t->ink, UI_ROLE_INK);
    gfx_rect(dl, 0, POPUP_H - 1, UI_SCREEN_W, POPUP_H, t->grey,
             UI_ROLE_GREY);

    /* The value keeps BT_18 whole unless the string would run into the
     * name; the name is capped at the small caption face. */
    vw = gfx_text_w(vf, val);
    if (vw > UI_SCREEN_W - 120) {
        /* Only the four Big Type faces exist: step down to BT_9, never to a
         * face without glyph data. */
        vf = UI_FONT_BT_9;
        vw = gfx_text_w(vf, val);
    }
    name_max = UI_SCREEN_W - 28 - vw - 8;
    if (name_max < 24) name_max = 24;
    ui_truncate_utf8(nm, name_max, UI_FONT_BT_9);

    bt_text(dl, 14, 22, UI_FONT_BT_9, t->onInk, nm, 0, UI_ROLE_ON_INK);
    bt_text_right(dl, UI_SCREEN_W - 14, 26, vf, t->onInk, val, 0,
                  UI_ROLE_ON_INK);
}

UI_SIZE void ui_popup_build_captured(ui_dl_t *dl, uint32_t now_ms,
                                     const ui_knob_slot_t *captured)
{
    char name[24];
    char value[24];
    int knob = -1;
    int shift = 0;

    (void)now_ms;
    if (g_bt_takeover.active) {
        /* A knob or the clicky encoder: read its live slot.  A screen-level
         * change with no physical knob (the GEN source carousel) leaves the
         * index at -1 and the takeover's own strings are the fallback. */
        knob = g_u1_hl_knob >= 0 ? (int)g_u1_hl_knob : -1;
        shift = g_u1_hl_knob_shift != 0;
    } else {
        return;
    }
    name[0] = '\0';
    value[0] = '\0';
    if (knob >= 0 && knob < 15 && captured && captured->mapped) {
        (void)ui_popup_format_slot(knob, captured, &g_bt_takeover,
                                   name, sizeof name, value, sizeof value);
    } else if (knob >= 0 && knob < 15 &&
               u1_knob_slots_fresh_for_popup(shift, g_bt_takeover.last_turn_ms)) {
        (void)ui_popup_format_slot(knob, &g_u1_knob_slots[knob], &g_bt_takeover,
                                   name, sizeof name, value, sizeof value);
    } else {
        (void)ui_popup_text(shift, knob, &g_bt_takeover, name, sizeof name,
                            value, sizeof value);
    }
    if (!name[0] && !value[0]) return;
    ui_popup_draw(dl, ui_theme_bigtype(), name, value);
}

UI_SIZE void ui_popup_build(ui_dl_t *dl, uint32_t now_ms)
{
    ui_popup_build_captured(dl, now_ms, NULL);
}
