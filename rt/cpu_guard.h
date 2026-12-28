#ifndef RT_CPU_GUARD_H
#define RT_CPU_GUARD_H

/* Adaptive audio-callback CPU guard (safety), extracted from main.c so
 * the whole policy is testable on the host.
 *
 * The guard measures one callback against the audio period and trades
 * voices for deadline safety:
 *   - a smoothed load over 85 % of the period cuts the budget by 1/8;
 *   - three consecutive callbacks over 90 % also cut, so a short burst the
 *     EMA has not caught yet still protects the deadline;
 *   - one callback over 95 % cuts immediately;
 *   - after a cut the budget holds for ~0.5 s, then climbs by 1/16 every
 *     ~0.25 s while the smoothed load is under 80 %, up to the maximum.
 * The caller passes `fx_weight` (cycles/sample reserved by FX) every step;
 * the budget never drops below fx_weight + CPU_GUARD_MIN.
 *
 * Integer-only, no allocation, no I/O: safe from the audio callback. */

#include <stdint.h>

#define CPU_GUARD_HIGH_PCT  85u
#define CPU_GUARD_OVER_PCT  90u
#define CPU_GUARD_PANIC_PCT 95u
#define CPU_GUARD_LOW_PCT   80u
#define CPU_GUARD_MIN       400u
#define CPU_GUARD_VOICE_MIN 256u   /* never hand the engine a zero budget */
/* The static FX table is worst-case; the board measured JAZZTRONIC at 14 %
 * actual against 36 % reserved.  Reserve a third and let the measured ratio
 * and the guard account for the rest. */
#define CPU_GUARD_FX_DIV    3u
#define CPU_GUARD_HOLD      172u   /* ~0.5 s of 128-frame callbacks */
#define CPU_GUARD_STEP      86u    /* ~0.25 s */

enum {
    CPU_GUARD_CUT_SOFT = 1u << 0,   /* smoothed load > 85 % */
    CPU_GUARD_CUT_OVER = 1u << 1,   /* 3 consecutive callbacks > 90 % */
    CPU_GUARD_CUT_PANIC = 1u << 2,  /* one callback > 95 % */
    CPU_GUARD_WARN = 1u << 3        /* measured or smoothed load > 90 % */
};

typedef struct {
    uint32_t budget;        /* current voice budget, cycles/sample */
    uint32_t max_budget;    /* P1_VOICE_BUDGET: recovery ceiling */
    uint32_t load_q8;       /* smoothed load, 1/256 of the period */
    uint32_t hold;          /* callbacks left in the post-cut hold */
    uint32_t tick;          /* recovery ticks */
    uint32_t over;          /* consecutive >90 % callbacks, capped at 3 */
} cpu_guard_t;

typedef struct {
    uint32_t flags;         /* CPU_GUARD_* bits */
    uint32_t budget;        /* budget after the step */
    uint32_t load_pct;      /* smoothed load, rounded down, percent */
} cpu_guard_result_t;

static inline void cpu_guard_reset(cpu_guard_t *g, uint32_t budget,
                                   uint32_t max_budget)
{
    g->budget = budget;
    g->max_budget = max_budget;
    g->load_q8 = 0;
    g->hold = 0;
    g->tick = 0;
    g->over = 0;
}

static inline uint32_t cpu_guard_load_pct(const cpu_guard_t *g)
{
    return (g->load_q8 * 100u) >> 8;
}

/* Only a third of the static FX table is reserved up front. */
static inline uint32_t cpu_guard_fx_reserve(uint32_t fx_weight)
{
    return fx_weight / CPU_GUARD_FX_DIV;
}

/* Cycles/sample the voices may use after the FX reservation.  A heavy insert
 * chain can reserve more than the whole callback budget; the old subtraction
 * then handed the engine 0, and engine_note_on() treats 0 as "no room" and
 * refuses every note.  The synth went completely silent while the CPU meter
 * sat at 100 %.  Keep a floor for one voice and let the learned voice
 * weights steal down instead of muting the instrument. */
static inline uint32_t cpu_guard_voice_budget(uint32_t budget,
                                              uint32_t fx_weight)
{
    if (budget > fx_weight) {
        uint32_t v = budget - fx_weight;

        return v < CPU_GUARD_VOICE_MIN ? CPU_GUARD_VOICE_MIN : v;
    }
    return CPU_GUARD_VOICE_MIN;
}

/* Voice room from measured cost (BUG_HUNT P8).  The FX reservation and the
 * voice weights are worst-case estimates; on the board a project that reserved
 * 1,718 of 2,857 units ran at 45 % real load with 12 of the 28 voices it
 * needed, because the estimates, not the CPU, set the limit.  The guard
 * already measures the real load, so compare it with what the weights predict:
 * ratio = measured / predicted cycles per sample (Q8, never above 1, so a
 * pessimistic estimate is corrected but an optimistic one is not trusted).  The
 * voice budget is then stated in predicted units: budget / ratio.  The guard's
 * own cuts (smoothed load > 85 %, bursts > 90 %, one callback > 95 %) still
 * lower `budget`, so the CPU keeps the same ceiling; only the estimate error is
 * removed. */
