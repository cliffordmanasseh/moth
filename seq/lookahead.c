#include "lookahead.h"

#include <string.h>

#if defined(__arm__)
#define LA_RAMFUNC_HI __attribute__((section(".ramfunc_hi")))
#else
#define LA_RAMFUNC_HI
#endif

/* Compile-time power-of-2 ring indexing: folds to a 1-cycle AND when N is a
 * power of 2, and falls back to modulo otherwise. */
#define LA_RING_IDX(idx, N) \
    ((((N) & ((N) - 1u)) == 0u) ? ((idx) & ((N) - 1u)) : ((idx) % (N)))

typedef struct {
    seq_la_t *la;
    uint32_t block;
} la_emit_t;

static void la_push(void *user, const seq_event_t *ev)
{
    la_emit_t *e = user;
    seq_la_t *la = e->la;
    uint32_t head = atomic_load_explicit(&la->head, memory_order_relaxed);
    uint32_t tail = atomic_load_explicit(&la->tail, memory_order_acquire);
    uint32_t used = head - tail;
    uint8_t trk = ev->track & 15u;
    uint8_t note = ev->note & 127u;
    seq_la_event_t *slot;

    if (ev->flags & SEQ_EVF_ON) {
        /* Drop note-on if FIFO reached non-off capacity (reserve headroom) */
        if (used >= SEQ_LA_FIFO - SEQ_LA_OFF_HEADROOM) {
            la->dropped_notes[trk][note >> 5] |= (1u << (note & 31u));
            atomic_fetch_add_explicit(&la->dropped, 1u, memory_order_relaxed);
            return;
        }
        la->dropped_notes[trk][note >> 5] &= ~(1u << (note & 31u));
    } else if (ev->flags & SEQ_EVF_OFF) {
        if (ev->flags & SEQ_EVF_ALL_OFF) {
            memset(la->dropped_notes[trk], 0, sizeof(la->dropped_notes[trk]));
        } else if (la->dropped_notes[trk][note >> 5] & (1u << (note & 31u))) {
            /* Suppress matching off of dropped note-on */
            la->dropped_notes[trk][note >> 5] &= ~(1u << (note & 31u));
            return;
        }
    }

    if (used >= SEQ_LA_FIFO) {
        atomic_fetch_add_explicit(&la->dropped, 1u, memory_order_relaxed);
        return;
    }
    slot = &la->fifo[LA_RING_IDX(head, SEQ_LA_FIFO)];
    slot->block = e->block;
    slot->epoch = atomic_load_explicit(&la->epoch, memory_order_relaxed);
    slot->length_ticks = ev->length_ticks;
    slot->cents = ev->cents;
    slot->sample_offset = ev->sample_offset;
    slot->lane_glide_ms = ev->lane_glide_ms;
    slot->track = ev->track;
    slot->note = ev->note;
    slot->velocity = ev->velocity;
    slot->flags = ev->flags;
    slot->lane = ev->lane;
    slot->lane_vibrato = ev->lane_vibrato;
    slot->lane_sample = ev->lane_sample;
    slot->lane_glide_from = ev->lane_glide_from;
    atomic_store_explicit(&la->head, head + 1u, memory_order_release);
}

int seq_la_init(seq_la_t *la, const seq_config_t *cfg)
{
    if (!la || !cfg) return -1;
    memset(la, 0, sizeof *la);
    if (seq_init(&la->seq, cfg) != 0) return -1;
    atomic_store_explicit(&la->head, 0u, memory_order_relaxed);
    atomic_store_explicit(&la->tail, 0u, memory_order_relaxed);
    atomic_store_explicit(&la->produced, 0u, memory_order_relaxed);
    atomic_store_explicit(&la->audio, 0u, memory_order_relaxed);
    atomic_store_explicit(&la->dropped, 0u, memory_order_relaxed);
    atomic_store_explicit(&la->epoch, 0u, memory_order_relaxed);
    la->late = 0;
    return 0;
}

LA_RAMFUNC_HI void seq_la_audio_block(seq_la_t *la, uint32_t block)
{
    if (!la) return;
    atomic_store_explicit(&la->audio, block, memory_order_release);
}

void seq_la_set_tick_hook(seq_la_t *la, seq_la_tick_fn fn, void *user)
{
    if (!la) return;
    la->tick_hook = fn;
    la->tick_user = user;
}

uint32_t seq_la_audio_block_now(const seq_la_t *la)
{
    if (!la) return 0;
    return atomic_load_explicit(&la->audio, memory_order_acquire);
}

int seq_la_push_event(seq_la_t *la, uint32_t block, const seq_event_t *ev)
{
    la_emit_t e;

    if (!la || !ev) return -1;
    e.la = la;
    e.block = block;
    la_push(&e, ev);
    return 0;
}

static int pump_blocks(seq_la_t *la, uint32_t ahead, int max_blocks)
{
    uint32_t audio, target;
    int n = 0;

    if (!la) return 0;
    audio = atomic_load_explicit(&la->audio, memory_order_acquire);
    /* `produced` counts the next block to run, so block audio+ahead is
     * produced only when produced > audio + ahead.  The old target of
     * audio + ahead was one block short and made the last block of every
     * audio callback count as late. */
    target = audio + ahead + 1u;

    for (;;) {
        uint32_t produced = atomic_load_explicit(&la->produced,
                                                 memory_order_relaxed);
        la_emit_t e;

        if ((int32_t)(produced - target) >= 0) break;
        e.la = la;
        e.block = produced;
        la->tick_at_block[LA_RING_IDX(produced, SEQ_LA_SNAPSHOTS)] = la->seq.tick;
        if (la->tick_hook)
            la->tick_hook(la->tick_user, la, produced, la->seq.tick);
        seq_process_block(&la->seq, SEQ_LA_BLOCK_FRAMES, la_push, &e);
        atomic_store_explicit(&la->produced, produced + 1u,
                              memory_order_release);
        n++;
        if (n >= max_blocks) break;
    }
    return n;
}

