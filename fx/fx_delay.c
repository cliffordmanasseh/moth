#include "fx/fx_delay.h"
#include "rt/fastmath.h"
#include "fx/fx_delay_kernel.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>

#if PLAY
#define FX_DELAY_RATE FX_HALF_RATE
#else
#define FX_DELAY_RATE FX_SAMPLE_RATE
#endif

void fx_delay_params_default(fx_delay_params_t *p)
{
    p->time_ms = 375.0f;
    p->sync_div = FX_DELAY_SYNC_1_8D;
    p->bpm = 120.0f;
    p->feedback = 0.4f;
    p->hpf_hz = 100.0f;
    p->lpf_hz = 8000.0f;
    p->sat_drive = 0.2f;
    p->wow_depth = 0.1f;
    p->mix = 0.3f;
    p->pingpong = 1;
}

void fx_delay_init(fx_delay_t *st)
{
    memset(st, 0, sizeof(*st));
    st->enabled = 1;
#ifndef __arm__
    st->lines = calloc(1, sizeof(*st->lines));
#endif
    if (st->lines) memset(st->lines, 0, sizeof(*st->lines));
    fx_delay_params_t def;
    fx_delay_params_default(&def);
    fx_delay_prepare(st, &def);
}

void fx_delay_attach(fx_delay_t *st, fx_delay_lines_t *lines)
{
    if (!st) return;
    st->lines = lines;
    if (lines) memset(lines, 0, sizeof(*lines));
}

float fx_delay_calc_sync_samples(fx_delay_sync_t div, float bpm)
{
    if (bpm < 20.0f) {
        bpm = 20.0f;
    }
    float quarter_s = 60.0f / bpm;
    float beats = 1.0f;

    switch (div) {
    case FX_DELAY_SYNC_1_32:  beats = 0.125f; break;
    case FX_DELAY_SYNC_1_16T: beats = 4.0f / 24.0f; break;
    case FX_DELAY_SYNC_1_16:  beats = 0.25f; break;
    case FX_DELAY_SYNC_1_16D: beats = 0.375f; break;
    case FX_DELAY_SYNC_1_8T:  beats = 4.0f / 12.0f; break;
    case FX_DELAY_SYNC_1_8:   beats = 0.5f; break;
    case FX_DELAY_SYNC_1_8D:  beats = 0.75f; break;
    case FX_DELAY_SYNC_1_4T:  beats = 4.0f / 6.0f; break;
    case FX_DELAY_SYNC_1_4:   beats = 1.0f; break;
    case FX_DELAY_SYNC_1_4D:  beats = 1.5f; break;
    case FX_DELAY_SYNC_1_2T:  beats = 4.0f / 3.0f; break;
    case FX_DELAY_SYNC_1_2:   beats = 2.0f; break;
    case FX_DELAY_SYNC_1_2D:  beats = 3.0f; break;
    case FX_DELAY_SYNC_1_1:   beats = 4.0f; break;
    default:                  beats = 1.0f; break;
    }

    float samples = fast_roundf(beats * quarter_s * FX_DELAY_RATE);
    if (samples < 1.0f) {
        samples = 1.0f;
    }
    if (samples > (float)(FX_DELAY_MAX_FRAMES - 100)) {
        samples = (float)(FX_DELAY_MAX_FRAMES - 100);
    }
    return samples;
}

