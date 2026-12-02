/* FX section: the 2-level Clicky Encoder carousel and the direct 3x5 dial
 * boards.  The page is UI-only: every check here
 * drives the public screen contract or the shared dial board, and every edit
 * is observed on the fake FX command sink. */

#include <stdio.h>
#include <string.h>

#include "ui_fxpage.h"
#include "ui/backend_soft.h"
#include "ui/bt/bt_common.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "model/project.h"

static int checks;
static int fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

typedef struct {
    ui_fx_cmd_t log[512];
    int n;
    uint8_t insert[UI_FX_TRACKS];
    int pool_used[UI_FX_BOARD_COUNT];
    int pool_cap[UI_FX_BOARD_COUNT];
    int bypass;
} fake_t;

static fake_t g_fake;

static int fake_cmd(void *user, const ui_fx_cmd_t *cmd)
{
    (void)user;
    if (!cmd) return -1;
    if (g_fake.n < (int)(sizeof g_fake.log / sizeof g_fake.log[0]))
        g_fake.log[g_fake.n++] = *cmd;
    if (cmd->op == UI_FX_OP_LOAD) {
        if (cmd->board == UI_FX_BOARD_SLAP &&
            g_fake.pool_cap[UI_FX_BOARD_SLAP] > 0 &&
            cmd->board != g_fake.insert[cmd->track] &&
            g_fake.pool_used[UI_FX_BOARD_SLAP] >=
                g_fake.pool_cap[UI_FX_BOARD_SLAP])
            return -1;
        g_fake.insert[cmd->track] = cmd->board;
    }
    return 0;
}

static int fake_get(void *user, int board, int slot, int track, float *out)
{
    (void)user;
    (void)board;
    (void)slot;
    (void)track;
    (void)out;
    return -1;
}

static int fake_pool(void *user, int board, int *used, int *cap)
{
    (void)user;
    if (board != UI_FX_BOARD_SLAP && board != UI_FX_BOARD_RESONATOR &&
        board != UI_FX_BOARD_CHORUS)
        return -1;
    if (used) *used = g_fake.pool_used[board];
    if (cap) *cap = g_fake.pool_cap[board];
    return 0;
}

static int fake_insert(void *user, int track)
{
    (void)user;
    if (track < 0 || track >= UI_FX_TRACKS) return -1;
    return g_fake.insert[track];
}

static int fake_bypass(void *user)
{
    (void)user;
    return g_fake.bypass;
}

static const ui_fxpage_sinks_t g_sinks = {
    fake_cmd, fake_get, fake_pool, fake_insert, fake_bypass, NULL
};

static void fake_clear(void)
{
    memset(&g_fake, 0, sizeof g_fake);
    g_fake.pool_cap[UI_FX_BOARD_SLAP] = 4;
    g_fake.pool_cap[UI_FX_BOARD_RESONATOR] = 8;
    g_fake.pool_cap[UI_FX_BOARD_CHORUS] = 4;
}

static void fresh(ui_ctx_t *c, proj_project_t *p)
{
    proj_init(p);
    fake_clear();
    ui_fxpage_reset();
    ui_fxpage_set_sinks(&g_sinks, NULL);
    memset(c, 0, sizeof *c);
    c->p = p;
    c->theme = ui_theme_bigtype();
    c->track = 0;
    ui_fxpage_enter(c);
}

static void press(ui_ctx_t *c, int btn)
{
    ui_fxpage_button(c, btn, true);
    ui_fxpage_button(c, btn, false);
}

static void to_root(ui_ctx_t *c, int root)
{
    ui_fxpage_encoder(c, (root - ui_fxpage_root() + 4) % 4);
}

static void open_board(ui_ctx_t *c, int board)
{
    if (board == UI_FX_BOARD_DUCKER) {
        to_root(c, 1);
        press(c, UI_BTN_ENC);
    } else if (board == UI_FX_BOARD_REVERB) {
        to_root(c, 2);
        press(c, UI_BTN_ENC);
    } else if (board == UI_FX_BOARD_DELAY) {
        to_root(c, 3);
        press(c, UI_BTN_ENC);
    } else {
        int idx = board - (int)UI_FX_BOARD_DELAY;

        to_root(c, 0);
        press(c, UI_BTN_ENC);              /* CAROUSEL_2 */
        ui_fxpage_encoder(c, idx - ui_fxpage_c2_index());
        press(c, UI_BTN_ENC);              /* load + PARAMS */
    }
}

