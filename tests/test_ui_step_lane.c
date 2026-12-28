/* STEP page: lane model, pad gesture and the idle page render, headless.
 *
 * - tap places a lane step with the brush defaults; hold selects it
 *   (Step Lock); a knob edit changes only the selected step;
 * - the pattern mirror (the sequencer's CURRENT storage) gets the note,
 *   velocity, length, chance, ratchet and nudge, and the project keeps them;
 * - the idle page (3x5 board + 16-step mini-bar + lock dots) passes the
 *   panel/text-fit validators and every cell stays in its box.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apps/composer/control/mapping.h"
#include "apps/composer/pages/gen_board.h"
#include "apps/composer/control/step_lane.h"
#include "apps/composer/frame/ui_knobs.h"
#include "apps/composer/pages/step_lane_page.h"
#include "model/project.h"
#include "model/session.h"
#include "engine/engine.h"
#include "engine/engines/sample_names.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"
#include "ui/ui_fmt.h"
#include "seq/harmony/scales.h"

static int checks, fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

static proj_project_t s_proj;
static proj_pattern_t *s_pat;
static int s_undos;

/* Optional evidence: STEP_SHOTS_DIR=<dir> writes one PPM per picture. */
static void shot(const ui_dl_t *dl, const char *name)
{
    static uint8_t fb[UI_FB_H][UI_FB_W][3];
    const ui_theme_t *t = ui_theme_bigtype();
    const char *dir = getenv("STEP_SHOTS_DIR");
    const char *err = NULL;
    char path[256];

    if (!dir || !dir[0]) return;
    memset(fb, 0, sizeof fb);
    ui_backend_soft_render(dl, fb);
    if (!ui_backend_soft_validate_palette(fb, t, &err)) {
        printf("  palette: %s\n", err ? err : "?");
        fails++;
    }
    ui_snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    (void)ui_backend_soft_write_ppm(fb, path);
}

static void test_undo(void *user, const proj_pattern_t *pat)
{
    (void)user;
    (void)pat;
    s_undos++;
}

static void reset(void)
{
    proj_init(&s_proj);
    s_pat = proj_pattern(&s_proj, 0, s_proj.track[0].active);
    step_lane_init();
    step_lane_enter(0, s_pat);
    s_undos = 0;
}

static int lane_count(void)
{
    int lane, step, n = 0;

    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        for (step = 0; step < (int)s_pat->lanes.steps && step < STEP_MAX_STEPS;
             step++) {
            const seq_lane_step_t *lc =
                seq_lane_cell_const(&s_pat->lanes, lane, step);
            if (lc && (lc->flags & SEQ_LANE_FLAG_ON)) n++;
        }
    }
    return n;
}

static const seq_lane_step_t *lane_at(int lane, int step)
{
    const seq_lane_step_t *lc = seq_lane_cell_const(&s_pat->lanes, lane, step);
    return (lc && (lc->flags & SEQ_LANE_FLAG_ON)) ? lc : NULL;
}

static void test_model_and_pad(void)
{
    step_lane_gesture_t g;

    reset();
    memset(&g, 0, sizeof g);

    /* Brush: the defaults are the spec's, and a tap stamps them. */
    CHECK(step_lane_value(0, 0, 0, STEP_PARAM_NOTE) == 60, "brush note C4");
    CHECK(step_lane_value(0, 0, 0, STEP_PARAM_VEL) == 100, "brush velocity");
    CHECK(step_lane_value(0, 0, 0, STEP_PARAM_LEN) == SEQ_LANE_LEN32_DEF,
          "brush length");
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_NOTE, 67, 0) == 1,
          "brush note edit");
    CHECK(step_lane_value(0, 0, 0, STEP_PARAM_NOTE) == 67,
          "brush keeps the new default");

    /* Tap lane 2, step 0: places one cell in pat->lanes, nothing else. */
    CHECK(step_lane_pad(&g, 0, s_pat, 2, 0, 1, 1000, 0, 0, test_undo, NULL)
          == 0, "pad down only arms the tap");
    CHECK(step_lane_pad(&g, 0, s_pat, 2, 0, 0, 1100, 0, 0, test_undo, NULL)
          == 1, "tap places a step");
    CHECK(s_undos == 1, "the tap pushed one undo snapshot");
    CHECK(step_lane_on(0, 2, 0) == 1, "lane 2 step 0 is on");
    CHECK(lane_count() == 1, "one step in pat->lanes");
    CHECK(lane_at(2, 0) && lane_at(2, 0)->note == 67 &&
          lane_at(2, 0)->velocity == 100,
          "the lane step carries the brush defaults");
    CHECK(lane_at(2, 0) && lane_at(2, 0)->length == 75,
          "the length is the brush %");

    /* Tap again: erase. */
    CHECK(step_lane_pad(&g, 0, s_pat, 2, 0, 1, 2000, 0, 0, test_undo, NULL)
          == 0, "second press arms");
    CHECK(step_lane_pad(&g, 0, s_pat, 2, 0, 0, 2050, 0, 0, test_undo, NULL)
          == 2, "a second tap erases");
    CHECK(lane_count() == 0, "the lane step is gone");

    /* A hold selects for Step Lock and never places or erases. */
    CHECK(step_lane_pad(&g, 0, s_pat, 1, 4, 1, 3000, 0, 0, test_undo, NULL)
          == 0, "hold press");
    CHECK(step_lane_pad(&g, 0, s_pat, 1, 4, 0, 3400, 0, 0, test_undo, NULL)
          == 3, "a 400 ms hold selects the step");
    {
        int lane = -1, step = -1;

        CHECK(step_lane_selected(0, &lane, &step) == 1 && lane == 1 && step == 4,
              "Step Lock is on lane 2 step 5");
    }
    CHECK(lane_count() == 0, "the hold placed nothing");

    /* Shift+tap selects at once. */
    CHECK(step_lane_pad(&g, 0, s_pat, 0, 0, 1, 4000, 1, 0, test_undo, NULL)
          == 3, "Shift+tap selects");
    {
        int lane = -1, step = -1;

        CHECK(step_lane_selected(0, &lane, &step) == 1 && lane == 0 && step == 0,
              "Shift+tap moved the lock");
    }

    /* Drag paint: press lane 3 step 1, then step 2 and 3 place both. */
    step_lane_clear_selection(0);
    CHECK(step_lane_pad(&g, 0, s_pat, 3, 1, 1, 5000, 0, 0, test_undo, NULL)
          == 0, "drag start");
    CHECK(step_lane_pad(&g, 0, s_pat, 3, 2, 1, 5010, 0, 0, test_undo, NULL)
          == 1, "drag paints step 2");
    CHECK(step_lane_on(0, 3, 1) && step_lane_on(0, 3, 2),
          "both dragged steps are placed");
    CHECK(!step_lane_on(0, 3, 0), "the lane before the drag stays empty");
    CHECK(step_lane_pad(&g, 0, s_pat, 3, 2, 0, 5020, 0, 0, test_undo, NULL)
          == 0, "release after a drag does not toggle");
}

static void test_step_lock_knob(void)
{
    step_lane_gesture_t g;
    int before;

    reset();
    memset(&g, 0, sizeof g);
    /* Three steps with the brush defaults. */
    for (int c = 0; c < 3; c++) {
        (void)step_lane_pad(&g, 0, s_pat, 0, c, 1, 100u, 0, 0, test_undo, NULL);
        (void)step_lane_pad(&g, 0, s_pat, 0, c, 0, 150u, 0, 0, test_undo, NULL);
    }
    CHECK(lane_count() == 3, "three steps placed");
    /* Lock step 1 and raise its velocity. */
    CHECK(step_lane_pad(&g, 0, s_pat, 0, 1, 1, 1000, 0, 0, test_undo, NULL)
          == 0, "lock press");
    CHECK(step_lane_pad(&g, 0, s_pat, 0, 1, 0, 1400, 0, 0, test_undo, NULL)
          == 3, "lock step 1");

    before = step_lane_value(0, 0, 0, STEP_PARAM_VEL);
    CHECK(before == 100, "selected step starts at the brush velocity");
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_VEL, 40, 0) == 1,
          "the knob edits the locked step");
    CHECK(step_lane_value(0, 0, 0, STEP_PARAM_VEL) == 40,
          "only the selected step's velocity changed");
    {
        int off = 0;

        for (int i = 0; i < 3; i += 2)
            if (i != 1 && step_lane_at(0, 0, i, STEP_PARAM_VEL) != 100) off++;
        CHECK(off == 0, "the other steps are untouched");
        CHECK(step_lane_value(0, 0, 0, STEP_PARAM_VEL) == 40,
              "the locked step reads back");
    }
    CHECK(step_lane_locked(0, 0, 1) == 1, "the edited step carries a lock dot");
    CHECK(step_lane_locked(0, 0, 0) == 0, "a brush-placed step is unlocked");

    /* Hold, then turn a real knob: RATCHET (K5) edits only the held step. */
    {
        ui_ctx_t uc;

        memset(&uc, 0, sizeof uc);
        uc.p = &s_proj;
        uc.track = 0;
        CHECK(ui_step_knob(&uc, 5, 1, 0) == 1,
              "a knob turn after the hold edits the held step");
        CHECK(step_lane_at(0, 0, 1, STEP_PARAM_RATCH) == 2,
              "the held step's ratchet is 2");
        CHECK(step_lane_at(0, 0, 0, STEP_PARAM_RATCH) == 1 &&
              step_lane_at(0, 0, 2, STEP_PARAM_RATCH) == 1,
              "the other steps' ratchets are unchanged");
        CHECK(ui_step_knob(&uc, 1, 1, 0) == 1,
              "a second knob turn still edits the held step");
        CHECK(step_lane_at(0, 0, 1, STEP_PARAM_VEL) == 41,
              "the held step's velocity moved one point (40 -> 41)");
    }
    /* pat->lanes follows the locked edit, including GLIDE round-trip. */
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_GLIDE, 25, 0) == 1,
          "the knob edits the locked step glide");
    {
        const seq_lane_step_t *lc = lane_at(0, 1);

        CHECK(lc && lc->velocity == 41, "the lane velocity follows");
        CHECK(lc && lc->glide == 25 && !(lc->flags & SEQ_LANE_FLAG_SAMPLE),
              "synth glide writes directly into pat->lanes");
    }
    step_lane_invalidate();
    step_lane_enter(0, s_pat);
    CHECK(step_lane_at(0, 0, 1, STEP_PARAM_GLIDE) == 25,
          "re-entering the pattern preserves synth glide from pat->lanes");
    (void)step_lane_select(0, 0, 1);
    /* Track-global cells ignore the selection. */
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_STEPS, 32, 0) == 1,
          "STEPS is track-global");
    CHECK(step_lane_steps(0) == 32, "STEPS changed");
    CHECK(s_pat->length == 32u * (uint32_t)step_zoom_ticks(step_lane_zoom(0)),
          "the pattern length follows STEPS");
    CHECK(step_lane_selected(0, NULL, NULL) == 1,
          "a global knob keeps the step selection");
}

static void test_zoom_reflow(void)
{
    step_lane_gesture_t g;

    reset();
    memset(&g, 0, sizeof g);
    for (int c = 0; c < 4; c++) {
        (void)step_lane_pad(&g, 0, s_pat, 0, c, 1, 100u, 0, 0, test_undo, NULL);
        (void)step_lane_pad(&g, 0, s_pat, 0, c, 0, 150u, 0, 0, test_undo, NULL);
    }
    CHECK(lane_count() == 4, "four steps placed in pat->lanes");
    /* ZOOM is a view: zooming out blurs, it never re-times the pattern. */
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_ZOOM, 7, 0) == 1, "zoom to 1/8");
    CHECK(lane_count() == 4 && s_pat->lanes.zoom == SEQ_LANE_ZOOM_16,
          "a coarser ZOOM keeps every step and the 1/16 rate");
    CHECK(step_lane_view_k(0) == 2 && step_lane_col_on(0, 0, 0) &&
          step_lane_col_on(0, 0, 1) && !step_lane_col_on(0, 0, 2),
          "1/8 shows two sixteenths per column");
    /* Finer than the rate: the storage refines, the notes keep their time. */
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_ZOOM, 11, 0) == 1, "zoom to 1/32");
    CHECK(lane_count() == 4 && s_pat->lanes.zoom == SEQ_LANE_ZOOM_32,
          "a finer ZOOM refines the rate and keeps every step");
    for (int c = 0; c < 4; c++) {
        CHECK(step_lane_on(0, 0, c * 2) && lane_at(0, c * 2) != NULL &&
              !step_lane_on(0, 0, c * 2 + 1),
              "each sixteenth is now every other thirty-second");
    }
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_ZOOM, 13, 0) == 0 &&
          s_pat->lanes.zoom == SEQ_LANE_ZOOM_32,
          "1/64 is finer than any step rate: the turn is refused");
}

