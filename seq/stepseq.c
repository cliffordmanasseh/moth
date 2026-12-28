#include "stepseq.h"

#include <string.h>

#include "rng.h"
#include "mod/mod.h"

/* C major: the default musical set for R-NOTE (bits 0,2,4,5,7,9,11). */
#define SEQ_LANE_SCALE_MAJOR 0x0AB5u

static inline int clamp_i(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

void seq_stepseq_cfg_defaults(seq_stepseq_cfg_t *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof *cfg);
    cfg->sample_rate = 44100.0f;
    cfg->scale_mask = SEQ_LANE_SCALE_MAJOR;
    cfg->track = 0;
}

/* --------------------------------------------------------------- orders --- */

int seq_ph_order(int mode, int n, uint8_t *out, int cap)
{
    int len = 0;
    int i;

    if (!out || cap <= 0) return -1;
    if (n < 1) n = 1;
    if (n > SEQ_LANE_MAX_STEPS) n = SEQ_LANE_MAX_STEPS;
    if (cap < n) n = cap;

    switch (mode) {
    case SEQ_PH_FWD:
        for (i = 0; i < n; i++) out[len++] = (uint8_t)i;
        break;
    case SEQ_PH_REV:
        for (i = n - 1; i >= 0; i--) out[len++] = (uint8_t)i;
        break;
    case SEQ_PH_PING:
        /* 0 .. n-1, then n-2 .. 1: the ends are played once. */
        for (i = 0; i < n && len < cap; i++) out[len++] = (uint8_t)i;
        for (i = n - 2; i > 0 && len < cap; i--) out[len++] = (uint8_t)i;
        break;
    case SEQ_PH_PING_PLUS:
        /* 0 .. n-1, then n-1 .. 0: both ends repeat. */
        for (i = 0; i < n && len < cap; i++) out[len++] = (uint8_t)i;
        for (i = n - 1; i >= 0 && len < cap; i--) out[len++] = (uint8_t)i;
        break;
    case SEQ_PH_ODD_EVN:
        for (i = 0; i < n; i += 2) out[len++] = (uint8_t)i;
        for (i = 1; i < n; i += 2) out[len++] = (uint8_t)i;
        break;
    case SEQ_PH_IN_OUT: {
        int l = 0, r = n - 1;

        while (l <= r) {
            out[len++] = (uint8_t)l++;
            if (l <= r) out[len++] = (uint8_t)r--;
        }
        break;
    }
    case SEQ_PH_OUT_IN: {
        int l = 0, r = n - 1;

        while (l <= r) {
            out[len++] = (uint8_t)l++;
            if (l <= r) out[len++] = (uint8_t)r--;
        }
        /* Reverse of IN-OUT. */
        for (i = 0; i < len / 2; i++) {
            uint8_t t = out[i];

            out[i] = out[len - 1 - i];
            out[len - 1 - i] = t;
        }
        break;
    }
    case SEQ_PH_2F_1B:
        /* Two forward, one back: i, i+1, i+2, i+1 for every i. */
        for (i = 0; i < n && len < cap; i++) {
            int p1 = i + 1;
            int p2 = i + 2;

            if (p1 >= n) p1 -= n;
            while (p2 >= n) p2 -= n;
            if (len < cap) out[len++] = (uint8_t)i;
            if (len < cap) out[len++] = (uint8_t)p1;
            if (len < cap) out[len++] = (uint8_t)p2;
            if (len < cap) out[len++] = (uint8_t)p1;
        }
        break;
    default:
        return -1;              /* DRUNK, SHUF, RAND are stateful */
    }
    if (len > cap) len = cap;
    return len;
}

/* ------------------------------------------------------------------ rng --- */

/* Every draw is a pure function of (seed, track, purpose, draw index): the
 * order of draws is fixed by this module, so the same seed and pattern give
 * bit-identical playback. */
static inline uint32_t nd(seq_stepseq_t *ss, int purpose)
{
    return seq_rng_draw(ss->rng_key, (uint32_t)purpose, ss->draw++);
}

/* --------------------------------------------------------------- helpers --- */

static inline uint32_t step_ticks(const seq_stepseq_t *ss)
{
    return seq_lane_zoom_ticks(ss->zoom);
}

