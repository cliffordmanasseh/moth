#include "ui/bt/bt_core.h"
#include "ui/fonts.h"

void bt_render_autom(ui_dl_t *dl, const ui_theme_t *t, const bt_autom_view_t *v) {
    if (!dl || !t || !v) return;
    ui_frame_begin(dl, t);
    bt_header(dl, t, v->track_num, v->context, v->playing, false);

    /* Hero: lane number; A/B selecting LANE inverts its cell.  The old
     * BT_72 hero plus label ate y 24..117 (39 % of the function area) while
     * the curve -- the screen's function -- was 48 px.  Space goes to
     * function: a BT_40 hero with the LANE label inline ends at y 69 and
     * the curve grows to 107 px.  The hero glyph starts at y 28 so the
     * Rule-E choice list (opaque paper from y 28) still covers it, as it
     * covered the old hero (walk C6). */
    {
        int lw = v->lane_str ? gfx_text_w(UI_FONT_BT_40, v->lane_str) : 0;

        /* Clear the header. */
        if (v->lane_sel)
            gfx_rect(dl, 12, 28, 14 + lw + 4, 69, t->ink, UI_ROLE_INK);
        bt_text(dl, 14, 59, UI_FONT_BT_40,
                v->lane_sel ? t->onInk : t->ink, v->lane_str, 0,
                v->lane_sel ? UI_ROLE_ON_INK : UI_ROLE_INK);
        if (v->lane_lbl && v->lane_lbl[0]) {
            int lx = 14 + lw + 10;
            int nw = gfx_text_w(UI_FONT_BT_11, v->lane_lbl);

            if (v->lane_sel)
                gfx_rect(dl, lx - 2, 29, lx + nw + 4, 47, t->ink,
                         UI_ROLE_INK);
            bt_text(dl, lx, 41, UI_FONT_BT_11,
                    v->lane_sel ? t->onInk : t->grey, v->lane_lbl, 0,
                    v->lane_sel ? UI_ROLE_ON_INK : UI_ROLE_GREY);
        }
    }

    /* The lane curve: 16 columns, 107 px tall. */
    {
        const int y0 = 72, y1 = 179;
        const int x0 = 14, x1 = 306;

        gfx_line(dl, x0, y0, x1, y0, t->faint, UI_ROLE_FAINT);
        gfx_line(dl, x0, (y0 + y1) / 2, x1, (y0 + y1) / 2, t->faint,
                 UI_ROLE_FAINT);
        gfx_line(dl, x0, y1, x1, y1, t->faint, UI_ROLE_FAINT);
        for (int q = 0; q <= 4; q++) {
            int vx = x0 + q * (x1 - x0) / 4;

            gfx_line(dl, vx, y0, vx, y1, t->faint, UI_ROLE_FAINT);
        }
        for (int c = 0; c < 16; c++) {
            int cx = x0 + c * (x1 - x0) / 16;
            int h = v->curve_h[c];

            if (h == 0) continue;
            if (h > y1 - y0) h = y1 - y0;
            gfx_rect(dl, cx + 1, y1 - h, cx + 1 + (x1 - x0) / 16 - 2, y1,
                     t->ink, UI_ROLE_INK);
        }
        if (v->playhead_col >= 0 && v->playhead_col < 16) {
            int px = x0 + v->playhead_col * (x1 - x0) / 16 +
                     (x1 - x0) / 32;

            gfx_line(dl, px, y0 - 2, px, y1 + 2, t->red, UI_ROLE_NOW);
        }
    }

    /* Four values: the selected cell is inverted, like ui_mode_value_page.
     * Keep bottom box above y=220 so bt_footer() never clips it (ui-5). */
    for (int i = 0; i < 4; i++) {
        int x = 14 + i * 76;
        bool on = (v->sel == i);
        int font = UI_FONT_BT_13;
        int nw = gfx_text_w(UI_FONT_BT_8, v->lbls[i]);

        if (on) {
            gfx_rect(dl, x - 2, 201 - (int)ui_fonts[font].ascent - 2,
                     x + 72, 204, t->ink, UI_ROLE_INK);
            gfx_rect(dl, x - 2, 205, x - 2 + nw + 4, 219, t->ink,
                     UI_ROLE_INK);
        }
        bt_text(dl, x, 201, font, on ? t->onInk : t->ink,
                v->vals[i] ? v->vals[i] : "", 0,
                on ? UI_ROLE_ON_INK : UI_ROLE_INK);
        bt_text(dl, x, 214, UI_FONT_BT_8, on ? t->onInk : t->grey,
                v->lbls[i], 0, on ? UI_ROLE_ON_INK : UI_ROLE_GREY);
    }
}

