#ifndef COMPOSER_UI_SETTINGS_H
#define COMPOSER_UI_SETTINGS_H

/* Settings store (MIDI clock/ports, UI preferences, system defaults).
 *
 * The current layout splits the old single SETTINGS screen into five pages, each on
 * its own pad in column 18 (R1 MIDI, R2 SYNC, R3 RECORD SETUP, R4 DISPLAY,
 * R5 SYSTEM).  The pages live in ui_settings_pages.c; this file is the one
 * store they write:
 *
 *   - MIDI clock/port/channel settings live in `midi_io_settings()` and are
 *     edited in place (same backend block as before).
 *   - User UI preferences (screen/LED brightness, autosave) live in SDRAM
 *     and persist in the project's P2UI chunk (5 bytes; bytes 0 and 3 are
 *     retired and kept for layout compatibility with older files).
 *   - System defaults (metro level, default root/scale) live on the project;
 *     read-only information and the push-confirmed factory reset are
 *     services the app installs through ui_settings_sys_ops_t.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "ui_mode.h"

/* Field ids.  One flat list, like the old screen, but the pages are separate:
 * a row only ever names a field its own page shows. */
enum {
    UI_SET_CLOCK = 0,
    UI_SET_CLK_USB,
    UI_SET_CLK_DIN,
    UI_SET_TRANSPORT,
    UI_SET_TEMPO,

    UI_SET_METRO_LVL,
    UI_SET_METRO_PLAY,
    UI_SET_METRO_REC,
    UI_SET_COUNT_IN,
    UI_SET_REC_QUANT,

    UI_SET_SCREEN_BRT,
    UI_SET_LED_BRT,
    UI_SET_STEP_VIEW,             /* STEP default view: LANES / PIANO */

    UI_SET_DEF_ROOT,
    UI_SET_DEF_SCALE,
    UI_SET_AUTOSAVE,
    UI_SET_SD_FREE,
    UI_SET_SAMPLE_MEM,
    UI_SET_VERSION,
    UI_SET_LOOP_MAX,
    UI_SET_FACTORY_RESET,
    UI_SET_FW_UPDATE,

    UI_SET_TRACK_OUT,             /* selected track (c->track) */
    UI_SET_TRACK_IN,
    UI_SET_ITEM_COUNT
};

typedef struct {
    void (*apply_prefs)(void *user, int screen_brt, int led_brt);
    void (*set_scale)(void *user, int root, int scale_type);
    int32_t (*sd_free_kb)(void *user);     /* < 0 when no SD card is ready */
    void (*sample_mem)(void *user, uint32_t *used_kb, uint32_t *total_kb);
    uint32_t (*build_id)(void *user);
    uint32_t (*loop_max_ms)(void *user);
    const char *(*loop_op)(void *user);
    void (*factory_reset)(void *user);
    int  (*fw_scan)(void *user, char names[][24], char paths[][32],
                    int cap, const char **dir_out);
    int  (*fw_stage)(void *user, const char *path,
                     char *summary, size_t sum_cap,
                     char *err_out, size_t err_cap);
    int  (*fw_flash)(void *user);
} ui_settings_sys_ops_t;

/* The app installs this to push the new tempo into the sequencer.  Optional:
 * without it the pages still write the project's tempo. */
typedef void (*ui_settings_tempo_fn)(void *user, float bpm);
void ui_settings_set_sink(ui_settings_tempo_fn tempo, void *user);
void ui_settings_set_sys_ops(const ui_settings_sys_ops_t *ops, void *user);

/* Restores the store to its boot state; the installed sinks survive. */
void ui_settings_reset(void);

/* Services the five pages share with the frame. */
void ui_settings_set_tempo(ui_ctx_t *c, float bpm);
int ui_settings_tempo_editable(const ui_ctx_t *c);
void ui_settings_notify_prefs(void);
void ui_settings_notify_scale(const ui_ctx_t *c);
int32_t ui_settings_sd_free_kb(void);
void ui_settings_sample_mem(uint32_t *used_kb, uint32_t *total_kb);
uint32_t ui_settings_build_id(void);
uint32_t ui_settings_loop_max_ms(void);
const char *ui_settings_loop_op(void);
void ui_settings_factory_reset(ui_ctx_t *c);
int  ui_settings_fw_scan(char names[][24], char paths[][32], int cap,
                         const char **dir_out);
