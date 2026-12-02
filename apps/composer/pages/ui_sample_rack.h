#ifndef COMPOSER_UI_SAMPLE_RACK_H
#define COMPOSER_UI_SAMPLE_RACK_H

/* TAPE RACK -- SOUND page 2 of the sample engine
 * (the cassette rack design).
 *
 * A horizontal scrolling rack of square cassette cartridges:
 *   [DIR] [01]..[NN] [+] [CLR]
 * turned to with the clicky encoder (the selected cartridge lifts above
 * the others in opaque white and reveals its file name and size), pushed
 * to open the inline action menu, the SD:/Samples picker or the
 * eject-all confirm.  The bottom of the page is the dual-spool cassette
 * window: the 12 MB SDRAM sample pool meter whose spools spin with the
 * transport.
 *
 * The page is encoder-and-buttons only: ui_sound_knob_map() answers a
 * blank 15-slot map here, so the printed knobs sleep.
 *
 * The page is backend-agnostic (the ui_sample.c browser pattern): the
 * frame installs the board backend over model/sample_lib.c and the
 * sample pool; a host test installs a fake.  The backend shape is the
 * engine rack API the ui/smp-engine branch is landing (slot count,
 * per-slot info, add/replace, folder load, eco toggle, unload-and-
 * compact, clear, bytes used/total), so the switch is one file.
 *
 * No malloc, no I/O, no printf; every function is cold -Os on the
 * board (UI_SIZE).  Black and white only: paper/ink/grey/faint/reach,
 * 1 px strokes, BT_18 and BT_9 text.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "ui_mode.h"

#define UI_RACK_SLOTS          64

/* The content rectangle every rack command must sit inside (the frame
 * owns the header above and the key footer below).  The geometry test
 * walks the display list against these four numbers. */
#define UI_RACK_RECT_X0        8
#define UI_RACK_RECT_X1        312
#define UI_RACK_RECT_Y0        40
#define UI_RACK_RECT_Y1        205

/* The tile row: up to 8 square cartridges of 34 px + 4 px gaps rest on
 * y 74; the selected one lifts 12 px.  The rail under them is y 110. */
#define UI_RACK_TILE_Y         74
#define UI_RACK_TILE_LIFT      12
#define UI_RACK_TILE_SIZE      34
#define UI_RACK_TILE_GAP       4
#define UI_RACK_TILE_VISIBLE   8
#define UI_RACK_TILE_RAIL_Y    110

/* The info strip (the lifted cartridge's file name and size). */
#define UI_RACK_INFO_NAME_BASE 140
#define UI_RACK_INFO_SUB_BASE  158

/* The dual-spool cassette meter window pinned at the bottom. */
#define UI_RACK_METER_BOX_X0   8
#define UI_RACK_METER_BOX_X1   76
#define UI_RACK_METER_Y0       172
#define UI_RACK_METER_Y1       204
#define UI_RACK_SPOOL_LX       24
#define UI_RACK_SPOOL_RX       52
#define UI_RACK_SPOOL_CY       188
#define UI_RACK_SPOOL_HUB      3
#define UI_RACK_SPOOL_MAX_R    8

/* Sub-modes of the page (test hooks read them). */
enum {
    UI_RACK_RACK = 0,      /* the tile row                          */
    UI_RACK_MENU,          /* a loaded cartridge's action menu      */
    UI_RACK_CONFIRM,       /* the [CLR] eject-all confirmation     */
    UI_RACK_PICKER,        /* the SD:/Samples picker                */
    UI_RACK_BUSY           /* a load is running                     */
};

typedef struct {
    void *user;
    /* The loaded rack: slots 0..count-1, dense (auto-compacted). */
    int (*slot_count)(void *user);
    const char *(*slot_name)(void *user, int slot);  /* NULL = empty */
    uint32_t (*slot_bytes)(void *user, int slot);
    int (*slot_eco)(void *user, int slot);
    /* The 12.00 MB SDRAM pool. */
    uint32_t (*bytes_used)(void *user);
    uint32_t (*bytes_total)(void *user);
    /* SD:/Samples picker.  folder -1 is the root itself; folder >= 0 is
     * the folder at that index of folder_count(). */
    int (*folder_count)(void *user);
    const char *(*folder_name)(void *user, int folder);
    int (*file_count)(void *user, int folder);
    const char *(*file_name)(void *user, int folder, int index);
    uint32_t (*file_size)(void *user, int folder, int index);
    /* Actions.  0 = started/ok, -2 = busy, -1 = error.  Loads are
     * asynchronous: busy() stays 1 until poll() finishes them. */
    int (*load_file)(void *user, int folder, int index, int slot);
    int (*load_folder)(void *user, int folder, int first_slot);
    int (*toggle_eco)(void *user, int slot);   /* new state, or -1 */
    int (*unload_compact)(void *user, int slot);
    int (*clear)(void *user);
    int (*busy)(void *user);
    int (*progress)(void *user);               /* 0..100, -1 unknown */
    void (*poll)(void *user);
} ui_sample_rack_backend_t;

void ui_sample_rack_set_backend(const ui_sample_rack_backend_t *b, void *user);

/* 1 when c is a sample-engine track on SOUND page 2 (the RACK page). */
int ui_sample_rack_page(const ui_ctx_t *c);

/* The page's four entry points; ui_sound.c delegates to them. */
void ui_sample_rack_draw(ui_ctx_t *c);
void ui_sample_rack_button(ui_ctx_t *c, int btn, bool down);
void ui_sample_rack_encoder(ui_ctx_t *c, int delta);
/* Leaving the page (frame page change) closes any open sub-mode. */
void ui_sample_rack_leave(ui_ctx_t *c);

/* Poll the load state machine (called from the page draw and the app
 * main loop); flips BUSY back to the rack when the loader completes. */
void ui_sample_rack_poll(void);

/* Test hooks. */
int ui_sample_rack_mode(void);
int ui_sample_rack_cursor(void);
const char *ui_sample_rack_status(void);
void ui_sample_rack_reset(void);

#endif /* COMPOSER_UI_SAMPLE_RACK_H */
