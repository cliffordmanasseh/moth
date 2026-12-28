/* Unified STEP page, GEN half: source state, the fifteen-knob board, the
 * SOURCE carousel, the hardware actions and the USER_LOCK pads.
 *
 * The generator side is the unified core (seq/gen_unified.h): the
 * per-track state (source, armed, scale, voices, SEED, OCT RANGE,
 * the seven Algo values) lives in proj_track_t.ugen and the filled grid in
 * proj_pattern_t.lanes.  This file owns only the page: carousel focus, the
 * board's formatting and turn rules, FOLLOW, and keeping the STEP page's UI
 * cell view synchronized with the authoritative proj_pattern_t.lanes store.
 *
 * Plain C11, no libplay, no allocation: the app hands in the active pattern
 * and an undo hook.
 */

#include "gen_board.h"

#include <string.h>

#include "seq/gen_unified.h"
#include "seq/lane.h"
#include "step_lane.h"
#include "ui/fonts.h"
#include "ui/ui_fmt.h"

#if defined(__arm__)
#define GEN_SDRAM __attribute__((section(".project_bss"), aligned(16)))
#else
#define GEN_SDRAM
#endif

static gen_page_t s_page[PROJ_TRACKS] GEN_SDRAM;
static uint8_t s_ready;
/* The track the STEP page last entered: the carousel's open state and focus
 * are that track's (a fresh track opens on the chooser, a chosen one on its
 * board), so the track-less carousel calls read its page. */
static uint8_t s_cur;

/* ------------------------------------------------------------------ misc --- */

