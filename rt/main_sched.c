#include "main_sched.h"

void main_sched_init(main_sched_t *s, uint32_t now_ms)
{
    if (!s) return;
    s->last_usb_ms = now_ms;
    s->last_housekeep_ms = now_ms;
    s->last_mirror_ms = now_ms;
    s->last_led_ms = now_ms;
    s->last_ui_ms = now_ms;
    s->last_telem_ms = now_ms;
    s->last_bg_ms = now_ms;
    s->last_heavy_due = 0u;
}

void main_sched_force(main_sched_t *s, uint32_t mask, uint32_t now_ms)
{
    if (!s) return;
    if (mask & MAIN_DUE_USB) s->last_usb_ms = now_ms - MAIN_SCHED_USB_MS;
    if (mask & MAIN_DUE_HOUSEKEEP)
        s->last_housekeep_ms = now_ms - MAIN_SCHED_HOUSEKEEP_MS;
    if (mask & MAIN_DUE_MIRROR)
        s->last_mirror_ms = now_ms - MAIN_SCHED_MIRROR_MS;
    if (mask & MAIN_DUE_LED) s->last_led_ms = now_ms - MAIN_SCHED_LED_IDLE_MS;
    if (mask & MAIN_DUE_UI_BUILD)
        s->last_ui_ms = now_ms - MAIN_SCHED_UI_IDLE_MS;
    if (mask & MAIN_DUE_TELEM) s->last_telem_ms = now_ms - MAIN_SCHED_TELEM_MS;
    if (mask & MAIN_DUE_BG) s->last_bg_ms = now_ms - MAIN_SCHED_BG_STARVE_MS;
}

uint32_t main_sched_poll(main_sched_t *s, uint32_t now_ms,
                         const main_sched_state_t *st)
{
    main_sched_state_t empty = { 0 };
    const main_sched_state_t *cfg = st ? st : &empty;
    uint32_t due = MAIN_DUE_INPUT;
    uint32_t led_period, ui_period, bg_period, bg_elapsed;

    if (!s) return due;

    /* Tier 0: USB MIDI/control polling capped to 1 ms so cpsid i stays rare. */
    if ((uint32_t)(now_ms - s->last_usb_ms) >= MAIN_SCHED_USB_MS) {
        due |= MAIN_DUE_USB;
        s->last_usb_ms = now_ms;
    }

    /* Tier 1: lightweight periodic housekeeping & state mirrors. */
    if ((uint32_t)(now_ms - s->last_housekeep_ms) >= MAIN_SCHED_HOUSEKEEP_MS) {
        due |= MAIN_DUE_HOUSEKEEP;
        s->last_housekeep_ms = now_ms;
    }
    if ((uint32_t)(now_ms - s->last_mirror_ms) >= MAIN_SCHED_MIRROR_MS) {
        due |= MAIN_DUE_MIRROR;
        s->last_mirror_ms = now_ms;
    }

    /* Tier 2/3: at most one heavy SPI/EVE/SD task per main-loop pass. */
    if (cfg->ui_streaming) {
        due |= MAIN_DUE_UI_CHUNK;
        return due;
    }

    led_period = cfg->led_dirty ? MAIN_SCHED_LED_DIRTY_MS : MAIN_SCHED_LED_IDLE_MS;
    if (cfg->ui_retry) ui_period = MAIN_SCHED_UI_RETRY_MS;
    else if (cfg->ui_dirty) ui_period = MAIN_SCHED_UI_DIRTY_MS;
    else if (cfg->ui_play) ui_period = MAIN_SCHED_UI_PLAY_MS;
    else ui_period = MAIN_SCHED_UI_IDLE_MS;
    bg_elapsed = (uint32_t)(now_ms - s->last_bg_ms);
    if (s->last_heavy_due != 0u && now_ms != s->last_led_ms &&
        now_ms != s->last_ui_ms && bg_elapsed >= 250u) {
        due |= MAIN_DUE_BG;
        s->last_bg_ms = now_ms;
        s->last_heavy_due = MAIN_DUE_BG;
        return due;
    }

    {
        bool led_due = (uint32_t)(now_ms - s->last_led_ms) >= led_period;
        uint32_t ui_elapsed = (uint32_t)(now_ms - s->last_ui_ms);
        bool ui_due = ui_elapsed >= ui_period;
        bool telem_due = (uint32_t)(now_ms - s->last_telem_ms) >= MAIN_SCHED_TELEM_MS;

        /* Fair heavy-task dispatch: LED has priority on the first tie, but if
         * LED ran last or UI_BUILD hit its starvation ceiling, UI_BUILD runs
         * next so slow main-loop passes during playback cannot freeze the screen. */
        if (ui_due && (!led_due || s->last_heavy_due == MAIN_DUE_LED ||
                       (s->last_heavy_due != 0u &&
                        ui_elapsed >= MAIN_SCHED_UI_STARVE_MS))) {
            due |= MAIN_DUE_UI_BUILD;
            s->last_ui_ms = now_ms;
            s->last_heavy_due = MAIN_DUE_UI_BUILD;
            return due;
        }
        if (led_due) {
            due |= MAIN_DUE_LED;
            s->last_led_ms = now_ms;
            s->last_heavy_due = MAIN_DUE_LED;
            return due;
        }
        if (telem_due) {
            due |= MAIN_DUE_TELEM;
            s->last_telem_ms = now_ms;
            s->last_heavy_due = MAIN_DUE_TELEM;
            return due;
        }
    }

    bg_period = cfg->bg_active ? MAIN_SCHED_BG_ACTIVE_MS : MAIN_SCHED_BG_IDLE_MS;
    if (bg_elapsed >= MAIN_SCHED_BG_STARVE_MS ||
        (!cfg->input_busy && bg_elapsed >= bg_period)) {
        due |= MAIN_DUE_BG;
        s->last_bg_ms = now_ms;
        s->last_heavy_due = MAIN_DUE_BG;
        return due;
    }

    return due;
}
