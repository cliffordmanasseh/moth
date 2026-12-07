/* Host tests for contextual knob maps across all screens:
 * STEP, SOUND, AUTOM, MIX, TRK FX, CLIPS, GEN, SETTINGS, MOD.
 * Verifies plain + Shift maps, "-" unmapped sentinel integrity, highlight-
 * follow (slot.field & c->hl/c->page), and real parameter mutation. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "ui_knobs.h"
#include "ui_mod.h"
#include "ui_sound.h"
#include "fx/fx_params.h"
#include "ui_settings.h"
#include "apps/composer/core/midi_io.h"
#include "apps/composer/control/mapping.h"
#include "apps/composer/control/step_lane.h"
#include "model/project.h"
#include "model/sample_lib.h"
#include "engine/engine_ui.h"
#include "seq/seq.h"

static int g_checks;
static int g_fails;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        g_fails++; \
        printf("FAIL: %s (line %d)\n", (msg), __LINE__); \
    } \
} while (0)

static void verify_slot_invariants(const char *tag, const ui_knob_slot_t slots[15],
                                   int expect_fixed)
{
    int any_mapped = 0;

    for (int k = 0; k < 15; k++) {
        const ui_knob_slot_t *s = &slots[k];
        if (!s->mapped) {
            CHECK(strcmp(s->label, "-") == 0 && strcmp(s->value, "-") == 0 &&
                  s->field == -1,
                  tag);
        } else {
            any_mapped = 1;
            CHECK(s->label[0] != '\0' && strcmp(s->label, "-") != 0 &&
                  strlen(s->label) <= 11 &&
                  s->norm >= 0.0f && s->norm <= 1.0f && !isnan(s->norm),
                  tag);
        }
    }
    if (expect_fixed) {
        /* K0/K5 stay the frame's (the sound map leaves them blank; the frame
         * fills VOL/TEMPO), so they must never carry an engine field. */
        CHECK((!slots[0].mapped || slots[0].field == -1) &&
              (!slots[5].mapped || slots[5].field == -1),
              tag);
    }
    (void)any_mapped;
}

/* --- Mock backends for GEN / MOD / KNOBS -------------------------------- */

static proj_project_t s_proj;
static composer_ui_state_t s_st;
static float s_master = 1.0f;
static uint8_t s_cue = 80u;

static void init_env(ui_knob_env_t *env)
{
    memset(env, 0, sizeof *env);
    env->st = &s_st;
    env->master_vol = &s_master;
    env->master_max = 1.5f;
    env->cue_level = &s_cue;
}

static void init_ctx(ui_ctx_t *c)
{
    memset(c, 0, sizeof *c);
    proj_init(&s_proj);
    composer_ui_state_init(&s_st);
    c->p = &s_proj;
    c->track = 0;
}

/* No tape loaded: the sample page's SAMPLE cell has nothing to step to. */
static int sample_rack_empty(void)
{
    for (int i = 0; i < SAMPLE_LIB_MAX; i++)
        if (sample_lib_slot_sample(i) >= 0) return 0;
    return 1;
}

/* The SOUND board at the frame level: the slot strip shows the cells of the
 * current bank, and turning a slot's knob edits the parameter the strip
 * names.  test_ui_sound covers the per-cell partition in depth. */
