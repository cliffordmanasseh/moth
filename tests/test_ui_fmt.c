#include "ui/ui_fmt.h"

#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static int g_checks = 0;
static int g_fails = 0;

static void check_fmt(size_t cap, const char *fmt, ...)
{
    char ref[256];
    char got[256];
    va_list ap1, ap2;
    int rn, gn;

    memset(ref, 0xA5, sizeof ref);
    memset(got, 0xA5, sizeof got);

    va_start(ap1, fmt);
    va_copy(ap2, ap1);
    rn = vsnprintf(cap ? ref : NULL, cap, fmt, ap1);
    gn = ui_vsnprintf(cap ? got : NULL, cap, fmt, ap2);
    va_end(ap2);
    va_end(ap1);

    g_checks++;
    if (rn != gn || memcmp(ref, got, sizeof ref) != 0) {
        g_fails++;
        fprintf(stderr, "FAIL fmt=%s cap=%zu: libc(%d)='%s' vs ui(%d)='%s'\n",
                fmt, cap, rn, cap ? ref : "(null)", gn, cap ? got : "(null)");
    }
}

static void check_expect(const char *fmt, int arg, const char *want)
{
    char got[64];

    ui_snprintf(got, sizeof got, fmt, arg);
    g_checks++;
    if (strcmp(got, want) != 0) {
        g_fails++;
        fprintf(stderr, "FAIL expect fmt=%s: want '%s' got '%s'\n",
                fmt, want, got);
    }
}

static void check_ui_snprintf_direct(void)
{
    char got[64];
    int gn = ui_snprintf(got, sizeof got, "T%02d %s %.1D", 4, "WAVE",
                         ui_fix(120.5f, 1));

    g_checks++;
    if (gn != 14 || strcmp(got, "T04 WAVE 120.5") != 0) {
        g_fails++;
        fprintf(stderr, "FAIL direct: (%d)='%s'\n", gn, got);
    }
}

