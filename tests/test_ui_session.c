/* SESSION (CLIPS page 1, PATTERNS page 2) and SONG: pad, encoder and dial
 * behaviour through the real session dispatchers, the LED grammar, the
 * header and the value popup.
 *
 * The screens read only session_view.h and write only session_view_send(),
 * so this test drives exactly the path the board uses.
 */
#include <stdio.h>
#include <string.h>

#include "ui_session.h"
#include "session_view.h"
#include "ui_mode.h"
#include "mapping.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"
#include "ui/bt/bt_core.h"

static int checks;
static int fails;

static void check(int cond, const char *msg)
{
    checks++;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        fails++;
    }
}

static void fresh(ui_ctx_t *c, int mode)
{
    memset(c, 0, sizeof *c);
    c->mode = mode;
    c->track = 0;
    c->theme = ui_theme_bigtype();
    c->focus_track = -1;
}

static void fresh_page(ui_ctx_t *c, ui_session_page_t page)
{
    fresh(c, UI_MODE_SESSION);
    c->page = (int)page;
}

static const session_view_t *sv(void)
{
    return session_view_get();
}

static int dl_has(const ui_dl_t *dl, const char *needle)
{
    int i;

    for (i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];

        if (cmd->type == GFX_CMD_TEXT && strstr(cmd->data.text.text, needle))
            return 1;
        if (cmd->type == GFX_CMD_TEXT_HANDLE &&
            strstr(cmd->data.text_handle.text, needle))
            return 1;
    }
    return 0;
}

/* How many text commands carry exactly this string. */
static int dl_count_text(const ui_dl_t *dl, const char *want)
{
    int i, n = 0;

    for (i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];

        if (cmd->type == GFX_CMD_TEXT &&
            strcmp(cmd->data.text.text, want) == 0)
            n++;
        if (cmd->type == GFX_CMD_TEXT_HANDLE &&
            strcmp(cmd->data.text_handle.text, want) == 0)
            n++;
    }
    return n;
}

static const gfx_cmd_t *dl_text_prefix(const ui_dl_t *dl, const char *prefix)
{
    size_t n = strlen(prefix);

    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];

        if (cmd->type == GFX_CMD_TEXT &&
            strncmp(cmd->data.text.text, prefix, n) == 0)
            return cmd;
    }
    return NULL;
}

static void draw(ui_ctx_t *c, ui_dl_t *dl)
{
    ui_dl_init(dl);
    ui_frame_begin(dl, ui_theme_bigtype());
    c->dl = dl;
    ui_session_draw(c);
    c->dl = NULL;
}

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

static void shot(ui_ctx_t *c, const char *dir, const char *name)
{
    ui_dl_t dl;
    uint8_t fb[UI_FB_H][UI_FB_W][3];
    const char *err = NULL;
    int ok;

    draw(c, &dl);
    ok = ui_backend_soft_validate_guard(&dl, &err);
    check(ok, err ? err : "guard");
    err = NULL;
    check(ui_dl_validate_roles(&dl, ui_theme_bigtype(), &err),
          err ? err : "roles");
    check(ui_dl_eve_entries(&dl) <= 1900, "display list fits the EVE budget");
    if (fails) return;
    ui_backend_soft_render(&dl, fb);
    /* Every text draw clears 4.5:1 (3:1 for accent roles) against what is
     * actually behind it: black-on-purple clip numbers used to slip by. */
    err = NULL;
    ok = ui_backend_soft_validate_contrast(&dl, fb, &err);
    check(ok, err ? err : "contrast");
    if (dir) write_ppm(dir, name, fb);
}

/* --------------------------------------------------------------- CLIPS --- */

