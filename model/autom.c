#include "model/autom.h"
#include "rt/fastmath.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>

#if defined(__arm__) && !defined(SIM_BUILD)
#define AUTOM_RAMFUNC __attribute__((section(".ramfunc"), noinline))
#define AUTOM_RAMFUNC_HI __attribute__((section(".ramfunc_hi"), noinline))
#else
#define AUTOM_RAMFUNC
#define AUTOM_RAMFUNC_HI
#endif

void autom_reset(autom_state_t *a)
{
    if (a) memset(a, 0, sizeof *a);
}

static float lane_value_at(const proj_lane_t *lane, uint16_t *cursor,
                           uint32_t tick, uint32_t *last_tick, uint8_t *have_last)
{
    uint16_t idx = *cursor;
    float v;

    if (!*have_last || tick < *last_tick) idx = 0;  /* first or looped */
    while (idx + 1 < lane->count && lane->ev[idx + 1].tick <= tick) idx++;

    if (lane->count == 0) {
        v = NAN;                        /* no events: nothing to send */
    } else if (tick <= lane->ev[0].tick) {
        v = lane->ev[0].value;
    } else if (idx >= lane->count - 1) {
        v = lane->ev[lane->count - 1].value;
    } else {
        v = lane->ev[idx].value;        /* lanes play in steps */
    }
    *cursor = idx;
    *last_tick = tick;
    *have_last = 1;
    return v;
}

int autom_eval_track(autom_state_t *a, int track, proj_pattern_t *pat,
                     uint32_t tick, autom_emit_fn emit, void *user)
{
    autom_track_state_t *st;
    int i, n = 0;

    if (!a || !pat || track < 0 || track >= AUTOM_TRACKS) return 0;
    st = &a->track[track];
    if (st->pat != pat) {
        memset(st, 0, sizeof *st);
        st->pat = pat;
    }

    if (tick < st->last_tick) {
        memset(st->idx, 0, sizeof st->idx);
        st->mask_seen = 0;
    }
    st->last_tick = (uint32_t)tick;

    for (i = 0; i < AUTOM_LANES; i++) {
        proj_lane_t *lane = &pat->lane[i];
        float v;
        uint32_t lt = st->last_tick;
        uint8_t seen, prev_seen;

        if (!(pat->lane_mask & (uint16_t)(1u << i)))
            continue;
        if (autom_bypassed(track, lane->kind, lane->addr)) {
            lane->sent_valid = 0;   /* re-engaged: send the current value */
            continue;
        }
        if (!(st->mask_seen & (uint16_t)(1u << i))) {
            st->idx[i] = 0;
            lane->sent_valid = 0;
            st->mask_seen |= (uint16_t)(1u << i);
        }
        seen = lane->sent_valid;
        prev_seen = seen;
        v = lane_value_at(lane, &st->idx[i], (uint32_t)tick, &lt, &seen);
        if (isnan(v)) continue;
        if (!prev_seen || fast_fabsf(v - lane->sent) > 1.0e-6f) {
            lane->sent = v;
            lane->sent_valid = 1;
            if (emit) emit(user, track, lane->kind, lane->addr, v);
            n++;
        }
    }
    return n;
}

int autom_eval_project(autom_state_t *a, proj_project_t *p,
                       uint32_t tick, autom_emit_fn emit, void *user)
{
    int t, n = 0;

    if (!a || !p) return 0;
    for (t = 0; t < AUTOM_TRACKS; t++) {
        proj_track_t *tr = &p->track[t];
        int pat = tr->active;

        if (pat < 0 || pat >= PROJ_PATTERNS) continue;
        {
            proj_pattern_t *pp = &tr->pattern[pat];
            uint32_t lt;

            if (pp->lane_mask == 0u && a->track[t].mask_seen == 0u) continue;
            lt = (pp->length > 0) ? (tick % pp->length) : tick;
            n += autom_eval_track(a, t, pp, lt, emit, user);
        }
    }
    return n;
}

/* A bypassed destination is held by the knob.  The table is written only from
 * the control context and read from the audio callback; an entry is one
 * aligned 32-bit key, compared and never dereferenced. */
static uint32_t autom_bypass_key[AUTOM_TRACKS][AUTOM_LANES];
static uint16_t autom_bypass_used[AUTOM_TRACKS];  /* bit i = key[i] valid */
_Static_assert(AUTOM_LANES <= 16, "autom_bypass_used is a 16-bit set");
/* -O3 unrolled the 16-entry scan into ~1.6 KB of flash; the control path
 * does not need it fast. */
