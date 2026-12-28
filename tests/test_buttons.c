/* The six right-hand buttons through the real frame dispatcher.
 *
 * app_input.c's button_event() is the frame entry point; this test compiles
 * it (-ffunction-sections + --gc-sections) with a small stand-in for the
 * board globals, and links the real project/undo/session model.  It pins:
 *   - FILL = UNDO, Shift+FILL = REDO, in edit order across STEP and AUTOM;
 *   - COPY/PASTE of a session clip and pattern (through ui_session);
 *   - CLEAR (VIEW) per page and its undo for STEP/AUTOM;
 *   - SAVE writes (save_project is called) and toasts SAVED;
 *   - the retired performance-fill paths are gone.
 */

#include <stdio.h>
#include <math.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "composer_internal.h"
#include "model/autom.h"
#include "step_lane.h"
#include "ui_cmd.h"
#include "ui_mod.h"
#include "mod_view.h"
#include "seq/mod/mod.h"

/* ------------------------------------------------------------- fixtures --- */

static int s_fails;
static int buttons_mod_sink(void *user, int track, int kind, int index,
                            int a, int b, float value);

#define CHECK(cond, msg) do { \
    if (!(cond)) { s_fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

proj_pattern_t *u2_active_pattern(int track)
{
    proj_track_t *t = proj_track(proj_get(), track);

    return t ? &t->pattern[t->active] : NULL;
}

/* ---- globals the app modules expect ------------------------------------- */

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
void composer_pendsv_kick(void) {}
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

/* Recorded side effects. */
static int s_save_calls;
static int s_undo_calls[8];
static int s_undo_n;
static char s_toast_head[32];
static char s_toast_detail[32];
static int s_toast_n;
static int s_led_inval;
static uint32_t s_undo_now_ms;

static uint32_t undo_clock(void) { return s_undo_now_ms; }

int save_project(void) { s_save_calls++; return 0; }

void u3_toast(const char *headline, const char *detail)
{
    s_toast_n++;
    snprintf(s_toast_head, sizeof s_toast_head, "%s", headline ? headline : "");
    snprintf(s_toast_detail, sizeof s_toast_detail, "%s",
             detail ? detail : "");
}

void u3_push_undo_pat(int track, const proj_pattern_t *before,
                      uint32_t group_id, const char *label)
{
    (void)label;
    composer_undo_push(track, (int)proj_get()->track[track].active, before,
                       group_id, "CLEAR");
}

void u3_apply_undo_redo(int is_redo)
{
    int tr = 0;
    char lbl[24];

    if (s_undo_n < 8) s_undo_calls[s_undo_n++] = is_redo;
    if (is_redo)
        (void)composer_redo_apply(proj_get(), &tr, lbl, sizeof lbl);
    else
        (void)composer_undo_apply(proj_get(), &tr, lbl, sizeof lbl);
}

/* Board/app functions that are not under test. */
uint32_t hal_millis(void) { return 1000u; }
int hal_sd_ready(void) { return 0; }
int hal_sd_read_block(uint32_t lba, void *buf) { (void)lba; (void)buf; return -1; }
uint32_t hal_build_id = 0u;
int hal_keypad_poll(void) { return 0; }
void hal_leds_brightness(uint8_t b) { (void)b; }
void led_frame_invalidate(void) { s_led_inval++; }
int track_type(void) { return 0; }
static int s_pat_sync_n;
void u2_request_pat_sync(int track) { (void)track; s_pat_sync_n++; }
void seq_cmd_push_extra(void) {}
static int s_ensure_n, s_ensure_track;
static int s_tempo_reset_n, s_mute_cmd_n;
int seq_cmd_push(uint8_t type, uint8_t scope, uint16_t a, uint16_t b, float v)
{
    (void)a; (void)b; (void)v;
    if (type == CMD_SES_CLIP_ENSURE) {
        s_ensure_n++;
        s_ensure_track = scope;
    } else if (type == CMD_SEQ_TEMPO) {
        s_tempo_reset_n++;
    } else if (type == CMD_TRACK_MUTE) {
        s_mute_cmd_n++;
    }
    return 0;
}
void master_set(float v) { (void)v; }
void push_note(int track, int note, int vel, int on)
{
    (void)track; (void)note; (void)vel; (void)on;
}
void push_param(int track, int id, float v) { (void)track; (void)id; (void)v; }
void load_demo(void) {}
int load_project_runtime(void) { return 0; }
void u1_apply_track_audibility(void) {}
void u1_commit_staged_mutes(void) {}
void u1_release_all_held_pads(void) {}
void u1_sync_project_state(void) {}
void u1_refresh_knob_catch(void) {}
static int s_turn_n, s_turn_knob, s_turn_delta, s_turn_shift, s_turn_fine;
void u1_encoder_takeover(int cell)
{
    if (g_u1.mode == UI_MODE_STEP) g_u1_hl_knob = (int8_t)cell;
    g_bt_takeover.active = true;
}
static int s_apply_n, s_apply_knob, s_apply_delta, s_apply_fine;
void u1_apply_knob_turn(int knob, int shift, int delta, int fire, int ghost,
                        float g)
{
    (void)shift; (void)fire; (void)ghost; (void)g;
    s_apply_n++;
    s_apply_knob = knob;
    s_apply_delta = delta;
    s_apply_fine = g_ui_ctx.fine;
}
int g_fx_follow_track = -1;
void ui_fxpage_enter(ui_ctx_t *c) { (void)c; }
void ui_fxpage_follow_track(ui_ctx_t *c, int track)
{
    (void)c;
    g_fx_follow_track = track;
}
void ui_fxpage_back(ui_ctx_t *c) { (void)c; }
int ui_fxpage_clear(ui_ctx_t *c) { (void)c; return 0; }
int ui_sound_page_count(const ui_ctx_t *c) { (void)c; return 3; }
int ui_sound_engine_chosen(int track) { (void)track; return 1; }
int ui_sound_preset_chosen(int track) { (void)track; return 1; }
static int s_snd_preset_page, s_snd_choice_open, s_rack_page, s_rack_mode;
static int s_snd_btn_fill, s_snd_btn_save, s_rand_calls, s_rand_mutate;
int ui_sound_is_preset_page(const ui_ctx_t *c) { (void)c; return s_snd_preset_page; }
int ui_sound_choice_open(void) { return s_snd_choice_open; }
int ui_sample_rack_page(const ui_ctx_t *c) { (void)c; return s_rack_page; }
int ui_sample_rack_mode(void) { return s_rack_mode; }
void ui_sound_draw(ui_ctx_t *c) { (void)c; }
void ui_sound_button(ui_ctx_t *c, int b, bool dn)
{
    (void)c;
    if (!dn) return;
    if (b == UI_BTN_FILL) s_snd_btn_fill++;
    if (b == UI_BTN_SAVE) s_snd_btn_save++;
}
void ui_randomize_page(ui_ctx_t *c, int mutate)
{
    (void)c;
    s_rand_calls++;
    s_rand_mutate = mutate;
}
void ui_sound_leave_choice(ui_ctx_t *c) { (void)c; }
/* Configurable per test; 0 = frame owns K0/K5, 1 = screen owns K0/K5. */
static int s_core_knobs;
int u1_core_knobs(void) { return s_core_knobs; }
int ui_sound_first_cell(const ui_ctx_t *c, int bank)
{
    (void)c; (void)bank; return 0;
}
int u1_knob_mode_turn(int knob, int delta, int shift)
{
    s_turn_n++;
    s_turn_knob = knob;
    s_turn_delta = delta;
    s_turn_shift = shift;
    s_turn_fine = g_ui_ctx.fine;
    return 1;
}
void u1_knob_mode_slots(int shift, ui_knob_slot_t out[15])
{
    (void)shift; (void)out;
}
float u1_knob_current_norm(int knob, int shift)
{
    (void)knob; (void)shift; return 0.0f;
}
float u1_clamp01(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }
void u1_push_fx_domain(int track, uint8_t domain, float v)
{
    (void)track; (void)domain; (void)v;
}
void u3_record_note_input(int tr, int note, int vel, int on)
{
    (void)tr; (void)note; (void)vel; (void)on;
}
void u3_record_autom(int tr, int kind, uint16_t addr, float norm_01)
{
    (void)tr; (void)kind; (void)addr; (void)norm_01;
}
void u3_start_live_rec_pass(void) {}
void u3_stop_live_rec_pass(void) {}
static int s_start_xport_n;
void u3_start_transport_or_count_in(void) { s_start_xport_n++; }
void ui_backend_hal_set_brightness(int b) { (void)b; }
static bool s_te_active;
bool ui_textentry_active(void) { return s_te_active; }
void ui_textentry_close(void) {}
void ui_textentry_draw(ui_ctx_t *c) { (void)c; }
void ui_textentry_encoder(ui_ctx_t *c, int d) { (void)c; (void)d; }
void ui_textentry_pad(ui_ctx_t *c, int r, int col, int v, bool dn)
{
    (void)c; (void)r; (void)col; (void)v; (void)dn;
}
static int s_te_btn_save, s_te_btn_play;
void ui_textentry_button(ui_ctx_t *c, int b, bool dn)
{
    (void)c;
    if (!dn) return;
    if (b == UI_BTN_SAVE) s_te_btn_save++;
    if (b == UI_BTN_PLAY) s_te_btn_play++;
}
void ui_textentry_leds(ui_ctx_t *c, uint8_t led[8][16]) { (void)c; (void)led; }
void ui_textentry_open(const char *title, const char *initial, int max_len,
                       ui_textentry_charset_t charset,
                       ui_textentry_done_fn on_done, void *user)
{
    (void)title; (void)initial; (void)max_len; (void)charset;
    (void)on_done; (void)user;
}
void ui_textentry_set_validator(ui_textentry_exists_fn exists_fn,
                                void *exists_user, const char *suffix)
{
    (void)exists_fn; (void)exists_user; (void)suffix;
}

void ui_session_enter(ui_ctx_t *c) { (void)c; }
void ui_session_pad(ui_ctx_t *c, int r, int col, int v, bool d)
{
    (void)c; (void)r; (void)col; (void)v; (void)d;
}
void ui_session_button(ui_ctx_t *c, int b, bool d) { (void)c; (void)b; (void)d; }
void ui_session_encoder(ui_ctx_t *c, int d) { (void)c; (void)d; }
void ui_session_draw(ui_ctx_t *c) { (void)c; }
void ui_session_leds(ui_ctx_t *c, uint8_t led[8][16]) { (void)c; (void)led; }

void ui_filter_enter(ui_ctx_t *c) { (void)c; }
void ui_filter_pad(ui_ctx_t *c, int r, int col, int v, bool d)
{
    (void)c; (void)r; (void)col; (void)v; (void)d;
}
void ui_filter_button(ui_ctx_t *c, int b, bool d) { (void)c; (void)b; (void)d; }
void ui_filter_encoder(ui_ctx_t *c, int d) { (void)c; (void)d; }
void ui_filter_draw(ui_ctx_t *c) { (void)c; }
void ui_filter_leds(ui_ctx_t *c, uint8_t led[8][16]) { (void)c; (void)led; }

midi_io_settings_t *midi_io_settings(void) { return NULL; }
/* SOUND's keyboard, as FILTER borrows it: count the notes it is asked for. */
static int s_snd_pad_n, s_snd_pad_row;
void ui_sound_pad(ui_ctx_t *c, int r, int col, int v, bool d)
{
    (void)c; (void)col; (void)v;
    if (d) { s_snd_pad_n++; s_snd_pad_row = r; }
}
void ui_sound_leds(ui_ctx_t *c, uint8_t led[8][16])
{
    (void)c;
    memset(led, 0x11, 8u * 16u);
}
int ui_sound_cell_is_choice(const ui_ctx_t *c, int cell)
{
    (void)c; (void)cell; return 0;
}
int ui_fxpage_level(void) { return 0; }
int ui_fxpage_active_board(void) { return 0; }
int ui_sound_encoder_takeover_cell(const ui_ctx_t *c, int cell)
{
    (void)c; (void)cell; return 0;
}
void bt_takeover_fire(const char *a, const char *b, const char *c, float n)
{
    (void)a; (void)b; (void)c; (void)n;
}

/* Generators are not part of these button paths. */
static int s_gen_active;
int gen_board_active(int track) { (void)track; return s_gen_active; }
static int s_gen_armed = -1;
int gen_board_armed(int track) { (void)track; return s_gen_armed; }
/* Tripwire: stop used to hand a playing generator back to STEP through this
 * call (removed 2026-12-02).  Nothing may call it now. */
static int s_to_step_calls;
int gen_board_to_step(int t, proj_pattern_t *pat, int smp,
                      void (*u)(void *, const proj_pattern_t *), void *us);
int gen_board_to_step(int t, proj_pattern_t *pat, int smp,
                      void (*u)(void *, const proj_pattern_t *), void *us)
{
    (void)t; (void)pat; (void)smp; (void)u; (void)us;
    s_to_step_calls++;
    return 1;
}
int gen_board_carousel_click(int t, int p, int sh, proj_pattern_t *pat,
                             int s, void (*u)(void *, const proj_pattern_t *),
                             void *us)
{
    (void)t; (void)p; (void)sh; (void)pat; (void)s; (void)u; (void)us;
    return 0;
}
static int s_car_open, s_car_toggles;
int gen_board_carousel_open(void) { return s_car_open; }
int gen_board_carousel_toggle(int track)
{
    (void)track;
    s_car_open = !s_car_open;
    s_car_toggles++;
    return s_car_open;
}
int gen_board_carousel_turn(int detents) { (void)detents; return 0; }
int gen_board_pad(int t, int l, int s, proj_pattern_t *pat, int sm,
                  void (*u)(void *, const proj_pattern_t *), void *us)
{
    (void)t; (void)l; (void)s; (void)pat; (void)sm; (void)u; (void)us;
    return 0;
}
void gen_board_prepare(int track, proj_pattern_t *pat, int sample)
{
    (void)track; (void)pat; (void)sample;
}
int gen_board_source(int track) { (void)track; return 0; }
const char *gen_board_source_name(int src) { (void)src; return "STEP"; }

/* Frame navigation. */
int frame_page_count(frame_screen_t s, const ui_ctx_t *c)
{
    (void)s; (void)c; return 1;
}
int frame_page_step(frame_screen_t s, ui_ctx_t *c, int dir)
{
    (void)s; (void)c; (void)dir; return 0;
}
frame_screen_t frame_screen_from(int mode, int overlay)
{
    (void)mode; (void)overlay; return FRAME_SCREEN_STEP;
}

/* ---------------------------------------------------------------- setup --- */

static void reset(void)
{
    memset(&g_play, 0, sizeof g_play);
    memset(&g_u1, 0, sizeof g_u1);
    memset(&g_ui_ctx, 0, sizeof g_ui_ctx);
    memset(&g_ses, 0, sizeof g_ses);
    memset(&g_cmd, 0, sizeof g_cmd);
    memset(&g_seq_cmd, 0, sizeof g_seq_cmd);
    memset(&g_u4_lane_clip, 0, sizeof g_u4_lane_clip);
    memset(&g_bt_takeover, 0, sizeof g_bt_takeover);
    memset(&g_u1_choice, 0, sizeof g_u1_choice);
    g_u1_hl_knob = -1;
    g_u1_hl_knob_shift = 0;
    composer_undo_init();
    composer_undo_set_clock(undo_clock);
    s_undo_now_ms = 1000u;
    composer_ui_state_init(&g_u1);
    proj_init(proj_get());
    g_u1.mode = UI_MODE_STEP;
    g_u1.track = 0;
    g_track = 0;
    g_shift = 0;
    g_shift_down = 0;
    g_shift_used = 0;
    g_playing = 0;
    g_u1_master_overlay = 0;
    g_u1_mod_overlay = 0;
    g_u1_project_overlay = 0;
    mod_init(44100.0f, 1u);
    mod_view_set_sink(buttons_mod_sink, NULL);
    s_save_calls = 0;
    s_undo_n = 0;
    s_toast_n = 0;
    s_toast_head[0] = s_toast_detail[0] = 0;
}

static void press(int id, int value)
{
    hal_event ev;

    memset(&ev, 0, sizeof ev);
    ev.id = id;
    ev.value = value;
    button_event(&ev);
}

static void tap(int id)
{
    press(id, 1);
    press(id, 0);
}

static void pad(int row, int col)
{
    hal_event ev;

    memset(&ev, 0, sizeof ev);
    ev.id = row * 20 + col;
    ev.value = 1;
    pad_event(&ev);
    ev.value = 0;
    pad_event(&ev);
}

/* The MOD page's command sink: the frame applies MOD_CMD in the control
 * context; here the pure model apply is enough to observe the edits. */
static int buttons_mod_sink(void *user, int track, int kind, int index,
                            int a, int b, float value)
{
    (void)user;
    return mod_cmd_apply(track, kind, index, a, b, value) == MOD_OK ? 0 : -1;
}

static proj_pattern_t *pat(void) { return u2_active_pattern(0); }

/* The note of the first ON lane cell on the step at `tick`, or -1. */
static int note_at(uint32_t tick)
{
    proj_pattern_t *p = pat();
    int step = (int)(tick / PROJ_STEP_TICKS);

    for (int l = 0; l < SEQ_LANE_COUNT; l++) {
        const seq_lane_step_t *c = seq_lane_cell_const(&p->lanes, l, step);
        if (c && (c->flags & SEQ_LANE_FLAG_ON)) return (int)c->note;
    }
    return -1;
}

/* Put a note on the step at `tick` in the first free lane. */
static int add_step(proj_pattern_t *p, uint32_t tick, int note)
{
    int step = (int)(tick / PROJ_STEP_TICKS);

    for (int l = 0; l < SEQ_LANE_COUNT; l++) {
        seq_lane_step_t *c = seq_lane_cell(&p->lanes, l, step);
        if (c && !(c->flags & SEQ_LANE_FLAG_ON)) {
            seq_lane_defaults(c);
            c->flags = SEQ_LANE_FLAG_ON;
            c->note = (uint8_t)note;
            p->used = 1;
            return 0;
        }
    }
    return -1;
}

/* ---------------------------------------------------------------- tests --- */

static void test_undo_redo_order(void)
{
    reset();
    proj_pattern_t *p = pat();

    proj_pattern_set_length(p, 16u * PROJ_STEP_TICKS);
    CHECK(add_step(p, 0u, 60) == 0, "seed a STEP note");
    /* Push the pre-edit pattern, then edit: FILL must undo that edit. */
    proj_pattern_t before = *p;
    add_step(p, PROJ_STEP_TICKS, 64);
    s_undo_now_ms += 1000u;
    composer_undo_push(0, 0, &before, 0u, "STEP");
    s_undo_n = 0;

    tap(BTN_FILL);
    CHECK(s_undo_n == 1 && s_undo_calls[0] == 0, "FILL plain calls UNDO");
    CHECK(note_at(PROJ_STEP_TICKS) == -1, "undo removed the STEP edit");
    CHECK(note_at(0u) == 60, "undo kept the earlier note");

    press(BTN_SHIFT, 1);
    tap(BTN_FILL);
    CHECK(s_undo_n == 2 && s_undo_calls[1] == 1,
          "Shift+FILL calls REDO");
    press(BTN_SHIFT, 0);
    CHECK(note_at(PROJ_STEP_TICKS) == 64, "redo restored the STEP edit");

    /* An AUTOM lane edit on top of a STEP edit: the two stack entries undo
     * in the order they were pushed. */
    reset();
    p = pat();
    proj_pattern_set_length(p, 16u * PROJ_STEP_TICKS);
    add_step(p, 0u, 60);
    proj_pattern_t before_step = *p;
    add_step(p, PROJ_STEP_TICKS, 64);
    s_undo_now_ms += 1000u;
    composer_undo_push(0, 0, &before_step, 0u, "STEP");
    p->lane[0].used = 1;
    p->lane[0].count = 1;
    p->lane[0].ev[0].tick = 0;
    p->lane[0].ev[0].value = 0.5f;
    proj_pattern_t before_autom = *p;
    p->lane[0].ev[0].value = 0.9f;
    s_undo_now_ms += 1000u;
    composer_undo_push(0, 0, &before_autom, 0u, "AUTOM");

    tap(BTN_FILL);
    CHECK(pat()->lane[0].ev[0].value > 0.49f &&
          pat()->lane[0].ev[0].value < 0.51f &&
          note_at(PROJ_STEP_TICKS) == 64,
          "first undo reverts the newer AUTOM edit");
    tap(BTN_FILL);
    CHECK(note_at(PROJ_STEP_TICKS) == -1, "second undo reverts the STEP edit");
}

static void test_clear_step_and_undo(void)
{
    reset();
    proj_pattern_t *p = pat();
    proj_pattern_set_length(p, 16u * PROJ_STEP_TICKS);
    add_step(p, 0u, 60);
    seq_lane_step_t *cell = seq_lane_cell(&p->lanes, 1, 0);

    if (cell) {
        cell->flags |= SEQ_LANE_FLAG_ON | SEQ_LANE_FLAG_LOCKED;
        cell->note = 61;
    }
    CHECK(note_at(0u) == 60 && cell &&
          (cell->flags & SEQ_LANE_FLAG_ON), "STEP has content before CLEAR");

    tap(BTN_MASTER_FX);
    CHECK(note_at(0u) == -1, "VIEW CLEARs the STEP notes");
    cell = seq_lane_cell(&pat()->lanes, 1, 0);
    CHECK(cell && !(cell->flags & SEQ_LANE_FLAG_ON) &&
          !(cell->flags & SEQ_LANE_FLAG_LOCKED),
          "VIEW CLEARs lane cells and GEN user locks");
    CHECK(strcmp(s_toast_head, "CLEARED") == 0, "CLEAR shows the toast");

    tap(BTN_FILL);
    CHECK(note_at(0u) == 60, "FILL restores the cleared STEP notes");
    cell = seq_lane_cell(&pat()->lanes, 1, 0);
    CHECK(cell && (cell->flags & SEQ_LANE_FLAG_ON) &&
          (cell->flags & SEQ_LANE_FLAG_LOCKED),
          "undo restores steps and user locks");
    /* Check recorded steps + multi-bar looper clear & immediate grid refresh. */
    reset();
    p = pat();
    proj_pattern_set_length(p, 32u * PROJ_STEP_TICKS);
    {
        uint32_t qt = 0u;
        int grid_before = 0, grid_after = 0, inval_before;

        g_u1.rec_looper_active = 1u;
        g_u3_live_notes[0].active = 1u;
        CHECK(composer_rec_live_note_on(&g_u1, p, 0u, 60u, 100u, &qt) == 0,
              "record note at step 0");
        CHECK(composer_rec_live_note_on(&g_u1, p, 20u * PROJ_STEP_TICKS,
                                        64u, 100u, &qt) == 0,
              "record multi-bar note at step 20");
        step_lane_invalidate();
        step_lane_enter(0, p);
        step_lane_publish(&g_u1, 0, -1);
        for (int l = 0; l < 8; l++) grid_before |= (int)g_u1.step_grid_mask[l];
        CHECK(grid_before != 0 && note_at(0u) == 60 &&
              note_at(20u * PROJ_STEP_TICKS) == 64 &&
              p->lanes.steps > SEQ_LANE_STEPS,
              "recorded multi-bar steps populate grid mask");

        inval_before = s_led_inval;
        tap(BTN_MASTER_FX);
        for (int l = 0; l < 8; l++) grid_after |= (int)g_u1.step_grid_mask[l];
        CHECK(!proj_pattern_has_lanes(pat()),
              "CLEAR drops recorded multi-bar lane steps");
        CHECK(grid_after == 0,
              "CLEAR immediately zeroes step_grid_mask via step_lane_enter");
        CHECK(pat()->lanes.steps <=
              (uint16_t)(pat()->lanes.pages * SEQ_LANE_STEPS),
              "CLEAR keeps multi-bar lane pages backing pat->lanes.steps");
        CHECK(g_u1.rec_looper_active == 0u && !g_u3_live_notes[0].active,
              "CLEAR cancels in-flight live recording state");
        CHECK(s_led_inval > inval_before,
              "CLEAR invalidates LED frame so pads refresh while stopped");
    }
}

static void test_clear_autom_and_inert(void)
{
    reset();
    proj_pattern_t *p = pat();

    proj_pattern_set_length(p, 16u * PROJ_STEP_TICKS);
    p->lane[2].used = 1;
    p->lane[2].count = 2;
    p->lane[2].ev[0].value = 0.2f;
    p->lane[2].ev[1].value = 0.8f;
    g_u1.mode = UI_MODE_AUTOM;
    g_u1.autom_lane = 2;
    tap(BTN_MASTER_FX);
    CHECK(p->lane[2].count == 0, "VIEW CLEARs the AUTOM lane");
    CHECK(strcmp(s_toast_head, "CLEARED") == 0, "AUTOM CLEAR toasts");
    tap(BTN_FILL);
    CHECK(pat()->lane[2].count == 2, "FILL restores the AUTOM lane");

    /* SOUND/FILTER/MIX are inert. */
    g_u1.mode = UI_MODE_SOUND;
    s_toast_n = 0;
    tap(BTN_MASTER_FX);
    CHECK(s_toast_n == 0, "SOUND CLEAR is inert");
    g_u1.mode = UI_MODE_MIX;
    tap(BTN_MASTER_FX);
    CHECK(s_toast_n == 0, "MIX CLEAR is inert");
}

/* A MIX fader pad (rows 4-7) sets the level the sound plays; the project
 * must store the same level, or a save loses it and the screen disagrees
 * with the sound (memprobe_action.py, MIX pads r5-r8). */
static void test_mix_fader_stores_level(void)
{
    int row;

    for (row = 4; row <= 7; row++) {
        reset();
        g_u1.mode = UI_MODE_MIX;
        proj_get()->track[2].level = 0.48f;
        g_u1_trk_base_vol[2] = 0.48f;
        pad(row, 2);
        CHECK(fabsf(g_u1_trk_base_vol[2] -
                    composer_mix_fader_level_for_row(row) * MIX_LEVEL_FULL) < 1e-6f,
              "MIX fader pad sets the played level");
        CHECK(fabsf(proj_get()->track[2].level - g_u1_trk_base_vol[2]) < 1e-6f,
              "MIX fader pad stores the level it plays");
    }
}

/* The MIX VOL knob reaches 0 dB at its top.  The knob used to scale 0..1 to
 * 0..0.80 gain, so the highest level was -1.9 dB, while a LEVEL automation
 * lane plays its 0..1 value straight as gain (main.c) and so reached 0 dB:
 * the cap only showed "sometimes".  Both now share MIX_LEVEL_FULL. */
static void test_mix_level_reaches_0db(void)
{
    reset();
    g_u1.mode = UI_MODE_MIX;
    g_u1.hl_index = 0;
    g_track = 3;
    g_u1_trk_base_vol[3] = 0.48f;
    proj_get()->track[3].level = 0.48f;
    u1_nav_adjust(400, 0, 0);
    CHECK(fabsf(g_u1_trk_base_vol[3] - 1.0f) < 1e-6f,
          "MIX VOL at the top is unity gain (0 dB), not 0.80 (-1.9 dB)");
    CHECK(fabsf(proj_get()->track[3].level - 1.0f) < 1e-6f,
          "MIX VOL at the top stores unity gain");
    CHECK(g_u1.track_vol[3] == 127, "MIX VOL at the top shows 127");
    /* A level loaded from a project keeps its gain on the first detent. */
    g_u1_trk_base_vol[3] = 0.80f;
    proj_get()->track[3].level = 0.80f;
    u1_nav_adjust(1, 0, 0);
    CHECK(g_u1_trk_base_vol[3] > 0.80f && g_u1_trk_base_vol[3] < 0.81f,
          "one detent up from 0.80 moves a little, it does not jump");
    /* The top fader pad (row 4) is unity gain, as a literal, so a scale
     * regression cannot hide behind MIX_LEVEL_FULL. */
    pad(4, 3);
    CHECK(fabsf(g_u1_trk_base_vol[3] - 1.0f) < 1e-6f,
          "the top MIX fader pad is unity gain");
}

static void test_patterns_randomize_hook(void)
{
    reset();
    g_u1.mode = UI_MODE_STEP;
    g_shift = 0;
    tap(BTN_PATTERNS);
    CHECK(strcmp(g_status, "RANDOMIZE") == 0,
          "PATTERNS plain dispatches RANDOMIZE (weak default is a no-op)");
    g_shift = 1;
    tap(BTN_PATTERNS);
    CHECK(strcmp(g_status, "MUTATE") == 0,
          "Shift+PATTERNS dispatches MUTATE");
    g_shift = 0;

    /* Session pages ignore it. */
    g_u1.mode = UI_MODE_SESSION;
    g_status[0] = 0;
    tap(BTN_PATTERNS);
    CHECK(g_status[0] == 0, "session pages ignore RANDOMIZE");
}

static void test_save_and_retired_combos(void)
{
    reset();
    g_u1.mode = UI_MODE_STEP;
    tap(BTN_SAVE);
    CHECK(s_save_calls == 1, "SAVE runs the project save path");
    CHECK(strcmp(s_toast_head, "SAVED") == 0, "SAVE toasts SAVED");

    /* Shift+FILL is REDO, not the old undo alias; Shift+PATTERNS is MUTATE,
     * not the old redo alias. */
    reset();
    g_u1.mode = UI_MODE_STEP;
    g_shift = 1;
    tap(BTN_PATTERNS);
    CHECK(s_undo_n == 0 && strcmp(g_status, "MUTATE") == 0,
          "Shift+PATTERNS no longer redoes");
    g_shift = 0;

    /* VIEW never opens the FX/SETTINGS overlays. */
    reset();
    tap(BTN_MASTER_FX);
    CHECK(g_u1_master_overlay == 0 && g_u1_mod_overlay == 0,
          "VIEW no longer opens FX or MOD");
    press(BTN_SHIFT, 1);
    tap(BTN_MASTER_FX);
    press(BTN_SHIFT, 0);
    CHECK(g_u1_master_overlay == 0 && g_u1_mod_overlay == 0,
          "Shift+VIEW no longer opens an overlay");
}


/* The current hardware map through the real pad dispatcher: REC at
 * 18/R0, FX at 18/R6, the five settings pads at 18/R1..R5, MOD at 19/R3,
 * and no dead entry for the retired View / Shift+View / Shift+PLAY. */
static void test_pad_map_join(void)
{
    int r;

    reset();

    /* REC (18/R0): the one record control. */
    CHECK(g_u1.rec_armed == 0, "REC starts disarmed");
    pad(0, 18);
    CHECK(g_u1.rec_armed == 1, "REC pad at 18/R0 arms");
    pad(0, 18);
    CHECK(g_u1.rec_armed == 0, "REC pad at 18/R0 disarms");

    /* FX (18/R6): opens and closes the section overlay. */
    pad(6, 18);
    CHECK(g_u1_master_overlay == 1, "FX pad at 18/R6 opens the section");
    pad(6, 18);
    CHECK(g_u1_master_overlay == 0, "FX pad at 18/R6 closes the section");

    /* A track change with FX open brings that track's page up. */
    reset();
    pad(6, 18);                 /* FX overlay */
    g_fx_follow_track = -1;
    pad(0, 17);                 /* track selector T09 */
    CHECK(g_track == 8, "a track pad selects T09 with FX open");
    CHECK(g_fx_follow_track == 8, "MASTER FX follows the selected track");

    /* Settings pads 18/R1..R5 each land on their own page. */
    for (r = 1; r <= 5; r++) {
        pad(r, 18);
        CHECK(g_u1.mode == UI_MODE_MIDI + (r - 1),
              "a settings pad lands on its page");
        CHECK(g_u1_master_overlay == 0 && g_u1_mod_overlay == 0,
              "a settings pad closes the overlays");
    }

    /* MOD (19/R3): opens the pin matrix, a second tap closes it. */
    reset();
    pad(3, 19);
    CHECK(g_u1_mod_overlay == 1 && u4_active_overlay() == U4_OV_MOD,
          "MOD pad at 19/R3 opens the MOD page");
    pad(3, 19);
    CHECK(g_u1_mod_overlay == 0, "a second MOD pad tap closes it");

    /* VIEW (CLEAR) on the MOD page really removes the focused pin. */
    pad(3, 19);
    pad(0, 0);                     /* L1 -> first destination: patch + focus */
    CHECK(mod_pins_copy(0, (mod_pin_t[16]){0}) == 0,
          "MOD pins readable");
    {
        mod_pin_t pins[MOD_PINS_PER_TRACK];
        int n0 = 0;

        CHECK(mod_pins_copy(0, pins) == 0, "MOD pins readable");
        for (r = 0; r < MOD_PINS_PER_TRACK; r++)
            if (mod_pin_used(&pins[r])) n0++;
        CHECK(n0 == 1, "a pad tap patched one pin");
        tap(BTN_MASTER_FX);
        CHECK(mod_pins_copy(0, pins) == 0, "MOD pins readable after CLEAR");
        n0 = 0;
        for (r = 0; r < MOD_PINS_PER_TRACK; r++)
            if (mod_pin_used(&pins[r])) n0++;
        CHECK(n0 == 0, "VIEW clears the focused MOD pin");
        CHECK(strcmp(g_status, "CLEARED MOD") == 0, "CLEAR reports MOD");
    }

    /* Shift+PLAY has no record alias; VIEW and Shift+VIEW never open an
     * overlay from a plain page. */
    reset();
    press(BTN_SHIFT, 1);
    tap(16);
    press(BTN_SHIFT, 0);
    CHECK(g_u1.rec_armed == 0 && g_u1.rec_recording == 0 &&
          g_u1.step_rec_active == 0, "Shift+PLAY is inert");
    tap(BTN_MASTER_FX);
    CHECK(g_u1_master_overlay == 0 && g_u1_mod_overlay == 0,
          "VIEW clears, it never opens an overlay");
}

/* An armed REC survives page and mode navigation.  Arming first and then
 * walking to the screen you will play on is the normal workflow; only the
 * REC pad itself (or a count-in cancel) changes the arm. */
static void test_rec_stays_armed_across_pages(void)
{
    reset();

    pad(0, 18);                 /* REC arms */
    CHECK(g_u1.rec_armed == 1, "REC arms before navigation");
    CHECK(strcmp(g_status, "REC ARMED") == 0, "arming reports REC ARMED");

    pad(1, 19);                 /* SOUND page pad */
    CHECK(g_u1.mode == UI_MODE_SOUND, "the SOUND page pad changes screen");
    CHECK(g_u1.rec_armed == 1, "a page pad keeps REC armed");
    CHECK(strcmp(g_status, "REC OFF") != 0,
          "a page pad does not report REC OFF");

    pad(1, 18);                 /* MIDI mode pad */
    CHECK(g_u1.mode == UI_MODE_MIDI, "the MIDI mode pad changes screen");
    CHECK(g_u1.rec_armed == 1, "a mode pad keeps REC armed");

    pad(6, 18);                 /* FX overlay */
    CHECK(g_u1_master_overlay == 1, "FX opens with REC armed");
    CHECK(g_u1.rec_armed == 1, "the FX pad keeps REC armed");

    pad(0, 18);                 /* REC is still the one disarm */
    CHECK(g_u1.rec_armed == 0, "the REC pad still disarms");
}

/* Shift+PREV goes home (the carousel) and stays there; it never toggles.
 * On SOUND, Shift+PREV returns to the engine carousel only when paused. */
static void test_shift_prev_goes_home(void)
{
    const int prev = 15;

    reset();
    s_car_open = 0;
    s_car_toggles = 0;
    g_u1.mode = UI_MODE_STEP;
    press(BTN_SHIFT, 1);
    tap(prev);
    CHECK(s_car_open == 1, "STEP: Shift+PREV opens the SOURCE carousel");
    tap(prev);
    tap(prev);
    CHECK(s_car_open == 1 && s_car_toggles == 1,
          "STEP: Shift+PREV at home stays at home (no toggle)");
    press(BTN_SHIFT, 0);

    reset();
    g_u1.mode = UI_MODE_SOUND;
    g_u1.page = 1;
    g_playing = 0;
    press(BTN_SHIFT, 1);
    tap(prev);
    CHECK(g_u1.page == 0, "SOUND: Shift+PREV when paused returns to carousel");
    tap(prev);
    CHECK(g_u1.page == 0, "SOUND: Shift+PREV at carousel stays at carousel");

    g_u1.page = 1;
    g_playing = 1;
    tap(prev);
    CHECK(g_u1.page == 1,
          "SOUND: Shift+PREV while playing stays off the carousel");
    press(BTN_SHIFT, 0);
}

/* AUTOM: the LANE row's push opens the lane menu, where MUTE lives now that
 * the main cell is BYPASS.  The BYPASS cell takes the destination over
 * without touching the lane's MUTE. */
static void test_autom_bypass_cell(void)
{
    proj_pattern_t *p;
    proj_lane_t *lane;
    int li;

    reset();
    p = pat();
    li = proj_lane_add(p, PROJ_DEST_PAN, 0);
    lane = proj_lane_get(p, li);
    CHECK(li >= 0 && lane != NULL, "autom bypass lane");
    proj_lane_event_add(lane, 0, 0.4f);
    g_u1.mode = UI_MODE_AUTOM;
    g_u1.track = 0;
    g_track = 0;
    g_u1.autom_lane = (uint8_t)li;
    g_u1.hl_index = 0;
    g_u1_hl_knob = -1;                /* nav rows, not a knob cell */
    g_u1_hl_knob_shift = 0;
    autom_bypass_clear_all();

    u1_nav_adjust(0, 1, 0);           /* encoder push on LANE */
    CHECK(g_u1.hl_index == 0, "LANE push leaves the highlight on LANE");

    g_u1.hl_index = 3;
    u1_nav_adjust(1, 0, 0);           /* turn right */
    CHECK(autom_bypassed(0, PROJ_DEST_PAN, 0),
          "BYPASS right turn takes the destination over");
    u1_nav_adjust(0, 1, 0);           /* push toggles back */
    CHECK(!autom_bypassed(0, PROJ_DEST_PAN, 0),
          "BYPASS push re-engages the destination");
    u1_nav_adjust(1, 0, 0);
    u1_nav_adjust(-1, 0, 0);
    CHECK(!autom_bypassed(0, PROJ_DEST_PAN, 0),
          "BYPASS left turn re-engages the destination");

    autom_bypass_clear_all();
}

/* PROJECT questions: NEXT answers yes, PREV answers no; the encoder push
 * and FILL no longer answer (owner's choice, 2026-12-01). */
static int s_prj_loads;
static int prj_list(void *u, ui_project_entry_t *out, int max)
{
    (void)u;
    if (max < 2) return 0;
    memset(out, 0, 2 * sizeof *out);
    strcpy(out[0].name, "AAA.PS2");
    strcpy(out[1].name, "BBB.PS2");
    return 2;
}
static int prj_load(void *u, const char *n) { (void)u; (void)n; s_prj_loads++; return 0; }
static int prj_dirty(void *u) { (void)u; return 1; }

static void test_project_confirm_next_prev(void)
{
    const int prev = 15, next = 17;
    static const ui_project_io_t io = {
        .list = prj_list, .load = prj_load, .dirty = prj_dirty
    };

    reset();
    ui_project_set_io(&io);
    g_u1_project_overlay = 1;
    ui_project_enter(&g_ui_ctx);
    s_prj_loads = 0;

    tap(BTN_ENC);                       /* load the highlighted file: asks */
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM,
          "PROJECT: loading over unsaved work asks");
    tap(BTN_ENC);
    tap(BTN_FILL);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM && s_prj_loads == 0,
          "PROJECT: PUSH and FILL do not answer the question");
    tap(prev);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_LIST && s_prj_loads == 0,
          "PROJECT: PREV answers no");
    tap(BTN_ENC);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM, "asks again");
    tap(next);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_LIST && s_prj_loads == 1,
          "PROJECT: NEXT answers yes and loads");
    g_u1_project_overlay = 0;
    ui_project_set_io(NULL);
}

