/* The sample engine's two SOUND knob boards: PLAY & CHOP (page 3) and
 * SHAPE & ENV (page 4), two full 3x5 pages that own every physical knob
 * (K0 and K5 freed, like the FM/wavetable pages), plus the four-page
 * plan START, RACK, PLAY & CHOP, SHAPE & ENV.  Everything here goes through
 * the real board handler (ui_sound_knob) and the real stored state, so a knob
 * that edits the wrong cell, a target whose values leak into the other
 * target, a SAMPLE cell that lands on an empty tape or a lost K0/K5 fails
 * loudly.
 *
 * The engine-side envelope extension and randomizer may be missing from
 * the engine; this build uses a neutral two-target bridge with
 * the same shape (see the temporary block in ui_sound.c), so this test
 * asserts the pages' own semantics, not the DSP. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_sound.h"
#include "ui_knobs.h"

/* The board steps discrete selectors and also semitone-tuned parameters
 * ("st"), which snap to a musical grid like a stepped control.  Keep the
 * test predicate in step with ui_sound_knob_discrete(). */
static int selector_steps(const engine_param_info_t *pi)
{
    if (!pi) return 0;
    if (pi->kind == ENGINE_PARAM_DISCRETE) return 1;
    return pi->unit && (strcmp(pi->unit, "st") == 0 ||
                        strcmp(pi->unit, "semitone") == 0);
}
#include "frame_nav.h"
#include "engine/engine.h"
#include "engine/engine_ui.h"
#include "engine/env_ext.h"
#include "model/project.h"
#include "model/play.h"
#include "model/sample_lib.h"
#include "model/rack.h"

#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"

static int checks, fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

/* The design doc's two pages, in reading order (sections 2 and 3). */
#define SMP_CELLS 15
#define SMP_TARGETS 2

static const char *const s_play_name[SMP_CELLS] = {
    NULL, NULL, NULL, NULL, NULL,
    "start", "end", "auto_slice", "slice", NULL,
    "sample", "tune", "fine", "level", "reverse"
};

/* The cell labels the board draws (the mockup's short spelling). */
static const char *const s_play_label[SMP_CELLS] = {
    NULL, NULL, NULL, NULL, NULL,
    "START", "END", "CHOP", "SLICE", "VOICES",
    "SAMPLE", "TUNE", "FINE", "LVL", "REV"
};

static const char *const s_loop_name[SMP_CELLS] = {
    NULL, NULL, NULL, NULL, NULL,
    "loop_mode", "loop_start", "loop_end", "loop_xfade", "eco",
    "grain_size", "grain_scan", "grain_spray", "grain_jitter", "grain_shape"
};

static const char *const s_loop_label[SMP_CELLS] = {
    NULL, NULL, NULL, NULL, NULL,
    "LOOP", "L STR", "L END", "XFADE", "ECO",
    "GRAIN", "SCAN", "SPRAY", "JITTER", "SHAPE"
};

static const char *const s_shape_label[SMP_CELLS] = {
    "ATK", "DEC", "SUS", "REL", "TRGT",
    "HOLD", "A SNP", "R SNP", "SCALE", "INVRT",
    "V AMP", "V STR", NULL, "CHOKE", "RAND"
};

/* The engine parameter behind a SHAPE cell, by the design doc's canonical
 * name; NULL for the shared envelope cells (rows 1-2) and the randomizer. */
static const char *const s_shape_param[SMP_CELLS] = {
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL,
    "vel_amp", "vel_start", NULL, "choke", NULL
};

static const char *const s_target_name[SMP_TARGETS] = { "AMP", "PITCH" };

/* The engine's canonical parameter id for a design-doc name. */
static int named_id(int engine, const char *name)
{
    return engine_ui_param_id(engine, name);
}

static void sinks_param(void *u, int t, int id, float v)
{
    (void)u; (void)t; (void)id; (void)v;
}

static void sinks_engine(void *u, int t, int type)
{
    (void)u; (void)t; (void)type;
}

static void sinks_note(void *u, int t, int n, int v, int on)
{
    (void)u; (void)t; (void)n; (void)v; (void)on;
}

static void fresh(ui_ctx_t *c, proj_project_t *p, play_t *pl, int engine)
{
    proj_init(p);
    play_init(pl, p);
    ui_sound_reset();
    ui_sound_set_sinks(sinks_param, sinks_engine, sinks_note, NULL);
    memset(c, 0, sizeof *c);
    c->p = p;
    c->play = pl;
    c->theme = ui_theme_bigtype();
    p->track[0].engine = (uint8_t)engine;
    p->track[0].type = (uint8_t)engine;
    p->track[0].param_count = 0;
    ui_sound_set_engine_chosen(0, 1);
    ui_sound_enter(c);
}

/* ------------------------------------------------------- the fake rack --- */

/* Three loaded tapes through the real rack model: the SAMPLE cell walks the
 * rack's dense slot list (model/rack.h) and never sees a hole. */
static uint8_t s_wav[64];
static uint32_t s_wav_pos;

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

static void build_wav(void)
{
    memset(s_wav, 0, sizeof s_wav);
    memcpy(s_wav, "RIFF", 4);
    put32(s_wav + 4, 36 + 16);
    memcpy(s_wav + 8, "WAVE", 4);
    memcpy(s_wav + 12, "fmt ", 4);
    put32(s_wav + 16, 16);
    put16(s_wav + 20, 1);       /* PCM */
    put16(s_wav + 22, 1);       /* mono */
    put32(s_wav + 24, 44100);
    put32(s_wav + 28, 44100 * 2);
    put16(s_wav + 32, 2);
    put16(s_wav + 34, 16);
    memcpy(s_wav + 36, "data", 4);
    put32(s_wav + 40, 16);
    for (int i = 0; i < 8; i++) put16(s_wav + 44 + i * 2, (uint16_t)(i * 1000));
}

