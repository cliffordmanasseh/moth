/* Host test for rt/cpu_guard.h: the audio-callback CPU guard policy.
 *
 * Covers the exact rules the firmware relies on: EMA, the 85 % soft cut,
 * three consecutive 90 % callbacks, the 95 % panic cut, the post-cut hold,
 * recovery by 1/16 every 86 callbacks under 80 %, the FX floor, and the
 * telemetry warn bit. */

#include <stdio.h>

#include "rt/cpu_guard.h"
#include "rt/mod_budget.h"

static int checks, failures;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

#define PERIOD 522448u   /* 128 frames at 44.1 kHz on the 180 MHz MK66 */

static uint32_t pct_of(uint32_t pct)
{
    return (uint32_t)(((uint64_t)PERIOD * pct) / 100u);
}

static void test_ema_and_soft_cut(void)
{
    cpu_guard_t g;
    cpu_guard_result_t r;
    uint32_t i;

    cpu_guard_reset(&g, 2857u, 2857u);
    for (i = 0; i < 400; i++) {
        r = cpu_guard_step(&g, pct_of(50u), PERIOD, 0u);
        CHECK(!(r.flags & CPU_GUARD_CUT_SOFT), "50 % never soft-cuts");
    }
    /* The integer EMA stops climbing when the remaining gap is < 16/256,
     * so a constant 50 % reads 46..49 %, not exactly 50 %. */
    CHECK(r.load_pct >= 40u && r.load_pct <= 50u, "EMA converges to 50 %");
    CHECK(r.budget == 2857u, "50 % keeps the full budget");

    /* A steady 80 % sits under both the 85 % soft cut and the 90 % burst:
     * the budget must stay at the ceiling.  This pins the 85 % threshold
     * (with the old 70 % the EMA of 73.8 % cut). */
    for (i = 0; i < 400; i++)
        r = cpu_guard_step(&g, pct_of(80u), PERIOD, 0u);
    CHECK(!(r.flags & CPU_GUARD_CUT_SOFT), "80 % is under the 85 % soft cut");
    CHECK(r.budget == 2857u, "80 % keeps the full budget");

    /* 92 % also trips the 90 % burst rule, but the EMA must cross the
     * 85 % soft threshold; this checks the soft-cut path. */
    for (i = 0; i < 400; i++)
        r = cpu_guard_step(&g, pct_of(92u), PERIOD, 0u);
    CHECK(r.load_pct >= 85u, "EMA reaches 85 %");
    CHECK(r.flags & CPU_GUARD_CUT_SOFT, "soft cut above 85 %");
    CHECK(r.budget < 2857u, "soft cut trims the budget");

    /* A sub-80 % load after the whole burst holds the budget, then recovery
     * climbs.  Reset the residual high EMA/hold first: this isolates the
     * hold and recovery rules from the decay of the 92 % burst. */
    {
        uint32_t held = 1000u;

        g.load_q8 = 0;
        g.hold = CPU_GUARD_HOLD;
        g.tick = 0;
        g.over = 0;
        g.budget = held;
        for (i = 0; i < CPU_GUARD_HOLD; i++)
            r = cpu_guard_step(&g, pct_of(40u), PERIOD, 0u);
        CHECK(r.budget == held, "budget holds for HOLD callbacks");
        for (i = 0; i < CPU_GUARD_STEP - 1u; i++)
            r = cpu_guard_step(&g, pct_of(40u), PERIOD, 0u);
        CHECK(r.budget == held, "budget does not climb before STEP");
        r = cpu_guard_step(&g, pct_of(40u), PERIOD, 0u);
        CHECK(r.budget > held, "budget climbs after the hold");
        CHECK(r.budget <= 2857u, "budget stays under the ceiling");
    }
}

static void test_fx_reserve_div(void)
{
    CHECK(cpu_guard_fx_reserve(0u) == 0u, "zero FX stays zero");
    CHECK(cpu_guard_fx_reserve(1471u) == 490u,
          "JAZZTRONIC's static 1471-unit FX table reserves a third");
    CHECK(cpu_guard_fx_reserve(2857u) == 952u,
          "a full-table reservation also divides by three");
}