/* The pattern's JUMP target for a step: the lowest lane carrying an ON cell
 * with action JUMP wins (a shared playhead has one destination). 0xFF when
 * the step has no JUMP. */
static uint8_t jump_target(const seq_stepseq_t *ss, int step)
{
    int lane;

    if (!ss->pat || step < 0 || step >= SEQ_LANE_MAX_STEPS) return 0xFF;
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        const seq_lane_step_t *c = seq_lane_cell_const(ss->pat, lane, step);

        if (!c) continue;
        if (!(c->flags & SEQ_LANE_FLAG_ON)) continue;
        if (seq_lane_action(c) != SEQ_LANE_ACT_JUMP) continue;
        return (uint8_t)clamp_i(c->jump, 0, ss->n - 1);
    }
    return 0xFF;
}

/* One R-NOTE pick: uniform over the scale notes inside the cell's octave.
 * The set is the 12-bit scale mask (C major by default); notes outside
 * C1..C6 are dropped.  Returns the original note when the set is empty. */
static int scale_pick(seq_stepseq_t *ss, int note, uint32_t roll)
{
    uint8_t cand[12];
    int n = 0;
    int base = note - note % 12;
    int semi;

    for (semi = 0; semi < 12; semi++) {
        int nn = base + semi;

        if (!(ss->scale_mask & (1u << semi))) continue;
        if (nn < SEQ_LANE_NOTE_MIN || nn > SEQ_LANE_NOTE_MAX) continue;
        cand[n++] = (uint8_t)nn;
    }
    if (n == 0) return note;
    return cand[roll % (uint32_t)n];
}

/* ---------------------------------------------------------- pending queue --- */

/* Lane events lost to a full per-track queue, all tracks (telemetry). */
volatile uint32_t g_stepseq_ev_dropped;

static seq_lane_ev_t *ev_alloc(seq_stepseq_t *ss, uint32_t due, int kind,
                               int lane)
{
    int i;

    if (ss->nev >= SEQ_STEPSEQ_MAX_EVENTS) {
        ss->dropped++;
        g_stepseq_ev_dropped++;
        return NULL;
    }
    /* Keep the queue sorted by due tick, lane, then ON before OFF. */
    i = ss->nev;
    while (i > 0) {
        const seq_lane_ev_t *p = &ss->ev[i - 1];

        if (p->due < due) break;
        if (p->due == due && p->lane < lane) break;
        if (p->due == due && p->lane == lane && p->kind >= kind) break;
        ss->ev[i] = ss->ev[i - 1];
        i--;
    }
    memset(&ss->ev[i], 0, sizeof ss->ev[i]);
    ss->ev[i].due = due;
    ss->ev[i].kind = (uint8_t)kind;
    ss->ev[i].lane = (uint8_t)lane;
    ss->nev++;
    return &ss->ev[i];
}

/* Drop a lane's pending note-off (the lane is being retargeted/retriggered
 * before its previous note's length ran out) and compact immediately so
 * cancelled slots are freed right away and no tombstones linger. */
/* Drop a lane's pending ratchet repeats (a new step attacks the lane). */
static void ev_cancel_burst(seq_stepseq_t *ss, int lane)
{
    int i, w = 0;
    int n = (int)ss->nev;

    for (i = 0; i < n; i++) {
        if (ss->ev[i].kind == SEQ_LANE_EV_ON &&
            (ss->ev[i].burst & SEQ_LANE_BURST_CONT) &&
            ss->ev[i].lane == (uint8_t)lane)
            continue;
        if (w != i) ss->ev[w] = ss->ev[i];
        w++;
    }
    ss->nev = (uint8_t)w;
}

static void ev_cancel_off(seq_stepseq_t *ss, int lane)
{
    int i, w = 0;
    int n = (int)ss->nev;

    for (i = 0; i < n; i++) {
        if (ss->ev[i].kind == SEQ_LANE_EV_OFF &&
            ss->ev[i].lane == (uint8_t)lane)
            continue;
        if (w != i) ss->ev[w] = ss->ev[i];
        w++;
    }
    ss->nev = (uint8_t)w;
}

/* Drop all pending note-on events (e.g. when live STEPS/ZOOM/PLAYHEAD edits
 * reschedule the next step boundary) while preserving note-offs so sounding
 * voices still release cleanly. */