/* PLAY on a playing generator stops the transport and leaves the generator
 * selected: it must not hand the track back to STEP (owner, 2026-12-02). */
static void test_stop_keeps_generator(void)
{
    reset();
    s_gen_active = 1;
    s_to_step_calls = 0;
    g_playing = 1;
    g_u1.playing = 1;
    tap(16);
    CHECK(g_playing == 0, "PLAY stops the transport");
    CHECK(s_to_step_calls == 0, "stop leaves the generator selected");
    s_gen_active = 0;
}

/* Choosing a generator on the SOURCE carousel asks the control side to give
 * the track a clip (it makes one only when the track has none); choosing
 * STEP does not (owner, 2026-12-02). */
static void test_carousel_gen_ensures_clip(void)
{
    reset();
    g_track = 2;
    g_u1.track = 2;
    s_car_open = 1;
    s_ensure_n = 0;
    s_gen_active = 0;
    s_gen_armed = -1;
    u1_nav_adjust(0, 1, 0);           /* push: STEP chosen */
    CHECK(s_ensure_n == 0, "carousel: STEP asks for no clip");
    s_car_open = 1;
    s_gen_active = 1;
    u1_nav_adjust(0, 1, 0);           /* push: a generator, stopped */
    CHECK(s_ensure_n == 1 && s_ensure_track == 2,
          "carousel: a generator asks for a clip on its track");
    s_car_open = 1;
    s_gen_active = 0;
    s_gen_armed = 7;
    g_playing = 1;
    u1_nav_adjust(0, 1, 0);           /* push: a generator armed while playing */
    CHECK(s_ensure_n == 2, "carousel: an armed generator asks for a clip too");
    g_playing = 0;
    s_gen_active = 0;
    s_gen_armed = -1;
    s_car_open = 0;
}


