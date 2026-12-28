/* STEP page lane model.  See step_lane.h for the contract.
 *
 * Plain C11, no libplay: the same file builds for the board and for the
 * host tests.  All storage is static; nothing here allocates or prints.
 */

#include "step_lane.h"

#include <string.h>

#include "mapping.h"
#include "model/session.h"
#include "ui/ui_fmt.h"
#include "engine/engines/sample_names.h"
#include "seq/harmony/scales.h"
#include "seq/lane.h"
#include "seq/gen_unified.h"

#define STEP_SDRAM __attribute__((section(".project_bss"), aligned(16)))
#define STEP_PAT_MAX_TICKS (16u * PROJ_BAR_TICKS)

static step_lane_track_t s_lane[PROJ_TRACKS] STEP_SDRAM;
static uint8_t s_valid[PROJ_TRACKS];
static int8_t s_ctx_track = -1;
static int8_t s_hint_track;
static int16_t s_ctx_clip = -1;
static const proj_pattern_t *s_ctx_pat;

/* STEP clipboard (in SDRAM): either one cell or a full 16-step page. */
enum { STEP_CLIP_NONE = 0, STEP_CLIP_CELL = 1, STEP_CLIP_PAGE = 2 };
static uint8_t s_clip_kind;
static uint8_t s_clip_is_sample;
static step_lane_cell_t s_clip_cell STEP_SDRAM;
/* A page copy holds the 16 columns on the pads, so up to 16 * ZOOM steps. */
static step_lane_cell_t s_clip_page[STEP_LANES][STEP_MAX_STEPS] STEP_SDRAM;
static uint16_t s_clip_n;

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
    { "LENGTH",      "LEN",  SEQ_LANE_LEN32_MIN, SEQ_LANE_LEN32_MAX,
                             SEQ_LANE_LEN32_DEF, STEP_KIND_RANGE, 0, 1 },
    { "GLIDE",       "GLID", 0,   SEQ_GLIDE_MAX, 0, STEP_KIND_RANGE, 0, 1 },
    { "ZOOM",        "ZOOM", 0,   14,  9,   STEP_KIND_DISCRETE, 1, 1  },
    { "RATCHET",     "RTCH", 1,   8,   1,   STEP_KIND_DISCRETE, 0, 1  },
    { "RATCH SLOPE", "RSLP", -100, 100, 0,  STEP_KIND_BIPOLAR,  0, 1  },
    { "RATCH PITCH", "RPTC", -12, 12,  0,   STEP_KIND_BIPOLAR,  0, 1  },
    { "RATCH RATE",  "RRTE", 0,   11,  0,   STEP_KIND_DISCRETE, 0, 1  },
    { "STEPS",       "STPS", 1,   STEP_MAX_STEPS, 16, STEP_KIND_RANGE, 1, 1  },
    { "NUDGE",       "NUDG", -50, 50,  0,   STEP_KIND_BIPOLAR,  0, 1  },
    { "SCALE",       "SCAL", 0,   1,   0,   STEP_KIND_DISCRETE, 1, 1  },
    { "CHANCE",      "PROB", 0,   100, 100, STEP_KIND_RANGE,    0, 1  },
    { "ACTION",      "ACTN", 0,   7,   0,   STEP_KIND_DISCRETE, 0, 1  },
    { "PLAYHEAD",    "PLAY", 0,   10,  0,   STEP_KIND_DISCRETE, 1, 1  }
};

/* Musical stops for plain K3 LENGTH (1/32 ST .. 16 BARS in len32 units). */
static const uint16_t k_len_presets[19] = {
    1, 2, 4, 8, 16, 24, 32, 48, 64,
    96, 128, 192, 256, 384, 512, 1024, 2048, 4096, 8192
};

/* Curated stops for plain K4 GLIDE: OFF, 13 ms stops, 13 beat-synced stops. */
static const uint16_t k_glide_presets[27] = {
    0, 1, 2, 3, 5, 7, 10, 15, 20, 30, 40, 50, 75, 100,
    101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111, 112, 113
};

static int (*s_play_step_fn)(int track);

static int rate_ticks(const step_lane_track_t *t);
static int view_k(const step_lane_track_t *t);
static int active_track(void);

static int step_max_cols(const step_lane_track_t *t)
{
    int ticks = rate_ticks(t);
    int maxs = (int)(STEP_PAT_MAX_TICKS / (uint32_t)ticks);
    int k = view_k(t);

    if (maxs > STEP_MAX_STEPS) maxs = STEP_MAX_STEPS;
    if (maxs < 1) maxs = 1;
    return maxs / k > 0 ? maxs / k : 1;
}

/* ---- multi-selection bitmask helpers ------------------------------------ */
static inline int sel_has(const step_lane_track_t *t, int lane, int step)
{
    if ((unsigned)lane >= STEP_LANES || (unsigned)step >= STEP_MAX_STEPS)
        return 0;
    return (t->sel_mask[lane][step >> 5] >> (step & 31)) & 1u;
}

static void sel_clear_all(step_lane_track_t *t)
{
    memset(t->sel_mask, 0, sizeof t->sel_mask);
    t->sel_count = 0;
    t->sel_lane = -1;
    t->sel_step = -1;
}

static void sel_add(step_lane_track_t *t, int lane, int step)
{
    if ((unsigned)lane >= STEP_LANES || (unsigned)step >= STEP_MAX_STEPS)
        return;
    if (!sel_has(t, lane, step)) {
        t->sel_mask[lane][step >> 5] |= 1u << (step & 31);
        t->sel_count++;
    }
    t->sel_lane = (int8_t)lane;
    t->sel_step = (int16_t)step;
}

static void sel_remove(step_lane_track_t *t, int lane, int step)
{
    if ((unsigned)lane >= STEP_LANES || (unsigned)step >= STEP_MAX_STEPS)
        return;
    if (!sel_has(t, lane, step)) return;
    t->sel_mask[lane][step >> 5] &= ~(1u << (step & 31));
    if (t->sel_count > 0) t->sel_count--;
    if (t->sel_count == 0) {
        t->sel_lane = -1;
        t->sel_step = -1;
        return;
    }
    if (t->sel_lane == lane && t->sel_step == step) {
        for (int l = 0; l < STEP_LANES; l++) {
            for (int w = 0; w < STEP_MAX_STEPS / 32; w++) {
                uint32_t m = t->sel_mask[l][w];
                if (m) {
                    t->sel_lane = (int8_t)l;
                    t->sel_step = (int16_t)(w * 32 + __builtin_ctz(m));
                    return;
                }
            }
        }
        sel_clear_all(t);
    }
}

static void copy_cell_to_brush(step_lane_track_t *t, const step_lane_cell_t *c)
{
    for (int i = 0; i < STEP_PARAM_COUNT; i++) {
        if (!s_params[i].global) t->brush.v[i] = c->v[i];
    }
    t->brush.link = 0;
    t->brush.lock = 0;
}

_Static_assert(SMP_PARAM_SAMPLE == 0,
               "seq/out.c lane_sample assumes SMP_PARAM_SAMPLE == 0");

static void step_lane_set_playhead(int track, proj_pattern_t *pat, int idx);
static int clamp_track(int track);

/* ---- scale: one project scale, each track LOCKs to it or goes CHROM ---- */
int step_lane_chromatic(int track)
{
    const proj_project_t *p = proj_get();

    return p && p->track[clamp_track(track)].ugen.scale ==
                    SEQ_UGEN_SCALE_CHROMATIC;
}

void step_lane_track_scale(int track, seq_scale_t *sc)
{
    static int8_t s_chrom_idx = -1;
    const proj_project_t *p = proj_get();
    int chrom = !p || step_lane_chromatic(track);

    if (!sc) return;
    if (chrom && s_chrom_idx < 0)
        s_chrom_idx = (int8_t)seq_scale_type_find("chromatic");
    seq_scale_init(sc, p ? (int)p->scale_root % 12 : 0,
                   chrom ? (int)s_chrom_idx : (int)p->scale_type);
}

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
    if (param == STEP_PARAM_LEN) {
        int lv = clamp_int(value, SEQ_LANE_LEN32_MIN, SEQ_LANE_LEN32_MAX);
        int n = (int)(sizeof k_len_presets / sizeof k_len_presets[0]);

        for (int i = 0; i < n - 1; i++) {
            int a = (int)k_len_presets[i], b = (int)k_len_presets[i + 1];

            if (lv <= b) {
                float frac = (b > a) ? (float)(lv - a) / (float)(b - a) : 0.0f;
                return ((float)i + frac) / (float)(n - 1);
            }
        }
        return 1.0f;
    }
    if (param == STEP_PARAM_GLIDE && !is_sample) {
        int gv = clamp_int(value, 0, SEQ_GLIDE_MAX);

        if (gv <= SEQ_GLIDE_MS_MAX)
            return 0.5f * ((float)gv / (float)SEQ_GLIDE_MS_MAX);
        return 0.5f + 0.5f * ((float)(gv - SEQ_GLIDE_MS_MAX) /
                              (float)SEQ_GLIDE_SYNC_COUNT);
    }
    lo = param_min(param, is_sample);
    hi = param_max(param, is_sample);
    if (param == STEP_PARAM_STEPS)
        hi = step_max_cols(step_lane_track(active_track()));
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
        int lv = clamp_int(v, SEQ_LANE_LEN32_MIN, SEQ_LANE_LEN32_MAX);
        int rt = rate_ticks(step_lane_track(active_track()));
        int bar_l32 = rt > 0 ? (PROJ_BAR_TICKS * 32) / rt : 512;

        if (lv < 32) {
            int num = lv, den = 32;

            while ((num & 1) == 0 && den > 2) { num >>= 1; den >>= 1; }
            if (num >= 10 && den >= 16)
                ui_snprintf(out, cap, "%d/%dST", num, den);
            else
                ui_snprintf(out, cap, "%d/%d ST", num, den);
        } else if (lv < bar_l32) {
            int st = lv >> 5;
            int f = lv & 31;

            if (f == 0)
                ui_snprintf(out, cap, "%d ST", st);
            else if (f == 16)
                ui_snprintf(out, cap, "%d.5 ST", st);
            else if ((f & 7) == 0)
                ui_snprintf(out, cap, "%d.%02d ST", st, (f * 100) / 32);
            else
                ui_snprintf(out, cap, "%d.%03dS", st, (f * 1000 + 16) / 32);
        } else {
            int bars = lv / bar_l32;
            int rem = lv % bar_l32;
            int st = rem >> 5;
            int f = rem & 31;

            if (rem == 0) {
                if (bars == 1) ui_snprintf(out, cap, "1 BAR");
                else           ui_snprintf(out, cap, "%d BARS", bars);
            } else if (f == 0) {
                ui_snprintf(out, cap, "%dB+%d ST", bars, st);
            } else if (f == 16) {
                ui_snprintf(out, cap, "%dB+%d.5S", bars, st);
            } else if ((f & 7) == 0) {
                ui_snprintf(out, cap, "%dB+%d.%02dS", bars, st,
                            (f * 100) / 32);
            } else {
                int m = (f * 1000 + 16) / 32;

                if (bars >= 10 || st >= 10)
                    ui_snprintf(out, cap, "%dB+%d.%03d", bars, st, m);
                else
                    ui_snprintf(out, cap, "%dB+%d.%03dS", bars, st, m);
            }
        }
        break;
    }
    case STEP_PARAM_GLIDE:
        if (v <= 0) ui_snprintf(out, cap, "OFF");
        else if (v <= SEQ_GLIDE_MS_MAX)
            ui_snprintf(out, cap, "%dMS", v * 10);
        else
            ui_snprintf(out, cap, "%s", seq_lane_glide_sync_name(v));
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
    case STEP_PARAM_RRATE:
        ui_snprintf(out, cap, "%s", seq_lane_ratch_rate_name(v));
        break;
    case STEP_PARAM_SCALE:
        ui_snprintf(out, cap, "%s", v ? "CHROM" : "LOCK");
        break;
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