#define CPU_GUARD_RATIO_ONE_Q8   256u
#define CPU_GUARD_RATIO_MIN_Q8   112u   /* at most 2.3x the estimated room */
#define CPU_GUARD_RATIO_MIN_PRED 600u   /* weights below this say little    */
#define CPU_GUARD_RATIO_SHIFT    6      /* EMA 1/64 per callback            */

static inline uint32_t cpu_guard_ratio_step(uint32_t ratio_q8,
                                            uint32_t load_q8,
                                            uint32_t period_cycles,
                                            uint32_t predicted)
{
    uint32_t measured;
    uint32_t r;

    if (ratio_q8 < CPU_GUARD_RATIO_MIN_Q8 || ratio_q8 > CPU_GUARD_RATIO_ONE_Q8)
        ratio_q8 = CPU_GUARD_RATIO_ONE_Q8;
    if (predicted < CPU_GUARD_RATIO_MIN_PRED) return ratio_q8;
    /* load_q8 is the fraction of one callback (1/256 units); the period covers
     * 128 samples, so cycles/sample = load * period / 128.  Keep the divide in
     * 32 bits so Cortex-M4 uses UDIV instead of a flash __aeabi_uldivmod call. */
    measured = (uint32_t)(((uint64_t)load_q8 * period_cycles) >> 15);
    if (measured >= predicted) {
        r = CPU_GUARD_RATIO_ONE_Q8;
    } else if (measured < 0x01000000u) {
        r = (measured << 8) / predicted;
    } else {
        r = measured / (predicted >> 8);
    }
    if (r > CPU_GUARD_RATIO_ONE_Q8) r = CPU_GUARD_RATIO_ONE_Q8;
    if (r < CPU_GUARD_RATIO_MIN_Q8) r = CPU_GUARD_RATIO_MIN_Q8;
    /* Round the step up, or the EMA stalls up to 63/256 short of its target. */
    if (r > ratio_q8)
        ratio_q8 += ((r - ratio_q8) + (1u << CPU_GUARD_RATIO_SHIFT) - 1u) >>
                    CPU_GUARD_RATIO_SHIFT;
    else
        ratio_q8 -= ((ratio_q8 - r) + (1u << CPU_GUARD_RATIO_SHIFT) - 1u) >>
                    CPU_GUARD_RATIO_SHIFT;
    return ratio_q8;
}

static inline uint32_t cpu_guard_scaled_voice_budget(uint32_t budget,
                                                     uint32_t fx_weight,
                                                     uint32_t ratio_q8)
{
    uint32_t cap;

    if (ratio_q8 < CPU_GUARD_RATIO_MIN_Q8 || ratio_q8 > CPU_GUARD_RATIO_ONE_Q8)
        ratio_q8 = CPU_GUARD_RATIO_ONE_Q8;
    cap = (budget < 0x01000000u) ? ((budget << 8) / ratio_q8)
                                 : ((budget / ratio_q8) << 8);
    return cpu_guard_voice_budget(cap, fx_weight);
}

/* One callback.  `dt` is its measured cycles, `period` the deadline in
 * cycles (128 frames at 44.1 kHz on the 180 MHz MK66).  `fx_weight` is the
 * current FX reservation. */
static inline cpu_guard_result_t cpu_guard_step(cpu_guard_t *g, uint32_t dt,
                                                uint32_t period,
                                                uint32_t fx_weight)
{
    cpu_guard_result_t r;
    uint32_t q, cut = 0, floor;

    r.flags = 0;
    if (period == 0) period = 1;
    if (dt < 0x01000000u) {
        q = (dt << 8) / period;
    } else if (period >= 256u) {
        q = dt / (period >> 8);
    } else {
        q = 0xFFFFFFFFu;
    }

    /* EMA, 1/16 per callback. */
    g->load_q8 += (q > g->load_q8) ? (q - g->load_q8) / 16u : 0u;
    g->load_q8 -= (q < g->load_q8) ? (g->load_q8 - q) / 16u : 0u;

    if (q > (256u * CPU_GUARD_OVER_PCT) / 100u ||
        g->load_q8 > (256u * CPU_GUARD_OVER_PCT) / 100u) {
        r.flags |= CPU_GUARD_WARN;
    }

    if (dt > (uint32_t)(((uint64_t)period * CPU_GUARD_PANIC_PCT) / 100u)) {
        cut = 1;
        r.flags |= CPU_GUARD_CUT_PANIC;
    }
    if (dt > (uint32_t)(((uint64_t)period * CPU_GUARD_OVER_PCT) / 100u)) {
        if (g->over < 3u) g->over++;
        if (g->over >= 3u) {
            cut = 1;
            r.flags |= CPU_GUARD_CUT_OVER;
        }
    } else {
        g->over = 0;
    }
    if (g->load_q8 > (256u * CPU_GUARD_HIGH_PCT) / 100u) {
        cut = 1;
        r.flags |= CPU_GUARD_CUT_SOFT;
    }

    if (cut) {
        uint32_t b = g->budget - g->budget / 8u;

        floor = fx_weight + CPU_GUARD_MIN;
        if (floor > g->max_budget) floor = g->max_budget;
        if (b < floor) b = floor;
        g->budget = b;
        g->hold = CPU_GUARD_HOLD;
        g->tick = 0;
        g->over = 0;
    } else if (g->hold) {
        g->hold--;
    } else if (g->load_q8 < (256u * CPU_GUARD_LOW_PCT) / 100u &&
               g->budget < g->max_budget) {
        if (++g->tick >= CPU_GUARD_STEP) {
            uint32_t b = g->budget + g->budget / 16u + 1u;

            g->tick = 0;
            g->budget = b > g->max_budget ? g->max_budget : b;
        }
    } else {
        g->tick = 0;
    }

    r.budget = g->budget;
    r.load_pct = cpu_guard_load_pct(g);
    return r;
}

