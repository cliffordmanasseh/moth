/* Block-prep pipeline runner: see block_prep.h. */
#include "block_prep.h"

#include <string.h>

void block_prep_init(block_prep_t *bp, block_prep_clock_fn clock)
{
    if (!bp) return;
    bp->njobs = 0u;                 /* unpublish the jobs before clearing */
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    memset(bp, 0, sizeof *bp);
    bp->clock = clock;
}

int block_prep_add(block_prep_t *bp, block_prep_job_fn run,
                   block_prep_pending_fn pending, void *user, uint32_t budget)
{
    block_prep_job_t *j;

    if (!bp || !run || bp->njobs >= BLOCK_PREP_MAX_JOBS || budget == 0u)
        return -1;
    /* Fill the slot first, publish the count last: the audio ISR may be
     * reading the table (block_prep_pending) on a re-init. */
    j = &bp->job[bp->njobs];
    j->run = run;
    j->pending = pending;
    j->user = user;
    j->budget = budget;
    __atomic_signal_fence(__ATOMIC_RELEASE);
    bp->njobs++;
    return 0;
}

int block_prep_pending(const block_prep_t *bp)
{
    uint32_t i;

    if (!bp) return 0;
    if (bp->more) return 1;
    for (i = 0; i < bp->njobs; i++)
        if (bp->job[i].pending && bp->job[i].pending(bp->job[i].user))
            return 1;
    return 0;
}

int block_prep_run(block_prep_t *bp)
{
    uint32_t i, t0 = 0u, dt;
    int more = 0, any = 0;

    if (!bp) return 0;
    for (i = 0; i < bp->njobs; i++) {
        const block_prep_job_t *j = &bp->job[i];

        if (j->pending && !j->pending(j->user)) continue;
        if (!any && bp->clock) t0 = bp->clock();
        any = 1;
        if (j->run(j->user, j->budget)) more = 1;
    }
    bp->more = (uint32_t)more;
    if (!any) return 0;
    bp->runs++;
    if (bp->clock) {
        dt = bp->clock() - t0;
        bp->cycles_last = dt;
        if (dt > bp->cycles_max) bp->cycles_max = dt;
    }
    return more;
}

void block_prep_mark(block_prep_t *bp)
{
    if (bp) bp->cycles_max = 0u;
}
