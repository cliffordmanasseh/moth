/* Host tests for SOUND mode: the engine-generated parameter
 * pages, A/B + encoder editing, the printed-knob mapping, the 16 preset pads
 * per track, the audition keyboard, LED maps and the screen.
 *
 * Every edit is checked twice: the project's copy of the sound and the sink
 * call the frame turns into CMD_PARAM_SET. */

#include "rt/tempo.h"
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "ui_sound.h"
#include "ui_mode.h"
#include "engine/engines/wavetable.h"
#include "engine/env_ext.h"
#include "wt_random.h"
#include "engine/engines/fm.h"
#include "ui_knobs.h"
#include "ui_shift.h"
#include "ui_textentry.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"
#include "model/project.h"
#include "model/play.h"
#include "model/sample_lib.h"
#include "model/rack.h"
#include "model/param.h"
#include "engine/engines/wavetable.h"
#include "engine/engines/sample.h"
#include "engine/engines/drums2.h"
#include "engine/engines/drums2_models.h"
#include "ui_sound_internal.h"
#include "engine/engine_ui.h"
#include "ui_textentry.h"

#ifndef UI_SOUND_HAS_LABEL_TEXT
#define UI_SOUND_HAS_LABEL_TEXT 0
#endif

#ifndef UI_SOUND_HAS_VALUE_TEXT
#define UI_SOUND_HAS_VALUE_TEXT 0
#endif

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

/* ------------------------------------------------------------- sinks --- */

typedef struct {
    int params;
    int last_track, last_id;
    float last_value;
    int engines;
    int last_engine;
    int notes;
    int last_note_track;
    int last_note;
    int last_note_on;
    int last_vel;
} sink_log_t;

static sink_log_t s_log;

static void on_param(void *user, int track, int id, float value)
{
    sink_log_t *l = user;

    l->params++;
    l->last_track = track;
    l->last_id = id;
    l->last_value = value;
}

static void on_engine(void *user, int track, int type)
{
    sink_log_t *l = user;

    (void)track;
    l->engines++;
    l->last_engine = type;
}

static void on_note(void *user, int track, int note, int vel, int on)
{
    sink_log_t *l = user;

    l->notes++;
    l->last_note_track = track;
    l->last_note = note;
    l->last_note_on = on;
    l->last_vel = vel;
}

static void ctx_init(ui_ctx_t *c, proj_project_t *p, play_t *pl)
{
    memset(c, 0, sizeof *c);
    c->p = p;
    c->play = pl;
    c->theme = ui_theme_bigtype();
}

static void fresh(ui_ctx_t *c, proj_project_t *p, play_t *pl)
{
    proj_init(p);
    play_init(pl, p);
    memset(&s_log, 0, sizeof s_log);
    ui_textentry_close();
    ui_sound_reset();
    ui_sound_set_sinks(on_param, on_engine, on_note, &s_log);
    ui_sound_set_preset_chosen(0, 1);
    ctx_init(c, p, pl);
    c->hl = 0;
    ui_sound_enter(c);
}

static int s_voice_mode = -99;
static void on_voice(void *user, int track, int mode)
{
    (void)user;
    (void)track;
    s_voice_mode = mode;
}

/* ------------------------------------------------------------- drawing --- */

static void write_ppm(const char *dir, const char *name,
                      const uint8_t fb[UI_FB_H][UI_FB_W][3])
{
    char path[512];
    FILE *f;

    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    f = fopen(path, "wb");
    if (!f) {
        printf("FAIL: cannot write %s\n", path);
        fails++;
        return;
    }
    fprintf(f, "P6\n320 240\n255\n");
    (void)fwrite(fb[0], 1, (size_t)320 * 240 * 3, f);
    fclose(f);
    printf("  shot %s\n", path);
}

static void shot(ui_ctx_t *c, const char *dir, const char *name,
                 const char *context)
{
    ui_dl_t dl;
    uint8_t fb[UI_FB_H][UI_FB_W][3];
    /* The device runs the Big Type theme (black paper, white ink); render
     * the shots with it so they match the panel. */
    const ui_theme_t *t = ui_theme_bigtype();
    const char *err = NULL;

    ui_dl_init(&dl);
    ui_frame_begin(&dl, t);
    (void)context;
    c->dl = &dl;
    c->theme = t;
    ui_sound_draw(c);
    c->dl = NULL;

    CHECK(ui_backend_soft_validate_guard(&dl, &err), err ? err : "guard");
    err = NULL;
    CHECK(ui_dl_validate_roles(&dl, t, &err), err ? err : "roles");
    err = NULL;
    CHECK(ui_dl_validate_glyphs(&dl, &err), err ? err : "glyphs");
    /* The hardware EVE display list holds 2048 entries; the frame's page
     * budget is 1900.  Check it on the same display list the page sends. */
    CHECK(ui_dl_eve_entries(&dl) <= 1900, "the display list fits EVE RAM_DL");
    if (fails) return;
    ui_backend_soft_render(&dl, fb);
    if (dir) write_ppm(dir, name, fb);
}

/* ---------------------------------------------------------------- tests --- */

static void draw_sound(ui_ctx_t *c, ui_dl_t *dl)
{
    ui_dl_init(dl);
    c->dl = dl;
    c->theme = ui_theme_bigtype();
    ui_sound_draw(c);
    c->dl = NULL;
}
/* ------------------------------------------------------ the knob board --- */

/* The board geometry (ui_mode_knob_board): cell k sits at
 * x = 6 + (k % 5) * 62, y = 50 + (k / 5) * 55, 59 x 52 px.  The label is a
 * centred text box at (x + 3, y + 3), the value one at (x + 3, y + 39). */
static const int s_cell_x[5] = { 6, 68, 130, 192, 254 };
static const int s_cell_y[3] = { 50, 105, 160 };
#define SND_CELL_LABEL_DY 3
#define SND_CELL_VALUE_DY 39
#define SND_ENGINE_ID (-3)
#define SND_VOICES_ID (-4)

static int bank_of_param(ui_ctx_t *c, int id)
{
    int enc = ui_sound_cell_of_param(c, id);

    return enc < 0 ? -1 : enc / 16;
}

static int knob_of_param(ui_ctx_t *c, int id)
{
    int enc = ui_sound_cell_of_param(c, id);

    return enc < 0 ? -1 : enc % 16;
}

/* A bank that owns all fifteen knobs: the FM/WT/ADD CORE and ENV pages and
 * the sample engine's two knob boards. */
static int full15_bank(ui_ctx_t *c, int bank)
{
    int sec = ui_sound_bank_section(c, bank);

    return sec == 4 || sec == 5 || sec == 6 || sec == 8 || sec == 9;
}

/* An engine whose SOUND window is a fixed page plan rather than the generic
 * SOURCE/FILTER/AMP/FX bank flow. */
static int fixed_pages(ui_ctx_t *c)
{
    return ui_sound_bank_section(c, 0) >= 4;
}

/* The sample page's SAMPLE cell steps through loaded tapes only, so with an
 * empty rack it must not move at all. */
static int sample_cell_rests(ui_ctx_t *c, int id)
{
    if (id != engine_ui_param_id((int)c->p->track[c->track].engine, "sample"))
        return 0;
    return rack_count() == 0;
}

/* Put the highlight on the cell that holds a parameter. */
static void select_param(ui_ctx_t *c, int id)
{
    int enc = ui_sound_cell_of_param(c, id);

    if (enc < 0) return;
    c->page = (int8_t)(enc / 16 + 1);      /* page 0 is the START page */
    c->hl = (int8_t)(enc % 16);
}

/* The knob cell draws its label and value as centred text boxes. */
static int dl_box_text(const ui_dl_t *dl, const char *s, int bx, int by)
{
    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type != GFX_CMD_TEXT) continue;
        if (dl->commands[i].data.text.box_x != bx) continue;
        if (dl->commands[i].data.text.box_y != by) continue;
        if (strcmp(dl->commands[i].data.text.text, s) == 0) return 1;
    }
    return 0;
}

static int dl_has_contains(const ui_dl_t *dl, const char *s)
{
    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type == GFX_CMD_TEXT &&
            strstr(dl->commands[i].data.text.text, s))
            return 1;
    }
    return 0;
}

/* The knob cockpits print the active cell as "LABEL  VALUE" at y = 35. */
static int dl_has_active_line(const ui_dl_t *dl, const char *label,
                              const char *value)
{
    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type != GFX_CMD_TEXT) continue;
        if (dl->commands[i].data.text.y != 35) continue;
        if (strstr(dl->commands[i].data.text.text, label) &&
            strstr(dl->commands[i].data.text.text, value))
            return 1;
    }
    return 0;
}

static int dl_has_prefix(const ui_dl_t *dl, const char *s)
{
    size_t n = strlen(s);

    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type == GFX_CMD_TEXT &&
            strncmp(dl->commands[i].data.text.text, s, n) == 0)
            return 1;
    }
    return 0;
}

static int dl_has_any_text(const ui_dl_t *dl, const char *s)
{
    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type == GFX_CMD_TEXT &&
            strcmp(dl->commands[i].data.text.text, s) == 0)
            return 1;
    }
    return 0;
}

/* Every parameter of every engine is on exactly one cell of exactly one bank,
 * ENGINE and VOICES open bank 0, and the banks follow the signal flow order
 * SOURCE -> FILTER -> AMP -> FX (a section may take more than one bank). */
static void test_board_partition(proj_project_t *p, play_t *pl)
{

    for (int e = 0; e < engine_type_count(); e++) {
        const engine_vtable_t *vt = engine_type(e);
        ui_ctx_t c;
        proj_track_t *tr;
        int params, banks, seen[ENGINE_MAX_PARAMS], last_sec = -1;

        if (!vt) continue;
        fresh(&c, p, pl);
        tr = &p->track[0];
        tr->engine = (uint8_t)e;
        tr->type = (uint8_t)e;
        tr->param_count = 0;
        ui_sound_enter(&c);
        params = (int)vt->param_count;
        banks = ui_sound_page_count(&c) - 1;   /* page 0 is the START page */
        memset(seen, 0, sizeof seen);
        CHECK(banks >= 1, "every engine has at least one bank");
        if (ui_sound_bank_section(&c, 0) == 11)
            CHECK(ui_sound_page_count(&c) == 4 && banks == 3,
                  "the PRESETS/CORE/ENV engines have four pages");
        if (ui_sound_bank_section(&c, 0) == 7)
            CHECK(ui_sound_page_count(&c) == 5 && banks == 4,
                  "the sample engine has five pages: START RACK PLAY LOOP SHAPE");

        /* FM and the wavetable open with a full 15-knob core page (bank 0
         * is not the SOURCE bank on those two engines). */
        if (!fixed_pages(&c)) {
            CHECK(ui_sound_cell_param(&c, 0, 1) == -5,
                  "bank 1 cell K1 is the reserved blank");
            CHECK(ui_sound_cell_param(&c, 0, 2) == SND_VOICES_ID,
                  "bank 1 cell K2 is VOICES");
            CHECK(ui_sound_cell_param(&c, 0, 0) == -1 &&
                  ui_sound_cell_param(&c, 0, 5) == -1,
                  "K0 and K5 belong to the frame");
        }

        for (int b = 0; b < banks; b++) {
            int sec = ui_sound_bank_section(&c, b);
            int mapped = 0;

            /* Sections: SOURCE..FX, then the fixed page plans (CORE, ENV,
             * DYNAMICS, the sample engine's RACK/PLAY/LOOP/SHAPE, PRESETS). */
            CHECK(sec >= 0 && sec <= 11, "a bank has a section");
            if (sec <= 3 && last_sec <= 3 && last_sec >= 0)
                CHECK(sec >= last_sec,
                      "banks follow SOURCE -> FILTER -> AMP -> FX");
            if (sec <= 3) last_sec = sec;
            for (int k = 0; k < 15; k++) {
                int id = ui_sound_cell_param(&c, b, k);

                /* Empty and reserved-blank cells hold nothing; the virtual
                 * cells (ENGINE, VOICES, X/Y, the ENV page's macros) are
                 * cells too. */
                if (id == -1 || id == -5) continue;
                mapped++;
                if (id == SND_ENGINE_ID || id == SND_VOICES_ID) {
                    /* The SOURCE bank is bank 1, except on FM/WT where the
                     * 15-knob core page comes first.  The sample engine's
                     * PLAY & CHOP board spends K14 on VOICES (there is no
                     * engine parameter for the track's mono/poly). */
                    CHECK(b == 0 || ui_sound_bank_section(&c, b) == 0 ||
                              (id == SND_VOICES_ID &&
                               ui_sound_bank_section(&c, b) == 8),
                          "ENGINE/VOICES only on bank 1");
                    continue;
                }
                if (id < 0) continue;
                CHECK(id < params, "a cell names a parameter of the engine");
                if (id >= 0 && id < ENGINE_MAX_PARAMS) seen[id]++;
            }
            /* The sample engine's RACK page and synth PRESETS page are knob-free. */
            CHECK(mapped > 0 || sec == 7 || sec == 11, "no bank is empty");
        }
        {
            int core_env = fixed_pages(&c);

            for (int id = 0; id < params && id < ENGINE_MAX_PARAMS; id++) {
                const engine_param_info_t *pi = engine_param_info(e, id);

                /* Unit "internal" (the envelope pages' env_slot) is engine
                 * plumbing, not a cell. */
                if (pi && pi->unit && strcmp(pi->unit, "internal") == 0)
                    continue;
                /* The fixed-page engines keep a few engine parameters that no
                 * page shows (the wavetable filter section, the ADSRs the
                 * ENV page reuses through its virtual cells, the sample
                 * filter and LFOs); the generic engines still show every
                 * parameter exactly once. */
                if (core_env)
                    CHECK(seen[id] <= 1,
                          "no parameter sits on two cells");
                else
                    CHECK(seen[id] == 1,
                          "every parameter is on exactly one cell");
            }
        }
    }
}

/* The pinned roles: cutoff K10, resonance K11 in the FILTER bank; amp attack
 * K12, amp release K13 in the AMP bank, wherever the engine has them. */
static void test_board_pins(proj_project_t *p, play_t *pl)
{

    for (int e = 0; e < engine_type_count(); e++) {
        const engine_vtable_t *vt = engine_type(e);
        ui_ctx_t c;
        proj_track_t *tr;
        int cut, res, att, rel;

        if (!vt) continue;
        fresh(&c, p, pl);
        tr = &p->track[0];
        tr->engine = (uint8_t)e;
        tr->type = (uint8_t)e;
        tr->param_count = 0;
        ui_sound_enter(&c);
        if (fixed_pages(&c)) continue;      /* fixed page plans only */
        cut = ui_knob_find_filter_param(e);
        res = ui_knob_find_reso_param(e);
        att = ui_knob_find_attack_param(e);
        rel = ui_knob_find_release_param(e);
        if (cut >= 0) {
            CHECK(knob_of_param(&c, cut) == 10,
                  "CUTOFF is K10 wherever the engine has it");
            CHECK(ui_sound_bank_section(&c, bank_of_param(&c, cut)) == 1,
                  "CUTOFF lives in the FILTER bank");
        }
        if (res >= 0)
            CHECK(knob_of_param(&c, res) == 11, "RESONANCE is K11");
        if (att >= 0) {
            CHECK(knob_of_param(&c, att) == 12, "AMP ATTACK is K12");
            CHECK(ui_sound_bank_section(&c, bank_of_param(&c, att)) == 2,
                  "AMP ATTACK lives in the AMP bank");
        }
        if (rel >= 0)
            CHECK(knob_of_param(&c, rel) == 13, "AMP RELEASE is K13");
    }
    /* The wavetable and the FM engine have no generic bank at all. */
    {
        int wt = engine_type_find("wavetable");
        ui_ctx_t c;

        fresh(&c, p, pl);
        c.p->track[0].engine = (uint8_t)wt;
        c.p->track[0].type = (uint8_t)wt;
        c.p->track[0].param_count = 0;
        ui_sound_enter(&c);
        CHECK(ui_sound_page_count(&c) == 4 &&
              ui_sound_bank_section(&c, 0) == 11 &&
              full15_bank(&c, 1) && full15_bank(&c, 2),
              "the wavetable banks are PRESETS, CORE and ENV");
        CHECK(ui_sound_page_count(&c) == 4,
              "the wavetable has START, PRESETS, CORE and ENV only");
    }
}

/* The screen: header left token SOUND, T01 in the context, the highlighted
 * value in the hero band, every cell drawn at its knob position. */
