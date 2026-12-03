/* RANDOMIZE / MUTATE engine: one page-wide walk over the active 3x5 dial
 * board, plus the four pages whose content is not a set of engine values
 * (STEP, AUTOM, MOD pins, FX safety).  See randomize_engine.h. */

#include "randomize_engine.h"

#include <math.h>
#include <string.h>

#include "mapping.h"
#include "model/autom.h"
#include "model/project.h"
#include "gen_board.h"
#include "seq/mod/mod.h"
#include "step_lane.h"
#include "ui_fxpage.h"
#include "ui_sound.h"

/* Defined in ui_sound_env.c; the RAND/RANDOM cell's own engine randomizer. */
void ui_sound_env_random_step(ui_ctx_t *c, int delta);

#define RAND_CELLS 15

typedef struct {
    float lo[RAND_CELLS];   /* allowed normalised target range */
    float hi[RAND_CELLS];
} cell_lim_t;

/* ------------------------------------------------------------- the RNG --- */

static uint32_t rng_next(uint32_t *s)
{
    uint32_t x = *s ? *s : 0x6D2B79F5u;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x ? x : 0x6D2B79F5u;
    return *s;
}

static float rng_unit(uint32_t *s)
{
    return (float)(rng_next(s) >> 8) * (1.0f / 16777216.0f);
}

static int round_i(float v)
{
    return (int)(v >= 0.0f ? v + 0.5f : v - 0.5f);
}