static int clamp_i(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static int clamp_track(int track)
{
    return (track < 0 || track >= PROJ_TRACKS) ? 0 : track;
}

/* The ALGO knob at a physical knob index, or -1. */
static int knob_algo(int knob)
{
    if (knob >= 5 && knob <= 8) return knob - 5;
    if (knob >= 10 && knob <= 12) return knob - 6;
    return -1;
}

static const seq_ugen_state_t *ugen(int track)
{
    return seq_ugen_state(proj_get(), clamp_track(track));
}

/* The pattern index the page shows, or the track's active one. */
static int pat_index(int track, const proj_pattern_t *pat)
{
    proj_project_t *p = proj_get();
    int t = clamp_track(track);
    int i;

    if (!p) return 0;
    for (i = 0; i < PROJ_PATTERNS; i++) {
        if (pat && &p->track[t].pattern[i] == pat) return i;
    }
    return (int)p->track[t].active;
}

/* ----------------------------------------------------------------- state --- */

void gen_board_init(void)
{
    int t;

    for (t = 0; t < PROJ_TRACKS; t++) {
        const seq_ugen_state_t *u = seq_ugen_state(proj_get(), t);

        memset(&s_page[t], 0, sizeof s_page[t]);
        s_page[t].dirty = 1;
        s_page[t].last_page = -1;
        s_page[t].last_rel = -1;
        /* pad bit 0 is the persisted "a source has been chosen" flag.  A
         * fresh track opens on the carousel; a saved choice opens the board
         * directly. */
        s_page[t].chosen = (uint8_t)((u && (u->pad & 1u)) ? 1 : 0);
        s_page[t].car_open = (uint8_t)(s_page[t].chosen ? 0 : 1);
        s_page[t].car_auto = s_page[t].car_open;
    }
    s_cur = 0;
    s_ready = 1;
}

gen_page_t *gen_board_page(int track)
{
    int t = clamp_track(track);

    if (!s_ready) gen_board_init();
    return &s_page[t];
}

void gen_board_enter(int track)
{
    gen_page_t *g = gen_board_page(track);
    const seq_ugen_state_t *u = seq_ugen_state(proj_get(), clamp_track(track));

    s_cur = (uint8_t)clamp_track(track);
    if (u) g->chosen = (uint8_t)((u->pad & 1u) ? 1 : 0);
    if (g->chosen && g->car_auto) {
        g->car_open = 0;
        g->car_auto = 0;
    }
}

int gen_board_source(int track)
{
    int s = seq_ugen_source(proj_get(), clamp_track(track));

    return s < 0 ? 0 : s;
}

int gen_board_active(int track)
{
    return gen_board_source(track) > 0;
}

int gen_board_armed(int track)
{
    int a = seq_ugen_armed(proj_get(), clamp_track(track));

    return (a < 0 || a >= (int)SEQ_UGEN_NO_ARM) ? -1 : a;
}

int gen_board_user_locked(int track, int lane, int step)
{
    int t = clamp_track(track);
    int pidx = pat_index(t, NULL);

    return seq_ugen_get_lock(proj_get(), t, pidx, lane, step) != 0;
}

/* The common knob values.  Scale/voices/seed/oct range come from the
 * project state; zoom, steps and playhead are the page's step settings. */
int gen_board_value_int(int track, int knob)
{
    const seq_ugen_state_t *u = ugen(track);
    int t = clamp_track(track);

    if (!u) return 0;
    switch (knob) {
    case 0:  return 0;      /* K1 is empty: the root is the project's */
    case 1:  return u->scale == SEQ_UGEN_SCALE_CHROMATIC ? 1 : 0;
    case 2:  return (int)u->voices;
    case 3:  return (int)u->seed;
    case 4:  return step_lane_zoom(t);
    case 9:  return step_lane_steps(t);
    case 13: return (int)u->oct_range;
    case 14: return step_lane_playhead(t);
    default: return 0;
    }
}

float gen_board_value_algo(int track, int wheel)
{
    const seq_ugen_state_t *u = ugen(track);

    if (!u || wheel < 0 || wheel >= GEN_PARAMS) return 0.0f;
    return u->algo[wheel];
}

/* The board's stepped selectors: SEED (0..999) and OCT RANGE (1..4) move
 * exactly one value per detent and have no meaningful pot position, so the
 * knob pickup jumps at the first detent instead of reading as a dead knob.
 * A source's named switches (INVERT OFF/INV/REV, BIT GATE ...) are discrete
 * cells too: the frame's switch stepping keeps the knob's 3-detent wake
 * from jumping past the middle name. */
int gen_board_knob_discrete(int track, int knob)
{
    const seq_ugen_state_t *u;
    const gen_param_t *gp;
    int ai;

    if (!gen_board_active(track)) return 0;
    if (knob == 3 || knob == 13) return 1;
    ai = knob_algo(knob);
    u = ugen(track);
    if (ai < 0 || !u) return 0;
    gp = gen_board_param((int)u->source, ai);
    return gp && gp->names && gp->nnames >= 2;
}

/* -------------------------------------------------------------- formatting --- */

/* The prototype's fractional pair: Logistic CHAOS R (250..400) and INIT X
 * (5..95) are stored in hundredths and print as 2.50..4.00 / 0.05..0.95. */
static int fractional_pair(const gen_param_t *p)
{
    return p && p->kind == GEN_P_I8 &&
           ((p->min >= 100.0f && p->max <= 400.0f) ||
            (p->min == 5.0f && p->max == 95.0f));
}

static void fmt_hundredths(float v, char *out, size_t cap)
{
    int neg = v < 0.0f;
    int t = (int)((neg ? -v : v) + 0.5f);

    if (t == 0) neg = 0;
    ui_snprintf(out, cap, "%s%d.%02d", neg ? "-" : "", t / 100, t % 100);
}

static void gen_board_format(int track, int knob, char *out, size_t cap)
{
    const seq_ugen_state_t *u = ugen(track);
    int t = clamp_track(track);
    int ai = knob_algo(knob);

    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!u) {
        ui_snprintf(out, cap, "--");
        return;
    }
    if (ai >= 0) {
        const gen_param_t *p = gen_board_param((int)u->source, ai);
        float v = u->algo[ai];
        int iv = (int)(v + (v >= 0.0f ? 0.5f : -0.5f));

        if (!p) {
            ui_snprintf(out, cap, "--");
        } else if (p->kind == GEN_P_ENUM) {
            iv = clamp_i(iv, 0, (int)p->nnames - 1);
            ui_snprintf(out, cap, "%s",
                        (p->names && p->names[iv]) ? p->names[iv] : "?");
        } else if (p->kind == GEN_P_PCT) {
            ui_snprintf(out, cap, "%d%%", clamp_i(iv, 0, 100));
        } else if (p->kind == GEN_P_SEMI) {
            ui_snprintf(out, cap, "%+dST", iv);
        } else if (p->kind == GEN_P_OCT) {
            ui_snprintf(out, cap, "%+dOCT", iv);
        } else if (p->kind == GEN_P_STEPS) {
            ui_snprintf(out, cap, "%dST", iv);
        } else if (p->kind == GEN_P_BARS) {
            ui_snprintf(out, cap, "%dB", iv);
        } else if (fractional_pair(p)) {
            fmt_hundredths(v, out, cap);
        } else {
            ui_snprintf(out, cap, "%d", iv);
        }
        return;
    }
    switch (knob) {
    case 0: ui_snprintf(out, cap, "-"); break;
    case 1: ui_snprintf(out, cap, "%s",
                        u->scale == SEQ_UGEN_SCALE_CHROMATIC ? "CHROM" : "LOCK");
        break;
    case 2: ui_snprintf(out, cap, "%d", (int)u->voices); break;
    case 3: {
        const gen_page_t *g = &s_page[t];
        if (g->free_run)
            ui_snprintf(out, cap, "%04d F", (int)u->seed);
        else
            ui_snprintf(out, cap, "%04d", (int)u->seed);
        break;
    }
    case 4: ui_snprintf(out, cap, "%s", step_zoom_name(step_lane_zoom(t)));
        break;
    case 9: ui_snprintf(out, cap, "%dST", step_lane_steps(t)); break;
    case 13:
        if (u->len_var > 0u)
            ui_snprintf(out, cap, "%dO %u%%", (int)u->oct_range,
                        (unsigned)u->len_var);
        else
            ui_snprintf(out, cap, "%d OCT", (int)u->oct_range);
        break;
    case 14: ui_snprintf(out, cap, "%s",
                         gen_board_playhead_name(step_lane_playhead(t)));
        break;
    default: ui_snprintf(out, cap, "--"); break;
    }
}