static int dl_has_text(const ui_dl_t *dl, const char *s)
{
    for (int i = 0; i < dl->count; i++) {
        if (dl->commands[i].type == GFX_CMD_TEXT &&
            strcmp(dl->commands[i].data.text.text, s) == 0)
            return 1;
    }
    return 0;
}

static int dl_text_colour(const ui_dl_t *dl, const char *s, uint32_t rgb)
{
    for (int i = 0; i < dl->count; i++) {
        const gfx_cmd_t *g = &dl->commands[i];

        if (g->type == GFX_CMD_TEXT && strcmp(g->data.text.text, s) == 0 &&
            g->rgb == rgb)
            return 1;
    }
    return 0;
}

static void draw(ui_ctx_t *c, ui_dl_t *dl)
{
    const ui_theme_t *t = ui_theme_bigtype();

    ui_dl_init(dl);
    ui_frame_begin(dl, t);
    bt_frame_page(ui_fxpage_level() + 1, 3);
    bt_header(dl, t, "MASTER FX", "T01", false, false);
    c->dl = dl;
    c->theme = t;
    ui_fxpage_draw(c);
    c->dl = NULL;
}

static void test_carousel_state(proj_project_t *p)
{
    ui_ctx_t c;
    ui_dl_t dl;

    fresh(&c, p);
    draw(&c, &dl);
    CHECK(dl_has_text(&dl, "MASTER FX"), "the FX overlay keeps its header");
    CHECK(ui_fxpage_level() == 0 && ui_fxpage_root() == 0,
          "FX opens on CAROUSEL_1 with INSERT focused");
    CHECK(c.page == 0, "page 1 is CAROUSEL_1");
    ui_fxpage_encoder(&c, 1);
    CHECK(ui_fxpage_root() == 1, "encoder browses to DUCKER");
    ui_fxpage_encoder(&c, -1);
    CHECK(ui_fxpage_root() == 0, "encoder browses back to INSERT");
    ui_fxpage_encoder(&c, -1);
    CHECK(ui_fxpage_root() == 3, "encoder wraps backwards to DELAY");
    ui_fxpage_encoder(&c, 1);
    CHECK(ui_fxpage_root() == 0, "encoder wraps to INSERT");

    press(&c, UI_BTN_ENC);
    CHECK(ui_fxpage_level() == 1 && c.page == 1,
          "click on INSERT enters CAROUSEL_2");
    /* A/B scroll a carousel exactly like the encoder; they never change level. */
    press(&c, UI_BTN_B);
    CHECK(ui_fxpage_level() == 1 && ui_fxpage_c2_index() == 1,
          "B scrolls CAROUSEL_2 forward");
    press(&c, UI_BTN_A);
    CHECK(ui_fxpage_level() == 1 && ui_fxpage_c2_index() == 0,
          "A scrolls CAROUSEL_2 back");
    ui_fxpage_back(&c);
    CHECK(ui_fxpage_level() == 0, "BACK returns to CAROUSEL_1");
    ui_fxpage_back(&c);
    CHECK(ui_fxpage_level() == 0, "BACK at CAROUSEL_1 is a no-op");
    press(&c, UI_BTN_B);
    CHECK(ui_fxpage_level() == 0 && ui_fxpage_root() == 1,
          "B scrolls CAROUSEL_1 to DUCKER, no level change");
    press(&c, UI_BTN_A);
    CHECK(ui_fxpage_level() == 0 && ui_fxpage_root() == 0,
          "A scrolls CAROUSEL_1 back to INSERT");

    to_root(&c, 1);
    press(&c, UI_BTN_ENC);
    CHECK(ui_fxpage_level() == 2 &&
          ui_fxpage_active_board() == UI_FX_BOARD_DUCKER &&
          c.page == 2, "DUCKER click opens PARAMS");
    ui_fxpage_back(&c);
    CHECK(ui_fxpage_level() == 0, "BACK from DUCKER goes home");

    to_root(&c, 0);
    press(&c, UI_BTN_ENC);
    ui_fxpage_encoder(&c, 4);
    CHECK(ui_fxpage_c2_index() == 4, "CAROUSEL_2 encoder browses");
    press(&c, UI_BTN_FILL);
    CHECK(ui_fxpage_level() == 0 && ui_fxpage_root() == 0,
          "FILL jumps to CAROUSEL_1");

    /* Loaded INSERT: plain click opens PARAMS; Shift+click opens C2 to replace. */
    to_root(&c, 0);
    press(&c, UI_BTN_ENC);              /* C2 */
    ui_fxpage_encoder(&c, 14 - ui_fxpage_c2_index()); /* DROPOUT */
    press(&c, UI_BTN_ENC);              /* load + PARAMS */
    CHECK(ui_fxpage_level() == 2 &&
          ui_fxpage_active_board() == UI_FX_BOARD_DROPOUT,
          "DROPOUT loaded and opened PARAMS");
    press(&c, UI_BTN_B);
    CHECK(c.hl == 1, "B steps highlight 0->1 on PARAMS");
    press(&c, UI_BTN_A);
    CHECK(c.hl == 0, "A steps highlight 1->0 on PARAMS");
    {
        float v0 = ui_fxpage_param(UI_FX_BOARD_DROPOUT, 0);
        float v1 = ui_fxpage_param(UI_FX_BOARD_DROPOUT, 1);

        press(&c, UI_BTN_B);            /* highlight slot 1 */
        ui_fxpage_encoder(&c, 3);
        CHECK(c.hl == 1, "PARAMS encoder keeps the highlight");
        CHECK(ui_fxpage_param(UI_FX_BOARD_DROPOUT, 1) != v1 &&
              ui_fxpage_param(UI_FX_BOARD_DROPOUT, 0) == v0,
              "PARAMS encoder edits the highlighted parameter only");
        ui_fxpage_encoder(&c, -3);
        CHECK(ui_fxpage_param(UI_FX_BOARD_DROPOUT, 1) == v1,
              "PARAMS encoder turns back to the start value");
        press(&c, UI_BTN_A);
    }
    c.shift = 1;
    press(&c, UI_BTN_ENC);
    c.shift = 0;
    CHECK(ui_fxpage_level() == 1 && ui_fxpage_c2_index() == 14,
          "Shift+click on PARAMS opens C2 to replace FX");
    ui_fxpage_back(&c);
    CHECK(ui_fxpage_level() == 0, "BACK from C2 goes to CAROUSEL_1");
    press(&c, UI_BTN_ENC);
    CHECK(ui_fxpage_level() == 2 &&
          ui_fxpage_active_board() == UI_FX_BOARD_DROPOUT,
          "plain click on loaded INSERT opens PARAMS directly");
    ui_fxpage_back(&c);
    ui_fxpage_back(&c);
    c.shift = 1;
    press(&c, UI_BTN_ENC);
    c.shift = 0;
    CHECK(ui_fxpage_level() == 1,
          "Shift+click on loaded INSERT in C1 opens C2 to replace");
    ui_fxpage_back(&c);
    CHECK(ui_fxpage_level() == 0, "BACK at C2 goes back to C1");
}

