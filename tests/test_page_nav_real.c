/* The frame page is the only page.  This links the REAL screen
 * modules, enters each one, walks NEXT to the end and PREV back, and checks
 * that A/B never change the page. */

#include <stdio.h>
#include <string.h>

#include "apps/composer/frame/frame_nav.h"
#include "apps/composer/control/mapping.h"
#include "apps/composer/pages/ui_sound.h"
#include "apps/composer/pages/ui_mod.h"
#include "apps/composer/pages/ui_fxpage.h"
#include "apps/composer/pages/ui_settings.h"
#include "apps/composer/pages/ui_project.h"
#include "apps/composer/pages/ui_session.h"
#include "model/model.h"
#include "model/play.h"
#include "model/project.h"
#include "engine/engine.h"
#include "seq/seq.h"
#include "fx/fx.h"

#ifndef FRAME_SCREEN_HAS_PERFORM
#define FRAME_SCREEN_HAS_PERFORM 0
#endif

#ifndef COMPOSER_HAS_BOOT_SCALE
#define COMPOSER_HAS_BOOT_SCALE 0
#endif

static int checks, fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

static int s_loads, s_news;

static int fake_list(void *user, ui_project_entry_t *out, int max)
{
    (void)user;
    if (max > 0) {
        memset(out, 0, sizeof *out);
        memcpy(out[0].name, "TEST.PS2", 9);
        out[0].size = 100u;
    }
    return 1;
}

static int fake_load(void *user, const char *name)
{
    (void)user; (void)name;
    s_loads++;
    return 0;
}

static int fake_new(void *user)
{
    (void)user;
    s_news++;
    return 0;
}

static int fake_dirty(void *user) { (void)user; return 0; }

static proj_project_t s_proj;
static seq_t s_seq;
static engine_t s_engine;
static play_t s_play;
static ui_ctx_t s_c;

static void setup(void)
{
    seq_config_t sc;
    engine_config_t ec;

    proj_init(&s_proj);
    seq_config_defaults(&sc);
    sc.track_count = 16;
    sc.sample_rate = 44100.0f;
    memset(&s_seq, 0, sizeof s_seq);
    (void)seq_init(&s_seq, &sc);
    engine_config_defaults(&ec);
    ec.max_voices = 4;
    ec.voice_budget = ENGINE_BUDGET_UNLIMITED;
    memset(&s_engine, 0, sizeof s_engine);
    (void)engine_init(&s_engine, &ec);
    play_init(&s_play, &s_proj);
    memset(&s_c, 0, sizeof s_c);
    s_c.p = &s_proj;
    s_c.play = &s_play;
    s_c.track = 0;
    s_c.page = 0;
    s_c.hl = 0;
}