/* A 59 px tile holds this much BT_9 ink; the core's 4-char short name is the
 * fallback, so no label can ever touch its neighbour. */
#define GEN_LABEL_MAX_W 56

static const char *knob_label(int track, int knob)
{
    const seq_ugen_state_t *u = ugen(track);
    int ai = knob_algo(knob);

    if (ai >= 0) {
        const gen_param_t *p = gen_board_param((int)u->source, ai);

        if (!p) return "ALGO";
        if (gfx_text_w(UI_FONT_BT_9, p->label) <= GEN_LABEL_MAX_W)
            return p->label;
        return p->short_label;
    }
    switch (knob) {
    case 0:  return "-";
    case 1:  return "SCALE";
    case 2:  return "VOICES";
    case 3:  return "SEED";
    case 4:  return "ZOOM";
    case 9:  return "STEPS";
    case 13: return "OCT RANGE";
    case 14: return "PLAYHEAD";
    default: return "-";
    }
}

int gen_board_knob_map(int track, ui_knob_slot_t out[GEN_PARAM_COUNT])
{
    const seq_ugen_state_t *u = ugen(track);
    int t = clamp_track(track);
    int knob;

    if (!out || !u) return -1;
    for (knob = 0; knob < GEN_PARAM_COUNT; knob++) {
        char val[12];
        int ai = knob_algo(knob);
        float raw, lo, hi;

        gen_board_format(t, knob, val, sizeof val);
        if (ai >= 0) {
            raw = u->algo[ai];
            if (u->source == GEN_SRC_STEP) {
                raw = 0.0f;
                lo = 0.0f;
                hi = 1.0f;
            } else {
                const gen_param_t *p = gen_board_param((int)u->source, ai);

                lo = p ? p->min : 0.0f;
                hi = p ? p->max : 1.0f;
            }
        } else {
            switch (knob) {
            case 0:  raw = 0.0f; lo = 0.0f; hi = 1.0f; break;
            case 1:  raw = u->scale == SEQ_UGEN_SCALE_CHROMATIC ? 1.0f : 0.0f;
                lo = 0.0f; hi = 1.0f; break;
            case 2:  raw = u->voices; lo = 1.0f; hi = 8.0f; break;
            case 3:  raw = (float)u->seed; lo = 0.0f;
                hi = (float)SEQ_UGEN_SEED_MAX; break;
            case 4:  raw = (float)step_lane_zoom(t); lo = 0.0f;
                hi = (float)(step_zoom_count() - 1); break;
            case 9:  raw = (float)step_lane_steps(t); lo = 1.0f;
                hi = (float)STEP_MAX_STEPS; break;
            case 13: raw = (float)u->oct_range; lo = (float)SEQ_UGEN_OCT_MIN;
                hi = (float)SEQ_UGEN_OCT_MAX; break;
            default: raw = (float)step_lane_playhead(t); lo = 0.0f;
                hi = (float)(SEQ_PH_COUNT - 1); break;
            }
        }
        ui_knob_slot_set_range(&out[knob], knob_label(t, knob), val,
                               raw, lo, hi, knob);
        /* K1 is empty: one project root, set in SETTINGS. */
        if (knob == 0 && ai < 0) out[knob].mapped = 0;
    }
    return 0;
}

/* --------------------------------------------------------------- the link --- */

/* Keep the page's step settings and the core's lane block in step. */
static void sync_page_params(int track, proj_pattern_t *pat, int is_sample)
{
    int t = clamp_track(track);

    if (!pat) return;
    if (pat->lanes.steps >= 1 && step_lane_steps(t) != (int)pat->lanes.steps)
        step_lane_set_steps(t, pat, (int)pat->lanes.steps);
    if (pat->lanes.playhead < SEQ_PH_COUNT &&
        step_lane_playhead(t) != (int)pat->lanes.playhead)
        (void)step_lane_set(t, pat, STEP_PARAM_PLAYHEAD,
                            (int)pat->lanes.playhead, is_sample);
}

/* ZOOM is a view (step_lane.h): the lane block's rate is never derived
 * from it.  Writing it here made a ZOOM turn change the playback speed. */
static void sync_lane_zoom(int track, proj_pattern_t *pat)
{
    (void)track;
    (void)pat;
}

/* The core fills proj_pattern_t.lanes directly.  Synchronise the STEP page's
 * UI cell view from proj_pattern_t.lanes, skipping any USER_LOCK cell the
 * user stamped on the page (it is not the generator's to move). */