static void test_board_draw(proj_project_t *p, play_t *pl)
{

    for (int e = 0; e < engine_type_count(); e++) {
        const engine_vtable_t *vt = engine_type(e);
        ui_ctx_t c;
        proj_track_t *tr;
        int banks;

        if (!vt) continue;
        fresh(&c, p, pl);
        tr = &p->track[0];
        tr->engine = (uint8_t)e;
        tr->type = (uint8_t)e;
        tr->param_count = 0;
        ui_sound_enter(&c);
        banks = ui_sound_page_count(&c) - 1;   /* page 0 is the START page */
        for (int b = 0; b < banks; b++) {
            ui_dl_t dl;

            c.page = (int8_t)(b + 1);
            c.hl = (int8_t)ui_sound_first_cell(&c, b);
            draw_sound(&c, &dl);
            CHECK(dl_has_any_text(&dl, "SOUND"),
                  "the header keeps the screen name SOUND");
            CHECK(dl_has_contains(&dl, ui_sound_bank_name(&c, b)),
                  "the bank name is on screen");
            for (int k = 0; k < 15; k++) {
                int id = ui_sound_cell_param(&c, b, k);
                char lab[24];
                char val[24];

                if (id < 0) continue;
                if (id == SND_VOICES_ID) {
                    CHECK(dl_box_text(&dl, "VOICES", s_cell_x[k % 5] + 3,
                                      s_cell_y[k / 5] + SND_CELL_LABEL_DY),
                          "the VOICES cell is labelled");
                    continue;
                }
                if (ui_sound_label_text(&c, id, lab, sizeof lab) != 0) continue;
                if (ui_sound_value_text(&c, id, val, sizeof val) != 0) continue;
                /* L2: a label that fits the 53 px box is drawn whole; a
                 * wider one is fitted (test_board_polish checks the fits). */
                if (gfx_text_w(UI_FONT_BT_8, lab) <= 53)
                    CHECK(dl_box_text(&dl, lab, s_cell_x[k % 5] + 3,
                                      s_cell_y[k / 5] + SND_CELL_LABEL_DY),
                          "the cell label is drawn whole");
                if (gfx_text_w(UI_FONT_BT_9, val) <= 53)
                    CHECK(dl_box_text(&dl, val, s_cell_x[k % 5] + 3,
                                      s_cell_y[k / 5] + SND_CELL_VALUE_DY),
                          "the cell value sits under its label");
            }
        }
    }
}

/* One dial norm rule: every cell's arc,
 * takeover bar and pickup percentage is the value's position in its own
 * declared range, (v - min) / (max - min).  This walks every engine cell at
 * several values, including the bipolar and discrete families and the
 * exponential ranges that used to be drawn linearly while the knob edited
 * them logarithmically. */
static int near_norm_tol(float a, float b, float tol)
{
    float d = a - b;

    return d < tol && d > -tol;
}

static int near_norm(float a, float b)
{
    return near_norm_tol(a, b, 0.002f);
}

static float expect_norm(float v, float lo, float hi)
{
    if (!(hi > lo)) return 0.0f;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return (v - lo) / (hi - lo);
}

static void norm_of_cell(ui_ctx_t *c, int bank, int knob, float *out)
{
    ui_knob_slot_t slots[15];

    c->page = (int8_t)(bank + 1);
    ui_sound_knob_map(c, slots);
    *out = slots[knob].norm;
}

static void test_board_norm_rule(proj_project_t *p, play_t *pl)
{
    int checked = 0;

    for (int e = 0; e < engine_type_count(); e++) {
        const engine_vtable_t *vt = engine_type(e);
        ui_ctx_t c;
        proj_track_t *tr;
        int banks;

        if (!vt) continue;
        fresh(&c, p, pl);
        tr = &p->track[0];
        tr->engine = (uint8_t)e;
        tr->type = (uint8_t)e;
        tr->param_count = 0;
        ui_sound_enter(&c);
        banks = ui_sound_page_count(&c) - 1;
        for (int b = 0; b < banks; b++) {
            c.page = (int8_t)(b + 1);
            for (int k = 0; k < 15; k++) {
                int id = ui_sound_cell_param(&c, b, k);
                const engine_param_info_t *pi;
                float got;

                if (id < 0) continue;
                pi = engine_param_info((int)tr->engine, id);
                if (!pi) continue;
                if (id == engine_ui_param_id((int)tr->engine, "sample"))
                    continue;              /* the loaded list: sample test */
                if (pi->kind == ENGINE_PARAM_DISCRETE ||
                    ui_sound_knob_discrete(&c, k)) {
                    float span = pi->max - pi->min;
                    float vals[5];

                    vals[0] = pi->min;
                    vals[1] = pi->min + 1.0f;
                    vals[2] = pi->min + (int)(span * 0.5f + 0.5f);
                    vals[3] = pi->max - 1.0f;
                    vals[4] = pi->max;
                    for (int i = 0; i < 5; i++) {
                        if (vals[i] < pi->min || vals[i] > pi->max) continue;
                        tr->param[id] = vals[i];
                        norm_of_cell(&c, b, k, &got);
                        CHECK(near_norm(got, (vals[i] - pi->min) / span),
                              "a discrete cell steps the arc by index/count");
                        checked++;
                    }
                } else {
                    float span = pi->max - pi->min;
                    float vals[6] = {
                        pi->min, pi->min + span * 0.25f, pi->min + span * 0.5f,
                        pi->min + span * 0.75f, pi->max, pi->def
                    };

                    for (int i = 0; i < 6; i++) {
                        tr->param[id] = vals[i];
                        norm_of_cell(&c, b, k, &got);
                        CHECK(near_norm(got,
                                        expect_norm(vals[i], pi->min, pi->max)),
                              "a continuous cell's arc is its position in the "
                              "declared range");
                        checked++;
                    }
                    /* The dial's 0-100 is the same position: one detent is
                     * 1/256 of the declared range, so ten detents are ten
                     * steps of the arc.  On the old *step* curve the
                     * exponential ranges moved a different fraction (and the
                     * arc could not follow the knob). */
                    if (!ui_sound_knob_discrete(&c, k)) {
                        float n0, n1;

                        tr->param[id] = pi->min + span * 0.5f;
                        norm_of_cell(&c, b, k, &n0);
                        (void)ui_sound_knob(&c, k, 1, 0);
                        norm_of_cell(&c, b, k, &n1);
                        CHECK(near_norm_tol(n1 - n0, 1.0f / 256.0f, 0.0008f),
                              "one detent is 1/256 of the dial's 0-100");
                        (void)ui_sound_knob(&c, k, 9, 0);
                        norm_of_cell(&c, b, k, &n1);
                        CHECK(near_norm_tol(n1 - n0, 10.0f / 256.0f,
                                            0.001f),
                              "ten detents are ten steps of the dial's 0-100");
                        checked += 2;
                        /* Down to the minimum and back up lands exactly on
                         * the default: the grid is anchored there. */
                        if (pi->def > pi->min) {
                            int n;

                            tr->param[id] = pi->def;
                            for (n = 0; n < 20; n++)
                                (void)ui_sound_knob(&c, k, -32, 0);
                            for (n = 0; n < 600 &&
                                        tr->param[id] < pi->def; n++)
                                (void)ui_sound_knob(&c, k, 1, 0);
                            if (fabsf(tr->param[id] - pi->def) > 1.0e-4f * span)
                                printf("  %s %s: back at %g, default %g\n",
                                       vt->name, pi->name,
                                       (double)tr->param[id], (double)pi->def);
                            CHECK(fabsf(tr->param[id] - pi->def) <=
                                      1.0e-4f * span,
                                  "SOUND: back up from the minimum lands on "
                                  "the default");
                            checked++;
                        }
                    }
                    if (pi->min < 0.0f && pi->max > 0.0f) {
                        /* Bipolar: the bottom of the arc is min, the middle
                         * is zero (+/- one part in 200), the top is max. */
                        norm_of_cell(&c, b, k, &got);
                        tr->param[id] = pi->min;
                        norm_of_cell(&c, b, k, &got);
                        CHECK(near_norm(got, 0.0f),
                              "bipolar: min is the arc bottom");
                        tr->param[id] = 0.0f;
                        norm_of_cell(&c, b, k, &got);
                        CHECK(near_norm(got, expect_norm(0.0f, pi->min,
                                                         pi->max)),
                              "bipolar: zero sits at its own position in the "
                              "range (the middle when symmetric)");
                        tr->param[id] = pi->max;
                        norm_of_cell(&c, b, k, &got);
                        CHECK(near_norm(got, 1.0f),
                              "bipolar: max is the arc top");
                        checked += 3;
                    }
                }
            }
        }
        CHECK(checked > 0, "the board norm rule ran on every engine");
    }
}

/* The virtual ENV cells: the AMP target reads the engine's own ADSR (its
 * declared range), every other target reads the extension's user-unit range.
 * Drive each cell to its ends and middle through the knob, so the test also
 * proves the dial's 0-100 (1/256 of the range a detent) matches the arc. */
static void env_drive(ui_ctx_t *c, int knob, int steps)
{
    while (steps > 0) {
        int d = steps > 32 ? 32 : steps;

        (void)ui_sound_knob(c, knob, d, 0);
        steps -= d;
    }
    while (steps < 0) {
        int d = steps < -32 ? -32 : steps;

        (void)ui_sound_knob(c, knob, d, 0);
        steps -= d;
    }
}

static void test_env_norm_rule(proj_project_t *p, play_t *pl)
{
    for (int e = 0; e < engine_type_count(); e++) {
        const engine_vtable_t *vt = engine_type(e);
        ui_ctx_t c;
        int page, ext_tgt, tgt_count;
        float got;

        if (!vt) continue;
        fresh(&c, p, pl);
        p->track[0].engine = (uint8_t)e;
        p->track[0].type = (uint8_t)e;
        p->track[0].param_count = 0;
        ui_sound_enter(&c);
        page = -1;
        for (int b = 0; b < ui_sound_page_count(&c) - 1; b++) {
            c.page = (int8_t)(b + 1);
            if (ui_sound_env_page(&c)) page = b + 1;
        }
        if (page < 0) continue;
        c.page = (int8_t)page;
        ext_tgt = (e == engine_type_find("sample")) ? 1
                : (e == engine_type_find("wavetable")) ? 3 : 8;
        tgt_count = ui_sound_env_target_count(&c);
        if (ext_tgt >= tgt_count) ext_tgt = tgt_count - 1;

        for (int pass = 0; pass < 2; pass++) {
            /* Target 0: the AMP envelope; the second pass picks a target
             * whose stages live in the extension. */
            while (ui_sound_env_target(&c) != (pass ? ext_tgt : 0)) {
                (void)ui_sound_knob(&c, 4, 1, 0);
                if (ui_sound_env_target(&c) == 0 && pass) break;
            }
            if (pass && ui_sound_env_target(&c) != ext_tgt) continue;
            for (int k = 0; k <= 9; k++) {
                int id = ui_sound_cell_param(&c, page - 1, k);

                if (id == SND_ENV_INV || id == SND_ENV_TGT) continue;
                env_drive(&c, k, -600);
                norm_of_cell(&c, page - 1, k, &got);
                CHECK(near_norm(got, 0.0f),
                      "an ENV field's arc bottom is its declared minimum");
                env_drive(&c, k, 128);
                norm_of_cell(&c, page - 1, k, &got);
                CHECK(near_norm_tol(got, 0.5f, 0.006f),
                      "an ENV field's 0-100 is its declared range");
                env_drive(&c, k, 600);
                norm_of_cell(&c, page - 1, k, &got);
                CHECK(near_norm(got, 1.0f),
                      "an ENV field's arc top is its declared maximum");
            }
        }
        /* TARGET is a selector: first/last target are the arc ends. */
        while (ui_sound_env_target(&c) != 0) (void)ui_sound_knob(&c, 4, 1, 0);
        norm_of_cell(&c, page - 1, 4, &got);
        CHECK(near_norm(got, 0.0f), "TARGET: the first target is the arc bottom");
        while (ui_sound_env_target(&c) != tgt_count - 1)
            (void)ui_sound_knob(&c, 4, 1, 0);
        norm_of_cell(&c, page - 1, 4, &got);
        CHECK(near_norm(got, 1.0f), "TARGET: the last target is the arc top");
    }
}

/* The ring is a prefix of thirteen points: the value arc must end on the
 * point its norm names.  This draws a board at an extreme and at the middle
 * and reads the strip back out of the display list. */
static int arc_count_for_cell(const ui_dl_t *dl, int knob)
{
    int x0 = 6 + (knob % 5) * 62;
    int y0 = 50 + (knob / 5) * 55;

    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];
        int x, y;

        if (cmd->type != GFX_CMD_STRIP || cmd->role != UI_ROLE_GREY ||
            cmd->data.strip.count < 2)
            continue;
        x = cmd->data.strip.xy[0];
        y = cmd->data.strip.xy[1];
        if (x >= x0 && x < x0 + 59 && y >= y0 && y < y0 + 52)
            return cmd->data.strip.count;
    }
    return -1;
}

static void test_arc_matches_norm(proj_project_t *p, play_t *pl,
                                  const char *shots)
{
    /* The wavetable CORE page: O1 TUNE is bipolar and O1 POS spans 0..1. */
    static const int e = 0;
    ui_ctx_t c;
    proj_track_t *tr;
    ui_knob_slot_t slots[15];
    ui_dl_t dl;

    (void)e;
    fresh(&c, p, pl);
    tr = &p->track[0];
    tr->engine = (uint8_t)engine_type_find("wavetable");
    tr->type = tr->engine;
    tr->param_count = 0;
    ui_sound_enter(&c);
    c.page = 2;
    for (int k = 0; k < 15; k++) {
        int id = ui_sound_cell_param(&c, 1, k);
        const engine_param_info_t *pi;
        float vals[3];
        int knob;

        if (id < 0) continue;
        pi = engine_param_info((int)tr->engine, id);
        if (!pi || pi->kind == ENGINE_PARAM_DISCRETE) continue;
        knob = k;
        vals[0] = pi->min;
        vals[1] = pi->min + (pi->max - pi->min) * 0.5f;
        vals[2] = pi->max;
        for (int i = 0; i < 3; i++) {
            int want;

            tr->param[id] = vals[i];
            ui_sound_knob_map(&c, slots);
            draw_sound(&c, &dl);
            want = 1 + (int)(slots[knob].norm * 12.0f + 0.5f);
            if (want < 2) want = 2;   /* the ring's drawing floor */

            CHECK(arc_count_for_cell(&dl, knob) == want,
                  "the value arc ends on the point its norm names");
            CHECK(near_norm(slots[knob].norm,
                            expect_norm(vals[i], pi->min, pi->max)),
                  "the drawn board's norm is the declared-range position");
            if (shots && id == engine_ui_param_id((int)tr->engine,
                                                  "o1_tune")) {
                static const char *const nm[3] = {
                    "tune_min", "tune_mid", "tune_max"
                };

                shot(&c, shots, nm[i], "NORM");
            }
        }
    }
}

/* The frame's fixed pair uses its own declared ranges too: TEMPO is the
 * one tempo range (rt/tempo.h, the turn clamps there). */
static void test_frame_norm_rule(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    ui_knob_slot_t out[15];

    fresh(&c, p, pl);
    p->tempo = MOTH_TEMPO_MIN;
    ui_frame_knob_fill(&c, 0, out);
    CHECK(out[5].norm == 0.0f, "TEMPO 20 is the arc bottom");
    p->tempo = 120.0f;
    ui_frame_knob_fill(&c, 0, out);
    CHECK(near_norm(out[5].norm, (120.0f - MOTH_TEMPO_MIN) /
                                 (MOTH_TEMPO_MAX - MOTH_TEMPO_MIN)),
          "TEMPO 120 sits at its place in the 20..300 range");
    p->tempo = MOTH_TEMPO_MAX;
    ui_frame_knob_fill(&c, 0, out);
    CHECK(out[5].norm == 1.0f, "TEMPO 300 is the arc top");
    memset(out, 0, sizeof out);
    ui_frame_knob_fill(&c, 1, out);
    CHECK(!out[5].mapped, "Shift + knob 6 is unassigned (SWING is gone)");
    CHECK(near_norm(out[0].norm, 0.8f), "CUE 80% is 80% of 0..100");
}

/* The hero band is Big Type: it shows the highlighted value. */
static void test_board_hero(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    ui_dl_t dl;
    char val[24];

    fresh(&c, p, pl);
    select_param(&c, WT_O1_POS);
    draw_sound(&c, &dl);
    CHECK(ui_sound_value_text(&c, WT_O1_POS, val, sizeof val) == 0,
          "a CORE cell has a value string");
    CHECK(dl_has_active_line(&dl, "O1 POS", val),
          "the hero band shows the highlighted label and value");

    /* A/B walk the mapped cells and wrap. */
    c.page = 2;                                  /* bank 1 = the CORE page */
    c.hl = (int8_t)ui_sound_first_cell(&c, 1);
    {
        int first = c.hl;
        int seen_cells = 0;

        for (int i = 0; i < 14; i++) {
            int before = c.hl;

            ui_sound_button(&c, UI_BTN_B, true);
            ui_sound_button(&c, UI_BTN_B, false);
            if (c.hl != before) seen_cells++;
            CHECK(ui_sound_cell_param(&c, c.page - 1, c.hl) != -1,
                  "A/B only stops on mapped cells");
        }
        CHECK(seen_cells > 1, "A/B walks more than one cell");
        CHECK(c.hl != first || seen_cells > 1, "A/B wraps around the bank");
    }
}

/* Board polish (from a FILTER board screenshot): every label fits its
 * 59 px cell for every engine, the hero starts clear of the panel edge and the
 * bank counter appears once (the header's). */
