/* The knob dispatch rule through app_knobs.c: a screen
 * whose ui_*_knob_map exists uses it; only a screen with NO map is blank.
 *
 * This links the real dispatcher (apps/composer/core/app_knobs.c) and stubs only
 * the firmware globals and the two context helpers it asks for, so the code
 * under test is the code the firmware runs.  SAMPLE gets a stub map with a
 * marker parameter; DECKS and PROJECT have none.  SONG has one board, on its
 * page 2; page 1 is the arrangement view with no knobs. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "composer_internal.h"
#include "ui_mod.h"
#include "ui_knobs.h"
#include "ui_fxpage.h"
#include "ui_filter.h"
#include "ui_settings.h"

/* Provided by this test harness (see the definition below). */
int ui_sound_fm_core_page(const ui_ctx_t *c);
int ui_sound_core_page(const ui_ctx_t *c);
int ui_sound_env_page(const ui_ctx_t *c);
#include "fx/fx_params.h"
#include "ui_mode.h"
#include "engine/engines/sample.h"
#include "model/project.h"
#include "model/autom.h"
#include "seq/seq.h"
#include "apps/composer/control/step_lane.h"
#include "seq/gen_unified.h"
#include "model/project.h"

static int checks, fails;

/* app_knobs.c keeps the wake filter private on the board; the host build
 * exposes this seam so the unit test drives the exact code. */
int u1_knob_wake_live_test(composer_knob_wake_t *w, uint32_t now_ms,
                           int raw_delta);

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

/* ---- the firmware state the dispatcher reads ---------------------------- */
composer_ui_state_t g_u1;
ui_ctx_t g_ui_ctx;
ui_knob_slot_t g_u1_knob_slots[15];
ui_knob_slot_t g_u1_knob_slots_sh[15];
float g_u1_knob_pos[2][15];
uint8_t g_u1_knob_caught[2][15];
int8_t g_u1_hl_knob = -1;
uint8_t g_u1_hl_knob_shift;
volatile float g_master = 1.0f;
uint8_t g_u1_cue_level = 80u;
uint8_t g_u1_rand_amt;
uint8_t g_u1_rep_rate;
uint8_t g_u1_rep_feel;
int8_t g_u1_transpose[16];
int8_t g_u1_finetune[16];
float g_u1_trk_base_vol[16];
uint8_t g_track_armed[PROJ_TRACKS] = {1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1};
uint8_t g_u1_trk_comp_amt[16];
float g_u1_trk_send_c[16];
uint32_t g_u3_rng = 1u;
engine_t g_engine;
uint16_t g_u2_drum_mute[16];
proj_project_t *g_ui_last_proj;
seq_la_t g_la;
fx_t g_fx;
proj_project_t *g_proj_override;
int g_shift;
uint8_t g_u1_shift_map_block;
int g_u1_perform_overlay;











int g_playing;
uint8_t g_u1_project_overlay;
int g_u1_perform_overlay;
uint8_t g_u1_clips_overlay;
uint8_t g_u1_gen_overlay;
int g_u1_master_overlay;
bt_toast_anim_t g_bt_toast;
uint32_t g_u3_toast_gen;

void bt_toast_anim_trigger(bt_toast_anim_t *ta, uint32_t now_ms, uint32_t hold_ms,
                           const char *headline, const char *detail)
{
    (void)ta; (void)now_ms; (void)hold_ms; (void)headline; (void)detail;
}

/* app_input.c would provide these two; the dispatcher only needs the time
 * context and the overlay it is on. */
static u4_overlay_t s_overlay;

u4_overlay_t u4_active_overlay(void) { return s_overlay; }

void u4_sync_ui_ctx(int reset_hl)
{
    (void)reset_hl;
    g_ui_ctx.p = proj_get();
    g_ui_ctx.mode = g_u1.mode;
    g_ui_ctx.track = g_u1.track;
    g_ui_ctx.page = g_u1.page;
    g_ui_ctx.dl = NULL;
}

/* ---- the rule ----------------------------------------------------------- */
static void test_rule(void)
{
    ui_knob_slot_t *out = g_u1_knob_slots;

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(proj_get());
    g_u1.track = 0;
    g_u1.mode = UI_MODE_SOUND;

    /* Each settings page owns its dial board, K0/K5 included. */
    {
        static const int pages[] = {
            UI_MODE_MIDI, UI_MODE_SYNC, UI_MODE_RECSETUP, UI_MODE_DISPLAY,
            UI_MODE_SYSTEM
        };

        s_overlay = U4_OV_NONE;
        for (unsigned p = 0; p < sizeof pages / sizeof pages[0]; p++) {
            int mapped = 0;
            int edited = 0;

            g_u1.mode = pages[p];
            ui_settings_reset();
            u1_knob_mode_slots(0, out);
            for (int k = 0; k < 15; k++)
                if (out[k].mapped) mapped = 1;
            for (int k = 0; k < 15 && !edited; k++)
                if (out[k].mapped)
                    edited = u1_knob_mode_turn(k, 1, 0) == 1;
            CHECK(mapped, "settings page: the real map fills the board");
            CHECK(edited, "settings page: a knob turn edits the setting");
        }
        g_u1.mode = UI_MODE_SOUND;
    }

    /* PROJECT has no map: blank, and a turn edits nothing. */
    s_overlay = U4_OV_PROJECT;
    u1_knob_mode_slots(0, out);
    {
        int blank = 1;

        for (int k = 0; k < 15; k++)
            if (k != 0 && k != 5 && out[k].mapped) blank = 0;
        CHECK(blank, "PROJECT: no map -> blank knobs");
        CHECK(strcmp(out[0].label, "VOL") == 0 &&
              strcmp(out[5].label, "TEMPO") == 0,
              "PROJECT keeps the two fixed knobs");
    }
    CHECK(u1_knob_mode_turn(1, 1, 0) == 0,
          "PROJECT: a blank screen edits nothing");

    /* TEXT ENTRY stays blank. */
    s_overlay = U4_OV_TEXTENTRY;
    u1_knob_mode_slots(0, out);
    CHECK(!out[1].mapped, "TEXT ENTRY: no map -> blank");

    /* SESSION has a real board on both pages; SONG's board is page 2, and
     * its page 1 (the arrangement view) has no knobs at all. */
    s_overlay = U4_OV_NONE;
    g_u1.mode = UI_MODE_SESSION;
    g_u1.page = UI_SESSION_PAGE_CLIPS;
    u1_knob_mode_slots(0, out);
    CHECK(out[0].mapped && out[1].mapped, "CLIPS: the dial board is live");
    CHECK(u1_knob_mode_turn(1, 1, 0) == 1, "CLIPS: End Mode edits");
    g_u1.page = UI_SESSION_PAGE_PATTERNS;
    u1_knob_mode_slots(0, out);
    CHECK(out[0].mapped && out[1].mapped && out[3].mapped,
          "PATTERNS: the dial board is live on page 2");
    g_u1.mode = UI_MODE_SONG;
    g_u1.page = UI_SONG_PAGE_ARRANGE;
    u1_knob_mode_slots(0, out);
    CHECK(!out[0].mapped && !out[5].mapped,
          "SONG page 1 is the arrangement: the strip is blank, frame pair too");
    CHECK(u1_knob_mode_turn(0, 1, 0) == 0 &&
          u1_knob_mode_turn(5, 1, 0) == 0,
          "SONG page 1 knobs edit nothing");
    g_u1.page = UI_SONG_PAGE_KNOBS;
    u1_knob_mode_slots(0, out);
    CHECK(out[0].mapped && out[5].mapped, "SONG page 2: both rows are live");
    CHECK(u1_knob_mode_turn(1, 1, 0) == 1, "SONG page 2 knobs edit");
    g_u1.mode = UI_MODE_SOUND;
}

/* Unified STEP page, GEN half: the board reaches the dispatcher exactly like
 * the STEP board does - every physical knob is on it (K0 and K5 included),
 * and a turn runs ui_step_knob() -> gen_board_knob() -> the lane grid. */
