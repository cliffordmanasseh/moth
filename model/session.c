/* Session data model: the sparse clip page pool, patterns, the timeline,
 * CAPTURE and the read-only view.  See model/session.h for the contract.
 *
 * Plain C11, no libplay, no malloc, no I/O.  The pool allocates contiguous
 * first-fit runs from the bank's static page array; allocation order is the
 * only thing that decides addresses, so a save/load round trip and a replay
 * from the same commands are bit-identical.
 */

#include "model/session.h"
#include "rt/tempo.h"

#include <string.h>

#include "model/boundary.h"

#if defined(__arm__)
#define SES_SDRAM __attribute__((section(".session_bss"), aligned(16)))
#else
#define SES_SDRAM
#endif

/* One session engine, SONG A and SONG B resident in SDRAM.  Boot clears the
 * descriptor metadata (not the pages) in ses_init(). */
ses_t g_ses SES_SDRAM;

_Static_assert(sizeof(ses_clip_t) == 16, "clip descriptor stays 16 bytes");
_Static_assert(sizeof(ses_slot_t) == 4, "timeline slot stays 4 bytes");
_Static_assert(sizeof(ses_pattern_t) == 36, "pattern stays 36 bytes");
_Static_assert(sizeof(ses_patch_t) == 100, "patch snapshot stays 100 bytes");
_Static_assert(sizeof(ses_auto_t) == 276, "automation slot stays 276 bytes");
/* Two banks of 2.79 MiB fit the 6 MiB .session_bss window (app.ld). */
_Static_assert(sizeof(ses_t) <= 6u * 1024u * 1024u,
               "session engine exceeds the 6 MiB SDRAM window");

#define SES_MAGIC 0x53455331u       /* 'SES1' */