static void test_over_and_panic(void)
{
    cpu_guard_t g;
    cpu_guard_result_t r;

    cpu_guard_reset(&g, 2857u, 2857u);
    r = cpu_guard_step(&g, pct_of(92u), PERIOD, 0u);
    CHECK(!(r.flags & CPU_GUARD_CUT_OVER), "one 92 % callback does not cut");
    CHECK(r.flags & CPU_GUARD_WARN, "92 % raises the warn bit");
    r = cpu_guard_step(&g, pct_of(92u), PERIOD, 0u);
    CHECK(!(r.flags & CPU_GUARD_CUT_OVER), "two 92 % callbacks do not cut");
    r = cpu_guard_step(&g, pct_of(92u), PERIOD, 0u);
    CHECK(r.flags & CPU_GUARD_CUT_OVER, "three 92 % callbacks cut");
    CHECK(r.budget < 2857u, "over cut trims the budget");

    cpu_guard_reset(&g, 2857u, 2857u);
    r = cpu_guard_step(&g, pct_of(96u), PERIOD, 0u);
    CHECK(r.flags & CPU_GUARD_CUT_PANIC, "96 % cuts immediately");
    CHECK(r.budget < 2857u, "panic cut trims the budget");
    CHECK(r.flags & CPU_GUARD_WARN, "panic raises the warn bit");
}

static void test_floor_and_bounds(void)
{
    cpu_guard_t g;
    cpu_guard_result_t r;
    uint32_t i;

    /* With 100 cycles of FX, the floor is 500 regardless of panic cuts. */
    cpu_guard_reset(&g, 2857u, 2857u);
    for (i = 0; i < 40; i++)
        r = cpu_guard_step(&g, pct_of(99u), PERIOD, 100u);
    CHECK(r.budget == 500u, "budget clamps at fx_weight + GUARD_MIN");
    CHECK(r.budget >= 100u + CPU_GUARD_MIN, "floor includes the FX weight");

    /* A max below the floor must not push the budget above the max. */
    cpu_guard_reset(&g, 700u, 700u);
    r = cpu_guard_step(&g, pct_of(99u), PERIOD, 1000u);
    CHECK(r.budget == 700u, "floor never exceeds max_budget");

    /* A zero period is treated as one cycle, not a division by zero. */
    cpu_guard_reset(&g, 2857u, 2857u);
    r = cpu_guard_step(&g, 1000u, 0u, 0u);
    CHECK(r.flags & CPU_GUARD_CUT_PANIC, "zero period does not divide by zero");
    CHECK(r.load_pct <= 100000u, "load percent stays finite");

    /* Recovery never exceeds the original budget. */
    cpu_guard_reset(&g, 2800u, 2857u);
    for (i = 0; i < 20000; i++)
        r = cpu_guard_step(&g, pct_of(10u), PERIOD, 0u);
    CHECK(r.budget == 2857u, "recovery caps at max_budget");
}

static void test_telemetry(void)
{
    cpu_guard_t g;
    cpu_guard_result_t r;

    cpu_guard_reset(&g, 2857u, 2857u);
    r = cpu_guard_step(&g, pct_of(50u), PERIOD, 0u);
    CHECK(!(r.flags & CPU_GUARD_WARN), "50 % is not a warning");
    CHECK(cpu_guard_load_pct(&g) == r.load_pct, "load helper matches result");
    r = cpu_guard_step(&g, pct_of(92u), PERIOD, 0u);
    CHECK(r.flags & CPU_GUARD_WARN, "92 % warns");
    CHECK(r.load_pct >= 1u && r.load_pct <= 100u, "load percent is 1..100");
}

static void test_voice_budget_split(void)
{
    /* Normal case: the voices get what the FX weight leaves. */
    CHECK(cpu_guard_voice_budget(2857u, 901u) == 1956u,
          "voice budget = audio budget - FX weight");

    /* A heavy insert chain (for example SHATTER on every track) can reserve
     * more than the period.  The engine treats 0 as "no room" and refuses
     * every note, so the split must keep a one-voice floor instead of
     * latching the instrument silent. */
    CHECK(cpu_guard_voice_budget(2857u, 2857u) == CPU_GUARD_VOICE_MIN,
          "equal FX weight still leaves a voice floor");
    CHECK(cpu_guard_voice_budget(2857u, 6000u) == CPU_GUARD_VOICE_MIN,
          "over-reserved FX weight does not yield a zero voice budget");
    CHECK(cpu_guard_voice_budget(300u, 100u) == CPU_GUARD_VOICE_MIN,
          "a trimmed budget never goes below the voice floor");
    CHECK(cpu_guard_voice_budget(2857u, 0u) == 2857u,
          "no FX leaves the full voice budget");
}

