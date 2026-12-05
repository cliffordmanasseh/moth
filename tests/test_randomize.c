/* RANDOMIZE / MUTATE on every page:
 * the page-scoped engine (randomize_engine.c) driven through the real page
 * boards.  Covers the generic board walk, the per-page overrides (SOUND
 * engine randomizers, STEP/GEN, AUTOM, MOD pins, FX safety), the opt-out
 * cells, determinism, the 10-20 % mutate bound, one undo step, and the
 * inert pages. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_mode.h"
#include "ui_knobs.h"
#include "ui_sound.h"
#include "ui_filter.h"
#include "ui_fxpage.h"
#include "randomize_engine.h"
#include "mapping.h"
#include "step_lane.h"
#include "gen_board.h"
#include "model/project.h"
#include "model/autom.h"
#include "model/play.h"
#include "engine/engine.h"
#include "engine/engine_ui.h"
#include "engine/engines/fm.h"
#include "engine/engines/drums2.h"
#include "engine/engines/drums2_models.h"
#include "seq/mod/mod.h"
#include "seq/gen_unified.h"
#include "ui_mod.h"
#include "mod_view.h"
#include "ui/theme.h"

static int checks, fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

static composer_ui_state_t s_st;
static ui_knob_env_t s_env;
static float s_master = 0.5f;
static uint8_t s_cue = 80u;
static play_t s_play;
static int s_undo_pat, s_undo_track, s_undo_global;
static ui_ctx_t s_c;

static void on_param(void *user, int track, int id, float value)
{
    (void)user; (void)track; (void)id; (void)value;
}
static void on_engine(void *user, int track, int type)
{
    (void)user; (void)track; (void)type;
}
static void on_note(void *user, int track, int note, int vel, int on)
{
    (void)user; (void)track; (void)note; (void)vel; (void)on;
}
static float filt_get(void *user, int track, int id)
{
    (void)user;
    return proj_get()->filter[track].v[id];
}
static void filt_set(void *user, int track, int id, float v)
{
    (void)user;
    proj_get()->filter[track].v[id] = v;
}

/* FX fake board: the page owns its shadow, the fake records the commands. */
static float s_fx_val[UI_FX_BOARD_COUNT][15];
static int s_fx_used[UI_FX_BOARD_COUNT][15];
static int s_fx_sets;
static int fx_cmd(void *user, const ui_fx_cmd_t *cmd)
{
    (void)user;
    if (cmd->op == UI_FX_OP_SET) {
        s_fx_val[cmd->board][cmd->slot] = cmd->value;
        s_fx_used[cmd->board][cmd->slot] = 1;
        s_fx_sets++;
        return 0;
    }
    if (cmd->op == UI_FX_OP_LOAD) return 0;
    return 0;
}
static int fx_get(void *user, int board, int slot, int track, float *out)
{
    (void)user; (void)track;
    if (board < 0 || board >= UI_FX_BOARD_COUNT || slot < 0 || slot >= 15)
        return -1;
    *out = s_fx_val[board][slot];
    return 0;
}
static int fx_pool(void *user, int board, int *used, int *cap)
{
    (void)user; (void)board;
    if (used) *used = 0;
    if (cap) *cap = 8;
    return 0;
}
static int fx_insert(void *user, int track)
{
    (void)user; (void)track;
    return UI_FX_BOARD_REVERB;
}
static int fx_bypass(void *user)
{
    (void)user;
    return 0;
}
static const ui_fxpage_sinks_t s_fx_sinks = {
    fx_cmd, fx_get, fx_pool, fx_insert, fx_bypass, NULL
};

static void test_undo_pat(void *user, int track, uint32_t gid,
                          const char *label)
{
    proj_project_t *p = proj_get();
    proj_track_t *pt = proj_track(p, track);

    (void)user;
    s_undo_pat++;
    if (pt) composer_undo_push(track, (int)pt->active,
                               proj_pattern(p, track, (int)pt->active),
                               gid, label);
}
static void test_undo_track(void *user, int track, uint32_t gid,
                            const char *label)
{
    (void)user;
    s_undo_track++;
    composer_undo_push_track(track, gid, label);
}
static void test_undo_global(void *user, uint32_t gid, const char *label)
{
    (void)user;
    s_undo_global++;
    composer_undo_push_global(gid, label);
}

static const ui_rand_ops_t s_ops = {
    NULL, NULL, test_undo_pat, test_undo_track, test_undo_global, NULL, NULL
};

static int sound_map(ui_ctx_t *c, int sh, ui_knob_slot_t out[15])
{
    (void)sh;
    ui_sound_knob_map(c, out);
    return 0;
}
static int sound_turn(ui_ctx_t *c, int k, int d, int sh)
{
    return ui_sound_knob(c, k, d, sh);
}
static int filter_turn(ui_ctx_t *c, int k, int d, int sh)
{
    return ui_filter_knob(c, k, d, sh);
}
static int mix_turn(ui_ctx_t *c, int k, int d, int sh)
{
    return ui_mix_knob(c, k, d, sh);
}
static int fx_turn(ui_ctx_t *c, int k, int d, int sh)
{
    return ui_fxpage_knob(c, k, d, sh);
}

static void reset_all(void)
{
    proj_project_t *p = proj_get();

    proj_init(p);
    composer_ui_state_init(&s_st);
    play_init(&s_play, p);
    composer_undo_init();
    ui_sound_reset();
    ui_sound_set_sinks(on_param, on_engine, on_note, NULL);
    dsp_filter_defaults(proj_get()->filter[0].v);
    ui_filter_set_sinks(&(ui_filter_sinks_t){ filt_get, filt_set }, NULL);
    memset(&s_env, 0, sizeof s_env);
    s_env.st = &s_st;
    s_env.master_vol = &s_master;
    s_env.master_max = 0.80f;
    s_env.cue_level = &s_cue;
    ui_knobs_attach(&s_env);
    memset(s_fx_val, 0, sizeof s_fx_val);
    memset(s_fx_used, 0, sizeof s_fx_used);
    s_fx_sets = 0;
    ui_fxpage_reset();
    ui_fxpage_set_sinks(&s_fx_sinks, NULL);
    s_undo_pat = s_undo_track = s_undo_global = 0;

    memset(&s_c, 0, sizeof s_c);
    s_c.p = p;
    s_c.play = &s_play;
    s_c.track = 0;
    s_c.theme = ui_theme_bigtype();
}

/* ------------------------------------------------- the fake generic page --- */

#define FAKE_CELLS 15
static ui_knob_slot_t s_fake[FAKE_CELLS];
static float s_fake_raw[FAKE_CELLS];
static int s_fake_turns;

