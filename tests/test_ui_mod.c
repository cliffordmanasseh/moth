/* Host tests for the MOD page against the real seq/mod model: the labelled
 * MATRIX view and the KNOBS dial board, the pad matrix, the T01..T16 columns,
 * page switching, the LED grammar and the command sink.
 *
 * With --shots DIR the states are rendered through the software backend
 * (320 x 240 PPM) into DIR. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_mod.h"
#include "mod_view.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"
#include "ui/bt/bt_common.h"
#include "engine/engine.h"
#include "model/project.h"

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

static ui_ctx_t c;
static proj_project_t *p;

/* The command sink the frame installs: apply in the control context. */
static int mod_test_sink(void *user, int track, int kind, int index,
                         int a, int b, float value)
{
    (void)user;
    return mod_cmd_apply(track, kind, index, a, b, value) == MOD_OK ? 0 : -1;
}

static const mod_pin_t *pin_at(const modv_view_t *v, int src, int di)
{
    int slot = mod_view_pin_slot(v, src, di);

    return slot >= 0 ? &v->vm.pin[v->track][slot] : NULL;
}

static int slots_used(const modv_view_t *v)
{
    return v->vm.npins[v->track];
}

static int dest_of(int kind, const char *name)
{
    modv_view_t v;
    int i;

    mod_view_read(2, &v);
    for (i = 0; i < v.n_dest; i++) {
        if (mod_dest_kind(v.engine_type, i) != kind) continue;
        if (strcmp(mod_dest_name(v.engine_type, i), name) == 0) return i;
    }
    return -1;
}

static int has_text(const ui_dl_t *dl, const char *s)
{
    int i;

    for (i = 0; i < dl->count; i++) {
        if (dl->commands[i].type == GFX_CMD_TEXT &&
            strcmp(dl->commands[i].data.text.text, s) == 0)
            return 1;
    }
    return 0;
}

static int has_text_prefix(const ui_dl_t *dl, const char *s)
{
    int i;

    for (i = 0; i < dl->count; i++) {
        if (dl->commands[i].type == GFX_CMD_TEXT &&
            strncmp(dl->commands[i].data.text.text, s, strlen(s)) == 0)
            return 1;
    }
    return 0;
}

static int red_texts(const ui_dl_t *dl)
{
    int i, n = 0;

    for (i = 0; i < dl->count; i++) {
        if (dl->commands[i].type == GFX_CMD_TEXT &&
            dl->commands[i].role == UI_ROLE_NOW)
            n++;
    }
    return n;
}

static int has_rect(const ui_dl_t *dl, int x0, int y0, int x1, int y1)
{
    int i;

    for (i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];

        if (cmd->type == GFX_CMD_RECT && cmd->data.rect.x0 == x0 &&
            cmd->data.rect.y0 == y0 && cmd->data.rect.x1 == x1 &&
            cmd->data.rect.y1 == y1)
            return 1;
    }
    return 0;
}

static int red_rect_at(const ui_dl_t *dl, int x0, int y0)
{
    int i;

    for (i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];

        if (cmd->type == GFX_CMD_RECT && cmd->role == UI_ROLE_NOW &&
            cmd->data.rect.x0 == x0 && cmd->data.rect.y0 == y0)
            return 1;
    }
    return 0;
}

static void setup(void)
{
    int fm = engine_type_find("fm");

    proj_init(p);
    p->tempo = 120.0f;
    if (fm >= 0) {
        p->track[3].engine = (uint8_t)fm;
        p->track[3].type = (uint8_t)fm;
    }
    mod_init(44100.0f, 1u);
    mod_view_set_sink(mod_test_sink, NULL);
    memset(&c, 0, sizeof c);
    c.p = p;
    c.track = 2;
    c.theme = ui_theme_bigtype();
    ui_mod_enter(&c);
}

static void draw(ui_dl_t *dl)
{
    const ui_theme_t *t = ui_theme_bigtype();

    ui_dl_init(dl);
    ui_frame_begin(dl, t);
    bt_header(dl, t, "", "", false, false);
    c.dl = dl;
    ui_mod_draw(&c);
    c.dl = NULL;
}

static void header(char *left, int lcap, char *right, int rcap)
{
    ui_mod_header_text(&c, left, lcap, right, rcap);
}

static void open_knobs(void)
{
    ui_mod_button(&c, UI_BTN_PAGE_DOWN, true);
    CHECK(ui_mod_page() == UI_MOD_PAGE_KNOBS, "NEXT opens KNOBS");
}

/* ------------------------------------------------------- MATRIX page 1 --- */

