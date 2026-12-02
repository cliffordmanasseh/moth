#include "ui/ui_fmt.h"

#include <stdint.h>
#include <string.h>

enum {
    FL_LEFT  = 1u << 0,
    FL_PLUS  = 1u << 1,
    FL_SPACE = 1u << 2,
    FL_ZERO  = 1u << 3,
    FL_HASH  = 1u << 4,
    FL_LONG  = 1u << 5
};

typedef struct {
    char *dst;
    size_t cap;
    size_t pos;
} fmt_out_t;

static void out_ch(fmt_out_t *o, char ch)
{
    if (o->dst && o->pos + 1u < o->cap)
        o->dst[o->pos] = ch;
    o->pos++;
}

static void out_rep(fmt_out_t *o, char ch, int count)
{
    for (int i = 0; i < count; i++)
        out_ch(o, ch);
}

static void out_emit(fmt_out_t *o, const char *pfx, int pfx_len,
                     const char *body, int body_len, int lead_zeros,
                     unsigned flags, int width)
{
    int total = pfx_len + lead_zeros + body_len;
    int pad = (width > total) ? (width - total) : 0;
    int left = (flags & FL_LEFT) != 0u;
    int zpad = !left && (flags & FL_ZERO) != 0u;

    if (!left && !zpad)
        out_rep(o, ' ', pad);
    for (int i = 0; i < pfx_len; i++)
        out_ch(o, pfx[i]);
    if (zpad)
        out_rep(o, '0', pad);
    out_rep(o, '0', lead_zeros);
    for (int i = 0; i < body_len; i++)
        out_ch(o, body[i]);
    if (left)
        out_rep(o, ' ', pad);
}

static int fmt_u_rev(char *buf, unsigned long v, unsigned base, int upper)
{
    static const char lo[] = "0123456789abcdef";
    static const char hi[] = "0123456789ABCDEF";
    const char *dig = upper ? hi : lo;
    int n = 0;

    if (v == 0u) {
        buf[n++] = '0';
        return n;
    }
    while (v != 0u) {
        buf[n++] = dig[v % base];
        v /= base;
    }
    return n;
}

static void rev_str(char *buf, int n)
{
    for (int i = 0, j = n - 1; i < j; i++, j--) {
        char t = buf[i];
        buf[i] = buf[j];
        buf[j] = t;
    }
}

static void fmt_fixed(fmt_out_t *o, long sv, unsigned flags, int width,
                      int prec)
{
    unsigned long uv;
    char pfx[2] = { 0, 0 };
    int pfx_len = 0;
    char body[32];
    int blen = 0;
    unsigned long ip;
    unsigned long fp;
    unsigned long div = 1UL;
    /* 20 digits + sign covers a full 64-bit unsigned long (the d/x paths use
     * 24); the fixed-point integer part can never be wider than the value. */
    char ibuf[24];
    int in;

    if (prec < 0) prec = 0;
    if (prec > 6) prec = 6;
    for (int i = 0; i < prec; i++)
        div *= 10UL;

    if (sv < 0) {
        uv = (unsigned long)(-(sv + 1L)) + 1UL;
        pfx[pfx_len++] = '-';
    } else {
        uv = (unsigned long)sv;
        if (flags & FL_PLUS) pfx[pfx_len++] = '+';
        else if (flags & FL_SPACE) pfx[pfx_len++] = ' ';
    }

    ip = uv / div;
    fp = uv % div;
    in = fmt_u_rev(ibuf, ip, 10u, 0);
    rev_str(ibuf, in);
    memcpy(body, ibuf, (size_t)in);
    blen = in;
    if (prec > 0 || (flags & FL_HASH)) {
        body[blen++] = '.';
        for (int d = prec - 1; d >= 0; d--) {
            body[blen + d] = (char)('0' + (int)(fp % 10UL));
            fp /= 10UL;
        }
        blen += prec;
    }
    out_emit(o, pfx, pfx_len, body, blen, 0, flags, width);
}