static void test_clips(void)
{
    ui_ctx_t c;
    ui_dl_t dl;

    session_view_test_reset();
    session_view_test_seed();
    fresh_page(&c, UI_SESSION_PAGE_CLIPS);
    ui_session_enter(&c);

    /* Tap a populated clip: live swap. */
    ui_session_pad(&c, 0, 4, 100, true);
    check(sv()->playing_clip[0] == 4, "CLIPS tap launches the clip");
    check(sv()->live_ptr[0] == 4, "CLIPS launch updates the live combination");
    check(sv()->live_dirty == 1, "CLIPS launch marks the pattern live-dirty");

    /* Tap the playing clip again: stop/mute the track. */
    ui_session_pad(&c, 0, 4, 100, true);
    check(sv()->playing_clip[0] == -1, "CLIPS tap on the playing clip stops it");

    /* Shift+tap deletes. */
    c.shift = 1;
    ui_session_pad(&c, 0, 0, 100, true);
    c.shift = 0;
    check(sv()->clip_used[0][0] == 0, "CLIPS Shift+tap deletes the clip");

    /* An empty pad makes a new blank clip there, plays it and selects it. */
    check(sv()->clip_used[0][7] == 0, "C008 starts empty");
    ui_session_pad(&c, 0, 7, 100, true);
    check(sv()->clip_used[0][7] == 1, "CLIPS empty pad creates a new clip");
    check(sv()->clip_bars[0][7] == 1, "a new clip is one bar (16 steps)");
    check(sv()->playing_clip[0] == 7, "CLIPS new clip starts playing");
    check(sv()->live_ptr[0] == 7, "CLIPS new clip joins the live combination");
    check(ui_session_clip_sel() == 7, "CLIPS tap moves Clip # to the pad");
    {
        session_clip_info_t ci;
        int lane, st, notes = 0;

        check(session_view_clip_info(0, 7, &ci) == 0, "new clip has info");
        for (lane = 0; lane < 8; lane++)
            for (st = 0; st < 16; st++) {
                const seq_lane_step_t *cell =
                    session_view_clip_cell(0, 7, lane, st);

                if (cell && (cell->flags & SEQ_LANE_FLAG_ON)) notes++;
            }
        check(notes == 0, "a new clip has no notes");
    }
    /* Capturing now stores the new clip on T01, not C001. */
    ui_session_button(&c, UI_BTN_ENC, true);
    {
        int p, found = 0;

        for (p = 0; p < 128; p++)
            if (sv()->pattern_used[p] && sv()->pattern_ptr[p][0] == 7)
                found = 1;
        check(found, "CAPTURE after a new clip points T01 at C008");
    }
    /* Remove it again so the rest of this test sees the old layout. */
    c.shift = 1;
    ui_session_pad(&c, 0, 7, 100, true);
    c.shift = 0;
    check(sv()->clip_used[0][7] == 0, "Shift+tap deletes the new clip");
    session_view_test_reset();
    session_view_test_seed();
    ui_session_pad(&c, 0, 4, 100, true);
    ui_session_pad(&c, 0, 4, 100, true);
    c.shift = 1;
    ui_session_pad(&c, 0, 0, 100, true);
    c.shift = 0;

    /* Track column switches focus through the screen's request field. */
    ui_session_pad(&c, 3, 16, 100, true);
    check(c.focus_track == 3, "CLIPS T04 column asks for track 4");
    ui_session_pad(&c, 2, 17, 100, true);
    check(c.focus_track == 10, "CLIPS T11 column asks for track 11");

    /* Encoder scroll selects Clip #; click captures the live combination. */
    ui_session_set_selection(2, 0, 0, 2);
    ui_session_encoder(&c, 5);
    check(ui_session_clip_sel() == 7, "CLIPS encoder scrolls Clip #");
    ui_session_button(&c, UI_BTN_ENC, true);
    check(sv()->pattern_used[4] == 1,
          "CLIPS encoder click CAPTUREs into the next empty pattern");

    /* FILL no longer captures: the encoder click is the one CAPTURE. */
    ui_session_button(&c, UI_BTN_FILL, true);
    check(sv()->pattern_used[5] == 0, "CLIPS FILL does not capture");
    ui_session_button(&c, UI_BTN_ENC, true);
    check(sv()->pattern_used[5] == 1,
          "CLIPS encoder click still CAPTUREs the next empty pattern");

    draw(&c, &dl);
    check(dl_has(&dl, "// CLIPS - T01"), "CLIPS header names the section/track");
}

/* ------------------------------------------------------------ PATTERNS --- */

static void test_patterns(void)
{
    ui_ctx_t c;
    int focus;

    session_view_test_reset();
    session_view_test_seed();
    fresh_page(&c, UI_SESSION_PAGE_PATTERNS);
    ui_session_enter(&c);
    c.page = UI_SESSION_PAGE_PATTERNS;

    /* Empty pad captures the live combination into that slot. */
    ui_session_pad(&c, 0, 10, 100, true);
    check(sv()->pattern_used[10] == 1, "PATTERNS empty pad captures");
    check(sv()->active_pattern == 0, "PATTERNS capture leaves the live pattern");
    check(sv()->pattern_ptr[10][0] == 0 && sv()->pattern_ptr[10][3] == 3,
          "PATTERNS capture snapshots the live 16-clip pointers");

    /* Populated pad switches. */
    ui_session_pad(&c, 0, 1, 100, true);
    check(sv()->active_pattern == 1, "PATTERNS tap switches to the pattern");

    /* Shift+tap deletes a non-playing pattern. */
    c.shift = 1;
    ui_session_pad(&c, 0, 2, 100, true);
    c.shift = 0;
    check(sv()->pattern_used[2] == 0, "PATTERNS Shift+tap deletes");

    /* ANCHOR mode: a track column assigns the anchor, not the focus. */
    ui_session_pad(&c, 0, 2, 100, true);       /* re-capture slot 2 */
    ui_session_pad(&c, 0, 1, 100, true);       /* select pattern 1 (ANCHOR) */
    focus = c.focus_track;
    ui_session_pad(&c, 2, 17, 100, true);      /* T11 */
    check(sv()->pattern_anchor[1] == 10, "PATTERNS track column assigns anchor");
    check(sv()->pattern_len_mode[1] == SESSION_LEN_ANCHOR,
          "PATTERNS anchor keeps LEN MODE = ANCHOR");
    check(c.focus_track == focus, "PATTERNS anchor tap does not steal focus");

    /* Encoder click captures into the selected empty slot. */
    ui_session_set_selection(0, 20, 0, 2);
    ui_session_button(&c, UI_BTN_ENC, true);
    check(sv()->pattern_used[20] == 1, "PATTERNS encoder click captures");
}

/* ---------------------------------------------------------------- SONG --- */

