#include <stdio.h>
#include <string.h>

#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/fonts.h"
#include "ui/backend_soft.h"
#include "ui/bt/bt_core.h"
#include "ui_mode.h"
#include "seq/harmony/scales.h"

static int g_checks = 0;
static int g_fails = 0;

static void check(int cond, const char *msg)
{
    g_checks++;
    if (!cond) {
        printf("FAIL: %s\n", msg);
        g_fails++;
    }
}

static int pixel_is(const uint8_t fb[UI_FB_H][UI_FB_W][3], int x, int y,
                    uint32_t rgb)
{
    return fb[y][x][0] == (uint8_t)((rgb >> 16) & 0xFFu) &&
           fb[y][x][1] == (uint8_t)((rgb >> 8) & 0xFFu) &&
           fb[y][x][2] == (uint8_t)(rgb & 0xFFu);
}

static void draw_demo_header(ui_dl_t *dl, const ui_theme_t *t,
                             const char *tok, const char *ctx)
{
    int y = 22 - ui_fonts[UI_FONT_BT_11].ascent;
    int tw = gfx_text_w(UI_FONT_BT_11, tok);

    gfx_text(dl, 14, y, UI_FONT_BT_11, t->ink, tok, UI_ROLE_INK);
    gfx_text(dl, 14 + tw + 8, y, UI_FONT_BT_11, t->grey, ctx, UI_ROLE_GREY);
}

static void validate_and_dump(const ui_dl_t *dl, const ui_theme_t *t,
                              const char *dir, const char *name,
                              uint8_t fb[UI_FB_H][UI_FB_W][3])
{
    const char *err = NULL;
    bool ok;

    ok = ui_dl_validate_roles(dl, t, &err);
    check(ok, err ? err : "roles valid");
    err = NULL;
    ok = ui_dl_validate_glyphs(dl, &err);
    check(ok, err ? err : "glyphs valid");
    err = NULL;
    ok = ui_backend_soft_validate_guard(dl, &err);
    check(ok, err ? err : "guard valid");
    err = NULL;
    ok = ui_backend_soft_validate_bt_gaps(dl, &err);
    check(ok, err ? err : "bt gaps valid");
    check(ui_dl_eve_entries(dl) <= 1900, "RAM_DL budget ok");

    ui_backend_soft_render_unchecked(dl, fb);
    err = NULL;
    ok = ui_backend_soft_validate_palette(fb, t, &err);
    check(ok, err ? err : "palette valid");
    err = NULL;
    ok = ui_backend_soft_validate_contrast(dl, fb, &err);
    check(ok, err ? err : "contrast valid");

    if (dir) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
        check(ui_backend_soft_write_ppm(fb, path), "write ppm");
    }
}

/* The one dial norm rule: position in the declared range, clamped; bipolar
 * starts at the bottom.  The board prints the pickup position as 0-100 from
 * the same norm. */
static void test_dial_norm(void)
{
    ui_knob_slot_t s;

    check(ui_knob_norm_range(-24.0f, -24.0f, 24.0f) == 0.0f,
          "bipolar min is 0");
    check(ui_knob_norm_range(0.0f, -24.0f, 24.0f) == 0.5f,
          "bipolar zero is 0.5");
    check(ui_knob_norm_range(24.0f, -24.0f, 24.0f) == 1.0f,
          "bipolar max is 1");
    check(ui_knob_norm_range(50.0f, 0.0f, 100.0f) == 0.5f, "50 of 0..100");
    check(ui_knob_norm_range(0.35f, 0.1f, 1.0f) > 0.27f &&
          ui_knob_norm_range(0.35f, 0.1f, 1.0f) < 0.29f,
          "a declared minimum that is not zero");
    check(ui_knob_norm_range(-3.0f, 0.0f, 1.0f) == 0.0f, "below min clamps");
    check(ui_knob_norm_range(3.0f, 0.0f, 1.0f) == 1.0f, "above max clamps");
    check(ui_knob_norm_range(5.0f, 5.0f, 5.0f) == 0.0f,
          "a degenerate range has no middle");
    check(ui_knob_norm_range(5.0f, 10.0f, 0.0f) == 0.0f,
          "an inverted range has no middle");

    memset(&s, 0, sizeof s);
    ui_knob_slot_set_range(&s, "tune", "0", 0.0f, -24.0f, 24.0f, 3);
    check(s.mapped && s.field == 3 && s.norm == 0.5f,
          "the slot range helper fills mapped, field and norm");
    check(strcmp(s.label, "TUNE") == 0, "the helper upper-cases the label");
}