#if defined(__GNUC__)
#define AUTOM_BYPASS_OPT __attribute__((optimize("Os")))
#else
#define AUTOM_BYPASS_OPT
#endif
/* Publication is the same contract as the window's lane data: the writer
 * fills key[] before proj_autom_rev++ (release fence), and the audio refills
 * after seeing the new revision (acquire fence). */

static uint32_t autom_bypass_make(int kind, uint16_t addr)
{
    return ((uint32_t)(uint8_t)kind << 16) | addr;
}

AUTOM_BYPASS_OPT int autom_bypass_set(int track, int kind, uint16_t addr, int on)
{
    uint32_t key;
    int i, free_i = -1;

    if (track < 0 || track >= AUTOM_TRACKS || kind < 0 || kind > 0xFF)
        return 0;
    key = autom_bypass_make(kind, addr);
    for (i = 0; i < AUTOM_LANES; i++) {
        if (!((autom_bypass_used[track] >> i) & 1u)) {
            if (free_i < 0) free_i = i;
            continue;
        }
        if (autom_bypass_key[track][i] != key) continue;
        if (on) return 0;
        autom_bypass_used[track] &= (uint16_t)~(1u << i);
        proj_autom_bump();
        return 1;
    }
    if (!on) return 0;
    if (free_i < 0) return -1;      /* 16 destinations already taken */
    autom_bypass_key[track][free_i] = key;
    autom_bypass_used[track] |= (uint16_t)(1u << free_i);
    proj_autom_bump();
    return 1;
}

AUTOM_BYPASS_OPT int autom_bypassed(int track, int kind, uint16_t addr)
{
    uint32_t key;
    int i;

    if (track < 0 || track >= AUTOM_TRACKS || kind < 0 || kind > 0xFF)
        return 0;
    key = autom_bypass_make(kind, addr);
    for (i = 0; i < AUTOM_LANES; i++) {
        if (!((autom_bypass_used[track] >> i) & 1u)) continue;
        if (autom_bypass_key[track][i] == key) return 1;
    }
    return 0;
}

AUTOM_BYPASS_OPT void autom_bypass_clear_all(void)
{
    int t;

    for (t = 0; t < AUTOM_TRACKS; t++) autom_bypass_used[t] = 0u;
    proj_autom_bump();
}

AUTOM_BYPASS_OPT int autom_touch(proj_lane_t *lane, uint32_t tick, float value,
                                 uint32_t window_start)
{
    uint32_t mask;
    uint16_t w = 0;
    int i, rc;

    if (!lane || !lane->used) return -1;
    mask = proj_autom_busy_enter(lane);

    /* Events inside the touched window (window_start, tick] are replaced
     * by the new touch.  The start is exclusive: it is the previous touch of
     * the same pass, which must survive (an inclusive start erased every
     * earlier point, so a whole twist recorded one value).  window_start ==
     * tick replaces just that tick.  A window_start above tick means the
     * pass crossed the pattern loop. */
    for (i = 0; i < lane->count; i++) {
        uint32_t t = lane->ev[i].tick;
        int inside;

        if (window_start == tick)
            inside = t == tick;
        else if (window_start < tick)
            inside = t > window_start && t <= tick;
        else
            inside = t > window_start || t <= tick;

        if (!inside) lane->ev[w++] = lane->ev[i];
    }
    lane->count = w;
    rc = proj_lane_event_add(lane, (uint16_t)tick, value);
    proj_autom_busy_leave(mask);
    return rc;
}

/* ------------------------------------------------- SRAM event window ------ */

#define AUTOM_Q15_ONE 32767.0f

static inline int16_t autom_q15(float v)
{
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 32767;
    return (int16_t)(v * AUTOM_Q15_ONE + 0.5f);
}

AUTOM_RAMFUNC static void win_lane_reset(autom_win_lane_t *wl, const proj_lane_t *l)
{
    wl->kind = l->kind;
    wl->addr = l->addr;
    wl->sent_valid = 0;
    wl->sent = 0;
    wl->next_tick = 0xFFFFu;
    if (l->count == 0) {
        wl->cur_tick = 0;
        wl->cur_val = autom_q15(0.0f);
        wl->next_val = wl->cur_val;
        wl->idx = 0;
        return;
    }
    wl->cur_tick = l->ev[0].tick;
    wl->cur_val = autom_q15(l->ev[0].value);
    if (l->count > 1) {
        wl->next_tick = l->ev[1].tick;
        wl->next_val = autom_q15(l->ev[1].value);
        wl->idx = 2;
    } else {
        wl->next_val = wl->cur_val;
        wl->idx = 1;
    }
}

