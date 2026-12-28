/* Unified STEP page, GEN half, headless.
 *
 * - the table-driven 15-knob board: every knob mapped, labels and values from
 *   the seven-parameter matrix, the one dial norm rule, turns through
 *   gen_board_knob();
 * - the SOURCE carousel state machine: focus vs active vs armed, immediate
 *   switch when stopped/Shift, bar-boundary switch while playing;
 * - USER_LOCK (pad tap) survives a SEED change/mutate and frees on unlock;
 * - the SEED knob (0..999, one detent per value, Shift = +-10) and OCT RANGE
 *   (1..4) through the real board;
 * - FILL / Shift+FILL / PATTERN and the five screen-edge keys;
 * - determinism (same seed, same notes), the steps/voices ceiling;
 * - the page draws inside the panel: palette, widget rects and text fit for
 *   every one of the 17 generators, carousel open and closed.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apps/composer/pages/gen_board.h"
#include "seq/gen_unified.h"
#include "seq/lane.h"
#include "apps/composer/pages/gen_board_page.h"
#include "apps/composer/control/step_lane.h"
#include "model/project.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"
#include "ui/ui_fmt.h"

static int checks, fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

static proj_project_t *s_proj;
static proj_pattern_t *s_pat;
static int s_undos;

static void undo(void *user, const proj_pattern_t *pat)
{
    (void)user;
    (void)pat;
    s_undos++;
}

static void reset(void)
{
    s_proj = proj_get();
    proj_init(s_proj);
    s_pat = proj_pattern(s_proj, 0, s_proj->track[0].active);
    step_lane_init();
    gen_board_init();
    step_lane_enter(0, s_pat);
    s_undos = 0;
}

/* Commit a source the way the carousel's immediate click does, with a known
 * seed so the grid is reproducible. */
static void use_source(int source)
{
    proj_project_t *p = proj_get();
    int pidx = p->track[0].active;

    p->track[0].ugen.pad |= 1u;
    gen_board_enter(0);
    (void)seq_ugen_set_source(p, 0, pidx, source, 1);
    if (source != GEN_SRC_STEP) {
        proj_get()->track[0].ugen.seed = 421u;
        (void)seq_ugen_fill(p, 0, pidx);
    }
    gen_board_prepare(0, s_pat, 0);
}

static proj_project_t *P(void) { return proj_get(); }
static seq_ugen_state_t *U(void) { return &P()->track[0].ugen; }
static int pidx(void) { return (int)P()->track[0].active; }
static int src(void) { return gen_board_source(0); }
static int focus(void) { return gen_board_page(0)->focus; }
static void set_focus(int f) { gen_board_page(0)->focus = (uint8_t)f; }
static void set_common(int p, float v)
{
    (void)seq_ugen_set_param_p(P(), 0, pidx(), 7 + p, v);
    gen_board_prepare(0, s_pat, 0);
}

static int note_count(void)
{
    int lane, step, n = 0;
    int steps = (int)s_pat->lanes.steps;

    if (steps > STEP_MAX_STEPS) steps = STEP_MAX_STEPS;
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        for (step = 0; step < steps; step++) {
            const seq_lane_step_t *lc =
                seq_lane_cell_const(&s_pat->lanes, lane, step);
            if (lc && (lc->flags & SEQ_LANE_FLAG_ON)) n++;
        }
    }
    return n;
}

/* One snapshot of the pattern, for the determinism comparisons. */
typedef struct {
    int n;
    uint16_t key[512];
    int pitch[512];
} snap_t;

static void snap(snap_t *s)
{
    int lane, step;
    int steps = (int)s_pat->lanes.steps;

    memset(s, 0, sizeof *s);
    if (steps > STEP_MAX_STEPS) steps = STEP_MAX_STEPS;
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        for (step = 0; step < steps; step++) {
            const seq_lane_step_t *lc =
                seq_lane_cell_const(&s_pat->lanes, lane, step);
            if (!lc || !(lc->flags & SEQ_LANE_FLAG_ON)) continue;
            if (s->n < 512) {
                s->key[s->n] = (uint16_t)((lane << 8) | step);
                s->pitch[s->n] = lc->note;
                s->n++;
            }
        }
    }
}

static int snap_eq(const snap_t *a, const snap_t *b)
{
    int i;

    if (a->n != b->n) return 0;
    for (i = 0; i < a->n; i++) {
        if (a->key[i] != b->key[i] || a->pitch[i] != b->pitch[i]) return 0;
    }
    return 1;
}

/* --------------------------------------------------------------- the board --- */

static void test_board_map(void)
{
    ui_knob_slot_t slots[15];
    int k, mapped = 0;

    reset();
    use_source(GEN_SRC_ANTS);
    memset(slots, 0, sizeof slots);
    CHECK(gen_board_knob_map(0, slots) == 0, "map: builds");
    for (k = 0; k < 15; k++) {
        if (slots[k].mapped) mapped++;
        CHECK(slots[k].norm >= 0.0f && slots[k].norm <= 1.0f,
              "map: every norm is a position in its range");
        if (k == 0) continue;       /* K1 is empty */
        CHECK(slots[k].value[0] != '\0' && strcmp(slots[k].value, "-") != 0,
              "map: every cell has a value");
    }
    /* ROOT is the project's (SETTINGS); K1 is the one empty slot. */
    CHECK(mapped == 14 && !slots[0].mapped,
          "map: only K1 is unused, no page 2");
    CHECK(strcmp(slots[1].label, "SCALE") == 0, "map: K2 SCALE");
    CHECK(strcmp(slots[2].label, "VOICES") == 0, "map: K3 VOICES");
    CHECK(strcmp(slots[3].label, "SEED") == 0, "map: K4 SEED");
    CHECK(strcmp(slots[4].label, "ZOOM") == 0, "map: K5 ZOOM");
    CHECK(strcmp(slots[5].label, "COLONY") == 0,
          "map: K6 is ALGO 1 of the source (ANTS COLONY)");
    CHECK(strcmp(slots[9].label, "STEPS") == 0, "map: K10 STEPS");
    CHECK(strcmp(slots[10].label, "STEP SIZE") == 0,
          "map: K11 is ALGO 5 (ANTS STEP SIZE)");
    CHECK(strcmp(slots[13].label, "OCT RANGE") == 0, "map: K14 OCT RANGE");
    CHECK(strcmp(slots[14].label, "PLAYHEAD") == 0, "map: K15 PLAYHEAD");
    CHECK(strcmp(slots[3].value, "0421") == 0,
          "map: SEED shows the four-digit value");
    CHECK(strcmp(slots[13].value, "2 OCT") == 0,
          "map: OCT RANGE shows its unit");

    /* A second source rewrites the ALGO labels from its own row. */
    use_source(GEN_SRC_EUCLID);
    gen_board_knob_map(0, slots);
    CHECK(strcmp(slots[5].label, "HITS") == 0 &&
          strcmp(slots[6].label, "ROTATE") == 0 &&
          strcmp(slots[12].label, "BAR SHIFT") == 0,
          "map: ALGO labels follow the source's seven-parameter row");
    CHECK(strcmp(slots[1].value, "LOCK") == 0,
          "map: SCALE shows LOCK (to the project scale)");
}