static void ev_cancel_future_on(seq_stepseq_t *ss)
{
    int i, w = 0;
    int n = (int)ss->nev;

    for (i = 0; i < n; i++) {
        if (ss->ev[i].kind == SEQ_LANE_EV_ON)
            continue;
        if (w != i) ss->ev[w] = ss->ev[i];
        w++;
    }
    ss->nev = (uint8_t)w;
}

static inline void ev_remove(seq_stepseq_t *ss, int idx)
{
    int rem = (int)ss->nev - idx - 1;

    if (rem > 0)
        memmove(&ss->ev[idx], &ss->ev[idx + 1],
                (size_t)rem * sizeof ss->ev[0]);
    ss->nev--;
}

/* -------------------------------------------------------------- emission --- */

static void emit_event(seq_stepseq_t *ss, seq_emit_fn emit, void *user,
                       const seq_lane_ev_t *e, int on)
{
    seq_event_t out;

    if (!emit) return;
    memset(&out, 0, sizeof out);
    out.track = ss->track;
    out.note = e->note;
    out.velocity = on ? e->velocity : 0;
    out.cents = e->cents;
    out.length_ticks = e->length;
    out.lane = (uint8_t)(e->lane + 1u);   /* 1..8; 0 means "no lane" */
    out.flags = on ? (uint8_t)(SEQ_EVF_ON | e->flags)
                   : (uint8_t)SEQ_EVF_OFF;
    if (on) {
        out.lane_glide_ms = seq_lane_glide_ms(
            e->glide, ss->step_ticks ? ss->step_ticks : 24u,
            ss->bpm_milli ? ss->bpm_milli : 120000u);
        out.lane_sample = e->sample;
        out.lane_glide_from = e->glide_from;
    }
    emit(user, &out);
}