static float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int clampi(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* --------------------------------------------------------- the safety --- */

static void limits_reset(cell_lim_t *l)
{
    for (int i = 0; i < RAND_CELLS; i++) {
        l->lo[i] = 0.0f;
        l->hi[i] = 1.0f;
    }
}

static int label_is(const char *label, const char *want)
{
    return label && strcmp(label, want) == 0;
}

static int label_has_word(const char *label, const char *word)
{
    size_t n;

    if (!label || !word) return 0;
    n = strlen(word);
    while (*label) {
        if (strncmp(label, word, n) == 0) return 1;
        label++;
    }
    return 0;
}

/* FILTER: keep the resonant and feedback stages in musical territory.  The
 * DSP clamps for safety on its own; these are the musical caps the page's
 * randomizer promises (no self-oscillating scream, no comb runaway). */
static void limits_filter(const ui_knob_slot_t slots[RAND_CELLS], cell_lim_t *l)
{
    for (int i = 0; i < RAND_CELLS; i++) {
        const char *s = slots[i].label;

        if (label_is(s, "RES") || label_is(s, "AP RES")) l->hi[i] = 0.80f;
        else if (label_is(s, "DECAY")) { l->lo[i] = 0.10f; l->hi[i] = 0.90f; }
        else if (label_is(s, "DRIVE") || label_is(s, "COMB MIX"))
            l->hi[i] = 0.85f;
        else if (label_is(s, "PM")) l->hi[i] = 0.70f;
    }
}

/* FX: a delay feedback above 75 % can build forever; the rest of the board's
 * declared ranges are already safe. */
static void limits_fx(const ui_knob_slot_t slots[RAND_CELLS], cell_lim_t *l)
{
    for (int i = 0; i < RAND_CELLS; i++) {
        if (label_has_word(slots[i].label, "FDBK")) l->hi[i] = 0.75f;
    }
}

/* SOUND: never draw an amp/layer level into silence.  The engine tables let
 * a level reach zero; a musical random patch keeps a quarter of the range. */
static void limits_sound(const ui_knob_slot_t slots[RAND_CELLS], cell_lim_t *l)
{
    for (int i = 0; i < RAND_CELLS; i++) {
        const char *s = slots[i].label;

        if (label_has_word(s, "LEVEL") || label_is(s, "BODY") ||
            label_is(s, "CLICK") || label_is(s, "NOISE"))
            l->lo[i] = 0.25f;
    }
}

/* ------------------------------------------------------------ the walk --- */

static int cell_eligible(const ui_knob_slot_t *s)
{
    return s->mapped && (s->flags & UI_CELL_NO_RAND) == 0u &&
           s->kind != UI_CELL_ACTION && s->max > s->min;
}

static float cell_norm_per_detent(const ui_knob_slot_t *s)
{
    float span = s->max - s->min;

    if (!(span > 0.0f)) return 1.0f;
    if (s->kind == UI_CELL_DISCRETE) return 1.0f / span;
    if (s->step > 0.0f) return s->step / span;
    return 1.0f / 256.0f;
}

static int apply_cell(ui_ctx_t *c, int knob, const ui_knob_slot_t *s,
                      int mutate, const cell_lim_t *lim, uint32_t *rng,
                      const ui_rand_ops_t *ops)
{
    float span = s->max - s->min;
    float npd = cell_norm_per_detent(s);
    float cur = clampf(s->norm, 0.0f, 1.0f);
    float lo = clampf(lim->lo[knob], 0.0f, 1.0f);
    float hi = clampf(lim->hi[knob], 0.0f, 1.0f);
    int detents = 0;

    if (hi < lo) hi = lo;

    if (s->kind == UI_CELL_DISCRETE) {
        int nsteps = (int)(span + 0.5f);
        int raw_min = round_i(s->min);
        int raw_max = round_i(s->max);
        int cur_i = round_i(s->min + cur * span);
        int target;

        if (nsteps < 1) return 0;
        if (mutate) {
            int dir = (rng_next(rng) & 1u) ? 1 : -1;

            target = clampi(cur_i + dir, raw_min, raw_max);
        } else {
            int lo_i = round_i(s->min + lo * span);
            int hi_i = round_i(s->min + hi * span);

            if (hi_i <= lo_i) {
                target = lo_i;
            } else {
                target = lo_i + (int)(rng_next(rng) %
                                      (uint32_t)(hi_i - lo_i + 1));
            }
            if (target == cur_i)
                target = lo_i + ((cur_i - lo_i + 1) % (hi_i - lo_i + 1));
        }
        detents = target - cur_i;
        if (detents == 0) return 0;
    } else {
        float target;
        float delta;

        if (mutate) {
            /* 10..20 % of the declared range, either way. */
            float mag = 0.10f + 0.10f * rng_unit(rng);

            delta = (rng_next(rng) & 1u) ? mag : -mag;
            target = cur + delta;
            if (cur <= hi && target > hi) target = hi;
            if (cur >= lo && target < lo) target = lo;
            target = clampf(target, 0.0f, 1.0f);
            if (fabsf(target - cur) < npd * 0.5f) {
                target = clampf(cur + (delta >= 0.0f ? npd : -npd),
                                0.0f, 1.0f);
                if (cur <= hi && target > hi) target = hi;
                if (cur >= lo && target < lo) target = lo;
            }
        } else {
            target = (hi > lo) ? lo + (hi - lo) * rng_unit(rng) : lo;
            /* A draw that lands inside the current detent is not a change:
             * step one detent towards the other end. */
            if (fabsf(target - cur) < npd * 0.5f && hi > lo) {
                float step = (rng_next(rng) & 1u) ? npd : -npd;

                target = clampf(cur + step, 0.0f, 1.0f);
                if (cur <= hi && target > hi) target = hi;
                if (cur >= lo && target < lo) target = lo;
            }
        }
        delta = (target - cur) / npd;
        detents = round_i(delta);
        if (detents == 0) detents = (delta >= 0.0f) ? 1 : -1;
    }
    if (detents > 4096) detents = 4096;
    if (detents < -4096) detents = -4096;
    if (!ops || !ops->turn) return 0;
    return ops->turn(c, knob, detents, 0) > 0;
}

static int apply_board(ui_ctx_t *c, int mutate, const cell_lim_t *lim,
                       uint32_t *rng, const ui_rand_ops_t *ops,
                       ui_rand_undo_t kind, int track)
{
    ui_knob_slot_t slots[RAND_CELLS];
    int eligible[RAND_CELLS];
    int n = 0, changed = 0;

    if (!ops || !ops->map || !ops->turn) return 0;
    ui_knob_slot_init15(slots);
    (void)ops->map(c, 0, slots);
    for (int k = 0; k < RAND_CELLS; k++) {
        if (cell_eligible(&slots[k])) eligible[n++] = k;
    }
    if (n == 0) return 0;
    if (kind == UI_RAND_UNDO_TRACK && ops->undo_track)
        ops->undo_track(ops->user, track, 0u, mutate ? "MUTATE" : "RANDOMIZE");
    else if (kind == UI_RAND_UNDO_GLOBAL && ops->undo_global)
        ops->undo_global(ops->user, 0u, mutate ? "MUTATE" : "RANDOMIZE");
    for (int i = 0; i < n; i++) {
        int k = eligible[i];

        changed += apply_cell(c, k, &slots[k], mutate, lim, rng, ops);
    }
    return changed > 0;
}

/* ------------------------------------------------------- the SOUND page --- */

static int has_action_cell(const ui_knob_slot_t slots[RAND_CELLS], int *which)
{
    for (int k = 0; k < RAND_CELLS; k++) {
        if (slots[k].mapped && slots[k].kind == UI_CELL_ACTION) {
            *which = k;
            return 1;
        }
    }
    return 0;
}

static int page_sound(ui_ctx_t *c, int mutate, uint32_t *rng,
                      const ui_rand_ops_t *ops, ui_rand_undo_t *undo)
{
    ui_knob_slot_t slots[RAND_CELLS];
    cell_lim_t lim;
    proj_track_t *pt = c && c->p ? proj_track(c->p, c->track) : NULL;
    int is_drum = pt ? composer_is_drum_track((int)pt->type) : 0;
    int action = -1;

    if (!c || c->page <= 0) return 0;      /* START: the engine carousel */
    limits_reset(&lim);
    ui_knob_slot_init15(slots);
    if (!ops || !ops->map || !ops->turn) return 0;
    (void)ops->map(c, 0, slots);

    if (!mutate && !is_drum && has_action_cell(slots, &action)) {
        /* The page shows the engine's own randomizer (FM RANDOM, WT SEED,
         * ...).  Reuse it: one press runs that one action, with the engine's
         * musical bounds and its own deterministic seed.  A drum page stays
         * page-scoped instead (board cells only), because its
         * MODEL must never change and its RAND draws a whole patch. */
        *undo = UI_RAND_UNDO_TRACK;
        if (ops->undo_track) ops->undo_track(ops->user, c->track, 0u,
                                             "RANDOMIZE");
        (void)ops->turn(c, action, 1, 0);
        return 1;
    }

    limits_sound(slots, &lim);
    *undo = UI_RAND_UNDO_TRACK;
    return apply_board(c, mutate, &lim, rng, ops, *undo, c->track);
}

/* ------------------------------------------------------ the FILTER page --- */

static int page_filter(ui_ctx_t *c, int mutate, uint32_t *rng,
                       const ui_rand_ops_t *ops, ui_rand_undo_t *undo)
{
    ui_knob_slot_t slots[RAND_CELLS];
    cell_lim_t lim;

    limits_reset(&lim);
    ui_knob_slot_init15(slots);
    if (!ops || !ops->map || !ops->turn) return 0;
    (void)ops->map(c, 0, slots);
    limits_filter(slots, &lim);
    *undo = UI_RAND_UNDO_TRACK;
    return apply_board(c, mutate, &lim, rng, ops, *undo, c->track);
}

/* --------------------------------------------------------- the MIX page --- */

static int page_mix(ui_ctx_t *c, int mutate, uint32_t *rng,
                    const ui_rand_ops_t *ops, ui_rand_undo_t *undo)
{
    cell_lim_t lim;

    /* The MIX board exposes exactly SEND A, SEND B and PAN of the selected
     * track.  LEVEL, MUTE and SOLO are not cells, so they can never move. */
    limits_reset(&lim);
    *undo = UI_RAND_UNDO_TRACK;
    return apply_board(c, mutate, &lim, rng, ops, *undo, c->track);
}

/* --------------------------------------------------------- the FX page --- */

static int page_fx(ui_ctx_t *c, int mutate, uint32_t *rng,
                   const ui_rand_ops_t *ops, ui_rand_undo_t *undo)
{
    ui_knob_slot_t slots[RAND_CELLS];
    cell_lim_t lim;
    int board = ui_fxpage_active_board();

    if (ui_fxpage_level() != 2 || board <= UI_FX_BOARD_NONE) return 0;
    limits_reset(&lim);
    ui_knob_slot_init15(slots);
    if (!ops || !ops->map || !ops->turn) return 0;
    (void)ops->map(c, 0, slots);
    limits_fx(slots, &lim);
    if (board == UI_FX_BOARD_REVERB || board == UI_FX_BOARD_DELAY)
        *undo = UI_RAND_UNDO_GLOBAL;
    else
        *undo = UI_RAND_UNDO_TRACK;
    return apply_board(c, mutate, &lim, rng, ops, *undo, c->track);
}

/* ------------------------------------------------- the pattern pages --- */

static proj_pattern_t *active_pattern_of(ui_ctx_t *c, int track)
{
    proj_track_t *pt = c && c->p ? proj_track(c->p, track) : NULL;

    if (!pt) return NULL;
    return proj_pattern(c->p, track, (int)pt->active);
}

static int page_step(ui_ctx_t *c, int mutate, uint32_t seed,
                     const ui_rand_ops_t *ops, ui_rand_undo_t *undo)
{
    proj_pattern_t *pat = active_pattern_of(c, c->track);
    proj_track_t *pt = c && c->p ? proj_track(c->p, c->track) : NULL;
    int is_sample;

    if (!pat || !pt) return 0;
    is_sample = composer_is_sample_track((int)pt->type);
    if (gen_board_active(c->track)) {
        int n;

        *undo = UI_RAND_UNDO_PATTERN;
        if (ops->undo_track) ops->undo_track(ops->user, c->track, 0u,
                                             mutate ? "MUTATE" : "RANDOMIZE");
        if (ops->undo_pat) ops->undo_pat(ops->user, c->track, 0u,
                                         mutate ? "MUTATE" : "RANDOMIZE");
        /* RANDOMIZE seeds the draw from the press counter (0..999, the
         * range the SEED knob shows); the core then picks its own fresh
         * seed in the same range, a generator and bounded algo values while
         * Root and Scale stay.  MUTATE leaves the seed to next_seed(), which
         * advances it by one, so a press perturbs from a fresh key. */
        if (!mutate)
            pt->ugen.seed = seed % ((uint32_t)SEQ_UGEN_SEED_MAX + 1u);
        n = gen_board_fill(c->track, pat, is_sample,
                           mutate ? GEN_FILL_MUTATE : GEN_FILL_RANDOMIZE,
                           NULL, NULL);
        return n > 0;
    }
    if (mutate) {
        int movable = gen_board_step_mutable(c->track, c->step_first);

        if (movable <= 0) return 0;
        *undo = UI_RAND_UNDO_PATTERN;
        if (ops->undo_pat) ops->undo_pat(ops->user, c->track, 0u, "MUTATE");
        return gen_board_step_mutate(c->track, pat, c->step_first, is_sample, seed,
                                     NULL, NULL) > 0;
    }
    *undo = UI_RAND_UNDO_PATTERN;
    if (ops->undo_pat) ops->undo_pat(ops->user, c->track, 0u, "RANDOMIZE");
    return gen_board_step_randomize_seeded(c->track, pat, c->step_first, is_sample,
                                           seed, NULL, NULL) > 0;
}

static int page_autom(ui_ctx_t *c, int mutate, int lane, uint32_t seed,
                      const ui_rand_ops_t *ops, ui_rand_undo_t *undo)
{
    proj_pattern_t *pat = active_pattern_of(c, c->track);
    proj_lane_t *ln;

    if (!pat || pat->length == 0u) return 0;
    if (lane < 0 || lane >= PROJ_LANES) return 0;
    ln = proj_lane_get(pat, lane);
    if (!ln || !ln->used) return 0;
    if (mutate) {
        uint32_t rng = seed ? seed : 0x9E3779B9u;
        int changed = 0;

        if (ln->count == 0u) return 0;
        *undo = UI_RAND_UNDO_PATTERN;
        if (ops->undo_pat) ops->undo_pat(ops->user, c->track, 0u, "MUTATE");
        for (int i = 0; i < (int)ln->count; i++) {
            float mag = 0.10f + 0.10f * rng_unit(&rng);
            float v = ln->ev[i].value;

            v += (rng_next(&rng) & 1u) ? mag : -mag;
            ln->ev[i].value = clampf(v, 0.0f, 1.0f);
            changed++;
        }
        return changed > 0;
    }
    /* A new musical shape in the same destination, drawn from the seed. */
    *undo = UI_RAND_UNDO_PATTERN;
    if (ops->undo_pat) ops->undo_pat(ops->user, c->track, 0u, "RANDOMIZE");
    return autom_generate(ln, pat->length, 1, 0.15f, 0.85f,
                          (int)(seed % 6u), seed) > 0;
}

/* ----------------------------------------------------- the MOD pins --- */

static int randomize_pins_with_ops(int track, int mutate, uint32_t seed,
                                   const ui_rand_ops_t *ops)
{
    mod_pin_t pins[MOD_PINS_PER_TRACK];
    uint32_t rng = seed ? seed : 0x9E3779B9u;
    int n, changed = 0;

    if (mod_pins_copy(track, pins) != 0) return 0;
    n = 0;
    for (int i = 0; i < MOD_PINS_PER_TRACK; i++)
        if (mod_pin_used(&pins[i])) n++;
    if (n == 0) return 0;
    for (int i = 0; i < MOD_PINS_PER_TRACK; i++) {
        int depth, rc;

        if (!mod_pin_used(&pins[i])) continue;
        if (mutate) {
            int mag = 10 + (int)(rng_next(&rng) % 11u);

            depth = (int)pins[i].depth +
                    ((rng_next(&rng) & 1u) ? mag : -mag);
        } else {
            depth = -60 + (int)(rng_next(&rng) % 121u);
        }
        depth = clampi(depth, -100, 100);
        /* Same source, same destination: only the depth moves. */
        if (ops && ops->mod_pin_set)
            rc = ops->mod_pin_set(track, i, pins[i].src, pins[i].dest, depth);
        else
            rc = mod_pin_set(track, i, pins[i].src, pins[i].dest, depth);
        if (rc >= 0) changed++;
    }
    return changed;
}

/* ------------------------------------------------------------ the entry --- */

int ui_randomize_apply(ui_ctx_t *c, ui_rand_page_t page, int mutate,
                       int track, int lane, uint32_t seed,
                       const ui_rand_ops_t *ops, ui_rand_undo_t *undo_kind)
{
    uint32_t rng = seed ? seed : 0x9E3779B9u;
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    int ok = 0;

    if (undo_kind) *undo_kind = UI_RAND_UNDO_NONE;
    if (!c || !ops) return 0;
    if (track < 0 || track >= PROJ_TRACKS) track = c->track;
    if (track < 0 || track >= PROJ_TRACKS) return 0;
    if (c->track != track) return 0;

    switch (page) {
    case UI_RAND_PAGE_SOUND:
        ok = page_sound(c, mutate, &rng, ops, &undo);
        break;
    case UI_RAND_PAGE_FILTER:
        ok = page_filter(c, mutate, &rng, ops, &undo);
        break;
    case UI_RAND_PAGE_MIX:
        ok = page_mix(c, mutate, &rng, ops, &undo);
        break;
    case UI_RAND_PAGE_FX:
        ok = page_fx(c, mutate, &rng, ops, &undo);
        break;
    case UI_RAND_PAGE_STEP:
        ok = page_step(c, mutate, seed, ops, &undo);
        break;
    case UI_RAND_PAGE_AUTOM:
        ok = page_autom(c, mutate, lane, seed, ops, &undo);
        break;
    case UI_RAND_PAGE_MOD: {
        cell_lim_t lim;

        limits_reset(&lim);
        undo = UI_RAND_UNDO_TRACK;
        ok = apply_board(c, mutate, &lim, &rng, ops, undo, c->track);
        break;
    }
    case UI_RAND_PAGE_MOD_MATRIX: {
        mod_pin_t pins[MOD_PINS_PER_TRACK];
        int any = 0;

        /* The matrix page edits EXISTING pins only: no pin is created or
         * deleted, and a matrix with no pins is a no-op. */
        if (mod_pins_copy(track, pins) != 0) return 0;
        for (int i = 0; i < MOD_PINS_PER_TRACK; i++)
            if (mod_pin_used(&pins[i])) any = 1;
        if (!any) return 0;
        undo = UI_RAND_UNDO_TRACK;
        if (ops->undo_track)
            ops->undo_track(ops->user, track, 0u,
                            mutate ? "MUTATE" : "RANDOMIZE");
        ok = randomize_pins_with_ops(track, mutate, seed, ops) > 0;
        break;
    }
    case UI_RAND_PAGE_SETTINGS:
    case UI_RAND_PAGE_SESSION:
    case UI_RAND_PAGE_PROJECT:
    case UI_RAND_PAGE_NONE:
    default:
        return 0;
    }
    if (!ok) return 0;
    if (undo_kind) *undo_kind = undo;
    return 1;
}