static void test_song(void)
{
    ui_ctx_t c;
    ui_dl_t dl;

    session_view_test_reset();
    session_view_test_seed();
    fresh(&c, UI_MODE_SONG);
    ui_session_set_selection(0, 0, 0, 2);
    ui_session_enter(&c);
    c.page = UI_SONG_PAGE_KNOBS;   /* the knob board is page 2 */

    ui_session_set_selection(0, 0, 5, 4);
    ui_session_pad(&c, 0, 10, 100, true);
    check(sv()->slot_pat[10] == 5 && sv()->slot_reps[10] == 4,
          "SONG tap stamps Brush Pat with the selected reps");

    /* Tapping the same Brush Pat clears the slot. */
    ui_session_pad(&c, 0, 10, 100, true);
    check(sv()->slot_pat[10] == SESSION_SLOT_EMPTY,
          "SONG second tap clears the slot");

    /* SHIFT+tap clears too. */
    ui_session_pad(&c, 0, 11, 100, true);
    c.shift = 1;
    ui_session_pad(&c, 0, 11, 100, true);
    c.shift = 0;
    check(sv()->slot_pat[11] == SESSION_SLOT_EMPTY, "SONG Shift+tap clears");

    /* Encoder scrolls Brush Pat when highlighted; click does not arm A/B. */
    c.hl = 1;
    ui_session_encoder(&c, 3);
    check(ui_session_brush_pat() == 8, "SONG encoder scrolls Brush Pat");
    ui_session_button(&c, UI_BTN_ENC, true);
    check(sv()->arm_swap == 0, "SONG encoder click does not arm A/B");

    draw(&c, &dl);
    check(dl_has(&dl, "SONG") && !dl_has(&dl, "SONG A") &&
          !dl_has(&dl, "SONG B") && !dl_has(&dl, "ARMED ->"),
          "SONG header omits A/B deck labels");
    check(dl_has(&dl, "// SONG - S001"), "SONG header names the timeline slot");

    /* The page counter (1/2) and the playing dot live in the far-right
     * corner; the red status must stop before them. */
    bt_frame_page(1, 2);
    c.playing = 1;
    draw(&c, &dl);
    {
        const gfx_cmd_t *rt = dl_text_prefix(&dl, "LONGEST (");

        check(rt && rt->data.text.x +
                     gfx_text_w(rt->data.text.font, rt->data.text.text) <= 270,
              "SONG red status clears the page counter and playing dot");
    }
    c.playing = 0;
    bt_frame_page(1, 1);

    /* Anchor readout on the right. */
    session_view_test_reset();
    session_view_test_seed();
    {
        session_cmd_t cmd;

        memset(&cmd, 0, sizeof cmd);
        cmd.op = SESSION_CMD_PATTERN_ANCHOR;
        cmd.a = 0;
        cmd.b = 2;
        (void)session_view_send(&cmd);
    }
    draw(&c, &dl);
    check(dl_has(&dl, "ANCH T03 (3B)"), "header shows ANCH track and bars");
}

/* --------------------------------------------------------------- knobs --- */

