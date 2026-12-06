#include "frame_nav.h"
#include "mapping.h"
#include "ui_session.h"

#include "ui_sound.h"
#include "ui_fxpage.h"
#include "ui_project.h"
#include "ui_mod.h"

frame_screen_t frame_screen_from(int mode, int overlay)
{
    switch (overlay) {
    case 1: return FRAME_SCREEN_MASTERFX;
    case 2: return FRAME_SCREEN_PROJECT;
    case 3: return FRAME_SCREEN_NONE;   /* retired SETTINGS overlay */
    case 6: return FRAME_SCREEN_MOD;
    default: break;
    }
    switch (mode) {
    case UI_MODE_STEP: return FRAME_SCREEN_STEP;
    case UI_MODE_AUTOM: return FRAME_SCREEN_AUTOM;
    case UI_MODE_SESSION: return FRAME_SCREEN_SESSION;
    case UI_MODE_SONG: return FRAME_SCREEN_SONG;
    case UI_MODE_MIX: return FRAME_SCREEN_MIX;
    case UI_MODE_SOUND: return FRAME_SCREEN_SOUND;
    case UI_MODE_FILTER: return FRAME_SCREEN_FILTER;
    case UI_MODE_MIDI: return FRAME_SCREEN_MIDI;
    case UI_MODE_SYNC: return FRAME_SCREEN_SYNC;
    case UI_MODE_RECSETUP: return FRAME_SCREEN_RECSETUP;
    case UI_MODE_DISPLAY: return FRAME_SCREEN_DISPLAY;
    case UI_MODE_SYSTEM: return FRAME_SCREEN_SYSTEM;
    default: return FRAME_SCREEN_NONE;
    }
}

int frame_page_count(frame_screen_t screen, const ui_ctx_t *c)
{
    (void)c;
    switch (screen) {
    case FRAME_SCREEN_SOUND: return ui_sound_page_count(c);
    case FRAME_SCREEN_MASTERFX: return ui_fxpage_page_count();
    case FRAME_SCREEN_MOD: return ui_mod_matrix_pages(c);
    case FRAME_SCREEN_STEP:
    case FRAME_SCREEN_AUTOM: return c ? c->step_pages : 0;
    case FRAME_SCREEN_PROJECT: return 2;
    /* SESSION is one mode with two pages: CLIPS (1/2) and PATTERNS (2/2). */
    case FRAME_SCREEN_SESSION: return UI_SESSION_PAGE_COUNT;
    /* SONG: the arrangement view (1/2), then the knob board (2/2). */
    case FRAME_SCREEN_SONG: return UI_SONG_PAGE_COUNT;
    case FRAME_SCREEN_FILTER:
    /* The five settings pages are one page each: the pad opens the page. */
    case FRAME_SCREEN_MIDI:
    case FRAME_SCREEN_SYNC:
    case FRAME_SCREEN_RECSETUP:
    case FRAME_SCREEN_DISPLAY:
    case FRAME_SCREEN_SYSTEM: return 1;
    default: return 0;
    }
}

int frame_page_step(frame_screen_t screen, ui_ctx_t *c, int dir)
{
    int n, page;

    if (!c || dir == 0) return 0;
    if (screen == FRAME_SCREEN_MASTERFX)
        return ui_fxpage_step(c, dir);
    n = frame_page_count(screen, c);
    if (n <= 1) return 0;
    if (screen == FRAME_SCREEN_SOUND && !ui_sound_preset_chosen(c->track) &&
        !ui_sound_is_preset_page(c) && c->page != 0) {
        /* Keep gated tracks out of CORE/ENV pages. */
        c->page = 1;
        c->hl = 1;
        ui_sound_leave_choice(c);
        return 1;
    }
    if (screen == FRAME_SCREEN_SOUND && !ui_sound_preset_chosen(c->track)) {
        if (c->playing || (c->play && c->play->running)) {
            c->page = 1;
            c->hl = 1;
            ui_sound_leave_choice(c);
            return 0;
        }
        if (c->page == 0 && dir > 0) {
            c->page = 1;
            c->hl = 1;
            ui_sound_leave_choice(c);
            return 1;
        }
        if (c->page == 1 && dir < 0) {
            c->page = 0;
            c->hl = 1;
            ui_sound_leave_choice(c);
            return 1;
        }
        return 0;
    }
    /* Page keys wrap on every screen.  The header counter is not the
     * only hint that there is more; NEXT at the end returns to page 1.
     * While playing, SOUND stays off the engine carousel (page 0) since
     * engines may only change when stopped. */
    if (screen == FRAME_SCREEN_SOUND &&
        (c->playing || (c->play && c->play->running))) {
        if (n <= 2) {
            if (c->page == 1) return 0;
            page = 1;
        } else if (c->page <= 0) {
            page = 1;
        } else {
            page = c->page + dir;
            if (page < 1) page = n - 1;
            if (page >= n) page = 1;
        }
    } else {
        page = c->page + dir;
        if (page < 0) page = n - 1;
        if (page >= n) page = 0;
    }
    c->page = page;
    switch (screen) {
    case FRAME_SCREEN_SOUND: {
        /* Frame page 1 is the START page; the banks are pages 2.. */
        c->hl = ui_sound_first_cell(c, page - 1);
        /* NEXT/PREV closes an open Rule E list; it used to stay on
         * screen and the page key looked dead. */
        ui_sound_leave_choice(c);
        break;
    }
    case FRAME_SCREEN_MASTERFX:
        c->hl = ui_fxpage_page_first(page);
        break;
    case FRAME_SCREEN_MOD:
        break;
    case FRAME_SCREEN_STEP:
    case FRAME_SCREEN_AUTOM:
        break;
    case FRAME_SCREEN_SESSION:
    case FRAME_SCREEN_SONG:
        ui_session_page_changed(c);
        break;
    case FRAME_SCREEN_PROJECT:
        ui_project_set_page(c, page);
        break;
    default:
        return 0;
    }
    return 1;
}