int seq_la_pump(seq_la_t *la, uint32_t ahead)
{
    return pump_blocks(la, ahead, 256);
}

int seq_la_pump_max(seq_la_t *la, uint32_t ahead, int max_blocks)
{
    if (max_blocks < 1) max_blocks = 1;
    return pump_blocks(la, ahead, max_blocks);
}

/* Expand one compact FIFO entry for the engine adapter without a Flash
 * memset veneer call from .ramfunc_hi. */
static inline void la_expand(const seq_la_event_t *e, seq_event_t *o)
{
    *o = (seq_event_t){
        .track = e->track,
        .note = e->note,
        .velocity = e->velocity,
        .sample_offset = (uint8_t)e->sample_offset,
        .cents = e->cents,
        .length_ticks = e->length_ticks,
        .flags = e->flags,
        .lane = e->lane,
        .lane_glide_ms = e->lane_glide_ms,
        .lane_vibrato = e->lane_vibrato,
        .lane_sample = e->lane_sample,
        .lane_glide_from = e->lane_glide_from,
    };
}

static LA_RAMFUNC_HI int drain_loop(seq_la_t *la, uint32_t block,
                                    seq_event_t *out, seq_la_drain_fn fn,
                                    void *user, int max, uint32_t *late)
{
    uint32_t tail, head;
    int n = 0;

    if (!la || max <= 0) return 0;
    tail = atomic_load_explicit(&la->tail, memory_order_relaxed);
    head = atomic_load_explicit(&la->head, memory_order_acquire);

    if (__builtin_expect(tail != head, 0)) {
        uint32_t epoch = atomic_load_explicit(&la->epoch, memory_order_acquire);
        uint32_t start_tail = tail;

        while (tail != head && n < max) {
            const seq_la_event_t *e = &la->fifo[LA_RING_IDX(tail, SEQ_LA_FIFO)];
            seq_event_t ev;

            if (e->epoch != epoch) {
                tail++;
                continue;
            }
            if ((int32_t)(e->block - block) > 0) break;
            if ((int32_t)(e->block - block) < 0) {
                if (late) (*late)++;
            }
            la_expand(e, &ev);
            if (out) out[n] = ev;
            if (fn) fn(user, &ev);
            n++;
            tail++;
        }
        if (tail != start_tail)
            atomic_store_explicit(&la->tail, tail, memory_order_release);
    }

    if (__builtin_expect(
            atomic_load_explicit(&la->produced, memory_order_acquire) <= block, 0)) {
        if (late) (*late)++;
    }
    return n;
}

int seq_la_drain(seq_la_t *la, uint32_t block, seq_event_t *out, int max,
                 uint32_t *late)
{
    return drain_loop(la, block, out, NULL, NULL, max, late);
}

LA_RAMFUNC_HI int seq_la_drain_cb(seq_la_t *la, uint32_t block, seq_la_drain_fn fn,
                    void *user, int max, uint32_t *late)
{
    return drain_loop(la, block, NULL, fn, user, max, late);
}

int seq_la_reset(seq_la_t *la, uint32_t block)
{
    uint32_t epoch;
    la_emit_t e;
    int t, i;

    if (!la) return -1;

    /* 1. Advance epoch so old events in FIFO are discarded on drain */
    epoch = atomic_fetch_add_explicit(&la->epoch, 1u, memory_order_acq_rel) + 1u;
    (void)epoch;
    memset(la->dropped_notes, 0, sizeof(la->dropped_notes));
    for (i = 0; i < SEQ_LA_SNAPSHOTS; i++)
        la->tick_at_block[i] = 0;

    /* 2. Push note-offs for notes already sounding (ALL_OFF on every track).
     * Route through la_push to respect FIFO capacity and maintain the
     * SPSC invariant (head - tail <= SEQ_LA_FIFO). */
    e.la = la;
    e.block = block;
    for (t = 0; t < la->seq.ntracks; t++) {
        seq_event_t ev;
        memset(&ev, 0, sizeof ev);
        ev.track = (uint8_t)t;
        ev.flags = SEQ_EVF_OFF | SEQ_EVF_ALL_OFF;
        la_push(&e, &ev);
    }

    /* 3. Quiet sequencer internal notes */
    for (t = 0; t < la->seq.ntracks; t++) {
        seq_track_notes_off(&la->seq, t);
    }

    /* 4. Set produced to block and re-pump */
    atomic_store_explicit(&la->produced, block, memory_order_release);
    seq_la_pump(la, SEQ_LA_BLOCKS);

    return 0;
}

uint32_t seq_la_produced(const seq_la_t *la)
{
    if (!la) return 0;
    return atomic_load_explicit(&la->produced, memory_order_acquire);
}

LA_RAMFUNC_HI uint32_t seq_la_block_tick(const seq_la_t *la, uint32_t block)
{
    if (!la) return 0;
    return la->tick_at_block[LA_RING_IDX(block, SEQ_LA_SNAPSHOTS)];
}

uint32_t seq_la_dropped(const seq_la_t *la)
{
    if (!la) return 0;
    return atomic_load_explicit(&la->dropped, memory_order_acquire);
}