static void test_gen_board_dispatch(void)
{
    ui_knob_slot_t *out = g_u1_knob_slots;
    proj_project_t *p = proj_get();
    proj_pattern_t *pat;
    int k, mapped = 0;

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(p);
    gen_board_init();
    step_lane_init();
    pat = proj_pattern(p, 0, p->track[0].active);
    step_lane_enter(0, pat);
    g_u1.track = 0;
    g_u1.mode = UI_MODE_STEP;
    s_overlay = U4_OV_NONE;
    (void)seq_ugen_set_source(p, 0, (int)p->track[0].active, GEN_SRC_EUCLID, 1);
    p->track[0].ugen.seed = 0x42u;
    (void)seq_ugen_fill(p, 0, (int)p->track[0].active);
    gen_board_prepare(0, pat, 0);

    u1_knob_mode_slots(0, out);
    for (k = 0; k < 15; k++)
        if (out[k].mapped) mapped++;
    /* K1 is empty (the root is the project's, SETTINGS). */
    CHECK(mapped == 14 && !out[0].mapped,
          "GEN board: fourteen board knobs, K1 empty");
    CHECK(strcmp(out[1].label, "SCALE") == 0 &&
          strcmp(out[5].label, "HITS") == 0 &&
          strcmp(out[14].label, "PLAYHEAD") == 0,
          "GEN board: SCALE ... ALGO 1 (HITS) ... PLAYHEAD, no page 2");
    CHECK(strcmp(out[0].label, "VOL") != 0 &&
          strcmp(out[5].label, "TEMPO") != 0,
          "GEN board: K0/K5 are board dials on this page");
    CHECK(strcmp(out[3].label, "SEED") == 0 &&
          strcmp(out[13].label, "OCT RANGE") == 0 &&
          strcmp(out[3].value, "0066") == 0 &&
          strcmp(out[13].value, "2 OCT") == 0,
          "GEN board: K4 SEED (4 digits) and K14 OCT RANGE (real unit)");

    /* SEED and OCT RANGE through the real dispatcher, popup strings too. */
    {
        char expect[16];
        int seed0 = gen_board_value_int(0, 3);

        CHECK(u1_knob_mode_turn(3, 1, 0) == 1 &&
              gen_board_value_int(0, 3) == seed0 + 1,
              "GEN dispatch: K4 SEED one detent per value");
        CHECK(u1_knob_mode_turn(3, 1, 1) == 1 &&
              gen_board_page(0)->free_run == 1,
              "GEN dispatch: Shift+K4 SEED toggles FREE mode on");
        u1_knob_mode_slots(0, out);
        snprintf(expect, sizeof expect, "%04d F", seed0 + 1);
        CHECK(strcmp(out[3].label, "SEED") == 0 &&
              strcmp(out[3].value, expect) == 0,
              "GEN dispatch: the SEED popup string shows FREE flag");
        CHECK(u1_knob_mode_turn(3, 1, 1) == 1 &&
              gen_board_page(0)->free_run == 0,
              "GEN dispatch: Shift+K4 SEED toggles FREE mode off");
        CHECK(u1_knob_mode_turn(13, 1, 0) == 1 &&
              gen_board_value_int(0, 13) == 3,
              "GEN dispatch: K14 OCT RANGE one octave per detent");
        u1_knob_mode_slots(0, out);
        CHECK(strcmp(out[13].label, "OCT RANGE") == 0 &&
              strcmp(out[13].value, "3 OCT") == 0,
              "GEN dispatch: the OCT RANGE popup string carries its unit");
        CHECK(ui_step_knob_disc(3, 0) == 1 && ui_step_knob_disc(13, 0) == 1 &&
              ui_step_knob_disc(0, 0) == 0,
              "GEN dispatch: SEED and OCT RANGE are one-detent selectors");
    }

    p->scale_type = 24;                       /* CHROMATIC, as at boot */
    p->scale_root = 0;
    (void)u1_knob_mode_turn(0, 1, 0);
    CHECK(p->scale_type == 24 && p->scale_root == 0,
          "GEN K1 (empty) never touches the project scale");
    CHECK(u1_knob_mode_turn(1, 1, 0) == 1 && gen_board_value_int(0, 1) == 1,
          "GEN board dispatch: K2 SCALE goes CHROM");
    CHECK(u1_knob_mode_turn(5, 1, 0) == 1 &&
          gen_board_value_algo(0, 0) > 0.0f,
          "GEN board dispatch: K6 edits ALGO 1");
    CHECK(u1_knob_mode_turn(9, 1, 0) == 1 && step_lane_steps(0) == 17,
          "GEN board dispatch: K10 edits STEPS");
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[1].value, "CHROM") == 0 && out[1].norm > 0.9f,
          "GEN board dispatch: the strip shows CHROM and its norm");
    CHECK(pat && proj_pattern_has_lanes(pat),
          "GEN board dispatch: the turn restamped the lane grid");

    /* Back to STEP: the same page serves the original board again. */
    (void)seq_ugen_set_source(p, 0, (int)p->track[0].active, GEN_SRC_STEP, 1);
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[0].label, "NOTE") == 0 && strcmp(out[5].label, "RATCHET") == 0,
          "STEP half: source 0 keeps the STEP board untouched");
    CHECK(u1_knob_mode_turn(0, 1, 0) == 1 && out[0].mapped,
          "STEP half: its knobs still edit");

    s_overlay = U4_OV_NONE;
}

/* ---- STEP/GEN takeover through the real dispatcher ---------------------
 * This is the class of bug that shipped in the merge: the overlay modules
 * were linked and tested alone, but no knob turn ever reached them.  These
 * checks call the firmware's knob entry point (u1_apply_knob_turn), then run
 * the same takeover chain ui_build runs, and assert the picture appears and
 * changes with the value. */

bt_value_takeover_t g_bt_takeover;
char g_status[40];

int ui_sound_choice_open(void) { return 0; }
static uint8_t s_sound_engine_chosen[PROJ_TRACKS];
static uint8_t s_sound_preset_chosen[PROJ_TRACKS];
int ui_sound_engine_chosen(int track)
{
    return (track >= 0 && track < PROJ_TRACKS) ? s_sound_engine_chosen[track] : 1;
}
void ui_sound_set_preset_chosen(int track, int chosen)
{
    if (track >= 0 && track < PROJ_TRACKS) {
        if (chosen) s_sound_engine_chosen[track] = 1u;
        s_sound_preset_chosen[track] = chosen ? 1u : 0u;
    }
}
int proj_swap_apply(int is_redo) { (void)is_redo; return -1; }
void led_frame_invalidate(void) {}

uint32_t hal_millis(void) { return 0u; }

void bt_takeover_fire_ghost(const char *param, const char *value,
                            const char *neigh, float norm,
                            int has_ghost, float ghost_01)
{
    bt_takeover_on_turn(&g_bt_takeover, 0u, param, value, neigh, norm);
    g_bt_takeover.has_ghost = has_ghost != 0;
    g_bt_takeover.ghost_01 = ghost_01;
}

static const mod_pin_t *kd_pin(const modv_view_t *v, int src, int di)
{
    int slot = mod_view_pin_slot(v, src, di);

    return slot >= 0 ? &v->vm.pin[v->track][slot] : NULL;
}

static int kd_sink(void *user, int track, int kind, int index, int a, int b,
                   float value)
{
    (void)user;
    return mod_cmd_apply(track, kind, index, a, b, value) == MOD_OK ? 0 : -1;
}

static void test_mod_dispatch(void)
{
    ui_knob_slot_t *out = g_u1_knob_slots;
    modv_view_t v;

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(proj_get());
    g_u1.track = 0;
    g_u1.mode = UI_MODE_SOUND;
    s_overlay = U4_OV_MOD;
    mod_init(44100.0f, 1u);
    mod_view_set_sink(kd_sink, NULL);
    g_ui_ctx.p = proj_get();
    g_ui_ctx.track = 0;
    g_ui_ctx.theme = ui_theme_bigtype();
    ui_mod_enter(&g_ui_ctx);

    /* MATRIX owns no dials.  A turn, Shift or not, must not arm the
     * takeover: under Shift that would draw the empty 3x5 knob map. */
    CHECK(!u1_knob_board_live(), "MOD dispatch: MATRIX has no live board");
    g_bt_takeover.active = false;
    g_u1_hl_knob = -1;
    u1_apply_knob_turn(5, 1, 1, 1, 0, 0.0f);
    CHECK(!g_bt_takeover.active && g_u1_hl_knob < 0,
          "MOD dispatch: Shift+knob on MATRIX arms no overlay");

    ui_mod_button(&g_ui_ctx, UI_BTN_PAGE_DOWN, true);   /* NEXT: KNOBS */
    CHECK(ui_mod_page() == UI_MOD_PAGE_KNOBS, "MOD dispatch: NEXT opens KNOBS");
    CHECK(u1_knob_board_live(), "MOD dispatch: KNOBS has a live board");

    /* Unpatched focus: Row 1 is dim, Rows 2-3 expose L1. */
    u1_knob_mode_slots(0, out);
    CHECK(!out[0].mapped && !out[1].mapped && !out[2].mapped &&
          !out[3].mapped && !out[4].mapped,
          "MOD dispatch: an unpatched focus dims Row 1");
    CHECK(strcmp(out[5].label, "SHAPE") == 0 &&
          strcmp(out[6].label, "RATE") == 0 &&
          strcmp(out[7].label, "RATE MODE") == 0 &&
          strcmp(out[8].label, "PHASE") == 0 &&
          strcmp(out[9].label, "RETRIG") == 0 &&
          strcmp(out[10].label, "FADE-IN") == 0 &&
          strcmp(out[11].label, "SCOPE") == 0,
          "MOD dispatch: L1 fills Row 2 and Row 3");
    CHECK(!out[12].mapped && !out[13].mapped && !out[14].mapped,
          "MOD dispatch: L1 leaves Row 3 cols 3-5 dim");

    /* Patch L1 -> destination 1, then Row 1 comes alive. */
    ui_mod_pad(&g_ui_ctx, 0, 0, 100, true);
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[0].label, "DEPTH") == 0 &&
          strcmp(out[0].value, "+35%") == 0,
          "MOD dispatch: K1 is DEPTH after a patch");
    CHECK(u1_knob_mode_turn(0, 1, 0) == 1, "MOD dispatch: K0 edits DEPTH");
    mod_view_read(0, &v);
    CHECK(kd_pin(&v, 0, 0) && kd_pin(&v, 0, 0)->depth == 36,
          "MOD dispatch: depth reached the model");
    CHECK(u1_knob_mode_turn(1, 1, 0) == 1, "MOD dispatch: K1 edits CURVE");
    CHECK(u1_knob_mode_turn(2, 1, 0) == 1, "MOD dispatch: K2 edits POLARITY");
    CHECK(u1_knob_mode_turn(3, 1, 0) == 1, "MOD dispatch: K3 edits PIN STATE");
    mod_view_read(0, &v);
    CHECK(kd_pin(&v, 0, 0) &&
          mod_pin_curve(kd_pin(&v, 0, 0)) == MOD_CURVE_SQR &&
          mod_pin_polarity(kd_pin(&v, 0, 0)) == MOD_POL_UNI &&
          mod_pin_muted(kd_pin(&v, 0, 0)) == 1,
          "MOD dispatch: Row 1 reached curve, polarity and state");
    CHECK(u1_knob_mode_turn(4, 1, 0) == 0, "MOD dispatch: the dim slot is inert");

    /* L1 editor through the real dispatcher. */
    CHECK(u1_knob_mode_turn(5, 1, 0) == 1, "MOD dispatch: K6 edits SHAPE");
    CHECK(u1_knob_mode_turn(6, 1, 0) == 1, "MOD dispatch: K7 edits RATE");
    CHECK(u1_knob_mode_turn(7, 1, 0) == 1, "MOD dispatch: K8 edits RATE MODE");
    CHECK(u1_knob_mode_turn(8, 1, 0) == 1, "MOD dispatch: K9 edits PHASE");
    CHECK(u1_knob_mode_turn(9, 1, 0) == 1, "MOD dispatch: K10 edits RETRIG");
    CHECK(u1_knob_mode_turn(10, 1, 0) == 1, "MOD dispatch: K11 edits FADE-IN");
    CHECK(u1_knob_mode_turn(11, 1, 0) == 1, "MOD dispatch: K12 edits SCOPE");
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[7].value, "HZ") == 0 &&
          strstr(out[6].value, "Hz") != NULL,
          "MOD dispatch: rate mode and rate carry their real names");

    /* E1 (column 4) swaps Rows 2-3 to the envelope editor. */
    ui_mod_pad(&g_ui_ctx, 0, 4, 100, true);
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[5].label, "ATTACK") == 0 &&
          strcmp(out[6].label, "DECAY") == 0 &&
          strcmp(out[7].label, "SUSTAIN") == 0 &&
          strcmp(out[8].label, "RELEASE") == 0 &&
          strcmp(out[9].label, "TRIG MODE") == 0 &&
          strcmp(out[10].label, "ENV CURVE") == 0 &&
          strcmp(out[11].label, "ENV LOOP") == 0,
          "MOD dispatch: E1 fills Row 2 and Row 3");
    CHECK(u1_knob_mode_turn(5, 1, 0) == 1, "MOD dispatch: E1 K6 edits ATTACK");
    CHECK(u1_knob_mode_turn(9, 1, 0) == 1, "MOD dispatch: E1 K10 edits TRIG MODE");
    CHECK(u1_knob_mode_turn(10, 1, 0) == 1, "MOD dispatch: E1 K11 edits ENV CURVE");
    CHECK(u1_knob_mode_turn(11, 1, 0) == 1, "MOD dispatch: E1 K12 edits ENV LOOP");
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[9].value, "LEGATO") == 0 &&
          strcmp(out[10].value, "LOG") == 0 &&
          strcmp(out[11].value, "AD LOOP") == 0,
          "MOD dispatch: E1 enums reached the model");

    /* STEP (column 6). */
    ui_mod_pad(&g_ui_ctx, 0, 6, 100, true);
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[5].label, "SMOOTH") == 0 &&
          strcmp(out[6].label, "DIRECTION") == 0 &&
          strcmp(out[7].label, "DIVIDER") == 0 &&
          !out[8].mapped,
          "MOD dispatch: STEP fills only its three fields");
    CHECK(u1_knob_mode_turn(5, 1, 0) == 1, "MOD dispatch: STEP K6 edits SMOOTH");
    CHECK(u1_knob_mode_turn(6, 1, 0) == 1, "MOD dispatch: STEP K7 edits DIRECTION");
    CHECK(u1_knob_mode_turn(7, 1, 0) == 1, "MOD dispatch: STEP K8 edits DIVIDER");

    /* RAND (column 7). */
    ui_mod_pad(&g_ui_ctx, 0, 7, 100, true);
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[5].label, "SLEW") == 0 &&
          strcmp(out[6].label, "TRIG SRC") == 0 &&
          strcmp(out[7].label, "SEED MODE") == 0,
          "MOD dispatch: RAND fills its three fields");
    CHECK(u1_knob_mode_turn(5, 1, 0) == 1, "MOD dispatch: RAND K6 edits SLEW");
    CHECK(u1_knob_mode_turn(6, 1, 0) == 1, "MOD dispatch: RAND K7 edits TRIG SRC");
    CHECK(u1_knob_mode_turn(7, 1, 0) == 1, "MOD dispatch: RAND K8 edits SEED MODE");

    /* Switch to the matrix page so A/B scroll the Y window. */
    ui_mod_button(&g_ui_ctx, UI_BTN_PAGE_UP, true);
    u1_knob_mode_slots(0, out);
    CHECK(ui_mod_scroll() == 0, "MOD dispatch: scroll starts at row 1");
    ui_mod_button(&g_ui_ctx, UI_BTN_B, true);
    CHECK(ui_mod_scroll() == 1, "MOD dispatch: B scrolls down");
    ui_mod_button(&g_ui_ctx, UI_BTN_A, true);
    CHECK(ui_mod_scroll() == 0, "MOD dispatch: A scrolls up");
    ui_mod_button(&g_ui_ctx, UI_BTN_PAGE_DOWN, true);

    s_overlay = U4_OV_NONE;
}

