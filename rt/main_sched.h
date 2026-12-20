#ifndef RT_MAIN_SCHED_H
#define RT_MAIN_SCHED_H

/* Cooperative priority scheduler for the composer main loop.
 *
 * Plain C11, zero allocation, wrap-safe uint32_t millisecond arithmetic.
 * Separates fast I/O polling (Tier 0), lightweight sync (Tier 1), and
 * heavy SPI/EVE/SD work (Tier 2/3), capping each pass to at most one
 * heavy task so UI streaming or SD transfers never starve keypad/encoder/
 * MIDI polling.
 */

#include <stdbool.h>
#include <stdint.h>

#define MAIN_DUE_INPUT     (1u << 0)
#define MAIN_DUE_USB       (1u << 1)
#define MAIN_DUE_HOUSEKEEP (1u << 2)
#define MAIN_DUE_MIRROR    (1u << 3)
#define MAIN_DUE_UI_CHUNK  (1u << 4)
#define MAIN_DUE_LED       (1u << 5)
#define MAIN_DUE_UI_BUILD  (1u << 6)
#define MAIN_DUE_TELEM     (1u << 7)
#define MAIN_DUE_BG        (1u << 8)

#define MAIN_SCHED_USB_MS        1u
#define MAIN_SCHED_HOUSEKEEP_MS  5u
#define MAIN_SCHED_MIRROR_MS     20u
#define MAIN_SCHED_LED_DIRTY_MS  16u
#define MAIN_SCHED_LED_IDLE_MS   33u
#define MAIN_SCHED_UI_DIRTY_MS   16u
#define MAIN_SCHED_UI_PLAY_MS    33u
#define MAIN_SCHED_UI_RETRY_MS   4u
#define MAIN_SCHED_UI_IDLE_MS    100u
#define MAIN_SCHED_UI_STARVE_MS  100u
#define MAIN_SCHED_TELEM_MS      500u
#define MAIN_SCHED_BG_ACTIVE_MS  10u
#define MAIN_SCHED_BG_IDLE_MS    50u
#define MAIN_SCHED_BG_STARVE_MS  50u

typedef struct {
    uint32_t last_usb_ms;
    uint32_t last_housekeep_ms;
    uint32_t last_mirror_ms;
    uint32_t last_led_ms;
    uint32_t last_ui_ms;
    uint32_t last_telem_ms;
    uint32_t last_bg_ms;
    uint32_t last_heavy_due;
} main_sched_t;

typedef struct {
    bool ui_streaming;
    bool ui_dirty;
    bool ui_play;
    bool ui_retry;
    bool led_dirty;
    bool bg_active;
    bool input_busy;
} main_sched_state_t;

/* Initialize scheduler periods relative to `now_ms`. */
void main_sched_init(main_sched_t *s, uint32_t now_ms);

/* Rewind selected task timestamps so those tasks are immediately eligible. */
void main_sched_force(main_sched_t *s, uint32_t mask, uint32_t now_ms);

/* Return bitmask of tasks due on this main-loop pass and update timestamps
 * for the tasks selected.  At most one heavy Tier 2/3 task
 * (UI_CHUNK, LED, UI_BUILD, TELEM, BG) is returned per call. */
uint32_t main_sched_poll(main_sched_t *s, uint32_t now_ms,
                         const main_sched_state_t *st);

#endif /* RT_MAIN_SCHED_H */