/* Shift+VIEW is never CLEAR: on STEP it switches LANES/PIANO, generators
 * included, and on the other pages it never deletes anything (owner,
 * 2026-12-05). */
static void test_shift_view_never_clears(void)
{
    proj_pattern_t *p;
    int v0;

    reset();
    p = pat();
    proj_pattern_set_length(p, 16u * PROJ_STEP_TICKS);
    add_step(p, 0u, 60);
    g_u1.mode = UI_MODE_STEP;
    s_gen_active = 1;
    v0 = step_lane_view(0, 0);
    press(BTN_SHIFT, 1);
    tap(BTN_MASTER_FX);
    press(BTN_SHIFT, 0);
    CHECK(note_at(0u) == 60, "Shift+VIEW on a generator keeps the notes");
    CHECK(step_lane_view(0, 0) != v0 && strcmp(s_toast_head, "STEP VIEW") == 0,
          "Shift+VIEW on a generator switches LANES/PIANO");
    s_gen_active = 0;
    press(BTN_SHIFT, 1);
    tap(BTN_MASTER_FX);
    press(BTN_SHIFT, 0);
    CHECK(note_at(0u) == 60 && step_lane_view(0, 0) == v0,
          "Shift+VIEW on STEP switches back without clearing");

    p->lane[2].used = 1;
    p->lane[2].count = 2;
    g_u1.mode = UI_MODE_AUTOM;
    g_u1.autom_lane = 2;
    press(BTN_SHIFT, 1);
    tap(BTN_MASTER_FX);
    press(BTN_SHIFT, 0);
    CHECK(pat()->lane[2].count == 2 && strcmp(s_toast_head, "CLEARED") != 0,
          "Shift+VIEW on AUTOM does not clear the lane");
    (void)step_lane_toggle_view(0, 0);     /* back to the start view */
    tap(BTN_MASTER_FX);
    CHECK(pat()->lane[2].count == 0, "plain VIEW still CLEARs");
}

