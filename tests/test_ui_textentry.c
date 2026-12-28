/* Host test for the reusable 16x8 QWERTY grid ui_textentry component. */
#include <stdio.h>
#include <string.h>

#include "ui_textentry.h"
#include "ui/gfx.h"
#include "ui/theme.h"

static int s_checks = 0;
static int s_fails = 0;

static void check(int cond, const char *msg)
{
    s_checks++;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        s_fails++;
    }
}

typedef struct {
    int calls;
    bool accepted;
    char text[UI_TEXTENTRY_MAX + 1];
    const char *existing;
} mock_te_t;

static int mock_exists(void *u, const char *text)
{
    mock_te_t *m = (mock_te_t *)u;
    return (m->existing && strcmp(m->existing, text) == 0) ? 1 : 0;
}

static void mock_done(void *u, bool accepted, const char *text)
{
    mock_te_t *m = (mock_te_t *)u;
    m->calls++;
    m->accepted = accepted;
    snprintf(m->text, sizeof m->text, "%s", text ? text : "");
}

int main(void)
{
    static ui_dl_t dl;
    ui_ctx_t ctx;
    uint8_t led[8][16];
    mock_te_t m;
    char kbuf[8];

    memset(&ctx, 0, sizeof ctx);
    ctx.theme = ui_theme_bigtype();
    ctx.dl = &dl;

    /* 1. 8.3 mode: legal-key LEDs, illegal-key dark, scripted QWERTY typing */
    memset(&m, 0, sizeof m);
    m.existing = "TAKEN";
    ui_textentry_open("SAVE AS", "", 8, UI_TEXT_CHARSET_83, mock_done, &m);
    ui_textentry_set_validator(mock_exists, &m, ".PS2");
    check(ui_textentry_active(), "textentry active after open");

    ui_textentry_leds(&ctx, led);
    check(ui_led_is_lit(led[1][0]), "8.3 Q key is lit (UI_LED_LIT set)");
    check(ui_led_is_lit(led[0][0]), "8.3 digit 1 is lit (UI_LED_LIT set)");
    check(ui_led_is_lit(led[0][10]) && ui_led_is_lit(led[0][11]),
          "8.3 - and _ are lit (UI_LED_LIT set)");
    check(led[0][12] == 0 && led[0][13] == 0 && led[0][14] == 0,
          "8.3 illegal punct (.,+,!) stay dark");
    check(led[3][0] == 0, "8.3 SHIFT key stays dark (always upper)");
    check(led[7][6] == 0, "8.3 SPACE bar stays dark");
    check(ui_led_is_lit(led[7][14]) && ui_led_is_lit(led[7][12]),
          "8.3 OK and ESC lit (UI_LED_LIT set)");

    /* Empty submit is blocked and validation error draws above bt_footer (y<220) */
    ui_textentry_pad(&ctx, 7, 14, 100, true); /* OK */
    check(m.calls == 0 && ui_textentry_active(), "empty name rejected");
    {
        int err_above_footer = 0;

        ui_dl_init(&dl);
        ui_frame_begin(&dl, ctx.theme);
        ui_textentry_draw(&ctx);
        for (int i = 0; i < dl.count; i++) {
            const gfx_cmd_t *g = &dl.commands[i];
            if (g->type == GFX_CMD_TEXT && g->role == UI_ROLE_NOW &&
                g->data.text.y < 214 &&
                strstr(g->data.text.text, "EMPTY") != NULL)
                err_above_footer = 1;
        }
        check(err_above_footer,
              "ui-5: TEXTENTRY error message renders above bt_footer (y<220)");
    }

    /* Scripted pad presses: B E A T _ 0 9 + BKSP + 1 */
    ui_textentry_pad(&ctx, 3, 5, 100, true);  /* B (Z=1,X=2,C=3,V=4,B=5) */
    ui_textentry_pad(&ctx, 1, 2, 100, true);  /* E (Q=0,W=1,E=2) */
    ui_textentry_pad(&ctx, 2, 0, 100, true);  /* A */
    ui_textentry_pad(&ctx, 1, 4, 100, true);  /* T */
    ui_textentry_pad(&ctx, 0, 11, 100, true); /* _ */
    ui_textentry_pad(&ctx, 0, 9, 100, true);  /* 0 */
    ui_textentry_pad(&ctx, 0, 8, 100, true);  /* 9 */
    ui_textentry_pad(&ctx, 0, 15, 100, true); /* BKSP */
    ui_textentry_pad(&ctx, 0, 0, 100, true);  /* 1 */
    check(strcmp(ui_textentry_text(), "BEAT_01") == 0,
          "QWERTY pad typing + BKSP builds BEAT_01");

    /* Attempt illegal SPACE pad: ignored */
    ui_textentry_pad(&ctx, 7, 6, 100, true);
    check(strcmp(ui_textentry_text(), "BEAT_01") == 0,
          "illegal SPACE blocked in 8.3");

    /* Respects max_len = 8 */
    ui_textentry_pad(&ctx, 1, 0, 100, true); /* Q -> BEAT_01Q */
    ui_textentry_pad(&ctx, 1, 1, 100, true); /* W -> ignored (max 8) */
    check(strcmp(ui_textentry_text(), "BEAT_01Q") == 0,
          "8.3 enforces 8-char limit");

    /* Render screen */
    ui_dl_init(&dl);
    ui_textentry_draw(&ctx);
    check(dl.count > 0, "draw emits EVE commands");

    /* Confirm OK */
    ui_textentry_pad(&ctx, 7, 15, 100, true);
    check(m.calls == 1 && m.accepted && strcmp(m.text, "BEAT_01Q") == 0,
          "OK pad commits BEAT_01Q");
    check(!ui_textentry_active(), "textentry closes after accept");

    /* 2. Duplicate confirmation gate */
    memset(&m, 0, sizeof m);
    m.existing = "TAKEN";
    ui_textentry_open("DUP AS", "TAKEN", 8, UI_TEXT_CHARSET_83, mock_done, &m);
    ui_textentry_set_validator(mock_exists, &m, ".PS2");
    ui_textentry_button(&ctx, UI_BTN_ENC, true);
    check(m.calls == 0 && ui_textentry_active(),
          "first confirm on existing name asks confirmation");
    ui_textentry_button(&ctx, UI_BTN_ENC, true);
    check(m.calls == 1 && m.accepted && strcmp(m.text, "TAKEN") == 0,
          "second confirm accepts overwrite");

    /* 3. Cancel closes cleanly */
    memset(&m, 0, sizeof m);
    ui_textentry_open("PRESET", "INIT", 12, UI_TEXT_CHARSET_LABEL, mock_done, &m);
    ui_textentry_pad(&ctx, 7, 12, 100, true); /* ESC */
    check(m.calls == 1 && !m.accepted && !ui_textentry_active(),
          "ESC pad cancels cleanly");

    /* 4. LABEL charset: SHIFT, SPACE, cursor, encoder fallback */
    memset(&m, 0, sizeof m);
    ui_textentry_open("SET NAME", "", 16, UI_TEXT_CHARSET_LABEL, mock_done, &m);
    ui_textentry_leds(&ctx, led);
    check(led[3][0] > 0 && led[7][6] > 0 && led[0][12] > 0,
          "LABEL mode lights SHIFT, SPACE, and '.'");
    ui_textentry_key_at(1, 0, kbuf, sizeof kbuf);
    check(strcmp(kbuf, "q") == 0, "default unshifted LABEL Q is 'q'");
    ui_textentry_pad(&ctx, 3, 0, 100, true); /* SHIFT ON */
    ui_textentry_pad(&ctx, 1, 4, 100, true); /* T */
    ui_textentry_pad(&ctx, 3, 0, 100, true); /* SHIFT OFF */
    ui_textentry_pad(&ctx, 2, 1, 100, true); /* s (A=0,S=1) */
    ui_textentry_pad(&ctx, 7, 6, 100, true); /* SPACE */
    ui_textentry_pad(&ctx, 0, 0, 100, true); /* 1 */
    check(strcmp(ui_textentry_text(), "Ts 1") == 0,
          "LABEL shift + space produces 'Ts 1'");

    ui_textentry_button(&ctx, UI_BTN_A, true); /* cursor back onto '1' */
    ui_textentry_encoder(&ctx, 1);             /* '1' -> '2' */
    check(strcmp(ui_textentry_text(), "Ts 2") == 0,
          "encoder fallback steps char under cursor");
    ui_textentry_button(&ctx, UI_BTN_ENC, true);
    check(m.calls == 1 && m.accepted && strcmp(m.text, "Ts 2") == 0,
          "encoder push accepts label");

    /* 5. Entry strip uses the 22 px slot (now the 18 px face) */
    {
        int i, found_bt22 = 0;
        const char *err = NULL;
        int face = ui_font_face(UI_FONT_BT_22);

        ui_textentry_open("SET NAME", "ABC", 12, UI_TEXT_CHARSET_83,
                          mock_done, &m);
        ui_dl_init(&dl);
        ctx.dl = &dl;
        ui_frame_begin(&dl, ctx.theme);
        ui_textentry_draw(&ctx);
        for (i = 0; i < dl.count; i++) {
            if (dl.commands[i].type == GFX_CMD_TEXT &&
                dl.commands[i].data.text.font == face &&
                dl.commands[i].data.text.text[0] == 'A') {
                found_bt22 = 1;
                break;
            }
        }
        check(found_bt22, "entry strip uses the 22 px slot (18 px face)");
        check(ui_dl_validate_roles(&dl, ctx.theme, &err),
              err ? err : "roles valid");
        check(ui_dl_validate_glyphs(&dl, &err),
              err ? err : "glyphs valid");

        ui_textentry_open("LABEL", "Abc", 16, UI_TEXT_CHARSET_LABEL,
                          mock_done, &m);
        ui_dl_init(&dl);
        ui_frame_begin(&dl, ctx.theme);
        ui_textentry_draw(&ctx);
        err = NULL;
        check(ui_dl_validate_glyphs(&dl, &err),
              err ? err : "label mode glyphs valid");
    }

    printf("test_ui_textentry: %d checks, %d failures\n", s_checks, s_fails);
    return s_fails ? 1 : 0;
}
