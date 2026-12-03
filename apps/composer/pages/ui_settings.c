/* Settings store: the MIDI backend block, the persisted UI preferences and
 * the system services the five settings pages (ui_settings_pages.c) use.
 *
 * The current layout retired the old single SETTINGS screen (eight pages, Shift+View)
 * and split it into R1 MIDI, R2 SYNC, R3 RECORD SETUP, R4 DISPLAY and R5
 * SYSTEM in column 18.  This file holds no screen: no draw, no page tables,
 * no row navigation.  Every saved field keeps its old home and clamping.
 */

#include "ui_settings.h"
#include "rt/tempo.h"

#include "midi_io.h"
#include "seq/harmony/scales.h"

#include <string.h>

typedef struct {
    ui_settings_tempo_fn tempo_sink;
    void *sink_user;
    ui_settings_sys_ops_t sys;
    void *sys_user;
    uint8_t sd_valid;
    int32_t sd_kb;
} settings_state_t;

typedef struct {
    uint8_t inited;
    uint8_t screen_brt;          /* 10..100 */
    uint8_t led_brt;             /* 10..100 */
    uint8_t autosave;            /* 0 or 1 */
    uint8_t step_view;           /* STEP default view: 0 LANES, 1 PIANO */
} settings_prefs_t;

#if defined(__arm__)
static settings_state_t s_st __attribute__((section(".sdram_bss"), aligned(8)));
static settings_prefs_t s_prefs __attribute__((section(".sdram_bss"), aligned(4)));
#else
static settings_state_t s_st;
static settings_prefs_t s_prefs;
#endif

static void ensure_prefs(void);

#ifdef SIM_BUILD
/* Simulator test harness only: the persisted preferences for a snapshot. */
const void *ui_settings_sim_state(size_t *n)
{
    ensure_prefs();
    if (n) *n = sizeof s_prefs;
    return &s_prefs;
}
#endif

static midi_io_settings_t *set(void)
{
    return midi_io_settings();
}

static __attribute__((noinline)) void ensure_prefs(void)
{
    if (s_prefs.inited) return;
    s_prefs.inited = 1u;
    s_prefs.screen_brt = 100u;
    s_prefs.led_brt = 100u;
    s_prefs.autosave = 1u;
    s_prefs.step_view = 0u;
}

void ui_settings_notify_prefs(void)
{
    ensure_prefs();
    if (s_st.sys.apply_prefs)
        s_st.sys.apply_prefs(s_st.sys_user, s_prefs.screen_brt, s_prefs.led_brt);
}

void ui_settings_notify_scale(const ui_ctx_t *c)
{
    if (c && c->p && s_st.sys.set_scale)
        s_st.sys.set_scale(s_st.sys_user, c->p->scale_root, c->p->scale_type);
}

int ui_settings_screen_brt(void) { ensure_prefs(); return (int)s_prefs.screen_brt; }
void ui_settings_set_screen_brt(int pct)
{
    ensure_prefs();
    s_prefs.screen_brt = (uint8_t)ui_mode_clamp(pct, 10, 100);
    ui_settings_notify_prefs();
}

int ui_settings_led_brt(void) { ensure_prefs(); return (int)s_prefs.led_brt; }
void ui_settings_set_led_brt(int pct)
{
    ensure_prefs();
    s_prefs.led_brt = (uint8_t)ui_mode_clamp(pct, 10, 100);
    ui_settings_notify_prefs();
}

int ui_settings_autosave(void) { ensure_prefs(); return s_prefs.autosave != 0u; }
void ui_settings_set_autosave(int on) { ensure_prefs(); s_prefs.autosave = (uint8_t)(on != 0); }

int ui_settings_step_view(void) { ensure_prefs(); return (int)s_prefs.step_view; }
void ui_settings_set_step_view(int view)
{
    ensure_prefs();
    s_prefs.step_view = (uint8_t)(view == 1 ? 1u : 0u);
}

size_t ui_settings_pack(void *buf, size_t cap)
{
    uint8_t *p = (uint8_t *)buf;

    ensure_prefs();
    if (!p || cap < 5u) return 0u;
    p[0] = 0u;                   /* retired knob touch: kept for the layout */
    p[1] = s_prefs.screen_brt;
    p[2] = s_prefs.led_brt;
    p[3] = 0u;                   /* retired pad curve: kept for the layout */
    p[4] = s_prefs.autosave ? 1u : 0u;
    if (cap < 6u) return 5u;
    p[5] = s_prefs.step_view;    /* 2026-12-03: STEP default view */
    return 6u;
}