/* FILTER keeps SOUND's playable keyboard on pad rows 2..7. */
static void test_filter_keyboard(void)
{
    u4_mode_ops_t ops;
    uint8_t led[8][16];

    reset();
    g_u1.mode = UI_MODE_FILTER;
    s_snd_pad_n = 0;
    pad(5, 3);
    CHECK(s_snd_pad_n == 1 && s_snd_pad_row == 5,
          "a FILTER pad on rows 2..7 plays SOUND's keyboard");
    pad(0, 3);
    CHECK(s_snd_pad_n == 1, "FILTER rows 0..1 (SOUND's slots) are inert");
    CHECK(u4_mode_ops(UI_MODE_FILTER, U4_OV_NONE, &ops) && ops.leds,
          "FILTER has LEDs");
    ops.leds(&g_ui_ctx, led);
    CHECK(led[0][0] == 0 && led[1][15] == 0 && led[2][0] == 0x11 &&
          led[7][15] == 0x11, "FILTER lights the keyboard rows only");
}

/* Issue #1 + #6: Push-Hold Encoder + Twist (±1/32 ST), Shift+Push-Hold Encoder
 * + Twist (±1 ST), Shift+Pad multi-select blocking Shift map, PREV/NEXT keeping
 * multi-select, and VIEW CLEAR still clearing the whole pattern. */
