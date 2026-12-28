#include <stdint.h>
#include <stdio.h>

#include "rt/main_sched.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

static int heavy_count(uint32_t due)
{
    int n = 0;
    uint32_t heavy = due & (MAIN_DUE_UI_CHUNK | MAIN_DUE_LED |
                            MAIN_DUE_UI_BUILD | MAIN_DUE_TELEM | MAIN_DUE_BG);
    while (heavy) {
        n += (int)(heavy & 1u);
        heavy >>= 1;
    }
    return n;
}

static void test_cadence_and_single_heavy_cap(void)
{
    main_sched_t s;
    main_sched_state_t st = { 0 };
    uint32_t due;

    main_sched_init(&s, 1000u);

    /* Immediately after init: only INPUT runs; USB/HK/MIRROR/heavy wait. */
    due = main_sched_poll(&s, 1000u, &st);
    CHECK((due & MAIN_DUE_INPUT) != 0u, "input runs on every pass");
    CHECK((due & MAIN_DUE_USB) == 0u, "usb waits for 1 ms");
    CHECK(heavy_count(due) == 0, "no heavy task at t=1000");

    /* +1 ms: USB due. */
    due = main_sched_poll(&s, 1001u, &st);
    CHECK((due & MAIN_DUE_USB) != 0u, "usb runs at +1 ms");

    /* +5 ms: housekeeping due; +20 ms: mirror due. */
    due = main_sched_poll(&s, 1005u, &st);
    CHECK((due & MAIN_DUE_HOUSEKEEP) != 0u, "housekeeping runs at +5 ms");
    due = main_sched_poll(&s, 1020u, &st);
    CHECK((due & MAIN_DUE_MIRROR) != 0u, "mirror runs at +20 ms");

    /* At +500 ms (first poll after jump): multiple heavy tasks are due,
     * but at most ONE heavy task may run per pass, in strict priority order:
     * LED -> UI_BUILD -> TELEM -> BG. */
    due = main_sched_poll(&s, 1500u, &st);
    CHECK(heavy_count(due) == 1, "at most 1 heavy task at +500 ms");
    CHECK((due & MAIN_DUE_LED) != 0u, "LED has priority over BUILD/TELEM/BG");

    due = main_sched_poll(&s, 1500u, &st);
    CHECK(heavy_count(due) == 1, "second pass still caps to 1 heavy task");
    CHECK((due & MAIN_DUE_UI_BUILD) != 0u, "UI_BUILD runs second");

    due = main_sched_poll(&s, 1500u, &st);
    CHECK(heavy_count(due) == 1, "third pass caps to 1 heavy task");
    CHECK((due & MAIN_DUE_TELEM) != 0u, "TELEM runs third");

    due = main_sched_poll(&s, 1500u, &st);
    CHECK(heavy_count(due) == 1, "fourth pass caps to 1 heavy task");
    CHECK((due & MAIN_DUE_BG) != 0u, "BG runs fourth");

    due = main_sched_poll(&s, 1500u, &st);
    CHECK(heavy_count(due) == 0, "fifth pass has no remaining heavy tasks");
}

static void test_dirty_vs_idle_cadences(void)
{
    main_sched_t s;
    main_sched_state_t st = { 0 };
    uint32_t due;

    main_sched_init(&s, 2000u);

    /* Idle LED is 33 ms, dirty LED is 16 ms. */
    due = main_sched_poll(&s, 2016u, &st);
    CHECK((due & MAIN_DUE_LED) == 0u, "idle LED waits past 16 ms");
    st.led_dirty = true;
    due = main_sched_poll(&s, 2016u, &st);
    CHECK((due & MAIN_DUE_LED) != 0u, "dirty LED runs at 16 ms");
    st.led_dirty = false;
    due = main_sched_poll(&s, 2048u, &st);
    CHECK((due & MAIN_DUE_LED) == 0u, "idle LED waits at +32 ms");
    due = main_sched_poll(&s, 2049u, &st);
    CHECK((due & MAIN_DUE_LED) != 0u, "idle LED runs at +33 ms");

    /* Idle UI_BUILD is 100 ms, dirty UI_BUILD is 16 ms. */
    main_sched_init(&s, 3000u);
    due = main_sched_poll(&s, 3050u, &st);
    CHECK((due & MAIN_DUE_UI_BUILD) == 0u, "idle UI_BUILD waits at +50 ms");
    main_sched_init(&s, 3000u);
    st.ui_dirty = true;
    due = main_sched_poll(&s, 3016u, &st);
    CHECK((due & MAIN_DUE_UI_BUILD) != 0u, "dirty UI_BUILD runs at +16 ms");
    st.ui_dirty = false;
    due = main_sched_poll(&s, 3115u, &st);
    CHECK((due & MAIN_DUE_UI_BUILD) == 0u, "idle UI_BUILD waits at +99 ms");
    /* At 3116, LED (last_led_ms=3000) is also due, so LED runs first then UI_BUILD. */
    due = main_sched_poll(&s, 3116u, &st);
    if (due & MAIN_DUE_LED) due = main_sched_poll(&s, 3116u, &st);
    CHECK((due & MAIN_DUE_UI_BUILD) != 0u, "idle UI_BUILD runs at +100 ms");
}

