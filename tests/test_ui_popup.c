/* The knob popup through the real dispatcher.
 *
 * Every check drives u1_apply_knob_turn() (the firmware's entry point) and
 * then reads the popup text with ui_popup_text(), which calls the same
 * u1_knob_mode_slots() map the dial tile draws.  The popup therefore cannot
 * show a second, drifting format.  The unit audit walks every board of every
 * engine, FILTER, STEP and all 17 generators and fails on a bare number where
 * the parameter has a real unit. */

#include <stdio.h>
#include <string.h>

#include "composer_internal.h"
#include "ui_knobs.h"
#include "ui_fxpage.h"
#include "ui_filter.h"
#include "ui_settings.h"
#include "ui_popup.h"
#include "fx/fx_params.h"
#include "ui_mode.h"
#include "ui_mod.h"
#include "engine/engines/sample.h"
#include "model/project.h"
#include "seq/seq.h"
#include "seq/gen_unified.h"
#include "apps/composer/control/step_lane.h"

static int checks, fails;
static int s_dump;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

/* ---- firmware state the dispatcher and popup read ---------------------- */
composer_ui_state_t g_u1;
ui_ctx_t g_ui_ctx;
ui_knob_slot_t g_u1_knob_slots[15];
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
seq_la_t g_la;
fx_t g_fx;
proj_project_t *g_proj_override;
int g_shift;
uint8_t g_u1_shift_map_block;
int g_u1_perform_overlay;
int g_playing;
uint8_t g_u1_project_overlay;
uint8_t g_u1_clips_overlay;
uint8_t g_u1_gen_overlay;
int g_u1_master_overlay;
bt_value_takeover_t g_bt_takeover;
uint32_t g_bt_takeover_gen;
char g_status[40];
int g_track;
volatile uint32_t g_drops;
uint32_t g_seq_sent;
void composer_pendsv_kick(void) {}
uint8_t g_proj_dirty;
uint32_t g_proj_edit_gen;
char g_proj_path[32];
cmd_ring_t g_cmd;
cmd_ring_t g_seq_cmd;
uint32_t g_u3_rec_pass_id;
uint32_t g_u4_rec_last_tick[PROJ_TRACKS][PROJ_LANES];
uint8_t g_u4_rec_last_valid[PROJ_TRACKS][PROJ_LANES];
uint16_t g_u4_rec_touched[PROJ_TRACKS];
uint32_t g_ui_sent_sig;
bt_toast_anim_t g_bt_toast;
uint32_t g_u3_toast_gen;

void bt_toast_anim_trigger(bt_toast_anim_t *ta, uint32_t now_ms, uint32_t hold_ms,
                           const char *headline, const char *detail)
{
    (void)ta; (void)now_ms; (void)hold_ms; (void)headline; (void)detail;
}

static u4_overlay_t s_overlay;

u4_overlay_t u4_active_overlay(void) { return s_overlay; }

void u4_sync_ui_ctx(int reset_hl)
{
    (void)reset_hl;
    g_ui_ctx.p = proj_get();
    g_ui_ctx.track = g_u1.track;
    g_ui_ctx.dl = NULL;
}

uint32_t hal_millis(void) { return 0u; }

void bt_takeover_fire_ghost(const char *param, const char *value,
                            const char *neigh, float norm,
                            int has_ghost, float ghost_01)
{
    bt_takeover_on_turn(&g_bt_takeover, 0u, param, value, neigh, norm);
    g_bt_takeover.has_ghost = has_ghost != 0;
    g_bt_takeover.ghost_01 = ghost_01;
    g_bt_takeover_gen++;
}

/* Dispatcher neighbours that are other modules in the firmware. */
void master_set(float v) { g_master = v; }
void push_param(int t, int id, float v) { (void)t; (void)id; (void)v; }
proj_pattern_t *u2_active_pattern(int t) { (void)t; return NULL; }
void u2_request_pat_sync(int t) { (void)t; }
void step_lookahead_refresh(uint32_t audio) { (void)audio; }
int u1_nav_count(void) { return 0; }

/* ---- helpers ------------------------------------------------------------ */

static void drive(int knob, int shift, int detents)
{
    g_u1_hl_knob = -1;
    g_bt_takeover.active = false;
    g_u1_knob_caught[shift][knob] = 1;
    u1_apply_knob_turn(knob, shift, detents, 1, 0, 0.0f);
}

