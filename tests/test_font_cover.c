/* Font coverage guard (FLASH A).
 *
 * Every string the UI can draw must have a glyph in the font it is drawn
 * with.  This test checks the required alphabet of each face directly against
 * the generated width table and glyph cells, so a future glyph-subsetting
 * pass fails here instead of rendering blanks on the panel.
 *
 * The small faces (8..22 px and the legacy 11 px face) are used for names,
 * units and help text, so they must cover printable ASCII.  The display faces
 * (40..88 px) only ever draw values, note names, short words and file names:
 * A-Z, 0-9, space and the punctuation below, plus the reserved symbol slots
 * (arrows, middle dot, multiplication, em dash, plus-minus, d/k/s).
 */

#include <stdio.h>
#include <string.h>

#include "ui/fonts.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/font_charset.h"

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

static int font_has(const ui_font_t *f, int code)
{
    int glyph_bytes;
    const uint8_t *g;

    if (code < f->first_char || code > f->last_char) return 0;
    if (f->widths[code] == 0) return 0;
    if (code == 32) return 1;
    glyph_bytes = f->stride * f->cell_h;
    g = &f->glyphs[(code - f->first_char) * glyph_bytes];
    for (int i = 0; i < glyph_bytes; i++)
        if (g[i]) return 1;
    return 0;
}

static void check_dl(const ui_theme_t *t, int font, const char *text,
                     const char *what)
{
    ui_dl_t dl;
    const char *err = NULL;

    ui_dl_init(&dl);
    ui_frame_begin(&dl, t);
    gfx_text(&dl, 8, 8, font, t->ink, text, UI_ROLE_INK);
    CHECK(ui_dl_validate_glyphs(&dl, &err), what);
    if (err && fails) printf("  %s\n", err);
}

int main(void)
{
    const ui_theme_t *t = ui_theme_bigtype();
    static const char *const symbols = "\xc3\x97\xc2\xb7\xe2\x86\x91"
                                       "\xe2\x86\x93\xe2\x86\x92\xe2\x80\x94"
                                       "\xc2\xb1";
    char ascii[128];
    int n = 0;

    /* Small faces: printable ASCII except the reserved symbol slots (they
     * are reachable through the UTF-8 decoder, not as literals). */
    for (int c = 33; c < 127; c++) {
        if (c == 0x24 || c == 0x3B || c == 0x40 || c == 0x5B ||
            c == 0x5C || c == 0x5D || c == 0x5E || c == 0x60 || c == 0x7F)
            continue;
        ascii[n++] = (char)c;
    }
    ascii[n] = 0;
    for (int f = 0; f <= UI_FONT_BT_22; f++) {
        check_dl(t, f, ascii, "small face covers printable ASCII");
        check_dl(t, f, symbols, "small face covers the symbol slots");
    }
    check_dl(t, UI_FONT_LEG_11, ascii, "legacy face covers printable ASCII");
    check_dl(t, UI_FONT_LEG_11, symbols, "legacy face covers the symbols");

    /* Display faces: check every code the generator says the face uses.
     * The table comes from tools/mkfont.py, so a font regenerated without one
     * of its scanned glyphs fails here; the live screens are also checked by
     * ui_dl_validate_glyphs in the page tests and the EVE sim tour. */
    for (int f = UI_FONT_BT_40; f <= UI_FONT_BT_88; f++) {
        const ui_font_t *font = &ui_fonts[f];

        for (int i = 0; i < ui_font_used_count[f]; i++) {
            int code = ui_font_used_codes[f][i];

            CHECK(font_has(font, code), "display face has every scanned glyph");
        }
    }
    check_dl(t, UI_FONT_BT_72, "0.3.3 BBEEF", "72 px version/build id");
    check_dl(t, UI_FONT_BT_72, "120.0 BPM", "72 px tempo");
    check_dl(t, UI_FONT_BT_64, "1024 KB", "64 px byte size");
    check_dl(t, UI_FONT_BT_88, "C#4", "88 px note name");
    check_dl(t, UI_FONT_BT_48, "99.9%", "48 px percentage");
    check_dl(t, UI_FONT_BT_40, "KICK_909.WAV", "40 px sample name");
    check_dl(t, UI_FONT_BT_48, "DEEP.PS2", "48 px project name");
    check_dl(t, UI_FONT_BT_64, "DEEP.PS2", "64 px project name");
    check_dl(t, UI_FONT_BT_72, "MACRO1", "72 px macro name");
    check_dl(t, UI_FONT_BT_88, "EMPTY", "88 px value");

    printf("test_font_cover: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