/* BUG_HUNT P8: the voice budget follows the measured cost.  KAWAII reserved
 * 1,718 of 2,857 units for FX and ran at 45 % real load while 12 of the 28
 * voices it needs were allowed. */
static void test_measured_ratio(void)
{
    const uint32_t period = 522240u;            /* 128 frames, 180 MHz       */
    uint32_t r = CPU_GUARD_RATIO_ONE_Q8, old_room, new_room;
    int i;

    old_room = cpu_guard_voice_budget(2857u, 1718u);
    CHECK(old_room == 1139u, "the old split leaves 1,139 units for voices");
    /* 45 % of 4,080 cycles/sample against 1,139 + 1,718 predicted */
    for (i = 0; i < 2000; i++)
        r = cpu_guard_ratio_step(r, (115u), period, 2857u);
    CHECK(r < 200u && r >= CPU_GUARD_RATIO_MIN_Q8,
          "cheaper than predicted: the ratio drops below 1");
    new_room = cpu_guard_scaled_voice_budget(2857u, 1718u, r);
    CHECK(new_room > old_room * 2u,
          "more than twice the voice room at 45 % measured load");

    /* A load above the prediction is never trusted to give room back. */
    r = CPU_GUARD_RATIO_ONE_Q8;
    for (i = 0; i < 2000; i++)
        r = cpu_guard_ratio_step(r, 230u, period, 2857u);
    CHECK(r == CPU_GUARD_RATIO_ONE_Q8, "a heavy measured load keeps ratio 1");
    CHECK(cpu_guard_scaled_voice_budget(2857u, 1718u, r) == old_room,
          "ratio 1 is exactly the old voice budget");

    /* Small predictions say little: the ratio does not move. */
    r = 200u;
    CHECK(cpu_guard_ratio_step(r, 10u, period, 500u) == r,
          "a tiny predicted weight leaves the ratio alone");

    /* The ratio has a floor: at most 2.3 times the predicted room. */
    r = CPU_GUARD_RATIO_ONE_Q8;
    for (i = 0; i < 4000; i++)
        r = cpu_guard_ratio_step(r, 1u, period, 2857u);
    CHECK(r == CPU_GUARD_RATIO_MIN_Q8, "the ratio never drops below its floor");
    /* Garbage input is treated as ratio 1. */
    CHECK(cpu_guard_scaled_voice_budget(2857u, 1718u, 0u) == old_room,
          "a zero ratio falls back to ratio 1");
}

/* The block-rate MOD apply layer is budgeted in rt/mod_budget.h: 16 tracks x
 * 16 pins must fit well inside one 32-frame block, and an idle matrix is
 * almost free.  tools/modprof.c measures the same worst case on the host. */
static void test_mod_budget(void)
{
    CHECK(MOD_BUDGET_WORST <= MOD_BUDGET_LIMIT,
          "MOD worst case fits the block budget");
    CHECK(MOD_BUDGET_WORST < 130560u / 16u,
          "MOD uses under 1/16 of one 32-frame block");
    CHECK(MOD_BUDGET_IDLE <= MOD_BUDGET_LIMIT / 8u,
          "an idle matrix stays almost free");
}

/* Preemption-safe PendSV / audio_cb cycle accounting. */
typedef struct {
    uint32_t now;
    cpu_guard_acct_t *acct;
    uint32_t inject_after_reads;
    uint32_t reads;
    uint32_t inject_audio_cyc;
} mock_clk_t;

static uint32_t mock_clock(void *user)
{
    mock_clk_t *m = (mock_clk_t *)user;
    uint32_t t = m->now;

    m->reads++;
    /* Simulate an audio ISR preempting right between reading DWT_CYCCNT and
     * verifying audio_seq in cpu_guard_acct_snap(). */
    if (m->inject_after_reads && m->reads == m->inject_after_reads) {
        m->now += m->inject_audio_cyc;
        cpu_guard_audio_account(m->acct, m->inject_audio_cyc);
    }
    return t;
}