static void test_matrix_page(void)
{
    ui_dl_t dl;
    char nm[32], left[64], right[24];
    const char *err = NULL;
    int i;

    CHECK(ui_mod_page() == UI_MOD_PAGE_MATRIX, "MOD opens on MATRIX");
    CHECK(ui_mod_scroll() == 0, "the Y window starts at row 1");
    CHECK(ui_mod_focus_src() == 0 && ui_mod_focus_dest() == 0,
          "focus starts on L1 / destination 1");

    header(left, sizeof left, right, sizeof right);
    CHECK(strcmp(left, "T03 WAVETABLE // MOD MATRIX") == 0,
          "MATRIX header names the track and engine");
    CHECK(strcmp(right, "SLOTS 0/16") == 0,
          "MATRIX header shows the real pin count in red");

    CHECK(ui_mod_row_name(&c, 0, nm, sizeof nm) == 0 &&
          strcmp(nm, "O1 POS") == 0,
          "row 1 is the engine's real parameter name");

    draw(&dl);
    CHECK(ui_dl_eve_entries(&dl) <= 1900, "MATRIX fits the 1,900-word budget");
    CHECK(ui_backend_soft_validate_guard(&dl, &err), err ? err : "guard");
    err = NULL;
    CHECK(ui_dl_validate_roles(&dl, ui_theme_bigtype(), &err),
          err ? err : "roles");
    err = NULL;
    CHECK(ui_backend_soft_validate_text_fit(&dl, &err), err ? err : "text fit");
    CHECK(has_text(&dl, "T03 WAVETABLE // MOD MATRIX"),
          "the MATRIX header is drawn");
    CHECK(has_text(&dl, "SLOTS 0/16"), "the red slot count is drawn");
    for (i = 0; i < 8; i++)
        CHECK(has_text(&dl, (const char *[]){ "L1", "L2", "L3", "L4", "E1",
                                              "E2", "ST", "RN" }[i]),
              "every source header is drawn");
    for (i = 0; i < 8; i++) {
        char want[32];

        ui_mod_row_name(&c, i, want, sizeof want);
        CHECK(has_text(&dl, want), "every visible row label is drawn");
    }
    CHECK(has_rect(&dl, 309, 54, 313, 206), "the scrollbar track is drawn");
    CHECK(red_rect_at(&dl, 107, 55), "the focused cell is solid red");
    CHECK(!has_text(&dl, "TAP A PAD TO PATCH A PIN"),
          "the matrix has no page footer");
    CHECK(!has_text(&dl, "NEXT: KNOBS"), "the matrix has no NEXT hint");
    CHECK(red_texts(&dl) >= 2, "the header and focused column are red");
}

static void test_enum_excluded(void)
{
    modv_view_t v;
    int i, discrete_seen = 0;

    mod_view_read(2, &v);
    for (i = 0; i < v.n_dest; i++) {
        const char *nm = mod_dest_name(v.engine_type, i);
        const engine_vtable_t *vt = engine_type(v.engine_type);
        int k;

        for (k = 0; vt && k < (int)vt->param_count; k++)
            if (strcmp(vt->param_info[k].name, nm) == 0 &&
                vt->param_info[k].kind == ENGINE_PARAM_DISCRETE)
                discrete_seen = 1;
    }
    CHECK(!discrete_seen, "enum engine parameters are not destinations");
    CHECK(mod_dest_count(v.engine_type) == v.n_dest,
          "the view count matches mod_dest_count");
    CHECK(mod_dest_kind(v.engine_type, v.n_dest - 1) == MOD_DEST_KIND_FX,
          "the list ends with the four FX rows");
}

static void test_row_labels(void)
{
    char nm[32];
    modv_view_t v;
    int i, vol = dest_of(MOD_DEST_KIND_MIX, "VOLUME");

    CHECK(vol >= 8, "MIX rows follow the engine rows");
    while (ui_mod_scroll() + 7 < vol) ui_mod_button(&c, UI_BTN_B, true);
    for (i = 0; i < 8; i++) {
        if (ui_mod_row_name(&c, i, nm, sizeof nm) == 0 &&
            strcmp(nm, "MIX: VOLUME") == 0)
            break;
    }
    CHECK(i < 8, "the MIX rows are labelled MIX: ...");
    ui_mod_button(&c, UI_BTN_B, true);
    for (i = 0; i < 8; i++) {
        if (ui_mod_row_name(&c, i, nm, sizeof nm) == 0 &&
            strcmp(nm, "MIX: PAN") == 0)
            break;
    }
    CHECK(i < 8, "PAN is the next row");
    mod_view_read(2, &v);
    (void)v;
}

static void test_patch_focus_remove(void)
{
    modv_view_t v;
    ui_dl_t dl;
    char left[64], right[24];

    mod_view_read(2, &v);
    CHECK(pin_at(&v, 0, 0) == NULL, "starts unpatched");

    ui_mod_pad(&c, 0, 0, 100, true);      /* L1 -> dest 0 */
    mod_view_read(2, &v);
    CHECK(pin_at(&v, 0, 0) != NULL, "tap on an empty cell patches");
    CHECK(pin_at(&v, 0, 0)->depth == 35, "a new pin starts at +35%");
    CHECK(mod_pin_curve(pin_at(&v, 0, 0)) == MOD_CURVE_LIN,
          "default curve LIN");
    CHECK(mod_pin_polarity(pin_at(&v, 0, 0)) == MOD_POL_BIP,
          "default polarity BIP");
    header(left, sizeof left, right, sizeof right);
    CHECK(strcmp(right, "SLOTS 1/16") == 0, "the slot count follows the patch");
    draw(&dl);
    CHECK(!has_text_prefix(&dl, "L1 ->"),
          "the matrix does not repeat the pin in a footer");
    CHECK(ui_mod_page() == UI_MOD_PAGE_MATRIX,
          "a pad tap never flips the page");

    ui_mod_pad(&c, 0, 0, 100, true);
    mod_view_read(2, &v);
    CHECK(slots_used(&v) == 1, "focusing does not patch a second pin");

    ui_mod_pad(&c, 0, 4, 100, true);      /* E1 -> dest 0 */
    mod_view_read(2, &v);
    CHECK(pin_at(&v, 4, 0) != NULL && slots_used(&v) == 2,
          "a second source adds a second pin");
    header(left, sizeof left, right, sizeof right);
    CHECK(strcmp(right, "SLOTS 2/16") == 0, "two pins are counted");

    c.shift = 1;
    ui_mod_pad(&c, 0, 4, 100, true);
    c.shift = 0;
    mod_view_read(2, &v);
    CHECK(pin_at(&v, 4, 0) == NULL, "Shift+tap removes the pin");
    CHECK(pin_at(&v, 0, 0) != NULL, "other pins survive");
    header(left, sizeof left, right, sizeof right);
    CHECK(strcmp(right, "SLOTS 1/16") == 0, "the count drops after a removal");

    c.shift = 1;
    ui_mod_pad(&c, 0, 7, 100, true);
    c.shift = 0;
    mod_view_read(2, &v);
    CHECK(pin_at(&v, 7, 0) == NULL,
          "Shift+tap on an empty cell does nothing");

    ui_mod_pad(&c, 0, 8, 100, true);
    ui_mod_pad(&c, 7, 14, 100, true);
    mod_view_read(2, &v);
    CHECK(pin_at(&v, 0, 0) != NULL && slots_used(&v) == 1,
          "columns 8..15 stay dark and inert");
}