static void ev_fire(seq_stepseq_t *ss, seq_emit_fn emit, void *user)
{
    while (ss->nev > 0u) {
        seq_lane_ev_t e;
        int lane;

        /* Queue is sorted by due tick ascending: stop at the first future event. */
        if (ss->ev[0].due > ss->tick) break;

        e = ss->ev[0];
        ev_remove(ss, 0);
        lane = e.lane;
        /* A ratchet repeat ends its burst when the lane's next step attack
         * lands on the same tick (queued earlier, it yields to it), or when
         * its own step was cleared or lost its ratchet meanwhile. */
        if (e.kind == SEQ_LANE_EV_ON && (e.burst & SEQ_LANE_BURST_CONT)) {
            const seq_lane_step_t *src =
                seq_lane_cell_const(ss->pat, lane, e.burst_step);
            int j, step_due = 0;

            for (j = 0; j < (int)ss->nev && ss->ev[j].due <= ss->tick; j++)
                if (ss->ev[j].kind == SEQ_LANE_EV_ON &&
                    !(ss->ev[j].burst & SEQ_LANE_BURST_CONT) &&
                    ss->ev[j].lane == (uint8_t)lane)
                    step_due = 1;
            if (step_due || !src || !(src->flags & SEQ_LANE_FLAG_ON) ||
                (seq_lane_ratchet_count(src) <= 1 &&
                 seq_lane_action(src) != SEQ_LANE_ACT_RATCH))
                continue;
        }
        if (e.kind == SEQ_LANE_EV_OFF) {
            int j, keep_legato = 0;

            for (j = 0; j < (int)ss->nev; j++) {
                const seq_lane_ev_t *nx = &ss->ev[j];

                if (nx->due > ss->tick) break;
                if (nx->kind == SEQ_LANE_EV_ON && nx->lane == (uint8_t)lane &&
                    (nx->flags & (SEQ_EVF_SLIDE | SEQ_EVF_TIE))) {
                    keep_legato = 1;
                    break;
                }
            }
            if (!keep_legato) {
                emit_event(ss, emit, user, &e, 0);
                if ((ss->sound & (uint8_t)(1u << lane)) &&
                    ss->sound_note[lane] == (int8_t)e.note)
                    ss->sound &= (uint8_t)~(1u << lane);
            }
        } else {
            /* A step's own attack ends any ratchet still repeating on this
             * lane: a beat-synced burst (up to a bar apart) must not fire
             * over, or cut, the next note. */
            if (!(e.burst & SEQ_LANE_BURST_CONT)) ev_cancel_burst(ss, lane);
            /* A lane is monophonic.  A retarget step (glide > 0 or length
             * > 100 %) keeps the sounding voice and just moves it; any
             * other attack releases the old note first. */
            if (ss->sound & (uint8_t)(1u << lane)) {
                if (e.flags & (SEQ_EVF_SLIDE | SEQ_EVF_TIE)) {
                    ev_cancel_off(ss, lane);
                } else {
                    seq_lane_ev_t off;

                    ev_cancel_off(ss, lane);
                    memset(&off, 0, sizeof off);
                    off.kind = SEQ_LANE_EV_OFF;
                    off.lane = (uint8_t)lane;
                    off.note = (uint8_t)ss->sound_note[lane];
                    emit_event(ss, emit, user, &off, 0);
                }
            }
            emit_event(ss, emit, user, &e, 1);
            ss->sound |= (uint8_t)(1u << lane);
            ss->sound_note[lane] = (int8_t)e.note;
            {
                uint32_t len = e.length ? e.length : 1u;
                seq_lane_ev_t *off = ev_alloc(ss, e.due + len,
                                              SEQ_LANE_EV_OFF, lane);

                if (off) {
                    off->note = e.note;
                    off->length = 0;
                }
            }
            if ((e.burst & SEQ_LANE_BURST_LEFT) > 0u) {
                /* The next repeat: same lane, pitch offset accumulated in
                 * cents, velocity moved by the slope, re-attacked. */
                seq_lane_ev_t *nx = ev_alloc(ss, e.due + e.burst_gap,
                                             SEQ_LANE_EV_ON, lane);

                if (nx) {
                    /* Every hit of a burst is as long as the first one
                     * (3/4 of the gap in AUTO, LENGTH at a RATCH RATE). */
                    int32_t blen = (int32_t)e.length;

                    if (blen < 1) blen = 1;
                    nx->note = e.note;
                    nx->velocity = (uint8_t)clamp_i(
                        (int)e.velocity + e.burst_slope, 1, 127);
                    nx->cents = (int16_t)clamp_i(
                        (int)e.cents + e.burst_pitch,
                        -SEQ_LANE_CENTS_MAX, SEQ_LANE_CENTS_MAX);
                    nx->length = (uint16_t)blen;
                    nx->glide = 0;
                    nx->sample = e.sample;
                    nx->burst = (uint8_t)(SEQ_LANE_BURST_CONT |
                        ((e.burst & SEQ_LANE_BURST_LEFT) - 1u));
                    nx->burst_step = e.burst_step;
                    nx->burst_gap = e.burst_gap;
                    nx->burst_pitch = e.burst_pitch;
                    nx->burst_slope = e.burst_slope;
                    nx->flags = SEQ_EVF_RATCHET;
                }
            }
        }
    }
}

/* -------------------------------------------------------------- schedule --- */

/* Schedule one step's lane events at `start` (the step's boundary).  This is
 * called one window early, so a negative nudge can land inside the previous
 * step.  `first` clamps the very first window's negative delays to "now"
 * because the clock has no earlier tick to schedule into. */