static void test_step_enc_fine_and_multi_select(void)
{
    proj_pattern_t *p;
    hal_event ev;

    reset();
    p = pat();
    proj_pattern_set_length(p, 32u * PROJ_STEP_TICKS);
    g_u1.mode = UI_MODE_STEP;
    step_lane_enter(0, p);
    /* Place 3 notes at (0,0), (0,2), (1,4). */
    pad(0, 0);
    pad(0, 2);
    pad(1, 4);
    CHECK(step_lane_on(0, 0, 0) && step_lane_on(0, 0, 2) &&
          step_lane_on(0, 1, 4), "3 notes placed on STEP grid");

    /* Shift+Tap (0,0) and (0,2): multi-select without Shift map popup. */
    press(BTN_SHIFT, 1);
    pad(0, 0);
    CHECK(g_shift_used == 1 && g_u1_shift_map_block == 1,
          "Shift+pad marks shift used and blocks Shift map");
    pad(0, 2);
    press(BTN_SHIFT, 0);
    CHECK(step_lane_sel_count(0) == 2 &&
          step_lane_is_selected(0, 0, 0) &&
          step_lane_is_selected(0, 0, 2),
          "Shift+Tap selected 2 notes");

    /* Hold-Encoder + Twist (2 detents) on LENGTH: fine=1, shift=0, release keeps selection! */
    g_u1.hl_index = STEP_PARAM_LEN;
    g_u1_hl_knob = -1;
    s_turn_n = 0;
    press(BTN_ENC, 1);
    u1_nav_adjust(1, 0, 0);
    CHECK(s_turn_n == 1 && s_turn_knob == STEP_PARAM_LEN &&
          s_turn_delta == 1 && s_turn_shift == 0 && s_turn_fine == 1,
          "Hold-Enc detent #1 passes fine=1, shift=0");
    /* Detent #2 has g_u1_hl_knob == STEP_PARAM_LEN from takeover: must still pass fine=1! */
    u1_nav_adjust(1, 0, 0);
    CHECK(s_turn_n == 2 && s_turn_knob == STEP_PARAM_LEN &&
          s_turn_delta == 1 && s_turn_shift == 0 && s_turn_fine == 1,
          "Hold-Enc detent #2 still passes fine=1, shift=0");
    press(BTN_ENC, 0);
    CHECK(step_lane_sel_count(0) == 2,
          "releasing encoder after Hold+Twist does NOT clear selection");

    /* Shift + Hold-Encoder + Twist (2 detents) on LENGTH: fine=1, shift=1, blocks Shift map. */
    s_turn_n = 0;
    press(BTN_SHIFT, 1);
    press(BTN_ENC, 1);
    CHECK(g_shift_used == 1 && g_u1_shift_map_block == 1,
          "Shift+Hold-Enc blocks Shift map");
    u1_nav_adjust(1, 0, 0);
    CHECK(s_turn_n == 1 && s_turn_knob == STEP_PARAM_LEN &&
          s_turn_delta == 1 && s_turn_shift == 1 && s_turn_fine == 1,
          "Shift+Hold-Enc detent #1 passes shift=1, fine=1");
    u1_nav_adjust(-1, 0, 0);
    CHECK(s_turn_n == 2 && s_turn_knob == STEP_PARAM_LEN &&
          s_turn_delta == -1 && s_turn_shift == 1 && s_turn_fine == 1,
          "Shift+Hold-Enc detent #2 still passes shift=1, fine=1");
    press(BTN_ENC, 0);
    press(BTN_SHIFT, 0);
    CHECK(step_lane_sel_count(0) == 2,
          "releasing encoder after Shift+Hold+Twist keeps selection");

    /* NEXT/PREV page move preserves multi-note selection (> 1). */
    (void)ev;
    tap(17); /* NEXT */
    CHECK(g_u1.step_first == 1 && step_lane_sel_count(0) == 2,
          "NEXT preserves multi-select across scroll");

    /* Turning K3 at min/max leaves g_u1_hl_knob=2 while g_u1.hl_index may
     * still be 0: pressing BTN_ENC must preserve LENGTH focus before clearing
     * the takeover so Hold-Enc fine-tune still targets LENGTH. */
    g_u1.hl_index = 0;
    g_u1_hl_knob = STEP_PARAM_LEN;
    g_bt_takeover.active = true;
    s_turn_n = 0;
    press(BTN_ENC, 1);
    u1_nav_adjust(-1, 0, 0);
    press(BTN_ENC, 0);
    CHECK(g_u1.hl_index == STEP_PARAM_LEN && s_turn_n == 1 &&
          s_turn_knob == STEP_PARAM_LEN && s_turn_fine == 1 &&
          step_lane_sel_count(0) == 2,
          "takeover hl_knob transfers to hl_index before BTN_ENC fine-tune");

    /* VIEW (CLEAR) still clears the ENTIRE pattern (all 3 notes), never delete-selected! */
    tap(BTN_MASTER_FX);
    CHECK(!step_lane_on(0, 0, 0) && !step_lane_on(0, 0, 2) &&
          !step_lane_on(0, 1, 4),
          "VIEW CLEAR still clears entire pattern even with multi-select active");

    /* Quick encoder click on LENGTH without twisting clears selection. */
    pad(0, 0);
    press(BTN_SHIFT, 1);
    pad(0, 0);
    press(BTN_SHIFT, 0);
    CHECK(step_lane_sel_count(0) == 1, "note selected");
    g_u1.hl_index = STEP_PARAM_LEN;
    tap(BTN_ENC);
    CHECK(step_lane_sel_count(0) == 0,
          "quick encoder click on LENGTH without twist still clears selection");
}