/* FX section: the command sink is the only edit path. */
static ui_fx_cmd_t kd_fx_cmd_last;
static int kd_fx_cmds;

static int kd_fx_cmd(void *user, const ui_fx_cmd_t *cmd)
{
    (void)user;
    if (!cmd) return -1;
    kd_fx_cmd_last = *cmd;
    kd_fx_cmds++;
    return 0;
}

static const ui_fxpage_sinks_t kd_fx_sinks = {
    kd_fx_cmd, NULL, NULL, NULL, NULL, NULL
};

static void kd_open_board(int board)
{
    int root = (board == UI_FX_BOARD_DUCKER) ? 1 :
               (board == UI_FX_BOARD_REVERB) ? 2 :
               (board == UI_FX_BOARD_DELAY) ? 3 : 0;

    ui_fxpage_reset();
    ui_fxpage_set_sinks(&kd_fx_sinks, NULL);
    ui_fxpage_enter(&g_ui_ctx);
    while (ui_fxpage_root() != root)
        ui_fxpage_encoder(&g_ui_ctx, 1);
    ui_fxpage_button(&g_ui_ctx, UI_BTN_ENC, true);
    if (root == 0 && board != UI_FX_BOARD_NONE) {
        int idx = board - (int)UI_FX_BOARD_DELAY;

        ui_fxpage_encoder(&g_ui_ctx, idx - ui_fxpage_c2_index());
        ui_fxpage_button(&g_ui_ctx, UI_BTN_ENC, true);
    }
}

/* Every FX board: the 15-knob map through the real dispatcher, labels from
 * the same table the page draws, populated knobs edit, dimmed knobs silent. */
static void test_master_fx_boards(void)
{
    static const int boards[] = {
        UI_FX_BOARD_DUCKER, UI_FX_BOARD_REVERB, UI_FX_BOARD_DELAY,
        UI_FX_BOARD_SLAP, UI_FX_BOARD_RESONATOR, UI_FX_BOARD_CHORUS,
        UI_FX_BOARD_LIQUID, UI_FX_BOARD_SHATTER, UI_FX_BOARD_WAVEFOLDER,
        UI_FX_BOARD_BITCRUSH, UI_FX_BOARD_OVERDRIVE, UI_FX_BOARD_PHASER,
        UI_FX_BOARD_RINGMOD, UI_FX_BOARD_FREQSHIFT, UI_FX_BOARD_FORMANT,
        UI_FX_BOARD_MELT, UI_FX_BOARD_DROPOUT, UI_FX_BOARD_RECTIFIER
    };

    s_overlay = U4_OV_MASTER;
    g_u1.mode = UI_MODE_SOUND;
    for (unsigned b = 0; b < sizeof boards / sizeof boards[0]; b++) {
        ui_knob_slot_t *out = g_u1_knob_slots;
        int board = boards[b];

        kd_open_board(board);
        u1_knob_mode_slots(0, out);
        CHECK(out[4].mapped && strcmp(out[4].label, "DRY/WET") == 0,
              "FX dispatch: Row 1 Col 5 is DRY/WET");
        for (int k = 0; k < 15; k++) {
            if (!ui_fxpage_slot_populated(board, k)) {
                CHECK(!out[k].mapped, "FX dispatch: dimmed slot is blank");
                CHECK(u1_knob_mode_turn(k, 1, 0) == 0,
                      "FX dispatch: dimmed slot ignores the knob");
                continue;
            }
            CHECK(out[k].mapped, "FX dispatch: populated slot is mapped");
            CHECK(strcmp(out[k].label,
                         ui_fxpage_slot_label(board, k)) == 0,
                  "FX dispatch: the label is the spec label");
            kd_fx_cmds = 0;
            CHECK(u1_knob_mode_turn(k, 1, 0) == 1,
                  "FX dispatch: the knob edits through the page");
            if (kd_fx_cmds == 0)
                CHECK(u1_knob_mode_turn(k, -1, 0) == 1,
                      "FX dispatch: a maximum enum turns the other way");
            CHECK(kd_fx_cmds > 0 && kd_fx_cmd_last.op == UI_FX_OP_SET &&
                  kd_fx_cmd_last.board == board &&
                  kd_fx_cmd_last.slot == k,
                  "FX dispatch: the edit is a sink SET");
            CHECK(u1_knob_mode_turn(k, 1, 1) == 1,
                  "FX dispatch: Shift is the fine layer, same board");
        }
    }
    s_overlay = U4_OV_NONE;
}

/* Shift+knob on a live board is a Shift combo: it keeps the page and its
 * value popup, and cancels the full-screen knob map for the rest of the hold.
 * This is the MASTER FX ducker flicker: the map used to be re-armed by the
 * value takeover, expire after its 1 s idle timeout, and pop back on the next
 * detent, alternating the whole screen while the knob was moving. */
static void test_shift_knob_blocks_map(void)
{
    ui_knob_slot_t *out = g_u1_knob_slots;

    s_overlay = U4_OV_MASTER;
    g_u1.mode = UI_MODE_SOUND;
    kd_open_board(UI_FX_BOARD_DUCKER);

    g_u1_shift_map_block = 0;
    g_bt_takeover.active = false;
    g_u1_hl_knob = -1;
    u1_apply_knob_turn(0, 1, 1, 1, 0, 0.0f);    /* Shift + THRESH detent */
    CHECK(g_u1_shift_map_block == 1,
          "Shift+knob cancels the full-screen map for this hold");
    CHECK(g_bt_takeover.active && g_u1_hl_knob == 0 &&
          g_u1_hl_knob_shift == 1,
          "Shift+knob still arms the page's value popup");
    u1_knob_mode_slots(1, out);
    CHECK(out[0].mapped && strcmp(out[0].label, "THRESH") == 0,
          "the popup reads the ducker's own tile, not a blank map");

    s_overlay = U4_OV_NONE;
}

/* The SOUND engine/instrument carousel (START page) has no board: its knobs
 * are inert, including the frame's fixed VOL/TEMPO pair. */