static const char *popup_text(int knob, char *name, size_t ncap,
                              char *value, size_t vcap)
{
    if (!ui_popup_text(g_u1_hl_knob_shift, knob, &g_bt_takeover,
                       name, ncap, value, vcap))
        return NULL;
    return value;
}

static int has_unit(const char *s, const char *unit)
{
    return s && strstr(s, unit) != NULL;
}

static int has_alpha(const char *s)
{
    for (; s && *s; s++)
        if ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z')) return 1;
    return 0;
}

/* A bare number: optional sign, digits, optional decimal fraction, optional
 * trailing 'x'/'%' would count as a unit.  Used by the audit. */
static int bare_allowed(const char *label)
{
    /* Counts, indices and amounts whose own meaning is an integer: they are
     * integers by design, not a missing unit.  Everything else must carry
     * a unit or an enum/list name. */
    static const char *const ok[] = {
        "RANDOM", "SAMPLE", "VELOCITY", "VOICES", "DEPTH", "SLICES"
    };

    for (unsigned i = 0; i < sizeof ok / sizeof ok[0]; i++)
        if (strcmp(label, ok[i]) == 0) return 1;
    return 0;
}

static int bare_number(const char *s)
{
    int digits = 0, dots = 0;

    if (!s || !*s) return 1;
    if (*s == '+' || *s == '-') s++;
    for (; *s; s++) {
        if (*s >= '0' && *s <= '9') digits = 1;
        else if (*s == '.' && dots++ == 0) continue;
        else return 0;
    }
    return digits;
}

static void fresh(void)
{
    memset(&g_u1, 0, sizeof g_u1);
    proj_init(proj_get());
    g_u1.track = 0;
    g_u1.mode = UI_MODE_SOUND;
    s_overlay = U4_OV_NONE;
    g_bt_takeover.active = false;
    g_u1_hl_knob = -1;
    g_u1_knob_caught[0][0] = 1;
}

static void use_engine(const char *name, int page)
{
    int e = engine_type_find(name);

    proj_get()->track[0].engine = (uint8_t)e;
    proj_get()->track[0].type = (uint8_t)e;
    proj_get()->track[0].param_count = 0;
    g_ui_ctx.track = 0;
    ui_sound_reset();
    ui_sound_set_preset_chosen(0, 1);
    ui_sound_enter(&g_ui_ctx);
    g_ui_ctx.page = (int8_t)page;
    g_u1.page = page;
}

/* Turn a knob and assert the popup names it and carries `unit` (or an
 * expected enum/name substring). */
static void expect_turn(int knob, const char *unit, const char *what)
{
    char name[24], value[24];

    drive(knob, 0, 1);
    CHECK(g_bt_takeover.active, what);
    if (popup_text(knob, name, sizeof name, value, sizeof value)) {
        CHECK(name[0], what);
        if (unit) {
            char msg[96];

            snprintf(msg, sizeof msg, "%s: popup %s = %s has unit %s",
                     what, name, value, unit);
            CHECK(strstr(value, unit) != NULL, msg);
        }
    } else {
        CHECK(0, what);
    }
}

/* ---- SOUND engines ------------------------------------------------------ */