/* Preemption-safe cycle accounting between the higher-priority audio ISR
 * (audio_cb) and the lower-priority control context (control_pendsv).
 *
 * Audio DMA (priority 0x60) preempts PendSV (0xF0), never vice versa.
 * Measuring raw (DWT_CYCCNT - t0) in PendSV would include every audio_cb()
 * that preempted it, and zeroing a shared counter from audio_cb() races with
 * PendSV's +=.  Instead each context writes only its own monotonic counter:
 *   - audio_cb() adds its measured cycles to audio_total and bumps audio_seq,
 *     and diffs monotonic pendsv_total against its private pendsv_seen cursor.
 *   - control_pendsv() takes a consistent (clock, audio_total) snapshot via
 *     audio_seq retry at entry and exit, subtracts audio_total elapsed during
 *     PendSV, and adds only its own net cycles to pendsv_total. */
typedef struct {
    volatile uint32_t audio_total;   /* monotonic audio_cb cycles (audio writes)  */
    volatile uint32_t audio_seq;     /* monotonic audio_cb exits  (audio writes)  */
    volatile uint32_t pendsv_total;  /* monotonic net PendSV cyc  (PendSV writes) */
    uint32_t pendsv_seen;            /* last pendsv_total billed  (audio owns)    */
} cpu_guard_acct_t;

typedef struct {
    uint32_t t0;
    uint32_t audio0;
} cpu_guard_pendsv_span_t;

typedef uint32_t (*cpu_guard_clock_fn)(void *user);

extern cpu_guard_acct_t g_cpu_acct;

static inline void cpu_guard_acct_init(cpu_guard_acct_t *a)
{
    a->audio_total = 0u;
    a->audio_seq = 0u;
    a->pendsv_total = 0u;
    a->pendsv_seen = 0u;
}

static inline void cpu_guard_acct_snap(const cpu_guard_acct_t *a,
                                       cpu_guard_clock_fn clock_fn,
                                       void *clock_user,
                                       uint32_t *out_t,
                                       uint32_t *out_audio)
{
    uint32_t s1, s2, t, au;

    do {
        s1 = a->audio_seq;
        __asm__ volatile("" ::: "memory");
        au = a->audio_total;
        t = clock_fn(clock_user);
        __asm__ volatile("" ::: "memory");
        s2 = a->audio_seq;
    } while (s1 != s2);
    *out_t = t;
    *out_audio = au;
}

static inline void cpu_guard_pendsv_begin(const cpu_guard_acct_t *a,
                                          cpu_guard_clock_fn clock_fn,
                                          void *clock_user,
                                          cpu_guard_pendsv_span_t *span)
{
    cpu_guard_acct_snap(a, clock_fn, clock_user, &span->t0, &span->audio0);
}

static inline uint32_t cpu_guard_pendsv_elapsed(
    const cpu_guard_acct_t *a, cpu_guard_clock_fn clock_fn, void *clock_user,
    const cpu_guard_pendsv_span_t *span)
{
    uint32_t t1, audio1, raw, audio_dt;

    cpu_guard_acct_snap(a, clock_fn, clock_user, &t1, &audio1);
    raw = t1 - span->t0;
    audio_dt = audio1 - span->audio0;
    return (raw > audio_dt) ? (raw - audio_dt) : 0u;
}

static inline uint32_t cpu_guard_pendsv_end(cpu_guard_acct_t *a,
                                            cpu_guard_clock_fn clock_fn,
                                            void *clock_user,
                                            const cpu_guard_pendsv_span_t *span)
{
    uint32_t net = cpu_guard_pendsv_elapsed(a, clock_fn, clock_user, span);

    a->pendsv_total += net;
    return net;
}

static inline void cpu_guard_audio_account(cpu_guard_acct_t *a,
                                           uint32_t audio_cycles)
{
    a->audio_total += audio_cycles;
    __asm__ volatile("" ::: "memory");
    a->audio_seq++;
}

static inline uint32_t cpu_guard_audio_take_pendsv(cpu_guard_acct_t *a)
{
    uint32_t cur = a->pendsv_total;
    uint32_t dt = cur - a->pendsv_seen;

    a->pendsv_seen = cur;
    return dt;
}

#endif /* RT_CPU_GUARD_H */
