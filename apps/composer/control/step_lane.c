/* STEP page lane model.  See step_lane.h for the contract.
 *
 * Plain C11, no libplay: the same file builds for the board and for the
 * host tests.  All storage is static; nothing here allocates or prints.
 */

#include "step_lane.h"

#include <string.h>

#include "mapping.h"
#include "ui/ui_fmt.h"
#include "engine/engines/sample_names.h"
#include "seq/harmony/scales.h"
#include "seq/lane.h"

#define STEP_SDRAM __attribute__((section(".project_bss"), aligned(16)))
#define STEP_PAT_MAX_TICKS (16u * PROJ_BAR_TICKS)

static step_lane_track_t s_lane[PROJ_TRACKS] STEP_SDRAM;
static uint8_t s_valid[PROJ_TRACKS];
static int8_t s_ctx_track = -1;
static const proj_pattern_t *s_ctx_pat;

/* STEP clipboard (in SDRAM): either one cell or a full 16-step page. */
enum { STEP_CLIP_NONE = 0, STEP_CLIP_CELL = 1, STEP_CLIP_PAGE = 2 };
static uint8_t s_clip_kind;
static step_lane_cell_t s_clip_cell STEP_SDRAM;
static step_lane_cell_t s_clip_page[STEP_LANES][STEP_PAGE_STEPS] STEP_SDRAM;

/* 4 BAR .. 1/128, the spec's fifteen clock intervals.  96 PPQN, one 16th =
 * 24 ticks; the table is exactly zoom_ms / 120 * 24. */
static const int16_t s_zoom_ticks[] = {
    1536, 768, 384, 192, 128, 96, 64, 48, 32, 24, 16, 12, 8, 6, 3
};
static const char *const s_zoom_names[] = {
    "4BAR", "2BAR", "1BAR", "1/2", "1/2T", "1/4", "1/4T", "1/8",
    "1/8T", "1/16", "1/16T", "1/32", "1/32T", "1/64", "1/128"
};
static const char *const s_actions[] = {
    "PLAY", "SKIP", "OCT+1", "OCT-1", "R-NOTE", "R-VEL", "RATCH", "JUMP"
};
static const char *const s_playheads[] = {
    "FWD", "REV", "PING", "PING+", "ODD/EVN", "IN-OUT",
    "OUT-IN", "2F-1B", "DRUNK", "SHUF", "RAND"
};
static const char *const s_note_names[] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};

static const step_param_info_t s_params[STEP_PARAM_COUNT] = {
    { "NOTE",        "NOTE", 24,  84,  60,  STEP_KIND_RANGE,    0, 12 },
    { "VELOCITY",    "VEL",  1,   127, 100, STEP_KIND_RANGE,    0, 1  },
    { "LENGTH",      "LEN",  3,   255, 75,  STEP_KIND_RANGE,    0, 1  },
    { "GLIDE",       "GLID", 0,   100, 0,   STEP_KIND_RANGE,    0, 1  },
    { "ZOOM",        "ZOOM", 0,   14,  9,   STEP_KIND_DISCRETE, 1, 1  },
    { "RATCHET",     "RTCH", 1,   8,   1,   STEP_KIND_DISCRETE, 0, 1  },
    { "RATCH SLOPE", "RSLP", -100, 100, 0,  STEP_KIND_BIPOLAR,  0, 1  },
    { "RATCH PITCH", "RPTC", -12, 12,  0,   STEP_KIND_BIPOLAR,  0, 1  },
    { "VIBRATO",     "VIB",  0,   100, 0,   STEP_KIND_RANGE,    0, 1  },
    { "STEPS",       "STPS", 1,   128, 16,  STEP_KIND_RANGE,    1, 1  },
    { "NUDGE",       "NUDG", -50, 50,  0,   STEP_KIND_BIPOLAR,  0, 1  },
    { "HUMANIZE",    "HUMN", 0,   100, 10,  STEP_KIND_RANGE,    0, 1  },
    { "CHANCE",      "PROB", 0,   100, 100, STEP_KIND_RANGE,    0, 1  },
    { "ACTION",      "ACTN", 0,   7,   0,   STEP_KIND_DISCRETE, 0, 1  },
    { "PLAYHEAD",    "PLAY", 0,   10,  0,   STEP_KIND_DISCRETE, 1, 1  }
};

_Static_assert(SMP_PARAM_SAMPLE == 0,
               "seq/out.c lane_sample assumes SMP_PARAM_SAMPLE == 0");

static void step_lane_set_playhead(int track, proj_pattern_t *pat, int idx);

const step_param_info_t *step_param_info(int param)
{
    if (param < 0 || param >= STEP_PARAM_COUNT) return NULL;
    return &s_params[param];
}

static int step_param_is_sample(int param, int is_sample)
{
    return param == STEP_PARAM_GLIDE && is_sample;
}

int step_zoom_count(void)
{
    return (int)(sizeof s_zoom_ticks / sizeof s_zoom_ticks[0]);
}

const char *step_zoom_name(int zoom)
{
    if (zoom < 0 || zoom >= step_zoom_count()) zoom = 9;
    return s_zoom_names[zoom];
}

int step_zoom_ticks(int zoom)
{
    if (zoom < 0 || zoom >= step_zoom_count()) zoom = 9;
    return s_zoom_ticks[zoom];
}

