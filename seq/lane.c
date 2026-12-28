#include "lane.h"

#include <string.h>

#if defined(__arm__)
#define SEQ_LANE_POOL_SDRAM __attribute__((section(".project_bss"), aligned(16)))
#else
#define SEQ_LANE_POOL_SDRAM
#endif

/* The shared page pool: 128 pages x 8 lanes x 16 cells x 14 bytes = 224 KiB
 * in SDRAM.  A bitmap of granted pages; grants are contiguous so a pattern
 * indexes its run with page_base + page. */
static seq_lane_page_t s_pool[SEQ_LANE_POOL_PAGES] SEQ_LANE_POOL_SDRAM;
static uint8_t s_pool_used[(SEQ_LANE_POOL_PAGES + 7) / 8];
/* The grant that owns each page.  0 is free; ids start at 1 and wrap.  A
 * shallow copy of a pattern shares the grant id, so an undo slot never frees
 * a page twice and a stale grant cannot reach another pattern's data. */
static uint16_t s_pool_owner[SEQ_LANE_POOL_PAGES];
static uint16_t s_pool_next = 1u;

/* The live session source, if one is installed (see lane.h). */
static seq_lane_source_fn s_source;
static void *s_source_user;

static const seq_lane_step_t k_step_default = {
    .note = 60,                 /* C4 */
    .velocity = 100,
    .length = 75,
    .glide = 0,
    .ratchet = 1,
    .rslope = 0,
    .rpitch = 0,
    .nudge = 0,
    .chance = 100,
    .action = SEQ_LANE_ACT_PLAY,
    .jump = 0,
    .flags = 0,
    .cents = 0,
};

#if defined(__GNUC__) && !defined(__clang__)
#define LANE_COLD __attribute__((optimize("Os")))
#else
#define LANE_COLD
#endif

LANE_COLD void seq_lane_set_source(seq_lane_source_fn fn, void *user)
{
    s_source = fn;
    s_source_user = user;
}

