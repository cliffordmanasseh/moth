/* The widget-rect class sweep.
 *
 * Renders every host-linkable screen through its REAL module
 * (enter/button/draw, real project state) at every page, every highlight
 * position the A/B keys can reach, the encoder value extremes, and — for
 * the screens that vary by source — every engine type, every sequencer
 * generator, and every MASTER FX effect.  Every produced display list must pass
 * ui_backend_soft_validate_widget_rects and
 * ui_backend_soft_validate_bt_gaps.
 *
 * Failures print as
 *     FAIL <screen>[/<source>]/page<hl>/<state>: <validator error>
 * and the exit code is 1.  The screens drawn inline in main.c (STEP,
 * AUTOM, MIX, PERFORM, REC overlay) are covered by the twin walk
 * (tools/walk.py) and the Big Type suite.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apps/composer/frame/frame_nav.h"
#include "apps/composer/control/mapping.h"
#include "apps/composer/pages/ui_sound.h"
#include "apps/composer/pages/ui_fxpage.h"
#include "apps/composer/pages/gen_board.h"
#include "apps/composer/pages/gen_board_page.h"
#include "apps/composer/control/step_lane.h"
#include "seq/gen_unified.h"
#include "apps/composer/pages/ui_filter.h"
#include "apps/composer/pages/ui_settings.h"
#include "apps/composer/pages/ui_project.h"
#include "apps/composer/pages/ui_session.h"
#include "apps/composer/control/session_view.h"
#include "apps/composer/frame/ui_textentry.h"
#include "model/model.h"
#include "model/play.h"
#include "model/project.h"
#include "engine/engine.h"
#include "seq/seq.h"
#include "fx/fx.h"

#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"

static proj_project_t s_proj;
static seq_t s_seq;
static engine_t s_engine;
static play_t s_play;
static ui_ctx_t s_c;

static int s_draws, s_fails;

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

/* -------------------------------------------------------------- validate --- */

static int s_text_only;

static int goto_page(frame_screen_t fs, int page, int max_steps)
{
    int guard = 0;

    while (s_c.page != page) {
        if (++guard > max_steps) return 0;
        if (frame_page_step(fs, &s_c, 1) != 1) return 0;
    }
    return 1;
}

static void check_dl(void (*draw)(ui_ctx_t *), const char *tag)
{
    ui_dl_t dl;
    const char *err = NULL;

    ui_dl_init(&dl);
    s_c.dl = &dl;
    s_c.theme = ui_theme_bigtype();
    if (getenv("RECT_SWEEP_TRACE"))
        fprintf(stderr, "draw %d %s\n", s_draws + 1, tag);
    draw(&s_c);
    s_c.dl = NULL;
    if (dl.count == 0) return;         /* module had nothing to draw */
    s_draws++;
    if ((s_draws % 250) == 0)
        fprintf(stderr, "progress: %d display lists\n", s_draws);
    if (s_text_only) {
        /* FLASH B: the text-fit rule is a separate gate (make text-fit) so
         * the pre-existing tile-rect exceptions do not mask a real text
         * overflow, clip or overlap. */
        if (!ui_backend_soft_validate_text_fit(&dl, &err)) {
            s_fails++;
            printf("FAIL %s: %s\n", tag, err ? err : "?");
        }
        return;
    }
    if (!ui_backend_soft_validate_widget_rects(&dl, &err)) {
        s_fails++;
        printf("FAIL %s: %s\n", tag, err ? err : "?");
        return;
    }
    if (!ui_backend_soft_validate_bt_gaps(&dl, &err)) {
        s_fails++;
        printf("FAIL %s: %s\n", tag, err ? err : "?");
    }
    if (!ui_backend_soft_validate_text_fit(&dl, &err)) {
        s_fails++;
        printf("FAIL %s: %s\n", tag, err ? err : "?");
    }
}

/* ----------------------------------------------------------------- sweep --- */

typedef struct {
    const char *name;
    frame_screen_t fs;
    void (*enter)(ui_ctx_t *);
    void (*button)(ui_ctx_t *, int, bool);
    void (*draw)(ui_ctx_t *);
} sweep_screen_t;