static void test_knobs(void)
{
    static const int clips_on[4] = { 0, 1, 2, 3 };
    static const int pat_on[4] = { 0, 1, 2, 3 };
    ui_knob_slot_t slots[15];
    ui_ctx_t c;
    int k;

    session_view_test_reset();
    session_view_test_seed();

    fresh_page(&c, UI_SESSION_PAGE_CLIPS);
    ui_session_enter(&c);
    check(ui_session_knob_map(&c, 0, slots) == 1, "CLIPS has a dial board");
    check(slots[0].mapped && strstr(slots[0].label, "CLIP") &&
          strcmp(slots[0].value, "C001") == 0, "CLIPS R1C1 Clip # C001");
    check(slots[1].mapped && strcmp(slots[1].value, "LOOP") == 0,
          "CLIPS R1C2 End Mode LOOP");
    check(slots[2].mapped && strcmp(slots[2].value, "1 BAR") == 0,
          "CLIPS R1C3 Swap Quant 1 BAR");
    check(slots[3].mapped && strcmp(slots[3].value, "OFF") == 0,
          "CLIPS R1C4 Set Anchor OFF");
    for (k = 4; k < 15; k++)
        check(!slots[k].mapped && strcmp(slots[k].value, "\xe2\x80\x94") == 0,
              "CLIPS empty slot is a dimmed em dash");
    for (k = 0; k < 4; k++)
        check(ui_session_knob(&c, k, 1, 0) == 1, "CLIPS populated knob edits");
    ui_session_set_selection(0, 0, 0, 2);
    for (k = 4; k < 15; k++)
        check(ui_session_knob(&c, k, 1, 0) == 0, "CLIPS dimmed knob ignores");
    check(ui_session_last_knob() < 0, "CLIPS dimmed knob leaves no popup");
    (void)clips_on;

    session_view_test_reset();
    session_view_test_seed();
    fresh_page(&c, UI_SESSION_PAGE_PATTERNS);
    ui_session_enter(&c);
    ui_session_set_selection(0, 0, 0, 2);
    c.page = UI_SESSION_PAGE_PATTERNS;
    check(ui_session_knob_map(&c, 0, slots) == 1, "PATTERNS has a dial board");
    check(strcmp(slots[0].value, "P001*") == 0,
          "PATTERNS Pattern # carries the live dirty star");
    check(strcmp(slots[1].value, "LONGEST") == 0, "PATTERNS Len Mode LONGEST");
    check(strcmp(slots[2].value, "T01") == 0, "PATTERNS Anchor Trk T01");
    check(strcmp(slots[3].value, "PAT END") == 0, "PATTERNS Pat Quant PAT END");
    check(strcmp(slots[4].label, "SLOT REPS") == 0 &&
          strcmp(slots[4].value, "2x") == 0,
          "PATTERNS K5 Slot Reps");
    for (k = 0; k < 5; k++)
        check(ui_session_knob(&c, k, 1, 0) == 1, "PATTERNS populated knob edits");
    check(strcmp(slots[1].value, "LONGEST") == 0 ||
          strcmp(slots[1].value, "ANCHOR") == 0,
          "PATTERNS Len Mode value is a name");
    check(ui_session_knob_map(&c, 0, slots) == 1 &&
          strcmp(slots[4].value, "3x") == 0,
          "PATTERNS K5 edits Slot Reps");
    for (k = 5; k < 15; k++)
        check(ui_session_knob(&c, k, 1, 0) == 0, "PATTERNS dimmed knob ignores");
    (void)pat_on;

    session_view_test_reset();
    session_view_test_seed();
    fresh(&c, UI_MODE_SONG);
    ui_session_set_selection(0, 0, 0, 2);
    ui_session_enter(&c);
    c.page = UI_SONG_PAGE_KNOBS;   /* the knob board is page 2 */
    check(ui_session_knob_map(&c, 0, slots) == 1, "SONG has a dial board");
    check(slots[0].mapped && strcmp(slots[0].label, "VOL") == 0 &&
          strchr(slots[0].value, '%') != NULL,
          "SONG K1 Master Vol shows percent");
    check(strcmp(slots[1].label, "BRUSH PAT") == 0 &&
          strcmp(slots[1].value, "P001") == 0, "SONG K2 Brush Pat P001");
    check(ui_session_knob_map(&c, 1, slots) == 1 &&
          strcmp(slots[1].label, "SLOT REPS") == 0 &&
          strcmp(slots[1].value, "2x") == 0,
          "SONG Shift+K2 shows slot reps");
    check(ui_session_knob(&c, 1, 1, 1) == 1 &&
          ui_session_knob_map(&c, 1, slots) == 1 &&
          strcmp(slots[1].value, "3x") == 0,
          "SONG Shift+K2 edits slot reps");
    check(strcmp(slots[2].label, "LOOP") == 0 &&
          strcmp(slots[2].value, "OFF") == 0, "SONG K3 Loop OFF");
    check(strcmp(slots[3].label, "SWAP QNT") == 0 &&
          strcmp(slots[3].value, "BAR") == 0, "SONG K4 Swap Quant BAR");
    check(strcmp(slots[4].label, "TEMPO SYN") == 0 &&
          strcmp(slots[4].value, "LOCK") == 0, "SONG K5 Tempo Sync LOCK");
    check(slots[5].mapped && strcmp(slots[5].label, "TEMPO") == 0 &&
          strstr(slots[5].value, "BPM") != NULL,
          "SONG K6 Tempo shows BPM");
    for (k = 6; k < 15; k++)
        check(!slots[k].mapped && strcmp(slots[k].value, "\xe2\x80\x94") == 0,
              "SONG unused slots are dimmed em dashes");
    for (k = 1; k < 5; k++)
        check(ui_session_knob(&c, k, 1, 0) == 1, "SONG populated knob edits");
    for (k = 6; k < 15; k++)
        check(ui_session_knob(&c, k, 1, 0) == 0, "SONG dimmed knob ignores");
}

static void test_popup(void)
{
    ui_ctx_t c;
    char text[48];

    session_view_test_reset();
    session_view_test_seed();
    ui_session_set_selection(0, 0, 0, 2);

    fresh(&c, UI_MODE_SONG);
    c.page = UI_SONG_PAGE_KNOBS;   /* the knob board is page 2 */
    ui_session_popup_text(&c, 1, text, sizeof text);
    check(strcmp(text, "BRUSH PAT P001") == 0, "popup shows BRUSH PAT P001");
    ui_session_popup_text(&c, 2, text, sizeof text);
    check(strcmp(text, "LOOP OFF") == 0, "popup shows LOOP OFF");
    ui_session_popup_text(&c, 5, text, sizeof text);
    check(strstr(text, "TEMPO") != NULL && strstr(text, "BPM") != NULL,
          "SONG Tempo popup shows BPM");
    ui_session_popup_text(&c, 0, text, sizeof text);
    check(strstr(text, "VOL") != NULL && strchr(text, '%') != NULL,
          "SONG Master Vol popup shows percent");
    ui_session_popup_text(&c, 6, text, sizeof text);
    check(text[0] == '\0', "dimmed slot has no popup");

    fresh_page(&c, UI_SESSION_PAGE_CLIPS);
    ui_session_popup_text(&c, 0, text, sizeof text);
    check(strcmp(text, "CLIP # C001") == 0, "CLIPS popup shows C001");

    fresh_page(&c, UI_SESSION_PAGE_PATTERNS);
    ui_session_popup_text(&c, 0, text, sizeof text);
    check(strcmp(text, "PATTERN # P001*") == 0,
          "PATTERNS popup shows P001*");
}

/* ----------------------------------------------------------------- LEDs --- */

