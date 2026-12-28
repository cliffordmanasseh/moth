/* TAPE RACK -- the sample engine's SOUND page 2 (the cassette cartridge
 * loader).  See ui_sample_rack.h for the design contract and
 * the design mockup for the look.
 *
 * Black and white only: ink/grey/faint/reach on the paper theme, 1 px
 * strokes, BT_18 for the lifted cartridge's name and list row labels,
 * BT_9 for everything else.  No malloc, no I/O, no printf.
 */
#include "ui_sample_rack.h"

#include <string.h>

#include "ui/ui_fmt.h"
#include "ui/bt/bt_common.h"
#include "rt/fastmath.h"
#include "engine.h"

#if defined(__arm__)
#define RACK_SDRAM __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define RACK_SDRAM
#endif

/* ------------------------------------------------------------- state --- */

enum { RACK_ROW_BACK = 0, RACK_ROW_FOLDER, RACK_ROW_FILE };

enum {
    LOAD_NONE = 0,
    LOAD_APPEND,     /* a fresh cartridge from [+]           */
    LOAD_REPLACE,    /* a swap in place from the menu        */
    LOAD_FOLDER      /* the sequential folder batch          */
};

typedef struct {
    const ui_sample_rack_backend_t *b;
    void *user;
    uint8_t have;             /* a backend is installed            */
    uint8_t mode;             /* UI_RACK_*                         */
    uint8_t load_kind;        /* LOAD_*                            */
    uint8_t picker_kind;      /* 0 = file pick, 1 = folder pick    */
    uint8_t spin;             /* spool phase, 1/256 turns          */
    int8_t picker_dir;        /* -1 = SD:/Samples root             */
    int8_t replace_slot;      /* -1 = append                       */
    int8_t menu_slot;         /* slot the action menu is open on   */
    int cursor;              /* the rack tile cursor              */
    int sel;                  /* row cursor in the list sub-modes  */
    char status[24];          /* one-line toast, "" = none         */
    char loading[24];         /* what the busy view names          */
} rack_state_t;

static rack_state_t s RACK_SDRAM;

/* ----------------------------------------------------------- helpers --- */