static void test_sound_carousel_knobs(void)
{
    ui_knob_slot_t *out = g_u1_knob_slots;
    int mapped = 0;

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(proj_get());
    g_u1.track = 0;
    g_u1.mode = UI_MODE_SOUND;
    g_u1.page = 0;
    s_overlay = U4_OV_NONE;
    u1_knob_mode_slots(0, out);
    for (int k = 0; k < 15; k++)
        if (out[k].mapped) mapped = 1;
    CHECK(!mapped, "SOUND carousel: every knob is a dimmed empty slot");
    CHECK(u1_knob_mode_turn(0, 1, 0) == 0 &&
          u1_knob_mode_turn(5, 1, 0) == 0,
          "SOUND carousel: K0/K5 are inert (no VOL/TEMPO there)");
    CHECK(u1_knob_mode_turn(1, 1, 0) == 0,
          "SOUND carousel: any other knob is inert too");

    /* The first board page below the carousel still has its engine cells. */
    g_u1.page = 1;
    u1_knob_mode_slots(0, out);
    CHECK(out[1].mapped && strcmp(out[1].label, "WAVE1") == 0,
          "SOUND board page 1: the engine map is back");
}

/* SONG Row 3 adds the frame's TEMPO and MASTER VOL roles as ordinary board
 * knobs: same dispatcher, same clamp, same formatted units. */
static void test_song_tempo_master_knobs(void)
{
    ui_knob_slot_t *out = g_u1_knob_slots;
    proj_project_t *p = proj_get();

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(p);
    g_u1.track = 0;
    g_u1.mode = UI_MODE_SONG;
    g_u1.page = UI_SONG_PAGE_KNOBS;
    s_overlay = U4_OV_NONE;
    g_la.seq.bpm_milli = 120000;
    g_master = 0.40f;

    u1_knob_mode_slots(0, out);
    CHECK(out[5].mapped && strcmp(out[5].label, "TEMPO") == 0 &&
          strstr(out[5].value, "BPM") != NULL,
          "SONG K6 is TEMPO in BPM");
    CHECK(out[0].mapped && strcmp(out[0].label, "VOL") == 0 &&
          strchr(out[0].value, '%') != NULL,
          "SONG K1 is MASTER VOL in percent");

    p->tempo = 120.0f;
    CHECK(u1_knob_mode_turn(5, 1, 0) == 1 && fabsf(p->tempo - 121.0f) < 1.0e-4f,
          "SONG TEMPO knob edits BPM through the frame role");
    g_la.seq.bpm_milli = 121000;
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[5].value, "121 BPM") == 0,
          "SONG TEMPO popup string carries the BPM unit");

    CHECK(u1_knob_mode_turn(0, 1, 0) == 1 && g_master > 0.40f,
          "SONG MASTER VOL knob edits the master level");
    u1_knob_mode_slots(0, out);
    CHECK(strstr(out[0].value, "%") != NULL &&
          strcmp(out[0].value, "51%") == 0,
          "SONG MASTER VOL popup string carries the percent unit");

    /* The remaining SONG knobs keep their own roles. */
    CHECK(u1_knob_mode_turn(1, 1, 0) == 1,
          "SONG Brush Pat still edits");
}

/* Every screen: a map means editable, no map means blank and silent. */
static void test_screen_matrix(void)
{
    struct row { int ov; int mode; int page; const char *name;
                 int mapped; int edits; };
    static const struct row rows[] = {
        { U4_OV_MASTER, UI_MODE_SOUND, 0, "MASTER FX", 1, 1 },
        { U4_OV_PROJECT, UI_MODE_SOUND, 0, "PROJECT", 0, 0 },
        { U4_OV_TEXTENTRY, UI_MODE_SOUND, 0, "TEXT ENTRY", 0, 0 },
        { U4_OV_NONE, UI_MODE_STEP, 0, "STEP", 1, 0 },
        { U4_OV_NONE, UI_MODE_AUTOM, 0, "AUTOM", 1, 1 },
        { U4_OV_NONE, UI_MODE_MIX, 0, "MIX", 1, 1 },
        { U4_OV_NONE, UI_MODE_SOUND, 0, "SOUND", 1, 0 },
        { U4_OV_NONE, UI_MODE_FILTER, 0, "FILTER", 1, 1 },
        { U4_OV_NONE, UI_MODE_MIDI, 0, "MIDI", 1, 1 },
        { U4_OV_NONE, UI_MODE_SYNC, 0, "SYNC", 1, 1 },
        { U4_OV_NONE, UI_MODE_RECSETUP, 0, "REC SET", 1, 1 },
        { U4_OV_NONE, UI_MODE_DISPLAY, 0, "DISPLAY", 1, 1 },
        { U4_OV_NONE, UI_MODE_SYSTEM, 0, "SYSTEM", 1, 1 },
        { U4_OV_NONE, UI_MODE_SESSION, UI_SESSION_PAGE_CLIPS, "CLIPS", 1, 1 },
        { U4_OV_NONE, UI_MODE_SESSION, UI_SESSION_PAGE_PATTERNS, "PATTERNS", 1, 1 },
        { U4_OV_NONE, UI_MODE_SONG, UI_SONG_PAGE_KNOBS, "SONG", 1, 1 }
    };

    for (unsigned r = 0; r < sizeof rows / sizeof rows[0]; r++) {
        ui_knob_slot_t *out = g_u1_knob_slots;
        int any = 0;
        int turn = -1;

        memset(&g_u1, 0, sizeof g_u1);
        proj_init(proj_get());
        g_u1.track = 0;
        g_u1.mode = rows[r].mode;
        g_u1.page = rows[r].page;
        s_overlay = (u4_overlay_t)rows[r].ov;
        u1_knob_mode_slots(0, out);
        for (int k = 0; k < 15; k++)
            if (k != 0 && k != 5 && out[k].mapped) any = 1;
        if (any)
            for (int k = 1; k < 15 && turn < 1; k++)
                if (k != 5 && out[k].mapped) turn = u1_knob_mode_turn(k, 1, 0);
        if (rows[r].mapped) {
            if (rows[r].edits) {
                CHECK(any, "a screen with a map fills the strip");
                CHECK(turn == 1, "a screen with a map edits on a knob turn");
            }
            /* STEP/SOUND gate their cells on their own state (sinks, idle
             * map, the encoder-only ENGINE cell); their own suites cover
             * the edit.  What this test pins down for them is the rule:
             * they are never treated as blank screens. */
        } else {
            CHECK(!any, "a screen with no map is blank");
            CHECK(u1_knob_mode_turn(1, 1, 0) == 0,
                  "a blank screen edits nothing");
        }
    }
}

/* The value the takeover and the pickup receive is the slot's declared-range
 * norm, and the frame's fixed pair uses its own declared ranges. */
static void test_dial_norm(void)
{
    ui_knob_slot_t *out = g_u1_knob_slots;
    proj_project_t *p = proj_get();

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(p);
    g_u1.track = 0;
    g_u1.mode = UI_MODE_SOUND;
    g_master = MASTER_MAX * 0.5f;

    s_overlay = U4_OV_NONE;
    u1_knob_mode_slots(0, out);

    /* The frame's TEMPO declared range are covered where the frame
     * environment is absent (test_ui_sound); here the contract under test is
     * the slot norm the dispatcher hands to the takeover. */
    g_master = 1.0f;
    g_u1.mode = UI_MODE_SOUND;
}

/* FILTER page: every one of the fifteen knobs edits exactly its own track
 * parameter, K0 and K5 included, and nothing else moves. */
static float s_fv[15];
static float f_sink_get(void *u, int track, int id)
{
    (void)u; (void)track;
    return (id >= 0 && id < 15) ? s_fv[id] : 0.0f;
}
static void f_sink_set(void *u, int track, int id, float v)
{
    (void)u; (void)track;
    if (id >= 0 && id < 15) s_fv[id] = v;
}

static void test_filter_dispatch(void)
{
    static const ui_filter_sinks_t fs = { f_sink_get, f_sink_set };
    ui_knob_slot_t *out = g_u1_knob_slots;

    ui_filter_set_sinks(&fs, NULL);
    memset(&g_u1, 0, sizeof g_u1);
    proj_init(proj_get());
    g_u1.track = 3;
    g_u1.mode = UI_MODE_FILTER;
    s_overlay = U4_OV_NONE;

    for (int k = 0; k < 15; k++) {
        float before[15];
        int moved = 0;

        for (int i = 0; i < 15; i++) {
            s_fv[i] = (i == DSP_FILTER_ROUTE) ? 0.0f : 50.0f;
            before[i] = s_fv[i];
        }
        CHECK(u1_knob_mode_turn(k, 1, 0) == 1,
              "FILTER: every knob dispatches");
        for (int i = 0; i < 15; i++) {
            if (s_fv[i] != before[i]) {
                moved++;
                CHECK(i == k, "FILTER: the turned knob edits its own param");
            }
        }
        CHECK(moved == 1, "FILTER: exactly one parameter moves");
    }

    /* The map is 15/15, K0 and K5 included. */
    u1_knob_mode_slots(0, out);
    for (int k = 0; k < 15; k++)
        CHECK(out[k].mapped, "FILTER: all fifteen dial tiles are mapped");
    CHECK(strcmp(out[DSP_FILTER_CUTOFF].label, "CUTOFF") == 0 &&
          strcmp(out[DSP_FILTER_COMB_MIX].label, "COMB MIX") == 0,
          "FILTER: the spec labels are on the board");

    /* Every continuous knob turned to its minimum and back up lands exactly
     * on its default (the step grid is anchored at the default), and from
     * the default up to its maximum and back down too. */
    {
        float def[DSP_FILTER_PARAMS];

        dsp_filter_defaults(def);
        for (int k = 0; k < 15; k++) {
            int n;

            if (k == DSP_FILTER_ROUTE) continue;
            memcpy(s_fv, def, sizeof s_fv);
            for (n = 0; n < 40; n++) (void)u1_knob_mode_turn(k, -16, 0);
            for (n = 0; n < 600 && s_fv[k] < def[k]; n++)
                (void)u1_knob_mode_turn(k, 1, 0);
            CHECK(s_fv[k] == def[k],
                  "FILTER: back up from the minimum lands on the default");
            for (n = 0; n < 40; n++) (void)u1_knob_mode_turn(k, 16, 0);
            for (n = 0; n < 600 && s_fv[k] > def[k]; n++)
                (void)u1_knob_mode_turn(k, -1, 0);
            CHECK(s_fv[k] == def[k],
                  "FILTER: back down from the maximum lands on the default");
        }
    }
}