static int fake_map(ui_ctx_t *c, int sh, ui_knob_slot_t out[15])
{
    (void)c; (void)sh;
    for (int k = 0; k < FAKE_CELLS; k++)
        out[k] = s_fake[k];
    return 0;
}
static int fake_turn(ui_ctx_t *c, int k, int delta, int sh)
{
    const ui_knob_slot_t *sl = &s_fake[k];
    float span = sl->max - sl->min;
    float npd;

    (void)c; (void)sh;
    if (!sl->mapped || delta == 0) return 0;
    npd = sl->kind == UI_CELL_DISCRETE ? 1.0f
        : (sl->step > 0.0f ? sl->step : span / 256.0f);
    s_fake_raw[k] += (float)delta * npd;
    if (s_fake_raw[k] < sl->min) s_fake_raw[k] = sl->min;
    if (s_fake_raw[k] > sl->max) s_fake_raw[k] = sl->max;
    s_fake[k].norm = ui_knob_norm_range(s_fake_raw[k], sl->min, sl->max);
    s_fake_turns++;
    return 1;
}
static const ui_rand_ops_t s_fake_ops = {
    fake_map, fake_turn, test_undo_pat, test_undo_track, test_undo_global,
    NULL, NULL
};

static void fake_build(void)
{
    static const char *const labels[FAKE_CELLS] = {
        "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
        "N", "O"
    };
    for (int k = 0; k < FAKE_CELLS; k++) {
        float lo = (k == 3) ? -5.0f : 0.0f;
        float hi = (k == 3) ? 5.0f : 100.0f;
        uint8_t kind = (k == 5) ? UI_CELL_DISCRETE : UI_CELL_CONTINUOUS;
        float step = (kind == UI_CELL_DISCRETE) ? 1.0f : 0.0f;

        s_fake_raw[k] = lo + (hi - lo) * 0.5f;
        ui_knob_slot_set_range_full(&s_fake[k], labels[k], "50",
                                    s_fake_raw[k], lo, hi, step, kind, k);
    }
    s_fake[7].flags = UI_CELL_NO_RAND;
    s_fake[9].kind = UI_CELL_ACTION;
    s_fake[11].mapped = 0;
    s_fake_turns = 0;
}

static void test_generic(void)
{
    ui_knob_slot_t before[FAKE_CELLS];
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    float keep;
    int changed;

    reset_all();
    fake_build();
    memcpy(before, s_fake, sizeof before);
    keep = s_fake_raw[7];
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_MOD, 0, 0, -1, 12345u,
                                 &s_fake_ops, &undo);
    CHECK(changed == 1 && undo == UI_RAND_UNDO_TRACK,
          "generic randomize changes the board and asks for a TRACK undo");
    CHECK(s_undo_track == 1 && s_undo_pat == 0 && s_undo_global == 0,
          "exactly one undo snapshot for a board page");
    CHECK(s_fake_raw[7] == keep, "a UI_CELL_NO_RAND cell never moves");
    CHECK(s_fake_raw[9] == 50.0f && s_fake[9].norm == before[9].norm,
          "an ACTION cell is not walked generically");
    CHECK(s_fake_raw[11] == 50.0f, "an unmapped cell never moves");
    CHECK(s_fake_raw[5] == floorf(s_fake_raw[5] + 0.5f),
          "a DISCRETE cell lands on a whole table step");
    for (int k = 0; k < FAKE_CELLS; k++) {
        CHECK(s_fake_raw[k] >= s_fake[k].min &&
              s_fake_raw[k] <= s_fake[k].max &&
              !isnan(s_fake_raw[k]), "randomized value stays in range");
    }

    /* MUTATE: similar controls, 10-20 % of range. */
    reset_all();
    fake_build();
    for (int k = 0; k < FAKE_CELLS; k++) before[k] = s_fake[k];
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_MOD, 1, 0, -1, 99u,
                                 &s_fake_ops, &undo);
    CHECK(changed == 1, "generic mutate changes the board");
    for (int k = 0; k < FAKE_CELLS; k++) {
        float span = before[k].max - before[k].min;
        float start = before[k].min + before[k].norm * span;
        float moved = fabsf(s_fake_raw[k] - start) / span;

        if (!before[k].mapped || (before[k].flags & UI_CELL_NO_RAND) ||
            before[k].kind == UI_CELL_ACTION)
            continue;
        if (before[k].kind == UI_CELL_DISCRETE)
            CHECK(fabsf(s_fake_raw[k] - start) <= 1.001f,
                  "mutate moves a selector one step at most");
        else
            CHECK(moved <= 0.2001f, "mutate stays within 20 % of the range");
    }

    /* Determinism: the same seed and the same start draw the same board. */
    reset_all();
    fake_build();
    for (int k = 0; k < FAKE_CELLS; k++) before[k] = s_fake[k];
    (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_MOD, 0, 0, -1, 777u,
                             &s_fake_ops, &undo);
    {
        float first[FAKE_CELLS];

        for (int k = 0; k < FAKE_CELLS; k++) first[k] = s_fake_raw[k];
        reset_all();
        fake_build();
        (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_MOD, 0, 0, -1, 777u,
                                 &s_fake_ops, &undo);
        for (int k = 0; k < FAKE_CELLS; k++)
            CHECK(first[k] == s_fake_raw[k],
                  "the same seed draws the same board");
    }

    /* A different seed draws a different board (overwhelmingly likely). */
    reset_all();
    fake_build();
    (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_MOD, 0, 0, -1, 778u,
                             &s_fake_ops, &undo);
    {
        int diff = 0;

        for (int k = 0; k < FAKE_CELLS; k++) {
            float span = s_fake[k].max - s_fake[k].min;
            float start = s_fake[k].min + before[k].norm * span;

            if (fabsf(s_fake_raw[k] - start) > 1.0f) diff++;
        }
        CHECK(diff > 0, "a different seed draws a different board");
    }
}

/* -------------------------------------------------------------- FILTER --- */