static void test_board_polish(proj_project_t *p, play_t *pl)
{

    for (int e = 0; e < engine_type_count(); e++) {
        const engine_vtable_t *vt = engine_type(e);
        ui_ctx_t c;
        proj_track_t *tr;
        int banks;

        if (!vt) continue;
        fresh(&c, p, pl);
        tr = &p->track[0];
        tr->engine = (uint8_t)e;
        tr->type = (uint8_t)e;
        tr->param_count = 0;
        ui_sound_enter(&c);
        banks = ui_sound_page_count(&c) - 1;   /* page 0 is the START page */
        for (int i = 0; i < (int)vt->param_count; i++) {
            char lab[24];

            /* Only parameters that own a board cell ever draw a label. */
            if (ui_sound_cell_of_param(&c, (int)vt->param_info[i].id) < 0)
                continue;
            if (ui_sound_label_text(&c, (int)vt->param_info[i].id, lab,
                                    sizeof lab) != 0)
                continue;
            if (gfx_text_w(UI_FONT_BT_8, lab) > 53)
                printf("  label '%s' %d px (%s)\n", lab,
                       gfx_text_w(UI_FONT_BT_8, lab), vt->param_info[i].name);
            CHECK(gfx_text_w(UI_FONT_BT_8, lab) <= 53,
                  "every label fits its cell");
        }
        for (int b = 0; b < banks; b++) {
            ui_dl_t dl;
            int counters = 0;
            int hero = 0;

            c.page = (int8_t)(b + 1);
            c.hl = (int8_t)ui_sound_first_cell(&c, b);
            draw_sound(&c, &dl);
            for (int q = 0; q < dl.count; q++) {
                const gfx_cmd_t *cmd = &dl.commands[q];
                const char *s;

                if (cmd->type != GFX_CMD_TEXT) continue;
                s = cmd->data.text.text;
                if (cmd->data.text.y == 12 && strchr(s, '/')) counters++;
                if (cmd->data.text.y >= 20 && cmd->data.text.y <= 40) {
                    hero = 1;
                    CHECK(cmd->data.text.x >= UI_MODE_X,
                          "the hero value clears the panel edge and A/B mark");
                }
                /* A bank counter is "N/M", not a cell label. */
                if (s[0] >= '0' && s[0] <= '9' && strchr(s, '/'))
                    CHECK(cmd->data.text.y == 12 ||
                          !(cmd->data.text.y > 60 && cmd->data.text.y < 95),
                          "no second bank counter under the grid");
            }
            CHECK(counters <= 1, "the bank counter appears once");
            CHECK(hero || b == 0, "a bank draws its hero value");
        }
    }
}

/* The encoder edits the highlighted cell; push opens the Rule E list on a
 * discrete value and the engine picker on the ENGINE cell. */
static void test_board_input(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    proj_track_t *tr;
    float before;
    ui_dl_t dl;

    fresh(&c, p, pl);
    tr = &p->track[0];
    select_param(&c, WT_O1_POS);
    before = tr->param[WT_O1_POS];
    ui_sound_encoder(&c, 1);
    CHECK(tr->param[WT_O1_POS] > before, "the encoder edits the cell value");
    c.shift = 1;
    before = tr->param[WT_O1_POS];
    ui_sound_encoder(&c, 1);
    CHECK(tr->param[WT_O1_POS] > before, "Shift+encoder takes a bigger step");
    c.shift = 0;

    /* Push on a discrete cell opens the choice window. */
    select_param(&c, WT_ROUTING);
    ui_sound_button(&c, UI_BTN_ENC, true);
    draw_sound(&c, &dl);
    CHECK(dl_has_prefix(&dl, "CHOOSE \xc2\xb7 1/4"),
          "push on ROUTING opens its four-option list");
    ui_sound_button(&c, UI_BTN_FILL, true);
    ui_sound_button(&c, UI_BTN_FILL, false);

    /* The START page is the engine selector: the encoder picks the next
     * engine there, a plain push enters the first synth page (no Rule-E
     * engine list), Shift+push still initialises the sound on page 0,
     * and Shift+A / PAGE_UP return to the carousel only when stopped. */
    tr->engine = (uint8_t)engine_type_find("drums2"); /* generic bank flow */
    tr->type = tr->engine;
    tr->param_count = 0;
    ui_sound_enter(&c);
    c.page = 0;
    c.hl = 1;
    s_log.engines = 0;
    ui_sound_encoder(&c, 1);
    CHECK(s_log.engines == 1, "the START page turn picks the next engine");
    CHECK(tr->engine != (uint8_t)engine_type_find("drums2"),
          "the track now uses another engine");
    c.shift = 1;
    ui_sound_button(&c, UI_BTN_ENC, true);
    CHECK(c.page == 0 && ui_sound_choice_open() == 0,
          "Shift+push on the START page stays on page 0 (SOUND INIT)");
    c.shift = 0;
    ui_sound_button(&c, UI_BTN_ENC, true);
    draw_sound(&c, &dl);
    /* Sample engine START page enters page 1 (TAPE RACK) on push. */
    CHECK(c.page == 1 && ui_sound_choice_open() == 0,
          "push on the START page enters page 1");
    CHECK(!dl_has_prefix(&dl, "CHOOSE"),
          "push on the START page does not open a duplicate engine list");

    /* Generic/synth engine: push on START enters page 1; Shift+A and
     * PAGE_UP return to START only when stopped. */
    tr->engine = (uint8_t)engine_type_find("wavetable");
    tr->type = tr->engine;
    tr->param_count = 0;
    ui_sound_enter(&c);
    c.page = 0;
    c.hl = 1;
    ui_sound_button(&c, UI_BTN_ENC, true);
    draw_sound(&c, &dl);
    CHECK(c.page == 1 && ui_sound_choice_open() == 0,
          "wavetable push on START enters page 1");
    CHECK(!dl_has_prefix(&dl, "CHOOSE"),
          "wavetable push on START does not open CHOOSE");

    c.playing = 1;
    c.shift = 1;
    ui_sound_button(&c, UI_BTN_A, true);
    CHECK(c.page == 1, "Shift+A does not return to START while playing");
    c.shift = 0;
    ui_sound_button(&c, UI_BTN_PAGE_UP, true);
    CHECK(c.page == 1, "PAGE_UP does not return to START while playing");
    c.playing = 0;
    c.shift = 1;
    ui_sound_button(&c, UI_BTN_A, true);
    CHECK(c.page == 0, "Shift+A returns to START when stopped");
    c.shift = 0;
    ui_sound_button(&c, UI_BTN_ENC, true);
    CHECK(c.page == 1, "push on START enters page 1 again");
    ui_sound_button(&c, UI_BTN_PAGE_UP, true);
    CHECK(c.page == 0, "PAGE_UP returns to START when stopped");
}

/* One knob per cell: turning a knob edits exactly the parameter printed on
 * that cell, on every bank of every engine; Shift keeps the parameter and
 * takes a 10% step; empty cells and K0/K5 do nothing. */
static void test_board_knobs(proj_project_t *p, play_t *pl)
{
    for (int e = 0; e < engine_type_count(); e++) {
        const engine_vtable_t *vt = engine_type(e);
        ui_ctx_t c;
        proj_track_t *tr;
        int banks;

        if (!vt) continue;
        /* The drum boards have their own two-page dispatch proof
         * (test_drum_knob_map): MODEL deliberately writes the new model's
         * defaults as well as the model itself. */
        if (vt->name && strcmp(vt->name, "drums2") == 0) continue;
        fresh(&c, p, pl);
        tr = &p->track[0];
        tr->engine = (uint8_t)e;
        tr->type = (uint8_t)e;
        tr->param_count = 0;
        ui_sound_enter(&c);
        banks = ui_sound_page_count(&c) - 1;   /* page 0 is the START page */
        for (int b = 0; b < banks; b++) {
            c.page = (int8_t)(b + 1);
            for (int k = 0; k < 15; k++) {
                int id = ui_sound_cell_param(&c, b, k);
                float before[PROJ_PARAMS];
                int moved = -1;

                if (id == SND_ENGINE_ID) {
                    CHECK(ui_sound_knob(&c, k, 1, 0) == 0,
                          "the ENGINE cell is the encoder's picker");
                    continue;
                }
                if (id <= -6 && id != SND_VOICES_ID) continue; /* virtual */
                if (id < 0 && id != SND_VOICES_ID) {
                    CHECK(ui_sound_knob(&c, k, 1, 0) == 0,
                          "an empty cell turns into nothing");
                    continue;
                }
                if ((k == 0 || k == 5) && !full15_bank(&c, b)) {
                    CHECK(ui_sound_knob(&c, k, 1, 0) == 0,
                          "K0/K5 stay with the frame");
                    continue;
                }
                if (id == SND_VOICES_ID) {
                    int before_mode = tr->voice_mode;

                    CHECK(ui_sound_knob(&c, k, 1, 0) == 1,
                          "the VOICES cell turns");
                    CHECK(tr->voice_mode != before_mode,
                          "a VOICES turn flips POLY/MONO");
                    continue;
                }
                if (sample_cell_rests(&c, id)) continue;
                for (int j = 0; j < (int)vt->param_count; j++)
                    tr->param[vt->param_info[j].id] =
                        (vt->param_info[j].min + vt->param_info[j].max) * 0.5f;
                memcpy(before, tr->param, sizeof before);
                CHECK(ui_sound_knob(&c, k, 1, 0) == 1,
                      "the cell knob edits a parameter");
                for (int j = 0; j < PROJ_PARAMS; j++)
                    if (tr->param[j] != before[j]) {
                        CHECK(moved == -1, "the cell knob moves one parameter");
                        moved = j;
                    }
                CHECK(moved == id,
                      "the knob moves the parameter printed on its cell");
                CHECK(c.hl == k, "the highlight follows the turned knob");
                CHECK(c.page == b + 1, "a knob turn never changes the bank");
            }
        }
    }
}

/* Shift is a bigger step, never a remap: every continuous cell moves by 10% of
 * its range, every discrete cell by at least one step. */
static void test_board_shift_all(proj_project_t *p, play_t *pl)
{
    for (int e = 0; e < engine_type_count(); e++) {
        const engine_vtable_t *vt = engine_type(e);
        ui_ctx_t c;
        proj_track_t *tr;
        int banks;

        if (!vt) continue;
        fresh(&c, p, pl);
        tr = &p->track[0];
        tr->engine = (uint8_t)e;
        tr->type = (uint8_t)e;
        tr->param_count = 0;
        ui_sound_enter(&c);
        banks = ui_sound_page_count(&c) - 1;   /* page 0 is the START page */
        for (int b = 0; b < banks; b++) {
            c.page = (int8_t)(b + 1);
            for (int k = 0; k < 15; k++) {
                int id = ui_sound_cell_param(&c, b, k);
                const engine_param_info_t *pi;
                param_desc_t d;
                int n0, n1;

                if (id < 0) continue;
                if ((k == 0 || k == 5) && !full15_bank(&c, b)) continue;
                if (sample_cell_rests(&c, id)) continue;
                pi = engine_param_info(e, id);
                if (!pi) continue;
                for (int j = 0; j < (int)vt->param_count; j++)
                    tr->param[vt->param_info[j].id] =
                        (vt->param_info[j].min + vt->param_info[j].max) * 0.5f;
                if (pi->kind == ENGINE_PARAM_DISCRETE ||
                    ui_sound_knob_discrete(&c, k)) {
                    float before = tr->param[id];

                    CHECK(ui_sound_knob(&c, k, 1, 1) == 1,
                          "Shift+knob turns a discrete cell");
                    CHECK(tr->param[id] != before,
                          "a discrete cell moves at least one step");
                    continue;
                }
                if (param_desc(param_make(0, PARAM_DOMAIN_ENG, id), e, &d) != 0)
                    continue;
                /* Start at the middle of the *normalised* range: a 10% step has
                 * room in both directions even on an exponential curve. */
                tr->param[id] = param_from_norm(&d, 32768);
                n0 = (int)param_to_norm(&d, tr->param[id]);
                CHECK(ui_sound_knob(&c, k, 1, 1) == 1,
                      "Shift+knob turns a continuous cell");
                n1 = (int)param_to_norm(&d, tr->param[id]);
                CHECK(n1 - n0 >= 6554 - 64,
                      "Shift+knob is 10% of the range on every cell");
            }
        }
    }
}

/* Shift is a bigger step, never a remap: the same parameter moves, by 10%. */
static void test_board_shift_step(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    proj_track_t *tr;
    param_desc_t d;
    int n0, n1;

    fresh(&c, p, pl);
    tr = &p->track[0];
    select_param(&c, WT_DETUNE);
    CHECK(param_desc(param_make(0, PARAM_DOMAIN_ENG, WT_DETUNE), 0, &d) == 0,
          "detune has a descriptor");
    tr->param[WT_DETUNE] = 25.0f;
    n0 = (int)param_to_norm(&d, tr->param[WT_DETUNE]);
    CHECK(ui_sound_knob(&c, knob_of_param(&c, WT_DETUNE), 1, 1) == 1,
          "Shift+knob turns the same parameter");
    n1 = (int)param_to_norm(&d, tr->param[WT_DETUNE]);
    CHECK(n1 - n0 >= 6554 - 64 && n1 - n0 <= 6554 + 64,
          "Shift+knob is 10% of the range");

    /* The discrete rule: max(1, 10% of the steps).  ROUTING has 4 steps. */
    select_param(&c, WT_ROUTING);
    tr->param[WT_ROUTING] = 0.0f;
    CHECK(ui_sound_knob(&c, knob_of_param(&c, WT_ROUTING), 1, 1) == 1,
          "Shift+knob on a short list turns");
    CHECK(tr->param[WT_ROUTING] == 1.0f,
          "a short list still moves one step under Shift");
    tr->param[WT_ROUTING] = 0.0f;
    CHECK(ui_sound_knob(&c, knob_of_param(&c, WT_ROUTING), 1, 0) == 1 &&
          tr->param[WT_ROUTING] == 1.0f,
          "a plain detent is one step too");
}

/* The 10% rule on the encoder, unchanged by the board. */
static void test_shift_step(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    proj_track_t *tr;
    param_desc_t d;
    uint16_t n0, n1;

    CHECK(ui_shift_step_u16(1) == 6554 && ui_shift_step_u16(2) == 13108,
          "the shared rule is 10% of the 0..65535 range per detent");
    CHECK(ui_shift_step_count(0) == 1 && ui_shift_step_count(4) == 1 &&
          ui_shift_step_count(15) == 2 && ui_shift_step_count(254) == 25,
          "the shared rule is max(1, 10% of the steps)");
    CHECK(ui_shift_step_frac(1) == 0.1f && ui_shift_step_frac(-2) == -0.2f,
          "the shared rule is a tenth of the range as a fraction");

    fresh(&c, p, pl);
    tr = &p->track[0];
    CHECK(param_desc(param_make(0, PARAM_DOMAIN_ENG, WT_DETUNE), 0, &d) == 0,
          "the detune has a descriptor");
    select_param(&c, WT_DETUNE);
    n0 = param_to_norm(&d, tr->param[WT_DETUNE]);
    c.shift = 1;
    ui_sound_encoder(&c, 1);
    n1 = param_to_norm(&d, tr->param[WT_DETUNE]);
    c.shift = 0;
    CHECK((int)n1 - (int)n0 >= 6554 - 64 && (int)n1 - (int)n0 <= 6554 + 64,
          "Shift+encoder moves 10% of the range");
    n0 = param_to_norm(&d, tr->param[WT_DETUNE]);
    ui_sound_encoder(&c, 1);
    n1 = param_to_norm(&d, tr->param[WT_DETUNE]);
    CHECK((int)n1 - (int)n0 >= 256 - 64 && (int)n1 - (int)n0 <= 256 + 64,
          "a plain detent stays fine");

    /* No engine shows the generic SOURCE bank any more (FM, wavetable,
     * drums2 and sample all have fixed boards), so no board has a
     * VOICES cell: a knob turn never re-voices the track. */
    fresh(&c, p, pl);
    ui_sound_set_voice_sink(on_voice, NULL);
    tr = &p->track[0];
    tr->engine = (uint8_t)engine_type_find("sample");
    tr->type = tr->engine;
    tr->param_count = 0;
    tr->voice_mode = 0;
    ui_sound_enter(&c);
    c.page = 1;
    c.hl = 2;
    s_voice_mode = -99;
    ui_sound_encoder(&c, 1);
    CHECK(tr->voice_mode == 0 && s_voice_mode == -99,
          "no board cell re-voices the track any more");
    /* The VOICES cell lived on the generic SOURCE bank.  The wavetable, FM
     * and drums2 engines never had one, and the TAPE RACK redesign
     * gives the sample engine START/RACK/PLAY&CHOP/SHAPE&ENV instead, so no
     * SOUND page shows a VOICES cell any more.  The model keeps
     * voice_mode; a later page can host the toggle. */
}


/* R2: the VOICES row lives at the end of the SOUND pages and toggles
 * POLY/MONO through the frame sink. */