static void test_ui_streaming_preempts_heavy_tasks(void)
{
    main_sched_t s;
    main_sched_state_t st = { 0 };
    uint32_t due;

    main_sched_init(&s, 4000u);
    st.ui_streaming = true;
    st.ui_dirty = true;
    st.led_dirty = true;

    /* Even 1000 ms later, while streaming is active, ONLY UI_CHUNK + fast I/O run. */
    due = main_sched_poll(&s, 5000u, &st);
    CHECK((due & MAIN_DUE_INPUT) != 0u, "input keeps running during stream");
    CHECK((due & MAIN_DUE_UI_CHUNK) != 0u, "UI_CHUNK runs while streaming");
    CHECK((due & (MAIN_DUE_LED | MAIN_DUE_UI_BUILD |
                  MAIN_DUE_TELEM | MAIN_DUE_BG)) == 0u,
          "other heavy tasks defer while ui_streaming is active");
    CHECK(heavy_count(due) == 1, "only UI_CHUNK runs as heavy task");
}

static void test_bg_yield_and_starvation_cap(void)
{
    main_sched_t s;
    main_sched_state_t st = { 0 };
    uint32_t due;

    main_sched_init(&s, 10000u);
    /* Advance LED/UI/TELEM timestamps past BG so BG isn't masked by them. */
    st.bg_active = true;
    st.input_busy = true;

    /* Burn off LED/UI/TELEM if needed by testing inside [10000..10050] when
     * input is busy. Note at 10010, LED (33ms), UI (100ms), TELEM (500ms) aren't due. */
    due = main_sched_poll(&s, 10010u, &st);
    CHECK((due & MAIN_DUE_BG) == 0u,
          "active BG yields at +10 ms when input_busy");

    /* Drop input_busy at +12 ms: active BG runs immediately (>=10 ms elapsed). */
    st.input_busy = false;
    due = main_sched_poll(&s, 10012u, &st);
    CHECK((due & MAIN_DUE_BG) != 0u,
          "active BG runs once input_busy clears after >=10 ms");

    /* Hold input_busy continuously; advance LED/UI timestamps at 10045 first. */
    main_sched_init(&s, 20000u);
    due = main_sched_poll(&s, 20049u, &st);
    /* First clear LED if it fired at 20049. */
    while (due & (MAIN_DUE_LED | MAIN_DUE_UI_BUILD | MAIN_DUE_TELEM)) {
        due = main_sched_poll(&s, 20049u, &st);
    }
    /* Now at t=20062 reset again so only BG is pending in the 50 ms window: */
    main_sched_init(&s, 30000u);
    st.input_busy = true;
    st.bg_active = true;
    /* Keep LED & UI timestamps fresh so they don't preempt BG at t=30050. */
    s.last_led_ms = 30040u;
    s.last_ui_ms = 30040u;
    s.last_telem_ms = 30040u;
    due = main_sched_poll(&s, 30049u, &st);
    CHECK((due & MAIN_DUE_BG) == 0u,
          "BG still yields at +49 ms under continuous input");
    due = main_sched_poll(&s, 30050u, &st);
    CHECK((due & MAIN_DUE_BG) != 0u,
          "BG anti-starvation cap forces execution at +50 ms despite input_busy");
}

static void test_uint32_wraparound(void)
{
    main_sched_t s;
    main_sched_state_t st = { 0 };
    uint32_t t0 = 0xFFFFFFF0u; /* 16 ms before UINT32_MAX wrap */
    uint32_t due;

    main_sched_init(&s, t0);

    /* +1 ms wraps across 0 cleanly? Wait: 0xFFFFFFF0 + 16 = 0. */
    due = main_sched_poll(&s, 0xFFFFFFFFu, &st);
    CHECK((due & MAIN_DUE_USB) != 0u, "usb triggers before wrap");
    CHECK((due & MAIN_DUE_HOUSEKEEP) != 0u, "housekeep (+15 ms) before wrap");
    CHECK((due & MAIN_DUE_LED) == 0u, "led waits across wrap (+15 ms)");

    /* Cross 0 to 0x00000010 (+32 ms total): LED still waits. */
    due = main_sched_poll(&s, 0x00000010u, &st);
    CHECK((due & MAIN_DUE_USB) != 0u, "usb runs across wrap");
    CHECK((due & MAIN_DUE_MIRROR) != 0u, "mirror runs across wrap (+32 ms)");
    CHECK((due & MAIN_DUE_LED) == 0u, "led still waits at +32 ms across wrap");

    /* +33 ms across wrap (0x00000011u): LED triggers cleanly! */
    due = main_sched_poll(&s, 0x00000011u, &st);
    CHECK((due & MAIN_DUE_LED) != 0u, "led runs at exact +33 ms across wrap");

    /* UI build +100 ms across wrap (0xFFFFFFF0 + 100 = 0x00000054). */
    due = main_sched_poll(&s, 0x00000054u, &st);
    if (due & MAIN_DUE_LED) due = main_sched_poll(&s, 0x00000054u, &st);
    CHECK((due & MAIN_DUE_UI_BUILD) != 0u, "ui_build runs at +100 ms across wrap");
}

