#include "ui/bt/bt_anim.h"
#include "ui/fonts.h"
#include "ui/ui_fmt.h"

static float clamp01f(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static int font_y_top_anim(int font, int baseline_y) {
    if (font < 0 || font >= UI_FONT_COUNT) return baseline_y;
    return baseline_y - ui_fonts[font].ascent;
}

typedef enum {
    BT_EASE_LINEAR = 0,
    BT_EASE_OUT_CUBIC = 1,
    BT_EASE_IN_OUT = 2
} bt_ease_t;

static float bt_ease_eval(bt_ease_t easing, float u) {
    float x = clamp01f(u);
    switch (easing) {
        case BT_EASE_LINEAR:
            return x;
        case BT_EASE_OUT_CUBIC: {
            float inv = 1.0f - x;
            return 1.0f - inv * inv * inv;
        }
        case BT_EASE_IN_OUT:
            /* Smoothstep / cubic Hermite: 3x^2 - 2x^3 (monotonic, C1 continuous, no overshoot) */
            return x * x * (3.0f - 2.0f * x);
        default:
            return x;
    }
}

static uint32_t bt_color_lerp(uint32_t rgb_a, uint32_t rgb_b, float t_01) {
    float t = clamp01f(t_01);
    int ra = (int)((rgb_a >> 16) & 0xFFu);
    int ga = (int)((rgb_a >> 8) & 0xFFu);
    int ba = (int)(rgb_a & 0xFFu);

    int rb = (int)((rgb_b >> 16) & 0xFFu);
    int gb = (int)((rgb_b >> 8) & 0xFFu);
    int bb = (int)(rgb_b & 0xFFu);

    uint32_t r = (uint32_t)gfx_lroundf((float)ra + (float)(rb - ra) * t);
    uint32_t g = (uint32_t)gfx_lroundf((float)ga + (float)(gb - ga) * t);
    uint32_t b = (uint32_t)gfx_lroundf((float)ba + (float)(bb - ba) * t);
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    return (r << 16) | (g << 8) | b;
}

static uint32_t bt_color_fade_black(uint32_t rgb, float bright_01) {
    return bt_color_lerp(0x000000u, rgb, bright_01);
}

/* --------------------------------------------------------------------------
 * Toast: slides up 8 px while fading in over 100 ms, holds, fades out 150 ms
 * -------------------------------------------------------------------------- */
void bt_toast_anim_trigger(bt_toast_anim_t *ta, uint32_t now_ms, uint32_t hold_ms,
                           const char *headline, const char *detail) {
    if (!ta) return;
    ta->start_ms = now_ms;
    ta->hold_ms = (hold_ms > 0u) ? hold_ms : 1000u;
    ta->active = true;
    ui_snprintf(ta->headline, sizeof(ta->headline), "%s", headline ? headline : "");
    ui_snprintf(ta->detail, sizeof(ta->detail), "%s", detail ? detail : "");
}

bool bt_toast_anim_eval(const bt_toast_anim_t *ta, uint32_t now_ms,
                        int *out_y_offset, float *out_bright) {
    int y_off = 0;
    float br  = 0.0f;
    bool vis  = false;

    if (ta && ta->active) {
        int32_t elapsed = (int32_t)(now_ms - ta->start_ms);
        int32_t fade_out_start = 100 + (int32_t)ta->hold_ms;
        int32_t total_ms = fade_out_start + 150;

        /* Stale now_ms snapshot from before SysTick ticked in the same loop
         * pass: clamp to the start of fade-in instead of expiring frame 0. */
        if (elapsed < 0 && elapsed > -1000) elapsed = 0;

        if (elapsed >= 0 && elapsed < 100) {
            float e = bt_ease_eval(BT_EASE_OUT_CUBIC, (float)elapsed / 100.0f);
            y_off = (int)gfx_lroundf(8.0f * (1.0f - e));
            br = e;
            vis = true;
        } else if (elapsed >= 100 && elapsed < fade_out_start) {
            y_off = 0;
            br = 1.0f;
            vis = true;
        } else if (elapsed >= fade_out_start && elapsed < total_ms) {
            float u = (float)(elapsed - fade_out_start) / 150.0f;
            float e = bt_ease_eval(BT_EASE_IN_OUT, u);
            y_off = 0;
            br = 1.0f - e;
            vis = true;
        }
    }

    if (out_y_offset) *out_y_offset = y_off;
    if (out_bright)   *out_bright   = br;
    return vis;
}

void bt_toast_draw_animated(ui_dl_t *dl, const ui_theme_t *t,
                            const bt_toast_anim_t *ta, uint32_t now_ms) {
    if (!dl || !t || !ta || !ta->headline[0]) return;
    int y_off = 0;
    float br = 0.0f;
    if (!bt_toast_anim_eval(ta, now_ms, &y_off, &br) || br <= 0.001f) return;

    int top_y = 156 + y_off;
    if (top_y > 240) top_y = 240;
    uint32_t ink_c  = bt_color_fade_black(t->ink, br);
    uint32_t grey_c = bt_color_fade_black(t->grey, br);

    gfx_rect(dl, 0, top_y, 320, 240, t->paper, UI_ROLE_PAPER);
    gfx_line(dl, 16, top_y, 304, top_y, ink_c, UI_ROLE_INK);
    gfx_text_track(dl, 16, font_y_top_anim(UI_FONT_BT_22, 198 + y_off),
                   UI_FONT_BT_22, ink_c, ta->headline, 0, UI_ROLE_INK);
    if (ta->detail[0]) {
        gfx_text_track(dl, 16, font_y_top_anim(UI_FONT_BT_11, 220 + y_off),
                       UI_FONT_BT_11, grey_c, ta->detail, 0, UI_ROLE_GREY);
    }
}