int  ui_settings_fw_stage(const char *path, char *summary, size_t sum_cap,
                          char *err_out, size_t err_cap);
int  ui_settings_fw_flash(void);

/* Persisted UI prefs + pad velocity curve mapping. */
int ui_settings_screen_brt(void);
void ui_settings_set_screen_brt(int pct);
int ui_settings_led_brt(void);
void ui_settings_set_led_brt(int pct);
int ui_settings_autosave(void);
void ui_settings_set_autosave(int on);
/* STEP default view for tracks not toggled with Shift+VIEW: 0 LANES, 1 PIANO. */
int ui_settings_step_view(void);
void ui_settings_set_step_view(int view);

/* Pack/unpack P2UI payload (6 bytes, 5 before STEP VIEW; accepts 1-byte v1 files, where the byte
 * was the retired knob-touch flag). */
size_t ui_settings_pack(void *buf, size_t cap);
int ui_settings_unpack(const void *buf, size_t len);

#ifdef SIM_BUILD
/* Simulator test harness only: the persisted preference block. */
const void *ui_settings_sim_state(size_t *n);
#endif

/* Non-zero while a settings choice list or firmware-update modal is open. */
int ui_settings_modal_open(void);

/* R1 MIDI: per-track OUT/IN channels.  The grid is the map (row 0 = OUT,
 * row 1 = IN, pad colour = channel); the two dials edit the selected track. */
void ui_midi_enter(ui_ctx_t *c);
void ui_midi_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_midi_button(ui_ctx_t *c, int btn, bool down);
void ui_midi_encoder(ui_ctx_t *c, int delta);
void ui_midi_draw(ui_ctx_t *c);
void ui_midi_leds(ui_ctx_t *c, uint8_t led[8][16]);
int  ui_midi_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_midi_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

/* R2 SYNC: clock source, clock out USB/DIN, start/stop send, tempo. */
void ui_sync_enter(ui_ctx_t *c);
void ui_sync_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_sync_button(ui_ctx_t *c, int btn, bool down);
void ui_sync_encoder(ui_ctx_t *c, int delta);
void ui_sync_draw(ui_ctx_t *c);
void ui_sync_leds(ui_ctx_t *c, uint8_t led[8][16]);
int  ui_sync_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_sync_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

/* R3 RECORD SETUP: click play/rec + level, count-in, input quantise. */
void ui_recsetup_enter(ui_ctx_t *c);
void ui_recsetup_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_recsetup_button(ui_ctx_t *c, int btn, bool down);
void ui_recsetup_encoder(ui_ctx_t *c, int delta);
void ui_recsetup_draw(ui_ctx_t *c);
void ui_recsetup_leds(ui_ctx_t *c, uint8_t led[8][16]);
int  ui_recsetup_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_recsetup_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

/* R4 DISPLAY: screen/LED brightness. */
void ui_display_enter(ui_ctx_t *c);
void ui_display_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_display_button(ui_ctx_t *c, int btn, bool down);
void ui_display_encoder(ui_ctx_t *c, int delta);
void ui_display_draw(ui_ctx_t *c);
void ui_display_leds(ui_ctx_t *c, uint8_t led[8][16]);
int  ui_display_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_display_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

/* R5 SYSTEM: defaults, information and the push-confirmed factory reset. */
void ui_system_enter(ui_ctx_t *c);
void ui_system_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_system_button(ui_ctx_t *c, int btn, bool down);
void ui_system_encoder(ui_ctx_t *c, int delta);
void ui_system_draw(ui_ctx_t *c);
void ui_system_leds(ui_ctx_t *c, uint8_t led[8][16]);
int  ui_system_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_system_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

#endif /* COMPOSER_UI_SETTINGS_H */