static void test_leds(void)
{
    uint8_t rgb[8][20][3];
    ui_ctx_t c;

    session_view_test_reset();
    session_view_test_seed();

    fresh_page(&c, UI_SESSION_PAGE_CLIPS);
    memset(rgb, 0, sizeof rgb);
    ui_session_rgb(&c, rgb);
    check(rgb[0][0][0] == 64 && rgb[0][0][1] == 0,
          "CLIPS playing clip is solid red");
    check(rgb[0][1][0] == 14 && rgb[0][1][1] == 14,
          "CLIPS populated clip is dim white");
    check(rgb[0][6][0] == 0 && rgb[0][6][1] == 0,
          "CLIPS empty clip is dark");
    check(rgb[0][16][0] == 64, "focused T01 is red");
    check(rgb[1][16][0] == 14, "populated T02 is dim white");
    check(rgb[0][17][0] == 0, "empty T09 is dark");

    /* The playing clip is a column, not a clip index: on T02 the index is
     * 129, and an int8_t truncation used to put that pad out. */
    c.track = 1;
    c.focus_track = -1;
    memset(rgb, 0, sizeof rgb);
    ui_session_rgb(&c, rgb);
    check(rgb[0][1][0] == 64 && rgb[0][1][1] == 0,
          "CLIPS playing clip is red on T02 too");

    fresh_page(&c, UI_SESSION_PAGE_PATTERNS);
    memset(rgb, 0, sizeof rgb);
    ui_session_rgb(&c, rgb);
    check(rgb[0][0][0] == 64, "PATTERNS active pattern is solid red");
    check(rgb[0][1][0] == 14, "PATTERNS populated pattern is dim white");
    check(rgb[0][6][0] == 0, "PATTERNS empty pattern is dark");

    fresh(&c, UI_MODE_SONG);
    c.page = UI_SONG_PAGE_KNOBS;   /* the knob board is page 2 */
    memset(rgb, 0, sizeof rgb);
    ui_session_rgb(&c, rgb);
    check(rgb[0][0][0] == 64, "SONG playing slot is solid red");
    check(rgb[0][1][0] == 14, "SONG populated slot is dim white");
    check(rgb[0][6][0] == 0, "SONG empty slot is dark");

    {
        session_cmd_t cmd;

        memset(&cmd, 0, sizeof cmd);
        cmd.op = SESSION_CMD_PATTERN_ANCHOR;
        cmd.a = 0;
        cmd.b = 2;
        (void)session_view_send(&cmd);
    }
    memset(rgb, 0, sizeof rgb);
    ui_session_rgb(&c, rgb);
    check(rgb[2][16][0] == 32, "anchor track carries the red dot");
}

/* ---------------------------------------------------------- page flip --- */

static void test_page_flip(void)
{
    ui_ctx_t c;
    ui_dl_t dl;

    session_view_test_reset();
    session_view_test_seed();
    fresh_page(&c, UI_SESSION_PAGE_CLIPS);
    ui_session_enter(&c);
    draw(&c, &dl);
    check(c.mode == UI_MODE_SESSION, "SESSION is one mode");
    check(dl_has(&dl, "CLIPS") && dl_has(&dl, "CLIP #"),
          "SESSION page 1 draws the CLIPS header and board");

    c.page = UI_SESSION_PAGE_PATTERNS;
    draw(&c, &dl);
    check(c.mode == UI_MODE_SESSION, "the page flip keeps the SESSION mode");
    check(dl_has(&dl, "PATTERNS") && dl_has(&dl, "PATTERN #"),
          "SESSION page 2 draws the PATTERNS header and board");

    c.page = UI_SESSION_PAGE_CLIPS;
    draw(&c, &dl);
    check(dl_has(&dl, "CLIPS") && !dl_has(&dl, "PATTERN #"),
          "flipping back draws CLIPS, not the PATTERNS board");
}

/* ---------------------------------------------------- copy / clear --- */