static void test_sample_track(void)
{
    ui_ctx_t uc;
    ui_knob_slot_t slots[15];
    step_lane_gesture_t g;

    reset();
    memset(&g, 0, sizeof g);
    memset(&uc, 0, sizeof uc);
    uc.p = &s_proj;
    uc.track = 0;
    /* GLIDE becomes SAMPLE (#01..#64) on a sample-engine track. */
    s_proj.track[0].engine = (uint8_t)ENGINE_ID_SAMPLE;
    ui_step_knob_map(&uc, 0, slots);
    CHECK(strcmp(slots[3].label, "SAMPLE") == 0,
          "a sample track labels K3 SAMPLE");
    CHECK(slots[3].value[0] == '#', "the SAMPLE value is #nn");
    CHECK(ui_step_knob(&uc, 3, 1, 0) == 1, "SAMPLE turns");
    ui_step_knob_map(&uc, 0, slots);
    CHECK(strcmp(slots[3].value, "#02") == 0, "SAMPLE #02 is the default");
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 1, 100u, 0, 1, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 0, 150u, 0, 1, test_undo, NULL);
    {
        const seq_lane_step_t *lc = lane_at(0, 0);

        CHECK(lc && (lc->flags & SEQ_LANE_FLAG_SAMPLE) && lc->glide == 1u,
              "the placed step carries the native rack-slot flag (slot 2)");
    }
    step_lane_invalidate();
    step_lane_enter(0, s_pat);
    CHECK(step_lane_at(0, 0, 0, STEP_PARAM_GLIDE) == 2,
          "re-entering the sample pattern restores 1-based slot #02");

    /* Switching the sample brush updates new steps without altering existing ones,
     * and different sample slots render in distinct pad LED colours. */
    step_lane_set_sample_brush(0, 3);
    (void)step_lane_pad(&g, 0, s_pat, 1, 0, 1, 200u, 0, 1, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 1, 0, 0, 250u, 0, 1, test_undo, NULL);
    CHECK(step_lane_at(0, 0, 0, STEP_PARAM_GLIDE) == 2,
          "brush change preserves existing step's sample slot #02");
    CHECK(step_lane_at(0, 1, 0, STEP_PARAM_GLIDE) == 3,
          "new step stamps the updated sample brush #03");
    {
        composer_ui_state_t st;
        uint8_t rgb[8][20][3];

        memset(&st, 0, sizeof st);
        st.mode = UI_MODE_STEP;
        st.track = 0;
        st.track_type = (uint8_t)ENGINE_ID_SAMPLE;
        step_lane_publish(&st, 0, -1);
        CHECK(st.step_sample_slot[0][0] == 2u && st.step_sample_slot[1][0] == 3u,
              "publish exposes per-step sample slots for LED colouring");
        composer_render_leds(&st, rgb);
        CHECK(rgb[0][0][0] != rgb[1][0][0] ||
              rgb[0][0][1] != rgb[1][0][1] ||
              rgb[0][0][2] != rgb[1][0][2],
              "steps with different samples render in different pad colours");
    }
}

static void test_pages(void)
{
    step_lane_gesture_t g;
    step_page_view_t v;
    composer_ui_state_t st;
    int ticks;

    reset();
    memset(&g, 0, sizeof g);
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_STEPS, 32, 0) == 1,
          "STEPS 32 makes two pages");
    CHECK(step_lane_page_count(0) == 2, "two pages");
    ticks = step_zoom_ticks(step_lane_zoom(0));
    /* Place on step 20 (page 2, column 4). */
    (void)step_lane_pad(&g, 0, s_pat, 3, 20, 1, 100u, 0, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 3, 20, 0, 150u, 0, 0, test_undo, NULL);
    CHECK(step_lane_on(0, 3, 20), "the step on page 2 is placed");
    step_lane_page_view(&v, 0, 16, 0u, 0, -1);
    CHECK(v.lane_count[4] == 1 && v.lane_count[0] == 0,
          "page 2's mini-bar shows only page 2");
    {
        uint32_t tick = (uint32_t)20 * (uint32_t)ticks;

        step_lane_page_view(&v, 0, 0, tick, 1, -1);
        CHECK(v.play_col == -1, "a playhead on page 2 does not draw on page 1");
        step_lane_page_view(&v, 0, 16, tick, 1, -1);
        CHECK(v.play_col == 4, "the playhead lands on page 2 column 5");
    }
    /* A selection on page 2 must not light a pad on page 1. */
    (void)step_lane_select(0, 3, 20);
    memset(&st, 0, sizeof st);
    st.mode = UI_MODE_STEP;
    st.step_first = 0;
    step_lane_publish(&st, 0, -1);
    CHECK(st.step_held_row == -1 && st.step_held_col == -1,
          "an off-page lock draws no pad");
    CHECK(st.step_grid_mask[3] == 0, "page 1 shows no page-2 note");
    st.step_first = 16;
    step_lane_publish(&st, 0, -1);
    CHECK(st.step_held_row == 3 && st.step_held_col == 4,
          "page 2 lights the locked pad at column 5");
    CHECK((st.step_grid_mask[3] & (1u << 4)) != 0,
          "page 2 shows the note at column 5");
}

static void test_view_and_draw(void)
{
    step_lane_gesture_t g;
    step_page_view_t v;
    ui_dl_t dl;
    const ui_theme_t *t = ui_theme_bigtype();
    const char *err = NULL;

    reset();
    memset(&g, 0, sizeof g);
    for (int c = 0; c < 4; c++) {
        (void)step_lane_pad(&g, 0, s_pat, 0, c, 1, 100u, 0, 0, test_undo, NULL);
        (void)step_lane_pad(&g, 0, s_pat, 0, c, 0, 150u, 0, 0, test_undo, NULL);
    }
    (void)step_lane_pad(&g, 0, s_pat, 2, 2, 1, 200u, 0, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 2, 2, 0, 220u, 0, 0, test_undo, NULL);
    CHECK(step_lane_pad(&g, 0, s_pat, 1, 6, 1, 300u, 0, 0, test_undo, NULL) == 0,
          "select for the lock marker");
    (void)step_lane_pad(&g, 0, s_pat, 1, 6, 0, 700u, 0, 0, test_undo, NULL);

    step_lane_page_view(&v, 0, 0, 0u, 0, 1);
    CHECK(v.page == 0 && v.pages == 1, "one page at 16 steps");
    CHECK(v.cell[0].abbr && strcmp(v.cell[0].abbr, "NOTE") == 0,
          "cell 0 is NOTE");
    CHECK(v.cell[4].global && v.cell[9].global && v.cell[14].global,
          "column 5 is track-global");
    CHECK(strcmp(v.cell[13].value, "PLAY") == 0,
          "ACTION defaults to PLAY");
    CHECK(v.cell[0].value[0] == 'C', "NOTE formats as a note name");
    CHECK(v.cell[4].value[0] != '\0' && v.cell[9].value[0] != '\0',
          "ZOOM and STEPS have values");
    CHECK(v.lane_count[2] == 2, "the mini-bar counts lane hits");
    CHECK(v.sel_lane == 1 && v.sel_col == 6, "the selection reaches the view");

    memset(&dl, 0, sizeof dl);
    ui_dl_init(&dl);
    step_lane_page_draw(&dl, t, &v);
    shot(&dl, "step_idle");
    {
        size_t words = ui_dl_eve_entries(&dl);

        printf("  EVE: idle STEP page %u words, %d commands\n",
               (unsigned)words, dl.count);
        CHECK(words < 1900, "the idle page stays inside the 1,900-word EVE budget");
    }
    CHECK(ui_backend_soft_validate_widget_rects(&dl, &err),
          "the idle page has no overlapping widgets");
    if (err) printf("  rect: %s\n", err);
    err = NULL;
    CHECK(ui_backend_soft_validate_bt_gaps(&dl, &err),
          "the idle page has no text collisions");
    if (err) printf("  gaps: %s\n", err);
    err = NULL;
    CHECK(ui_backend_soft_validate_text_fit(&dl, &err),
          "the idle page passes the text-fit gate");
    if (err) printf("  fit: %s\n", err);

    /* Audit the picture itself: every cell's label and value is drawn,
     * the 16 mini-bar columns sit on the bar row, and no ink is outside the
     * panel (the text-fit validator above checked the last part). */
    {
        int bars = 0, labels = 0, values = 0;

        for (int i = 0; i < dl.count; i++) {
            const gfx_cmd_t *c = &dl.commands[i];

            if (c->type == GFX_CMD_RECT) {
                int x0 = c->data.rect.x0 < c->data.rect.x1
                             ? c->data.rect.x0 : c->data.rect.x1;
                int x1 = c->data.rect.x0 < c->data.rect.x1
                             ? c->data.rect.x1 : c->data.rect.x0;

                if (x1 - x0 == 12 && c->data.rect.y0 == 213 &&
                    c->data.rect.y1 == 217)
                    bars++;
            } else if (c->type == GFX_CMD_TEXT) {
                for (int k = 0; k < STEP_PARAM_COUNT; k++) {
                    if (v.cell[k].label &&
                        strncmp(c->data.text.text, v.cell[k].label,
                                strlen(c->data.text.text)) == 0)
                        labels++;
                    if (v.cell[k].value[0] &&
                        strcmp(c->data.text.text, v.cell[k].value) == 0)
                        values++;
                }
            }
        }
        CHECK(bars == 16, "all 16 mini-bar columns draw on the bar row");
        CHECK(labels >= 15, "every one of the 15 cell labels draws");
        CHECK(values >= 15, "every one of the 15 cell values draws");
    }

    /* Step Lock: an edited step carries a lock dot in its value cell and on
     * the mini-bar. */
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_VEL, 40, 0) == 1,
          "lock-note velocity edit for the shot");
    step_lane_page_view(&v, 0, 0, 0u, 0, 5);
    CHECK(v.cell[1].locked == 1, "the edited cell shows its lock dot");
    CHECK(v.lock_col[6] == 1, "the mini-bar shows the column's lock dot");
    CHECK(strcmp(v.bot_l, "LOCK V2 S07") == 0, "the footer names the lock");
    memset(&dl, 0, sizeof dl);
    ui_dl_init(&dl);
    step_lane_page_draw(&dl, t, &v);
    shot(&dl, "step_lock");
    err = NULL;
    CHECK(ui_backend_soft_validate_text_fit(&dl, &err),
          "the locked page also passes text-fit");

    /* Playing: the playhead column is red and lands on page 0 col 5. */
    {
        uint32_t tick = 5u * (uint32_t)step_zoom_ticks(step_lane_zoom(0));

        step_lane_page_view(&v, 0, 0, tick, 1, -1);
        CHECK(v.play_col == 5, "the playhead follows the sequencer tick");
        memset(&dl, 0, sizeof dl);
        ui_dl_init(&dl);
        step_lane_page_draw(&dl, t, &v);
        shot(&dl, "step_playhead");
        err = NULL;
        CHECK(ui_backend_soft_validate_text_fit(&dl, &err),
              "the playing page also passes text-fit");
    }
}

/* BUG_HUNT 29: a pattern with no lane data takes its step count from its
 * length, not from a stale lanes.steps (the demo had 1 for a 16-step bar,
 * so only the first STEP pad worked). */