static void test_filter(void)
{
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    float start[DSP_FILTER_PARAMS];
    int changed;

    reset_all();
    memcpy(start, proj_get()->filter[0].v, sizeof start);
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_FILTER, 0, 0, -1, 4242u,
                                 &(ui_rand_ops_t){ ui_filter_knob_map,
                                                   filter_turn, test_undo_pat,
                                                   test_undo_track,
                                                   test_undo_global, NULL, NULL },
                                 &undo);
    CHECK(changed == 1 && undo == UI_RAND_UNDO_TRACK,
          "FILTER randomize changes the fifteen cells");
    CHECK(s_undo_track == 1, "FILTER randomize pushes one TRACK undo");
    for (int i = 0; i < DSP_FILTER_PARAMS; i++) {
        float lo = (i == DSP_FILTER_PITCH) ? -24.0f
                 : (i == DSP_FILTER_DECAY) ? -100.0f : 0.0f;
        float hi = (i == DSP_FILTER_PITCH) ? 36.0f : 100.0f;
        float v = proj_get()->filter[0].v[i];

        CHECK(!isnan(v) && v >= lo - 0.0005f && v <= hi + 0.0005f,
              "FILTER value stays in range");
    }
    CHECK(proj_get()->filter[0].v[DSP_FILTER_RESON] <= 80.0f,
          "FILTER resonance stays under the cue limit");
    CHECK(proj_get()->filter[0].v[DSP_FILTER_AP_RES] <= 80.0f,
          "FILTER AP resonance stays under the cue limit");
    CHECK(proj_get()->filter[0].v[DSP_FILTER_DRIVE] <= 85.0f &&
          proj_get()->filter[0].v[DSP_FILTER_COMB_MIX] <= 85.0f &&
          proj_get()->filter[0].v[DSP_FILTER_PM] <= 70.0f,
          "FILTER drive/comb/PM stay under their musical caps");
    CHECK(proj_get()->filter[0].v[DSP_FILTER_DECAY] >= -80.0f &&
          proj_get()->filter[0].v[DSP_FILTER_DECAY] <= 80.0f,
          "FILTER comb feedback never runs away");
    CHECK(proj_get()->filter[0].v[DSP_FILTER_ROUTE] == floorf(proj_get()->filter[0].v[DSP_FILTER_ROUTE] + 0.5f),
          "FILTER ROUTE stays a valid mode");

    /* MUTATE on the continuous cells is within 20 % of the range. */
    reset_all();
    memcpy(start, proj_get()->filter[0].v, sizeof start);
    (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_FILTER, 1, 0, -1, 4243u,
                             &(ui_rand_ops_t){ ui_filter_knob_map, filter_turn,
                                               test_undo_pat,
                                               test_undo_track,
                                               test_undo_global, NULL, NULL },
                             &undo);
    for (int i = 0; i < DSP_FILTER_PARAMS; i++) {
        float span = (i == DSP_FILTER_PITCH) ? 60.0f
                   : (i == DSP_FILTER_DECAY) ? 200.0f : 100.0f;

        if (i == DSP_FILTER_ROUTE) continue;
        CHECK(fabsf(proj_get()->filter[0].v[i] - start[i]) <= 0.2001f * span + 0.05f,
              "FILTER mutate stays within 20 % of the range");
    }

    /* Undo restores the page. */
    reset_all();
    memcpy(start, proj_get()->filter[0].v, sizeof start);
    (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_FILTER, 0, 0, -1, 4244u,
                             &(ui_rand_ops_t){ ui_filter_knob_map, filter_turn,
                                               test_undo_pat,
                                               test_undo_track,
                                               test_undo_global, NULL, NULL },
                             &undo);
    CHECK(composer_undo_count() == 1, "FILTER randomize is one undo step");
    {
        int tr = -1;
        char lbl[24];

        CHECK(composer_undo_apply(proj_get(), &tr, lbl, sizeof lbl) == 1,
              "FILTER undo applies");
        for (int i = 0; i < DSP_FILTER_PARAMS; i++)
            CHECK(proj_get()->filter[0].v[i] == start[i],
                  "undo restores the FILTER page");
    }
}

/* ----------------------------------------------------------------- MIX --- */

static void test_mix(void)
{
    proj_project_t *p = proj_get();
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    float vol;
    uint8_t muted;
    int changed;

    reset_all();
    p->track[0].level = 0.42f;
    p->track[0].muted = 1;
    s_st.mix_mute_mask = 0x0005u;
    vol = p->track[0].level;
    muted = p->track[0].muted;
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_MIX, 0, 0, -1, 31337u,
                                 &(ui_rand_ops_t){ ui_mix_knob_map, mix_turn,
                                                   test_undo_pat,
                                                   test_undo_track,
                                                   test_undo_global, NULL, NULL },
                                 &undo);
    CHECK(changed == 1, "MIX randomize changes the three live cells");
    CHECK(p->track[0].level == vol && p->track[0].muted == muted &&
          s_st.mix_mute_mask == 0x0005u,
          "MIX never touches volume, mute or solo");
    CHECK(p->track[0].send_a >= 0.0f && p->track[0].send_a <= 1.0f &&
          p->track[0].send_b >= 0.0f && p->track[0].send_b <= 1.0f &&
          p->track[0].pan >= -1.0f && p->track[0].pan <= 1.0f,
          "MIX sends and pan stay in range");

    /* MUTATE moves sends by at most 20 % of 0..1 and pan by 20 % of -1..1. */
    reset_all();
    {
        float sa = p->track[0].send_a;
        float sb = p->track[0].send_b;
        float pan = p->track[0].pan;

        (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_MIX, 1, 0, -1, 31338u,
                                 &(ui_rand_ops_t){ ui_mix_knob_map, mix_turn,
                                                   test_undo_pat,
                                                   test_undo_track,
                                                   test_undo_global, NULL, NULL },
                                 &undo);
        CHECK(fabsf(p->track[0].send_a - sa) <= 0.2001f &&
              fabsf(p->track[0].send_b - sb) <= 0.2001f &&
              fabsf(p->track[0].pan - pan) <= 0.4001f,
              "MIX mutate stays within about 20 % of each range");
    }
    CHECK(s_undo_track == 1, "MIX pushes one TRACK undo");
}

/* --------------------------------------------------------------- SOUND --- */

static void fm_track(void)
{
    proj_project_t *p = proj_get();
    proj_track_t *tr = &p->track[0];

    tr->engine = (uint8_t)engine_type_find("fm");
    tr->type = tr->engine;
    tr->param_count = 0;
    ui_sound_enter(&s_c);
    s_c.page = 1;                 /* the FM core board */
}

static float fm_param(int id)
{
    return proj_get()->track[0].param[id];
}

