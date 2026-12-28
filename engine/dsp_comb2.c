/* FILTER page stage 2, per-track feedback delay-line resonator.  See
 * dsp_comb2.h for the design, the memory choice and the stability guards. */

#include "dsp_comb2.h"
#include "ram.h"

#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

/* ------------------------------------------------- prepared spare line --- */

static float s_spare_line[DSP_COMB2_LINE] ENGINE_SDRAM_PRJ;
static _Atomic(float *) s_spare_clean;     /* ready to swap in           */
static _Atomic(float *) s_spare_dirty;     /* waiting for the service    */
static _Atomic(float *) s_spare_work;      /* being cleared (service)    */
static uint32_t s_spare_pos;               /* service context only       */
static _Atomic uint32_t s_spare_hits, s_spare_misses;
static _Atomic uint8_t s_spare_on;

void dsp_comb2_spare_enable(void)
{
    memset(s_spare_line, 0, sizeof s_spare_line);
    atomic_store_explicit(&s_spare_dirty, NULL, memory_order_relaxed);
    atomic_store_explicit(&s_spare_work, NULL, memory_order_relaxed);
    atomic_store_explicit(&s_spare_hits, 0u, memory_order_relaxed);
    atomic_store_explicit(&s_spare_misses, 0u, memory_order_relaxed);
    s_spare_pos = 0u;
    atomic_store_explicit(&s_spare_clean, s_spare_line, memory_order_release);
    atomic_store_explicit(&s_spare_on, 1u, memory_order_release);
}

void dsp_comb2_spare_disable(void)
{
    atomic_store_explicit(&s_spare_on, 0u, memory_order_release);
    atomic_store_explicit(&s_spare_clean, NULL, memory_order_relaxed);
    atomic_store_explicit(&s_spare_dirty, NULL, memory_order_relaxed);
    atomic_store_explicit(&s_spare_work, NULL, memory_order_relaxed);
}

int dsp_comb2_spare_service(uint32_t max_floats)
{
    float *w = atomic_load_explicit(&s_spare_work, memory_order_relaxed);
    uint32_t n;

    if (!w) {
        w = atomic_exchange_explicit(&s_spare_dirty, NULL, memory_order_acquire);
        if (!w) return 0;
        s_spare_pos = 0u;
        atomic_store_explicit(&s_spare_work, w, memory_order_relaxed);
    }
    n = DSP_COMB2_LINE - s_spare_pos;
    if (max_floats < n) n = max_floats;
    memset(w + s_spare_pos, 0, (size_t)n * sizeof(float));
    s_spare_pos += n;
    if (s_spare_pos < DSP_COMB2_LINE) return 1;
    atomic_store_explicit(&s_spare_work, NULL, memory_order_relaxed);
    atomic_store_explicit(&s_spare_clean, w, memory_order_release);
    return 0;
}

int dsp_comb2_spare_pending(void)
{
    return atomic_load_explicit(&s_spare_dirty, memory_order_relaxed) != NULL ||
           atomic_load_explicit(&s_spare_work, memory_order_relaxed) != NULL;
}

int dsp_comb2_spare_ready(void)
{
    return atomic_load_explicit(&s_spare_clean, memory_order_relaxed) != NULL;
}

void dsp_comb2_spare_stats(dsp_comb2_spare_stats_t *out)
{
    if (!out) return;
    out->hits = atomic_load_explicit(&s_spare_hits, memory_order_relaxed);
    out->misses = atomic_load_explicit(&s_spare_misses, memory_order_relaxed);
}

void dsp_comb2_reset(dsp_comb2_t *c)
{
    if (!c) return;
    if (c->line && c->size && c->dirty) {
        float *p = NULL;
        int eligible = c->size == DSP_COMB2_LINE &&
                       atomic_load_explicit(&s_spare_on, memory_order_acquire);

        if (eligible)
            p = atomic_exchange_explicit(&s_spare_clean, NULL,
                                         memory_order_acquire);
        if (p) {
            /* Prepared: swap in the clean spare, hand the written line to
             * the control context.  Only one spare circulates, so the dirty
             * slot is empty here. */
            float *old = c->line;

            c->line = p;
            atomic_store_explicit(&s_spare_dirty, old, memory_order_release);
            atomic_fetch_add_explicit(&s_spare_hits, 1u, memory_order_relaxed);
        } else {
            /* Inline clear: the line is 32 KiB in SDRAM, about 600,000
             * cycles on the board (W-09: the whole cost of an engine
             * switch), so a line that was never written is left alone. */
            memset(c->line, 0, (size_t)c->size * sizeof(float));
            if (eligible)
                atomic_fetch_add_explicit(&s_spare_misses, 1u,
                                          memory_order_relaxed);
        }
    }
    c->dirty = 0;
    c->w = 0;
    c->lp = 0.0f;
    c->ap1x = c->ap1y = 0.0f;
    c->ap2x = c->ap2y = 0.0f;
    c->prepared = 0;
}