static void sync_ui_from_lanes(int track, proj_pattern_t *pat, int is_sample)
{
    int t = clamp_track(track);
    int steps, lane, step;
    int any_on = 0;

    if (!pat) return;
    sync_page_params(t, pat, is_sample);
    steps = clamp_i((int)pat->lanes.steps, 1, SEQ_UGEN_MAX_STEPS);
    for (lane = 0; lane < GEN_LANES; lane++) {
        for (step = 0; step < steps; step++) {
            const seq_lane_step_t *lc = seq_lane_cell_const(&pat->lanes, lane, step);
            step_lane_cell_t *c = step_lane_cell(t, lane, step);

            if (!lc || !c) continue;
            if ((lc->flags & SEQ_LANE_FLAG_LOCKED) && c->on &&
                (c->lock & STEP_LANE_USER_LOCK)) {
                any_on = 1;
                continue;
            }
            memset(c, 0, sizeof *c);
            if (lc->flags & SEQ_LANE_FLAG_ON) {
                c->on = 1;
                any_on = 1;
            }
            if (lc->flags & SEQ_LANE_FLAG_LOCKED)
                c->lock |= STEP_LANE_USER_LOCK;
            c->v[STEP_PARAM_NOTE] = lc->note;
            c->v[STEP_PARAM_VEL] = lc->velocity ? lc->velocity : 100;
            c->v[STEP_PARAM_LEN] = (int16_t)seq_lane_length_32(lc);
            c->v[STEP_PARAM_GLIDE] = (lc->flags & SEQ_LANE_FLAG_SAMPLE)
                ? clamp_i((int)lc->glide + 1, 1, 64)
                : lc->glide;
            c->v[STEP_PARAM_RATCH] = (int16_t)seq_lane_ratchet_count(lc);
            c->v[STEP_PARAM_RSLOPE] = lc->rslope;
            c->v[STEP_PARAM_RPITCH] = lc->rpitch;
            c->v[STEP_PARAM_RRATE] = (int16_t)seq_lane_ratchet_rate(lc);
            c->v[STEP_PARAM_NUDGE] = lc->nudge;
            c->v[STEP_PARAM_CHANCE] = lc->chance;
            c->v[STEP_PARAM_ACTION] = (int16_t)seq_lane_action(lc);
        }
        for (step = steps; step < STEP_MAX_STEPS; step++) {
            step_lane_cell_t *c = step_lane_cell(t, lane, step);
            if (c) {
                c->on = 0;
                c->lock = 0;
            }
        }
    }
    if (any_on) pat->used = 1;
    s_page[t].dirty = 0;
}

void gen_board_prepare(int track, proj_pattern_t *pat, int is_sample)
{
    int t = clamp_track(track);

    if (!gen_board_active(t)) return;
    if (s_page[t].dirty && pat) sync_ui_from_lanes(t, pat, is_sample);
}

/* ------------------------------------------------------------- the knob --- */

/* One detent on a core parameter: integer steps for every kind, with the
 * coarse (Shift) step carrying the same 10 % rule the rest of the UI uses. */
static float turn_value(const gen_param_t *p, float v, int detents, int shift)
{
    float lo = p->min, hi = p->max, step = 1.0f;

    switch (p->kind) {
    case GEN_P_PCT:   step = shift ? 10.0f : 1.0f; break;
    case GEN_P_SEMI:  step = shift ? 5.0f : 1.0f; break;
    case GEN_P_STEPS: step = shift ? 4.0f : 1.0f; break;
    case GEN_P_BARS:  step = shift ? 2.0f : 1.0f; break;
    case GEN_P_I8: {
        float span = hi - lo;

        step = 1.0f;
        if (shift && span > 10.0f) step = (float)(int)(span / 10.0f + 0.5f);
        if (step < 1.0f) step = 1.0f;
        break;
    }
    default:
        break;
    }
    v += (float)detents * step;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return (float)(int)(v + (v >= 0.0f ? 0.5f : -0.5f));
}