static void test_sound(void)
{
    proj_project_t *p = proj_get();
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    const engine_vtable_t *vt = engine_type(engine_type_find("fm"));
    int type = engine_type_find("fm");
    int level_ids[4];
    int changed;

    reset_all();
    fm_track();
    for (int i = 0; i < 4; i++)
        level_ids[i] = engine_ui_param_id(type, i == 0 ? "level1" :
                                             i == 1 ? "level2" :
                                             i == 2 ? "level3" : "level4");
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_SOUND, 0, 0, -1, 9001u,
                                 &(ui_rand_ops_t){ sound_map, sound_turn,
                                                   test_undo_pat,
                                                   test_undo_track,
                                                   test_undo_global, NULL, NULL },
                                 &undo);
    CHECK(changed == 1 && undo == UI_RAND_UNDO_TRACK,
          "SOUND core page randomizes through the engine parameter path");
    CHECK(s_undo_track == 1, "SOUND pushes one TRACK undo");
    for (int i = 0; i < (int)vt->param_count; i++) {
        const engine_param_info_t *pi = &vt->param_info[i];
        float v = fm_param(pi->id);

        CHECK(v >= pi->min - 0.0005f && v <= pi->max + 0.0005f &&
              !isnan(v), "FM parameter randomizes inside the engine table");
    }
    for (int i = 0; i < 4; i++)
        CHECK(level_ids[i] < 0 || fm_param(level_ids[i]) >= 0.25f,
              "SOUND randomize keeps an audible carrier level");

    /* Determinism for the same seed. */
    reset_all();
    fm_track();
    (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_SOUND, 0, 0, -1, 9002u,
                             &(ui_rand_ops_t){ sound_map, sound_turn,
                                               test_undo_pat, test_undo_track,
                                               test_undo_global, NULL, NULL }, &undo);
    {
        float first[PROJ_PARAMS];
        int n = (int)p->track[0].param_count;

        for (int i = 0; i < PROJ_PARAMS; i++) first[i] = p->track[0].param[i];
        reset_all();
        fm_track();
        (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_SOUND, 0, 0, -1, 9002u,
                                 &(ui_rand_ops_t){ sound_map, sound_turn,
                                                   test_undo_pat,
                                                   test_undo_track,
                                                   test_undo_global, NULL, NULL },
                                 &undo);
        for (int i = 0; i < n && i < PROJ_PARAMS; i++)
            CHECK(first[i] == p->track[0].param[i],
                  "SOUND is deterministic for the same seed");
    }

    /* MUTATE is a small nudge of the shown cells. */
    reset_all();
    fm_track();
    {
        float start[PROJ_PARAMS];
        int n = (int)p->track[0].param_count;

        for (int i = 0; i < PROJ_PARAMS; i++) start[i] = p->track[0].param[i];
        (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_SOUND, 1, 0, -1, 9003u,
                                 &(ui_rand_ops_t){ sound_map, sound_turn,
                                                   test_undo_pat,
                                                   test_undo_track,
                                                   test_undo_global, NULL, NULL },
                                 &undo);
        for (int i = 0; i < (int)vt->param_count && i < n; i++) {
            const engine_param_info_t *pi = &vt->param_info[i];
            float span = pi->max - pi->min;

            if (pi->kind == ENGINE_PARAM_DISCRETE) continue;
            CHECK(fabsf(fm_param(pi->id) - start[pi->id]) <= 0.2001f * span +
                  0.0005f, "SOUND mutate stays within 20 % of the range");
        }
    }

    /* The ENV page's RAND action is the engine's own randomizer. */
    reset_all();
    fm_track();
    s_c.page = 2;                /* FM ENVELOPES */
    {
        int before = ui_sound_env_rand_count(0);

        changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_SOUND, 0, 0, -1,
                                     9004u,
                                     &(ui_rand_ops_t){ sound_map, sound_turn,
                                                       test_undo_pat,
                                                       test_undo_track,
                                                       test_undo_global,
                                                       NULL, NULL }, &undo);
        CHECK(changed == 1, "SOUND ENV randomize runs the engine randomizer");
        CHECK(ui_sound_env_rand_count(0) > before,
              "the FM randomizer's draw counter advanced");
        CHECK(undo == UI_RAND_UNDO_TRACK, "SOUND ENV uses one TRACK undo");
    }

    /* Drums: the MODEL is destructive and never moves; new randomize runs the
     * page's own RAND action. */
    reset_all();
    {
        proj_track_t *tr = &p->track[0];
        float model;

        tr->engine = (uint8_t)engine_type_find("drums2");
        tr->type = tr->engine;
        tr->param_count = 0;
        ui_sound_enter(&s_c);
        s_c.page = 1;            /* drum CORE */
        model = tr->param[DRUM_PARAM_MODEL];
        (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_SOUND, 0, 0, -1, 9005u,
                                 &(ui_rand_ops_t){ sound_map, sound_turn,
                                                   test_undo_pat,
                                                   test_undo_track,
                                                   test_undo_global, NULL, NULL },
                                 &undo);
        CHECK(tr->param[DRUM_PARAM_MODEL] == model,
              "drum CORE randomize never changes the MODEL");
        s_c.page = 2;            /* drum DYNAMICS, with RAND */
        ui_sound_enter(&s_c);
        s_c.page = 2;
        model = tr->param[DRUM_PARAM_MODEL];
        {
            float before_all[DRUM_PARAM_COUNT];
            int moved = 0;

            for (int i = 0; i < DRUM_PARAM_COUNT; i++)
                before_all[i] = tr->param[i];
            (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_SOUND, 0, 0, -1,
                                     9006u,
                                     &(ui_rand_ops_t){ sound_map, sound_turn,
                                                       test_undo_pat,
                                                       test_undo_track,
                                                       test_undo_global,
                                                       NULL, NULL }, &undo);
            for (int i = 0; i < DRUM_PARAM_COUNT; i++)
                if (tr->param[i] != before_all[i]) moved++;
            CHECK(tr->param[DRUM_PARAM_RAND] == before_all[DRUM_PARAM_RAND],
                  "drum DYNAMICS randomize leaves the RAND seed alone");
            CHECK(tr->param[DRUM_PARAM_MODEL] == model,
                  "drum DYNAMICS randomize keeps the MODEL");
            CHECK(moved > 0,
                  "drum DYNAMICS randomize uses the page's board cells");
        }
    }

    /* START (the engine carousel) is inert. */
    reset_all();
    s_c.page = 0;
    s_undo_track = 0;
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_SOUND, 0, 0, -1, 9007u,
                                 &(ui_rand_ops_t){ sound_map, sound_turn,
                                                   test_undo_pat,
                                                   test_undo_track,
                                                   test_undo_global, NULL, NULL },
                                 &undo);
    CHECK(changed == 0 && s_undo_track == 0 && s_undo_pat == 0,
          "SOUND START is inert");
}