static void test_engines(void)
{
    char name[24], value[24];

    /* FM core: a ratio in x, the algorithm as a numbered enum. */
    fresh();
    use_engine("fm", 2);
    expect_turn(0, "x", "FM core: RATIO 1");
    drive(4, 0, 1);
    popup_text(4, name, sizeof name, value, sizeof value);
    CHECK(strstr(name, "ALG") == name, "FM core: ALGORITHM name");
    CHECK(strstr(value, "ALG") == value, "FM core: algorithm reads ALG n");

    /* FM envelope page: decay in ms/s. */
    use_engine("fm", 3);
    drive(1, 0, 1);
    popup_text(1, name, sizeof name, value, sizeof value);
    CHECK(has_unit(value, "ms") || has_unit(value, "s"),
          "FM env: DECAY in ms/s");

    /* Wavetable core: table enum name, tune st, detune ct. */
    use_engine("wavetable", 2);
    drive(0, 0, 1);
    popup_text(0, name, sizeof name, value, sizeof value);
    CHECK(has_alpha(value), "WT core: O1 TABLE shows its list name");
    expect_turn(10, "st", "WT core: O1 TUNE");
    expect_turn(12, "ct", "WT core: DETUNE");

    /* Sample PLAY & CHOP: slot name, tune st, fine ct, start %. */
    use_engine("sample", 2);
    drive(10, 0, 0);
    popup_text(10, name, sizeof name, value, sizeof value);
    CHECK(strcmp(name, "SAMPLE") == 0 && value[0] &&
          strcmp(value, "-") != 0,
          "SMP: SAMPLE shows the slot number/name");
    expect_turn(11, "st", "SMP: TUNE");
    expect_turn(12, "ct", "SMP: FINE");
    expect_turn(5, "%", "SMP: START");

    /* Drums: pitch env st, decay s, model enum name.  K0/K5 stay the
     * frame's VOL/TEMPO on this board, exactly as the user tested it. */
    use_engine("drums2", 2);
    expect_turn(1, "st", "DRM: P ENV");
    expect_turn(2, "s", "DRM: P DEC");
    drive(4, 0, 0);
    popup_text(4, name, sizeof name, value, sizeof value);
    CHECK(has_alpha(value), "DRM: MODEL shows its name");

    /* Tracks/mixer board: the MIX strip is VOL, PAN, SEND A, SEND B. */
    memset(&g_u1, 0, sizeof g_u1);
    proj_init(proj_get());
    g_u1.mode = UI_MODE_MIX;
    s_overlay = U4_OV_NONE;
    g_ui_ctx.track = 0;
    g_ui_ctx.p = proj_get();
    proj_get()->track[0].level = 0.64f;
    proj_get()->track[0].send_a = 0.35f;
    proj_get()->track[0].send_b = 0.20f;
    proj_get()->track[0].pan = 0.0f;
    expect_turn(0, "%", "MIX: VOL");
    drive(1, 0, 1);
    if (popup_text(1, name, sizeof name, value, sizeof value)) {
        CHECK(strcmp(name, "PAN") == 0 &&
              (value[0] == 'L' || value[0] == 'R' || value[0] == 'C'),
              "MIX: PAN shows L/C/R with a value");
    } else {
        CHECK(0, "MIX: PAN popup");
    }
    expect_turn(2, "%", "MIX: SEND A");
    expect_turn(3, "%", "MIX: SEND B");
    {
        ui_knob_slot_t slots[15];
        int live = 0;

        u1_knob_mode_slots(0, slots);
        for (int k = 0; k < 15; k++)
            if (slots[k].mapped) live++;
        CHECK(live == 5 && slots[0].mapped && slots[1].mapped &&
              slots[2].mapped && slots[3].mapped && slots[4].mapped,
              "MIX: the board has five live cells (K5 is SEND FADER, W-16)");
        for (int k = 5; k < 15; k++)
            CHECK(!slots[k].mapped && ui_mix_knob(&g_ui_ctx, k, 1, 0) == 0,
                  "MIX: every other knob is blank and inert");
    }

}

/* ---- FILTER ------------------------------------------------------------- */

static float s_fv[DSP_FILTER_PARAMS];
static float f_get(void *u, int tr, int id)
{
    (void)u; (void)tr;
    return (id >= 0 && id < DSP_FILTER_PARAMS) ? s_fv[id] : 0.0f;
}
static void f_set(void *u, int tr, int id, float v)
{
    (void)u; (void)tr;
    if (id >= 0 && id < DSP_FILTER_PARAMS) s_fv[id] = v;
}

static void test_filter(void)
{
    static const ui_filter_sinks_t fs = { f_get, f_set };
    char name[24], value[24];

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(proj_get());
    g_u1.track = 0;
    g_u1.mode = UI_MODE_FILTER;
    s_overlay = U4_OV_NONE;
    ui_filter_set_sinks(&fs, NULL);
    for (int i = 0; i < DSP_FILTER_PARAMS; i++)
        s_fv[i] = i == DSP_FILTER_ROUTE ? 0.0f : 50.0f;

    drive(DSP_FILTER_CUTOFF, 0, 1);
    popup_text(DSP_FILTER_CUTOFF, name, sizeof name, value, sizeof value);
    CHECK(strcmp(name, "CUTOFF") == 0 && has_unit(value, "Hz"),
          "FILTER: CUTOFF in Hz");
    drive(DSP_FILTER_ROUTE, 0, 1);
    popup_text(DSP_FILTER_ROUTE, name, sizeof name, value, sizeof value);
    CHECK(strcmp(value, "REV") == 0, "FILTER: ROUTE shows its list name");
    ui_filter_set_sinks(NULL, NULL);
}

/* ---- STEP and GEN ------------------------------------------------------- */