AUTOM_BYPASS_OPT __attribute__((noinline))
static void win_refill_track(autom_win_t *w, int t, proj_pattern_t *pat)
{
    autom_win_track_t *wt = &w->track[t];
    int i, n = 0;

    wt->pat = pat;
    wt->rev = proj_autom_rev;
    wt->last_tick = 0xFFFFFFFFu;
    wt->pat_length = pat ? pat->length : 0u;
    wt->lane_mask = 0;
    wt->count = 0;
    wt->all_sent = 0;
    if (!pat) return;
    for (i = 0; i < PROJ_LANES && n < AUTOM_WIN_LANES; i++) {
        proj_lane_t *l = &pat->lane[i];
        autom_win_lane_t *wl;

        if (!l->used) continue;
        /* A bypassed destination leaves the window (proj_autom_rev refills
         * it), so the audio path does not send it while the knob holds it. */
        if (autom_bypassed(t, l->kind, l->addr)) continue;
        if (l->count == 0) continue;    /* no events: nothing to send */
        wl = &w->lane[t][n];
        memset(wl, 0, sizeof *wl);
        win_lane_reset(wl, l);
        wl->lane = (uint8_t)i;
        wt->lane_mask |= (uint16_t)(1u << n);
        n++;
    }
    wt->count = (uint8_t)n;
}

void autom_win_reset(autom_win_t *w)
{
    if (w) memset(w, 0, sizeof *w);
}

/* LANE PITCH addresses (step lanes 0..7) the track's window plays now. */
AUTOM_BYPASS_OPT __attribute__((noinline))
static uint8_t win_lane_pitch_mask(const autom_win_t *w, int t)
{
    const autom_win_track_t *wt = &w->track[t];
    uint8_t m = 0;
    int i;

    for (i = 0; i < (int)wt->count; i++) {
        const autom_win_lane_t *wl = &w->lane[t][i];

        if ((wt->lane_mask & (uint16_t)(1u << i)) &&
            wl->kind == PROJ_DEST_LANE_PITCH && wl->addr < 8u)
            m |= (uint8_t)(1u << wl->addr);
    }
    return m;
}

AUTOM_BYPASS_OPT __attribute__((noinline))
static void win_refill_and_release(autom_win_t *w, int t, proj_pattern_t *pat,
                                   autom_emit_fn emit, void *user)
{
    uint8_t lp_gone = win_lane_pitch_mask(w, t);
    unsigned a;

    atomic_signal_fence(memory_order_acquire);
    win_refill_track(w, t, pat);
    /* A LANE PITCH lane that left (deleted, emptied, retargeted, another
     * pattern) has no knob to hold its bend: put the lane back in tune. */
    lp_gone &= (uint8_t)~win_lane_pitch_mask(w, t);
    for (a = 0; lp_gone && a < 8u; a++) {
        if (!(lp_gone & (1u << a))) continue;
        lp_gone &= (uint8_t)~(1u << a);
        if (emit) emit(user, t, PROJ_DEST_LANE_PITCH, (uint16_t)a, 0.5f);
    }
    if (w->track[t].lane_mask)
        w->active_mask |= (uint16_t)(1u << (unsigned)t);
    else
        w->active_mask &= (uint16_t)~(1u << (unsigned)t);
}

__attribute__((noinline))
static int win_track_eval(autom_win_t *w, int t, proj_pattern_t *pat,
                          uint32_t tick, autom_emit_fn emit, void *user)
{
    autom_win_track_t *wt = &w->track[t];
    uint32_t lt, plen;
    int i, n = 0, cnt;

    if (atomic_load_explicit(&proj_autom_busy_mask, memory_order_acquire) &
        (1u << (unsigned)t))
        return 0;
    if (wt->pat != pat || wt->rev != proj_autom_rev)
        win_refill_and_release(w, t, pat, emit, user);
    plen = wt->pat_length;
    if (!wt->lane_mask || !pat || !plen) return 0;
    lt = tick % plen;
    if (lt == wt->last_tick && wt->all_sent) return 0;

    cnt = (int)wt->count;
    if (lt < wt->last_tick) {
        wt->all_sent = 0;
        for (i = 0; i < cnt; i++) {
            if (!(wt->lane_mask & (uint16_t)(1u << i))) continue;
            win_lane_reset(&w->lane[t][i],
                           &pat->lane[w->lane[t][i].lane]);
        }
    }
    wt->last_tick = lt;

    for (i = 0; i < cnt; i++) {
        autom_win_lane_t *wl = &w->lane[t][i];
        int32_t v;

        if (!(wt->lane_mask & (uint16_t)(1u << i))) continue;
        while (wl->next_tick != 0xFFFFu && lt >= wl->next_tick) {
            const proj_lane_t *l = &pat->lane[wl->lane];

            wl->cur_tick = wl->next_tick;
            wl->cur_val = wl->next_val;
            if (wl->idx < l->count) {
                wl->next_tick = l->ev[wl->idx].tick;
                wl->next_val = autom_q15(l->ev[wl->idx].value);
                wl->idx++;
            } else {
                wl->next_tick = 0xFFFFu;
                wl->next_val = wl->cur_val;
            }
        }
        v = wl->cur_val;                /* lanes play in steps */
        if (v < 0) v = 0;
        if (v > 32767) v = 32767;
        if (!wl->sent_valid || v != wl->sent) {
            wl->sent = (int16_t)v;
            wl->sent_valid = 1;
            if (emit)
                emit(user, t, wl->kind, wl->addr,
                     (float)v * (1.0f / AUTOM_Q15_ONE));
            n++;
        }
    }
    wt->all_sent = 1;
    return n;
}

