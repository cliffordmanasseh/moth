/* Per-page host tests for the five settings pages that
 * replaced the old single SETTINGS screen.
 *
 *   R1 MIDI          per-track MIDI OUT/IN channels + the 16-column pad map
 *   R2 SYNC          clock source, clock out USB/DIN, start/stop, tempo
 *   R3 RECORD SETUP  metronome play/rec + level, count-in, input quantise
 *   R4 DISPLAY       screen/LED brightness
 *   R5 SYSTEM        defaults, information, push-confirmed factory reset
 *
 * Every control row maps to a dial with its real unit in the popup; every
 * edit goes through the same backend setter, project field or tempo command
 * sink the old screen used.  SYSTEM's read-only values are plain text below
 * the one-row control board.
 */

#include <stdio.h>
#include <string.h>

#include "ui_settings.h"
#include "mapping.h"
#include "midi_io.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"
#include "model/project.h"
#include "model/play.h"
#include "seq/harmony/scales.h"

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

typedef enum {
    PG_MIDI = 0,
    PG_SYNC,
    PG_REC,
    PG_DISPLAY,
    PG_SYSTEM,
    PG_COUNT
} pg_t;

static const char *const s_pg_name[PG_COUNT] = {
    "MIDI", "SYNC", "REC SET", "DISPLAY", "SYSTEM"
};

/* ------------------------------------------------------------- dispatch --- */

static void pg_enter(pg_t p, ui_ctx_t *c)
{
    switch (p) {
    case PG_MIDI: ui_midi_enter(c); break;
    case PG_SYNC: ui_sync_enter(c); break;
    case PG_REC: ui_recsetup_enter(c); break;
    case PG_DISPLAY: ui_display_enter(c); break;
    default: ui_system_enter(c); break;
    }
}

static void pg_pad(pg_t p, ui_ctx_t *c, int row, int col, int vel, bool down)
{
    switch (p) {
    case PG_MIDI: ui_midi_pad(c, row, col, vel, down); break;
    case PG_SYNC: ui_sync_pad(c, row, col, vel, down); break;
    case PG_REC: ui_recsetup_pad(c, row, col, vel, down); break;
    case PG_DISPLAY: ui_display_pad(c, row, col, vel, down); break;
    default: ui_system_pad(c, row, col, vel, down); break;
    }
}

static void pg_button(pg_t p, ui_ctx_t *c, int btn, bool down)
{
    switch (p) {
    case PG_MIDI: ui_midi_button(c, btn, down); break;
    case PG_SYNC: ui_sync_button(c, btn, down); break;
    case PG_REC: ui_recsetup_button(c, btn, down); break;
    case PG_DISPLAY: ui_display_button(c, btn, down); break;
    default: ui_system_button(c, btn, down); break;
    }
}

static void pg_encoder(pg_t p, ui_ctx_t *c, int delta)
{
    switch (p) {
    case PG_MIDI: ui_midi_encoder(c, delta); break;
    case PG_SYNC: ui_sync_encoder(c, delta); break;
    case PG_REC: ui_recsetup_encoder(c, delta); break;
    case PG_DISPLAY: ui_display_encoder(c, delta); break;
    default: ui_system_encoder(c, delta); break;
    }
}

static void pg_draw(pg_t p, ui_ctx_t *c)
{
    switch (p) {
    case PG_MIDI: ui_midi_draw(c); break;
    case PG_SYNC: ui_sync_draw(c); break;
    case PG_REC: ui_recsetup_draw(c); break;
    case PG_DISPLAY: ui_display_draw(c); break;
    default: ui_system_draw(c); break;
    }
}

static void pg_leds(pg_t p, ui_ctx_t *c, uint8_t led[8][16])
{
    switch (p) {
    case PG_MIDI: ui_midi_leds(c, led); break;
    case PG_SYNC: ui_sync_leds(c, led); break;
    case PG_REC: ui_recsetup_leds(c, led); break;
    case PG_DISPLAY: ui_display_leds(c, led); break;
    default: ui_system_leds(c, led); break;
    }
}

static int pg_map(pg_t p, ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    switch (p) {
    case PG_MIDI: return ui_midi_knob_map(c, shift, out);
    case PG_SYNC: return ui_sync_knob_map(c, shift, out);
    case PG_REC: return ui_recsetup_knob_map(c, shift, out);
    case PG_DISPLAY: return ui_display_knob_map(c, shift, out);
    default: return ui_system_knob_map(c, shift, out);
    }
}

static int pg_knob(pg_t p, ui_ctx_t *c, int knob, int delta, int shift)
{
    switch (p) {
    case PG_MIDI: return ui_midi_knob(c, knob, delta, shift);
    case PG_SYNC: return ui_sync_knob(c, knob, delta, shift);
    case PG_REC: return ui_recsetup_knob(c, knob, delta, shift);
    case PG_DISPLAY: return ui_display_knob(c, knob, delta, shift);
    default: return ui_system_knob(c, knob, delta, shift);
    }
}