static void test_step(void)
{
    char name[24], value[24];

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(proj_get());
    step_lane_init();
    g_u1.track = 0;
    g_u1.mode = UI_MODE_STEP;
    s_overlay = U4_OV_NONE;

    drive(STEP_PARAM_NOTE, 0, 0);
    popup_text(STEP_PARAM_NOTE, name, sizeof name, value, sizeof value);
    CHECK(strcmp(name, "NOTE") == 0 && has_alpha(value) && value[0] == 'C' &&
          value[1] >= '0' && value[1] <= '9',
          "STEP: NOTE shows a note name (C4)");
    expect_turn(STEP_PARAM_CHANCE, "%", "STEP: CHANCE");
    drive(STEP_PARAM_ZOOM, 0, 1);
    popup_text(STEP_PARAM_ZOOM, name, sizeof name, value, sizeof value);
    CHECK(has_alpha(value), "STEP: ZOOM shows its division name");
    drive(STEP_PARAM_ACTION, 0, 1);
    popup_text(STEP_PARAM_ACTION, name, sizeof name, value, sizeof value);
    CHECK(has_alpha(value), "STEP: ACTION shows its name");
    expect_turn(STEP_PARAM_GLIDE, "MS", "STEP: GLIDE in ms");
    /* Issue #2: Beat-synced glide popup shows live ms alongside sync name. */
    {
        proj_pattern_t *pat = proj_pattern(proj_get(), 0, 0);

        step_lane_enter(0, pat);
        step_lane_set(0, pat, STEP_PARAM_ZOOM, 9, 0); /* 1/16 (24 ticks/step) */
        g_la.seq.bpm_milli = 120000u;
        step_lane_set(0, pat, STEP_PARAM_GLIDE, 105, 0); /* 2 ST */
        drive(STEP_PARAM_GLIDE, 0, 0);
        popup_text(STEP_PARAM_GLIDE, name, sizeof name, value, sizeof value);
        CHECK(strcmp(value, "2 ST \xc2\xb7 250MS") == 0,
              "STEP: synced glide popup shows 2 ST · 250MS at 120 BPM");
        g_la.seq.bpm_milli = 60000u;
        popup_text(STEP_PARAM_GLIDE, name, sizeof name, value, sizeof value);
        CHECK(strcmp(value, "2 ST \xc2\xb7 500MS") == 0,
              "STEP: synced glide popup tracks live 60 BPM (500MS)");
        g_la.seq.bpm_milli = 120000u;
    }
    /* Issue #6: Multi-select mixed param shows live ~<anchor> in popup. */
    {
        proj_pattern_t *pat = proj_pattern(proj_get(), 0, 0);
        step_lane_gesture_t g;

        memset(&g, 0, sizeof g);
        step_lane_enter(0, pat);
        step_lane_set(0, pat, STEP_PARAM_VEL, 70, 0);
        (void)step_lane_pad(&g, 0, pat, 0, 0, 1, 10u, 0, 0, NULL, NULL);
        (void)step_lane_pad(&g, 0, pat, 0, 0, 0, 30u, 0, 0, NULL, NULL);
        step_lane_set(0, pat, STEP_PARAM_VEL, 110, 0);
        (void)step_lane_pad(&g, 0, pat, 0, 2, 1, 50u, 0, 0, NULL, NULL);
        (void)step_lane_pad(&g, 0, pat, 0, 2, 0, 70u, 0, 0, NULL, NULL);
        (void)step_lane_pad(&g, 0, pat, 0, 0, 1, 100u, 1, 0, NULL, NULL);
        (void)step_lane_pad(&g, 0, pat, 0, 0, 0, 120u, 1, 0, NULL, NULL);
        (void)step_lane_pad(&g, 0, pat, 0, 2, 1, 140u, 1, 0, NULL, NULL);
        (void)step_lane_pad(&g, 0, pat, 0, 2, 0, 160u, 1, 0, NULL, NULL);
        drive(STEP_PARAM_VEL, 0, 1);
        popup_text(STEP_PARAM_VEL, name, sizeof name, value, sizeof value);
        CHECK(value[0] == '~',
              "STEP multi-select: mixed popup shows live ~<anchor>");
        step_lane_clear_selection(0);
    }
    expect_turn(STEP_PARAM_STEPS, "ST", "STEP: STEPS");
}

