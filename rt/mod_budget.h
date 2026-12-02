#ifndef RT_MOD_BUDGET_H
#define RT_MOD_BUDGET_H

/* CPU cost model for the block-rate MOD application layer, kept header-only
 * so tests/test_cpu_guard.c can assert it without linking engine/fx.
 *
 * Worst case by design: 16 tracks, 16 active pins each.  The block
 * is 32 samples, so the audio budget is 32 x 4,080 = 130,560 cycles; the MOD
 * layer must stay far below it.  tools/modprof.c measures the real matrix
 * worst case at ~10.5 us/block, projected to ~1.9 kcycles at 180 MHz.  The
 * model below doubles the per-destination cost for the Cortex-M4 mix and
 * still fits. */
#define MOD_BUDGET_TRACKS       16u
#define MOD_BUDGET_PINS         16u
#define MOD_BUDGET_IDLE         256u
#define MOD_BUDGET_PER_TRACK     32u
#define MOD_BUDGET_PER_DEST       6u
#define MOD_BUDGET_WORST (MOD_BUDGET_IDLE + \
    MOD_BUDGET_TRACKS * (MOD_BUDGET_PER_TRACK + \
                         MOD_BUDGET_PINS * MOD_BUDGET_PER_DEST))
#define MOD_BUDGET_LIMIT       4096u

#endif
