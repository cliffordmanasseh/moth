/* Board font payload test (FLASH A): every packed font must inflate to the
 * declared size, match its CRC32, and duplicate rasters must share one flash
 * payload (bt_11 and leg_11 differ only in tracking). */

#include <stdio.h>
#include <string.h>

#include "ui/fonts.h"
#include "ui/puff.h"

static int checks, failures;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

static uint32_t crc32_bytes(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    int k;

    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

int main(void)
{
    static uint8_t raw[160000];
    int f;

    for (f = 0; f < UI_FONT_COUNT; f++) {
        const ui_font_packed_t *p = &ui_font_packed[f];
        const ui_font_t *font = &ui_fonts[f];
        unsigned long destlen = sizeof raw;
        unsigned long srclen = p->data_bytes;

        CHECK(p->data != NULL, "packed payload exists");
        CHECK(((font->total_bytes + 3u) & ~3u) <= UI_FONT_STAGE_BYTES,
              "font fits the boot staging buffer (else never uploaded)");
        CHECK(p->raw_bytes + 148u == font->total_bytes,
              "raw glyphs + 148 B header = EVE blob size");
        CHECK(p->data_bytes > 0 && p->data_bytes < 20000, "packed size is sane");
        CHECK(puff(raw, &destlen, p->data, &srclen) == 0, "payload inflates");
        CHECK(destlen == p->raw_bytes, "inflated size matches the table");
        CHECK(crc32_bytes(raw, destlen) == p->crc32, "payload CRC matches");
    }

    /* The board staging size must be shared with main.c. */
    {
        FILE *fmain = fopen("apps/composer/core/app_screen.c", "rb");
        char src[1 << 20];
        size_t n = 0;

        CHECK(fmain != NULL, "app_screen.c is readable for the stage-size check");
        if (fmain) {
            n = fread(src, 1, sizeof src - 1, fmain);
            fclose(fmain);
            src[n] = '\0';
            CHECK(strstr(src, "UI_FONT_STAGE_BYTES") != NULL,
                  "app_screen.c uses UI_FONT_STAGE_BYTES from ui/fonts.h");
        }
    }

    /* The two 11 px faces have identical rasters; only tracking differs. */
    CHECK(ui_font_packed[UI_FONT_BT_11].data ==
          ui_font_packed[UI_FONT_LEG_11].data,
          "duplicate raster shares one payload");
    CHECK(ui_font_packed[UI_FONT_BT_11].crc32 ==
          ui_font_packed[UI_FONT_LEG_11].crc32,
          "duplicate raster shares one CRC");

    printf("test_font_packed: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