static void schedule_step(seq_stepseq_t *ss, int step, uint32_t start,
                          int first)
{
    uint32_t d = step_ticks(ss);
    int lane;
    /* What each lane played before this step: a linked note glides from the
     * pitch that sounded, even if its source lane plays again now. */
    uint8_t prev[SEQ_LANE_COUNT];

    memcpy(prev, ss->played, sizeof prev);
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        const seq_lane_step_t *c = seq_lane_cell_const(ss->pat, lane, step);
        int note, vel, repeats;
        int32_t delay, due, total, gap;
        uint8_t flags;

        if (!c) continue;
        if (!(c->flags & SEQ_LANE_FLAG_ON)) continue;
        {
            int act = seq_lane_action(c);

            if (act == SEQ_LANE_ACT_SKIP) continue;
            /* CHANCE: 100 % always fires; a roll on 0..99 is compared. */
            if (c->chance < 100u &&
                (int)(nd(ss, SEQ_R_LANE_CHANCE) % 100u) >= (int)c->chance)
                continue;

            note = c->note;
            vel = c->velocity;
            switch (act) {
            case SEQ_LANE_ACT_OCT_UP:
                note = clamp_i(note + 12, SEQ_LANE_NOTE_MIN, SEQ_LANE_NOTE_MAX);
                break;
            case SEQ_LANE_ACT_OCT_DOWN:
                note = clamp_i(note - 12, SEQ_LANE_NOTE_MIN, SEQ_LANE_NOTE_MAX);
                break;
            case SEQ_LANE_ACT_R_NOTE:
                note = scale_pick(ss, note, nd(ss, SEQ_R_LANE_NOTE));
                break;
            case SEQ_LANE_ACT_R_VEL:
                /* +-20 % of the stored velocity, uniform, one draw. */
                vel += ((int)(nd(ss, SEQ_R_LANE_VEL) % 41u) - 20) * vel / 100;
                vel = clamp_i(vel, 1, 127);
                break;
            default:
                break;
            }

            /* RATCHET: the field always sets the repeat count; the RATCH action
             * forces a burst even when the field is 1 (4 repeats). */
            repeats = seq_lane_ratchet_count(c);
            if (act == SEQ_LANE_ACT_RATCH && repeats < 4) repeats = 4;
        }

        total = (int32_t)seq_lane_length_ticks(c, d);
        if (total < 1) total = 1;
        if (repeats > 1 && seq_lane_ratch_rate_ticks(seq_lane_ratchet_rate(c))) {
            /* RATCH RATE: the repeats sit on the beat, `rate` apart; each
             * hit keeps the step's LENGTH, at most 3/4 of the gap. */
            gap = (int32_t)seq_lane_ratch_rate_ticks(seq_lane_ratchet_rate(c));
            if (total > gap * 3 / 4) total = gap * 3 / 4;
            if (total < 1) total = 1;
        } else {
            gap = repeats > 1 ? total / repeats : total;
        }
        if (gap < 1) gap = 1;

        /* NUDGE shifts the attack by up to half a step either way. */
        delay = ((int32_t)c->nudge * (int32_t)d) / 100;
        due = (int32_t)start + delay;
        if (due < (int32_t)ss->tick) due = (int32_t)ss->tick;
        if (first && due < (int32_t)start) due = (int32_t)start;

        {
            int is_sample = (c->flags & SEQ_LANE_FLAG_SAMPLE) != 0u;
            seq_lane_ev_t *e = ev_alloc(ss, (uint32_t)due, SEQ_LANE_EV_ON,
                                        lane);

            flags = 0;
            if (!is_sample && c->glide > 0u) flags |= SEQ_EVF_SLIDE;
            if (seq_lane_is_tie(c)) flags |= SEQ_EVF_TIE;
            if (repeats > 1) flags |= SEQ_EVF_RATCHET;

            if (!e) continue;
            e->note = (uint8_t)note;
            ss->played[lane] = (uint8_t)note;
            e->velocity = (uint8_t)clamp_i(vel, 1, 127);
            e->cents = c->cents;
            e->length = (uint16_t)(repeats > 1 &&
                                   !seq_lane_ratch_rate_ticks(seq_lane_ratchet_rate(c))
                                   ? (uint32_t)(gap * 3 / 4) : (uint32_t)total);
            if (e->length < 1) e->length = 1;
            e->flags = flags;
            e->glide = is_sample ? 0u : c->glide;
            e->sample = is_sample
                ? (uint8_t)(clamp_i(c->glide, 0, 63) + 1) : 0u;
            /* A glide link slides from another lane's previous note. */
            if (!is_sample && c->glide > 0u) {
                int src = seq_lane_link_src(c);

                if (src >= 0 && src != lane) {
                    int ps = seq_lane_prev_on(ss->pat, src, step);
                    const seq_lane_step_t *sc = ps >= 0
                        ? seq_lane_cell_const(ss->pat, src, ps) : NULL;

                    if (prev[src] != 0u) e->glide_from = prev[src];
                    else if (sc) e->glide_from = sc->note;
                }
            }
            e->burst = (uint8_t)(repeats > 1 ? repeats - 1 : 0);
            e->burst_step = (uint8_t)step;
            e->burst_gap = (uint16_t)gap;
            /* Pitch: rpitch semitones spread over the burst, in cents, added
             * to the note's per-note pitch offset each repeat. */
            e->burst_pitch = repeats > 1
                ? (int16_t)clamp_i(((int)c->rpitch * 100) / (repeats - 1),
                                   -1200, 1200)
                : 0;
            /* Velocity: rslope % of the stored velocity spread across the
             * burst, split per repeat.  +100 % ends at twice the stored
             * velocity, -100 % at silence; a positive slope rises. */
            e->burst_slope = repeats > 1
                ? (int16_t)clamp_i(((int)c->velocity * (int)c->rslope) /
                                   (100 * (repeats - 1)), -127, 127)
                : 0;
        }
    }
}