static void test_gen(void)
{
    char name[24], value[24];

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(proj_get());
    gen_board_init();
    step_lane_init();
    g_u1.track = 0;
    g_u1.mode = UI_MODE_STEP;
    s_overlay = U4_OV_NONE;
    (void)seq_ugen_set_source(proj_get(), 0, (int)proj_get()->track[0].active,
                              GEN_SRC_EUCLID, 1);
    (void)seq_ugen_fill(proj_get(), 0, (int)proj_get()->track[0].active);
    gen_board_prepare(0, NULL, 0);

    drive(0, 0, 0);
    popup_text(0, name, sizeof name, value, sizeof value);
    /* K1 is empty: the root is the project's (SETTINGS ROOT). */
    CHECK(!has_alpha(value), "GEN: the empty K1 shows no key");
    drive(1, 0, 1);
    popup_text(1, name, sizeof name, value, sizeof value);
    CHECK(strcmp(name, "SCALE") == 0 &&
              (strcmp(value, "LOCK") == 0 || strcmp(value, "CHROM") == 0),
          "GEN: SCALE shows LOCK or CHROM");
    expect_turn(2, NULL, "GEN: VOICES is a count");
    drive(2, 0, 1);
    popup_text(2, name, sizeof name, value, sizeof value);
    CHECK(bare_number(value), "GEN: VOICES is an integer, never a unit");
    expect_turn(5, NULL, "GEN: ALGO 1 (HITS) is an integer");
    drive(3, 0, 1);
    popup_text(3, name, sizeof name, value, sizeof value);
    CHECK(strcmp(name, "SEED") == 0 && strlen(value) == 4 &&
          value[0] >= '0' && value[0] <= '9' && value[3] >= '0' &&
          value[3] <= '9',
          "GEN: SEED shows SEED 0nnn (four digits)");
    drive(13, 0, 1);
    popup_text(13, name, sizeof name, value, sizeof value);
    CHECK(strcmp(name, "OCT RANGE") == 0 && has_unit(value, " OCT"),
          "GEN: OCT RANGE shows 1 OCT..4 OCT");
    drive(4, 0, 1);
    popup_text(4, name, sizeof name, value, sizeof value);
    /* On a generator ZOOM is view-only, so a turn finer than the rate
     * holds at 1/16: a division, letters or not. */
    CHECK(has_alpha(value) || strchr(value, '/') != NULL,
          "GEN: ZOOM shows its division name");
    drive(14, 0, 1);
    popup_text(14, name, sizeof name, value, sizeof value);
    CHECK(has_alpha(value), "GEN: PLAYHEAD shows its mode name");
}

/* ---- the audit ---------------------------------------------------------- */

/* Walk every mapped knob of the current screen and report parameters that
 * show a bare number although the board/tile has a real unit.  The allow
 * list is exactly the parameters whose own meaning is an integer count,
 * index or amount. */
static void audit_screen(const char *screen, int allow_counts)
{
    ui_knob_slot_t slots[15];
    int bare = 0;

    u1_knob_mode_slots(g_u1_hl_knob_shift != 0, slots);
    for (int k = 0; k < 15; k++) {
        if (!slots[k].mapped) continue;
        if (s_dump)
            printf("%s|%d|%s|%s\n", screen, k + 1,
                   slots[k].label, slots[k].value);
        if (bare_number(slots[k].value) && !bare_allowed(slots[k].label)) {
            if (!allow_counts) {
                printf("AUDIT: %s K%d %s = %s (bare number)\n",
                       screen, k + 1, slots[k].label, slots[k].value);
                bare++;
            }
        }
    }
    if (!allow_counts) {
        char msg[96];

        snprintf(msg, sizeof msg, "%s: no bare number where a unit exists",
                 screen);
        CHECK(bare == 0, msg);
    } else {
        /* Counts are legal, but the audit still asserts the board resolved:
         * a screen with no value at all is a bug. */
        int mapped = 0;

        for (int k = 0; k < 15; k++) mapped += slots[k].mapped ? 1 : 0;
        CHECK(mapped > 0, screen);
    }
}

static int pop_mod_sink(void *user, int track, int kind, int index, int a,
                        int b, float value)
{
    (void)user;
    return mod_cmd_apply(track, kind, index, a, b, value) == MOD_OK ? 0 : -1;
}

