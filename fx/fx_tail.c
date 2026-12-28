/* Master tail fade + flush for Tail Mode CUT.  See fx/fx_tail.h. */

#include "fx/fx_tail.h"

#include <string.h>

#include "fx/fx.h"

/* The three large state blocks are cleared through one flat byte cursor, in
 * this fixed order, so a cut is deterministic and needs no allocation. */
static int collect(const fx_t *fx, uint8_t *bufs[3], uint32_t lens[3])
{
    int n = 0;

    if (fx->delay.lines) {
        bufs[n] = (uint8_t *)fx->delay.lines->buf;
        lens[n++] = (uint32_t)sizeof(fx->delay.lines->buf);
    }
    if (fx->reverb.lines) {
        bufs[n] = (uint8_t *)fx->reverb.lines;
        lens[n++] = (uint32_t)sizeof(*fx->reverb.lines);
    }
    if (fx->reverb.tk) {
        bufs[n] = (uint8_t *)fx->reverb.tk;
        lens[n++] = (uint32_t)sizeof(*fx->reverb.tk);
    }
    return n;
}

static uint32_t total_bytes(const fx_t *fx)
{
    uint8_t *b[3];
    uint32_t l[3];
    uint32_t total = 0u;
    int n = collect(fx, b, l), i;

    for (i = 0; i < n; i++) total += l[i];
    return total;
}

void fx_tail_init(fx_tail_t *t)
{
    if (!t) return;
    atomic_store_explicit(&t->req_frames, 0u, memory_order_relaxed);
    t->fade_len = 0u;
    t->fade_pos = 0u;
    t->flush_pos = 0u;
    t->flush_total = 0u;
    t->active = 0u;
    t->flushing = 0u;
}

void fx_tail_request(fx_tail_t *t, uint32_t frames)
{
    if (!t || frames == 0u) return;
    atomic_store_explicit(&t->req_frames, frames, memory_order_release);
}

float fx_tail_gain(const fx_tail_t *t)
{
    if (!t || !t->active || t->fade_len == 0u) return t && t->active ? 0.0f : 1.0f;
    if (t->fade_pos >= t->fade_len) return 0.0f;
    return 1.0f - ((float)t->fade_pos / (float)t->fade_len);
}

int fx_tail_active(const fx_tail_t *t)
{
    return t && t->active;
}

int fx_tail_flushing(const fx_tail_t *t)
{
    return t && t->active && t->flushing;
}

static void reset_state(fx_t *fx)
{
    if (fx->delay.lines) fx->delay.wr_pos = 0u;
    memset(&fx->delay.fb_hp_l, 0, sizeof fx->delay.fb_hp_l);
    memset(&fx->delay.fb_hp_r, 0, sizeof fx->delay.fb_hp_r);
    memset(&fx->delay.fb_lp_l, 0, sizeof fx->delay.fb_lp_l);
    memset(&fx->delay.fb_lp_r, 0, sizeof fx->delay.fb_lp_r);
    fx->delay.lfo_c = 1.0f;
    fx->delay.lfo_s = 0.0f;
    fx->delay.prev_l = 0.0f;
    fx->delay.prev_r = 0.0f;

    fx->reverb.idx_predelay = 0u;
    fx->reverb.idx_diff1 = 0u;
    fx->reverb.idx_diff3 = 0u;
#if !PLAY
    fx->reverb.idx_diff2 = 0u;
    fx->reverb.idx_diff4 = 0u;
#endif
    fx->reverb.idx_line0 = fx->reverb.idx_line1 = 0u;
    fx->reverb.idx_line2 = fx->reverb.idx_line3 = 0u;
    fx->reverb.lowcut_l.s = 0.0f;
#if !PLAY
    fx->reverb.lowcut_r.s = 0.0f;
#endif
    fx->reverb.damp0 = 0.0f;
    fx->reverb.damp1 = 0.0f;
    fx->reverb.damp2 = 0.0f;
    fx->reverb.damp3 = 0.0f;
    fx->reverb.lfo_c = 1.0f;
    fx->reverb.lfo_s = 0.0f;
    memset(fx->reverb.fir_dec_l, 0, sizeof fx->reverb.fir_dec_l);
#if !PLAY
    memset(fx->reverb.fir_dec_r, 0, sizeof fx->reverb.fir_dec_r);
#endif
    memset(fx->reverb.fir_int_l, 0, sizeof fx->reverb.fir_int_l);
    memset(fx->reverb.fir_int_r, 0, sizeof fx->reverb.fir_int_r);
    fx->reverb.fir_dec_idx = 0u;
    fx->reverb.fir_int_idx = 0u;
    fx->rev_awake = 0u;
    fx->del_awake = 0u;
    fx->rev_silent = 0u;
    fx->del_silent = 0u;
    fx->rev_duck.trig = 0u;
    fx->rev_duck.env = 0.0f;
    fx->rev_duck.gain = 1.0f;
    memset(fx->rev_out_l, 0, sizeof fx->rev_out_l);
    memset(fx->rev_out_r, 0, sizeof fx->rev_out_r);
    memset(fx->del_out_l, 0, sizeof fx->del_out_l);
    memset(fx->del_out_r, 0, sizeof fx->del_out_r);
}

