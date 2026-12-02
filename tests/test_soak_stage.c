/* The SOAK stall detector must give the post-load stage 9 the same budget as
 * the card read.  A 200 KB project used to advance to stage 9 with only a
 * fraction of the 8 s idle window left, then reset while the project list
 * refreshed.  The load stages are 1..9 and 60..63; everything else uses the
 * idle limit. */
#include <stdio.h>

#include "rt/soak_stage.h"

static int fails;

static void chk(int cond, const char *what)
{
    if (!cond) {
        printf("FAIL: %s\n", what);
        fails++;
    }
}

int main(void)
{
    chk(soak_stage_limit_ms(0) == SOAK_IDLE_LIMIT_MS, "stage 0 is idle");
    for (uint32_t s = 1; s <= 9; s++)
        chk(soak_stage_limit_ms(s) == SOAK_LOAD_LIMIT_MS,
            "stages 1..9 are load stages");
    for (uint32_t s = 60; s <= 63; s++)
        chk(soak_stage_limit_ms(s) == SOAK_LOAD_LIMIT_MS,
            "stages 60..63 are load stages");
    chk(soak_stage_limit_ms(10) == SOAK_IDLE_LIMIT_MS, "stage 10 is idle");
    chk(soak_stage_limit_ms(59) == SOAK_IDLE_LIMIT_MS, "stage 59 is idle");
    chk(soak_stage_limit_ms(64) == SOAK_IDLE_LIMIT_MS, "stage 64 is idle");

    if (fails) return 1;
    printf("test_soak_stage: PASS (stage 9 gets the load budget)\n");
    return 0;
}