static int active_track(void)
{
    return (int)s_hint_track;
}

void step_lane_format_popup(char *out, size_t cap, int track, int param,
                            int value, int is_sample, uint32_t bpm_milli)
{
    if (!out || cap == 0) return;
    s_hint_track = (int8_t)clamp_track(track);
    if (param == STEP_PARAM_GLIDE && !is_sample &&
        seq_lane_glide_is_sync(value)) {
        uint32_t st = (uint32_t)rate_ticks(step_lane_track(track));
        uint16_t ms = seq_lane_glide_ms(value, st, bpm_milli);

        ui_snprintf(out, cap, "%s \xc2\xb7 %uMS",
                    seq_lane_glide_sync_name(value), (unsigned)ms);
        return;
    }
    step_lane_format(out, cap, param, value, is_sample);
}

static int step_preset_walk(const uint16_t *tab, int n, int cur, int detents)
{
    int idx;

    if (detents == 0 || n <= 0) return cur;
    if (detents > 0) {
        idx = 0;
        while (idx < n && (int)tab[idx] <= cur) idx++;
        if (idx >= n) return (int)tab[n - 1];
        idx = clamp_int(idx + detents - 1, 0, n - 1);
    } else {
        idx = n - 1;
        while (idx >= 0 && (int)tab[idx] >= cur) idx--;
        if (idx < 0) return (int)tab[0];
        idx = clamp_int(idx + detents + 1, 0, n - 1);
    }
    return (int)tab[idx];
}

int step_lane_step_value_ex(int param, int value, int detents, int shift,
                            int fine, int is_sample)
{
    const step_param_info_t *pi;
    int lo, hi, step;

    if (param < 0 || param >= STEP_PARAM_COUNT) return value;
    pi = &s_params[param];
    lo = param_min(param, is_sample);
    hi = param_max(param, is_sample);
    if (param == STEP_PARAM_STEPS)
        hi = step_max_cols(step_lane_track(active_track()));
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

            step_lane_track_scale(active_track(), &sc);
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
    if (param == STEP_PARAM_LEN) {
        int cur = clamp_int(value, lo, hi);

        if (shift) {
            /* Shift + Push-Hold Encoder (and Shift + K3): ±1 whole step,
             * preserving any sub-step offset. */
            return clamp_int(cur + detents * 32, lo, hi);
        }
        if (fine) {
            /* Push-Hold Encoder + Twist: finest 1/32-step precision. */
            return clamp_int(cur + detents, lo, hi);
        }
        return step_preset_walk(k_len_presets,
                                (int)(sizeof k_len_presets /
                                      sizeof k_len_presets[0]),
                                cur, detents);
    }
    if (param == STEP_PARAM_GLIDE && !is_sample) {
        int cur = clamp_int(value, lo, hi);

        if (shift || fine)
            return clamp_int(cur + detents, lo, hi);
        return step_preset_walk(k_glide_presets,
                                (int)(sizeof k_glide_presets /
                                      sizeof k_glide_presets[0]),
                                cur, detents);
    }
    return clamp_int(value + detents * step, lo, hi);
}

int step_lane_step_value(int param, int value, int detents, int shift,
                         int is_sample)
{
    return step_lane_step_value_ex(param, value, detents, shift, 0, is_sample);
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
    t->rate = SEQ_LANE_ZOOM_16;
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
    s_hint_track = 0;
    s_ctx_clip = -1;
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
    s_ctx_clip = -1;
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

/* ---- RATE vs ZOOM (step_lane.h) -------------------------------------------
 * `rate` is the stored step length (the pattern's lanes.zoom, what the lane
 * player plays); `zoom` is only the view.  A view column holds k stored
 * steps, k = zoom ticks / rate ticks. */
enum { ZOOM_NO = 0, ZOOM_VIEW, ZOOM_REFINE, ZOOM_RERATE };

static int rate_ticks(const step_lane_track_t *t)
{
    return (int)seq_lane_zoom_ticks((int)t->rate);
}

/* The lane rate whose step is exactly `ticks` long, or -1. */
static int rate_of_ticks(int ticks)
{
    for (int r = 0; r < SEQ_LANE_ZOOM_COUNT; r++)
        if ((int)seq_lane_zoom_ticks(r) == ticks) return r;
    return -1;
}

static int view_k(const step_lane_track_t *t)
{
    int rt = rate_ticks(t), vt = step_zoom_ticks(t->zoom);

    if (rt <= 0 || vt < rt || vt % rt) return 1;
    return vt / rt;
}

/* The stored steps [*s0, *s1) under view column `col` (empty past the end). */
static void col_span(const step_lane_track_t *t, int col, int *s0, int *s1)
{
    int k = view_k(t);
    int a = col * k, b = a + k;
    int n = t->steps < STEP_MAX_STEPS ? (int)t->steps : STEP_MAX_STEPS;

    if (col < 0 || a >= n) {
        *s0 = *s1 = 0;
        return;
    }
    if (b > n) b = n;
    *s0 = a;
    *s1 = b;
}

static int pattern_empty(const step_lane_track_t *t)
{
    int n = t->steps < STEP_MAX_STEPS ? (int)t->steps : STEP_MAX_STEPS;

    for (int lane = 0; lane < STEP_LANES; lane++)
        for (int s = 0; s < n; s++)
            if (t->cell[lane][s].on || t->cell[lane][s].lock) return 0;
    return 1;
}

static int zoom_kind(const step_lane_track_t *t, int idx)
{
    int rt = rate_ticks(t), vt = step_zoom_ticks(idx);

    if (rt <= 0 || vt <= 0) return ZOOM_NO;
    if (vt >= rt && vt % rt == 0) return ZOOM_VIEW;
    if (rate_of_ticks(vt) < 0) return ZOOM_NO;
    /* Refining adds empty steps between the notes.  FWD plays them as the
     * same rhythm; every other playhead (REV, PING, RAND, ...) would walk
     * the new rests and change the sound, so those patterns stay at their
     * rate. */
    if (vt < rt && rt % vt == 0 && t->playhead == 0 &&
        (int)t->steps * (rt / vt) <= STEP_MAX_STEPS)
        return ZOOM_REFINE;
    if (pattern_empty(t)) return ZOOM_RERATE;
    return ZOOM_NO;
}

/* One stored step becomes f steps: the note keeps its time and its length
 * in ticks (LENGTH is in 1/32-step units, synced * ST glides rescale too). */
static void refine_cell(step_lane_cell_t *c, int f, int is_sample)
{
    c->v[STEP_PARAM_LEN] = (int16_t)clamp_int(
        c->v[STEP_PARAM_LEN] * f, SEQ_LANE_LEN32_MIN, SEQ_LANE_LEN32_MAX);
    if (!is_sample)
        c->v[STEP_PARAM_GLIDE] = (int16_t)seq_lane_glide_scale(
            c->v[STEP_PARAM_GLIDE], f);
    /* NUDGE is a fraction of a step: scale it to keep its ticks (a nudge
     * past half a new step is clamped there).  RATCH RATE is a note value
     * and stays. */
    c->v[STEP_PARAM_NUDGE] =
        (int16_t)clamp_int(c->v[STEP_PARAM_NUDGE] * f, -50, 50);
}

/* Refine the storage to `nr` (f times finer).  0 when the pattern would not
 * fit; nothing is changed then. */
static int lane_refine(step_lane_track_t *t, proj_pattern_t *pat, int nr,
                       int f, int is_sample)
{
    int old = (int)t->steps, n = old * f;

    if (f < 2 || n > STEP_MAX_STEPS) return 0;
    if (seq_lane_pattern_resize(&pat->lanes, n) < n) {
        (void)seq_lane_pattern_resize(&pat->lanes, old);
        return 0;
    }
    for (int lane = 0; lane < STEP_LANES; lane++) {
        memset(&t->cell[lane][old], 0,
               (size_t)(n - old) * sizeof t->cell[lane][0]);
        /* Highest first: a step's new slot s*f is never a source still to
         * be moved. */
        for (int s = old - 1; s >= 0; s--) {
            step_lane_cell_t c = t->cell[lane][s];
            int was_sel = sel_has(t, lane, s);

            memset(&t->cell[lane][s], 0, sizeof c);
            if (c.on) refine_cell(&c, f, is_sample);
            t->cell[lane][s * f] = c;
            if (was_sel) {
                t->sel_mask[lane][s >> 5] &= ~(1u << (s & 31));
                t->sel_mask[lane][(s * f) >> 5] |= 1u << ((s * f) & 31);
            }
        }
    }
    if (t->sel_step >= 0) t->sel_step = (int16_t)(t->sel_step * f);
    t->rate = (uint8_t)nr;
    t->steps = (uint16_t)n;
    pat->lanes.zoom = (uint8_t)nr;
    return 1;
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
    if ((c->link & STEP_LINK_ON) && !is_sample && (c->link & 7u) != (unsigned)lane)
        l->flags |= (uint8_t)(SEQ_LANE_FLAG_LINK |
                              ((c->link & 7u) << SEQ_LANE_LINK_SHIFT));
    l->cents = 0;
    l->note = (uint8_t)clamp_int(c->v[STEP_PARAM_NOTE], SEQ_LANE_NOTE_MIN,
                                 SEQ_LANE_NOTE_MAX);
    l->velocity = (uint8_t)clamp_int(c->v[STEP_PARAM_VEL], 1, 127);
    l->action = 0;
    seq_lane_set_action(l, c->v[STEP_PARAM_ACTION]);
    seq_lane_set_length_32(l, c->v[STEP_PARAM_LEN]);
    l->glide = is_sample
        ? (uint8_t)(clamp_int(c->v[STEP_PARAM_GLIDE], 1, 64) - 1)
        : (uint8_t)clamp_int(c->v[STEP_PARAM_GLIDE], 0, SEQ_GLIDE_MAX);
    l->ratchet = seq_lane_ratchet_pack(c->v[STEP_PARAM_RATCH],
                                       c->v[STEP_PARAM_RRATE]);
    l->rslope = (int8_t)clamp_int(c->v[STEP_PARAM_RSLOPE], -100, 100);
    l->rpitch = (int8_t)clamp_int(c->v[STEP_PARAM_RPITCH], -12, 12);
    l->nudge = (int8_t)clamp_int(c->v[STEP_PARAM_NUDGE], -50, 50);
    l->chance = (uint8_t)clamp_int(c->v[STEP_PARAM_CHANCE], 0, 100);
    l->jump = 0;
}

/* Keep the lane block's playback parameters aligned with the page: N, the
 * zoom and the playhead mode.  Without this the lane player would read the
 * pattern defaults (16 steps, 1/16, FWD) whatever the page shows. */
static void lane_sync_block(proj_pattern_t *pat, const step_lane_track_t *t)
{
    int got;

    if (!pat || !t) return;
    /* The rate is written only by a ZOOM refine / empty-pattern rerate,
     * never re-derived here, so a stale view can never re-time a pattern. */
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

static int live_clip_for(int track, const proj_pattern_t *pat)
{
    const ses_t *s = proj_get_session();
    int tr = clamp_track(track);

    if (!pat || !s || !s->live.attached) return -1;
    if (s->live.tr[tr].mirror != &pat->lanes) return -1;
    return s->live.tr[tr].clip >= 0 ? s->live.tr[tr].clip : -1;
}

/* Seed the lane cells from pat->lanes. */
void step_lane_enter(int track, proj_pattern_t *pat)
{
    step_lane_track_t *t = step_lane_track(track);
    int clip = live_clip_for(track, pat);
    int lane, step;

    if (s_ctx_track == track && s_ctx_pat == pat && clip == (int)s_ctx_clip)
        return;
    /* While playing with session attached, changing STEPS or PLAYHEAD flips
     * the active scratch mirror slot (pattern[0] <-> pattern[1]) for the SAME
     * underlying clip so the lane player rebinds.  Keep the selection and
     * lock dots intact when the clip and shape match. */
    if (s_ctx_track == track && pat && s_ctx_pat && clip >= 0 &&
        clip == (int)s_ctx_clip &&
        (int)pat->lanes.steps == (int)t->steps &&
        (int)pat->lanes.zoom == (int)t->rate &&
        (int)pat->lanes.playhead == (int)t->playhead) {
        s_ctx_pat = pat;
        return;
    }
    s_ctx_track = (int8_t)track;
    s_hint_track = (int8_t)clamp_track(track);
    s_ctx_clip = (int16_t)clip;
    s_ctx_pat = pat;
    sel_clear_all(t);
    memset(t->cell, 0, sizeof t->cell);
    if (!pat) return;

    t->playhead = (uint8_t)clamp_int((int)pat->lanes.playhead, 0, 10);
    /* The pattern owns the rate; the view keeps its ZOOM when it still
     * shows whole steps at that rate, else it opens at the rate itself. */
    t->rate = (uint8_t)clamp_int((int)pat->lanes.zoom, 0,
                                 SEQ_LANE_ZOOM_COUNT - 1);
    if (zoom_kind(t, t->zoom) != ZOOM_VIEW)
        t->zoom = (uint8_t)page_zoom_from_seq((int)t->rate);

    if (proj_pattern_has_lanes(pat)) {
        /* The pattern's real length decides the step count here too: a
         * demo pattern with lane data but a stale lanes.steps of 1 showed
         * and edited as one step (BUG_HUNT 44).  Cells past the lane
         * block's own count read as empty and are grown on first write. */
        uint32_t zt = (uint32_t)rate_ticks(t);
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
                c->v[STEP_PARAM_LEN] = (int16_t)seq_lane_length_32(l);
                c->v[STEP_PARAM_GLIDE] = (l->flags & SEQ_LANE_FLAG_SAMPLE)
                    ? (int16_t)clamp_int((int)l->glide + 1, 1, 64)
                    : (int16_t)l->glide;
                c->v[STEP_PARAM_RATCH] = (int16_t)seq_lane_ratchet_count(l);
                c->v[STEP_PARAM_RSLOPE] = l->rslope;
                c->v[STEP_PARAM_RPITCH] = l->rpitch;
                c->v[STEP_PARAM_RRATE] = (int16_t)seq_lane_ratchet_rate(l);
                c->v[STEP_PARAM_NUDGE] = l->nudge;
                c->v[STEP_PARAM_CHANCE] = l->chance;
                c->v[STEP_PARAM_ACTION] = (int16_t)seq_lane_action(l);
                if (seq_lane_link_src(l) >= 0)
                    c->link = (uint8_t)(STEP_LINK_ON | seq_lane_link_src(l));
            }
        }
        return;
    }

    {
        /* No lane data yet: the pattern's real length decides the step
         * count (BUG_HUNT 29, owner decision).  The lane block's `steps`
         * only counts when there is no length to go by; a stale 1 there
         * made a 16-step demo pattern show and edit as one step. */
        uint32_t ticks = (uint32_t)rate_ticks(t);
        int nsteps = pat->length
            ? (int)((pat->length + ticks / 2u) / ticks)
            : (int)pat->lanes.steps;

        t->steps = (uint16_t)clamp_int(nsteps, 1, STEP_MAX_STEPS);
    }
}