void bt_render_mix(ui_dl_t *dl, const ui_theme_t *t, const bt_mix_view_t *v) {
    if (!dl || !t || !v) return;
    ui_frame_begin(dl, t);
    bt_header(dl, t, "MIX", v->context, v->playing, false);
    if (v->state_str && v->state_str[0]) {
        int sw = gfx_text_w(UI_FONT_BT_9, v->state_str);

        /* Right-aligned on the header baseline, clear of the playing dot at
         * x=304 and the REC mark above it. */
        gfx_text(dl, 288 - sw, 22, UI_FONT_BT_9, t->red, v->state_str,
                 UI_ROLE_NOW);
    }

    /* Selected track level headline ("−6.0" + "dB" + "LEVEL") */
    int rw = gfx_text_w(UI_FONT_BT_88, v->level_val);
    bt_text(dl, 8, 96, UI_FONT_BT_88, t->ink, v->level_val, 0, UI_ROLE_INK);
    if (v->level_unit && v->level_unit[0]) {
        bt_text(dl, 8 + rw + 6, 96, UI_FONT_BT_22, t->grey, v->level_unit, 0, UI_ROLE_GREY);
    }
    bt_text(dl, 16, 114, UI_FONT_BT_11, t->ink, v->level_lbl, 0, UI_ROLE_INK);
    if (v->knob_vals[0]) {
        for (int k = 0; k < 4; k++) {
            const char *ks = v->knob_vals[k];
            int y = 52 + k * 17;
            int active = v->show_hl && (v->hl_idx == k);

            if (!ks || !ks[0]) continue;
            if (active) {
                int hw = gfx_text_w(UI_FONT_BT_9, ks);
                gfx_rect(dl, 304 - hw - 6, y - 9, 304, y + 3,
                         t->ink, UI_ROLE_INK);
                bt_text_right(dl, 301, y, UI_FONT_BT_9, t->onInk, ks, 0,
                              UI_ROLE_ON_INK);
            } else {
                bt_text_right(dl, 301, y, UI_FONT_BT_9, t->grey, ks, 0,
                              UI_ROLE_GREY);
            }
        }
    } else if (v->show_hl && v->hl_str && v->hl_str[0]) {
        int hw = gfx_text_w(UI_FONT_BT_11, v->hl_str);
        gfx_rect(dl, 304 - hw - 8, 103, 304, 117, t->ink, UI_ROLE_INK);
        bt_text_right(dl, 300, 114, UI_FONT_BT_11, t->onInk, v->hl_str, 0, UI_ROLE_ON_INK);
    }

    /* 16 vertical track bars (x=16 + i*18, w=12, bottom=204) */
    for (int i = 0; i < 16; i++) {
        int x = 16 + i * 18;
        int h = v->bar_h[i];
        if (h < 4) h = 4;
        if ((v->staged_mask >> i) & 1u) {
            gfx_rect(dl, x, 129, x + 12, 131, t->red, UI_ROLE_NOW);
        }
        if (i == v->selected_track) {
            if ((v->mute_mask >> i) & 1u) {
                /* Selected AND muted: keep the mute outline readable and
                 * mark the selection with a short ink cap instead of the
                 * solid fill (a muted track must not look open). */
                bt_rect_outline(dl, x, 204 - h, x + 12, 204, t->ink,
                                UI_ROLE_INK);
                gfx_rect(dl, x, 204 - h, x + 12, 204 - h + 3, t->ink,
                         UI_ROLE_INK);
            } else {
                gfx_rect(dl, x, 204 - h, x + 12, 204, t->ink, UI_ROLE_INK);
            }
        } else if ((v->mute_mask >> i) & 1u) {
            bt_rect_outline(dl, x, 204 - h, x + 12, 204, t->split, UI_ROLE_SPLIT);
        } else {
            gfx_rect(dl, x, 204 - h, x + 12, 204, t->split, UI_ROLE_SPLIT);
        }
        if ((v->sound_mask >> i) & 1u) {
            gfx_rect(dl, x, 208, x + 12, 210, t->red, UI_ROLE_NOW);
        } else if (i == v->selected_track) {
            gfx_rect(dl, x + 4, 208, x + 8, 211, t->red, UI_ROLE_NOW);
        }
        if ((v->solo_mask >> i) & 1u) {
            /* Draw the solo cap AFTER the bar so the bar fill never erases
             * it (pages-15); on the selected track (already solid ink), also
             * mark y=212..214 below the select tick. */
            gfx_rect(dl, x, 204 - h, x + 12, 204 - h + 3, t->ink, UI_ROLE_INK);
            if (i == v->selected_track)
                gfx_rect(dl, x, 212, x + 12, 214, t->ink, UI_ROLE_INK);
        }
    }

    bt_keys_labeled(dl, t, "SELECT", "MUTE", "SOLO",
                    false, v->sel_mute, v->sel_solo);
}