static void test_load_and_empty(proj_project_t *p)
{
    ui_ctx_t c;
    int load_at = -1;

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_SLAP);
    CHECK(ui_fxpage_level() == 2 &&
          ui_fxpage_active_board() == UI_FX_BOARD_SLAP,
          "LOAD enters the insert board");
    CHECK(ui_fxpage_insert_of(0) == UI_FX_BOARD_SLAP,
          "the loaded insert follows the sink");
    for (int i = 0; i < g_fake.n; i++)
        if (g_fake.log[i].op == UI_FX_OP_LOAD) load_at = i;
    CHECK(load_at >= 0 && g_fake.log[load_at].board == UI_FX_BOARD_SLAP &&
          g_fake.log[load_at].track == 0,
          "insert load is a command-sink LOAD");
    ui_fxpage_back(&c);
    CHECK(ui_fxpage_level() == 1, "BACK from an insert board goes to C2");
    ui_fxpage_encoder(&c, -ui_fxpage_c2_index());
    CHECK(ui_fxpage_c2_index() == 0, "C2 index 0 is EMPTY");
    press(&c, UI_BTN_ENC);
    CHECK(ui_fxpage_level() == 0 && ui_fxpage_insert_of(0) == UI_FX_BOARD_NONE,
          "00 EMPTY releases the slot");
    CHECK(g_fake.log[g_fake.n - 1].op == UI_FX_OP_LOAD &&
          g_fake.log[g_fake.n - 1].board == UI_FX_BOARD_NONE,
          "EMPTY is a LOAD command, never a direct write");
}