/* ------------------------------------------------------------- editing --- */

int step_lane_sel_count(int track)
{
    return (int)step_lane_track(track)->sel_count;
}

int step_lane_is_selected(int track, int lane, int step)
{
    return sel_has(step_lane_track(track), lane, step);
}

int step_lane_rate_ticks(int track)
{
    return rate_ticks(step_lane_track(track));
}

int step_lane_sel_value(int track, int param, int *mixed)
{
    step_lane_track_t *t = step_lane_track(track);
    const step_param_info_t *pi;
    int anchor = 0, have_val = 0, mix = 0;

    s_hint_track = (int8_t)clamp_track(track);

    if (mixed) *mixed = 0;
    if (param < 0 || param >= STEP_PARAM_COUNT) return 0;
    pi = &s_params[param];
    if (pi->global) {
        if (param == STEP_PARAM_ZOOM) return t->zoom;
        if (param == STEP_PARAM_STEPS) return step_lane_cols(track);
        if (param == STEP_PARAM_SCALE) return step_lane_chromatic(track);
        return t->playhead;
    }
    if (t->sel_count == 0u || t->sel_lane < 0 || t->sel_step < 0)
        return t->brush.v[param];
    if (t->sel_count == 1u) {
        if (t->cell[t->sel_lane][t->sel_step].on)
            return t->cell[t->sel_lane][t->sel_step].v[param];
        return t->brush.v[param];
    }
    if (t->cell[t->sel_lane][t->sel_step].on)
        anchor = t->cell[t->sel_lane][t->sel_step].v[param];
    else
        anchor = t->brush.v[param];
    for (int l = 0; l < STEP_LANES; l++) {
        for (int w = 0; w < STEP_MAX_STEPS / 32; w++) {
            uint32_t m = t->sel_mask[l][w];
            while (m) {
                int bit = __builtin_ctz(m);
                int s = w * 32 + bit;
                m &= m - 1u;
                if (!t->cell[l][s].on) continue;
                int v = t->cell[l][s].v[param];
                if (!have_val) {
                    have_val = 1;
                    anchor = v;
                } else if (v != anchor) {
                    mix = 1;
                }
            }
        }
    }
    if (t->cell[t->sel_lane][t->sel_step].on)
        anchor = t->cell[t->sel_lane][t->sel_step].v[param];
    if (mixed) *mixed = mix;
    return anchor;
}