int gen_board_knob(int track, int knob, int detents, int shift,
                   proj_pattern_t *pat, int is_sample,
                   void (*undo)(void *user, const proj_pattern_t *pat),
                   void *user)
{
    const seq_ugen_state_t *u = ugen(track);
    proj_project_t *p = proj_get();
    int t = clamp_track(track);
    int pidx = pat_index(t, pat);
    int ai = knob_algo(knob);
    int changed = 0;

    if (detents == 0 || !u || !p || knob < 0 || knob >= GEN_PARAM_COUNT)
        return 0;
    if (u->source == GEN_SRC_STEP) return 0;

    if (ai >= 0) {
        const gen_param_t *gp = gen_board_param((int)u->source, ai);
        float v;

        if (!gp) return 0;
        v = turn_value(gp, u->algo[ai], detents, shift);
        if (v != u->algo[ai]) {
            if (undo) undo(user, pat);
            (void)seq_ugen_set_param_p(p, t, pidx, ai, v);
            changed = 1;
        }
    } else {
        switch (knob) {
        case 0:
            /* K1 is empty: the root is the project's (SETTINGS). */
            break;
        case 1: {
            /* SCALE: lock to the project scale, or play chromatic. */
            int cur = u->scale == SEQ_UGEN_SCALE_CHROMATIC ? 1 : 0;
            int nv = clamp_i(cur + detents, 0, 1);

            if (nv != cur) {
                if (undo) undo(user, pat);
                (void)seq_ugen_set_param_p(
                    p, t, pidx, SEQ_UGEN_P_SCALE + 7,
                    (float)(nv ? SEQ_UGEN_SCALE_CHROMATIC
                               : SEQ_UGEN_SCALE_LOCK));
                changed = 1;
            }
            break;
        }
        case 2: {
            int nv = clamp_i((int)u->voices + detents, 1, 8);

            if (nv != (int)u->voices) {
                if (undo) undo(user, pat);
                (void)seq_ugen_set_param_p(p, t, pidx,
                                           SEQ_UGEN_P_VOICES + 7, (float)nv);
                changed = 1;
            }
            break;
        }
        case 3: {
            /* The SEED knob: plain turn adjusts seed 0..999; Shift + SEED
             * toggles LOCKED (L) vs FREE running (F) per-cycle generation. */
            if (shift) {
                gen_page_t *g = gen_board_page(t);
                g->free_run = (uint8_t)!g->free_run;
                return 1;
            }
            int before = (int)u->seed;
            int nv = clamp_i(before + detents, 0, SEQ_UGEN_SEED_MAX);

            if (nv != before) {
                if (undo) undo(user, pat);
                (void)seq_ugen_set_param_p(p, t, pidx,
                                           SEQ_UGEN_P_SEED + 7, (float)nv);
                changed = 1;
            }
            break;
        }
        case 13: {
            if (shift) {
                int before = (int)u->len_var;
                int nv = clamp_i(before + detents * 5, 0, 100);

                if (nv != before) {
                    seq_ugen_state_t *mut = (t >= 0 && t < PROJ_TRACKS)
                                                ? &p->track[t].ugen : NULL;

                    if (mut) {
                        if (undo) undo(user, pat);
                        mut->len_var = (uint8_t)nv;
                        (void)seq_ugen_fill(p, t, pidx);
                        changed = 1;
                    }
                }
                break;
            }
            int before = (int)u->oct_range;
            int nv = clamp_i(before + detents, SEQ_UGEN_OCT_MIN,
                             SEQ_UGEN_OCT_MAX);

            if (nv != before) {
                if (undo) undo(user, pat);
                (void)seq_ugen_set_param_p(p, t, pidx,
                                           SEQ_UGEN_P_OCT + 7, (float)nv);
                changed = 1;
            }
            break;
        }
        case 4: {
            int before = step_lane_zoom(t);
            int nv = clamp_i(before + detents, 0, step_zoom_count() - 1);
            int rewrites = 0;

            /* A generator writes one note per stored step: refining its
             * rate would double its speed.  ZOOM stays a view here. */
            nv = step_lane_zoom_target(t, nv, &rewrites);
            if (nv < 0 || rewrites) nv = before;
            if (nv != before && pat) {
                if (undo) undo(user, pat);
                changed = step_lane_set(t, pat, STEP_PARAM_ZOOM, nv,
                                        is_sample);
            }
            break;
        }
        case 9: {
            int before = step_lane_steps(t);
            int step = shift ? 16 : 1;
            int nv = clamp_i(before + detents * step, 1, STEP_MAX_STEPS);

            if (nv != before) {
                if (undo) undo(user, pat);
                (void)seq_ugen_set_steps(p, t, pidx, nv);
                changed = 1;
            }
            break;
        }
        case 14: {
            int before = step_lane_playhead(t);
            int nv = clamp_i(before + detents, 0, SEQ_PH_COUNT - 1);

            if (nv != before && pat) {
                if (undo) undo(user, pat);
                (void)step_lane_set(t, pat, STEP_PARAM_PLAYHEAD, nv,
                                    is_sample);
                pat->lanes.playhead = (uint8_t)nv;
                changed = 1;
            }
            break;
        }
        default:
            break;
        }
    }
    if (!changed) return 0;

    /* Playhead only changes the direction of travel; every other dial
     * restamps the grid (the core already did) - refresh the UI view. */
    if (knob != 14 && pat) {
        sync_lane_zoom(t, pat);
        sync_ui_from_lanes(t, pat, is_sample);
    }
    return 1;
}

int gen_board_fill(int track, proj_pattern_t *pat, int is_sample, int mode,
                   void (*undo)(void *user, const proj_pattern_t *pat),
                   void *user)
{
    proj_project_t *p = proj_get();
    int t = clamp_track(track);
    int pidx = pat_index(t, pat);
    int n = 0;

    if (!p || !pat || !gen_board_active(t)) return 0;
    if (undo) undo(user, pat);
    switch (mode) {
    case GEN_FILL_MUTATE:    n = seq_ugen_mutate(p, t, pidx); break;
    case GEN_FILL_RANDOMIZE: n = seq_ugen_randomize(p, t, pidx); break;
    default:                 n = seq_ugen_fill(p, t, pidx); break;
    }
    if (n >= 0) {
        sync_lane_zoom(t, pat);
        sync_ui_from_lanes(t, pat, is_sample);
    }
    return n;
}