void fx_delay_prepare(fx_delay_t *st, const fx_delay_params_t *p)
{
    if (p->sync_div != FX_DELAY_SYNC_FREE) {
        st->delay_samples = fx_delay_calc_sync_samples(p->sync_div, p->bpm);
    } else {
        float samples = fast_roundf(p->time_ms * 0.001f * FX_DELAY_RATE);
        if (samples < 1.0f) {
            samples = 1.0f;
        }
        if (samples > (float)(FX_DELAY_MAX_FRAMES - 100)) {
            samples = (float)(FX_DELAY_MAX_FRAMES - 100);
        }
        st->delay_samples = samples;
    }

    st->feedback = p->feedback;
    if (st->feedback < 0.0f) {
        st->feedback = 0.0f;
    }
    if (st->feedback > 1.1f) {
        st->feedback = 1.1f;
    }

    float hpf = p->hpf_hz;
    if (hpf < 10.0f) hpf = 10.0f;
    if (hpf > 4000.0f) hpf = 4000.0f;
    st->hpf_alpha = 1.0f - fast_expf(-2.0f * 3.14159265f * hpf / FX_DELAY_RATE);

    float lpf = p->lpf_hz;
    if (lpf < 200.0f) lpf = 200.0f;
    if (lpf > FX_DELAY_RATE * 0.49f) lpf = FX_DELAY_RATE * 0.49f;
    st->lpf_alpha = 1.0f - fast_expf(-2.0f * 3.14159265f * lpf / FX_DELAY_RATE);

    st->sat_drive = p->sat_drive;
    st->mix = p->mix;
    st->pingpong = p->pingpong ? 1u : 0u;

    /* Wow LFO: 0.5 Hz rate, modulation up to 10 samples.  Store the
     * quadrature step as cos/sin so the process loop has no trig calls. */
    float inc = 2.0f * 3.14159265f * 0.5f / FX_DELAY_RATE;
    st->lfo_cos = fast_cosf(inc);
    st->lfo_sin = fast_sinf(inc);
    if (st->lfo_c == 0.0f && st->lfo_s == 0.0f) {
        st->lfo_c = 1.0f;
        st->lfo_s = 0.0f;
    }
    st->wow_amplitude = p->wow_depth * 10.0f;
}

void fx_delay_copy_prepared(fx_delay_t *dst, const fx_delay_t *src)
{
    if (!dst || !src) return;
    dst->delay_samples = src->delay_samples;
    dst->feedback = src->feedback;
    dst->hpf_alpha = src->hpf_alpha;
    dst->lpf_alpha = src->lpf_alpha;
    dst->sat_drive = src->sat_drive;
    dst->mix = src->mix;
    dst->pingpong = src->pingpong;
    dst->lfo_cos = src->lfo_cos;
    dst->lfo_sin = src->lfo_sin;
    dst->wow_amplitude = src->wow_amplitude;
}

/* Per-block windows for the SDRAM line.  With the delay longer than the
 * block, one block reads a contiguous run of the ring (the wow LFO moves the
 * read point by at most +/-10 samples) and never reads what it writes, so
 * the run is copied in once and the block's writes are copied out once.
 * The arithmetic is the same as the per-sample path (bit-exact). */
#define DL_WIN 64u

FX_INLINE float dl_l(uint32_t w) { return (float)(int16_t)(w & 0xFFFFu); }
FX_INLINE float dl_r(uint32_t w) { return (float)(int16_t)(w >> 16); }
FX_INLINE uint32_t dl_pack(float l, float r)
{
    /* L and R interleaved: scale both, then convert both. */
    float sl = l * 32767.0f;
    float sr = r * 32767.0f;
    int16_t il = (int16_t)sl;
    int16_t ir = (int16_t)sr;

    return (uint32_t)(uint16_t)il | ((uint32_t)(uint16_t)ir << 16);
}

/* fx_softclip on two independent values, interleaved and branch-free:
 * x - (((4/27) * x) * x) * x, replaced by -1 / +1 beyond -1.5 / +1.5 (the
 * polynomial is evaluated either way and discarded when clamped). */
FX_INLINE void dl_softclip2(float *pa, float *pb)
{
    float xa = *pa, xb = *pb;
    float ka = (4.0f / 27.0f) * xa, kb = (4.0f / 27.0f) * xb;

    ka = ka * xa;
    kb = kb * xb;
    ka = ka * xa;
    kb = kb * xb;
    float ra = xa - ka, rb = xb - kb;

    ra = (xa <= -1.5f) ? -1.0f : ra;
    rb = (xb <= -1.5f) ? -1.0f : rb;
    ra = (xa >= 1.5f) ? 1.0f : ra;
    rb = (xb >= 1.5f) ? 1.0f : rb;
    *pa = ra;
    *pb = rb;
}