int main(void)
{
    /* Integers: %d, %+d, %02d, %03d, %ld, %u, %02u */
    const int ivals[] = { 0, 1, -1, 7, -7, 12, 99, 100, -123, 32767, -32768,
                          INT_MAX, INT_MIN };
    for (size_t i = 0; i < sizeof ivals / sizeof ivals[0]; i++) {
        int v = ivals[i];
        check_fmt(64, "%d", v);
        check_fmt(64, "%+d", v);
        check_fmt(64, "% d", v);
        check_fmt(64, "%02d", v);
        check_fmt(64, "%03d", v);
        check_fmt(64, "%6d", v);
        check_fmt(64, "%-6d", v);
        check_fmt(64, "%+dst", v);
        check_fmt(64, "%u", (unsigned)v);
        check_fmt(64, "%02u", (unsigned)(v & 0xFF));
        check_fmt(64, "%x", (unsigned)v);
        check_fmt(64, "%02X", (unsigned)(v & 0xFF));
        check_fmt(64, "%04X", (unsigned)(v & 0xFFFF));
        check_fmt(64, "%06X", (unsigned)(v & 0xFFFFFF));
        check_fmt(64, "%08X", (unsigned)v);
    }
    check_fmt(64, "%ld", 0L);
    check_fmt(64, "%ld", -1234567L);
    check_fmt(64, "%ld", LONG_MIN);
    check_fmt(64, "%ld", LONG_MAX);
    check_fmt(64, "SEED %08lX", 0x1A2B3C4DUL);
    check_fmt(64, "SEED %08lX", 0UL);

    /* Strings, precision truncation, padding, %c, %% */
    check_fmt(64, "%s", "SUBTRACTIVE");
    check_fmt(64, "%s", "");
    check_fmt(64, "%-12s", "ABC");
    check_fmt(64, "%12s", "ABC");
    check_fmt(64, "%.8s", "ABCDEFGHIJKL");
    check_fmt(64, "%.15s", "12345678901234567890");
    check_fmt(64, "%.16s", "SHORT");
    check_fmt(64, "%.23s", "EXACTLY_23_CHARS_STRING");
    check_fmt(64, "%.40s", "LONGER THAN 40 CHARACTERS TEST STRING HERE NOW");
    check_fmt(64, "%.63s %.8s", "ALPHA", "BETAGAMMA");
    check_fmt(64, "%c", 'A');
    check_fmt(64, "%c%u", 'B', 12u);
    check_fmt(64, "VOL %u%%  stage 0x%02X", 85u, 0x0Au);
    check_fmt(64, "%%");

    /* Fixed point (%D): a scaled integer, so no double is ever promoted.
     * The expected text is written out literally instead of comparing to
     * libc's %f, which would drag double back into the test and allow a
     * different rounding rule to pass silently. */
    struct { float v; int prec; const char *want; } fvals[] = {
        {   0.0f, 1, "0.0" },      {   0.05f, 1, "0.1" },
        {   0.1f, 2, "0.10" },     {   0.25f, 2, "0.25" },
        {   0.5f, 1, "0.5" },      {   0.75f, 2, "0.75" },
        {   0.99f, 1, "1.0" },     {   1.0f, 2, "1.00" },
        {   1.25f, 2, "1.25" },    {   1.35f, 2, "1.35" },
        {   1.999f, 1, "2.0" },    {  -0.05f, 1, "-0.1" },
        {  -0.1f, 2, "-0.10" },    {  -0.5f, 1, "-0.5" },
        {  -1.25f, 2, "-1.25" },   { -24.5f, 1, "-24.5" },
        {  12.34f, 2, "12.34" },   { 120.0f, 1, "120.0" },
        { 120.5f, 1, "120.5" },    { 18000.0f, 2, "18000.00" },
        { 44100.0f, 1, "44100.0" },
    };
    for (size_t i = 0; i < sizeof fvals / sizeof fvals[0]; i++) {
        char got[64];
        const char *fmt = fvals[i].prec == 1 ? "%.1D" : "%.2D";
        ui_snprintf(got, sizeof got, fmt, ui_fix(fvals[i].v, fvals[i].prec));
        g_checks++;
        if (strcmp(got, fvals[i].want) != 0) {
            g_fails++;
            fprintf(stderr, "FAIL fixed %s(%d): want '%s' got '%s'\n",
                    fmt, fvals[i].prec, fvals[i].want, got);
        }
    }

    /* Fixed point with flags and suffixes, and %f refused (no double). */
    check_expect("%+.1DdB", ui_fix(-12.5f, 1), "-12.5dB");
    check_expect("%+.1DdB", ui_fix(3.25f, 1), "+3.3dB");
    check_expect("%.2D s", ui_fix(0.5f, 2), "0.50 s");
    check_expect("%.3D Hz", ui_fix(7.5f, 3), "7.500 Hz");
    check_expect("%.4D m", ui_fix(0.1234f, 4), "0.1234 m");
    check_expect("%.2Dx", ui_fix(2.0f, 2), "2.00x");
    check_expect("%.1D", ui_fix(-0.04f, 1), "0.0");   /* -0.0 prints unsigned */
    check_expect("%.0D", ui_fix(1.0f / 0.0f, 0), "2147483520"); /* +inf clamps */
    check_expect("%.0D", ui_fix(-1.0f / 0.0f, 0), "-2147483520");
    {
        char got[8];

        ui_snprintf(got, sizeof got, "%f", 1.0);
        g_checks++;
        if (strcmp(got, "%f") != 0) {   /* echoed, never formatted */
            g_fails++;
            fprintf(stderr, "FAIL %%f echo: got '%s'\n", got);
        }
    }

    /* Every composite tree pattern used in apps/composer and ui/ */
    check_fmt(64, "T%02d %s %s", 1, "SUB", "INIT");
    check_fmt(64, "T%02d %s · %s", 3, "GEN", "LIFE");
    check_fmt(64, "T%02u · %.16s", 16u, "LONG TRACK NAME X");
    check_fmt(64, "T%02u · %u BAR%s", 2u, 4u, "S");
    check_fmt(64, "T%02d · %s · %d/%d", 1, "SUB", 1, 5);
    check_fmt(64, "SONG %02d/%02d · %c x%d · bar %d/%d", 1, 16, 'A', 4, 2, 8);
    check_fmt(64, "STEP %02d/%u %s V%d L%d C%d %s%s%s",
              3, 16u, "C-4", 100, 12, 80, "T", "", "");
    check_fmt(64, "BRT %+d  TILT %+d dB", 5, -3);
    check_fmt(64, "A:%04X %s  B:%04X %s  MSK:%04X",
              0x1234u, "ON", 0xABCDu, "OFF", 0x0F0Fu);
    check_fmt(64, "H%u B%06X  fmt%u st%u w%u h%u ptr%06X %s",
              12u, 0x123456u, 2u, 16u, 32u, 48u, 0x00BEEFu, "OK");
    check_fmt(64, "Pixel at (%d, %d) color #%06X", 10, 20, 0xFF00AAu);
    check_fmt(64, "REST S%02u", 9u);
    check_fmt(64, "%s %02d", "SLOT", 8);
    check_fmt(64, "-.%03d", 42);
    check_fmt(64, ".%03d", 7);

    /* Truncation and buffer boundary behavior */
    check_fmt(0, "HELLO %d", 123);
    check_fmt(1, "HELLO %d", 123);
    check_fmt(5, "HELLO %d", 123);
    check_fmt(6, "HELLO", 0);
    check_fmt(7, "T%02d %s", 1, "SUB");

    check_ui_snprintf_direct();

    printf("test_ui_fmt: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