static inline int clamp_i(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

LANE_COLD void seq_lane_defaults(seq_lane_step_t *s)
{
    if (!s) return;
    *s = k_step_default;
}

LANE_COLD void seq_lane_pattern_defaults(seq_lane_pattern_t *p)
{
    int lane, step;

    if (!p) return;
    seq_lane_pattern_release(p);
    memset(p, 0, sizeof *p);
    p->seed = 1u;
    p->steps = SEQ_LANE_STEPS;
    p->zoom = SEQ_LANE_ZOOM_16;
    p->playhead = SEQ_PH_FWD;
    p->pages = 1;
    p->page_base = -1;
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
        for (step = 0; step < SEQ_LANE_STEPS; step++)
            p->step[lane][step] = k_step_default;
}

LANE_COLD static void seq_lane_sanitise(seq_lane_step_t *s)
{
    if (!s) return;
    s->flags &= (uint8_t)(SEQ_LANE_FLAG_ON | SEQ_LANE_FLAG_LOCKED |
                          SEQ_LANE_FLAG_SAMPLE | SEQ_LANE_FLAG_LINK |
                          SEQ_LANE_LINK_MASK | SEQ_LANE_FLAG_EXTLEN);
    if (!(s->flags & SEQ_LANE_FLAG_LINK))
        s->flags &= (uint8_t)~SEQ_LANE_LINK_MASK;
    s->cents = (int16_t)clamp_i(s->cents, -SEQ_LANE_CENTS_MAX,
                                SEQ_LANE_CENTS_MAX);
    s->note = (uint8_t)clamp_i(s->note, SEQ_LANE_NOTE_MIN, SEQ_LANE_NOTE_MAX);
    s->velocity = (uint8_t)clamp_i(s->velocity, 1, 127);
    if (!(s->flags & SEQ_LANE_FLAG_EXTLEN)) {
        s->length = (uint8_t)clamp_i(s->length, 3, 255);   /* legacy range */
        s->action = (uint8_t)clamp_i(s->action, 0, SEQ_LANE_ACT_COUNT - 1);
    }
    s->glide = (uint8_t)clamp_i(s->glide, 0,
                                (s->flags & SEQ_LANE_FLAG_SAMPLE)
                                    ? 63 : SEQ_GLIDE_MAX);
    s->ratchet = seq_lane_ratchet_pack(seq_lane_ratchet_count(s),
                                       seq_lane_ratchet_rate(s));
    s->rslope = (int8_t)clamp_i(s->rslope, -100, 100);
    s->rpitch = (int8_t)clamp_i(s->rpitch, -12, 12);
    s->nudge = (int8_t)clamp_i(s->nudge, -50, 50);
    s->chance = (uint8_t)clamp_i(s->chance, 0, 100);
    s->jump = (uint8_t)clamp_i(s->jump, 0, SEQ_LANE_MAX_STEPS - 1);
}

static uint16_t seq_lane_pool_owner(int index);

LANE_COLD void seq_lane_pattern_sanitise(seq_lane_pattern_t *p)
{
    int lane, step, page;

    if (!p) return;
    p->steps = (uint16_t)clamp_i(p->steps, 1, SEQ_LANE_MAX_STEPS);
    p->zoom = (uint8_t)clamp_i(p->zoom, 0, SEQ_LANE_ZOOM_COUNT - 1);
    p->playhead = (uint8_t)clamp_i(p->playhead, 0, SEQ_PH_COUNT - 1);
    p->pad = 0;
    p->pages = (uint8_t)clamp_i(p->pages, 1, SEQ_LANE_MAX_PAGES);
    if (p->page_base < 0 || p->page_base >= SEQ_LANE_POOL_PAGES ||
        p->page_base + p->pages - 1 > SEQ_LANE_POOL_PAGES ||
        p->grant == 0u || seq_lane_pool_owner(p->page_base) != p->grant) {
        p->page_base = -1;
        p->pages = 1;
        p->grant = 0;
    }
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
        for (step = 0; step < SEQ_LANE_STEPS; step++)
            seq_lane_sanitise(&p->step[lane][step]);
    for (page = 1; page < p->pages; page++) {
        seq_lane_step_t *cells = seq_lane_pool_page(p->page_base, page);
        int i;

        if (!cells) continue;
        for (i = 0; i < SEQ_LANE_COUNT * SEQ_LANE_STEPS; i++)
            seq_lane_sanitise(&cells[i]);
    }
}

/* ---- the page pool ----------------------------------------------------- */

LANE_COLD void seq_lane_pool_init(void)
{
    memset(s_pool_used, 0, sizeof s_pool_used);
    memset(s_pool_owner, 0, sizeof s_pool_owner);
    s_pool_next = 1u;
}

static inline uint16_t seq_lane_pool_owner(int index)
{
    if ((unsigned)index >= (unsigned)SEQ_LANE_POOL_PAGES) return 0;
    return s_pool_owner[index];
}

LANE_COLD static int seq_lane_pool_alloc(int pages)
{
    int start = -1, run = 0, i;

    if (pages < 1 || pages > SEQ_LANE_POOL_PAGES) return -1;
    for (i = 0; i < SEQ_LANE_POOL_PAGES; i++) {
        if (run == 0 && (i & 7) == 0 && s_pool_used[i >> 3] == 0xFFu) {
            i += 7;
            continue;
        }
        if (s_pool_used[i >> 3] & (uint8_t)(1u << (i & 7))) {
            run = 0;
            continue;
        }
        if (run == 0) start = i;
        run++;
        if (run == pages) {
            int j;
            uint16_t grant = s_pool_next++;

            if (s_pool_next == 0u) s_pool_next = 1u;
            for (j = start; j < start + pages; j++) {
                s_pool_used[j >> 3] |= (uint8_t)(1u << (j & 7));
                s_pool_owner[j] = grant;
            }
            return start;
        }
    }
    return -1;
}

LANE_COLD static void seq_lane_pool_free(int base, int pages, uint16_t grant)
{
    int i;

    if (base < 0 || pages < 1 || grant == 0u) return;
    if (base + pages > SEQ_LANE_POOL_PAGES) return;
    for (i = base; i < base + pages; i++) {
        if (s_pool_owner[i] != grant) continue;
        s_pool_owner[i] = 0;
        s_pool_used[i >> 3] &= (uint8_t)~(1u << (i & 7));
    }
}

LANE_COLD int seq_lane_pool_used(void)
{
    int n = 0;

    for (size_t i = 0; i < sizeof s_pool_used; i++)
        n += __builtin_popcount((unsigned)s_pool_used[i]);
    return n;
}

seq_lane_step_t *seq_lane_pool_page(int base, int index)
{
    /* Page 0 lives inline in the pattern; pooled pages are numbered 1.. and
     * map to the grant's run starting at `base`. */
    if (base < 0 || index < 1) return NULL;
    if (base + index - 1 >= SEQ_LANE_POOL_PAGES) return NULL;
    return &s_pool[base + index - 1].cell[0][0];
}

LANE_COLD int seq_lane_pattern_resize(seq_lane_pattern_t *p, int steps)
{
    int want_pages, keep_pages, i;

    if (!p) return 0;
    steps = clamp_i(steps, 1, SEQ_LANE_MAX_STEPS);
    want_pages = (steps + SEQ_LANE_STEPS - 1) / SEQ_LANE_STEPS;
    if (want_pages <= 1) {
        seq_lane_pattern_release(p);
        p->steps = (uint16_t)steps;
        return steps;
    }
    keep_pages = p->pages > 0 ? p->pages : 1;
    if (p->grant != 0u && p->page_base >= 0 && want_pages <= keep_pages) {
        /* Keep the grant: a shrink only lowers `steps`, so re-growing costs
         * nothing and no page data moves. */
        p->steps = (uint16_t)steps;
        return steps;
    }
    /* A grow (or a first grant): ask the pool.  On failure keep what we
     * have and report the longer of the old grant and the caller's need. */
    {
        int base = seq_lane_pool_alloc(want_pages - 1);
        int old_base = p->page_base;
        int old_pages = p->pages > 0 ? p->pages : 1;
        uint16_t old_grant = p->grant;

        if (base < 0) {
            p->steps = (uint16_t)clamp_i(steps, 1,
                                         old_pages * SEQ_LANE_STEPS);
            return p->steps;
        }
        if (old_grant != 0u && old_base >= 0) {
            /* `base` was freshly allocated from free slots while `old_base` is
             * still marked used, so the two page runs are disjoint and can be
             * copied directly without a 2 KiB stack bounce buffer. */
            for (i = 0; i < old_pages - 1; i++) {
                seq_lane_step_t *src = seq_lane_pool_page(old_base, i + 1);
                seq_lane_step_t *dst = seq_lane_pool_page(base, i + 1);

                if (src && dst) memcpy(dst, src, sizeof(seq_lane_page_t));
            }
            seq_lane_pool_free(old_base, old_pages - 1, old_grant);
        }
        p->page_base = (int16_t)base;
        p->pages = (uint8_t)want_pages;
        p->grant = seq_lane_pool_owner(base);
        /* A fresh grant carries another pattern's old cells: default every
         * cell of the pages that were just handed over. */
        for (i = (old_grant != 0u ? old_pages - 1 : 0);
             i < want_pages - 1; i++) {
            seq_lane_step_t *cells = seq_lane_pool_page(base, i + 1);
            int k;

            if (!cells) continue;
            for (k = 0; k < SEQ_LANE_COUNT * SEQ_LANE_STEPS; k++)
                cells[k] = k_step_default;
        }
    }
    p->steps = (uint16_t)steps;
    return steps;
}

LANE_COLD void seq_lane_pattern_release(seq_lane_pattern_t *p)
{
    if (!p) return;
    if (p->page_base >= 0 && p->pages > 1 && p->grant != 0u)
        seq_lane_pool_free(p->page_base, p->pages - 1, p->grant);
    p->page_base = -1;
    p->pages = 1;
    p->grant = 0;
}

static inline seq_lane_step_t *lane_cell_direct(seq_lane_pattern_t *p,
                                                int lane, int step)
{
    uint32_t ustep, page;
    int pool_idx;

    if (!p || (unsigned)lane >= (unsigned)SEQ_LANE_COUNT) return NULL;
    if ((unsigned)step >= (unsigned)SEQ_LANE_MAX_STEPS) return NULL;
    ustep = (uint32_t)step;
    if (ustep < (uint32_t)SEQ_LANE_STEPS) return &p->step[lane][ustep];
    page = ustep / (uint32_t)SEQ_LANE_STEPS;
    /* Not granted (or a stale grant from a shallow pattern copy): there is
     * no cell, so the caller sees an empty step rather than page 0's data. */
    if (page >= (uint32_t)p->pages || p->grant == 0u) return NULL;
    pool_idx = (int)p->page_base + (int)page - 1;
    if ((unsigned)pool_idx >= (unsigned)SEQ_LANE_POOL_PAGES ||
        s_pool_owner[pool_idx] != p->grant)
        return NULL;
    return &s_pool[pool_idx].cell[lane][ustep % (uint32_t)SEQ_LANE_STEPS];
}

seq_lane_step_t *seq_lane_cell(seq_lane_pattern_t *p, int lane, int step)
{
    if (__builtin_expect(s_source != NULL, 0)) {
        int handled = 0;
        const seq_lane_step_t *c = s_source(s_source_user, p, lane, step,
                                           &handled);

        if (handled) return (seq_lane_step_t *)c;
    }
    return lane_cell_direct(p, lane, step);
}

const seq_lane_step_t *seq_lane_cell_const(const seq_lane_pattern_t *p,
                                           int lane, int step)
{
    if (__builtin_expect(s_source != NULL, 0)) {
        int handled = 0;
        const seq_lane_step_t *c = s_source(s_source_user, p, lane, step,
                                            &handled);

        if (handled) return c;
    }
    return lane_cell_direct((seq_lane_pattern_t *)p, lane, step);
}

static const uint16_t k_ratch_ticks[SEQ_RATCH_RATE_COUNT] = {
    0, 6, 8, 12, 16, 24, 32, 48, 64, 96, 192, 384
};
static const char *const k_ratch_names[SEQ_RATCH_RATE_COUNT] = {
    "AUTO", "1/64", "1/32T", "1/32", "1/16T", "1/16", "1/8T", "1/8",
    "1/4T", "1/4", "1/2", "1 BAR"
};

uint32_t seq_lane_ratch_rate_ticks(int rate)
{
    if (rate < 0 || rate >= (int)SEQ_RATCH_RATE_COUNT) return 0u;
    return k_ratch_ticks[rate];
}

LANE_COLD const char *seq_lane_ratch_rate_name(int rate)
{
    if (rate < 0 || rate >= (int)SEQ_RATCH_RATE_COUNT) rate = SEQ_RATCH_AUTO;
    return k_ratch_names[rate];
}

uint32_t seq_lane_zoom_ticks(int zoom)
{
    static const uint8_t ticks[SEQ_LANE_ZOOM_COUNT] = { 96, 48, 32, 24, 16, 12 };

    if ((unsigned)zoom >= (unsigned)SEQ_LANE_ZOOM_COUNT) zoom = SEQ_LANE_ZOOM_16;
    return ticks[zoom];
}

LANE_COLD const char *seq_lane_playhead_name(int mode)
{
    static const char *const names[SEQ_PH_COUNT] = {
        "FWD", "REV", "PING", "PING+", "ODD/EVN", "IN-OUT", "OUT-IN",
        "2F-1B", "DRUNK", "SHUF", "RAND"
    };

    if ((unsigned)mode >= (unsigned)SEQ_PH_COUNT) mode = SEQ_PH_FWD;
    return names[mode];
}

int seq_lane_length_32(const seq_lane_step_t *s)
{
    if (!s) return SEQ_LANE_LEN32_DEF;
    if (s->flags & SEQ_LANE_FLAG_EXTLEN) {
        uint32_t raw = (((uint32_t)(s->action >> SEQ_LANE_LENHI_SHIFT)) << 8) |
                       (uint32_t)s->length;
        return (int)(raw + 1u);
    }
    if (s->length <= 200u) {
        int v = ((int)s->length * 32 + 50) / 100;
        return v < 1 ? 1 : v;
    }
    if (s->length == 255u) return 64 * 32;
    return ((int)s->length - 198) * 32;
}

LANE_COLD void seq_lane_set_length_32(seq_lane_step_t *s, int len32)
{
    uint32_t raw;

    if (!s) return;
    len32 = clamp_i(len32, SEQ_LANE_LEN32_MIN, SEQ_LANE_LEN32_MAX);
    if (len32 == SEQ_LANE_LEN32_DEF) {
        /* Default 3/4 ST stays byte-identical to v0.5.5 k_step_default (75%). */
        s->flags &= (uint8_t)~SEQ_LANE_FLAG_EXTLEN;
        s->action &= SEQ_LANE_ACT_MASK;
        s->length = 75u;
        return;
    }
    raw = (uint32_t)(len32 - 1);
    s->flags |= SEQ_LANE_FLAG_EXTLEN;
    s->length = (uint8_t)(raw & 0xFFu);
    s->action = (uint8_t)((s->action & SEQ_LANE_ACT_MASK) |
                          ((raw >> 8) << SEQ_LANE_LENHI_SHIFT));
}

uint32_t seq_lane_length_ticks(const seq_lane_step_t *s, uint32_t step_ticks)
{
    uint32_t ticks;

    if (!s || step_ticks == 0u) return 1u;
    if (s->flags & SEQ_LANE_FLAG_EXTLEN) {
        uint32_t len32 = (uint32_t)seq_lane_length_32(s);

        ticks = (step_ticks * len32 + 16u) / 32u;
    } else if (s->length <= 200u) {
        ticks = (step_ticks * (uint32_t)s->length) / 100u;
    } else {
        uint32_t mult = (s->length == 255u) ? 64u : (uint32_t)(s->length - 198u);

        ticks = step_ticks * mult;
    }
    if (ticks < 1u) ticks = 1u;
    if (ticks > 65535u) ticks = 65535u;
    return ticks;
}

int seq_lane_is_tie(const seq_lane_step_t *s)
{
    if (!s) return 0;
    if (s->flags & SEQ_LANE_FLAG_EXTLEN) return seq_lane_length_32(s) > 32;
    return s->length > 100u;
}

/* Beat-synced glide stops (101..113): indices 0..9 are quarter-step counts
 * (1..48 = 1/4 ST .. 12 ST); 10..12 are fixed 4/4 bars (384, 768, 1536 ticks). */
static const uint8_t k_glide_sync_q[10] = {
    1, 2, 4, 6, 8, 12, 16, 24, 32, 48
};
static const uint16_t k_glide_bar_ticks[3] = { 384, 768, 1536 };
static const char *const k_glide_sync_names[SEQ_GLIDE_SYNC_COUNT] = {
    "1/4 ST", "1/2 ST", "1 ST", "1.5 ST", "2 ST", "3 ST", "4 ST",
    "6 ST", "8 ST", "12 ST", "1 BAR", "2 BARS", "4 BARS"
};

LANE_COLD const char *seq_lane_glide_sync_name(int glide)
{
    int idx = glide - SEQ_GLIDE_SYNC_BASE;

    if (idx < 0 || idx >= SEQ_GLIDE_SYNC_COUNT) return "OFF";
    return k_glide_sync_names[idx];
}

uint32_t seq_lane_glide_ticks(int glide, uint32_t step_ticks)
{
    int idx = glide - SEQ_GLIDE_SYNC_BASE;
    uint32_t ticks;

    if (idx < 0 || idx >= SEQ_GLIDE_SYNC_COUNT) return 0u;
    if (idx >= 10) return (uint32_t)k_glide_bar_ticks[idx - 10];
    if (step_ticks == 0u) step_ticks = 24u;
    ticks = (step_ticks * (uint32_t)k_glide_sync_q[idx] + 2u) / 4u;
    return ticks < 1u ? 1u : ticks;
}

uint16_t seq_lane_glide_ms(int glide, uint32_t step_ticks, uint32_t bpm_milli)
{
    uint32_t ticks, ms;

    if (glide <= 0) return 0u;
    if (glide <= SEQ_GLIDE_MS_MAX) return (uint16_t)((uint32_t)glide * 10u);
    if (glide > SEQ_GLIDE_MAX) glide = SEQ_GLIDE_MAX;
    ticks = seq_lane_glide_ticks(glide, step_ticks);
    if (ticks == 0u) return 0u;
    if (bpm_milli < 20000u || bpm_milli > 300000u) bpm_milli = 120000u;
    /* 1 beat = 96 ticks = 60,000,000 / bpm_milli ms -> 625,000 / bpm_milli ms/tick.
     * Max ticks = 1536 -> 1536 * 625,000 = 960,000,000 < 2^32 (pure 32-bit udiv). */
    ms = (ticks * 625000u + bpm_milli / 2u) / bpm_milli;
    if (ms < 1u) ms = 1u;
    if (ms > 65535u) ms = 65535u;
    return (uint16_t)ms;
}

LANE_COLD int seq_lane_glide_scale(int glide, int factor)
{
    int idx = glide - SEQ_GLIDE_SYNC_BASE;
    int want, best, best_d, i;

    if (factor < 2 || idx < 0 || idx >= 10) return glide;
    want = (int)k_glide_sync_q[idx] * factor;
    best = 9;
    best_d = 9999;
    for (i = 0; i < 10; i++) {
        int d = (int)k_glide_sync_q[i] - want;
        if (d < 0) d = -d;
        if (d < best_d) { best_d = d; best = i; }
    }
    return SEQ_GLIDE_SYNC_BASE + best;
}

int seq_lane_prev_on(const seq_lane_pattern_t *p, int lane, int step)
{
    int s;

    if (!p || lane < 0 || lane >= SEQ_LANE_COUNT) return -1;
    if (step > SEQ_LANE_MAX_STEPS) step = SEQ_LANE_MAX_STEPS;
    for (s = step - 1; s >= 0; s--) {
        const seq_lane_step_t *c = seq_lane_cell_const(p, lane, s);

        if (c && (c->flags & SEQ_LANE_FLAG_ON)) return s;
    }
    return -1;
}