static void test_pattern_init_and_bypass(proj_project_t *p)
{
    ui_ctx_t c;
    float before;

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_REVERB);
    before = ui_fxpage_param(UI_FX_BOARD_REVERB, 1);
    ui_fxpage_knob(&c, 1, 10, 0);
    CHECK(ui_fxpage_param(UI_FX_BOARD_REVERB, 1) != before,
          "a knob turn edits the reverb board");
    g_fake.n = 0;
    press(&c, UI_BTN_PATTERNS);
    CHECK(ui_fxpage_param(UI_FX_BOARD_REVERB, 1) ==
          ui_fxpage_param_default(UI_FX_BOARD_REVERB, 1),
          "PATTERN restores the board defaults");
    CHECK(g_fake.n > 0 && g_fake.log[0].op == UI_FX_OP_INIT,
          "PATTERN starts with a sink INIT");
    CHECK(g_fake.n > 1 && g_fake.log[1].op == UI_FX_OP_SET,
          "every default is also a sink SET");
    press(&c, UI_BTN_PLAY);
    CHECK(ui_fxpage_bypassed() == 0, "PLAY does not toggle FX bypass");
    press(&c, UI_BTN_PLAY);
    CHECK(ui_fxpage_bypassed() == 0, "PLAY leaves FX active");
}

/* BUG_HUNT 32: RESET and the default stop use the DSP's default when the
 * frame provides it, so they land where the sound started. */
static int fake_default(void *user, int board, int slot, int track,
                        float *out)
{
    (void)user; (void)track;
    if (board == UI_FX_BOARD_REVERB && slot == 2) { *out = 9.5f; return 0; }
    return -1;
}

static void test_dsp_defaults(proj_project_t *p)
{
    static const ui_fxpage_sinks_t sinks = {
        fake_cmd, fake_get, fake_pool, fake_insert, fake_bypass,
        fake_default
    };
    ui_ctx_t c;

    fresh(&c, p);
    ui_fxpage_set_sinks(&sinks, NULL);
    open_board(&c, UI_FX_BOARD_REVERB);
    CHECK(ui_fxpage_param_default(UI_FX_BOARD_REVERB, 2) == 9.5f,
          "REVERB DECAY default comes from the DSP");
    CHECK(ui_fxpage_param_default(UI_FX_BOARD_REVERB, 1) == 68.0f,
          "a slot the DSP does not give keeps the board default");
    ui_fxpage_knob(&c, 2, 30, 0);
    press(&c, UI_BTN_PATTERNS);
    CHECK(ui_fxpage_param(UI_FX_BOARD_REVERB, 2) == 9.5f,
          "RESET lands on the DSP default");
    ui_fxpage_set_sinks(&g_sinks, NULL);
}

/* BUG_HUNT 20: the SLAP DSP clamps TIME at 180 ms, so the knob must stop
 * there instead of running a dead top quarter up to 240 ms. */
static void test_slap_time_range(proj_project_t *p)
{
    ui_ctx_t c;

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_SLAP);
    ui_fxpage_knob(&c, 0, 400, 1);
    ui_fxpage_knob(&c, 0, 400, 1);
    CHECK(ui_fxpage_param(UI_FX_BOARD_SLAP, 0) == 180.0f,
          "SLAP TIME tops out at the DSP's 180 ms");
}

