/* Host-only glyph inventory for FLASH A subsetting.
 *
 * Built with COVERAGE=1; gfx_text calls ui_font_cover_note() for every string
 * it draws.  The mask is dumped at exit to $FONT_COVERAGE_OUT as one line per
 * font: "<font> <4 hex words>".  The board build compiles this to nothing. */
#ifdef UI_FONT_COVERAGE
#include "ui/fonts.h"

#include <stdio.h>
#include <stdlib.h>

static uint32_t s_mask[UI_FONT_COUNT][4];

void ui_font_cover_note(int font, const char *text)
{
    char enc[192];
    int n, i;

    if (font < 0 || font >= UI_FONT_COUNT || !text) return;
    n = ui_font_encode(font, text, enc, (int)sizeof enc);
    for (i = 0; i < n; i++) {
        int c = (unsigned char)enc[i];

        s_mask[font][c >> 5] |= 1u << (c & 31);
    }
}

static void dump(void)
{
    const char *path = getenv("FONT_COVERAGE_OUT");
    FILE *f;
    int font;

    if (!path) return;
    f = fopen(path, "a");
    if (!f) return;
    for (font = 0; font < UI_FONT_COUNT; font++)
        fprintf(f, "%d %08x %08x %08x %08x\n", font, s_mask[font][0],
                s_mask[font][1], s_mask[font][2], s_mask[font][3]);
    fclose(f);
}

__attribute__((constructor)) static void font_cover_init(void)
{
    atexit(dump);
}
#endif /* UI_FONT_COVERAGE */