static FX_RAMFUNC_HI void dl_copy_in(uint32_t *dst, const uint32_t *ring,
                                  uint32_t start, uint32_t n)
{
    uint32_t a = FX_DELAY_MAX_FRAMES - start;

    if (a > n) a = n;
    for (uint32_t i = 0; i < a; i++) dst[i] = ring[start + i];
    for (uint32_t i = a; i < n; i++) dst[i] = ring[i - a];
}

static FX_RAMFUNC_HI void dl_copy_out(uint32_t *ring, uint32_t start,
                                   const uint32_t *src, uint32_t n)
{
    uint32_t a = FX_DELAY_MAX_FRAMES - start;

    if (a > n) a = n;
    for (uint32_t i = 0; i < a; i++) ring[start + i] = src[i];
    for (uint32_t i = a; i < n; i++) ring[i - a] = src[i];
}

static FX_RAMFUNC_HI __attribute__((noinline))
int fx_delay_pass1_wrap(const fx_delay_t *st, uint32_t frames,
                        uint32_t *i0s, float *fracs,
                        uint32_t *out_start, uint32_t *out_span,
                        float *io_c, float *io_s)
{
    const float base_del = st->delay_samples;
    const float wow_amp = st->wow_amplitude;
    const float lfo_cos = st->lfo_cos;
    const float lfo_sin = st->lfo_sin;
    float c = *io_c, sn = *io_s;
    uint32_t wr = st->wr_pos;
    uint32_t start = 0, span = 0;

    for (uint32_t i = 0; i < frames; i++) {
        float nc = c * lfo_cos - sn * lfo_sin;
        float ns = sn * lfo_cos + c * lfo_sin;

        c = nc;
        sn = ns;
        float total_del = base_del + sn * wow_amp;
        if (total_del < 1.0f) total_del = 1.0f;

        uint32_t w = wr + i;
        if (w >= FX_DELAY_MAX_FRAMES) w -= FX_DELAY_MAX_FRAMES;
        float rd_f = (float)w - total_del;
        if (rd_f < 0.0f) rd_f += (float)FX_DELAY_MAX_FRAMES;
        else if (rd_f >= (float)FX_DELAY_MAX_FRAMES)
            rd_f -= (float)FX_DELAY_MAX_FRAMES;

        uint32_t i0 = (uint32_t)rd_f;
        fracs[i] = rd_f - (float)i0;
        if (i == 0)
            start = i0 >= 4u ? i0 - 4u : i0 + FX_DELAY_MAX_FRAMES - 4u;
        {
            int32_t rel = (int32_t)i0 - (int32_t)start;

            if (rel < 0) rel += (int32_t)FX_DELAY_MAX_FRAMES;
            if ((uint32_t)rel + 2u > DL_WIN) return 0;
            if ((uint32_t)rel + 2u > span) span = (uint32_t)rel + 2u;
            i0s[i] = (uint32_t)rel;
        }
    }
    *out_start = start;
    *out_span = span;
    *io_c = c;
    *io_s = sn;
    return 1;
}