/* VIEW (CLEAR) really removes the focused pin: this is the strong
 * ui_mod_clear() the frame calls, replacing the weak default. */
static void test_clear_pin(void)
{
    modv_view_t v;

    setup();
    mod_view_read(2, &v);
    CHECK(ui_mod_clear(&c) == 0, "CLEAR with no pin is a no-op");

    ui_mod_pad(&c, 0, 0, 100, true);      /* L1 -> dest 0 */
    ui_mod_pad(&c, 0, 4, 100, true);      /* E1 -> dest 0, focused */
    mod_view_read(2, &v);
    CHECK(slots_used(&v) == 2, "two pins before CLEAR");

    CHECK(ui_mod_clear(&c) == 1, "CLEAR removes the focused pin");
    mod_view_read(2, &v);
    CHECK(pin_at(&v, 4, 0) == NULL, "the focused pin is gone");
    CHECK(pin_at(&v, 0, 0) != NULL && slots_used(&v) == 1,
          "the other pin survives CLEAR");
    CHECK(c.hl == 5, "CLEAR moves the highlight to the source board");

    /* The same body works from the KNOBS page. */
    ui_mod_pad(&c, 0, 4, 100, true);
    open_knobs();
    CHECK(ui_mod_clear(&c) == 1, "CLEAR works on the KNOBS page too");
    mod_view_read(2, &v);
    CHECK(pin_at(&v, 4, 0) == NULL && slots_used(&v) == 1,
          "KNOBS CLEAR removes the focused pin");
    ui_mod_button(&c, UI_BTN_PAGE_UP, true);
}

static void test_scroll(void)
{
    char left[64], right[24];

    setup();
    CHECK(ui_mod_scroll() == 0, "scroll starts at 0");
    ui_mod_button(&c, UI_BTN_A, true);
    CHECK(ui_mod_scroll() == 0, "A at the top does not scroll");
    ui_mod_button(&c, UI_BTN_B, true);
    ui_mod_button(&c, UI_BTN_B, true);
    CHECK(ui_mod_scroll() == 2, "B scrolls the Y window down");

    ui_mod_encoder(&c, 3);
    CHECK(ui_mod_scroll() == 5, "MATRIX encoder turn scrolls the window");
    ui_mod_encoder(&c, -2);
    CHECK(ui_mod_scroll() == 3, "MATRIX encoder turn scrolls back");

    for (int i = 0; i < 40; i++) ui_mod_button(&c, UI_BTN_B, true);
    {
        modv_view_t v;

        mod_view_read(2, &v);
        CHECK(ui_mod_scroll() == v.n_dest - 8,
              "the window clamps on the last eight destinations");
    }
    for (int i = 0; i < 40; i++) ui_mod_button(&c, UI_BTN_A, true);
    CHECK(ui_mod_scroll() == 0, "A returns to the first window");

    ui_mod_pad(&c, 2, 0, 100, true);      /* L1 -> dest 2 */
    ui_mod_button(&c, UI_BTN_B, true);
    header(left, sizeof left, right, sizeof right);
    CHECK(strcmp(right, "SLOTS 1/16") == 0,
          "scrolling does not move or drop the pin");
}

