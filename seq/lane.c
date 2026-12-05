#include "lane.h"

#include <string.h>

#if defined(__arm__)
#define SEQ_LANE_POOL_SDRAM __attribute__((section(".project_bss"), aligned(16)))
#else
#define SEQ_LANE_POOL_SDRAM
#endif

/* The shared page pool: 128 pages x 8 lanes x 16 cells x 16 bytes = 256 KiB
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
    .vibrato = 0,
    .nudge = 0,
    .humanize = 0,              /* retired */
    .chance = 100,
    .action = SEQ_LANE_ACT_PLAY,
    .jump = 0,
    .flags = 0,
    .cents = 0,
};

void seq_lane_set_source(seq_lane_source_fn fn, void *user)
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

void seq_lane_defaults(seq_lane_step_t *s)
{
    if (!s) return;
    *s = k_step_default;
}

void seq_lane_pattern_defaults(seq_lane_pattern_t *p)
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

static void seq_lane_sanitise(seq_lane_step_t *s)
{
    if (!s) return;
    s->flags &= (uint8_t)(SEQ_LANE_FLAG_ON | SEQ_LANE_FLAG_LOCKED |
                          SEQ_LANE_FLAG_SAMPLE | SEQ_LANE_FLAG_LINK |
                          SEQ_LANE_LINK_MASK);
    if (!(s->flags & SEQ_LANE_FLAG_LINK))
        s->flags &= (uint8_t)~SEQ_LANE_LINK_MASK;
    s->cents = (int16_t)clamp_i(s->cents, -SEQ_LANE_CENTS_MAX,
                                SEQ_LANE_CENTS_MAX);
    s->note = (uint8_t)clamp_i(s->note, SEQ_LANE_NOTE_MIN, SEQ_LANE_NOTE_MAX);
    s->velocity = (uint8_t)clamp_i(s->velocity, 1, 127);
    s->length = (uint8_t)clamp_i(s->length, 3, 255);   /* the STEP page range (P3) */
    s->glide = (uint8_t)clamp_i(s->glide, 0,
                                (s->flags & SEQ_LANE_FLAG_SAMPLE) ? 63 : 100);
    s->ratchet = seq_lane_ratchet_pack(seq_lane_ratchet_count(s),
                                       seq_lane_ratchet_rate(s));
    s->rslope = (int8_t)clamp_i(s->rslope, -100, 100);
    s->rpitch = (int8_t)clamp_i(s->rpitch, -12, 12);
    s->vibrato = (uint8_t)clamp_i(s->vibrato, 0, 100);
    s->nudge = (int8_t)clamp_i(s->nudge, -50, 50);
    s->humanize = (uint8_t)clamp_i(s->humanize, 0, 100);
    s->chance = (uint8_t)clamp_i(s->chance, 0, 100);
    s->action = (uint8_t)clamp_i(s->action, 0, SEQ_LANE_ACT_COUNT - 1);
    s->jump = (uint8_t)clamp_i(s->jump, 0, SEQ_LANE_MAX_STEPS - 1);
}

static uint16_t seq_lane_pool_owner(int index);

void seq_lane_pattern_sanitise(seq_lane_pattern_t *p)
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

void seq_lane_pool_init(void)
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

static int seq_lane_pool_alloc(int pages)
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

static void seq_lane_pool_free(int base, int pages, uint16_t grant)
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

int seq_lane_pool_used(void)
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

int seq_lane_pattern_resize(seq_lane_pattern_t *p, int steps)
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

void seq_lane_pattern_release(seq_lane_pattern_t *p)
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

const char *seq_lane_ratch_rate_name(int rate)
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

const char *seq_lane_playhead_name(int mode)
{
    static const char *const names[SEQ_PH_COUNT] = {
        "FWD", "REV", "PING", "PING+", "ODD/EVN", "IN-OUT", "OUT-IN",
        "2F-1B", "DRUNK", "SHUF", "RAND"
    };

    if ((unsigned)mode >= (unsigned)SEQ_PH_COUNT) mode = SEQ_PH_FWD;
    return names[mode];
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