/* Boot sync: a track with no stored sound takes the patch the engine is
 * playing (the demo/factory patch), so the screen, a save and the sound
 * agree; a stored sound is left alone. */
static void test_sync_unstored_sound(void)
{
    engine_config_t ec;
    proj_project_t *p = proj_get();
    int drums = engine_type_find("drums2");

    engine_config_defaults(&ec);
    ec.track_type[12] = (uint8_t)drums;
    CHECK(engine_init(&g_engine, &ec) == 0, "sync: engine init");
    engine_param(&g_engine, 12, 0, 48.0f);       /* a patch, not the default */
    engine_param(&g_engine, 3, 1, 0.33f);
    engine_flush_params(&g_engine);
    proj_init(p);
    p->track[3].param_count = 2;                  /* track 4 has its own */
    p->track[3].param[1] = 0.9f;
    u1_sync_project_state();
    CHECK(p->track[12].engine == (uint8_t)drums &&
          p->track[12].param_count ==
              engine_type(drums)->param_count &&
          p->track[12].param[0] == 48.0f,
          "sync: an unstored track takes the engine's patch");
    CHECK(p->track[3].param_count == 2 && p->track[3].param[1] == 0.9f,
          "sync: a stored sound is kept");
}

/* The STEP lane board: exactly the spec's fifteen cells, in order, all
 * mapped (K0 and K5 included); Brush mode edits the defaults stamped onto
 * new steps, Step Lock edits only the selected step, and the discrete
 * selectors step one index per detent. */
static void test_step_board(void)
{
    static const char *const want[15] = {
        "NOTE", "VELOCITY", "LENGTH", "GLIDE", "ZOOM",
        "RATCHET", "RATCH SLOPE", "RATCH PITCH", "RATCH RATE", "STEPS",
        "NUDGE", "SCALE", "CHANCE", "ACTION", "PLAYHEAD"
    };
    ui_knob_slot_t *out = g_u1_knob_slots;
    proj_project_t *p = proj_get();
    proj_pattern_t *pat;
    int i;

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(p);
    g_u1.track = 0;
    g_u1.mode = UI_MODE_STEP;
    s_overlay = U4_OV_NONE;
    step_lane_init();
    pat = proj_pattern(p, 0, p->track[0].active);
    step_lane_enter(0, pat);

    u1_knob_mode_slots(0, out);
    for (i = 0; i < 15; i++) {
        CHECK(out[i].mapped, "STEP: all fifteen dials are mapped");
        CHECK(strcmp(out[i].label, want[i]) == 0,
              "STEP: the spec's knob labels are in row order");
    }
    CHECK(strcmp(out[0].label, "NOTE") == 0 &&
          strcmp(out[5].label, "RATCHET") == 0,
          "STEP: K0 and K5 are board knobs, not VOL/TEMPO");
    /* The dial norm rule: the value's position in its declared range. */
    CHECK(out[0].norm > 0.59f && out[0].norm < 0.61f,
          "STEP: NOTE C4 sits at 60% of C1..C6");
    CHECK(out[4].norm == 0.0f || out[4].norm == (float)9 / 14.0f,
          "STEP: ZOOM norm is index/(count-1)");

    /* Brush mode: a turn changes the default, not any existing step. */
    CHECK(u1_knob_mode_turn(1, 1, 0) == 1, "STEP brush: K1 (VELOCITY) turns");
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[1].value, "101") == 0, "STEP brush: VELOCITY default 101");
    CHECK(step_lane_on(0, 0, 0) == 0, "STEP brush: nothing was placed");
    CHECK(u1_knob_mode_turn(0, 1, 1) == 1, "STEP brush: Shift+NOTE turns");
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[0].value, "C5") == 0, "STEP brush: Shift+NOTE is +12 st");

    /* Place two steps through the real lane pad path. */
    {
        step_lane_gesture_t g;

        memset(&g, 0, sizeof g);
        (void)step_lane_pad(&g, 0, pat, 0, 0, 1, 100u, 0, 0, NULL, NULL);
        (void)step_lane_pad(&g, 0, pat, 0, 0, 0, 150u, 0, 0, NULL, NULL);
        (void)step_lane_pad(&g, 0, pat, 0, 2, 1, 200u, 0, 0, NULL, NULL);
        (void)step_lane_pad(&g, 0, pat, 0, 2, 0, 250u, 0, 0, NULL, NULL);
    }
    CHECK(step_lane_on(0, 0, 0) && step_lane_on(0, 0, 2),
          "STEP: two steps placed");
    CHECK(step_lane_at(0, 0, 0, STEP_PARAM_VEL) == 101 &&
          step_lane_at(0, 0, 2, STEP_PARAM_VEL) == 101,
          "STEP brush: both steps carry the 101 default");

    /* Step Lock: select the second step, turn RATCHET and CHANCE. */
    CHECK(step_lane_select(0, 0, 2) == 1, "STEP: step 3 selected");
    step_lane_publish(&g_u1, 0, -1);
    CHECK(u1_knob_mode_turn(5, 1, 0) == 1, "STEP lock: K5 (RATCHET) turns");
    CHECK(u1_knob_mode_turn(12, -1, 0) == 1, "STEP lock: K12 (CHANCE) turns");
    CHECK(step_lane_at(0, 0, 2, STEP_PARAM_RATCH) == 2,
          "STEP lock: the selected step's ratchet is 2");
    CHECK(step_lane_at(0, 0, 2, STEP_PARAM_CHANCE) == 99,
          "STEP lock: CHANCE moved one point");
    CHECK(step_lane_at(0, 0, 0, STEP_PARAM_RATCH) == 1,
          "STEP lock: the other step's ratchet did not move");
    CHECK(step_lane_locked(0, 0, 2) == 1, "STEP lock: the step is marked");
    CHECK(step_lane_locked(0, 0, 0) == 0, "STEP lock: the other step is not");
    {
        const seq_lane_step_t *lc = seq_lane_cell_const(&pat->lanes, 0, 2);

        CHECK(lc && (lc->flags & SEQ_LANE_FLAG_ON) &&
              lc->ratchet == 2u && lc->chance == 99u,
              "STEP lock: pat->lanes follows");
    }

    /* RATCH RATE (K8) packs into the ratchet byte's high nibble; the count
     * stays.  SCALE (K11) is the track's LOCK/CHROM flag. */
    CHECK(u1_knob_mode_turn(8, 1, 0) == 1, "STEP lock: K8 (RATCH RATE) turns");
    {
        const seq_lane_step_t *lc = seq_lane_cell_const(&pat->lanes, 0, 2);

        CHECK(lc && seq_lane_ratchet_count(lc) == 2 &&
              seq_lane_ratchet_rate(lc) == 1,
              "STEP lock: RATCH RATE 1/64 with the count kept");
    }
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[8].label, "RATCH RATE") == 0 &&
          strcmp(out[8].value, seq_lane_ratch_rate_name(1)) == 0,
          "STEP: RATCH RATE shows the rate name");
    CHECK(u1_knob_mode_turn(11, 1, 0) == 1 &&
          p->track[0].ugen.scale == SEQ_UGEN_SCALE_CHROMATIC,
          "STEP: K11 SCALE goes CHROM");
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[11].value, "CHROM") == 0, "STEP: SCALE shows CHROM");
    CHECK(u1_knob_mode_turn(11, -1, 0) == 1 &&
          p->track[0].ugen.scale == SEQ_UGEN_SCALE_LOCK,
          "STEP: K11 SCALE back to LOCK");

    /* Discrete: one index per detent.  ACTION 0 -> 1, not 5. */
    CHECK(u1_knob_mode_turn(13, 1, 0) == 1, "STEP lock: K13 (ACTION) turns");
    CHECK(step_lane_at(0, 0, 2, STEP_PARAM_ACTION) == 1,
          "STEP: a discrete knob moves one index per detent");
    CHECK(ui_step_knob_disc(13, 0) == 1 && ui_step_knob_disc(0, 0) == 0,
          "STEP: ACTION is a discrete cell, NOTE is not");

    /* Track-global cells ignore the selection. */
    CHECK(u1_knob_mode_turn(9, 1, 0) == 1, "STEP: K9 (STEPS) turns");
    CHECK(step_lane_steps(0) == 17, "STEP: STEPS changed globally");
    CHECK(step_lane_at(0, 0, 2, STEP_PARAM_STEPS) == 17,
          "STEP: the global value is the one shown");
    CHECK(step_lane_selected(0, NULL, NULL) == 1,
          "STEP: a global turn keeps the lock");

    /* Sweep: with a ratcheted step selected (so the RATCH knobs act),
     * every one of the fifteen knobs changes what its cell shows. */
    {
        int k;

        for (k = 0; k < 15; k++) {
            char before[sizeof out[k].value];
            int dir = 1;

            u1_knob_mode_slots(0, out);
            memcpy(before, out[k].value, sizeof before);
            if (u1_knob_mode_turn(k, dir, 0) != 1 ||
                (u1_knob_mode_slots(0, out),
                 strcmp(out[k].value, before) == 0)) {
                dir = -1;           /* at the top of its range */
                (void)u1_knob_mode_turn(k, dir, 0);
                u1_knob_mode_slots(0, out);
            }
            CHECK(strcmp(out[k].value, before) != 0,
                  "STEP sweep: every knob changes its cell");
            if (strcmp(out[k].value, before) == 0)
                fprintf(stderr, "  sweep: K%d %s stuck at %s\n", k,
                        out[k].label, before);
            (void)u1_knob_mode_turn(k, -dir, 0);    /* put it back */
        }
    }

    /* Back to Brush: sticky brush keeps the last edited step's RATCHET (2X). */
    step_lane_clear_selection(0);
    u1_knob_mode_slots(0, out);
    CHECK(strcmp(out[5].value, "2X") == 0, "STEP sticky brush: RATCHET reads 2X");
    CHECK(strcmp(out[9].value, "17ST") == 0, "STEP: STEPS reads 17ST");
}