static int libfs_scan(void *user, sample_lib_name_cb cb, void *cb_user)
{
    (void)user;
    cb(cb_user, "KICK.WAV", (uint32_t)sizeof s_wav);
    return 1;
}

static int libfs_open(void *user, const char *name, uint32_t *size)
{
    (void)user;
    (void)name;
    if (!size) return -1;
    s_wav_pos = 0;
    *size = (uint32_t)sizeof s_wav;
    return 0;
}

static int libfs_read(void *user, void *buf, uint32_t len, uint32_t *got)
{
    uint32_t left = (uint32_t)sizeof s_wav - s_wav_pos;

    (void)user;
    if (len > left) len = left;
    memcpy(buf, s_wav + s_wav_pos, len);
    s_wav_pos += len;
    if (got) *got = len;
    return 0;
}

static void libfs_close(void *user) { (void)user; }

/* Load `count` tapes through the rack (the rack is always compact). */
static void load_tapes(int count)
{
    static const sample_lib_fs_t fs = {
        NULL, libfs_scan, libfs_open, libfs_read, libfs_close
    };

    build_wav();
    sample_pool_reset();
    sample_lib_set_fs(&fs);
    sample_lib_reset();
    rack_reset_meta();
    (void)sample_lib_scan();
    for (int slot = 0; slot < count; slot++) {
        CHECK(rack_add("KICK.WAV") == slot,
              "the tape is queued on the next dense slot");
        for (int i = 0; i < 1000 && rack_status() != RACK_IDLE; i++)
            rack_poll();
        CHECK(rack_count() == slot + 1, "the tape lands on the rack");
        CHECK(sample_lib_slot_sample(slot) == slot, "the slot is filled");
        CHECK(rack_slot(slot) != NULL, "the rack slot has its metadata");
    }
    CHECK(rack_count() == count, "the rack holds every tape");
}

/* ------------------------------------------------------- the page plan --- */

/* The plan: START, RACK, PLAY & CHOP, SHAPE & ENV, four pages.  The two knob
 * boards own all fifteen knobs; the rack page owns none (it is encoder and
 * buttons only). */