static void test_steps_from_length(void)
{
    reset();
    if (proj_pattern_has_lanes(s_pat)) {
        CHECK(0, "fresh pattern has no lane data");
        return;
    }
    s_pat->lanes.steps = 1;
    s_pat->length = 16u * PROJ_STEP_TICKS;
    step_lane_init();
    step_lane_enter(0, s_pat);
    CHECK(step_lane_steps(0) == 16, "a 16-step pattern shows 16 steps");
}

/* BUG_HUNT 44: a pattern WITH lane data but a stale lanes.steps of 1 (the
 * demo's even tracks) must also show its real 16 steps. */
static void test_steps_from_length_with_lanes(void)
{
    reset();
    step_lane_init();
    step_lane_enter(0, s_pat);
    step_lane_tap(0, s_pat, 0, 0, 0);
    CHECK(proj_pattern_has_lanes(s_pat), "pattern has lane data");
    s_pat->lanes.steps = 1;
    s_pat->length = 16u * PROJ_STEP_TICKS;
    step_lane_init();
    step_lane_enter(0, s_pat);
    CHECK(step_lane_steps(0) == 16, "lane data + stale steps=1 shows 16");
}

static void test_note_scale_quantize(void)
{
    proj_project_t *gp = proj_get();
    uint8_t saved_root = gp->scale_root;
    uint8_t saved_type = gp->scale_type;
    int chrom = composer_scale_type_chromatic();

    /* Scale index 0 is major (not chromatic): C major skips C#4 (61) -> D4 (62)
     * and steps down from C4 (60) -> B3 (59) -> A3 (57). */
    gp->scale_root = 0;
    gp->scale_type = 0;
    CHECK(step_lane_step_value(STEP_PARAM_NOTE, 60, 1, 0, 0) == 62,
          "C major NOTE +1 goes C4 -> D4");
    CHECK(step_lane_step_value(STEP_PARAM_NOTE, 60, -1, 0, 0) == 59,
          "C major NOTE -1 goes C4 -> B3");
    CHECK(step_lane_step_value(STEP_PARAM_NOTE, 59, -1, 0, 0) == 57,
          "C major NOTE -1 goes B3 -> A3");

    /* Chromatic steps semitone by semitone. */
    gp->scale_root = 0;
    gp->scale_type = (uint8_t)chrom;
    CHECK(step_lane_step_value(STEP_PARAM_NOTE, 60, 1, 0, 0) == 61,
          "chromatic NOTE +1 goes C4 -> C#4");
    CHECK(step_lane_step_value(STEP_PARAM_NOTE, 60, -1, 0, 0) == 59,
          "chromatic NOTE -1 goes C4 -> B3");

    /* A natural minor (root 9, type 1): A4 (69) -> B4 (71) -> C5 (72). */
    gp->scale_root = 9;
    gp->scale_type = 1;
    CHECK(step_lane_step_value(STEP_PARAM_NOTE, 69, 1, 0, 0) == 71,
          "A minor NOTE +1 goes A4 -> B4");
    CHECK(step_lane_step_value(STEP_PARAM_NOTE, 71, 1, 0, 0) == 72,
          "A minor NOTE +1 goes B4 -> C5");

    /* Shift bypasses scale quantization (uses shift_step). */
    CHECK(step_lane_step_value(STEP_PARAM_NOTE, 60, 1, 1, 0) == 72,
          "SHIFT NOTE +1 jumps an octave regardless of scale");

    gp->scale_root = saved_root;
    gp->scale_type = saved_type;
}

static void test_step_copy_paste(void)
{
    step_lane_cell_t *c0, *c1;
    const seq_lane_step_t *lc;

    reset();
    step_lane_set_steps(0, s_pat, 32);

    /* 1) Single-step copy/paste when a step is selected. */
    c0 = step_lane_cell(0, 0, 2);
    c0->on = 1;
    c0->v[STEP_PARAM_NOTE] = 67;
    c0->v[STEP_PARAM_VEL] = 112;
    c0->v[STEP_PARAM_LEN] = 120;
    c0->v[STEP_PARAM_RATCH] = 3;
    step_lane_commit_cell(0, s_pat, 0, 2, 0);

    (void)step_lane_select(0, 0, 2);
    CHECK(step_lane_copy(0, 0) == 1, "selected step copies as single cell");
    (void)step_lane_select(0, 1, 5);
    CHECK(step_lane_paste(0, s_pat, 0, 0, test_undo, NULL) == 1,
          "single cell pastes onto selected step");
    c1 = step_lane_cell(0, 1, 5);
    CHECK(c1 && c1->on && c1->v[STEP_PARAM_NOTE] == 67 &&
              c1->v[STEP_PARAM_VEL] == 112 && c1->v[STEP_PARAM_RATCH] == 3,
          "pasted step preserves note, velocity, and ratchet");
    lc = seq_lane_cell_const(&s_pat->lanes, 1, 5);
    CHECK(lc && (lc->flags & SEQ_LANE_FLAG_ON) && lc->note == 67 &&
              lc->ratchet == 3,
          "pasted step commits to pattern lanes");

    /* 2) Full 16-step page copy/paste when no step is selected. */
    step_lane_clear_selection(0);
    CHECK(step_lane_copy(0, 0) == 2, "unselected copy copies full 16-step page");
    CHECK(step_lane_paste(0, s_pat, 16, 0, test_undo, NULL) == 2,
          "page paste copies page 0 onto page 1");
    lc = seq_lane_cell_const(&s_pat->lanes, 0, 16 + 2);
    CHECK(lc && (lc->flags & SEQ_LANE_FLAG_ON) && lc->note == 67,
          "page 1 step 18 matches page 0 step 2");
    lc = seq_lane_cell_const(&s_pat->lanes, 1, 16 + 5);
    CHECK(lc && (lc->flags & SEQ_LANE_FLAG_ON) && lc->note == 67 &&
              lc->ratchet == 3,
          "page 1 step 21 matches page 0 step 5");
}

/* ---- glide links and the PIANO view (2026-12-03) ------------------------ */

static void place(int lane, int step, int note)
{
    step_lane_cell_t *c;

    (void)step_lane_tap(0, s_pat, lane, step, 0);
    c = step_lane_cell(0, lane, step);
    c->v[STEP_PARAM_NOTE] = (int16_t)note;
    step_lane_commit_cell(0, s_pat, lane, step, 0);
}

/* Hold two pads together for `ms`, then let go. */
static int hold_pair(step_lane_gesture_t *g, int piano, int r1, int s1,
                     int r2, int s2, uint32_t ms)
{
    int rc;

    if (piano) {
        (void)step_roll_pad(g, 0, s_pat, r1, s1, 1, 1000u, 0, 0, test_undo, NULL);
        (void)step_roll_pad(g, 0, s_pat, r2, s2, 1, 1010u, 0, 0, test_undo, NULL);
        rc = step_roll_pad(g, 0, s_pat, r2, s2, 0, 1010u + ms, 0, 0, test_undo, NULL);
        (void)step_roll_pad(g, 0, s_pat, r1, s1, 0, 1020u + ms, 0, 0, test_undo, NULL);
    } else {
        (void)step_lane_pad(g, 0, s_pat, r1, s1, 1, 1000u, 0, 0, test_undo, NULL);
        (void)step_lane_pad(g, 0, s_pat, r2, s2, 1, 1010u, 0, 0, test_undo, NULL);
        rc = step_lane_pad(g, 0, s_pat, r2, s2, 0, 1010u + ms, 0, 0, test_undo, NULL);
        (void)step_lane_pad(g, 0, s_pat, r1, s1, 0, 1020u + ms, 0, 0, test_undo, NULL);
    }
    return rc;
}

static void test_links(void)
{
    step_lane_gesture_t g;
    const seq_lane_step_t *lc;

    reset();
    memset(&g, 0, sizeof g);
    /* Chord 1 on step 0 (lanes 0, 1), chord 2 on step 4 (lanes 2, 3). */
    place(0, 0, 60);
    place(1, 0, 64);
    place(2, 4, 62);
    place(3, 4, 67);

    /* A short two-pad press on different lanes does nothing. */
    CHECK(hold_pair(&g, 0, 0, 0, 2, 4, 100u) == 0 &&
          step_lane_on(0, 2, 4) && step_lane_glide_src(0, 2, 4) < 0,
          "a quick two-pad press does not link");

    /* Held: the later note moves into the earlier note's lane and glides. */
    CHECK(hold_pair(&g, 0, 0, 0, 2, 4, 600u) == STEP_PAD_LINKED,
          "holding two notes links them");
    CHECK(step_lane_on(0, 0, 4) && !step_lane_on(0, 2, 4),
          "the first link moves the later note into the earlier lane");
    lc = lane_at(0, 4);
    CHECK(lc && lc->note == 62 && lc->glide == 10 &&
          seq_lane_link_src(lc) < 0,
          "same-lane link is plain glide (100 ms default)");
    CHECK(step_lane_glide_src(0, 0, 4) == 0, "it glides from lane 1");

    /* Fan-out: the same source to the other chord note, which stays put. */
    CHECK(hold_pair(&g, 0, 0, 0, 3, 4, 600u) == STEP_PAD_LINKED,
          "a second note links to the same source");
    lc = lane_at(3, 4);
    CHECK(lc && lc->glide == 10 && seq_lane_link_src(lc) == 0,
          "fan-out: lane 4 glides from lane 1 through a link");

    /* Relink lane 4 to lane 2's note (pad order does not matter).  Lane 2
     * is free on step 4, so the note moves there, like a first link. */
    CHECK(hold_pair(&g, 0, 3, 4, 1, 0, 600u) == STEP_PAD_RELINKED,
          "linking a linked note to another source relinks it");
    CHECK(step_lane_on(0, 1, 4) && !step_lane_on(0, 3, 4) &&
          step_lane_glide_src(0, 1, 4) == 1,
          "the relinked note moved into lane 2 and glides from it");

    /* The same gesture again unlinks. */
    CHECK(hold_pair(&g, 0, 1, 0, 1, 4, 600u) == STEP_PAD_UNLINKED,
          "the gesture on a linked pair unlinks");
    lc = lane_at(1, 4);
    CHECK(lc && lc->glide == 0 && seq_lane_link_src(lc) < 0,
          "unlink clears the glide and the link");

    /* Not consecutive: a note sits between them in the source lane. */
    place(0, 2, 65);
    {
        int u = s_undos;

        CHECK(hold_pair(&g, 0, 0, 0, 1, 4, 600u) == STEP_PAD_NOT_NEXT,
              "only consecutive notes link");
        CHECK(s_undos == u, "a refused link pushes no undo step");
    }
    CHECK(hold_pair(&g, 0, 0, 0, 1, 0, 600u) == 0,
          "holding two notes of one chord does nothing");
    CHECK(step_lane_link(0, s_pat, 0, 0, 1, 0, 0) == STEP_PAD_SAME_STEP,
          "two notes on one step do not link");

    /* Lane 1 is taken on step 4, so this link stays cross-lane, and it
     * survives a reload of the lane view from the pattern. */
    CHECK(hold_pair(&g, 0, 0, 2, 1, 4, 600u) == STEP_PAD_LINKED &&
          seq_lane_link_src(lane_at(1, 4)) == 0, "a cross-lane link is stored");
    step_lane_invalidate();
    step_lane_enter(0, NULL);
    step_lane_invalidate();
    step_lane_enter(0, s_pat);
    CHECK(step_lane_glide_src(0, 1, 4) == 0, "a link reloads from the pattern");

    /* A quick two-pad press on one lane is still a two-step erase drag. */
    reset();
    memset(&g, 0, sizeof g);
    place(5, 1, 60);
    place(5, 3, 62);
    CHECK(hold_pair(&g, 0, 5, 1, 5, 3, 50u) == 2 &&
          !step_lane_on(0, 5, 1) && !step_lane_on(0, 5, 3),
          "a quick press of two notes in a lane erases both, as before");

    /* Sample tracks have no glide. */
    reset();
    (void)step_lane_tap(0, s_pat, 0, 0, 1);
    (void)step_lane_tap(0, s_pat, 1, 2, 1);
    CHECK(step_lane_link(0, s_pat, 0, 0, 1, 2, 1) == STEP_PAD_NO_GLIDE,
          "sample tracks refuse a link");
}