void fx_tail_gate(fx_t *fx)
{
    fx_tail_t *t;
    uint32_t req;

    if (!fx) return;
    t = &fx->tail;
    req = atomic_exchange_explicit(&t->req_frames, 0u, memory_order_acquire);
    if (req > 0u && !t->active) {
        t->active = 1u;
        t->fade_len = req;
        t->fade_pos = 0u;
        /* Delay buffer flush until the fade completes so active reads are
         * never zeroed mid-fade (clickless CUT). */
        t->flushing = 0u;
        t->flush_pos = 0u;
        t->flush_total = total_bytes(fx);
    }
    if (!t->active) return;
    /* No new audio enters the wet buses while the old tail is cut. */
    memset(fx->send_a_l, 0, sizeof fx->send_a_l);
    memset(fx->send_a_r, 0, sizeof fx->send_a_r);
    memset(fx->send_b_l, 0, sizeof fx->send_b_l);
    memset(fx->send_b_r, 0, sizeof fx->send_b_r);
}

void fx_tail_block(fx_t *fx, uint32_t frames)
{
    fx_tail_t *t;
    uint32_t i;

    if (!fx) return;
    t = &fx->tail;
    if (!t->active) return;

    /* 1. Linear fade of the two return buses.  While fade_pos < fade_len,
     * reverb and delay still run this block so the fade applies smoothly;
     * once fade_pos reaches fade_len we arm flushing so subsequent blocks
     * skip reverb/delay and cannot re-dirty cleared lines. */
    if (t->fade_pos < t->fade_len) {
        for (i = 0; i < frames; i++) {
            float g = 0.0f;

            if (t->fade_pos < t->fade_len) {
                g = 1.0f - ((float)t->fade_pos / (float)t->fade_len);
                t->fade_pos++;
            }
            fx->rev_out_l[i] *= g;
            fx->rev_out_r[i] *= g;
            fx->del_out_l[i] *= g;
            fx->del_out_r[i] *= g;
        }
        if (t->fade_pos >= t->fade_len) {
            t->flushing = 1u;
        }
    } else if (!t->flushing && t->flush_pos < t->flush_total) {
        t->flushing = 1u;
    }

    /* 2. Flush the lines in bounded chunks: one chunk per block, so the
     * audio thread never pays for clearing ~470 KB at once. */
    if (t->flushing) {
        uint8_t *bufs[3];
        uint32_t lens[3];
        uint32_t budget = FX_TAIL_FLUSH_BYTES;
        int n = collect(fx, bufs, lens);
        int k;

        for (k = 0; k < n && budget > 0u; k++) {
            uint32_t base = 0u, off, take;
            int j;

            for (j = 0; j < k; j++) base += lens[j];
            if (t->flush_pos >= base + lens[k]) continue;
            off = (t->flush_pos > base) ? t->flush_pos - base : 0u;
            take = lens[k] - off;
            if (take > budget) take = budget;
            memset(bufs[k] + off, 0, take);
            t->flush_pos += take;
            budget -= take;
        }
        if (t->flush_pos >= t->flush_total) {
            t->flushing = 0u;
            reset_state(fx);
        }
    }

    /* 3. Done when the fade has finished and the buffers are clean.  The
     * returns unmute only after every sample is zero, so this is silent. */
    if (!t->flushing && t->fade_pos >= t->fade_len) {
        t->active = 0u;
        t->fade_len = 0u;
        t->fade_pos = 0u;
    }
}
