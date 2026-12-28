/* Host tests for external MIDI receive/dispatch (midi_poll_all and
 * midi_io_service in apps/composer/core/app_input.c) linked with the real
 * apps/composer/core/midi_io.c. */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "composer_internal.h"
#include "midi_io.h"
#include "model/autom.h"
#include "mod_view.h"
#include "seq/mod/mod.h"
#include "step_lane.h"
#include "ui_cmd.h"
#include "ui_mod.h"

static int s_checks, s_fails;
#define CHECK(cond, msg) do { \
    s_checks++; \
    if (!(cond)) { s_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg)); } \
} while (0)

/* ---- globals expected by app_input.c and linked modules ----------------- */

seq_la_t g_la;
engine_t g_engine;
u1_choice_state_t g_u1_choice;
bt_value_takeover_t g_bt_takeover;
play_t g_play;
fx_t g_fx;
autom_win_t g_autom_win;
cmd_ring_t g_cmd;
cmd_ring_t g_seq_cmd;
uint32_t g_seq_sent;
fat32_t g_fs;
composer_ui_state_t g_u1;
ui_ctx_t g_ui_ctx;
ui_dl_t g_ui_dl;
proj_lane_t g_u4_lane_clip;
proj_pattern_t g_u3_tmp_pat;
u3_live_note_t g_u3_live_notes[32];

int g_track;
int g_playing;
int g_shift;
int g_shift_down;
int g_shift_used;
uint32_t g_shift_ms;
uint32_t g_ui_sent_sig;
char g_status[40];
const char *g_loop_op = "IDLE";
const char *g_loop_max_op = "IDLE";
uint32_t g_loop_last, g_loop_max, g_loop_sum;
uint8_t g_proj_dirty;
uint32_t g_proj_edit_gen;
char g_proj_path[32] = "COMPOSER.SYN";
uint8_t g_project[PROJECT_CAP];
uint32_t g_loop_ms;
int g_u1_master_overlay;
uint8_t g_u1_mod_overlay;
uint8_t g_u1_project_overlay;
uint8_t g_u1_shift_map_block;
uint8_t g_u1_key_held[2];
uint32_t g_u1_key_ms[2];
uint32_t g_u1_key_rep_ms[2];
int8_t g_u1_hl_knob;
uint8_t g_u1_hl_knob_shift;
ui_knob_slot_t g_u1_knob_slots[15];
uint8_t g_u1_trk_comp_amt[PROJ_TRACKS];
float g_u1_trk_base_vol[16];
uint8_t g_u1_cue_level;
float g_u1_knob_pos[2][15];
uint8_t g_u1_knob_caught[2][15];
uint16_t g_u2_drum_mute[16];
uint32_t g_u3_next_group_id;
uint32_t g_u4_gen_seed = 1u;
uint32_t g_u3_toast_gen;
uint32_t g_u3_rng;
uint32_t g_u3_rec_pass_id;
uint32_t g_u3_count_in_next_ms;
uint32_t g_tap_ms[4];
uint8_t g_tap_n;
int g_step_held, g_step_page;
uint16_t g_step_grid[8];
volatile uint32_t g_audio_block;
volatile uint32_t g_drops;
uint32_t g_ui_sig;
uint32_t g_ui_sig_extra;
int g_ui_page;
int g_ui_ok;
uint32_t g_ui_sig_misc;
proj_project_t *g_ui_last_proj;
int g_fx_bypass;
volatile float g_master;
uint32_t g_bt_takeover_gen;
uint32_t hal_build_id;
int g_fx_follow_track = -1;

/* ---- fake MIDI ports, clock, and side-effect logs ----------------------- */

#define QCAP 128
static struct {
    midi_msg_t msg[QCAP];
    int head, tail;
    uint32_t last_clock_us;
} s_rx[2];

static struct { int port; midi_msg_t m; } s_tx[256];
static int s_tx_n;

static uint64_t s_now_us;

static struct { int track, note, vel, on; } s_notes[256];
static int s_notes_n;

static struct { int track, note, vel, on; } s_rec_notes[256];
static int s_rec_notes_n;

static struct { uint8_t type, scope; uint16_t a, b; float v; } s_scmd[256];
static int s_scmd_n;

static struct { int track; uint8_t domain; float v; } s_fx[256];
static int s_fx_n;