static void test_led_never_starves_ui_under_load(void)
{
    main_sched_t s;
    main_sched_state_t st = { 0 };
    uint32_t t = 50000u;
    int saw_led = 0, saw_ui = 0;

    main_sched_init(&s, t);
    st.led_dirty = true;
    st.ui_dirty = true;

    /* Simulate slow 40 ms main-loop passes: both LED (16 ms) and UI_BUILD
     * (16 ms) are due on every single pass.  Neither may starve the other. */
    for (int i = 0; i < 6; i++) {
        uint32_t due;
        t += 40u;
        due = main_sched_poll(&s, t, &st);
        if (due & MAIN_DUE_LED) saw_led++;
        if (due & MAIN_DUE_UI_BUILD) saw_ui++;
    }
    CHECK(saw_led >= 2, "LED keeps updating under slow loop");
    CHECK(saw_ui >= 2, "UI_BUILD is not starved by LED under slow loop");
}

static void test_playing_cadence_and_ui_retry(void)
{
    main_sched_t s;
    main_sched_state_t st = { 0 };
    uint32_t due;

    /* Playing cadence: UI_BUILD runs every 33 ms (~30 Hz), not 100 ms. */
    main_sched_init(&s, 60000u);
    st.ui_play = true;
    due = main_sched_poll(&s, 60032u, &st);
    CHECK((due & MAIN_DUE_UI_BUILD) == 0u, "playing UI_BUILD waits at +32 ms");
    /* At +33 ms LED is also due on the first tie, then UI_BUILD runs on the
     * next pass at the same timestamp. */
    due = main_sched_poll(&s, 60033u, &st);
    if (due & MAIN_DUE_LED) due = main_sched_poll(&s, 60033u, &st);
    CHECK((due & MAIN_DUE_UI_BUILD) != 0u, "playing UI_BUILD runs at +33 ms");

    /* Prompt VSYNC retry: ui_retry runs at +4 ms regardless of ui_play/idle. */
    main_sched_init(&s, 70000u);
    st.ui_play = false;
    st.ui_dirty = false;
    st.ui_retry = true;
    due = main_sched_poll(&s, 70003u, &st);
    CHECK((due & MAIN_DUE_UI_BUILD) == 0u, "ui_retry waits at +3 ms");
    due = main_sched_poll(&s, 70004u, &st);
    CHECK((due & MAIN_DUE_UI_BUILD) != 0u, "ui_retry runs at +4 ms");

    /* Sustained 1 s simulation while playing with dirty project (bg_active=false,
     * ui_play=true): UI_BUILD ~30 Hz, LED ~30 Hz, BG ~20 Hz (not 9 Hz / 99 Hz). */
    main_sched_init(&s, 80000u);
    st.ui_play = true;
    st.ui_retry = false;
    st.ui_dirty = false;
    st.led_dirty = false;
    st.bg_active = false;
    {
        int ui_n = 0, led_n = 0, bg_n = 0;

        for (uint32_t ms = 1u; ms <= 1000u; ms++) {
            due = main_sched_poll(&s, 80000u + ms, &st);
            if (due & MAIN_DUE_UI_BUILD) ui_n++;
            if (due & MAIN_DUE_LED) led_n++;
            if (due & MAIN_DUE_BG) bg_n++;
        }
        CHECK(ui_n >= 28 && ui_n <= 32, "playing UI_BUILD sustains ~30 Hz");
        CHECK(led_n >= 28 && led_n <= 32, "playing LED sustains ~30 Hz");
        CHECK(bg_n >= 18 && bg_n <= 22, "idle BG stays ~20 Hz while dirty");
    }
}

int main(void)
{
    test_cadence_and_single_heavy_cap();
    test_dirty_vs_idle_cadences();
    test_ui_streaming_preempts_heavy_tasks();
    test_bg_yield_and_starvation_cap();
    test_uint32_wraparound();
    test_led_never_starves_ui_under_load();
    test_playing_cadence_and_ui_retry();
    printf("test_main_sched: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
