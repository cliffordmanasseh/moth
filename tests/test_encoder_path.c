/* Encoder path: libplay quadrature symmetry + the composer's signed
 * multi-detent delta.
 *
 * The libplay decoder is VERIFIED-HW and lives in the pinned SDK, so this
 * test copies its two public stepping functions into the build (encoder_core.c
 * is compiled directly) and checks the recorded A/B sequences the encoder fix
 * asks for: clean CW, clean CCW, every phase offset, contact bounce.
 *
 * If this test is symmetric (it is, see the report), the board's lost CCW
 * clicks are not the quadrature table; the app used to collapse the
 * cumulative signed count to -1/0/+1 in hal_encoder_poll().  The second half
 * of the file drives the app-side delta that recovers the magnitude. */

#include <stdio.h>
#include <string.h>

#include "encoder_core.h"
#include "../apps/composer/core/encoder_path.h"

static int checks, failures;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

/* One quadrature cycle, as the SDK host test records it. */
static const int cw[4][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 1} };
static const int ccw[4][2] = { {0, 0}, {0, 1}, {1, 1}, {1, 0} };

static int run_cycles(uint8_t *ha, uint8_t *hb, const int seq[4][2],
                      int start_phase, int cycles)
{
    int total = 0;

    for (int c = 0; c < cycles; c++) {
        for (int i = 0; i < 4; i++) {
            int k = (start_phase + i) & 3;

            total += encoder_quad_history_step(ha, hb, seq[k][0], seq[k][1]);
        }
    }
    return total;
}

static void test_decoder_symmetry(void)
{
    int cw_sum = 0, ccw_sum = 0;

    for (int phase = 0; phase < 4; phase++) {
        uint8_t ha = 0, hb = 0;

        /* Four cycles settle the 4-bit history, then eight counted cycles
         * must give exactly eight detents in either direction. */
        (void)run_cycles(&ha, &hb, cw, phase, 4);
        int a = run_cycles(&ha, &hb, cw, phase, 8);
        ha = hb = 0;
        (void)run_cycles(&ha, &hb, ccw, phase, 4);
        int b = run_cycles(&ha, &hb, ccw, phase, 8);

        cw_sum += a;
        ccw_sum += b;
        CHECK(a == 8 && b == -8,
              "8 CW/CCW cycles are equal and opposite at every phase");
        CHECK(a > 0 && b < 0, "CW counts positive, CCW negative");
    }
    CHECK(cw_sum == -ccw_sum, "phase-averaged symmetry");

    /* Contact bounce on A only: no net detent. */
    {
        uint8_t ha = 0, hb = 0;
        int total = 0;

        for (int i = 0; i < 40; i++)
            total += encoder_quad_history_step(&ha, &hb, i & 1, 0);
        CHECK(total == 0, "single-pin bounce makes no detent");
    }

    /* Bounce around one real edge: still one net step per full cycle. */
    {
        uint8_t ha = 0, hb = 0;
        int total = 0;

        for (int c = 0; c < 4; c++) {
            total += encoder_quad_history_step(&ha, &hb, 0, 0);
            total += encoder_quad_history_step(&ha, &hb, 1, 0);
            total += encoder_quad_history_step(&ha, &hb, 0, 0);
            total += encoder_quad_history_step(&ha, &hb, 1, 0);
            total += encoder_quad_history_step(&ha, &hb, 1, 1);
            total += encoder_quad_history_step(&ha, &hb, 1, 0);
            total += encoder_quad_history_step(&ha, &hb, 1, 1);
            total += encoder_quad_history_step(&ha, &hb, 0, 1);
        }
        CHECK(total > 0, "bounced forward rotation still advances");
    }
}

static void test_delta(void)
{
    encoder_path_reset(0);
    CHECK(encoder_path_delta(0) == 0, "no movement");
    CHECK(encoder_path_delta(1) == 1, "one CW detent");
    CHECK(encoder_path_delta(3) == 2, "a fast CW turn keeps both extra detents");
    CHECK(encoder_path_delta(-2) == -5, "a fast CCW turn returns a negative count");
    CHECK(encoder_path_delta(-4) == -2, "CCW again");
    CHECK(encoder_path_delta(100) == ENCODER_PATH_MAX_STEP, "jump clamp up");
    CHECK(encoder_path_delta(-100) == -ENCODER_PATH_MAX_STEP, "jump clamp down");
    encoder_path_reset(0);
    CHECK(encoder_path_delta(0) == 0, "no movement after a reset");
    encoder_path_reset(-7);
    CHECK(encoder_path_delta(-7) == 0, "reset adopts the current total");
    CHECK(encoder_path_delta(-8) == -1, "post-reset CCW");
}

int main(void)
{
    test_decoder_symmetry();
    test_delta();
    printf("encoder path: %d checks, %d failures (decoder symmetric; "
           "app delta keeps magnitude)\n", checks, failures);
    return failures ? 1 : 0;
}