static void test_copy_paste_clear(void)
{
    ui_ctx_t c;

    /* CLIPS: copy C001, paste into the focused empty C021. */
    session_view_test_reset();
    session_view_test_seed();
    fresh_page(&c, UI_SESSION_PAGE_CLIPS);
    ui_session_enter(&c);
    ui_session_set_selection(0, 0, 0, 2);
    ui_session_button(&c, UI_BTN_COPY, true);
    ui_session_set_selection(20, 0, 0, 2);
    ui_session_button(&c, UI_BTN_PASTE, true);
    check(sv()->clip_used[0][20] == 1, "CLIPS PASTE duplicates a clip");
    check(sv()->clip_bars[0][20] == sv()->clip_bars[0][0],
          "CLIPS duplicate keeps the clip length");
    ui_session_button(&c, UI_BTN_CLEAR, true);
    check(sv()->clip_used[0][20] == 0, "CLIPS CLEAR deletes the focused clip");

    /* PATTERNS: copy P001, paste into the focused empty P011. */
    session_view_test_reset();
    session_view_test_seed();
    fresh_page(&c, UI_SESSION_PAGE_PATTERNS);
    ui_session_enter(&c);
    c.page = UI_SESSION_PAGE_PATTERNS;   /* entry starts on page 0 */
    ui_session_set_selection(0, 0, 0, 2);
    ui_session_button(&c, UI_BTN_COPY, true);
    ui_session_set_selection(0, 10, 0, 2);
    ui_session_button(&c, UI_BTN_PASTE, true);
    check(sv()->pattern_used[10] == 1,
          "PATTERNS PASTE duplicates a pattern into an empty slot");
    check(sv()->pattern_ptr[10][0] == sv()->pattern_ptr[0][0],
          "PATTERNS duplicate copies the pointer table");
    ui_session_button(&c, UI_BTN_CLEAR, true);
    check(sv()->pattern_used[10] == 0,
          "PATTERNS CLEAR deletes the focused pattern");

    /* CLIPS: copy C001 and paste immediately without moving -> auto-duplicates
     * into the first empty slot. */
    session_view_test_reset();
    session_view_test_seed();
    fresh_page(&c, UI_SESSION_PAGE_CLIPS);
    ui_session_enter(&c);
    ui_session_set_selection(0, 0, 0, 2);
    ui_session_button(&c, UI_BTN_COPY, true);
    ui_session_button(&c, UI_BTN_PASTE, true);
    {
        int free_slot = -1;
        for (int i = 0; i < SESSION_CLIPS; i++) {
            if (sv()->clip_used[0][i] && i != 0) { free_slot = i; }
        }
        check(free_slot >= 0, "CLIPS PASTE on occupied slot auto-duplicates into free slot");
    }

    /* PATTERNS: copy P001 and paste immediately without moving -> auto-duplicates
     * into the first empty pattern slot. */
    session_view_test_reset();
    session_view_test_seed();
    fresh_page(&c, UI_SESSION_PAGE_PATTERNS);
    ui_session_enter(&c);
    c.page = UI_SESSION_PAGE_PATTERNS;
    ui_session_set_selection(0, 0, 0, 2);
    ui_session_button(&c, UI_BTN_COPY, true);
    ui_session_button(&c, UI_BTN_PASTE, true);
    {
        int pasted = 0;
        for (int i = 1; i < SESSION_PATTERNS; i++) {
            if (sv()->pattern_used[i] &&
                sv()->pattern_ptr[i][0] == sv()->pattern_ptr[0][0]) {
                pasted = 1;
                break;
            }
        }
        check(pasted == 1,
              "PATTERNS PASTE on occupied slot auto-duplicates into free slot");
    }

    /* SONG: copy slot 1 and paste into next empty slot; then clear slot 1. */
    session_view_test_reset();
    session_view_test_seed();
    fresh(&c, UI_MODE_SONG);
    ui_session_set_selection(0, 0, 0, 2);
    ui_session_enter(&c);
    c.page = UI_SONG_PAGE_KNOBS;   /* the knob board is page 2 */
    c.hl = 0;
    check(sv()->slot_pat[0] != SESSION_SLOT_EMPTY, "SONG slot 1 starts used");
    ui_session_button(&c, UI_BTN_COPY, true);
    ui_session_button(&c, UI_BTN_PASTE, true);
    check(c.hl > 0 && sv()->slot_pat[c.hl] == sv()->slot_pat[0],
          "SONG COPY/PASTE stamps copied slot into next empty slot");
    c.hl = 0;
    ui_session_button(&c, UI_BTN_CLEAR, true);
    check(sv()->slot_pat[0] == SESSION_SLOT_EMPTY,
          "SONG CLEAR empties the focused slot");
}

static void test_ab_nav(void)
{
    ui_ctx_t c;

    /* CLIPS: A/B step c->hl across 0..3 without modifying clip_sel. */
    session_view_test_reset();
    session_view_test_seed();
    fresh_page(&c, UI_SESSION_PAGE_CLIPS);
    ui_session_enter(&c);
    ui_session_set_selection(2, 0, 0, 2);
    check(c.hl == 0, "CLIPS A/B starts on knob 0");
    ui_session_button(&c, UI_BTN_B, true);
    check(c.hl == 1 && ui_session_clip_sel() == 2,
          "CLIPS B steps highlight 0->1 without changing Clip #");
    ui_session_button(&c, UI_BTN_B, true);
    check(c.hl == 2, "CLIPS B steps highlight 1->2");
    ui_session_button(&c, UI_BTN_B, true);
    check(c.hl == 3, "CLIPS B steps highlight 2->3");
    ui_session_button(&c, UI_BTN_B, true);
    check(c.hl == 0, "CLIPS B wraps highlight 3->0");
    ui_session_button(&c, UI_BTN_A, true);
    check(c.hl == 3 && ui_session_clip_sel() == 2,
          "CLIPS A wraps highlight 0->3 without changing Clip #");
    c.hl = 1;
    ui_session_encoder(&c, 1);
    check(sv()->clip_end[0][2] == SESSION_END_STOP && ui_session_clip_sel() == 2,
          "CLIPS encoder edits highlighted knob 1 without changing Clip #");

    /* PATTERNS: A/B step c->hl across 0..3 without modifying pat_sel. */
    session_view_test_reset();
    session_view_test_seed();
    fresh_page(&c, UI_SESSION_PAGE_PATTERNS);
    ui_session_set_selection(0, 4, 0, 2);
    ui_session_enter(&c);
    c.page = UI_SESSION_PAGE_PATTERNS;
    ui_session_button(&c, UI_BTN_B, true);
    check(c.hl == 1, "PATTERNS B steps highlight 0->1");
    ui_session_button(&c, UI_BTN_A, true);
    check(c.hl == 0, "PATTERNS A steps highlight 1->0");
    ui_session_button(&c, UI_BTN_A, true);
    check(c.hl == 4, "PATTERNS A wraps highlight 0->4");
    ui_session_button(&c, UI_BTN_ENC, true);
    check(sv()->pattern_used[4] == 1,
          "PATTERNS A/B left pat_sel at P005 for encoder capture");

    /* SONG: A/B step c->hl across 0..5; encoder edits the highlighted knob. */
    session_view_test_reset();
    session_view_test_seed();
    fresh(&c, UI_MODE_SONG);
    ui_session_set_selection(0, 0, 5, 2);
    ui_session_enter(&c);
    c.page = UI_SONG_PAGE_KNOBS;   /* the knob board is page 2 */
    ui_session_button(&c, UI_BTN_B, true);
    check(c.hl == 1 && ui_session_brush_pat() == 5,
          "SONG B steps highlight 0->1 without changing Brush Pat");
    ui_session_encoder(&c, 1);
    check(ui_session_brush_pat() == 6,
          "SONG encoder edits Brush Pat when hl==1");
    ui_session_button(&c, UI_BTN_B, true);
    check(c.hl == 2, "SONG B steps highlight 1->2");
    ui_session_encoder(&c, 1);
    check(sv()->play_mode == SESSION_PLAY_LOOP,
          "SONG encoder toggles LOOP when hl==2");
    c.hl = 5;
    ui_session_button(&c, UI_BTN_B, true);
    check(c.hl == 0, "SONG B wraps highlight 5->0");
    ui_session_button(&c, UI_BTN_A, true);
    check(c.hl == 5, "SONG A wraps highlight 0->5");
}

