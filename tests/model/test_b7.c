#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "model/project.h"
#include "model/model.h"
#include "seq/mod/mod.h"
#include "model/autom.h"
#include "model/play.h"
#include "model/autom.h"
#include "engines/wavetable.h"

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

static void test_play_commands(void)
{
    proj_project_t *p = proj_get();
    play_t pl;

    proj_init(p);
    p->launch = PROJ_LAUNCH_BAR;
    p->track[0].active = 0;
    play_init(&pl, p);
    play_set_running(&pl, 1);

    CHECK(play_launch_now(&pl, 0, 2) == 0, "launch now accepted");
    CHECK(p->track[0].active == 2 && pl.track[0].active == 2,
          "launch now switches the track immediately");
    CHECK(pl.track[0].queued == 0xFF, "launch now leaves no queued switch");
    CHECK(play_launch_now(NULL, 0, 0) == -1, "launch now rejects null");
    CHECK(play_launch_now(&pl, PROJ_TRACKS, 0) == -1,
          "launch now rejects a bad track");

}

static void test_mod_v2(void)
{
    proj_project_t *p = proj_get();
    static uint8_t buf[256 * 1024];
    static mod_pin_t pins[MOD_PINS_PER_TRACK];
    size_t len;

    proj_init(p);
    mod_init(44100.0f, 0x5EED1234u);
    CHECK(mod_pin_set(0, 0, MOD_SRC_L1, (int)MOD_DEST_ENGINE(0), 35) == MOD_OK,
          "MOD pin set");
    CHECK(mod_pin_set(0, 1, MOD_SRC_E1, (int)MOD_DEST_VOLUME, -20) == MOD_OK,
          "MOD pin set 2");
    len = project_file_save(NULL, p, buf, sizeof buf);
    CHECK(len > 0, "project with MOD saves");
    mod_init(44100.0f, 0x11111111u);
    CHECK(project_file_load(NULL, p, buf, len) > 0, "project with MOD loads");
    CHECK(mod_pins_copy(0, pins) == MOD_OK, "MOD pins readable");
    CHECK(pins[0].src == MOD_SRC_L1 && pins[0].dest == MOD_DEST_ENGINE(0) &&
          pins[0].depth == 35,
          "MOD pin 1 restored");
    CHECK(pins[1].src == MOD_SRC_E1 && pins[1].dest == MOD_DEST_VOLUME &&
          pins[1].depth == -20,
          "MOD pin 2 restored");
    CHECK(mod_pin_set(1, 0xFF, MOD_SRC_RAND, (int)MOD_DEST_PAN, 10) == MOD_OK,
          "MOD first free slot");
}

/* ---------------------------------------------------------- automation --- */

typedef struct {
    engine_t *e;
    int emitted;
} autom_ctx_t;

static void autom_apply(void *user, int track, int kind, uint16_t addr,
                        float value)
{
    autom_ctx_t *c = user;
    (void)track;

    if (kind == PROJ_DEST_ENGINE && addr == WT_O1_POS) {
        const engine_param_info_t *pi =
            engine_param_info(engine_type_find("wavetable"), (int)addr);
        float v = pi->min + (pi->max - pi->min) * value;

        engine_param(c->e, 0, (int)addr, v);
        c->emitted++;
    }
}