static void test_plan(int engine)
{
    /* The project is ~8 MB of SDRAM-model state; keep it off the host's
     * 8 MB stack. */
    static proj_project_t p;
    play_t pl;
    ui_ctx_t c;
    int full = engine_ui_param_id(engine, "level") >= 0 &&
               engine_ui_param_id(engine, "slice") >= 0;

    fresh(&c, &p, &pl, engine);
    CHECK(engine_type_find("sample") == engine, "the sample engine is live");
    CHECK(ui_sound_page_count(&c) == 5,
          "sample has START, RACK, PLAY & CHOP, LOOP & GRAIN and SHAPE & ENV");
    CHECK(ui_sound_bank_section(&c, 0) == 7, "bank 0 is the RACK page");
    CHECK(ui_sound_bank_section(&c, 1) == 8, "bank 1 is PLAY & CHOP");
    CHECK(ui_sound_bank_section(&c, 2) == 9, "bank 2 is LOOP & GRAIN");
    CHECK(ui_sound_bank_section(&c, 3) == 10, "bank 3 is SHAPE & ENV");
    CHECK(strcmp(ui_sound_bank_name(&c, 0), "RACK") == 0, "page 2 is RACK");
    CHECK(strcmp(ui_sound_bank_name(&c, 1), "PLAY & CHOP") == 0,
          "page 3 is PLAY & CHOP");
    CHECK(strcmp(ui_sound_bank_name(&c, 2), "LOOP & GRAIN") == 0,
          "page 4 is LOOP & GRAIN");
    CHECK(strcmp(ui_sound_bank_name(&c, 3), "SHAPE & ENV") == 0,
          "page 5 is SHAPE & ENV");

    /* The rack page frees no knob; the three boards free K0/K5. */
    CHECK(ui_sound_core_page(&c) == 0, "the START page frees no knob");
    c.page = 1;
    CHECK(ui_sound_core_page(&c) == 0, "the rack page frees no knob");
    for (int k = 0; k < 15; k++)
        CHECK(ui_sound_cell_param(&c, 0, k) == -1,
              "the rack page has no knob cells");
    c.page = 2;
    CHECK(ui_sound_core_page(&c) == 1, "PLAY & CHOP frees K0/K5");
    CHECK(ui_sound_env_page(&c) == 0, "PLAY & CHOP is not the env page");
    c.page = 3;
    CHECK(ui_sound_core_page(&c) == 1, "LOOP & GRAIN frees K0/K5");
    CHECK(ui_sound_env_page(&c) == 0, "LOOP & GRAIN is not the env page");
    c.page = 4;
    CHECK(ui_sound_env_page(&c) == 1, "SHAPE & ENV is the env page");
    CHECK(ui_sound_core_page(&c) == 1, "SHAPE & ENV frees K0/K5");

    /* No generic SOURCE/FILTER/AMP/FX banks and no group pages. */
    for (int b = 0; b < 4; b++)
        CHECK(ui_sound_bank_section(&c, b) >= 7,
              "only RACK, PLAY & CHOP, LOOP & GRAIN and SHAPE & ENV exist");

    /* PLAY & CHOP and LOOP & GRAIN map rows 2-3 (10 knobs); SHAPE & ENV maps all 15. */
    for (int b = 1; b <= 3; b++) {
        int mapped = 0;

        for (int k = 0; k < 15; k++) {
            int id = ui_sound_cell_param(&c, b, k);

            if (id != -1 && id != -5) mapped++;
        }
        if (b == 1 || b == 2) {
            CHECK(mapped == 10, "a 10-knob waveform board (rows 2-3)");
            for (int k = 0; k < 5; k++)
                CHECK(ui_sound_cell_param(&c, b, k) == -5,
                      "row 1 is reserved blank for the waveform");
        } else {
            /* Fourteen: K12 (the old PAN) is blank, MIX PAN is the pan. */
            if (full) CHECK(mapped == 14, "a full board but for the blank K12");
            else CHECK(mapped >= 11, "the engine's cells are mapped");
            CHECK(ui_sound_cell_param(&c, b, 0) != -1,
                  "K0 is a board knob on SHAPE & ENV");
        }
        CHECK(ui_sound_cell_param(&c, b, 5) != -1,
              "K5 is a board knob on all three pages");
    }

    /* The PLAY & CHOP cells follow the layout order, by name. */
    for (int k = 5; k < SMP_CELLS; k++) {
        int want = named_id(engine, s_play_name[k]);

        if (want < 0) continue;
        CHECK(ui_sound_cell_param(&c, 1, k) == want,
              "the PLAY cell holds its named parameter");
    }
    /* K9 is the track's VOICES cell, not an engine parameter. */
    CHECK(ui_sound_cell_param(&c, 1, 9) == -4,
          "K9 is VOICES");
    /* The LOOP & GRAIN cells follow the layout order, by name. */
    for (int k = 5; k < SMP_CELLS; k++) {
        int want = named_id(engine, s_loop_name[k]);

        if (want < 0) continue;
        CHECK(ui_sound_cell_param(&c, 2, k) == want,
              "the LOOP & GRAIN cell holds its named parameter");
    }
    /* The SHAPE page's shared envelope cells and its row 3. */
    CHECK(ui_sound_cell_param(&c, 3, 4) == SND_ENV_TGT,
          "K4 is TARGET");
    CHECK(ui_sound_cell_param(&c, 3, 14) == SND_RAND,
          "K14 is RAND");
    for (int k = 10; k <= 13; k++) {
        int want = s_shape_param[k] ? named_id(engine, s_shape_param[k]) : -1;

        if (want < 0) continue;
        CHECK(ui_sound_cell_param(&c, 3, k) == want,
              "row 3 is the velocity/choke row");
    }
    /* MIX PAN is the one pan: K12 is blank. */
    CHECK(ui_sound_cell_param(&c, 3, 12) == -1,     /* an empty cell */
          "K12 is blank: no sampler PAN knob");

    /* Two targets, named as the design doc. */
    CHECK(ui_sound_env_target_count(&c) == SMP_TARGETS, "two targets");
    for (int t = 0; t < SMP_TARGETS; t++)
        CHECK(strcmp(ui_sound_env_target_name(&c, t), s_target_name[t]) == 0,
              "the target name is the design doc's");

    /* The cell labels are the mockup's on all three boards. */
    {
        ui_knob_slot_t slots[15];

        c.page = 2;
        ui_sound_knob_map(&c, slots);
        for (int k = 5; k < SMP_CELLS; k++)
            if (slots[k].mapped)
                CHECK(strcmp(slots[k].label, s_play_label[k]) == 0,
                      "the PLAY cell label is the mockup's");
        CHECK(strcmp(slots[10].label, "SAMPLE") == 0,
              "K10 is SAMPLE, not the truncated SMPL");
        c.page = 3;
        ui_sound_knob_map(&c, slots);
        for (int k = 5; k < SMP_CELLS; k++)
            if (slots[k].mapped)
                CHECK(strcmp(slots[k].label, s_loop_label[k]) == 0,
                      "the LOOP & GRAIN cell label is the mockup's");
        c.page = 4;
        ui_sound_knob_map(&c, slots);
        for (int k = 0; k < SMP_CELLS; k++)
            if (slots[k].mapped && s_shape_label[k])
                CHECK(strcmp(slots[k].label, s_shape_label[k]) == 0,
                      "the SHAPE cell label is the mockup's");
        CHECK(strcmp(slots[5].label, "HOLD") == 0, "K5 is HOLD, not PRE-DLY");
    }

    /* The selectors step at the first detent (the pickup would read as a
     * dead knob otherwise): SAMPLE, SLICE, REV, LOOP, CHOP, ECO,
     * TARGET, CHOKE and RAND. */
    c.page = 2;
    for (int k = 5; k < SMP_CELLS; k++) {
        int want = named_id(engine, s_play_name[k]);
        const engine_param_info_t *pi =
            want >= 0 ? engine_param_info(engine, want) : NULL;

        if (!pi) continue;
        CHECK(ui_sound_knob_discrete(&c, k) == selector_steps(pi),
              "a selector cell is discrete, a continuous one is not");
    }
    c.page = 3;
    for (int k = 5; k < SMP_CELLS; k++) {
        int want = named_id(engine, s_loop_name[k]);
        const engine_param_info_t *pi =
            want >= 0 ? engine_param_info(engine, want) : NULL;

        if (!pi) continue;
        CHECK(ui_sound_knob_discrete(&c, k) == selector_steps(pi),
              "a LOOP & GRAIN selector cell is discrete");
    }
    c.page = 4;
    CHECK(ui_sound_knob_discrete(&c, 4) == 1, "TARGET is a selector");
    CHECK(ui_sound_knob_discrete(&c, 14) == 1, "RAND is an action");
    CHECK(ui_sound_knob_discrete(&c, 0) == 0, "ATK stays continuous");
}