static void test_sound_board(ui_ctx_t *c)
{
    ui_knob_slot_t slots[15];

    for (int e = 0; e < engine_type_count(); e++) {
        const engine_vtable_t *vt = engine_type(e);
        int banks;

        if (!vt) continue;
        init_ctx(c);
        s_proj.track[0].engine = (uint8_t)e;
        s_proj.track[0].type = (uint8_t)e;
        s_proj.track[0].param_count = 0;
        ui_sound_set_preset_chosen(0, 1);
        ui_sound_enter(c);
        banks = ui_sound_page_count(c) - 1;    /* page 0 is the START page */
        for (int b = 0; b < banks; b++) {
            int sec = ui_sound_bank_section(c, b);
            /* The fixed page plans own K0 and K5: the CORE/ENV pages and the
             * sample engine's two knob boards (the rack page has no cells). */
            int full15 = sec >= 4;

            c->page = (int8_t)(b + 1);
            ui_sound_knob_map(c, slots);
            verify_slot_invariants("SOUND board", slots, !full15);
            {
                ui_knob_slot_t alt[15];

                /* Shift is a bigger step, never a remap: the same cells. */
                c->shift = 1;
                ui_sound_knob_map(c, alt);
                c->shift = 0;
                for (int q = 0; q < 15; q++)
                    CHECK(alt[q].mapped == slots[q].mapped &&
                          strcmp(alt[q].label, slots[q].label) == 0 &&
                          strcmp(alt[q].value, slots[q].value) == 0,
                          "Shift never re-maps a SOUND knob");
            }
            for (int k = 0; k < 15; k++) {
                int id = ui_sound_cell_param(c, b, k);
                float before = id >= 0 ? s_proj.track[0].param[id] : 0.0f;

                if (id < 0) {
                    /* Negative ids are the board's virtual cells: the ENV
                     * page's macros (-7..-18), SND_ENGINE (-3) and VOICES
                     * (-4); SND_BLANK (-5) and SND_EMPTY (-1) draw nothing. */
                    int virt = (id <= -6 && id >= -18) || id == -3 || id == -4;

                    CHECK(virt ? slots[k].mapped : !slots[k].mapped,
                          "an empty cell has a blank slot");
                    continue;
                }
                CHECK(slots[k].mapped && slots[k].label[0] != '\0',
                      "a board cell has a label and a value");
                if (id >= 0)
                    CHECK(ui_sound_value_text(c, id, (char[24]){0}, 24) == 0,
                          "the cell value is drawn");
                for (int j = 0; j < (int)vt->param_count; j++)
                    s_proj.track[0].param[vt->param_info[j].id] =
                        (vt->param_info[j].min + vt->param_info[j].max) * 0.5f;
                before = id >= 0 ? s_proj.track[0].param[id] : 0.0f;
                {
                    /* The sample page's SAMPLE cell steps through loaded
                     * rack slots only: with an empty rack it rests. */
                    int rides = id >= 0 &&
                                id == engine_ui_param_id(
                                          (int)s_proj.track[0].engine, "sample") &&
                                sample_rack_empty();

                    if (ui_sound_knob(c, k, 1, 0) == 1 && id >= 0 && !rides)
                        CHECK(s_proj.track[0].param[id] != before,
                              "the slot knob edits the cell parameter");
                }
                if (id >= 0) {
                    s_proj.track[0].param[id] = before;
                }
            }
        }
    }
}

static void test_settings(ui_ctx_t *c)
{
    ui_knob_slot_t slots[15];

    ui_settings_reset();
    midi_io_settings()->clock_src = MIDI_IO_SRC_INT;

    /* R1 MIDI: OUT and IN of the selected track. */
    c->track = 0;
    ui_midi_enter(c);
    ui_midi_knob_map(c, 0, slots);
    verify_slot_invariants("MIDI board", slots, 0);
    CHECK(slots[0].field == 0 && slots[1].field == 1 &&
          strcmp(slots[0].label, "T01 OUT") == 0,
          "MIDI maps OUT/IN on the first two dials");
    CHECK(ui_midi_knob(c, 0, 1, 0) == 1 && c->hl == 0 &&
          midi_io_settings()->out_ch[0] == 1,
          "MIDI K1 moves T01 OUT");
    CHECK(ui_midi_knob(c, 1, 2, 0) == 1 &&
          midi_io_settings()->in_ch[0] == 2,
          "MIDI K2 moves T01 IN");

    /* R2 SYNC: every row is a dial; TEMPO is read-only under an external
     * clock (shown with EXT, the turn is inert). */
    ui_sync_enter(c);
    ui_sync_knob_map(c, 0, slots);
    verify_slot_invariants("SYNC board", slots, 0);
    CHECK(slots[0].field == 0 && slots[4].field == 4,
          "SYNC maps the five rows");
    midi_io_settings()->clock_src = MIDI_IO_SRC_DIN;
    ui_sync_knob_map(c, 0, slots);
    CHECK(slots[4].mapped && ui_sync_knob(c, 4, 1, 0) == 0,
          "SYNC keeps the tempo value on the board, turn locked");
    midi_io_settings()->clock_src = MIDI_IO_SRC_INT;

    /* R3 RECORD SETUP, R4 DISPLAY, R5 SYSTEM: a dial per row. */
    ui_recsetup_enter(c);
    ui_recsetup_knob_map(c, 0, slots);
    verify_slot_invariants("REC SET board", slots, 0);
    CHECK(slots[0].field == 0 && slots[4].field == 4,
          "REC SET maps click, level, count-in and quantise");
    ui_display_enter(c);
    ui_display_knob_map(c, 0, slots);
    verify_slot_invariants("DISPLAY board", slots, 0);
    CHECK(slots[1].field == 1 && slots[2].field == 2 && !slots[3].mapped,
          "DISPLAY maps its three rows");
    ui_system_enter(c);
    ui_system_knob_map(c, 0, slots);
    verify_slot_invariants("SYSTEM board", slots, 0);
    CHECK(slots[0].field == 0 && slots[3].field == 3 &&
          slots[4].field == 4 && slots[4].mapped,
          "SYSTEM maps its five controls");
    CHECK(!slots[5].mapped && !slots[6].mapped,
          "the read-only information is text, not a dial");
    CHECK(ui_system_knob(c, 3, 1, 0) == 0 &&
          ui_system_knob(c, 4, 1, 0) == 0,
          "the action rows are actions, not dial values");
    ui_settings_reset();
}