static void test_automation_param(void)
{
    proj_project_t *p = proj_get();
    proj_pattern_t *pat;
    proj_lane_t *lane;
    engine_config_t ec;
    engine_t e;
    autom_win_t win;
    autom_ctx_t ctx;
    float mid, end;
    int li;

    proj_init(p);
    p->launch = PROJ_LAUNCH_BAR;
    p->track[0].active = 0;
    pat = &p->track[0].pattern[0];
    pat->length = PROJ_BAR_TICKS;
    li = proj_lane_add(pat, PROJ_DEST_ENGINE, WT_O1_POS);
    CHECK(li >= 0, "automation lane added");
    lane = proj_lane_get(pat, li);
    proj_lane_event_add(lane, 0, 0.1f);
    /* Lanes play in steps: the second value lands half way through. */
    proj_lane_event_add(lane, PROJ_BAR_TICKS / 2, 0.9f);

    engine_config_defaults(&ec);
    ec.max_voices = 4;
    ec.voice_budget = ENGINE_BUDGET_UNLIMITED;
    ec.track_type[0] = (uint8_t)engine_type_find("wavetable");
    CHECK(engine_init(&e, &ec) == 0, "automation engine init");
    engine_param(&e, 0, WT_O1_POS, 0.1f);
    engine_flush_params(&e);

    memset(&ctx, 0, sizeof ctx);
    ctx.e = &e;
    autom_win_reset(&win);

    CHECK(autom_win_eval(&win, p, 0, autom_apply, &ctx) == 1,
          "lane emits at the pattern start");
    CHECK(autom_win_eval(&win, p, 0, autom_apply, &ctx) == 0,
          "unchanged lane is not re-sent");
    autom_win_eval(&win, p, PROJ_BAR_TICKS / 2, autom_apply, &ctx);
    autom_win_eval(&win, p, PROJ_BAR_TICKS - 1, autom_apply, &ctx);

    {
        float l[32], r[32];

        for (int b = 0; b < 32; b++) engine_render(&e, l, r, 32);
    }
    mid = engine_param_value(&e, 0, WT_O1_POS);
    CHECK(mid > 0.8f && mid <= 1.0f,
          "automation moved the position on the host render");

    /* Loop wrap re-sends the start value. */
    ctx.emitted = 0;
    autom_win_eval(&win, p, 0, autom_apply, &ctx);
    CHECK(ctx.emitted == 1, "loop wrap re-emits the first value");

    /* An edit bumps proj_autom_rev and the window refills. */
    proj_lane_clear(lane);
    proj_lane_event_add(lane, 0, 0.5f);
    proj_lane_event_add(lane, PROJ_BAR_TICKS, 0.9f);
    autom_win_eval(&win, p, 0, autom_apply, &ctx);
    {
        float l[32], r[32];

        for (int b = 0; b < 32; b++) engine_render(&e, l, r, 32);
    }
    end = engine_param_value(&e, 0, WT_O1_POS);
    {
        const engine_param_info_t *pi =
            engine_param_info(engine_type_find("wavetable"), WT_O1_POS);

        CHECK(fabsf(end - (pi->min + (pi->max - pi->min) * 0.5f)) <
                  0.05f * (pi->max - pi->min),
              "edited lane reaches the engine after the refill");
    }

    /* A live bypass takes the destination out of the window; the same slot
     * in another pattern is a different destination and keeps playing even
     * when the bypass left this track with no window lane.  Re-engaging
     * refills and sends the current step at once. */
    {
        proj_pattern_t *pb = &p->track[0].pattern[1];
        play_t pl;
        int lb = proj_lane_add(pb, PROJ_DEST_PAN, 0);

        CHECK(lb >= 0, "second pattern lane added");
        pb->length = PROJ_BAR_TICKS;
        proj_lane_event_add(proj_lane_get(pb, lb), 0, 0.6f);

        autom_bypass_clear_all();
        CHECK(autom_bypass_set(0, lane->kind, lane->addr, 1) == 1,
              "window lane bypassed");
        CHECK(autom_win_eval(&win, p, PROJ_BAR_TICKS / 2, autom_apply,
                             &ctx) == 0,
              "a bypassed window lane is silent");

        /* Pattern 0 now has no window lane, so its active_mask bit is
         * clear.  A real launch must still be noticed. */
        play_init(&pl, p);
        CHECK(play_launch_now(&pl, 0, 1) == 0, "launch the second pattern");
        CHECK(autom_win_eval(&win, p, 0, autom_apply, &ctx) == 1,
              "a pattern switch still plays its automation");
        CHECK(play_launch_now(&pl, 0, 0) == 0, "launch the first pattern");
    }
    CHECK(autom_bypass_set(0, lane->kind, lane->addr, 0) == 1,
          "window lane re-engaged");
    CHECK(autom_win_eval(&win, p, PROJ_BAR_TICKS / 2, autom_apply, &ctx) == 1,
          "re-engaged window lane sends at once");
    autom_bypass_clear_all();

    /* More than the window's four lanes: the extras stay available to the
     * UI evaluator, the window handles the first four. */
    for (int i = 0; i < 5; i++) {
        int extra = proj_lane_add(pat, PROJ_DEST_PAN, (uint16_t)(i + 1));

        if (extra >= 0) proj_lane_event_add(proj_lane_get(pat, extra), 0,
                                            0.5f);
    }
    autom_win_reset(&win);
    CHECK(autom_win_eval(&win, p, 0, autom_apply, &ctx) <= AUTOM_WIN_LANES,
          "window is bounded to four lanes per track");
}

int main(void)
{
    test_play_commands();
    test_mod_v2();
    test_automation_param();

    printf("B7 transport: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
