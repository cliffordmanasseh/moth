/* Quantized boundary engine.  See model/boundary.h for the contract.
 *
 * The master clock is the 96 PPQN sequencer tick.  ses_transport_tick()
 * walks bar boundaries (every 384 ticks) and pattern boundaries (the
 * resolved pattern length), in that order when they coincide, and applies
 * the queues in the spec's strict priority order.  Deterministic: no
 * randomness, no allocation, no I/O; the same command stream and the same
 * tick stream give the same state.
 */

#include "model/boundary.h"

#include <stdatomic.h>
#include <string.h>

#include "model/session.h"
#include "model/project.h"

typedef struct {
    const ses_hooks_t *hooks;
    void *user;
} ses_hook_slot_t;

/* The hook table is engine state, not per-test state: keep it beside the
 * session engine so a ses_t never carries function pointers into a save. */
static ses_hook_slot_t s_hooks;

/* One-level session undo for CLEAR (CLIPS/PATTERNS/SONG).  The command
 * layer captures the focused item before deleting it; the app's FILL undo
 * calls ses_undo_apply().  SDRAM: a clip can be up to 16 pages (32 KiB). */
#if defined(__arm__)
#define SES_UNDO_SDRAM __attribute__((section(".sdram_bss"), aligned(16)))
#else
#define SES_UNDO_SDRAM
#endif

enum { SES_UNDO_NONE = 0, SES_UNDO_CLIP, SES_UNDO_PATTERN, SES_UNDO_SLOT };

typedef struct {
    uint8_t valid;
    uint8_t kind;
    uint8_t phase;          /* 0 = can undo (deleted), 1 = can redo */
    uint8_t has_patch;
    uint8_t has_auto;
    int16_t track;
    int16_t index;
    ses_clip_t clip;
    ses_patch_t patch;
    ses_auto_t autom;
    uint16_t pages;
    seq_lane_page_t page[SES_MAX_PAGES];
    ses_pattern_t pat;
    ses_slot_t slot;
} ses_undo_rec_t;

static ses_undo_rec_t s_undo SES_UNDO_SDRAM;
static uint8_t s_undo_silent;
static uint8_t s_undo_armed;

/* Mutual exclusion between main loop (ses_undo_apply/arm/clear) and PendSV
 * (undo_capture_* inside CMD_SES_*).  On MK66, BASEPRI_MAX=0xF0 masks only
 * PendSV while leaving audio DMA (0x60) unmasked; nesting-safe. */
#if defined(__arm__) && !defined(SIM_BUILD)
static inline uint32_t ses_undo_lock(void)
{
    uint32_t prev;

    __asm volatile("mrs %0, basepri" : "=r"(prev) :: "memory");
    __asm volatile("msr basepri_max, %0" :: "r"(0xF0u) : "memory");
    __asm volatile("dsb 0xf" ::: "memory");
    return prev;
}

static inline void ses_undo_unlock(uint32_t prev)
{
    __asm volatile("msr basepri, %0" :: "r"(prev) : "memory");
    __asm volatile("dsb 0xf" ::: "memory");
}
#else
static atomic_flag s_ses_undo_flag = ATOMIC_FLAG_INIT;

static inline uint32_t ses_undo_lock(void)
{
    while (atomic_flag_test_and_set_explicit(&s_ses_undo_flag,
                                             memory_order_acquire)) {
    }
    return 0u;
}

static inline void ses_undo_unlock(uint32_t prev)
{
    (void)prev;
    atomic_flag_clear_explicit(&s_ses_undo_flag, memory_order_release);
}
#endif

static ses_bank_t *live_bank(ses_t *s);

static void sync_and_publish(ses_t *s)
{
    if (s->live.attached) ses_live_sync(s);
    ses_view_publish(s);
}

static void undo_capture_clip(ses_bank_t *b, int track, int column)
{
    int clip = ses_clip_index(track, column);
    ses_clip_t src;
    uint32_t lk;

    if (s_undo_silent) return;
    lk = ses_undo_lock();
    if (!s_undo_armed || clip < 0 || clip >= SES_CLIPS || !b->clip[clip].used) {
        ses_undo_unlock(lk);
        return;
    }
    memset(&s_undo, 0, sizeof s_undo);
    src = b->clip[clip];
    s_undo.valid = 1u;
    s_undo.kind = SES_UNDO_CLIP;
    s_undo.phase = 0u;
    s_undo.track = (int16_t)track;
    s_undo.index = (int16_t)column;
    s_undo.clip = src;
    s_undo.pages = src.pages;
    for (int p = 0; p < (int)src.pages && p < SES_MAX_PAGES; p++) {
        if (src.first_page + p < SES_POOL_PAGES)
            s_undo.page[p] = b->page[src.first_page + p];
    }
    if (src.patch >= 0 && src.patch < SES_PATCH_SLOTS &&
        b->patch[src.patch].used) {
        s_undo.patch = b->patch[src.patch];
        s_undo.has_patch = 1u;
    }
    if (src.autom >= 0 && src.autom < SES_AUTO_SLOTS &&
        b->auto_slot[src.autom].used) {
        s_undo.autom = b->auto_slot[src.autom];
        s_undo.has_auto = 1u;
    }
    s_undo_armed = 0u;
    ses_undo_unlock(lk);
}

static void undo_capture_pattern(ses_bank_t *b, int pat)
{
    uint32_t lk;

    if (s_undo_silent) return;
    lk = ses_undo_lock();
    if (!s_undo_armed || pat < 0 || pat >= SES_PATTERNS || !b->pat[pat].used) {
        ses_undo_unlock(lk);
        return;
    }
    memset(&s_undo, 0, sizeof s_undo);
    s_undo.valid = 1u;
    s_undo.kind = SES_UNDO_PATTERN;
    s_undo.phase = 0u;
    s_undo.index = (int16_t)pat;
    s_undo.pat = b->pat[pat];
    s_undo_armed = 0u;
    ses_undo_unlock(lk);
}

static void undo_capture_slot(ses_bank_t *b, int slot)
{
    uint32_t lk;

    if (s_undo_silent) return;
    lk = ses_undo_lock();
    if (!s_undo_armed || slot < 0 || slot >= SES_SLOTS ||
        b->slot[slot].pat < 0) {
        ses_undo_unlock(lk);
        return;
    }
    memset(&s_undo, 0, sizeof s_undo);
    s_undo.valid = 1u;
    s_undo.kind = SES_UNDO_SLOT;
    s_undo.phase = 0u;
    s_undo.index = (int16_t)slot;
    s_undo.slot = b->slot[slot];
    s_undo_armed = 0u;
    ses_undo_unlock(lk);
}

void ses_undo_clear(void)
{
    uint32_t lk = ses_undo_lock();

    memset(&s_undo, 0, sizeof s_undo);
    s_undo_armed = 0u;
    ses_undo_unlock(lk);
}