/* ---------------------------------------------------------------- STEP --- */

static proj_pattern_t *step_pat(void)
{
    return proj_pattern(proj_get(), 0, (int)proj_get()->track[0].active);
}

static void step_cells(int lock_one)
{
    proj_project_t *p = proj_get();
    proj_pattern_t *pat = step_pat();
    int placed = 0;

    p->track[0].ugen.source = GEN_SRC_STEP;
    p->track[0].ugen.root = 60;
    p->track[0].ugen.scale = 0;
    step_lane_init();
    step_lane_enter(0, pat);
    for (int lane = 0; lane < 4 && placed < 8; lane++) {
        for (int step = 0; step < 8 && placed < 8; step += 2) {
            step_lane_cell_t *c = step_lane_cell(0, lane, step);

            if (!c) continue;
            memset(c, 0, sizeof *c);
            c->on = 1;
            c->v[STEP_PARAM_NOTE] = (int16_t)(60 + lane * 2 + step);
            c->v[STEP_PARAM_VEL] = 95;
            c->v[STEP_PARAM_LEN] = 60;
            c->v[STEP_PARAM_CHANCE] = 80;
            c->lock = (lock_one && lane == 0 && step == 0)
                      ? STEP_LANE_USER_LOCK : 0;
            placed++;
        }
    }
    step_lane_gen_commit(0, pat, 0);
}

static int pattern_differs(const proj_pattern_t *a, const proj_pattern_t *b)
{
    return memcmp(&a->lanes, &b->lanes, sizeof a->lanes) != 0;
}

static const ui_rand_ops_t s_step_ops = {
    NULL, NULL, test_undo_pat, test_undo_track, test_undo_global, NULL, NULL
};

static void test_step(void)
{
    proj_project_t *p = proj_get();
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    proj_pattern_t before;
    int locked_note;
    int changed;

    reset_all();
    s_c.page = 0;
    step_cells(1);
    before = *step_pat();
    locked_note = step_lane_cell(0, 0, 0)->v[STEP_PARAM_NOTE];

    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_STEP, 0, 0, -1, 2001u,
                                 &s_step_ops, &undo);
    CHECK(changed == 1 && undo == UI_RAND_UNDO_PATTERN,
          "STEP randomize changes the active page and asks for a PATTERN undo");
    CHECK(s_undo_pat == 1 && s_undo_track == 0,
          "STEP pushes one PATTERN undo");
    CHECK(step_lane_cell(0, 0, 0)->v[STEP_PARAM_NOTE] == locked_note,
          "STEP randomize leaves a locked cell alone");
    CHECK(pattern_differs(&before, step_pat()),
          "STEP randomize writes the pattern mirror");
    {
        int off_page = 1;

        for (int lane = 0; lane < 4; lane++)
            for (int step = 16; step < 32; step++) {
                const step_lane_cell_t *c = step_lane_cell(0, lane, step);

                if (c && c->on) off_page = 0;
            }
        CHECK(off_page, "STEP randomize only touches the active 16-step page");
    }

    /* Determinism: the same seed on the same start gives the same page. */
    step_cells(1);
    (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_STEP, 0, 0, -1, 2002u,
                             &s_step_ops, &undo);
    {
        proj_pattern_t a = *step_pat();

        step_cells(1);
        (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_STEP, 0, 0, -1, 2002u,
                                 &s_step_ops, &undo);
        CHECK(memcmp(&a.lanes, &step_pat()->lanes, sizeof a.lanes) == 0,
              "STEP randomize is deterministic for the same seed");
    }

    /* MUTATE: about 19 % of the unlocked ON cells, locked cell untouched. */
    step_cells(1);
    before = *step_pat();
    locked_note = step_lane_cell(0, 0, 0)->v[STEP_PARAM_NOTE];
    {
        int16_t start_note[GEN_LANES][STEP_PAGE_STEPS];

        for (int lane = 0; lane < GEN_LANES; lane++)
            for (int step = 0; step < STEP_PAGE_STEPS; step++)
                start_note[lane][step] =
                    step_lane_cell(0, lane, step)->v[STEP_PARAM_NOTE];
        changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_STEP, 1, 0, -1, 2003u,
                                     &s_step_ops, &undo);
        CHECK(changed == 1, "STEP mutate perturbs the page");
        CHECK(step_lane_cell(0, 0, 0)->v[STEP_PARAM_NOTE] == locked_note,
              "STEP mutate leaves locked cells alone");
        {
            int on = 0, diff = 0;

            for (int lane = 0; lane < GEN_LANES; lane++)
                for (int step = 0; step < STEP_PAGE_STEPS; step++) {
                    step_lane_cell_t *c = step_lane_cell(0, lane, step);

                    if (!c) continue;
                    if (c->on && c->lock == 0) on++;
                    if (c->v[STEP_PARAM_NOTE] != start_note[lane][step]) diff++;
                }
            CHECK(diff > 0 && diff <= (on * 19 + 99) / 100,
                  "STEP mutate touches about 19 % of the unlocked cells");
        }
    }

    /* GEN source: the existing musical patch randomizer and mutate. */
    reset_all();
    p->track[0].ugen.source = GEN_SRC_EUCLID;
    p->track[0].ugen.root = 57;
    p->track[0].ugen.scale = SEQ_UGEN_SCALE_CHROMATIC;
    {
        uint8_t root = p->track[0].ugen.root;
        uint8_t scale = p->track[0].ugen.scale;
        uint8_t source = p->track[0].ugen.source;

        changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_STEP, 0, 0, -1, 2004u,
                                     &s_step_ops, &undo);
        CHECK(changed == 1 && p->track[0].ugen.source != GEN_SRC_STEP,
              "GEN randomize picks a generator");
        CHECK(p->track[0].ugen.root == root && p->track[0].ugen.scale == scale,
              "GEN randomize keeps root and scale");
        changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_STEP, 1, 0, -1, 2005u,
                                     &s_step_ops, &undo);
        CHECK(changed == 1 && p->track[0].ugen.source != GEN_SRC_STEP &&
              p->track[0].ugen.source < GEN_SRC_COUNT,
              "GEN mutate keeps a valid generator");
        (void)source;
    }
}

/* --------------------------------------------------------------- AUTOM --- */

static int autom_lane(void)
{
    proj_pattern_t *pat = step_pat();

    return proj_lane_add(pat, PROJ_DEST_LEVEL, 0);
}