static void test_piano(void)
{
    proj_project_t *gp = proj_get();
    step_lane_gesture_t g;
    char range[12];
    int r, top, row60 = -1;

    reset();
    memset(&g, 0, sizeof g);
    gp->scale_root = 0;
    gp->scale_type = (uint8_t)seq_scale_type_find("major");

    /* Default view, toggle, drums. */
    step_lane_set_view_default(STEP_VIEW_LANES);
    CHECK(step_lane_view(0, 0) == STEP_VIEW_LANES, "default view LANES");
    step_lane_set_view_default(STEP_VIEW_PIANO);
    CHECK(step_lane_view(1, 0) == STEP_VIEW_PIANO, "the DISPLAY default applies");
    CHECK(step_lane_view(1, 1) == STEP_VIEW_LANES, "drum tracks open in LANES");
    CHECK(step_lane_toggle_view(1, 1) == STEP_VIEW_PIANO &&
          step_lane_view(1, 1) == STEP_VIEW_PIANO, "a drum track can toggle");
    CHECK(step_lane_toggle_view(0, 0) == STEP_VIEW_LANES &&
          step_lane_toggle_view(0, 0) == STEP_VIEW_PIANO, "Shift+VIEW flips");

    /* Rows follow C major, top = highest; the brush C4 sits on row 4. */
    for (r = 0; r < 8; r++)
        if (step_roll_row_note(0, r) == 60) row60 = r;
    CHECK(row60 == 4, "the brush note C4 is on the fifth row");
    for (r = 0; r < 8; r++) {
        int n = step_roll_row_note(0, r);
        int pc = n % 12;

        CHECK(n >= 0 && (pc == 0 || pc == 2 || pc == 4 || pc == 5 ||
                         pc == 7 || pc == 9 || pc == 11),
              "every PIANO row is a C major note");
        if (r > 0) CHECK(n < step_roll_row_note(0, r - 1), "rows rise upward");
    }
    CHECK(step_roll_row_is_root(0, row60), "C is lit as the root row");
    step_roll_range(0, range, sizeof range);
    CHECK(strcmp(range, "G3-G4") == 0, "the roll opens on G3-G4 (brush C4 on row 4)");

    /* Tap places in lane 1, the next note follows it into lane 1. */
    CHECK(step_roll_pad(&g, 0, s_pat, row60, 0, 1, 100u, 0, 0, test_undo, NULL) == 0 &&
          step_roll_pad(&g, 0, s_pat, row60, 0, 0, 150u, 0, 0, test_undo, NULL) == 1,
          "a PIANO tap places a note");
    CHECK(step_roll_lane_of(0, 0, 60) == 0, "C4 went into lane 1");
    (void)step_roll_pad(&g, 0, s_pat, row60 - 1, 1, 1, 200u, 0, 0, test_undo, NULL);
    (void)step_roll_pad(&g, 0, s_pat, row60 - 1, 1, 0, 250u, 0, 0, test_undo, NULL);
    CHECK(step_roll_lane_of(0, 1, step_roll_row_note(0, row60 - 1)) == 0,
          "a melody stays in one lane");
    /* A chord on step 0 takes the next free lanes. */
    (void)step_roll_pad(&g, 0, s_pat, row60 - 2, 0, 1, 300u, 0, 0, test_undo, NULL);
    (void)step_roll_pad(&g, 0, s_pat, row60 - 2, 0, 0, 350u, 0, 0, test_undo, NULL);
    CHECK(step_roll_lane_of(0, 0, step_roll_row_note(0, row60 - 2)) == 1,
          "a chord note takes another lane");
    /* Tap on a note erases it. */
    (void)step_roll_pad(&g, 0, s_pat, row60 - 2, 0, 1, 400u, 0, 0, test_undo, NULL);
    CHECK(step_roll_pad(&g, 0, s_pat, row60 - 2, 0, 0, 450u, 0, 0, test_undo, NULL) == 2 &&
          !step_lane_on(0, 1, 0), "a PIANO tap on a note erases it");

    /* Hold selects the note's lane for Step Lock. */
    {
        int lane = -1, step = -1;

        (void)step_roll_pad(&g, 0, s_pat, row60, 0, 1, 500u, 0, 0, test_undo, NULL);
        CHECK(step_roll_pad(&g, 0, s_pat, row60, 0, 0, 900u, 0, 0, test_undo, NULL) == 3 &&
              step_lane_selected(0, &lane, &step) && lane == 0 && step == 0,
              "a PIANO hold selects the note");
        step_lane_clear_selection(0);
    }

    /* Link in PIANO: C4 (step 0, lane 1) and E4 on step 2 in another lane. */
    {
        int row64 = -1;

        for (r = 0; r < 8; r++)
            if (step_roll_row_note(0, r) == 64) row64 = r;
        place(4, 2, 64);
        CHECK(row64 >= 0 && hold_pair(&g, 1, row60, 0, row64, 2, 600u)
              == STEP_PAD_NOT_NEXT, "PIANO link checks consecutive notes");
        place(4, 0, 62);
        CHECK(hold_pair(&g, 1, row60 - 1, 0, row64, 2, 600u) == STEP_PAD_LINKED &&
              step_roll_lane_of(0, 2, 64) == 4 && step_lane_glide_src(0, 4, 2) == 4,
              "a PIANO link works on the notes under the pads");
    }

    /* Full step: eight notes on one step, a ninth is refused. */
    reset();
    memset(&g, 0, sizeof g);
    for (r = 0; r < 8; r++) {
        (void)step_roll_pad(&g, 0, s_pat, r, 5, 1, 100u, 0, 0, test_undo, NULL);
        (void)step_roll_pad(&g, 0, s_pat, r, 5, 0, 150u, 0, 0, test_undo, NULL);
    }
    step_roll_scroll(0, 6);
    for (r = 0; r < 8; r++)
        if (step_roll_lane_of(0, 5, step_roll_row_note(0, r)) < 0) break;
    (void)step_roll_pad(&g, 0, s_pat, r, 5, 1, 200u, 0, 0, test_undo, NULL);
    CHECK(step_roll_pad(&g, 0, s_pat, r, 5, 0, 250u, 0, 0, test_undo, NULL)
          == STEP_PAD_FULL, "a ninth note on a step is refused");

    /* Scrolling moves the window and stops at C1..C6. */
    top = step_roll_row_note(0, 0);
    step_roll_scroll(0, 6);
    CHECK(step_roll_row_note(0, 0) > top, "scroll up raises the rows");
    for (r = 0; r < 40; r++) step_roll_scroll(0, 6);
    CHECK(step_roll_row_note(0, 0) == 84, "the top row stops at C6");
    for (r = 0; r < 40; r++) step_roll_scroll(0, -6);
    CHECK(step_roll_row_note(0, 7) == 24, "the bottom row stops at C1");

    /* LEDs: lane colour per note, piano rows published. */
    {
        composer_ui_state_t st;
        uint8_t led[8][20][3], lc[3];

        reset();
        step_roll_scroll(0, -100);
        step_roll_scroll(0, 0);
        memset(&st, 0, sizeof st);
        st.track_type = 0;
        place(2, 0, step_roll_row_note(0, 7));
        step_lane_publish(&st, 0, -1);
        CHECK(st.step_view == STEP_VIEW_PIANO && st.step_pad[7][0] == 3,
              "PIANO publishes the note on its pitch row with its lane");
        composer_render_leds(&st, led);
        composer_lane_colour(2, lc);
        CHECK(led[7][0][0] == (uint8_t)((lc[0] * 3 + 2) / 4) &&
              led[7][0][1] == (uint8_t)((lc[1] * 3 + 2) / 4),
              "the pad shows lane 3's colour");
        /* A menu change drops the Shift+VIEW choice: every track follows. */
        step_lane_set_view_default(STEP_VIEW_LANES);
        CHECK(step_lane_view(0, 0) == STEP_VIEW_LANES &&
              step_lane_view(1, 1) == STEP_VIEW_LANES,
              "SETTINGS STEP VIEW resets every track's view");
        step_lane_publish(&st, 0, -1);
        CHECK(st.step_view == STEP_VIEW_LANES && st.step_pad[2][0] == 3,
              "LANES publishes the same note on its lane row");
        CHECK(step_lane_toggle_view(0, 0) == STEP_VIEW_PIANO &&
              step_lane_view(2, 0) == STEP_VIEW_LANES,
              "after a reset Shift+VIEW still switches one track");
        (void)step_lane_toggle_view(0, 0);

        /* Opening PIANO brings the page's notes onto the rows: a generator
         * writes around its ROOT, far from where the roll was left. */
        reset();
        place(1, 0, 36);
        place(2, 3, 40);
        step_roll_scroll(0, 100);
        step_lane_set_view_default(STEP_VIEW_LANES);
        step_lane_publish(&st, 0, -1);
        step_lane_set_view_default(STEP_VIEW_PIANO);
        step_lane_publish(&st, 0, -1);
        CHECK(st.step_view == STEP_VIEW_PIANO &&
              step_roll_row_note(0, 7) == 36 && st.step_pad[7][0] == 2,
              "opening PIANO puts the page's lowest note on the bottom row");
        step_roll_scroll(0, 1);
        step_lane_publish(&st, 0, -1);
        CHECK(step_roll_row_note(0, 7) == 38,
              "once open the roll stays where it is scrolled");
    }
    gp->scale_type = (uint8_t)seq_scale_type_find("chromatic");
}

/* NEXT/PREV scroll the pads one step (2026-12-03). */
static void test_step_window(void)
{
    step_lane_gesture_t g;
    step_page_view_t v;
    composer_ui_state_t st;
    int rc;

    reset();
    memset(&g, 0, sizeof g);
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_STEPS, 160, 0) == 1,
          "STEPS 160");
    CHECK(step_lane_clamp_first(0, -3) == 0 &&
          step_lane_clamp_first(0, 5) == 5 &&
          step_lane_clamp_first(0, 400) == 144,
          "the window clamps to 0..steps-16");

    /* A window from step 5: pad column 3 is step 8. */
    place(2, 8, 60);
    memset(&st, 0, sizeof st);
    st.mode = UI_MODE_STEP;
    st.step_first = 5;
    step_lane_publish(&st, 0, -1);
    CHECK((st.step_grid_mask[2] & (1u << 3)) != 0 &&
          (st.step_grid_mask[2] & ~(1u << 3)) == 0,
          "step 9 lights pad column 4 when the pads start at step 6");
    step_lane_page_view(&v, 0, 5, 0u, 0, -1);
    CHECK(v.first == 5 && v.lane_count[3] == 1 && v.lane_count[0] == 0,
          "the mini-bar follows the window");
    {
        uint32_t tick = (uint32_t)9 * (uint32_t)step_zoom_ticks(step_lane_zoom(0));

        step_lane_page_view(&v, 0, 5, tick, 1, -1);
        CHECK(v.play_col == 4, "the playhead column is step - first");
        CHECK(step_lane_play_step(0, tick) == 9, "play step");
    }
    st.step_first = 400;
    step_lane_publish(&st, 0, -1);
    CHECK(st.step_first == 144, "publish clamps the window");
    /* A generator pages in 16s: page 10 of 160 steps stays at step 145+,
     * and a 20-step pattern's page 2 stays at steps 17..32. */
    st.step_paged = 1;
    st.step_first = 150;
    step_lane_publish(&st, 0, -1);
    CHECK(st.step_first == 144, "a paged window snaps to its page");
    st.step_paged = 0;

    /* RANDOMIZE / MUTATE act on the 16 steps on the pads. */
    {
        CHECK(gen_board_step_mutable(0, 5) >= 1 &&
              gen_board_step_mutable(0, 9) == 0,
              "the MUTATE probe counts the steps on the pads only");
    }

    /* 15 -> 18 linked once both are on the pads (window 10..25). */
    place(0, 15, 60);
    place(0, 18, 62);
    CHECK(hold_pair(&g, 0, 0, 15, 0, 18, 600u) == STEP_PAD_LINKED &&
          step_lane_glide_src(0, 0, 18) == 0,
          "notes 3 steps apart across a page line link");

    /* Steps past 127 (the gesture used to keep steps in 8 bits). */
    place(5, 130, 60);
    place(5, 146, 62);
    CHECK(hold_pair(&g, 0, 5, 130, 5, 146, 600u) == STEP_PAD_LINKED &&
          step_lane_glide_src(0, 5, 146) == 5,
          "steps 131 -> 147 link");
    (void)step_lane_pad(&g, 0, s_pat, 6, 150, 1, 7000u, 0, 0, test_undo, NULL);
    rc = step_lane_pad(&g, 0, s_pat, 6, 150, 0, 7500u, 0, 0, test_undo, NULL);
    {
        int sl = -1, ss = -1;

        CHECK(rc == 3 && step_lane_selected(0, &sl, &ss) && ss == 150,
              "a hold selects step 151 (no 8-bit wrap)");
    }
}