int ui_vsnprintf(char *dst, size_t cap, const char *fmt, va_list ap)
{
    fmt_out_t o = { dst, cap, 0u };
    const char *p = fmt ? fmt : "";

    while (*p) {
        unsigned flags = 0u;
        int width = 0;
        int prec = -1;
        int neg = 0;

        if (*p != '%') {
            out_ch(&o, *p++);
            continue;
        }
        p++;
        if (*p == '%') {
            out_ch(&o, *p++);
            continue;
        }

        /* Flags */
        for (;;) {
            if (*p == '-') flags |= FL_LEFT;
            else if (*p == '+') flags |= FL_PLUS;
            else if (*p == ' ') flags |= FL_SPACE;
            else if (*p == '0') flags |= FL_ZERO;
            else if (*p == '#') flags |= FL_HASH;
            else break;
            p++;
        }

        /* Width */
        if (*p == '*') {
            width = va_arg(ap, int);
            if (width < 0) {
                flags |= FL_LEFT;
                width = -width;
            }
            p++;
        } else {
            while (*p >= '0' && *p <= '9') {
                width = width * 10 + (*p - '0');
                p++;
            }
        }

        /* Precision */
        if (*p == '.') {
            p++;
            prec = 0;
            if (*p == '*') {
                prec = va_arg(ap, int);
                if (prec < 0) prec = -1;
                p++;
            } else {
                while (*p >= '0' && *p <= '9') {
                    prec = prec * 10 + (*p - '0');
                    p++;
                }
            }
        }

        /* Length modifier (l, h, z) */
        if (*p == 'l') {
            flags |= FL_LONG;
            p++;
            if (*p == 'l') p++;
        } else if (*p == 'h') {
            p++;
            if (*p == 'h') p++;
        } else if (*p == 'z') {
            if (sizeof(size_t) > sizeof(unsigned int))
                flags |= FL_LONG;
            p++;
        }

        switch (*p) {
        case '\0':
            break;
        case 'c': {
            char ch = (char)va_arg(ap, int);
            out_emit(&o, NULL, 0, &ch, 1, 0, flags & ~FL_ZERO, width);
            p++;
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            int slen = 0;
            if (!s) s = "(null)";
            while (s[slen] && (prec < 0 || slen < prec))
                slen++;
            out_emit(&o, NULL, 0, s, slen, 0, flags & ~FL_ZERO, width);
            p++;
            break;
        }
        case 'd':
        case 'i': {
            long sv = (flags & FL_LONG) ? va_arg(ap, long)
                                        : (long)va_arg(ap, int);
            unsigned long uv;
            char pfx[2] = { 0, 0 };
            int pfx_len = 0;
            char body[24];
            const char *bp = "";
            int n = 0;
            int lead = 0;

            if (sv < 0) {
                neg = 1;
                uv = (unsigned long)(-(sv + 1L)) + 1UL;
            } else {
                uv = (unsigned long)sv;
            }
            if (neg) pfx[pfx_len++] = '-';
            else if (flags & FL_PLUS) pfx[pfx_len++] = '+';
            else if (flags & FL_SPACE) pfx[pfx_len++] = ' ';

            if (!(prec == 0 && uv == 0u)) {
                n = fmt_u_rev(body, uv, 10u, 0);
                rev_str(body, n);
                bp = body;
            }
            if (prec >= 0) {
                flags &= ~FL_ZERO;
                if (prec > n) lead = prec - n;
            }
            out_emit(&o, pfx, pfx_len, bp, n, lead, flags, width);
            p++;
            break;
        }
        case 'u':
        case 'x':
        case 'X':
        case 'p': {
            char spec = *p++;
            unsigned base = (spec == 'u') ? 10u : 16u;
            int upper = (spec == 'X');
            unsigned long uv;
            char pfx[2] = { 0, 0 };
            int pfx_len = 0;
            char body[24];
            const char *bp = "";
            int n = 0;
            int lead = 0;

            if (spec == 'p') {
                uintptr_t pv = (uintptr_t)va_arg(ap, void *);
                if (pv == 0u) {
                    out_emit(&o, NULL, 0, "(nil)", 5, 0, flags & ~FL_ZERO, width);
                    break;
                }
                uv = (unsigned long)pv;
                pfx[pfx_len++] = '0';
                pfx[pfx_len++] = 'x';
            } else {
                uv = (flags & FL_LONG) ? va_arg(ap, unsigned long)
                                       : (unsigned long)va_arg(ap, unsigned int);
                if ((flags & FL_HASH) && base == 16u && uv != 0u) {
                    pfx[pfx_len++] = '0';
                    pfx[pfx_len++] = upper ? 'X' : 'x';
                }
            }
            if (!(prec == 0 && uv == 0u)) {
                n = fmt_u_rev(body, uv, base, upper);
                rev_str(body, n);
                bp = body;
            }
            if (prec >= 0) {
                flags &= ~FL_ZERO;
                if (prec > n) lead = prec - n;
            }
            out_emit(&o, pfx, pfx_len, bp, n, lead, flags, width);
            break;
        }
        case 'D': {
            long sv = (flags & FL_LONG) ? va_arg(ap, long)
                                        : (long)va_arg(ap, int);
            fmt_fixed(&o, sv, flags, width, prec);
            p++;
            break;
        }
        case 'f':
        case 'F': {
            /* Floating-point arguments arrive here as double (variadic
             * promotion); the firmware builds without double, so the
             * conversion is not supported.  Print the literal spec so a
             * stray %f is visible rather than silently wrong. */
            out_ch(&o, '%');
            out_ch(&o, *p++);
            break;
        }
        default:
            out_ch(&o, '%');
            out_ch(&o, *p++);
            break;
        }
    }

    if (dst && cap > 0u) {
        size_t nul = (o.pos < cap) ? o.pos : (cap - 1u);
        dst[nul] = '\0';
    }
    return (int)o.pos;
}

int ui_snprintf(char *dst, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = ui_vsnprintf(dst, cap, fmt, ap);
    va_end(ap);
    return n;
}