int gen_board_pad(int track, int lane, int step, proj_pattern_t *pat,
                  int is_sample,
                  void (*undo)(void *user, const proj_pattern_t *pat),
                  void *user)
{
    proj_project_t *p = proj_get();
    int t = clamp_track(track);
    int pidx = pat_index(t, pat);
    step_lane_cell_t *c;
    seq_lane_step_t *lc;
    int locked;

    if (!p || !pat || !gen_board_active(t)) return -1;
    if (lane < 0 || lane >= GEN_LANES) return -1;
    if (step < 0 || step >= step_lane_steps(t)) return -1;
    locked = seq_ugen_get_lock(p, t, pidx, lane, step) != 0;
    if (undo) undo(user, pat);
    c = step_lane_cell(t, lane, step);
    lc = seq_lane_cell(&pat->lanes, lane, step);
    if (!locked) {
        seq_ugen_set_lock(p, t, pidx, lane, step, 1);
        if (c && !c->on) {
            *c = step_lane_track(t)->brush;
            c->on = 1;
            c->lock = STEP_LANE_USER_LOCK;
            step_lane_commit_cell(t, pat, lane, step, is_sample);
        } else {
            if (c) c->lock |= STEP_LANE_USER_LOCK;
            if (lc) lc->flags |= SEQ_LANE_FLAG_LOCKED;
        }
    } else {
        seq_ugen_set_lock(p, t, pidx, lane, step, 0);
        if (c) c->lock &= (uint16_t)~STEP_LANE_USER_LOCK;
        if (lc) lc->flags &= (uint8_t)~SEQ_LANE_FLAG_LOCKED;
    }
    return locked ? 0 : 1;
}

/* ------------------------------------------------------- STEP-mode actions --- */

/* RANDOMIZE on the manual STEP page: the same musical stamping as above, but
 * the draw comes from the caller's deterministic seed (RANDOMIZE's per-track
 * counter mixed with the project seed), so two presses never give the same
 * page and a given seed always gives the same one. */
int gen_board_step_randomize_seeded(int track, proj_pattern_t *pat, int first,
                                    int is_sample, uint32_t seed,
                                    void (*undo)(void *user,
                                                 const proj_pattern_t *pat),
                                    void *user)
{
    const seq_ugen_state_t *u = ugen(track);
    seq_scale_t sc;
    uint32_t rng = seed ? seed : 0x2545F491u;
    int steps = step_lane_steps(track);
    int k = step_lane_view_k(track);        /* `first` is a view column */
    int sample_slot = clamp_i(
        (int)step_lane_track(track)->brush.v[STEP_PARAM_GLIDE], 1, 64);
    int lane, col, placed = 0;

    if (!pat || !u) return 0;
    if (undo) undo(user, pat);
    step_lane_clear_selection(track);
    rng ^= 0x2545F491u;
    step_lane_track_scale(track, &sc);
    for (lane = 0; lane < GEN_LANES; lane++) {
        for (col = 0; col < STEP_PAGE_STEPS * k; col++) {
            int step = first * k + col;
            step_lane_cell_t *c;
            uint32_t r;

            if (step >= steps) continue;
            c = step_lane_cell(track, lane, step);
            if (!c || c->lock != 0) continue;   /* locked steps stay put */
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            r = rng;
            memset(c, 0, sizeof *c);
            if ((r % 100u) < 18u) {
                int deg = (int)((r >> 8) % 11u) + lane;

                c->on = 1;
                c->v[STEP_PARAM_NOTE] = (int16_t)clamp_i(
                    (SEQ_UGEN_ROOT_BASE / 12) * 12 +
                    seq_scale_degree(&sc, deg), 24, 84);
                c->v[STEP_PARAM_VEL] = 100;
                c->v[STEP_PARAM_LEN] = SEQ_LANE_LEN32_DEF;
                if (is_sample) c->v[STEP_PARAM_GLIDE] = (int16_t)sample_slot;
                c->v[STEP_PARAM_CHANCE] = 100;
                c->v[STEP_PARAM_RATCH] = 1;
                placed++;
            }
        }
    }
    step_lane_gen_commit(track, pat, is_sample);
    return placed;
}

/* Count the ON, unlocked cells of the page (the mutate probe). */
int gen_board_step_mutable(int track, int first)
{
    int steps = step_lane_steps(track);
    int k = step_lane_view_k(track);        /* `first` is a view column */
    int lane, col, n = 0;

    for (lane = 0; lane < GEN_LANES; lane++) {
        for (col = 0; col < STEP_PAGE_STEPS * k; col++) {
            int step = first * k + col;
            const step_lane_cell_t *c;

            if (step >= steps) continue;
            c = step_lane_cell(track, lane, step);
            if (c && c->on && c->lock == 0) n++;
        }
    }
    return n;
}