/* The graphic views: SONG page 1 is the arrangement, A/B walk the tracks and
 * the view follows; the arrangement edits nothing invisible; PATTERNS walks
 * past the knobs into the track list; the playheads redraw; a dense song
 * stays inside the EVE budget. */
static void test_graphic_views(void)
{
    ui_ctx_t c;
    ui_knob_slot_t slots[15];
    ui_dl_t dl;
    uint32_t a0, a1;
    int i;

    session_view_test_reset();
    session_view_test_seed();
    session_view_test_seed_notes();

    fresh(&c, UI_MODE_SONG);
    ui_session_enter(&c);
    check(c.page == UI_SONG_PAGE_ARRANGE, "SONG opens on the arrangement");
    check(ui_session_knob_map(&c, 0, slots) == 0,
          "the arrangement maps no knobs");
    check(ui_session_knob(&c, 2, 1, 0) == 0 && ui_session_knob(&c, 10, 1, 0) == 0,
          "turning a knob on the arrangement edits nothing");
    c.track = 7;
    ui_session_button(&c, UI_BTN_B, true);
    check(c.focus_track == 8, "B on the arrangement selects the next track");
    c.track = 8;
    c.focus_track = -1;
    ui_session_button(&c, UI_BTN_A, true);
    check(c.focus_track == 7, "A selects the previous track");
    c.track = 0;
    c.focus_track = -1;
    ui_session_button(&c, UI_BTN_A, true);
    check(c.focus_track == 0, "A stops at T01");
    c.track = 15;
    draw(&c, &dl);
    check(dl_has(&dl, "T16") && !dl_has(&dl, "T01"),
          "the arrangement follows the selected track to T16");
    c.track = 0;
    draw(&c, &dl);
    check(dl_has(&dl, "T01") && !dl_has(&dl, "T16"),
          "and back to T01");
    check(ui_dl_eve_entries(&dl) <= 1900, "the arrangement fits the budget");

    /* The playhead must not erase the playing block's clip number: the
     * first cut dropped the label whenever the line crossed it. */
    session_view_test_set_tick(0u, 0);
    c.playing = 0;
    draw(&c, &dl);
    i = dl_count_text(&dl, "C001");
    check(i > 0, "the arrangement labels blocks with their clip");
    c.playing = 1;
    session_view_test_set_tick(77u, 1);
    draw(&c, &dl);
    check(dl_count_text(&dl, "C001") == i,
          "the playhead keeps the playing block's clip number");
    session_view_test_set_tick(0u, 0);
    c.playing = 0;

    /* Playheads move the redraw signature only while playing. */
    c.playing = 0;
    check(ui_session_anim_sig(&c) == 0u, "no animation while stopped");
    c.playing = 1;
    session_view_test_set_tick(10u, 1);
    a0 = ui_session_anim_sig(&c);
    session_view_test_set_tick(200u, 1);
    a1 = ui_session_anim_sig(&c);
    check(a0 != 0u && a1 != a0, "the arrangement playhead redraws as it moves");
    session_view_test_set_tick(0u, 0);

    /* CLIPS: the roll fits the budget with every cell full. */
    {
        int t, lane, st;

        for (t = 0; t < 1; t++)
            for (lane = 0; lane < 8; lane++)
                for (st = 0; st < 16; st++) {
                    seq_lane_step_t *cell = (seq_lane_step_t *)
                        session_view_clip_cell(0, 0, lane, st);

                    if (!cell) continue;
                    cell->flags = SEQ_LANE_FLAG_ON;
                    cell->note = 60;
                    cell->length = 100;
                }
    }
    fresh_page(&c, UI_SESSION_PAGE_CLIPS);
    ui_session_enter(&c);
    ui_session_set_selection(0, 0, 0, 2);
    /* The roll's playhead is a step behind the transport: 20 and 25 ticks
     * are step 0 and step 1 at 16th zoom (24 ticks per step). */
    c.playing = 1;
    session_view_test_set_tick(20u, 1);
    a0 = ui_session_anim_sig(&c);
    session_view_test_set_tick(25u, 1);
    a1 = ui_session_anim_sig(&c);
    check(a0 != 0u && a1 != a0, "the CLIPS playhead redraws as it moves");
    draw(&c, &dl);
    check(ui_dl_eve_entries(&dl) <= 1900 && dl.count < UI_DL_MAX_COMMANDS,
          "a full 8x16 clip stays inside the EVE budget");
    check(dl_has(&dl, "C4"), "notes carry their names");

    /* PATTERNS: B past the last knob walks into the track list. */
    fresh_page(&c, UI_SESSION_PAGE_PATTERNS);
    ui_session_enter(&c);
    c.page = UI_SESSION_PAGE_PATTERNS;
    c.playing = 1;
    session_view_test_set_tick(10u, 1);
    a0 = ui_session_anim_sig(&c);
    session_view_test_set_tick(30u, 1);
    a1 = ui_session_anim_sig(&c);
    check(a0 != 0u && a1 != a0,
          "the PATTERNS playhead redraws as it moves");
    c.hl = 4;
    ui_session_button(&c, UI_BTN_B, true);
    check(ui_session_pattern_row() == 0 && c.hl == 4,
          "B past PAT QNT enters the track list at T01");
    for (i = 0; i < 12; i++) ui_session_button(&c, UI_BTN_B, true);
    check(ui_session_pattern_row() == 12, "B walks down the list");
    draw(&c, &dl);
    check(dl_has(&dl, "T13") && !dl_has(&dl, "T05"),
          "the list scrolls to keep the cursor in view");
    ui_session_encoder(&c, 1);
    check(ui_session_pattern_row() == 13, "the encoder scrolls the list");
    for (i = 0; i < 14; i++) ui_session_button(&c, UI_BTN_A, true);
    check(ui_session_pattern_row() == -1 && c.hl == 4,
          "A above T01 returns to the last knob");
    ui_session_button(&c, UI_BTN_B, true);
    ui_session_page_changed(&c);
    check(ui_session_pattern_row() == -1, "a page change leaves the list");
}