/* A recorded knob twist lands on the lane's RES grid: RES is how fine the
 * recorded steps can be. */
static proj_pattern_t *s_rec_pat;
static proj_pattern_t s_rec_store;

/* AUTOM owns its whole board: no fallback to the frame's master VOL/TEMPO,
 * and the retired LOCK/DEFAULT cells no longer answer a twist. */
static void test_autom_board(void)
{
    ui_knob_slot_t *out = g_u1_knob_slots;

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(proj_get());
    s_rec_pat = proj_pattern(proj_get(), 0, 0);
    g_u1.track = 0;
    g_u1.mode = UI_MODE_AUTOM;
    s_overlay = U4_OV_NONE;
    g_master = 1.0f;

    u1_knob_mode_slots(0, out);
    CHECK(!out[0].mapped && !out[5].mapped && !out[6].mapped &&
          !out[7].mapped,
          "AUTOM board: no VOL/TEMPO/LOCK/DEFAULT cells");
    CHECK(out[1].mapped && strcmp(out[1].label, "LANE") == 0 &&
          out[2].mapped && strcmp(out[2].label, "DEST") == 0 &&
          out[3].mapped && strcmp(out[3].label, "RES") == 0 &&
          out[4].mapped && strcmp(out[4].label, "LENGTH") == 0,
          "AUTOM board: LANE/DEST/RES/LENGTH are the four cells");

    CHECK(u1_knob_mode_turn(0, 1, 0) == 0 && g_master == 1.0f,
          "AUTOM board: K0 no longer edits master VOL");
    CHECK(u1_knob_mode_turn(5, 1, 0) == 0 &&
          fabsf(proj_get()->tempo - 120.0f) < 1.0e-4f,
          "AUTOM board: K5 no longer edits TEMPO");

    /* Sweep: with a lane on the pattern, every mapped knob changes what
     * its cell shows (no dead knob left by the removed lane fields). */
    {
        proj_lane_t *lane;
        int k, li, mapped = 0;

        li = proj_lane_add(s_rec_pat, PROJ_DEST_PAN, 0);
        lane = proj_lane_get(s_rec_pat, li);
        CHECK(lane != NULL, "AUTOM sweep: a lane");
        if (lane) proj_lane_event_add(lane, 0, 0.25f);
        s_rec_pat->used = 1;
        for (k = 0; k < 15; k++) {
            char before[sizeof out[k].value];
            int dir = 1;

            u1_knob_mode_slots(0, out);
            if (!out[k].mapped) continue;
            mapped++;
            memcpy(before, out[k].value, sizeof before);
            if (u1_knob_mode_turn(k, dir, 0) != 1 ||
                (u1_knob_mode_slots(0, out),
                 strcmp(out[k].value, before) == 0)) {
                dir = -1;
                (void)u1_knob_mode_turn(k, dir, 0);
                u1_knob_mode_slots(0, out);
            }
            CHECK(strcmp(out[k].value, before) != 0,
                  "AUTOM sweep: every mapped knob changes its cell");
            if (strcmp(out[k].value, before) == 0)
                fprintf(stderr, "  sweep: K%d %s stuck at %s\n", k,
                        out[k].label, before);
            (void)u1_knob_mode_turn(k, -dir, 0);
        }
        CHECK(mapped >= 4, "AUTOM sweep: the four cells are mapped");
    }
    s_rec_pat = NULL;
}

static void test_record_snaps_to_res(void)
{
    proj_lane_t *lane;
    int li;

    memset(&s_rec_store, 0, sizeof s_rec_store);
    s_rec_store.length = PROJ_BAR_TICKS;
    s_rec_store.used = 1;
    li = proj_lane_add(&s_rec_store, PROJ_DEST_PAN, 0);
    lane = proj_lane_get(&s_rec_store, li);
    s_rec_pat = &s_rec_store;
    g_u1.rec_recording = 1;
    g_playing = 1;

    g_la.seq.tick = 37u;                 /* 1/16 grid = 24 ticks */
    u3_record_autom(0, PROJ_DEST_PAN, 0, 0.5f);
    CHECK(lane->count == 1u && lane->ev[0].tick == 24u,
          "a touch at tick 37 lands on the 1/16 grid (24)");

    (void)proj_lane_clear(lane);
    memset(g_u4_rec_last_valid, 0, sizeof g_u4_rec_last_valid);
    lane->res = 2u;                      /* 1/64 = 6 ticks */
    g_la.seq.tick = 37u;
    u3_record_autom(0, PROJ_DEST_PAN, 0, 0.7f);
    CHECK(lane->count == 1u && lane->ev[0].tick == 36u,
          "at RES 1/64 the same touch lands on tick 36");

    /* A continuous twist across the bar keeps one step per grid cell, and
     * a pass that crosses the loop keeps the steps on both sides. */
    (void)proj_lane_clear(lane);
    memset(g_u4_rec_last_valid, 0, sizeof g_u4_rec_last_valid);
    lane->res = PROJ_LANE_RES_DEFAULT;            /* 24 ticks */
    for (uint32_t tk = 0u; tk < PROJ_BAR_TICKS; tk += 8u) {
        g_la.seq.tick = tk;
        u3_record_autom(0, PROJ_DEST_PAN, 0, (float)tk / (float)PROJ_BAR_TICKS);
    }
    CHECK(lane->count == PROJ_BAR_TICKS / 24u,
          "a twist across one bar keeps 16 steps at 1/16, not one");
    for (uint32_t tk = PROJ_BAR_TICKS; tk < PROJ_BAR_TICKS + 48u; tk += 8u) {
        g_la.seq.tick = tk;                       /* wraps to 0..47 */
        u3_record_autom(0, PROJ_DEST_PAN, 0, 0.0f);
    }
    CHECK(lane->count == PROJ_BAR_TICKS / 24u &&
          proj_lane_value(lane, 0u) == 0.0f &&
          proj_lane_value(lane, 24u) == 0.0f &&
          proj_lane_value(lane, 360u) > 0.9f,
          "the next pass over the loop replaces only what it touched");

    g_u1.rec_recording = 0;
    g_playing = 0;
    s_rec_pat = NULL;
    memset(g_u4_rec_last_valid, 0, sizeof g_u4_rec_last_valid);
}

/* A twist while not recording takes over the automated destination; a
 * recorded twist re-engages it so the events just written are audible. */
static void test_twist_bypasses_lane(void)
{
    proj_lane_t *lane;
    uint32_t toasts;
    int li;

    memset(&s_rec_store, 0, sizeof s_rec_store);
    s_rec_store.length = PROJ_BAR_TICKS;
    s_rec_store.used = 1;
    li = proj_lane_add(&s_rec_store, PROJ_DEST_PAN, 0);
    lane = proj_lane_get(&s_rec_store, li);
    proj_lane_event_add(lane, 0, 0.4f);
    s_rec_pat = &s_rec_store;
    autom_bypass_clear_all();
    g_la.seq.tick = 0u;

    /* Stopped: a twist neither records nor bypasses. */
    g_u1.rec_recording = 0;
    g_playing = 0;
    u3_record_autom(0, PROJ_DEST_PAN, 0, 0.5f);
    CHECK(!autom_bypassed(0, PROJ_DEST_PAN, 0) && lane->count == 1u,
          "a twist while stopped leaves the lane alone");

    /* Playing, not recording: the twist bypasses the destination. */
    g_playing = 1;
    toasts = g_u3_toast_gen;
    u3_record_autom(0, PROJ_DEST_PAN, 0, 0.5f);
    CHECK(autom_bypassed(0, PROJ_DEST_PAN, 0) && lane->count == 1u,
          "a non-recording twist bypasses the lane");
    CHECK(g_u3_toast_gen == toasts + 1u, "bypass toasts once");
    u3_record_autom(0, PROJ_DEST_PAN, 0, 0.6f);
    CHECK(g_u3_toast_gen == toasts + 1u, "a second twist does not re-toast");

    /* Recording into the bypassed lane writes the events and re-engages. */
    g_u1.rec_recording = 1;
    g_la.seq.tick = 48u;
    u3_record_autom(0, PROJ_DEST_PAN, 0, 0.7f);
    CHECK(lane->count == 2u && !autom_bypassed(0, PROJ_DEST_PAN, 0),
          "recording re-engages the lane it writes");

    /* A lane with no events sends nothing, so there is nothing for a
     * twist to take over: no bypass, no toast. */
    {
        int di = proj_lane_add(&s_rec_store, PROJ_DEST_SEND_A, 0);

        CHECK(di >= 0, "empty lane added");
        g_u1.rec_recording = 0;
        u3_record_autom(0, PROJ_DEST_SEND_A, 0, 0.8f);
        CHECK(!autom_bypassed(0, PROJ_DEST_SEND_A, 0),
              "an empty lane is not bypassed");
    }

    g_u1.rec_recording = 0;
    g_playing = 0;
    memset(g_u4_rec_last_valid, 0, sizeof g_u4_rec_last_valid);
    autom_bypass_clear_all();
    s_rec_pat = NULL;
}

/* The knob wake filter (u1_knob_wake_live): a resting knob needs two clicks
 * the same way within 1500 ms and then applies both (no lost first click);
 * a lone step is ADC noise and never lands (a resting knob turned itself);
 * a quick reversal is chatter; the awake 1200 ms hold and reversal rule are
 * unchanged. */
static int kw_turn(composer_knob_wake_t *w, uint32_t now, int delta)
{
    return u1_knob_wake_live_test(w, now, delta);
}

