/* End-to-end MOD test: patch through the real pad handler and command sink,
 * apply the block-rate layer to the engine/mixer, and prove the rendered
 * values move and return to the base when the pin is removed. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui_mod.h"
#include "mod_view.h"
#include "engine/engine.h"
#include "fx/fx.h"
#include "model/project.h"
#include "apps/composer/control/mod_audio.h"
#include "seq/mod/mod.h"

static int checks, failures;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

#define BLOCK ENGINE_BLOCK_FRAMES
#define SR    44100.0f

static engine_t e;
static fx_t fx;
static mod_audio_t ma;
static ui_ctx_t c;

static int sink(void *user, int track, int kind, int index, int a, int b,
                float value)
{
    (void)user;
    return mod_cmd_apply(track, kind, index, a, b, value) == MOD_OK ? 0 : -1;
}

static void render_blocks(int n)
{
    float l[BLOCK], r[BLOCK];
    int i;

    for (i = 0; i < n; i++) {
        mod_step(0, i & 15, 16);
        engine_render_raw(&e, l, r, BLOCK);
    }
}

static void setup(void)
{
    engine_config_t cfg;
    proj_project_t *p = proj_get();

    proj_init(p);
    p->track[0].type = ENGINE_ID_WAVETABLE;
    p->track[0].engine = ENGINE_ID_WAVETABLE;

    memset(&e, 0, sizeof e);
    engine_config_defaults(&cfg);
    cfg.sample_rate = SR;
    cfg.max_voices = 8;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.seed = 0x1234u;
    (void)engine_init(&e, &cfg);
    engine_set_type(&e, 0, ENGINE_ID_WAVETABLE);
    engine_set_volume(&e, 0, 0.8f);
    engine_set_pan(&e, 0, 0.0f);
    engine_flush_params(&e);

    fx_init(&fx);
    mod_init(SR, 2u);
    mod_audio_init(&ma, &e, &fx);
    mod_audio_set_eval(&ma, NULL, NULL);       /* default matrix_eval */
    engine_set_block_hook(&e, mod_audio_block, &ma);
    mod_view_set_sink(sink, NULL);

    memset(&c, 0, sizeof c);
    c.p = p;
    c.track = 0;
    c.theme = ui_theme_bigtype();
    ui_mod_enter(&c);
}

static int find_mix(const char *name)
{
    int i, n = mod_dest_count(ENGINE_ID_WAVETABLE);

    for (i = 0; i < n; i++)
        if (mod_dest_kind(ENGINE_ID_WAVETABLE, i) == MOD_DEST_KIND_MIX &&
            strcmp(mod_dest_name(ENGINE_ID_WAVETABLE, i), name) == 0)
            return i;
    return -1;
}

static int scroll_to(int dest)
{
    int guard = 0;

    while (ui_mod_scroll() + 7 < dest && guard++ < 64)
        ui_mod_button(&c, UI_BTN_B, true);
    return guard < 64;
}