int step_lane_value(int track, int lane, int step, int param)
{
    (void)lane;
    (void)step;
    return step_lane_sel_value(track, param, NULL);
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

static void clear_orphan_links(int track, proj_pattern_t *pat,
                               int lane, int step, int is_sample)
{
    step_lane_track_t *t = step_lane_track(track);
    uint8_t want = (uint8_t)(STEP_LINK_ON | (lane & 7));
    int n = t->steps < STEP_MAX_STEPS ? (int)t->steps : STEP_MAX_STEPS;

    for (int s = step + 1; s < n; s++) {
        for (int l = 0; l < STEP_LANES; l++) {
            step_lane_cell_t *c;
            if (l == lane) continue;
            c = &t->cell[l][s];
            if (c->on && c->link == want) {
                c->link = 0;
                c->v[STEP_PARAM_GLIDE] = 0;
                if (pat) lane_write(pat, l, s, c, is_sample);
            }
        }
        /* A note on `lane` at step `s` becomes the glide source for steps > s
         * (while links AT step `s` still sourced from `step`, because prev_on
         * searches strictly < s). */
        if (t->cell[lane][s].on) break;
    }
}

int step_lane_set(int track, proj_pattern_t *pat, int param, int value,
                  int is_sample)
{
    step_lane_track_t *t = step_lane_track(track);
    int lo, hi, v;

    s_hint_track = (int8_t)clamp_track(track);

    if (param < 0 || param >= STEP_PARAM_COUNT) return 0;
    lo = param_min(param, is_sample);
    hi = param_max(param, is_sample);
    if (param == STEP_PARAM_STEPS) hi = step_max_cols(t);
    v = clamp_int(value, lo, hi);
    if (param == STEP_PARAM_STEPS) {
        /* STEPS counts view columns: the length moves in whole columns. */
        int want = v * view_k(t);
        if (want == (int)t->steps) return 0;
        step_lane_set_steps(track, pat, want);
        return 1;
    }
    if (param == STEP_PARAM_ZOOM) {
        /* ZOOM is a view: it never changes the rate the pattern plays at. */
        int idx = step_lane_zoom_target(track, v, NULL);
        int kind;

        if (idx < 0) return 0;
        kind = zoom_kind(t, idx);
        if (kind == ZOOM_VIEW) {
            t->zoom = (uint8_t)idx;
            return 1;
        }
        if (!pat) return 0;
        {
            int rt = rate_ticks(t), vt = step_zoom_ticks(idx);
            int nr = rate_of_ticks(vt);

            if (kind == ZOOM_REFINE) {
                if (!lane_refine(t, pat, nr, rt / vt, is_sample)) return 0;
            } else {
                int n = clamp_int(((int)t->steps * rt + vt / 2) / vt, 1,
                                  STEP_MAX_STEPS);

                /* Empty, but cells past a shortened STEPS may linger. */
                for (int lane = 0; lane < STEP_LANES; lane++)
                    memset(t->cell[lane], 0, sizeof t->cell[lane]);
                t->rate = (uint8_t)nr;
                t->steps = (uint16_t)n;
                pat->lanes.zoom = (uint8_t)nr;
            }
            t->zoom = (uint8_t)idx;
            (void)proj_pattern_set_length(pat, (uint32_t)t->steps *
                                               (uint32_t)vt);
            step_lane_gen_commit(track, pat, is_sample);
        }
        return 1;
    }
    if (param == STEP_PARAM_PLAYHEAD) {
        step_lane_set_playhead(track, pat, v);
        return 1;
    }
    if (param == STEP_PARAM_SCALE) {
        /* The track's notes lock to the project scale or go chromatic
         * (STEP NOTE, PIANO rows, R-NOTE and the generators). */
        proj_project_t *p = proj_get();
        int tr = clamp_track(track);

        if (!p || v == step_lane_chromatic(track)) return 0;
        p->track[tr].ugen.scale = (uint8_t)(v ? SEQ_UGEN_SCALE_CHROMATIC
                                              : SEQ_UGEN_SCALE_LOCK);
        return 1;
    }
    if (t->sel_count > 1u) {
        int changed = 0;

        if (pat) lane_sync_block(pat, t);
        for (int l = 0; l < STEP_LANES; l++) {
            for (int w = 0; w < STEP_MAX_STEPS / 32; w++) {
                uint32_t m = t->sel_mask[l][w];
                while (m) {
                    int bit = __builtin_ctz(m);
                    int s = w * 32 + bit;
                    step_lane_cell_t *c = &t->cell[l][s];
                    m &= m - 1u;
                    if (!c->on || (int)c->v[param] == v) continue;
                    c->v[param] = (int16_t)v;
                    if (param == STEP_PARAM_GLIDE && !is_sample && v == 0)
                        c->link = 0;
                    c->lock |= (uint16_t)(1u << param);
                    if (pat) lane_write(pat, l, s, c, is_sample);
                    changed = 1;
                }
            }
        }
        if (changed) {
            if (pat) pat->used = 1;
            t->brush.v[param] = (int16_t)v;
        }
        return changed;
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
        if (param == STEP_PARAM_GLIDE && !is_sample && v == 0)
            c->link = 0;
        c->lock |= (uint16_t)(1u << param);
        cell_write(track, pat, t->sel_lane, t->sel_step, is_sample);
        /* Sticky brush (on EDIT ONLY): editing a single selected step copies
         * all 11 per-step note fields into the brush so newly placed notes
         * match the note just edited. */
        copy_cell_to_brush(t, c);
        return 1;
    }
    if (v == (int)t->brush.v[param]) return 0;
    t->brush.v[param] = (int16_t)v;
    return 1;
}

int step_lane_apply_delta(int track, proj_pattern_t *pat, int param,
                          int detents, int shift, int fine, int is_sample,
                          step_lane_undo_fn undo, void *user)
{
    step_lane_track_t *t = step_lane_track(track);

    s_hint_track = (int8_t)clamp_track(track);

    if (param < 0 || param >= STEP_PARAM_COUNT || detents == 0) return 0;
    if (s_params[param].global || t->sel_count <= 1u) {
        int cur = step_lane_sel_value(track, param, NULL);
        int next = step_lane_step_value_ex(param, cur, detents, shift, fine,
                                           is_sample);
        if (next == cur) return 0;
        if (undo && !s_params[param].global && t->sel_count == 1u)
            undo(user, pat);
        return step_lane_set(track, pat, param, next, is_sample);
    }
    /* Multi-select (sel_count > 1): relative for NOTE/VEL/LEN/NUDGE/RSLOPE/
     * RPITCH so chords/dynamics/durations move together; absolute for
     * GLIDE/SAMPLE/RATCH/RRATE/CHANCE/ACTION. */
    {
        int is_rel = (param == STEP_PARAM_NOTE || param == STEP_PARAM_VEL ||
                      param == STEP_PARAM_LEN || param == STEP_PARAM_NUDGE ||
                      param == STEP_PARAM_RSLOPE || param == STEP_PARAM_RPITCH);
        int abs_target = 0;
        int changed = 0;

        if (!is_rel) {
            int cur = step_lane_sel_value(track, param, NULL);
            abs_target = step_lane_step_value_ex(param, cur, detents, shift,
                                                 fine, is_sample);
        }
        for (int l = 0; l < STEP_LANES; l++) {
            for (int w = 0; w < STEP_MAX_STEPS / 32; w++) {
                uint32_t m = t->sel_mask[l][w];
                while (m) {
                    int bit = __builtin_ctz(m);
                    int s = w * 32 + bit;
                    step_lane_cell_t *c = &t->cell[l][s];
                    int nv;

                    m &= m - 1u;
                    if (!c->on) continue;
                    nv = is_rel
                        ? step_lane_step_value_ex(param, c->v[param], detents,
                                                  shift, fine, is_sample)
                        : abs_target;
                    if (nv == (int)c->v[param]) continue;
                    if (!changed) {
                        if (undo) undo(user, pat);
                        if (pat) lane_sync_block(pat, t);
                    }
                    c->v[param] = (int16_t)nv;
                    if (param == STEP_PARAM_GLIDE && !is_sample && nv == 0)
                        c->link = 0;
                    c->lock |= (uint16_t)(1u << param);
                    if (pat) lane_write(pat, l, s, c, is_sample);
                    changed = 1;
                }
            }
        }
        if (changed) {
            if (pat) pat->used = 1;
            t->brush.v[param] = (int16_t)step_lane_sel_value(track, param, NULL);
        }
        return changed;
    }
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
        c->link = 0;
        cell_write(track, pat, lane, step, is_sample);
        clear_orphan_links(track, pat, lane, step, is_sample);
        sel_remove(t, lane, step);
        return 2;
    }
    /* Stamp the brush defaults. */
    *c = t->brush;
    c->on = 1;
    c->lock = 0;
    c->link = 0;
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
        sel_clear_all(t);
        return 0;
    }
    if (t->sel_count == 1u && t->sel_lane == lane && t->sel_step == step) {
        sel_clear_all(t);
        return 0;
    }
    sel_clear_all(t);
    sel_add(t, lane, step);
    return 1;
}

void step_lane_clear_selection(int track)
{
    sel_clear_all(step_lane_track(track));
}

/* ---- the pad gesture, shared by LANES and PIANO ------------------------
 * A pad row maps to a note through the view: in LANES the row is the lane,
 * in PIANO the row is a pitch and the lane is looked up (or picked on
 * placement).  Everything else (tap, hold, Shift+tap, drag paint and the
 * two-pad link) is the same code. */
typedef struct {
    int piano;
} pad_view_t;

static int roll_lane_of(const step_lane_track_t *t, int step, int note)
{
    if (note < 0 || step < 0 || step >= STEP_MAX_STEPS) return -1;
    for (int lane = 0; lane < STEP_LANES; lane++)
        if (t->cell[lane][step].on && t->cell[lane][step].v[STEP_PARAM_NOTE] == note)
            return lane;
    return -1;
}

static int pad_find_note(const step_lane_track_t *t, int piano, int row,
                         int note, int col, int *step)
{
    int s0, s1;

    col_span(t, col, &s0, &s1);
    if (step) *step = s0;
    for (int s = s0; s < s1; s++) {
        int lane = piano ? roll_lane_of(t, s, note)
                         : (t->cell[row][s].on ? row : -1);

        if (lane >= 0) {
            if (step) *step = s;
            return lane;
        }
    }
    return -1;
}

/* The pad API works in view columns: a column is col_span()'s stored
 * steps.  The lane and stored step of the first note under (row, col), or
 * -1 (then *step is the column's first step). */
static int pad_find(const pad_view_t *pv, int track, int row, int col,
                    int *step)
{
    step_lane_track_t *t = step_lane_track(track);
    int note = pv->piano ? step_roll_row_note(track, row) : -1;

    return pad_find_note(t, pv->piano, row, note, col, step);
}

static int pad_lane(const pad_view_t *pv, int track, int row, int col)
{
    return pad_find(pv, track, row, col, NULL);
}

static int roll_place(int track, proj_pattern_t *pat, int row, int step,
                      int is_sample);

static int link_check(int track, int lane_a, int step_a, int lane_b,
                      int step_b, int is_sample);

/* PIANO: a free lane (not on, not user-locked) is left on the column's
 * first step. */
static int roll_room(int track, int col)
{
    step_lane_track_t *t = step_lane_track(track);
    int lane, step, s1;

    col_span(t, col, &step, &s1);
    if (step >= s1) return 0;
    for (lane = 0; lane < STEP_LANES; lane++)
        if (!t->cell[lane][step].on &&
            !(t->cell[lane][step].lock & STEP_LANE_USER_LOCK))
            return 1;
    return 0;
}

/* Would a tap/select on this pad change the pattern?  Undo is pushed only
 * then, so a refused gesture does not leave an empty undo step. */
static int pad_changes(const pad_view_t *pv, int track, int row, int step)
{
    return !pv->piano || pad_lane(pv, track, row, step) >= 0 ||
           roll_room(track, step);
}

/* Tap: erase the notes under the pad (every one of this row in the column),
 * or place one on the column's first step.  1 placed, 2 erased,
 * STEP_PAD_FULL, or 0. */
static int pad_tap(const pad_view_t *pv, int track, proj_pattern_t *pat,
                   int row, int col, int is_sample)
{
    step_lane_track_t *t = step_lane_track(track);
    int note = pv->piano ? step_roll_row_note(track, row) : -1;
    int s0, s1, hit = 0;

    col_span(t, col, &s0, &s1);
    if (s0 >= s1) return 0;
    for (int s = s0; s < s1; s++) {
        int lane = pv->piano ? step_roll_lane_of(track, s, note)
                             : (t->cell[row][s].on ? row : -1);

        if (lane < 0) continue;
        (void)step_lane_tap(track, pat, lane, s, is_sample);
        hit = 1;
    }
    if (hit) return 2;
    if (!pv->piano) return step_lane_tap(track, pat, row, s0, is_sample);
    return roll_place(track, pat, row, s0, is_sample);
}

/* Select the (first) note under the pad for Step Lock.  An empty PIANO pad
 * places its note first (it needs a lane to lock). */
static int pad_select(const pad_view_t *pv, int track, proj_pattern_t *pat,
                      int row, int col, int is_sample)
{
    int step, lane = pad_find(pv, track, row, col, &step);

    if (!pv->piano) {
        (void)step_lane_select(track, row, step);
        return 3;
    }
    if (lane < 0) {
        int rc = roll_place(track, pat, row, step, is_sample);

        if (rc != 1) return rc;
        lane = pad_find(pv, track, row, col, &step);
        if (lane < 0) return 0;
    }
    (void)step_lane_select(track, lane, step);
    return 3;
}

static int pad_is_selected_note(const step_lane_track_t *t, int piano,
                                int row, int note, int col)
{
    int s0, s1;

    col_span(t, col, &s0, &s1);
    for (int s = s0; s < s1; s++) {
        int lane = piano ? roll_lane_of(t, s, note)
                         : (t->cell[row][s].on ? row : -1);
        if (lane >= 0 && sel_has(t, lane, s)) return 1;
    }
    return !piano && t->sel_count == 1u &&
           t->sel_lane == row && t->sel_step >= s0 && t->sel_step < s1;
}

/* Check if any ON cell under pad (row, col) is currently selected. */
static int pad_is_selected(const pad_view_t *pv, int track, int row, int col)
{
    step_lane_track_t *t = step_lane_track(track);
    int note = pv->piano ? step_roll_row_note(track, row) : -1;

    return pad_is_selected_note(t, pv->piano, row, note, col);
}

/* Add or remove all ON notes under pad (row, col) to/from sel_mask.
 * Returns count of ON notes touched. */
static int pad_sel_modify(const pad_view_t *pv, int track, int row, int col,
                          int add)
{
    step_lane_track_t *t = step_lane_track(track);
    int note = pv->piano ? step_roll_row_note(track, row) : -1;
    int s0, s1, n = 0;

    col_span(t, col, &s0, &s1);
    for (int s = s0; s < s1; s++) {
        int lane = pv->piano ? step_roll_lane_of(track, s, note)
                             : (t->cell[row][s].on ? row : -1);
        if (lane < 0) continue;
        if (add) sel_add(t, lane, s);
        else     sel_remove(t, lane, s);
        n++;
    }
    return n;
}