/* step-12: a STEP pad held while the pads go to another page (or an
 * overlay) never sends its release to STEP; back on STEP every other row
 * must still place notes and the phantom pad must not paint. */
static void pad_edge(int row, int col, int down)
{
    hal_event ev;

    memset(&ev, 0, sizeof ev);
    ev.id = row * 20 + col;
    ev.value = down;
    pad_event(&ev);
}

static void test_step_gesture_survives_page_trip(void)
{
    reset();
    if (step_lane_view(0, 0) != STEP_VIEW_LANES)
        (void)step_lane_toggle_view(0, 0);
    if (step_lane_view(1, 0) != STEP_VIEW_LANES)
        (void)step_lane_toggle_view(1, 0);
    step_lane_init();
    step_lane_enter(0, pat());
    pad_edge(0, 3, 1);          /* hold a STEP pad */
    pad(1, 19);                 /* SOUND page */
    pad_edge(0, 3, 0);          /* released on SOUND */
    pad(0, 19);                 /* back to STEP */
    CHECK(g_u1.mode == UI_MODE_STEP, "back on STEP");
    pad(2, 5);
    CHECK(step_lane_on(0, 2, 5), "row 2 places a note after the page trip");
    pad(0, 7);
    CHECK(step_lane_on(0, 0, 7) && !step_lane_on(0, 0, 3),
          "row 0 taps its own pad, no paint from the phantom pad");

    /* The same through an overlay: FX opens over STEP, the release goes
     * to the overlay. */
    pad_edge(4, 2, 1);
    pad(6, 18);                 /* FX overlay */
    pad_edge(4, 2, 0);
    pad(6, 18);                 /* FX closes */
    pad(5, 9);
    CHECK(step_lane_on(0, 5, 9) && !step_lane_on(0, 4, 2),
          "rows answer after an overlay trip");

    /* Holding a pad across a track switch must drop s_pad_step so the
     * release does not land on the new track. */
    proj_pattern_set_length(u2_active_pattern(0), 32u * PROJ_STEP_TICKS);
    step_lane_invalidate();
    step_lane_enter(0, u2_active_pattern(0));
    g_u1.step_first = 16;
    pad_edge(1, 4, 1);          /* held on Track 0 at abs_step=20 */
    pad(1, 16);                 /* T02: switch to Track 1 */
    CHECK(g_track == 1, "switched to Track 1");
    pad_edge(1, 4, 0);          /* release after track switch */
    CHECK(!step_lane_on(1, 1, 20) && !step_lane_on(1, 1, 4),
          "track switch drops stale s_pad_step so release does not edit T02");
    /* step-16: select_track() on STEP must reload s_lane before publish so
     * g_u1.step_grid_mask reflects Track 1's pattern immediately. */
    {
        proj_pattern_t *p1 = u2_active_pattern(1);

        reset();
        step_lane_init();
        add_step(p1, 4u * PROJ_STEP_TICKS, 64);
        select_track(1);
        CHECK((g_u1.step_grid_mask[0] & (1u << 4)) != 0,
              "select_track() reloads s_lane before step_lane_publish");
        step_lane_init();
    }
}