static void test_page_switch(void)
{
    char left[64], right[24];
    ui_knob_slot_t s15[15];

    setup();
    CHECK(ui_mod_page() == UI_MOD_PAGE_MATRIX, "MATRIX is the default page");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(!s15[0].mapped && !s15[5].mapped, "MATRIX has no live dial board");
    CHECK(ui_mod_knob(&c, 5, 1, 0) == 0, "MATRIX knobs are inert");
    CHECK(ui_mod_page() == UI_MOD_PAGE_MATRIX,
          "a knob turn never auto-flips the page");

    ui_mod_pad(&c, 0, 0, 100, true);
    ui_mod_button(&c, UI_BTN_PAGE_DOWN, true);
    CHECK(ui_mod_page() == UI_MOD_PAGE_KNOBS, "NEXT opens KNOBS");
    header(left, sizeof left, right, sizeof right);
    CHECK(strcmp(left, "T03 KNOBS // L1 -> o1_pos") == 0 ||
          strcmp(left, "T03 KNOBS // L1 -> O1 POS") == 0,
          "KNOBS header names source and destination");
    CHECK(strcmp(right, "BACK: MATRIX") == 0, "KNOBS offers BACK in red");

    ui_mod_button(&c, UI_BTN_PAGE_DOWN, true);
    CHECK(ui_mod_page() == UI_MOD_PAGE_KNOBS, "NEXT on KNOBS is inert");
    c.hl = 4;
    ui_mod_button(&c, UI_BTN_ENC, true);
    CHECK(ui_mod_page() == UI_MOD_PAGE_KNOBS,
          "encoder click on KNOBS is the board's, not BACK");

    ui_mod_button(&c, UI_BTN_PAGE_UP, true);
    CHECK(ui_mod_page() == UI_MOD_PAGE_MATRIX, "BACK returns to MATRIX");
    ui_mod_button(&c, UI_BTN_ENC, true);
    CHECK(ui_mod_page() == UI_MOD_PAGE_KNOBS,
          "encoder click on MATRIX opens KNOBS");

    ui_mod_pad(&c, 1, 1, 100, true);
    CHECK(ui_mod_page() == UI_MOD_PAGE_KNOBS,
          "a pad tap on KNOBS stays on KNOBS");
    ui_mod_button(&c, UI_BTN_PAGE_UP, true);
    ui_mod_pad(&c, 1, 1, 100, true);
    CHECK(ui_mod_page() == UI_MOD_PAGE_MATRIX,
          "a pad tap on MATRIX stays on MATRIX");
    ui_mod_set_track(0);     /* T01 */
    CHECK(ui_mod_page() == UI_MOD_PAGE_MATRIX,
          "a track switch never flips the page");
}

static void test_track_columns(void)
{
    char left[64], right[24];
    modv_view_t v;

    setup();
    ui_mod_pad(&c, 0, 0, 100, true);      /* a pin on T03 */
    CHECK(ui_mod_active_track() == 2, "patching keeps the active track");

    /* Column 16 row 0 = T01. */
    ui_mod_set_track(0);
    CHECK(ui_mod_active_track() == 0, "column 16 row 1 selects T01");
    mod_view_read(0, &v);
    CHECK(v.vm.npins[0] == 0, "T01 has no pins");
    header(left, sizeof left, right, sizeof right);
    CHECK(strncmp(left, "T01 WAVETABLE // ", 17) == 0,
          "the header follows the track and its engine");
    CHECK(strcmp(right, "SLOTS 0/16") == 0, "T01 is unpatched");

    /* Column 17 row 3 = T12. */
    ui_mod_set_track(11);
    CHECK(ui_mod_active_track() == 11, "column 17 row 4 selects T12");
    ui_mod_set_track(2);     /* back to T03 */
    CHECK(ui_mod_active_track() == 2, "column 16 row 3 selects T03");
    header(left, sizeof left, right, sizeof right);
    CHECK(strcmp(right, "SLOTS 1/16") == 0, "T03's pin is back on the header");

    /* T04 is the FM track: its destination names differ from T03's. */
    ui_mod_set_track(3);
    CHECK(ui_mod_active_track() == 3, "T04 selected");
    {
        char a[24], b[24];

        ui_mod_set_track(2);
        ui_mod_row_name(&c, 1, a, sizeof a);
        ui_mod_set_track(3);
        ui_mod_row_name(&c, 1, b, sizeof b);
        CHECK(strcmp(a, b) != 0, "a different engine shows different rows");
    }
}

static void test_led_grammar(void)
{
    uint8_t led[8][16];
    modv_view_t v;

    setup();
    ui_mod_leds(&c, led);
    CHECK(!ui_led_is_lit(led[0][0]), "unpatched cell is dark");

    ui_mod_pad(&c, 0, 0, 100, true);
    ui_mod_leds(&c, led);
    CHECK(ui_led_is_lit(led[0][0]) && ui_led_is_bright(led[0][0]),
          "focused pin is solid red");
    CHECK(!ui_led_is_blink(led[0][0]), "focused pin is not dashed");

    ui_mod_pad(&c, 0, 4, 100, true);
    ui_mod_leds(&c, led);
    CHECK(ui_led_is_lit(led[0][0]) && !ui_led_is_bright(led[0][0]),
          "a patched, unfocused pin is dim white");
    CHECK(!ui_led_is_blink(led[0][0]), "a patched pin is solid");

    open_knobs();
    c.hl = 3;
    ui_mod_button(&c, UI_BTN_ENC, true);
    mod_view_read(2, &v);
    CHECK(pin_at(&v, 4, 0) && mod_pin_muted(pin_at(&v, 4, 0)),
          "PIN STATE push mutes the focused pin");
    ui_mod_pad(&c, 0, 0, 100, true);
    ui_mod_leds(&c, led);
    CHECK(ui_led_is_lit(led[0][4]) && ui_led_is_blink(led[0][4]) &&
          !ui_led_is_bright(led[0][4]),
          "a muted pin is dashed (blink)");
    CHECK(ui_led_is_bright(led[0][0]), "the focused pin moved to L1");

    ui_mod_pad(&c, 0, 4, 100, true);
    c.hl = 3;
    c.shift = 1;
    ui_mod_button(&c, UI_BTN_ENC, true);
    c.shift = 0;
    mod_view_read(2, &v);
    CHECK(!mod_pin_muted(pin_at(&v, 4, 0)),
          "Shift+push resets PIN STATE to ON");
}