static void walk(frame_screen_t fs, int pages, const char *name,
                 void (*ab)(ui_ctx_t *, int))
{
    char msg[96];
    int i;

    CHECK(s_c.page == 0, name);
    if (pages <= 1) {
        /* One-page screens: PREV/NEXT are inert, A/B never move the page. */
        snprintf(msg, sizeof msg, "%s NEXT does nothing", name);
        CHECK(frame_page_step(fs, &s_c, 1) == 0 && s_c.page == 0, msg);
        snprintf(msg, sizeof msg, "%s PREV does nothing", name);
        CHECK(frame_page_step(fs, &s_c, -1) == 0 && s_c.page == 0, msg);
        if (ab) {
            for (i = 0; i < 6; i++) ab(&s_c, i & 1 ? UI_BTN_A : UI_BTN_B);
            snprintf(msg, sizeof msg, "%s A/B keep the page", name);
            CHECK(s_c.page == 0, msg);
        }
        return;
    }
    for (i = 1; i < pages; i++) {
        snprintf(msg, sizeof msg, "%s NEXT %d", name, i);
        CHECK(frame_page_step(fs, &s_c, 1) == 1 && s_c.page == i, msg);
    }
    snprintf(msg, sizeof msg, "%s NEXT at end", name);
    if (fs == FRAME_SCREEN_MASTERFX) {
        /* The picker owns page 0: PREV goes back to it and NEXT is
         * consumed there, so MASTER FX does not wrap its effect pages. */
        CHECK(frame_page_step(fs, &s_c, 1) == 1 &&
              s_c.page == pages - 1, msg);
        for (i = pages - 2; i >= 0; i--) {
            snprintf(msg, sizeof msg, "%s PREV %d", name, i);
            CHECK(frame_page_step(fs, &s_c, -1) == 1 && s_c.page == i, msg);
        }
        snprintf(msg, sizeof msg, "%s PREV at start stays", name);
        CHECK(frame_page_step(fs, &s_c, -1) == 1 && s_c.page == 0, msg);
    } else {
        /* Page keys wrap. */
        CHECK(frame_page_step(fs, &s_c, 1) == 1 && s_c.page == 0, msg);
        snprintf(msg, sizeof msg, "%s PREV at start wraps", name);
        CHECK(frame_page_step(fs, &s_c, -1) == 1 &&
              s_c.page == pages - 1, msg);
        for (i = pages - 2; i >= 0; i--) {
            snprintf(msg, sizeof msg, "%s PREV %d", name, i);
            CHECK(frame_page_step(fs, &s_c, -1) == 1 && s_c.page == i, msg);
        }
    }
    if (ab) {
        for (i = 0; i < 6; i++) ab(&s_c, i & 1 ? UI_BTN_A : UI_BTN_B);
        snprintf(msg, sizeof msg, "%s A/B keep the page", name);
        CHECK(s_c.page == 0, msg);
    }
}

static void ab_sound(ui_ctx_t *c, int btn)
{
    ui_sound_button(c, btn, true);
    ui_sound_button(c, btn, false);
}

static int s_ab_mode;

static void ab_settings(ui_ctx_t *c, int btn)
{
    switch (s_ab_mode) {
    case UI_MODE_MIDI:
        ui_midi_button(c, btn, true);
        ui_midi_button(c, btn, false);
        break;
    case UI_MODE_SYNC:
        ui_sync_button(c, btn, true);
        ui_sync_button(c, btn, false);
        break;
    case UI_MODE_RECSETUP:
        ui_recsetup_button(c, btn, true);
        ui_recsetup_button(c, btn, false);
        break;
    case UI_MODE_DISPLAY:
        ui_display_button(c, btn, true);
        ui_display_button(c, btn, false);
        break;
    default:
        ui_system_button(c, btn, true);
        ui_system_button(c, btn, false);
        break;
    }
}