static int km_mod_sink(void *user, int track, int kind, int index, int a,
                       int b, float value)
{
    (void)user;
    return mod_cmd_apply(track, kind, index, a, b, value) == MOD_OK ? 0 : -1;
}

static void test_mod(ui_ctx_t *c)
{
    ui_knob_slot_t slots[15];
    ui_knob_slot_t sh[15];

    mod_init(44100.0f, 1u);
    mod_view_set_sink(km_mod_sink, NULL);
    c->track = 0;
    c->theme = ui_theme_bigtype();
    ui_mod_enter(c);
    ui_mod_button(c, UI_BTN_PAGE_DOWN, true);   /* NEXT: KNOBS */

    /* Unpatched: Row 1 dim, Rows 2-3 are L1's editor. */
    ui_mod_knob_map(c, 0, slots);
    verify_slot_invariants("MOD L1 unpatched", slots, 0);
    CHECK(!slots[0].mapped && !slots[4].mapped,
          "MOD unpatched dims Row 1");
    CHECK(slots[5].mapped && slots[6].mapped && slots[7].mapped &&
          slots[8].mapped && slots[9].mapped && slots[10].mapped &&
          slots[11].mapped && !slots[12].mapped,
          "MOD L1 fills Row 2 + Row 3 cols 1-2");
    CHECK(slots[5].field == 5 && slots[11].field == 11,
          "MOD slots carry their cell index");

    ui_mod_pad(c, 0, 0, 100, true);      /* patch L1 -> dest 1 */
    ui_mod_knob_map(c, 0, slots);
    verify_slot_invariants("MOD L1 patched", slots, 0);
    CHECK(slots[0].mapped && slots[1].mapped && slots[2].mapped &&
          slots[3].mapped && !slots[4].mapped,
          "MOD patched fills Row 1 cols 1-4");
    CHECK(ui_mod_knob(c, 0, 1, 0) == 1 && c->hl == 0 &&
          slots[0].norm >= 0.0f && slots[0].norm <= 1.0f,
          "MOD K1 edits DEPTH and sets hl");
    CHECK(ui_mod_knob(c, 5, 1, 0) == 1 && c->hl == 5,
          "MOD K6 edits the LFO shape and sets hl");
    CHECK(ui_mod_knob(c, 12, 1, 0) == 0,
          "MOD K13 is the dimmed L1 slot");

    /* Shift is a bigger step, not a second layer. */
    ui_mod_knob_map(c, 1, sh);
    verify_slot_invariants("MOD shift", sh, 0);
    for (int k = 0; k < 15; k++)
        CHECK(sh[k].mapped == slots[k].mapped,
              "MOD shift keeps the same board");

    /* E1, STEP and RAND swap the editor rows. */
    ui_mod_pad(c, 0, 4, 100, true);
    ui_mod_knob_map(c, 0, slots);
    verify_slot_invariants("MOD E1", slots, 0);
    CHECK(strcmp(slots[5].label, "ATTACK") == 0 &&
          strcmp(slots[9].label, "TRIG MODE") == 0 &&
          strcmp(slots[10].label, "ENV CURVE") == 0 &&
          strcmp(slots[11].label, "ENV LOOP") == 0,
          "MOD E1 exposes the envelope editor");
    CHECK(ui_mod_knob(c, 9, 1, 0) == 1 && c->hl == 9,
          "MOD E1 K10 edits TRIG MODE");

    ui_mod_pad(c, 0, 6, 100, true);
    ui_mod_knob_map(c, 0, slots);
    verify_slot_invariants("MOD STEP", slots, 0);
    CHECK(strcmp(slots[5].label, "SMOOTH") == 0 &&
          strcmp(slots[6].label, "DIRECTION") == 0 &&
          strcmp(slots[7].label, "DIVIDER") == 0 && !slots[8].mapped,
          "MOD STEP fills three cells");
    CHECK(ui_mod_knob(c, 7, 1, 0) == 1, "MOD STEP K8 edits DIVIDER");

    ui_mod_pad(c, 0, 7, 100, true);
    ui_mod_knob_map(c, 0, slots);
    verify_slot_invariants("MOD RAND", slots, 0);
    CHECK(strcmp(slots[5].label, "SLEW") == 0 &&
          strcmp(slots[6].label, "TRIG SRC") == 0 &&
          strcmp(slots[7].label, "SEED MODE") == 0,
          "MOD RAND fills three cells");
    CHECK(ui_mod_knob(c, 7, 1, 0) == 1, "MOD RAND K8 edits SEED MODE");
}

/* The SOUND board map has one layer (Shift is a bigger step, not a remap). */
static int sound_board_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    (void)shift;
    ui_sound_knob_map(c, out);
    return 0;
}