/* MUTATE on the manual STEP page: perturb about 19 % of the unlocked, ON
 * cells of the active page, in place.  The note walks one or two semitones
 * from the current one and is quantised back into the page's scale, while
 * velocity, length and chance move by a small bounded amount.  Locked and
 * empty cells are left exactly as they are, and the draw is a pure function
 * of the caller's seed. */
int gen_board_step_mutate(int track, proj_pattern_t *pat, int first,
                          int is_sample, uint32_t seed,
                          void (*undo)(void *user, const proj_pattern_t *pat),
                          void *user)
{
    const seq_ugen_state_t *u = ugen(track);
    seq_scale_t sc;
    uint32_t rng = seed ? seed : 0x2545F491u;
    int steps = step_lane_steps(track);
    int k = step_lane_view_k(track);        /* `first` is a view column */
    int span = STEP_PAGE_STEPS * k;
    int total, n, i, changed = 0;
    /* The pads' stored steps: 16 columns of ZOOM steps each. */
    static int16_t idx[GEN_LANES * STEP_MAX_STEPS] GEN_SDRAM;

    if (!pat || !u) return 0;
    total = 0;
    for (int lane = 0; lane < GEN_LANES; lane++) {
        for (int col = 0; col < span; col++) {
            int step = first * k + col;
            const step_lane_cell_t *c;

            if (step >= steps) continue;
            c = step_lane_cell(track, lane, step);
            if (c && c->on && c->lock == 0)
                idx[total++] = (int16_t)(lane * span + col);
        }
    }
    if (total == 0) return 0;
    n = (total * 19 + 50) / 100;
    if (n < 1) n = 1;
    if (n > total) n = total;
    if (undo) undo(user, pat);
    step_lane_track_scale(track, &sc);

    for (i = 0; i < n; i++) {
        int pick, lane, col, step, dir, jump;
        step_lane_cell_t *c;
        uint32_t r;

        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        r = rng;
        pick = i + (int)(r % (uint32_t)(total - i));
        {
            int16_t t = idx[i];

            idx[i] = idx[pick];
            idx[pick] = t;
        }
        lane = idx[i] / span;
        col = idx[i] % span;
        step = first * k + col;
        c = step_lane_cell(track, lane, step);
        if (!c || !c->on || c->lock != 0) continue;

        dir = (r & 1u) ? 1 : -1;
        jump = 1 + (int)((r >> 8) % 2u);
        c->v[STEP_PARAM_NOTE] = (int16_t)clamp_i(
            seq_scale_quantise(&sc, c->v[STEP_PARAM_NOTE] + dir * jump),
            24, 84);
        c->v[STEP_PARAM_VEL] = (int16_t)clamp_i(
            c->v[STEP_PARAM_VEL] + (int)((r >> 12) % 25u) - 12, 20, 127);
        {
            int len = (int)c->v[STEP_PARAM_LEN];
            int dmax = len / 8;
            int delta;

            if (dmax < 4) dmax = 4;
            delta = (int)((r >> 16) % (uint32_t)(2 * dmax + 1)) - dmax;
            c->v[STEP_PARAM_LEN] = (int16_t)clamp_i(
                len + delta, SEQ_LANE_LEN32_MIN, SEQ_LANE_LEN32_MAX);
        }
        c->v[STEP_PARAM_CHANCE] = (int16_t)clamp_i(
            c->v[STEP_PARAM_CHANCE] + (int)((r >> 20) % 21u) - 10, 0, 100);
        changed++;
    }
    step_lane_gen_commit(track, pat, is_sample);
    return changed;
}

/* --------------------------------------------------------------- carousel --- */

int gen_board_carousel_open(void)
{
    if (!s_ready) return 0;
    return s_page[s_cur].car_open;
}

int gen_board_carousel_toggle(int track)
{
    gen_page_t *g = gen_board_page(track);
    int src = seq_ugen_source(proj_get(), clamp_track(track));

    s_cur = (uint8_t)clamp_track(track);
    g->car_open = (uint8_t)(g->car_open ? 0 : 1);
    g->car_auto = 0;
    if (g->car_open) g->focus = (uint8_t)(src > 0 ? src : 0);
    return g->car_open;
}

int gen_board_carousel_turn(int detents)
{
    gen_page_t *g = gen_board_page(s_cur);
    int f;

    if (detents == 0) return g->focus;
    f = (int)g->focus + detents;
    while (f < 0) f += GEN_SOURCES;
    while (f >= GEN_SOURCES) f -= GEN_SOURCES;
    g->focus = (uint8_t)f;
    return g->focus;
}