void ses_undo_arm(void)
{
    uint32_t lk = ses_undo_lock();

    s_undo_armed = 1u;
    ses_undo_unlock(lk);
}

int ses_undo_can_undo(const ses_t *s)
{
    uint32_t lk = ses_undo_lock();
    int r = s_undo.valid && s_undo.phase == 0u;

    (void)s;
    ses_undo_unlock(lk);
    return r;
}

int ses_undo_can_redo(const ses_t *s)
{
    uint32_t lk = ses_undo_lock();
    int r = s_undo.valid && s_undo.phase == 1u;

    (void)s;
    ses_undo_unlock(lk);
    return r;
}

static int undo_restore_clip(ses_t *s, ses_bank_t *b)
{
    int track = s_undo.track;
    int column = s_undo.index;
    int clip = ses_clip_index(track, column);
    ses_clip_t dst;
    int rc;

    /* Always size the slot to the saved clip: a slot re-used since the
     * CLEAR (PASTE, NEW CLIP) may own fewer pages, and copying the saved
     * pages past its run would write into other clips' pages. */
    rc = ses_clip_resize(b, clip, (int)s_undo.clip.steps,
                         (int)s_undo.clip.zoom);
    if (rc != SES_OK) return rc;
    dst = b->clip[clip];
    dst.seed = s_undo.clip.seed;
    dst.playhead = s_undo.clip.playhead;
    dst.end_mode = s_undo.clip.end_mode;
    dst.patch = SES_NONE;
    dst.autom = SES_NONE;
    for (int p = 0; p < (int)s_undo.pages && p < (int)dst.pages &&
                    p < SES_MAX_PAGES; p++) {
        if (dst.first_page + p < SES_POOL_PAGES)
            b->page[dst.first_page + p] = s_undo.page[p];
    }
    if (s_undo.has_patch) {
        if (ses_clip_set_patch(b, clip, &s_undo.patch) == SES_OK)
            dst.patch = b->clip[clip].patch;
    }
    if (s_undo.has_auto) {
        ses_auto_t *to = ses_clip_auto(b, clip);

        if (to) {
            *to = s_undo.autom;
            to->used = 1u;
            dst.autom = b->clip[clip].autom;
        }
    }
    b->clip[clip] = dst;
    b->rev++;
    sync_and_publish(s);
    return SES_OK;
}

int ses_undo_apply(ses_t *s, int redo)
{
    ses_bank_t *b;
    uint32_t lk;

    if (!s) return SES_ERR_EMPTY;
    lk = ses_undo_lock();
    if (!s_undo.valid) {
        ses_undo_unlock(lk);
        return SES_ERR_EMPTY;
    }
    if (!redo && s_undo.phase != 0u) {
        ses_undo_unlock(lk);
        return SES_ERR_STATE;
    }
    if (redo && s_undo.phase != 1u) {
        ses_undo_unlock(lk);
        return SES_ERR_STATE;
    }
    b = live_bank(s);
    if (!redo) {
        switch (s_undo.kind) {
        case SES_UNDO_CLIP:
            if (undo_restore_clip(s, b) != SES_OK) {
                ses_undo_unlock(lk);
                return SES_ERR_FULL;
            }
            break;
        case SES_UNDO_PATTERN:
            ses_pattern_copy(&b->pat[s_undo.index], &s_undo.pat);
            b->pat[s_undo.index].used = 1u;
            b->rev++;
            ses_view_publish(s);
            break;
        case SES_UNDO_SLOT:
            b->slot[s_undo.index] = s_undo.slot;
            b->rev++;
            ses_view_publish(s);
            break;
        default:
            ses_undo_unlock(lk);
            return SES_ERR_ARG;
        }
        s_undo.phase = 1u;
        ses_undo_unlock(lk);
        return SES_OK;
    }
    /* Redo repeats the original delete without capturing it again. */
    s_undo_silent = 1u;
    switch (s_undo.kind) {
    case SES_UNDO_CLIP:
        (void)ses_cmd_clip_delete(s, s_undo.track, s_undo.index);
        break;
    case SES_UNDO_PATTERN:
        (void)ses_cmd_pattern_delete(s, s_undo.index);
        break;
    case SES_UNDO_SLOT:
        (void)ses_cmd_slot_stamp(s, s_undo.index, SES_NONE, 1);
        break;
    default:
        s_undo_silent = 0u;
        ses_undo_unlock(lk);
        return SES_ERR_ARG;
    }
    s_undo_silent = 0u;
    s_undo.phase = 0u;
    ses_undo_unlock(lk);
    return SES_OK;
}

static ses_bank_t *live_bank(ses_t *s)
{
    return ses_active(s);
}

static const ses_bank_t *live_bank_const(const ses_t *s)
{
    return ses_active_const(s);
}

static void emit(ses_t *s, uint32_t ev)
{
    s->tr.events |= ev;
}

uint32_t ses_take_events(ses_t *s)
{
    uint32_t ev;

    if (!s) return 0u;
    ev = s->tr.events;
    s->tr.events = 0u;
    return ev;
}

float ses_bpm(const ses_t *s)
{
    return s ? s->bpm : 0.0f;
}

int ses_track_state(const ses_t *s, int track)
{
    if (!s || track < 0 || track >= SES_TRACKS) return SES_TRK_EMPTY;
    if (s->tr.queued[track] != SES_NONE || s->tr.stop_queued[track])
        return SES_TRK_QUEUED;
    if (s->tr.playing[track] == SES_NONE) return SES_TRK_EMPTY;
    if (s->tr.resting[track]) return SES_TRK_STOPPED;
    return SES_TRK_PLAYING;
}

int ses_playing_pattern(const ses_t *s)
{
    return s ? s->tr.pat_idx : SES_NONE;
}

void ses_set_hooks(ses_t *s, const ses_hooks_t *hooks, void *user)
{
    (void)s;
    s_hooks.hooks = hooks;
    s_hooks.user = user;
}

void ses_get_hooks(const ses_t *s, const ses_hooks_t **hooks, void **user)
{
    (void)s;
    if (hooks) *hooks = s_hooks.hooks;
    if (user) *user = s_hooks.user;
}

void ses_hooks_reset(ses_t *s)
{
    (void)s;
    s_hooks.hooks = NULL;
    s_hooks.user = NULL;
}

/* ---- patch crossfade ---------------------------------------------------- */

static int patch_changed(const ses_bank_t *b, int old_clip, int new_clip)
{
    const ses_patch_t *a = ses_clip_patch(b, old_clip);
    const ses_patch_t *c = ses_clip_patch(b, new_clip);

    if (!a && !c) return 0;
    if (!a || !c) return 1;
    return !ses_patch_same(a, c);
}