static const sweep_screen_t S_SCREENS[] = {
    { "MIDI",     FRAME_SCREEN_MIDI,     ui_midi_enter,     ui_midi_button,     ui_midi_draw },
    { "SYNC",     FRAME_SCREEN_SYNC,     ui_sync_enter,     ui_sync_button,     ui_sync_draw },
    { "RECSETUP", FRAME_SCREEN_RECSETUP, ui_recsetup_enter, ui_recsetup_button, ui_recsetup_draw },
    { "DISPLAY",  FRAME_SCREEN_DISPLAY,  ui_display_enter,  ui_display_button,  ui_display_draw },
    { "SYSTEM",   FRAME_SCREEN_SYSTEM,   ui_system_enter,   ui_system_button,   ui_system_draw },
    { "PROJECT",  FRAME_SCREEN_PROJECT,  ui_project_enter,  ui_project_button,  ui_project_draw },
    { "SESSION",  FRAME_SCREEN_SESSION,  ui_session_enter,  ui_session_button,  ui_session_draw },
    { "SONG",     FRAME_SCREEN_SONG,     ui_session_enter,  ui_session_button,  ui_session_draw },
    { "FILTER",   FRAME_SCREEN_FILTER,   ui_filter_enter,   ui_filter_button,   ui_filter_draw },
};

/* One screen, every page, every hl, encoder / push / extremes. */
static void sweep_screen(const sweep_screen_t *sc, const char *source)
{
    char tag[96];
    int page, n;

    s_c.page = 0;
    s_c.hl = 0;
    if (sc->fs == FRAME_SCREEN_SESSION) s_c.mode = UI_MODE_SESSION;
    else if (sc->fs == FRAME_SCREEN_SONG) s_c.mode = UI_MODE_SONG;
    else if (sc->fs == FRAME_SCREEN_MIDI) s_c.mode = UI_MODE_MIDI;
    else if (sc->fs == FRAME_SCREEN_SYNC) s_c.mode = UI_MODE_SYNC;
    else if (sc->fs == FRAME_SCREEN_RECSETUP) s_c.mode = UI_MODE_RECSETUP;
    else if (sc->fs == FRAME_SCREEN_DISPLAY) s_c.mode = UI_MODE_DISPLAY;
    else if (sc->fs == FRAME_SCREEN_SYSTEM) s_c.mode = UI_MODE_SYSTEM;
    sc->enter(&s_c);
    n = frame_page_count(sc->fs, &s_c);
    if (n < 1) n = 1;
    for (page = 0; page < n; page++) {
        if (!goto_page(sc->fs, page, n + 2)) continue;
        /* hl 0 (arrived) */
        snprintf(tag, sizeof tag, "%s%s/page%d/hl0", sc->name,
                 source ? source : "", s_c.page);
        check_dl(sc->draw, tag);
        /* A/B through every reachable hl position */
        for (int k = 0; k < 12; k++) {
            sc->button(&s_c, UI_BTN_B, true);
            sc->button(&s_c, UI_BTN_B, false);
            snprintf(tag, sizeof tag, "%s%s/page%d/B%d", sc->name,
                     source ? source : "", s_c.page, k + 1);
            check_dl(sc->draw, tag);
        }
        for (int k = 0; k < 12; k++) {
            sc->button(&s_c, UI_BTN_A, true);
            sc->button(&s_c, UI_BTN_A, false);
        }
        /* push + Shift+push states */
        sc->button(&s_c, UI_BTN_ENC, true);
        sc->button(&s_c, UI_BTN_ENC, false);
        snprintf(tag, sizeof tag, "%s%s/page%d/push", sc->name,
                 source ? source : "", s_c.page);
        check_dl(sc->draw, tag);
        s_c.shift = 1;
        sc->button(&s_c, UI_BTN_ENC, true);
        sc->button(&s_c, UI_BTN_ENC, false);
        s_c.shift = 0;
        snprintf(tag, sizeof tag, "%s%s/page%d/shpush", sc->name,
                 source ? source : "", s_c.page);
        check_dl(sc->draw, tag);
    }
    /* value extremes at the first cell of each page */
    for (page = 0; page < n; page++) {
        s_c.page = 0;
        s_c.hl = 0;
        sc->enter(&s_c);
        for (int k = 0; k < page; k++) {
            if (frame_page_step(sc->fs, &s_c, 1) != 1) break;
        }
        /* turn far right, then far left */
        for (int k = 0; k < 12; k++) {
            sc->button(&s_c, UI_BTN_ENC, true);
            sc->button(&s_c, UI_BTN_ENC, false);
        }
        snprintf(tag, sizeof tag, "%s%s/page%d/vmax", sc->name,
                 source ? source : "", page);
        check_dl(sc->draw, tag);
    }
}

static void sweep_all_pages(const sweep_screen_t *sc, const char *source)
{
    sweep_screen(sc, source);
}