int ui_settings_unpack(const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;

    ensure_prefs();
    if (!p || len < 1u) return -1;
    /* p[0] was the knob-touch flag; it is retired and ignored. */
    if (len >= 5u) {
        s_prefs.screen_brt = (uint8_t)ui_mode_clamp((int)p[1], 10, 100);
        s_prefs.led_brt = (uint8_t)ui_mode_clamp((int)p[2], 10, 100);
        s_prefs.autosave = (uint8_t)(p[4] != 0u);
        s_prefs.step_view = (uint8_t)(len >= 6u && p[5] == 1u ? 1u : 0u);
        ui_settings_notify_prefs();
    }
    return 0;
}

void ui_settings_set_sink(ui_settings_tempo_fn tempo, void *user)
{
    s_st.tempo_sink = tempo;
    s_st.sink_user = user;
}

void ui_settings_set_sys_ops(const ui_settings_sys_ops_t *ops, void *user)
{
    if (ops) s_st.sys = *ops;
    else memset(&s_st.sys, 0, sizeof s_st.sys);
    s_st.sys_user = user;
    s_st.sd_valid = 0u;
}

void ui_settings_reset(void)
{
    ui_settings_tempo_fn tempo = s_st.tempo_sink;
    void *sink_user = s_st.sink_user;
    ui_settings_sys_ops_t sys = s_st.sys;
    void *sys_user = s_st.sys_user;

    memset(&s_st, 0, sizeof s_st);
    s_st.tempo_sink = tempo;
    s_st.sink_user = sink_user;
    s_st.sys = sys;
    s_st.sys_user = sys_user;
    s_prefs.inited = 1u;
    s_prefs.screen_brt = 100u;
    s_prefs.led_brt = 100u;
    s_prefs.autosave = 1u;
    s_prefs.step_view = 0u;
}

/* ------------------------------------------------------------ services --- */

void ui_settings_set_tempo(ui_ctx_t *c, float bpm)
{
    bpm = moth_tempo_clamp(bpm);
    if (c && c->p) c->p->tempo = bpm;
    if (s_st.tempo_sink) s_st.tempo_sink(s_st.sink_user, bpm);
}

int ui_settings_tempo_editable(const ui_ctx_t *c)
{
    const midi_io_settings_t *s = set();

    (void)c;
    return s && s->clock_src == MIDI_IO_SRC_INT;
}

int32_t ui_settings_sd_free_kb(void)
{
    if (!s_st.sd_valid) {
        s_st.sd_kb = s_st.sys.sd_free_kb ? s_st.sys.sd_free_kb(s_st.sys_user) : -1;
        s_st.sd_valid = 1u;
    }
    return s_st.sd_kb;
}

void ui_settings_sample_mem(uint32_t *used_kb, uint32_t *total_kb)
{
    if (s_st.sys.sample_mem) s_st.sys.sample_mem(s_st.sys_user, used_kb, total_kb);
    else {
        if (used_kb) *used_kb = 0u;
        if (total_kb) *total_kb = 0u;
    }
}

uint32_t ui_settings_build_id(void)
{
    return s_st.sys.build_id ? s_st.sys.build_id(s_st.sys_user) : 0u;
}

uint32_t ui_settings_loop_max_ms(void)
{
    return s_st.sys.loop_max_ms ? s_st.sys.loop_max_ms(s_st.sys_user) : 0u;
}

const char *ui_settings_loop_op(void)
{
    return s_st.sys.loop_op ? s_st.sys.loop_op(s_st.sys_user) : "IDLE";
}

static uint8_t default_scale_type(void)
{
    int i = seq_scale_type_find("chromatic");

    return (uint8_t)(i >= 0 ? i : 0);
}

void ui_settings_factory_reset(ui_ctx_t *c)
{
    midi_io_settings_t *s = set();

    s_st.sd_valid = 0u;
    if (s) midi_io_settings_default(s);
    s_prefs.inited = 0u;
    ensure_prefs();
    if (c && c->p) {
        c->p->metronome_level = 60u;
        c->p->scale_root = 0u;
        c->p->scale_type = default_scale_type();
        ui_settings_set_tempo(c, 120.0f);
        ui_settings_notify_scale(c);
    }
    ui_settings_notify_prefs();
    if (s_st.sys.factory_reset) s_st.sys.factory_reset(s_st.sys_user);
}

int ui_settings_fw_scan(char names[][24], char paths[][32], int cap,
                        const char **dir_out)
{
    if (!s_st.sys.fw_scan) return -1;
    return s_st.sys.fw_scan(s_st.sys_user, names, paths, cap, dir_out);
}

int ui_settings_fw_stage(const char *path, char *summary, size_t sum_cap,
                         char *err_out, size_t err_cap)
{
    if (!s_st.sys.fw_stage) return -1;
    return s_st.sys.fw_stage(s_st.sys_user, path, summary, sum_cap,
                             err_out, err_cap);
}

int ui_settings_fw_flash(void)
{
    if (!s_st.sys.fw_flash) return -1;
    return s_st.sys.fw_flash(s_st.sys_user);
}