static void request_xfade(ses_t *s, uint16_t mask)
{
    if (!mask || !s->tr.running) return;
    s->tr.xfade_mask |= mask;
    s->tr.xfade_frames = SES_XFADE_FRAMES;
    emit(s, SES_EV_PATCH_XFADE);
    if (s_hooks.hooks && s_hooks.hooks->patch_xfade)
        s_hooks.hooks->patch_xfade(s_hooks.user, SES_XFADE_FRAMES, mask);
}

/* ---- activation --------------------------------------------------------- */

static void bind_track(ses_t *s, int track, int clip)
{
    (void)s;
    if (s_hooks.hooks && s_hooks.hooks->bind)
        s_hooks.hooks->bind(s_hooks.user, track, clip);
}

/* Make `pat` the live pattern at tick `at`.  The clip combination, the
 * length rule and the per-track clip timelines all start there. */
static void activate_pattern(ses_t *s, int pat, uint32_t at)
{
    ses_bank_t *b = live_bank(s);
    ses_pattern_t *p;
    uint16_t xfade = 0u;
    int t;

    if (pat < 0 || pat >= SES_PATTERNS) return;
    p = &b->pat[pat];
    for (t = 0; t < SES_TRACKS; t++) {
        int nw = p->clip[t];
        int old = s->tr.playing[t];

        if (nw < 0 || nw >= SES_CLIPS_PER_TRACK ||
            !b->clip[ses_clip_index(t, nw)].used) {
            nw = SES_NONE;
        } else {
            nw = ses_clip_index(t, nw);
        }
        if (patch_changed(b, old, nw)) xfade |= (uint16_t)(1u << t);
        s->tr.playing[t] = (int16_t)nw;
        s->tr.queued[t] = SES_NONE;
        s->tr.stop_queued[t] = 0u;
        s->tr.resting[t] = 0u;
        s->tr.clip_start[t] = at;
        b->live[t] = (int16_t)(nw == SES_NONE ? SES_NONE
                                             : ses_clip_column(nw));
        if (nw != old) bind_track(s, t, nw);
    }
    s->tr.pat_idx = (int16_t)pat;
    s->tr.pat_start = at;
    s->tr.pat_len = ses_pattern_ticks(b, p);
    request_xfade(s, xfade);
}

/* Repeat the live pattern in the same slot: the live combination survives a
 * slot repeat (a live swap is not reverted by the pattern wrap), while the
 * pattern timeline and every clip phase restart at the boundary. */
static void repeat_pattern(ses_t *s, uint32_t at)
{
    ses_bank_t *b = live_bank(s);
    ses_pattern_t *p;
    uint16_t xfade = 0u;
    int t;

    if (s->tr.pat_idx < 0 || s->tr.pat_idx >= SES_PATTERNS) {
        activate_pattern(s, 0, at);
        return;
    }
    p = &b->pat[s->tr.pat_idx];
    for (t = 0; t < SES_TRACKS; t++) {
        int col = b->live[t];
        int nw = SES_NONE;

        if (col >= 0 && col < SES_CLIPS_PER_TRACK &&
            b->clip[ses_clip_index(t, col)].used)
            nw = ses_clip_index(t, col);
        if (patch_changed(b, s->tr.playing[t], nw))
            xfade |= (uint16_t)(1u << t);
        s->tr.playing[t] = (int16_t)nw;
        s->tr.resting[t] = 0u;
        s->tr.clip_start[t] = at;
    }
    s->tr.pat_start = at;
    s->tr.pat_len = ses_pattern_ticks(b, p);
    request_xfade(s, xfade);
}

static int next_filled_slot_in(const ses_bank_t *b, int from, int to)
{
    int i;

    if (from < 0) from = 0;
    if (to >= SES_SLOTS) to = SES_SLOTS - 1;
    for (i = from; i <= to; i++) {
        int pat = b->slot[i].pat;

        if (pat >= 0 && pat < SES_PATTERNS) return i;
    }
    return SES_NONE;
}

static int next_filled_slot(const ses_bank_t *b, int from)
{
    return next_filled_slot_in(b, from, SES_SLOTS - 1);
}

/* Enter timeline slot `slot` at tick `at`.  Empty slots are skipped
 * forward; nothing playable stops the transport. */
static int activate_slot(ses_t *s, int slot, uint32_t at)
{
    ses_bank_t *b = live_bank(s);
    int found;

    if (slot < 0 || slot >= SES_SLOTS) return SES_ERR_ARG;
    found = next_filled_slot(b, slot);
    if (found == SES_NONE) {
        s->tr.running = 0u;
        emit(s, SES_EV_SONG_END);
        return SES_ERR_EMPTY;
    }
    s->tr.slot_pos = (uint16_t)found;
    s->tr.slot_rep_done = 0u;
    activate_pattern(s, b->slot[found].pat, at);
    emit(s, SES_EV_SLOT);
    return SES_OK;
}

/* ---- queues ------------------------------------------------------------- */

/* A track stop / mute: the pad and the note binding both clear. */
static void clear_track(ses_t *s, int track, uint32_t at)
{
    ses_bank_t *b = live_bank(s);

    (void)at;
    s->tr.playing[track] = SES_NONE;
    s->tr.resting[track] = 0u;
    s->tr.clip_start[track] = at;
    b->live[track] = SES_NONE;
    bind_track(s, track, SES_NONE);
}

static void apply_clip(ses_t *s, int track, int clip, uint32_t at)
{
    ses_bank_t *b = live_bank(s);
    int old = s->tr.playing[track];

    if (clip < 0 || clip >= SES_CLIPS_PER_TRACK) {
        s->tr.queued[track] = SES_NONE;
        s->tr.stop_queued[track] = 0u;
        clear_track(s, track, at);
        b->live_dirty = 1u;
        b->rev++;
        emit(s, SES_EV_CLIP_STOP);
        return;
    }
    if (!b->clip[ses_clip_index(track, clip)].used) return;
    if (patch_changed(b, old, ses_clip_index(track, clip)))
        request_xfade(s, (uint16_t)(1u << track));
    s->tr.playing[track] = (int16_t)ses_clip_index(track, clip);
    s->tr.clip_start[track] = at;
    s->tr.resting[track] = 0u;
    s->tr.queued[track] = SES_NONE;
    s->tr.stop_queued[track] = 0u;
    b->live[track] = (int16_t)clip;
    b->live_dirty = 1u;
    b->rev++;
    emit(s, SES_EV_CLIP_SWAP);
    bind_track(s, track, ses_clip_index(track, clip));
}

/* ---- deck handoff ------------------------------------------------------- */