/* Every PLAY knob edits exactly its own parameter. */
static void test_play_knobs(int engine)
{
    /* The project is ~8 MB of SDRAM-model state; keep it off the host's
     * 8 MB stack. */
    static proj_project_t p;
    play_t pl;
    ui_ctx_t c;

    load_tapes(3);
    fresh(&c, &p, &pl, engine);
    c.page = 2;
    for (int k = 0; k < SMP_CELLS; k++) {
        int want = named_id(engine, s_play_name[k]);
        float before[PROJ_PARAMS];
        int moved = -1;
        int n = 0;

        if (want < 0) continue;
        for (int j = 0; j < (int)engine_type(engine)->param_count; j++) {
            const engine_param_info_t *pi = &engine_type(engine)->param_info[j];

            p.track[0].param[pi->id] = (pi->min + pi->max) * 0.5f;
        }
        /* Park the cell's own parameter where one detent has room: a
         * selector at its first step, a continuous value in the middle. */
        {
            const engine_param_info_t *wp = engine_param_info(engine, want);

            p.track[0].param[want] =
                (wp && wp->kind == ENGINE_PARAM_DISCRETE) ? wp->min
                                                          : (float)(k == 10 ? 0 : 2);
        }
        memcpy(before, p.track[0].param, sizeof before);
        CHECK(ui_sound_knob(&c, k, 1, 0) == 1, "the PLAY knob is handled");
        for (int j = 0; j < PROJ_PARAMS; j++)
            if (p.track[0].param[j] != before[j]) {
                moved = j;
                n++;
            }
        CHECK(n == 1, "a PLAY knob turns exactly one parameter");
        CHECK(moved == want, "the knob edits the parameter its cell names");
        CHECK(c.hl == k, "the highlight follows the knob");
        CHECK(c.page == 2, "a knob turn never changes the page");
    }
    /* Shift keeps the parameter and moves it further. */
    {
        int want = engine_ui_param_id(engine, "tune");
        float a, b;

        if (want >= 0) {
            a = p.track[0].param[want];
            CHECK(ui_sound_knob(&c, 11, 1, 1) == 1, "Shift turns TUNE");
            b = p.track[0].param[want];
            CHECK(b > a, "Shift is a bigger step, never a remap");
        }
    }
    /* Every LOOP & GRAIN knob edits its own parameter. */
    c.page = 3;
    for (int k = 5; k < SMP_CELLS; k++) {
        int want = named_id(engine, s_loop_name[k]);
        float before[PROJ_PARAMS];
        int moved = -1;
        int n = 0;

        if (want < 0) continue;
        for (int j = 0; j < (int)engine_type(engine)->param_count; j++) {
            const engine_param_info_t *pi = &engine_type(engine)->param_info[j];

            p.track[0].param[pi->id] = (pi->min + pi->max) * 0.5f;
        }
        {
            const engine_param_info_t *wp = engine_param_info(engine, want);

            p.track[0].param[want] =
                (wp && wp->kind == ENGINE_PARAM_DISCRETE) ? wp->min : 0.25f;
        }
        memcpy(before, p.track[0].param, sizeof before);
        CHECK(ui_sound_knob(&c, k, 1, 0) == 1, "the LOOP & GRAIN knob is handled");
        for (int j = 0; j < PROJ_PARAMS; j++)
            if (p.track[0].param[j] != before[j]) {
                moved = j;
                n++;
            }
        CHECK(n == 1, "a LOOP & GRAIN knob turns exactly one parameter");
        CHECK(moved == want, "the knob edits its LOOP & GRAIN parameter");
    }
}

/* Rows 1-2 of SHAPE & ENV edit the selected TARGET's own envelope; every
 * target keeps its own values.  Row 3 is target-independent. */