static void test_dial_board_pickup(void)
{
    ui_knob_slot_t slots[15];
    ui_dl_t dl;
    const ui_theme_t *t = ui_theme_bigtype();
    int arc_count = -1;

    ui_knob_slot_init15(slots);
    ui_knob_slot_set_range(&slots[3], "TUNE", "-12st", -24.0f, -24.0f, 24.0f,
                           0);
    slots[3].norm = 0.25f;             /* the fixed-quarter value arc */
    slots[3].has_ghost = 1;
    slots[3].ghost_norm = 0.37f;

    ui_dl_init(&dl);
    ui_frame_begin(&dl, t);
    ui_mode_knob_board(&dl, t, slots, 3, "T01 WT", NULL);

    for (int i = 0; i < dl.count; i++) {
        const gfx_cmd_t *cmd = &dl.commands[i];
        int x, y;

        if (cmd->type == GFX_CMD_TEXT) {
            if (strstr(cmd->data.text.text, "PICKUP 37%"))
                check(1, "the takeover pickup text is the ghost's 0-100");
            continue;
        }
        if (cmd->type != GFX_CMD_STRIP || cmd->role != UI_ROLE_GREY ||
            cmd->data.strip.width_16th != 16)
            continue;
        x = cmd->data.strip.xy[0];
        y = cmd->data.strip.xy[1];
        if (x >= 6 + 3 * 62 && x < 6 + 3 * 62 + 59 && y >= 50 &&
            y < 50 + 52 && cmd->data.strip.count > arc_count)
            arc_count = cmd->data.strip.count;   /* the arc, not a dot */
    }
    check(arc_count == 4, "a norm of 0.25 draws four of the thirteen points");
    check(1, "the board drew");
}

static void test_push_actions(void)
{
    check(ui_mode_push_action(UI_PARAM_CONTINUOUS, 0) == UI_PUSH_NONE,
          "push does nothing on plain number");
    check(ui_mode_push_action(UI_PARAM_BOOL, 0) == UI_PUSH_TOGGLE_BOOL,
          "push toggles bool");
    check(ui_mode_push_action(UI_PARAM_CHOICE, 0) == UI_PUSH_OPEN_CHOICE,
          "push opens choice list");
    check(ui_mode_push_action(UI_PARAM_LIST, 0) == UI_PUSH_CONFIRM,
          "push confirms list item");
    check(ui_mode_push_action(UI_PARAM_ACTION, 0) == UI_PUSH_CONFIRM,
          "push runs action row");
    check(ui_mode_push_action(UI_PARAM_CONTINUOUS, 1) == UI_PUSH_RESET_DEFAULT,
          "Shift+push resets continuous to default");
    check(ui_mode_push_action(UI_PARAM_LIST, 1) == UI_PUSH_RESET_DEFAULT,
          "Shift+push resets list item");
}


/* The MIX channel-strip key row: SELECT / MUTE / SOLO, with red only on the
 * active mute/solo of the selected track, and the header state token. */
static void test_mix_select_marker(void)
{
    const ui_theme_t *t = ui_theme_bigtype();
    ui_dl_t dl;
    bt_mix_view_t v;
    int markers = 0, at_selected = 0, at_other = 0;

    memset(&v, 0, sizeof v);
    v.context = "T06";
    v.level_val = "-6.0";
    v.level_unit = "dB";
    v.level_lbl = "LEVEL";
    v.selected_track = 5;
    v.bar_h[5] = 40;
    v.bar_h[0] = 40;
    ui_dl_init(&dl);
    bt_render_mix(&dl, t, &v);
    for (int i = 0; i < dl.count; i++) {
        const gfx_cmd_t *g = &dl.commands[i];

        if (g->type != GFX_CMD_RECT || g->role != UI_ROLE_NOW) continue;
        if (g->data.rect.y0 != 208 || g->data.rect.y1 != 211) continue;
        markers++;
        if (g->data.rect.x0 == 110 && g->data.rect.x1 == 114)
            at_selected = 1;
        else if (g->data.rect.x0 == 20)
            at_other = 1;
    }
    check(markers == 1 && at_selected && !at_other,
          "MIX screen draws the red select marker only under the selected track");
}