static void test_board_turn(void)
{
    ui_knob_slot_t before[15], after[15];
    int k;

    reset();
    use_source(GEN_SRC_EUCLID);
    set_common(SEQ_UGEN_P_VOICES, 4.0f);   /* room to move up */
    gen_board_knob_map(0, before);

    /* K1 is empty and edits nothing; SCALE flips LOCK/CHROM. */
    CHECK(gen_board_knob(0, 0, 1, 0, s_pat, 0, undo, NULL) == 0,
          "turn: the empty K1 slot is inert");
    CHECK(gen_board_knob(0, 1, 1, 0, s_pat, 0, undo, NULL) == 1 &&
              gen_board_value_int(0, 1) == 1 &&
              proj_get()->track[0].ugen.scale == SEQ_UGEN_SCALE_CHROMATIC,
          "turn: SCALE goes CHROM");
    CHECK(gen_board_knob(0, 1, -1, 0, s_pat, 0, undo, NULL) == 1 &&
              gen_board_value_int(0, 1) == 0,
          "turn: SCALE back to LOCK");
    gen_board_knob_map(0, after);

    /* SEED: 0..999, one detent per value, Shift = +-10, clamped. */
    {
        snap_t sa, sb;

        set_common(SEQ_UGEN_P_SEED, 421.0f);
        snap(&sa);
        CHECK(gen_board_knob(0, 3, 1, 0, s_pat, 0, undo, NULL) == 1 &&
              gen_board_value_int(0, 3) == 422,
              "turn: SEED moves one value per detent");
        snap(&sb);
        CHECK(!snap_eq(&sa, &sb), "turn: a SEED turn restamps the grid");
        CHECK(gen_board_knob(0, 3, 1, 1, s_pat, 0, undo, NULL) == 1 &&
              gen_board_page(0)->free_run == 1 &&
              gen_board_knob(0, 3, 1, 1, s_pat, 0, undo, NULL) == 1 &&
              gen_board_page(0)->free_run == 0,
              "turn: Shift+SEED toggles LOCKED/FREE mode");
        CHECK(gen_board_knob(0, 3, 600, 0, s_pat, 0, undo, NULL) == 1 &&
              gen_board_value_int(0, 3) == SEQ_UGEN_SEED_MAX,
              "turn: SEED clamps at 999");
        CHECK(gen_board_knob(0, 3, -999, 0, s_pat, 0, undo, NULL) == 1 &&
              gen_board_value_int(0, 3) == 0,
              "turn: SEED clamps at 0");
        CHECK(gen_board_knob(0, 3, -1, 0, s_pat, 0, undo, NULL) == 0,
              "turn: SEED at 0 is a dead detent");
    }

    /* OCT RANGE: 1..4 octaves, popup carries the unit. */
    {
        CHECK(gen_board_knob(0, 13, 1, 0, s_pat, 0, undo, NULL) == 1 &&
              gen_board_value_int(0, 13) == 3,
              "turn: OCT RANGE moves one octave");
        CHECK(gen_board_knob(0, 13, 10, 0, s_pat, 0, undo, NULL) == 1 &&
              gen_board_value_int(0, 13) == SEQ_UGEN_OCT_MAX,
              "turn: OCT RANGE clamps at 4");
        CHECK(gen_board_knob(0, 13, 1, 0, s_pat, 0, undo, NULL) == 0,
              "turn: OCT RANGE at 4 is a dead detent");
        CHECK(gen_board_knob(0, 13, -10, 0, s_pat, 0, undo, NULL) == 1 &&
              gen_board_value_int(0, 13) == SEQ_UGEN_OCT_MIN,
              "turn: OCT RANGE clamps at 1");
    }

    /* Discrete, range, percentage and the shared global dials all move. */
    for (k = 0; k < 15; k++) {
        int v0 = gen_board_value_int(0, k);
        float a0 = gen_board_value_algo(0, k >= 10 ? k - 6 : (k >= 5 ? k - 5 : 0));
        int moved;

        /* ZOOM is a view on a generator and the rate is its finest view,
         * so it moves out (coarser), not in. */
        if (k == 0) continue;       /* the empty K1 slot */
        moved = gen_board_knob(0, k, k == 4 ? -1 : 1, 0, s_pat, 0, undo, NULL);
        if (k >= 5 && k <= 8) {
            moved = gen_board_value_algo(0, k - 5) != a0;
        } else if (k >= 10 && k <= 12) {
            moved = gen_board_value_algo(0, k - 6) != a0;
        } else {
            moved = gen_board_value_int(0, k) != v0;
        }
        CHECK(moved, "turn: every mapped knob edits something");
    }

    /* A dead detent at the top of a range must not restamp the grid. */
    {
        int n0, n1;

        gen_board_knob(0, 1, 20, 0, s_pat, 0, undo, NULL);   /* SCALE top */
        n0 = note_count();
        CHECK(gen_board_knob(0, 1, 1, 0, s_pat, 0, undo, NULL) == 0,
              "turn: at the top a detent is a no-op");
        n1 = note_count();
        CHECK(n0 == n1, "turn: a no-op does not restamp");
    }

    /* Zoom and Steps go through the STEP lane store's own setters. */
    {
        int z0 = step_lane_zoom(0);
        int s0 = step_lane_steps(0);

        uint8_t rate0 = s_pat->lanes.zoom;

        CHECK(gen_board_knob(0, 4, -1, 0, s_pat, 0, undo, NULL) == 1,
              "turn: ZOOM zooms the view out");
        CHECK(step_lane_zoom(0) < z0 && s_pat->lanes.zoom == rate0,
              "turn: ZOOM is a view; the track clock (rate) stays");
        CHECK(gen_board_knob(0, 9, 1, 1, s_pat, 0, undo, NULL) == 1,
              "turn: Shift+STEPS pages by 16");
        CHECK(step_lane_steps(0) == s0 + 16, "turn: STEPS pages by 16");
    }
}