static void test_shape_knobs(int engine)
{
    /* The project is ~8 MB of SDRAM-model state; keep it off the host's
     * 8 MB stack. */
    static proj_project_t p;
    play_t pl;
    ui_ctx_t c;
    int full = engine_ui_param_id(engine, "level") >= 0 &&
               engine_ui_param_id(engine, "slice") >= 0;

    (void)full;
    fresh(&c, &p, &pl, engine);
    c.page = 4;
    /* TARGET cycles over both without touching a value. */
    {
        int seen[SMP_TARGETS];
        int n = 0;

        memset(seen, 0, sizeof seen);
        for (int i = 0; i < SMP_TARGETS; i++) {
            seen[ui_sound_env_target(&c)]++;
            CHECK(ui_sound_knob(&c, 4, 1, 0) == 1, "TARGET turns");
        }
        for (int i = 0; i < SMP_TARGETS; i++) if (seen[i] == 1) n++;
        CHECK(n == SMP_TARGETS, "TARGET reaches both envelopes");
        CHECK(ui_sound_env_target(&c) == 0, "the cycle wraps back to AMP");
    }
    for (int tgt = 0; tgt < SMP_TARGETS; tgt++) {
        /* Select the target. */
        for (int i = 0; i < SMP_TARGETS && ui_sound_env_target(&c) != tgt; i++)
            (void)ui_sound_knob(&c, 4, 1, 0);
        CHECK(ui_sound_env_target(&c) == tgt, "a target can be selected");
        for (int k = 0; k <= 9; k++) {
            float p0[PROJ_PARAMS];
            float e0[SMP_TARGETS][ENVX_FIELD_COUNT];
            int dm = -1;
            int moved = 0;

            if (k == 4) continue;                 /* TARGET itself */
            /* Park the engine's envelope stages where a detent has room (the
             * defaults sit at some maxima). */
            if (tgt == 0 || engine_ui_param_id(engine, "env_slot") >= 0) {
                static const char *const stages[9] = {
                    "attack", "decay", "sustain", "release", "hold",
                    "attack_snap", "release_snap", "time_scale", "invert"
                };

                for (int i = 0; i < 9; i++) {
                    int id = named_id(engine, stages[i]);
                    const engine_param_info_t *pi =
                        id >= 0 ? engine_param_info(engine, id) : NULL;

                    if (pi) p.track[0].param[id] = (pi->min + pi->max) * 0.5f;
                }
            }
            for (int t = 0; t < SMP_TARGETS; t++)
                for (int f = 0; f < ENVX_FIELD_COUNT; f++)
                    e0[t][f] = ui_sound_env_field(&c, t, f);
            memcpy(p0, p.track[0].param, sizeof p0);
            CHECK(ui_sound_knob(&c, k, 8, 0) == 1, "the SHAPE knob is handled");
            for (int j = 0; j < (int)engine_type(engine)->param_count; j++) {
                const engine_param_info_t *pi = &engine_type(engine)->param_info[j];

                if (pi->unit && strcmp(pi->unit, "internal") == 0) continue;
                if (p.track[0].param[pi->id] != p0[pi->id]) {
                    if (dm >= 0) dm = -2;
                    else dm = pi->id;
                    moved++;
                }
            }
            {
                /* A field the engine keeps as a parameter (the sample
                 * engine's target-switched set once env_slot is there, and
                 * always the AMP stages) takes the normal parameter path;
                 * every other cell lives in the extension. */
                static const char *const fld_name[10] = {
                    "attack", "decay", "sustain", "release", NULL,
                    "hold", "attack_snap", "release_snap", "time_scale",
                    "invert"
                };
                static const int fld[10] = {
                    ENVX_A, ENVX_D, ENVX_S, ENVX_R, -1,
                    ENVX_PRE, ENVX_ATK_SNAP, ENVX_REL_SNAP, ENVX_STRETCH,
                    ENVX_INVERT
                };
                int switched = engine_ui_param_id(engine, "env_slot") >= 0;
                int apid = (switched || tgt == 0)
                               ? named_id(engine, fld_name[k]) : -1;
                int changed = 0;
                int wrong = 0;

                if (apid >= 0) {
                    CHECK(moved == 1 && dm == apid,
                          "a parameter-backed field edits its own parameter");
                } else {
                    CHECK(moved == 0, "rows 1-2 do not edit a CORE parameter");
                }
                for (int t = 0; t < SMP_TARGETS; t++)
                    for (int f = 0; f < ENVX_FIELD_COUNT; f++)
                        if (ui_sound_env_field(&c, t, f) != e0[t][f]) {
                            changed++;
                            if (t != tgt || f != fld[k]) wrong++;
                        }
                if (apid < 0) {
                    CHECK(changed == 1 && wrong == 0,
                          "the knob edits its own field of its own target");
                }
            }
        }
    }

    /* Row 3 belongs to the page, not the target: the same knob edits the
     * same parameter whichever target is selected. */
    for (int tgt = 0; tgt < SMP_TARGETS; tgt++) {
        for (int i = 0; i < SMP_TARGETS && ui_sound_env_target(&c) != tgt; i++)
            (void)ui_sound_knob(&c, 4, 1, 0);
        for (int k = 10; k <= 13; k++) {
            int want = s_shape_param[k] ? named_id(engine, s_shape_param[k])
                                        : -1;
            float p0[PROJ_PARAMS];
            int moved = -1;

            if (want < 0) continue;
            memcpy(p0, p.track[0].param, sizeof p0);
            CHECK(ui_sound_knob(&c, k, 8, 0) == 1, "a row-3 knob is handled");
            for (int j = 0; j < (int)engine_type(engine)->param_count; j++) {
                const engine_param_info_t *pi = &engine_type(engine)->param_info[j];

                if (pi->unit && strcmp(pi->unit, "internal") == 0) continue;
                if (p.track[0].param[pi->id] != p0[pi->id]) moved = pi->id;
            }
            CHECK(moved == want, "row 3 edits its own parameter");
        }
    }

    /* The board readout proves the separation end to end: turning ATK on one
     * target leaves the other target's ATK untouched, and switching back
     * shows the first target's value again.  This holds for a switched
     * parameter set and for the extension alike. */
    {
        ui_knob_slot_t slots[15];
        char amp_before[24];
        char pitch_atk[24];
        char amp_after[24];

        while (ui_sound_env_target(&c) != 0) (void)ui_sound_knob(&c, 4, 1, 0);
        ui_sound_knob_map(&c, slots);
        snprintf(amp_before, sizeof amp_before, "%s", slots[0].value);
        while (ui_sound_env_target(&c) != 1) (void)ui_sound_knob(&c, 4, 1, 0);
        ui_sound_knob_map(&c, slots);
        snprintf(pitch_atk, sizeof pitch_atk, "%s", slots[0].value);
        CHECK(ui_sound_knob(&c, 0, 8, 0) == 1, "PITCH ATK turns");
        ui_sound_knob_map(&c, slots);
        CHECK(strcmp(slots[0].value, pitch_atk) != 0,
              "the PITCH attack moves on the PITCH target");
        while (ui_sound_env_target(&c) != 0) (void)ui_sound_knob(&c, 4, 1, 0);
        ui_sound_knob_map(&c, slots);
        snprintf(amp_after, sizeof amp_after, "%s", slots[0].value);
        CHECK(strcmp(amp_before, amp_after) == 0,
              "the AMP attack is exactly what it was");
    }
}

/* The SAMPLE cell steps through the loaded tapes only: it never lands on an
 * empty slot, and it stops at both ends of the compact rack. */
