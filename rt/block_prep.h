#ifndef RT_BLOCK_PREP_H
#define RT_BLOCK_PREP_H

/* Block-prep pipeline: bounded work prepared ahead of the audio ISR.
 *
 *   audio ISR, block N:  use the prepared result if it is ready, else take
 *                        the inline fallback (counted as a miss by the
 *                        consumer); pend the prep context if work waits.
 *   prep context:        block_prep_run() gives each job a bounded slice,
 *                        then publishes (the job's own ready flag/seq).
 *
 * Rules: the audio ISR never waits for prep; prep is bounded per run; prep
 * time is measured here, separately from the audio callback (WK/dt).
 *
 * Jobs are registered once at boot.  block_prep_run() is called from one
 * context only (PendSV on the board, the main loop in the simulator);
 * block_prep_pending() may be called from any context. */

#include <stdint.h>

#define BLOCK_PREP_MAX_JOBS 4

/* Do at most `budget` units of work; return 1 while work remains. */
typedef int (*block_prep_job_fn)(void *user, uint32_t budget);
/* 1 when the job has work waiting (any context, lock-free). */
typedef int (*block_prep_pending_fn)(void *user);
typedef uint32_t (*block_prep_clock_fn)(void);

typedef struct {
    block_prep_job_fn run;
    block_prep_pending_fn pending;
    void *user;
    uint32_t budget;            /* work units per run */
} block_prep_job_t;

typedef struct {
    block_prep_job_t job[BLOCK_PREP_MAX_JOBS];
    uint32_t njobs;
    block_prep_clock_fn clock;  /* cycle counter; NULL = no timing */
    volatile uint32_t more;     /* a job reported unfinished work   */
    /* Telemetry (prep context writes, anyone reads). */
    volatile uint32_t runs;         /* runs that did work            */
    volatile uint32_t cycles_last;  /* cycles of the last such run   */
    volatile uint32_t cycles_max;   /* peak since block_prep_mark()  */
} block_prep_t;

void block_prep_init(block_prep_t *bp, block_prep_clock_fn clock);
int  block_prep_add(block_prep_t *bp, block_prep_job_fn run,
                    block_prep_pending_fn pending, void *user,
                    uint32_t budget);
/* Run every job once (bounded).  Returns 1 while any job has work left. */
int  block_prep_run(block_prep_t *bp);
/* 1 when a run should be pended. */
int  block_prep_pending(const block_prep_t *bp);
/* Reset the peak (with MX). */
void block_prep_mark(block_prep_t *bp);

#endif /* RT_BLOCK_PREP_H */