/* ------------------------------------------------------------- generation --- */

/* A named switch (CANON INVERT OFF/INV/REV, MATH BIT GATE OFF/LSB/PAR,
 * TIME SCALE 1/2x/1x/2x ...) is a discrete cell for the frame: with knob
 * touch off, the 3-detent wake releases all three detents at once, and a
 * 1:1 knob then jumped from the first name to the last, skipping the
 * middle one. */
static void test_named_switches_discrete(void)
{
    static const int algo_knobs[] = { 5, 6, 7, 8, 10, 11, 12 };
    int src, i, named = 0;

    for (src = 1; src < GEN_SOURCES; src++) {
        reset();
        use_source(src);
        for (i = 0; i < (int)(sizeof algo_knobs / sizeof algo_knobs[0]); i++) {
            const gen_param_t *gp = gen_board_param(src, algo_knobs[i] < 10
                                                    ? algo_knobs[i] - 5
                                                    : algo_knobs[i] - 6);

            if (!gp || !gp->names || gp->nnames < 2) continue;
            named++;
            CHECK(gen_board_knob_discrete(0, algo_knobs[i]),
                  "GEN: a named switch is a discrete cell");
        }
    }
    CHECK(named > 5, "GEN: the sources have named switches");
}

static void test_generation(void)
{
    snap_t a, b, c;
    int lane, step, bad = 0;

    reset();
    use_source(GEN_SRC_MARKOV);
    snap(&a);
    CHECK(a.n > 0, "gen: a source fills the grid");
    gen_board_fill(0, s_pat, 0, GEN_FILL_COMMIT, undo, NULL);
    snap(&b);
    CHECK(snap_eq(&a, &b), "gen: same source and seed restamp identically");
    set_common(SEQ_UGEN_P_SEED, 907.0f);
    snap(&c);
    CHECK(!snap_eq(&a, &c), "gen: a new SEED restamps a different pattern");
    set_common(SEQ_UGEN_P_SEED, 421.0f);
    snap(&b);
    CHECK(snap_eq(&a, &b), "gen: back to the old SEED restores the pattern");

    /* All notes on the scale and inside the MIDI range. */
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        for (step = 0; step < (int)s_pat->lanes.steps; step++) {
            const seq_lane_step_t *lc =
                seq_lane_cell_const(&s_pat->lanes, lane, step);
            if (!lc || !(lc->flags & SEQ_LANE_FLAG_ON)) continue;
            if (lc->note > 127) bad++;
        }
    }
    CHECK(bad == 0, "gen: every pitch is in range");
}

/* The control side grew a generator track's clip: gen_board_refill fills
 * again in the UI and the STEP view follows; on a STEP track it does nothing. */
static void test_refill(void)
{
    snap_t a, b;
    int lane, step;

    reset();
    use_source(GEN_SRC_MARKOV);
    snap(&a);
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
        for (step = 0; step < (int)s_pat->lanes.steps; step++) {
            seq_lane_step_t *c = seq_lane_cell(&s_pat->lanes, lane, step);
            if (c) c->flags = 0u;
        }
    CHECK(gen_board_refill(0, s_pat, 0) == 1, "refill: a generator track refills");
    snap(&b);
    CHECK(snap_eq(&a, &b), "refill: the same source and seed restamp the grid");
    use_source(GEN_SRC_STEP);
    CHECK(gen_board_refill(0, s_pat, 0) == 0, "refill: a STEP track is left alone");
}

static void test_ceiling(void)
{
    int lane, step, bad = 0;

    reset();
    use_source(GEN_SRC_ANTS);
    set_common(SEQ_UGEN_P_VOICES, 2.0f);
    CHECK(gen_board_knob(0, 9, -8, 0, s_pat, 0, undo, NULL) == 1,
          "ceiling: the STEPS knob shrinks the page");
    CHECK(step_lane_steps(0) == 8, "ceiling: STEPS stored on the page");
    gen_board_fill(0, s_pat, 0, GEN_FILL_COMMIT, undo, NULL);
    for (lane = 0; lane < GEN_LANES; lane++) {
        for (step = 0; step < step_lane_steps(0); step++) {
            if (lane >= 2 && step_lane_on(0, lane, step)) bad++;
        }
    }
    CHECK(bad == 0, "ceiling: no hit above the VOICES ceiling");

    reset();
    use_source(GEN_SRC_EUCLID);
    gen_board_knob(0, 9, -8, 0, s_pat, 0, undo, NULL);
    gen_board_fill(0, s_pat, 0, GEN_FILL_COMMIT, undo, NULL);
    bad = 0;
    for (lane = 0; lane < GEN_LANES; lane++) {
        for (step = 8; step < SEQ_LANE_STEPS; step++) {
            const seq_lane_step_t *lc =
                seq_lane_cell_const(&s_pat->lanes, lane, step);
            if (lc && (lc->flags & SEQ_LANE_FLAG_ON)) bad++;
        }
    }
    CHECK(bad == 0, "ceiling: no hit past STEPS");
}