static void test_bank_api(void)
{
    proj_preset_t pr, out;

    memset(&pr, 0, sizeof pr);
    pr.used = 1;
    pr.engine = 2;
    pr.count = 1;
    pr.v[0] = 0.5f;
    CHECK(ui_sound_bank_set(4, 5, &pr) == 0, "bank set");
    memset(&out, 0xFF, sizeof out);
    CHECK(ui_sound_bank_get(4, 5, &out) == 0 && out.used &&
          out.engine == 2 && out.v[0] == 0.5f, "bank get round-trip");
    CHECK(ui_sound_bank_get(PROJ_TRACKS, 0, &out) == -1, "bank bounds");
}

/* Sinks installed after the first enter still receive every edit. */
static void test_sinks_survive_first_enter(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    play_init(pl, p);
    memset(&s_log, 0, sizeof s_log);
    ui_sound_set_sinks(on_param, on_engine, on_note, &s_log);
    ctx_init(&c, p, pl);
    ui_sound_enter(&c);            /* first touch: !ready -> reset */
    ui_sound_set_preset_chosen(0, 1);

    select_param(&c, WT_DETUNE);
    ui_sound_encoder(&c, 1);
    CHECK(s_log.params == 1 && s_log.last_id == WT_DETUNE,
          "a parameter edit after the first enter reaches the sink");

    ui_sound_pad(&c, 7, 0, 100, true);
    CHECK(s_log.notes == 1 && s_log.last_note_on == 1,
          "a keyboard note after the first enter reaches the sink");
    ui_sound_pad(&c, 7, 0, 0, false);
    CHECK(s_log.notes == 2 && s_log.last_note_on == 0,
          "and its release does too");

    /* The START page is the engine selector: a turn picks the next engine
     * and lands on the sink. */
    c.page = 0;
    c.hl = 1;
    s_log.engines = 0;
    ui_sound_encoder(&c, 1);
    CHECK(s_log.engines == 1,
          "the START page turn picks the next engine and reaches the sink");
}

/* Value and label text stay whole and fit a cell. */
static void test_units_fit(proj_project_t *p, play_t *pl)
{
    for (int e = 0; e < engine_type_count(); e++) {
        const engine_vtable_t *vt = engine_type(e);
        ui_ctx_t c;
        proj_track_t *tr;

        if (!vt) continue;
        fresh(&c, p, pl);
        tr = &p->track[0];
        tr->engine = (uint8_t)e;
        tr->type = (uint8_t)e;
        tr->param_count = 0;
        ui_sound_enter(&c);
        for (int i = 0; i < (int)vt->param_count; i++) {
            const engine_param_info_t *pi = &vt->param_info[i];
            float vv[3] = { pi->min, (pi->min + pi->max) * 0.5f, pi->max };

            /* Unit "internal" (the envelope pages' env_slot) never draws. */
            if (pi->unit && strcmp(pi->unit, "internal") == 0) continue;

            for (int k = 0; k < 3; k++) {
                char want[40];
                char lab[40];

                tr->param[pi->id] = vv[k];
                if (ui_sound_value_text(&c, (int)pi->id, want, sizeof want) != 0)
                    continue;
                CHECK(want[0] != '\0' && gfx_text_w(UI_FONT_BT_9, want) <= 53,
                      "C1: the value fits a 59 px cell");
                if (ui_sound_label_text(&c, (int)pi->id, lab, sizeof lab) == 0)
                    CHECK(lab[0] != '\0',
                          "C2: every parameter has a label");
            }
        }
    }
}

/* Labels and values never collide: the cell text starts at x+3 and stays
 * inside the 59 px cell. */
static void test_labels_fit(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    ui_dl_t dl;

    fresh(&c, p, pl);
    c.page = 2;                           /* the wavetable CORE board */
    c.hl = 1;
    draw_sound(&c, &dl);
    for (int i = 0; i < dl.count; i++) {
        const gfx_cmd_t *cmd = &dl.commands[i];

        if (cmd->type != GFX_CMD_TEXT) continue;
        if (cmd->data.text.x < 6 || cmd->data.text.x > 254) continue;
        if (cmd->data.text.y < 95 || cmd->data.text.y > 209) continue;
        if (gfx_text_w(cmd->data.text.font, cmd->data.text.text) > 56)
            printf("  wide cell text '%s' %d px\n",
                   cmd->data.text.text,
                   gfx_text_w(cmd->data.text.font, cmd->data.text.text));
        CHECK(gfx_text_w(cmd->data.text.font, cmd->data.text.text) <= 56,
              "cell text fits its 59 px cell");
    }
}

/* Preset pads still store and load whole sounds. */
static void test_presets_board(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    proj_track_t *tr;
    float stored;

    fresh(&c, p, pl);
    tr = &p->track[0];
    select_param(&c, WT_O1_POS);
    ui_sound_encoder(&c, 8);
    stored = tr->param[WT_O1_POS];
    ui_sound_button(&c, UI_BTN_SAVE, true);
    ui_sound_pad(&c, 0, 3, 100, true);
    CHECK(ui_sound_slot_used(0, 3), "Save+tap stores the sound");
    ui_textentry_button(&c, UI_BTN_ENC, true);
    ui_sound_button(&c, UI_BTN_SAVE, false);
    ui_sound_pad(&c, 0, 3, 100, false);
    select_param(&c, WT_O1_POS);
    ui_sound_encoder(&c, -8);
    CHECK(tr->param[WT_O1_POS] != stored, "the edit moved the sound away");
    ui_sound_pad(&c, 1, 3, 100, true);
    CHECK(tr->param[WT_O1_POS] == stored, "tap loads the stored sound");
    ui_sound_pad(&c, 1, 3, 0, false);
}

static void test_keyboard(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    proj_track_t *tr;
    int expect;

    fresh(&c, p, pl);
    tr = &p->track[0];

    s_log.notes = 0;
    ui_sound_pad(&c, 7, 0, 100, true);
    CHECK(s_log.notes == 1 && s_log.last_note_on == 1, "a keyboard pad sounds");
    expect = 48;  /* octave 3, C, bottom-left */
    CHECK(s_log.last_note == expect, "the bottom-left pad is the octave root");
    CHECK(s_log.last_vel == 100, "the pad velocity is passed on");
    ui_sound_pad(&c, 7, 0, 0, false);
    CHECK(s_log.last_note_on == 0 && s_log.last_note == expect,
          "release sends the same note off");

    ui_sound_pad(&c, 6, 1, 90, true);
    CHECK(s_log.last_note > expect, "the next scale degree is higher");
    ui_sound_pad(&c, 6, 1, 0, false);

    /* A drum track is one drum model: its pads play the same full-size
     * scale keyboard as a synth track, not a 16-lane kit grid. */
    tr->engine = 2;
    tr->type = 2;
    tr->param_count = 0;
    ui_sound_enter(&c);
    ui_sound_pad(&c, 7, 0, 100, true);
    CHECK(s_log.last_note == expect,
          "a drum pad plays the same octave root as a synth");
    ui_sound_pad(&c, 7, 0, 0, false);
    ui_sound_pad(&c, 6, 1, 100, true);
    CHECK(s_log.last_note > expect,
          "the next drum scale degree is higher");
    ui_sound_pad(&c, 6, 1, 0, false);
    s_log.notes = 0;
    ui_sound_pad(&c, 3, 0, 100, true);
    CHECK(s_log.notes == 1, "the rows above also play the drum scale");

    /* Preset pads never sound a note. */
    s_log.notes = 0;
    ui_sound_pad(&c, 0, 0, 100, true);
    CHECK(s_log.notes == 0, "preset pads do not play notes");
}

static void test_leds(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    uint8_t led[8][16];

    fresh(&c, p, pl);
    ui_sound_leds(&c, led);
    CHECK(ui_led_is_lit(led[7][0]) && ui_led_is_bright(led[7][0]),
          "the root pad of the keyboard is bright");
    CHECK(ui_led_is_lit(led[7][1]) && !ui_led_is_bright(led[7][1]),
          "other scale notes are dim");
    CHECK(!ui_led_is_lit(led[0][0]), "empty preset slots are dark");

    ui_sound_pad(&c, 7, 0, 100, true);
    ui_sound_leds(&c, led);
    CHECK(ui_led_is_blink(led[7][0]), "a held note blinks");
    ui_sound_pad(&c, 7, 0, 0, false);

    /* A drum track is one drum model: the SOUND pads show the same scale
     * keyboard as a synth track, not a 16-lane kit grid, and a tap plays
     * the same note as the synth track does. */
    {
        proj_track_t *tr = &p->track[0];
        uint8_t synth_led[8][16];
        int synth_note;

        tr->type = (uint8_t)engine_type_find("wavetable");
        tr->engine = tr->type;
        tr->param_count = 0;
        ui_sound_enter(&c);
        ui_sound_leds(&c, synth_led);
        s_log.notes = 0;
        ui_sound_pad(&c, 6, 1, 100, true);
        synth_note = s_log.last_note;
        ui_sound_pad(&c, 6, 1, 0, false);

        tr->type = (uint8_t)ENGINE_ID_DRUMS2;
        tr->engine = tr->type;
        tr->param_count = 0;
        ui_sound_enter(&c);
        ui_sound_leds(&c, led);
        CHECK(memcmp(led, synth_led, sizeof led) == 0,
              "a drum SOUND LED matrix equals the synth scale keyboard");
        for (int r = 0; r < 2; r++)
            for (int col = 0; col < 16; col++)
                CHECK(led[r][col] == synth_led[r][col],
                      "the drum preset row matches the synth preset row");
        CHECK(ui_led_is_lit(led[7][0]) && ui_led_is_lit(led[6][1]),
              "drum rows 2..7 are scale keys");
        s_log.notes = 0;
        ui_sound_pad(&c, 6, 1, 100, true);
        CHECK(s_log.last_note == synth_note,
              "a drum pad tap plays the same note as a synth pad tap");
        ui_sound_pad(&c, 6, 1, 0, false);

        s_log.notes = 0;
        ui_sound_pad(&c, 7, 0, 100, true);
        ui_sound_leds(&c, led);
        CHECK(ui_led_is_blink(led[7][0]),
              "a held drum note blinks like a synth one");
        ui_sound_pad(&c, 7, 0, 0, false);
    }
}


/* Preset browser (Fill), store/load/clear, and INIT SOUND. */

/* The wavetable ENVELOPES page: the same 15 virtual cells as the FM page,
 * nine targets, independent row-3 velocity sources, and the randomizer's
 * S.  The randomizer's patch is a pure function of S. */
static void test_wt_env_page(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    proj_track_t *tr;
    int wt = engine_type_find("wavetable");
    int i, t;

    if (wt < 0) return;
    fresh(&c, p, pl);
    tr = &p->track[0];
    tr->engine = (uint8_t)wt;
    tr->type = (uint8_t)wt;
    ui_sound_enter(&c);
    c.page = 3;                          /* SOUND page 4 = the ENV bank */
    CHECK(ui_sound_env_engine(&c) == 2, "the wavetable owns the ENV page");
    CHECK(ui_sound_env_page(&c) == 1, "the ENV page is recognised");
    CHECK(ui_sound_env_target_count(&c) == WTENV_TARGETS,
          "nine wavetable targets");
    CHECK(ui_sound_cell_param(&c, 2, 0) == SND_ENV_A &&
          ui_sound_cell_param(&c, 2, 4) == SND_ENV_TGT &&
          ui_sound_cell_param(&c, 2, 14) == SND_RAND,
          "the wavetable ENV row follows the brief");
    CHECK(ui_sound_cell_param(&c, 2, 0) >= -18,
          "the cells are mapped");
    /* Row 1 edits the GLOBAL AMP envelope's engine parameters. */
    tr->param[WT_A_ATTACK] = 0.005f;
    ui_sound_knob(&c, 0, 1, 0);
    CHECK(tr->param[WT_A_ATTACK] != 0.005f,
          "ATK edits the GLOBAL AMP attack");
    /* The target cycles over all nine and changes the name. */
    for (i = 0, t = 0; i < WTENV_TARGETS; i++) {
        int before = ui_sound_env_target(&c);

        ui_sound_knob(&c, 4, 1, 0);
        if (ui_sound_env_target(&c) != before) t++;
    }
    CHECK(t == WTENV_TARGETS, "TARGET reaches all nine targets");
    CHECK(ui_sound_env_target_name(&c, WTENV_XMOD_DEPTH) != NULL,
          "target names exist");
    /* Extension fields are per target: set O1 POS attack, switch target. */
    for (i = 0; i < WTENV_TARGETS &&
                ui_sound_env_target(&c) != WTENV_O1_POS; i++)
        ui_sound_knob(&c, 4, 1, 0);
    CHECK(ui_sound_env_target(&c) == WTENV_O1_POS, "target is O1 POS");
    wt_env_reset_all();
    ui_sound_knob(&c, 0, 4, 0);
    CHECK(wt_env_get(c.track, WTENV_O1_POS, ENVX_A) > 0.0f,
          "ATK writes the extension for a modulation target");
    CHECK(wt_env_get(c.track, WTENV_O2_POS, ENVX_A) == 0.0f,
          "the other targets keep their own values");
    /* RANDOM turns S and applies the pure patch of that step. */
    t = ui_sound_env_rand_count(c.track);
    ui_sound_knob(&c, 14, 1, 0);
    CHECK(ui_sound_env_rand_count(c.track) == t + 1, "RANDOM steps S");
    CHECK(tr->param[WT_O1_LEVEL] >= 0.65f, "RANDOM keeps O1 audible");
    CHECK(tr->param[WT_O1_TABLE] >= 0.0f && tr->param[WT_O1_TABLE] <= 19.0f,
          "RANDOM picks a wavetable");

    /* The patch is a pure function of S. */
    {
        wt_rand_patch_t a, b;

        wt_random_patch(7, &a);
        wt_random_patch(7, &b);
        CHECK(memcmp(&a, &b, sizeof a) == 0, "S=7 is reproducible");
        wt_random_patch(8, &b);
        CHECK(memcmp(&a, &b, sizeof a) != 0, "S=8 differs");
        for (i = 1; i <= 100; i++) {
            wt_random_patch(i, &b);
            CHECK(b.o1_level >= 0.65f, "the O1 LEVEL floor holds");
            CHECK(b.amp_adsr[2] > 0.0f, "RANDOM keeps a sustain");
        }
    }
    ui_sound_reset();
}

/* Every knob of the ENV page must edit exactly its own field, for every
 * engine that owns the page.  The cells are virtual ids (negative and
 * descending); this goes through the real knob dispatch and compares the
 * whole stored state before and after each turn, so an off-by-id mapping
 * (K1..K3 all editing ATTACK, K6 editing RELEASE, ...) fails loudly. */
typedef struct {
    float f[WTENV_TARGETS][ENVX_FIELD_COUNT];
    float vel[WTENV_VEL_COUNT];
    float amp[4];
} wt_env_state_t;

static void wt_state_read(const ui_ctx_t *c, wt_env_state_t *s)
{
    int t, f, i;

    for (t = 0; t < WTENV_TARGETS; t++)
        for (f = 0; f < ENVX_FIELD_COUNT; f++)
            s->f[t][f] = wt_env_get(c->track, t, f);
    for (i = 0; i < WTENV_VEL_COUNT; i++)
        s->vel[i] = wt_env_get_vel(c->track, i);
    s->amp[0] = c->p->track[c->track].param[WT_A_ATTACK];
    s->amp[1] = c->p->track[c->track].param[WT_A_DECAY];
    s->amp[2] = c->p->track[c->track].param[WT_A_SUSTAIN];
    s->amp[3] = c->p->track[c->track].param[WT_A_RELEASE];
}

/* How many fields differ, and which ones (target, field); -1 target for the
 * per-source velocity row, -2 for GLOBAL AMP's engine ADSR. */
static int wt_state_diff(const wt_env_state_t *a, const wt_env_state_t *b,
                         int *tgt, int *field)
{
    int t, f, i, n = 0;

    for (t = 0; t < WTENV_TARGETS; t++)
        for (f = 0; f < ENVX_FIELD_COUNT; f++)
            if (a->f[t][f] != b->f[t][f]) {
                *tgt = t;
                *field = f;
                n++;
            }
    for (i = 0; i < WTENV_VEL_COUNT; i++)
        if (a->vel[i] != b->vel[i]) {
            *tgt = -1;
            *field = i;
            n++;
        }
    for (i = 0; i < 4; i++)
        if (a->amp[i] != b->amp[i]) {
            *tgt = -2;
            *field = i;
            n++;
        }
    return n;
}

static int wt_target_select(ui_ctx_t *c, int want)
{
    int i;

    for (i = 0; i < 2 * WTENV_TARGETS; i++) {
        if (ui_sound_env_target(c) == want) return 1;
        ui_sound_knob(c, 4, 1, 0);
    }
    return 0;
}