static int s_aud_all_calls;
static int s_aud_one_calls;
static int s_aud_one_last;
static int s_rec_start_calls;
static int s_rec_stop_calls;
static int s_save_calls;

static void rx_push(enum midi_port p, const midi_msg_t *m)
{
    int idx = (p == MIDI_PORT_USB) ? 0 : 1;
    if (s_rx[idx].tail < QCAP) s_rx[idx].msg[s_rx[idx].tail++] = *m;
}

uint64_t hal_micros(void) { return s_now_us; }
uint32_t hal_millis(void) { return (uint32_t)(s_now_us / 1000u); }

uint32_t midi_port_last_clock_us(enum midi_port p)
{
    return s_rx[(p == MIDI_PORT_USB) ? 0 : 1].last_clock_us;
}

int midi_poll(enum midi_port p, midi_msg_t *out)
{
    int idx = (p == MIDI_PORT_USB) ? 0 : 1;
    if (s_rx[idx].head >= s_rx[idx].tail) return 0;
    *out = s_rx[idx].msg[s_rx[idx].head++];
    return 1;
}

int midi_send(enum midi_port p, const midi_msg_t *m)
{
    if (s_tx_n < 256) {
        s_tx[s_tx_n].port = (p == MIDI_PORT_USB) ? MIDI_IO_PORT_USB : MIDI_IO_PORT_DIN;
        s_tx[s_tx_n].m = *m;
        s_tx_n++;
    }
    return 0;
}

void push_note(int track, int note, int vel, int on)
{
    if (s_notes_n < 256) {
        s_notes[s_notes_n].track = track;
        s_notes[s_notes_n].note = note;
        s_notes[s_notes_n].vel = vel;
        s_notes[s_notes_n].on = on;
        s_notes_n++;
    }
}

void u3_record_note_input(int tr, int note, int vel, int on)
{
    if (s_rec_notes_n < 256) {
        s_rec_notes[s_rec_notes_n].track = tr;
        s_rec_notes[s_rec_notes_n].note = note;
        s_rec_notes[s_rec_notes_n].vel = vel;
        s_rec_notes[s_rec_notes_n].on = on;
        s_rec_notes_n++;
    }
}

int seq_cmd_push(uint8_t type, uint8_t scope, uint16_t a, uint16_t b, float v)
{
    if (s_scmd_n < 256) {
        s_scmd[s_scmd_n].type = type;
        s_scmd[s_scmd_n].scope = scope;
        s_scmd[s_scmd_n].a = a;
        s_scmd[s_scmd_n].b = b;
        s_scmd[s_scmd_n].v = v;
        s_scmd_n++;
    }
    return 0;
}

void u1_push_fx_domain(int track, uint8_t domain, float v)
{
    if (s_fx_n < 256) {
        s_fx[s_fx_n].track = track;
        s_fx[s_fx_n].domain = domain;
        s_fx[s_fx_n].v = v;
        s_fx_n++;
    }
}

void u1_apply_track_audibility(void) { s_aud_all_calls++; }
void u1_apply_track_audibility_one(int track)
{
    s_aud_one_calls++;
    s_aud_one_last = track;
}

void u3_start_live_rec_pass(void)
{
    s_rec_start_calls++;
    g_u1.rec_recording = 1;
}

void u3_stop_live_rec_pass(void)
{
    s_rec_stop_calls++;
    g_u1.rec_recording = 0;
}

/* ---- board stubs not under test ----------------------------------------- */

proj_pattern_t *u2_active_pattern(int track)
{
    proj_track_t *t = proj_track(proj_get(), track);
    return t ? &t->pattern[t->active] : NULL;
}

