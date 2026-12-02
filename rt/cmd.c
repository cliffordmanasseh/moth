#include "cmd.h"

#if defined(__arm__) && PLAY
#define CMD_RAMFUNC_HI __attribute__((section(".ramfunc_hi"), noinline))
#else
#define CMD_RAMFUNC_HI
#endif

void cmd_ring_init(cmd_ring_t *r)
{
    if (!r) return;
    atomic_store_explicit(&r->head, 0u, memory_order_relaxed);
    atomic_store_explicit(&r->tail, 0u, memory_order_relaxed);
}

int cmd_push(cmd_ring_t *r, const cmd_t *c)
{
    uint32_t head, tail;

    if (!r || !c) return -1;
    head = atomic_load_explicit(&r->head, memory_order_relaxed);
    tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    if (head - tail >= CMD_RING_SIZE) return -1;
    r->slot[head % CMD_RING_SIZE] = *c;
    atomic_store_explicit(&r->head, head + 1u, memory_order_release);
    return 0;
}

CMD_RAMFUNC_HI int cmd_pop(cmd_ring_t *r, cmd_t *c)
{
    uint32_t head, tail;

    if (!r || !c) return -1;
    tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
    head = atomic_load_explicit(&r->head, memory_order_acquire);
    if (tail == head) return -1;
    *c = r->slot[tail % CMD_RING_SIZE];
    atomic_store_explicit(&r->tail, tail + 1u, memory_order_release);
    return 0;
}

uint32_t cmd_pending(const cmd_ring_t *r)
{
    uint32_t head, tail;

    if (!r) return 0;
    /* Tail first: the consumer may advance it while we read, and head is
     * always at or ahead of it. */
    tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    head = atomic_load_explicit(&r->head, memory_order_acquire);
    return head - tail;
}