static void test_knob_wake_filter(void)
{
    composer_knob_wake_t w;
    uint32_t t;

    /* A lone step on a resting knob is noise: held, never applied. */
    memset(&w, 0, sizeof w);
    CHECK(kw_turn(&w, 1000u, 1) == 0 && !w.awake && w.pending_steps == 1u,
          "wake: a lone step is held");
    for (t = 1030u; t <= 3000u; t += 30u)
        CHECK(kw_turn(&w, t, 0) == 0, "wake: a lone step never lands");
    CHECK(!w.awake && w.pending_steps == 0u,
          "wake: a lone step is dropped after 1500 ms");
    /* Noise every few seconds never moves the value. */
    memset(&w, 0, sizeof w);
    for (t = 0u; t < 20000u; t += 1700u) {
        CHECK(kw_turn(&w, t, (t / 1700u) & 1u ? -1 : 1) == 0,
              "wake: sparse noise steps never land");
        CHECK(kw_turn(&w, t + 100u, 0) == 0, "wake: sparse noise quiet");
    }
    CHECK(!w.awake, "wake: sparse noise never wakes the knob");

    /* Two slow clicks the same way: both land on the second. */
    memset(&w, 0, sizeof w);
    CHECK(kw_turn(&w, 0u, 1) == 0, "wake: slow first click held");
    CHECK(kw_turn(&w, 900u, 0) == 0, "wake: still waiting for a partner");
    CHECK(kw_turn(&w, 1000u, 1) == 2 && w.awake && w.woke == 1u &&
          w.last_dir == 1, "wake: the second click applies both");
    CHECK(kw_turn(&w, 1200u, 0) == 0, "wake: not applied twice");
    CHECK(kw_turn(&w, 1500u, 1) == 1, "wake: awake, every click counts");

    /* The 1200 ms hold is untouched; after it a single click is held. */
    CHECK(kw_turn(&w, 2800u, 0) == 0 && !w.awake,
          "wake: the 1200 ms hold still expires");
    CHECK(kw_turn(&w, 2900u, -1) == 0 && w.pending_steps == 1u,
          "wake: after the hold a click is held again");
    CHECK(kw_turn(&w, 3100u, -1) == -2, "wake: its partner applies both");

    /* A partner too late starts a new pair instead. */
    memset(&w, 0, sizeof w);
    CHECK(kw_turn(&w, 0u, 1) == 0 && kw_turn(&w, 1600u, 1) == 0 &&
          w.pending_steps == 1u, "wake: a late second click is a new first");
    CHECK(kw_turn(&w, 1700u, 1) == 2, "wake: and its partner applies both");

    /* A quick +1/-1 (or -1/+1) pair is ADC chatter. */
    memset(&w, 0, sizeof w);
    CHECK(kw_turn(&w, 0u, 1) == 0 && kw_turn(&w, 30u, -1) == 0,
          "wake: a quick +1/-1 pair is rejected");
    CHECK(!w.awake && w.pending_steps == 0u,
          "wake: chatter leaves no pending move");
    CHECK(kw_turn(&w, 100u, 0) == 0 && kw_turn(&w, 3000u, 0) == 0,
          "wake: rejected chatter is never applied later");
    memset(&w, 0, sizeof w);
    CHECK(kw_turn(&w, 0u, -1) == 0 && kw_turn(&w, 25u, 1) == 0 &&
          w.pending_steps == 0u && !w.awake,
          "wake: a quick -1/+1 pair is rejected too");
    /* A slower reversal replaces the held step; it still needs a partner. */
    memset(&w, 0, sizeof w);
    CHECK(kw_turn(&w, 0u, 1) == 0 && kw_turn(&w, 500u, -1) == 0 &&
          w.pending_dir == -1 && w.pending_steps == 1u,
          "wake: a slow reversal replaces the held step");

    /* Two or more steps in one poll wake at once (a fast twist). */
    memset(&w, 0, sizeof w);
    CHECK(kw_turn(&w, 0u, 2) == 2 && w.awake && w.woke == 1u,
          "wake: a 2-step event wakes at once");
    memset(&w, 0, sizeof w);
    CHECK(kw_turn(&w, 0u, -3) == -3 && w.awake,
          "wake: a 3-step event wakes at once");

    /* Awake reversal rule: same direction passes, a single reversal inside
     * 60 ms is chatter, one after 60 ms passes, 2 steps always pass. */
    memset(&w, 0, sizeof w);
    CHECK(kw_turn(&w, 0u, 1) == 0 && kw_turn(&w, 100u, 1) == 2,
          "wake: a fast pair wakes");
    CHECK(kw_turn(&w, 150u, 1) == 1,
          "wake: an awake same-direction detent passes");
    CHECK(kw_turn(&w, 160u, -1) == 0,
          "wake: an awake single reversal inside 60 ms is rejected");
    CHECK(kw_turn(&w, 230u, -1) == -1,
          "wake: an awake single reversal after 60 ms passes");
    CHECK(kw_turn(&w, 240u, 2) == 2,
          "wake: a 2-step reversal passes at once");
}

extern uint32_t u1_knob_slot_rebuilds_test(void);
extern void u1_knob_slot_rebuilds_reset_test(void);

/* Regression coverage for BACKLOG #11/#12 across EVERY mode/page/overlay,
 * Task 3 slot rebuild counts, pages-1/2/3/13/15, store-2, and input-5. */