void dsp_comb2_init(dsp_comb2_t *c, float *line, uint32_t len, float sr)
{
    if (!c) return;
    memset(c, 0, sizeof *c);
    c->line = line;
    c->size = len;
    c->mask = len ? (len - 1u) : 0u;
    c->sr = sr > 0.0f ? sr : 44100.0f;
    c->inv_size = len ? 1.0f / (float)len : 0.0f;
    c->mix = 0.0f;
    c->active = 0;
    if (line && len) {
        /* The first clear always happens, inline: init binds this comb's
         * own line and must not take the prepared spare. */
        memset(line, 0, (size_t)len * sizeof(float));
        dsp_comb2_reset(c);
    }
}

ENGINE_RAMCODE void dsp_comb2_prepare(dsp_comb2_t *c, float delay, float fb,
                                      float damp, float ap_a, float ap_mix,
                                      float pm_depth, float mix)
{
    float max_delay;

    if (!c) return;
    max_delay = (float)c->size - 2.0f;
    if (max_delay < 8.0f) max_delay = 8.0f;
    if (delay < 2.0f) delay = 2.0f;
    if (delay > max_delay) delay = max_delay;
    if (fb > 0.98f) fb = 0.98f;
    else if (fb < -0.98f) fb = -0.98f;
    damp = dsp_clampf(damp, 0.0f, 1.0f);
    ap_a = dsp_clampf(ap_a, -0.98f, 0.98f);
    ap_mix = dsp_clampf(ap_mix, 0.0f, 1.0f);
    pm_depth = dsp_clampf(pm_depth, 0.0f, 0.25f * (float)c->size);
    mix = dsp_clampf(mix, 0.0f, 1.0f);

    c->delay = delay;
    c->fb = fb;
    c->damp = damp;
    c->ap_a = ap_a;
    c->ap_mix = ap_mix;
    c->pm_depth = pm_depth;
    c->mix = mix;
    c->active = (uint8_t)(mix > 0.0f && c->line && c->size > 16u);
    c->prepared = 1;
}

/* Linear-interpolated read at a fractional position around the ring.
 * Used only when phase modulation (pm_depth > 0) varies the delay per sample. */
ENGINE_INLINE float comb_read(const float *restrict line, uint32_t mask,
                              float size_f, float pos)
{
    float f;
    uint32_t i0;
    float a, b;

    while (pos < 0.0f) pos += size_f;
    while (pos >= size_f) pos -= size_f;
    i0 = (uint32_t)pos;
    i0 &= mask;
    f = pos - (float)i0;
    a = line[i0];
    b = line[(i0 + 1u) & mask];
    return a + (b - a) * f;
}