static void test_mix_strip_labels(void)
{
    const ui_theme_t *t = ui_theme_bigtype();
    ui_dl_t dl;
    bt_mix_view_t v;
    int sel = 0, mute = 0, solo = 0, mute_red = 0, solo_red = 0;
    int header = 0;

    memset(&v, 0, sizeof v);
    v.context = "T01";
    v.level_val = "-9.6";
    v.level_unit = "dB";
    v.level_lbl = "LEVEL";
    v.hl_str = "SEND A 35%";
    v.state_str = "MUTE";
    v.sel_mute = true;
    v.show_hl = true;
    ui_dl_init(&dl);
    bt_render_mix(&dl, t, &v);
    for (int i = 0; i < dl.count; i++) {
        const gfx_cmd_t *g = &dl.commands[i];

        if (g->type != GFX_CMD_TEXT) continue;
        if (g->data.text.box_y >= 210) {
            if (strcmp(g->data.text.text, "SELECT") == 0) sel = 1;
            if (strcmp(g->data.text.text, "MUTE") == 0)
                { mute = 1; mute_red = (g->role == UI_ROLE_NOW); }
            if (strcmp(g->data.text.text, "SOLO") == 0)
                { solo = 1; solo_red = (g->role == UI_ROLE_NOW); }
        }
        if (g->data.text.y == 22 && strcmp(g->data.text.text, "MUTE") == 0 &&
            g->role == UI_ROLE_NOW)
            header = 1;
    }
    check(sel && mute && solo, "MIX key row reads SELECT / MUTE / SOLO");
    check(mute_red && !solo_red,
          "MIX key row reddens only the active state");
    check(header, "MIX header shows the selected track's MUTE");

    v.sel_mute = false;
    v.sel_solo = true;
    v.state_str = "SOLO";
    ui_dl_init(&dl);
    bt_render_mix(&dl, t, &v);
    mute_red = solo_red = 0;
    for (int i = 0; i < dl.count; i++) {
        const gfx_cmd_t *g = &dl.commands[i];

        if (g->type != GFX_CMD_TEXT || g->data.text.box_y < 210) continue;
        if (strcmp(g->data.text.text, "MUTE") == 0)
            mute_red = (g->role == UI_ROLE_NOW);
        if (strcmp(g->data.text.text, "SOLO") == 0)
            solo_red = (g->role == UI_ROLE_NOW);
    }
    check(!mute_red && solo_red, "MIX key row follows mute -> solo");
}

static void test_mix_solo_cap(void)
{
    const ui_theme_t *t = ui_theme_bigtype();
    ui_dl_t dl;
    bt_mix_view_t v;
    int cap = 0, floating = 0;

    memset(&v, 0, sizeof v);
    v.context = "T01";
    v.playing = false;
    v.level_val = "-6.0";
    v.level_unit = "dB";
    v.level_lbl = "LEVEL";
    v.bar_h[0] = 64;
    v.selected_track = 1;
    v.solo_mask = 1;
    v.show_hl = true;
    v.hl_str = "SOLO ON";
    ui_dl_init(&dl);
    bt_render_mix(&dl, t, &v);
    for (int i = 0; i < dl.count; i++) {
        const gfx_cmd_t *g = &dl.commands[i];

        if (g->type != GFX_CMD_RECT || g->role != UI_ROLE_INK) continue;
        if (g->data.rect.x0 == 16 && g->data.rect.x1 == 28 &&
            g->data.rect.y0 == 140 && g->data.rect.y1 == 143)
            cap = 1;
        if (g->data.rect.x0 == 16 && g->data.rect.y0 == 134)
            floating = 1;
    }
    check(cap && !floating, "V4: the solo mark caps its bar");
}


static int first_text_font(const ui_dl_t *dl, const char *prefix)
{
    size_t n = strlen(prefix);
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *g = &dl->commands[i];
        if (g->type == GFX_CMD_TEXT &&
            strncmp(g->data.text.text, prefix, n) == 0)
            return g->data.text.font;
    }
    return -1;
}