/* Drop a single empty-slot selection before adding real notes into a set. */
static void sel_drop_empty(step_lane_track_t *t)
{
    if (t->sel_count == 1u && t->sel_lane >= 0 && t->sel_step >= 0 &&
        !t->cell[t->sel_lane][t->sel_step].on)
        sel_clear_all(t);
}

/* `step` below is a view column (pad_find/pad_tap map it to stored steps). */
static int pad_core(const pad_view_t *pv, step_lane_gesture_t *g, int track,
                    proj_pattern_t *pat, int row, int step, int down,
                    uint32_t now_ms, int shift, int is_sample,
                    step_lane_undo_fn undo, void *user)
{
    step_lane_track_t *t = step_lane_track(track);

    if (!g || !pat || row < 0 || row >= STEP_LANES) return 0;
    if (step < 0 || step >= step_lane_cols(track)) return 0;
    if (down) {
        if (shift) {
            /* Second pad while first Shift pad is held: marquee box select. */
            if (g->down && g->shift_sel) {
                int r0 = g->lane < row ? g->lane : row;
                int r1 = g->lane > row ? g->lane : row;
                int c0 = g->col < step ? g->col : step;
                int c1 = g->col > step ? g->col : step;

                g->shift_boxed = 1;
                sel_drop_empty(t);
                for (int r = r0; r <= r1; r++) {
                    for (int c = c0; c <= c1; c++)
                        (void)pad_sel_modify(pv, track, r, c, 1);
                }
                return t->sel_count > 0u ? 3 : 0;
            }
            /* First Shift pad down: additive multi-select toggle (adding
             * fires immediately on down; deselecting an already-selected pad
             * defers to up so holding it can still start a box select). */
            g->down = 1;
            g->shift_sel = 1;
            g->shift_boxed = 0;
            g->dragged = 0;
            g->pair = 0;
            g->lane = (int8_t)row;
            g->col = (int16_t)step;
            g->ms = now_ms;
            if (pad_lane(pv, track, row, step) >= 0) {
                if (pad_is_selected(pv, track, row, step)) {
                    g->shift_was_sel = 1;
                    return 3;
                }
                g->shift_was_sel = 0;
                sel_drop_empty(t);
                (void)pad_sel_modify(pv, track, row, step, 1);
                return 3;
            }
            /* Empty pad with Shift: when nothing is selected yet, preserve
             * single empty-step Lock (and PIANO place+select); when notes are
             * already selected, keep as potential box corner without adding an
             * empty cell to the multi-selection. */
            g->shift_was_sel = 0;
            if (t->sel_count == 0u ||
                (t->sel_count == 1u && t->sel_lane >= 0 && t->sel_step >= 0 &&
                 !t->cell[t->sel_lane][t->sel_step].on)) {
                if (pv->piano && undo && roll_room(track, step))
                    undo(user, pat);
                return pad_select(pv, track, pat, row, step, is_sample);
            }
            return 0;
        }
        if (g->down && g->shift_sel) {
            g->down = 0;
            g->shift_sel = 0;
            g->shift_was_sel = 0;
            g->shift_boxed = 0;
        }
        if (g->down && g->pair) {
            /* A third pad: the pair was the start of a drag along a row. */
            if (row == g->lane && g->lane2 == g->lane) {
                g->pair = 0;
                g->dragged = 1;
                g->paint = 2;
                if (undo) undo(user, pat);
                (void)pad_tap(pv, track, pat, g->lane, g->col, is_sample);
                (void)pad_tap(pv, track, pat, g->lane2, g->col2, is_sample);
                if (pad_lane(pv, track, row, step) >= 0)
                    (void)pad_tap(pv, track, pat, row, step, is_sample);
                return 2;
            }
            return 0;
        }
        if (g->down && !g->dragged) {
            if (g->col == step) return 0;
            /* Two notes held together: a link, decided on release. */
            if (pad_lane(pv, track, g->lane, g->col) >= 0 &&
                pad_lane(pv, track, row, step) >= 0) {
                g->pair = 1;
                g->lane2 = (int8_t)row;
                g->col2 = (int16_t)step;
                g->ms2 = now_ms;
                return 0;
            }
            if (g->lane != row) return 0;
            {
                int first = g->col;

                g->dragged = 1;
                g->paint = (uint8_t)(pad_lane(pv, track, row, first) >= 0 ? 2 : 1);
                if (undo) undo(user, pat);
                (void)pad_tap(pv, track, pat, row, first, is_sample);
            }
        }
        if (g->dragged && g->lane == row) {
            int on = pad_lane(pv, track, row, step) >= 0;

            if ((g->paint == 1 && !on) || (g->paint == 2 && on)) {
                int rc = pad_tap(pv, track, pat, row, step, is_sample);
                return rc == STEP_PAD_FULL ? rc : ((g->paint == 1) ? 1 : 2);
            }
            return 0;
        }
        if (!g->down) {
            g->down = 1;
            g->lane = (int8_t)row;
            g->col = (int16_t)step;
            g->ms = now_ms;
            g->dragged = 0;
            g->pair = 0;
            g->shift_sel = 0;
        }
        return 0;
    }
    if (g->down && g->shift_sel) {
        if (g->lane == row && g->col == step) {
            int do_desel = g->shift_was_sel && !g->shift_boxed;

            g->down = 0;
            g->shift_sel = 0;
            g->shift_was_sel = 0;
            g->shift_boxed = 0;
            if (do_desel) {
                (void)pad_sel_modify(pv, track, row, step, 0);
                return 3;
            }
        }
        return 0;
    }
    if (g->down && g->pair &&
        ((g->lane == row && g->col == step) ||
         (g->lane2 == row && g->col2 == step))) {
        uint32_t held = now_ms - g->ms2;
        int sa = 0, sb = 0;
        int la = pad_find(pv, track, g->lane, g->col, &sa);
        int lb = pad_find(pv, track, g->lane2, g->col2, &sb);

        g->pair = 0;
        g->down = 0;
        g->dragged = 0;
        if (held >= STEP_LINK_HOLD_MS) {
            if (la < 0 || lb < 0) return 0;
            {
                int bad = link_check(track, la, sa, lb, sb, is_sample);

                if (bad) return bad < 0 ? 0 : bad;
            }
            if (undo) undo(user, pat);
            return step_lane_link(track, pat, la, sa, lb, sb, is_sample);
        }
        /* A quick second pad on the same row is a two-step drag. */
        if (g->lane == g->lane2) {
            if (undo) undo(user, pat);
            (void)pad_tap(pv, track, pat, g->lane, g->col, is_sample);
            (void)pad_tap(pv, track, pat, g->lane2, g->col2, is_sample);
            return 2;
        }
        return 0;
    }
    if (g->down && g->lane == row && (g->col == step || g->dragged)) {
        uint32_t held = now_ms - g->ms;
        int was_dragged = g->dragged;

        g->down = 0;
        g->dragged = 0;
        if (was_dragged || g->col != step) return 0;
        if (held >= 350u) {
            if (pv->piano && undo && pad_lane(pv, track, row, step) < 0 &&
                roll_room(track, step))
                undo(user, pat);
            return pad_select(pv, track, pat, row, step, is_sample);
        }
        if (undo && pad_changes(pv, track, row, step)) undo(user, pat);
        {
            int rc = pad_tap(pv, track, pat, row, step, is_sample);

            /* Placing a new note moves cleanly back to BRUSH with the sticky
             * brush defaults; tapping a lit pad keeps erase-as-is. */
            if (rc == 1 && t->sel_count > 0u) sel_clear_all(t);
            return rc;
        }
    }
    return 0;
}

int step_lane_pad(step_lane_gesture_t *g, int track, proj_pattern_t *pat,
                  int lane, int step, int down, uint32_t now_ms, int shift,
                  int is_sample, step_lane_undo_fn undo, void *user)
{
    static const pad_view_t lanes = { 0 };

    return pad_core(&lanes, g, track, pat, lane, step, down, now_ms, shift,
                    is_sample, undo, user);
}

int step_roll_pad(step_lane_gesture_t *g, int track, proj_pattern_t *pat,
                  int row, int step, int down, uint32_t now_ms, int shift,
                  int is_sample, step_lane_undo_fn undo, void *user)
{
    static const pad_view_t piano = { 1 };

    if (down && step_roll_row_note(track, row) < 0 &&
        !(g && g->down && g->dragged))
        return 0;
    return pad_core(&piano, g, track, pat, row, step, down, now_ms, shift,
                    is_sample, undo, user);
}

/* ---- glide links ---------------------------------------------------------- */

int step_lane_glide_src(int track, int lane, int step)
{
    step_lane_track_t *t = step_lane_track(track);
    const step_lane_cell_t *c;

    if (lane < 0 || lane >= STEP_LANES || step < 0 || step >= STEP_MAX_STEPS)
        return -1;
    c = &t->cell[lane][step];
    if (!c->on || c->v[STEP_PARAM_GLIDE] <= 0) return -1;
    if (c->link & STEP_LINK_ON) return (int)(c->link & 7u);
    return lane;
}

/* The last note before `step` in `lane` (no wrap), or -1. */
static int prev_on(const step_lane_track_t *t, int lane, int step)
{
    int s;

    for (s = step - 1; s >= 0; s--)
        if (t->cell[lane][s].on) return s;
    return -1;
}

/* 0 if the two notes can link, a STEP_PAD_* refusal, or -1 (bad input). */
static int link_check(int track, int lane_a, int step_a, int lane_b,
                      int step_b, int is_sample)
{
    step_lane_track_t *t = step_lane_track(track);

    if (lane_a < 0 || lane_a >= STEP_LANES ||
        lane_b < 0 || lane_b >= STEP_LANES ||
        step_a < 0 || step_a >= STEP_MAX_STEPS ||
        step_b < 0 || step_b >= STEP_MAX_STEPS)
        return -1;
    if (step_a == step_b) return STEP_PAD_SAME_STEP;
    if (step_b < step_a) {
        int tl = lane_a, ts = step_a;

        lane_a = lane_b; step_a = step_b;
        lane_b = tl; step_b = ts;
    }
    if (!t->cell[lane_a][step_a].on || !t->cell[lane_b][step_b].on) return -1;
    if (is_sample) return STEP_PAD_NO_GLIDE;
    /* Only consecutive notes glide: A must be its lane's last note before B. */
    if (prev_on(t, lane_a, step_b) != step_a) return STEP_PAD_NOT_NEXT;
    return 0;
}