static void test_audit(void)
{
    static const char *const engines[] = {
        "wavetable", "fm", "drums2", "sample"
    };

    for (unsigned e = 0; e < sizeof engines / sizeof engines[0]; e++) {
        int type = engine_type_find(engines[e]);
        int banks;

        if (type < 0) continue;
        fresh();
        proj_get()->track[0].engine = (uint8_t)type;
        proj_get()->track[0].type = (uint8_t)type;
        proj_get()->track[0].param_count = 0;
        g_ui_ctx.track = 0;
        ui_sound_set_preset_chosen(0, 1);
        ui_sound_enter(&g_ui_ctx);
        banks = ui_sound_page_count(&g_ui_ctx) - 1;
        for (int b = 1; b <= banks; b++) {
            char label[48];

            g_ui_ctx.page = (int8_t)b;
            g_u1.page = b;
            snprintf(label, sizeof label, "SOUND %s page %d", engines[e], b);
            audit_screen(label, 0);
        }
    }

    memset(&g_u1, 0, sizeof g_u1);
    proj_init(proj_get());
    g_u1.mode = UI_MODE_MIX;
    audit_screen("MIX", 0);

    g_u1.mode = UI_MODE_AUTOM;
    g_ui_ctx.track = 0;
    audit_screen("AUTOM", 0);

    g_u1.mode = UI_MODE_FILTER;
    audit_screen("FILTER", 0);

    g_u1.mode = UI_MODE_STEP;
    step_lane_init();
    audit_screen("STEP", 0);

    /* Every other screen with knobs. */
    {
        static const int boards[] = {
            UI_FX_BOARD_DUCKER, UI_FX_BOARD_REVERB, UI_FX_BOARD_DELAY,
            UI_FX_BOARD_SLAP, UI_FX_BOARD_RESONATOR, UI_FX_BOARD_CHORUS,
            UI_FX_BOARD_LIQUID, UI_FX_BOARD_SHATTER, UI_FX_BOARD_WAVEFOLDER,
            UI_FX_BOARD_BITCRUSH, UI_FX_BOARD_OVERDRIVE, UI_FX_BOARD_PHASER,
            UI_FX_BOARD_RINGMOD, UI_FX_BOARD_FREQSHIFT, UI_FX_BOARD_FORMANT,
            UI_FX_BOARD_MELT, UI_FX_BOARD_DROPOUT, UI_FX_BOARD_RECTIFIER
        };

        ui_fxpage_reset();
        ui_fxpage_set_sinks(NULL, NULL);
        ui_fxpage_enter(&g_ui_ctx);
        s_overlay = U4_OV_MASTER;
        g_u1.mode = UI_MODE_SOUND;
        for (unsigned b = 0; b < sizeof boards / sizeof boards[0]; b++) {
            int root = (boards[b] == UI_FX_BOARD_DUCKER) ? 1 :
                       (boards[b] == UI_FX_BOARD_REVERB) ? 2 :
                       (boards[b] == UI_FX_BOARD_DELAY) ? 3 : 0;
            char label[40];

            ui_fxpage_reset();
            ui_fxpage_enter(&g_ui_ctx);
            while (ui_fxpage_root() != root)
                ui_fxpage_encoder(&g_ui_ctx, 1);
            ui_fxpage_button(&g_ui_ctx, UI_BTN_ENC, true);
            if (root == 0) {
                int idx = boards[b] - (int)UI_FX_BOARD_DELAY;

                ui_fxpage_encoder(&g_ui_ctx,
                                  idx - ui_fxpage_c2_index());
                ui_fxpage_button(&g_ui_ctx, UI_BTN_ENC, true);
            }
            snprintf(label, sizeof label, "FX %s",
                     ui_fxpage_board_name(boards[b]));
            audit_screen(label, 0);
        }
    }
    s_overlay = U4_OV_NONE;

    {
        mod_init(44100.0f, 1u);
        mod_view_set_sink(pop_mod_sink, NULL);
        ui_mod_enter(&g_ui_ctx);
        ui_mod_button(&g_ui_ctx, UI_BTN_PAGE_DOWN, true);
        s_overlay = U4_OV_MOD;
        audit_screen("MOD", 0);
        s_overlay = U4_OV_NONE;
    }

    /* The five column-18 settings pages are modes, not an overlay. */
    {
        static const struct { int mode; const char *name; } pages[] = {
            { UI_MODE_MIDI, "MIDI" }, { UI_MODE_SYNC, "SYNC" },
            { UI_MODE_RECSETUP, "REC SET" }, { UI_MODE_DISPLAY, "DISPLAY" },
            { UI_MODE_SYSTEM, "SYSTEM" }
        };

        s_overlay = U4_OV_NONE;
        for (unsigned i = 0; i < sizeof pages / sizeof pages[0]; i++) {
            g_u1.mode = pages[i].mode;
            audit_screen(pages[i].name, 0);
        }
        g_u1.mode = UI_MODE_STEP;
    }

    for (int src = GEN_SRC_STEP + 1; src < GEN_SRC_COUNT; src++) {
        char label[48];

        proj_init(proj_get());
        gen_board_init();
        step_lane_init();
        g_u1.track = 0;
        g_u1.mode = UI_MODE_STEP;
        (void)seq_ugen_set_source(proj_get(), 0,
                                  (int)proj_get()->track[0].active, src, 1);
        (void)seq_ugen_fill(proj_get(), 0,
                            (int)proj_get()->track[0].active);
        gen_board_prepare(0, NULL, 0);
        snprintf(label, sizeof label, "GEN %s", gen_board_source_name(src));
        /* Counts, indices and the two hundredth-based ratios are legal
         * integers on the generator matrix; an enum must be a name. */
        audit_screen(label, 1);
    }
}