/* step-18 + input-9 + seq-17 pt 2:
 * (1) GEN encoder push must not activate fake Step Lock.
 * (2) Shift+ENC and Hold-ENC+Twist keep g_u1_hl_knob across takeover.
 * (3) u1_reset_knob_default resets K5 TEMPO only when !u1_core_knobs(), and
 *     retired Shift+K5 never emits CMD_TRACK_MUTE. */
static void test_gen_push_and_enc_takeover(void)
{
    reset();
    step_lane_init();
    s_gen_active = 1;
    g_u1.mode = UI_MODE_STEP;
    u1_nav_adjust(0, 1, 0);
    CHECK(step_lane_sel_count(0) == 0 && g_u1.step_held_row == -1,
          "GEN encoder push does not activate fake Step Lock");

    /* Shift+ENC on GEN K5 (ALGO 1) with u1_core_knobs()=1 must NOT reset
     * global TEMPO (120 BPM). */
    s_core_knobs = 1;
    s_tempo_reset_n = 0;
    s_apply_n = 0;
    g_u1_hl_knob = 5;
    g_u1_hl_knob_shift = 0;
    g_bt_takeover.active = true;
    press(BTN_SHIFT, 1);
    press(BTN_ENC, 1);
    press(BTN_ENC, 0);
    press(BTN_SHIFT, 0);
    CHECK(s_tempo_reset_n == 0 && s_apply_n > 0 && s_apply_knob == 5,
          "GEN Shift+ENC on K5 resets page knob, never global TEMPO");

    /* Non-core screen (u1_core_knobs()=0): Shift+ENC on K5 resets TEMPO,
     * and retired Shift+K5 layer (g_u1_hl_knob_shift=1) never pushes MUTE. */
    s_core_knobs = 0;
    s_tempo_reset_n = 0;
    s_mute_cmd_n = 0;
    g_u1_hl_knob = 5;
    g_u1_hl_knob_shift = 0;
    g_bt_takeover.active = true;
    press(BTN_SHIFT, 1);
    press(BTN_ENC, 1);
    press(BTN_ENC, 0);
    press(BTN_SHIFT, 0);
    CHECK(s_tempo_reset_n == 1,
          "non-core Shift+ENC on K5 resets global TEMPO");

    s_tempo_reset_n = 0;
    s_mute_cmd_n = 0;
    g_u1_hl_knob = 5;
    g_u1_hl_knob_shift = 1;
    g_bt_takeover.active = true;
    press(BTN_SHIFT, 1);
    press(BTN_ENC, 1);
    press(BTN_ENC, 0);
    press(BTN_SHIFT, 0);
    CHECK(s_tempo_reset_n == 0 && s_mute_cmd_n == 0 && g_seq_cmd.head == g_seq_cmd.tail,
          "retired Shift+K5 reset never pushes CMD_TRACK_MUTE");
    s_gen_active = 0;

    /* input-9: Hold-ENC+Twist on FILTER (has_mops) preserves g_u1_hl_knob=7
     * and passes fine=1 to u1_apply_knob_turn(). */
    reset();
    g_u1.mode = UI_MODE_FILTER;
    g_u1_hl_knob = 7;
    g_u1_hl_knob_shift = 0;
    g_bt_takeover.active = true;
    s_apply_n = 0;
    s_apply_knob = -1;
    s_apply_fine = 0;
    press(BTN_ENC, 1);
    u1_nav_adjust(1, 0, 0);
    press(BTN_ENC, 0);
    CHECK(s_apply_n == 1 && s_apply_knob == 7 && s_apply_fine == 1,
          "Hold-ENC+Twist on FILTER keeps g_u1_hl_knob and passes fine=1");
    s_core_knobs = 0;

    /* Plain BTN_ENC push while a knob popup is active (g_u1_hl_knob >= 0) must
     * NOT be swallowed:
     * (a) AUTOM DEST (hl==1) opens SELECT AUTOM DEST choice popup.
     * (b) MIX SEND FADER (hl==4) toggles send_post AND keeps its new takeover
     *     popup active after BTN_ENC press + release.
     * (c) Shift+ENC with g_u1_hl_knob >= 0 still resets the highlighted knob. */
    reset();
    g_u1.mode = UI_MODE_AUTOM;
    g_u1.hl_index = 1; /* DEST */
    g_u1_hl_knob = 2;  /* K3 just turned */
    g_bt_takeover.active = true;
    tap(BTN_ENC);
    CHECK(g_u1_choice.active == 1 && g_u1_choice.kind == U1_CH_AUTOM_DEST &&
          g_u1_hl_knob == -1 && !g_bt_takeover.active,
          "plain BTN_ENC push during AUTOM takeover opens AUTOM DEST choice");

    reset();
    g_u1.mode = UI_MODE_MIX;
    g_u1.hl_index = 4; /* SEND FADER */
    proj_get()->track[0].send_post = 0u;
    g_u1_hl_knob = 4;
    g_bt_takeover.active = true;
    tap(BTN_ENC);
    CHECK(proj_get()->track[0].send_post == 1u &&
          g_bt_takeover.active == true && g_u1_hl_knob == -1,
          "plain BTN_ENC push on MIX hl==4 toggles send_post and keeps takeover");

    reset();
    g_u1.mode = UI_MODE_AUTOM;
    g_u1.hl_index = 1;
    g_u1_hl_knob = 2;
    g_u1_hl_knob_shift = 0;
    g_bt_takeover.active = true;
    s_apply_n = 0;
    s_apply_knob = -1;
    press(BTN_SHIFT, 1);
    tap(BTN_ENC);
    press(BTN_SHIFT, 0);
    CHECK(s_apply_n > 0 && s_apply_knob == 2 && !g_u1_choice.active,
          "Shift+ENC on AUTOM with active hl_knob still resets the knob");
}

/* step-30: CLEAR (VIEW) on STEP ignores an open SOURCE carousel and refuses
 * an active GEN board instead of wiping it to an empty read-only grid. */
static void test_clear_step_respects_gen_and_carousel(void)
{
    reset();
    step_lane_init();
    add_step(pat(), 0u, 60);
    s_car_open = 1;
    tap(BTN_MASTER_FX);
    CHECK(note_at(0u) == 60,
          "VIEW CLEAR ignored while STEP SOURCE carousel is open");
    s_car_open = 0;

    s_gen_active = 1;
    s_toast_head[0] = 0;
    tap(BTN_MASTER_FX);
    CHECK(note_at(0u) == 60 && strcmp(s_toast_head, "GEN ACTIVE") == 0,
          "VIEW CLEAR refuses active GEN board with toast and keeps notes");
    s_gen_active = 0;
}

/* input-10: held A/B must NOT arm g_u1_key_held on has_mops screens, overlays,
 * or carousels (which main.c would otherwise repeat into u1_nav_step). */
static void test_ab_repeat_gated(void)
{
    reset();
    g_u1.mode = UI_MODE_FILTER; /* has_mops */
    press(8, 1);
    CHECK(g_u1_key_held[0] == 0,
          "holding A on has_mops (FILTER) does not arm u1_nav_step repeat");
    press(8, 0);

    reset();
    g_u1.mode = UI_MODE_STEP;
    s_car_open = 1;
    press(11, 1);
    CHECK(g_u1_key_held[1] == 0,
          "holding B on STEP SOURCE carousel does not arm u1_nav_step repeat");
    press(11, 0);
    s_car_open = 0;

    reset();
    g_u1.mode = UI_MODE_STEP;
    press(8, 1);
    CHECK(g_u1_key_held[0] == 1,
          "holding A on plain STEP arms u1_nav_step repeat");
    press(8, 0);
    CHECK(g_u1_key_held[0] == 0, "releasing A disarms repeat");
}