static void test_footer_states(void)
{
    ui_dl_t dl;

    setup();
    draw(&dl);
    CHECK(!has_text(&dl, "TAP A PAD TO PATCH A PIN"),
          "the matrix has no empty-page footer prompt");
    CHECK(!has_text(&dl, "NEXT: KNOBS"),
          "the matrix has no page-level key hint");

    ui_mod_pad(&c, 0, 0, 100, true);
    draw(&dl);
    CHECK(!has_text_prefix(&dl, "L1 ->"),
          "a patch has no page-level footer status");
    CHECK(has_text(&dl, "SLOTS 1/16"), "the slot count is on MATRIX");
}

/* ---------------------------------------------------------- the board --- */

static void focus_column(int col)
{
    ui_mod_pad(&c, 0, col, 100, true);
}

static void test_row1_board(void)
{
    ui_knob_slot_t s15[15];
    modv_view_t v;

    setup();
    open_knobs();
    ui_mod_knob_map(&c, 0, s15);
    CHECK(!s15[0].mapped && !s15[1].mapped && !s15[2].mapped &&
          !s15[3].mapped, "an unpatched focus dims the PIN rows");
    CHECK(s15[5].mapped, "the source editor stays live when unpatched");
    CHECK(s15[4].mapped == 0 && strcmp(s15[4].value, "-") == 0,
          "column 5 of row 1 is a dimmed '-'");

    ui_mod_pad(&c, 0, 0, 100, true);
    ui_mod_knob_map(&c, 0, s15);
    CHECK(s15[0].mapped && strcmp(s15[0].label, "DEPTH") == 0 &&
          strcmp(s15[0].value, "+35%") == 0, "row 1 col 1 = DEPTH +35%");
    CHECK(s15[1].mapped && strcmp(s15[1].label, "CURVE") == 0 &&
          strcmp(s15[1].value, "LIN") == 0, "row 1 col 2 = CURVE LIN");
    CHECK(s15[2].mapped && strcmp(s15[2].label, "POLARITY") == 0 &&
          strcmp(s15[2].value, "BIP") == 0, "row 1 col 3 = POLARITY BIP");
    CHECK(s15[3].mapped && strcmp(s15[3].label, "PIN STATE") == 0 &&
          strcmp(s15[3].value, "ON") == 0, "row 1 col 4 = PIN STATE ON");

    CHECK(ui_mod_knob(&c, 0, 10, 0) == 1, "K0 edits DEPTH");
    mod_view_read(2, &v);
    CHECK(pin_at(&v, 0, 0)->depth == 45, "ten detents add 10%");
    CHECK(ui_mod_knob(&c, 0, 1, 1) == 1, "Shift+K0 steps coarse");
    mod_view_read(2, &v);
    CHECK(pin_at(&v, 0, 0)->depth == 65, "Shift adds 10% of the 200% range");
    CHECK(ui_mod_knob(&c, 1, 1, 0) == 1 && c.hl == 1, "K1 edits CURVE");
    mod_view_read(2, &v);
    CHECK(mod_pin_curve(pin_at(&v, 0, 0)) == MOD_CURVE_SQR, "LIN -> SQR");
    CHECK(ui_mod_knob(&c, 2, 1, 0) == 1, "K2 edits POLARITY");
    mod_view_read(2, &v);
    CHECK(mod_pin_polarity(pin_at(&v, 0, 0)) == MOD_POL_UNI, "BIP -> UNI");
    CHECK(ui_mod_knob(&c, 3, 1, 0) == 1, "K3 edits PIN STATE");
    mod_view_read(2, &v);
    CHECK(mod_pin_muted(pin_at(&v, 0, 0)), "ON -> MUTE");
    CHECK(ui_mod_knob(&c, 4, 1, 0) == 0, "the dimmed '-' slot ignores input");
}

/* A fine turn that crosses a field's default stops on it (fix 1 for the MOD
 * board).  ATTACK steps 16 ms per detent: after a trip to the 1 ms floor the
 * grid was 1, 17, 33 ... and 10 ms could never come back. */
static void test_default_stop(void)
{
    static const struct { int cell; float def; } f[] = {
        { 5, 10.0f }, { 6, 300.0f }, { 8, 400.0f }
    };
    modv_view_t v;
    size_t k;
    int i, tr;

    setup();
    open_knobs();
    focus_column(4);
    ui_mod_pad(&c, 0, 4, 100, true);
    tr = ui_mod_active_track();
    for (k = 0; k < sizeof f / sizeof f[0]; k++) {
        float cur, hit = -1.0f;

        for (i = 0; i < 40; i++) ui_mod_knob(&c, f[k].cell, -32, 0);
        for (i = 0; i < 400; i++) {
            ui_mod_knob(&c, f[k].cell, 1, 0);
            mod_view_read(tr, &v);
            cur = f[k].cell == 5 ? v.vm.env[tr][0].a_ms
                : f[k].cell == 6 ? v.vm.env[tr][0].d_ms
                                 : v.vm.env[tr][0].r_ms;
            if (cur >= f[k].def) { hit = cur; break; }
        }
        CHECK(hit == f[k].def,
              "E1 ATTACK/DECAY/RELEASE: a fine turn up from the floor "
              "stops on the default");
    }
}

/* RATE in Hz: the screen shows the rate the LFO runs (0.25 Hz, not 0.3),
 * reset returns to the boot rate (not 5.0 Hz), a detent leaves an off-grid
 * boot rate onto the 0.1 Hz grid, and a fine turn back stops on it
 * (BUG_HUNT 21, owner: reset = the boot speed). */
