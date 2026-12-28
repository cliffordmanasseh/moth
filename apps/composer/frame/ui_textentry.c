#include "ui_textentry.h"

#include "ui/ui_fmt.h"
#include <string.h>

#if defined(__arm__)
#define UI_SDRAM_STATE __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define UI_SDRAM_STATE
#endif

typedef enum {
    KEY_NONE = 0,
    KEY_CHAR,
    KEY_SHIFT,
    KEY_BKSP,
    KEY_DEL,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_CLEAR,
    KEY_SPACE,
    KEY_OK,
    KEY_CANCEL
} key_kind_t;

typedef struct {
    bool active;
    char title[28];
    char suffix[8];
    char buf[UI_TEXTENTRY_MAX + 1];
    int max_len;
    int cursor;
    bool shift;
    bool dup_confirm;
    ui_textentry_charset_t charset;
    ui_textentry_done_fn on_done;
    void *user;
    ui_textentry_exists_fn exists_fn;
    void *exists_user;
    char status[40];
} te_state_t;

static te_state_t s UI_SDRAM_STATE;

static const char s_alpha_83[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
static const char s_alpha_lbl[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 _-.+!";

static const char s_row0_chars[] = "1234567890-_.+!";
static const char s_row1_chars[] = "QWERTYUIOP";
static const char s_row2_chars[] = "ASDFGHJKL";
static const char s_row3_chars[] = "ZXCVBNM";

static const char *active_alphabet(void)
{
    return (s.charset == UI_TEXT_CHARSET_83) ? s_alpha_83 : s_alpha_lbl;
}

static bool char_legal(char ch)
{
    if (s.charset == UI_TEXT_CHARSET_83 && ch >= 'a' && ch <= 'z')
        ch = (char)(ch - 'a' + 'A');
    return strchr(active_alphabet(), ch) != NULL;
}

static char normalize_char(char ch)
{
    if (s.charset == UI_TEXT_CHARSET_83 && ch >= 'a' && ch <= 'z')
        return (char)(ch - 'a' + 'A');
    return ch;
}

static bool decode_key(int row, int col, key_kind_t *kind, char *ch_out,
                       const char **lbl_out)
{
    *kind = KEY_NONE;
    *ch_out = '\0';
    *lbl_out = "";

    if (row < 0 || row >= 8 || col < 0 || col >= 16) return false;

    if (row == 0) {
        if (col < 15) {
            char ch = s_row0_chars[col];
            *kind = KEY_CHAR;
            *ch_out = ch;
            return char_legal(ch);
        }
        *kind = KEY_BKSP;
        *lbl_out = "BS";
        return true;
    }
    if (row == 1) {
        if (col < 10) {
            char ch = s_row1_chars[col];
            if (s.charset == UI_TEXT_CHARSET_LABEL && !s.shift)
                ch = (char)(ch - 'A' + 'a');
            *kind = KEY_CHAR;
            *ch_out = ch;
            return true;
        }
        if (col == 11 || col == 12) {
            *kind = KEY_CLEAR;
            *lbl_out = "CLR";
            return true;
        }
        if (col == 14 || col == 15) {
            *kind = KEY_DEL;
            *lbl_out = "DEL";
            return true;
        }
        return false;
    }
    if (row == 2) {
        if (col < 9) {
            char ch = s_row2_chars[col];
            if (s.charset == UI_TEXT_CHARSET_LABEL && !s.shift)
                ch = (char)(ch - 'A' + 'a');
            *kind = KEY_CHAR;
            *ch_out = ch;
            return true;
        }
        if (col == 14) {
            *kind = KEY_LEFT;
            *lbl_out = "<";
            return true;
        }
        if (col == 15) {
            *kind = KEY_RIGHT;
            *lbl_out = ">";
            return true;
        }
        return false;
    }
    if (row == 3) {
        if (col == 0) {
            *kind = KEY_SHIFT;
            *lbl_out = "SH";
            return s.charset == UI_TEXT_CHARSET_LABEL;
        }
        if (col >= 1 && col <= 7) {
            char ch = s_row3_chars[col - 1];
            if (s.charset == UI_TEXT_CHARSET_LABEL && !s.shift)
                ch = (char)(ch - 'A' + 'a');
            *kind = KEY_CHAR;
            *ch_out = ch;
            return true;
        }
        if (col >= 13 && col <= 15) {
            *kind = KEY_OK;
            *lbl_out = "OK";
            return true;
        }
        return false;
    }
    if (row == 7) {
        if (col <= 1) {
            *kind = KEY_SHIFT;
            *lbl_out = "SH";
            return s.charset == UI_TEXT_CHARSET_LABEL;
        }
        if (col <= 4) {
            *kind = KEY_BKSP;
            *lbl_out = "BS";
            return true;
        }
        if (col <= 9) {
            *kind = KEY_SPACE;
            *ch_out = ' ';
            *lbl_out = "SPC";
            return char_legal(' ');
        }
        if (col == 10) {
            *kind = KEY_LEFT;
            *lbl_out = "<";
            return true;
        }
        if (col == 11) {
            *kind = KEY_RIGHT;
            *lbl_out = ">";
            return true;
        }
        if (col <= 13) {
            *kind = KEY_CANCEL;
            *lbl_out = "ESC";
            return true;
        }
        *kind = KEY_OK;
        *lbl_out = "OK";
        return true;
    }
    return false;
}

static void insert_char(char ch)
{
    int len = (int)strlen(s.buf);

    ch = normalize_char(ch);
    if (!char_legal(ch)) {
        ui_snprintf(s.status, sizeof s.status, "ILLEGAL CHAR FOR FORMAT");
        return;
    }
    if (len >= s.max_len) {
        if (s.cursor < len) {
            s.buf[s.cursor] = ch;
            s.cursor++;
        } else {
            ui_snprintf(s.status, sizeof s.status, "MAX %d CHARS", s.max_len);
            return;
        }
    } else {
        int i;
        int pos = ui_mode_clamp(s.cursor, 0, len);
        for (i = len; i >= pos; i--) s.buf[i + 1] = s.buf[i];
        s.buf[pos] = ch;
        s.cursor = ui_mode_clamp(pos + 1, 0, s.max_len);
    }
    s.dup_confirm = false;
    s.status[0] = '\0';
}

static void delete_char_at(int pos, int new_cursor)
{
    int len = (int)strlen(s.buf);

    if (len > 0) {
        pos = ui_mode_clamp(pos, 0, len - 1);
        memmove(&s.buf[pos], &s.buf[pos + 1], (size_t)(len - pos));
        s.cursor = ui_mode_clamp(new_cursor, 0, len - 1);
    }
    s.dup_confirm = false;
    s.status[0] = '\0';
}

static void trim_trailing_spaces(char *buf)
{
    int len = (int)strlen(buf);
    while (len > 0 && buf[len - 1] == ' ') buf[--len] = '\0';
}

static void finish(bool accepted)
{
    ui_textentry_done_fn cb = s.on_done;
    void *u = s.user;
    char out[UI_TEXTENTRY_MAX + 1];

    if (accepted) {
        trim_trailing_spaces(s.buf);
        if (s.buf[0] == '\0') {
            ui_snprintf(s.status, sizeof s.status, "NAME CANNOT BE EMPTY");
            return;
        }
        if (s.exists_fn && s.exists_fn(s.exists_user, s.buf) != 0 &&
            !s.dup_confirm) {
            s.dup_confirm = true;
            ui_snprintf(s.status, sizeof s.status, "EXISTS · PUSH AGAIN TO OVERWRITE");
            return;
        }
    }
    ui_snprintf(out, sizeof out, "%s", s.buf);
    s.active = false;
    if (cb) cb(u, accepted, out);
}

void ui_textentry_open(const char *title, const char *initial, int max_len,
                       ui_textentry_charset_t charset,
                       ui_textentry_done_fn on_done, void *user)
{
    int ml = ui_mode_clamp(max_len, 1, UI_TEXTENTRY_MAX);
    int n = 0;

    memset(&s, 0, sizeof s);
    s.active = true;
    s.charset = charset;
    s.max_len = (charset == UI_TEXT_CHARSET_83 && ml > 8) ? 8 : ml;
    s.on_done = on_done;
    s.user = user;
    s.shift = (charset == UI_TEXT_CHARSET_83);
    ui_snprintf(s.title, sizeof s.title, "%s", title ? title : "ENTER NAME");

    if (initial) {
        for (int i = 0; initial[i] && n < s.max_len; i++) {
            char ch = normalize_char(initial[i]);
            if (char_legal(ch)) s.buf[n++] = ch;
        }
    }
    s.buf[n] = '\0';
    s.cursor = ui_mode_clamp(n, 0, s.max_len);
}

void ui_textentry_set_validator(ui_textentry_exists_fn exists_fn,
                                void *exists_user, const char *suffix)
{
    s.exists_fn = exists_fn;
    s.exists_user = exists_user;
    ui_snprintf(s.suffix, sizeof s.suffix, "%s", suffix ? suffix : "");
}

bool ui_textentry_active(void) { return s.active; }
void ui_textentry_close(void) { s.active = false; }
const char *ui_textentry_text(void) { return s.buf; }
int ui_textentry_cursor(void) { return s.cursor; }

static void ui_textentry_set_cursor(int pos)
{
    int len = (int)strlen(s.buf);
    int cap = ui_mode_clamp(len, 0, s.max_len);
    s.cursor = ui_mode_clamp(pos, 0, cap);
}

void ui_textentry_key_at(int row, int col, char *out, size_t cap)
{
    key_kind_t k;
    char ch = '\0';
    const char *lbl = "";

    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!decode_key(row, col, &k, &ch, &lbl)) return;
    if (k == KEY_CHAR && ch) ui_snprintf(out, cap, "%c", ch);
    else ui_snprintf(out, cap, "%s", lbl);
}

void ui_textentry_pad(ui_ctx_t *c, int row, int col, int vel, bool down)
{
    key_kind_t k;
    char ch = '\0';
    const char *lbl = "";

    (void)c;
    (void)vel;
    if (!s.active || !down) return;
    if (!decode_key(row, col, &k, &ch, &lbl)) {
        if (row == 7 && col >= 5 && col <= 9 && s.charset == UI_TEXT_CHARSET_83)
            ui_snprintf(s.status, sizeof s.status, "SPACE NOT ALLOWED IN 8.3");
        return;
    }

    switch (k) {
    case KEY_CHAR:
    case KEY_SPACE:
        insert_char(ch);
        break;
    case KEY_SHIFT:
        s.shift = !s.shift;
        ui_snprintf(s.status, sizeof s.status, "%s",
                 s.shift ? "UPPERCASE" : "LOWERCASE");
        break;
    case KEY_BKSP:
        if (s.cursor > 0) delete_char_at(s.cursor - 1, s.cursor - 1);
        else delete_char_at(0, 0);
        break;
    case KEY_DEL:
        delete_char_at(s.cursor, s.cursor);
        break;
    case KEY_CLEAR:
        s.buf[0] = '\0';
        s.cursor = 0;
        s.dup_confirm = false;
        s.status[0] = '\0';
        break;
    case KEY_LEFT:
        ui_textentry_set_cursor(s.cursor - 1);
        s.status[0] = '\0';
        break;
    case KEY_RIGHT:
        ui_textentry_set_cursor(s.cursor + 1);
        s.status[0] = '\0';
        break;
    case KEY_OK:
        finish(true);
        break;
    case KEY_CANCEL:
        finish(false);
        break;
    default:
        break;
    }
}

void ui_textentry_button(ui_ctx_t *c, int btn, bool down)
{
    (void)c;
    if (!s.active || !down) return;
    switch (btn) {
    case UI_BTN_A:
        ui_textentry_set_cursor(s.cursor - 1);
        break;
    case UI_BTN_B:
        ui_textentry_set_cursor(s.cursor + 1);
        break;
    case UI_BTN_ENC:
    case UI_BTN_SAVE:
        finish(true);
        break;
    case UI_BTN_FILL:
    case UI_BTN_PLAY:
        finish(false);
        break;
    default:
        break;
    }
}

void ui_textentry_encoder(ui_ctx_t *c, int delta)
{
    const char *alpha = active_alphabet();
    int alen = (int)strlen(alpha);
    int len, pos, idx = 0;
    const char *found;

    (void)c;
    if (!s.active || delta == 0 || alen <= 0) return;
    len = (int)strlen(s.buf);
    pos = ui_mode_clamp(s.cursor, 0, s.max_len - 1);
    if (pos >= len) {
        if (len >= s.max_len) return;
        s.buf[len] = alpha[0];
        s.buf[len + 1] = '\0';
        pos = len;
        s.cursor = pos;
    } else {
        found = strchr(alpha, s.buf[pos]);
        if (found) idx = (int)(found - alpha);
        idx = ((idx + delta) % alen + alen) % alen;
        s.buf[pos] = alpha[idx];
    }
    s.dup_confirm = false;
    s.status[0] = '\0';
}

void ui_textentry_draw(ui_ctx_t *c)
{
    const ui_theme_t *t;
    int len, shown_slots, cw, x, i;
    char hdr[48];
    static const char *const kbd_rows[4] = {
        "1 2 3 4 5 6 7 8 9 0 - _    BS",
        "Q W E R T Y U I O P  CLR  DEL",
        "A S D F G H J K L       <   >",
        "SH Z X C V B N M           OK"
    };

    if (!c || !c->dl) return;
    t = ui_mode_theme_bt(c);
    len = (int)strlen(s.buf);
    shown_slots = s.max_len <= 10 ? s.max_len : 10;
    cw = ui_fonts[UI_FONT_BT_22].cell_w;
    x = UI_MODE_X;

    ui_snprintf(hdr, sizeof hdr, "%s%s%s", s.title, s.suffix[0] ? " · " : "",
             s.suffix);
    ui_mode_name(c->dl, t, UI_MODE_X, 26, hdr);

    int start = 0;
    if (s.max_len > shown_slots && s.cursor >= shown_slots)
        start = s.cursor - shown_slots + 1;
    if (start + shown_slots > s.max_len) start = s.max_len - shown_slots;
    if (start < 0) start = 0;

    for (i = 0; i < shown_slots; i++) {
        int idx = start + i;
        int cx = x + i * (cw + 2);
        int on = (idx == s.cursor);
        char ch[2] = { 0, 0 };

        if (idx < len) {
            if (on)
                gfx_rect(c->dl, cx - 1, 48, cx + cw, 78, t->ink, UI_ROLE_INK);
            ch[0] = s.buf[idx];
            gfx_text(c->dl, cx, 50, UI_FONT_BT_22, on ? t->onInk : t->ink, ch,
                     on ? UI_ROLE_ON_INK : UI_ROLE_INK);
        } else {
            gfx_rect(c->dl, cx, 72, cx + cw, 74, t->faint, UI_ROLE_FAINT);
            if (on)
                gfx_rect(c->dl, cx, 48, cx + cw, 78, t->faint, UI_ROLE_FAINT);
        }
    }
    if (s.suffix[0]) {
        gfx_text(c->dl, x + shown_slots * (cw + 2) + 4, 54, UI_FONT_HEAD,
                 t->grey, s.suffix, UI_ROLE_GREY);
    }

    ui_mode_rule(c->dl, t, 88);
    gfx_text(c->dl, UI_MODE_X, 94, UI_FONT_LABEL, t->grey,
             s.charset == UI_TEXT_CHARSET_83
                 ? "GRID QWERTY (8.3 UPPER: A-Z 0-9 _ -)"
                 : "GRID QWERTY (LABEL)",
             UI_ROLE_GREY);

    for (i = 0; i < 4; i++)
        ui_mode_value(c->dl, t, UI_MODE_X, 114 + i * 16, kbd_rows[i]);
    gfx_text(c->dl, UI_MODE_X, 180, UI_FONT_LABEL, t->grey,
             s.charset == UI_TEXT_CHARSET_83
                 ? "R7: BKSP        < >  ESC    OK"
                 : "R7: SH BKSP SPACE < > ESC OK",
             UI_ROLE_GREY);

    /* Draw validation errors above y=220 so bt_footer() never hides them
     * (ui-5).  Idle prompt sits cleanly on the same line in grey. */
    if (s.status[0]) {
        char msg[48];
        ui_mode_copy_fit(msg, (int)sizeof msg, s.status, UI_FONT_BT_8,
                         UI_MODE_RIGHT - UI_MODE_X);
        gfx_text(c->dl, UI_MODE_X, 200, UI_FONT_BT_8, t->red, msg, UI_ROLE_NOW);
    } else {
        gfx_text(c->dl, UI_MODE_X, 200, UI_FONT_BT_8, t->grey,
                 "PAD TYPE \xc2\xb7 A/B CUR \xc2\xb7 PUSH OK", UI_ROLE_GREY);
    }
}

void ui_textentry_leds(ui_ctx_t *c, uint8_t led[8][16])
{
    int r, col;

    (void)c;
    if (!led) return;
    memset(led, 0, 8 * 16);
    for (r = 0; r < 8; r++) {
        for (col = 0; col < 16; col++) {
            key_kind_t k;
            char ch = '\0';
            const char *lbl = "";
            if (!decode_key(r, col, &k, &ch, &lbl)) continue;
            if (k == KEY_OK) {
                led[r][col] = ui_led_make(2, 1, 0);
            } else if (k == KEY_CANCEL) {
                led[r][col] = ui_led_make(0, 1, 0);
            } else if (k == KEY_SHIFT) {
                led[r][col] = ui_led_make(1, s.shift ? 1 : 0, 0);
            } else if (k == KEY_BKSP || k == KEY_DEL || k == KEY_CLEAR ||
                       k == KEY_LEFT || k == KEY_RIGHT) {
                led[r][col] = ui_led_make(3, 0, 0);
            } else {
                led[r][col] = ui_led_make(4, 0, 0);
            }
        }
    }
}