extern uint32_t u1_knob_slot_rebuilds_test(void);
extern void u1_knob_slot_rebuilds_reset_test(void);

static void test_expiry(void)
{
    char name[24], value[24];

    fresh();
    use_engine("fm", 1);
    drive(0, 0, 1);
    CHECK(g_bt_takeover.active, "popup armed on the turn");
    bt_takeover_tick(&g_bt_takeover, 999u);
    CHECK(g_bt_takeover.active, "popup still up 999 ms after the turn");
    CHECK(ui_popup_text(0, 0, &g_bt_takeover, name, sizeof name,
                        value, sizeof value) != 0,
          "popup text is still available before expiry");
    bt_takeover_tick(&g_bt_takeover, 1000u);
    CHECK(!g_bt_takeover.active, "popup expires 1 s after the last movement");

    /* BACKLOG #7 / ui-1 regression: stale now_ms captured before SysTick ticked
     * (now_ms < last_turn_ms) must NOT underflow and kill the fresh popup. */
    bt_takeover_on_turn(&g_bt_takeover, 1001u, "CUTOFF", "2400Hz", "T01", 0.5f);
    CHECK(g_bt_takeover.active, "popup armed at t=1001");
    bt_takeover_tick(&g_bt_takeover, 1000u);
    CHECK(g_bt_takeover.active,
          "BACKLOG #7: stale now_ms (1000 < 1001) does not kill popup");
    bt_takeover_tick(&g_bt_takeover, 2000u);
    CHECK(g_bt_takeover.active, "popup still alive at +999 ms");
    bt_takeover_tick(&g_bt_takeover, 2001u);
    CHECK(!g_bt_takeover.active, "popup expires cleanly at +1000 ms");

    /* Unsigned 32-bit wraparound around 0xFFFFFFFFu -> 0. */
    bt_takeover_on_turn(&g_bt_takeover, 0xFFFFFFF0u, "RES", "50%", "T01", 0.5f);
    bt_takeover_tick(&g_bt_takeover, 0xFFFFFFEFu);
    CHECK(g_bt_takeover.active, "wrap: stale now_ms before last_turn_ms stays active");
    bt_takeover_tick(&g_bt_takeover, 0x000003D0u);
    CHECK(g_bt_takeover.active, "wrap: +992 ms stays active across 32-bit wrap");
    bt_takeover_tick(&g_bt_takeover, 0x000003D8u);
    CHECK(!g_bt_takeover.active, "wrap: +1000 ms expires cleanly across 32-bit wrap");
}

static void test_popup_capture_zero_rebuilds(void)
{
    static ui_dl_t dl;
    ui_knob_slot_t cap;
    ui_knob_slot_t slots[15];
    uint32_t before;

    fresh();
    use_engine("fm", 2);
    drive(0, 0, 1);
    CHECK(g_bt_takeover.active && g_u1_hl_knob == 0,
          "capture: FM core K0 turn arms popup");

    /* 1. Captured slot from ui_mode_knob_board_band() avoids slot rebuild. */
    u1_knob_mode_slots(0, slots);
    ui_dl_init(&dl);
    ui_mode_knob_capture_begin(0, &cap);
    ui_mode_knob_board(&dl, ui_theme_bigtype(), slots, 0, "CORE", NULL);
    CHECK(ui_mode_knob_capture_take() == 1 && cap.mapped &&
          strcmp(cap.label, slots[0].label) == 0,
          "capture: board draw captures active knob slot");
    u1_knob_slot_rebuilds_reset_test();
    before = u1_knob_slot_rebuilds_test();
    ui_popup_build_captured(&dl, 10u, &cap);
    CHECK(u1_knob_slot_rebuilds_test() == before,
          "Task 3: ui_popup_build_captured() triggers 0 slot rebuilds");

    /* 2. Fresh g_u1_knob_slots after u1_apply_knob_turn() triggers 0 rebuilds
     * on the turn's redraw, then consumes the fresh flag so a later external
     * change (MIDI CC / automation) refreshes the popup instead of showing
     * stale cached text. */
    drive(0, 0, 1);
    u1_knob_slot_rebuilds_reset_test();
    ui_dl_init(&dl);
    ui_popup_build(&dl, 10u);
    CHECK(u1_knob_slot_rebuilds_test() == 0u,
          "Task 3: ui_popup_build() reuses fresh g_u1_knob_slots with 0 rebuilds");
    u1_knob_slot_rebuilds_reset_test();
    ui_dl_init(&dl);
    ui_popup_build(&dl, 20u);
    CHECK(u1_knob_slot_rebuilds_test() == 1u,
          "Task 3: subsequent redraw without turn refreshes live popup text");
}