AUTOM_RAMFUNC_HI int autom_win_eval(autom_win_t *w, proj_project_t *p, uint32_t tick,
                   autom_emit_fn emit, void *user)
{
    int t, n = 0;
    uint32_t rev;
    uint32_t busy;

    if (!w || !p) return 0;
    rev = proj_autom_rev;
    if (w->proj == p && w->rev_seen == rev) {
        uint16_t mask = w->active_mask;

        if (!mask) return 0;
        for (t = 0; t < AUTOM_TRACKS; t++) {
            proj_track_t *tr;
            int pat;

            if (!(mask & (uint16_t)(1u << (unsigned)t))) continue;
            tr = &p->track[t];
            pat = tr->active;
            if (pat < 0 || pat >= PROJ_PATTERNS) continue;
            n += win_track_eval(w, t, &tr->pattern[pat], tick, emit, user);
        }
        return n;
    }
    busy = atomic_load_explicit(&proj_autom_busy_mask, memory_order_acquire);
    for (t = 0; t < AUTOM_TRACKS; t++) {
        proj_track_t *tr = &p->track[t];
        int pat = tr->active;

        if (pat < 0 || pat >= PROJ_PATTERNS) {
            w->active_mask &= (uint16_t)~(1u << (unsigned)t);
            continue;
        }
        n += win_track_eval(w, t, &tr->pattern[pat], tick, emit, user);
    }
    if (!busy && rev == proj_autom_rev) {
        w->proj = p;
        w->rev_seen = rev;
    }
    return n;
}

static uint32_t rng_next(uint32_t *s)
{
    uint32_t x = *s;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x ? x : 1u;
    return *s;
}

AUTOM_BYPASS_OPT int autom_generate(proj_lane_t *lane, uint32_t length, int repeats,
                   float lo, float hi, int shape, uint32_t seed)
{
    uint32_t s = seed ? seed : 0x9E3779B9u;
    float smooth = 0.5f;
    int i;

    if (!lane || !lane->used) return -1;
    if (length < 2) length = 2;
    if (repeats < 1) repeats = 1;
    proj_lane_clear(lane);

    for (i = 0; i < AUTOM_GEN_POINTS; i++) {
        uint32_t t = (uint32_t)((uint64_t)i * (length - 1u) /
                                (AUTOM_GEN_POINTS - 1));
        float ph = (float)repeats * (float)i /
                   (float)(AUTOM_GEN_POINTS - 1);
        float f = ph - fast_floorf(ph);
        float x = 0.0f;

        switch (shape) {
        case AUTOM_SHAPE_SINE:
            x = 0.5f + 0.5f * fast_sinf(6.28318530718f * f);
            break;
        case AUTOM_SHAPE_TRI:
            x = (f < 0.5f) ? (2.0f * f) : (2.0f * (1.0f - f));
            break;
        case AUTOM_SHAPE_RAMP:
            x = f;
            break;
        case AUTOM_SHAPE_SQUARE:
            x = (f < 0.5f) ? 1.0f : 0.0f;
            break;
        case AUTOM_SHAPE_RANDOM:
            x = (float)(rng_next(&s) >> 8) * (1.0f / 16777216.0f);
            break;
        case AUTOM_SHAPE_SMOOTH:
            x = (float)(rng_next(&s) >> 8) * (1.0f / 16777216.0f);
            smooth += (x - smooth) * 0.25f;
            x = smooth;
            break;
        default:
            x = 0.0f;
            break;
        }
        if (x < 0.0f) x = 0.0f;
        if (x > 1.0f) x = 1.0f;
        proj_lane_event_add(lane, (uint16_t)t, lo + (hi - lo) * x);
    }
    return lane->count;
}