static FX_RAMFUNC_HI __attribute__((noinline))
void fx_delay_short_fallback(fx_delay_t *st, const float *in_l,
                             const float *in_r, float *out_l, float *out_r,
                             uint32_t frames, float *io_c, float *io_s)
{
    const float base_del = st->delay_samples;
    const float fb = st->feedback;
    const float hpf_alpha = st->hpf_alpha;
    const float lpf_alpha = st->lpf_alpha;
    const float sat_mult = 1.0f + st->sat_drive;
    const float mix = st->mix;
    const float wow_amp = st->wow_amplitude;
    const float lfo_cos = st->lfo_cos;
    const float lfo_sin = st->lfo_sin;
    float lfo_c = *io_c, lfo_s = *io_s;
    uint32_t wr = st->wr_pos;
    uint32_t *ring = st->lines->buf;

    for (uint32_t i = 0; i < frames; i++) {
        float nc = lfo_c * lfo_cos - lfo_s * lfo_sin;
        float ns = lfo_s * lfo_cos + lfo_c * lfo_sin;
        lfo_c = nc;
        lfo_s = ns;
        float total_del = base_del + lfo_s * wow_amp;
        if (total_del < 1.0f) total_del = 1.0f;

        float rd_f = (float)wr - total_del;
        if (rd_f < 0.0f) {
            rd_f += (float)FX_DELAY_MAX_FRAMES;
            if (rd_f >= (float)FX_DELAY_MAX_FRAMES) rd_f = 0.0f;
        } else if (rd_f >= (float)FX_DELAY_MAX_FRAMES) {
            rd_f -= (float)FX_DELAY_MAX_FRAMES;
        }

        uint32_t i0 = (uint32_t)rd_f;
        float frac = rd_f - (float)i0;
        uint32_t i1 = (i0 + 1 < FX_DELAY_MAX_FRAMES) ? (i0 + 1) : 0;
        uint32_t a = ring[i0], b = ring[i1];

        float yl = (1.0f - frac) * dl_l(a) + frac * dl_l(b);
        float yr = (1.0f - frac) * dl_r(a) + frac * dl_r(b);
        yl *= (1.0f / 32768.0f);
        yr *= (1.0f / 32768.0f);

        float fb_l = yr * fb, fb_r = yl * fb;
        fb_l = fx_onepole_hp_step(&st->fb_hp_l, fb_l, hpf_alpha);
        fb_l = fx_onepole_lp_step(&st->fb_lp_l, fb_l, lpf_alpha);
        fb_r = fx_onepole_hp_step(&st->fb_hp_r, fb_r, hpf_alpha);
        fb_r = fx_onepole_lp_step(&st->fb_lp_r, fb_r, lpf_alpha);

        fb_l = fx_softclip(fb_l * sat_mult);
        fb_r = fx_softclip(fb_r * sat_mult);

        float wl = fx_softclip(in_l[i] + fb_l);
        float wrs = fx_softclip(in_r[i] + fb_r);
        ring[wr] = dl_pack(wl, wrs);
        wr = (wr + 1 < FX_DELAY_MAX_FRAMES) ? (wr + 1) : 0;
        out_l[i] = mix * yl;
        out_r[i] = mix * yr;
    }
    st->wr_pos = wr;
    *io_c = lfo_c;
    *io_s = lfo_s;
}

