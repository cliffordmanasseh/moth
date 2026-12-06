/* One PREV/NEXT mechanism.  The frame dispatcher must move exactly
 * one page for each screen and consume the key at the ends; a screen with no
 * pages must leave PREV/NEXT alone.  This walks every screen with NEXT and
 * back with PREV. */

#include <stdio.h>
#include <string.h>

#include "apps/composer/frame/frame_nav.h"
#include "apps/composer/control/mapping.h"
#include "apps/composer/pages/ui_sound.h"
#include "apps/composer/pages/ui_fxpage.h"
#include "apps/composer/pages/ui_settings.h"
#include "apps/composer/pages/ui_project.h"
#include "apps/composer/pages/ui_mod.h"
#include "apps/composer/pages/ui_session.h"
#include "apps/composer/control/mapping.h"

static int checks, fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

int ui_sound_page_count(const ui_ctx_t *c) { (void)c; return 3; }
int ui_sound_preset_chosen(int track) { (void)track; return 1; }
int ui_sound_is_preset_page(const ui_ctx_t *c) { (void)c; return 0; }
void ui_sound_leave_choice(ui_ctx_t *c) { (void)c; }
int ui_sound_first_cell(const ui_ctx_t *c, int bank)
{
    (void)c;
    return bank < 0 ? 1 : bank + 2;   /* page 0 is the START page */
}
int ui_fxpage_page_count(void) { return 3; }
int ui_fxpage_page_first(int page) { return page * 4; }
int ui_fxpage_picked(void);
void ui_fxpage_back(ui_ctx_t *c);
void ui_fxpage_button(ui_ctx_t *c, int btn, bool down);
int ui_fxpage_step(ui_ctx_t *c, int dir);
int ui_fxpage_picked(void) { return 1; }
void ui_fxpage_back(ui_ctx_t *c) { c->page = 0; c->hl = -1; }
void ui_fxpage_button(ui_ctx_t *c, int btn, bool down)
{
    (void)c; (void)btn; (void)down;
}
int ui_fxpage_step(ui_ctx_t *c, int dir)
{
    int n = 3;
    int p = c->page + dir;

    if (p < 0) p = 0;
    if (p >= n) p = n - 1;
    c->page = p;
    c->hl = p * 4;
    return 1;
}
int ui_mod_matrix_pages(const ui_ctx_t *c) { (void)c; return 1; }
void ui_project_set_page(ui_ctx_t *c, int page) { c->page = page; }
void ui_session_page_changed(ui_ctx_t *c) { (void)c; }
static int page_count_for(frame_screen_t fs, const ui_ctx_t *c)
{
    switch (fs) {
    case FRAME_SCREEN_SOUND: return ui_sound_page_count(c);
    case FRAME_SCREEN_MASTERFX: return ui_fxpage_page_count();
    case FRAME_SCREEN_MIDI:
    case FRAME_SCREEN_SYNC:
    case FRAME_SCREEN_RECSETUP:
    case FRAME_SCREEN_DISPLAY:
    case FRAME_SCREEN_SYSTEM: return 1;
    case FRAME_SCREEN_STEP:
    case FRAME_SCREEN_AUTOM: return c->step_pages;
    case FRAME_SCREEN_PROJECT: return 2;
    case FRAME_SCREEN_SESSION: return UI_SESSION_PAGE_COUNT;
    case FRAME_SCREEN_SONG: return UI_SONG_PAGE_COUNT;
    case FRAME_SCREEN_MOD: return 1;
    default: return 0;
    }
}