static void test_default_stop(proj_project_t *p)
{
    ui_ctx_t c;
    float def;

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_REVERB);
    def = ui_fxpage_param_default(UI_FX_BOARD_REVERB, 2);
    CHECK(ui_fxpage_param(UI_FX_BOARD_REVERB, 2) == def,
          "REVERB DECAY starts on its default");
    ui_fxpage_knob(&c, 2, 1, 0);
    CHECK(ui_fxpage_param(UI_FX_BOARD_REVERB, 2) > def,
          "one detent above the default");
    ui_fxpage_knob(&c, 2, -2, 0);
    CHECK(ui_fxpage_param(UI_FX_BOARD_REVERB, 2) == def,
          "a fine turn across the default stops exactly on it");
    ui_fxpage_knob(&c, 2, -1, 0);
    CHECK(ui_fxpage_param(UI_FX_BOARD_REVERB, 2) < def,
          "one detent below the default");
    ui_fxpage_knob(&c, 2, 2, 0);
    CHECK(ui_fxpage_param(UI_FX_BOARD_REVERB, 2) == def,
          "a fine turn up across the default stops exactly on it");
}

/* DELAY TIME in TEMPO mode snaps to division centres.  The default stop
 * must not apply there: from 1/8D's centre a one-detent turn down crossed
 * the board default (40, still inside 1/8D) and stopped on it, so the
 * detent changed nothing. */
static void test_default_stop_tempo(proj_project_t *p)
{
    ui_ctx_t c;
    float step = 100.0f / 8.0f;

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_DELAY);
    CHECK(ui_fxpage_param(UI_FX_BOARD_DELAY, 1) == 1.0f,
          "DELAY starts in TEMPO mode");
    ui_fxpage_knob(&c, 0, 1, 0);           /* -> centre of division 4 */
    ui_fxpage_knob(&c, 0, -1, 0);          /* -> centre of division 3 */
    CHECK(ui_fxpage_param(UI_FX_BOARD_DELAY, 0) == 3.5f * step,
          "TEMPO TIME sits on division 3's centre");
    ui_fxpage_knob(&c, 0, -1, 0);
    CHECK(ui_fxpage_param(UI_FX_BOARD_DELAY, 0) == 2.5f * step,
          "one detent down from division 3 reaches division 2");
}

static void test_board_maps(proj_project_t *p)
{
    static const int boards[] = {
        UI_FX_BOARD_DUCKER, UI_FX_BOARD_REVERB, UI_FX_BOARD_DELAY,
        UI_FX_BOARD_SLAP, UI_FX_BOARD_RESONATOR, UI_FX_BOARD_CHORUS,
        UI_FX_BOARD_LIQUID, UI_FX_BOARD_SHATTER, UI_FX_BOARD_WAVEFOLDER,
        UI_FX_BOARD_BITCRUSH, UI_FX_BOARD_OVERDRIVE, UI_FX_BOARD_PHASER,
        UI_FX_BOARD_RINGMOD, UI_FX_BOARD_FREQSHIFT, UI_FX_BOARD_FORMANT,
        UI_FX_BOARD_MELT, UI_FX_BOARD_DROPOUT, UI_FX_BOARD_RECTIFIER
    };

    for (unsigned b = 0; b < sizeof boards / sizeof boards[0]; b++) {
        ui_ctx_t c;
        ui_knob_slot_t slots[15];
        int board = boards[b];

        fresh(&c, p);
        open_board(&c, board);
        CHECK(ui_fxpage_level() == 2 && ui_fxpage_active_board() == board,
              "the board opened for its map audit");
        ui_fxpage_knob_map(&c, 0, slots);
        CHECK(slots[4].mapped && strcmp(slots[4].label, "DRY/WET") == 0,
              "Row 1 Col 5 is DRY/WET on every board");
        for (int k = 0; k < 15; k++) {
            if (!ui_fxpage_slot_populated(board, k)) {
                CHECK(!slots[k].mapped, "an unpopulated slot is dimmed");
                CHECK(strcmp(slots[k].value, "\xe2\x80\x94") == 0,
                      "an unpopulated slot draws the em dash");
                CHECK(ui_fxpage_knob(&c, k, 1, 0) == 0,
                      "an unpopulated slot ignores the knob");
                continue;
            }
            CHECK(slots[k].mapped, "a populated slot maps its knob");
            CHECK(strcmp(slots[k].label,
                         ui_fxpage_slot_label(board, k)) == 0,
                  "the tile label is the spec label");
            CHECK(slots[k].value[0] != '\0', "the tile has a value");
        }

        /* Every populated knob must reach the sink in at least one
         * direction; a maximum-value enum only moves the other way. */
        for (int k = 0; k < 15; k++) {
            float before;
            int moved;

            if (!ui_fxpage_slot_populated(board, k)) continue;
            before = ui_fxpage_param(board, k);
            g_fake.n = 0;
            moved = ui_fxpage_knob(&c, k, 1, 0);
            if (before == ui_fxpage_param(board, k))
                moved = ui_fxpage_knob(&c, k, -1, 0);
            CHECK(moved == 1, "a populated knob accepts the turn");
            CHECK(g_fake.n >= 1 && g_fake.log[g_fake.n - 1].op == UI_FX_OP_SET &&
                  g_fake.log[g_fake.n - 1].board == board &&
                  g_fake.log[g_fake.n - 1].slot == k,
                  "the edit is a command-sink SET for this tile");
        }
    }
}