int step_lane_link(int track, proj_pattern_t *pat, int lane_a, int step_a,
                   int lane_b, int step_b, int is_sample)
{
    step_lane_track_t *t = step_lane_track(track);
    step_lane_cell_t *b;
    int src, glide, lane_b0, bad;

    if (!pat) return 0;
    bad = link_check(track, lane_a, step_a, lane_b, step_b, is_sample);
    if (bad) return bad < 0 ? 0 : bad;
    if (step_b < step_a) {
        int tl = lane_a, ts = step_a;

        lane_a = lane_b; step_a = step_b;
        lane_b = tl; step_b = ts;
    }
    lane_b0 = lane_b;

    b = &t->cell[lane_b][step_b];
    src = step_lane_glide_src(track, lane_b, step_b);
    if (src == lane_a) {
        /* Already gliding from A: unlink. */
        b->v[STEP_PARAM_GLIDE] = 0;
        b->link = 0;
        b->lock |= (uint16_t)(1u << STEP_PARAM_GLIDE);
        cell_write(track, pat, lane_b, step_b, is_sample);
        return STEP_PAD_UNLINKED;
    }
    glide = b->v[STEP_PARAM_GLIDE] > 0 ? b->v[STEP_PARAM_GLIDE]
          : (t->brush.v[STEP_PARAM_GLIDE] > 0 ? t->brush.v[STEP_PARAM_GLIDE]
                                               : 10);
    if (lane_b != lane_a && !t->cell[lane_a][step_b].on &&
        !(t->cell[lane_a][step_b].lock & STEP_LANE_USER_LOCK)) {
        /* First link: B moves into A's lane. */
        step_lane_cell_t moved = *b;
        int was_sel = sel_has(t, lane_b, step_b);

        b->on = 0;
        b->lock = 0;
        b->link = 0;
        cell_write(track, pat, lane_b, step_b, is_sample);
        if (was_sel) {
            sel_remove(t, lane_b, step_b);
            sel_add(t, lane_a, step_b);
        }
        lane_b = lane_a;
        b = &t->cell[lane_b][step_b];
        *b = moved;
    }
    b->v[STEP_PARAM_GLIDE] = (int16_t)clamp_int(glide, 1, SEQ_GLIDE_MAX);
    b->lock |= (uint16_t)(1u << STEP_PARAM_GLIDE);
    b->link = (lane_b == lane_a) ? 0u : (uint8_t)(STEP_LINK_ON | lane_a);
    cell_write(track, pat, lane_b, step_b, is_sample);
    /* RELINKED only when B already glided from another lane (a plain glide
     * from its own lane is not a link). */
    return (src >= 0 && src != lane_b0) ? STEP_PAD_RELINKED : STEP_PAD_LINKED;
}

/* ---- views ----------------------------------------------------------------- */

#define VIEW_FOLLOW 0xFFu
static uint8_t s_view_default;
static uint8_t s_view_shown[PROJ_TRACKS];   /* the view last published */
static uint8_t s_view[PROJ_TRACKS] = {
    VIEW_FOLLOW, VIEW_FOLLOW, VIEW_FOLLOW, VIEW_FOLLOW,
    VIEW_FOLLOW, VIEW_FOLLOW, VIEW_FOLLOW, VIEW_FOLLOW,
    VIEW_FOLLOW, VIEW_FOLLOW, VIEW_FOLLOW, VIEW_FOLLOW,
    VIEW_FOLLOW, VIEW_FOLLOW, VIEW_FOLLOW, VIEW_FOLLOW
};
/* PIANO: the MIDI note of the bottom row; INT16_MIN = not placed yet. */
static int16_t s_roll_base[PROJ_TRACKS] = {
    INT16_MIN, INT16_MIN, INT16_MIN, INT16_MIN,
    INT16_MIN, INT16_MIN, INT16_MIN, INT16_MIN,
    INT16_MIN, INT16_MIN, INT16_MIN, INT16_MIN,
    INT16_MIN, INT16_MIN, INT16_MIN, INT16_MIN
};

static int (*s_view_default_fn)(void);

void step_lane_set_view_default(int view)
{
    s_view_default = (uint8_t)(view == STEP_VIEW_PIANO);
}

void step_lane_set_view_default_source(int (*fn)(void))
{
    s_view_default_fn = fn;
}

static int clamp_track(int track)
{
    return (track < 0 || track >= PROJ_TRACKS) ? 0 : track;
}

/* The default view as last seen: a change (SETTINGS > STEP VIEW) drops
 * every per-track Shift+VIEW choice, so the menu sets all tracks. */
static uint8_t s_view_default_seen = VIEW_FOLLOW;

static int view_default(void)
{
    int d = s_view_default_fn
          ? (s_view_default_fn() == STEP_VIEW_PIANO ? STEP_VIEW_PIANO
                                                    : STEP_VIEW_LANES)
          : (int)s_view_default;

    if ((uint8_t)d != s_view_default_seen) {
        if (s_view_default_seen != VIEW_FOLLOW)
            memset(s_view, VIEW_FOLLOW, sizeof s_view);
        s_view_default_seen = (uint8_t)d;
    }
    return d;
}

int step_lane_view(int track, int is_drum)
{
    int d = view_default();

    track = clamp_track(track);
    if (s_view[track] != VIEW_FOLLOW) return (int)s_view[track];
    if (is_drum) return STEP_VIEW_LANES;
    return d;
}

int step_lane_toggle_view(int track, int is_drum)
{
    int v = step_lane_view(track, is_drum) == STEP_VIEW_PIANO
          ? STEP_VIEW_LANES : STEP_VIEW_PIANO;

    s_view[clamp_track(track)] = (uint8_t)v;
    return v;
}

static void roll_scale(int track, seq_scale_t *sc)
{
    step_lane_track_scale(track, sc);
}

static int deg_note(const seq_scale_t *sc, int deg)
{
    return 12 + seq_scale_degree(sc, deg);
}

/* The lowest scale degree whose note is >= `note`. */
static int note_deg(const seq_scale_t *sc, int note)
{
    int lo = -16, hi = 160;     /* deg_note rises with d: binary search */

    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;  /* floors, also below 0 */

        if (deg_note(sc, mid) >= note) hi = mid;
        else lo = mid + 1;
    }
    return lo;
}

static int roll_base(int track, const seq_scale_t *sc)
{
    step_lane_track_t *t = step_lane_track(track);
    /* Bottom row no lower than C1, top row no higher than C6. */
    int lo = note_deg(sc, SEQ_LANE_NOTE_MIN);
    int hi = note_deg(sc, SEQ_LANE_NOTE_MAX) - (STEP_LANES - 1);
    int b;

    track = clamp_track(track);
    if (s_roll_base[track] == INT16_MIN)
        /* First look: the brush note sits on the fifth row from the top. */
        b = note_deg(sc, t->brush.v[STEP_PARAM_NOTE]) - 3;
    else
        /* Kept as a pitch, so a scale change does not jump octaves. */
        b = note_deg(sc, s_roll_base[track]);
    if (b < lo) b = lo;
    if (b > hi) b = hi;
    s_roll_base[track] = (int16_t)deg_note(sc, b);
    return b;
}

static void roll_rows(int track, seq_scale_t *sc, int rows[STEP_LANES])
{
    int base;

    roll_scale(track, sc);
    base = roll_base(track, sc);
    for (int r = 0; r < STEP_LANES; r++) {
        int n = deg_note(sc, base + (STEP_LANES - 1 - r));

        rows[r] = (n >= SEQ_LANE_NOTE_MIN && n <= SEQ_LANE_NOTE_MAX) ? n : -1;
    }
}

int step_roll_row_note(int track, int row)
{
    seq_scale_t sc;
    int n;

    if (row < 0 || row >= STEP_LANES) return -1;
    roll_scale(track, &sc);
    n = deg_note(&sc, roll_base(track, &sc) + (STEP_LANES - 1 - row));
    if (n < SEQ_LANE_NOTE_MIN || n > SEQ_LANE_NOTE_MAX) return -1;
    return n;
}

int step_roll_row_is_root(int track, int row)
{
    seq_scale_t sc;
    int n = step_roll_row_note(track, row);

    if (n < 0) return 0;
    roll_scale(track, &sc);
    return ((n - (int)sc.root) % 12 + 12) % 12 == 0;
}

void step_roll_scroll(int track, int rows)
{
    seq_scale_t sc;

    roll_scale(track, &sc);
    track = clamp_track(track);
    s_roll_base[track] = (int16_t)deg_note(&sc, roll_base(track, &sc) + rows);
    (void)roll_base(track, &sc);
}

/* PIANO follows the page's notes: on opening the view, when they are not
 * all on the eight rows, and later whenever they change (a generator
 * refill, a new page) and none of them is on the rows, the lowest one goes
 * to the bottom row.  A generator writes around its own ROOT, far from the
 * brush note.  Scrolling away from unchanged notes is left alone. */
static uint32_t s_roll_sig[PROJ_TRACKS];

static void roll_follow(int track, int first, int opened)
{
    step_lane_track_t *t = step_lane_track(track);
    int lo = 128, hi = -1, vis_lo, vis_hi, deg, lane, shown = 0;
    int k = view_k(t), step;
    uint32_t sig = 2166136261u;
    seq_scale_t sc;
    int rows[STEP_LANES];
    int tr = clamp_track(track);

    roll_rows(track, &sc, rows);
    vis_lo = rows[STEP_LANES - 1];
    vis_hi = rows[0];
    /* `first` is a column: the pads show its stored steps on. */
    for (step = first * k; step < (first + STEP_PAGE_STEPS) * k; step++) {
        if (step < 0 || step >= STEP_MAX_STEPS) continue;
        for (lane = 0; lane < STEP_LANES; lane++) {
            int n;

            if (!t->cell[lane][step].on) continue;
            n = t->cell[lane][step].v[STEP_PARAM_NOTE];
            sig = (sig ^ (uint32_t)(step * 128 + n)) * 16777619u;
            if (n < lo) lo = n;
            if (n > hi) hi = n;
            if (vis_lo >= 0 && vis_hi >= 0 && n >= vis_lo && n <= vis_hi)
                shown = 1;
        }
    }
    if (!opened && sig == s_roll_sig[tr]) return;
    s_roll_sig[tr] = sig;
    if (hi < 0) return;
    if (opened ? (vis_lo >= 0 && vis_hi >= 0 && lo >= vis_lo && hi <= vis_hi)
               : shown)
        return;
    deg = note_deg(&sc, lo);
    if (deg_note(&sc, deg) > lo) deg--;    /* off-scale: the row below it */
    s_roll_base[tr] = (int16_t)deg_note(&sc, deg);
    (void)roll_base(tr, &sc);
}

int step_roll_lane_of(int track, int step, int note)
{
    return roll_lane_of(step_lane_track(track), step, note);
}

static void format_roll_range(const int rows[STEP_LANES], char *out, size_t cap)
    __attribute__((noinline));
static void format_roll_range(const int rows[STEP_LANES], char *out, size_t cap)
{
    int lo = -1, hi = -1;

    if (!out || cap == 0) return;
    for (int r = STEP_LANES - 1; r >= 0; r--) {
        int n = rows[r];

        if (n < 0) continue;
        if (lo < 0) lo = n;
        hi = n;
    }
    if (lo < 0) {
        ui_snprintf(out, cap, "---");
        return;
    }
    ui_snprintf(out, cap, "%s%d-%s%d", s_note_names[lo % 12], lo / 12 - 1,
                s_note_names[hi % 12], hi / 12 - 1);
}

void step_roll_range(int track, char *out, size_t cap)
{
    seq_scale_t sc;
    int rows[STEP_LANES];

    roll_rows(track, &sc, rows);
    format_roll_range(rows, out, cap);
}