static int s_fake_play_step = -1;
static int fake_play_step_cb(int track)
{
    (void)track;
    return s_fake_play_step;
}

/* Issues #1, #2, #6, #4C: arbitrary length, beat-synced glide, sticky brush,
 * multi-note select, and non-FWD playhead hook. */
static void test_v056_features(void)
{
    step_lane_gesture_t g;
    composer_ui_state_t st;
    step_page_view_t v;
    ui_dl_t dl;
    const ui_theme_t *t = ui_theme_bigtype();
    char buf[24];
    int mixed = 0;

    /* ---- Issue #1: Arbitrary note length stepping & formatting ---- */
    reset();
    memset(&g, 0, sizeof g);
    /* Plain K3 walks presets: 24 (3/4 ST) -> 32 (1 ST) -> ... -> 384 (12 ST) -> 512 (1 BAR). */
    CHECK(step_lane_step_value_ex(STEP_PARAM_LEN, 24, 1, 0, 0, 0) == 32,
          "len plain +1 from 3/4 ST -> 1 ST");
    CHECK(step_lane_step_value_ex(STEP_PARAM_LEN, 384, 1, 0, 0, 0) == 512,
          "len plain +1 from 12 ST -> 1 BAR");
    CHECK(step_lane_step_value_ex(STEP_PARAM_LEN, 512, 1, 0, 0, 0) == 1024,
          "len plain +1 from 1 BAR -> 2 BARS");
    /* Hold-Encoder + Twist (fine=1, shift=0): ±1/32 ST across full range. */
    CHECK(step_lane_step_value_ex(STEP_PARAM_LEN, 512, 1, 0, 1, 0) == 513,
          "len Hold-Enc +1 from 1 BAR -> 1B+1/32 ST");
    CHECK(step_lane_step_value_ex(STEP_PARAM_LEN, 544, 4, 0, 1, 0) == 548,
          "len Hold-Enc +4 from 1B+1 ST -> 1B+1.125 ST");
    CHECK(step_lane_step_value_ex(STEP_PARAM_LEN, 1, -1, 0, 1, 0) == 1 &&
          step_lane_step_value_ex(STEP_PARAM_LEN, 8192, 1, 0, 1, 0) == 8192,
          "len Hold-Enc clamps at 1..8192");
    /* Shift + Hold-Enc (fine=1, shift=1) AND Shift + K3 (fine=0, shift=1): ±1 ST,
     * preserving sub-step offset! */
    CHECK(step_lane_step_value_ex(STEP_PARAM_LEN, 384, 1, 1, 0, 0) == 416,
          "len Shift+K3 +1 from 12 ST -> 13 ST");
    CHECK(step_lane_step_value_ex(STEP_PARAM_LEN, 512, 2, 1, 1, 0) == 576,
          "len Shift+Hold-Enc +2 from 1 BAR -> 1B+2 ST");
    CHECK(step_lane_step_value_ex(STEP_PARAM_LEN, 548, 1, 1, 1, 0) == 580,
          "len Shift+Hold-Enc preserves .125 sub-step offset");
    /* Formatting checks for tile (BT_9 <= 53 px). */
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 1, 0);
    CHECK(strcmp(buf, "1/32 ST") == 0, "fmt 1/32 ST");
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 416, 0);
    CHECK(strcmp(buf, "13 ST") == 0, "fmt 13 ST");
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 432, 0);
    CHECK(strcmp(buf, "13.5 ST") == 0, "fmt 13.5 ST");
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 576, 0);
    CHECK(strcmp(buf, "1B+2 ST") == 0, "fmt 1B+2 ST");
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 548, 0);
    CHECK(strcmp(buf, "1B+1.125S") == 0, "fmt 1B+1.125S");
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 8192, 0);
    CHECK(strcmp(buf, "16 BARS") == 0, "fmt 16 BARS");
    /* Every single len32 in 1..8192 must fit inside the 53 px BT_9 dial tile. */
    {
        int max_w = 0, worst = 0;
        for (int lv = SEQ_LANE_LEN32_MIN; lv <= SEQ_LANE_LEN32_MAX; lv++) {
            int w;
            step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, lv, 0);
            w = gfx_text_w(UI_FONT_BT_9, buf);
            if (w > max_w) { max_w = w; worst = lv; }
        }
        CHECK(max_w <= 53, "all 8192 len32 formats fit <= 53 px in BT_9");
        if (max_w > 53) {
            step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, worst, 0);
            printf("  len32=%d '%s' w=%d > 53\n", worst, buf, max_w);
        }
    }

    /* ---- Issue #2: Beat-synced glide presets, popup, norm, link ---- */
    CHECK(step_lane_step_value_ex(STEP_PARAM_GLIDE, 0, 1, 0, 0, 0) == 1,
          "glide plain +1 from OFF -> 10MS");
    CHECK(step_lane_step_value_ex(STEP_PARAM_GLIDE, 100, 1, 0, 0, 0) == 101,
          "glide plain +1 from 1000MS -> 1/4 ST");
    CHECK(step_lane_step_value_ex(STEP_PARAM_GLIDE, 101, 4, 0, 0, 0) == 105,
          "glide plain +4 from 1/4 ST -> 2 ST");
    CHECK(step_lane_step_value_ex(STEP_PARAM_GLIDE, 20, 1, 1, 0, 0) == 21,
          "glide Shift+K4 fine +10 ms (200 -> 210 ms)");
    CHECK(step_lane_norm(STEP_PARAM_GLIDE, 100, 0) > 0.49f &&
          step_lane_norm(STEP_PARAM_GLIDE, 100, 0) < 0.51f &&
          step_lane_norm(STEP_PARAM_GLIDE, 113, 0) > 0.99f,
          "glide norm balanced 0..0.5 ms and 0.5..1.0 sync");
    step_lane_format(buf, sizeof buf, STEP_PARAM_GLIDE, 105, 0);
    CHECK(strcmp(buf, "2 ST") == 0, "glide tile format 2 ST");
    step_lane_format_popup(buf, sizeof buf, 0, STEP_PARAM_GLIDE, 105, 0, 120000u);
    CHECK(strcmp(buf, "2 ST \xc2\xb7 250MS") == 0,
          "glide popup format @ 120 BPM");
    step_lane_format_popup(buf, sizeof buf, 0, STEP_PARAM_GLIDE, 105, 0, 60000u);
    CHECK(strcmp(buf, "2 ST \xc2\xb7 500MS") == 0,
          "glide popup format @ 60 BPM");
    /* Link preserves synced brush glide instead of overwriting with 80 ms. */
    place(0, 0, 60);
    place(1, 2, 64);
    step_lane_set(0, s_pat, STEP_PARAM_GLIDE, 105, 0); /* brush glide = 2 ST */
    CHECK(step_lane_link(0, s_pat, 0, 0, 1, 2, 0) ==
          STEP_PAD_LINKED, "link succeeds with synced brush glide");
    CHECK(step_lane_at(0, 0, 2, STEP_PARAM_GLIDE) == 105,
          "link preserves synced 2 ST glide");

    /* ---- Issue #6A: Sticky brush on EDIT ONLY (never pure long-press select) ---- */
    reset();
    memset(&g, 0, sizeof g);
    /* Place step 0 with note 60, vel 100, len 24. */
    place(0, 0, 60);
    /* Change brush to vel 55, note 64, place step 2. */
    step_lane_set(0, s_pat, STEP_PARAM_NOTE, 64, 0);
    step_lane_set(0, s_pat, STEP_PARAM_VEL, 55, 0);
    place(0, 2, 64);
    /* Pure long-press select on step 0 (vel 100) without editing: brush stays vel 55! */
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 1, 1000u, 0, 0, test_undo, NULL);
    CHECK(step_lane_pad(&g, 0, s_pat, 0, 0, 0, 1450u, 0, 0, test_undo, NULL) == 3,
          "pure long-press selects step 0");
    step_lane_clear_selection(0);
    CHECK(step_lane_value(0, 0, 0, STEP_PARAM_VEL) == 55,
          "pure select without edit does NOT overwrite brush");
    /* Now long-press step 0 AND edit its length to 1B+1.125S (548) and vel to 118. */
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 1, 2000u, 0, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 0, 2450u, 0, 0, test_undo, NULL);
    step_lane_set(0, s_pat, STEP_PARAM_LEN, 548, 0);
    step_lane_set(0, s_pat, STEP_PARAM_VEL, 118, 0);
    /* Place step 4 directly (empty pad): inherits exact edited note! */
    (void)step_lane_pad(&g, 0, s_pat, 0, 4, 1, 3000u, 0, 0, test_undo, NULL);
    CHECK(step_lane_pad(&g, 0, s_pat, 0, 4, 0, 3050u, 0, 0, test_undo, NULL) == 1,
          "placing new note after edit succeeds");
    CHECK(step_lane_at(0, 0, 4, STEP_PARAM_NOTE) == 60 &&
          step_lane_at(0, 0, 4, STEP_PARAM_VEL) == 118 &&
          step_lane_at(0, 0, 4, STEP_PARAM_LEN) == 548,
          "sticky brush copies edited note template onto newly placed note");

    /* ---- Issue #6B: Multi-note select (Shift+Tap, Marquee, MIXED, batch delta) ---- */
    reset();
    memset(&g, 0, sizeof g);
    if (step_lane_view(0, 0) != STEP_VIEW_LANES)
        (void)step_lane_toggle_view(0, 0);
    step_lane_set(0, s_pat, STEP_PARAM_VEL, 80, 0);
    step_lane_set(0, s_pat, STEP_PARAM_LEN, 32, 0);
    place(0, 0, 60);
    step_lane_set(0, s_pat, STEP_PARAM_VEL, 100, 0);
    step_lane_set(0, s_pat, STEP_PARAM_LEN, 64, 0);
    place(1, 2, 64);
    step_lane_set(0, s_pat, STEP_PARAM_VEL, 110, 0);
    step_lane_set(0, s_pat, STEP_PARAM_LEN, 548, 0);
    place(2, 4, 67);
    place(5, 10, 72); /* outside marquee box */

    /* Shift+Tap toggles ON notes (returns 3 on down); empty pad does not pollute multi-select. */
    CHECK(step_lane_pad(&g, 0, s_pat, 0, 0, 1, 200u, 1, 0, test_undo, NULL) == 3,
          "Shift+Tap adds first note");
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 0, 250u, 1, 0, test_undo, NULL);
    CHECK(step_lane_sel_count(0) == 1 && step_lane_is_selected(0, 0, 0),
          "first note selected");
    /* Shift+Tap on an empty pad when a note is selected does NOT add empty cell. */
    (void)step_lane_pad(&g, 0, s_pat, 0, 1, 1, 260u, 1, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 1, 0, 280u, 1, 0, test_undo, NULL);
    CHECK(step_lane_sel_count(0) == 1 && !step_lane_is_selected(0, 0, 1),
          "Shift+Tap empty pad does not add empty cell to multi-select");
    CHECK(step_lane_pad(&g, 0, s_pat, 1, 2, 1, 300u, 1, 0, test_undo, NULL) == 3,
          "Shift+Tap adds second note");
    (void)step_lane_pad(&g, 0, s_pat, 1, 2, 0, 350u, 1, 0, test_undo, NULL);
    CHECK(step_lane_sel_count(0) == 2 && step_lane_is_selected(0, 1, 2),
          "second note added to multi-select");
    /* Toggle first note back off (happens on release so hold can start marquee). */
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 1, 400u, 1, 0, test_undo, NULL);
    CHECK(step_lane_pad(&g, 0, s_pat, 0, 0, 0, 450u, 1, 0, test_undo, NULL) == 3 &&
          step_lane_sel_count(0) == 1 && !step_lane_is_selected(0, 0, 0),
          "Shift+Tap toggles selected note off");

    /* Shift+Hold (0,0) + Tap (2,4) marquee-selects all 3 ON notes in [0..2]x[0..4]. */
    step_lane_clear_selection(0);
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 1, 500u, 1, 0, test_undo, NULL);
    CHECK(step_lane_pad(&g, 0, s_pat, 2, 4, 1, 550u, 1, 0, test_undo, NULL) == 3,
          "Shift+Hold A + Tap B marquee triggers");
    (void)step_lane_pad(&g, 0, s_pat, 2, 4, 0, 580u, 1, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 0, 620u, 1, 0, test_undo, NULL);
    CHECK(step_lane_sel_count(0) == 3 &&
          step_lane_is_selected(0, 0, 0) &&
          step_lane_is_selected(0, 1, 2) &&
          step_lane_is_selected(0, 2, 4) &&
          !step_lane_is_selected(0, 5, 10),
          "marquee selects exactly the 3 ON notes inside rectangle");

    /* MIXED detection + view + STEP_PAD_SELECTED LED rendering. */
    (void)step_lane_sel_value(0, STEP_PARAM_VEL, &mixed);
    CHECK(mixed == 1, "differing velocities read as MIXED");
    (void)step_lane_sel_value(0, STEP_PARAM_CHANCE, &mixed);
    CHECK(mixed == 0, "identical chance reads non-MIXED");
    memset(&st, 0, sizeof st);
    st.mode = UI_MODE_STEP;
    step_lane_publish(&st, 0, -1);
    CHECK(st.step_sel_count == 3 &&
          (st.step_pad[0][0] & STEP_PAD_SELECTED) &&
          (st.step_pad[1][2] & STEP_PAD_SELECTED) &&
          (st.step_pad[2][4] & STEP_PAD_SELECTED) &&
          !(st.step_pad[5][10] & STEP_PAD_SELECTED),
          "publish sets STEP_PAD_SELECTED on all 3 multi-selected pads");
    {
        uint8_t rgb[8][20][3];
        st.step_playhead_col = 2;
        composer_render_leds(&st, rgb);
        CHECK(rgb[0][0][0] == 64 && rgb[0][0][1] == 64 && rgb[0][0][2] == 64,
              "selected pad renders bright white");
        CHECK(rgb[1][2][0] == 64 && rgb[1][2][1] == 24 && rgb[1][2][2] == 24,
              "playhead crossing selected pad renders pink-white");
    }
    step_lane_page_view(&v, 0, 0, 0u, 0, STEP_PARAM_LEN);
    CHECK(v.sel_count == 3 && v.sel_col_mask == ((1u << 0) | (1u << 2) | (1u << 4)) &&
          strcmp(v.cell[STEP_PARAM_VEL].value, "MIXED") == 0 &&
          strcmp(v.cell[STEP_PARAM_LEN].value, "MIXED") == 0,
          "page view exposes sel_count, sel_col_mask, and MIXED tiles (even focused)");
    /* Draw multi-select page and verify zero text clipping / overlap + mini-bar above bt_footer (y<220). */
    {
        const char *err = NULL;
        int ul = 0;
        v.context = "T01  SEL 3";
        memset(&dl, 0, sizeof dl);
        ui_dl_init(&dl);
        step_lane_page_draw(&dl, t, &v);
        CHECK(ui_backend_soft_validate_text_fit(&dl, &err),
              "multi-select page passes text-fit gate");
        if (err) printf("  multi fit: %s\n", err);
        for (int i = 0; i < dl.count; i++) {
            const gfx_cmd_t *c = &dl.commands[i];
            if (c->type == GFX_CMD_RECT &&
                c->data.rect.y0 == 218 && c->data.rect.y1 == 219 &&
                c->data.rect.x1 - c->data.rect.x0 == 12)
                ul++;
        }
        CHECK(ul == 3, "all 3 sel_col_mask underlines sit at y=218..219 above bt_footer");
    }

    /* Relative batch edit (VEL +5) vs absolute batch edit (CHANCE -> 70),
     * plus verifying undo fires once on mutation and zero times when clamped. */
    s_undos = 0;
    CHECK(step_lane_apply_delta(0, s_pat, STEP_PARAM_VEL, 5, 0, 0, 0,
                                test_undo, NULL) == 1 && s_undos == 1,
          "batch relative VEL +5 mutates and pushes 1 undo");
    CHECK(step_lane_at(0, 0, 0, STEP_PARAM_VEL) == 85 &&
          step_lane_at(0, 1, 2, STEP_PARAM_VEL) == 105 &&
          step_lane_at(0, 2, 4, STEP_PARAM_VEL) == 115 &&
          step_lane_at(0, 5, 10, STEP_PARAM_VEL) == 110,
          "batch VEL shifts all 3 selected relatively, leaves unselected untouched");
    /* Clamped no-op turn: all 3 selected notes already have CHANCE == 100 -> +10 is a no-op! */
    s_undos = 0;
    CHECK(step_lane_apply_delta(0, s_pat, STEP_PARAM_CHANCE, 10, 0, 0, 0,
                                test_undo, NULL) == 0 && s_undos == 0,
          "clamped batch turn pushes 0 spurious undo snapshots");
    CHECK(step_lane_apply_delta(0, s_pat, STEP_PARAM_CHANCE, -10, 0, 0, 0,
                                test_undo, NULL) == 1 && s_undos == 1,
          "batch absolute CHANCE -10 pushes 1 undo");
    CHECK(step_lane_at(0, 0, 0, STEP_PARAM_CHANCE) == 90 &&
          step_lane_at(0, 1, 2, STEP_PARAM_CHANCE) == 90 &&
          step_lane_at(0, 2, 4, STEP_PARAM_CHANCE) == 90 &&
          step_lane_at(0, 5, 10, STEP_PARAM_CHANCE) == 100,
          "batch CHANCE sets all 3 selected uniformly");

    /* Shrinking STEPS prunes off-end steps from sel_mask/sel_count. */
    step_lane_set_steps(0, s_pat, 3); /* steps 0..2 remain; (2,4) is off-end */
    CHECK(step_lane_sel_count(0) == 2 && !step_lane_is_selected(0, 2, 4) &&
          step_lane_is_selected(0, 0, 0) && step_lane_is_selected(0, 1, 2),
          "shrinking STEPS prunes off-end selected notes");

    /* Page PASTE overwriting selected notes with rests prunes sel_mask/sel_count. */
    step_lane_set_steps(0, s_pat, 32);
    step_lane_clear_selection(0);
    CHECK(step_lane_copy(0, 16) == 2, "copy empty page 1");
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 1, 700u, 1, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 0, 720u, 1, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 1, 2, 1, 740u, 1, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 1, 2, 0, 760u, 1, 0, test_undo, NULL);
    CHECK(step_lane_sel_count(0) == 2, "2 notes selected before page paste");
    CHECK(step_lane_paste(0, s_pat, 0, 0, test_undo, NULL) == 2,
          "paste empty page over selected notes");
    CHECK(step_lane_sel_count(0) == 0 && !step_lane_is_selected(0, 0, 0) &&
          !step_lane_is_selected(0, 1, 2),
          "page paste overwriting notes with rests prunes sel_mask");

    /* Extreme arbitrary length text-fit check on tile. */
    step_lane_clear_selection(0);
    step_lane_set(0, s_pat, STEP_PARAM_LEN, 8191, 0); /* 15B+15.969 */
    step_lane_page_view(&v, 0, 0, 0u, 0, STEP_PARAM_LEN);
    {
        const char *err = NULL;
        memset(&dl, 0, sizeof dl);
        ui_dl_init(&dl);
        step_lane_page_draw(&dl, t, &v);
        CHECK(ui_backend_soft_validate_text_fit(&dl, &err),
              "extreme len32=8191 tile passes text-fit gate");
        if (err) printf("  extlen fit: %s\n", err);
    }

    /* ---- Issue #4C: Playhead hook + no -1 blanking during playback ---- */
    s_fake_play_step = 11;
    step_lane_set_play_step_source(fake_play_step_cb);
    CHECK(step_lane_play_step(0, 0u) == 11,
          "playhead hook overrides linear tick (non-FWD PLAYHEAD)");
    memset(&st, 0, sizeof st);
    st.playing = 1;
    st.step_playhead_col = 11;
    step_lane_publish(&st, 0, -1);
    CHECK(st.step_playhead_col == 11,
          "publish with play_tick=-1 while playing keeps live playhead");
    s_fake_play_step = 7;
    step_lane_publish(&st, 0, -1);
    CHECK(st.step_playhead_col == 7,
          "publish with play_tick=-1 while playing refreshes from hook");
    st.playing = 0;
    step_lane_publish(&st, 0, -1);
    CHECK(st.step_playhead_col == -1,
          "publish while stopped clears playhead");
    step_lane_set_play_step_source(NULL);
}