int main(int argc, char **argv)
{
    const char *shots = NULL;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--shots") == 0 && i + 1 < argc)
            shots = argv[++i];
    }

    session_view_test_install_direct_sink();
    test_clips();
    test_patterns();
    test_song();
    test_knobs();
    test_popup();
    test_leds();
    test_page_flip();
    test_copy_paste_clear();
    test_ab_nav();
    test_graphic_views();

    if (shots) {
        ui_ctx_t c;

        session_view_test_reset();
        session_view_test_seed();
        fresh_page(&c, UI_SESSION_PAGE_CLIPS);
        ui_session_enter(&c);
        shot(&c, shots, "01_clips");
        fresh_page(&c, UI_SESSION_PAGE_PATTERNS);
        ui_session_enter(&c);
        c.page = UI_SESSION_PAGE_PATTERNS;
        shot(&c, shots, "02_patterns");
        fresh(&c, UI_MODE_SONG);
        ui_session_enter(&c);
        c.page = UI_SONG_PAGE_KNOBS;   /* the knob board is page 2 */
        (void)ui_session_knob(&c, 1, 1, 0);   /* K2 Brush Pat highlighted */
        shot(&c, shots, "03_song_r1");
        (void)ui_session_knob(&c, 2, 1, 0);   /* K3 Loop highlighted */
        shot(&c, shots, "04_song_r2");
        shot(&c, shots, "05_loop_popup");

        /* The graphic views with notes and a running transport. */
        session_view_test_seed();
        session_view_test_seed_notes();
        session_view_test_set_tick(3u * 24u + 5u, 1);
        fresh(&c, UI_MODE_SONG);
        ui_session_enter(&c);
        c.playing = 1;
        c.track = 2;
        shot(&c, shots, "06_song_arrange");
        c.track = 15;                          /* the view follows the track */
        shot(&c, shots, "07_song_arrange_t16");
        fresh_page(&c, UI_SESSION_PAGE_CLIPS);
        ui_session_enter(&c);
        c.playing = 1;
        c.track = 1;
        ui_session_set_selection(1, 0, 0, 2);
        shot(&c, shots, "08_clip_roll");
        fresh_page(&c, UI_SESSION_PAGE_PATTERNS);
        ui_session_enter(&c);
        c.page = UI_SESSION_PAGE_PATTERNS;
        c.playing = 1;
        c.hl = 3;
        ui_session_button(&c, UI_BTN_B, true);  /* into the track list */
        ui_session_button(&c, UI_BTN_B, true);
        shot(&c, shots, "09_pattern_list");
        session_view_test_set_tick(0u, 0);
    }

    /* pages-11: SONG SLOT REPS dialed to INF (32) must stamp SESSION_REPS_INF. */
    {
        ui_ctx_t c;

        session_view_test_reset();
        session_view_test_seed();
        fresh(&c, UI_MODE_SONG);
        ui_session_enter(&c);
        ui_session_set_selection(0, 0, 2, 32);
        ui_session_pad(&c, 0, 5, 100, true);
        check(sv()->slot_pat[5] == 2 && sv()->slot_reps[5] == SESSION_REPS_INF,
              "pages-11: SONG SLOT REPS=INF stamps SESSION_REPS_INF (0xFF)");
    }

    printf("test_ui_session: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