static void test_sample_cell(int engine)
{
    static const int counts[3] = { 3, 1, 0 };
    /* The project is ~8 MB of SDRAM-model state; keep it off the host's
     * 8 MB stack. */
    static proj_project_t p;
    play_t pl;
    ui_ctx_t c;
    int sid = engine_ui_param_id(engine, "sample");

    if (sid < 0) {
        printf("  (no sample parameter: SAMPLE cell not testable)\n");
        return;
    }
    for (int ci = 0; ci < 3; ci++) {
        int n = counts[ci];

        load_tapes(n);
        fresh(&c, &p, &pl, engine);
        c.page = 2;
        p.track[0].param[sid] = 0.0f;
        if (n < 1) {
            CHECK(ui_sound_knob(&c, 10, 1, 0) == 1,
                  "SAMPLE is handled with an empty rack");
            CHECK(p.track[0].param[sid] == 0.0f,
                  "an empty rack keeps the cell still");
            continue;
        }
        /* Up: one loaded tape per detent, then it stops at the last. */
        for (int i = 1; i <= n + 2; i++) {
            int want = i < n ? i : n - 1;

            CHECK(ui_sound_knob(&c, 10, 1, 0) == 1, "SAMPLE turns");
            CHECK((int)(p.track[0].param[sid] + 0.5f) == want,
                  "SAMPLE steps one loaded tape at a time and stops");
            CHECK(rack_slot((int)(p.track[0].param[sid] + 0.5f)) != NULL,
                  "SAMPLE never lands on an empty slot");
        }
        /* Down: back to the first tape and stop there. */
        for (int i = 0; i < n + 2; i++) {
            int v;

            CHECK(ui_sound_knob(&c, 10, -1, 0) == 1, "SAMPLE turns back");
            v = (int)(p.track[0].param[sid] + 0.5f);
            CHECK(v >= 0 && v < n, "SAMPLE stays on a loaded tape");
            CHECK(rack_slot(v) != NULL, "SAMPLE never lands on an empty slot");
        }
        CHECK((int)(p.track[0].param[sid] + 0.5f) == 0,
              "SAMPLE stops at the first tape");
        /* The cell draws the tape's number and short name. */
        {
            char val[24];

            CHECK(ui_sound_value_text(&c, sid, val, sizeof val) == 0,
                  "the SAMPLE cell has a value");
            CHECK(strncmp(val, "01", 2) == 0, "SAMPLE shows the slot number");
            CHECK(strstr(val, "KICK") != NULL, "SAMPLE shows the tape's name");
        }
    }
}

/* One dial norm rule on the sample boards: the arc, the bar and the pickup
 * are the position in the declared range.  The SAMPLE selector's range is
 * the loaded rack, not the engine table's 64 slots, and the envelope cells
 * use the range the knob actually edits. */
static void test_page_norm(int engine)
{
    /* The project is ~8 MB of SDRAM-model state; keep it off the host's
     * 8 MB stack. */
    static proj_project_t p;
    play_t pl;
    ui_ctx_t c;
    ui_knob_slot_t slots[SMP_CELLS];
    int sid = engine_ui_param_id(engine, "sample");
    int slice = engine_ui_param_id(engine, "slice");
    int tune = engine_ui_param_id(engine, "tune");
    int choke = engine_ui_param_id(engine, "choke");

    load_tapes(3);
    fresh(&c, &p, &pl, engine);
    c.page = 2;                             /* PLAY & CHOP */
    memset(slots, 0, sizeof slots);
    ui_sound_knob_map(&c, slots);

    if (sid >= 0) {
        /* Three loaded tapes: the arc's ends are the first and last tape. */
        p.track[0].param[sid] = 0.0f;
        ui_sound_knob_map(&c, slots);
        CHECK(slots[10].norm == 0.0f,
              "SAMPLE: the first loaded tape is the arc bottom");
        p.track[0].param[sid] = 1.0f;
        ui_sound_knob_map(&c, slots);
        CHECK(slots[10].norm > 0.45f && slots[10].norm < 0.55f,
              "SAMPLE: the middle loaded tape is the arc middle");
        p.track[0].param[sid] = 2.0f;
        ui_sound_knob_map(&c, slots);
        CHECK(slots[10].norm == 1.0f,
              "SAMPLE: the last loaded tape is the arc top");
    }
    if (slice >= 0) {
        p.track[0].param[slice] = 8.0f;
        ui_sound_knob_map(&c, slots);
        CHECK(slots[8].norm > 0.49f && slots[8].norm < 0.51f,
              "SLICE: a selector steps by index/count");
        p.track[0].param[slice] = 16.0f;
        ui_sound_knob_map(&c, slots);
        CHECK(slots[8].norm == 1.0f, "SLICE: the last slice is the arc top");
    }
    if (tune >= 0) {
        p.track[0].param[tune] = -24.0f;
        ui_sound_knob_map(&c, slots);
        CHECK(slots[11].norm == 0.0f, "TUNE: -24 st is the arc bottom");
        p.track[0].param[tune] = 0.0f;
        ui_sound_knob_map(&c, slots);
        CHECK(slots[11].norm == 0.5f, "TUNE: 0 st is the arc middle");
        p.track[0].param[tune] = 24.0f;
        ui_sound_knob_map(&c, slots);
        CHECK(slots[11].norm == 1.0f, "TUNE: +24 st is the arc top");
    }
    /* The envelope cells: the AMP target edits the engine's ADSR (its own
     * declared range); the PITCH target edits the extension's user range. */
    {
        int atk = engine_ui_param_id(engine, "attack");

        c.page = 4;                          /* SHAPE & ENV */
        for (int t = 0; t < SMP_TARGETS && ui_sound_env_target(&c) != 0; t++)
            (void)ui_sound_knob(&c, 4, 1, 0);
        ui_sound_knob_map(&c, slots);
        CHECK(slots[0].label[0] == 'A' && slots[0].label[1] == 'T',
              "SHAPE: K0 is ATK");
        if (atk >= 0) {
            const engine_param_info_t *pi = engine_param_info(engine, atk);
            float mid = (pi->min + pi->max) * 0.5f;

            p.track[0].param[atk] = mid;
            ui_sound_knob_map(&c, slots);
            CHECK(slots[0].norm > 0.48f && slots[0].norm < 0.52f,
                  "SHAPE AMP ATK: the arc is over the engine ADSR range");
            p.track[0].param[atk] = pi->min;
            ui_sound_knob_map(&c, slots);
            CHECK(slots[0].norm == 0.0f,
                  "SHAPE AMP ATK: the engine minimum is the arc bottom");
        }
        for (int t = 0; t < SMP_TARGETS && ui_sound_env_target(&c) != 1; t++)
            (void)ui_sound_knob(&c, 4, 1, 0);
        /* Drive the extension ATK to its declared ends and middle. */
        for (int i = 0; i < 20; i++) (void)ui_sound_knob(&c, 0, -32, 0);
        ui_sound_knob_map(&c, slots);
        CHECK(slots[0].norm == 0.0f,
              "SHAPE PITCH ATK: the declared minimum is the arc bottom");
        for (int i = 0; i < 4; i++) (void)ui_sound_knob(&c, 0, 32, 0);
        ui_sound_knob_map(&c, slots);
        CHECK(slots[0].norm > 0.48f && slots[0].norm < 0.52f,
              "SHAPE PITCH ATK: 0-100 is 1/256 of the declared range");
        for (int i = 0; i < 40; i++) (void)ui_sound_knob(&c, 0, 32, 0);
        ui_sound_knob_map(&c, slots);
        CHECK(slots[0].norm == 1.0f,
              "SHAPE PITCH ATK: the declared maximum is the arc top");
    }
    if (choke >= 0) {
        p.track[0].param[choke] = 16.0f;
        ui_sound_knob_map(&c, slots);
        CHECK(slots[13].norm == 1.0f, "CHOKE: the last group is the arc top");
    }
    {
        int rid = engine_ui_param_id(engine, "rand");

        if (rid >= 0) {
            p.track[0].param[rid] = 25.0f;
            ui_sound_knob_map(&c, slots);
            CHECK(slots[14].norm > 0.24f && slots[14].norm < 0.26f,
                  "RAND: the seed's own position is the arc (not a fixed "
                  "half)");
            p.track[0].param[rid] = 100.0f;
            ui_sound_knob_map(&c, slots);
            CHECK(slots[14].norm == 1.0f, "RAND: seed 100 is the arc top");
        }
    }
}