static void test_wt_env_knob_map(proj_project_t *p, play_t *pl)
{
    static const int targets[4] = {
        WTENV_GLOBAL_AMP, WTENV_O1_POS, WTENV_O2_PITCH, WTENV_XMOD_DEPTH
    };
    int wt = engine_type_find("wavetable");
    int ti;

    if (wt < 0) return;
    for (ti = 0; ti < 4; ti++) {
        ui_ctx_t c;
        proj_track_t *tr;
        int target = targets[ti];
        int knob;

        fresh(&c, p, pl);
        tr = &p->track[0];
        tr->engine = (uint8_t)wt;
        tr->type = (uint8_t)wt;
        ui_sound_enter(&c);
        c.page = 3;
        wt_env_reset_all();
        wt_env_set(c.track, WTENV_O1_POS, ENVX_A, 0.05f);   /* a marker on
                                                             * another target */
        CHECK(wt_target_select(&c, target), "the TARGET knob selects a target");
        for (knob = 0; knob <= 14; knob++) {
            wt_env_state_t a, b;
            int dt = -9, df = -9, n;
            int want_t, want_f;

            wt_state_read(&c, &a);
            /* 8 detents: well clear of the neutral stop on every field
             * (single detents are test_env_detent_moves' job) */
            CHECK(ui_sound_knob(&c, knob, 8, 0) == 1,
                  "every ENV knob is handled");
            wt_state_read(&c, &b);
            /* TARGET and RANDOM are not field edits */
            if (knob == 4) {
                CHECK(ui_sound_env_target(&c) != target ||
                      WTENV_TARGETS == 1, "TARGET moves the selection");
                wt_env_reset_all();
                wt_env_set(c.track, WTENV_O1_POS, ENVX_A, 0.05f);
                wt_target_select(&c, target);
                continue;
            }
            if (knob == 14) {
                CHECK(ui_sound_env_rand_count(c.track) > 0, "RANDOM steps S");
                CHECK(tr->param[WT_O1_LEVEL] >= 0.65f,
                      "RANDOM keeps O1 audible");
                wt_env_reset_all();
                wt_env_set(c.track, WTENV_O1_POS, ENVX_A, 0.05f);
                wt_target_select(&c, target);
                continue;
            }
            n = wt_state_diff(&a, &b, &dt, &df);
            /* GLOBAL AMP's ADSR is the engine's own parameters */
            if (knob <= 3) {
                if (target == WTENV_GLOBAL_AMP) {
                    want_t = -2;
                    want_f = knob;
                } else {
                    want_t = target;
                    want_f = ENVX_A + knob;
                }
            } else if (knob == 5) {
                want_t = target; want_f = ENVX_PRE;
            } else if (knob == 6) {
                want_t = target; want_f = ENVX_ATK_SNAP;
            } else if (knob == 7) {
                want_t = target; want_f = ENVX_REL_SNAP;
            } else if (knob == 8) {
                want_t = target; want_f = ENVX_STRETCH;
            } else if (knob == 9) {
                want_t = target; want_f = ENVX_INVERT;
            } else {
                want_t = -1;
                want_f = knob - 10;
            }
            CHECK(n == 1, "a knob turn changes exactly one stored field");
            CHECK(dt == want_t && df == want_f,
                  "the knob edits its own field");
        }
    }
    ui_sound_reset();
}

/* The extension and velocity cells are packed (whole percent, 2 ms, int8
 * offsets): one detent is 1/256 of the range, which can round back to the
 * same byte.  Every single detent must move the stored value, and a fine
 * turn must come back exactly to the neutral default. */
static float env_field_read(const ui_ctx_t *c, int fm, int target, int knob)
{
    if (knob >= 10) return fm ? fm_env_get_op_vel(c->track, knob - 10)
                              : wt_env_get_vel(c->track, knob - 10);
    {
        int f = knob <= 3 ? ENVX_A + knob : ENVX_PRE + (knob - 5);

        return fm ? fm_env_get(c->track, target, f)
                  : wt_env_get(c->track, target, f);
    }
}

static void test_env_detent_moves(proj_project_t *p, play_t *pl)
{
    static const int knobs[] = { 0, 1, 2, 3, 5, 6, 7, 8, 10, 11, 12, 13 };
    int e;

    for (e = 0; e < 2; e++) {
        int type = engine_type_find(e ? "fm" : "wavetable");
        int target = e ? FMENV_GLOBAL_PITCH : WTENV_O1_POS;
        ui_ctx_t c;
        proj_track_t *tr;
        size_t k;
        int i;

        if (type < 0) continue;
        fresh(&c, p, pl);
        tr = &p->track[0];
        tr->engine = (uint8_t)type;
        tr->type = (uint8_t)type;
        ui_sound_enter(&c);
        c.page = 3;
        if (e) fm_env_reset_all(); else wt_env_reset_all();
        for (i = 0; i < 2 * WTENV_TARGETS; i++) {
            if (ui_sound_env_target(&c) == target) break;
            ui_sound_knob(&c, 4, 1, 0);
        }
        CHECK(ui_sound_env_target(&c) == target, "env target selected");
        for (k = 0; k < sizeof knobs / sizeof knobs[0]; k++) {
            int kn = knobs[k];
            float def = env_field_read(&c, e, target, kn);
            float up, up2, mid;

            /* A cleared table reads DECAY/RELEASE as 0 ms; the knob's
             * floor and neutral stop is the 1 ms range minimum. */
            if ((kn == 1 || kn == 3) && def < ENVX_D_MIN) def = ENVX_D_MIN;
            /* At the bottom of the range (ATTACK, SUSTAIN, PRE, VEL) only
             * the upward detent can move. */
            ui_sound_knob(&c, kn, 1, 0);
            up = env_field_read(&c, e, target, kn);
            CHECK(up > def, e ? "FM: one detent up moves the packed value"
                              : "WT: one detent up moves the packed value");
            ui_sound_knob(&c, kn, 1, 0);
            up2 = env_field_read(&c, e, target, kn);
            CHECK(up2 > up, e ? "FM: a second detent moves it again"
                              : "WT: a second detent moves it again");
            ui_sound_knob(&c, kn, -1, 0);
            mid = env_field_read(&c, e, target, kn);
            CHECK(mid < up2, e ? "FM: one detent down moves the packed value"
                               : "WT: one detent down moves the packed value");
            ui_sound_knob(&c, kn, -2, 0);
            CHECK(env_field_read(&c, e, target, kn) == def,
                  e ? "FM: a fine turn back stops on the default"
                    : "WT: a fine turn back stops on the default");
        }
    }
    ui_sound_reset();
}

/* The sample engine's SHAPE page edits one target-switched parameter set
 * (attack..invert) that the engine stores per target in its packed table.
 * With nothing playing (no note-on mirror), an edit must reach the table at
 * once, so a TRGT switch and back keeps it; and a switch must load SCALE as
 * the parameter (0.5 = 1.00x), not as the table's ratio. */
static float smp_scale_ratio(const ui_ctx_t *c)
{
    int id = engine_ui_param_id((int)c->p->track[c->track].engine,
                                "time_scale");

    return dsp_lut_exp2(4.0f * (c->p->track[c->track].param[id] - 0.5f));
}

static void smp_pick_target(ui_ctx_t *c, int target)
{
    int i;

    for (i = 0; i < 4 && ui_sound_env_target(c) != target; i++)
        ui_sound_knob(c, 4, 1, 0);
}

static void test_smp_env_target_switch(proj_project_t *p, play_t *pl)
{
    int type = engine_type_find("sample");
    int atk;
    ui_ctx_t c;
    proj_track_t *tr;
    float a, r0;

    if (type < 0) return;
    fresh(&c, p, pl);
    tr = &p->track[0];
    tr->engine = (uint8_t)type;
    tr->type = (uint8_t)type;
    tr->param_count = 0;
    ui_sound_enter(&c);
    smp_env_reset(0);
    c.page = 4;
    atk = engine_ui_param_id(type, "attack");
    r0 = smp_scale_ratio(&c);
    smp_pick_target(&c, SMP_ENV_PITCH);
    CHECK(ui_sound_env_target(&c) == SMP_ENV_PITCH, "sample: PITCH selected");
    CHECK(fabsf(smp_scale_ratio(&c) - smp_env_get(0, SMP_ENV_PITCH, ENVX_STRETCH))
              < 0.02f, "sample: a TRGT switch loads PITCH's SCALE as stored");
    smp_pick_target(&c, SMP_ENV_AMP);
    CHECK(fabsf(smp_scale_ratio(&c) - r0) < 0.02f,
          "sample: switching back keeps AMP's SCALE");
    smp_pick_target(&c, SMP_ENV_PITCH);
    ui_sound_knob(&c, 0, 32, 0);
    ui_sound_knob(&c, 0, 32, 0);
    a = tr->param[atk];
    CHECK(fabsf(smp_env_get(0, SMP_ENV_PITCH, ENVX_A) - a) < 0.0015f,
          "sample: a PITCH edit reaches the table with nothing playing");
    smp_pick_target(&c, SMP_ENV_AMP);
    CHECK(fabsf(tr->param[atk] - a) > 0.002f, "sample: AMP shows its own ATK");
    smp_pick_target(&c, SMP_ENV_PITCH);
    CHECK(fabsf(tr->param[atk] - a) < 0.0015f,
          "sample: PITCH ATK survives a TRGT switch and back");
    ui_sound_reset();
}

/* The same proof for the FM ENV page (the shared dispatch's other engine):
 * OP1 AMP edits the engine's attack1..release1, GLOBAL PITCH edits the FM
 * extension, and the row-3 knobs are the four per-operator velocities. */
/* W-09: no engine switch while the sequencer plays (about 4 audio blocks). */
static void test_engine_switch_blocked_while_playing(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    proj_track_t *tr;
    uint8_t e0;

    fresh(&c, p, pl);
    tr = &p->track[0];
    ui_sound_enter(&c);
    c.page = 0;
    e0 = tr->engine;
    c.playing = 1;
    ui_sound_encoder(&c, 1);
    CHECK(tr->engine == e0, "the engine does not change while playing");
    c.playing = 0;
    ui_sound_encoder(&c, 1);
    CHECK(tr->engine != e0, "the engine changes when stopped");
}

/* BUG_HUNT 7: X/Y away and back restores the four operator levels. */
static void test_fm_xy_restores(proj_project_t *p, play_t *pl)
{
    int fm = engine_type_find("fm");
    ui_ctx_t c;
    proj_track_t *tr;
    float before[4], after[4];
    int i;

    if (fm < 0) return;
    fresh(&c, p, pl);
    tr = &p->track[0];
    tr->engine = (uint8_t)fm;
    tr->type = (uint8_t)fm;
    ui_sound_enter(&c);
    for (i = 0; i < 4; i++) {
        int il = engine_ui_param_suffix(fm, "level", i + 1);
        static const float v[4] = { 1.0f, 0.7f, 0.6f, 0.0f };

        ui_sound_param_changed(&c, il, v[i]);
    }
    for (i = 0; i < 4; i++)
        before[i] = tr->param[engine_ui_param_suffix(fm, "level", i + 1)];
    for (i = 0; i < 3; i++) ui_sound_fm_xy_step(&c, 32, 0);
    CHECK(fabsf(tr->param[engine_ui_param_suffix(fm, "level", 1)] - before[0])
          > 0.05f, "X/Y moved the levels");
    for (i = 0; i < 3; i++) ui_sound_fm_xy_step(&c, -32, 0);
    for (i = 0; i < 4; i++)
        after[i] = tr->param[engine_ui_param_suffix(fm, "level", i + 1)];
    for (i = 0; i < 4; i++)
        CHECK(fabsf(before[i] - after[i]) < 0.02f,
              "X/Y away and back restores the operator levels");
}

static void test_fm_env_knob_map(proj_project_t *p, play_t *pl)
{
    static const int targets[2] = { FMENV_OP1_AMP, FMENV_GLOBAL_PITCH };
    int fm = engine_type_find("fm");
    int ti;

    if (fm < 0) return;
    for (ti = 0; ti < 2; ti++) {
        ui_ctx_t c;
        proj_track_t *tr;
        int target = targets[ti];
        int knob;

        fresh(&c, p, pl);
        tr = &p->track[0];
        tr->engine = (uint8_t)fm;
        tr->type = (uint8_t)fm;
        ui_sound_enter(&c);
        c.page = 3;
        fm_env_reset_all();
        fm_env_set(c.track, FMENV_GLOBAL_PITCH, FMENV_A, 0.05f);
        for (knob = 0; knob < 2 * FMENV_TARGETS; knob++) {
            if (ui_sound_env_target(&c) == target) break;
            ui_sound_knob(&c, 4, 1, 0);
        }
        CHECK(ui_sound_env_target(&c) == target, "FM target selected");
        for (knob = 0; knob <= 14; knob++) {
            float field_before = 0.0f, field_after = 0.0f;
            float other_before, other_after;
            int op;

            if (knob == 4) continue;          /* TARGET: keeps the selection */
            if (knob == 14) {
                ui_sound_knob(&c, knob, 8, 0);
                continue;
            }
            if (knob <= 3) {
                if (target == FMENV_OP1_AMP) {
                    static const char *const nm[4] = {
                        "attack1", "decay1", "sustain1", "release1"
                    };
                    int pid = engine_ui_param_id(fm, nm[knob]);

                    field_before = ui_sound_value(&c, pid);
                    ui_sound_knob(&c, knob, 8, 0);
                    field_after = ui_sound_value(&c, pid);
                } else {
                    field_before = fm_env_get(c.track, target, knob);
                    other_before = fm_env_get(c.track, target, knob == 0 ? 1 : 0);
                    ui_sound_knob(&c, knob, 8, 0);
                    field_after = fm_env_get(c.track, target, knob);
                    other_after = fm_env_get(c.track, target, knob == 0 ? 1 : 0);
                    CHECK(other_before == other_after,
                          "FM ADSR edits only its own field");
                }
            } else if (knob <= 9) {
                static const int fld[5] = {
                    FMENV_PRE, FMENV_ATK_SNAP, FMENV_REL_SNAP,
                    FMENV_STRETCH, FMENV_INVERT
                };

                field_before = fm_env_get(c.track, target, fld[knob - 5]);
                ui_sound_knob(&c, knob, 8, 0);
                field_after = fm_env_get(c.track, target, fld[knob - 5]);
            } else {
                op = knob - 10;
                field_before = fm_env_get_op_vel(c.track, op);
                ui_sound_knob(&c, knob, 8, 0);
                field_after = fm_env_get_op_vel(c.track, op);
            }
            CHECK(field_before != field_after,
                  "the FM knob edits its own field");
        }
    }
    ui_sound_reset();
}

/* The drum engine's SOUND window: START + CORE + DYNAMICS, two full 15-knob
 * boards.  Every cell is the canonical parameter at that physical knob, the
 * labels are the mockup's codes (HARM/CHAR model-adaptive), the values use
 * the engine's drum_format_value(), and every knob edits exactly its own
 * parameter (MODEL and RAND additionally apply their documented whole-patch
 * actions). */
