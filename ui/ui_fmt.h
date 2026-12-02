#ifndef UI_FMT_H
#define UI_FMT_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
/* Not used: ui_snprintf accepts the custom D conversion, so claiming a
 * printf format attribute would make -Wformat reject every call. */
#define UI_FMT_ATTR(a, b)
#else
#define UI_FMT_ATTR(a, b)
#endif

/* Minimal snprintf/vsnprintf replacement for firmware UI formatting.
 * Supports: flags (-, +, space, 0, #), width (* or digits),
 * precision (.* or .digits), length (l, h), and conversions
 * d, i, u, x, X, c, s, D, p, %. */

/* Fixed-point conversion for the D conversion (%.[prec]D).
 *
 * A C variadic call always promotes a float argument to double, which pulls
 * the soft-double library into the image, so the formatter never accepts a
 * floating-point argument.  Scale the value here instead and pass the
 * rounded integer to ui_snprintf with a D conversion:
 *
 *     ui_snprintf(out, cap, "%+.1DdB", ui_fix(v, 1));
 *
 * prints e.g. "-12.5dB".  The D conversion divides by 10^prec; the precision
 * field selects the number of decimals (default 0, max 6).
 *
 * NaN and out-of-range values clamp so the result is always printable. */
static inline int ui_fix(float v, int prec)
{
    static const float p10[7] = {
        1.0f, 10.0f, 100.0f, 1000.0f, 10000.0f, 100000.0f, 1000000.0f
    };
    float s;

    if (prec < 0) prec = 0;
    if (prec > 6) prec = 6;
    s = v * p10[prec];
    if (!(s == s)) return 0;                       /* NaN */
    if (s > 2147483520.0f) s = 2147483520.0f;
    else if (s < -2147483520.0f) s = -2147483520.0f;
    return (int)(s >= 0.0f ? s + 0.5f : s - 0.5f);
}

int ui_vsnprintf(char *dst, size_t cap, const char *fmt, va_list ap);
int ui_snprintf(char *dst, size_t cap, const char *fmt, ...) UI_FMT_ATTR(3, 4);

#endif /* UI_FMT_H */