static float l1_rate(void)
{
    modv_view_t v;
    int t = ui_mod_active_track();

    mod_view_read(t, &v);
    return v.vm.lfo[t][0].rate_hz;
}

static void test_rate_boot_default(void)
{
    ui_knob_slot_t s15[15];
    float def = mod_lfo_boot_rate_hz(0);

    setup();
    open_knobs();
    focus_column(0);
    ui_mod_pad(&c, 0, 0, 100, true);
    ui_mod_knob_map(&c, 0, s15);
    CHECK(l1_rate() == def, "L1 boots at its boot rate");
    CHECK(strcmp(s15[6].value, "0.25 Hz") == 0, "0.25 Hz shows as 0.25 Hz");
    ui_mod_knob(&c, 6, 1, 0);
    CHECK(fabsf(l1_rate() - 0.3f) < 1e-6f, "one detent up: 0.3 Hz");
    ui_mod_knob(&c, 6, -1, 0);
    CHECK(l1_rate() == def, "one detent back stops on 0.25 Hz");
    ui_mod_knob(&c, 6, -1, 0);
    CHECK(fabsf(l1_rate() - 0.2f) < 1e-6f, "one detent down: 0.2 Hz");
    ui_mod_knob(&c, 6, 20, 0);
    c.hl = 6;
    c.shift = 1;
    ui_mod_button(&c, UI_BTN_ENC, true);
    c.shift = 0;
    CHECK(l1_rate() == def, "reset returns to the boot rate, not 5.0 Hz");
}

/* SHAPE reset returns each LFO to its own boot shape (L2 SAW), not TRI. */
static void test_shape_boot_default(void)
{
    ui_knob_slot_t s15[15];
    modv_view_t v;

    setup();
    open_knobs();
    focus_column(1);
    ui_mod_pad(&c, 0, 1, 100, true);
    ui_mod_knob_map(&c, 0, s15);
    mod_view_read(ui_mod_active_track(), &v);
    CHECK(v.vm.lfo[ui_mod_active_track()][1].shape == 1, "L2 boots SAW");
    ui_mod_knob(&c, 5, 1, 0);
    c.hl = 5;
    c.shift = 1;
    ui_mod_button(&c, UI_BTN_ENC, true);
    c.shift = 0;
    mod_view_read(ui_mod_active_track(), &v);
    CHECK(v.vm.lfo[ui_mod_active_track()][1].shape == 1, "SHAPE reset returns L2 to SAW");
}

