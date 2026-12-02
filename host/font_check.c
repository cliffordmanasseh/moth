#include "ui/fonts.h"

#include <stdio.h>
#include <string.h>

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int check_one(const ui_font_t *f)
{
    uint32_t fmt = rd32(f->header + 0x80);
    uint32_t stride = rd32(f->header + 0x84);
    uint32_t width = rd32(f->header + 0x88);
    uint32_t height = rd32(f->header + 0x8C);
    uint32_t ptr = rd32(f->header + 0x90);
    uint32_t count = (uint32_t)(f->last_char - f->first_char + 1);
    uint32_t glyph_bytes = stride * height;
    int fail = 0;

    if (fmt != 2u) {
        printf("  FAIL fmt=%u (want 2)\n", (unsigned)fmt);
        fail = 1;
    }
    if (stride != (width + 1u) / 2u) {
        printf("  FAIL stride=%u (want (w+1)/2=%u)\n", (unsigned)stride,
               (unsigned)((width + 1u) / 2u));
        fail = 1;
    }
    if ((int)width != f->cell_w || (int)height != f->cell_h) {
        printf("  FAIL header cell %ux%u != table %dx%d\n", (unsigned)width,
               (unsigned)height, f->cell_w, f->cell_h);
        fail = 1;
    }
    if (ptr != f->ram_g_base + 148u) {
        printf("  FAIL ptr=0x%06X (want base+0x94=0x%06X)\n",
               (unsigned)(ptr & 0xFFFFFFu),
               (unsigned)((f->ram_g_base + 148u) & 0xFFFFFFu));
        fail = 1;
    }
    if (f->total_bytes != 148u + (size_t)count * glyph_bytes) {
        printf("  FAIL total_bytes=%lu (want %lu)\n",
               (unsigned long)f->total_bytes,
               (unsigned long)(148u + (size_t)count * glyph_bytes));
        fail = 1;
    }
    if (memcmp(f->header, f->widths, 128) != 0) {
        printf("  FAIL header widths[128] != ui_fonts[].widths\n");
        fail = 1;
    }

    printf("  header: fmt%u stride%u w%u h%u ptr%06X %s\n", (unsigned)fmt,
           (unsigned)stride, (unsigned)width, (unsigned)height,
           (unsigned)(ptr & 0xFFFFFFu), fail ? "BAD" : "OK");
    printf("  widths: table==header %s  w[32]=%u w[48]=%u w[65]=%u  "
           "range %d..%d\n",
           memcmp(f->header, f->widths, 128) == 0 ? "YES" : "NO",
           (unsigned)f->widths[32], (unsigned)f->widths[48],
           (unsigned)f->widths[65], f->first_char, f->last_char);
    printf("  glyphs: %u cells, %u bytes each, total %lu; "
           "index = code - %d (0 -> %d, A -> %d)\n",
           (unsigned)count, (unsigned)glyph_bytes,
           (unsigned long)f->total_bytes, f->first_char,
           ('0' >= f->first_char && '0' <= f->last_char)
               ? '0' - f->first_char : -1,
           ('A' >= f->first_char && 'A' <= f->last_char)
               ? 'A' - f->first_char : -1);
    return fail;
}

static int check_reference(const char *path)
{
    FILE *fp = fopen(path, "rb");
    uint8_t hdr[148];
    uint32_t fmt, stride, width, height, ptr;

    if (!fp) {
        printf("reference %s: not found (skipped)\n", path);
        return 0;
    }
    if (fread(hdr, 1, sizeof hdr, fp) != sizeof hdr) {
        fclose(fp);
        printf("reference %s: short read\n", path);
        return 1;
    }
    fclose(fp);

    fmt = rd32(hdr + 0x80);
    stride = rd32(hdr + 0x84);
    width = rd32(hdr + 0x88);
    height = rd32(hdr + 0x8C);
    ptr = rd32(hdr + 0x90);

    printf("reference %s\n", path);
    printf("  fmt%u stride%u w%u h%u ptr%06X  rule: stride=(w+1)/2, "
           "ptr=base+0x94\n", (unsigned)fmt, (unsigned)stride,
           (unsigned)width, (unsigned)height, (unsigned)(ptr & 0xFFFFFFu));

    if (fmt != 2u || stride != (width + 1u) / 2u || ptr < 148u ||
        (ptr - 148u) > 0xFFFFFu || ((ptr - 148u) & 3u) != 0u) {
        printf("  reference itself is not the expected L4 layout\n");
        return 1;
    }
    printf("  base 0x%06X; pointer is base+0x94 as required\n",
           (unsigned)((ptr - 148u) & 0xFFFFFFu));
    return 0;
}

int main(int argc, char **argv)
{
    const char *ref = (argc > 1) ? argv[1] : "sdk/assets/fonts/archivo28.eve";
    int i, fails = 0;

    fails += check_reference(ref);

    printf("\napplication fonts\n");
    for (i = 0; i < UI_FONT_COUNT; i++) {
        printf("%s: handle %u base 0x%06X cell %dx%d %d..%d\n",
               ui_fonts[i].name, (unsigned)ui_fonts[i].handle,
               (unsigned)ui_fonts[i].ram_g_base, ui_fonts[i].cell_w,
               ui_fonts[i].cell_h, ui_fonts[i].first_char,
               ui_fonts[i].last_char);
        fails += check_one(&ui_fonts[i]);
    }

    printf("\nhandle uniqueness\n");
    for (i = 0; i < UI_FONT_COUNT; i++) {
        int j, n = 0;

        for (j = 0; j < UI_FONT_COUNT; j++)
            if (ui_fonts[j].handle == ui_fonts[i].handle) n++;
        if (n > 1)
            printf("  handle %u: %d entries (alias group)\n",
                   (unsigned)ui_fonts[i].handle, n);
    }

    printf("\nRESULT: %s (%d failure%s)\n", fails ? "FAIL" : "PASS", fails,
           fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