FX_RAMFUNC void fx_delay_process(fx_delay_t *st,
                      const float *restrict in_l, const float *restrict in_r,
                      float *restrict out_l, float *restrict out_r,
                      uint32_t frames)
{
    const float base_del = st->delay_samples;
    const float fb = st->feedback;
    const float hpf_alpha = st->hpf_alpha;
    const float lpf_alpha = st->lpf_alpha;
    const float sat_mult = 1.0f + st->sat_drive;
    const float mix = st->mix;
    const float wow_amp = st->wow_amplitude;
    const float lfo_cos = st->lfo_cos;
    const float lfo_sin = st->lfo_sin;
    float lfo_c = st->lfo_c;
    float lfo_s = st->lfo_s;
    uint32_t wr = st->wr_pos;
    uint32_t *ring = st->lines->buf;
    uint32_t i0s[FX_BLOCK_FRAMES];
    float fracs[FX_BLOCK_FRAMES];
    uint32_t win[DL_WIN];
    uint32_t wout[FX_BLOCK_FRAMES];
    uint32_t start = 0, span = 0;
    float mono[FX_BLOCK_FRAMES];
#if PLAY
    float in_hl[FX_BLOCK_FRAMES / 2], in_hr[FX_BLOCK_FRAMES / 2],
          out_hl[FX_BLOCK_FRAMES / 2], out_hr[FX_BLOCK_FRAMES / 2];
    float *orig_out_l = out_l, *orig_out_r = out_r;
    uint32_t half_rate = 0u;
    if ((frames & 1u) == 0u && frames <= FX_BLOCK_FRAMES && frames > 0u) {
        uint32_t half = frames >> 1;
        for (uint32_t i = 0; i < half; i++) {
            uint32_t j = i << 1;
            in_hl[i] = 0.5f * (in_l[j] + in_l[j + 1u]);
            in_hr[i] = 0.5f * (in_r[j] + in_r[j + 1u]);
        }
        in_l = in_hl;
        in_r = in_hr;
        out_l = out_hl;
        out_r = out_hr;
        frames = half;
        half_rate = 1u;
    }
#endif
    int windowed = frames <= FX_BLOCK_FRAMES &&
                   (frames + 6u) <= DL_WIN &&
                   base_del - wow_amp >= (float)(frames + 2u);

    /* MONO mode: feed both delay lines the same signal.  With identical
     * inputs and identical (zero) state the cross-fed feedback produces
     * identical L/R output, so the echoes stay centred. */
    if (!st->pingpong && frames <= FX_BLOCK_FRAMES) {
        for (uint32_t i = 0; i < frames; i++)
            mono[i] = 0.5f * (in_l[i] + in_r[i]);
        in_l = mono;
        in_r = mono;
    }

    /* Pass 1: read positions (wow LFO), exactly as the per-sample path. */
    if (windowed && wow_amp == 0.0f) {
        float rd_f = (float)wr - base_del;
        if (rd_f < 0.0f) rd_f += (float)FX_DELAY_MAX_FRAMES;
        else if (rd_f >= (float)FX_DELAY_MAX_FRAMES)
            rd_f -= (float)FX_DELAY_MAX_FRAMES;
        uint32_t i0 = (uint32_t)rd_f;
        float frac = rd_f - (float)i0;

        start = i0 >= 4u ? i0 - 4u : i0 + FX_DELAY_MAX_FRAMES - 4u;
        span = frames + 6u;
        for (uint32_t i = 0; i < frames; i++) {
            i0s[i] = 4u + i;
            fracs[i] = frac;
        }
    } else if (windowed && wr + frames < FX_DELAY_MAX_FRAMES &&
               (float)wr >= base_del + wow_amp + 4.0f &&
               base_del - wow_amp >= (float)(frames + 2u) &&
               (float)(wr + frames) - (base_del - wow_amp) + 2.0f < (float)FX_DELAY_MAX_FRAMES &&
               (2.0f * wow_amp + (float)frames + 8.0f) <= (float)DL_WIN) {
        float c = lfo_c, sn = lfo_s;
        float sn1 = sn * lfo_cos + c * lfo_sin;
        uint32_t i0_first = (uint32_t)((float)wr - (base_del + sn1 * wow_amp));
        float wf = (float)wr;

        start = i0_first - 4u;
        for (uint32_t i = 0; i < frames; i++, wf += 1.0f) {
            float nc = c * lfo_cos - sn * lfo_sin;
            float ns = sn * lfo_cos + c * lfo_sin;

            c = nc;
            sn = ns;
            float rd_f = wf - (base_del + sn * wow_amp);
            uint32_t i0 = (uint32_t)rd_f;
            uint32_t rel = i0 - start;

            fracs[i] = rd_f - (float)i0;
            if (rel + 2u > span) span = rel + 2u;
            i0s[i] = rel;
        }
        lfo_c = c;
        lfo_s = sn;
    } else if (windowed) {
        windowed = fx_delay_pass1_wrap(st, frames, i0s, fracs, &start, &span,
                                       &lfo_c, &lfo_s);
    }

    if (windowed) {
        /* L and R are independent within a sample: their statements are
         * interleaved so that no FP result feeds the next instruction (the
         * M4 stalls one cycle for that), and the filter states stay in
         * registers for the block.  Same operations as the per-sample path. */
        float hpl = st->fb_hp_l.s, hpr = st->fb_hp_r.s;
        float lpl = st->fb_lp_l.s, lpr = st->fb_lp_r.s;

        dl_copy_in(win, ring, start, span);
#if FX_DELAY_ASM
        /* Board: the same loop as scheduled assembly (fx/fx_delay_arm.c). */
        {
            fx_delay_kargs_t k = {
                .win = win, .i0s = i0s, .fracs = fracs, .wout = wout,
                .in_l = in_l, .in_r = in_r, .out_l = out_l, .out_r = out_r,
                .frames = frames,
                .hp_a = hpf_alpha, .lp_a = lpf_alpha,
                .fb = fb, .sat = sat_mult, .mix = mix,
                .hpl = hpl, .hpr = hpr, .lpl = lpl, .lpr = lpr,
            };

            fx_delay_kernel_run(&k);
            hpl = k.hpl; hpr = k.hpr;
            lpl = k.lpl; lpr = k.lpr;
        }
#else
        for (uint32_t i = 0; i < frames; i++) {
            uint32_t rel = i0s[i];
            float frac = fracs[i];
            uint32_t a = win[rel], b = win[rel + 1u];
            float omf = 1.0f - frac;
            float al = dl_l(a), ar = dl_r(a);
            float bl = dl_l(b), br = dl_r(b);
            float yl0 = omf * al, yr0 = omf * ar;
            float yl1 = frac * bl, yr1 = frac * br;
            float yl = yl0 + yl1, yr = yr0 + yr1;

            yl *= (1.0f / 32768.0f);
            yr *= (1.0f / 32768.0f);

            float fb_l = yr * fb, fb_r = yl * fb;
            float hdl = fb_l - hpl, hdr = fb_r - hpr;   /* HP: s += a*(x - s) */
            hdl = hpf_alpha * hdl;
            hdr = hpf_alpha * hdr;
            hpl += hdl;
            hpr += hdr;
            fb_l = fb_l - hpl;                          /* HP out: x - s */
            fb_r = fb_r - hpr;
            float ldl = fb_l - lpl, ldr = fb_r - lpr;   /* LP: s += a*(x - s) */
            ldl = lpf_alpha * ldl;
            ldr = lpf_alpha * ldr;
            lpl += ldl;
            lpr += ldr;
            fb_l = lpl * sat_mult;
            fb_r = lpr * sat_mult;
            dl_softclip2(&fb_l, &fb_r);

            float wl = in_l[i] + fb_l, wrs = in_r[i] + fb_r;
            dl_softclip2(&wl, &wrs);

            wout[i] = dl_pack(wl, wrs);
            out_l[i] = mix * yl;
            out_r[i] = mix * yr;
        }
#endif
        st->fb_hp_l.s = hpl;
        st->fb_hp_r.s = hpr;
        st->fb_lp_l.s = lpl;
        st->fb_lp_r.s = lpr;
        dl_copy_out(ring, wr, wout, frames);
        wr += frames;
        if (wr >= FX_DELAY_MAX_FRAMES) wr -= FX_DELAY_MAX_FRAMES;
        st->wr_pos = wr;
    } else {
        fx_delay_short_fallback(st, in_l, in_r, out_l, out_r, frames,
                                &lfo_c, &lfo_s);
    }

    {
        float norm = lfo_c * lfo_c + lfo_s * lfo_s;

        if (norm < 1.0e-12f) {
            lfo_c = 1.0f;
            lfo_s = 0.0f;
        } else {
            float inv = fx_fast_rsqrt(norm);

            lfo_c *= inv;
            lfo_s *= inv;
        }
#if !PLAY
        st->lfo_c = fx_flush_denormal(lfo_c);
        st->lfo_s = fx_flush_denormal(lfo_s);
    }
    st->fb_hp_l.s = fx_flush_denormal(st->fb_hp_l.s);
    st->fb_hp_r.s = fx_flush_denormal(st->fb_hp_r.s);
    st->fb_lp_l.s = fx_flush_denormal(st->fb_lp_l.s);
    st->fb_lp_r.s = fx_flush_denormal(st->fb_lp_r.s);
#else
        st->lfo_c = lfo_c;
        st->lfo_s = lfo_s;
    }
    if (half_rate) {
        float pl = st->prev_l, pr = st->prev_r;
        for (uint32_t i = 0; i < frames; i++) {
            float cl = out_hl[i], cr = out_hr[i];
            uint32_t j = i << 1;
            orig_out_l[j] = 0.5f * (pl + cl);
            orig_out_l[j + 1u] = cl;
            orig_out_r[j] = 0.5f * (pr + cr);
            orig_out_r[j + 1u] = cr;
            pl = cl;
            pr = cr;
        }
        st->prev_l = pl;
        st->prev_r = pr;
    }
#endif
}