static void test_lfo_board(void)
{
    ui_knob_slot_t s15[15];
    modv_view_t v;

    setup();
    open_knobs();
    focus_column(0);
    ui_mod_pad(&c, 0, 0, 100, true);
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[5].label, "SHAPE") == 0 &&
          strcmp(s15[5].value, "TRI") == 0, "L1 row 2 col 1 = SHAPE TRI");
    CHECK(strcmp(s15[6].label, "RATE") == 0 &&
          strstr(s15[6].value, "Hz") != NULL, "L1 rate is in Hz by default");
    CHECK(strcmp(s15[7].label, "RATE MODE") == 0 &&
          strcmp(s15[7].value, "HZ") == 0, "L1 rate mode HZ");
    CHECK(strcmp(s15[8].label, "PHASE") == 0 &&
          strcmp(s15[8].value, "0 DEG") == 0, "L1 phase 0 DEG");
    CHECK(strcmp(s15[9].label, "RETRIG") == 0 &&
          strcmp(s15[9].value, "FREE") == 0, "L1 retrig FREE");
    CHECK(strcmp(s15[10].label, "FADE-IN") == 0 &&
          strcmp(s15[10].value, "OFF") == 0, "L1 fade OFF");
    CHECK(strcmp(s15[11].label, "SCOPE") == 0 &&
          strcmp(s15[11].value, "TRACK") == 0, "L1 scope TRACK");
    CHECK(!s15[12].mapped, "row 3 cols 4-5 are dimmed");

    CHECK(ui_mod_knob(&c, 5, 1, 0) == 1, "K5 edits SHAPE");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[5].value, "SAW") == 0, "TRI -> SAW");
    CHECK(ui_mod_knob(&c, 5, 4, 0) == 1, "SHAPE turns on to the last shape");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[5].value, "SINE") == 0, "SAW -> ... -> SINE");
    CHECK(ui_mod_knob(&c, 5, -4, 0) == 1, "SHAPE turns back");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[5].value, "SAW") == 0, "SINE -> ... -> SAW");
    CHECK(ui_mod_knob(&c, 7, -1, 0) == 1, "K7 edits RATE MODE");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[7].value, "SYNC") == 0 &&
          (strstr(s15[6].value, "/") != NULL ||
           strstr(s15[6].value, "BAR") != NULL),
          "HZ -> SYNC with a division");
    CHECK(ui_mod_knob(&c, 6, 1, 0) == 1, "K6 edits SYNC rate");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strstr(s15[6].value, "/") != NULL ||
          strstr(s15[6].value, "BAR") != NULL, "SYNC rate names a division");
    CHECK(ui_mod_knob(&c, 8, 1, 0) == 1, "K8 edits PHASE");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strstr(s15[8].value, "DEG") != NULL, "phase carries degrees");
    CHECK(ui_mod_knob(&c, 9, 1, 0) == 1, "K9 edits RETRIG");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[9].value, "NOTE") == 0, "FREE -> NOTE");
    CHECK(ui_mod_knob(&c, 10, 1, 0) == 1, "K10 edits FADE-IN");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strstr(s15[10].value, "ms") != NULL, "fade shows milliseconds");
    CHECK(ui_mod_knob(&c, 11, 1, 0) == 1, "K11 edits SCOPE");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[11].value, "TRACK") == 0, "GLOBAL -> TRACK");
    CHECK(ui_mod_knob(&c, 12, 1, 0) == 0, "L1 row 3 col 4 is inert");

    focus_column(4);
    ui_mod_pad(&c, 0, 4, 100, true);
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[5].label, "ATTACK") == 0 &&
          strstr(s15[5].value, "ms") != NULL, "E1 row 2 col 1 = ATTACK ms");
    CHECK(strcmp(s15[6].label, "DECAY") == 0, "E1 row 2 col 2 = DECAY");
    CHECK(strcmp(s15[7].label, "SUSTAIN") == 0 &&
          strstr(s15[7].value, "%") != NULL, "E1 sustain shows %");
    CHECK(strcmp(s15[8].label, "RELEASE") == 0, "E1 row 2 col 4 = RELEASE");
    CHECK(strcmp(s15[9].label, "TRIG MODE") == 0 &&
          strcmp(s15[9].value, "RETRIG") == 0, "E1 trig RETRIG");
    CHECK(strcmp(s15[10].label, "ENV CURVE") == 0 &&
          strcmp(s15[10].value, "LIN") == 0, "E1 env curve LIN");
    CHECK(strcmp(s15[11].label, "ENV LOOP") == 0 &&
          strcmp(s15[11].value, "OFF") == 0, "E1 env loop OFF");
    CHECK(ui_mod_knob(&c, 9, 1, 0) == 1, "E1 K9 edits TRIG MODE");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[9].value, "LEGATO") == 0, "RETRIG -> LEGATO");
    CHECK(ui_mod_knob(&c, 10, 1, 0) == 1, "E1 K10 edits ENV CURVE");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[10].value, "LOG") == 0, "LIN -> LOG");
    CHECK(ui_mod_knob(&c, 11, 1, 0) == 1, "E1 K11 edits ENV LOOP");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[11].value, "AD LOOP") == 0, "OFF -> AD LOOP");
    mod_view_read(2, &v);
    CHECK(v.vm.env[2][0].loop == MOD_ENV_LOOP_AD,
          "the command reached the model");

    focus_column(6);
    ui_mod_pad(&c, 0, 6, 100, true);
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[5].label, "SMOOTH") == 0 &&
          strstr(s15[5].value, "ms") != NULL, "STEP row 2 col 1 = SMOOTH");
    CHECK(strcmp(s15[6].label, "DIRECTION") == 0 &&
          strcmp(s15[6].value, "FWD") == 0, "STEP direction FWD");
    CHECK(strcmp(s15[7].label, "DIVIDER") == 0 &&
          strcmp(s15[7].value, "x1") == 0, "STEP divider x1");
    CHECK(!s15[8].mapped, "STEP row 2 col 4 is dimmed");
    CHECK(ui_mod_knob(&c, 7, 1, 0) == 1, "STEP K7 edits DIVIDER");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[7].value, "x2") == 0, "divider x1 -> x2");

    focus_column(7);
    ui_mod_pad(&c, 0, 7, 100, true);
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[5].label, "SLEW") == 0 &&
          strstr(s15[5].value, "ms") != NULL, "RAND row 2 col 1 = SLEW");
    CHECK(strcmp(s15[6].label, "TRIG SRC") == 0 &&
          strcmp(s15[6].value, "STEP") == 0, "RAND trig source STEP");
    CHECK(strcmp(s15[7].label, "SEED MODE") == 0 &&
          strcmp(s15[7].value, "LOCKED") == 0, "RAND seed LOCKED by default");
    CHECK(ui_mod_knob(&c, 6, 1, 0) == 1, "RAND K6 edits TRIG SRC");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[6].value, "NOTE") == 0, "STEP -> NOTE");
    CHECK(ui_mod_knob(&c, 7, -1, 0) == 1, "RAND K7 edits SEED MODE");
    ui_mod_knob_map(&c, 0, s15);
    CHECK(strcmp(s15[7].value, "FREE") == 0, "LOCKED -> FREE");
}

static void test_mix_rows(void)
{
    ui_dl_t dl;
    char nm[32], left[64], right[24];
    int i, pan = dest_of(MOD_DEST_KIND_MIX, "PAN");
    modv_view_t v;

    setup();
    CHECK(pan >= 9, "MIX PAN follows the engine rows");
    while (ui_mod_scroll() + 7 < pan) ui_mod_button(&c, UI_BTN_B, true);
    for (i = 0; i < 8; i++) {
        if (ui_mod_row_name(&c, i, nm, sizeof nm) == 0 &&
            strcmp(nm, "MIX: PAN") == 0)
            break;
    }
    CHECK(i < 8, "PAN is in the visible window");

    ui_mod_pad(&c, i, 7, 100, true);      /* RAND -> PAN */
    header(left, sizeof left, right, sizeof right);
    CHECK(strcmp(right, "SLOTS 1/16") == 0, "the MIX pin is counted");
    draw(&dl);
    CHECK(has_text(&dl, "MIX: PAN"), "the row keeps its MIX prefix");
    mod_view_read(2, &v);
    CHECK(pin_at(&v, MOD_SRC_RAND, pan) != NULL, "RAND -> PAN is pinned");
}