/* --------------------------------------------------------------- playhead --- */

/* One draw of the shared playhead.  `ss->jump` (a JUMP target set by the
 * step just drawn) is consumed here: the shared playhead moves to the
 * target, and for the deterministic modes the cursor resumes at the first
 * later position in the cycle that plays that step. */
static uint8_t draw_step(seq_stepseq_t *ss)
{
    uint8_t s = 0;
    int n = ss->n;

    if (ss->jump != 0xFF) {
        s = (uint8_t)(ss->jump % (uint16_t)n);
        ss->jump = 0xFF;
        switch (ss->mode) {
        case SEQ_PH_DRUNK:
            ss->drunk = s;
            break;
        case SEQ_PH_SHUF:
        case SEQ_PH_RAND:
            break;
        default: {
            int j;

            for (j = ss->pos; j < ss->pos + ss->seq_len; j++) {
                if (ss->seq[j % ss->seq_len] == s) {
                    ss->pos = (uint16_t)((j + 1) % ss->seq_len);
                    break;
                }
            }
            break;
        }
        }
        return s;
    }

    switch (ss->mode) {
    case SEQ_PH_DRUNK:
        if (ss->first) {
            ss->first = 0;      /* the walk starts on step 0 */
        } else {
            int dir = (nd(ss, SEQ_R_PLAYHEAD) & 1u) ? 1 : -1;

            ss->drunk = (uint8_t)(((int)ss->drunk + dir + n) % n);
        }
        s = ss->drunk;
        break;
    case SEQ_PH_SHUF:
        if (ss->bag_n == 0) {
            int i;

            for (i = 0; i < n; i++) ss->bag[i] = (uint8_t)i;
            for (i = n - 1; i > 0; i--) {
                int j = (int)(nd(ss, SEQ_R_PLAYHEAD) % (uint32_t)(i + 1));
                uint8_t t = ss->bag[i];

                ss->bag[i] = ss->bag[j];
                ss->bag[j] = t;
            }
            ss->bag_n = (uint16_t)n;
        }
        s = ss->bag[--ss->bag_n];
        break;
    case SEQ_PH_RAND:
        s = (uint8_t)(nd(ss, SEQ_R_PLAYHEAD) % (uint32_t)n);
        break;
    case SEQ_PH_2F_1B: {
        /* Analytic 2F-1B (i, i+1, i+2, i+1) supports full 4*N cycle up to
         * N=256 (1024 entries) without truncating at sizeof(ss->seq)=512. */
        uint32_t i = (uint32_t)ss->pos >> 2;
        uint32_t k = (uint32_t)ss->pos & 3u;
        uint32_t off = (k == 3u) ? 1u : k;

        s = (uint8_t)((i + off) % (uint32_t)n);
        ss->pos++;
        if (ss->pos >= ss->seq_len) ss->pos = 0;
        break;
    }
    default:
        if (!ss->seq_len) {
            s = 0;
            break;
        }
        s = ss->seq[ss->pos];
        ss->pos++;
        if (ss->pos >= ss->seq_len) ss->pos = 0;
        break;
    }
    return s;
}

static void ph_reset(seq_stepseq_t *ss)
{
    ss->drunk = 0;
    ss->first = 1;
    ss->pos = 0;
    ss->bag_n = 0;
    ss->jump = 0xFF;
    ss->have_next = 0;
    ss->seq_len = 0;
    if (ss->mode == SEQ_PH_2F_1B) {
        ss->seq_len = (uint16_t)(4u * (uint32_t)ss->n);
    } else if (ss->mode < SEQ_PH_2F_1B) {
        int len = seq_ph_order(ss->mode, ss->n, ss->seq, (int)sizeof ss->seq);

        ss->seq_len = (uint16_t)(len > 0 ? len : 0);
    }
}