static void test_drum_pages(proj_project_t *p, play_t *pl)
{
    static const char *const want_harm[DRUM_MODEL_COUNT] = {
        "OVERTONE", "SHELL RAT", "CLAP SPRD", "MTL DET",
        "MTL DET", "RIM OVER", "TWIN INT", "FM RATIO"
    };
    static const char *const want_char[DRUM_MODEL_COUNT] = {
        "SUBPUNCH", "WIRE TENS", "MULTIFLAM", "MTL RING",
        "MTL RING", "HEADTENS", "SHELLRING", "FM CHAOS"
    };
    int type = engine_type_find("drums2");
    ui_ctx_t c;
    proj_track_t *tr;
    int have = 0;
    int full;

    if (type < 0) return;
    fresh(&c, p, pl);
    tr = &p->track[0];
    tr->engine = (uint8_t)type;
    tr->type = (uint8_t)type;
    tr->param_count = 0;
    ui_sound_enter(&c);

    CHECK(ui_sound_page_count(&c) == 4,
          "the drum SOUND window is START, PRESETS, CORE, DYNAMICS (x/4)");
    CHECK(ui_sound_bank_section(&c, 0) == 11 &&
          strcmp(ui_sound_bank_name(&c, 0), "PRESETS") == 0,
          "bank 0 is the PRESETS carousel");
    CHECK(ui_sound_bank_section(&c, 1) == 4 &&
          strcmp(ui_sound_bank_name(&c, 1), "CORE") == 0,
          "bank 1 is the CORE board");
    CHECK(ui_sound_bank_section(&c, 2) == 6 &&
          strcmp(ui_sound_bank_name(&c, 2), "DYNAMICS") == 0,
          "bank 2 is the DYNAMICS board");
    for (int b = 1; b <= 2; b++)
        CHECK(ui_sound_first_cell(&c, b) >= 0 &&
              ui_sound_cell_param(&c, b, ui_sound_first_cell(&c, b)) >= 0,
              "both drum boards have mapped cells");

    /* Every parameter sits on the page/knob the header's page tables
     * name, exactly once; a blank table slot is a blank cell. */
    for (int b = 0; b < 2; b++) {
        const int8_t *tab = b == 0 ? drum_page_core : drum_page_dynamics;
        int page = b + 1;

        for (int knob = 0; knob < DRUM_PAGE_KNOBS; knob++) {
            int pi = tab[knob];
            int id;

            if (pi < 0) {
                CHECK(ui_sound_cell_param(&c, page, knob) == -1,
                      "a blank page-table slot is a blank cell");
                continue;
            }
            id = engine_ui_param_id(type, drum_params[pi].name);
            if (id < 0) continue;
            have++;
            CHECK(ui_sound_cell_param(&c, page, knob) == id,
                  "the canonical parameter sits on its page and knob");
            CHECK(ui_sound_cell_of_param(&c, id) == page * 16 + knob,
                  "and nowhere else");
        }
    }
    full = have == DRUM_PARAM_COUNT;
    if (!full)
        printf("  note: the drum engine still exposes %d/%d canonical "
               "parameters\n", have, DRUM_PARAM_COUNT);
    CHECK(have > 0, "the drum engine has named parameters on the boards");

    /* A drum track remembers its sound per MODEL: an edited KICK survives a
     * trip to SNARE and back; SNARE first loads its stock patch. */
    {
        int tune = engine_ui_param_id(type, "tune");
        int model = engine_ui_param_id(type, "model");
        float stock[DRUM_PARAM_COUNT];

        c.page = 2;
        tr->param[tune] = 77.0f;
        ui_sound_drum_param_edited(&c, tune, 52.0f);
        tr->param[model] = (float)DRUM_MODEL_SNARE;
        ui_sound_drum_param_edited(&c, model, (float)DRUM_MODEL_KICK);
        drum_model_defaults(DRUM_MODEL_SNARE, stock);
        CHECK(tr->param[tune] == stock[DRUM_PARAM_TUNE],
              "drum memory: a new model loads its stock patch");
        tr->param[tune] = 222.0f;                    /* edit the snare too */
        tr->param[model] = (float)DRUM_MODEL_KICK;
        ui_sound_drum_param_edited(&c, model, (float)DRUM_MODEL_SNARE);
        CHECK(tr->param[tune] == 77.0f && tr->param[model] == DRUM_MODEL_KICK,
              "drum memory: back on KICK the edited kick returns");
        tr->param[model] = (float)DRUM_MODEL_SNARE;
        ui_sound_drum_param_edited(&c, model, (float)DRUM_MODEL_KICK);
        CHECK(tr->param[tune] == 222.0f,
              "drum memory: and the edited snare returns too");
        CHECK(p->drum_mem[0].model[DRUM_MODEL_KICK].valid &&
              p->drum_mem[0].model[DRUM_MODEL_KICK].v[DRUM_PARAM_TUNE] == 77.0f,
              "drum memory: the sounds are stored in the project");
    }

    /* RAND is a stepped seed knob: one detent is one seed (it used to be an
     * action cell, four detents per step and one step per turn). */
    {
        ui_knob_slot_t slots[15];

        c.page = 3;
        ui_sound_knob_map(&c, slots);
        CHECK(slots[14].kind == UI_CELL_DISCRETE &&
              (slots[14].flags & UI_CELL_NO_RAND),
              "drum RAND is a stepped knob the page RANDOMIZE leaves alone");
    }

    /* K0 and K5 are freed on both drum pages; MODEL, TRIG and RAND take the
     * discrete-knob path (one detent = one step). */
    c.page = 2;
    CHECK(ui_sound_core_page(&c) == 1, "CORE frees K0/K5");
    CHECK(ui_sound_knob_discrete(&c, 4) == 1, "MODEL is a discrete knob");
    c.page = 3;
    CHECK(ui_sound_core_page(&c) == 1, "DYNAMICS frees K0/K5");
    if (have == DRUM_PARAM_COUNT)
        CHECK(ui_sound_knob_discrete(&c, 14) == 1, "RAND is a discrete knob");

    /* Values and labels. */
    for (int i = 0; i < DRUM_PARAM_COUNT; i++) {
        const drum_param_desc_t *d = &drum_params[i];
        int id = engine_ui_param_id(type, d->name);
        float vals[3] = { d->min, (d->min + d->max) * 0.5f, d->max };

        if (id < 0) continue;
        for (int k = 0; k < 3; k++) {
            char out[40];

            tr->param[id] = vals[k];
            CHECK(ui_sound_value_text(&c, id, out, sizeof out) == 0 &&
                  out[0] != '\0' &&
                  gfx_text_w(UI_FONT_BT_9, out) <= 53,
                  "a drum value fits its cell");
        }
        {
            char lab[24];

            tr->param[id] = d->def;
            CHECK(ui_sound_label_text(&c, id, lab, sizeof lab) == 0,
                  "a drum parameter has a label");
            if (full && strcmp(d->name, "harm") != 0 &&
                strcmp(d->name, "char") != 0)
                CHECK(strcmp(lab, d->code) == 0,
                      "the cell prints the mockup's short code");
        }
    }

    /* HARM and CHAR follow the active model. */
    if (full) {
        int ih = engine_ui_param_id(type, "harm");
        int ic = engine_ui_param_id(type, "char");
        int im = engine_ui_param_id(type, "model");

        for (int m = 0; m < DRUM_MODEL_COUNT; m++) {
            char lab[24];

            tr->param[im] = (float)m;
            ui_sound_label_text(&c, ih, lab, sizeof lab);
            CHECK(strcmp(lab, want_harm[m]) == 0,
                  "HARM names the active model's control");
            ui_sound_label_text(&c, ic, lab, sizeof lab);
            CHECK(strcmp(lab, want_char[m]) == 0,
                  "CHAR names the active model's control");
        }
        tr->param[im] = 0.0f;
    }

    /* Dispatch: each plain knob writes exactly the parameter printed on its
     * cell.  MODEL also loads the model defaults; RAND also applies the
     * randomizer, as specified. */
    for (int b = 1; b <= 2; b++) {
        c.page = (int8_t)(b + 1);
        for (int k = 0; k < 15; k++) {
            int id = ui_sound_cell_param(&c, b, k);
            float before[PROJ_PARAMS];
            int moved = -1;
            const engine_param_info_t *pi;

            if (id < 0) continue;
            pi = engine_param_info(type, id);
            if (!pi) continue;
            for (int j = 0; j < DRUM_PARAM_COUNT; j++) {
                int jid = engine_ui_param_id(type, drum_params[j].name);
                const engine_param_info_t *pj = engine_param_info(type, jid);

                if (jid >= 0 && pj)
                    tr->param[jid] = (pj->min + pj->max) * 0.5f;
            }
            memcpy(before, tr->param, sizeof before);
            CHECK(ui_sound_knob(&c, k, 1, 0) == 1,
                  "every drum cell turns");
            if (strcmp(pi->name, "model") == 0) {
                CHECK(tr->param[id] != before[id], "MODEL changes the model");
                continue;
            }
            if (strcmp(pi->name, "rand") == 0) {
                CHECK(tr->param[id] != before[id], "RAND moves the seed");
                CHECK(tr->param[id] == before[id] + 1.0f,
                      "RAND is one integer seed step per detent");
                continue;
            }
            for (int j = 0; j < PROJ_PARAMS; j++)
                if (tr->param[j] != before[j]) {
                    CHECK(moved == -1,
                          "a plain drum knob moves one parameter");
                    moved = j;
                }
            CHECK(moved == id,
                  "the drum knob moves the parameter printed on its cell");
            CHECK(c.hl == k, "the highlight follows the drum knob");
        }
    }

    /* Push on MODEL opens the Rule E list with the model names, not the
     * bare indices. */
    if (full) {
        ui_dl_t dl;
        int im = engine_ui_param_id(type, "model");

        c.page = 2;
        c.hl = 4;
        tr->param[im] = 0.0f;
        ui_sound_button(&c, UI_BTN_ENC, true);
        draw_sound(&c, &dl);
        CHECK(dl_has_contains(&dl, "SNARE"),
              "the MODEL list shows the model names");

        /* With the list modal, a knob turn moves the list's pick and must
         * not edit the model behind it: that used to change the drum model
         * (and its defaults) while the list stayed on screen unchanged, so
         * the panel held a stale modal frame and stopped updating. */
        CHECK(ui_sound_choice_open() == 1, "the MODEL list is modal");
        CHECK(ui_sound_knob(&c, 4, 1, 0) == 1, "a knob turn is accepted");
        CHECK(tr->param[im] == 0.0f,
              "the knob does not edit the model behind the list");
        draw_sound(&c, &dl);
        CHECK(dl_has_contains(&dl, "SNARE"),
              "the open list's hero follows the knob's pick");

        ui_sound_button(&c, UI_BTN_ENC, true);   /* confirm */
        CHECK(ui_sound_choice_open() == 0, "the pick closes the list");
        CHECK(tr->param[im] == 1.0f,
              "the confirmed pick is the new model");
    }

    /* The randomizer is deterministic for the same model and step. */
    {
        float a[DRUM_PARAM_COUNT], b2[DRUM_PARAM_COUNT];

        for (int i = 0; i < DRUM_PARAM_COUNT; i++)
            a[i] = b2[i] = drum_params[i].def;
        drum_randomize(DRUM_MODEL_SNARE, 7, a);
        drum_randomize(DRUM_MODEL_SNARE, 7, b2);
        CHECK(memcmp(a, b2, sizeof a) == 0,
              "drum_randomize is reproducible");
        drum_randomize(DRUM_MODEL_SNARE, 8, b2);
        CHECK(memcmp(a, b2, sizeof a) != 0, "a new seed gives a new patch");
        for (int i = 0; i < DRUM_PARAM_COUNT; i++)
            b2[i] = drum_params[i].def;
        drum_randomize(DRUM_MODEL_SNARE, 0, b2);
        CHECK(b2[DRUM_PARAM_TUNE] == drum_params[DRUM_PARAM_TUNE].def,
              "SEED 0 leaves the patch alone");
    }
    ui_sound_reset();
}

/* The drum model variants for visual inspection: the same CORE board with
 * KICK, SNARE and C-HAT defaults, plus DYNAMICS. */
static void test_drum_shots(proj_project_t *p, play_t *pl, const char *dir)
{
    static const struct { int model; const char *name; } mm[3] = {
        { DRUM_MODEL_KICK, "21drums_core_kick" },
        { DRUM_MODEL_SNARE, "22drums_core_snare" },
        { DRUM_MODEL_C_HAT, "23drums_core_chat" }
    };
    int type = engine_type_find("drums2");
    ui_ctx_t c;
    proj_track_t *tr;
    float v[DRUM_PARAM_COUNT];

    if (!dir || type < 0) return;
    fresh(&c, p, pl);
    tr = &p->track[0];
    tr->engine = (uint8_t)type;
    tr->type = (uint8_t)type;
    tr->param_count = 0;
    ui_sound_enter(&c);
    for (int m = 0; m < 3; m++) {
        drum_model_defaults(mm[m].model, v);
        for (int i = 0; i < DRUM_PARAM_COUNT && i < PROJ_PARAMS; i++)
            tr->param[i] = v[i];
        tr->param_count = DRUM_PARAM_COUNT;
        c.page = 2;
        c.hl = 4;
        shot(&c, dir, mm[m].name, "DRUMS CORE");
    }
    c.page = 3;
    c.hl = 0;
    shot(&c, dir, "24drums_dynamics", "DRUMS DYNAMICS");
}

static void test_shots(proj_project_t *p, play_t *pl, const char *dir)
{
    static const char *const names[ENGINE_ID_COUNT] = {
        "01_wavetable", "02_fm", "03_drums2", "04_sample"
    };
    static const int ids[ENGINE_ID_COUNT] = {
        ENGINE_ID_WAVETABLE, ENGINE_ID_FM, ENGINE_ID_DRUMS2, ENGINE_ID_SAMPLE
    };
    ui_ctx_t c;

    fresh(&c, p, pl);
    for (int e = 0; e < ENGINE_ID_COUNT; e++) {
        int banks;

        p->track[0].engine = (uint8_t)ids[e];
        p->track[0].type = (uint8_t)ids[e];
        p->track[0].param_count = 0;
        ui_sound_enter(&c);
        banks = ui_sound_page_count(&c) - 1;   /* page 0 is the START page */
        for (int b = 0; b < banks; b++) {
            char name[32];
            char ctx[32];

            c.page = (int8_t)(b + 1);
            c.hl = (int8_t)ui_sound_first_cell(&c, b);
            snprintf(name, sizeof name, "%s_b%d", names[e], b);
            snprintf(ctx, sizeof ctx, "%s %d/%d",
                     ui_sound_bank_name(&c, b), b + 1, banks);
            shot(&c, dir, name, ctx);
        }
    }
}

static void test_rational_snap_and_fine(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    proj_track_t *tr;
    int fm = engine_type_find("fm");
    int wt = engine_type_find("wavetable");
    int r1 = engine_ui_param_id(fm, "ratio1");
    int lvl1 = engine_ui_param_id(fm, "level1");
    int o1t = engine_ui_param_id(wt, "o1_tune");

    /* 1) FM operator ratios snap along the rational harmonic grid. */
    fresh(&c, p, pl);
    tr = &p->track[0];
    tr->engine = (uint8_t)fm;
    ui_sound_enter(&c);
    c.page = 2;
    c.hl = 0; /* RATIO 1 */
    tr->param[r1] = 1.0f;
    (void)ui_sound_knob(&c, 0, 1, 0);
    CHECK(fabsf(tr->param[r1] - 1.25f) < 1e-4f, "FM ratio 1.0 +1 -> 1.25");
    (void)ui_sound_knob(&c, 0, 3, 0);
    CHECK(fabsf(tr->param[r1] - 2.0f) < 1e-4f, "FM ratio 1.25 +3 -> 2.00");
    (void)ui_sound_knob(&c, 0, -4, 0);
    CHECK(fabsf(tr->param[r1] - 1.0f) < 1e-4f, "FM ratio 2.00 -4 -> 1.00");
    (void)ui_sound_knob(&c, 0, 1, 1);
    CHECK(fabsf(tr->param[r1] - 2.0f) < 1e-4f, "FM ratio Shift +1 -> 2.00");
    (void)ui_sound_knob(&c, 0, 1, 1);
    CHECK(fabsf(tr->param[r1] - 3.0f) < 1e-4f, "FM ratio Shift +1 -> 3.00");

    /* Fine-tune (c.fine = 1) steps FM ratio by 0.01x, and normal turn snaps back. */
    tr->param[r1] = 1.40f;
    c.fine = 1;
    ui_sound_encoder(&c, 1);
    CHECK(fabsf(tr->param[r1] - 1.41f) < 1e-4f, "FM ratio fine +1 -> 1.41");
    c.fine = 0;
    (void)ui_sound_knob(&c, 0, 1, 0);
    CHECK(fabsf(tr->param[r1] - 1.50f) < 1e-4f,
          "FM ratio normal +1 from 1.41 snaps to 1.50");
    tr->param[r1] = 1.41f;
    (void)ui_sound_knob(&c, 0, -1, 0);
    CHECK(fabsf(tr->param[r1] - 1.25f) < 1e-4f,
          "FM ratio normal -1 from 1.41 snaps to 1.25");

    /* Generic continuous control fine-tune (1/1024 vs 1/256). */
    tr->param[lvl1] = 0.5f;
    c.hl = 5; /* LEVEL 1 */
    c.fine = 1;
    ui_sound_encoder(&c, 1);
    c.fine = 0;
    CHECK(fabsf(tr->param[lvl1] - (0.5f + 1.0f / 1024.0f)) < 1e-4f,
          "continuous fine-tune moves by 1/1024 of range");

    /* 2) Semitone tune params snap to integer semitones, Shift = octave, fine = 0.1 st. */
    fresh(&c, p, pl);
    tr = &p->track[0];
    tr->engine = (uint8_t)wt;
    ui_sound_enter(&c);
    select_param(&c, o1t);
    tr->param[o1t] = 0.0f;
    ui_sound_encoder(&c, 1);
    CHECK(fabsf(tr->param[o1t] - 1.0f) < 1e-4f, "semitone +1 -> +1.00 st");
    c.shift = 1;
    ui_sound_encoder(&c, 1);
    c.shift = 0;
    CHECK(fabsf(tr->param[o1t] - 13.0f) < 1e-4f, "semitone Shift +1 -> +13.00 st");
    c.fine = 1;
    ui_sound_encoder(&c, 3);
    c.fine = 0;
    CHECK(fabsf(tr->param[o1t] - 13.3f) < 1e-4f, "semitone fine +3 -> +13.30 st");
    ui_sound_encoder(&c, -1);
    CHECK(fabsf(tr->param[o1t] - 13.0f) < 1e-4f,
          "semitone normal -1 from 13.30 snaps to 13.00 st");
}

typedef struct {
    float filter[DSP_FILTER_PARAMS];
    mod_track_preset_t mod;
    uint8_t ins_type;
    uint8_t ins_bypass;
    float ins_p[FX_INS_PARAM_MAX];
    int gate_calls;
    int last_armed;
    int filter_sets;
    int mod_sets;
    int ins_sets;
} fake_ch_state_t;

static fake_ch_state_t s_ch;