/* PIANO placement: the row's note goes into a free lane on that step, the
 * one whose last earlier note is nearest in pitch (a melody stays in one
 * lane); lanes with no earlier note come next, lowest first. */
static int roll_place(int track, proj_pattern_t *pat, int row, int step,
                      int is_sample)
{
    step_lane_track_t *t = step_lane_track(track);
    int note = step_roll_row_note(track, row);
    int lane, best = -1, best_d = 0x7FFF;

    if (note < 0 || step < 0 || step >= STEP_MAX_STEPS) return 0;
    for (lane = 0; lane < STEP_LANES; lane++) {
        int ps, d;

        if (t->cell[lane][step].on ||
            (t->cell[lane][step].lock & STEP_LANE_USER_LOCK))
            continue;
        ps = prev_on(t, lane, step);
        d = ps >= 0 ? t->cell[lane][ps].v[STEP_PARAM_NOTE] - note : 0x4000;
        if (d < 0) d = -d;
        if (d < best_d) { best_d = d; best = lane; }
    }
    if (best < 0) return STEP_PAD_FULL;
    if (step_lane_tap(track, pat, best, step, is_sample) != 1) return 0;
    t->cell[best][step].v[STEP_PARAM_NOTE] = (int16_t)note;
    /* The brush NOTE tile shows the last pitch placed, not a stale default. */
    t->brush.v[STEP_PARAM_NOTE] = (int16_t)note;
    cell_write(track, pat, best, step, is_sample);
    return 1;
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
    int ticks = rate_ticks(t);
    int maxs = (int)(STEP_PAT_MAX_TICKS / (uint32_t)ticks);
    int old_steps = (int)t->steps;

    if (maxs > STEP_MAX_STEPS) maxs = STEP_MAX_STEPS;
    if (maxs < 1) maxs = 1;
    steps = clamp_int(steps, 1, maxs);
    t->steps = (uint16_t)steps;
    if (steps < old_steps) {
        /* Pages past the new page count are released by seq_lane_pattern_resize
         * and ses_clip_resize; drop them from s_lane (and pat->lanes) too so
         * regrowing STEPS never lights ghost notes that play silence. */
        int keep = ((steps + SEQ_LANE_STEPS - 1) / SEQ_LANE_STEPS) *
                   SEQ_LANE_STEPS;
        if (keep < STEP_MAX_STEPS) {
            for (int l = 0; l < STEP_LANES; l++) {
                memset(&t->cell[l][keep], 0,
                       (size_t)(STEP_MAX_STEPS - keep) * sizeof t->cell[l][0]);
                if (pat) {
                    for (int s = keep; s < old_steps && s < STEP_MAX_STEPS; s++) {
                        seq_lane_step_t *lc = seq_lane_cell(&pat->lanes, l, s);
                        if (lc) lc->flags = 0u;
                    }
                }
            }
        }
    }
    if (t->sel_count > 0u) {
        for (int l = 0; l < STEP_LANES; l++) {
            for (int s = steps; s < STEP_MAX_STEPS; s++)
                if (sel_has(t, l, s)) sel_remove(t, l, s);
        }
    }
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

int step_lane_view_k(int track)
{
    return view_k(step_lane_track(track));
}

int step_lane_cols(int track)
{
    step_lane_track_t *t = step_lane_track(track);
    int k = view_k(t);

    return ((int)t->steps + k - 1) / k;
}

int step_lane_col_on(int track, int lane, int col)
{
    step_lane_track_t *t = step_lane_track(track);
    int s0, s1;

    if (lane < 0 || lane >= STEP_LANES) return 0;
    col_span(t, col, &s0, &s1);
    for (int s = s0; s < s1; s++)
        if (t->cell[lane][s].on) return 1;
    return 0;
}

int step_lane_col_user_locked(int track, int lane, int col)
{
    step_lane_track_t *t = step_lane_track(track);
    int s0, s1;

    if (lane < 0 || lane >= STEP_LANES) return 0;
    col_span(t, col, &s0, &s1);
    for (int s = s0; s < s1; s++)
        if (t->cell[lane][s].lock & STEP_LANE_USER_LOCK) return 1;
    return 0;
}

static int col_locked(const step_lane_track_t *t, int lane, int col)
{
    int s0, s1;

    col_span(t, col, &s0, &s1);
    for (int s = s0; s < s1; s++)
        if (t->cell[lane][s].on && t->cell[lane][s].lock) return 1;
    return 0;
}

int step_lane_selected_col(int track, int *lane, int *col)
{
    step_lane_track_t *t = step_lane_track(track);
    int sel = t->sel_lane >= 0 && t->sel_step >= 0;

    if (lane) *lane = sel ? t->sel_lane : -1;
    if (col) *col = sel ? t->sel_step / view_k(t) : -1;
    return sel;
}

int step_lane_select_col(int track, int lane, int col)
{
    step_lane_track_t *t = step_lane_track(track);
    int s0, s1;

    col_span(t, col, &s0, &s1);
    if (lane < 0 || lane >= STEP_LANES || s0 >= s1)
        return step_lane_select(track, -1, -1);
    for (int s = s0; s < s1; s++)
        if (t->cell[lane][s].on) return step_lane_select(track, lane, s);
    return step_lane_select(track, lane, s0);
}

int step_lane_zoom_target(int track, int want, int *rewrites)
{
    step_lane_track_t *t = step_lane_track(track);
    int n = step_zoom_count(), cur = (int)t->zoom, dir;

    if (rewrites) *rewrites = 0;
    want = clamp_int(want, 0, n - 1);
    if (want == cur) return -1;
    dir = want > cur ? 1 : -1;
    for (int i = want; i >= 0 && i < n; i += dir) {
        int kind = zoom_kind(t, i);

        if (kind == ZOOM_NO) continue;
        if (rewrites) *rewrites = kind != ZOOM_VIEW;
        return i;
    }
    return -1;
}

int step_lane_page_count(int track)
{
    return (step_lane_cols(track) + STEP_PAGE_STEPS - 1) / STEP_PAGE_STEPS;
}

int step_lane_clamp_first(int track, int first)
{
    int max = step_lane_cols(track) - STEP_PAGE_STEPS;

    if (first > max) first = max;
    if (first < 0) first = 0;
    return first;
}

int step_lane_zoom(int track)
{
    return step_lane_track(track)->zoom;
}

int step_lane_playhead(int track)
{
    return step_lane_track(track)->playhead;
}

static void paste_sanitize_cell(const step_lane_track_t *t,
                                step_lane_cell_t *c,
                                int is_sample, int drop_link)
    __attribute__((noinline));
static void paste_sanitize_cell(const step_lane_track_t *t,
                                step_lane_cell_t *c,
                                int is_sample, int drop_link)
{
    if (!c->on) {
        c->link = 0;
        return;
    }
    if (s_clip_is_sample != (uint8_t)(is_sample != 0)) {
        c->v[STEP_PARAM_GLIDE] = is_sample
            ? (int16_t)clamp_int(t->brush.v[STEP_PARAM_GLIDE], 1, 64)
            : 0;
        c->link = 0;
    } else if (is_sample || drop_link) {
        c->link = 0;
    }
}

int step_lane_copy(int track, int first)
{
    step_lane_track_t *t = step_lane_track(track);
    const proj_project_t *p = proj_get();
    int lane = -1, step = -1, k = view_k(t);

    s_clip_is_sample = (uint8_t)(p &&
        p->track[clamp_track(track)].engine == ENGINE_ID_SAMPLE);
    if (step_lane_selected(track, &lane, &step)) {
        s_clip_cell = t->cell[lane][step];
        s_clip_kind = STEP_CLIP_CELL;
        return STEP_CLIP_CELL;
    }
    if (first < 0) first = 0;
    /* The 16 columns on the pads: their stored steps.  Zoomed out (2BAR,
     * 4BAR) that is more than the clipboard holds, but never more than
     * STEP_MAX_STEPS real steps, so the copy stops there. */
    s_clip_n = (uint16_t)(STEP_PAGE_STEPS * k < STEP_MAX_STEPS
                          ? STEP_PAGE_STEPS * k : STEP_MAX_STEPS);
    for (int l = 0; l < STEP_LANES; l++) {
        for (int i = 0; i < (int)s_clip_n; i++) {
            int s = first * k + i;
            if (s >= 0 && s < (int)t->steps && s < STEP_MAX_STEPS)
                s_clip_page[l][i] = t->cell[l][s];
            else
                memset(&s_clip_page[l][i], 0, sizeof s_clip_page[l][i]);
        }
    }
    s_clip_kind = STEP_CLIP_PAGE;
    return STEP_CLIP_PAGE;
}

int step_lane_paste(int track, proj_pattern_t *pat, int first, int is_sample,
                    void (*undo)(void *user, const proj_pattern_t *pat),
                    void *user)
{
    step_lane_track_t *t = step_lane_track(track);
    int k = view_k(t);

    if (!pat || s_clip_kind == STEP_CLIP_NONE) return 0;
    if (s_clip_kind == STEP_CLIP_CELL) {
        int lane = -1, step = -1;
        int was_on;

        if (!step_lane_selected(track, &lane, &step)) return -1;
        if (undo) undo(user, pat);
        was_on = t->cell[lane][step].on != 0;
        t->cell[lane][step] = s_clip_cell;
        paste_sanitize_cell(t, &t->cell[lane][step], is_sample, 1);
        step_lane_commit_cell(track, pat, lane, step, is_sample);
        if (!t->cell[lane][step].on) {
            if (was_on) clear_orphan_links(track, pat, lane, step, is_sample);
            if (sel_has(t, lane, step)) sel_remove(t, lane, step);
        }
        return STEP_CLIP_CELL;
    }
    if (first < 0) first = 0;
    if (undo) undo(user, pat);
    /* Only the pads' own steps: a page copied further out never reaches
     * past what is on screen now.  Step-outer order ensures earlier steps
     * across all lanes are in place before checking cross-page links. */
    {
        int lim = (int)s_clip_n < STEP_PAGE_STEPS * k
            ? (int)s_clip_n : STEP_PAGE_STEPS * k;
        int base = first * k;

        for (int i = 0; i < lim; i++) {
            int s = base + i;
            if (s < 0 || s >= (int)t->steps || s >= STEP_MAX_STEPS) continue;
            for (int l = 0; l < STEP_LANES; l++) {
                step_lane_cell_t *c = &t->cell[l][s];
                *c = s_clip_page[l][i];
                paste_sanitize_cell(t, c, is_sample, 0);
                if (!c->on) {
                    if (sel_has(t, l, s)) sel_remove(t, l, s);
                } else if ((c->link & STEP_LINK_ON) &&
                           prev_on(t, (int)(c->link & 7u), s) < base) {
                    c->link = 0;
                    c->v[STEP_PARAM_GLIDE] = 0;
                }
            }
        }
    }
    step_lane_gen_commit(track, pat, is_sample);
    return STEP_CLIP_PAGE;
}

static int step_lane_lane_cols(int track, int lane, int first)
{
    int col, mask = 0;

    if (lane < 0 || lane >= STEP_LANES) return 0;
    for (col = 0; col < STEP_PAGE_STEPS; col++)
        if (step_lane_col_on(track, lane, first + col)) mask |= 1 << col;
    return mask;
}

void step_lane_set_play_step_source(int (*fn)(int track))
{
    s_play_step_fn = fn;
}

int step_lane_play_pos(int track, uint32_t play_tick, int *page, int *col)
{
    int c = step_lane_play_step(track, play_tick);

    if (c < 0) return 0;
    if (page) *page = c / STEP_PAGE_STEPS;
    if (col) *col = c % STEP_PAGE_STEPS;
    return 1;
}

int step_lane_play_step(int track, uint32_t play_tick)
{
    step_lane_track_t *t = step_lane_track(track);
    uint32_t ticks, total;

    if (s_play_step_fn) {
        int cur = s_play_step_fn(track);

        if (cur >= 0) return cur / view_k(t);
    }
    ticks = (uint32_t)rate_ticks(t);
    total = ticks * (uint32_t)t->steps;
    if (ticks == 0u || total == 0u) return -1;
    return (int)((play_tick % total) / ticks) / view_k(t);
}

/* ------------------------------------------------------------- the view --- */

void step_lane_publish(composer_ui_state_t *st, int track, int play_tick)
{
    step_lane_track_t *t = step_lane_track(track);
    int page = st ? st->page : 0;
    int pc = step_lane_page_count(track);
    int first, sel_col;

    if (!st) return;
    if (page >= pc) page = pc - 1;
    if (page < 0) page = 0;
    st->page = page;
    st->page_count = pc;
    if (st->step_paged) {
        /* A generator pages in 16s: keep its page, even past steps-16. */
        first = st->step_first;
        if (first > (pc - 1) * STEP_PAGE_STEPS) first = (pc - 1) * STEP_PAGE_STEPS;
        if (first < 0) first = 0;
        first -= first % STEP_PAGE_STEPS;
    } else {
        first = step_lane_clamp_first(track, st->step_first);
    }
    st->step_first = (int16_t)first;
    st->step_sel_count = t->sel_count;
    st->step_held_row = -1;
    st->step_held_col = -1;
    sel_col = t->sel_step >= 0 ? t->sel_step / view_k(t) : -1;
    if (t->sel_lane >= 0 && sel_col >= first &&
        sel_col < first + STEP_PAGE_STEPS) {
        st->step_held_row = t->sel_lane;
        st->step_held_col = (int8_t)(sel_col - first);
    }
    if (play_tick >= 0) {
        int ps = step_lane_play_step(track, (uint32_t)play_tick);

        st->step_playhead_col = (ps >= first && ps < first + STEP_PAGE_STEPS)
            ? (int8_t)(ps - first) : -1;
    } else if (!st->playing) {
        st->step_playhead_col = -1;
    } else if (s_play_step_fn) {
        int cur = s_play_step_fn(track);

        if (cur >= 0) {
            int ps = cur / view_k(t);
            st->step_playhead_col = (ps >= first && ps < first + STEP_PAGE_STEPS)
                ? (int8_t)(ps - first) : -1;
        }
    }
    {
        int is_sample = (st->track_type == (uint8_t)ENGINE_ID_SAMPLE);

        int piano = step_lane_view(track,
                                   st->track_type == (uint8_t)ENGINE_ID_DRUMS2)
                    == STEP_VIEW_PIANO;

        seq_scale_t sc;
        int row_note[STEP_LANES];

        if (piano) {
            roll_follow(track, first,
                        s_view_shown[clamp_track(track)] != STEP_VIEW_PIANO);
            roll_rows(track, &sc, row_note);
        }
        st->step_view = (uint8_t)(piano ? STEP_VIEW_PIANO : STEP_VIEW_LANES);
        s_view_shown[clamp_track(track)] = st->step_view;
        memset(st->step_pad, 0, sizeof st->step_pad);
        for (int row = 0; row < STEP_LANES; row++) {
            int note = piano ? row_note[row] : -1;

            st->step_row_flags[row] = 0u;
            if (piano && note < 0) st->step_row_flags[row] |= STEP_ROW_DEAD;
            if (piano && note >= 0 &&
                ((note - (int)sc.root) % 12 + 12) % 12 == 0)
                st->step_row_flags[row] |= STEP_ROW_ROOT;
            for (int col = 0; col < STEP_PAGE_STEPS; col++) {
                /* A zoomed-out column lights when any of its steps has a
                 * note on this row (the first one gives the lane colour). */
                int step;
                int lane = pad_find_note(t, piano, row, note, first + col, &step);

                if (lane >= 0) {
                    st->step_pad[row][col] = (uint8_t)(lane + 1);
                    if (col_locked(t, lane, first + col))
                        st->step_pad[row][col] |= STEP_PAD_LOCKED;
                }
                if (t->sel_count > 0u &&
                    pad_is_selected_note(t, piano, row, note, first + col))
                    st->step_pad[row][col] |= STEP_PAD_SELECTED;
            }
        }
        if (piano) {
            /* The held/selected pad follows its note's pitch row. */
            st->step_held_row = -1;
            if (t->sel_lane >= 0 && sel_col >= first &&
                sel_col < first + STEP_PAGE_STEPS) {
                int n = t->cell[t->sel_lane][t->sel_step].v[STEP_PARAM_NOTE];

                for (int row = 0; row < STEP_LANES; row++)
                    if (row_note[row] == n)
                        st->step_held_row = (int8_t)row;
            }
        }
        for (int lane = 0; lane < STEP_LANES; lane++) {
            st->step_grid_mask[lane] = (uint16_t)step_lane_lane_cols(track, lane, first);
            st->step_lock_mask[lane] = 0;
            for (int col = 0; col < STEP_PAGE_STEPS; col++) {
                int step;

                if (col_locked(t, lane, first + col))
                    st->step_lock_mask[lane] |= (uint16_t)(1u << col);
                if (is_sample &&
                    pad_find_note(t, 0, lane, -1, first + col, &step) >= 0) {
                    st->step_sample_slot[lane][col] = (uint8_t)clamp_int(
                        t->cell[lane][step].v[STEP_PARAM_GLIDE], 1, 64);
                } else {
                    st->step_sample_slot[lane][col] = 0u;
                }
            }
        }
    }
}

void step_lane_page_view(step_page_view_t *v, int track, int first,
                         uint32_t play_tick, int playing, int hl_knob)
{
    step_lane_track_t *t = step_lane_track(track);
    const proj_project_t *p = proj_get();
    int pc, col, i, s0, s1;
    int is_sample = p && p->track[clamp_track(track)].engine == ENGINE_ID_SAMPLE;
    int k = view_k(t);

    if (!v) return;
    s_hint_track = (int8_t)clamp_track(track);
    memset(v, 0, sizeof *v);
    pc = step_lane_page_count(track);
    first = step_lane_clamp_first(track, first);
    v->first = first;
    v->page = first / STEP_PAGE_STEPS;
    v->pages = pc;
    v->playing = (uint8_t)(playing ? 1 : 0);
    v->steps = step_lane_cols(track);
    v->sel_count = t->sel_count;
    v->sel_lane = (t->sel_lane >= 0) ? t->sel_lane : -1;
    v->sel_col = (t->sel_lane >= 0) ? (int8_t)(t->sel_step / k - first) : -1;
    if (v->sel_lane >= 0 &&
        (t->sel_step / k < first ||
         t->sel_step / k >= first + STEP_PAGE_STEPS)) {
        v->sel_lane = -1;
        v->sel_col = -1;
    }
    if (t->sel_count > 1u) {
        ui_snprintf(v->mode, sizeof v->mode, "SEL %u NOTES",
                    (unsigned)t->sel_count);
        v->bot_l = v->mode;
    } else if (v->sel_lane >= 0) {
        ui_snprintf(v->mode, sizeof v->mode, "LOCK V%d S%02d",
                    v->sel_lane + 1, t->sel_step + 1);
        v->bot_l = v->mode;
    } else {
        v->bot_l = "BRUSH";
    }
    v->play_col = -1;
    if (playing) {
        int ps = step_lane_play_step(track, play_tick);

        if (ps >= first && ps < first + STEP_PAGE_STEPS)
            v->play_col = (int8_t)(ps - first);
    }
    for (col = 0; col < STEP_PAGE_STEPS; col++) {
        int lane, n = 0;

        col_span(t, first + col, &s0, &s1);
        for (lane = 0; lane < STEP_LANES; lane++) {
            int on = 0;

            for (int s = s0; s < s1; s++) {
                if (t->cell[lane][s].on) on = 1;
                if (t->cell[lane][s].lock) v->lock_col[col] = 1;
                if (sel_has(t, lane, s))
                    v->sel_col_mask |= (uint16_t)(1u << col);
            }
            n += on;
        }
        v->lane_count[col] = (uint8_t)n;
    }
    v->piano = s_view_shown[clamp_track(track)] == STEP_VIEW_PIANO;
    if (v->piano) {
        seq_scale_t sc;
        int top = -1, bottom = -1, r, lane;
        int rows[STEP_LANES];

        roll_rows(track, &sc, rows);
        for (r = 0; r < STEP_LANES; r++) {
            int n = rows[r];

            if (n < 0) continue;
            if (top < 0) top = n;
            bottom = n;
        }
        format_roll_range(rows, v->range, sizeof v->range);
        for (col = 0; col < STEP_PAGE_STEPS; col++) {
            col_span(t, first + col, &s0, &s1);
            for (int abs_step = s0; abs_step < s1; abs_step++)
            for (lane = 0; lane < STEP_LANES; lane++) {
                int n;

                if (!t->cell[lane][abs_step].on) continue;
                n = t->cell[lane][abs_step].v[STEP_PARAM_NOTE];
                if (top < 0 || n > top) v->out_above |= (uint16_t)(1u << col);
                else if (n < bottom) v->out_below |= (uint16_t)(1u << col);
                else {
                    int shown = 0;

                    for (r = 0; r < STEP_LANES; r++)
                        if (rows[r] == n) shown = 1;
                    if (!shown) v->out_scale |= (uint16_t)(1u << col);
                }
            }
        }
    }
    for (i = 0; i < STEP_PARAM_COUNT; i++) {
        step_page_cell_t *c = &v->cell[i];
        int mixed = 0;
        int value = step_lane_sel_value(track, i, &mixed);

        c->label = (i == STEP_PARAM_GLIDE && is_sample)
            ? "SAMPLE" : s_params[i].label;
        c->abbr = s_params[i].abbr;
        c->global = s_params[i].global;
        if (mixed) {
            ui_snprintf(c->value, sizeof c->value, "MIXED");
        } else {
            step_lane_format(c->value, sizeof c->value, i, value, is_sample);
        }
        c->norm = step_lane_norm(i, value, is_sample);
        c->active = (uint8_t)(hl_knob == i);
        if (!s_params[i].global && v->sel_lane >= 0 && v->sel_col >= 0 &&
            t->sel_count == 1u) {
            int sel = t->sel_step;

            if (sel >= 0 && sel < STEP_MAX_STEPS &&
                (t->cell[v->sel_lane][sel].lock & (1u << i)))
                c->locked = 1;
        }
    }
}