static void test_autom(void)
{
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    proj_pattern_t before;
    proj_lane_t *ln;
    int lane, changed;

    reset_all();
    s_c.page = 0;
    lane = autom_lane();
    CHECK(lane >= 0, "AUTOM lane added");
    ln = proj_lane_get(step_pat(), lane);
    (void)proj_lane_event_add(ln, 0, 0.2f);
    (void)proj_lane_event_add(ln, 24, 0.8f);
    ln->kind = PROJ_DEST_SEND_A;
    ln->addr = 0;
    before = *step_pat();
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_AUTOM, 0, 0, lane, 5001u,
                                 &s_step_ops, &undo);
    CHECK(changed == 1 && undo == UI_RAND_UNDO_PATTERN,
          "AUTOM randomize rewrites the selected lane");
    CHECK(ln->kind == PROJ_DEST_SEND_A && ln->addr == 0,
          "AUTOM randomize keeps the lane's destination");
    CHECK(ln->count > 0 && ln->ev[0].value >= 0.15f &&
          ln->ev[0].value <= 0.85f,
          "AUTOM randomize stays in the musical value band");
    for (int i = 0; i < (int)ln->count; i++)
        CHECK(ln->ev[i].value >= 0.0f && ln->ev[i].value <= 1.0f &&
              !isnan(ln->ev[i].value), "AUTOM event value valid");

    /* Determinism from the same start. */
    {
        proj_pattern_t a;
        proj_lane_t la;

        reset_all();
        lane = autom_lane();
        ln = proj_lane_get(step_pat(), lane);
        (void)proj_lane_event_add(ln, 0, 0.2f);
        (void)proj_lane_event_add(ln, 24, 0.8f);
        (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_AUTOM, 0, 0, lane, 5002u,
                                 &s_step_ops, &undo);
        a = *step_pat();
        la = *ln;
        reset_all();
        lane = autom_lane();
        ln = proj_lane_get(step_pat(), lane);
        (void)proj_lane_event_add(ln, 0, 0.2f);
        (void)proj_lane_event_add(ln, 24, 0.8f);
        (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_AUTOM, 0, 0, lane, 5002u,
                                 &s_step_ops, &undo);
        CHECK(la.count == ln->count && la.ev[0].value == ln->ev[0].value &&
              memcmp(&a.lanes, &step_pat()->lanes, sizeof a.lanes) == 0,
              "AUTOM randomize is deterministic for the same seed");
    }

    /* MUTATE nudges the events by 10-20 %. */
    reset_all();
    lane = autom_lane();
    ln = proj_lane_get(step_pat(), lane);
    (void)proj_lane_event_add(ln, 0, 0.50f);
    (void)proj_lane_event_add(ln, 24, 0.50f);
    before = *step_pat();
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_AUTOM, 1, 0, lane, 5003u,
                                 &s_step_ops, &undo);
    CHECK(changed == 1 && ln->count == 2,
          "AUTOM mutate perturbs the existing events");
    for (int i = 0; i < (int)ln->count; i++)
        CHECK(fabsf(ln->ev[i].value - 0.50f) <= 0.2001f,
              "AUTOM mutate stays within 20 % of the lane's range");

    /* Undo restores the lane events. */
    {
        int tr = -1;
        char lbl[24];

        CHECK(composer_undo_count() >= 1, "AUTOM pushed an undo step");
        CHECK(composer_undo_apply(proj_get(), &tr, lbl, sizeof lbl) == 1,
              "AUTOM undo applies");
        {
            proj_lane_t *restored = proj_lane_get(step_pat(), lane);
            const proj_lane_t *was = &before.lane[lane];

            CHECK(restored && restored->count == was->count &&
                  restored->ev[0].value == was->ev[0].value,
                  "undo restores the AUTOM lane");
        }
    }

    /* A pattern with no lane anywhere is a no-op. */
    reset_all();
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_AUTOM, 0, 0, 0, 5004u,
                                 &s_step_ops, &undo);
    CHECK(changed == 0 && s_undo_pat == 0,
          "AUTOM without a lane is inert");
}

/* ------------------------------------------------------------------ FX --- */

static void open_fx_board(ui_ctx_t *c, int board)
{
    int root = board == UI_FX_BOARD_DUCKER ? 1
             : board == UI_FX_BOARD_REVERB ? 2
             : board == UI_FX_BOARD_DELAY ? 3 : 0;

    ui_fxpage_enter(c);
    ui_fxpage_encoder(c, (root - ui_fxpage_root() + 4) % 4);
    ui_fxpage_button(c, UI_BTN_ENC, true);
    ui_fxpage_button(c, UI_BTN_ENC, false);
}

static void test_fx(void)
{
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    int changed;

    /* DELAY: feedback is capped, the carousel is untouched. */
    reset_all();
    open_fx_board(&s_c, UI_FX_BOARD_DELAY);
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_FX, 0, 0, -1, 6101u,
                                 &(ui_rand_ops_t){ ui_fxpage_knob_map, fx_turn,
                                                   test_undo_pat,
                                                   test_undo_track,
                                                   test_undo_global, NULL, NULL },
                                 &undo);
    CHECK(changed == 1, "FX DELAY randomize changes the board");
    CHECK(undo == UI_RAND_UNDO_GLOBAL,
          "the global DELAY board takes a GLOBAL undo");
    CHECK(ui_fxpage_level() == 2 &&
          ui_fxpage_active_board() == UI_FX_BOARD_DELAY,
          "FX randomize never moves the carousel selection");
    CHECK(ui_fxpage_param(UI_FX_BOARD_DELAY, 2) <= 75.0f,
          "delay FDBK is clamped below runaway");
    for (int i = 0; i < 15; i++) {
        float v = ui_fxpage_param(UI_FX_BOARD_DELAY, i);

        CHECK(!isnan(v) && v >= 0.0f, "FX value valid");
    }
    CHECK(s_fx_sets > 0, "FX randomize reaches the real FX command sink");

    /* DUCKER is a track insert: TRACK undo. */
    reset_all();
    open_fx_board(&s_c, UI_FX_BOARD_DUCKER);
    (void)ui_randomize_apply(&s_c, UI_RAND_PAGE_FX, 0, 0, -1, 6102u,
                             &(ui_rand_ops_t){ ui_fxpage_knob_map, fx_turn,
                                               test_undo_pat,
                                               test_undo_track,
                                               test_undo_global, NULL, NULL },
                             &undo);
    CHECK(undo == UI_RAND_UNDO_TRACK,
          "the per-track DUCKER board takes a TRACK undo");

    /* The carousel levels expose no board cells: inert. */
    reset_all();
    ui_fxpage_enter(&s_c);
    s_undo_track = s_undo_global = 0;
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_FX, 0, 0, -1, 6103u,
                                 &(ui_rand_ops_t){ ui_fxpage_knob_map, fx_turn,
                                                   test_undo_pat,
                                                   test_undo_track,
                                                   test_undo_global, NULL, NULL },
                                 &undo);
    CHECK(changed == 0 && s_undo_track == 0 && s_undo_global == 0,
          "the FX carousel itself is inert");
}