/* The RAND cell maps its travel to the step 0..100 in the engine's "rand"
 * parameter, through the normal parameter-change path.  Until the engine
 * branch lands the step lives in the page's own counter (the bridge keeps it
 * for the readout); the page's semantics are the same either way. */
static void test_rand_knob(int engine)
{
    /* The project is ~8 MB of SDRAM-model state; keep it off the host's
     * 8 MB stack. */
    static proj_project_t p;
    play_t pl;
    ui_ctx_t c;
    int rid = engine_ui_param_id(engine, "rand");

    fresh(&c, &p, &pl, engine);
    c.page = 4;
    for (int i = 1; i <= 100; i++) {
        float p0[PROJ_PARAMS];
        int moved = 0;
        int step;

        memcpy(p0, p.track[0].param, sizeof p0);
        CHECK(ui_sound_knob(&c, 14, 1, 0) == 1, "K14 is handled");
        step = rid >= 0 ? (int)(p.track[0].param[rid] + 0.5f)
                        : ui_sound_env_rand_count(0);
        CHECK(step == i, "the knob travel is the step 0..100");
        for (int j = 0; j < (int)engine_type(engine)->param_count; j++) {
            const engine_param_info_t *pi = &engine_type(engine)->param_info[j];

            if (pi->unit && strcmp(pi->unit, "internal") == 0) continue;
            if (p.track[0].param[pi->id] != p0[pi->id]) moved++;
        }
        if (rid >= 0) CHECK(moved >= 1, "the step goes through the parameter path");
        else CHECK(moved == 0, "the bridge only counts the step");
    }
    CHECK(ui_sound_env_rand_count(0) >= 100 ||
              (rid >= 0 && (int)(p.track[0].param[rid] + 0.5f) == 100),
          "the step reaches 100");
    CHECK(ui_sound_knob(&c, 14, 1, 0) == 1, "past the end the knob is handled");
    CHECK(ui_sound_env_rand_count(0) == 100 ||
              (rid >= 0 && (int)(p.track[0].param[rid] + 0.5f) == 100),
          "the step stops at 100");
    for (int i = 0; i < 105; i++) (void)ui_sound_knob(&c, 14, -1, 0);
    CHECK(ui_sound_env_rand_count(0) == 0 ||
              (rid >= 0 && (int)(p.track[0].param[rid] + 0.5f) == 0),
          "the step stops at 0");
    {
        ui_knob_slot_t slots[15];

        c.page = 4;
        ui_sound_knob_map(&c, slots);
        CHECK(strcmp(slots[14].label, "RAND") == 0, "K14 is RAND");
        CHECK(strcmp(slots[14].value, "SEED 0") == 0, "RAND reads SEED n");
    }
}

/* ------------------------------------------------------------ drawing ---- */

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

static void draw_and_check(ui_ctx_t *c, int page, const char *shot_dir,
                           const char *shot_name, int want_texts)
{
    ui_dl_t dl;
    uint8_t fb[UI_FB_H][UI_FB_W][3];
    const ui_theme_t *t = ui_theme_bigtype();
    const char *err = NULL;
    int texts = 0;

    c->page = (int8_t)page;
    c->hl = (int8_t)ui_sound_first_cell(c, page - 1);
    ui_dl_init(&dl);
    ui_frame_begin(&dl, t);
    c->dl = &dl;
    c->theme = t;
    ui_sound_draw(c);
    c->dl = NULL;
    CHECK(ui_backend_soft_validate_guard(&dl, &err), err ? err : "guard");
    err = NULL;
    CHECK(ui_dl_validate_roles(&dl, t, &err), err ? err : "roles");
    err = NULL;
    CHECK(ui_dl_validate_glyphs(&dl, &err), err ? err : "glyphs");
    for (int i = 0; i < dl.count; i++) {
        if (dl.commands[i].type != GFX_CMD_TEXT) continue;
        CHECK(strstr(dl.commands[i].data.text.text, "...") == NULL,
              "no label or value is truncated");
        if (dl.commands[i].data.text.box_w > 0)
            CHECK(gfx_text_w(dl.commands[i].data.text.font,
                             dl.commands[i].data.text.text) <=
                      dl.commands[i].data.text.box_w,
                  "the label or value fits its cell box");
        texts++;
    }
    if (want_texts)
        CHECK(texts > 30, "the board draws its labels and values");
    CHECK(ui_dl_eve_entries(&dl) <= 1900, "the page fits the EVE frame budget");
    if (shot_dir && shot_dir[0]) {
        ui_backend_soft_render(&dl, fb);
        write_ppm(shot_dir, shot_name, fb);
    }
}