void composer_pendsv_kick(void) {}
void usb_syslog_handle_sysex(const uint8_t *data, size_t len) { (void)data; (void)len; }
int save_project(void) { s_save_calls++; return 0; }
void u3_toast(const char *h, const char *d) { (void)h; (void)d; }
void u3_push_undo_pat(int t, const proj_pattern_t *b, uint32_t g, const char *l)
{ (void)t; (void)b; (void)g; (void)l; }
void u3_apply_undo_redo(int is_redo) { (void)is_redo; }
int hal_sd_ready(void) { return 0; }
int hal_sd_read_block(uint32_t lba, void *buf) { (void)lba; (void)buf; return -1; }
int hal_keypad_poll(void) { return 0; }
void hal_leds_brightness(uint8_t b) { (void)b; }
void led_frame_invalidate(void) {}
int track_type(void) { return 0; }
void u2_request_pat_sync(int track) { (void)track; }
void seq_cmd_push_extra(void) {}
void master_set(float v) { (void)v; }
void push_param(int track, int id, float v) { (void)track; (void)id; (void)v; }
void load_demo(void) {}
int load_project_runtime(void) { return 0; }
void u1_commit_staged_mutes(void) {}
void u1_release_all_held_pads(void) {}
void u1_sync_project_state(void) {}
void u1_refresh_knob_catch(void) {}
void u1_encoder_takeover(int cell) { (void)cell; }
void u1_apply_knob_turn(int k, int sh, int d, int f, int g, float v)
{ (void)k; (void)sh; (void)d; (void)f; (void)g; (void)v; }
void ui_fxpage_enter(ui_ctx_t *c) { (void)c; }
void ui_fxpage_follow_track(ui_ctx_t *c, int t) { (void)c; (void)t; }
void ui_fxpage_back(ui_ctx_t *c) { (void)c; }
int ui_fxpage_clear(ui_ctx_t *c) { (void)c; return 0; }
int ui_sound_page_count(const ui_ctx_t *c) { (void)c; return 3; }
int ui_sound_engine_chosen(int t) { (void)t; return 1; }
int ui_sound_preset_chosen(int t) { (void)t; return 1; }
int ui_sound_is_preset_page(const ui_ctx_t *c) { (void)c; return 0; }
int ui_sound_choice_open(void) { return 0; }
int ui_sample_rack_page(const ui_ctx_t *c) { (void)c; return 0; }
int ui_sample_rack_mode(void) { return UI_RACK_RACK; }
void ui_sound_leave_choice(ui_ctx_t *c) { (void)c; }
int u1_core_knobs(void) { return 0; }
int ui_sound_first_cell(const ui_ctx_t *c, int b) { (void)c; (void)b; return 0; }
int u1_knob_mode_turn(int k, int d, int sh) { (void)k; (void)d; (void)sh; return 0; }
void u1_knob_mode_slots(int sh, ui_knob_slot_t out[15]) { (void)sh; (void)out; }
float u1_knob_current_norm(int k, int sh) { (void)k; (void)sh; return 0.0f; }
float u1_clamp01(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }
void u3_record_autom(int tr, int k, uint16_t a, float n) { (void)tr; (void)k; (void)a; (void)n; }
void u3_start_transport_or_count_in(void) {}
void ui_backend_hal_set_brightness(int b) { (void)b; }
bool ui_textentry_active(void) { return false; }
void ui_textentry_close(void) {}
void ui_textentry_draw(ui_ctx_t *c) { (void)c; }
void ui_textentry_encoder(ui_ctx_t *c, int d) { (void)c; (void)d; }
void ui_textentry_pad(ui_ctx_t *c, int r, int col, int v, bool dn)
{ (void)c; (void)r; (void)col; (void)v; (void)dn; }
void ui_textentry_button(ui_ctx_t *c, int b, bool dn) { (void)c; (void)b; (void)dn; }
void ui_textentry_leds(ui_ctx_t *c, uint8_t led[8][16]) { (void)c; (void)led; }
void ui_textentry_open(const char *t, const char *i, int m,
                       ui_textentry_charset_t ch, ui_textentry_done_fn fn, void *u)
{ (void)t; (void)i; (void)m; (void)ch; (void)fn; (void)u; }
void ui_textentry_set_validator(ui_textentry_exists_fn fn, void *u, const char *s)
{ (void)fn; (void)u; (void)s; }
void ui_session_enter(ui_ctx_t *c) { (void)c; }
void ui_session_pad(ui_ctx_t *c, int r, int col, int v, bool d)
{ (void)c; (void)r; (void)col; (void)v; (void)d; }
void ui_session_button(ui_ctx_t *c, int b, bool d) { (void)c; (void)b; (void)d; }
void ui_session_encoder(ui_ctx_t *c, int d) { (void)c; (void)d; }
void ui_session_draw(ui_ctx_t *c) { (void)c; }
void ui_session_leds(ui_ctx_t *c, uint8_t led[8][16]) { (void)c; (void)led; }
void ui_filter_enter(ui_ctx_t *c) { (void)c; }
void ui_filter_pad(ui_ctx_t *c, int r, int col, int v, bool d)
{ (void)c; (void)r; (void)col; (void)v; (void)d; }
void ui_filter_button(ui_ctx_t *c, int b, bool d) { (void)c; (void)b; (void)d; }
void ui_filter_encoder(ui_ctx_t *c, int d) { (void)c; (void)d; }
void ui_filter_draw(ui_ctx_t *c) { (void)c; }
void ui_filter_leds(ui_ctx_t *c, uint8_t led[8][16]) { (void)c; (void)led; }
void ui_sound_pad(ui_ctx_t *c, int r, int col, int v, bool d)
{ (void)c; (void)r; (void)col; (void)v; (void)d; }
void ui_sound_leds(ui_ctx_t *c, uint8_t led[8][16]) { (void)c; (void)led; }
int ui_sound_cell_is_choice(const ui_ctx_t *c, int cell) { (void)c; (void)cell; return 0; }
int ui_fxpage_level(void) { return 0; }
int ui_fxpage_active_board(void) { return 0; }
int ui_sound_encoder_takeover_cell(const ui_ctx_t *c, int cell) { (void)c; (void)cell; return 0; }
void bt_takeover_fire(const char *a, const char *b, const char *c, float n)
{ (void)a; (void)b; (void)c; (void)n; }
int gen_board_active(int t) { (void)t; return 0; }
int gen_board_armed(int t) { (void)t; return -1; }
int gen_board_carousel_click(int t, int p, int sh, proj_pattern_t *pat, int s,
                             void (*u)(void *, const proj_pattern_t *), void *us)
{ (void)t; (void)p; (void)sh; (void)pat; (void)s; (void)u; (void)us; return 0; }
int gen_board_carousel_open(void) { return 0; }
int gen_board_carousel_toggle(int t) { (void)t; return 0; }
int gen_board_carousel_turn(int d) { (void)d; return 0; }
int gen_board_pad(int t, int l, int s, proj_pattern_t *pat, int sm,
                  void (*u)(void *, const proj_pattern_t *), void *us)
{ (void)t; (void)l; (void)s; (void)pat; (void)sm; (void)u; (void)us; return 0; }
void gen_board_prepare(int t, proj_pattern_t *pat, int s) { (void)t; (void)pat; (void)s; }
int gen_board_source(int t) { (void)t; return 0; }
const char *gen_board_source_name(int s) { (void)s; return "STEP"; }
int frame_page_count(frame_screen_t s, const ui_ctx_t *c) { (void)s; (void)c; return 1; }
int frame_page_step(frame_screen_t s, ui_ctx_t *c, int d) { (void)s; (void)c; (void)d; return 0; }
frame_screen_t frame_screen_from(int m, int o) { (void)m; (void)o; return FRAME_SCREEN_STEP; }