int gen_board_carousel_click(int track, int playing, int shift,
                             proj_pattern_t *pat, int is_sample,
                             void (*undo)(void *user, const proj_pattern_t *pat),
                             void *user)
{
    proj_project_t *p = proj_get();
    gen_page_t *g = gen_board_page(track);
    int t = clamp_track(track);
    int pidx = pat_index(t, pat);
    int focus = g->focus;
    int cur = seq_ugen_source(p, t);
    int r;

    s_cur = (uint8_t)t;

    if (!p) return 0;
    if (focus == cur) {
        /* Clicking the active source only marks the choice: the STEP board
         * then opens directly next time.  No data change. */
        p->track[t].ugen.pad |= 1u;
        g->chosen = 1;
        p->track[t].ugen.armed = SEQ_UGEN_NO_ARM;
        g->car_open = 0;
        g->car_auto = 0;
        return 0;
    }
    /* The choice is persisted from now on: the STEP page opens this board
     * directly, and the carousel only comes back on Shift+PREV. */
    p->track[t].ugen.pad |= 1u;
    g->chosen = 1;
    if (playing && !shift) {
        if (undo) undo(user, pat);
        (void)seq_ugen_set_source(p, t, pidx, focus, 0);
        g->car_open = 0;
        g->car_auto = 0;
        return 1;
    }
    if (undo) undo(user, pat);
    r = seq_ugen_set_source(p, t, pidx, focus, 1);
    g->car_open = 0;
    g->car_auto = 0;
    g->focus = (uint8_t)focus;
    if (r > 0 && pat) {
        /* Stopped (or Shift+click): the new source applies at once.  STEP
         * keeps the grid; a generator produces its first data now. */
        if (focus != GEN_SRC_STEP)
            (void)seq_ugen_fill(p, t, pidx);
        sync_lane_zoom(t, pat);
        sync_ui_from_lanes(t, pat, is_sample);
        return 2;
    }
    return r < 0 ? 0 : 1;
}

/* The control side grew this generator track's clip (a STEPS edit adopted
 * into the clip): fill the new steps now they exist.  UI context only.
 * Returns 1 when it filled. */
int gen_board_refill(int track, proj_pattern_t *pat, int is_sample)
{
    proj_project_t *p = proj_get();
    int t = clamp_track(track);

    if (!p || !pat || !gen_board_active(t)) return 0;
    if (seq_ugen_fill(p, t, pat_index(t, pat)) < 0) return 0;
    sync_lane_zoom(t, pat);
    sync_ui_from_lanes(t, pat, is_sample);
    return 1;
}

int gen_board_service(int track, uint32_t play_tick, int playing,
                      proj_pattern_t *pat, int is_sample,
                      void (*undo)(void *user, const proj_pattern_t *pat),
                      void *user)
{
    proj_project_t *p = proj_get();
    gen_page_t *g = gen_board_page(track);
    int t = clamp_track(track);
    /* The generator clocks stored steps: the lane rate, not the view. */
    int ticks = (int)seq_lane_zoom_ticks(pat ? (int)pat->lanes.zoom
                                             : SEQ_LANE_ZOOM_16);
    int steps = (pat && pat->lanes.steps >= 1u) ? (int)pat->lanes.steps
                                                : step_lane_steps(t);
    int pidx = pat_index(t, pat);
    uint32_t total, rel;
    int col, bar, wrapped, crossed_bar, r;

    if (!playing) {
        g->last_rel = -1;
        g->last_page = -1;
        return -1;
    }
    if (!p || !pat || ticks <= 0 || steps <= 0) return -1;
    total = (uint32_t)ticks * (uint32_t)steps;
    rel = play_tick % total;
    col = (int)(rel / (uint32_t)ticks) % steps;
    bar = col / STEP_PAGE_STEPS;
    wrapped = (g->last_rel >= 0 && (int32_t)rel < g->last_rel) ? 1 : 0;
    crossed_bar = (g->last_page >= 0 && bar != (int)g->last_page) ? 1 : 0;
    g->last_rel = (int32_t)rel;
    g->last_page = (int16_t)bar;
    /* Crossing a 16-step bar boundary while a UI/SD spike skipped col % 16 == 0
     * still commits an armed source handoff instead of waiting for a wrap. */
    r = seq_ugen_tick(p, t, pidx, 1, crossed_bar ? 0u : (uint32_t)col, wrapped);
    if (r == 0 && wrapped && g->free_run &&
        seq_ugen_source(p, t) != GEN_SRC_STEP) {
        const seq_ugen_state_t *u = ugen(t);
        uint32_t next_seed = u ? ((u->seed + 1u) % (SEQ_UGEN_SEED_MAX + 1u)) : 1u;
        (void)seq_ugen_set_param_p(p, t, pidx, SEQ_UGEN_P_SEED + 7,
                                   (float)next_seed);
        r = 2;
    }
    if (r == 1 || r == 2) {
        (void)undo;
        (void)user;
        sync_lane_zoom(t, pat);
        sync_ui_from_lanes(t, pat, is_sample);
        return seq_ugen_source(p, t);
    }
    return -1;
}

/* ------------------------------------------------- the hardware mapping --- */