static void test_legibility(void)
{
    ui_dl_t dl;
    const char *err = NULL;
    int i, rows = 0, labels = 0;

    setup();
    ui_mod_pad(&c, 0, 0, 100, true);
    ui_mod_pad(&c, 1, 4, 100, true);
    ui_mod_pad(&c, 0, 7, 100, true);
    draw(&dl);
    CHECK(ui_dl_eve_entries(&dl) <= 1900, "the patched MATRIX fits the budget");
    CHECK(ui_backend_soft_validate_text_fit(&dl, &err), err ? err : "text fit");
    for (i = 0; i < dl.count; i++) {
        const gfx_cmd_t *cmd = &dl.commands[i];

        if (cmd->type != GFX_CMD_TEXT) continue;
        if (cmd->data.text.y == 41) {
            CHECK(cmd->data.text.x >= 106 && cmd->data.text.x < 306,
                  "a column header sits over its grid column");
        }
        if (cmd->data.text.x == 6 && cmd->data.text.y >= 54 &&
            cmd->data.text.y < 211) {
            int w = gfx_text_w(cmd->data.text.font, cmd->data.text.text);

            rows++;
            CHECK(w <= 100, "a row label fits its 98 px column");
            labels += w > 0 ? 1 : 0;
        }
    }
    CHECK(rows == 8 && labels == 8, "all eight row labels are drawn");
    CHECK(ui_dl_validate_glyphs(&dl, &err), err ? err : "glyphs");

    ui_mod_button(&c, UI_BTN_PAGE_DOWN, true);
    draw(&dl);
    CHECK(ui_dl_eve_entries(&dl) <= 1900, "the KNOBS page fits the budget");
    CHECK(has_text_prefix(&dl, "T03 KNOBS // RAND -> "),
          "the KNOBS header is drawn");
}

/* --------------------------------------------------------------- shots --- */

static void write_ppm(const char *dir, const char *name,
                      const uint8_t fb[UI_FB_H][UI_FB_W][3])
{
    char path[512];
    FILE *f;

    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    f = fopen(path, "wb");
    if (!f) { fails++; return; }
    fprintf(f, "P6\n320 240\n255\n");
    (void)fwrite(fb[0], 1, (size_t)320 * 240 * 3, f);
    fclose(f);
    printf("  shot %s\n", path);
}

static void shot(const char *dir, const char *name)
{
    ui_dl_t dl;
    uint8_t fb[UI_FB_H][UI_FB_W][3];
    const char *err = NULL;

    draw(&dl);
    if (!ui_backend_soft_validate_guard(&dl, &err) ||
        !ui_dl_validate_roles(&dl, ui_theme_bigtype(), &err) ||
        !ui_dl_validate_glyphs(&dl, &err)) {
        fails++;
        printf("FAIL shot %s: %s\n", name, err ? err : "?");
        return;
    }
    ui_backend_soft_render(&dl, fb);
    if (dir) write_ppm(dir, name, fb);
}

static void test_shots(const char *dir)
{
    char nm[32];
    int i, pan = dest_of(MOD_DEST_KIND_MIX, "PAN");

    setup();
    shot(dir, "01_matrix_empty");

    ui_mod_pad(&c, 0, 0, 100, true);
    ui_mod_pad(&c, 1, 4, 100, true);
    ui_mod_pad(&c, 0, 7, 100, true);
    c.hl = 3;
    open_knobs();
    ui_mod_button(&c, UI_BTN_ENC, true);
    shot(dir, "02_knobs_pin_state");
    ui_mod_button(&c, UI_BTN_PAGE_UP, true);
    shot(dir, "03_matrix_pins");

    ui_mod_pad(&c, 0, 0, 100, true);
    open_knobs();
    c.hl = 0;
    shot(dir, "04_knobs_l1");

    ui_mod_pad(&c, 1, 4, 100, true);
    c.hl = 5;
    shot(dir, "05_knobs_e1");

    ui_mod_pad(&c, 0, 7, 100, true);
    c.hl = 5;
    shot(dir, "06_knobs_rand");

    ui_mod_button(&c, UI_BTN_PAGE_UP, true);
    while (ui_mod_scroll() + 7 < pan) ui_mod_button(&c, UI_BTN_B, true);
    for (int r = 0; r < 8; r++) {
        if (ui_mod_row_name(&c, r, nm, sizeof nm) == 0 &&
            strcmp(nm, "MIX: PAN") == 0) {
            ui_mod_pad(&c, r, 7, 100, true);
            break;
        }
    }
    shot(dir, "07_matrix_mix_rows");
    (void)i;
}

int main(int argc, char **argv)
{
    const char *shots = NULL;
    int i;

    for (i = 1; i < argc; i++)
        if (strcmp(argv[i], "--shots") == 0 && i + 1 < argc)
            shots = argv[++i];

    p = proj_get();
    setup();
    test_matrix_page();
    setup();
    test_enum_excluded();
    setup();
    test_row_labels();
    setup();
    test_patch_focus_remove();
    test_clear_pin();
    setup();
    test_scroll();
    setup();
    test_page_switch();
    setup();
    test_track_columns();
    setup();
    test_led_grammar();
    setup();
    test_footer_states();
    setup();
    test_row1_board();
    setup();
    test_lfo_board();
    test_default_stop();
    test_rate_boot_default();
    test_shape_boot_default();
    setup();
    test_mix_rows();
    setup();
    test_legibility();
    setup();
    test_shots(shots);

    printf("test_ui_mod: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