/* SOUND with encoder-driven values: pages x hl x min/mid/max. */
static void sweep_sound(int engine_idx)
{
    char source[16];
    proj_track_t *tr = &s_proj.track[0];

    snprintf(source, sizeof source, "/%s", engine_type(engine_idx)->name);
    /* Direct assignment like a project load; enter adopts the params. */
    tr->engine = (uint8_t)engine_idx;
    tr->type = (uint8_t)engine_idx;
    tr->param_count = 0;
    s_c.page = 0;
    s_c.hl = 0;
    ui_sound_set_preset_chosen(0, 1);
    ui_sound_enter(&s_c);
    {
        int n = ui_sound_page_count(&s_c);
        char tag[96];
        int page;

        if (n < 1) n = 1;
        for (page = 0; page < n; page++) {
            if (!goto_page(FRAME_SCREEN_SOUND, page, n + 2)) continue;
            snprintf(tag, sizeof tag, "SOUND%s/page%d/hl0", source, s_c.page);
            check_dl(ui_sound_draw, tag);
            for (int k = 0; k < 12; k++) {
                ui_sound_button(&s_c, UI_BTN_B, true);
                ui_sound_button(&s_c, UI_BTN_B, false);
                snprintf(tag, sizeof tag, "SOUND%s/page%d/B%d", source,
                         s_c.page, k + 1);
                check_dl(ui_sound_draw, tag);
            }
            for (int k = 0; k < 12; k++) {
                ui_sound_button(&s_c, UI_BTN_A, true);
                ui_sound_button(&s_c, UI_BTN_A, false);
            }
            /* value extremes on the page's first cell: full right, then
             * full left, then back to defaults (re-enter). */
            {
                int pages_backup = s_c.page;

                for (int k = 0; k < 16; k++) ui_sound_encoder(&s_c, 32);
                snprintf(tag, sizeof tag, "SOUND%s/page%d/vmax", source,
                         pages_backup);
                check_dl(ui_sound_draw, tag);
                for (int k = 0; k < 32; k++) ui_sound_encoder(&s_c, -32);
                snprintf(tag, sizeof tag, "SOUND%s/page%d/vmin", source,
                         pages_backup);
                check_dl(ui_sound_draw, tag);
                s_c.page = 0;
                s_c.hl = 0;
                ui_sound_enter(&s_c);
                for (int k = 0; k < pages_backup; k++) {
                    if (frame_page_step(FRAME_SCREEN_SOUND, &s_c, 1) != 1)
                        break;
                }
            }
        }
    }
}

/* Unified STEP page, GEN half: every source, both value extremes, carousel
 * closed and open.  The page is drawn inline in the app, so this sweep is the
 * text-fit gate's only look at it. */
static void draw_gen_page(ui_ctx_t *c)
{
    static gen_page_view_t v;

    gen_board_view(&v, 0, 0, 0, 0, -1);
    ui_snprintf(v.context, sizeof v.context, "T01 GEN");
    gen_board_page_draw(c->dl, ui_theme_bigtype(), &v);
}

static void sweep_gen(void)
{
    proj_project_t *p = proj_get();
    proj_pattern_t *pat;

    proj_init(p);
    step_lane_init();
    gen_board_init();
    pat = proj_pattern(p, 0, p->track[0].active);
    step_lane_enter(0, pat);
    for (int g = 1; g < gen_board_source_count(); g++) {
        seq_ugen_state_t *st = &p->track[0].ugen;

        (void)seq_ugen_set_source(p, 0, (int)p->track[0].active, g, 1);
        for (int hi = 0; hi < 2; hi++) {
            char tag[64];

            for (int i = 0; i < GEN_PARAMS; i++) {
                const gen_param_t *gp = gen_board_param(g, i);

                if (gp) st->algo[i] = hi ? gp->max : gp->min;
            }
            st->scale = hi ? SEQ_UGEN_SCALE_CHROMATIC : SEQ_UGEN_SCALE_LOCK;
            st->voices = hi ? 8u : 1u;
            st->oct_range = hi ? SEQ_UGEN_OCT_MAX : SEQ_UGEN_OCT_MIN;
            st->seed = hi ? SEQ_UGEN_SEED_MAX : 0u;
            (void)seq_ugen_fill(p, 0, (int)p->track[0].active);
            gen_board_prepare(0, pat, 0);
            snprintf(tag, sizeof tag, "GEN/g%d/%s/closed", g, hi ? "max" : "min");
            check_dl(draw_gen_page, tag);
            gen_board_page(0)->car_open = 1;
            gen_board_page(0)->focus = (uint8_t)g;
            snprintf(tag, sizeof tag, "GEN/g%d/%s/open", g, hi ? "max" : "min");
            check_dl(draw_gen_page, tag);
            gen_board_page(0)->car_open = 0;
        }
    }
    (void)seq_ugen_set_source(p, 0, (int)p->track[0].active, 0, 1);
    gen_board_page(0)->car_open = 1;
    check_dl(draw_gen_page, "GEN/step/open");
    gen_board_page(0)->car_open = 0;
}