/* Re-read the pattern's N/zoom/mode/seed.  A change rebuilds the playhead
 * table and aligns the next boundary and deterministic position to the global
 * transport clock (`ss->tick`) so tracks stay phase-locked and never restart
 * to step 0; sounding lanes keep playing until their note-off. */
static void sync_settings(seq_stepseq_t *ss)
{
    const seq_lane_pattern_t *p = ss->pat;
    uint32_t old_window_end;
    uint32_t d;

    if (!p) return;
    if (ss->n == p->steps && ss->zoom == p->zoom &&
        ss->mode == p->playhead)
        return;
    old_window_end = ss->window_end;
    ss->n = (uint16_t)clamp_i(p->steps, 1, SEQ_LANE_MAX_STEPS);
    ss->zoom = (uint8_t)clamp_i(p->zoom, 0, SEQ_LANE_ZOOM_COUNT - 1);
    ss->mode = (uint8_t)clamp_i(p->playhead, 0, SEQ_PH_COUNT - 1);
    ss->step_ticks = step_ticks(ss);
    d = ss->step_ticks;
    ph_reset(ss);
    if (ss->tick >= old_window_end && (ss->tick % d) == 0u)
        ss->window_end = ss->tick;
    else
        ss->window_end = ((ss->tick / d) + 1u) * d;
    if (ss->seq_len > 0u)
        ss->pos = (uint16_t)((ss->window_end / d) % ss->seq_len);
    ev_cancel_future_on(ss);
    ss->next = draw_step(ss);
    ss->jump = jump_target(ss, ss->next);
    ss->have_next = 1;
    if (ss->pat)
        schedule_step(ss, ss->next, ss->window_end,
                      ss->window_end == ss->tick ? 1 : 0);
}

/* --------------------------------------------------------------- window --- */

static void begin_window(seq_stepseq_t *ss)
{
    uint32_t d = step_ticks(ss);

    if (!ss->have_next) {
        ss->next = draw_step(ss);
        ss->jump = jump_target(ss, ss->next);
        ss->have_next = 1;
    }
    ss->cur = ss->next;
    ss->window_end += d;
    ss->steps_fired++;
#ifdef MOD_DEST_COUNT
    /* Lane player STEP source: the step this window enters.  A one-step
     * pattern has no progress to report. */
    if (ss->n > 1) mod_step(ss->track, (int)ss->cur, (int)ss->n);
#endif
    /* Draw the following step now (one window early) so a negative nudge can
     * land inside the window that is starting.  The JUMP of the step just
     * entered is what the draw consumes. */
    ss->next = draw_step(ss);
    ss->jump = jump_target(ss, ss->next);
    ss->have_next = 1;
    if (ss->pat) schedule_step(ss, ss->next, ss->window_end, 0);
}

/* ------------------------------------------------------------------- API --- */

void seq_stepseq_bind(seq_stepseq_t *ss, const seq_lane_pattern_t *pat,
                      const seq_stepseq_cfg_t *cfg)
{
    uint32_t seed;

    if (!ss) return;
    memset(ss, 0, sizeof *ss);
    ss->pat = pat;
    ss->scale_mask = cfg && cfg->scale_mask ? cfg->scale_mask
                                            : SEQ_LANE_SCALE_MAJOR;
    ss->track = cfg ? (uint8_t)(cfg->track & 15u) : 0;
    if (!pat) return;
    ss->n = (uint16_t)clamp_i(pat->steps, 1, SEQ_LANE_MAX_STEPS);
    ss->zoom = (uint8_t)clamp_i(pat->zoom, 0, SEQ_LANE_ZOOM_COUNT - 1);
    ss->mode = (uint8_t)clamp_i(pat->playhead, 0, SEQ_PH_COUNT - 1);
    seed = (cfg && cfg->seed) ? cfg->seed : pat->seed;
    ss->seed = seed;
    ss->rng_key = seq_rng_key(seed, ss->track, 0, 0);
    ss->step_ticks = step_ticks(ss);
    ss->bpm_milli = 120000u;
    ph_reset(ss);
}

