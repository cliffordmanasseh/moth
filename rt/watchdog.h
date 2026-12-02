#ifndef RT_WATCHDOG_H
#define RT_WATCHDOG_H

/* Software watchdog for main-loop heartbeats (audio callback progress).
 *
 * The MK66 hardware watchdog is disabled by libplay's startup, so the app
 * carries its own supervisor.  A heartbeat is
 * any monotonically increasing 32-bit counter; the watchdog samples it once
 * per window:
 *   - progress resets the miss count and returns OK;
 *   - one missed window is tolerated (an SD write or a redraw can hold the
 *     main loop without the audio ISR stopping);
 *   - a second missed window is STALL (the caller may show it);
 *   - after WATCHDOG_RETRY_MS of continuous stall it asks for one RESET; the
 *     caller restarts the audio path, then further stalls are STALL only
 *     until the retry window expires.
 *
 * Pure integer state, no I/O: the caller decides what a reset means. */

#include <stdint.h>

#define WATCHDOG_WINDOW_MS 500u
#define WATCHDOG_MISSES    2u
#define WATCHDOG_RETRY_MS  5000u

enum {
    WATCHDOG_OK = 0,
    WATCHDOG_STALL = 1,
    WATCHDOG_RESET = 2
};

typedef struct {
    uint32_t last_ms;
    uint32_t last_count;
    uint32_t misses;
    uint32_t recover_ms;
} watchdog_t;

static inline void watchdog_start(watchdog_t *w, uint32_t now_ms,
                                  uint32_t count)
{
    w->last_ms = now_ms;
    w->last_count = count;
    w->misses = 0;
    w->recover_ms = now_ms;
}

/* Returns WATCHDOG_OK, WATCHDOG_STALL or WATCHDOG_RESET. */
static inline int watchdog_step(watchdog_t *w, uint32_t now_ms,
                                uint32_t count)
{
    if ((uint32_t)(now_ms - w->last_ms) < WATCHDOG_WINDOW_MS)
        return WATCHDOG_OK;
    w->last_ms = now_ms;

    if (count != w->last_count) {
        w->last_count = count;
        w->misses = 0;
        return WATCHDOG_OK;
    }
    if (w->misses < 0xFFFFFFFFu) w->misses++;
    if (w->misses < WATCHDOG_MISSES)
        return WATCHDOG_OK;

    if ((uint32_t)(now_ms - w->recover_ms) >= WATCHDOG_RETRY_MS) {
        w->recover_ms = now_ms;
        return WATCHDOG_RESET;
    }
    return WATCHDOG_STALL;
}

#endif /* RT_WATCHDOG_H */