static void ch_filter_get(void *u, int t, float out[DSP_FILTER_PARAMS])
{
    (void)u; (void)t;
    memcpy(out, s_ch.filter, sizeof s_ch.filter);
}
static void ch_filter_set(void *u, int t, const float in[DSP_FILTER_PARAMS])
{
    (void)u; (void)t;
    memcpy(s_ch.filter, in, sizeof s_ch.filter);
    s_ch.filter_sets++;
}
static void ch_mod_get(void *u, int t, mod_track_preset_t *out)
{
    (void)u; (void)t;
    *out = s_ch.mod;
}
static void ch_mod_set(void *u, int t, const mod_track_preset_t *in)
{
    (void)u; (void)t;
    s_ch.mod = *in;
    s_ch.mod_sets++;
}
static void ch_ins_get(void *u, int t, uint8_t *type, uint8_t *bypass,
                       float p[FX_INS_PARAM_MAX])
{
    (void)u; (void)t;
    *type = s_ch.ins_type;
    *bypass = s_ch.ins_bypass;
    memcpy(p, s_ch.ins_p, sizeof s_ch.ins_p);
}
static int ch_ins_set(void *u, int t, uint8_t type, uint8_t bypass,
                      const float p[FX_INS_PARAM_MAX])
{
    (void)u; (void)t;
    s_ch.ins_type = type;
    s_ch.ins_bypass = bypass;
    memcpy(s_ch.ins_p, p, sizeof s_ch.ins_p);
    s_ch.ins_sets++;
    return 0;
}
static void ch_gate(void *u, int t, int armed)
{
    (void)u; (void)t;
    s_ch.gate_calls++;
    s_ch.last_armed = armed;
}

/* A one-file-per-bank fake card for the preset library. */
static struct {
    uint8_t data[PRESET_LIB_ENGINES][96 * 1024];
    uint32_t len[PRESET_LIB_ENGINES];
    int writes;
    int fail_writes;
} s_card;

static int card_bank(const char *path)
{
    for (int b = 0; b < PRESET_LIB_ENGINES; b++)
        if (strcmp(preset_lib_bank_path(b), path) == 0) return b;
    return -1;
}

static int card_read(void *u, const char *path, void *buf, uint32_t cap,
                     uint32_t *got)
{
    int b = card_bank(path);

    (void)u;
    if (b < 0 || !s_card.len[b] || s_card.len[b] > cap) return -1;
    memcpy(buf, s_card.data[b], s_card.len[b]);
    *got = s_card.len[b];
    return 0;
}

static int card_write(void *u, const char *path, const void *buf, uint32_t len)
{
    int b = card_bank(path);

    (void)u;
    s_card.writes++;
    if (s_card.fail_writes || b < 0 || len > sizeof s_card.data[0]) return -1;
    memcpy(s_card.data[b], buf, len);
    s_card.len[b] = len;
    return 0;
}

static const preset_lib_fs_t s_card_fs = { NULL, card_read, card_write };

static void card_load_fm_bank(void)
{
    preset_record_t rec;

    memset(&s_card, 0, sizeof s_card);
    preset_lib_reset();
    preset_lib_set_fs(&s_card_fs);
    preset_lib_make_init(engine_type_find("fm"), &rec);
    (void)preset_lib_store_factory(PRESET_BANK_FM, 0, &rec);
    (void)preset_lib_save_bank(PRESET_BANK_FM);
    s_card.data[PRESET_BANK_FM][16] = 0u;   /* slot 0 .used, after the header */
    preset_lib_reset();
    (void)preset_lib_load_bank(PRESET_BANK_FM);
    s_card.writes = 0;
}

static void test_preset_carousel_and_gating(proj_project_t *p, play_t *pl)
{
    static const ui_sound_channel_sinks_t ch_sinks = {
        NULL, ch_filter_get, ch_filter_set, ch_mod_get, ch_mod_set,
        ch_ins_get, ch_ins_set, ch_gate
    };
    ui_ctx_t c;
    ui_dl_t dl;
    uint8_t led[8][16];
    int fm = engine_type_find("fm");

    proj_init(p);
    play_init(pl, p);
    memset(&s_log, 0, sizeof s_log);
    memset(&s_ch, 0, sizeof s_ch);
    dsp_filter_defaults(s_ch.filter);
    mod_track_preset_defaults(&s_ch.mod);
    card_load_fm_bank();
    ui_textentry_close();
    ui_sound_reset();
    ui_sound_set_sinks(on_param, on_engine, on_note, &s_log);
    ui_sound_set_channel_sinks(&ch_sinks);
    ctx_init(&c, p, pl);
    p->track[0].engine = (uint8_t)fm;
    p->track[0].type = (uint8_t)fm;
    p->track[0].param_count = 0;

    /* Entering a fresh track opens on Page 1 (START engine picker) and is gated. */
    ui_sound_enter(&c);
    CHECK(ui_sound_engine_chosen(0) == 0, "fresh track starts with no engine");
    CHECK(ui_sound_preset_chosen(0) == 0, "fresh synth track starts gated");
    CHECK(c.page == 0 && ui_sound_page_count(&c) == 1,
          "unassigned track opens on Page 1 (START) with 1 page");
    draw_sound(&c, &dl);
    CHECK(dl_has_contains(&dl, "PUSH TO SELECT"),
          "START page prompts PUSH TO SELECT while unassigned");

    /* Keyboard pads and knobs are gated while no engine is chosen. */
    s_log.notes = 0;
    ui_sound_pad(&c, 7, 0, 100, true);
    CHECK(s_log.notes == 0, "keyboard pads silent while unassigned");
    ui_sound_leds(&c, led);
    CHECK(!ui_led_is_lit(led[7][0]), "keyboard LEDs dark while unassigned");
    CHECK(ui_sound_knob(&c, 1, 1, 0) == 0, "knobs inert while unassigned");

    /* Turning encoder on Page 1 browses without assigning; PUSH selects FM and opens PRESETS. */
    s_log.engines = 0;
    ui_sound_encoder(&c, 1);
    CHECK(ui_sound_engine_chosen(0) == 0 && s_log.engines == 0,
          "turning encoder on Page 1 browses without assigning");
    ui_sound_button(&c, UI_BTN_ENC, true);
    CHECK(ui_sound_engine_chosen(0) == 1 && p->track[0].engine == (uint8_t)fm,
          "pushing encoder on Page 1 assigns selected engine (FM)");
    CHECK(c.page == 1 && ui_sound_is_preset_page(&c),
          "assigned synth advances to Page 2 (PRESETS)");
    draw_sound(&c, &dl);
    CHECK(dl_has_contains(&dl, "INIT"), "PRESETS carousel starts at INIT");

    /* Keyboard pads and knobs remain gated until a preset is chosen. */
    s_log.notes = 0;
    ui_sound_pad(&c, 7, 0, 100, true);
    CHECK(s_log.notes == 0, "keyboard pads silent while gated");
    ui_sound_leds(&c, led);
    CHECK(!ui_led_is_lit(led[7][0]), "keyboard LEDs dark while gated");
    CHECK(ui_sound_knob(&c, 1, 1, 0) == 0, "knobs inert while gated");

    /* Empty user slot click stays on PRESETS and stays gated. */
    ui_sound_encoder(&c, 1);
    ui_sound_button(&c, UI_BTN_ENC, true);
    CHECK(c.page == 1 && ui_sound_preset_chosen(0) == 0,
          "clicking an empty user slot keeps synth gated");

    /* Return to INIT (0) and click: loads full channel preset, arms, jumps to CORE (page 2). */
    ui_sound_encoder(&c, -1);
    ui_sound_button(&c, UI_BTN_ENC, true);
    CHECK(ui_sound_preset_chosen(0) == 1, "clicking INIT unlocks synth");
    CHECK(s_ch.last_armed == 1 && s_ch.filter_sets == 1 &&
          s_ch.mod_sets == 1 && s_ch.ins_sets == 1,
          "INIT applies Filter, MOD, Insert FX and arms track");
    CHECK(c.page == 2, "clicking INIT jumps straight to CORE (page 3)");

    /* Keyboard and knobs now work. */
    s_log.notes = 0;
    ui_sound_pad(&c, 7, 0, 100, true);
    CHECK(s_log.notes == 1, "keyboard pads sound after choosing INIT");
    ui_sound_pad(&c, 7, 0, 0, false);

    /* Modify Filter/MOD/Insert and store into User slot 1 via PRESETS page. */
    s_ch.filter[DSP_FILTER_CUTOFF] = 33.0f;
    s_ch.mod.pin[0].src = MOD_SRC_L2;
    s_ch.mod.pin[0].dest = MOD_DEST_PAN;
    s_ch.mod.pin[0].depth = -50;
    s_ch.mod.lfo[1].rate_hz = 6.2f;
    s_ch.ins_type = FX_INS_OVERDRIVE;
    s_ch.ins_p[0] = 0.6f;

    c.page = 1;
    c.shift = 1;
    ui_sound_button(&c, UI_BTN_ENC, true); /* Shift+Push stores user preset */
    c.shift = 0;
    ui_textentry_button(&c, UI_BTN_ENC, true); /* confirm name */
    CHECK(preset_lib_slot_used(PRESET_BANK_FM, PRESET_LIB_FACTORY) == 1,
          "Shift+Push on PRESETS stores into User slot 1");

    /* Switch engine on START to WT -> resets gate; switch back to FM and load User 1. */
    c.page = 0;
    ui_sound_encoder(&c, -1);
    CHECK(ui_sound_preset_chosen(0) == 0 && s_ch.last_armed == 0,
          "switching engine re-gates the track");

    p->track[0].engine = (uint8_t)fm;
    p->track[0].type = (uint8_t)fm;
    p->track[0].param_count = 0;
    dsp_filter_defaults(s_ch.filter);
    mod_track_preset_defaults(&s_ch.mod);
    s_ch.ins_type = FX_INS_OFF;
    ui_sound_enter(&c);
    CHECK(c.page == 1 && ui_sound_preset_chosen(0) == 0,
          "re-entering gated FM track starts on PRESETS");

    ui_sound_encoder(&c, 1); /* USR 01 */
    ui_sound_button(&c, UI_BTN_ENC, true);
    CHECK(ui_sound_preset_chosen(0) == 1 && c.page == 2,
          "clicking USR 01 unlocks and jumps to CORE");
    CHECK(fabsf(s_ch.filter[DSP_FILTER_CUTOFF] - 33.0f) < 1e-4f,
          "loaded user preset restores Filter");
    CHECK(s_ch.mod.pin[0].src == MOD_SRC_L2 && s_ch.mod.pin[0].depth == -50 &&
          fabsf(s_ch.mod.lfo[1].rate_hz - 6.2f) < 1e-4f,
          "loaded user preset restores per-track MOD + LFO");
    CHECK(s_ch.ins_type == FX_INS_OVERDRIVE &&
          fabsf(s_ch.ins_p[0] - 0.6f) < 1e-4f,
          "loaded user preset restores Insert FX");

    /* Shift+Fill on PRESETS clears the user slot. */
    c.page = 1;
    c.shift = 1;
    ui_sound_button(&c, UI_BTN_FILL, true);
    c.shift = 0;
    CHECK(preset_lib_slot_used(PRESET_BANK_FM, PRESET_LIB_FACTORY) == 0,
          "Shift+Fill clears the user slot");

    ui_sound_set_channel_sinks(NULL);
    ui_sound_reset();
}

/* PRESETS store/rename/clear: the bank write is deferred to the main loop
 * (here preset_lib_save_service), a store and its rename are one write,
 * the page says SAVING... until polled and then the real outcome; a bank
 * that never loaded is never written. */
static void test_preset_save_errors(proj_project_t *p, play_t *pl)
{
    static const ui_sound_channel_sinks_t ch_sinks = {
        NULL, ch_filter_get, ch_filter_set, ch_mod_get, ch_mod_set,
        ch_ins_get, ch_ins_set, ch_gate
    };
    const int usr1 = PRESET_LIB_FACTORY;
    ui_ctx_t c;
    int fm = engine_type_find("fm");
    char name[PRESET_LIB_NAME_MAX];

    proj_init(p);
    play_init(pl, p);
    memset(&s_ch, 0, sizeof s_ch);
    dsp_filter_defaults(s_ch.filter);
    mod_track_preset_defaults(&s_ch.mod);
    card_load_fm_bank();
    ui_textentry_close();
    ui_sound_reset();
    ui_sound_set_sinks(on_param, on_engine, on_note, &s_log);
    ui_sound_set_channel_sinks(&ch_sinks);
    ctx_init(&c, p, pl);
    p->track[0].engine = (uint8_t)fm;
    p->track[0].type = (uint8_t)fm;
    p->track[0].param_count = 0;
    ui_sound_set_engine_chosen(0, 1);           /* FM picked on START */
    ui_sound_enter(&c);
    ui_sound_button(&c, UI_BTN_ENC, true);      /* choose INIT: unlocks */
    CHECK(ui_sound_preset_chosen(0) == 1, "save: INIT chosen");

    /* Store + rename: SAVING... while the name entry is open, no card
     * write from the UI handler, one write for both afterwards. */
    c.page = 1;
    c.shift = 1;
    ui_sound_button(&c, UI_BTN_ENC, true);
    c.shift = 0;
    CHECK(strcmp(ui_sound_s.msg, "SAVING...") == 0, "store shows SAVING...");
    CHECK(s_card.writes == 0, "store does not write the card itself");
    CHECK(preset_lib_slot_used(PRESET_BANK_FM, usr1), "store fills USR 01");
    CHECK(ui_textentry_active(), "store opens the name entry");
    ui_textentry_encoder(&c, 1);                /* change a character */
    snprintf(name, sizeof name, "%s", ui_textentry_text());
    ui_textentry_button(&c, UI_BTN_ENC, true);  /* confirm */
    CHECK(s_card.writes == 0, "rename does not write the card itself");
    CHECK(preset_lib_save_service() == 1, "the main loop writes the bank");
    CHECK(preset_lib_save_service() == 0, "store and rename were one write");
    CHECK(s_card.writes == 1, "one card write for store + name");
    CHECK(strcmp(ui_sound_s.msg, "SAVING...") == 0, "SAVING... until polled");
    ui_sound_preset_save_poll();
    CHECK(strcmp(ui_sound_s.msg, "SAVED USR 01") == 0,
          "the page shows SAVED once the write landed");
    preset_lib_reset();
    CHECK(preset_lib_load_bank(PRESET_BANK_FM) == 0 &&
          strcmp(preset_lib_get(PRESET_BANK_FM, usr1)->name, name) == 0,
          "the card holds the renamed preset");

    /* A write the card refuses: SD WRITE ERR, not SAVED. */
    s_card.fail_writes = 1;
    s_card.writes = 0;
    ui_sound_s.preset_sel_idx[0] = 1;           /* USR 01 */
    c.page = 1;
    c.shift = 1;
    ui_sound_button(&c, UI_BTN_FILL, true);     /* clear USR 01 */
    c.shift = 0;
    CHECK(strcmp(ui_sound_s.msg, "SAVING...") == 0, "clear shows SAVING...");
    CHECK(preset_lib_save_service() == 1 && s_card.writes == 1,
          "the clear is written once");
    ui_sound_preset_save_poll();
    CHECK(strcmp(ui_sound_s.msg, "SD WRITE ERR") == 0,
          "a failed write shows SD WRITE ERR");
    CHECK(preset_lib_save_state(PRESET_BANK_FM) == PRESET_SAVE_ERR,
          "the bank is marked unsaved");
    CHECK(preset_lib_save_service() == 0, "a failed write is not retried alone");

    /* The next change writes the whole bank again. */
    s_card.fail_writes = 0;
    ui_sound_s.msg[0] = 0;
    c.shift = 1;
    ui_sound_button(&c, UI_BTN_ENC, true);      /* store into USR 01 again */
    c.shift = 0;
    ui_textentry_close();
    CHECK(preset_lib_save_service() == 1, "the next store writes");
    ui_sound_preset_save_poll();
    CHECK(strcmp(ui_sound_s.msg, "SAVED USR 01") == 0, "and says SAVED");
    c.shift = 1;
    ui_sound_button(&c, UI_BTN_FILL, true);
    c.shift = 0;
    (void)preset_lib_save_service();
    ui_sound_preset_save_poll();
    CHECK(strcmp(ui_sound_s.msg, "CLEARED USR 01") == 0 &&
          !preset_lib_slot_used(PRESET_BANK_FM, usr1), "clear says CLEARED");

    /* A bank that never loaded is not written at all. */
    preset_lib_reset();
    s_card.writes = 0;
    ui_sound_s.msg[0] = 0;
    ui_sound_s.preset_sel_idx[0] = 0;
    c.page = 1;
    c.shift = 1;
    ui_sound_button(&c, UI_BTN_ENC, true);
    c.shift = 0;
    CHECK(strcmp(ui_sound_s.msg, "NO PRESET BANK") == 0,
          "unloaded bank: NO PRESET BANK");
    CHECK(!preset_lib_slot_used(PRESET_BANK_FM, usr1),
          "unloaded bank: nothing stored");
    CHECK(!ui_textentry_active(), "unloaded bank: no name entry");
    CHECK(preset_lib_save_service() == 0 && s_card.writes == 0,
          "unloaded bank: no card write");

    ui_textentry_close();
    ui_sound_set_channel_sinks(NULL);
    ui_sound_reset();
}