/* ---- 2026-12-27 audit fixes -------------------------------------------- */

/* step-1: a page COPY zoomed out to 2BAR/4BAR holds 16 * k > 256 stored
 * steps; the clipboard is 256 wide, so the copy must stop there (run under
 * -fsanitize=address to see the old overflow). */
static void test_copy_zoomed_out(void)
{
    step_lane_cell_t *c;
    const seq_lane_step_t *lc;
    step_lane_track_t *t1;

    reset();
    t1 = step_lane_track(1);
    t1->cell[0][0].on = 1;
    t1->cell[0][0].v[STEP_PARAM_NOTE] = 71;
    step_lane_set_steps(0, s_pat, 64);
    c = step_lane_cell(0, 3, 40);
    c->on = 1;
    c->v[STEP_PARAM_NOTE] = 65;
    step_lane_commit_cell(0, s_pat, 3, 40, 0);
    step_lane_clear_selection(0);
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_ZOOM, 0, 0) == 1 &&
              step_lane_zoom(0) == 0, "ZOOM 4BAR is a view at 1/16");
    CHECK(step_lane_copy(0, 0) == 2, "4BAR copy is a page copy");
    CHECK(t1->cell[0][0].on && t1->cell[0][0].v[STEP_PARAM_NOTE] == 71,
          "4BAR copy leaves the next track's cells alone");
    step_lane_cell(0, 3, 40)->on = 0;
    step_lane_commit_cell(0, s_pat, 3, 40, 0);
    CHECK(step_lane_paste(0, s_pat, 0, 0, test_undo, NULL) == 2,
          "4BAR page pastes back");
    lc = lane_at(3, 40);
    CHECK(lc && lc->note == 65, "4BAR copy/paste round-trips step 41");
}

/* step-3: idle STEP page_view on a Sample track labels K4 SAMPLE and formats
 * the 1-based rack slot instead of GLIDE/ms. */
static void test_sample_page_view_k4(void)
{
    proj_project_t *gp = proj_get();
    uint8_t saved_eng = gp->track[0].engine;
    step_page_view_t v;
    ui_ctx_t uc;
    ui_knob_slot_t slots[15];

    reset();
    gp->track[0].engine = (uint8_t)ENGINE_ID_SAMPLE;
    step_lane_set_sample_brush(0, 5);
    step_lane_page_view(&v, 0, 0, 0u, 0, -1);
    memset(&uc, 0, sizeof uc);
    uc.p = gp;
    uc.track = 0;
    ui_step_knob_map(&uc, 0, slots);
    CHECK(strcmp(v.cell[STEP_PARAM_GLIDE].label, "SAMPLE") == 0,
          "idle STEP page K4 label is SAMPLE on Sample track");
    CHECK(strcmp(v.cell[STEP_PARAM_GLIDE].value, "#05") == 0,
          "idle STEP page K4 value is #05 on Sample track");
    CHECK(strcmp(v.cell[STEP_PARAM_GLIDE].value, slots[STEP_PARAM_GLIDE].value) == 0 &&
          v.cell[STEP_PARAM_GLIDE].norm == slots[STEP_PARAM_GLIDE].norm,
          "idle STEP page K4 matches knob_map K4");
    gp->track[0].engine = saved_eng;
}