static void test_user_lock(void)
{
    int i, note = -1;

    reset();
    use_source(GEN_SRC_EUCLID);
    /* Lock an empty cell with a note of our own, then change SEED three times. */
    CHECK(gen_board_pad(0, 7, 3, s_pat, 0, undo, NULL) == 1,
          "pad: a tap sets USER_LOCK");
    CHECK(gen_board_user_locked(0, 7, 3) == 1, "pad: flag is readable");
    {
        step_lane_cell_t *c = step_lane_cell(0, 7, 3);

        CHECK(c && c->on, "pad: locking an empty cell stamps the brush note");
        note = c ? c->v[STEP_PARAM_NOTE] : -1;
    }
    for (i = 0; i < 3; i++)
        (void)gen_board_knob(0, 3, -(i + 1), 0, s_pat, 0, undo, NULL);
    {
        step_lane_cell_t *c = step_lane_cell(0, 7, 3);

        CHECK(c && c->on && c->v[STEP_PARAM_NOTE] == note,
              "pad: a new SEED skips a locked cell");
    }
    CHECK(gen_board_pad(0, 7, 3, s_pat, 0, undo, NULL) == 0,
          "pad: a second tap releases the lock");
    CHECK(gen_board_user_locked(0, 7, 3) == 0, "pad: flag cleared");

    /* Locked cells are patch-style protected from MUTATE too. */
    reset();
    use_source(GEN_SRC_MARKOV);
    gen_board_pad(0, 0, 0, s_pat, 0, undo, NULL);
    {
        step_lane_cell_t *c = step_lane_cell(0, 0, 0);
        int n = c ? c->v[STEP_PARAM_NOTE] : -1;

        gen_board_fill(0, s_pat, 0, GEN_FILL_MUTATE, undo, NULL);
        CHECK(c && c->on && c->v[STEP_PARAM_NOTE] == n,
              "mutate: skips a locked cell");
    }
}

/* --------------------------------------------------------------- carousel --- */

static void test_carousel(void)
{
    int ticks;

    reset();
    /* A fresh track opens on the carousel; choosing the already-active STEP
     * marks the choice without touching data. */
    CHECK(gen_board_carousel_open() == 1,
          "carousel: a fresh track opens on the chooser");
    set_focus(GEN_SRC_STEP);
    CHECK(gen_board_carousel_click(0, 0, 0, s_pat, 0, undo, NULL) == 0 &&
          !gen_board_carousel_open() && gen_board_source(0) == GEN_SRC_STEP,
          "carousel: clicking STEP commits the manual board");
    CHECK((U()->pad & 1u) != 0, "carousel: the STEP choice is persisted");
    use_source(GEN_SRC_EUCLID);
    set_focus(GEN_SRC_EUCLID);

    CHECK(gen_board_carousel_toggle(0) == 1, "carousel: Shift+PREV opens it");
    CHECK(gen_board_carousel_open() == 1, "carousel: open state readable");
    gen_board_carousel_turn(1);
    CHECK(focus() == GEN_SRC_LIFE, "carousel: focus slides right");
    gen_board_carousel_turn(-3);
    CHECK(focus() == GEN_SRC_CONDUCTOR, "carousel: focus wraps backwards");
    CHECK(src() == GEN_SRC_EUCLID,
          "carousel: turning the encoder never changes the active source");

    /* Stopped: a click commits at once. */
    set_focus(GEN_SRC_ARP);
    CHECK(gen_board_carousel_click(0, 0, 0, s_pat, 0, undo, NULL) == 2,
          "carousel: click while stopped commits immediately");
    CHECK(src() == GEN_SRC_ARP, "carousel: source switched");
    CHECK(!gen_board_carousel_open() && gen_board_armed(0) == -1,
          "carousel: commit closes the carousel and clears the arm");
    CHECK(note_count() > 0, "carousel: the commit fills the grid");

    /* Reboot / re-enter: the persisted choice opens the board directly. */
    gen_board_init();
    gen_board_enter(0);
    CHECK(!gen_board_carousel_open(),
          "carousel: a chosen track opens its board, not the chooser");
    CHECK(gen_board_carousel_toggle(0) == 1,
          "carousel: Shift+PREV brings the chooser back");
    CHECK(gen_board_carousel_toggle(0) == 0,
          "carousel: Shift+PREV again closes it without a change");

    /* Playing: the click arms, the switch waits for the bar boundary. */
    ticks = step_zoom_ticks(step_lane_zoom(0));
    (void)gen_board_service(0, (uint32_t)(5 * ticks), 1, s_pat, 0, undo, NULL);
    CHECK(gen_board_carousel_toggle(0) == 1, "carousel: reopen");
    set_focus(GEN_SRC_MATHSEQ);
    CHECK(gen_board_carousel_click(0, 1, 0, s_pat, 0, undo, NULL) == 1,
          "carousel: click while playing arms");
    CHECK(src() == GEN_SRC_ARP, "carousel: active stays while armed");
    CHECK(gen_board_armed(0) == GEN_SRC_MATHSEQ, "carousel: ARMED readable");
    CHECK(gen_board_service(0, (uint32_t)(5 * ticks), 1, s_pat, 0, undo,
                            NULL) == -1,
          "carousel: mid-page the armed switch waits");
    CHECK(src() == GEN_SRC_ARP, "carousel: still the old source");
    CHECK(gen_board_service(0, (uint32_t)(16 * ticks), 1, s_pat, 0, undo,
                            NULL) == GEN_SRC_MATHSEQ,
          "carousel: the next 16-step boundary switches");
    CHECK(gen_board_armed(0) == -1, "carousel: arm cleared after the switch");

    /* Shift+click while playing is immediate. */
    set_focus(GEN_SRC_SHIFT);
    CHECK(gen_board_carousel_click(0, 1, 1, s_pat, 0, undo, NULL) == 2 &&
          src() == GEN_SRC_SHIFT,
          "carousel: Shift+click switches immediately while playing");

    /* Clicking the active source cancels a pending arm. */
    U()->armed = (uint8_t)(GEN_SRC_LSYS);
    set_focus(src());
    CHECK(gen_board_carousel_click(0, 1, 0, s_pat, 0, undo, NULL) == 0 &&
          gen_board_armed(0) == -1,
          "carousel: click on the active source cancels");

    /* Switching to STEP just disengages and keeps the notes. */
    {
        int n = note_count();

        set_focus(GEN_SRC_STEP);
        CHECK(gen_board_carousel_click(0, 0, 0, s_pat, 0, undo, NULL) == 2,
              "carousel: STEP is a source too");
        CHECK(src() == GEN_SRC_STEP && !gen_board_active(0),
              "carousel: STEP disengages the generator");
        CHECK(note_count() == n, "carousel: STEP keeps the generated notes");
    }
}