void seq_stepseq_set_bpm_milli(seq_stepseq_t *ss, uint32_t bpm_milli)
{
    if (!ss) return;
    if (bpm_milli >= 20000u && bpm_milli <= 300000u)
        ss->bpm_milli = bpm_milli;
}

void seq_stepseq_start(seq_stepseq_t *ss, uint32_t tick, seq_emit_fn emit,
                       void *user)
{
    int lane;

    if (!ss) return;
    /* Release anything still sounding from the previous run. */
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        if (ss->sound & (uint8_t)(1u << lane)) {
            seq_lane_ev_t off;

            memset(&off, 0, sizeof off);
            off.lane = (uint8_t)lane;
            off.note = (uint8_t)ss->sound_note[lane];
            emit_event(ss, emit, user, &off, 0);
        }
    }
    ss->sound = 0;
    memset(ss->sound_note, 0, sizeof ss->sound_note);
    memset(ss->played, 0, sizeof ss->played);
    ss->nev = 0;
    ss->dropped = 0;
    ss->steps_fired = 0;
    ss->draw = 0;               /* the seed always starts the same way */
    ss->tick = tick;
    if (ss->pat) {
        ss->n = (uint16_t)clamp_i(ss->pat->steps, 1, SEQ_LANE_MAX_STEPS);
        ss->zoom = (uint8_t)clamp_i(ss->pat->zoom, 0, SEQ_LANE_ZOOM_COUNT - 1);
        ss->mode = (uint8_t)clamp_i(ss->pat->playhead, 0, SEQ_PH_COUNT - 1);
    }
    ss->step_ticks = step_ticks(ss);
    ph_reset(ss);
    if (!ss->pat) return;
    ss->running = 1;
    {
        uint32_t d = ss->step_ticks;
        uint32_t cur_idx = tick / d;

        ss->window_end = (cur_idx + 1u) * d;
        if (ss->seq_len > 0u)
            ss->pos = (uint16_t)(cur_idx % ss->seq_len);
        ss->cur = draw_step(ss);
#ifdef MOD_DEST_COUNT
        if (ss->n > 1) mod_step(ss->track, (int)ss->cur, (int)ss->n);
#endif
        ss->jump = jump_target(ss, ss->cur);
        ss->next = draw_step(ss);
        ss->jump = jump_target(ss, ss->next);
        ss->have_next = 1;
        if ((tick % d) == 0u)
            schedule_step(ss, ss->cur, tick, 1);
        schedule_step(ss, ss->next, ss->window_end, 0);
    }
}

void seq_stepseq_stop(seq_stepseq_t *ss, seq_emit_fn emit, void *user)
{
    int lane;

    if (!ss) return;
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        if (!(ss->sound & (uint8_t)(1u << lane))) continue;
        {
            seq_lane_ev_t off;

            memset(&off, 0, sizeof off);
            off.lane = (uint8_t)lane;
            off.note = (uint8_t)ss->sound_note[lane];
            emit_event(ss, emit, user, &off, 0);
        }
    }
    ss->sound = 0;
    ss->nev = 0;
    ss->running = 0;
    ss->have_next = 0;
}

void seq_stepseq_advance(seq_stepseq_t *ss, uint32_t ticks, seq_emit_fn emit,
                         void *user)
{
    uint32_t target;

    if (!ss || !ss->running || !ss->pat) return;
    sync_settings(ss);
    ss->step_ticks = step_ticks(ss);
    target = ss->tick + ticks;
    while (ss->tick < target) {
        uint32_t next = target;

        if (ss->window_end < next) next = ss->window_end;
        if (ss->nev > 0u && ss->ev[0].due < next) next = ss->ev[0].due;
        if (next > ss->tick) {
            ss->tick = next;
            if (ss->tick >= target) break;
        }
        while (ss->tick >= ss->window_end) begin_window(ss);
        if (ss->nev > 0u && ss->ev[0].due <= ss->tick)
            ev_fire(ss, emit, user);
        ss->tick++;
    }
}

int seq_stepseq_step(const seq_stepseq_t *ss)
{
    return ss ? (int)ss->cur : 0;
}

uint32_t seq_stepseq_step_ticks(const seq_stepseq_t *ss)
{
    return ss ? ss->step_ticks : 24u;
}