/* -------------------------------------------------------------- MOD pins --- */

static void test_mod_pins(void)
{
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    mod_pin_t pins[MOD_PINS_PER_TRACK];
    mod_pin_t before[MOD_PINS_PER_TRACK];
    int changed;

    reset_all();
    mod_init(44100.0f, 1u);
    CHECK(mod_pin_set(0, 0, MOD_SRC_L1, MOD_DEST_MIX_BASE + 0u, 40) >= 0,
          "MOD pin installed");
    CHECK(mod_pin_set(0, 1, MOD_SRC_L2, MOD_DEST_MIX_BASE + 1u, -20) >= 0,
          "second MOD pin installed");
    CHECK(mod_pins_copy(0, pins) == 0, "MOD pins readable");
    memcpy(before, pins, sizeof before);

    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_MOD_MATRIX, 0, 0, -1,
                                 7101u, &s_ops, &undo);
    CHECK(changed == 1 && undo == UI_RAND_UNDO_TRACK,
          "MOD matrix randomize moves existing pin depths");
    CHECK(mod_pins_copy(0, pins) == 0, "MOD pins readable after randomize");
    CHECK(pins[0].src == before[0].src && pins[0].dest == before[0].dest &&
          pins[1].src == before[1].src && pins[1].dest == before[1].dest,
          "MOD randomize never changes a pin's source/destination");
    CHECK(pins[0].depth >= -100 && pins[0].depth <= 100 &&
          pins[1].depth >= -100 && pins[1].depth <= 100,
          "MOD depth stays in range");
    CHECK(pins[2].src == MOD_SRC_NONE && pins[2].dest == MOD_DEST_NONE,
          "MOD randomize never creates a pin");

    /* MUTATE: within 20 of the old depth, one undo step. */
    memcpy(before, pins, sizeof before);
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_MOD_MATRIX, 1, 0, -1,
                                 7102u, &s_ops, &undo);
    CHECK(changed == 1, "MOD matrix mutate moves the depths");
    CHECK(mod_pins_copy(0, pins) == 0, "MOD pins readable after mutate");
    for (int i = 0; i < 2; i++)
        CHECK(abs((int)pins[i].depth - (int)before[i].depth) <= 20,
              "MOD mutate stays within 20 steps of the start depth");

    /* No pins: no-op, no undo. */
    reset_all();
    mod_init(44100.0f, 1u);
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_MOD_MATRIX, 0, 0, -1,
                                 7103u, &s_ops, &undo);
    CHECK(changed == 0 && s_undo_track == 0,
          "an empty MOD matrix is inert");
}

/* ------------------------------------------- MOD KNOBS page (join test) --- */

/* The command sink the frame installs (ui_mod.c writes only through it). */
static int join_mod_sink(void *user, int track, int kind, int index,
                         int a, int b, float value)
{
    (void)user;
    return mod_cmd_apply(track, kind, index, a, b, value) == MOD_OK ? 0 : -1;
}

static int join_mod_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    return ui_mod_knob_map(c, shift, out);
}

static int join_mod_turn(ui_ctx_t *c, int k, int d, int sh)
{
    return ui_mod_knob(c, k, d, sh);
}

/* PATTERNS on the MOD KNOBS page must walk the board a hand turns: the
 * focused pin's DEPTH/CURVE/POLARITY plus the shown source's parameters.
 * It never creates or deletes a pin. */
static void test_mod_knobs_join(void)
{
    static const ui_rand_ops_t ops = {
        join_mod_map, join_mod_turn, test_undo_pat, test_undo_track,
        test_undo_global, NULL, NULL
    };
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    ui_ctx_t mc;
    mod_pin_t pins[MOD_PINS_PER_TRACK];
    modv_view_t v;
    int changed, slots, depth;

    reset_all();
    mod_init(44100.0f, 1u);
    mod_view_set_sink(join_mod_sink, NULL);
    CHECK(mod_pin_set(0, 0, MOD_SRC_L1, MOD_DEST_MIX_BASE + 0u, 40) >= 0,
          "join: MOD pin installed");
    memset(&mc, 0, sizeof mc);
    mc.p = proj_get();
    mc.track = 0;
    mc.theme = ui_theme_bigtype();
    ui_mod_enter(&mc);
    ui_mod_button(&mc, UI_BTN_PAGE_DOWN, true);
    CHECK(ui_mod_page() == UI_MOD_PAGE_KNOBS, "join: MOD KNOBS open");
    mod_view_read(0, &v);
    slots = (int)v.vm.npins[0];
    CHECK(mod_pins_copy(0, pins) == 0, "join: pins readable");
    depth = (int)pins[0].depth;

    changed = ui_randomize_apply(&mc, UI_RAND_PAGE_MOD, 0, 0, -1, 8101u,
                                 &ops, &undo);
    CHECK(changed == 1 && undo == UI_RAND_UNDO_TRACK,
          "join: MOD KNOBS randomize walks the real board");
    mod_view_read(0, &v);
    CHECK((int)v.vm.npins[0] == slots, "join: KNOBS randomize adds no pin");
    CHECK(mod_pins_copy(0, pins) == 0, "join: pins readable after randomize");
    CHECK(pins[0].src == MOD_SRC_L1 && pins[0].dest == MOD_DEST_MIX_BASE,
          "join: the focused pin keeps source and destination");
    CHECK((int)pins[0].depth != depth, "join: the focused pin depth moved");
    CHECK(pins[0].depth >= -100 && pins[0].depth <= 100,
          "join: depth stays in range");

    /* MUTATE moves the same cells and still never creates a pin. */
    depth = (int)pins[0].depth;
    changed = ui_randomize_apply(&mc, UI_RAND_PAGE_MOD, 1, 0, -1, 8102u,
                                 &ops, &undo);
    CHECK(changed == 1, "join: MOD KNOBS mutate edits");
    mod_view_read(0, &v);
    CHECK((int)v.vm.npins[0] == slots, "join: KNOBS mutate adds no pin");
    CHECK(mod_pins_copy(0, pins) == 0, "join: pins readable after mutate");
    CHECK(abs((int)pins[0].depth - depth) <= 40,
          "join: mutate stays inside 20 % of the depth range");

    /* Back on MATRIX, only depths move (the pin set is untouched). */
    ui_mod_button(&mc, UI_BTN_PAGE_UP, true);
    CHECK(ui_mod_page() == UI_MOD_PAGE_MATRIX, "join: BACK to MATRIX");
    changed = ui_randomize_apply(&mc, UI_RAND_PAGE_MOD_MATRIX, 0, 0, -1,
                                 8103u, &ops, &undo);
    CHECK(changed == 1, "join: MATRIX randomize edits existing pins");
    mod_view_read(0, &v);
    CHECK((int)v.vm.npins[0] == slots, "join: MATRIX randomize adds no pin");

    /* One FILL restores the KNOBS edit: the TRACK snapshot carries pins. */
    CHECK(composer_undo_count() > 0, "join: a MOD edit is undoable");
}