/* The carousel is per track: entering a chosen track shows its board even
 * while another track still waits on the chooser, and a fresh track opens
 * on the chooser even after another track chose. */
static void test_carousel_per_track(void)
{
    gen_page_view_t v;

    reset();
    P()->track[1].ugen.pad |= 1u;           /* track 2 chose (loaded) */
    gen_board_enter(0);
    CHECK(gen_board_carousel_open() == 1,
          "carousel/track: fresh track 1 opens the chooser");
    gen_board_enter(1);
    CHECK(gen_board_carousel_open() == 0,
          "carousel/track: chosen track 2 opens its board");
    gen_board_view(&v, 1, 0, 0, 0, -1);
    CHECK(v.car_open == 0, "carousel/track: track 2's view shows the board");

    gen_board_enter(0);
    set_focus(GEN_SRC_STEP);
    CHECK(gen_board_carousel_click(0, 0, 0, s_pat, 0, undo, NULL) == 0 &&
          !gen_board_carousel_open(), "carousel/track: track 1 chooses STEP");
    gen_board_enter(2);
    CHECK(gen_board_carousel_open() == 1,
          "carousel/track: fresh track 3 still opens the chooser");
    gen_board_view(&v, 2, 0, 0, 0, -1);
    CHECK(v.car_open == 1, "carousel/track: track 3's view shows the chooser");
    gen_board_carousel_turn(2);
    CHECK(gen_board_page(2)->focus == 2 && gen_board_page(0)->focus == 0,
          "carousel/track: the turn moves only this track's focus");
    CHECK(gen_board_carousel_toggle(2) == 0 && !gen_board_carousel_open(),
          "carousel/track: closing track 3's chooser");
    gen_board_enter(0);
}

/* The data rule: a different generator's fill happens once, at the switch
 * boundary, and never again while it stays selected. */
static uint32_t lane_sig(void)
{
    uint32_t h = 2166136261u;
    int lane, step;

    for (lane = 0; lane < STEP_LANES; lane++) {
        for (step = 0; step < STEP_PAGE_STEPS; step++) {
            const step_lane_cell_t *c = step_lane_cell(0, lane, step);

            if (!c) continue;
            h = (h ^ (uint32_t)c->on) * 16777619u;
            h = (h ^ (uint32_t)c->v[STEP_PARAM_NOTE]) * 16777619u;
            h = (h ^ (uint32_t)c->v[STEP_PARAM_VEL]) * 16777619u;
            h = (h ^ (uint32_t)c->v[STEP_PARAM_RATCH]) * 16777619u;
        }
    }
    return h;
}