ENGINE_RAMFUNC void dsp_comb2_process(dsp_comb2_t *c, float *restrict buf,
                                      uint32_t frames)
{
    uint32_t w;
    float fb, damp, one_m_damp, ap_a, ap_mix, one_m_ap, pm, mix, dry, delay;
    float lp, x1, y1, x2, y2;
    int pm_on, ap_on;
    float *line;
    uint32_t size, mask;

    if (!c || !c->active || !buf || frames == 0u) return;
    w = c->w;
    line = c->line;
    size = c->size;
    mask = c->mask;
    fb = c->fb;
    damp = c->damp;
    one_m_damp = 1.0f - damp;
    ap_a = c->ap_a;
    ap_mix = c->ap_mix;
    one_m_ap = 1.0f - ap_mix;
    pm = c->pm_depth;
    pm_on = pm > 0.0f;
    ap_on = ap_mix > 0.0f;
    mix = c->mix;
    dry = 1.0f - mix;
    delay = c->delay;
    lp = c->lp;
    x1 = c->ap1x;
    y1 = c->ap1y;
    x2 = c->ap2x;
    y2 = c->ap2y;

    if (!pm_on) {
        /* Constant delay across the block: split into linear chunks with zero
         * per-sample float wraps, float-to-int conversions, or ring masking. */
        uint32_t d_int = (uint32_t)delay;
        float frac = delay - (float)d_int;
        float f_a, f_b;
        uint32_t r0, r1;
        float *p_buf = buf;
        uint32_t rem = frames;

        if (frac == 0.0f) {
            r0 = (w - d_int) & mask;
            r1 = r0;
            f_a = 1.0f;
            f_b = 0.0f;
        } else {
            r0 = (w - d_int - 1u) & mask;
            r1 = (r0 + 1u) & mask;
            f_b = 1.0f - frac;
            f_a = frac;
        }

        if (!ap_on) {
            while (rem > 0u) {
                uint32_t n = rem;
                uint32_t nw = size - w;
                uint32_t n0 = size - r0;
                uint32_t n1 = size - r1;
                float *pw = line + w;
                const float *pr0 = line + r0;
                const float *pr1 = line + r1;

                if (nw < n) n = nw;
                if (n0 < n) n = n0;
                if (n1 < n) n = n1;
                for (uint32_t i = 0; i < n; i++) {
                    float in = p_buf[i];
                    float wet = pr0[i] * f_a + pr1[i] * f_b;
                    float y;

                    lp = dsp_flushf(lp * one_m_damp + wet * damp);
                    wet = lp;
                    y = in + fb * wet;
                    if (y > 16.0f) y = 16.0f;
                    else if (y < -16.0f) y = -16.0f;
                    pw[i] = dsp_flushf(y);
                    p_buf[i] = in * dry + wet * mix;
                }
                w = (w + n) & mask;
                r0 = (r0 + n) & mask;
                r1 = (r1 + n) & mask;
                p_buf += n;
                rem -= n;
            }
        } else {
            while (rem > 0u) {
                uint32_t n = rem;
                uint32_t nw = size - w;
                uint32_t n0 = size - r0;
                uint32_t n1 = size - r1;
                float *pw = line + w;
                const float *pr0 = line + r0;
                const float *pr1 = line + r1;

                if (nw < n) n = nw;
                if (n0 < n) n = n0;
                if (n1 < n) n = n1;
                for (uint32_t i = 0; i < n; i++) {
                    float in = p_buf[i];
                    float wet = pr0[i] * f_a + pr1[i] * f_b;
                    float q, z, t, y;

                    lp = dsp_flushf(lp * one_m_damp + wet * damp);
                    q = lp;
                    z = ap_a * (q - y1) + x1;
                    x1 = q;
                    y1 = dsp_flushf(z);
                    t = ap_a * (z - y2) + x2;
                    x2 = z;
                    y2 = dsp_flushf(t);
                    wet = q * one_m_ap + t * ap_mix;

                    y = in + fb * wet;
                    if (y > 16.0f) y = 16.0f;
                    else if (y < -16.0f) y = -16.0f;
                    pw[i] = dsp_flushf(y);
                    p_buf[i] = in * dry + wet * mix;
                }
                w = (w + n) & mask;
                r0 = (r0 + n) & mask;
                r1 = (r1 + n) & mask;
                p_buf += n;
                rem -= n;
            }
        }
    } else {
        float size_f = (float)size;

        if (!ap_on) {
            for (uint32_t i = 0; i < frames; i++) {
                float in = buf[i];
                float mod = pm * dsp_tanh_approx(in * 2.0f);
                float d = delay + mod;
                float wet;
                float y;

                if (d < 1.0f) d = 1.0f;
                else if (d > size_f - 2.0f) d = size_f - 2.0f;
                wet = comb_read(line, mask, size_f, (float)w - d);

                lp = dsp_flushf(lp * one_m_damp + wet * damp);
                wet = lp;
                y = in + fb * wet;
                if (y > 16.0f) y = 16.0f;
                else if (y < -16.0f) y = -16.0f;
                line[w] = dsp_flushf(y);
                w = (w + 1u) & mask;
                buf[i] = in * dry + wet * mix;
            }
        } else {
            for (uint32_t i = 0; i < frames; i++) {
                float in = buf[i];
                float mod = pm * dsp_tanh_approx(in * 2.0f);
                float d = delay + mod;
                float wet;
                float q, z, t, y;

                if (d < 1.0f) d = 1.0f;
                else if (d > size_f - 2.0f) d = size_f - 2.0f;
                wet = comb_read(line, mask, size_f, (float)w - d);

                lp = dsp_flushf(lp * one_m_damp + wet * damp);
                q = lp;
                z = ap_a * (q - y1) + x1;
                x1 = q;
                y1 = dsp_flushf(z);
                t = ap_a * (z - y2) + x2;
                x2 = z;
                y2 = dsp_flushf(t);
                wet = q * one_m_ap + t * ap_mix;

                y = in + fb * wet;
                if (y > 16.0f) y = 16.0f;
                else if (y < -16.0f) y = -16.0f;
                line[w] = dsp_flushf(y);
                w = (w + 1u) & mask;
                buf[i] = in * dry + wet * mix;
            }
        }
    }

    c->w = w;
    c->dirty = 1u;
    c->lp = lp;
    c->ap1x = x1;
    c->ap1y = y1;
    c->ap2x = x2;
    c->ap2y = y2;
}