static void test_sound_audit_fixes_and_knob_sweep(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    int fm = engine_type_find("fm");
    int wt = engine_type_find("wavetable");
    int smp = engine_type_find("sample");
    int drm = engine_type_find("drums2");

    /* 1. sound-8: cross-engine PASTE while playing aborts cleanly; while
     * stopped arms preset_chosen. */
    if (fm >= 0 && wt >= 0) {
        float before_pos;

        fresh(&c, p, pl);
        c.track = 0;
        p->track[0].engine = (uint8_t)fm;
        p->track[0].type = (uint8_t)fm;
        p->track[0].param_count = 0;
        ui_sound_enter(&c);
        ui_sound_mark_preset_chosen(0, 1);
        ui_sound_button(&c, UI_BTN_COPY, true);

        c.track = 1;
        p->track[1].engine = (uint8_t)wt;
        p->track[1].type = (uint8_t)wt;
        p->track[1].param_count = 0;
        ui_sound_enter(&c);
        ui_sound_mark_preset_chosen(1, 1);
        p->track[1].param[WT_O1_POS] = 0.25f;
        before_pos = p->track[1].param[WT_O1_POS];

        /* Playing: PASTE across engines must NOT corrupt WT params. */
        c.playing = true;
        ui_sound_button(&c, UI_BTN_PASTE, true);
        CHECK(p->track[1].engine == (uint8_t)wt &&
              fabsf(p->track[1].param[WT_O1_POS] - before_pos) < 1e-6f,
              "sound-8: cross-engine PASTE while playing leaves WT untouched");
        c.playing = false;

        /* Stopped: PASTE switches to FM and leaves track armed/chosen. */
        ui_sound_button(&c, UI_BTN_PASTE, true);
        CHECK(p->track[1].engine == (uint8_t)fm &&
              ui_sound_preset_chosen(1) == 1,
              "sound-8: cross-engine PASTE while stopped arms target track");
    }

    /* 2. sound-15: SAVE -> SHIFT -> pad clears quick-slot. */
    if (wt >= 0) {
        fresh(&c, p, pl);
        c.track = 0;
        p->track[0].engine = (uint8_t)wt;
        p->track[0].type = (uint8_t)wt;
        ui_sound_enter(&c);
        ui_sound_mark_preset_chosen(0, 1);
        ui_sound_button(&c, UI_BTN_SAVE, true);
        ui_sound_pad(&c, 0, 2, 100, true);
        ui_textentry_close();
        ui_sound_button(&c, UI_BTN_SAVE, false);
        CHECK(ui_sound_slot_used(0, 2) == 1, "sound-15: quick-slot stored");

        ui_sound_button(&c, UI_BTN_SAVE, true);
        c.shift = 1;
        ui_sound_button(&c, UI_BTN_SHIFT, true);
        ui_sound_pad(&c, 0, 2, 100, true);
        c.shift = 0;
        ui_sound_button(&c, UI_BTN_SHIFT, false);
        ui_sound_button(&c, UI_BTN_SAVE, false);
        CHECK(ui_sound_slot_used(0, 2) == 0,
              "sound-15: SAVE+SHIFT+pad clears quick-slot");
    }

    /* 3. sound-13 & sound-19: Sample Rule E TRGT/INVRT sync, choice labels,
     * smp_env copy/paste/INIT, and SND_VOICES/SND_ENV_INV discrete flags. */
    if (smp >= 0 && fm >= 0) {
        char lbl[32];
        int alg_cell = -1;
        int voices_cell = -1;
        int rev_cell = -1;
        int tgt_cell = -1;
        int inv_cell = -1;
        int slot_id = engine_ui_param_id(smp, "env_slot");
        int inv_id = engine_ui_param_id(smp, "invert");

        /* FM ALG choice label */
        fresh(&c, p, pl);
        c.track = 0;
        p->track[0].engine = (uint8_t)fm;
        p->track[0].type = (uint8_t)fm;
        p->track[0].param_count = 0;
        ui_sound_enter(&c);
        ui_sound_mark_preset_chosen(0, 1);
        c.page = 2;
        for (int k = 0; k < 15; k++) {
            int pid = ui_sound_cell_param(&c, c.page - 1, k);
            if (pid == engine_ui_param_id(fm, "algorithm")) alg_cell = k;
        }
        CHECK(alg_cell >= 0, "sound-13: found FM algorithm cell");
        if (alg_cell >= 0) {
            ui_sound_choice_label(&c, alg_cell, 0, lbl, sizeof lbl);
            CHECK(strcmp(lbl, "ALG 1") == 0,
                  "sound-13: FM algorithm choice label formats as ALG 1");
        }

        /* Sample PLAY discrete labels + SND_VOICES discrete flag */
        p->track[0].engine = (uint8_t)smp;
        p->track[0].type = (uint8_t)smp;
        p->track[0].param_count = 0;
        smp_env_reset(0);
        ui_sound_enter(&c);
        ui_sound_mark_preset_chosen(0, 1);
        c.page = 2; /* PLAY */
        for (int k = 0; k < 15; k++) {
            int pid = ui_sound_cell_param(&c, c.page - 1, k);
            if (pid == SND_VOICES) voices_cell = k;
            if (pid == engine_ui_param_id(smp, "reverse")) rev_cell = k;
        }
        CHECK(voices_cell >= 0 && ui_sound_knob_discrete(&c, voices_cell) == 1,
              "sound-19: SND_VOICES reports discrete knob");
        if (rev_cell >= 0) {
            ui_sound_choice_label(&c, rev_cell, 1, lbl, sizeof lbl);
            CHECK(strcmp(lbl, "REV") == 0,
                  "sound-13: Sample reverse choice label formats as REV");
        }

        /* Sample SHAPE & ENV: Rule E TRGT & INVRT sync + Shift+Push reset */
        c.page = 4; /* SHAPE & ENV */
        for (int k = 0; k < 15; k++) {
            int pid = ui_sound_cell_param(&c, c.page - 1, k);
            if (pid == SND_ENV_TGT) tgt_cell = k;
            if (pid == SND_ENV_INV) inv_cell = k;
        }
        CHECK(tgt_cell >= 0 && inv_cell >= 0,
              "sound-13: found Sample TRGT & INVRT cells");
        if (inv_cell >= 0)
            CHECK(ui_sound_knob_discrete(&c, inv_cell) == 1,
                  "sound-19: SND_ENV_INV reports discrete knob");
        if (tgt_cell >= 0 && slot_id >= 0) {
            c.hl = (int8_t)tgt_cell;
            ui_sound_button(&c, UI_BTN_ENC, true);      /* open TRGT list */
            ui_sound_encoder(&c, 1);                    /* PITCH */
            ui_sound_button(&c, UI_BTN_ENC, true);      /* commit */
            CHECK((int)(p->track[0].param[slot_id] + 0.5f) == SMP_ENV_PITCH,
                  "sound-13: Rule E TRGT push syncs sample env_slot to PITCH");
        }
        if (inv_cell >= 0 && inv_id >= 0) {
            c.hl = (int8_t)inv_cell;
            ui_sound_button(&c, UI_BTN_ENC, true);      /* open INVRT list */
            ui_sound_encoder(&c, 1);                    /* ON */
            ui_sound_button(&c, UI_BTN_ENC, true);      /* commit */
            CHECK(p->track[0].param[inv_id] >= 0.5f &&
                  smp_env_get(0, SMP_ENV_PITCH, ENVX_INVERT) >= 0.5f,
                  "sound-13: Rule E INVRT push syncs param and smp_env table");
            /* sound-16: Shift+Push resets INVRT back to 0 */
            c.shift = 1;
            ui_sound_button(&c, UI_BTN_ENC, true);
            c.shift = 0;
            CHECK(p->track[0].param[inv_id] < 0.5f &&
                  smp_env_get(0, SMP_ENV_PITCH, ENVX_INVERT) < 0.5f,
                  "sound-16: Shift+Push resets Sample INVRT to 0");
        }

        /* smp_env copy/paste + SOUND INIT */
        smp_env_set(0, SMP_ENV_PITCH, ENVX_HOLD, 0.35f);
        ui_sound_button(&c, UI_BTN_COPY, true);
        c.track = 1;
        p->track[1].engine = (uint8_t)smp;
        p->track[1].type = (uint8_t)smp;
        p->track[1].param_count = 0;
        smp_env_reset(1);
        ui_sound_enter(&c);
        ui_sound_mark_preset_chosen(1, 1);
        ui_sound_button(&c, UI_BTN_PASTE, true);
        CHECK(fabsf(smp_env_get(1, SMP_ENV_PITCH, ENVX_HOLD) - 0.35f) < 0.01f,
              "sound-13: copy/paste preserves smp_env table");
        /* SOUND INIT on START resets smp_env */
        c.page = 0;
        c.shift = 1;
        ui_sound_button(&c, UI_BTN_ENC, true);
        c.shift = 0;
        CHECK(fabsf(smp_env_get(1, SMP_ENV_PITCH, ENVX_HOLD) - 0.04f) < 0.01f,
              "sound-13: SOUND INIT resets smp_env table to defaults");
    }

    /* 4. sound-16 & sound-17: FM virtual cell Shift+Push reset & randomizer
     * pitch target clearing. */
    if (fm >= 0) {
        int xy_cell = -1, pre_cell = -1, vel_cell = -1, rand_cell = -1;
        int multi_pitch = 0;

        fresh(&c, p, pl);
        c.track = 0;
        p->track[0].engine = (uint8_t)fm;
        p->track[0].type = (uint8_t)fm;
        p->track[0].param_count = 0;
        fm_env_reset(0);
        ui_sound_mark_preset_chosen(0, 1);
        ui_sound_enter(&c);
        {
            static const float lv[4] = { 1.0f, 0.7f, 0.4f, 0.0f };
            for (int op = 0; op < 4; op++) {
                int il = engine_ui_param_suffix(fm, "level", op + 1);
                if (il >= 0) ui_sound_param_changed(&c, il, lv[op]);
            }
        }

        c.page = 2; /* FM CORE */
        for (int k = 0; k < 15; k++)
            if (ui_sound_cell_param(&c, c.page - 1, k) == SND_XY) xy_cell = k;
        if (xy_cell >= 0) {
            ui_sound_knob(&c, xy_cell, 30, 0);
            c.hl = (int8_t)xy_cell;
            c.shift = 1;
            ui_sound_button(&c, UI_BTN_ENC, true);
            c.shift = 0;
            CHECK(fabsf(ui_sound_fm_xy_shown(&c) - 0.5f) < 0.05f,
                  "sound-16: Shift+Push resets FM X/Y near 0.5");
        }

        c.page = 3; /* FM ENV */
        for (int k = 0; k < 15; k++) {
            int pid = ui_sound_cell_param(&c, c.page - 1, k);
            if (pid == SND_ENV_PRE) pre_cell = k;
            if (pid == SND_ENV_VEL && vel_cell < 0) vel_cell = k;
            if (pid == SND_RAND) rand_cell = k;
        }
        if (pre_cell >= 0 && vel_cell >= 0) {
            ui_sound_knob(&c, pre_cell, 20, 0);
            ui_sound_knob(&c, vel_cell, 20, 0);
            CHECK(fm_env_get(0, 0, ENVX_PRE) > 0.0f &&
                  fm_env_get_op_vel(0, 0) > 0.0f,
                  "sound-16: ENV PRE and VEL moved off default");
            c.hl = (int8_t)pre_cell;
            c.shift = 1;
            ui_sound_button(&c, UI_BTN_ENC, true);
            c.hl = (int8_t)vel_cell;
            ui_sound_button(&c, UI_BTN_ENC, true);
            c.shift = 0;
            CHECK(fm_env_get(0, 0, ENVX_PRE) == 0.0f &&
                  fm_env_get_op_vel(0, 0) == 0.0f,
                  "sound-16: Shift+Push resets ENV PRE and VEL to 0");
        }

        /* sound-17: FM randomizer clears previous pitch targets (at most 1
         * of the 4 pitch targets active on any draw). */
        if (rand_cell >= 0) {
            static const int ptgts[4] = {
                FMENV_OP2_PITCH, FMENV_OP3_PITCH, FMENV_OP4_PITCH,
                FMENV_GLOBAL_PITCH
            };
            for (int step = 0; step < 30; step++) {
                int active = 0;

                ui_sound_knob(&c, rand_cell, 1, 0);
                for (int pt = 0; pt < 4; pt++) {
                    if (fm_env_get(0, ptgts[pt], ENVX_A) > 0.0f ||
                        fm_env_get(0, ptgts[pt], ENVX_D) > 0.0f ||
                        fm_env_get(0, ptgts[pt], ENVX_S) > 0.0f ||
                        fm_env_get(0, ptgts[pt], ENVX_R) > 0.0f)
                        active++;
                }
                if (active > 1) multi_pitch = 1;
            }
            CHECK(multi_pitch == 0,
                  "sound-17: FM randomizer never accumulates >1 pitch target");
        }
    }

    /* 4b. midi-1: held audition keyboard notes send note-off on original
     * track across track switch and ui_sound_enter(). */
    if (wt >= 0) {
        int note_on_val;

        fresh(&c, p, pl);
        c.track = 0;
        p->track[0].engine = (uint8_t)wt;
        p->track[0].type = (uint8_t)wt;
        ui_sound_mark_preset_chosen(0, 1);
        ui_sound_enter(&c);
        s_log.notes = 0;
        ui_sound_pad(&c, 7, 0, 100, true);
        note_on_val = s_log.last_note;
        CHECK(s_log.notes == 1 && s_log.last_note_on == 1,
              "midi-1: pad press sends note-on on track 0");
        /* Track switch while holding pad -> release must send note-off to track 0. */
        c.track = 1;
        s_log.notes = 0;
        ui_sound_pad(&c, 7, 0, 0, false);
        CHECK(s_log.notes == 1 && s_log.last_note_on == 0 &&
              s_log.last_note_track == 0 &&
              s_log.last_note == note_on_val,
              "midi-1: pad release after track switch sends note-off to track 0");
        /* Re-entering SOUND while holding a pad releases it cleanly. */
        c.track = 0;
        ui_sound_pad(&c, 7, 1, 100, true);
        s_log.notes = 0;
        ui_sound_enter(&c);
        CHECK(s_log.notes == 1 && s_log.last_note_on == 0,
              "midi-1: ui_sound_enter releases held audition pad");
    }

    /* 5. KNOB SWEEP RULE: sweep all 15 knobs x (normal + Shift, +1/-1)
     * across every SOUND board page for FM, WT, DRUMS2, SAMPLE. */
    {
        int engines[4] = { fm, wt, drm, smp };

        for (int ei = 0; ei < 4; ei++) {
            int et = engines[ei];
            int pages;

            if (et < 0) continue;
            fresh(&c, p, pl);
            c.track = 0;
            p->track[0].engine = (uint8_t)et;
            p->track[0].type = (uint8_t)et;
            p->track[0].param_count = 0;
            ui_sound_enter(&c);
            ui_sound_mark_preset_chosen(0, 1);
            pages = ui_sound_page_count(&c);
            for (int pg = 2; pg < pages; pg++) {
                ui_knob_slot_t slots[15];

                c.page = (uint8_t)pg;
                ui_sound_knob_map(&c, slots);
                for (int k = 0; k < 15; k++) {
                    for (int sh = 0; sh < 2; sh++) {
                        (void)ui_sound_knob(&c, k, 1, sh);
                        (void)ui_sound_knob(&c, k, -1, sh);
                    }
                }
                for (int i = 0; i < (int)p->track[0].param_count &&
                                i < PROJ_PARAMS; i++) {
                    CHECK(isfinite(p->track[0].param[i]),
                          "knob sweep: param stays finite");
                }
            }
        }
    }
}

int main(int argc, char **argv)
{
    proj_project_t *p = proj_get();
    play_t pl;
    const char *shots = NULL;

    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--shots") == 0 && i + 1 < argc)
            shots = argv[++i];

    test_sinks_survive_first_enter(p, &pl);
    test_board_partition(p, &pl);
    test_board_pins(p, &pl);
    test_board_draw(p, &pl);
    test_board_hero(p, &pl);
    test_board_input(p, &pl);
    test_board_polish(p, &pl);
    test_board_knobs(p, &pl);
    test_board_norm_rule(p, &pl);
    test_arc_matches_norm(p, &pl, shots);
    test_env_norm_rule(p, &pl);
    test_frame_norm_rule(p, &pl);
    test_board_shift_step(p, &pl);
    test_board_shift_all(p, &pl);
    test_shift_step(p, &pl);
    test_units_fit(p, &pl);
    test_labels_fit(p, &pl);
    test_presets_board(p, &pl);
    test_keyboard(p, &pl);
    test_leds(p, &pl);
    test_bank_api();
    test_wt_env_page(p, &pl);
    test_wt_env_knob_map(p, &pl);
    test_engine_switch_blocked_while_playing(p, &pl);
    test_fm_xy_restores(p, &pl);
    test_fm_env_knob_map(p, &pl);
    test_env_detent_moves(p, &pl);
    test_smp_env_target_switch(p, &pl);
    test_drum_pages(p, &pl);
    test_rational_snap_and_fine(p, &pl);
    test_preset_carousel_and_gating(p, &pl);
    test_preset_save_errors(p, &pl);
    test_sound_audit_fixes_and_knob_sweep(p, &pl);
    test_shots(p, &pl, shots);
    test_drum_shots(p, &pl, shots);

    printf("test_ui_sound: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