static void test_generation_once(void)
{
    step_lane_gesture_t g;
    uint32_t before, after;
    int ticks;
    snap_t a, b;

    reset();
    memset(&g, 0, sizeof g);
    /* Manual cells the user owns. */
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 1, 100u, 0, 0, undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 0, 0, 150u, 0, 0, undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 5, 1, 200u, 0, 0, undo, NULL);
    (void)step_lane_pad(&g, 0, s_pat, 0, 5, 0, 250u, 0, 0, undo, NULL);
    before = lane_sig();
    ticks = step_zoom_ticks(step_lane_zoom(0));

    /* Arm a different generator mid-loop: nothing is wiped yet. */
    gen_board_page(0)->car_open = 1;
    set_focus(GEN_SRC_ARP);
    CHECK(gen_board_carousel_click(0, 1, 0, s_pat, 0, undo, NULL) == 1,
          "once: playing click arms the different generator");
    CHECK(lane_sig() == before, "once: the grid is untouched while armed");
    CHECK(gen_board_service(0, (uint32_t)(5 * ticks), 1, s_pat, 0, undo,
                            NULL) == -1,
          "once: mid-page nothing is generated");
    CHECK(lane_sig() == before, "once: still untouched mid-page");

    /* The switch boundary applies exactly one fill. */
    CHECK(gen_board_service(0, (uint32_t)(16 * ticks), 1, s_pat, 0, undo,
                            NULL) == GEN_SRC_ARP,
          "once: the 16-step boundary commits the new generator");
    after = lane_sig();
    CHECK(after != before, "once: the unlocked cells were regenerated");
    snap(&a);

    /* Later loop wraps leave the selected generator's data identical. */
    CHECK(gen_board_service(0, (uint32_t)(15 * ticks), 1, s_pat, 0, undo,
                            NULL) == -1,
          "once: a later loop has no switch to apply");
    CHECK(gen_board_service(0, 0u, 1, s_pat, 0, undo, NULL) == -1,
          "once: the loop wrap itself does not regenerate");
    CHECK(lane_sig() == after, "once: the grid is identical after the wrap");
    snap(&b);
    CHECK(snap_eq(&a, &b), "once: notes are identical after the wrap");

    /* Re-committing the same generator changes nothing. */
    gen_board_page(0)->car_open = 1;
    set_focus(GEN_SRC_ARP);
    CHECK(gen_board_carousel_click(0, 0, 0, s_pat, 0, undo, NULL) == 0,
          "once: re-committing the same generator is a no-op");
    CHECK(lane_sig() == after, "once: re-commit keeps the data");

    /* Back to STEP: generation stops, data stays. */
    gen_board_page(0)->car_open = 1;
    set_focus(GEN_SRC_STEP);
    CHECK(gen_board_carousel_click(0, 0, 0, s_pat, 0, undo, NULL) == 2 &&
          gen_board_source(0) == GEN_SRC_STEP,
          "once: STEP is chosen again");
    CHECK(lane_sig() == after, "once: switching to STEP keeps the data");

    /* Bar-crossing handoff on a 32-step pattern when a frame spike skips
     * exact col 16 (15 -> 17), plus FREE-run advancing only on loop wrap,
     * plus stop/restart hygiene and non-focused track service. */
    reset();
    use_source(GEN_SRC_EUCLID);
    (void)seq_ugen_set_steps(P(), 0, pidx(), 32);
    gen_board_prepare(0, s_pat, 0);
    ticks = (int)seq_lane_zoom_ticks((int)s_pat->lanes.zoom);
    gen_board_page(0)->car_open = 1;
    set_focus(GEN_SRC_ARP);
    CHECK(gen_board_carousel_click(0, 1, 0, s_pat, 0, undo, NULL) == 1,
          "service/bar: armed ARP on 32-step pattern");
    CHECK(gen_board_service(0, (uint32_t)(15 * ticks), 1, s_pat, 0, undo,
                            NULL) == -1,
          "service/bar: step 15 waits for bar boundary");
    CHECK(gen_board_service(0, (uint32_t)(17 * ticks), 1, s_pat, 0, undo,
                            NULL) == GEN_SRC_ARP &&
          gen_board_source(0) == GEN_SRC_ARP && gen_board_armed(0) == -1,
          "service/bar: jumping 15 -> 17 across bar boundary still commits");

    /* FREE-run ignores mid-pattern bar crossing, fires on loop wrap even when
     * step 0 is skipped (31 -> 33). */
    (void)gen_board_service(0, 0u, 0, NULL, 0, NULL, NULL);
    gen_board_page(0)->free_run = 1;
    {
        uint32_t seed0 = U()->seed;

        (void)gen_board_service(0, (uint32_t)(15 * ticks), 1, s_pat, 0, undo,
                                NULL);
        CHECK(gen_board_service(0, (uint32_t)(17 * ticks), 1, s_pat, 0, undo,
                                NULL) == -1 && U()->seed == seed0,
              "service/free: mid-pattern bar crossing does not advance seed");
        (void)gen_board_service(0, (uint32_t)(31 * ticks), 1, s_pat, 0, undo,
                                NULL);
        CHECK(gen_board_service(0, (uint32_t)(33 * ticks), 1, s_pat, 0, undo,
                                NULL) == GEN_SRC_ARP &&
              U()->seed == (seed0 + 1u) % (SEQ_UGEN_SEED_MAX + 1u),
              "service/free: loop wrap 31 -> 33 advances seed");
    }

    /* Stop resets service tracking so restarting mid-bar does not spuriously
     * commit an armed switch. */
    gen_board_page(0)->free_run = 0;
    gen_board_page(0)->car_open = 1;
    set_focus(GEN_SRC_LIFE);
    (void)gen_board_carousel_click(0, 1, 0, s_pat, 0, undo, NULL);
    (void)gen_board_service(0, (uint32_t)(12 * ticks), 1, s_pat, 0, undo, NULL);
    CHECK(gen_board_service(0, 0u, 0, NULL, 0, NULL, NULL) == -1,
          "service/stop: stopped service resets position");
    CHECK(gen_board_service(0, (uint32_t)(5 * ticks), 1, s_pat, 0, undo,
                            NULL) == -1 &&
          gen_board_armed(0) == GEN_SRC_LIFE,
          "service/stop: restart at step 5 does not falsely wrap/commit");

    /* Non-focused track (track 2, never step_lane_enter'd) commits armed
     * switch using its own pat->lanes.steps. */
    {
        proj_pattern_t *pat1 = proj_pattern(P(), 1, P()->track[1].active);

        (void)seq_ugen_set_steps(P(), 1, (int)P()->track[1].active, 32);
        (void)seq_ugen_set_source(P(), 1, (int)P()->track[1].active,
                                  GEN_SRC_EUCLID, 0);
        CHECK(gen_board_service(1, (uint32_t)(15 * ticks), 1, pat1, 0, undo,
                                NULL) == -1,
              "service/track2: step 15 waits on unfocused 32-step track");
        CHECK(gen_board_service(1, (uint32_t)(17 * ticks), 1, pat1, 0, undo,
                                NULL) == GEN_SRC_EUCLID &&
              gen_board_source(1) == GEN_SRC_EUCLID,
              "service/track2: unfocused track commits across bar boundary");
    }
}