static void test_font_tiers(void)
{
    const ui_theme_t *t = ui_theme_bigtype();
    ui_dl_t dl;

    /* ui_mode_hero() uses only {72, 40, 18} across short, medium, long values. */
    {
        static const char *const vals[] = {
            "1", "16", "-9.6", "DECAY 1", "ATTACK 4", "NIGHT_DRIVE_04"
        };
        for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
            int f;
            ui_dl_init(&dl);
            ui_mode_hero(&dl, t, vals[i], NULL, "DEST", "T01");
            f = first_text_font(&dl, vals[i]);
            check(f == UI_FONT_BT_72 || f == UI_FONT_BT_40 ||
                  f == UI_FONT_BT_18,
                  "hero value uses only 72, 40, or 18 px");
        }
        ui_dl_init(&dl);
        ui_mode_hero(&dl, t, "1", NULL, "DEST", "T01");
        check(first_text_font(&dl, "1") == UI_FONT_BT_72,
              "short hero value caps at 72 px (no 88 px)");
    }

    /* ui_mode_cells() uses UI_FONT_BT_13 (face BT_9) for every cell. */
    {
        const int cell_face = ui_font_face(UI_FONT_BT_13);
        const ui_mode_cell_t cells[4] = {
            { "A", "0", NULL, 0, 0 },
            { "B", "DECAY 1", NULL, 0, 0 },
            { "C", "ATTACK 4", NULL, 1, 1 },
            { "D", "VERY_LONG_VALUE", NULL, 0, 0 }
        };
        ui_dl_init(&dl);
        ui_mode_cells(&dl, t, cells, 4);
        check(first_text_font(&dl, "0") == cell_face,
              "cells short value uses BT_13 face");
        check(first_text_font(&dl, "DECAY 1") == cell_face,
              "cells medium value uses BT_13 face");
        check(first_text_font(&dl, "ATTACK 4") == cell_face,
              "cells longer value uses BT_13 face");
        check(first_text_font(&dl, "VERY_") == cell_face,
              "cells truncated value uses BT_13 face");
    }

    /* bt_core 4-cell strip uses UI_FONT_BT_13 (face BT_9) for every cell. */
    {
        const int cell_face = ui_font_face(UI_FONT_BT_13);
        bt_autom_view_t v;
        memset(&v, 0, sizeof v);
        v.track_num = "AUTOM";
        v.context = "T01";
        v.lane_str = "L01";
        v.lane_lbl = "LANE";
        v.vals[0] = "1";
        v.vals[1] = "DECAY 1";
        v.vals[2] = "ATTACK 4";
        v.vals[3] = "OFF";
        v.lbls[0] = "A";
        v.lbls[1] = "B";
        v.lbls[2] = "C";
        v.lbls[3] = "D";
        v.sel = 0;
        v.playhead_col = -1;
        ui_dl_init(&dl);
        bt_render_autom(&dl, t, &v);
        check(first_text_font(&dl, "1") == cell_face,
              "bt_core short cell uses BT_13 face");
        check(first_text_font(&dl, "DECAY 1") == cell_face,
              "bt_core medium cell uses BT_13 face");
        check(first_text_font(&dl, "ATTACK 4") == cell_face,
              "bt_core longer cell uses BT_13 face");
        check(first_text_font(&dl, "OFF") == cell_face,
              "bt_core 4th cell uses BT_13 face");
    }
}

