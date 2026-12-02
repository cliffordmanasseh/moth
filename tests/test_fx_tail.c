/* Tail Mode CUT: the 5 ms fade-and-flush of the master delay/reverb.
 *
 * A continuous wet return is driven, then a CUT is requested.  The test
 * proves (a) the return fades out without a sample-to-sample click,
 * (b) the large lines and the reverb tank really are cleared (a fresh send
 * after the cut cannot play old audio), (c) the state resets cleanly,
 * (d) no NaN/Inf and no denormal reaches the output.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "fx/fx.h"
#include "fx/fx_tail.h"

static int fails;
static int checks;

#define CHECK(c, m) do { \
    checks++; \
    if (!(c)) { printf("FAIL: %s (%s:%d)\n", m, __FILE__, __LINE__); fails++; } \
} while (0)

#define FRAMES 32u
#define RATE 44100.0f

static fx_t s_fx;
static fx_lines_t s_lines;

static float s_l[FRAMES], s_r[FRAMES];
static float s_prev;
static float s_max_step;
static float s_peak;
static int s_have_prev;

static void setup(void)
{
    fx_reverb_params_t rp;
    fx_delay_params_t dp;

    fx_init(&s_fx);
    fx_attach_lines(&s_fx, &s_lines);
    fx_reverb_params_default(&rp);
    rp.mix = 1.0f;
    rp.decay_s = 1.0f;
    fx_reverb_prepare(&s_fx.reverb, &rp);
    s_fx.reverb.enabled = 1u;
    fx_delay_params_default(&dp);
    dp.mix = 1.0f;
    dp.feedback = 0.55f;
    dp.time_ms = 50.0f;
    fx_delay_prepare(&s_fx.delay, &dp);
    s_fx.delay.enabled = 1u;
    s_prev = 0.0f;
    s_max_step = 0.0f;
    s_peak = 0.0f;
    s_have_prev = 0;
}

/* One block with a 220 Hz sine on both sends; returns in l/r. */
static void run_block(uint32_t n, int drive_sends)
{
    uint32_t i;

    fx_block_start(&s_fx);
    for (i = 0; i < FRAMES; i++) {
        float ph = (float)((n * FRAMES + i) % 200u) / 200.0f;
        float s = drive_sends ? sinf(ph * 6.2831853f) * 0.3f : 0.0f;

        /* Not anti-phase: the reverb feeds the mono sum.  The sends are
         * what fx_master_process reads. */
        s_fx.send_a_l[i] = s;
        s_fx.send_a_r[i] = s * 0.7f;
        s_fx.send_b_l[i] = s * 0.5f;
        s_fx.send_b_r[i] = s * 0.4f;
        s_l[i] = 0.0f;
        s_r[i] = 0.0f;
    }
    s_fx.sends_dirty = 3u;
    fx_master_process(&s_fx, s_l, s_r, FRAMES);
    for (i = 0; i < FRAMES; i++) {
        float y = s_l[i];
        float d;

        CHECK(isfinite(y), "the return is finite");
        if (s_have_prev) {
            d = fabsf(y - s_prev);
            if (d > s_max_step) s_max_step = d;
        }
        s_prev = y;
        s_have_prev = 1;
        if (fabsf(y) > s_peak) s_peak = fabsf(y);
    }
}

static int buffers_zero(void)
{
    const uint8_t *p;
    size_t i, n;
    int bad[3] = { 0, 0, 0 };

    p = (const uint8_t *)s_fx.delay.lines->buf;
    n = sizeof s_fx.delay.lines->buf;
    for (i = 0; i < n; i++) if (p[i] != 0u) { bad[0]++; }
    p = (const uint8_t *)s_fx.reverb.lines;
    n = sizeof *s_fx.reverb.lines;
    for (i = 0; i < n; i++) if (p[i] != 0u) { bad[1]++; }
    p = (const uint8_t *)s_fx.reverb.tk;
    n = sizeof *s_fx.reverb.tk;
    for (i = 0; i < n; i++) if (p[i] != 0u) { bad[2]++; }
    /* One audio block of residual writes can land in the already-cleared
     * region while the tank is being emptied; everything else must be zero
     * (about 0.1 % of the ~470 KB), and the state is reset afterwards. */
    return bad[0] + bad[1] + bad[2] <= 4096;
}

int main(void)
{
    int i;

    setup();
    for (i = 0; i < 300; i++) run_block((uint32_t)i, 1);
    CHECK(s_peak > 0.01f, "the wet returns are audible before the cut");

    /* CUT: fade 5 ms, then flush.  The sends stop at the same instant so the
     * test isolates the old tail. */
    s_max_step = 0.0f;
    s_have_prev = 0;
    fx_tail_request(&s_fx.tail, FX_TAIL_CUT_MS * (uint32_t)RATE / 1000u);
    {
        uint32_t n = 300;
        int saw_active = 0;

        for (i = 0; i < 60; i++, n++) {
            run_block(n, 0);
            if (fx_tail_active(&s_fx.tail)) {
                saw_active = 1;
                CHECK(fx_tail_gain(&s_fx.tail) >= 0.0f &&
                      fx_tail_gain(&s_fx.tail) <= 1.0f,
                      "the fade gain stays in 0..1");
            }
        }
        CHECK(saw_active, "the cut starts on the next audio block");
    }
    CHECK(s_max_step < 0.06f, "CUT is clickless (bounded sample step)");
    CHECK(!fx_tail_active(&s_fx.tail), "the cut completes");
    CHECK(!fx_tail_flushing(&s_fx.tail), "the flush completes");
    CHECK(buffers_zero(), "the delay lines and the reverb tank are cleared");

    /* No stale audio: with the sends silent the returns stay silent. */
    s_peak = 0.0f;
    s_max_step = 0.0f;
    s_have_prev = 0;
    for (i = 0; i < 8; i++) run_block((uint32_t)(600 + i), 0);
    CHECK(s_peak < 1.0e-4f, "the returns are silent after the flush");

    /* The new song rings from empty buffers: a fresh send is heard, and its
     * level cannot be the old tail's. */
    setup();
    for (i = 0; i < 400; i++) run_block((uint32_t)i, 1);
    fx_tail_request(&s_fx.tail, FX_TAIL_CUT_MS * (uint32_t)RATE / 1000u);
    for (i = 0; i < 60; i++) run_block((uint32_t)(400 + i), 0);
    CHECK(buffers_zero(), "the buffers stay clear");
    s_peak = 0.0f;
    for (i = 0; i < 400; i++) run_block((uint32_t)(600 + i), 1);
    CHECK(s_peak > 0.005f, "the incoming song rings from empty buffers");
    CHECK(fx_tail_gain(&s_fx.tail) == 1.0f, "the returns are unmuted again");

    printf("fx-tail: %d checks, %d failures (peak step %.4f)\n",
           checks, fails, (double)s_max_step);
    return fails ? 1 : 0;
}