static void test_step_actions(void)
{
    snap_t a, b;

    /* STEP: RANDOMIZE writes the active page deterministically. */
    reset();
    (void)gen_board_step_randomize_seeded(0, s_pat, 0, 0, 777u, undo, NULL);
    snap(&a);
    CHECK(a.n > 0, "step: randomize places notes");
    reset();
    (void)gen_board_step_randomize_seeded(0, s_pat, 0, 0, 777u, undo, NULL);
    snap(&b);
    CHECK(snap_eq(&a, &b), "step: randomize is deterministic");

    /* Locked steps stay put. */
    reset();
    (void)step_lane_tap(0, s_pat, 0, 0, 0);
    {
        step_lane_cell_t *c = step_lane_cell(0, 0, 0);
        int note = c ? c->v[STEP_PARAM_NOTE] : -1;

        CHECK(c && c->on, "step: seeded a cell for the lock test");
        if (c) c->lock = (uint16_t)(1u << STEP_PARAM_NOTE);
        (void)gen_board_step_randomize_seeded(0, s_pat, 0, 0, 777u, undo,
                                              NULL);
        CHECK(c && c->on && c->v[STEP_PARAM_NOTE] == note,
              "step: randomize skips a locked step");
    }

    /* STEP: MUTATE preserves multi-step note lengths (no legacy 32 cap). */
    reset();
    {
        int step, mut_n, bad_len = 0, bad_pat = 0;

        for (step = 0; step < 16; step++) {
            step_lane_cell_t *c = step_lane_cell(0, 0, step);

            (void)step_lane_tap(0, s_pat, 0, step, 0);
            if (c) c->v[STEP_PARAM_LEN] = (step & 1) ? 8192 : 512;
        }
        step_lane_gen_commit(0, s_pat, 0);
        mut_n = gen_board_step_mutate(0, s_pat, 0, 0, 12345u, undo, NULL);
        CHECK(mut_n >= 1, "step/mutate: mutates unlocked multi-step notes");
        for (step = 0; step < 16; step++) {
            const step_lane_cell_t *c = step_lane_cell(0, 0, step);
            const seq_lane_step_t *lc =
                seq_lane_cell_const(&s_pat->lanes, 0, step);
            int lo = (step & 1) ? 7168 : 448;
            int hi = (step & 1) ? 8192 : 576;

            if (!c || c->v[STEP_PARAM_LEN] < lo || c->v[STEP_PARAM_LEN] > hi)
                bad_len++;
            if (!lc || seq_lane_length_32(lc) != (int)c->v[STEP_PARAM_LEN])
                bad_pat++;
        }
        CHECK(bad_len == 0 && bad_pat == 0,
              "step/mutate: 1-bar and 16-bar notes stay near their length");
    }

    /* STEP: RANDOMIZE clears selection (no stale OFF cells in sel_mask) and
     * initializes sample track slots from the brush (1..64, never 0). */
    reset();
    {
        step_lane_gesture_t g;
        int lane, step, stale_sel = 0, bad_slot = 0, placed;

        memset(&g, 0, sizeof g);
        for (step = 0; step < 6; step++) {
            (void)step_lane_tap(0, s_pat, 0, step, 1);
            (void)step_lane_pad(&g, 0, s_pat, 0, step, 1,
                                (uint32_t)(100 + step * 50), 1, 1, undo, NULL);
            (void)step_lane_pad(&g, 0, s_pat, 0, step, 0,
                                (uint32_t)(120 + step * 50), 1, 1, undo, NULL);
        }
        CHECK(step_lane_sel_count(0) > 0,
              "step/rand: multi-selection active before randomize");
        step_lane_set_sample_brush(0, 7);
        placed = gen_board_step_randomize_seeded(0, s_pat, 0, 1, 9001u, undo,
                                                 NULL);
        CHECK(placed > 0, "step/rand: sample randomize places steps");
        CHECK(step_lane_sel_count(0) == 0,
              "step/rand: selection cleared after randomize");
        for (lane = 0; lane < GEN_LANES; lane++) {
            for (step = 0; step < STEP_PAGE_STEPS; step++) {
                const step_lane_cell_t *c = step_lane_cell(0, lane, step);
                const seq_lane_step_t *lc =
                    seq_lane_cell_const(&s_pat->lanes, lane, step);

                if (step_lane_is_selected(0, lane, step) && (!c || !c->on))
                    stale_sel++;
                if (c && c->on) {
                    if (c->v[STEP_PARAM_GLIDE] != 7 || !lc || lc->glide != 6u)
                        bad_slot++;
                }
            }
        }
        CHECK(stale_sel == 0,
              "step/rand: no OFF cells left selected in sel_mask");
        CHECK(bad_slot == 0,
              "step/rand: sample steps use brush slot (7 -> glide 6)");
    }

    /* GEN: PATTERN keeps the SCALE flag, changes the source and the seed. */
    reset();
    use_source(GEN_SRC_EUCLID);
    {
        int scale = (int)U()->scale;
        int seed0 = (int)U()->seed;

        gen_board_fill(0, s_pat, 0, GEN_FILL_RANDOMIZE, undo, NULL);
        CHECK((int)U()->scale == scale,
              "randomize: keeps the track's SCALE");
        CHECK(src() >= 1 && src() < GEN_SOURCES,
              "randomize: stays on a generator");
        CHECK((int)U()->seed >= 0 && (int)U()->seed <= SEQ_UGEN_SEED_MAX,
              "randomize: the fresh seed is a knob value 0..999");
        CHECK((int)U()->seed != seed0, "randomize: the seed actually changes");
        CHECK(note_count() > 0, "randomize: the patch fills the grid");
    }
}

/* --------------------------------------------------------------------- draw --- */

static void draw_once(const gen_page_view_t *v, const char *name)
{
    static ui_dl_t dl;
    static uint8_t fb[UI_FB_H][UI_FB_W][3];
    const ui_theme_t *t = ui_theme_bigtype();
    const char *err = NULL;
    const char *dir = getenv("GEN_SHOTS_DIR");

    ui_dl_init(&dl);
    gen_board_page_draw(&dl, t, v);
    CHECK(ui_backend_soft_validate_widget_rects(&dl, &err),
          "draw: widget rects");
    if (err) printf("  %s: %s\n", name, err);
    err = NULL;
    CHECK(ui_backend_soft_validate_text_fit(&dl, &err), "draw: text fit");
    if (err) printf("  %s: %s\n", name, err);
    err = NULL;
    CHECK(ui_backend_soft_validate_bt_gaps(&dl, &err), "draw: text gaps");
    if (err) printf("  %s: %s\n", name, err);
    memset(fb, 0, sizeof fb);
    ui_backend_soft_render(&dl, fb);
    err = NULL;
    CHECK(ui_backend_soft_validate_palette(fb, t, &err), "draw: palette");
    if (err) printf("  %s: %s\n", name, err);
    if (dir && dir[0]) {
        char path[256];

        ui_snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
        (void)ui_backend_soft_write_ppm(fb, path);
    }
}