static void test_mix_select_board(ui_ctx_t *c)
{
    ui_knob_slot_t slots[15];
    int tr;

    /* A row-2 tap selects the track, and the MIX knob board reads that
     * track's SEND A / SEND B / PAN.  This is the pad->selected->board path
     * without the app globals. */
    init_ctx(c);
    s_proj.track[3].send_a = 0.11f;
    s_proj.track[3].send_b = 0.22f;
    s_proj.track[9].send_a = 0.77f;
    s_proj.track[9].send_b = 0.88f;

    tr = composer_mix_select_pad_track(2, 3);
    CHECK(tr == 3, "MIX row 2 tap targets track 3");
    c->track = tr;
    ui_mix_knob_map(c, 0, slots);
    CHECK(strcmp(slots[2].value, "11%") == 0 &&
          strcmp(slots[3].value, "22%") == 0,
          "MIX knob board follows the row-2 selection (track 3)");

    tr = composer_mix_select_pad_track(2, 9);
    CHECK(tr == 9, "MIX row 2 tap targets track 9");
    c->track = tr;
    ui_mix_knob_map(c, 0, slots);
    CHECK(strcmp(slots[2].value, "77%") == 0 &&
          strcmp(slots[3].value, "88%") == 0,
          "MIX knob board follows the row-2 selection (track 9)");

    init_ctx(c);   /* the later ZOOM checks assume track 0 */
}

static void test_knobs_modes(ui_ctx_t *c, const ui_knob_env_t *env)
{
    ui_knob_slot_t slots[15];
    static int (*const maps[])(ui_ctx_t *, int, ui_knob_slot_t[15]) = {
        ui_step_knob_map,
        sound_board_map,
        ui_autom_knob_map,
        ui_mix_knob_map
    };
    static const char *const names[] = {
        "STEP", "SOUND", "AUTOM", "MIX"
    };

    ui_knobs_attach(env);
    for (int m = 0; m < 4; m++) {
        for (int sh = 0; sh <= 1; sh++) {
            maps[m](c, sh, slots);
            /* STEP, SOUND (core pages) and MIX own K0/K5 (full 15-knob
             * boards). */
            verify_slot_invariants(names[m], slots,
                                   strcmp(names[m], "STEP") != 0 &&
                                   strcmp(names[m], "SOUND") != 0 &&
                                   strcmp(names[m], "MIX") != 0);
        }
    }

    /* The STEP board is the spec's fifteen cells: K3 is GLIDE (never a
     * pattern length), K1 is VELOCITY (never ZOOM). */
    step_lane_init();
    step_lane_enter(0, proj_pattern(&s_proj, 0, s_proj.track[0].active));
    CHECK(ui_step_knob(c, 3, 1, 0) == 1 && step_lane_value(0, 0, 0, 3) == 1,
          "D12: STEP K3 is GLIDE, not PAT LEN");
    CHECK(ui_step_knob(c, 1, 1, 0) == 1 && step_lane_value(0, 0, 0, 1) == 101,
          "D12: STEP K1 is VELOCITY, not ZOOM");
    CHECK(ui_step_knob(c, 4, 1, 0) == 1 &&
          step_lane_zoom(0) == 10,
          "D12: STEP K4 is ZOOM and edits the lane grid");
    CHECK(proj_pattern(&s_proj, 0, s_proj.track[0].active)->length != 0u,
          "D12: the lane board keeps a valid pattern length");
}

/* AUTOM never offers an engine's internal plumbing (env_slot), and every
 * other engine parameter is a destination. */
static void test_autom_dests(void)
{
    for (int e = 0; e < engine_type_count(); e++) {
        const engine_vtable_t *vt = engine_type(e);
        int n = composer_autom_dest_count(e), eng = 0, internal = 0;

        for (int j = 0; j < (int)vt->param_count; j++)
            internal += engine_param_is_internal(&vt->param_info[j]);
        for (int i = 0; i < n; i++) {
            int kd = 0;
            uint16_t ad = 0;

            CHECK(composer_autom_dest_at(e, i, &kd, &ad, NULL) == 0,
                  "every AUTOM index resolves");
            if (kd != PROJ_DEST_ENGINE) continue;
            eng++;
            CHECK(!engine_param_is_internal(engine_param_info(e, ad)),
                  "AUTOM never offers an internal engine parameter");
        }
        CHECK(eng == (int)vt->param_count - internal,
              "AUTOM offers every non-internal engine parameter");
    }
}

int main(void)
{
    ui_ctx_t c;
    ui_knob_env_t env;

    init_ctx(&c);
    init_env(&env);

    test_settings(&c);
    test_sound_board(&c);
    test_mix_select_board(&c);
    test_mod(&c);
    test_knobs_modes(&c, &env);
    test_autom_dests();

    printf("test_knob_maps: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