static void test_draw(int engine, const char *shot_dir)
{
    /* The project is ~8 MB of SDRAM-model state; keep it off the host's
     * 8 MB stack. */
    static proj_project_t p;
    play_t pl;
    ui_ctx_t c;

    load_tapes(3);
    fresh(&c, &p, &pl, engine);
    draw_and_check(&c, 2, shot_dir, "smp_play", 0);
    draw_and_check(&c, 3, shot_dir, "smp_loop", 0);
    {
        int chop = engine_ui_param_id(engine, "auto_slice");
        int sl = engine_ui_param_id(engine, "slice");
        int lm = engine_ui_param_id(engine, "loop_mode");
        int gs = engine_ui_param_id(engine, "grain_size");

        if (chop >= 0) p.track[0].param[chop] = 3.0f; /* 16 EQ */
        if (sl >= 0) p.track[0].param[sl] = 3.0f;
        if (lm >= 0) p.track[0].param[lm] = 1.0f; /* FWD */
        if (gs >= 0) p.track[0].param[gs] = 0.4f;
        draw_and_check(&c, 2, shot_dir, "smp_play_active", 0);
        draw_and_check(&c, 3, shot_dir, "smp_loop_active", 0);
    }
    /* Every target names itself on the SHAPE page; none may truncate. */
    c.page = 4;
    for (int t = 0; t < SMP_TARGETS; t++) {
        char name[32];

        for (int i = 0; i < SMP_TARGETS && ui_sound_env_target(&c) != t; i++)
            (void)ui_sound_knob(&c, 4, 1, 0);
        snprintf(name, sizeof name, "smp_shape_%d", t);
        draw_and_check(&c, 4, shot_dir, name, 1);
    }
    /* The rack page draws its header and empty tiles (the rack page code adds the
     * cassette window); it must still be a valid frame. */
    draw_and_check(&c, 1, shot_dir, "smp_rack", 0);
}

/* The frame's page keys: START -> RACK -> PLAY & CHOP -> LOOP & GRAIN ->
 * SHAPE & ENV -> START, and PREV from START wraps to SHAPE & ENV. */
static void test_page_wrap(int engine)
{
    /* The project is ~8 MB of SDRAM-model state; keep it off the host's
     * 8 MB stack. */
    static proj_project_t p;
    play_t pl;
    ui_ctx_t c;

    fresh(&c, &p, &pl, engine);
    c.page = 0;
    CHECK(frame_page_count(FRAME_SCREEN_SOUND, &c) == 5,
          "the header counts five pages");
    CHECK(frame_page_step(FRAME_SCREEN_SOUND, &c, 1) == 1 && c.page == 1,
          "NEXT leaves START for RACK");
    CHECK(frame_page_step(FRAME_SCREEN_SOUND, &c, 1) == 1 && c.page == 2,
          "NEXT leaves RACK for PLAY & CHOP");
    CHECK(frame_page_step(FRAME_SCREEN_SOUND, &c, 1) == 1 && c.page == 3,
          "NEXT leaves PLAY & CHOP for LOOP & GRAIN");
    CHECK(frame_page_step(FRAME_SCREEN_SOUND, &c, 1) == 1 && c.page == 4,
          "NEXT leaves LOOP & GRAIN for SHAPE & ENV");
    CHECK(frame_page_step(FRAME_SCREEN_SOUND, &c, 1) == 1 && c.page == 0,
          "NEXT on SHAPE & ENV wraps to START");
    CHECK(frame_page_step(FRAME_SCREEN_SOUND, &c, -1) == 1 && c.page == 4,
          "PREV from START wraps to SHAPE & ENV");
    /* The highlight lands on a mapped cell of each board. */
    c.page = 2;
    c.hl = (int8_t)ui_sound_first_cell(&c, 1);
    CHECK(c.hl == 5, "PLAY & CHOP starts on K5 (START)");
    c.page = 3;
    c.hl = (int8_t)ui_sound_first_cell(&c, 2);
    CHECK(c.hl == 5, "LOOP & GRAIN starts on K5 (LOOP)");
    c.page = 4;
    c.hl = (int8_t)ui_sound_first_cell(&c, 3);
    CHECK(c.hl == 0, "SHAPE & ENV starts on K0 (ATK)");
    CHECK(ui_sound_knob(&c, 0, 1, 0) == 1, "K0 is a board knob, not VOL");
}

int main(int argc, char **argv)
{
    int engine = engine_type_find("sample");
    const char *shots = NULL;

    if (argc > 2 && strcmp(argv[1], "--shots") == 0) shots = argv[2];
    if (engine < 0) {
        printf("test_sample_pages: no sample engine\n");
        return 1;
    }
    test_plan(engine);
    test_page_wrap(engine);
    test_play_knobs(engine);
    test_shape_knobs(engine);
    test_sample_cell(engine);
    test_page_norm(engine);
    test_rand_knob(engine);
    test_draw(engine, shots);
    printf("test_sample_pages: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