/* store-16 + seq-7 pt 4 + pages-6 + pages-16:
 * (1) PLAY on PROJECT confirm cancels without starting transport.
 * (2) PLAY during count-in cancels count-in without restarting it.
 * (3) SAVE/Shift+SAVE/PLAY/PREV/NEXT do not leak through TEXTENTRY.
 * (4) Shift+PREV HOME jumps directly to page 0 instead of 16x wrapping. */
static void test_play_modal_countin_and_home(void)
{
    static const ui_project_io_t io = {
        .list = prj_list, .load = prj_load, .dirty = prj_dirty,
    };

    /* PROJECT confirm: PLAY cancels confirm without starting transport. */
    reset();
    s_start_xport_n = 0;
    ui_project_set_io(&io);
    g_u1_project_overlay = 1;
    ui_project_enter(&g_ui_ctx);
    tap(BTN_ENC);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM,
          "PROJECT entered CONFIRM phase");
    tap(16); /* PLAY */
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_LIST && s_start_xport_n == 0,
          "PLAY: NO cancels PROJECT confirm without starting transport");
    ui_project_set_io(NULL);
    g_u1_project_overlay = 0;

    /* seq-7 pt 4: PLAY during count-in cancels it without restarting. */
    reset();
    s_start_xport_n = 0;
    g_u1.rec_count_in_remaining = 4u;
    tap(16);
    CHECK(g_u1.rec_count_in_remaining == 0u && s_start_xport_n == 0,
          "PLAY during count-in cancels instead of restarting count-in");

    /* pages-6: TEXTENTRY routes SAVE/PLAY locally and blocks Shift+SAVE/PREV/NEXT. */
    reset();
    step_lane_init();
    proj_pattern_set_length(pat(), 32u * PROJ_STEP_TICKS);
    step_lane_enter(0, pat());
    s_te_active = true;
    s_save_calls = 0;
    s_start_xport_n = 0;
    s_te_btn_save = 0;
    s_te_btn_play = 0;
    g_u1.step_first = 4;
    tap(BTN_SAVE);
    press(BTN_SHIFT, 1);
    tap(BTN_SAVE);
    press(BTN_SHIFT, 0);
    tap(16);
    tap(15);
    tap(17);
    CHECK(s_save_calls == 0 && s_te_btn_save == 1 && s_te_btn_play == 1 &&
          g_u1_project_overlay == 0 && s_start_xport_n == 0 &&
          g_u1.step_first == 4,
          "TEXTENTRY consumes SAVE/PLAY locally and blocks Shift+SAVE/PREV/NEXT");
    s_te_active = false;
    step_lane_init();

    /* pages-16: Shift+PREV HOME jumps directly to page 0. */
    reset();
    g_u1.mode = UI_MODE_SESSION;
    g_u1.page = 1;
    press(BTN_SHIFT, 1);
    tap(15);
    press(BTN_SHIFT, 0);
    CHECK(g_u1.page == 0, "Shift+PREV HOME lands directly on page 0");
}

/* sound-9 (pages-10) + sound-12 + sound-15 pt 2:
 * (1) PATTERNS/Shift+PATTERNS reaches ui_randomize_page() on MOD and FX overlays.
 * (2) FILL reaches SOUND sub-modals (choice/rack) and Shift+FILL reaches PRESETS.
 * (3) SAVE on SOUND PRESETS dispatches UI_BTN_SAVE without save_project(). */
static void test_sound_fx_mod_buttons(void)
{
    /* MOD overlay: RANDOMIZE and MUTATE reach ui_randomize_page(). */
    reset();
    g_u1_mod_overlay = 1;
    s_rand_calls = 0;
    tap(BTN_PATTERNS);
    CHECK(s_rand_calls == 1 && s_rand_mutate == 0 &&
          strcmp(g_status, "RANDOMIZE") == 0,
          "MOD overlay PATTERNS dispatches RANDOMIZE");
    press(BTN_SHIFT, 1);
    tap(BTN_PATTERNS);
    press(BTN_SHIFT, 0);
    CHECK(s_rand_calls == 2 && s_rand_mutate == 1 &&
          strcmp(g_status, "MUTATE") == 0,
          "MOD overlay Shift+PATTERNS dispatches MUTATE");
    g_u1_mod_overlay = 0;

    /* FX overlay: PATTERNS dispatches ui_randomize_page() instead of init_active. */
    reset();
    g_u1_master_overlay = 1;
    s_rand_calls = 0;
    tap(BTN_PATTERNS);
    CHECK(s_rand_calls == 1 && strcmp(g_status, "RANDOMIZE") == 0,
          "FX overlay PATTERNS dispatches ui_randomize_page");
    g_u1_master_overlay = 0;

    /* SOUND sub-modals & PRESETS Shift+FILL dispatch UI_BTN_FILL, not UNDO. */
    reset();
    g_u1.mode = UI_MODE_SOUND;
    s_snd_btn_fill = 0;
    s_undo_n = 0;
    s_snd_choice_open = 1;
    tap(BTN_FILL);
    CHECK(s_snd_btn_fill == 1 && s_undo_n == 0,
          "FILL cancels open SOUND choice modal instead of running UNDO");
    s_snd_choice_open = 0;

    s_rack_page = 1;
    s_rack_mode = UI_RACK_MENU;
    tap(BTN_FILL);
    CHECK(s_snd_btn_fill == 2 && s_undo_n == 0,
          "FILL cancels open TAPE RACK sub-modal instead of running UNDO");
    s_rack_page = 0;
    s_rack_mode = UI_RACK_RACK;

    s_snd_preset_page = 1;
    press(BTN_SHIFT, 1);
    tap(BTN_FILL);
    press(BTN_SHIFT, 0);
    CHECK(s_snd_btn_fill == 3 && s_undo_n == 0,
          "Shift+FILL on SOUND PRESETS dispatches UI_BTN_FILL (delete preset)");
    /* Plain FILL on PRESETS still runs UNDO. */
    tap(BTN_FILL);
    CHECK(s_snd_btn_fill == 3 && s_undo_n == 1,
          "plain FILL on SOUND PRESETS still runs UNDO");

    /* SAVE on SOUND PRESETS stores preset without stalling save_project(). */
    s_save_calls = 0;
    s_snd_btn_save = 0;
    tap(BTN_SAVE);
    CHECK(s_save_calls == 0 && s_snd_btn_save == 1,
          "SAVE on SOUND PRESETS skips save_project() and dispatches UI_BTN_SAVE");
    s_snd_preset_page = 0;

    /* pages-15: MIX encoder at hl==4 edits SEND FADER (send_post), not SEND B. */
    reset();
    g_u1.mode = UI_MODE_MIX;
    g_u1.hl_index = 4;
    proj_get()->track[0].send_b = 0.25f;
    proj_get()->track[0].send_post = 0u;
    u1_nav_adjust(1, 0, 0);
    CHECK(proj_get()->track[0].send_post == 1u &&
          fabsf(proj_get()->track[0].send_b - 0.25f) < 1e-6f,
          "MIX encoder at hl==4 toggles send_post without modifying send_b");
    u1_nav_adjust(0, 0, 1); /* reset default -> PRE (0) */
    CHECK(proj_get()->track[0].send_post == 0u,
          "MIX encoder Shift+push at hl==4 resets send_post to PRE (0)");

    /* step-11: PIANO Shift+Tap on an empty pad places+selects (rc==3) and must
     * immediately call u2_request_pat_sync() + proj_mark_dirty(). */
    reset();
    step_lane_init();
    if (step_lane_view(0, 0) != STEP_VIEW_PIANO)
        (void)step_lane_toggle_view(0, 0);
    s_pat_sync_n = 0;
    g_proj_dirty = 0;
    press(BTN_SHIFT, 1);
    pad(4, 2);
    press(BTN_SHIFT, 0);
    CHECK(s_pat_sync_n == 1 && g_proj_dirty != 0,
          "PIANO Shift+Tap on empty pad triggers pattern sync and marks dirty");
    (void)step_lane_toggle_view(0, 0);
    step_lane_init();
}

int main(void)
{
    test_shift_view_never_clears();
    test_step_enc_fine_and_multi_select();
    test_filter_keyboard();
    test_undo_redo_order();
    test_clear_step_and_undo();
    test_clear_autom_and_inert();
    test_autom_bypass_cell();
    test_mix_fader_stores_level();
    test_mix_level_reaches_0db();
    test_patterns_randomize_hook();
    test_save_and_retired_combos();
    test_pad_map_join();
    test_rec_stays_armed_across_pages();
    test_shift_prev_goes_home();
    test_project_confirm_next_prev();
    test_stop_keeps_generator();
    test_carousel_gen_ensures_clip();
    test_step_gesture_survives_page_trip();
    test_gen_push_and_enc_takeover();
    test_clear_step_respects_gen_and_carousel();
    test_ab_repeat_gated();
    test_play_modal_countin_and_home();
    test_sound_fx_mod_buttons();
    if (s_fails) {
        printf("test_buttons: %d failures\n", s_fails);
        return 1;
    }
    printf("test_buttons: all checks passed\n");
    return 0;
}