/* step-4: shrinking STEPS across a 16-step page boundary releases the tail
 * pages in seq_lane_pattern_resize/ses_clip_resize, so s_lane must drop them
 * too and never leave ghost notes lit on pads/mini-bar after regrowing. */
static void test_steps_shrink_no_ghosts(void)
{
    step_page_view_t v;

    reset();
    step_lane_set_steps(0, s_pat, 32);
    place(0, 16, 60);
    place(1, 20, 64);
    place(2, 31, 67);
    CHECK(step_lane_on(0, 0, 16) && step_lane_on(0, 1, 20) &&
          step_lane_on(0, 2, 31) && lane_count() == 3,
          "3 notes placed on page 2");

    /* Shrink across the 16-step boundary, then regrow to 32. */
    step_lane_set_steps(0, s_pat, 16);
    step_lane_set_steps(0, s_pat, 32);
    CHECK(!step_lane_on(0, 0, 16) && !step_lane_on(0, 1, 20) &&
          !step_lane_on(0, 2, 31) && lane_count() == 0,
          "shrink 32->16 then regrow 16->32 leaves 0 ghost notes");
    step_lane_page_view(&v, 0, 16, 0u, 0, -1);
    CHECK(v.lane_count[0] == 0 && v.lane_count[4] == 0 && v.lane_count[15] == 0,
          "page 2 mini-bar has no ghost bars after shrink+regrow");

    /* Also verify shrinking 48->32 drops page 3 cleanly on both s_lane and pat. */
    step_lane_set_steps(0, s_pat, 48);
    place(0, 35, 62);
    step_lane_set_steps(0, s_pat, 32);
    step_lane_set_steps(0, s_pat, 48);
    CHECK(!step_lane_on(0, 0, 35) && lane_at(0, 35) == NULL,
          "shrink 48->32 then regrow 32->48 drops page 3 on both s_lane and pat");

    /* Within-page trim (20->18->20) preserves steps on the kept page. */
    step_lane_set_steps(0, s_pat, 20);
    place(0, 19, 69);
    step_lane_set_steps(0, s_pat, 18);
    step_lane_set_steps(0, s_pat, 20);
    CHECK(step_lane_on(0, 0, 19) && lane_at(0, 19) != NULL,
          "within-page shrink 20->18->20 keeps page-2 notes intact");
}

/* step-16: after step_lane_invalidate(), NOTE edits on a CHROMATIC track
 * must use that track's scale rather than falling back to Track 0's LOCK scale. */
static void test_stale_ctx_track_scale(void)
{
    proj_project_t *gp = proj_get();
    uint8_t saved_root = gp->scale_root;
    uint8_t saved_type = gp->scale_type;
    uint8_t saved_s0 = gp->track[0].ugen.scale;
    uint8_t saved_s1 = gp->track[1].ugen.scale;
    ui_ctx_t uc;

    reset();
    gp->scale_root = 0;
    gp->scale_type = 0; /* C major */
    gp->track[0].ugen.scale = SEQ_UGEN_SCALE_LOCK;
    gp->track[1].ugen.scale = SEQ_UGEN_SCALE_CHROMATIC;

    memset(&uc, 0, sizeof uc);
    uc.p = gp;
    uc.track = 1;
    step_lane_invalidate();
    CHECK(ui_step_knob(&uc, STEP_PARAM_NOTE, 1, 0) == 1,
          "NOTE +1 on Track 1 succeeds after invalidate");
    CHECK(step_lane_sel_value(1, STEP_PARAM_NOTE, NULL) == 61,
          "CHROMATIC Track 1 steps C4(60)+1 -> C#4(61), not Track 0's D4(62)");

    gp->scale_root = saved_root;
    gp->scale_type = saved_type;
    gp->track[0].ugen.scale = saved_s0;
    gp->track[1].ugen.scale = saved_s1;
}

/* step-5: STEPS knob supports up to 256 steps (e.g. refined 1/32 patterns)
 * without truncating to 128 on +1/-1, and respects view_k when zoomed out. */
static void test_steps_max_256_and_zoom_cap(void)
{
    ui_ctx_t uc;

    reset();
    step_lane_set_steps(0, s_pat, 128);
    place(0, 100, 64);
    /* Refine 1/16 -> 1/32 (zoom index 11): 128 -> 256 steps, note 100 -> 200. */
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_ZOOM, 11, 0) == 1 &&
          step_lane_steps(0) == 256 && step_lane_on(0, 0, 200),
          "refine 1/16->1/32 grows 128->256 steps with note at 200");

    memset(&uc, 0, sizeof uc);
    uc.p = &s_proj;
    uc.track = 0;
    CHECK(ui_step_knob(&uc, STEP_PARAM_STEPS, 1, 0) == 0 &&
          step_lane_steps(0) == 256 && step_lane_on(0, 0, 200) &&
          lane_at(0, 200) != NULL,
          "STEPS +1 at 256 stays 256 (no 128-step truncation)");
    CHECK(ui_step_knob(&uc, STEP_PARAM_STEPS, -1, 0) == 1 &&
          step_lane_steps(0) == 255 && step_lane_on(0, 0, 200),
          "STEPS -1 from 256 steps cleanly to 255");

    /* Zoomed out at 1/16 rate -> 1/4 view (zoom index 5, view_k=4): max 64 cols. */
    reset();
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_ZOOM, 5, 0) == 1 &&
          step_lane_view_k(0) == 4, "1/4 view at 1/16 rate has view_k=4");
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_STEPS, 64, 0) == 1 &&
          step_lane_cols(0) == 64 && step_lane_steps(0) == 256,
          "zoomed-out STEPS reaches 64 cols (256 stored steps)");
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_STEPS, 65, 0) == 0,
          "STEPS set past zoomed-out max returns 0 (no spurious redraw)");
    CHECK(step_lane_step_value_ex(STEP_PARAM_STEPS, 64, 1, 0, 0, 0) == 64,
          "STEPS step_value caps at zoomed-out max 64");
    CHECK(step_lane_norm(STEP_PARAM_STEPS, 64, 0) > 0.999f,
          "STEPS norm at zoomed-out max 64 reaches 100%");
}

/* step-7: deleting a cross-lane glide source clears downstream orphan links
 * (without disturbing links after a later note in the same source lane), and
 * turning GLIDE OFF clears c->link so raising GLIDE later does not resurrect it. */
static void test_orphan_glide_cleanup(void)
{
    const seq_lane_step_t *lc;

    reset();
    place(0, 0, 48);
    place(0, 2, 52);
    place(1, 2, 67);
    place(0, 8, 72);
    place(0, 10, 74);
    place(1, 10, 76);

    CHECK(step_lane_link(0, s_pat, 0, 0, 1, 2, 0) == STEP_PAD_LINKED &&
          seq_lane_link_src(lane_at(1, 2)) == 0,
          "cross-lane link A@s0 -> B@s2 created");
    CHECK(step_lane_link(0, s_pat, 0, 8, 1, 10, 0) == STEP_PAD_LINKED &&
          seq_lane_link_src(lane_at(1, 10)) == 0,
          "second cross-lane link D@s8 -> E@s10 created");

    /* Delete A@s0: B@s2 loses its orphan link & glide, E@s10 stays linked to D@s8. */
    CHECK(step_lane_tap(0, s_pat, 0, 0, 0) == 2, "erased source note A@s0");
    lc = lane_at(1, 2);
    CHECK(lc && lc->glide == 0 && seq_lane_link_src(lc) < 0 &&
          step_lane_glide_src(0, 1, 2) < 0,
          "deleting source clears orphaned cross-lane glide on B@s2");
    CHECK(step_lane_glide_src(0, 1, 10) == 0 &&
          seq_lane_link_src(lane_at(1, 10)) == 0,
          "later link D@s8 -> E@s10 is untouched");

    /* Turning GLIDE OFF on E@s10 clears c->link; raising GLIDE stays same-lane. */
    (void)step_lane_select(0, 1, 10);
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_GLIDE, 0, 0) == 1,
          "set GLIDE=0 on cross-lane linked note");
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_GLIDE, 10, 0) == 1,
          "raise GLIDE back to 10 on E@s10");
    CHECK(step_lane_glide_src(0, 1, 10) == 1 &&
          seq_lane_link_src(lane_at(1, 10)) < 0,
          "raising GLIDE after OFF glides from own lane, not resurrected link");
}

/* step-21: step_lane_paste() sanitizes Sample<->Synth glide/slot values,
 * clears dangling cross-lane links, and prunes sel_mask on empty cell paste. */
static void test_paste_sanitize(void)
{
    proj_project_t *gp = proj_get();
    uint8_t saved_e0 = gp->track[0].engine;
    uint8_t saved_e1 = gp->track[1].engine;
    proj_pattern_t *pat1;

    reset();
    pat1 = proj_pattern(&s_proj, 1, s_proj.track[1].active);
    gp->track[0].engine = (uint8_t)ENGINE_ID_SAMPLE;
    gp->track[1].engine = 0; /* synth */
    step_lane_set_sample_brush(0, 25);
    (void)step_lane_tap(0, s_pat, 0, 0, 1);
    (void)step_lane_select(0, 0, 0);
    CHECK(step_lane_copy(0, 0) == 1, "copied sample step #25");

    /* Paste Sample #25 onto Synth Track 1: GLIDE must reset to 0 (OFF). */
    step_lane_enter(1, pat1);
    (void)step_lane_select(1, 0, 2);
    CHECK(step_lane_paste(1, pat1, 0, 0, test_undo, NULL) == 1,
          "pasted sample cell onto synth track");
    CHECK(step_lane_at(1, 0, 2, STEP_PARAM_GLIDE) == 0,
          "Sample slot #25 does not leak into Synth GLIDE");

    /* Paste Synth GLIDE=0 onto Sample Track 0: uses target sample brush.
     * (1, 0, 2) is still selected after paste. */
    step_lane_set_sample_brush(0, 7);
    CHECK(step_lane_copy(1, 0) == 1, "copied synth step");
    step_lane_enter(0, s_pat);
    (void)step_lane_select(0, 0, 4);
    CHECK(step_lane_paste(0, s_pat, 0, 1, test_undo, NULL) == 1,
          "pasted synth cell onto sample track");
    CHECK(step_lane_at(0, 0, 4, STEP_PARAM_GLIDE) == 7,
          "Synth->Sample paste uses target track's sample brush #07");

    /* Single-cell paste drops cross-lane link; empty cell paste prunes sel_mask. */
    gp->track[0].engine = 0;
    reset();
    place(0, 0, 48);
    place(0, 2, 52);
    place(1, 2, 67);
    CHECK(step_lane_link(0, s_pat, 0, 0, 1, 2, 0) == STEP_PAD_LINKED,
          "created cross-lane link for paste test");
    (void)step_lane_select(0, 1, 2);
    CHECK(step_lane_copy(0, 0) == 1, "copied linked cell");
    (void)step_lane_select(0, 2, 6);
    CHECK(step_lane_paste(0, s_pat, 0, 0, test_undo, NULL) == 1,
          "pasted linked cell onto (2,6)");
    CHECK(step_lane_glide_src(0, 2, 6) == 2 &&
          seq_lane_link_src(lane_at(2, 6)) < 0,
          "pasted single cell drops dangling cross-lane link");

    /* Copy empty cell (0, 5) and paste onto selected ON step (0, 0). */
    (void)step_lane_select(0, 0, 5);
    CHECK(step_lane_copy(0, 0) == 1, "copied empty cell");
    (void)step_lane_select(0, 0, 0);
    CHECK(step_lane_sel_count(0) == 1, "selected (0,0) before empty paste");
    CHECK(step_lane_paste(0, s_pat, 0, 0, test_undo, NULL) == 1,
          "pasted empty cell over selected step (0,0)");
    CHECK(!step_lane_on(0, 0, 0) && step_lane_sel_count(0) == 0 &&
          step_lane_glide_src(0, 1, 2) < 0,
          "empty cell paste prunes sel_mask and clears downstream orphan link");

    gp->track[0].engine = saved_e0;
    gp->track[1].engine = saved_e1;
}