static int clamp_int(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* Map page zoom (15 intervals, 4BAR..1/128) to seq/lane.h's 6 values. */
int step_lane_zoom_to_seq(int zoom)
{
    static const uint8_t s_zoom_to_seq[15] = {
        SEQ_LANE_ZOOM_4,   /* 4BAR */
        SEQ_LANE_ZOOM_4,   /* 2BAR */
        SEQ_LANE_ZOOM_4,   /* 1BAR */
        SEQ_LANE_ZOOM_4,   /* 1/2 */
        SEQ_LANE_ZOOM_4,   /* 1/2T */
        SEQ_LANE_ZOOM_4,   /* 1/4 */
        SEQ_LANE_ZOOM_8,   /* 1/4T */
        SEQ_LANE_ZOOM_8,   /* 1/8 */
        SEQ_LANE_ZOOM_8T,  /* 1/8T */
        SEQ_LANE_ZOOM_16,  /* 1/16 */
        SEQ_LANE_ZOOM_16T, /* 1/16T */
        SEQ_LANE_ZOOM_32,  /* 1/32 */
        SEQ_LANE_ZOOM_32,  /* 1/32T */
        SEQ_LANE_ZOOM_32,  /* 1/64 */
        SEQ_LANE_ZOOM_32   /* 1/128 */
    };
    return (int)s_zoom_to_seq[clamp_int(zoom, 0, step_zoom_count() - 1)];
}

static int is_sample_param(int param, int is_sample)
{
    return step_param_is_sample(param, is_sample);
}

static int param_min(int param, int is_sample)
{
    return is_sample_param(param, is_sample) ? 1 : s_params[param].min;
}

static int param_max(int param, int is_sample)
{
    return is_sample_param(param, is_sample) ? 64 : s_params[param].max;
}

float step_lane_norm(int param, int value, int is_sample)
{
    int lo, hi;

    if (param < 0 || param >= STEP_PARAM_COUNT) return 0.0f;
    lo = param_min(param, is_sample);
    hi = param_max(param, is_sample);
    if (hi <= lo) return 0.0f;
    return (float)(clamp_int(value, lo, hi) - lo) / (float)(hi - lo);
}

static const char *action_name(int v)
{
    return s_actions[clamp_int(v, 0, (int)(sizeof s_actions / sizeof s_actions[0]) - 1)];
}

static const char *playhead_name(int v)
{
    return s_playheads[clamp_int(v, 0,
        (int)(sizeof s_playheads / sizeof s_playheads[0]) - 1)];
}

void step_lane_format(char *out, size_t cap, int param, int value,
                      int is_sample)
{
    int v = value;

    if (!out || cap == 0) return;
    out[0] = '\0';
    if (param < 0 || param >= STEP_PARAM_COUNT) return;
    if (param == STEP_PARAM_NOTE) {
        int p = clamp_int(v, 0, 127);

        ui_snprintf(out, cap, "%s%d", s_note_names[p % 12], p / 12 - 1);
        return;
    }
    if (is_sample_param(param, is_sample)) {
        ui_snprintf(out, cap, "#%02d", clamp_int(v, 1, 64));
        return;
    }
    switch (param) {
    case STEP_PARAM_VEL:
        ui_snprintf(out, cap, "%d", clamp_int(v, 1, 127));
        break;
    case STEP_PARAM_LEN: {
        int lv = clamp_int(v, 3, 255);

        if (lv <= 4)        ui_snprintf(out, cap, "1/32 ST");
        else if (lv <= 9)   ui_snprintf(out, cap, "1/16 ST");
        else if (lv <= 18)  ui_snprintf(out, cap, "1/8 ST");
        else if (lv <= 37)  ui_snprintf(out, cap, "1/4 ST");
        else if (lv <= 62)  ui_snprintf(out, cap, "1/2 ST");
        else if (lv <= 87)  ui_snprintf(out, cap, "3/4 ST");
        else if (lv <= 100) ui_snprintf(out, cap, "1 ST");
        else if (lv <= 162) ui_snprintf(out, cap, "1.5 ST");
        else if (lv <= 200) ui_snprintf(out, cap, "2 ST");
        else {
            int st = (lv == 255) ? 64 : (lv - 198);
            if (st == 16)      ui_snprintf(out, cap, "1 BAR");
            else if (st == 32) ui_snprintf(out, cap, "2 BARS");
            else if (st == 64) ui_snprintf(out, cap, "4 BARS");
            else               ui_snprintf(out, cap, "%d ST", st);
        }
        break;
    }
    case STEP_PARAM_GLIDE:
        if (v <= 0) ui_snprintf(out, cap, "OFF");
        else ui_snprintf(out, cap, "%dMS", clamp_int(v, 0, 100) * 10);
        break;
    case STEP_PARAM_ZOOM:
        ui_snprintf(out, cap, "%s", step_zoom_name(v));
        break;
    case STEP_PARAM_RATCH:
        ui_snprintf(out, cap, "%dX", clamp_int(v, 1, 8));
        break;
    case STEP_PARAM_RSLOPE:
    case STEP_PARAM_NUDGE:
        ui_snprintf(out, cap, "%+d%%", clamp_int(v, -100, 100));
        break;
    case STEP_PARAM_RPITCH:
        ui_snprintf(out, cap, "%+dST", clamp_int(v, -12, 12));
        break;
    case STEP_PARAM_VIB:
    case STEP_PARAM_HUMAN:
    case STEP_PARAM_CHANCE:
        ui_snprintf(out, cap, "%d%%", clamp_int(v, 0, 100));
        break;
    case STEP_PARAM_STEPS: {
        int sv = clamp_int(v, 1, STEP_MAX_STEPS);
        if (sv >= 16 && (sv % 16) == 0)
            ui_snprintf(out, cap, "%dS(%dB)", sv, sv / 16);
        else
            ui_snprintf(out, cap, "%dST", sv);
        break;
    }
    case STEP_PARAM_ACTION:
        ui_snprintf(out, cap, "%s", action_name(v));
        break;
    case STEP_PARAM_PLAYHEAD:
        ui_snprintf(out, cap, "%s", playhead_name(v));
        break;
    default:
        break;
    }
}

int step_lane_step_value(int param, int value, int detents, int shift,
                         int is_sample)
{
    const step_param_info_t *pi;
    int lo, hi, step;

    if (param < 0 || param >= STEP_PARAM_COUNT) return value;
    pi = &s_params[param];
    lo = param_min(param, is_sample);
    hi = param_max(param, is_sample);
    /* The sample-slot default is 0 ("never set") but the knob shows #01, so
     * the first detent must come from 1 and not look dead. */
    if (is_sample_param(param, is_sample) && value < lo) value = lo;
    step = 1;
    if (shift && pi->shift_step > 1) step = pi->shift_step;
    else if (shift) step = 4;
    if (param == STEP_PARAM_NOTE && !shift) {
        const proj_project_t *p = proj_get();

        if (p && detents != 0) {
            seq_scale_t sc;
            int dir = detents > 0 ? 1 : -1;
            int rem = detents > 0 ? detents : -detents;
            int cur = clamp_int(value, lo, hi);

            seq_scale_init(&sc, (int)p->scale_root % 12, (int)p->scale_type);
            while (rem > 0) {
                int cand = cur + dir;

                while (cand >= lo && cand <= hi && !seq_scale_is_note(&sc, cand))
                    cand += dir;
                if (cand < lo || cand > hi) break;
                cur = cand;
                rem--;
            }
            return cur;
        }
    }
    if (param == STEP_PARAM_LEN && !shift) {
        static const uint8_t k_len_presets[17] = {
            3, 6, 12, 25, 50, 75, 100, 150, 200,
            201, 202, 204, 206, 210, 214, 230, 255
        };
        int cur = clamp_int(value, lo, hi);
        int best = 0, best_d = 999, idx;

        for (int i = 0; i < 17; i++) {
            int d = cur - (int)k_len_presets[i];
            if (d < 0) d = -d;
            if (d < best_d) { best_d = d; best = i; }
        }
        idx = clamp_int(best + detents, 0, 16);
        return (int)k_len_presets[idx];
    }
    return clamp_int(value + detents * step, lo, hi);
}

/* ------------------------------------------------------------------ init --- */

static void track_defaults(step_lane_track_t *t)
{
    int i;

    memset(t, 0, sizeof *t);
    for (i = 0; i < STEP_PARAM_COUNT; i++) {
        t->brush.v[i] = s_params[i].def;
        if (s_params[i].global) t->brush.v[i] = 0;
    }
    t->steps = 16;
    t->zoom = 9;
    t->playhead = 0;
    t->sel_lane = -1;
    t->sel_step = -1;
}

void step_lane_init(void)
{
    /* The lane store is cold SDRAM that startup does not zero, so no track
     * is trusted until track_defaults() has cleared it: the first touch of
     * a track zeroes that track only, not 560 KB at boot. */
    memset(s_valid, 0, sizeof s_valid);
    s_ctx_track = -1;
    s_ctx_pat = NULL;
    s_clip_kind = STEP_CLIP_NONE;
}

step_lane_track_t *step_lane_track(int track)
{
    if (track < 0 || track >= PROJ_TRACKS) track = 0;
    if (!s_valid[track]) {
        track_defaults(&s_lane[track]);
        s_valid[track] = 1;
    }
    return &s_lane[track];
}

void step_lane_invalidate(void)
{
    s_ctx_track = -1;
    s_ctx_pat = NULL;
}

/* --------------------------------------------------------- pattern link --- */

static int page_zoom_from_seq(int lz)
{
    static const uint8_t s_seq_to_zoom[SEQ_LANE_ZOOM_COUNT] = {
        5, 7, 8, 9, 10, 11
    };
    return (int)s_seq_to_zoom[clamp_int(lz, 0, SEQ_LANE_ZOOM_COUNT - 1)];
}

/* ---- the lane block -----------------------------------------------------
 * proj_pattern_t.lanes is the authoritative store for STEP/GEN editing and
 * playback (apps/composer/control/step_play.c).  Every edit writes the lane cell
 * directly. */
static void lane_write(proj_pattern_t *pat, int lane, int step,
                       const step_lane_cell_t *c, int is_sample)
{
    seq_lane_step_t *l;

    if (!pat) return;
    l = seq_lane_cell(&pat->lanes, lane, step);
    if (!l) return;
    if (!c || !c->on) {
        l->flags = (uint8_t)((c && (c->lock & STEP_LANE_USER_LOCK))
                             ? SEQ_LANE_FLAG_LOCKED : 0u);
        return;
    }
    l->flags = (uint8_t)(SEQ_LANE_FLAG_ON |
                         ((c->lock & STEP_LANE_USER_LOCK)
                          ? SEQ_LANE_FLAG_LOCKED : 0u) |
                         (is_sample ? SEQ_LANE_FLAG_SAMPLE : 0u));
    l->cents = 0;
    l->note = (uint8_t)clamp_int(c->v[STEP_PARAM_NOTE], SEQ_LANE_NOTE_MIN,
                                 SEQ_LANE_NOTE_MAX);
    l->velocity = (uint8_t)clamp_int(c->v[STEP_PARAM_VEL], 1, 127);
    l->length = (uint8_t)clamp_int(c->v[STEP_PARAM_LEN], 3, 255);
    l->glide = is_sample
        ? (uint8_t)(clamp_int(c->v[STEP_PARAM_GLIDE], 1, 64) - 1)
        : (uint8_t)clamp_int(c->v[STEP_PARAM_GLIDE], 0, 100);
    l->ratchet = (uint8_t)clamp_int(c->v[STEP_PARAM_RATCH], 1, 8);
    l->rslope = (int8_t)clamp_int(c->v[STEP_PARAM_RSLOPE], -100, 100);
    l->rpitch = (int8_t)clamp_int(c->v[STEP_PARAM_RPITCH], -12, 12);
    l->vibrato = (uint8_t)clamp_int(c->v[STEP_PARAM_VIB], 0, 100);
    l->nudge = (int8_t)clamp_int(c->v[STEP_PARAM_NUDGE], -50, 50);
    l->humanize = (uint8_t)clamp_int(c->v[STEP_PARAM_HUMAN], 0, 100);
    l->chance = (uint8_t)clamp_int(c->v[STEP_PARAM_CHANCE], 0, 100);
    l->action = (uint8_t)clamp_int(c->v[STEP_PARAM_ACTION], 0,
                                   SEQ_LANE_ACT_COUNT - 1);
    l->jump = 0;
}

/* Keep the lane block's playback parameters aligned with the page: N, the
 * zoom and the playhead mode.  Without this the lane player would read the
 * pattern defaults (16 steps, 1/16, FWD) whatever the page shows. */
static void lane_sync_block(proj_pattern_t *pat, const step_lane_track_t *t)
{
    int got;

    if (!pat || !t) return;
    pat->lanes.zoom = (uint8_t)step_lane_zoom_to_seq(t->zoom);
    pat->lanes.playhead = (uint8_t)clamp_int(t->playhead, 0, SEQ_PH_COUNT - 1);
    got = seq_lane_pattern_resize(&pat->lanes, (int)t->steps);
    pat->lanes.steps = (uint16_t)got;
}

/* Put one cell into pat->lanes directly. */
static void cell_write(int track, proj_pattern_t *pat, int lane, int step,
                       int is_sample)
{
    step_lane_track_t *t = step_lane_track(track);
    const step_lane_cell_t *c = &t->cell[lane][step];

    if (!pat) return;
    lane_sync_block(pat, t);
    lane_write(pat, lane, step, c, is_sample);
    if (c->on) pat->used = 1;
}

void step_lane_commit_cell(int track, proj_pattern_t *pat, int lane, int step,
                           int is_sample)
{
    if (!pat || lane < 0 || lane >= STEP_LANES ||
        step < 0 || step >= STEP_MAX_STEPS)
        return;
    cell_write(track, pat, lane, step, is_sample);
}

/* Seed the lane cells from pat->lanes. */
void step_lane_enter(int track, proj_pattern_t *pat)
{
    step_lane_track_t *t = step_lane_track(track);
    int lane, step;

    if (s_ctx_track == track && s_ctx_pat == pat) return;
    s_ctx_track = (int8_t)track;
    s_ctx_pat = pat;
    t->sel_lane = -1;
    t->sel_step = -1;
    memset(t->cell, 0, sizeof t->cell);
    if (!pat) return;

    t->playhead = (uint8_t)clamp_int((int)pat->lanes.playhead, 0, 10);
    if (step_lane_zoom_to_seq(t->zoom) != (int)pat->lanes.zoom)
        t->zoom = (uint8_t)page_zoom_from_seq((int)pat->lanes.zoom);

    if (proj_pattern_has_lanes(pat)) {
        /* The pattern's real length decides the step count here too: a
         * demo pattern with lane data but a stale lanes.steps of 1 showed
         * and edited as one step (BUG_HUNT 44).  Cells past the lane
         * block's own count read as empty and are grown on first write. */
        uint32_t zt = (uint32_t)step_zoom_ticks(t->zoom);
        int nsteps = pat->length
            ? (int)((pat->length + zt / 2u) / zt)
            : (int)pat->lanes.steps;

        nsteps = clamp_int(nsteps, 1, STEP_MAX_STEPS);

        t->steps = (uint16_t)nsteps;
        for (lane = 0; lane < STEP_LANES; lane++) {
            for (step = 0; step < nsteps; step++) {
                const seq_lane_step_t *l =
                    seq_lane_cell_const(&pat->lanes, lane, step);
                step_lane_cell_t *c = &t->cell[lane][step];

                if (!l) continue;
                if (!(l->flags & SEQ_LANE_FLAG_ON)) {
                    if (l->flags & SEQ_LANE_FLAG_LOCKED)
                        c->lock = STEP_LANE_USER_LOCK;
                    continue;
                }
                c->on = 1;
                if (l->flags & SEQ_LANE_FLAG_LOCKED)
                    c->lock = STEP_LANE_USER_LOCK;
                c->v[STEP_PARAM_NOTE] = l->note;
                c->v[STEP_PARAM_VEL] = l->velocity ? l->velocity : 100;
                c->v[STEP_PARAM_LEN] = l->length;
                c->v[STEP_PARAM_GLIDE] = (l->flags & SEQ_LANE_FLAG_SAMPLE)
                    ? (int16_t)clamp_int((int)l->glide + 1, 1, 64)
                    : (int16_t)l->glide;
                c->v[STEP_PARAM_RATCH] = l->ratchet ? l->ratchet : 1;
                c->v[STEP_PARAM_RSLOPE] = l->rslope;
                c->v[STEP_PARAM_RPITCH] = l->rpitch;
                c->v[STEP_PARAM_VIB] = l->vibrato;
                c->v[STEP_PARAM_NUDGE] = l->nudge;
                c->v[STEP_PARAM_HUMAN] = l->humanize;
                c->v[STEP_PARAM_CHANCE] = l->chance;
                c->v[STEP_PARAM_ACTION] = l->action;
            }
        }
        return;
    }

    {
        /* No lane data yet: the pattern's real length decides the step
         * count (BUG_HUNT 29, owner decision).  The lane block's `steps`
         * only counts when there is no length to go by; a stale 1 there
         * made a 16-step demo pattern show and edit as one step. */
        uint32_t ticks = (uint32_t)step_zoom_ticks(t->zoom);
        int nsteps = pat->length
            ? (int)((pat->length + ticks / 2u) / ticks)
            : (int)pat->lanes.steps;

        t->steps = (uint16_t)clamp_int(nsteps, 1, STEP_MAX_STEPS);
    }
}

/* ------------------------------------------------------------- editing --- */

int step_lane_value(int track, int lane, int step, int param)
{
    step_lane_track_t *t = step_lane_track(track);
    const step_param_info_t *pi;

    (void)lane;
    (void)step;
    if (param < 0 || param >= STEP_PARAM_COUNT) return 0;
    pi = &s_params[param];
    if (pi->global) {
        if (param == STEP_PARAM_ZOOM) return t->zoom;
        if (param == STEP_PARAM_STEPS) return t->steps;
        return t->playhead;
    }
    if (t->sel_lane >= 0 && t->sel_lane < STEP_LANES && t->sel_step >= 0 &&
        t->cell[t->sel_lane][t->sel_step].on) {
        return t->cell[t->sel_lane][t->sel_step].v[param];
    }
    /* Brush, and an empty step selected for Step Lock, both show the
     * defaults a placement would stamp. */
    return t->brush.v[param];
}

int step_lane_at(int track, int lane, int step, int param)
{
    step_lane_track_t *t = step_lane_track(track);

    if (param < 0 || param >= STEP_PARAM_COUNT) return 0;
    if (s_params[param].global) return step_lane_value(track, lane, step, param);
    if (lane < 0 || lane >= STEP_LANES || step < 0 || step >= STEP_MAX_STEPS)
        return 0;
    return t->cell[lane][step].v[param];
}

int step_lane_set(int track, proj_pattern_t *pat, int param, int value,
                  int is_sample)
{
    step_lane_track_t *t = step_lane_track(track);
    int lo, hi, v;

    if (param < 0 || param >= STEP_PARAM_COUNT) return 0;
    lo = param_min(param, is_sample);
    hi = param_max(param, is_sample);
    if (param == STEP_PARAM_STEPS) hi = STEP_MAX_STEPS;
    v = clamp_int(value, lo, hi);
    if (param == STEP_PARAM_STEPS) {
        step_lane_set_steps(track, pat, v);
        return 1;
    }
    if (param == STEP_PARAM_ZOOM) {
        if (v == (int)t->zoom) return 0;
        t->zoom = (uint8_t)v;
        if (pat) lane_sync_block(pat, t);
        return 1;
    }
    if (param == STEP_PARAM_PLAYHEAD) {
        step_lane_set_playhead(track, pat, v);
        return 1;
    }
    if (t->sel_lane >= 0 && t->sel_lane < STEP_LANES && t->sel_step >= 0) {
        step_lane_cell_t *c = &t->cell[t->sel_lane][t->sel_step];
        int placed = 0;

        /* Dialling a value into an empty locked step brings the step in
         * with the brush defaults, then applies the edit. */
        if (!c->on) {
            *c = t->brush;
            c->on = 1;
            c->lock = 0;
            placed = 1;
        }
        if (!placed && v == (int)c->v[param]) return 0;
        c->v[param] = (int16_t)v;
        c->lock |= (uint16_t)(1u << param);
        cell_write(track, pat, t->sel_lane, t->sel_step, is_sample);
        return 1;
    }
    if (v == (int)t->brush.v[param]) return 0;
    t->brush.v[param] = (int16_t)v;
    return 1;
}

void step_lane_set_sample_brush(int track, int slot_1based)
{
    step_lane_track_t *t = step_lane_track(track);

    t->brush.v[STEP_PARAM_GLIDE] = (int16_t)clamp_int(slot_1based, 1, 64);
}

int step_lane_tap(int track, proj_pattern_t *pat, int lane, int step,
                  int is_sample)
{
    step_lane_track_t *t = step_lane_track(track);
    step_lane_cell_t *c;
    int i;

    if (!pat || lane < 0 || lane >= STEP_LANES) return 0;
    if (step < 0 || step >= STEP_MAX_STEPS) return 0;
    c = &t->cell[lane][step];
    if (c->on) {
        c->on = 0;
        c->lock = 0;
        cell_write(track, pat, lane, step, is_sample);
        if (t->sel_lane == lane && t->sel_step == step) {
            t->sel_lane = -1;
            t->sel_step = -1;
        }
        return 2;
    }
    /* Stamp the brush defaults. */
    *c = t->brush;
    c->on = 1;
    c->lock = 0;
    for (i = 0; i < STEP_PARAM_COUNT; i++) {
        if (s_params[i].global) c->v[i] = 0;
    }
    c->v[STEP_PARAM_NOTE] = t->brush.v[STEP_PARAM_NOTE];
    cell_write(track, pat, lane, step, is_sample);
    return 1;
}

int step_lane_select(int track, int lane, int step)
{
    step_lane_track_t *t = step_lane_track(track);

    if (lane < 0 || lane >= STEP_LANES || step < 0 || step >= STEP_MAX_STEPS) {
        t->sel_lane = -1;
        t->sel_step = -1;
        return 0;
    }
    if (t->sel_lane == lane && t->sel_step == step) {
        t->sel_lane = -1;
        t->sel_step = -1;
        return 0;
    }
    t->sel_lane = (int8_t)lane;
    t->sel_step = (int8_t)step;
    return 1;
}

void step_lane_clear_selection(int track)
{
    step_lane_track_t *t = step_lane_track(track);

    t->sel_lane = -1;
    t->sel_step = -1;
}

int step_lane_pad(step_lane_gesture_t *g, int track, proj_pattern_t *pat,
                  int lane, int step, int down, uint32_t now_ms, int shift,
                  int is_sample, step_lane_undo_fn undo, void *user)
{
    if (!g || !pat || lane < 0 || lane >= STEP_LANES) return 0;
    if (step < 0 || step >= step_lane_steps(track)) return 0;
    if (down) {
        if (shift) {
            (void)step_lane_select(track, lane, step);
            return 3;
        }
        if (g->down && !g->dragged) {
            if (g->lane != lane || g->col == step) return 0;
            {
                int first = g->col;

                g->dragged = 1;
                g->paint = (uint8_t)(step_lane_on(track, lane, first) ? 2 : 1);
                if (undo) undo(user, pat);
                (void)step_lane_tap(track, pat, lane, first, is_sample);
            }
        }
        if (g->dragged && g->lane == lane) {
            int on = step_lane_on(track, lane, step);

            if ((g->paint == 1 && !on) || (g->paint == 2 && on)) {
                if (undo) undo(user, pat);
                (void)step_lane_tap(track, pat, lane, step, is_sample);
                return (g->paint == 1) ? 1 : 2;
            }
            return 0;
        }
        if (!g->down) {
            g->down = 1;
            g->lane = (int8_t)lane;
            g->col = (int8_t)step;
            g->ms = now_ms;
            g->dragged = 0;
        }
        return 0;
    }
    if (g->down && g->lane == lane && (g->col == step || g->dragged)) {
        uint32_t held = now_ms - g->ms;
        int was_dragged = g->dragged;

        g->down = 0;
        g->dragged = 0;
        if (was_dragged || g->col != step) return 0;
        if (held >= 350u) {
            (void)step_lane_select(track, lane, step);
            return 3;
        }
        if (undo) undo(user, pat);
        return step_lane_tap(track, pat, lane, step, is_sample);
    }
    return 0;
}

int step_lane_selected(int track, int *lane, int *step)
{
    step_lane_track_t *t = step_lane_track(track);
    int sel = t->sel_lane >= 0 && t->sel_step >= 0;

    if (lane) *lane = sel ? t->sel_lane : -1;
    if (step) *step = sel ? t->sel_step : -1;
    return sel;
}

void step_lane_set_steps(int track, proj_pattern_t *pat, int steps)
{
    step_lane_track_t *t = step_lane_track(track);
    int ticks = step_zoom_ticks(t->zoom);
    int maxs = (int)(STEP_PAT_MAX_TICKS / (uint32_t)ticks);

    if (maxs > STEP_MAX_STEPS) maxs = STEP_MAX_STEPS;
    if (maxs < 1) maxs = 1;
    steps = clamp_int(steps, 1, maxs);
    t->steps = (uint16_t)steps;
    if (pat) {
        (void)proj_pattern_set_length(pat,
                                      (uint32_t)steps * (uint32_t)ticks);
        lane_sync_block(pat, t);
    }
}

static void step_lane_set_playhead(int track, proj_pattern_t *pat, int idx)
{
    step_lane_track_t *t = step_lane_track(track);

    t->playhead = (uint8_t)clamp_int(idx, 0, 10);
    if (pat) lane_sync_block(pat, t);
}

/* ---------------------------------------------------------------- query --- */

int step_lane_on(int track, int lane, int step)
{
    step_lane_track_t *t = step_lane_track(track);

    if (lane < 0 || lane >= STEP_LANES || step < 0 || step >= STEP_MAX_STEPS)
        return 0;
    return t->cell[lane][step].on != 0;
}

int step_lane_locked(int track, int lane, int step)
{
    step_lane_track_t *t = step_lane_track(track);

    if (lane < 0 || lane >= STEP_LANES || step < 0 || step >= STEP_MAX_STEPS)
        return 0;
    return t->cell[lane][step].on && t->cell[lane][step].lock != 0;
}

int step_lane_user_locked(int track, int lane, int step)
{
    step_lane_track_t *t = step_lane_track(track);

    if (lane < 0 || lane >= STEP_LANES || step < 0 || step >= STEP_MAX_STEPS)
        return 0;
    return (t->cell[lane][step].lock & STEP_LANE_USER_LOCK) != 0;
}

step_lane_cell_t *step_lane_cell(int track, int lane, int step)
{
    step_lane_track_t *t = step_lane_track(track);

    if (lane < 0 || lane >= STEP_LANES || step < 0 || step >= STEP_MAX_STEPS)
        return NULL;
    return &t->cell[lane][step];
}

/* One pass after STEP-mode actions (fill/randomize) edited cells directly:
 * commit every cell 0..pat->lanes.steps-1 into pat->lanes in one pass. */
void step_lane_gen_commit(int track, proj_pattern_t *pat, int is_sample)
{
    step_lane_track_t *t = step_lane_track(track);
    int lane, step, n, added = 0;

    if (!pat) return;
    lane_sync_block(pat, t);
    n = (int)pat->lanes.steps;
    if (n > STEP_MAX_STEPS) n = STEP_MAX_STEPS;
    for (lane = 0; lane < STEP_LANES; lane++) {
        for (step = 0; step < n; step++) {
            lane_write(pat, lane, step, &t->cell[lane][step], is_sample);
            if (t->cell[lane][step].on) added++;
        }
    }
    if (added > 0) pat->used = 1;
}

int step_lane_steps(int track)
{
    return step_lane_track(track)->steps;
}

int step_lane_page_count(int track)
{
    return (step_lane_steps(track) + STEP_PAGE_STEPS - 1) / STEP_PAGE_STEPS;
}

int step_lane_zoom(int track)
{
    return step_lane_track(track)->zoom;
}

int step_lane_playhead(int track)
{
    return step_lane_track(track)->playhead;
}

int step_lane_copy(int track, int page)
{
    step_lane_track_t *t = step_lane_track(track);
    int lane = -1, step = -1;

    if (step_lane_selected(track, &lane, &step)) {
        s_clip_cell = t->cell[lane][step];
        s_clip_kind = STEP_CLIP_CELL;
        return STEP_CLIP_CELL;
    }
    if (page < 0) page = 0;
    for (int l = 0; l < STEP_LANES; l++) {
        for (int col = 0; col < STEP_PAGE_STEPS; col++) {
            int s = page * STEP_PAGE_STEPS + col;
            if (s >= 0 && s < (int)t->steps && s < STEP_MAX_STEPS)
                s_clip_page[l][col] = t->cell[l][s];
            else
                memset(&s_clip_page[l][col], 0, sizeof s_clip_page[l][col]);
        }
    }
    s_clip_kind = STEP_CLIP_PAGE;
    return STEP_CLIP_PAGE;
}

int step_lane_paste(int track, proj_pattern_t *pat, int page, int is_sample,
                    void (*undo)(void *user, const proj_pattern_t *pat),
                    void *user)
{
    step_lane_track_t *t = step_lane_track(track);

    if (!pat || s_clip_kind == STEP_CLIP_NONE) return 0;
    if (s_clip_kind == STEP_CLIP_CELL) {
        int lane = -1, step = -1;

        if (!step_lane_selected(track, &lane, &step)) return -1;
        if (undo) undo(user, pat);
        t->cell[lane][step] = s_clip_cell;
        step_lane_commit_cell(track, pat, lane, step, is_sample);
        return STEP_CLIP_CELL;
    }
    if (page < 0) page = 0;
    if (undo) undo(user, pat);
    for (int l = 0; l < STEP_LANES; l++) {
        for (int col = 0; col < STEP_PAGE_STEPS; col++) {
            int s = page * STEP_PAGE_STEPS + col;
            if (s >= 0 && s < (int)t->steps && s < STEP_MAX_STEPS)
                t->cell[l][s] = s_clip_page[l][col];
        }
    }
    step_lane_gen_commit(track, pat, is_sample);
    return STEP_CLIP_PAGE;
}

static int step_lane_lane_cols(int track, int lane, int page)
{
    step_lane_track_t *t = step_lane_track(track);
    int col, mask = 0;

    if (lane < 0 || lane >= STEP_LANES) return 0;
    for (col = 0; col < STEP_PAGE_STEPS; col++) {
        if (t->cell[lane][page * STEP_PAGE_STEPS + col].on)
            mask |= 1 << col;
    }
    return mask;
}

int step_lane_play_pos(int track, uint32_t play_tick, int *page, int *col)
{
    step_lane_track_t *t = step_lane_track(track);
    uint32_t ticks = (uint32_t)step_zoom_ticks(t->zoom);
    uint32_t total = ticks * (uint32_t)t->steps;
    uint32_t rel;

    if (ticks == 0u || total == 0u) return 0;
    rel = play_tick % total;
    if (page) *page = (int)(rel / (ticks * STEP_PAGE_STEPS));
    if (col) *col = (int)((rel / ticks) % STEP_PAGE_STEPS);
    return 1;
}

/* ------------------------------------------------------------- the view --- */

void step_lane_publish(composer_ui_state_t *st, int track, int play_tick)
{
    step_lane_track_t *t = step_lane_track(track);
    int page = st ? st->page : 0;
    int pc = step_lane_page_count(track);

    if (!st) return;
    if (page >= pc) page = pc - 1;
    if (page < 0) page = 0;
    st->page = page;
    st->page_count = pc;
    st->step_held_row = -1;
    st->step_held_col = -1;
    if (t->sel_lane >= 0 && t->sel_step / STEP_PAGE_STEPS == page) {
        st->step_held_row = t->sel_lane;
        st->step_held_col = (int8_t)(t->sel_step % STEP_PAGE_STEPS);
    }
    st->step_playhead_col = -1;
    if (play_tick >= 0) {
        int pp = 0, cc = 0;

        if (step_lane_play_pos(track, (uint32_t)play_tick, &pp, &cc) &&
            pp == page) {
            st->step_playhead_col = (int8_t)cc;
        }
    }
    {
        int is_sample = (st->track_type == (uint8_t)ENGINE_ID_SAMPLE);

        for (int lane = 0; lane < STEP_LANES; lane++) {
            st->step_grid_mask[lane] = (uint16_t)step_lane_lane_cols(track, lane, page);
            st->step_lock_mask[lane] = 0;
            for (int col = 0; col < STEP_PAGE_STEPS; col++) {
                int step = page * STEP_PAGE_STEPS + col;

                if (step_lane_locked(track, lane, step))
                    st->step_lock_mask[lane] |= (uint16_t)(1u << col);
                if (is_sample && t->cell[lane][step].on) {
                    st->step_sample_slot[lane][col] = (uint8_t)clamp_int(
                        t->cell[lane][step].v[STEP_PARAM_GLIDE], 1, 64);
                } else {
                    st->step_sample_slot[lane][col] = 0u;
                }
            }
        }
    }
}

void step_lane_page_view(step_page_view_t *v, int track, int page,
                         uint32_t play_tick, int playing, int hl_knob)
{
    step_lane_track_t *t = step_lane_track(track);
    int pc, col, i;
    int is_sample = 0;

    if (!v) return;
    memset(v, 0, sizeof *v);
    pc = step_lane_page_count(track);
    if (page < 0) page = 0;
    if (page >= pc) page = pc - 1;
    v->page = page;
    v->pages = pc;
    v->playing = (uint8_t)(playing ? 1 : 0);
    v->steps = t->steps;
    v->sel_lane = (t->sel_lane >= 0) ? t->sel_lane : -1;
    v->sel_col = (t->sel_lane >= 0) ? (int8_t)(t->sel_step % STEP_PAGE_STEPS) : -1;
    if (v->sel_lane >= 0 && t->sel_step / STEP_PAGE_STEPS != page) {
        v->sel_lane = -1;
        v->sel_col = -1;
    }
    if (v->sel_lane >= 0) {
        ui_snprintf(v->mode, sizeof v->mode, "LOCK V%d S%02d",
                    v->sel_lane + 1, t->sel_step + 1);
        v->bot_l = v->mode;
    } else {
        v->bot_l = "BRUSH";
    }
    v->play_col = -1;
    if (playing && step_lane_play_pos(track, play_tick, &i, &col) && i == page)
        v->play_col = (int8_t)col;
    for (col = 0; col < STEP_PAGE_STEPS; col++) {
        int lane, n = 0;

        for (lane = 0; lane < STEP_LANES; lane++) {
            int abs_step = page * STEP_PAGE_STEPS + col;

            if (t->cell[lane][abs_step].on) n++;
            if (t->cell[lane][abs_step].lock) v->lock_col[col] = 1;
        }
        v->lane_count[col] = (uint8_t)n;
    }
    for (i = 0; i < STEP_PARAM_COUNT; i++) {
        step_page_cell_t *c = &v->cell[i];
        int value = step_lane_value(track, 0, 0, i);

        c->label = s_params[i].label;
        c->abbr = s_params[i].abbr;
        c->global = s_params[i].global;
        step_lane_format(c->value, sizeof c->value, i, value, is_sample);
        c->norm = step_lane_norm(i, value, is_sample);
        c->active = (uint8_t)(hl_knob == i);
        if (!s_params[i].global && v->sel_lane >= 0 && v->sel_col >= 0) {
            int sel = page * STEP_PAGE_STEPS + v->sel_col;

            if (sel >= 0 && sel < STEP_MAX_STEPS &&
                (t->cell[v->sel_lane][sel].lock & (1u << i)))
                c->locked = 1;
        }
    }
}