/* ---- test setup helpers ------------------------------------------------- */

static void reset_all(void)
{
    memset(&g_la, 0, sizeof g_la);
    memset(&g_engine, 0, sizeof g_engine);
    memset(&g_u1, 0, sizeof g_u1);
    memset(&g_ui_ctx, 0, sizeof g_ui_ctx);
    memset(s_rx, 0, sizeof s_rx);
    s_tx_n = 0;
    s_notes_n = 0;
    s_rec_notes_n = 0;
    s_scmd_n = 0;
    s_fx_n = 0;
    s_aud_all_calls = 0;
    s_aud_one_calls = 0;
    s_aud_one_last = -1;
    s_rec_start_calls = 0;
    s_rec_stop_calls = 0;
    s_save_calls = 0;
    s_now_us = 100000u;
    g_track = 0;
    g_playing = 0;
    g_audio_block = 0;
    composer_ui_state_init(&g_u1);
    proj_init(proj_get());
    midi_io_init(mio_send);
}

/* midi-7: midi_poll_all uses HAL ISR clock timestamps (midi_port_last_clock_us)
 * instead of jittered main-loop time, and falls back cleanly when ISR ts == 0. */
static void test_isr_clock_timestamps(void)
{
    midi_io_settings_t *ms;
    midi_msg_t clk;
    const uint32_t per = 20833u;               /* 120.00 BPM */

    reset_all();
    ms = midi_io_settings();
    ms->clock_src = MIDI_IO_SRC_DIN;
    memset(&clk, 0, sizeof clk);
    clk.type = MIDI_MSG_CLOCK;

    /* Heavy main-loop polling jitter (0..18 ms delay), exact ISR timestamps. */
    uint32_t isr_t = 100000u;
    for (int i = 0; i < 48; i++) {
        uint32_t jitter = (i & 1) ? 18000u : 200u;
        s_rx[1].head = s_rx[1].tail = 0;
        s_rx[1].last_clock_us = isr_t;
        s_now_us = (uint64_t)isr_t + jitter;
        rx_push(MIDI_PORT_DIN, &clk);
        midi_poll_all();
        isr_t += per;
    }
    CHECK(midi_io_ext_locked(), "DIN clock locks with ISR timestamps");
    CHECK(fabsf(midi_io_ext_bpm() - 120.0f) < 0.05f,
          "ISR timestamps give exact 120.00 BPM despite 18 ms main-loop jitter");

    /* Fallback when midi_port_last_clock_us() == 0 (e.g. SIM USB). */
    reset_all();
    ms = midi_io_settings();
    ms->clock_src = MIDI_IO_SRC_USB;
    s_rx[0].last_clock_us = 0u;
    uint32_t t = 200000u;
    for (int i = 0; i < 32; i++) {
        s_rx[0].head = s_rx[0].tail = 0;
        s_now_us = t;
        rx_push(MIDI_PORT_USB, &clk);
        midi_poll_all();
        t += per;
    }
    CHECK(midi_io_ext_locked(), "USB clock locks using fallback hal_micros()");
    CHECK(fabsf(midi_io_ext_bpm() - 120.0f) < 0.2f,
          "fallback hal_micros() tracks 120 BPM");
}

