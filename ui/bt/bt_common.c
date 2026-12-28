#include "ui/bt/bt_common.h"
#include "rt/fastmath.h"
#include "ui/fonts.h"
#include "ui/ui_fmt.h"

static float clamp01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static int font_y_top(int font, int baseline_y) {
    if (font < 0 || font >= UI_FONT_COUNT) return baseline_y;
    return baseline_y - ui_fonts[font].ascent;
}

void bt_takeover_on_turn(bt_value_takeover_t *st, uint32_t now_ms,
                         const char *param, const char *value,
                         const char *neighbour, float norm_01) {
    if (!st) return;
    float clamped = clamp01(norm_01);
    if (!st->active) {
        st->start_turn_ms = now_ms;
        st->prev_norm_01 = st->ever_turned ? st->norm_01 : clamped;
    } else {
        /* Eased thumb (60 ms ease-out) starts from current interpolated position */
        int32_t dt = (int32_t)(now_ms - st->last_turn_ms);
        if (dt >= 60) {
            st->prev_norm_01 = st->norm_01;
        } else if (dt > 0) {
            float u = (float)dt / 60.0f;
            float inv = 1.0f - u;
            float e = 1.0f - inv * inv * inv;
            st->prev_norm_01 = st->prev_norm_01 + (st->norm_01 - st->prev_norm_01) * e;
        }
    }
    st->active = true;
    st->ever_turned = true;
    st->last_turn_ms = now_ms;
    st->norm_01 = clamped;
    ui_snprintf(st->param_name, sizeof(st->param_name), "%s", param ? param : "");
    ui_snprintf(st->value_str, sizeof(st->value_str), "%s", value ? value : "");
    ui_snprintf(st->neighbour_str, sizeof(st->neighbour_str), "%s", neighbour ? neighbour : "");
}

void bt_takeover_tick(bt_value_takeover_t *st, uint32_t now_ms) {
    if (!st || !st->active) return;
    /* Signed delta: a stale now_ms captured before SysTick ticked inside the
     * same main-loop pass must not underflow and expire a brand-new popup. */
    if ((int32_t)(now_ms - st->last_turn_ms) >= 1000) {
        st->active = false;
    }
}

bool bt_takeover_should_draw(bt_value_takeover_t *st, uint32_t now_ms, bool dirty) {
    if (!st) return false;
    if (!dirty) return false;
    /* Cap redraw rate to <= 30 fps (33 ms minimum interval). */
    if (st->last_draw_ms != 0u && (int32_t)(now_ms - st->last_draw_ms) < 33) {
        return false;
    }
    st->last_draw_ms = now_ms;
    return true;
}

void bt_text(ui_dl_t *dl, int x, int baseline_y, int font, uint32_t rgb,
             const char *s, int tracking_px, ui_role_t role) {
    if (!dl || !s || !s[0]) return;
    gfx_text_track(dl, x, font_y_top(font, baseline_y), font, rgb, s, tracking_px, role);
}

void bt_text_right(ui_dl_t *dl, int right_x, int baseline_y, int font,
                   uint32_t rgb, const char *s, int tracking_px, ui_role_t role) {
    if (!dl || !s || !s[0]) return;
    int th = (font >= 0 && font < UI_FONT_COUNT) ? ui_fonts[font].cell_h : 16;
    int oh = (th >= 37) ? 4 : 0; /* ink overhang of display fonts past advance */
    int tw = gfx_text_w_track(font, s, tracking_px);
    gfx_text_box_track(dl, right_x - oh - tw, font_y_top(font, baseline_y), tw + oh + 4, th,
                       UI_ALIGN_LEFT, font, rgb, s, tracking_px, role);
}

void bt_text_center(ui_dl_t *dl, int cx, int baseline_y, int font, uint32_t rgb,
                    const char *s, int tracking_px, ui_role_t role) {
    if (!dl || !s || !s[0]) return;
    int th = (font >= 0 && font < UI_FONT_COUNT) ? ui_fonts[font].cell_h : 16;
    int tw = gfx_text_w_track(font, s, tracking_px) + 8;
    gfx_text_box_track(dl, cx - tw / 2, font_y_top(font, baseline_y), tw, th,
                       UI_ALIGN_CENTER, font, rgb, s, tracking_px, role);
}