/* step-24: changing PLAYHEAD/STEPS while playing flips the session mirror slot
 * (pattern[0] <-> pattern[1]) for the same clip; step_lane_enter() must keep
 * the selection and lock dots instead of wiping them. */
static void test_mirror_flip_preserves_selection(void)
{
    static ses_t ses;
    proj_project_t *gp = proj_get();
    proj_pattern_t *p0, *p1;
    uint8_t act0;

    int c0 = ses_clip_index(0, 0);
    int c1 = ses_clip_index(0, 1);

    proj_init(gp);
    ses_init(&ses);
    proj_set_session(&ses);
    (void)ses_clip_resize(&ses.bank[0], c0, 16, SEQ_LANE_ZOOM_16);
    ses.bank[0].live[0] = (int16_t)c0;
    ses.tr.running = 1u;
    ses.tr.playing[0] = (int16_t)c0;
    ses_live_sync(&ses);

    act0 = gp->track[0].active;
    p0 = proj_pattern(gp, 0, act0);
    step_lane_init();
    step_lane_enter(0, p0);
    (void)step_lane_tap(0, p0, 0, 0, 0);
    (void)step_lane_select(0, 0, 0);
    CHECK(step_lane_set(0, p0, STEP_PARAM_VEL, 64, 0) == 1,
          "locked VEL=64 on selected step 0");
    CHECK(step_lane_sel_count(0) == 1 && step_lane_locked(0, 0, 0),
          "selection and lock dot set before PLAYHEAD edit");

    /* Change PLAYHEAD while playing: ses_live_sync() flips active 0 <-> 1. */
    CHECK(step_lane_set(0, p0, STEP_PARAM_PLAYHEAD, 1, 0) == 1,
          "set PLAYHEAD=REV while playing");
    ses_live_sync(&ses);
    CHECK(gp->track[0].active != act0,
          "ses_live_sync flipped mirror slot on PLAYHEAD change");
    p1 = proj_pattern(gp, 0, gp->track[0].active);
    step_lane_enter(0, p1);
    CHECK(step_lane_sel_count(0) == 1 && step_lane_is_selected(0, 0, 0) &&
          step_lane_locked(0, 0, 0),
          "same-clip mirror flip preserves selection and lock dots");

    /* Launching a different clip must still reload and clear selection. */
    CHECK(ses_clip_resize(&ses.bank[0], c1, 16, SEQ_LANE_ZOOM_16) == SES_OK,
          "created second clip");
    ses.tr.playing[0] = (int16_t)c1;
    ses_live_sync(&ses);
    step_lane_enter(0, proj_pattern(gp, 0, gp->track[0].active));
    CHECK(step_lane_sel_count(0) == 0,
          "switching to a different clip reloads and clears selection");

    proj_set_session(NULL);
    proj_init(gp);
}

/* step-25: STEP_PARAM_LEN bar formatting adapts to the track's step rate so a
 * 1-bar (384-tick) note still displays "1 BAR" after refining 1/16 -> 1/32. */
static void test_len_bar_rate_format(void)
{
    char buf[16];

    reset();
    place(0, 0, 60);
    (void)step_lane_select(0, 0, 0);
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_LEN, 512, 0) == 1,
          "set 1 BAR note at 1/16 rate (len32=512)");
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN,
                     step_lane_at(0, 0, 0, STEP_PARAM_LEN), 0);
    CHECK(strcmp(buf, "1 BAR") == 0, "512 at 1/16 formats as 1 BAR");

    /* Refine 1/16 -> 1/32: len32 doubles 512 -> 1024 (still 384 ticks = 1 BAR). */
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_ZOOM, 11, 0) == 1 &&
          step_lane_at(0, 0, 0, STEP_PARAM_LEN) == 1024,
          "refine 1/16->1/32 doubles len32 to 1024");
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 1024, 0);
    CHECK(strcmp(buf, "1 BAR") == 0, "1024 at 1/32 still formats as 1 BAR");
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 512, 0);
    CHECK(strcmp(buf, "16 ST") == 0, "512 at 1/32 formats as 16 ST");
    /* Worst-case 1/32 string width fits 53px tile. */
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 8191, 0);
    CHECK(gfx_text_w(UI_FONT_BT_9, buf) <= 53,
          "worst-case 1/32 LEN string fits 53px tile");
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 1023, 0);
    CHECK(gfx_text_w(UI_FONT_BT_9, buf) <= 53,
          "worst-case 1/32 sub-bar LEN string fits 53px tile");

    /* 1/8 pattern rate (rt=48 ticks, 8 steps = 1 BAR = 256 len32). */
    reset();
    s_pat->lanes.zoom = SEQ_LANE_ZOOM_8;
    step_lane_invalidate();
    step_lane_enter(0, s_pat);
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 256, 0);
    CHECK(strcmp(buf, "1 BAR") == 0, "256 at 1/8 rate formats as 1 BAR");
    /* Empty pattern rerated to 1/16T (zoom index 10, rt=16, 24 steps = 768). */
    reset();
    CHECK(step_lane_set(0, s_pat, STEP_PARAM_ZOOM, 10, 0) == 1 &&
          step_lane_rate_ticks(0) == 16,
          "empty pattern rerated to 1/16T (16 ticks)");
    step_lane_format(buf, sizeof buf, STEP_PARAM_LEN, 768, 0);
    CHECK(strcmp(buf, "1 BAR") == 0, "768 at 1/16T rate formats as 1 BAR");
}

/* step-26: PIANO step_lane_publish() and step_lane_page_view() precompute the
 * 8 row pitches once per frame; verify exact parity with step_roll_row_note(),
 * step_roll_row_is_root(), and step_roll_range() across LOCK and CHROMATIC. */
static void test_piano_publish_parity(void)
{
    proj_project_t *gp = proj_get();
    uint8_t saved_root = gp->scale_root;
    uint8_t saved_type = gp->scale_type;
    uint8_t saved_s0 = gp->track[0].ugen.scale;
    composer_ui_state_t st;
    step_page_view_t v;
    char want_range[16];

    gp->scale_root = 0;
    gp->scale_type = 0; /* C major */
    for (int mode = 0; mode < 2; mode++) {
        reset();
        gp->track[0].ugen.scale = (uint8_t)(mode ? SEQ_UGEN_SCALE_CHROMATIC
                                                 : SEQ_UGEN_SCALE_LOCK);
        if (step_lane_view(0, 0) != STEP_VIEW_PIANO)
            (void)step_lane_toggle_view(0, 0);
        place(0, 0, 60);
        place(1, 2, 64);
        (void)step_lane_select(0, 0, 0);

        memset(&st, 0, sizeof st);
        st.mode = UI_MODE_STEP;
        step_lane_publish(&st, 0, -1);
        for (int r = 0; r < STEP_LANES; r++) {
            int n = step_roll_row_note(0, r);
            int want_root = step_roll_row_is_root(0, r);
            CHECK(((st.step_row_flags[r] & STEP_ROW_DEAD) != 0) == (n < 0),
                  "PIANO publish STEP_ROW_DEAD matches row_note");
            CHECK(((st.step_row_flags[r] & STEP_ROW_ROOT) != 0) == (want_root != 0),
                  "PIANO publish STEP_ROW_ROOT matches row_is_root");
            if (n == 60) {
                CHECK((st.step_pad[r][0] & 0x0Fu) == 1u &&
                      (st.step_pad[r][0] & STEP_PAD_SELECTED) != 0 &&
                      st.step_held_row == r,
                      "PIANO publish marks C4 pad, selection, and held_row");
            }
        }
        step_lane_page_view(&v, 0, 0, 0u, 0, -1);
        step_roll_range(0, want_range, sizeof want_range);
        CHECK(strcmp(v.range, want_range) == 0,
              "PIANO page_view range matches step_roll_range");
    }
    if (step_lane_view(0, 0) != STEP_VIEW_LANES)
        (void)step_lane_toggle_view(0, 0);
    gp->scale_root = saved_root;
    gp->scale_type = saved_type;
    gp->track[0].ugen.scale = saved_s0;
}

/* Owner rule: sweep all 15 knobs (+Shift) on STEP (synth and sample tracks). */
static void test_step_all_15_knobs_sweep(void)
{
    proj_project_t *gp = proj_get();
    uint8_t saved_eng = gp->track[0].engine;
    ui_ctx_t uc;
    ui_knob_slot_t slots[15];
    step_page_view_t v;

    for (int is_smp = 0; is_smp < 2; is_smp++) {
        reset();
        gp->track[0].engine = (uint8_t)(is_smp ? ENGINE_ID_SAMPLE : 0);
        memset(&uc, 0, sizeof uc);
        uc.p = gp;
        uc.track = 0;
        place(0, 0, 60);
        (void)step_lane_select(0, 0, 0);
        for (int shift = 0; shift < 2; shift++) {
            for (int k = 0; k < 15; k++) {
                (void)ui_step_knob(&uc, k, 1, shift);
                (void)ui_step_knob(&uc, k, -1, shift);
            }
            CHECK(ui_step_knob_map(&uc, shift, slots) == 0,
                  "STEP 15-knob map succeeds across sweep");
            step_lane_page_view(&v, 0, 0, 0u, 0, -1);
            for (int k = 0; k < 15; k++) {
                CHECK(slots[k].mapped && slots[k].label[0] != '\0' &&
                      slots[k].value[0] != '\0' &&
                      slots[k].norm >= 0.0f && slots[k].norm <= 1.0f,
                      "STEP knob slot valid after +/- sweep");
                CHECK(strcmp(v.cell[k].label, slots[k].label) == 0 &&
                      strcmp(v.cell[k].value, slots[k].value) == 0,
                      "STEP page_view matches knob_map for all 15 knobs");
            }
        }
    }
    gp->track[0].engine = saved_eng;
}

/* step-10: drag-paint across a row pushes exactly 1 undo snapshot for the
 * entire swipe instead of burning 1 slot per pad. */
static void test_drag_paint_single_undo(void)
{
    step_lane_gesture_t g;

    reset();
    memset(&g, 0, sizeof g);
    s_undos = 0;
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 1, 100u, 0, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 1, 1, 120u, 0, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 2, 1, 140u, 0, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 3, 1, 160u, 0, 0, test_undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 0, 180u, 0, 0, test_undo, NULL);
    CHECK(step_lane_on(0, 0, 0) && step_lane_on(0, 0, 1) &&
          step_lane_on(0, 0, 2) && step_lane_on(0, 0, 3),
          "drag-paint placed all 4 pads");
    CHECK(s_undos == 1,
          "4-pad drag-paint swipe pushes exactly 1 undo snapshot");
}

int main(void)
{
    test_steps_from_length_with_lanes();
    test_steps_from_length();
    test_note_scale_quantize();
    test_model_and_pad();
    test_step_lock_knob();
    test_zoom_reflow();
    test_sample_track();
    test_pages();
    test_step_copy_paste();
    test_view_and_draw();
    test_links();
    test_piano();
    test_step_window();
    test_v056_features();
    test_copy_zoomed_out();
    test_sample_page_view_k4();
    test_steps_shrink_no_ghosts();
    test_stale_ctx_track_scale();
    test_steps_max_256_and_zoom_cap();
    test_orphan_glide_cleanup();
    test_paste_sanitize();
    test_mirror_flip_preserves_selection();
    test_len_bar_rate_format();
    test_piano_publish_parity();
    test_step_all_15_knobs_sweep();
    test_drag_paint_single_undo();
    printf("test_ui_step_lane: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