/* midi-12 parts 2 & 3: external SPP+CONTINUE uses spp tick (no START/tempo
 * spike/clock burst), external STOP stops live rec, external START restarts
 * downstream gear and arms live recording. */
static void test_external_transport_service(void)
{
    midi_io_settings_t *ms;
    midi_msg_t m;
    const uint32_t per = 20833u;               /* 120.00 BPM */
    uint32_t t = 100000u;

    /* 1) SPP(16) (tick 384) + CONTINUE from stopped while locked at 120 BPM */
    reset_all();
    ms = midi_io_settings();
    ms->clock_src = MIDI_IO_SRC_USB;
    ms->clock_out[MIDI_IO_PORT_DIN] = 1;
    ms->send_transport = 1;

    memset(&m, 0, sizeof m);
    m.type = MIDI_MSG_CLOCK;
    for (int i = 0; i < 24; i++) {
        s_rx[0].head = s_rx[0].tail = 0;
        s_rx[0].last_clock_us = t;
        s_now_us = t;
        rx_push(MIDI_PORT_USB, &m);
        midi_poll_all();
        t += per;
    }
    CHECK(midi_io_ext_locked(), "USB clock locked before SPP+CONTINUE");

    /* Send SPP(16) + CONTINUE; g_la.tick_at_block[0] is still 0 (pre-PendSV) */
    s_tx_n = 0;
    s_scmd_n = 0;
    s_rx[0].head = s_rx[0].tail = 0;
    s_now_us = t;
    memset(&m, 0, sizeof m);
    m.type = MIDI_MSG_SONG_POSITION;
    m.value = 16;                              /* 16 * 24 = 384 ticks */
    rx_push(MIDI_PORT_USB, &m);
    memset(&m, 0, sizeof m);
    m.type = MIDI_MSG_CONTINUE;
    rx_push(MIDI_PORT_USB, &m);
    midi_poll_all();
    midi_io_service();

    /* Tempo command must be ~120.0 BPM, NOT +6% spiked (~127.2 BPM). */
    int saw_tempo = 0, saw_locate = 0;
    for (int i = 0; i < s_scmd_n; i++) {
        if (s_scmd[i].type == CMD_SEQ_LOCATE) {
            saw_locate = 1;
            uint32_t loc = ((uint32_t)s_scmd[i].b << 16) | s_scmd[i].a;
            CHECK(loc == 384u, "CMD_SEQ_LOCATE carries SPP tick 384");
        }
        if (s_scmd[i].type == CMD_SEQ_TEMPO) {
            saw_tempo = 1;
            CHECK(fabsf(s_scmd[i].v - 120.0f) < 0.5f,
                  "SPP+CONTINUE does not spike tempo (+6%) against stale tick 0");
        }
    }
    CHECK(saw_locate, "SPP+CONTINUE pushes CMD_SEQ_LOCATE");
    CHECK(saw_tempo, "SPP+CONTINUE pushes initial external tempo");

    /* Downstream DIN must get SPP(16) + CONTINUE, NOT START, and <= 1 clock. */
    int tx_start = 0, tx_cont = 0, tx_spp = 0, tx_clk = 0;
    uint16_t tx_spp_val = 0;
    for (int i = 0; i < s_tx_n; i++) {
        CHECK(s_tx[i].port == MIDI_IO_PORT_DIN, "no echo back to USB clock_src");
        if (s_tx[i].m.type == MIDI_MSG_START) tx_start++;
        if (s_tx[i].m.type == MIDI_MSG_CONTINUE) tx_cont++;
        if (s_tx[i].m.type == MIDI_MSG_SONG_POSITION) {
            tx_spp++;
            tx_spp_val = s_tx[i].m.value;
        }
        if (s_tx[i].m.type == MIDI_MSG_CLOCK) tx_clk++;
    }
    CHECK(tx_start == 0, "SPP+CONTINUE does not emit MIDI START");
    CHECK(tx_spp == 1 && tx_spp_val == 16, "SPP+CONTINUE emits SPP(16)");
    CHECK(tx_cont == 1, "SPP+CONTINUE emits MIDI CONTINUE");
    CHECK(tx_clk <= 1, "SPP+CONTINUE does not burst clocks");

    /* 2) External STOP while live recording must stop rec pass & clear flag */
    g_u1.rec_armed = 1;
    g_u1.rec_recording = 1;
    s_rec_stop_calls = 0;
    s_rx[0].head = s_rx[0].tail = 0;
    memset(&m, 0, sizeof m);
    m.type = MIDI_MSG_STOP;
    rx_push(MIDI_PORT_USB, &m);
    midi_poll_all();
    midi_io_service();
    CHECK(g_playing == 0 && g_u1.playing == 0, "external STOP clears playing");
    CHECK(s_rec_stop_calls == 1, "external STOP calls u3_stop_live_rec_pass()");
    CHECK(g_u1.rec_recording == 0, "external STOP clears rec_recording");

    /* 3) External START when rec_armed starts live recording */
    s_rec_start_calls = 0;
    s_tx_n = 0;
    s_rx[0].head = s_rx[0].tail = 0;
    memset(&m, 0, sizeof m);
    m.type = MIDI_MSG_START;
    rx_push(MIDI_PORT_USB, &m);
    midi_poll_all();
    midi_io_service();
    CHECK(g_playing == 1 && g_u1.playing == 1, "external START sets playing");
    CHECK(s_rec_start_calls == 1, "external START starts armed live rec pass");
    CHECK(g_u1.rec_recording == 1, "external START sets rec_recording");

    /* 4) External START while already playing restarts downstream & rec pass */
    g_la.tick_at_block[0] = 200u;
    s_tx_n = 0;
    s_rec_stop_calls = 0;
    s_rec_start_calls = 0;
    s_rx[0].head = s_rx[0].tail = 0;
    memset(&m, 0, sizeof m);
    m.type = MIDI_MSG_START;
    rx_push(MIDI_PORT_USB, &m);
    midi_poll_all();
    midi_io_service();
    tx_start = 0;
    for (int i = 0; i < s_tx_n; i++)
        if (s_tx[i].port == MIDI_IO_PORT_DIN && s_tx[i].m.type == MIDI_MSG_START)
            tx_start++;
    CHECK(s_rec_stop_calls == 1, "restart closes prior live rec pass");
    CHECK(s_rec_start_calls == 1, "restart opens fresh armed live rec pass");
    CHECK(tx_start == 1, "external START while playing emits START on DIN");
}