void bt_dot(ui_dl_t *dl, int cx, int cy, int radius_px, uint32_t rgb, ui_role_t role) {
    if (!dl || radius_px <= 0) return;
    int xy[4] = { cx, cy, cx, cy };
    gfx_strip(dl, xy, 2, radius_px * 32, rgb, role);
}

static void bt_ring(ui_dl_t *dl, int cx, int cy, int radius_px, int width_16th,
                    uint32_t rgb, ui_role_t role) {
    if (!dl || radius_px <= 0) return;
    int xy[13 * 2];
    const float two_pi = 6.2831853f;
    for (int i = 0; i <= 12; i++) {
        float a = two_pi * (float)i / 12.0f;
        xy[i * 2]     = cx + (int)gfx_lroundf(fast_cosf(a) * (float)radius_px);
        xy[i * 2 + 1] = cy + (int)gfx_lroundf(fast_sinf(a) * (float)radius_px);
    }
    gfx_strip(dl, xy, 13, width_16th, rgb, role);
}

void bt_rect_outline(ui_dl_t *dl, int x0, int y0, int x1, int y1,
                     uint32_t rgb, ui_role_t role) {
    gfx_line(dl, x0, y0, x1, y0, rgb, role);
    gfx_line(dl, x1, y0, x1, y1, rgb, role);
    gfx_line(dl, x1, y1, x0, y1, rgb, role);
    gfx_line(dl, x0, y1, x0, y0, rgb, role);
}

static int s_frame_page, s_frame_page_count;
static bool s_frame_playing;
static bool s_frame_rec_armed;
static bool s_frame_rec_recording;
static unsigned s_frame_count_in;

void bt_frame_page(int page, int count) {
    s_frame_page = page;
    s_frame_page_count = count;
}

void bt_rec_mark(bool armed, bool recording) {
    s_frame_rec_armed = armed;
    s_frame_rec_recording = recording;
}

void bt_count_in_mark(unsigned beats_left) {
    s_frame_count_in = beats_left;
}

static void bt_ab_marks(ui_dl_t *dl, const ui_theme_t *t)
{
    if (!dl || !t) return;
    gfx_rect(dl, 0, 44, 3, 62, t->ink, UI_ROLE_INK);
    gfx_rect(dl, 0, 182, 3, 200, t->ink, UI_ROLE_INK);
}

void bt_header(ui_dl_t *dl, const ui_theme_t *t, const char *left_tok,
               const char *context, bool playing, bool red_left) {
    if (!dl || !t) return;
    bt_ab_marks(dl, t);
    s_frame_playing = playing;
    int x = 14;
    if (left_tok && left_tok[0]) {
        bt_text(dl, x, 22, UI_FONT_BT_11, red_left ? t->red : t->ink,
                left_tok, 0, red_left ? UI_ROLE_NOW : UI_ROLE_INK);
        x += gfx_text_w(UI_FONT_BT_11, left_tok) + 8;
    }
    if (s_frame_count_in > 0u) {
        /* A count-in keeps the active page; the header context of every
         * screen carries the beats left in red instead. */
        char ci[20];

        ui_snprintf(ci, sizeof ci, "COUNT-IN %u", s_frame_count_in);
        bt_text(dl, x, 22, UI_FONT_BT_11, t->red, ci, 0, UI_ROLE_NOW);
    } else if (context && context[0]) {
        bt_text(dl, x, 22, UI_FONT_BT_11, t->grey, context, 0, UI_ROLE_GREY);
    }
    if (s_frame_page_count > 1) {
        char pg[16];

        ui_snprintf(pg, sizeof pg, "%d/%d", s_frame_page, s_frame_page_count);
        bt_text_right(dl, 290, 22, UI_FONT_BT_8, t->grey, pg, 0,
                      UI_ROLE_GREY);
    }
    if (s_frame_rec_armed) {
        /* REC armed/STEP REC visible on every screen, top-right
         * corner (y 2..12) clear of the header baseline (page counter and
         * the playing dot start at y 12/14).  Filled dot while recording,
         * hollow while armed and waiting. */
        bt_text_right(dl, 304, 10, UI_FONT_BT_8, t->red, "REC", 0,
                      UI_ROLE_NOW);
        if (s_frame_rec_recording)
            bt_dot(dl, 277, 6, 3, t->red, UI_ROLE_NOW);
        else
            bt_ring(dl, 277, 6, 3, 24, t->red, UI_ROLE_NOW);
    }
    if (playing) {
        bt_dot(dl, 304, 18, 4, t->red, UI_ROLE_NOW);
    }
}