int main(void)
{
    setup();

    CHECK(COMPOSER_HAS_BOOT_SCALE == 1,
          "the boot scale policy exists");
#if COMPOSER_HAS_BOOT_SCALE
    seq_scale_init(&s_seq.scale, 5, 5);       /* root F, phrygian */
    composer_boot_scale(&s_seq.scale);
    CHECK(s_seq.scale.root == 0 && s_seq.scale.mask == 0x0FFF,
          "boot resets the keyboard to root C, CHROMATIC");
#endif


    /* SESSION is one mode with two pages: PREV/NEXT flip CLIPS (1/2) and
     * PATTERNS (2/2).  SONG has its own two: the arrangement (1/2) and the
     * knob board (2/2), so PREV/NEXT flip it the same way. */
    {
        s_c.page = 0;
        s_c.hl = 5;
        CHECK(frame_page_count(FRAME_SCREEN_SESSION, &s_c) == 2,
              "SESSION has exactly two pages");
        CHECK(ui_session_page_from(0) == UI_SESSION_PAGE_CLIPS,
              "SESSION page 1 is CLIPS");
        CHECK(frame_page_step(FRAME_SCREEN_SESSION, &s_c, 1) == 1 &&
              s_c.page == 1 &&
              ui_session_page_from(s_c.page) == UI_SESSION_PAGE_PATTERNS,
              "SESSION NEXT flips to PATTERNS (2/2)");
        CHECK(frame_page_step(FRAME_SCREEN_SESSION, &s_c, 1) == 1 &&
              s_c.page == 0 &&
              ui_session_page_from(s_c.page) == UI_SESSION_PAGE_CLIPS,
              "SESSION NEXT at page 2 wraps to CLIPS (1/2)");
        CHECK(frame_page_step(FRAME_SCREEN_SESSION, &s_c, -1) == 1 &&
              s_c.page == 1,
              "SESSION PREV flips back to PATTERNS");

        s_c.page = 0;
        s_c.hl = 5;
        CHECK(frame_page_count(FRAME_SCREEN_SONG, &s_c) == UI_SONG_PAGE_COUNT,
              "SONG has exactly two pages");
        CHECK(frame_page_step(FRAME_SCREEN_SONG, &s_c, 1) == 1 &&
              s_c.page == UI_SONG_PAGE_KNOBS,
              "SONG NEXT flips from the arrangement to the knob board (2/2)");
        CHECK(frame_page_step(FRAME_SCREEN_SONG, &s_c, 1) == 1 &&
              s_c.page == UI_SONG_PAGE_ARRANGE,
              "SONG NEXT at page 2 wraps to the arrangement (1/2)");
        CHECK(frame_page_step(FRAME_SCREEN_SONG, &s_c, -1) == 1 &&
              s_c.page == UI_SONG_PAGE_KNOBS,
              "SONG PREV flips back to the knob board");
    }

    s_c.page = 0;
    s_c.hl = 5;
    ui_sound_set_preset_chosen(0, 1);
    ui_sound_enter(&s_c);
    CHECK(s_c.page == 2,
          "SOUND opens on CORE once a preset is chosen");
    CHECK(frame_page_step(FRAME_SCREEN_SOUND, &s_c, 1) == 1 &&
          s_c.page == 3,
          "SOUND NEXT goes from CORE (page 2) to ENV (page 3)");
    s_c.page = 0;
    s_c.hl = 0;
    walk(FRAME_SCREEN_SOUND, ui_sound_page_count(&s_c), "SOUND", ab_sound);

    /* Clicking on the START page enters page 1 without opening a choice
     * list; NEXT with a Rule E list open on page 1 advances and closes
     * the list; while playing, NEXT/PREV stay off page 0. */
    {
        ui_dl_t dl;
        int before = 0, after = 0;
        int choice_cell = -1;
        int n_pages = ui_sound_page_count(&s_c);

        s_c.page = 0;
        s_c.hl = 1;
        ui_sound_button(&s_c, UI_BTN_ENC, true);
        CHECK(s_c.page == 1, "push on START enters page 1");
        ui_dl_init(&dl);
        s_c.dl = &dl;
        s_c.theme = ui_theme_bigtype();
        ui_sound_draw(&s_c);
        s_c.dl = NULL;
        for (int i = 0; i < dl.count; i++) {
            if (dl.commands[i].type == GFX_CMD_TEXT &&
                strstr(dl.commands[i].data.text.text, "CHOOSE"))
                before = 1;
        }
        CHECK(!before, "push on START does not open CHOOSE");

        s_c.page = 2;
        for (int k = 0; k < 15; k++) {
            s_c.hl = (int8_t)k;
            ui_sound_button(&s_c, UI_BTN_ENC, true);
            if (ui_sound_choice_open()) {
                choice_cell = k;
                break;
            }
        }
        CHECK(choice_cell >= 0, "D3: CORE page has a discrete choice cell");
        ui_dl_init(&dl);
        s_c.dl = &dl;
        s_c.theme = ui_theme_bigtype();
        ui_sound_draw(&s_c);
        s_c.dl = NULL;
        before = 0;
        for (int i = 0; i < dl.count; i++) {
            if (dl.commands[i].type == GFX_CMD_TEXT &&
                strstr(dl.commands[i].data.text.text, "CHOOSE"))
                before = 1;
        }
        CHECK(before, "D3: push on discrete cell opens the choice list");
        CHECK(frame_page_step(FRAME_SCREEN_SOUND, &s_c, 1) == 1 &&
              s_c.page == 3,
              "D3: NEXT leaves CORE page with the list open");
        ui_dl_init(&dl);
        s_c.dl = &dl;
        s_c.theme = ui_theme_bigtype();
        ui_sound_draw(&s_c);
        s_c.dl = NULL;
        for (int i = 0; i < dl.count; i++) {
            if (dl.commands[i].type == GFX_CMD_TEXT &&
                strstr(dl.commands[i].data.text.text, "CHOOSE"))
                after = 1;
        }
        CHECK(!after, "D3: NEXT closes the choice list");

        s_c.playing = 1;
        s_c.page = 1;
        CHECK(frame_page_step(FRAME_SCREEN_SOUND, &s_c, -1) == 1 &&
              s_c.page == n_pages - 1,
              "playing SOUND PREV from page 1 wraps past START to last page");
        CHECK(frame_page_step(FRAME_SCREEN_SOUND, &s_c, 1) == 1 &&
              s_c.page == 1,
              "playing SOUND NEXT from last page wraps past START to page 1");
        s_c.playing = 0;
    }

    {
        static const struct { int mode; frame_screen_t fs; const char *name; }
        pages[] = {
            { UI_MODE_MIDI, FRAME_SCREEN_MIDI, "MIDI" },
            { UI_MODE_SYNC, FRAME_SCREEN_SYNC, "SYNC" },
            { UI_MODE_RECSETUP, FRAME_SCREEN_RECSETUP, "REC SET" },
            { UI_MODE_DISPLAY, FRAME_SCREEN_DISPLAY, "DISPLAY" },
            { UI_MODE_SYSTEM, FRAME_SCREEN_SYSTEM, "SYSTEM" }
        };

        for (unsigned i = 0; i < sizeof pages / sizeof pages[0]; i++) {
            s_ab_mode = pages[i].mode;
            s_c.page = 4;
            s_c.hl = 24;
            switch (pages[i].mode) {
            case UI_MODE_MIDI: ui_midi_enter(&s_c); break;
            case UI_MODE_SYNC: ui_sync_enter(&s_c); break;
            case UI_MODE_RECSETUP: ui_recsetup_enter(&s_c); break;
            case UI_MODE_DISPLAY: ui_display_enter(&s_c); break;
            default: ui_system_enter(&s_c); break;
            }
            walk(pages[i].fs, 1, pages[i].name, ab_settings);
        }
    }

    s_c.page = 3;
    ui_mod_enter(&s_c);
    CHECK(ui_mod_matrix_pages(&s_c) == 1, "MOD is one screen");
    CHECK(frame_page_count(FRAME_SCREEN_MOD, &s_c) == 1,
          "MOD has no page counter");
    CHECK(frame_page_step(FRAME_SCREEN_MOD, &s_c, 1) == 0,
          "NEXT does not page MOD");
    CHECK(frame_page_step(FRAME_SCREEN_MOD, &s_c, -1) == 0,
          "PREV does not page MOD");
    s_c.page = 0;
    ui_mod_button(&s_c, UI_BTN_B, true);
    ui_mod_button(&s_c, UI_BTN_B, false);
    ui_mod_button(&s_c, UI_BTN_A, true);
    ui_mod_button(&s_c, UI_BTN_A, false);
    CHECK(s_c.page == 0, "MOD A/B scroll the Y window, not the page");

    s_c.page = 2;
    ui_fxpage_enter(&s_c);
    CHECK(s_c.page == 0 && ui_fxpage_level() == 0,
          "FX section opens on CAROUSEL_1");
    CHECK(frame_page_count(FRAME_SCREEN_MASTERFX, &s_c) == 3,
          "FX section counts CAROUSEL_1, CAROUSEL_2 and PARAMS");
    ui_fxpage_encoder(&s_c, 1);              /* DUCKER */
    CHECK(frame_page_step(FRAME_SCREEN_MASTERFX, &s_c, 1) == 1 &&
          ui_fxpage_level() == 2 && s_c.page == 2,
          "NEXT on DUCKER opens the 3x5 board on page 3");
    CHECK(frame_page_step(FRAME_SCREEN_MASTERFX, &s_c, -1) == 1 &&
          ui_fxpage_level() == 0 && s_c.page == 0,
          "PREV on a direct board returns to CAROUSEL_1");

    ui_fxpage_encoder(&s_c, -1);             /* back to INSERT */
    CHECK(frame_page_step(FRAME_SCREEN_MASTERFX, &s_c, 1) == 1 &&
          ui_fxpage_level() == 1 && s_c.page == 1,
          "NEXT on INSERT enters CAROUSEL_2");
    ui_fxpage_encoder(&s_c, 1);              /* 01 SLAP DELAY */
    CHECK(ui_fxpage_c2_index() == 1, "CAROUSEL_2 browses by cartridge");
    CHECK(frame_page_step(FRAME_SCREEN_MASTERFX, &s_c, 1) == 1 &&
          ui_fxpage_level() == 2 && s_c.page == 2,
          "clicking an insert loads it and opens its board");
    CHECK(frame_page_step(FRAME_SCREEN_MASTERFX, &s_c, -1) == 1 &&
          ui_fxpage_level() == 1 && s_c.page == 1,
          "PREV on an insert board returns to CAROUSEL_2");
    CHECK(frame_page_step(FRAME_SCREEN_MASTERFX, &s_c, -1) == 1 &&
          ui_fxpage_level() == 0 && s_c.page == 0,
          "PREV on CAROUSEL_2 returns to CAROUSEL_1");
    ui_fxpage_pad(&s_c, 3, 5, 100, true);
    CHECK(s_c.track == 0, "an FX pad does not change the track");

    s_c.page = 0;
    s_c.step_pages = 3;
    walk(FRAME_SCREEN_STEP, 3, "STEP", NULL);
    walk(FRAME_SCREEN_AUTOM, 3, "AUTOM", NULL);

    s_c.page = 0;
    s_c.step_pages = 0;
    {
        ui_project_io_t io;

        memset(&io, 0, sizeof io);
        io.list = fake_list;
        io.load = fake_load;
        io.new_project = fake_new;
        io.dirty = fake_dirty;
        ui_project_set_io(&io);
    }
    s_c.page = 0;
    ui_project_enter(&s_c);
    CHECK(s_c.page == 0, "PROJECT opens on page 0");
    CHECK(ui_project_action() == -1 && ui_project_selected() == 0,
          "PROJECT page 1 is files only");
    CHECK(frame_page_step(FRAME_SCREEN_PROJECT, &s_c, 1) == 1 &&
          s_c.page == 1 && ui_project_action() == 0,
          "PROJECT page 2 is actions only");
    s_news = s_loads = 0;
    ui_project_button(&s_c, UI_BTN_ENC, true);
    CHECK(s_news == 1 && s_loads == 0,
          "PROJECT page 2 PUSH runs the action and never loads");
    for (int i = 0; i < 2; i++)
        ui_project_button(&s_c, UI_BTN_B, true);
    CHECK(ui_project_action() == UI_PROJECT_ACT_DELETE && s_c.page == 1,
          "PROJECT B walks to the last action");
    ui_project_button(&s_c, UI_BTN_B, true);
    CHECK(ui_project_action() == -1 && s_c.page == 0 &&
          ui_project_selected() == 0,
          "PROJECT B slides from actions into the first file");
    s_loads = 0;
    ui_project_button(&s_c, UI_BTN_ENC, true);
    CHECK(s_loads == 1, "PROJECT page 1 PUSH loads the selected file");
    CHECK(frame_page_step(FRAME_SCREEN_PROJECT, &s_c, 1) == 1 &&
          s_c.page == 1, "PROJECT NEXT turns to the actions page");
    CHECK(frame_page_step(FRAME_SCREEN_PROJECT, &s_c, 1) == 1 &&
          s_c.page == 0, "PROJECT NEXT at the end wraps to files");
    CHECK(frame_page_step(FRAME_SCREEN_PROJECT, &s_c, -1) == 1 &&
          s_c.page == 1, "PROJECT PREV wraps to actions");

    printf("test_page_nav_real: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