/* ---------------------------------------- GEN randomize / mutate (join) --- */

static int on_count(const proj_pattern_t *pat)
{
    int lane, step, n = 0;

    for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
        for (step = 0; step < (int)pat->lanes.steps; step++) {
            const seq_lane_step_t *c =
                seq_lane_cell_const(&pat->lanes, lane, step);

            if (c && (c->flags & SEQ_LANE_FLAG_ON)) n++;
        }
    return n;
}

static void test_gen_join(void)
{
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    proj_project_t *p = proj_get();
    proj_pattern_t *pat;
    uint32_t seed0, key_seed;
    int root0, scale0, changed, lane, step;

    reset_all();
    mod_init(44100.0f, 1u);
    p->scale_root = 2;
    p->scale_type = 1;
    p->track[0].ugen.source = GEN_SRC_EUCLID;
    p->track[0].ugen.root = 24;         /* C1: the state's minimum root */
    p->track[0].ugen.scale = SEQ_UGEN_SCALE_CHROMATIC;
    p->track[0].ugen.seed = 321u;
    p->track[0].ugen.oct_range = 2;
    pat = proj_pattern(p, 0, (int)p->track[0].active);
    CHECK(pat != NULL, "join: GEN pattern exists");
    pat->lanes.steps = 16;
    pat->lanes.zoom = SEQ_LANE_ZOOM_16;
    (void)gen_board_fill(0, pat, 0, GEN_FILL_COMMIT, NULL, NULL);
    CHECK(on_count(pat) > 0, "join: the generator track starts with notes");
    root0 = (int)p->track[0].ugen.root;
    scale0 = (int)p->track[0].ugen.scale;
    seed0 = p->track[0].ugen.seed;

    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_STEP, 0, 0, -1, 9001u,
                                 &s_ops, &undo);
    CHECK(changed == 1 && undo == UI_RAND_UNDO_PATTERN,
          "join: GEN RANDOMIZE edits the generator track");
    CHECK((int)p->track[0].ugen.root == root0 &&
          (int)p->track[0].ugen.scale == scale0,
          "join: RANDOMIZE keeps Root and Scale");
    CHECK(p->track[0].ugen.seed <= SEQ_UGEN_SEED_MAX,
          "join: RANDOMIZE leaves a SEED the knob can show (0..999)");
    CHECK(p->track[0].ugen.source != 0, "join: RANDOMIZE picks a generator");
    /* The core reports the number of cells it restamped; page_step only
     * succeeds when that is positive. */
    CHECK(changed == 1, "join: RANDOMIZE restamps the unlocked cells");

    /* MUTATE: perturb unlocked steps, advance SEED by one, keep root/scale. */
    seed0 = p->track[0].ugen.seed;
    lane = 0;
    step = 0;
    {
        seq_lane_step_t *c = seq_lane_cell(&pat->lanes, lane, step);

        seq_ugen_set_lock(p, 0, (int)p->track[0].active, lane, step, 1);
        if (c) c->flags |= SEQ_LANE_FLAG_LOCKED;
    }
    changed = ui_randomize_apply(&s_c, UI_RAND_PAGE_STEP, 1, 0, -1, 9002u,
                                 &s_ops, &undo);
    CHECK(changed == 1, "join: GEN MUTATE edits unlocked steps");
    CHECK(p->track[0].ugen.seed == (seed0 + 1u) % (SEQ_UGEN_SEED_MAX + 1u),
          "join: MUTATE advances the SEED by one");
    CHECK((int)p->track[0].ugen.root == root0 &&
          (int)p->track[0].ugen.scale == scale0,
          "join: MUTATE keeps Root and Scale");
    {
        const seq_lane_step_t *c =
            seq_lane_cell_const(&pat->lanes, lane, step);

        CHECK(c && (c->flags & SEQ_LANE_FLAG_LOCKED),
              "join: MUTATE leaves a locked cell locked");
    }
    (void)key_seed;
}

/* ----------------------------------------------------------- inert pages --- */

static void test_inert(void)
{
    ui_rand_page_t pages[] = {
        UI_RAND_PAGE_SETTINGS, UI_RAND_PAGE_SESSION, UI_RAND_PAGE_PROJECT,
        UI_RAND_PAGE_NONE
    };
    ui_rand_undo_t undo;

    for (unsigned i = 0; i < sizeof pages / sizeof pages[0]; i++) {
        reset_all();
        undo = UI_RAND_UNDO_TRACK;
        CHECK(ui_randomize_apply(&s_c, pages[i], 0, 0, -1, 1u, &s_ops,
                                 &undo) == 0,
              "settings/session/project pages ignore RANDOMIZE");
        CHECK(undo == UI_RAND_UNDO_NONE && s_undo_pat == 0 &&
              s_undo_track == 0 && s_undo_global == 0,
              "an inert page pushes no undo and shows no toast");
        CHECK(ui_randomize_apply(&s_c, pages[i], 1, 0, -1, 1u, &s_ops,
                                 &undo) == 0,
              "settings/session/project pages ignore MUTATE");
    }

    /* The frame's fixed cells carry the opt-out flag. */
    reset_all();
    {
        ui_knob_slot_t slots[15];
        ui_frame_knob_fill(&s_c, 0, slots);
        CHECK((slots[0].flags & UI_CELL_NO_RAND) != 0 &&
              (slots[5].flags & UI_CELL_NO_RAND) != 0,
              "master volume and tempo are opt-out cells");
    }
}

int main(void)
{
    reset_all();
    test_generic();
    test_filter();
    test_mix();
    test_sound();
    test_step();
    test_autom();
    test_fx();
    test_mod_pins();
    test_mod_knobs_join();
    test_gen_join();
    test_inert();

    printf("test_randomize: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