/* -------------------------------------------------------------- harness --- */

static int s_tempo_calls;
static float s_tempo_value;

static void on_tempo(void *user, float bpm)
{
    (void)user;
    s_tempo_calls++;
    s_tempo_value = bpm;
}

static int s_prefs_calls, s_prefs_scr, s_prefs_led;
static int s_scale_calls, s_scale_root, s_scale_type;
static int s_reset_calls;
static int32_t s_fake_sd_kb = 420 * 1024;

static void on_prefs(void *u, int scr, int led)
{
    (void)u;
    s_prefs_calls++;
    s_prefs_scr = scr;
    s_prefs_led = led;
}

static void on_scale(void *u, int r, int st)
{
    (void)u;
    s_scale_calls++;
    s_scale_root = r;
    s_scale_type = st;
}

static int32_t on_sd_kb(void *u) { (void)u; return s_fake_sd_kb; }

static void on_sample_mem(void *u, uint32_t *uk, uint32_t *tk)
{
    (void)u;
    *uk = 512u;
    *tk = 2048u;
}

static uint32_t on_build_id(void *u) { (void)u; return 0xBEEFu; }
static void on_factory_reset(void *u) { (void)u; s_reset_calls++; }

static const ui_settings_sys_ops_t s_ops = {
    .apply_prefs = on_prefs,
    .set_scale = on_scale,
    .sd_free_kb = on_sd_kb,
    .sample_mem = on_sample_mem,
    .build_id = on_build_id,
    .factory_reset = on_factory_reset
};

static ui_ctx_t s_ctx;

static void fresh(proj_project_t *p, play_t *pl)
{
    proj_init(p);
    play_init(pl, p);
    p->tempo = 120.0f;
    midi_io_init(NULL);
    ui_settings_reset();
    ui_settings_set_sys_ops(&s_ops, NULL);
    ui_settings_set_sink(on_tempo, NULL);
    memset(&s_ctx, 0, sizeof s_ctx);
    s_ctx.p = p;
    s_ctx.play = pl;
    s_ctx.theme = ui_theme_bigtype();
    s_ctx.track = 0;
    s_tempo_calls = 0;
    s_tempo_value = 0.0f;
    s_prefs_calls = 0;
    s_scale_calls = 0;
    s_reset_calls = 0;
    s_fake_sd_kb = 420 * 1024;
}

static void press(ui_ctx_t *c, pg_t p, int btn)
{
    pg_button(p, c, btn, true);
    pg_button(p, c, btn, false);
}

static void value_of(pg_t p, ui_ctx_t *c, int row, char *out, size_t cap)
{
    ui_knob_slot_t slots[15];

    pg_map(p, c, 0, slots);
    ui_snprintf(out, cap, "%s", slots[row].value);
}