static int clamp_i(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* ---- pool --------------------------------------------------------------- */

static int page_used(const ses_bank_t *b, int index)
{
    return (b->page_used[index >> 3] >> (index & 7)) & 1;
}

static void page_mark(ses_bank_t *b, int index, int used)
{
    if (used) b->page_used[index >> 3] |= (uint8_t)(1u << (index & 7));
    else b->page_used[index >> 3] &= (uint8_t)~(1u << (index & 7));
}

/* First contiguous free run of `pages`; -1 when the pool cannot serve it. */
static int pool_alloc(ses_bank_t *b, int pages)
{
    int i, run = 0, start = -1;

    if (pages < 1 || pages > SES_POOL_PAGES) return -1;
    for (i = 0; i < SES_POOL_PAGES; i++) {
        if (page_used(b, i)) {
            run = 0;
            continue;
        }
        if (run == 0) start = i;
        run++;
        if (run == pages) {
            int j;

            for (j = start; j < start + pages; j++) page_mark(b, j, 1);
            b->pool_used = (uint16_t)(b->pool_used + (uint16_t)pages);
            return start;
        }
    }
    return -1;
}

static void pool_free(ses_bank_t *b, int first, int pages)
{
    int i;

    if (first < 0 || pages < 1) return;
    if (first + pages > SES_POOL_PAGES) return;
    for (i = first; i < first + pages; i++) {
        if (!page_used(b, i)) continue;
        page_mark(b, i, 0);
        if (b->pool_used > 0u) b->pool_used--;
    }
}

static int clip_pages_for(int steps)
{
    return (steps + SES_STEPS_PER_PAGE - 1) / SES_STEPS_PER_PAGE;
}

/* Every page handed out starts as the default cell grid: pages are never
 * read before an allocation, so the pool itself needs no boot clearing. */
static void default_pages(ses_bank_t *b, int first, int pages)
{
    int i, lane, step;

    for (i = 0; i < pages; i++) {
        seq_lane_page_t *pg;

        if (first + i < 0 || first + i >= SES_POOL_PAGES) continue;
        pg = &b->page[first + i];
        for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
            for (step = 0; step < SES_STEPS_PER_PAGE; step++)
                seq_lane_defaults(&pg->cell[lane][step]);
    }
}

/* ---- bank --------------------------------------------------------------- */

void ses_bank_clear(ses_bank_t *b)
{
    int i;

    if (!b) return;
    memset(b, 0, offsetof(ses_bank_t, page));
    b->live_dirty = 0u;
    b->valid = 0u;
    b->defaults = 0u;
    b->pool_used = 0u;
    b->bpm = 120.0f;
    for (i = 0; i < SES_TRACKS; i++) b->live[i] = SES_NONE;
    for (i = 0; i < SES_CLIPS; i++) {
        b->clip[i].first_page = 0xFFFFu;
        b->clip[i].patch = SES_NONE;
        b->clip[i].autom = SES_NONE;
        b->clip[i].end_mode = SES_CLIP_LOOP;
        b->clip[i].used = 0u;
    }
    for (i = 0; i < SES_AUTO_SLOTS; i++) b->auto_slot[i].used = 0u;
    for (i = 0; i < SES_PATTERNS; i++) ses_pattern_clear(&b->pat[i]);
    for (i = 0; i < SES_SLOTS; i++) ses_slot_clear(&b->slot[i]);
    for (i = 0; i < SES_PATCH_SLOTS; i++) b->patch[i].used = 0u;
}

void ses_bank_defaults(ses_bank_t *b, const char *name, float bpm)
{
    int i;

    ses_bank_clear(b);
    if (name) {
        size_t n = strlen(name);

        if (n > SES_NAME_LEN - 1u) n = SES_NAME_LEN - 1u;
        memcpy(b->name, name, n);
        b->name[n] = '\0';
    }
    b->bpm = moth_tempo_valid(bpm) ? bpm : 120.0f;
    b->valid = 1u;
    /* P001 exists from the start as the live combination: all tracks empty,
     * LONGEST.  Capture fills further slots. */
    b->pat[0].used = 1u;
    b->pat[0].len_mode = SES_LEN_LONGEST;
    b->pat[0].anchor_trk = 0u;
    for (i = 0; i < SES_TRACKS; i++) b->pat[0].clip[i] = SES_NONE;
    b->rev++;
}

/* ---- clips -------------------------------------------------------------- */

int ses_clip_index(int track, int column)
{
    if (track < 0 || track >= SES_TRACKS) return SES_NONE;
    if (column < 0 || column >= SES_CLIPS_PER_TRACK) return SES_NONE;
    return track * SES_CLIPS_PER_TRACK + column;
}

int ses_clip_column(int clip)
{
    if (clip < 0 || clip >= SES_CLIPS) return SES_NONE;
    return clip % SES_CLIPS_PER_TRACK;
}

int ses_clip_resize(ses_bank_t *b, int clip, int steps, int zoom)
{
    ses_clip_t *c;
    int need, have;

    if (!b || clip < 0 || clip >= SES_CLIPS) return SES_ERR_ARG;
    if (steps < 1 || steps > SES_MAX_STEPS) return SES_ERR_ARG;
    if (zoom < 0 || zoom >= SEQ_LANE_ZOOM_COUNT) return SES_ERR_ARG;
    c = &b->clip[clip];
    need = clip_pages_for(steps);
    if (!c->used || c->first_page == 0xFFFFu) {
        int first = pool_alloc(b, need);

        if (first < 0) return SES_POOL_FULL;
        default_pages(b, first, need);
        c->first_page = (uint16_t)first;
        c->pages = (uint16_t)need;
        c->steps = (uint16_t)steps;
        c->zoom = (uint8_t)zoom;
        c->playhead = SEQ_PH_FWD;
        c->seed = 1u;
        c->patch = SES_NONE;
        c->autom = SES_NONE;
        c->end_mode = SES_CLIP_LOOP;
        c->used = 1u;
        b->rev++;
        return SES_OK;
    }
    have = (int)c->pages;
    if (need <= have) {
        /* Shrinking (or the same page count): release the tail pages. */
        if (need < have) {
            pool_free(b, c->first_page + need, have - need);
            c->pages = (uint16_t)need;
        }
        c->steps = (uint16_t)steps;
        c->zoom = (uint8_t)zoom;
        b->rev++;
        return SES_OK;
    }
    /* Try to extend in place: the pages just above the run must be free. */
    {
        int i, ok = 1;

        if (c->first_page + need > SES_POOL_PAGES) ok = 0;
        for (i = have; ok && i < need; i++)
            if (page_used(b, c->first_page + i)) ok = 0;
        if (ok) {
            for (i = have; i < need; i++) page_mark(b, c->first_page + i, 1);
            default_pages(b, c->first_page + have, need - have);
            b->pool_used = (uint16_t)(b->pool_used + (uint16_t)(need - have));
            c->pages = (uint16_t)need;
            c->steps = (uint16_t)steps;
            c->zoom = (uint8_t)zoom;
            b->rev++;
            return SES_OK;
        }
    }
    /* Move to a bigger run and copy page by page. */
    {
        int first = pool_alloc(b, need);
        int i;

        if (first < 0) return SES_POOL_FULL;
        default_pages(b, first, need);
        for (i = 0; i < have; i++)
            b->page[first + i] = b->page[c->first_page + i];
        pool_free(b, c->first_page, have);
        c->first_page = (uint16_t)first;
        c->pages = (uint16_t)need;
        c->steps = (uint16_t)steps;
        c->zoom = (uint8_t)zoom;
        b->rev++;
    }
    return SES_OK;
}

void ses_clip_free(ses_bank_t *b, int clip)
{
    ses_clip_t *c;

    if (!b || clip < 0 || clip >= SES_CLIPS) return;
    c = &b->clip[clip];
    if (c->used && c->first_page != 0xFFFFu)
        pool_free(b, c->first_page, (int)c->pages);
    if (c->autom >= 0 && c->autom < SES_AUTO_SLOTS)
        b->auto_slot[c->autom].used = 0u;
    memset(c, 0, sizeof *c);
    c->first_page = 0xFFFFu;
    c->patch = SES_NONE;
    c->autom = SES_NONE;
    c->end_mode = SES_CLIP_LOOP;
    b->rev++;
}

seq_lane_step_t *ses_clip_cell(ses_bank_t *b, int clip, int lane, int step)
{
    const ses_clip_t *c;
    int page;

    if (!b || clip < 0 || clip >= SES_CLIPS) return NULL;
    if (lane < 0 || lane >= SEQ_LANE_COUNT) return NULL;
    if (step < 0 || step >= SES_MAX_STEPS) return NULL;
    c = &b->clip[clip];
    if (!c->used || c->first_page == 0xFFFFu) return NULL;
    page = step / SES_STEPS_PER_PAGE;
    if (page >= (int)c->pages) return NULL;
    if ((int)c->first_page + page >= SES_POOL_PAGES) return NULL;
    return &b->page[c->first_page + page].cell[lane][step % SES_STEPS_PER_PAGE];
}

const seq_lane_step_t *ses_clip_cell_const(const ses_bank_t *b, int clip,
                                           int lane, int step)
{
    return ses_clip_cell((ses_bank_t *)b, clip, lane, step);
}

uint32_t ses_clip_ticks_c(const ses_clip_t *c)
{
    if (!c || !c->used || c->first_page == 0xFFFFu) return 0u;
    return (uint32_t)c->steps * seq_lane_zoom_ticks(c->zoom);
}

uint32_t ses_clip_ticks(const ses_bank_t *b, int clip)
{
    if (!b || clip < 0 || clip >= SES_CLIPS) return 0u;
    return ses_clip_ticks_c(&b->clip[clip]);
}

/* ---- per-clip automation ------------------------------------------------ */

ses_auto_t *ses_clip_auto(ses_bank_t *b, int clip)
{
    ses_clip_t *c;
    int i;

    if (!b || clip < 0 || clip >= SES_CLIPS) return NULL;
    c = &b->clip[clip];
    if (!c->used) return NULL;
    if (c->autom >= 0 && c->autom < SES_AUTO_SLOTS) {
        if (b->auto_slot[c->autom].used) return &b->auto_slot[c->autom];
        c->autom = SES_NONE;
    }
    for (i = 0; i < SES_AUTO_SLOTS; i++) {
        if (b->auto_slot[i].used) continue;
        memset(&b->auto_slot[i], 0, sizeof b->auto_slot[i]);
        b->auto_slot[i].used = 1u;
        c->autom = (int16_t)i;
        return &b->auto_slot[i];
    }
    return NULL;
}

const ses_auto_t *ses_clip_auto_const(const ses_bank_t *b, int clip)
{
    int i;

    if (!b || clip < 0 || clip >= SES_CLIPS) return NULL;
    i = b->clip[clip].autom;
    if (i < 0 || i >= SES_AUTO_SLOTS) return NULL;
    if (!b->auto_slot[i].used) return NULL;
    return &b->auto_slot[i];
}

/* ---- patch snapshots ---------------------------------------------------- */

int ses_patch_same(const ses_patch_t *a, const ses_patch_t *b)
{
    int i;

    if (!a || !b) return a == b;
    if (a->used != b->used) return 0;
    if (!a->used) return 1;
    if (a->engine != b->engine || a->ins != b->ins || a->count != b->count)
        return 0;
    for (i = 0; i < SES_PATCH_PARAMS; i++)
        if (a->v[i] != b->v[i]) return 0;
    return 1;
}

int ses_clip_set_patch(ses_bank_t *b, int clip, const ses_patch_t *snap)
{
    ses_clip_t *c;
    int i;

    if (!b || clip < 0 || clip >= SES_CLIPS) return SES_ERR_ARG;
    c = &b->clip[clip];
    if (!snap) {
        c->patch = SES_NONE;
        return SES_OK;
    }
    /* Reuse a snapshot with identical content so a round trip does not grow
     * the table. */
    for (i = 0; i < SES_PATCH_SLOTS; i++) {
        if (!b->patch[i].used) continue;
        if (ses_patch_same(&b->patch[i], snap)) {
            c->patch = (int16_t)i;
            return SES_OK;
        }
    }
    for (i = 0; i < SES_PATCH_SLOTS; i++) {
        if (b->patch[i].used) continue;
        b->patch[i] = *snap;
        b->patch[i].used = 1u;
        if (b->patch[i].count > SES_PATCH_PARAMS)
            b->patch[i].count = SES_PATCH_PARAMS;
        c->patch = (int16_t)i;
        return SES_OK;
    }
    return SES_ERR_FULL;
}

const ses_patch_t *ses_clip_patch(const ses_bank_t *b, int clip)
{
    int i;

    if (!b || clip < 0 || clip >= SES_CLIPS) return NULL;
    i = b->clip[clip].patch;
    if (i < 0 || i >= SES_PATCH_SLOTS) return NULL;
    if (!b->patch[i].used) return NULL;
    return &b->patch[i];
}

/* ---- patterns ----------------------------------------------------------- */

void ses_pattern_clear(ses_pattern_t *p)
{
    int t;

    if (!p) return;
    memset(p, 0, sizeof *p);
    p->len_mode = SES_LEN_LONGEST;
    p->anchor_trk = 0u;
    p->used = 0u;
    for (t = 0; t < SES_TRACKS; t++) p->clip[t] = SES_NONE;
}

void ses_pattern_copy(ses_pattern_t *dst, const ses_pattern_t *src)
{
    int t;

    if (!dst || !src) return;
    for (t = 0; t < SES_TRACKS; t++) dst->clip[t] = src->clip[t];
    dst->len_mode = src->len_mode;
    dst->anchor_trk = src->anchor_trk;
    dst->used = src->used;
}

uint32_t ses_pattern_ticks(const ses_bank_t *b, const ses_pattern_t *p)
{
    uint32_t best = 0u;
    int t;

    if (!b || !p) return SES_BAR_TICKS;
    if (p->len_mode == SES_LEN_ANCHOR) {
        int t2 = clamp_i(p->anchor_trk, 0, SES_TRACKS - 1);

        best = ses_clip_ticks(b, ses_clip_index(t2, p->clip[t2]));
    } else {
        for (t = 0; t < SES_TRACKS; t++) {
            uint32_t len = ses_clip_ticks(b, ses_clip_index(t, p->clip[t]));

            if (len > best) best = len;
        }
    }
    /* An empty pattern (or an anchor track without a clip) plays one bar:
     * a zero-length pattern boundary would spin. */
    return best ? best : SES_BAR_TICKS;
}

int ses_pattern_next_empty(const ses_bank_t *b)
{
    int i;

    if (!b) return SES_NONE;
    for (i = 0; i < SES_PATTERNS; i++)
        if (!b->pat[i].used) return i;
    return SES_NONE;
}

int ses_capture(ses_bank_t *b, int dst)
{
    ses_pattern_t *p;
    int i;

    if (!b) return SES_ERR_ARG;
    if (dst == SES_NONE) dst = ses_pattern_next_empty(b);
    if (dst < 0 || dst >= SES_PATTERNS) return SES_ERR_FULL;
    if (b->pat[dst].used) return SES_ERR_STATE;
    p = &b->pat[dst];
    ses_pattern_clear(p);
    for (i = 0; i < SES_TRACKS; i++) p->clip[i] = b->live[i];
    /* The captured slot inherits the live length rule from the pattern that
     * is playing; the transport copies it in on capture. */
    p->used = 1u;
    b->live_dirty = 0u;
    b->rev++;
    return dst;
}

/* ---- timeline ----------------------------------------------------------- */

void ses_slot_clear(ses_slot_t *s)
{
    if (!s) return;
    s->pat = SES_NONE;
    s->reps = 1u;
    s->pad = 0u;
}

int ses_slot_stamp(ses_bank_t *b, int slot, int pat, int reps)
{
    if (!b || slot < 0 || slot >= SES_SLOTS) return SES_ERR_ARG;
    if (pat < 0 || pat >= SES_PATTERNS) return SES_ERR_ARG;
    b->slot[slot].pat = (int16_t)pat;
    b->slot[slot].reps = (uint8_t)(reps == (int)SES_REPS_INF
                                   ? (int)SES_REPS_INF
                                   : clamp_i(reps, 1, (int)SES_REPS_MAX));
    b->slot[slot].pad = 0u;
    b->rev++;
    return SES_OK;
}

/* ---- engine ------------------------------------------------------------- */

ses_bank_t *ses_active(ses_t *s)
{
    return &s->bank[s->active_deck & 1u];
}

ses_bank_t *ses_standby(ses_t *s)
{
    return &s->bank[(s->active_deck ^ 1u) & 1u];
}

const ses_bank_t *ses_active_const(const ses_t *s)
{
    return &s->bank[s->active_deck & 1u];
}

int ses_ready(const ses_t *s)
{
    return s != NULL && s->magic == SES_MAGIC &&
           s->bank[0].valid != 0u && s->bank[1].valid != 0u;
}

void ses_init(ses_t *s)
{
    int i;

    if (!s) return;
    /* Only the descriptors are cleared here (about 82 KB).  The 2.8 MiB page
     * pool of each song stays untouched until a clip allocates a page, and
     * ses_clip_resize() defaults every page it hands out, so boot never pays
     * for zeroing 5.6 MiB of NOLOAD SDRAM. */
    memset(&s->tr, 0, sizeof s->tr);
    memset(&s->view, 0, sizeof s->view);
    memset(&s->live, 0, sizeof s->live);
    s->magic = SES_MAGIC;
    s->last_pub_rev = 0xFFFFFFFFu;
    ses_bank_defaults(&s->bank[0], "SONG A", 120.0f);
    ses_bank_defaults(&s->bank[1], "SONG B", 120.0f);
    s->active_deck = 0u;
    atomic_store_explicit(&s->standby_ready, 1u, memory_order_release);
    s->bpm = 120.0f;
    s->bg_state = 0u;
    s->bg_deck = 1u;

    /* Transport defaults: BAR swap quant, PAT END pattern quant, RING tails,
     * LOCK tempo, SONG play mode, loop over the whole timeline. */
    s->tr.running = 0u;
    s->tr.started = 0u;
    s->tr.pat_idx = SES_NONE;
    s->tr.queued_pat = SES_NONE;
    s->tr.pat_len = SES_BAR_TICKS;
    s->tr.loop_start = 0u;
    s->tr.loop_end = (uint16_t)(SES_SLOTS - 1u);
    s->tr.play_mode = SES_PLAY_SONG;
    s->tr.swap_quant = SES_QUANT_BAR;
    s->tr.pat_quant = SES_PATQUANT_END;
    s->tr.tail_mode = SES_TAIL_RING;
    s->tr.tempo_sync = SES_SYNC_LOCK;
    s->tr.arm = SES_ARM_IDLE;
    s->tr.cue_slot = 0u;
    s->tr.slot_pos = 0u;
    s->tr.slot_rep_done = 0u;
    s->tr.bpm_from = 120.0f;
    s->tr.bpm_to = 120.0f;
    for (i = 0; i < SES_TRACKS; i++) {
        s->tr.playing[i] = SES_NONE;
        s->tr.queued[i] = SES_NONE;
        s->tr.queued_quant[i] = SES_QUANT_BAR;
        s->tr.resting[i] = 0u;
        s->tr.clip_start[i] = 0u;
    }
    ses_hooks_reset(s);
    ses_view_publish(s);
}

/* ---- view --------------------------------------------------------------- */

static int32_t view_load(const ses_t *s)
{
    return (int32_t)atomic_load_explicit(&s->view_seq, memory_order_acquire);
}

void ses_view_publish(ses_t *s)
{
    ses_view_t v;
    const ses_bank_t *b;
    const ses_transport_t *tr;
    int t;

    if (!s) return;
    b = ses_active_const(s);
    tr = &s->tr;
    memset(&v, 0, sizeof v);
    v.active_deck = s->active_deck & 1u;
    v.arm = tr->arm;
    v.armed_deck = (uint8_t)((s->active_deck ^ 1u) & 1u);
    v.standby_ready = atomic_load_explicit(&s->standby_ready,
                                           memory_order_acquire);
    v.focused_track = (int8_t)s->view.focused_track;
    for (t = 0; t < SES_TRACKS; t++) {
        v.clip[t] = tr->playing[t];
        v.queued[t] = tr->queued[t];
        if (tr->queued[t] != SES_NONE || tr->stop_queued[t])
            v.track_state[t] = SES_TRK_QUEUED;
        else if (tr->playing[t] == SES_NONE) v.track_state[t] = SES_TRK_EMPTY;
        else if (tr->resting[t]) v.track_state[t] = SES_TRK_STOPPED;
        else v.track_state[t] = SES_TRK_PLAYING;
    }
    v.len_mode = SES_LEN_LONGEST;
    v.anchor_trk = 0u;
    if (tr->pat_idx >= 0 && tr->pat_idx < SES_PATTERNS) {
        v.len_mode = b->pat[tr->pat_idx].len_mode;
        v.anchor_trk = b->pat[tr->pat_idx].anchor_trk;
    }
    v.pat_ticks = tr->pat_len;
    v.live_pat = tr->pat_idx;
    v.live_dirty = b->live_dirty;
    v.playing_slot = tr->running ? (uint16_t)(tr->slot_pos + 1u) : 0u;
    v.slot_rep_done = tr->slot_rep_done;
    v.slot_reps = (tr->slot_pos < SES_SLOTS)
                  ? b->slot[tr->slot_pos].reps : 1u;
    v.loop_start = (uint16_t)(tr->loop_start + 1u);
    v.loop_end = (uint16_t)(tr->loop_end + 1u);
    v.play_mode = tr->play_mode;
    v.swap_quant = tr->swap_quant;
    v.pat_quant = tr->pat_quant;
    v.tail_mode = tr->tail_mode;
    v.tempo_sync = tr->tempo_sync;
    v.running = tr->running;
    v.pool_used = b->pool_used;
    v.pool_cap = SES_POOL_PAGES;
    v.pool_full = (uint8_t)(b->pool_used >= SES_POOL_PAGES);
    v.xfade_active = (uint8_t)(tr->xfade_frames > 0u);
    v.bpm = s->bpm;
    v.tick = tr->tick;

    if (atomic_load_explicit(&s->view_seq, memory_order_relaxed) != 0u &&
        s->last_pub_rev == b->rev) {
        v.tick = s->view.tick;
        if (memcmp(&v, &s->view, sizeof v) == 0) {
            s->view.tick = tr->tick;
            return;
        }
        v.tick = tr->tick;
    }

    s->last_pub_rev = b->rev;
    atomic_store_explicit(&s->view_seq, view_load(s) | 1u,
                          memory_order_release);
    s->view = v;
    atomic_store_explicit(&s->view_seq, (view_load(s) + 1u) & ~1u,
                          memory_order_release);
}

int ses_view_snapshot(const ses_t *s, ses_view_t *out)
{
    int32_t a, b;
    int tries;

    if (!s || !out) return -1;
    for (tries = 0; tries < 8; tries++) {
        a = view_load(s);
        if (a & 1) continue;
        *out = s->view;
        b = view_load(s);
        if (a == b) return 0;
    }
    return -1;
}

/* ---- background load ---------------------------------------------------- */

/* session_file.c owns the chunk parser; this is the bounded-step wrapper. */
int ses_file_bank_begin(ses_bank_t *b, int deck);
int ses_file_stream_step(ses_t *s, size_t max_bytes, int *done);

int ses_bg_begin(ses_t *s, const void *buf, size_t len)
{
    ses_bank_t *sb;

    if (!s || !buf || len == 0u) return SES_ERR_ARG;
    sb = ses_standby(s);
    s->bg_deck = (uint8_t)((s->active_deck ^ 1u) & 1u);
    s->bg_buf = (const uint8_t *)buf;
    s->bg_len = len;
    s->bg_pos = 0u;
    s->bg_state = 1u;
    atomic_store_explicit(&s->standby_ready, 0u, memory_order_release);
    return ses_file_bank_begin(sb, s->bg_deck);
}

int ses_bg_step(ses_t *s, size_t max_bytes)
{
    int done = 0;
    int rc;

    if (!s || s->bg_state == 0u) return -1;
    rc = ses_file_stream_step(s, max_bytes, &done);
    if (rc < 0) {
        s->bg_state = 0u;
        return -1;
    }
    if (done) {
        s->bg_state = 0u;
        s->bank[s->bg_deck].valid = 1u;
        s->bank[s->bg_deck].rev++;
        atomic_store_explicit(&s->standby_ready, 1u, memory_order_release);
        return 0;
    }
    return 1;
}

int ses_bg_done(ses_t *s)
{
    return s && s->bg_state == 0u;
}