static void test_preemption_accounting(void)
{
    cpu_guard_acct_t a;
    cpu_guard_t g;
    cpu_guard_result_t r;
    cpu_guard_pendsv_span_t span;
    mock_clk_t clk;
    uint32_t net, pendsv_dt;

    /* 1. No preemption: PendSV runs 40k cycles, audio_cb runs 260k cycles. */
    cpu_guard_acct_init(&a);
    clk = (mock_clk_t){ .now = 1000u, .acct = &a };
    cpu_guard_pendsv_begin(&a, mock_clock, &clk, &span);
    clk.now += 40000u;
    net = cpu_guard_pendsv_end(&a, mock_clock, &clk, &span);
    CHECK(net == 40000u, "non-preempted PendSV records exact 40k cycles");
    pendsv_dt = cpu_guard_audio_take_pendsv(&a);
    CHECK(pendsv_dt == 40000u, "audio_cb bills exact 40k PendSV cycles");
    CHECK(cpu_guard_audio_take_pendsv(&a) == 0u,
          "second callback without new PendSV bills 0 cycles");

    /* 2. Single audio_cb preempting PendSV mid-flight:
     *    PendSV runs 20k, audio_cb preempts for 300k (57%), PendSV resumes for
     *    20k (total wall 340k, net PendSV 40k).  Next audio_cb runs 260k (50%).
     *    Old bug billed 260k + 340k = 600k (115% -> PANIC CUT!).
     *    Fixed code bills 260k + 40k = 300k (57% -> no cut, no warn). */
    cpu_guard_acct_init(&a);
    cpu_guard_reset(&g, 2857u, 2857u);
    clk = (mock_clk_t){ .now = 50000u, .acct = &a };
    cpu_guard_pendsv_begin(&a, mock_clock, &clk, &span);
    clk.now += 20000u;

    /* Preempting audio_cb #1 (300k cycles). */
    pendsv_dt = cpu_guard_audio_take_pendsv(&a);
    CHECK(pendsv_dt == 0u, "in-flight PendSV not prematurely billed");
    clk.now += 300000u;
    r = cpu_guard_step(&g, 300000u + pendsv_dt, PERIOD, 0u);
    CHECK(!(r.flags & (CPU_GUARD_CUT_PANIC | CPU_GUARD_WARN)),
          "preempting 57% audio_cb does not warn or cut");
    cpu_guard_audio_account(&a, 300000u);

    /* PendSV resumes and finishes 20k more cycles. */
    clk.now += 20000u;
    net = cpu_guard_pendsv_end(&a, mock_clock, &clk, &span);
    CHECK(net == 40000u, "preempted PendSV subtracts 300k audio ISR cleanly");

    /* Next audio_cb #2 (260k cycles): must see only 40k PendSV, not 340k. */
    pendsv_dt = cpu_guard_audio_take_pendsv(&a);
    CHECK(pendsv_dt == 40000u, "next audio_cb sees 40k net PendSV, not 340k");
    r = cpu_guard_step(&g, 260000u + pendsv_dt, PERIOD, 0u);
    CHECK(!(r.flags & (CPU_GUARD_CUT_PANIC | CPU_GUARD_CUT_OVER |
                       CPU_GUARD_CUT_SOFT | CPU_GUARD_WARN)),
          "no false overload or voice-budget cut after preemption");
    CHECK(r.budget == 2857u, "full voice budget preserved after preemption");
    cpu_guard_audio_account(&a, 260000u);

    /* 3. Multiple audio_cb preemptions (including an engine-hold callback)
     *    during one long PendSV invocation. */
    cpu_guard_acct_init(&a);
    clk = (mock_clk_t){ .now = 0u, .acct = &a };
    cpu_guard_pendsv_begin(&a, mock_clock, &clk, &span);
    clk.now += 15000u;
    clk.now += 280000u; cpu_guard_audio_account(&a, 280000u);
    clk.now += 10000u;
    clk.now += 250000u; cpu_guard_audio_account(&a, 250000u);
    clk.now += 5000u;
    clk.now += 1200u;   cpu_guard_audio_account(&a, 1200u); /* engine_hold */
    clk.now += 20000u;
    CHECK(cpu_guard_pendsv_elapsed(&a, mock_clock, &clk, &span) == 50000u,
          "mid-span elapsed subtracts all 3 preempting audio ISRs");
    net = cpu_guard_pendsv_end(&a, mock_clock, &clk, &span);
    CHECK(net == 50000u, "multi-preempted PendSV nets exact 50k cycles");
    CHECK(cpu_guard_audio_take_pendsv(&a) == 50000u,
          "audio_cb bills exact 50k net cycles after 3 preemptions");

    /* 4. Preemption right inside cpu_guard_acct_snap() (torn snapshot retry):
     *    audio_cb preempts between reading DWT_CYCCNT and the second audio_seq
     *    check on PendSV exit; retry must re-read both and still net 30k. */
    cpu_guard_acct_init(&a);
    clk = (mock_clk_t){
        .now = 1000u, .acct = &a,
        .inject_after_reads = 2u, /* 1st read = begin, 2nd read = end (torn!) */
        .inject_audio_cyc = 310000u
    };
    cpu_guard_pendsv_begin(&a, mock_clock, &clk, &span);
    clk.now += 30000u;
    net = cpu_guard_pendsv_end(&a, mock_clock, &clk, &span);
    CHECK(clk.reads == 3u, "torn snapshot triggered retry loop");
    CHECK(net == 30000u, "retry loop recovered exact 30k net cycles");

    /* 5. No clear/add race + multiple PendSV runs between audio callbacks:
     *    PendSV #1 commits 12k, audio_cb #1 bills 12k while PendSV #2 is about
     *    to add 18k (and PendSV #3 adds 7k before audio_cb #2). */
    cpu_guard_acct_init(&a);
    clk = (mock_clk_t){ .now = 0u, .acct = &a };
    cpu_guard_pendsv_begin(&a, mock_clock, &clk, &span);
    clk.now += 12000u;
    (void)cpu_guard_pendsv_end(&a, mock_clock, &clk, &span);
    CHECK(cpu_guard_audio_take_pendsv(&a) == 12000u, "cb1 sees PendSV #1 (12k)");
    cpu_guard_pendsv_begin(&a, mock_clock, &clk, &span);
    clk.now += 18000u;
    (void)cpu_guard_pendsv_end(&a, mock_clock, &clk, &span);
    cpu_guard_pendsv_begin(&a, mock_clock, &clk, &span);
    clk.now += 7000u;
    (void)cpu_guard_pendsv_end(&a, mock_clock, &clk, &span);
    CHECK(cpu_guard_audio_take_pendsv(&a) == 25000u,
          "cb2 sums both back-to-back PendSV runs (18k + 7k = 25k)");

    /* 6. 32-bit unsigned wrap-around of DWT_CYCCNT, audio_total, pendsv_total. */
    cpu_guard_acct_init(&a);
    a.audio_total = 0xFFFF0000u;
    a.pendsv_total = 0xFFFFE000u;
    a.pendsv_seen = 0xFFFFE000u;
    clk = (mock_clk_t){ .now = 0xFFFFF000u, .acct = &a };
    cpu_guard_pendsv_begin(&a, mock_clock, &clk, &span);
    clk.now += 10000u;
    clk.now += 300000u; cpu_guard_audio_account(&a, 300000u);
    clk.now += 15000u;
    net = cpu_guard_pendsv_end(&a, mock_clock, &clk, &span);
    CHECK(net == 25000u, "32-bit wrap-around in DWT and audio_total nets 25k");
    CHECK(cpu_guard_audio_take_pendsv(&a) == 25000u,
          "32-bit wrap-around in pendsv_total bills exact 25k");
}

int main(void)
{
    test_ema_and_soft_cut();
    test_fx_reserve_div();
    test_over_and_panic();
    test_floor_and_bounds();
    test_telemetry();
    test_voice_budget_split();
    test_measured_ratio();
    test_mod_budget();
    test_preemption_accounting();

    printf("cpu guard: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