/* FX section: both carousels and every board x highlight x extremes. */
static void sweep_fx(void)
{
    char tag[96];

    for (int root = 0; root < 4; root++) {
        s_c.page = 0;
        s_c.hl = 0;
        ui_fxpage_reset();
        ui_fxpage_enter(&s_c);
        while (ui_fxpage_root() != root) ui_fxpage_encoder(&s_c, 1);
        snprintf(tag, sizeof tag, "FX/c1/r%d", root);
        check_dl(ui_fxpage_draw, tag);
        ui_fxpage_button(&s_c, UI_BTN_ENC, true);
        snprintf(tag, sizeof tag, "FX/c1/r%d/next", root);
        check_dl(ui_fxpage_draw, tag);
        ui_fxpage_button(&s_c, UI_BTN_A, true);
        snprintf(tag, sizeof tag, "FX/c1/r%d/back", root);
        check_dl(ui_fxpage_draw, tag);
    }

    for (int idx = 0; idx < UI_FX_INSERT_COUNT; idx++) {
        s_c.page = 0;
        s_c.hl = 0;
        ui_fxpage_reset();
        ui_fxpage_enter(&s_c);
        ui_fxpage_button(&s_c, UI_BTN_ENC, true);       /* CAROUSEL_2 */
        ui_fxpage_encoder(&s_c, idx - ui_fxpage_c2_index());
        snprintf(tag, sizeof tag, "FX/c2/%02d", idx);
        check_dl(ui_fxpage_draw, tag);
        if (idx == 0) continue;
        ui_fxpage_button(&s_c, UI_BTN_ENC, true);       /* load + board */
        snprintf(tag, sizeof tag, "FX/c2/%02d/board", idx);
        check_dl(ui_fxpage_draw, tag);
        for (int k = 0; k < 15; k++) {
            if (!ui_fxpage_slot_populated(ui_fxpage_active_board(), k))
                continue;
            ui_fxpage_button(&s_c, UI_BTN_PAGE_DOWN, true);
            snprintf(tag, sizeof tag, "FX/c2/%02d/hl%d", idx, k);
            check_dl(ui_fxpage_draw, tag);
        }
        for (int k = 0; k < 15; k++) {
            if (!ui_fxpage_slot_populated(ui_fxpage_active_board(), k))
                continue;
            ui_fxpage_knob(&s_c, k, 64, 0);
        }
        snprintf(tag, sizeof tag, "FX/c2/%02d/max", idx);
        check_dl(ui_fxpage_draw, tag);
        for (int k = 0; k < 15; k++) {
            if (!ui_fxpage_slot_populated(ui_fxpage_active_board(), k))
                continue;
            ui_fxpage_knob(&s_c, k, -128, 0);
        }
        snprintf(tag, sizeof tag, "FX/c2/%02d/min", idx);
        check_dl(ui_fxpage_draw, tag);
        ui_fxpage_button(&s_c, UI_BTN_PLAY, true);      /* bypass state */
        snprintf(tag, sizeof tag, "FX/c2/%02d/byp", idx);
        check_dl(ui_fxpage_draw, tag);
    }
}

int main(void)
{
    s_text_only = (getenv("RECT_SWEEP_TEXT_ONLY") != NULL);
    setup();

    /* the source-independent screens */
    for (unsigned i = 0; i < sizeof S_SCREENS / sizeof S_SCREENS[0]; i++)
        sweep_all_pages(&S_SCREENS[i], NULL);

    /* SOUND: every engine type */
    for (int e = 0; e < engine_type_count(); e++) sweep_sound(e);

    /* GEN: every generator */
    sweep_gen();

    /* MASTER FX: every effect */
    sweep_fx();

    /* TEXTENTRY (default state) */
    s_c.page = 0;
    s_c.hl = 0;
    ui_textentry_open("NAME", "GLASS PAD", 15,
                      UI_TEXT_CHARSET_LABEL, NULL, NULL);
    check_dl(ui_textentry_draw, "TEXTENTRY/entry");
    for (int k = 0; k < 12; k++) {
        ui_textentry_button(&s_c, UI_BTN_B, true);
        ui_textentry_button(&s_c, UI_BTN_B, false);
        check_dl(ui_textentry_draw, "TEXTENTRY/B");
    }
    ui_textentry_close();

    printf("rect-sweep: %d display lists, %d failures\n", s_draws, s_fails);
    return s_fails ? 1 : 0;
}