static void test_units(proj_project_t *p)
{
    ui_ctx_t c;
    char s[32];

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_DUCKER);
    ui_fxpage_slot_text(UI_FX_BOARD_DUCKER, 0, -18.0f, s, sizeof s);
    CHECK(strstr(s, "dB") != NULL, "DUCKER threshold keeps dB");
    ui_fxpage_slot_text(UI_FX_BOARD_DUCKER, 2, 10.0f, s, sizeof s);
    CHECK(strstr(s, "ms") != NULL, "DUCKER attack keeps ms");
    ui_fxpage_slot_text(UI_FX_BOARD_DUCKER, 1, 4.0f, s, sizeof s);
    CHECK(strstr(s, ":1") != NULL, "DUCKER ratio is a ratio");
    ui_fxpage_slot_text(UI_FX_BOARD_DUCKER, 4, 100.0f, s, sizeof s);
    CHECK(strcmp(s, "100%") == 0, "DRY/WET is a percentage");

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_REVERB);
    ui_fxpage_slot_text(UI_FX_BOARD_REVERB, 5, 1.4f, s, sizeof s);
    CHECK(strstr(s, "Hz") != NULL, "REVERB mod rate keeps Hz");
    ui_fxpage_slot_text(UI_FX_BOARD_REVERB, 0, 24.0f, s, sizeof s);
    CHECK(strstr(s, "ms") != NULL, "REVERB pre-delay keeps ms");

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_DELAY);
    ui_fxpage_slot_text(UI_FX_BOARD_DELAY, 0, 40.0f, s, sizeof s);
    CHECK(strcmp(s, "1/8T") == 0, "DELAY tempo time shows a division");
    ui_fxpage_knob(&c, 1, -1, 0);             /* MS */
    ui_fxpage_slot_text(UI_FX_BOARD_DELAY, 0, 40.0f, s, sizeof s);
    CHECK(strstr(s, "ms") != NULL, "DELAY MS time shows milliseconds");

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_FORMANT);
    ui_fxpage_slot_text(UI_FX_BOARD_FORMANT, 0, 3.0f, s, sizeof s);
    CHECK(strcmp(s, "O") == 0, "FORMANT vowel shows A E I O U names");
    ui_fxpage_slot_text(UI_FX_BOARD_FORMANT, 1, 1.0f, s, sizeof s);
    CHECK(strstr(s, "x") != NULL, "FORMANT shift is a multiplier");

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_RESONATOR);
    ui_fxpage_slot_text(UI_FX_BOARD_RESONATOR, 0, 60.0f, s, sizeof s);
    CHECK(strcmp(s, "C4") == 0, "RESONATOR pitch is a note name");
    ui_fxpage_slot_text(UI_FX_BOARD_RESONATOR, 1, -10.0f, s, sizeof s);
    CHECK(strstr(s, "ct") != NULL, "RESONATOR fine is cents");
}