static void deck_handoff(ses_t *s, uint32_t at)
{
    uint8_t from = s->active_deck & 1u;
    uint8_t to = (uint8_t)(from ^ 1u);
    ses_bank_t *in;
    int t;

    if (!atomic_load_explicit(&s->standby_ready, memory_order_acquire)) {
        s->tr.arm = SES_ARM_IDLE;
        return;
    }
    s->active_deck = to;
    in = &s->bank[to];
    for (t = 0; t < SES_TRACKS; t++) {
        s->tr.playing[t] = SES_NONE;
        s->tr.queued[t] = SES_NONE;
        s->tr.stop_queued[t] = 0u;
        s->tr.resting[t] = 0u;
        s->tr.clip_start[t] = at;
    }
    s->tr.queued_pat = SES_NONE;
    s->tr.xfade_mask = 0u;
    s->tr.xfade_frames = 0u;

    /* Tempo: LOCK keeps the master BPM, SONG ramps linearly to the incoming
     * song's native BPM over one bar (384 ticks). */
    if (s->tr.tempo_sync == SES_SYNC_SONG) {
        s->tr.bpm_from = s->bpm;
        s->tr.bpm_to = in->bpm;
        s->tr.ramp_len = SES_BAR_TICKS;
        s->tr.ramp_pos = 0u;
    } else {
        s->tr.bpm_to = s->bpm;
        s->tr.ramp_len = 0u;
        s->tr.ramp_pos = 0u;
    }

    /* Tails: RING leaves the master buffers, CUT fades and flushes them. */
    if (s->tr.tail_mode == SES_TAIL_CUT) {
        emit(s, SES_EV_TAIL_CUT);
        if (s_hooks.hooks && s_hooks.hooks->tail_cut)
            s_hooks.hooks->tail_cut(s_hooks.user, SES_XFADE_FRAMES);
    } else {
        emit(s, SES_EV_TAIL_RING);
    }

    s->tr.arm = SES_ARM_IDLE;
    emit(s, SES_EV_DECK_SWAP);
    /* The outgoing song becomes the standby; it is still resident and
     * complete, so a following ARM is legal again. */
    atomic_store_explicit(&s->standby_ready, 1u, memory_order_release);
    {
        int entry = next_filled_slot(in, (int)s->tr.cue_slot);

        if (entry == SES_NONE && s->tr.cue_slot > 0u)
            entry = next_filled_slot(in, 0);
        (void)activate_slot(s, entry == SES_NONE ? (int)s->tr.cue_slot : entry,
                            at);
    }
}

/* ---- timeline ----------------------------------------------------------- */

static void timeline_advance(ses_t *s, uint32_t at)
{
    ses_bank_t *b = live_bank(s);
    int slot = (int)s->tr.slot_pos;
    uint8_t reps = b->slot[slot].reps;
    int next = slot + 1;

    if (reps == SES_REPS_INF) {
        /* INF never leaves the slot: the pattern simply wraps again. */
        if (s->tr.slot_rep_done < 0xFFu) s->tr.slot_rep_done++;
        repeat_pattern(s, at);
        return;
    }
    if (s->tr.slot_rep_done < 0xFFu) s->tr.slot_rep_done++;
    if (s->tr.slot_rep_done < reps) {
        repeat_pattern(s, at);
        return;
    }
    if (s->tr.play_mode == SES_PLAY_LOOP) {
        int ls = (int)s->tr.loop_start;
        int le = (int)s->tr.loop_end;

        if (le >= SES_SLOTS) le = SES_SLOTS - 1;
        if (ls > le) ls = le;
        if (slot >= le) next = ls;
        next = next_filled_slot_in(b, next, le);
        if (next == SES_NONE)
            next = next_filled_slot_in(b, ls, le);
        if (next == SES_NONE) {
            s->tr.running = 0u;
            emit(s, SES_EV_SONG_END);
            return;
        }
    }
    if (next >= SES_SLOTS) {
        s->tr.running = 0u;
        emit(s, SES_EV_SONG_END);
        return;
    }
    (void)activate_slot(s, next, at);
}

/* ---- boundaries --------------------------------------------------------- */

static int bar_quant_due(int quant, uint32_t at)
{
    uint32_t bar;

    switch (quant) {
    case SES_PATQUANT_1B: return 1;
    case SES_PATQUANT_2B:
    case SES_PATQUANT_4B: {
        /* Bar index from the absolute tick grid (tick 0 is a downbeat). */
        bar = at / SES_BAR_TICKS;
        return quant == SES_PATQUANT_2B ? (bar % 2u) == 0u
                                        : (bar % 4u) == 0u;
    }
    default: return 0;
    }
}

static void bar_boundary(ses_t *s, uint32_t at)
{
    int t;

    /* 1. 1 BAR clip swaps. */
    for (t = 0; t < SES_TRACKS; t++) {
        if (s->tr.stop_queued[t] && s->tr.queued_quant[t] == SES_QUANT_BAR) {
            apply_clip(s, t, SES_NONE, at);
        } else if (s->tr.queued[t] != SES_NONE &&
                   s->tr.queued_quant[t] == SES_QUANT_BAR) {
            apply_clip(s, t, s->tr.queued[t], at);
        }
    }
    /* 2. Armed deck handoff at BAR. */
    if (s->tr.arm == SES_ARM_ARMED && s->tr.swap_quant == SES_QUANT_BAR) {
        deck_handoff(s, at);
        return;
    }
    /* 3. Queued pattern jump at the next matching bar. */
    if (s->tr.queued_pat != SES_NONE &&
        bar_quant_due(s->tr.pat_quant, at)) {
        int pat = s->tr.queued_pat;

        s->tr.queued_pat = SES_NONE;
        s->tr.slot_rep_done = 0u;
        activate_pattern(s, pat, at);
        emit(s, SES_EV_PAT_JUMP);
    }
}

static void pattern_boundary(ses_t *s, uint32_t at)
{
    int t;

    /* 1. PAT clip swaps. */
    for (t = 0; t < SES_TRACKS; t++) {
        if (s->tr.stop_queued[t] && s->tr.queued_quant[t] == SES_QUANT_PAT) {
            apply_clip(s, t, SES_NONE, at);
        } else if (s->tr.queued[t] != SES_NONE &&
                   s->tr.queued_quant[t] == SES_QUANT_PAT) {
            apply_clip(s, t, s->tr.queued[t], at);
        }
    }
    /* 2. Armed deck handoff at PAT. */
    if (s->tr.arm == SES_ARM_ARMED && s->tr.swap_quant == SES_QUANT_PAT) {
        deck_handoff(s, at);
        return;
    }
    /* 3. Queued pattern jump (PAT END, or any bar quantum due now). */
    if (s->tr.queued_pat != SES_NONE &&
        (s->tr.pat_quant == SES_PATQUANT_END ||
         bar_quant_due(s->tr.pat_quant, at))) {
        int pat = s->tr.queued_pat;

        s->tr.queued_pat = SES_NONE;
        s->tr.slot_rep_done = 0u;
        activate_pattern(s, pat, at);
        emit(s, SES_EV_PAT_JUMP);
        return;
    }
    /* 4. Song timeline advance. */
    timeline_advance(s, at);
    /* A PAT clip swap changed the live combination: the new cycle starts
     * here with the re-resolved length. */
    if (s->tr.pat_idx >= 0) {
        s->tr.pat_start = at;
        s->tr.pat_len = ses_pattern_ticks(live_bank(s),
                                          &live_bank(s)->pat[s->tr.pat_idx]);
    }
}