static void rx_note(enum midi_port p, uint8_t ch, uint8_t note, uint8_t vel, int on)
{
    midi_msg_t m;
    memset(&m, 0, sizeof m);
    m.type = on ? MIDI_MSG_NOTE_ON : MIDI_MSG_NOTE_OFF;
    m.channel = ch;
    m.data1 = note;
    m.data2 = on ? vel : 0;
    rx_push(p, &m);
}

static void rx_cc(enum midi_port p, uint8_t ch, uint8_t cc, uint8_t val)
{
    midi_msg_t m;
    memset(&m, 0, sizeof m);
    m.type = MIDI_MSG_CC;
    m.channel = ch;
    m.data1 = cc;
    m.data2 = val;
    rx_push(p, &m);
}

/* midi-2: external notes never stick across REC/track/in_ch changes;
 * CC 64 sustains & releases exact original tracks; CC 120/123 silence
 * held/sustained notes; CC 7 updates proj level & respects mute/solo. */
static void test_ext_notes_and_ccs(void)
{
    midi_io_settings_t *ms;

    /* 1) REC on Track 2 -> stop REC / switch track -> NOTE_OFF releases Track 2 */
    reset_all();
    g_u1.rec_recording = 1;
    g_track = 2;
    rx_note(MIDI_PORT_DIN, 0, 60, 100, 1);
    midi_poll_all();
    CHECK(s_notes_n == 1 && s_notes[0].track == 2 && s_notes[0].note == 60 &&
          s_notes[0].on == 1, "NOTE_ON during REC goes to g_track (2)");

    g_u1.rec_recording = 0;
    g_track = 0;
    s_rx[1].head = s_rx[1].tail = 0;
    rx_note(MIDI_PORT_DIN, 0, 60, 0, 0);
    midi_poll_all();
    CHECK(s_notes_n == 2 && s_notes[1].track == 2 && s_notes[1].note == 60 &&
          s_notes[1].on == 0, "NOTE_OFF after REC stop releases Track 2 (not 0)");

    /* 2) Routed via in_ch[5]=1 -> change in_ch[5]=0 mid-note -> releases Track 5 */
    reset_all();
    ms = midi_io_settings();
    ms->in_ch[5] = 1;                          /* ch 0 -> Track 5 */
    rx_note(MIDI_PORT_USB, 0, 64, 90, 1);
    midi_poll_all();
    CHECK(s_notes_n == 1 && s_notes[0].track == 5 && s_notes[0].on == 1,
          "NOTE_ON routed via in_ch[5]=1 to Track 5");
    ms->in_ch[5] = 0;                          /* routing changed mid-note */
    s_rx[0].head = s_rx[0].tail = 0;
    rx_note(MIDI_PORT_USB, 0, 64, 0, 0);
    midi_poll_all();
    CHECK(s_notes_n == 2 && s_notes[1].track == 5 && s_notes[1].on == 0,
          "NOTE_OFF after in_ch change still releases Track 5");

    /* 3) step_rec_active && !g_playing on Track 4 -> PLAY -> releases Track 4 */
    reset_all();
    g_u1.step_rec_active = 1;
    g_playing = 0;
    g_track = 4;
    rx_note(MIDI_PORT_DIN, 0, 67, 80, 1);
    midi_poll_all();
    g_playing = 1;
    s_rx[1].head = s_rx[1].tail = 0;
    rx_note(MIDI_PORT_DIN, 0, 67, 0, 0);
    midi_poll_all();
    CHECK(s_notes_n == 2 && s_notes[1].track == 4 && s_notes[1].on == 0,
          "NOTE_OFF after leaving step-rec still releases Track 4");

    /* 4) CC 64 Sustain pedal holds released note and releases exact track on pedal up */
    reset_all();
    g_u1.rec_recording = 1;
    g_track = 3;
    rx_cc(MIDI_PORT_DIN, 1, 64, 127);          /* pedal down ch 1 */
    rx_note(MIDI_PORT_DIN, 1, 60, 100, 1);     /* C4 down on Track 3 */
    rx_note(MIDI_PORT_DIN, 1, 64, 100, 1);     /* E4 down on Track 3 */
    rx_note(MIDI_PORT_DIN, 1, 60, 0, 0);       /* C4 key up while pedal down */
    midi_poll_all();
    CHECK(s_notes_n == 2, "CC 64 holds C4 while pedal is down");

    /* Change track before lifting pedal: C4 releases Track 3, E4 stays sounding */
    g_u1.rec_recording = 0;
    g_track = 0;
    s_rx[1].head = s_rx[1].tail = 0;
    rx_cc(MIDI_PORT_DIN, 1, 64, 0);            /* pedal up */
    midi_poll_all();
    CHECK(s_notes_n == 3 && s_notes[2].track == 3 && s_notes[2].note == 60 &&
          s_notes[2].on == 0, "CC 64 up releases C4 on Track 3");
    s_rx[1].head = s_rx[1].tail = 0;
    rx_note(MIDI_PORT_DIN, 1, 64, 0, 0);       /* E4 key up */
    midi_poll_all();
    CHECK(s_notes_n == 4 && s_notes[3].track == 3 && s_notes[3].note == 64 &&
          s_notes[3].on == 0, "E4 releases on Track 3 when key lifts");

    /* 5) CC 123 (All Notes Off) & CC 120 (All Sound Off) release active notes */
    reset_all();
    g_u1.rec_recording = 1;
    g_track = 6;
    rx_note(MIDI_PORT_USB, 2, 72, 100, 1);
    midi_poll_all();
    g_u1.rec_recording = 0;
    s_rx[0].head = s_rx[0].tail = 0;
    rx_cc(MIDI_PORT_USB, 2, 123, 0);
    midi_poll_all();
    CHECK(s_notes_n == 2 && s_notes[1].track == 6 && s_notes[1].note == 72 &&
          s_notes[1].on == 0, "CC 123 releases held note on original Track 6");
    int saw_all_off = 0;
    for (int i = 0; i < s_fx_n; i++)
        if (s_fx[i].track == 2 && s_fx[i].domain == CMD_DOMAIN_ALL_OFF)
            saw_all_off = 1;
    CHECK(saw_all_off, "CC 123 sends CMD_DOMAIN_ALL_OFF to routed track");

    reset_all();
    rx_cc(MIDI_PORT_USB, 3, 64, 127);
    rx_note(MIDI_PORT_USB, 3, 55, 100, 1);
    rx_note(MIDI_PORT_USB, 3, 55, 0, 0);       /* sustained on ch 3 -> Track 3 */
    midi_poll_all();
    CHECK(s_notes_n == 1, "note 55 held by sustain before CC 120");
    s_rx[0].head = s_rx[0].tail = 0;
    rx_cc(MIDI_PORT_USB, 3, 120, 0);
    midi_poll_all();
    CHECK(s_notes_n == 2 && s_notes[1].track == 3 && s_notes[1].note == 55 &&
          s_notes[1].on == 0, "CC 120 clears sustain and releases note 55");

    /* 6) CC 7 respects mute/solo (calls audibility, not raw domain 1) & updates proj */
    reset_all();
    g_u1.mix_mute_mask = 1u;                   /* Track 0 muted */
    proj_get()->track[0].level = 0.25f;
    rx_cc(MIDI_PORT_DIN, 0, 7, 127);
    midi_poll_all();
    int raw_vol_push = 0;
    for (int i = 0; i < s_fx_n; i++)
        if (s_fx[i].track == 0 && s_fx[i].domain == 1) raw_vol_push++;
    CHECK(raw_vol_push == 0, "CC 7 does not bypass mute/solo with raw domain 1 push");
    CHECK(s_aud_one_calls == 1 && s_aud_one_last == 0,
          "CC 7 updates Track 0 through u1_apply_track_audibility_one()");
    CHECK(fabsf(proj_get()->track[0].level - MIX_LEVEL_FULL) < 0.01f,
          "CC 7 updates proj->track[0].level");
    CHECK(g_u1.track_vol[0] == 127, "CC 7 updates g_u1.track_vol[0]");

    /* 7) Documented CC 102..117 remote-control button dispatch (MANUAL.md:1425) */
    reset_all();
    rx_cc(MIDI_PORT_DIN, 0, 114, 127);         /* CC 114 -> BTN_SAVE (id 12) */
    rx_cc(MIDI_PORT_DIN, 0, 114, 0);
    midi_poll_all();
    CHECK(s_save_calls == 1, "documented CC 114 still triggers BTN_SAVE");
}

int main(void)
{
    test_isr_clock_timestamps();
    test_external_transport_service();
    test_ext_notes_and_ccs();
    printf("test_midi_rx: %d checks, %d failures\n", s_checks, s_fails);
    return s_fails ? 1 : 0;
}