UI_SIZE static int clamp_i(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

UI_SIZE static int slot_count(void)
{
    return (s.have && s.b->slot_count) ? s.b->slot_count(s.user) : 0;
}

/* [DIR] [01..NN] [+] [CLR]: the [+] is only present while NN < 64. */
UI_SIZE static int item_count(int n)
{
    return n + (n < UI_RACK_SLOTS ? 3 : 2);
}

UI_SIZE static int picker_rows(void)
{
    int folders, files;

    if (!s.have) return 1;
    folders = s.b->folder_count ? s.b->folder_count(s.user) : 0;
    if (folders < 0) folders = 0;
    if (s.picker_dir >= 0) {
        files = s.b->file_count ? s.b->file_count(s.user, s.picker_dir) : 0;
        return 1 + (files > 0 ? files : 0);
    }
    files = s.b->file_count ? s.b->file_count(s.user, -1) : 0;
    return 1 + folders + (files > 0 ? files : 0);
}

/* Row sel -> (kind, index).  Row 0 is always the back row. */
UI_SIZE static void picker_row(int row, int *kind, int *idx)
{
    int folders;

    *kind = RACK_ROW_BACK;
    *idx = -1;
    if (row <= 0) return;
    folders = s.b->folder_count ? s.b->folder_count(s.user) : 0;
    if (folders < 0) folders = 0;
    if (s.picker_dir >= 0) {
        *kind = RACK_ROW_FILE;
        *idx = row - 1;
        return;
    }
    if (row <= folders) {
        *kind = RACK_ROW_FOLDER;
        *idx = row - 1;
        return;
    }
    *kind = RACK_ROW_FILE;
    *idx = row - 1 - folders;
}

UI_SIZE static int sample_engine_id(void)
{
    static int id = -2;

    if (id == -2) id = engine_type_find("sample");
    return id;
}

int ui_sample_rack_page(const ui_ctx_t *c)
{
    if (!c || !c->p || c->track < 0 || c->track >= PROJ_TRACKS) return 0;
    if (c->page != 1) return 0;
    return (int)c->p->track[c->track].engine == sample_engine_id();
}

/* ------------------------------------------------------------ drawing --- */

/* One cassette cartridge tile.  `kind` 0 DIR, 1 slot, 2 add, 3 clear.
 * The selected tile is drawn crisp opaque white (ink) with black
 * internals and lifted 12 px above the resting row. */
UI_SIZE static void draw_tile(ui_dl_t *dl, const ui_theme_t *t,
                              int kind, int slot, int x, int selected,
                              int empty_rack)
{
    const int size = UI_RACK_TILE_SIZE;
    const int top = UI_RACK_TILE_Y - (selected ? UI_RACK_TILE_LIFT : 0);
    const int x1 = x + size - 1;
    const int y1 = top + size - 1;
    uint32_t fg = selected ? t->onInk : t->grey;
    ui_role_t frole = selected ? UI_ROLE_ON_INK : UI_ROLE_GREY;

    if (selected) {
        gfx_rect(dl, x, top, x1, y1, t->ink, UI_ROLE_INK);
    } else {
        uint32_t edge = (kind == 2) ? t->faint
                        : (kind == 3 && empty_rack) ? t->faint : t->grey;
        ui_role_t erole = (kind == 2 || (kind == 3 && empty_rack))
                          ? UI_ROLE_FAINT : UI_ROLE_GREY;

        bt_rect_outline(dl, x, top, x1, y1, edge, erole);
    }

    if (kind == 0) {
        /* DIR: a folder silhouette. */
        int xy[14];

        xy[0] = x + 8;  xy[1]  = top + 11;
        xy[2] = x + 15; xy[3]  = top + 11;
        xy[4] = x + 17; xy[5]  = top + 14;
        xy[6] = x + 25; xy[7]  = top + 14;
        xy[8] = x + 25; xy[9]  = top + 21;
        xy[10] = x + 8; xy[11] = top + 21;
        xy[12] = x + 8; xy[13] = top + 11;
        gfx_strip(dl, xy, 7, 16, fg, frole);
        bt_text_center(dl, x + size / 2, top + size - 3, UI_FONT_BT_9,
                       fg, "DIR", 0, frole);
    } else if (kind == 1) {
        /* A loaded cartridge: label stripe + the two spool holes + the
         * slot number. */
        uint32_t stripe = selected ? t->onInk : t->reach;
        ui_role_t srole = selected ? UI_ROLE_ON_INK : UI_ROLE_REACH;

        gfx_rect(dl, x + 2, top + 2, x1 - 2, top + 5, stripe, srole);
        bt_dot(dl, x + 11, top + 14, 2, fg, frole);
        bt_dot(dl, x + 22, top + 14, 2, fg, frole);
        {
            char num[4];

            ui_snprintf(num, sizeof num, "%02d", slot + 1);
            bt_text_center(dl, x + size / 2, top + size - 3, UI_FONT_BT_9,
                           fg, num, 0, frole);
        }
    } else if (kind == 2) {
        /* The blank cassette: a big crisp plus. */
        gfx_line(dl, x + 12, top + 16, x + 20, top + 16, fg, frole);
        gfx_line(dl, x + 16, top + 12, x + 16, top + 20, fg, frole);
    } else {
        /* CLR: the eject cross. */
        gfx_line(dl, x + 12, top + 11, x + 21, top + 20, fg, frole);
        gfx_line(dl, x + 21, top + 11, x + 12, top + 20, fg, frole);
        bt_text_center(dl, x + size / 2, top + size - 3, UI_FONT_BT_9,
                       fg, "CLR", 0, frole);
    }
}

UI_SIZE static int tile_kind(int item, int n, int *slot)
{
    *slot = 0;
    if (item == 0) return 0;
    if (item <= n) { *slot = item - 1; return 1; }
    if (item == n + 1 && n < UI_RACK_SLOTS) return 2;
    return 3;       /* a full 64-tape rack has no [+] before [CLR] */
}

/* The horizontal cartridge row + the lifted cartridge's info strip. */
UI_SIZE static void draw_rack(ui_dl_t *dl, const ui_theme_t *t,
                              int n, int cursor)
{
    int count = item_count(n);
    int visible = count < UI_RACK_TILE_VISIBLE ? count
                                              : UI_RACK_TILE_VISIBLE;
    int start = count > UI_RACK_TILE_VISIBLE
        ? clamp_i(cursor - UI_RACK_TILE_VISIBLE / 2, 0,
                  count - UI_RACK_TILE_VISIBLE)
        : 0;
    int roww = visible * UI_RACK_TILE_SIZE + (visible - 1) * UI_RACK_TILE_GAP;
    int x0 = (UI_SCREEN_W - roww) / 2;
    int sel_off = cursor - start;

    if (sel_off < 0 || sel_off >= visible)
        sel_off = clamp_i(visible - 1, 0, UI_RACK_TILE_VISIBLE - 1);

    /* The cassette-deck rail the cartridges rest on. */
    gfx_rect(dl, UI_RACK_RECT_X0, UI_RACK_TILE_RAIL_Y, UI_RACK_RECT_X1,
             UI_RACK_TILE_RAIL_Y + 1, t->faint, UI_ROLE_FAINT);

    /* The selected cartridge is drawn last so it sits cleanly on top
     * of its neighbours. */
    for (int i = 0; i < visible; i++) {
        int kind, slot;

        if (i == sel_off) continue;
        kind = tile_kind(start + i, n, &slot);
        draw_tile(dl, t, kind, slot, x0 + i * (UI_RACK_TILE_SIZE +
                    UI_RACK_TILE_GAP), 0, n == 0);
    }
    {
        int kind, slot;

        kind = tile_kind(cursor, n, &slot);
        draw_tile(dl, t, kind, slot, x0 + sel_off * (UI_RACK_TILE_SIZE +
                    UI_RACK_TILE_GAP), 1, n == 0);
    }

    /* Scroll chevrons when the rack is longer than the window.  They
     * sit clear above the lifted cartridge (top y 62). */
    if (start > 0)
        bt_text(dl, UI_RACK_RECT_X0, UI_RACK_TILE_Y - UI_RACK_TILE_LIFT - 4,
                UI_FONT_BT_9, t->grey, "<", 0, UI_ROLE_GREY);
    if (start + visible < count)
        bt_text_right(dl, UI_RACK_RECT_X1 - 4,
                      UI_RACK_TILE_Y - UI_RACK_TILE_LIFT - 4,
                      UI_FONT_BT_9, t->grey, ">", 0, UI_ROLE_GREY);

    /* The info strip under the rail: what the lifted cartridge is. */
    {
        char name[48];
        char sub[48];

        if (!s.have) {
            ui_snprintf(name, sizeof name, "NO RACK BACKEND");
            ui_snprintf(sub, sizeof sub, "SAMPLE ENGINE PAGE PENDING");
        } else if (cursor == 0) {
            ui_snprintf(name, sizeof name, "LOAD FOLDER");
            ui_snprintf(sub, sizeof sub, "SD:/SAMPLES/ - FOLDER PICK");
        } else if (cursor <= n) {
            const char *nm = s.b->slot_name ? s.b->slot_name(s.user,
                                                            cursor - 1) : "?";
            uint32_t bytes = s.b->slot_bytes ?
                             s.b->slot_bytes(s.user, cursor - 1) : 0;
            int eco = s.b->slot_eco ? s.b->slot_eco(s.user, cursor - 1) : 0;
            unsigned kb = (unsigned)((bytes + 512u) / 1024u);

            ui_snprintf(name, sizeof name, "%s", nm ? nm : "-");
            if (gfx_text_w(UI_FONT_BT_18, name) >
                UI_RACK_RECT_X1 - UI_RACK_RECT_X0 - 4)
                ui_truncate_utf8(name,
                                 UI_RACK_RECT_X1 - UI_RACK_RECT_X0 - 4,
                                 UI_FONT_BT_18);
            ui_snprintf(sub, sizeof sub, "#%02d %uKB %s", cursor, kb,
                        eco ? "ECO 9.5K" : "FULL 44K");
        } else if (cursor == n + 1) {
            ui_snprintf(name, sizeof name, "ADD TAPE %02d", n + 1);
            ui_snprintf(sub, sizeof sub, "SD:/SAMPLES/ - WAV PICK");
        } else {
            ui_snprintf(name, sizeof name, "REMOVE ALL");
            if (n == 0)
                ui_snprintf(sub, sizeof sub, "RACK EMPTY - NOTHING TO EJECT");
            else
                ui_snprintf(sub, sizeof sub, "PUSH: EJECT %d TAPES", n);
        }
        if (s.status[0]) ui_snprintf(sub, sizeof sub, "%s", s.status);
        bt_text_center(dl, UI_SCREEN_W / 2, UI_RACK_INFO_NAME_BASE,
                       UI_FONT_BT_18, t->ink, name, 0, UI_ROLE_INK);
        bt_text_center(dl, UI_SCREEN_W / 2, UI_RACK_INFO_SUB_BASE,
                       UI_FONT_BT_9, t->grey, sub, 0, UI_ROLE_GREY);
    }
}

/* One list row (menu, confirm, picker).  The selected row inverts. */
UI_SIZE static void draw_rows(ui_dl_t *dl, const ui_theme_t *t,
                              const char lab[4][24], const char meta[4][24],
                              int rows, int sel)
{
    for (int i = 0; i < rows; i++) {
        int y0 = UI_RACK_RECT_Y0 + i * 26;
        int is_sel = (i == sel);

        if (is_sel)
            gfx_rect(dl, 10, y0, 310, y0 + 22, t->ink, UI_ROLE_INK);
        bt_text(dl, 16, y0 + 19, UI_FONT_BT_18,
                is_sel ? t->onInk : t->ink, lab[i], 0,
                is_sel ? UI_ROLE_ON_INK : UI_ROLE_INK);
        if (meta[i][0])
            bt_text_right(dl, 302, y0 + 19, UI_FONT_BT_9,
                          is_sel ? t->onInk : t->grey, meta[i], 0,
                          is_sel ? UI_ROLE_ON_INK : UI_ROLE_GREY);
    }
}

/* The cartridge action menu: replace, eco, unload, back. */
UI_SIZE static void draw_menu(ui_dl_t *dl, const ui_theme_t *t, int slot)
{
    char lab[4][24];
    char meta[4][24];
    uint32_t bytes = s.b->slot_bytes ? s.b->slot_bytes(s.user, slot) : 0;
    int eco = s.b->slot_eco ? s.b->slot_eco(s.user, slot) : 0;
    unsigned kb = (unsigned)((((eco ? bytes : bytes * 3u) / 10u) + 512u) /
                             1024u);

    memset(lab, 0, sizeof lab);
    memset(meta, 0, sizeof meta);
    ui_snprintf(lab[0], sizeof lab[0], "REPLACE FROM SD");
    ui_snprintf(meta[0], sizeof meta[0], "SWAP");
    ui_snprintf(lab[1], sizeof lab[1], "%s",
                eco ? "SWITCH TO FULL 44K" : "CONVERT TO ECO 9.5K");
    ui_snprintf(meta[1], sizeof meta[1], "%uKB", kb);
    ui_snprintf(lab[2], sizeof lab[2], "UNLOAD + SHIFT LEFT");
    ui_snprintf(meta[2], sizeof meta[2], "REMOVE");
    ui_snprintf(lab[3], sizeof lab[3], "BACK TO TAPE RACK");
    ui_snprintf(meta[3], sizeof meta[3], "ESC");
    s.sel = clamp_i(s.sel, 0, 3);
    draw_rows(dl, t, lab, meta, 4, s.sel);
}

UI_SIZE static void draw_confirm(ui_dl_t *dl, const ui_theme_t *t, int n)
{
    char lab[4][24];
    char meta[4][24];

    memset(lab, 0, sizeof lab);
    memset(meta, 0, sizeof meta);
    ui_snprintf(lab[0], sizeof lab[0], "EJECT ALL %d TAPES", n);
    ui_snprintf(meta[0], sizeof meta[0], "CLEAR");
    ui_snprintf(lab[1], sizeof lab[1], "CANCEL");
    ui_snprintf(meta[1], sizeof meta[1], "BACK");
    s.sel = clamp_i(s.sel, 0, 1);
    draw_rows(dl, t, lab, meta, 2, s.sel);
}

/* The SD:/Samples picker: row 0 back (or ../SAMPLES inside a folder),
 * then folders (root only) and .wav files. */
UI_SIZE static void draw_picker(ui_dl_t *dl, const ui_theme_t *t)
{
    char lab[4][24];
    char meta[4][24];
    int rows = picker_rows();
    int sel = clamp_i(s.sel, 0, rows - 1);
    int start = clamp_i(sel - 1, 0, rows > 4 ? rows - 4 : 0);

    s.sel = sel;
    memset(lab, 0, sizeof lab);
    memset(meta, 0, sizeof meta);
    for (int i = 0; i < 4; i++) {
        int row = start + i;
        int kind, idx;

        if (row >= rows) break;
        picker_row(row, &kind, &idx);
        if (kind == RACK_ROW_BACK) {
            ui_snprintf(lab[i], sizeof lab[i], "%s",
                        s.picker_dir >= 0 ? "../SAMPLES" : "BACK TO RACK");
            ui_snprintf(meta[i], sizeof meta[i], "%s",
                        s.picker_dir >= 0 ? "DIR" : "ESC");
        } else if (kind == RACK_ROW_FOLDER) {
            const char *nm = s.b->folder_name ?
                             s.b->folder_name(s.user, idx) : "?";

            ui_snprintf(lab[i], sizeof lab[i], "%s", nm ? nm : "?");
            ui_snprintf(meta[i], sizeof meta[i], "DIR");
        } else {
            int folder = s.picker_dir;
            const char *nm = s.b->file_name ?
                             s.b->file_name(s.user, folder, idx) : "?";
            uint32_t sz = s.b->file_size ?
                          s.b->file_size(s.user, folder, idx) : 0;

            if (folder >= 0 && nm) {
                const char *slash = strrchr(nm, '/');

                if (slash) nm = slash + 1;
            }
            ui_snprintf(lab[i], sizeof lab[i], "%s", nm ? nm : "?");
            ui_snprintf(meta[i], sizeof meta[i], "%uKB",
                        (unsigned)((sz + 512u) / 1024u));
        }
        if (gfx_text_w(UI_FONT_BT_18, lab[i]) > 240)
            ui_truncate_utf8(lab[i], 240, UI_FONT_BT_18);
    }
    draw_rows(dl, t, lab, meta, rows > 4 ? 4 : rows, sel - start);
}

UI_SIZE static void draw_busy(ui_dl_t *dl, const ui_theme_t *t)
{
    char sub[48];
    int pct = s.b->progress ? s.b->progress(s.user) : -1;

    if (pct >= 0)
        ui_snprintf(sub, sizeof sub, "LOADING %d%%", pct);
    else
        ui_snprintf(sub, sizeof sub, "SAMPLE BUSY - WAIT");
    bt_text_center(dl, UI_SCREEN_W / 2, 100, UI_FONT_BT_18, t->ink,
                   s.loading[0] ? s.loading : "LOADING", 0, UI_ROLE_INK);
    bt_text_center(dl, UI_SCREEN_W / 2, 124, UI_FONT_BT_9, t->grey, sub, 0,
                   UI_ROLE_GREY);
}

/* The dual-spool cassette window: the 12 MB pool meter.  The left spool
 * (the tape already loaded) grows with the pool, the right spool
 * shrinks; the hub teeth turn with the transport. */
UI_SIZE static void draw_meter(ui_dl_t *dl, const ui_theme_t *t,
                               int n, int playing)
{
    uint32_t used = s.b->bytes_used ? s.b->bytes_used(s.user) : 0;
    uint32_t total = s.b->bytes_total ? s.b->bytes_total(s.user) : 0;
    int frac;
    int rl, rr;
    char txt[24];

    if (total == 0) total = 1;
    {
        uint32_t u = used, tot = total;

        if (u > tot) u = tot;
        while (tot > 4000000u) {
            u >>= 1;
            tot >>= 1;
        }
        frac = (int)((u * 1000u + tot / 2u) / tot);
    }
    if (frac < 0) frac = 0;
    if (frac > 1000) frac = 1000;
    rl = UI_RACK_SPOOL_HUB + 1 +
         (int)gfx_lroundf((float)frac * 0.001f *
                           (float)(UI_RACK_SPOOL_MAX_R - UI_RACK_SPOOL_HUB - 1));
    rr = UI_RACK_SPOOL_HUB + 1 +
         (int)gfx_lroundf((1.0f - (float)frac * 0.001f) *
                           (float)(UI_RACK_SPOOL_MAX_R - UI_RACK_SPOOL_HUB - 1));

    /* The cassette window housing and the tape ribbon. */
    bt_rect_outline(dl, UI_RACK_METER_BOX_X0, UI_RACK_METER_Y0,
                   UI_RACK_METER_BOX_X1, UI_RACK_METER_Y1, t->grey,
                   UI_ROLE_GREY);
    gfx_line(dl, UI_RACK_SPOOL_LX, UI_RACK_SPOOL_CY - rl,
             UI_RACK_SPOOL_RX, UI_RACK_SPOOL_CY - rr, t->grey,
             UI_ROLE_GREY);

    /* Both spools: the tape disc + the hub + 3 hub teeth.  The teeth
     * hold still while the transport is stopped and turn with it
     * while it plays. */
    for (int sp = 0; sp < 2; sp++) {
        int cx = sp == 0 ? UI_RACK_SPOOL_LX : UI_RACK_SPOOL_RX;
        int r = sp == 0 ? rl : rr;
        uint32_t disc = sp == 0 ? t->ink : t->grey;
        ui_role_t drole = sp == 0 ? UI_ROLE_INK : UI_ROLE_GREY;
        int phase = playing ? s.spin : 0;

        bt_dot(dl, cx, UI_RACK_SPOOL_CY, r, disc, drole);
        bt_dot(dl, cx, UI_RACK_SPOOL_CY, UI_RACK_SPOOL_HUB, t->paper,
               UI_ROLE_PAPER);
        for (int k = 0; k < 3; k++) {
            float a = (float)(((phase + (uint8_t)(k * 85)) & 255)) *
                      (6.2831853f / 256.0f);
            int tx = cx + (int)gfx_lroundf(fast_cosf(a) *
                        (float)UI_RACK_SPOOL_HUB);
            int ty = UI_RACK_SPOOL_CY +
                     (int)gfx_lroundf(fast_sinf(a) *
                        (float)UI_RACK_SPOOL_HUB);

            gfx_line(dl, cx, UI_RACK_SPOOL_CY, tx, ty, t->grey,
                     UI_ROLE_GREY);
        }
    }

    /* The exact pool figure and the slot count, then the bar. */
    {
        const uint32_t mib = 1024u * 1024u;
        unsigned used_c = (unsigned)(((uint64_t)used * 100u + mib / 2u) / mib);
        unsigned tot_c = (unsigned)(((uint64_t)total * 100u + mib / 2u) / mib);

        ui_snprintf(txt, sizeof txt, "TAPE %u.%02u/%u.%02u MB",
                    used_c / 100u, used_c % 100u,
                    tot_c / 100u, tot_c % 100u);
    }
    bt_text(dl, 84, UI_RACK_METER_Y0 + 12, UI_FONT_BT_9, t->ink, txt, 0,
            UI_ROLE_INK);
    ui_snprintf(txt, sizeof txt, "%d/64 SLOTS", n);
    bt_text_right(dl, UI_RACK_RECT_X1 - 4, UI_RACK_METER_Y0 + 12,
                  UI_FONT_BT_9, t->grey, txt, 0, UI_ROLE_GREY);
    gfx_rect(dl, 84, UI_RACK_METER_Y1 - 8, UI_RACK_RECT_X1,
             UI_RACK_METER_Y1 - 5, t->faint, UI_ROLE_FAINT);
    if (frac > 0) {
        int w = ((UI_RACK_RECT_X1 - 84) * frac) / 1000;

        if (w < 1) w = 1;
        gfx_rect(dl, 84, UI_RACK_METER_Y1 - 8, 84 + w, UI_RACK_METER_Y1 - 5,
                 t->ink, UI_ROLE_INK);
    }
}

/* The header context of the current sub-mode. */
UI_SIZE static void header_ctx(const ui_ctx_t *c, char *out, size_t cap)
{
    if (!s.have) {
        ui_snprintf(out, cap, "T%02d", c->track + 1);
        return;
    }
    if (s.mode == UI_RACK_MENU)
        ui_snprintf(out, cap, "T%02d TAPE #%02d", c->track + 1,
                    s.menu_slot + 1);
    else if (s.mode == UI_RACK_CONFIRM)
        ui_snprintf(out, cap, "T%02d EJECT ALL?", c->track + 1);
    else if (s.mode == UI_RACK_BUSY)
        ui_snprintf(out, cap, "T%02d SAMPLE BUSY", c->track + 1);
    else if (s.mode == UI_RACK_PICKER && s.picker_dir >= 0) {
        const char *nm = s.b->folder_name ?
                         s.b->folder_name(s.user, s.picker_dir) : NULL;

        if (nm && nm[0]) {
            char upper[20];
            size_t i;

            for (i = 0; i + 1 < sizeof upper && nm[i]; i++)
                upper[i] = (char)((nm[i] >= 'a' && nm[i] <= 'z')
                                  ? nm[i] - 'a' + 'A' : nm[i]);
            upper[i] = 0;
            ui_snprintf(out, cap, "SD:/SAMPLES/%s/", upper);
        } else {
            ui_snprintf(out, cap, "SD:/SAMPLES/");
        }
    } else if (s.mode == UI_RACK_PICKER && s.picker_kind != 0)
        ui_snprintf(out, cap, "SD:/SAMPLES/ FOLDERS");
    else if (s.mode == UI_RACK_PICKER)
        ui_snprintf(out, cap, "SD:/SAMPLES/");
    else
        ui_snprintf(out, cap, "T%02d TAPE RACK", c->track + 1);
}

UI_SIZE void ui_sample_rack_draw(ui_ctx_t *c)
{
    const ui_theme_t *t;
    char ctx[32];

    if (!c || !c->dl) return;
    t = ui_mode_theme(c);
    ui_sample_rack_poll();
    if (c->playing) s.spin = (uint8_t)((s.spin + 6) & 255);

    switch (s.mode) {
    case UI_RACK_RACK: {
        int n = slot_count();

        s.cursor = clamp_i(s.cursor, 0, item_count(n) - 1);
        draw_rack(c->dl, t, n, s.cursor);
        break;
    }
    case UI_RACK_MENU:
        draw_menu(c->dl, t, clamp_i(s.menu_slot, 0, UI_RACK_SLOTS - 1));
        break;
    case UI_RACK_CONFIRM:
        draw_confirm(c->dl, t, slot_count());
        break;
    case UI_RACK_PICKER:
        if (s.have) draw_picker(c->dl, t);
        break;
    case UI_RACK_BUSY:
        if (s.have) draw_busy(c->dl, t);
        break;
    default:
        break;
    }

    if (s.have) draw_meter(c->dl, t, slot_count(), c->playing != 0);

    /* The header is drawn last so the geometry test can cut the frame
     * at the A/B marks and audit the content block alone. */
    header_ctx(c, ctx, sizeof ctx);
    bt_header(c->dl, t, "SOUND", ctx, c->playing != 0, false);
}

/* ------------------------------------------------------------- input --- */

UI_SIZE static void open_picker(int kind)
{
    s.mode = UI_RACK_PICKER;
    s.picker_kind = (uint8_t)kind;
    s.picker_dir = -1;
    s.sel = 1;
    if (picker_rows() < 2) s.sel = 0;
}

UI_SIZE static void start_load(int folder, int index, int slot, int kind)
{
    int rc;
    const char *nm;

    if (!s.have || !s.b->load_file) return;
    rc = s.b->load_file(s.user, folder, index, slot);
    if (rc == 0) {
        nm = s.b->file_name ? s.b->file_name(s.user, folder, index) : NULL;
        s.mode = UI_RACK_BUSY;
        s.load_kind = (uint8_t)kind;
        s.replace_slot = (int8_t)slot;
        {
            const char *base = nm ? strrchr(nm, '/') : NULL;

            ui_snprintf(s.loading, sizeof s.loading, "%s",
                        nm ? (base ? base + 1 : nm) : "LOADING");
        }
        ui_snprintf(s.status, sizeof s.status, "%s",
                    kind == LOAD_REPLACE ? "REPLACING" : "LOADING");
    } else if (rc == -2) {
        ui_snprintf(s.status, sizeof s.status, "SAMPLE BUSY");
    } else {
        ui_snprintf(s.status, sizeof s.status, "LOAD FAILED");
    }
}

UI_SIZE static void push_rack(void)
{
    int n = slot_count();
    int count = item_count(n);

    s.cursor = clamp_i(s.cursor, 0, count - 1);
    if (s.cursor == 0) {
        open_picker(1);                       /* DIR: folder pick */
    } else if (s.cursor == n + 1) {
        open_picker(0);                       /* [+]: wav pick     */
    } else if (s.cursor == count - 1) {
        if (n == 0) {
            ui_snprintf(s.status, sizeof s.status, "RACK ALREADY EMPTY");
            return;
        }
        s.mode = UI_RACK_CONFIRM;
        s.sel = 0;
    } else {
        s.mode = UI_RACK_MENU;
        s.menu_slot = (int8_t)(s.cursor - 1);
        s.sel = 0;
    }
}

UI_SIZE static void push_menu(void)
{
    int slot = s.menu_slot;

    switch (s.sel) {
    case 0:
        open_picker(0);
        s.replace_slot = (int8_t)slot;        /* swap in place */
        break;
    case 1: {
        int eco = s.b->toggle_eco ? s.b->toggle_eco(s.user, slot) : -1;

        if (eco < 0)
            ui_snprintf(s.status, sizeof s.status, "ECO FAILED");
        else
            ui_snprintf(s.status, sizeof s.status, "%s",
                        eco ? "ECO 9.5K" : "FULL 44K");
        s.mode = UI_RACK_RACK;
        break;
    }
    case 2: {
        int rc = s.b->unload_compact ? s.b->unload_compact(s.user, slot)
                                     : -1;

        if (rc == 0) {
            ui_snprintf(s.status, sizeof s.status, "UNLOADED + COMPACTED");
            s.cursor = clamp_i(s.cursor, 1, item_count(slot_count()) - 1);
            if (slot_count() == 0) s.cursor = 1;
        } else if (rc == -2) {
            ui_snprintf(s.status, sizeof s.status, "SAMPLE BUSY");
        } else {
            ui_snprintf(s.status, sizeof s.status, "UNLOAD FAILED");
        }
        s.mode = UI_RACK_RACK;
        break;
    }
    default:
        s.mode = UI_RACK_RACK;
        break;
    }
}

UI_SIZE static void push_confirm(void)
{
    if (s.sel == 0) {
        int rc = s.b->clear ? s.b->clear(s.user) : -1;

        if (rc == 0) {
            ui_snprintf(s.status, sizeof s.status, "ALL SLOTS CLEARED");
            s.cursor = 1;          /* the [+] between [DIR] and [CLR] */
        } else {
            ui_snprintf(s.status, sizeof s.status, "CLEAR FAILED");
        }
    }
    s.mode = UI_RACK_RACK;
}

UI_SIZE static void push_picker(void)
{
    int rows = picker_rows();
    int kind, idx;

    s.sel = clamp_i(s.sel, 0, rows - 1);
    picker_row(s.sel, &kind, &idx);
    if (kind == RACK_ROW_BACK) {
        if (s.picker_dir >= 0) {
            s.picker_dir = -1;      /* up one directory */
            s.sel = 1;
            if (picker_rows() < 2) s.sel = 0;
        } else {
            s.mode = UI_RACK_RACK;
        }
        return;
    }
    if (kind == RACK_ROW_FOLDER) {
        if (s.picker_kind != 0) {
            /* FOLDER mode: load every .wav in the folder. */
            int rc = s.b->load_folder ? s.b->load_folder(s.user, idx, -1)
                                      : -1;

            if (rc == 0) {
                s.mode = UI_RACK_BUSY;
                s.load_kind = LOAD_FOLDER;
                ui_snprintf(s.loading, sizeof s.loading, "FOLDER");
                ui_snprintf(s.status, sizeof s.status, "FOLDER LOAD");
            } else if (rc == -2) {
                ui_snprintf(s.status, sizeof s.status, "SAMPLE BUSY");
            } else {
                ui_snprintf(s.status, sizeof s.status, "FOLDER FAILED");
            }
            return;
        }
        s.picker_dir = (int8_t)idx; /* FILE mode: open the folder */
        s.sel = 1;
        if (picker_rows() < 2) s.sel = 0;
        return;
    }
    /* A .wav row: append (slot -1) or swap in place. */
    start_load(s.picker_dir, idx, s.replace_slot,
               s.replace_slot >= 0 ? LOAD_REPLACE : LOAD_APPEND);
}

UI_SIZE void ui_sample_rack_button(ui_ctx_t *c, int btn, bool down)
{
    if (!c || !down) return;
    if (!s.have) return;
    if (s.status[0]) s.status[0] = 0;
    if (btn == UI_BTN_FILL) {
        /* Fill closes any open sub-mode back to the rack. */
        if (s.mode != UI_RACK_BUSY) s.mode = UI_RACK_RACK;
        return;
    }
    if (s.mode == UI_RACK_BUSY) return;   /* the loader owns the page */
    switch (btn) {
    case UI_BTN_ENC:
        switch (s.mode) {
        case UI_RACK_RACK: push_rack(); break;
        case UI_RACK_MENU: push_menu(); break;
        case UI_RACK_CONFIRM: push_confirm(); break;
        case UI_RACK_PICKER: push_picker(); break;
        default: break;
        }
        break;
    case UI_BTN_A:
    case UI_BTN_B: {
        int dir = btn == UI_BTN_B ? 1 : -1;

        if (s.mode == UI_RACK_RACK)
            s.cursor = clamp_i(s.cursor + dir, 0,
                               item_count(slot_count()) - 1);
        else if (s.mode == UI_RACK_MENU)
            s.sel = ui_wrap_index(s.sel + dir, 4);
        else if (s.mode == UI_RACK_CONFIRM)
            s.sel = ui_wrap_index(s.sel + dir, 2);
        else if (s.mode == UI_RACK_PICKER)
            s.sel = ui_wrap_index(s.sel + dir, picker_rows());
        break;
    }
    default:
        break;
    }
}

UI_SIZE void ui_sample_rack_encoder(ui_ctx_t *c, int delta)
{
    (void)c;
    if (delta == 0) return;
    if (!s.have) return;
    if (s.status[0]) s.status[0] = 0;
    switch (s.mode) {
    case UI_RACK_RACK:
        s.cursor = clamp_i(s.cursor + delta, 0,
                           item_count(slot_count()) - 1);
        break;
    case UI_RACK_MENU:
        s.sel = ui_wrap_index(s.sel + delta, 4);
        break;
    case UI_RACK_CONFIRM:
        s.sel = ui_wrap_index(s.sel + delta, 2);
        break;
    case UI_RACK_PICKER:
        s.sel = ui_wrap_index(s.sel + delta, picker_rows());
        break;
    default:
        break;      /* BUSY: the loader owns the page */
    }
}

UI_SIZE void ui_sample_rack_leave(ui_ctx_t *c)
{
    (void)c;
    if (s.mode != UI_RACK_BUSY) s.mode = UI_RACK_RACK;
}

/* ------------------------------------------------------- load service --- */

UI_SIZE void ui_sample_rack_poll(void)
{
    int busy;

    if (!s.have) return;
    if (s.b->poll) s.b->poll(s.user);
    if (s.mode != UI_RACK_BUSY) return;
    busy = s.b->busy ? s.b->busy(s.user) : 0;
    if (busy > 0) return;

    if (busy < 0) {
        ui_snprintf(s.status, sizeof s.status, "LOAD FAILED");
    } else {
        /* The loader finished: land the cursor where the mockup does. */
        int n = slot_count();

        if (s.load_kind == LOAD_REPLACE && s.replace_slot >= 0) {
            s.cursor = clamp_i(s.replace_slot + 1, 1, item_count(n) - 1);
            ui_snprintf(s.status, sizeof s.status, "REPLACED #%02d",
                        s.replace_slot + 1);
        } else if (s.load_kind == LOAD_FOLDER) {
            s.cursor = clamp_i(n + 1, 1, item_count(n) - 1);
            ui_snprintf(s.status, sizeof s.status, "FOLDER LOADED");
        } else {
            s.cursor = clamp_i(n + 1, 1, item_count(n) - 1);
            ui_snprintf(s.status, sizeof s.status, "LOADED #%02d", n);
        }
        s.load_kind = LOAD_NONE;
    }
    s.mode = UI_RACK_RACK;
}

/* ------------------------------------------------------------ backend --- */

UI_SIZE void ui_sample_rack_set_backend(const ui_sample_rack_backend_t *b,
                                        void *user)
{
    s.b = b;
    s.user = user;
    s.have = (b != NULL);
    s.mode = UI_RACK_RACK;
    s.load_kind = LOAD_NONE;
    s.picker_kind = 0;
    s.picker_dir = -1;
    s.replace_slot = -1;
    s.menu_slot = -1;
    s.cursor = 1;      /* the mockup opens on the [+] cassette */
    s.sel = 0;
    s.status[0] = 0;
    s.loading[0] = 0;
}

/* ---------------------------------------------------------- test hooks --- */

UI_SIZE int ui_sample_rack_mode(void) { return (int)s.mode; }
UI_SIZE int ui_sample_rack_cursor(void) { return s.cursor; }
UI_SIZE const char *ui_sample_rack_status(void) { return s.status; }

UI_SIZE void ui_sample_rack_reset(void)
{
    memset(&s, 0, sizeof s);
    s.picker_dir = -1;
    s.replace_slot = -1;
    s.menu_slot = -1;
    s.cursor = 1;
}