/* ---- transport ---------------------------------------------------------- */

int ses_transport_start(ses_t *s, uint32_t tick)
{
    ses_bank_t *b;
    int slot;
    int rc;

    if (!s) return SES_ERR_ARG;
    b = live_bank(s);
    if (s->tr.play_mode == SES_PLAY_LOOP) {
        int found = next_filled_slot_in(b, (int)s->tr.loop_start,
                                        (int)s->tr.loop_end);

        slot = (found != SES_NONE) ? found : (int)s->tr.cue_slot;
    } else {
        slot = 0;
        if (b->slot[slot].pat < 0) slot = s->tr.cue_slot;
    }
    s->tr.running = 1u;
    s->tr.started = 1u;
    s->tr.tick = tick;
    s->tr.next_bar = tick + SES_BAR_TICKS;
    s->tr.queued_pat = SES_NONE;
    s->tr.slot_rep_done = 0u;
    rc = activate_slot(s, slot, tick);
    if (s->live.attached) ses_live_sync(s);
    ses_view_publish(s);
    return rc;
}

void ses_transport_stop(ses_t *s, uint32_t tick)
{
    if (!s) return;
    s->tr.running = 0u;
    s->tr.tick = tick;
    ses_view_publish(s);
}

void ses_transport_locate(ses_t *s, uint32_t tick)
{
    ses_transport_t *tr;
    int t;

    if (!s) return;
    tr = &s->tr;
    tr->tick = tick;
    tr->next_bar = ((tick / SES_BAR_TICKS) + 1u) * SES_BAR_TICKS;
    tr->pat_start = tick;
    if (tr->pat_idx >= 0 && tr->pat_idx < SES_PATTERNS)
        tr->pat_len = ses_pattern_ticks(live_bank(s),
                                        &live_bank(s)->pat[tr->pat_idx]);
    for (t = 0; t < SES_TRACKS; t++) {
        tr->clip_start[t] = tick;
        tr->resting[t] = 0u;
    }
    if (s->live.attached) ses_live_sync(s);
    ses_view_publish(s);
}

void ses_transport_tick(ses_t *s, uint32_t tick)
{
    ses_transport_t *tr;
    uint32_t prev_tick, dt;
    int guard, t, boundary_fired = 0;

    if (!s) return;
    tr = &s->tr;
    if (!tr->started) {
        (void)ses_transport_start(s, tick);
        return;
    }
    prev_tick = tr->tick;
    tr->tick = tick;
    dt = (tick >= prev_tick && (tick - prev_tick) < 0x80000000u)
         ? (tick - prev_tick) : 0u;
    /* Tempo ramp: linear over the stated one-bar window in 96-PPQN ticks
     * (never per PendSV invocation). */
    if (tr->ramp_len > 0u && dt > 0u) {
        tr->ramp_pos += dt;
        if (tr->ramp_pos < tr->ramp_len) {
            s->bpm = tr->bpm_from +
                     (tr->bpm_to - tr->bpm_from) *
                     ((float)tr->ramp_pos / (float)tr->ramp_len);
        } else {
            tr->ramp_pos = tr->ramp_len;
            s->bpm = tr->bpm_to;
            tr->ramp_len = 0u;
        }
    }
    /* Crossfade display clock: advance proportionally to elapsed ticks. */
    if (tr->xfade_frames > 0u && dt > 0u) {
        float per = 44100.0f * 60.0f / (s->bpm * 96.0f);
        uint32_t step = (uint32_t)((per > 0.0f ? per : 1.0f) * (float)dt);

        if (step == 0u) step = 1u;
        tr->xfade_frames = (tr->xfade_frames > step)
                           ? tr->xfade_frames - step : 0u;
    }
    if (!tr->running) {
        const ses_bank_t *b = live_bank_const(s);
        int changed = (tick != prev_tick || s->last_pub_rev != b->rev ||
                       s->live.autom_rev_seen != proj_autom_rev);

        if (s->live.attached && changed) ses_live_sync(s);
        if (changed || (dt > 0u && (tr->ramp_len > 0u ||
                                    tr->xfade_frames > 0u))) {
            ses_view_publish(s);
        }
        return;
    }

    if (tr->arm == SES_ARM_ARMED &&
        (tr->swap_quant == SES_QUANT_NOW || tr->swap_quant == SES_QUANT_INST)) {
        deck_handoff(s, tick);
        boundary_fired = 1;
    }

    for (guard = 0; guard < 4096; guard++) {
        uint32_t pat_end = tr->pat_start + tr->pat_len;
        int at_bar;

        if (pat_end < tr->pat_start) pat_end = tr->pat_start; /* wrapped */
        at_bar = tr->next_bar <= pat_end;
        if (at_bar) {
            if (tick < tr->next_bar) break;
            bar_boundary(s, tr->next_bar);
            tr->next_bar += SES_BAR_TICKS;
            boundary_fired = 1;
        } else {
            if (tick < pat_end) break;
            pattern_boundary(s, pat_end);
            boundary_fired = 1;
        }
        if (!tr->running) break;
    }
    if (guard >= 4096) {
        /* A locate-sized jump: realign deterministically at the new tick. */
        tr->next_bar = tick + SES_BAR_TICKS;
        if (tr->pat_idx >= 0) {
            tr->pat_start = tick;
            tr->pat_len = ses_pattern_ticks(live_bank(s),
                                            &live_bank(s)->pat[tr->pat_idx]);
        }
        boundary_fired = 1;
    }
    /* Per-track clip phase: LOOP wraps modulo its length, STOP rests until
     * the next pattern boundary. */
    for (t = 0; t < SES_TRACKS; t++) {
        int clip = tr->playing[t];
        uint32_t len;
        uint8_t was_resting = tr->resting[t];

        if (clip == SES_NONE) {
            tr->resting[t] = 0u;
        } else {
            len = ses_clip_ticks(live_bank_const(s), clip);
            if (len) {
                if (tick - tr->clip_start[t] >= len) {
                    if (live_bank_const(s)->clip[clip].end_mode == SES_CLIP_STOP)
                        tr->resting[t] = 1u;
                    else
                        tr->resting[t] = 0u;
                } else {
                    tr->resting[t] = 0u;
                }
            }
        }
        if (tr->resting[t] != was_resting) boundary_fired = 1;
    }
    /* Publish the next block's live clip shape to the lane player, then the
     * UI snapshot.  Skip redundant 344 Hz SDRAM walks when nothing changed. */
    {
        const ses_bank_t *b = live_bank_const(s);

        if (boundary_fired || tick != prev_tick ||
            s->last_pub_rev != b->rev ||
            s->live.autom_rev_seen != proj_autom_rev) {
            ses_live_sync(s);
            ses_view_publish(s);
        }
    }
}

