/* Host test for rt/watchdog.h: heartbeat supervision and retry policy. */

#include <stdio.h>

#include "rt/watchdog.h"

static int checks, failures;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

int main(void)
{
    watchdog_t w;

    watchdog_start(&w, 1000u, 50u);
    CHECK(watchdog_step(&w, 1200u, 50u) == WATCHDOG_OK, "window not elapsed");
    CHECK(watchdog_step(&w, 1499u, 50u) == WATCHDOG_OK, "just under window");

    /* First missed window is tolerated. */
    CHECK(watchdog_step(&w, 1500u, 50u) == WATCHDOG_OK, "first miss tolerated");
    /* Second consecutive miss is a stall, not a reset yet. */
    CHECK(watchdog_step(&w, 2000u, 50u) == WATCHDOG_STALL, "second miss stalls");
    CHECK(watchdog_step(&w, 2500u, 50u) == WATCHDOG_STALL, "stall repeats");

    /* Progress clears the stall. */
    CHECK(watchdog_step(&w, 3000u, 51u) == WATCHDOG_OK, "progress clears stall");
    CHECK(watchdog_step(&w, 3500u, 51u) == WATCHDOG_OK, "first miss after progress");

    /* Five seconds of continuous stall ask for exactly one reset. */
    CHECK(watchdog_step(&w, 4000u, 51u) == WATCHDOG_STALL, "stall again");
    CHECK(watchdog_step(&w, 9000u, 51u) == WATCHDOG_RESET, "retry window reset");
    CHECK(watchdog_step(&w, 9500u, 51u) == WATCHDOG_STALL, "no reset inside retry");
    CHECK(watchdog_step(&w, 14000u, 51u) == WATCHDOG_RESET, "second reset after retry");

    /* A counter wrap is progress, not a stall. */
    watchdog_start(&w, 0u, 0xFFFFFFFEu);
    CHECK(watchdog_step(&w, 500u, 0xFFFFFFFFu) == WATCHDOG_OK, "counter near wrap");
    CHECK(watchdog_step(&w, 1000u, 0x00000001u) == WATCHDOG_OK, "counter wraps");

    /* Millisecond wrap also behaves (unsigned differences). */
    watchdog_start(&w, 0xFFFFFF00u, 7u);
    CHECK(watchdog_step(&w, 0x00000100u, 7u) == WATCHDOG_OK, "ms wrap, one window");
    CHECK(watchdog_step(&w, 0x00000300u, 7u) == WATCHDOG_STALL, "ms wrap stall");

    printf("watchdog: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