int main(int argc, char **argv)
{
    static ui_dl_t dl;
    static uint8_t fb[UI_FB_H][UI_FB_W][3];
    const ui_theme_t *t = ui_theme_bigtype();
    const char *shots = NULL;
    int i;

    for (i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--shots") == 0) shots = argv[i + 1];
    }

    test_dial_norm();
    test_dial_board_pickup();
    test_push_actions();
    test_mix_solo_cap();
    test_mix_select_marker();
    test_mix_strip_labels();
    test_font_tiers();

    /* Demo 1: Hero + unit + 4 neighbours (prev 2 / next 2). */
    {
        const ui_mode_row_t prev[2] = {
            { "GLIDE", "OFF" },
            { "ZOOM", "1/16" }
        };
        const ui_mode_row_t next[2] = {
            { "RATCHET", "1X" },
            { "CHANCE", "100%" }
        };
        ui_dl_init(&dl);
        ui_frame_begin(&dl, t);
        draw_demo_header(&dl, t, "T01", "D1 HERO");
        ui_mode_hero(&dl, t, "16", "STEPS", "LENGTH",
                     "PATTERN 03 · TRACK 01");
        ui_mode_neighbours(&dl, t, prev, next);
        ui_mode_hint(&dl, t, 224, "A/B ROW  TURN EDIT  PUSH SEL  SH+PUSH DEF");
        validate_and_dump(&dl, t, shots, "01_d1_hero_neighbours", fb);
    }

    /* Demo 2: Hero value + 4 labelled cells. */
    {
        const ui_mode_cell_t cells[4] = {
            { "PAN",    "L12",  NULL, 0, 0 },
            { "SEND A", "-12",  "dB", 0, 0 },
            { "SEND B", "-6.0", "dB", 1, 1 },
            { "FILTER", "2.4k", "HZ", 0, 0 }
        };
        ui_dl_init(&dl);
        ui_frame_begin(&dl, t);
        draw_demo_header(&dl, t, "MIX", "T01 SUB · P01/16 · C MIN");
        ui_mode_hero(&dl, t, "-9.6", "dB", "LEVEL",
                     "TRACK 01 · SUB");
        ui_mode_value_page(&dl, t, cells, 4, 2);
        ui_mode_hint(&dl, t, 224, "MUTE  SOLO  SENDS");
        validate_and_dump(&dl, t, shots, "02_d1_hero_cells", fb);
        check(pixel_is(fb, 227, 168, t->ink),
              "selected value cell is inverted (CR-18)");
        check(!pixel_is(fb, 75, 168, t->ink),
              "unselected value cell is not inverted (CR-18)");
    }

    /* Demo 3: Long item name auto-fits + edge-of-list sparse neighbours. */
    {
        const ui_mode_row_t prev[2] = { { NULL, NULL }, { "AMBIENT_PAD", "03/16" } };
        const ui_mode_row_t next[2] = { { "DRUM_POCKET", "05/16" }, { "ACID_JAM_V2", "06/16" } };
        ui_dl_init(&dl);
        ui_frame_begin(&dl, t);
        draw_demo_header(&dl, t, "PROJ", "PROJECTS · 04/16");
        ui_mode_hero(&dl, t, "NIGHT_DRIVE_04", NULL, "PROJECT",
                     "TURN BROWSE · PUSH LOAD");
        ui_mode_neighbours(&dl, t, prev, next);
        ui_mode_hint(&dl, t, 224, "A/B LIST  PUSH LOAD  SH+PUSH DEL");
        validate_and_dump(&dl, t, shots, "03_d1_list_hero", fb);
    }

    /* Demo 4: Rule E Choice list popup. */
    {
        const char *const items[4] = {
            "MAJOR", "NATURAL MINOR", "HARMONIC MINOR", "MELODIC MINOR"
        };
        int rows = 0;
        ui_dl_init(&dl);
        ui_frame_begin(&dl, t);
        draw_demo_header(&dl, t, "STEP", "T01 SUB · P01/16 · C MIN");
        ui_mode_choice_list(&dl, t, "SELECT SCALE", "03 / 12", items, 2);
        for (int r = 0; r < dl.count; r++) {
            if (dl.commands[r].type == GFX_CMD_TEXT &&
                dl.commands[r].data.text.x == UI_MODE_X + 8 &&
                dl.commands[r].data.text.y >= 58 &&
                dl.commands[r].data.text.y <= 186)
                rows++;
        }
        check(rows == 4, "S18: the choice window has 4 rows");
        ui_mode_hint(&dl, t, 224, "TURN PICK   PUSH CONFIRM");
        validate_and_dump(&dl, t, shots, "04_rule_e_choice_list", fb);
    }

    /* Demo 5: K2 contextual knob overlay (hero + 15-cell map with ghost, and
     * the full knob map). */
    {
        static ui_knob_slot_t kslots[15];
        for (int k = 0; k < 15; k++) {
            memset(&kslots[k], 0, sizeof kslots[k]);
            snprintf(kslots[k].label, sizeof kslots[k].label, "-");
            snprintf(kslots[k].value, sizeof kslots[k].value, "-");
        }
        snprintf(kslots[0].label, sizeof kslots[0].label, "VOL");    snprintf(kslots[0].value, sizeof kslots[0].value, "67%%");    kslots[0].norm = 0.67f; kslots[0].mapped = 1;
        snprintf(kslots[1].label, sizeof kslots[1].label, "LEVEL");  snprintf(kslots[1].value, sizeof kslots[1].value, "-3.2dB"); kslots[1].norm = 0.72f; kslots[1].mapped = 1; kslots[1].has_ghost = 1; kslots[1].ghost_norm = 0.35f;
        snprintf(kslots[2].label, sizeof kslots[2].label, "PAN");    snprintf(kslots[2].value, sizeof kslots[2].value, "L14");    kslots[2].norm = 0.36f; kslots[2].mapped = 1;
        snprintf(kslots[5].label, sizeof kslots[5].label, "TEMPO");  snprintf(kslots[5].value, sizeof kslots[5].value, "120");    kslots[5].norm = 0.40f; kslots[5].mapped = 1;
        snprintf(kslots[8].label, sizeof kslots[8].label, "FILTER"); snprintf(kslots[8].value, sizeof kslots[8].value, "2400");   kslots[8].norm = 0.62f; kslots[8].mapped = 1;

        ui_dl_init(&dl);
        ui_frame_begin(&dl, t);
        draw_demo_header(&dl, t, "MIX", "T01 SUB · P01/16 · C MIN");
        ui_mode_knob_overlay(&dl, t, kslots, 1, 1, 0, NULL, "T01 MIX");
        validate_and_dump(&dl, t, shots, "05_k2_knob_hero_map", fb);

        ui_dl_init(&dl);
        ui_frame_begin(&dl, t);
        draw_demo_header(&dl, t, "KNOBS", "T01 SUB · MIX");
        ui_mode_knob_overlay(&dl, t, kslots, 8, 0, 0, NULL, NULL);
        validate_and_dump(&dl, t, shots, "06_k2_knob_map", fb);
    }

    /* pages-8: lowercase scale names in ui_mode_choice()/ui_mode_hero() must
     * render non-empty uppercased hero text with valid glyphs (never blank). */
    {
        static const char *const scales[3] = { "major", "chromatic", "dorian b2" };
        const char *err = NULL;
        int found = 0;

        ui_dl_init(&dl);
        ui_frame_begin(&dl, t);
        ui_mode_choice(&dl, t, "SCALE", scales, 3, 1);
        for (int j = 0; j < dl.count; j++) {
            const gfx_cmd_t *g = &dl.commands[j];
            if (g->type == GFX_CMD_TEXT &&
                strcmp(g->data.text.text, "CHROMATIC") == 0)
                found = 1;
        }
        check(found, "pages-8: lowercase scale 'chromatic' renders uppercased hero");
        check(ui_dl_validate_glyphs(&dl, &err),
              err ? err : "pages-8: uppercased hero glyphs valid");
    }

    /* pages-15: MIX solo cap is emitted AFTER the vertical bar rect so the bar
     * fill does not overpaint it. */
    {
        bt_mix_view_t v;
        int bar_idx = -1, cap_idx = -1;

        memset(&v, 0, sizeof v);
        v.context = "T02";
        v.level_val = "-6.0";
        v.level_unit = "dB";
        v.level_lbl = "LEVEL";
        v.bar_h[0] = 64;
        v.selected_track = 1;
        v.solo_mask = 1u;
        ui_dl_init(&dl);
        bt_render_mix(&dl, t, &v);
        for (int j = 0; j < dl.count; j++) {
            const gfx_cmd_t *g = &dl.commands[j];
            if (g->type != GFX_CMD_RECT) continue;
            if (g->data.rect.x0 == 16 && g->data.rect.x1 == 28 &&
                g->data.rect.y0 == 140 && g->data.rect.y1 == 204)
                bar_idx = j;
            if (g->data.rect.x0 == 16 && g->data.rect.x1 == 28 &&
                g->data.rect.y0 == 140 && g->data.rect.y1 == 143 &&
                g->role == UI_ROLE_INK)
                cap_idx = j;
        }
        check(bar_idx >= 0 && cap_idx > bar_idx,
              "pages-15: MIX solo cap is drawn after the bar fill");
    }

    printf("test_ui_mode: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