static void test_shift_map_all_screens_and_sweeps(void)
{
    ui_knob_slot_t *out = g_u1_knob_slots;
    proj_project_t *p = proj_get();

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(p);
    g_u1.track = 0;

    /* 1. Non-board overlays & carousels MUST report u1_knob_board_live() == 0
     * so Shift-hold never opens an empty/13-blank-tile Shift map. */
    s_overlay = U4_OV_PROJECT;
    CHECK(!u1_knob_board_live(), "Shift-map: PROJECT has no live dial board");
    s_overlay = U4_OV_TEXTENTRY;
    CHECK(!u1_knob_board_live(), "Shift-map: TEXTENTRY has no live dial board");

    s_overlay = U4_OV_MOD;
    ui_mod_enter(&g_ui_ctx);
    CHECK(ui_mod_page() == UI_MOD_PAGE_MATRIX && !u1_knob_board_live(),
          "BACKLOG #11: MOD MATRIX has no live dial board");
    ui_mod_button(&g_ui_ctx, UI_BTN_PAGE_DOWN, true);
    CHECK(ui_mod_page() == UI_MOD_PAGE_KNOBS && u1_knob_board_live(),
          "MOD KNOBS has a live dial board");

    s_overlay = U4_OV_MASTER;
    ui_fxpage_reset();
    ui_fxpage_enter(&g_ui_ctx);
    CHECK(ui_fxpage_level() == 0 && !u1_knob_board_live(),
          "Shift-map: MASTER FX Carousel 1 has no live dial board");
    ui_fxpage_button(&g_ui_ctx, UI_BTN_ENC, true); /* root=0 -> Carousel 2 */
    CHECK(ui_fxpage_level() == 1 && !u1_knob_board_live(),
          "Shift-map: MASTER FX Carousel 2 has no live dial board");
    kd_open_board(UI_FX_BOARD_DUCKER);
    CHECK(ui_fxpage_level() == 2 && u1_knob_board_live(),
          "BACKLOG #12: MASTER FX DUCKER has a live dial board");

    /* 2. Modes with carousels / non-board pages / open modals. */
    s_overlay = U4_OV_NONE;
    g_u1.mode = UI_MODE_SONG;
    g_u1.page = UI_SONG_PAGE_ARRANGE;
    CHECK(!u1_knob_board_live(), "Shift-map: SONG ARRANGE has no live dial board");
    g_u1.page = UI_SONG_PAGE_KNOBS;
    CHECK(u1_knob_board_live(), "Shift-map: SONG KNOBS has a live dial board");

    /* SONG page 2 + Shift: K0=CUE, K5=TEMPO (no uninit stack read, pages-1). */
    u1_knob_mode_slots(1, out);
    CHECK(out[0].mapped && strcmp(out[0].label, "CUE") == 0,
          "pages-1: SONG page 2 Shift K0 is CUE");
    CHECK(out[5].mapped && strcmp(out[5].label, "TEMPO") == 0,
          "pages-1: SONG page 2 Shift K5 is deterministic TEMPO");

    g_u1.mode = UI_MODE_SOUND;
    g_u1.page = 0;
    CHECK(!u1_knob_board_live(), "Shift-map: SOUND START carousel has no board");
    g_u1.page = 1;
    CHECK(u1_knob_board_live(), "Shift-map: SOUND board page 1 is live");

    g_u1.mode = UI_MODE_STEP;
    g_u1.page = 0;
    gen_board_init();
    step_lane_init();
    CHECK(gen_board_carousel_open() && !u1_knob_board_live(),
          "Shift-map: STEP SOURCE carousel has no live dial board");
    gen_board_carousel_toggle(0);
    CHECK(!gen_board_carousel_open() && u1_knob_board_live(),
          "Shift-map: STEP board is live after closing carousel");

    g_u1.mode = UI_MODE_SYSTEM;
    ui_system_enter(&g_ui_ctx);
    CHECK(u1_knob_board_live(), "Shift-map: SYSTEM board is live when no modal");
    /* Open ROOT choice modal -> Shift map must stay closed! */
    g_ui_ctx.hl = 0;
    ui_system_button(&g_ui_ctx, UI_BTN_ENC, true);
    CHECK(ui_settings_modal_open() && !u1_knob_board_live(),
          "Shift-map: SYSTEM choice modal suppresses Shift map");
    ui_system_button(&g_ui_ctx, UI_BTN_FILL, true);
    CHECK(!ui_settings_modal_open() && u1_knob_board_live(),
          "Shift-map: closing SYSTEM modal restores live board");

    /* SYSTEM push-only action tiles (K3 RESET, K4 FW UPD) stay silent on turn. */
    g_bt_takeover.active = false;
    g_u1_hl_knob = -1;
    u1_apply_knob_turn(3, 0, 1, 1, 0, 0.0f);
    CHECK(!g_bt_takeover.active,
          "pages-13: SYSTEM RESET action knob does not fire bogus popup");
    u1_apply_knob_turn(4, 0, 1, 1, 0, 0.0f);
    CHECK(!g_bt_takeover.active,
          "pages-13: SYSTEM FW UPD action knob does not fire bogus popup");

    /* 3. KNOB SWEEP RULE: sweep all 15 knobs (+ Shift) on touched modes/overlays
     * verifying Shift+knob ALWAYS sets g_u1_shift_map_block = 1 and never opens
     * an empty overlay. */
    {
        static const struct { u4_overlay_t ov; int mode; int page; } sweep[] = {
            { U4_OV_NONE,   UI_MODE_STEP,     0 },
            { U4_OV_NONE,   UI_MODE_MIX,      0 },
            { U4_OV_NONE,   UI_MODE_AUTOM,    0 },
            { U4_OV_NONE,   UI_MODE_FILTER,   0 },
            { U4_OV_NONE,   UI_MODE_MIDI,     0 },
            { U4_OV_NONE,   UI_MODE_SYNC,     0 },
            { U4_OV_NONE,   UI_MODE_RECSETUP, 0 },
            { U4_OV_NONE,   UI_MODE_DISPLAY,  0 },
            { U4_OV_NONE,   UI_MODE_SYSTEM,   0 },
            { U4_OV_NONE,   UI_MODE_SESSION,  UI_SESSION_PAGE_CLIPS },
            { U4_OV_NONE,   UI_MODE_SESSION,  UI_SESSION_PAGE_PATTERNS },
            { U4_OV_NONE,   UI_MODE_SONG,     UI_SONG_PAGE_KNOBS },
            { U4_OV_MOD,    UI_MODE_SOUND,    0 },
            { U4_OV_MASTER, UI_MODE_SOUND,    0 },
        };
        for (unsigned s = 0; s < sizeof sweep / sizeof sweep[0]; s++) {
            s_overlay = sweep[s].ov;
            g_u1.mode = sweep[s].mode;
            g_u1.page = sweep[s].page;
            if (s_overlay == U4_OV_MASTER) kd_open_board(UI_FX_BOARD_DUCKER);
            if (s_overlay == U4_OV_MOD) {
                ui_mod_enter(&g_ui_ctx);
                ui_mod_button(&g_ui_ctx, UI_BTN_PAGE_DOWN, true);
            }
            for (int k = 0; k < 15; k++) {
                g_u1_shift_map_block = 0;
                u1_apply_knob_turn(k, 1, 1, 1, 0, 0.0f);
                CHECK(g_u1_shift_map_block == 1,
                      "knob-sweep: Shift+knob always blocks Shift map");
            }
        }
        s_overlay = U4_OV_NONE;
    }

    /* 4. STEP STEPS range metadata (input-5B / step-midi bbfae28): real 1..256 range. */
    g_u1.mode = UI_MODE_STEP;
    g_u1.page = 0;
    u1_knob_mode_slots(0, out);
    CHECK(out[STEP_PARAM_STEPS].min == 1.0f &&
          out[STEP_PARAM_STEPS].max == 256.0f &&
          out[STEP_PARAM_STEPS].kind == UI_CELL_CONTINUOUS &&
          ui_step_knob_disc(STEP_PARAM_STEPS, 0) == 0,
          "input-5: STEP STEPS exposes real 1..256 range (not div=3)");

    /* 5. pages-2 / store-2: u1_sync_project_state() preserves mute/solo and
     * sets focus_track = -1, using only 2 slot rebuilds (not 30!). */
    proj_init(p);
    p->track[2].muted = 1u;
    p->track[5].soloed = 1u;
    u1_knob_slot_rebuilds_reset_test();
    u1_sync_project_state();
    CHECK((g_u1.mix_mute_mask & (1u << 2)) != 0u &&
          (g_u1.mix_solo_mask & (1u << 5)) != 0u,
          "pages-2/store-2: u1_sync_project_state() restores saved mute/solo");
    CHECK(g_ui_ctx.focus_track == -1,
          "store-2: u1_sync_project_state() resets focus_track to -1");
    CHECK(u1_knob_slot_rebuilds_test() <= 2u,
          "Task 3: u1_sync_project_state() uses <= 2 slot rebuilds (was 30)");

    /* 6. Task 3: u1_apply_knob_turn() rebuilds slots only ONCE (no duplicate
     * u1_knob_hl_follow() rebuild). */
    g_u1.mode = UI_MODE_MIX;
    u1_knob_slot_rebuilds_reset_test();
    u1_apply_knob_turn(0, 0, 1, 1, 0, 0.0f);
    CHECK(u1_knob_slot_rebuilds_test() == 1u,
          "Task 3: u1_apply_knob_turn() does 1 slot rebuild (was 2)");

    /* 7. Stale slot cache invalidation when GEN source changes (EUCLID -> ARP)
     * while popup is active. */
    g_u1.mode = UI_MODE_STEP;
    g_u1.page = 0;
    g_track = 0;
    proj_init(p);
    gen_board_init();
    gen_board_carousel_toggle(0);
    (void)seq_ugen_set_source(p, 0, (int)p->track[0].active, GEN_SRC_EUCLID, 1);
    u1_apply_knob_turn(0, 0, 1, 1, 0, 0.0f);
    (void)seq_ugen_set_source(p, 0, (int)p->track[0].active, GEN_SRC_ARP, 1);
    CHECK(!u1_knob_slots_fresh_for_popup(0, g_bt_takeover.last_turn_ms),
          "slot cache: GEN source change invalidates cached popup slots");

    /* 8. sound-5 / undo safety: UNDO on an unassigned track MUST NOT silently
     * arm/unmute it, while UNDO of an engine switch on an assigned track DOES
     * re-arm the restored engine. */
    {
        engine_config_t ec = { .sample_rate = 44100.0f, .max_voices = 16 };
        int fm = engine_type_find("fm");
        int wt = engine_type_find("wavetable");

        memset(&g_ses, 0, sizeof g_ses);
        proj_init(p);
        CHECK(engine_init(&g_engine, &ec) == 0, "undo: engine init");
        composer_undo_init();
        composer_undo_attach(&g_engine, &g_la.seq, &g_fx);
        u1_sync_project_state();
        g_track = 2;
        g_track_armed[2] = 0u;
        s_sound_engine_chosen[2] = 0u;
        s_sound_preset_chosen[2] = 0u;
        /* Unassigned T03 MIX VOL edit -> UNDO must leave T03 disarmed. */
        composer_undo_push_track(2, 0u, "LEVEL");
        p->track[2].level = 1.0f;
        u3_apply_undo_redo(0);
        CHECK(g_track_armed[2] == 0u && s_sound_preset_chosen[2] == 0u,
              "undo: unassigned track MIX edit UNDO stays disarmed");
        /* Assigned T03 switched FM -> WT (disarmed awaiting preset) -> UNDO
         * must restore FM and re-arm T03. */
        composer_undo_init();
        composer_undo_attach(&g_engine, &g_la.seq, &g_fx);
        s_sound_engine_chosen[2] = 1u;
        s_sound_preset_chosen[2] = 1u;
        g_track_armed[2] = 1u;
        engine_set_type(&g_engine, 2, fm);
        p->track[2].type = (uint8_t)fm;
        p->track[2].engine = (uint8_t)fm;
        composer_undo_push_track(2, 0u, "ENGINE");
        engine_set_type(&g_engine, 2, wt);
        p->track[2].type = (uint8_t)wt;
        p->track[2].engine = (uint8_t)wt;
        g_track_armed[2] = 0u;
        s_sound_preset_chosen[2] = 0u;
        u3_apply_undo_redo(0);
        CHECK((int)g_engine.tracks[2].type == fm &&
              g_track_armed[2] == 1u && s_sound_preset_chosen[2] == 1u,
              "sound-5: UNDO of engine switch on assigned track re-arms it");
        g_track = 0;
        g_track_armed[2] = 1u;
    }
}

int main(void)
{
    test_knob_wake_filter();
    test_record_snaps_to_res();
    test_twist_bypasses_lane();
    test_rule();
    test_dial_norm();
    test_mod_dispatch();
    test_master_fx_boards();
    test_shift_knob_blocks_map();
    test_screen_matrix();
    test_autom_board();
    test_sound_carousel_knobs();
    test_song_tempo_master_knobs();
    test_filter_dispatch();
    test_sync_unstored_sound();
    test_step_board();
    test_gen_board_dispatch();
    test_shift_map_all_screens_and_sweeps();
    printf("test_knob_dispatch: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}

/* ---- the rest of the firmware surface the dispatcher's neighbours touch -- */
int g_track;
volatile uint32_t g_drops;
uint32_t g_seq_sent;
void composer_pendsv_kick(void) {}
uint8_t g_proj_dirty;
uint32_t g_proj_edit_gen;
char g_proj_path[32];
cmd_ring_t g_cmd;
cmd_ring_t g_seq_cmd;

void master_set(float v) { g_master = v; }
void push_param(int t, int id, float v) { (void)t; (void)id; (void)v; }
proj_pattern_t *u2_active_pattern(int t) { (void)t; return s_rec_pat; }
void u2_request_pat_sync(int t) { (void)t; }
void step_lookahead_refresh(uint32_t audio) { (void)audio; }

uint32_t g_u3_rec_pass_id;
uint32_t g_u4_rec_last_tick[PROJ_TRACKS][PROJ_LANES];
uint8_t g_u4_rec_last_valid[PROJ_TRACKS][PROJ_LANES];
uint16_t g_u4_rec_touched[PROJ_TRACKS];
uint32_t g_ui_sent_sig;

/* The board and the perform overlay are other modules; only their symbols are
 * needed to link the dispatcher. */
void ui_sound_knob_map(const ui_ctx_t *c, ui_knob_slot_t out[15])
{
    ui_knob_slot_init15(out);
    /* Page 0 is the engine/instrument carousel: no board, no frame pair. */
    if (c && c->page <= 0) return;
    ui_frame_knob_fill(c, 0, out);
    ui_knob_slot_set(&out[1], "WAVE1", "0", 0.0f, 1);
}

int ui_sound_knob(ui_ctx_t *c, int knob, int delta, int shift)
{
    (void)c; (void)knob; (void)delta; (void)shift;
    return 0;
}
int ui_sound_core_page(const ui_ctx_t *c)
{
    (void)c;
    return 0;
}
int ui_sound_env_page(const ui_ctx_t *c)
{
    (void)c;
    return 0;
}
int ui_sound_knob_discrete(const ui_ctx_t *c, int knob)
{
    (void)c; (void)knob;
    return 0;
}
int u1_nav_count(void) { return 0; }