static void test_pool_status(proj_project_t *p)
{
    ui_ctx_t c;
    ui_dl_t dl;
    const ui_theme_t *t = ui_theme_bigtype();

    fresh(&c, p);
    g_fake.pool_used[UI_FX_BOARD_SLAP] = 3;
    g_fake.pool_used[UI_FX_BOARD_RESONATOR] = 8;
    g_fake.pool_used[UI_FX_BOARD_CHORUS] = 1;
    to_root(&c, 0);
    press(&c, UI_BTN_ENC);
    draw(&c, &dl);
    CHECK(dl_has_text(&dl, "SLAP 3/4"), "pool header shows SLAP 3/4");
    CHECK(dl_has_text(&dl, "RES 8/8"), "pool header shows RES 8/8");
    CHECK(dl_has_text(&dl, "CHR 1/4"), "pool header shows CHR 1/4");
    CHECK(dl_text_colour(&dl, "RES 8/8", t->red),
          "an exhausted pool is red");

    /* A full pooled target is refused cleanly and stays on CAROUSEL_2. */
    g_fake.pool_used[UI_FX_BOARD_SLAP] = 4;
    ui_fxpage_encoder(&c, 1 - ui_fxpage_c2_index());
    g_fake.n = 0;
    press(&c, UI_BTN_ENC);
    CHECK(ui_fxpage_level() == 1 && ui_fxpage_pool_full() == 1,
          "POOL FULL rejects the load and keeps the picker");
    CHECK(g_fake.n == 0 || g_fake.log[g_fake.n - 1].op != UI_FX_OP_LOAD,
          "a refused load sends no LOAD command");
    draw(&c, &dl);
    CHECK(dl_has_text(&dl, "POOL FULL"), "CAROUSEL_2 header shows POOL FULL");
    CHECK(dl_text_colour(&dl, "POOL FULL", t->red),
          "POOL FULL is red");
}

static void test_track_switch(proj_project_t *p)
{
    ui_ctx_t c;

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_CHORUS);
    CHECK(ui_fxpage_insert_of(0) == UI_FX_BOARD_CHORUS,
          "track 1 has the chorus");
    c.focus_track = -1;
    ui_fxpage_pad(&c, 3, 5, 100, true);
    CHECK(c.track == 0 && c.focus_track == -1 && ui_fxpage_level() == 2,
          "a pad tap on FX does not switch track or leave the board");
}

static void test_track_follow(proj_project_t *p)
{
    ui_ctx_t c;

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_CHORUS);
    CHECK(ui_fxpage_insert_of(0) == UI_FX_BOARD_CHORUS,
          "track 1 has the chorus");
    ui_fxpage_follow_track(&c, 5);
    CHECK(c.track == 5 && ui_fxpage_insert_of(5) == UI_FX_BOARD_NONE,
          "following the selected track shows track 6's empty insert");
    CHECK(ui_fxpage_level() == 1,
          "an empty insert drops the board back to CAROUSEL_2");
    ui_fxpage_follow_track(&c, 0);
    CHECK(c.track == 0 && ui_fxpage_insert_of(0) == UI_FX_BOARD_CHORUS,
          "following back shows track 1's chorus again");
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

    draw(c, &dl);
    CHECK(ui_backend_soft_validate_guard(&dl, &err), err ? err : "guard");
    err = NULL;
    CHECK(ui_dl_validate_roles(&dl, ui_theme_bigtype(), &err),
          err ? err : "roles");
    err = NULL;
    CHECK(ui_dl_validate_glyphs(&dl, &err), err ? err : "glyphs");
    CHECK(ui_dl_eve_entries(&dl) <= 1900, "frame fits the 1,900-word budget");
    if (fails) return;
    ui_backend_soft_render(&dl, fb);
    if (dir) write_ppm(dir, name, fb);
}

static void test_shots(proj_project_t *p, const char *dir)
{
    ui_ctx_t c;

    if (!dir) return;
    fresh(&c, p);
    shot(&c, dir, "01_carousel_1");
    to_root(&c, 0);
    press(&c, UI_BTN_ENC);
    shot(&c, dir, "02_carousel_2");
    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_DUCKER);
    shot(&c, dir, "03_ducker");
    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_REVERB);
    shot(&c, dir, "04_reverb");
    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_SLAP);
    shot(&c, dir, "05_slap_dimmed");
}