void bt_keys(ui_dl_t *dl, const ui_theme_t *t,
             bool left_a_active, bool left_b_active,
             const char *bot_l, const char *bot_m, const char *bot_r,
             bool bot_l_red, bool bot_m_red, bool bot_r_red,
             bool bot_r_boxed) {
    if (!dl || !t) return;
    (void)left_a_active;
    (void)left_b_active;
    (void)bot_l;
    (void)bot_m;
    (void)bot_r;
    (void)bot_l_red;
    (void)bot_r_red;
    (void)bot_r_boxed;

    /* The three bottom keys are permanently PREV / PLAY or STOP / NEXT.
     * Call sites may still pass page-specific labels; they are ignored so no
     * fake soft-key hint can reach the panel (the footer never lies). */
    bt_keys_labeled(dl, t, "PREV", s_frame_playing ? "STOP" : "PLAY", "NEXT",
                    false, bot_m_red || s_frame_playing, false);
}

void bt_footer(ui_dl_t *dl, const ui_theme_t *t)
{
    if (!dl || !t) return;
    /* Nothing else owns the bottom strip: cover page hints and any custom
     * key words, then put the one real footer on top. */
    gfx_rect(dl, 0, 220, UI_SCREEN_W, UI_SCREEN_H, t->paper, UI_ROLE_PAPER);
    bt_keys(dl, t, true, false, "PREV", "PLAY", "NEXT",
            false, false, false, false);
}

void bt_keys_labeled(ui_dl_t *dl, const ui_theme_t *t,
                     const char *l, const char *m, const char *r,
                     bool l_red, bool m_red, bool r_red) {
    const char *labels[3];
    bool red[3] = { l_red, m_red, r_red };
    const int centers[3] = { 55, 159, 263 };

    if (!dl || !t) return;
    labels[0] = (l && l[0]) ? l : "PREV";
    labels[1] = (m && m[0]) ? m : "PLAY";
    labels[2] = (r && r[0]) ? r : "NEXT";
    for (int i = 0; i < 3; i++) {
        bt_text_center(dl, centers[i], 232, UI_FONT_BT_9,
                       red[i] ? t->red : t->grey, labels[i], 0,
                       red[i] ? UI_ROLE_NOW : UI_ROLE_GREY);
    }
}

static void bt_fader_ghost(ui_dl_t *dl, const ui_theme_t *t, int x, int y, int w,
                           float norm_01, bool show_thumb,
                           bool has_ghost, float ghost_01) {
    if (!dl || !t || w <= 0) return;
    float f = clamp01(norm_01);
    int fill_w = (int)gfx_lroundf(f * (float)w);
    gfx_rect(dl, x, y, x + w, y + 2, t->faint, UI_ROLE_FAINT);
    if (fill_w > 0) {
        gfx_rect(dl, x, y, x + fill_w, y + 2, t->ink, UI_ROLE_INK);
    }
    if (has_ghost) {
        float g = clamp01(ghost_01);
        int gfill = (int)gfx_lroundf(g * (float)w);
        int gx = x + gfill - 2;
        if (gx < x) gx = x;
        if (gx > x + w - 4) gx = x + w - 4;
        bt_rect_outline(dl, gx, y - 6, gx + 4, y + 8, t->grey, UI_ROLE_GREY);
    }
    if (show_thumb) {
        int tx = x + fill_w - 2;
        if (tx < x) tx = x;
        if (tx > x + w - 4) tx = x + w - 4;
        gfx_rect(dl, tx, y - 5, tx + 4, y + 7, t->ink, UI_ROLE_INK);
    }
}

void bt_fader(ui_dl_t *dl, const ui_theme_t *t, int x, int y, int w,
              float norm_01, bool show_thumb) {
    bt_fader_ghost(dl, t, x, y, w, norm_01, show_thumb, false, 0.0f);
}