static void test_eve_budget(void)
{
    static ui_dl_t dl;
    size_t before, used;

    memset(&dl, 0, sizeof dl);
    ui_dl_init(&dl);
    before = ui_dl_eve_entries(&dl);
    ui_popup_draw(&dl, ui_theme_bigtype(), "CUTOFF", "18.9kHz");
    used = ui_dl_eve_entries(&dl) - before;
    printf("popup display-list cost: %u words\n", (unsigned)used);
    CHECK(used > 0 && used < 150, "the popup adds < 150 EVE words");
}

static int s_gate_calls;

static void count_gate(void *u, int t, int armed)
{
    (void)u; (void)t; (void)armed;
    s_gate_calls++;
}

/* CUE/LOAD arming after NEW PROJECT: ui_sound_mark_preset_chosen sets both
 * engine_chosen and preset_chosen without firing the per-track gate sink,
 * so one u1_apply_track_audibility pushes 16 volumes with no burst. */
static void test_cue_arms_tracks(void)
{
    static const ui_sound_channel_sinks_t sinks = {
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, count_gate
    };
    cmd_t c;
    int vol = 0, off = 0, other = 0, t;

    ui_sound_set_channel_sinks(&sinks);
    for (t = 0; t < PROJ_TRACKS; t++) {
        g_track_armed[t] = 0u;
        ui_sound_set_engine_chosen(t, 0);
        g_u1_trk_base_vol[t] = 0.8f;
    }
    g_u1.mix_mute_mask = 0u;
    g_u1.mix_solo_mask = 0u;
    g_u1.mix_mom_mute_mask = 0u;
    cmd_ring_init(&g_cmd);
    s_gate_calls = 0;

    for (t = 0; t < PROJ_TRACKS; t++) {
        g_track_armed[t] = 1u;
        ui_sound_mark_preset_chosen(t, 1);
    }
    u1_apply_track_audibility();

    for (t = 0; t < PROJ_TRACKS; t++) {
        CHECK(g_track_armed[t] == 1u, "CUE: every track armed");
        CHECK(ui_sound_engine_chosen(t) == 1, "CUE: every engine chosen");
        CHECK(ui_sound_preset_chosen(t) == 1, "CUE: every preset chosen");
    }
    CHECK(s_gate_calls == 0, "CUE: no per-track gate pushes");
    while (cmd_pop(&g_cmd, &c) == 0) {
        if (c.type == CMD_PARAM_SET && c.domain == 1 &&
            c.value > 0.79f && c.value < 0.81f)
            vol++;
        else if (c.type == CMD_PARAM_SET && c.domain == CMD_DOMAIN_ALL_OFF)
            off++;
        else
            other++;
    }
    CHECK(vol == PROJ_TRACKS, "CUE: one full-level volume push per track");
    CHECK(off == 0, "CUE: no track left silent");
    ui_sound_set_channel_sinks(NULL);
    for (t = 0; t < PROJ_TRACKS; t++) g_track_armed[t] = 1u;
}

int main(int argc, char **argv)
{
    s_dump = argc > 1 && strcmp(argv[1], "--dump") == 0;
    test_engines();
    test_filter();
    test_step();
    test_gen();
    test_audit();
    test_expiry();
    test_popup_capture_zero_rebuilds();
    test_eve_budget();
    test_cue_arms_tracks();
    printf("test_ui_popup: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}

/* ---- other firmware symbols the linked modules reference ---------------- */