/* ---- command sink ------------------------------------------------------- */

static int active_pattern_index(const ses_t *s)
{
    return (s->tr.pat_idx >= 0 && s->tr.pat_idx < SES_PATTERNS)
           ? s->tr.pat_idx : 0;
}

static uint32_t now_tick(const ses_t *s)
{
    return s->tr.tick;
}

int ses_cmd_clip_launch(ses_t *s, int track, int column, int now)
{
    ses_bank_t *b;
    int clip;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (track < 0 || track >= SES_TRACKS) return SES_ERR_ARG;
    if (column < 0 || column >= SES_CLIPS_PER_TRACK) return SES_ERR_ARG;
    b = live_bank(s);
    clip = ses_clip_index(track, column);
    if (!b->clip[clip].used) return SES_ERR_EMPTY;
    if (now || !s->tr.running || s->tr.swap_quant == SES_QUANT_INST ||
        s->tr.swap_quant == SES_QUANT_NOW) {
        apply_clip(s, track, column, now_tick(s));
        sync_and_publish(s);
        return SES_OK;
    }
    s->tr.queued[track] = (int16_t)column;
    s->tr.stop_queued[track] = 0u;
    s->tr.queued_quant[track] = (s->tr.swap_quant == SES_QUANT_PAT)
                               ? SES_QUANT_PAT : SES_QUANT_BAR;
    b->rev++;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_clip_stop(ses_t *s, int track, int now)
{
    ses_bank_t *b;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (track < 0 || track >= SES_TRACKS) return SES_ERR_ARG;
    b = live_bank(s);
    if (now || !s->tr.running || s->tr.swap_quant == SES_QUANT_INST ||
        s->tr.swap_quant == SES_QUANT_NOW) {
        apply_clip(s, track, SES_NONE, now_tick(s));
        sync_and_publish(s);
        return SES_OK;
    }
    s->tr.queued[track] = SES_NONE;
    s->tr.stop_queued[track] = 1u;
    s->tr.queued_quant[track] = (s->tr.swap_quant == SES_QUANT_PAT)
                               ? SES_QUANT_PAT : SES_QUANT_BAR;
    b->rev++;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_clip_delete(ses_t *s, int track, int column)
{
    ses_bank_t *b;
    int clip, p;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (track < 0 || track >= SES_TRACKS) return SES_ERR_ARG;
    if (column < 0 || column >= SES_CLIPS_PER_TRACK) return SES_ERR_ARG;
    b = live_bank(s);
    clip = ses_clip_index(track, column);
    if (!b->clip[clip].used) return SES_ERR_EMPTY;
    undo_capture_clip(b, track, column);
    /* The playing clip stops first, so no pointer outlives the data. */
    if (s->tr.playing[track] == clip) {
        s->tr.playing[track] = SES_NONE;
        s->tr.resting[track] = 0u;
    }
    if (s->tr.queued[track] == column) s->tr.queued[track] = SES_NONE;
    if (b->live[track] == column) b->live[track] = SES_NONE;
    /* Every pattern that pointed at it loses the pointer. */
    for (p = 0; p < SES_PATTERNS; p++)
        if (b->pat[p].clip[track] == column) b->pat[p].clip[track] = SES_NONE;
    ses_clip_free(b, clip);
    b->live_dirty = 1u;
    b->rev++;
    sync_and_publish(s);
    return SES_OK;
}

int ses_cmd_clip_duplicate(ses_t *s, int src_track, int src_clip,
                           int dst_track, int dst_clip)
{
    ses_bank_t *b;
    ses_clip_t src, dst;
    int si, di, p, lane, step, rc;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (src_track < 0 || src_track >= SES_TRACKS ||
        dst_track < 0 || dst_track >= SES_TRACKS) return SES_ERR_ARG;
    if (src_clip < 0 || src_clip >= SES_CLIPS_PER_TRACK ||
        dst_clip < 0 || dst_clip >= SES_CLIPS_PER_TRACK) return SES_ERR_ARG;
    b = live_bank(s);
    si = ses_clip_index(src_track, src_clip);
    di = ses_clip_index(dst_track, dst_clip);
    if (!b->clip[si].used) return SES_ERR_EMPTY;
    if (b->clip[di].used) return SES_ERR_STATE;
    src = b->clip[si];
    rc = ses_clip_resize(b, di, (int)src.steps, (int)src.zoom);
    if (rc != SES_OK) return rc;
    dst = b->clip[di];
    dst.seed = src.seed;
    dst.playhead = src.playhead;
    dst.end_mode = src.end_mode;
    dst.patch = SES_NONE;
    dst.autom = SES_NONE;
    for (p = 0; p < (int)src.pages; p++) {
        for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
            for (step = 0; step < SES_STEPS_PER_PAGE; step++) {
                seq_lane_step_t *to = ses_clip_cell(b, di, lane,
                                                    p * SES_STEPS_PER_PAGE + step);
                const seq_lane_step_t *from =
                    ses_clip_cell_const(b, si, lane,
                                        p * SES_STEPS_PER_PAGE + step);

                if (to && from) *to = *from;
            }
        }
    }
    if (src.patch >= 0 && src.patch < SES_PATCH_SLOTS &&
        b->patch[src.patch].used) {
        if (ses_clip_set_patch(b, di, &b->patch[src.patch]) == SES_OK)
            dst.patch = b->clip[di].patch;
    }
    if (src.autom >= 0 && src.autom < SES_AUTO_SLOTS &&
        b->auto_slot[src.autom].used) {
        ses_auto_t *to = ses_clip_auto(b, di);

        if (to) {
            *to = b->auto_slot[src.autom];
            to->used = 1u;
            dst.autom = b->clip[di].autom;
        }
    }
    b->clip[di] = dst;
    b->rev++;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_clip_new(ses_t *s, int track, int column, int now)
{
    ses_bank_t *b;
    int clip, rc;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (track < 0 || track >= SES_TRACKS) return SES_ERR_ARG;
    if (column < 0 || column >= SES_CLIPS_PER_TRACK) return SES_ERR_ARG;
    b = live_bank(s);
    clip = ses_clip_index(track, column);
    if (b->clip[clip].used) return SES_ERR_STATE;
    rc = ses_clip_resize(b, clip, SES_STEPS_PER_PAGE, SEQ_LANE_ZOOM_16);
    if (rc != SES_OK) return rc;
    /* An armed UNDO of a CLEAR on this slot would now replace the new clip;
     * drop it rather than silently undo work the user is about to do. */
    if (s_undo.valid && s_undo.kind == SES_UNDO_CLIP &&
        s_undo.track == track && s_undo.index == column)
        ses_undo_clear();
    return ses_cmd_clip_launch(s, track, column, now);
}

/* The pattern PLAY starts from (ses_transport_start's slot rule), -1 when
 * the timeline is empty. */
static int start_pattern(ses_t *s, ses_bank_t *b)
{
    int slot = (s->tr.play_mode == SES_PLAY_LOOP) ? (int)s->tr.loop_start : 0;
    int found;

    if (slot < 0 || slot >= SES_SLOTS) slot = 0;
    if (b->slot[slot].pat < 0) slot = s->tr.cue_slot;
    if (slot < 0 || slot >= SES_SLOTS) return -1;
    found = next_filled_slot(b, slot);
    if (found == SES_NONE) return -1;
    return b->slot[found].pat;
}

int ses_cmd_clip_ensure(ses_t *s, int track)
{
    ses_bank_t *b;
    int pat, col, rc, have;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (track < 0 || track >= SES_TRACKS) return SES_ERR_ARG;
    b = live_bank(s);
    if (s->tr.running) {
        int play = s->tr.playing[track];

        if (play >= 0 && play < SES_CLIPS && b->clip[play].used) return 0;
        pat = s->tr.pat_idx;
    } else {
        /* Stopped: PLAY restarts the song at its start pattern, so the
         * generator must write into that pattern's clip.  After the song
         * moved on, the live combination can be a later pattern's. */
        pat = start_pattern(s, b);
        if (pat >= 0 && pat < SES_PATTERNS) {
            col = b->pat[pat].clip[track];
            have = ses_clip_index(track, col);
            if (have >= 0 && b->clip[have].used) {
                if (b->live[track] == col) return 0;
                rc = ses_cmd_clip_launch(s, track, col, 1);
                if (rc != SES_OK) return rc;
                if (s->live.attached) ses_live_request_refill(s, track);
                return 2;
            }
        }
    }
    for (col = 0; col < SES_CLIPS_PER_TRACK; col++)
        if (!b->clip[ses_clip_index(track, col)].used) break;
    if (col >= SES_CLIPS_PER_TRACK) return SES_ERR_FULL;
    rc = ses_cmd_clip_new(s, track, col, 1);
    if (rc != SES_OK) return rc;
    /* The pattern that plays (stopped: the one PLAY starts) gets the clip
     * where it has none on this track, so PLAY and the pattern's repeats
     * keep it.  A pattern that has a clip there is not changed. */
    if (pat >= 0 && pat < SES_PATTERNS && b->pat[pat].clip[track] < 0) {
        b->pat[pat].clip[track] = (int16_t)col;
        b->rev++;
        ses_view_publish(s);
    }
    if (s->live.attached) ses_live_request_refill(s, track);
    return 1;
}

int ses_cmd_clip_end_mode(ses_t *s, int track, int column, int end_mode)
{
    ses_bank_t *b;
    int clip;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (end_mode != SES_CLIP_LOOP && end_mode != SES_CLIP_STOP)
        return SES_ERR_ARG;
    if (track < 0 || track >= SES_TRACKS) return SES_ERR_ARG;
    if (column < 0 || column >= SES_CLIPS_PER_TRACK) return SES_ERR_ARG;
    b = live_bank(s);
    clip = ses_clip_index(track, column);
    if (!b->clip[clip].used) return SES_ERR_EMPTY;
    b->clip[clip].end_mode = (uint8_t)end_mode;
    b->rev++;
    sync_and_publish(s);
    return SES_OK;
}

int ses_cmd_clip_zoom(ses_t *s, int track, int column, int zoom)
{
    ses_bank_t *b;
    int clip;
    int rc;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (zoom < 0 || zoom >= SEQ_LANE_ZOOM_COUNT) return SES_ERR_ARG;
    if (track < 0 || track >= SES_TRACKS) return SES_ERR_ARG;
    if (column < 0 || column >= SES_CLIPS_PER_TRACK) return SES_ERR_ARG;
    b = live_bank(s);
    clip = ses_clip_index(track, column);
    if (!b->clip[clip].used) return SES_ERR_EMPTY;
    rc = ses_clip_resize(b, clip, b->clip[clip].steps, zoom);
    if (rc == SES_OK) sync_and_publish(s);
    return rc;
}

int ses_cmd_clip_steps(ses_t *s, int track, int column, int steps)
{
    ses_bank_t *b;
    int clip;
    int rc;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (track < 0 || track >= SES_TRACKS) return SES_ERR_ARG;
    if (column < 0 || column >= SES_CLIPS_PER_TRACK) return SES_ERR_ARG;
    b = live_bank(s);
    clip = ses_clip_index(track, column);
    if (!b->clip[clip].used) {
        rc = ses_clip_resize(b, clip, steps <= 0 ? 16 : steps,
                             SEQ_LANE_ZOOM_16);

        if (rc != SES_OK) return rc;
        b->clip[clip].end_mode = SES_CLIP_LOOP;
        sync_and_publish(s);
        return SES_OK;
    }
    rc = ses_clip_resize(b, clip, steps, b->clip[clip].zoom);
    if (rc == SES_OK) sync_and_publish(s);
    return rc;
}

int ses_cmd_capture(ses_t *s, int dst)
{
    ses_bank_t *b;
    int got, from;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    b = live_bank(s);
    from = active_pattern_index(s);
    got = ses_capture(b, dst);
    if (got < 0) return got;
    /* The capture inherits the live length rule (Pattern # / anchor). */
    b->pat[got].len_mode = b->pat[from].len_mode;
    b->pat[got].anchor_trk = b->pat[from].anchor_trk;
    b->live_dirty = 0u;
    b->rev++;
    emit(s, SES_EV_CAPTURE);
    ses_view_publish(s);
    return got;
}

int ses_cmd_pattern_queue(ses_t *s, int pat, int now)
{
    ses_bank_t *b;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (pat < 0 || pat >= SES_PATTERNS) return SES_ERR_ARG;
    b = live_bank(s);
    if (!b->pat[pat].used) return SES_ERR_EMPTY;
    if (now || !s->tr.running) {
        s->tr.queued_pat = SES_NONE;
        s->tr.slot_rep_done = 0u;
        activate_pattern(s, pat, now_tick(s));
        emit(s, SES_EV_PAT_JUMP);
        sync_and_publish(s);
        return SES_OK;
    }
    s->tr.queued_pat = (int16_t)pat;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_pattern_delete(ses_t *s, int pat)
{
    ses_bank_t *b;
    int i;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (pat < 0 || pat >= SES_PATTERNS) return SES_ERR_ARG;
    b = live_bank(s);
    if (pat == s->tr.pat_idx) return SES_ERR_STATE;
    if (!b->pat[pat].used) return SES_ERR_EMPTY;
    undo_capture_pattern(b, pat);
    ses_pattern_clear(&b->pat[pat]);
    for (i = 0; i < SES_SLOTS; i++)
        if (b->slot[i].pat == pat) ses_slot_clear(&b->slot[i]);
    if (s->tr.queued_pat == pat) s->tr.queued_pat = SES_NONE;
    b->rev++;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_pattern_duplicate(ses_t *s, int src_pat, int dst_pat)
{
    ses_bank_t *b;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (src_pat < 0 || src_pat >= SES_PATTERNS ||
        dst_pat < 0 || dst_pat >= SES_PATTERNS) return SES_ERR_ARG;
    b = live_bank(s);
    if (!b->pat[src_pat].used) return SES_ERR_EMPTY;
    if (b->pat[dst_pat].used) return SES_ERR_STATE;
    ses_pattern_copy(&b->pat[dst_pat], &b->pat[src_pat]);
    b->pat[dst_pat].used = 1u;
    b->rev++;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_pattern_len_mode(ses_t *s, int len_mode, int anchor_trk)
{
    ses_bank_t *b;
    int pat;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (len_mode != SES_LEN_LONGEST && len_mode != SES_LEN_ANCHOR)
        return SES_ERR_ARG;
    if (anchor_trk < 0 || anchor_trk >= SES_TRACKS) return SES_ERR_ARG;
    b = live_bank(s);
    pat = active_pattern_index(s);
    b->pat[pat].len_mode = (uint8_t)len_mode;
    if (len_mode == SES_LEN_ANCHOR) b->pat[pat].anchor_trk = (uint8_t)anchor_trk;
    b->rev++;
    /* The rule is live: the next boundary uses it, and a shorter length can
     * wrap immediately on the next tick. */
    if (s->tr.pat_idx == pat) {
        s->tr.pat_len = ses_pattern_ticks(b, &b->pat[pat]);
    }
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_pattern_anchor(ses_t *s, int track)
{
    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (track < 0 || track >= SES_TRACKS) return SES_ERR_ARG;
    return ses_cmd_pattern_len_mode(s, SES_LEN_ANCHOR, track);
}

int ses_cmd_slot_stamp(ses_t *s, int slot, int pat, int reps)
{
    ses_bank_t *b;
    int rc;

    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    b = live_bank(s);
    if (pat < 0) {
        if (slot < 0 || slot >= SES_SLOTS) return SES_ERR_ARG;
        undo_capture_slot(b, slot);
        ses_slot_clear(&b->slot[slot]);
        b->rev++;
        ses_view_publish(s);
        return SES_OK;
    }
    rc = ses_slot_stamp(b, slot, pat, reps);
    if (rc == SES_OK) ses_view_publish(s);
    return rc;
}

int ses_cmd_slot_clear(ses_t *s, int slot)
{
    return ses_cmd_slot_stamp(s, slot, SES_NONE, 1);
}

int ses_cmd_loop_range(ses_t *s, int start, int end)
{
    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (start < 0 || start >= SES_SLOTS || end < 0 || end >= SES_SLOTS)
        return SES_ERR_ARG;
    if (start > end) {
        int t = start;

        start = end;
        end = t;
    }
    s->tr.loop_start = (uint16_t)start;
    s->tr.loop_end = (uint16_t)end;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_play_mode(ses_t *s, int mode)
{
    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (mode != SES_PLAY_SONG && mode != SES_PLAY_LOOP) return SES_ERR_ARG;
    s->tr.play_mode = (uint8_t)mode;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_cue_slot(ses_t *s, int slot)
{
    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (slot < 0 || slot >= SES_SLOTS) return SES_ERR_ARG;
    s->tr.cue_slot = (uint8_t)slot;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_swap_quant(ses_t *s, int quant)
{
    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (quant < SES_QUANT_INST || quant > SES_QUANT_NOW) return SES_ERR_ARG;
    s->tr.swap_quant = (uint8_t)quant;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_pat_quant(ses_t *s, int quant)
{
    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (quant < SES_PATQUANT_1B || quant > SES_PATQUANT_END)
        return SES_ERR_ARG;
    s->tr.pat_quant = (uint8_t)quant;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_tail_mode(ses_t *s, int mode)
{
    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (mode != SES_TAIL_RING && mode != SES_TAIL_CUT) return SES_ERR_ARG;
    s->tr.tail_mode = (uint8_t)mode;
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_tempo_sync(ses_t *s, int mode)
{
    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (mode != SES_SYNC_LOCK && mode != SES_SYNC_SONG) return SES_ERR_ARG;
    s->tr.tempo_sync = (uint8_t)mode;
    if (mode == SES_SYNC_LOCK) {
        /* Cancel a running ramp: LOCK holds the master BPM from now on. */
        s->tr.bpm_to = s->bpm;
        s->tr.ramp_len = 0u;
        s->tr.ramp_pos = 0u;
    }
    ses_view_publish(s);
    return SES_OK;
}

int ses_cmd_arm(ses_t *s, int deck)
{
    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (deck < 0) {
        s->tr.arm = SES_ARM_IDLE;
        ses_view_publish(s);
        return SES_OK;
    }
    if (deck > 1) return SES_ERR_ARG;
    if (deck == (int)(s->active_deck & 1u)) return SES_ERR_ARG;
    if (!atomic_load_explicit(&s->standby_ready, memory_order_acquire))
        return SES_ERR_STATE;
    s->tr.arm = SES_ARM_ARMED;
    ses_view_publish(s);
    return SES_OK;
}

int ses_deck_handoff_now(ses_t *s, uint32_t at)
{
    if (!s || !ses_ready(s)) return SES_ERR_ARG;
    if (!atomic_load_explicit(&s->standby_ready, memory_order_acquire))
        return SES_ERR_STATE;
    /* The song transport keeps its own run state: a cue swaps the deck but
     * never starts song playback that was stopped. */
    deck_handoff(s, at);
    s->tr.tick = at;
    s->tr.next_bar = ((at / SES_BAR_TICKS) + 1u) * SES_BAR_TICKS;
    if (s->live.attached) ses_live_sync(s);
    ses_view_publish(s);
    return SES_OK;
}

int ses_pat_boundary_crossed(const ses_t *s, uint32_t prev, uint32_t cur)
{
    uint32_t span, end;

    if (!s || !s->tr.running || s->tr.pat_len == 0u) return -1;
    span = cur - prev;
    /* No time passed, or the tick went backwards (LOCATE, STOP + START):
     * a rewind is not a pattern end. */
    if (span == 0u || span >= 0x80000000u) return 0;
    /* Live pattern window, not a value latched at cue time: pat_start is the
     * boundary the transport already passed, pat_start + pat_len the next
     * one.  Either lying in (prev, cur] means a pattern end was crossed. */
    end = s->tr.pat_start + s->tr.pat_len;
    if ((uint32_t)(s->tr.pat_start - prev - 1u) < span) return 1;
    if ((uint32_t)(end - prev - 1u) < span) return 1;
    return 0;
}

int ses_cmd_focus(ses_t *s, int track)
{
    if (!s || track < 0 || track >= SES_TRACKS) return SES_ERR_ARG;
    s->view.focused_track = (int8_t)track;
    return SES_OK;
}