static void walk(frame_screen_t fs)
{
    ui_ctx_t c;
    int n;
    int i;

    memset(&c, 0, sizeof c);
    n = page_count_for(fs, &c);
    c.page = 0;
    c.hl = 9;
    if (n <= 1) {
        CHECK(frame_page_step(fs, &c, 1) == 0 && c.page == 0 && c.hl == 9,
              "screen without pages: NEXT does nothing");
        CHECK(frame_page_step(fs, &c, -1) == 0 && c.page == 0 && c.hl == 9,
              "screen without pages: PREV does nothing");
        return;
    }
    for (i = 1; i < n; i++) {
        CHECK(frame_page_step(fs, &c, 1) == 1 && c.page == i,
              "NEXT moves one page");
    }
    if (fs == FRAME_SCREEN_MASTERFX) {
        /* MASTER FX keeps its picker at page 0. */
        CHECK(frame_page_step(fs, &c, 1) == 1 && c.page == n - 1,
              "NEXT at the last page is consumed (picker flow)");
        for (i = n - 2; i >= 0; i--) {
            CHECK(frame_page_step(fs, &c, -1) == 1 && c.page == i,
                  "PREV moves one page back");
        }
        CHECK(frame_page_step(fs, &c, -1) == 1 && c.page == 0,
              "PREV at the first page is consumed (picker flow)");
        return;
    }
    CHECK(frame_page_step(fs, &c, 1) == 1 && c.page == 0,
          "NEXT at the last page wraps to the first");
    CHECK(frame_page_step(fs, &c, -1) == 1 && c.page == n - 1,
          "PREV at the first page wraps to the last");
    for (i = n - 2; i >= 0; i--) {
        CHECK(frame_page_step(fs, &c, -1) == 1 && c.page == i,
              "PREV moves one page back");
    }
}

int main(void)
{
    ui_ctx_t c;
    int fs;

    for (fs = FRAME_SCREEN_NONE; fs < FRAME_SCREEN_COUNT; fs++)
        walk((frame_screen_t)fs);

    memset(&c, 0, sizeof c);
    c.page = 0;
    c.hl = 9;
    CHECK(frame_page_step(FRAME_SCREEN_SOUND, &c, 1) == 1 && c.page == 1 &&
          c.hl == 2, "SOUND NEXT selects the first cell of the page");

    CHECK(frame_screen_from(UI_MODE_SOUND, 0) == FRAME_SCREEN_SOUND,
          "SOUND mode maps to the SOUND screen");
    CHECK(frame_screen_from(UI_MODE_SESSION, 0) == FRAME_SCREEN_SESSION,
          "SESSION mode maps to the one session screen");
    CHECK(frame_page_count(FRAME_SCREEN_SESSION, &c) == 2,
          "SESSION has two pages (CLIPS 1/2, PATTERNS 2/2)");
    CHECK(frame_page_count(FRAME_SCREEN_SONG, &c) == 2,
          "SONG has two pages (arrangement 1/2, knobs 2/2)");
    CHECK(frame_screen_from(UI_MODE_SONG, 0) == FRAME_SCREEN_SONG,
          "SONG keeps its own screen");
    CHECK(frame_screen_from(UI_MODE_FILTER, 0) == FRAME_SCREEN_FILTER,
          "FILTER mode maps to its own screen");
    CHECK(frame_screen_from(UI_MODE_MIDI, 0) == FRAME_SCREEN_MIDI &&
          frame_screen_from(UI_MODE_SYNC, 0) == FRAME_SCREEN_SYNC &&
          frame_screen_from(UI_MODE_RECSETUP, 0) == FRAME_SCREEN_RECSETUP &&
          frame_screen_from(UI_MODE_DISPLAY, 0) == FRAME_SCREEN_DISPLAY &&
          frame_screen_from(UI_MODE_SYSTEM, 0) == FRAME_SCREEN_SYSTEM,
          "each settings page maps to its own one-page screen");
    {
        static ui_ctx_t fc;
        memset(&fc, 0, sizeof fc);
        CHECK(frame_page_count(FRAME_SCREEN_FILTER, &fc) == 1,
              "FILTER is one page (1/1): PREV/NEXT leave the engine walk alone");
        CHECK(frame_page_step(FRAME_SCREEN_FILTER, &fc, 1) == 0,
              "NEXT on FILTER does not walk off the page");
    }
    CHECK(frame_screen_from(UI_MODE_SOUND, 1) == FRAME_SCREEN_MASTERFX,
          "MASTER FX overlay wins over the mode");
    CHECK(frame_screen_from(UI_MODE_SOUND, 2) == FRAME_SCREEN_PROJECT,
          "PROJECT overlay maps to the PROJECT screen");
    CHECK(frame_screen_from(UI_MODE_SOUND, 3) == FRAME_SCREEN_NONE,
          "the retired SETTINGS overlay maps to no screen");
    CHECK(frame_screen_from(UI_MODE_SOUND, 6) == FRAME_SCREEN_MOD,
          "the MOD overlay maps to the MOD screen");

    printf("test_page_nav: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