static void test_insert_display_and_clear(proj_project_t *p)
{
    ui_ctx_t c;
    ui_dl_t dl;

    fresh(&c, p);
    open_board(&c, UI_FX_BOARD_DROPOUT);
    ui_fxpage_back(&c);
    ui_fxpage_back(&c);
    CHECK(ui_fxpage_level() == 0, "back twice from DROPOUT lands on C1");
    draw(&c, &dl);
    CHECK(dl_has_text(&dl, "DROPOUT"), "C1 shows loaded DROPOUT name");
    CHECK(!dl_has_text(&dl, "INSERT - CLEAR OR SHIFT+CLICK"),
          "C1 omits redundant help text");
    CHECK(dl_has_text(&dl, "TRACK SLOT"), "C1 keeps TRACK SLOT sub-label");
    shot(&c, NULL, "c1_dropout");
    CHECK(ui_fxpage_clear(&c) == 1, "CLEAR removes loaded DROPOUT");
    CHECK(ui_fxpage_insert_of(0) == UI_FX_BOARD_NONE &&
          ui_fxpage_level() == 0,
          "CLEAR resets track insert to EMPTY on C1");
    CHECK(g_fake.n > 0 && g_fake.log[g_fake.n - 1].op == UI_FX_OP_LOAD &&
          g_fake.log[g_fake.n - 1].board == UI_FX_BOARD_NONE,
          "CLEAR emits UI_FX_OP_LOAD(NONE)");
    CHECK(ui_fxpage_clear(&c) == 0, "CLEAR when empty is a no-op");
    draw(&c, &dl);
    CHECK(dl_has_text(&dl, "TRACK SLOT"), "empty C1 shows TRACK SLOT");

    /* Load SHATTER, check C1 display, remove via CLEAR, then test 00 EMPTY. */
    open_board(&c, UI_FX_BOARD_SHATTER);
    CHECK(ui_fxpage_param(UI_FX_BOARD_SHATTER, 4) ==
          ui_fxpage_param_default(UI_FX_BOARD_SHATTER, 4),
          "switching into SHATTER initializes its own board defaults");
    ui_fxpage_back(&c);
    ui_fxpage_back(&c);
    draw(&c, &dl);
    CHECK(dl_has_text(&dl, "SHATTER"), "C1 shows loaded SHATTER name");
    shot(&c, NULL, "c1_shatter");
    CHECK(ui_fxpage_clear(&c) == 1, "CLEAR removes loaded SHATTER");
    CHECK(ui_fxpage_insert_of(0) == UI_FX_BOARD_NONE,
          "SHATTER cleared cleanly");

    open_board(&c, UI_FX_BOARD_SHATTER);
    ui_fxpage_back(&c);
    CHECK(ui_fxpage_level() == 1, "BACK from SHATTER PARAMS enters C2");
    ui_fxpage_encoder(&c, -ui_fxpage_c2_index());
    CHECK(ui_fxpage_c2_index() == 0, "C2 scrolled to 00 EMPTY");
    press(&c, UI_BTN_ENC);
    CHECK(ui_fxpage_insert_of(0) == UI_FX_BOARD_NONE &&
          ui_fxpage_level() == 0,
          "00 EMPTY removes SHATTER and returns to C1");
}

int main(int argc, char **argv)
{
    static proj_project_t p;
    const char *shots = NULL;

    if (argc > 2 && strcmp(argv[1], "--shots") == 0) shots = argv[2];

    test_carousel_state(&p);
    test_load_and_empty(&p);
    test_pattern_init_and_bypass(&p);
    test_default_stop(&p);
    test_dsp_defaults(&p);
    test_slap_time_range(&p);
    test_default_stop_tempo(&p);
    test_board_maps(&p);
    test_units(&p);
    test_pool_status(&p);
    test_track_switch(&p);
    test_track_follow(&p);
    test_insert_display_and_clear(&p);
    test_shots(&p, shots);

    printf("test_ui_fxpage: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