static int dl_has_text_below(const ui_dl_t *dl, const char *s, int y)
{
    int i;

    for (i = 0; i < dl->count; i++) {
        const gfx_cmd_t *cmd = &dl->commands[i];

        if (cmd->type == GFX_CMD_TEXT && cmd->data.text.y >= y &&
            strstr(cmd->data.text.text, s) != NULL)
            return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- tests --- */

/* Every page: one dial per row, a real unit in the value string, and the
 * board is only as long as the page's row table. */
static void test_rows_and_units(proj_project_t *p, play_t *pl)
{
    static const int rows[PG_COUNT] = { 2, 5, 5, 3, 5 };
    static const char *const must[PG_COUNT] = {
        "OFF", "120.0 bpm", "60%", "100%", "PUSH ENC"
    };

    for (int i = 0; i < (int)PG_COUNT; i++) {
        pg_t pg = (pg_t)i;
        ui_knob_slot_t slots[15];
        char msg[96];

        fresh(p, pl);
        pg_enter(pg, &s_ctx);
        CHECK(pg_map(pg, &s_ctx, 0, slots) == 1, "a page has a dial map");
        for (int k = 0; k < 15; k++) {
            if (k < rows[i]) {
                snprintf(msg, sizeof msg, "%s row %d maps to its dial",
                         s_pg_name[i], k);
                CHECK(slots[k].mapped && slots[k].field == k &&
                      slots[k].label[0] && strcmp(slots[k].label, "-") != 0,
                      msg);
            } else {
                snprintf(msg, sizeof msg, "%s: dial %d is spare",
                         s_pg_name[i], k);
                CHECK(!slots[k].mapped && slots[k].field == -1, msg);
            }
            if (slots[k].mapped)
                CHECK(slots[k].norm >= 0.0f && slots[k].norm <= 1.0f,
                      "the dial norm is 0..1");
        }
        {
            int found = 0;

            for (int k = 0; k < rows[i]; k++)
                if (strstr(slots[k].value, must[i]) != NULL) found = 1;
            snprintf(msg, sizeof msg, "%s values carry their real unit",
                     s_pg_name[i]);
            CHECK(found, msg);
        }
    }
}

/* R1 MIDI: the grid is the map; the two dials edit the selected track;
 * channels are OFF or 1..16 and clamp like the old rows. */
static void test_midi(proj_project_t *p, play_t *pl)
{
    midi_io_settings_t *s = midi_io_settings();
    ui_knob_slot_t slots[15];
    uint8_t led[8][16];
    char val[24];

    fresh(p, pl);
    pg_enter(PG_MIDI, &s_ctx);
    pg_map(PG_MIDI, &s_ctx, 0, slots);
    CHECK(strcmp(slots[0].label, "T01 OUT") == 0 &&
          strcmp(slots[1].label, "T01 IN") == 0,
          "the dials name the selected track's OUT and IN");
    CHECK(strcmp(slots[0].value, "OFF") == 0, "a channel starts OFF");

    CHECK(pg_knob(PG_MIDI, &s_ctx, 0, 1, 0) == 1 && s->out_ch[0] == 1,
          "MIDI K1 turns T01 OUT on");
    value_of(PG_MIDI, &s_ctx, 0, val, sizeof val);
    CHECK(strcmp(val, "CH 01") == 0, "the popup shows the channel number");
    for (int i = 0; i < 20; i++) pg_knob(PG_MIDI, &s_ctx, 0, 1, 0);
    CHECK(s->out_ch[0] == 16, "the OUT channel clamps at 16");
    for (int i = 0; i < 20; i++) pg_knob(PG_MIDI, &s_ctx, 0, -1, 0);
    CHECK(s->out_ch[0] == 0, "and at OFF");

    CHECK(pg_knob(PG_MIDI, &s_ctx, 1, 3, 0) == 1 && s->in_ch[0] == 3 &&
          s->out_ch[0] == 0, "IN is separate from OUT and per track");
    s_ctx.shift = 1;
    s_ctx.hl = 1;
    press(&s_ctx, PG_MIDI, UI_BTN_ENC);
    s_ctx.shift = 0;
    CHECK(s->in_ch[0] == 0, "Shift+push resets the channel to OFF");

    /* The pad grid is a read-only overview: tapping a pad does not change
     * the track or jump the dial highlight. */
    s_ctx.focus_track = -1;
    pg_pad(PG_MIDI, &s_ctx, 1, 7, 100, true);
    CHECK(s_ctx.focus_track == -1 && s_ctx.track == 0 && s_ctx.hl == 1,
          "a row-1 pad tap leaves track, focus_track and hl untouched");
    pg_pad(PG_MIDI, &s_ctx, 0, 2, 100, true);
    CHECK(s_ctx.focus_track == -1 && s_ctx.track == 0 && s_ctx.hl == 1,
          "a row-0 pad tap leaves track, focus_track and hl untouched");

    /* Pad colour is the channel; the selected column is bright. */
    s_ctx.track = 2;
    s->out_ch[2] = 5;
    s->in_ch[3] = 16;
    pg_leds(PG_MIDI, &s_ctx, led);
    CHECK(ui_led_is_lit(led[0][2]) && ui_led_colour(led[0][2]) == 4 &&
          ui_led_is_bright(led[0][2]),
          "OUT pad colour = channel - 1 and the focused track is bright");
    CHECK(ui_led_is_lit(led[1][3]) && ui_led_colour(led[1][3]) == 15 &&
          !ui_led_is_bright(led[1][3]),
          "IN pad colour = channel - 1, other tracks dim");
    CHECK(!ui_led_is_lit(led[0][3]), "an empty channel leaves a row dark");

    /* Other pages keep the grid dark. */
    pg_leds(PG_SYNC, &s_ctx, led);
    CHECK(!ui_led_is_lit(led[0][2]) && !ui_led_is_lit(led[1][3]),
          "the MIDI map belongs to the MIDI page only");
    CHECK(pg_knob(PG_MIDI, &s_ctx, 2, 1, 0) == 0,
          "a spare dial edits nothing");
}

/* R2 SYNC: the clock block, transport and the tempo command sink. */
static void test_sync(proj_project_t *p, play_t *pl)
{
    midi_io_settings_t *s = midi_io_settings();
    ui_knob_slot_t slots[15];
    char val[24];

    fresh(p, pl);
    pg_enter(PG_SYNC, &s_ctx);
    pg_map(PG_SYNC, &s_ctx, 0, slots);
    CHECK(strcmp(slots[0].value, "INT") == 0 &&
          strcmp(slots[1].value, "ON") == 0 &&
          strcmp(slots[2].value, "ON") == 0 &&
          strcmp(slots[3].value, "ON") == 0,
          "SYNC shows the live clock block");
    CHECK(strcmp(slots[4].value, "120.0 bpm") == 0,
          "the tempo popup carries bpm");

    CHECK(pg_knob(PG_SYNC, &s_ctx, 0, 1, 0) == 1 &&
          s->clock_src == MIDI_IO_SRC_DIN, "K1 steps INT -> DIN");
    pg_knob(PG_SYNC, &s_ctx, 0, 1, 0);
    CHECK(s->clock_src == MIDI_IO_SRC_USB, "DIN -> USB");
    pg_knob(PG_SYNC, &s_ctx, 0, 1, 0);
    CHECK(s->clock_src == MIDI_IO_SRC_INT, "USB wraps to INT");

    s->clock_out[MIDI_IO_PORT_USB] = 1;
    pg_knob(PG_SYNC, &s_ctx, 1, 1, 0);
    CHECK(s->clock_out[MIDI_IO_PORT_USB] == 0, "USB clock out turns off");
    s->clock_out[MIDI_IO_PORT_DIN] = 0;
    pg_knob(PG_SYNC, &s_ctx, 2, 1, 0);
    CHECK(s->clock_out[MIDI_IO_PORT_DIN] == 1, "DIN clock out turns on");
    s->send_transport = 1;
    pg_knob(PG_SYNC, &s_ctx, 3, 1, 0);
    CHECK(s->send_transport == 0, "START/STOP send turns off");

    /* Tempo: the real path is the sink the frame installs (CMD_SEQ_TEMPO). */
    s_tempo_calls = 0;
    pg_knob(PG_SYNC, &s_ctx, 4, 1, 0);
    CHECK(p->tempo == 121.0f && s_tempo_calls == 1 && s_tempo_value == 121.0f,
          "turn writes the project and pushes the tempo command");
    pg_knob(PG_SYNC, &s_ctx, 4, 1, 1);
    CHECK(p->tempo == 131.0f, "Shift is ten times coarser");
    for (int i = 0; i < 200; i++) pg_knob(PG_SYNC, &s_ctx, 4, 1, 0);
    CHECK(p->tempo == 300.0f, "tempo clamps at 300");
    s_ctx.hl = 4;
    s_ctx.shift = 1;
    press(&s_ctx, PG_SYNC, UI_BTN_ENC);
    s_ctx.shift = 0;
    CHECK(p->tempo == 120.0f && s_tempo_value == 120.0f,
          "Shift+push resets the tempo to 120");

    /* External clock: the tempo row is shown but the turn is locked. */
    s->clock_src = MIDI_IO_SRC_DIN;
    s_tempo_calls = 0;
    s_ctx.hl = 4;
    pg_encoder(PG_SYNC, &s_ctx, 1);
    CHECK(s_tempo_calls == 0 && p->tempo == 120.0f,
          "an external clock locks the tempo edit");
    pg_map(PG_SYNC, &s_ctx, 0, slots);
    CHECK(slots[4].mapped && strcmp(slots[4].label, "TEMPO") == 0,
          "the locked tempo still shows its value");
    value_of(PG_SYNC, &s_ctx, 4, val, sizeof val);
    CHECK(strstr(val, "bpm") != NULL, "with a real unit until it locks");

    s->clock_src = MIDI_IO_SRC_INT;
    s_ctx.hl = 0;
    pg_encoder(PG_SYNC, &s_ctx, 1);
    CHECK(s->clock_src == MIDI_IO_SRC_DIN,
          "the encoder edits the highlighted clock row");
}

/* R3 RECORD SETUP: the same project fields the record path reads. */
static void test_record_setup(proj_project_t *p, play_t *pl)
{
    ui_knob_slot_t slots[15];
    char val[24];

    fresh(p, pl);
    p->metronome_flags = 0u;
    p->metronome_level = 60u;
    p->count_in = 0u;
    p->rec_quantise = 0u;
    pg_enter(PG_REC, &s_ctx);

    pg_knob(PG_REC, &s_ctx, 0, 1, 0);
    CHECK((p->metronome_flags & 1u) != 0, "METRO PLAY sets bit 0");
    value_of(PG_REC, &s_ctx, 0, val, sizeof val);
    CHECK(strcmp(val, "ON") == 0, "and reads ON");
    pg_knob(PG_REC, &s_ctx, 1, 1, 0);
    CHECK((p->metronome_flags & 2u) != 0, "METRO REC sets bit 1");
    CHECK((p->metronome_flags & 1u) != 0, "without touching bit 0");
    pg_knob(PG_REC, &s_ctx, 0, -1, 0);
    CHECK((p->metronome_flags & 1u) == 0, "and turns the play click off");

    pg_knob(PG_REC, &s_ctx, 2, 2, 0);
    CHECK(p->metronome_level == 70u, "METRO LEVEL steps 5% a detent");
    for (int i = 0; i < 20; i++) pg_knob(PG_REC, &s_ctx, 2, -1, 0);
    CHECK(p->metronome_level == 0u, "the level floors at 0%");
    value_of(PG_REC, &s_ctx, 2, val, sizeof val);
    CHECK(strcmp(val, "0%") == 0, "the level popup carries percent");

    pg_knob(PG_REC, &s_ctx, 3, 1, 0);
    CHECK(p->count_in == 1u, "COUNT-IN 1 bar");
    value_of(PG_REC, &s_ctx, 3, val, sizeof val);
    CHECK(strcmp(val, "1 BAR") == 0, "with bars in the popup");
    pg_knob(PG_REC, &s_ctx, 3, 1, 0);
    CHECK(p->count_in == 2u, "COUNT-IN 2 bars");
    pg_knob(PG_REC, &s_ctx, 3, 1, 0);
    CHECK(p->count_in == 0u, "and wraps back to OFF");

    pg_knob(PG_REC, &s_ctx, 4, 1, 0);
    CHECK(p->rec_quantise == 1u, "input quantise 1/32");
    value_of(PG_REC, &s_ctx, 4, val, sizeof val);
    CHECK(strcmp(val, "1/32") == 0, "with the note division in the popup");
    for (int i = 0; i < 3; i++) pg_knob(PG_REC, &s_ctx, 4, 1, 0);
    CHECK(p->rec_quantise == 4u, "the last step is 1/8");
    s_ctx.hl = 4;
    s_ctx.shift = 1;
    press(&s_ctx, PG_REC, UI_BTN_ENC);
    s_ctx.shift = 0;
    CHECK(p->rec_quantise == 0u, "Shift+push resets the quantise");

    pg_map(PG_REC, &s_ctx, 0, slots);
    CHECK(strcmp(slots[4].label, "REC QUANT") == 0 &&
          slots[3].mapped && slots[4].mapped,
          "the five record rows are all on the board");
}

/* R4 DISPLAY: brightness clamps + apply_prefs. */
static void test_display(proj_project_t *p, play_t *pl)
{
    ui_knob_slot_t slots[15];
    char val[24];

    fresh(p, pl);
    pg_enter(PG_DISPLAY, &s_ctx);
    s_prefs_calls = 0;
    pg_knob(PG_DISPLAY, &s_ctx, 0, -3, 0);
    CHECK(ui_settings_screen_brt() == 70, "SCREEN BRT steps 10%");
    CHECK(s_prefs_calls > 0 && s_prefs_scr == 70 && s_prefs_led == 100,
          "apply_prefs is notified with the new brightness");
    for (int i = 0; i < 20; i++) pg_knob(PG_DISPLAY, &s_ctx, 0, -1, 0);
    CHECK(ui_settings_screen_brt() == 10, "screen brightness floors at 10%");
    value_of(PG_DISPLAY, &s_ctx, 0, val, sizeof val);
    CHECK(strcmp(val, "10%") == 0, "the brightness popup carries percent");

    pg_knob(PG_DISPLAY, &s_ctx, 1, -2, 0);
    CHECK(ui_settings_led_brt() == 80, "LED BRT steps 10%");
    s_ctx.hl = 1;
    s_ctx.shift = 1;
    press(&s_ctx, PG_DISPLAY, UI_BTN_ENC);
    s_ctx.shift = 0;
    CHECK(ui_settings_led_brt() == 100, "Shift+push resets LED BRT");

    /* The third dial (once the retired knob-touch row) is STEP VIEW: the
     * STEP page's default view, LANES or PIANO, saved with the prefs. */
    pg_map(PG_DISPLAY, &s_ctx, 0, slots);
    CHECK(slots[2].mapped && slots[2].field == 2 &&
          strcmp(slots[2].label, "STEP VIEW") == 0,
          "the third dial is STEP VIEW");
    ui_settings_set_step_view(0);
    CHECK(pg_knob(PG_DISPLAY, &s_ctx, 2, 1, 0) == 1 &&
          ui_settings_step_view() == 1, "STEP VIEW turns to PIANO");
    {
        uint8_t payload[6];
        const uint8_t old5[5] = { 0u, 100u, 100u, 0u, 1u };

        CHECK(ui_settings_pack(payload, sizeof payload) == 6u &&
              payload[5] == 1u, "STEP VIEW is saved in the sixth prefs byte");
        CHECK(ui_settings_unpack(old5, sizeof old5) == 0 &&
              ui_settings_step_view() == 0,
              "a 5-byte prefs payload loads as LANES");
        CHECK(ui_settings_unpack(payload, sizeof payload) == 0 &&
              ui_settings_step_view() == 1, "and the 6-byte one restores PIANO");
    }
    ui_settings_set_step_view(0);

    /* Choice list drawing (REC QUANT) stays inside the display-list budget. */
    {
        ui_dl_t dl;
        const char *err = NULL;

        pg_enter(PG_REC, &s_ctx);
        s_ctx.hl = 4;
        press(&s_ctx, PG_REC, UI_BTN_ENC);
        ui_dl_init(&dl);
        ui_frame_begin(&dl, ui_theme_bigtype());
        s_ctx.dl = &dl;
        s_ctx.theme = ui_theme_bigtype();
        pg_draw(PG_REC, &s_ctx);
        s_ctx.dl = NULL;
        CHECK(ui_backend_soft_validate_guard(&dl, &err), "choice guard");
        err = NULL;
        CHECK(ui_dl_validate_roles(&dl, ui_theme_bigtype(), &err), "choice roles");
        CHECK(ui_dl_eve_entries(&dl) <= 1900, "choice list fits EVE RAM_DL");
        press(&s_ctx, PG_REC, UI_BTN_FILL);
    }
}

/* R5 SYSTEM: defaults, information, and the destructive reset confirm. */
static void test_system(proj_project_t *p, play_t *pl)
{
    ui_knob_slot_t slots[15];
    char val[48];

    fresh(p, pl);
    pg_enter(PG_SYSTEM, &s_ctx);
    pg_map(PG_SYSTEM, &s_ctx, 0, slots);
    CHECK(strcmp(slots[0].value, "C") == 0, "DEF ROOT starts on C");
    CHECK(strcmp(slots[1].value, seq_scale_type_name(composer_scale_type_chromatic())) == 0,
          "DEF SCALE starts on chromatic");
    CHECK(strcmp(slots[2].value, "ON") == 0, "autosave starts ON");
    CHECK(strcmp(slots[3].value, "PUSH ENC") == 0,
          "FACTORY RESET follows autosave and starts unarmed");
    CHECK(strcmp(slots[4].value, "SD .PPF") == 0,
          "FW UPD sits on dial 4");
    CHECK(!slots[5].mapped && slots[5].field == -1,
          "the information rows are not dials");

    /* The information is drawn as text below the one-row control board. */
    {
        static ui_dl_t dl;
        const char *err = NULL;

        ui_dl_init(&dl);
        ui_frame_begin(&dl, ui_theme_bigtype());
        s_ctx.dl = &dl;
        s_ctx.theme = ui_theme_bigtype();
        pg_draw(PG_SYSTEM, &s_ctx);
        s_ctx.dl = NULL;
        CHECK(dl_has_text_below(&dl, "SD FREE", 110) &&
              dl_has_text_below(&dl, "420 MB", 110),
              "SD FREE is drawn as text below the board");
        CHECK(dl_has_text_below(&dl, "SAMPLE", 110) &&
              dl_has_text_below(&dl, "512/2048K", 110),
              "SAMPLE MEM is drawn as text below the board");
        CHECK(dl_has_text_below(&dl, "VERSION", 110) &&
              dl_has_text_below(&dl, "0.5.6 BBEEF", 110),
              "VERSION is drawn as text below the board");
        CHECK(dl_has_text_below(&dl, "LOOP MAX", 110) &&
              dl_has_text_below(&dl, "0 MS", 110),
              "LOOP MAX is drawn as text below the board");
        CHECK(ui_backend_soft_validate_guard(&dl, &err), "SYSTEM guard");
        err = NULL;
        CHECK(ui_dl_validate_roles(&dl, ui_theme_bigtype(), &err),
              "SYSTEM roles");
        CHECK(ui_dl_eve_entries(&dl) <= 1900, "SYSTEM fits EVE RAM_DL");
    }

    /* Read-only information never edits. */
    for (int k = 4; k < 7; k++) {
        CHECK(pg_knob(PG_SYSTEM, &s_ctx, k, 1, 0) == 0,
              "information rows are gone, the spare dials reject the turn");
    }

    /* DEF ROOT: choice list, commit, set_scale callback. */
    s_ctx.hl = 0;
    press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
    pg_encoder(PG_SYSTEM, &s_ctx, 1);
    press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
    CHECK(p->scale_root == 1 && s_scale_calls == 1 && s_scale_root == 1,
          "DEF ROOT commits through set_scale");
    value_of(PG_SYSTEM, &s_ctx, 0, val, sizeof val);
    CHECK(strcmp(val, "C#") == 0, "the root popup names the note");

    p->scale_type = 0;
    s_ctx.hl = 1;
    s_ctx.shift = 0;
    press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
    pg_encoder(PG_SYSTEM, &s_ctx, 1);
    press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
    CHECK(p->scale_type == 1 && s_scale_calls == 2,
          "DEF SCALE commits through set_scale");
    p->scale_type = 5;
    s_ctx.hl = 1;
    s_ctx.shift = 1;
    press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
    s_ctx.shift = 0;
    CHECK(p->scale_type == (uint8_t)composer_scale_type_chromatic(),
          "DEF SCALE reset is CHROMATIC");

    s_ctx.hl = 2;
    press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
    CHECK(ui_settings_autosave() == 0, "push toggles autosave OFF");

    /* Factory reset: two pushes, FILL cancels, and nothing happens before
     * the second push. */
    ui_settings_set_screen_brt(40);
    s_reset_calls = 0;
    s_ctx.hl = 3;
    s_ctx.shift = 0;
    press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
    CHECK(s_reset_calls == 0, "the first push arms but does not reset");
    value_of(PG_SYSTEM, &s_ctx, 3, val, sizeof val);
    CHECK(strcmp(val, "CONFIRM?") == 0, "and the row asks for confirmation");
    press(&s_ctx, PG_SYSTEM, UI_BTN_FILL);
    CHECK(s_reset_calls == 0, "FILL cancels");
    value_of(PG_SYSTEM, &s_ctx, 3, val, sizeof val);
    CHECK(strcmp(val, "PUSH ENC") == 0, "the row disarms");

    press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
    press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
    CHECK(s_reset_calls == 1, "the second push runs the factory reset");
    CHECK(ui_settings_screen_brt() == 100 &&
          p->tempo == 120.0f && p->scale_root == 0u,
          "the reset restores every default");
    value_of(PG_SYSTEM, &s_ctx, 3, val, sizeof val);
    CHECK(strcmp(val, "PUSH ENC") == 0, "and the confirm disarms");

    /* A plain FILL also closes a choice list. */
    s_ctx.hl = 0;
    press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
    press(&s_ctx, PG_SYSTEM, UI_BTN_FILL);
    CHECK(p->scale_root == 0, "FILL cancelled the DEF ROOT list");
    pg_encoder(PG_SYSTEM, &s_ctx, 1);
    CHECK(p->scale_root == 1, "and the row edits directly again");
}

/* P2UI persistence is the same store the old screen used. */
static size_t p2ui_get_cb(void *user, void *buf, size_t cap)
{
    (void)user;
    return ui_settings_pack(buf, cap);
}

static int p2ui_set_cb(void *user, const void *buf, size_t len)
{
    (void)user;
    return ui_settings_unpack(buf, len);
}

static void test_persistence(proj_project_t *p)
{
    static uint8_t buf[sizeof(proj_project_t) + 65536u];
    size_t n;

    proj_init(p);
    proj_set_ui_io(p2ui_get_cb, p2ui_set_cb, NULL);
    ui_settings_set_screen_brt(40);
    ui_settings_set_led_brt(60);
    ui_settings_set_autosave(0);
    n = proj_save(p, buf, sizeof buf);
    CHECK(n > 0, "proj_save writes the P2UI chunk");
    ui_settings_reset();
    CHECK(proj_load(p, buf, n) == 2, "proj_load restores the project");
    CHECK(ui_settings_screen_brt() == 40 &&
          ui_settings_led_brt() == 60 &&
          ui_settings_autosave() == 0,
          "the display prefs survive the P2UI chunk");

    /* The retired bytes stay zero in a new file, and older files still load:
     * a v1 file was one knob-touch byte, which is now ignored. */
    {
        uint8_t payload[5];
        const uint8_t legacy_v1[1] = { 1u };
        const uint8_t legacy_v5[5] = { 1u, 35u, 45u, 0u, 1u };

        CHECK(ui_settings_pack(payload, sizeof payload) == 5u &&
              payload[0] == 0u && payload[3] == 0u,
              "a new P2UI payload retires the knob-touch and pad-curve bytes");

        ui_settings_set_screen_brt(70);
        CHECK(ui_settings_unpack(legacy_v1, sizeof legacy_v1) == 0 &&
              ui_settings_screen_brt() == 70,
              "a 1-byte v1 P2UI payload loads and changes nothing");

        CHECK(ui_settings_unpack(legacy_v5, sizeof legacy_v5) == 0 &&
              ui_settings_screen_brt() == 35 &&
              ui_settings_led_brt() == 45 &&
              ui_settings_autosave() == 1,
              "an old 5-byte P2UI payload loads, ignoring its knob-touch byte");
    }
    proj_set_ui_io(NULL, NULL, NULL);
}

/* ---------------------------------------------------------- screenshots --- */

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

static void shot(ui_ctx_t *c, pg_t pg, const char *dir, const char *name)
{
    ui_dl_t dl;
    uint8_t fb[UI_FB_H][UI_FB_W][3];
    const ui_theme_t *t = ui_theme_bigtype();
    const char *err = NULL;

    ui_dl_init(&dl);
    ui_frame_begin(&dl, t);
    c->dl = &dl;
    c->theme = t;
    pg_draw(pg, c);
    c->dl = NULL;
    CHECK(ui_backend_soft_validate_guard(&dl, &err), err ? err : "guard");
    err = NULL;
    CHECK(ui_dl_validate_roles(&dl, t, &err), err ? err : "roles");
    err = NULL;
    CHECK(ui_dl_validate_glyphs(&dl, &err), err ? err : "glyphs");
    CHECK(ui_dl_eve_entries(&dl) <= 1900, "the display list fits EVE RAM_DL");
    if (fails) return;
    ui_backend_soft_render(&dl, fb);
    if (dir) write_ppm(dir, name, fb);
}

static void test_shots(proj_project_t *p, play_t *pl, const char *dir)
{
    ui_knob_slot_t slots[15];

    fresh(p, pl);
    ui_settings_set_screen_brt(100);
    pg_enter(PG_MIDI, &s_ctx);
    midi_io_settings()->out_ch[0] = 1;
    midi_io_settings()->in_ch[0] = 16;
    midi_io_settings()->out_ch[4] = 10;
    s_ctx.track = 4;
    s_ctx.hl = 0;
    shot(&s_ctx, PG_MIDI, dir, "01_midi");

    pg_enter(PG_SYNC, &s_ctx);
    s_ctx.hl = 4;
    shot(&s_ctx, PG_SYNC, dir, "02_sync");
    midi_io_settings()->clock_src = MIDI_IO_SRC_DIN;
    shot(&s_ctx, PG_SYNC, dir, "03_sync_ext");
    midi_io_settings()->clock_src = MIDI_IO_SRC_INT;

    pg_enter(PG_REC, &s_ctx);
    p->metronome_flags = 3u;
    p->metronome_level = 70u;
    p->count_in = 1u;
    p->rec_quantise = 2u;
    shot(&s_ctx, PG_REC, dir, "04_record_setup");

    pg_enter(PG_DISPLAY, &s_ctx);
    s_ctx.hl = 1;
    pg_map(PG_DISPLAY, &s_ctx, 0, slots);
    shot(&s_ctx, PG_DISPLAY, dir, "05_display");

    pg_enter(PG_SYSTEM, &s_ctx);
    shot(&s_ctx, PG_SYSTEM, dir, "07_system");
    s_ctx.hl = 3;
    press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
    shot(&s_ctx, PG_SYSTEM, dir, "08_system_reset_confirm");
}

int main(int argc, char **argv)
{
    proj_project_t *p = proj_get();
    play_t pl;
    const char *shots = NULL;

    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--shots") == 0 && i + 1 < argc)
            shots = argv[++i];

    test_rows_and_units(p, &pl);
    test_midi(p, &pl);
    test_sync(p, &pl);
    test_record_setup(p, &pl);
    test_display(p, &pl);
    test_system(p, &pl);
    test_persistence(p);
    test_shots(p, &pl, shots);

    /* pages-13: real min/max/step/kind on settings knobs + modal detection */
    {
        ui_knob_slot_t slots[15];

        fresh(p, &pl);
        pg_enter(PG_SYNC, &s_ctx);
        pg_map(PG_SYNC, &s_ctx, 0, slots);
        CHECK(slots[4].min == 20.0f && slots[4].max == 300.0f &&
              slots[4].kind == UI_CELL_CONTINUOUS,
              "pages-13: SYNC TEMPO reports real 20..300 continuous range");
        pg_enter(PG_DISPLAY, &s_ctx);
        pg_map(PG_DISPLAY, &s_ctx, 0, slots);
        CHECK(slots[0].min == 10.0f && slots[0].max == 100.0f &&
              slots[0].step == 10.0f && slots[0].kind == UI_CELL_CONTINUOUS,
              "pages-13: DISPLAY SCREEN BRT reports 10..100 step 10 continuous");
        pg_enter(PG_SYSTEM, &s_ctx);
        pg_map(PG_SYSTEM, &s_ctx, 0, slots);
        CHECK(slots[1].max >= 40.0f && slots[1].kind == UI_CELL_DISCRETE,
              "pages-13: SYSTEM SCALE reports full scale count discrete");
        CHECK(slots[3].kind == UI_CELL_ACTION && slots[4].kind == UI_CELL_ACTION,
              "pages-13: SYSTEM RESET and FW UPD report UI_CELL_ACTION");
        CHECK(!ui_settings_modal_open(), "settings modal closed initially");
        s_ctx.hl = 0;
        press(&s_ctx, PG_SYSTEM, UI_BTN_ENC);
        CHECK(ui_settings_modal_open(), "settings choice opens modal flag");
        press(&s_ctx, PG_SYSTEM, UI_BTN_FILL);
        CHECK(!ui_settings_modal_open(), "FILL clears settings modal flag");

        /* SYNC external-clock warning renders on 1-row board (no Row 1/2 tile
         * rects behind y=114 warning text). */
        {
            static ui_dl_t dl;
            int found_warn = 0, overlap_rect = 0;

            fresh(p, &pl);
            midi_io_settings()->clock_src = MIDI_IO_SRC_USB;
            pg_enter(PG_SYNC, &s_ctx);
            ui_dl_init(&dl);
            s_ctx.dl = &dl;
            ui_sync_draw(&s_ctx);
            s_ctx.dl = NULL;
            for (int j = 0; j < dl.count; j++) {
                const gfx_cmd_t *g = &dl.commands[j];
                if (g->type == GFX_CMD_TEXT &&
                    strstr(g->data.text.text, "EXTERNAL CLOCK") != NULL &&
                    g->data.text.y == 114)
                    found_warn = 1;
                if (g->type == GFX_CMD_RECT &&
                    g->data.rect.y0 <= 125 && g->data.rect.y1 >= 114 &&
                    g->data.rect.y0 >= 100)
                    overlap_rect = 1;
            }
            CHECK(found_warn && !overlap_rect,
                  "SYNC external-clock warning draws on clean 1-row board");
        }
    }

    printf("test_settings_pages: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