static void test_engine_pin(void)
{
    modv_view_t v;
    int id = mod_dest_id(ENGINE_ID_WAVETABLE, 0);
    int slot;
    float base = e.tracks[0].params[id];
    float lo = 1e9f, hi = -1e9f;
    int i;

    setup();
    CHECK(id >= 0, "destination 0 is a real engine parameter");
    CHECK(base > 0.0f && base < 1.0f, "the base parameter is in range");

    /* Patch through the pad handler. */
    ui_mod_pad(&c, 0, 0, 100, true);
    mod_view_read(0, &v);
    slot = mod_view_pin_slot(&v, MOD_SRC_L1, 0);
    CHECK(slot >= 0, "L1 -> engine param pin exists after a pad tap");
    CHECK(v.vm.npins[0] == 1, "the model counts one pin");

    /* Full depth and a fast LFO through the same command sink. */
    CHECK(mod_view_send(MOD_CMD_PIN_DEPTH, 0, slot, 0, 0, 100.0f) == 1,
          "depth command accepted");
    CHECK(mod_view_send(MOD_CMD_LFO, 0, 0, MOD_LFO_P_RATE_HZ, 0, 2.0f) == 1,
          "LFO rate command accepted");
    CHECK(mod_view_send(MOD_CMD_LFO, 0, 0, MOD_LFO_P_SHAPE, MOD_LFO_TRI, 0.0f) == 1,
          "LFO shape command accepted");

    for (i = 0; i < 2200; i++) {
        float l[BLOCK], r[BLOCK];
        float mv;

        mod_step(0, i & 15, 16);
        engine_render_raw(&e, l, r, BLOCK);
        mv = engine_modulated_value(&e, 0, id);
        if (mv < lo) lo = mv;
        if (mv > hi) hi = mv;
    }
    CHECK(hi - lo > 0.1f,
          "the block-rate modulation moves the engine parameter");
    CHECK(fabsf(e.tracks[0].params[id] - base) < 1.0e-5f,
          "the base parameter is preserved");

    /* Shift+tap removes the pin, then the slew returns to base. */
    c.shift = 1;
    ui_mod_pad(&c, 0, 0, 100, true);
    c.shift = 0;
    mod_view_read(0, &v);
    CHECK(v.vm.npins[0] == 0, "Shift+tap removed the pin");
    render_blocks(80);
    CHECK(fabsf(engine_modulated_value(&e, 0, id) - base) < 1.0e-3f,
          "the parameter returns to its base after removal");
}

static void test_mixer_pan(void)
{
    modv_view_t v;
    int pan = find_mix("PAN");
    int slot;
    float lo = 1e9f, hi = -1e9f;
    int i;

    setup();
    CHECK(pan >= 8, "MIX PAN is a destination");
    CHECK(scroll_to(pan), "scrolled to PAN");

    /* The row of PAN inside the visible window. */
    {
        char nm[24];
        int row;

        for (row = 0; row < 8; row++) {
            if (ui_mod_row_name(&c, row, nm, sizeof nm) == 0 &&
                strcmp(nm, "MIX: PAN") == 0)
                break;
        }
        CHECK(row < 8, "PAN row is visible");
        ui_mod_pad(&c, row, MOD_SRC_RAND, 100, true);   /* RAND -> PAN */
    }
    mod_view_read(0, &v);
    slot = mod_view_pin_slot(&v, MOD_SRC_RAND, pan);
    CHECK(slot >= 0, "RAND -> PAN pin exists");
    CHECK(mod_view_send(MOD_CMD_PIN_DEPTH, 0, slot, 0, 0, 100.0f) == 1,
          "PAN depth command accepted");

    for (i = 0; i < 400; i++) {
        float l[BLOCK], r[BLOCK];
        float pv;

        mod_step(0, i & 15, 16);
        engine_render_raw(&e, l, r, BLOCK);
        pv = engine_modulated_pan(&e, 0);
        if (pv < lo) lo = pv;
        if (pv > hi) hi = pv;
    }
    CHECK(hi - lo > 0.02f, "RAND moves the mixer pan");
    CHECK(fabsf(e.tracks[0].pan) < 1.0e-6f, "the base pan is preserved");

    /* Remove via the pad: focus the same cell, then Shift+tap. */
    c.shift = 1;
    {
        char nm[24];
        int row;

        for (row = 0; row < 8; row++) {
            if (ui_mod_row_name(&c, row, nm, sizeof nm) == 0 &&
                strcmp(nm, "MIX: PAN") == 0)
                break;
        }
        ui_mod_pad(&c, row, MOD_SRC_RAND, 100, true);
    }
    c.shift = 0;
    render_blocks(80);
    CHECK(fabsf(engine_modulated_pan(&e, 0)) < 1.0e-3f,
          "pan returns to base after removal");
}

int main(void)
{
    setup();
    test_engine_pin();
    test_mixer_pan();
    printf("test_mod_e2e: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