static void test_draw(void)
{
    gen_page_view_t v;
    int src;

    for (src = GEN_SRC_STEP; src < GEN_SOURCES; src++) {
        char name[48];

        reset();
        use_source(src);
        gen_board_view(&v, 0, 0, 0, 0, src % GEN_PARAM_COUNT);
        ui_snprintf(v.context, sizeof v.context, "T01 GEN %02d %s", src,
                    gen_board_source_abbr(src));
        ui_snprintf(name, sizeof name, "gen_board_%02d", src);
        draw_once(&v, name);
    }

    /* Carousel open, armed and playing. */
    reset();
    use_source(GEN_SRC_EUCLID);
    {
        gen_board_page(0)->car_open = 1;
        set_focus(GEN_SRC_PHYSICS);
        U()->armed = (uint8_t)GEN_SRC_LIFE;
        gen_board_view(&v, 0, 0, 0, 1, 3);
        ui_snprintf(v.context, sizeof v.context, "T01 GEN 07 EUCL");
        draw_once(&v, "gen_carousel_open");
        CHECK(v.source == GEN_SRC_EUCLID && v.armed == GEN_SRC_LIFE &&
              v.focus == GEN_SRC_PHYSICS,
              "draw: view carries source, armed and focus");
        CHECK(v.play_col >= -1 && v.play_col < 16, "draw: play column in page");
    }

    /* Every value shape at its extremes still fits: run the whole matrix
     * twice, at min and at max. */
    for (src = 1; src < GEN_SOURCES; src++) {
        int i;

        reset();
        use_source(src);
        for (i = 0; i < GEN_PARAMS; i++) {
            const gen_param_t *p = gen_board_param(src, i);

            if (!p) continue;
            U()->algo[i] = p->min;
        }
        U()->scale = SEQ_UGEN_SCALE_LOCK;
        gen_board_view(&v, 0, 0, 0, 0, -1);
        draw_once(&v, "gen_min");
        for (i = 0; i < GEN_PARAMS; i++) {
            const gen_param_t *p = gen_board_param(src, i);

            if (!p) continue;
            U()->algo[i] = p->max;
        }
        U()->scale = SEQ_UGEN_SCALE_CHROMATIC;
        gen_board_view(&v, 0, 0, 0, 0, -1);
        draw_once(&v, "gen_max");
    }
}

/* The mini-bar sits above bt_footer (which clears y 220..240 after the page
 * draws) and K1, unmapped on every GEN board, is a blank tile with no dial.
 * Swept over all 15 knobs, plain and Shift, both directions. */
static void test_draw_bar_k1(void)
{
    static ui_dl_t dl;
    const ui_theme_t *t = ui_theme_bigtype();
    gen_page_view_t v;
    int knob, sh, dir, i;
    int bar_low = 0, strips_bad = 0, k1_mapped = 0, k1_hl = 0, bars = 0, runs = 0;

    reset();
    use_source(GEN_SRC_EUCLID);
    for (knob = 0; knob < GEN_PARAM_COUNT; knob++) {
        for (sh = 0; sh < 2; sh++) {
            for (dir = -1; dir <= 1; dir += 2) {
                int mapped = 0, strips = 0;

                (void)gen_board_knob(0, knob, dir, sh, s_pat, 0, undo, NULL);
                gen_board_prepare(0, s_pat, 0);
                gen_board_view(&v, 0, 0, (uint32_t)(3 * 24), 1, knob);
                if (v.mapped[0]) k1_mapped++;
                if (knob == 0 && v.active != 0xFF) k1_hl++;
                for (i = 0; i < GEN_PARAM_COUNT; i++) mapped += v.mapped[i];
                ui_dl_init(&dl);
                gen_board_page_draw(&dl, t, &v);
                for (i = 0; i < dl.count; i++) {
                    const gfx_cmd_t *c = &dl.commands[i];

                    if (c->type == GFX_CMD_STRIP && c->data.strip.count > 0 &&
                        c->data.strip.xy[1] >= 48 && c->data.strip.xy[1] <= 212) {
                        strips++;
                        if (c->data.strip.xy[0] < 68 &&
                            c->data.strip.xy[1] < 105)
                            strips_bad++;
                    }
                    if (c->type == GFX_CMD_RECT && c->role == UI_ROLE_INK &&
                        c->data.rect.x0 == 6 && c->data.rect.y0 == 50)
                        k1_hl++;
                    if (c->type == GFX_CMD_RECT && c->data.rect.y0 >= 213 &&
                        c->data.rect.y0 < 220 && c->role != UI_ROLE_PAPER) {
                        bars++;
                        if (c->data.rect.y1 >= 220) bar_low++;
                    }
                }
                /* Split dial arcs emit 1 strip at full scale (norm=1) or 2 otherwise;
                 * unmapped tiles (K1) emit 0 strips (checked via xy below). */
                if (strips < mapped || strips > 2 * mapped) strips_bad++;
                runs++;
            }
        }
    }
    CHECK(runs == 60, "bar/k1: 15 knobs x Shift x both directions swept");
    CHECK(bars > 0 && bar_low == 0,
          "bar/k1: every mini-bar rect ends above bt_footer (y < 220)");
    CHECK(k1_mapped == 0 && k1_hl == 0,
          "bar/k1: K1 stays unmapped and unhighlighted on the GEN board");
    CHECK(strips_bad == 0, "bar/k1: only mapped tiles draw a dial (K1 blank)");
}

int main(void)
{
    test_board_map();
    test_board_turn();
    test_named_switches_discrete();
    test_generation();
    test_refill();
    test_ceiling();
    test_user_lock();
    test_carousel();
    test_carousel_per_track();
    test_generation_once();
    test_step_actions();
    test_draw();
    test_draw_bar_k1();

    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
