/* MOD page: the 8 x 8 pad pin-matrix and the two OLED views.
 *
 * Pads (8 x 20 grid):
 *   columns 0..7    sources L1 L2 L3 L4 E1 E2 STEP RAND
 *   columns 16..17  tracks T01..T16 (the physical track-selector columns;
 *                   column 16 = T01..T08, column 17 = T09..T16)
 *   rows 0..7       the visible window over the track's destination list
 *   A / B           scroll the window up / down
 *   tap             patch at +35 % and focus, or focus an existing pin
 *   Shift + tap     remove the pin
 *
 * OLED page 1 MATRIX (default): the labelled 8 x 8 grid.  Page 2 KNOBS:
 * the shared 3 x 5 dial board, Row 1 for the focused pin and Rows 2-3 for
 * the focused source.  NEXT opens KNOBS, BACK returns; no pad tap, track
 * switch or knob turn flips the page.
 *
 * Read: mod_view_read() copies the real seq/mod seqlock snapshot.
 * Write: every edit is one MOD_CMD::* through mod_view_send().
 */

#include "ui_mod.h"

#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/ui_fmt.h"

#include <string.h>

#if defined(__arm__)
#define UI_MOD_SDRAM __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define UI_MOD_SDRAM
#endif

#define MOD_ROWS      8
#define MOD_COLS      8

#define MX_HDR_Y      24
#define MX_RULE_Y     37
#define MX_COL_Y      41
#define MX_TOP        54
#define MX_ROW_H      19
#define MX_BOT        (MX_TOP + MOD_ROWS * MX_ROW_H)
#define MX_LABEL_X    6
#define MX_LABEL_W    98
#define MX_GRID_X     106
#define MX_COL_W      25
#define MX_SB_X       309
#define MX_SB_W       4

/* Local editor field ids (the MOD_CMD payloads are built from these). */
enum {
    PF_DEPTH = 0, PF_CURVE, PF_POL, PF_MUTE,
    PF_SHAPE, PF_RATE, PF_RATE_MODE, PF_PHASE, PF_RETRIG, PF_FADE, PF_SCOPE,
    PF_ATTACK, PF_DECAY, PF_SUSTAIN, PF_RELEASE, PF_TRIG,
    PF_ENV_CURVE, PF_ENV_LOOP,
    PF_SMOOTH, PF_DIR, PF_DIV,
    PF_SLEW, PF_TRIG_SRC, PF_SEED
};

enum { CELL_NONE = 0, CELL_CONT, CELL_ENUM, CELL_RATE };

typedef struct {
    const char *label;
    int mapped;
    int kind;
    int field;
    int raw;
    int imin;
    int imax;
} cell_info_t;

typedef struct {
    modv_view_t v;
    int track;
    int scroll;
    int fsrc;
    int fdest;
    int page;
} mod_state_t;

static mod_state_t s UI_MOD_SDRAM;

/* ---------------------------------------------------------------- state --- */

static int clampi(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int dest_max_scroll(void)
{
    return s.v.n_dest > MOD_ROWS ? s.v.n_dest - MOD_ROWS : 0;
}

static void refresh(void)
{
    mod_view_read(s.track, &s.v);
    s.track = s.v.track;
    s.scroll = clampi(s.scroll, 0, dest_max_scroll());
    if (s.fdest >= s.v.n_dest) s.fdest = s.v.n_dest > 0 ? s.v.n_dest - 1 : 0;
    s.fsrc = clampi(s.fsrc, 0, MOD_SRC_COUNT - 1);
    s.fdest = clampi(s.fdest, 0, s.v.n_dest > 0 ? s.v.n_dest - 1 : 0);
}

static int focused_slot(void)
{
    return mod_view_pin_slot(&s.v, s.fsrc, s.fdest);
}

static const mod_pin_t *focused_pin(void)
{
    int slot = focused_slot();

    return slot >= 0 ? &s.v.vm.pin[s.track][slot] : NULL;
}

static void copy_upper(char *dst, size_t cap, const char *src);

static const char *focused_dest_name(void)
{
    static char buf[24];
    const char *nm;

    if (s.v.n_dest <= 0) return "-";
    nm = mod_dest_name(s.v.engine_type, s.fdest);
    if (mod_dest_kind(s.v.engine_type, s.fdest) == MOD_DEST_KIND_ENGINE)
        copy_upper(buf, sizeof buf, nm);
    else
        ui_snprintf(buf, sizeof buf, "%s", nm);
    return buf;
}

static int first_cell(void)
{
    return focused_pin() ? 0 : 5;
}

static void focus_cell(int src, int dest)
{
    s.fsrc = clampi(src, 0, MOD_SRC_COUNT - 1);
    s.fdest = clampi(dest, 0, s.v.n_dest > 0 ? s.v.n_dest - 1 : 0);
}

static int scroll_by(int delta)
{
    int old = s.scroll;

    s.scroll = clampi(s.scroll + delta, 0, dest_max_scroll());
    return s.scroll != old;
}

/* ------------------------------------------------------------- commands --- */

static int send_cmd(int kind, int index, int a, int b, float value)
{
    return mod_view_send(kind, s.track, index, a, b, value);
}

static int patch_focused(int src, int dest_index)
{
    int id = mod_dest_id(s.v.engine_type, dest_index);
    float depth = 35.0f;

    if (id == (int)MOD_DEST_NONE) return 0;
    return send_cmd(MOD_CMD_PIN_SET, 0xFF, src, id, depth);
}

static int remove_focused(void)
{
    int slot = focused_slot();

    return slot >= 0 && send_cmd(MOD_CMD_PIN_CLEAR, slot, 0, 0, 0.0f);
}

/* ------------------------------------------------------------- the board --- */

static void fmt_ms(char *out, size_t cap, int ms, int zero_off)
{
    if (zero_off && ms <= 0) {
        ui_snprintf(out, cap, "OFF");
    } else if (ms < 1000) {
        ui_snprintf(out, cap, "%d ms", ms);
    } else {
        ui_snprintf(out, cap, "%d.%d s", ms / 1000, (ms % 1000) / 100);
    }
}

static void fmt_hz(char *out, size_t cap, int tenths)
{
    ui_snprintf(out, cap, "%d.%d Hz", tenths / 10, tenths % 10);
}

static int ms_of(float v)
{
    if (!(v > 0.0f)) return 0;
    return (int)(v + 0.5f);
}

static int pct_of(float v)
{
    if (!(v > 0.0f)) return 0;
    return (int)(v * 100.0f + 0.5f);
}

static const uint8_t s_env_curve_order[3] = {
    MOD_ENV_EXP, MOD_ENV_LIN, MOD_ENV_LOG
};

static int env_curve_raw(int shape)
{
    int i;

    for (i = 0; i < (int)3; i++)
        if (s_env_curve_order[i] == shape) return i;
    return 1;
}

static int enum_list(int field, const char *const **out)
{
    static const char *const curve[] = { "LIN", "SQR", "CUB" };
    static const char *const pol[] = { "BIP", "UNI" };
    static const char *const onoff[] = { "ON", "MUTE" };
    static const char *const shape[] = { "TRI", "SAW", "SQR", "S&H", "RND",
                                         "SINE" };
    _Static_assert(sizeof shape / sizeof shape[0] == MOD_LFO_SHAPE_COUNT,
                   "one SHAPE name per mod_lfo_shape_t");
    static const char *const rmode[] = { "SYNC", "HZ" };
    static const char *const retrig[] = { "FREE", "NOTE", "BAR" };
    static const char *const scope[] = { "GLOBAL", "TRACK" };
    static const char *const trig[] = { "RETRIG", "LEGATO", "BAR" };
    static const char *const envcurve[] = { "EXP", "LIN", "LOG" };
    static const char *const loop[] = { "OFF", "AD LOOP" };
    static const char *const dir[] = { "FWD", "REV", "TRI" };
    static const char *const rtrig[] = { "STEP", "NOTE", "BAR" };
    static const char *const seed[] = { "FREE", "LOCKED" };

    switch (field) {
    case PF_CURVE:     *out = curve;    return 3;
    case PF_POL:       *out = pol;      return 2;
    case PF_MUTE:      *out = onoff;    return 2;
    case PF_SHAPE:     *out = shape;    return MOD_LFO_SHAPE_COUNT;
    case PF_RATE_MODE: *out = rmode;    return 2;
    case PF_RETRIG:    *out = retrig;   return 3;
    case PF_SCOPE:     *out = scope;    return 2;
    case PF_TRIG:      *out = trig;     return 3;
    case PF_ENV_CURVE: *out = envcurve; return 3;
    case PF_ENV_LOOP:  *out = loop;     return 2;
    case PF_DIR:       *out = dir;      return 3;
    case PF_TRIG_SRC:  *out = rtrig;    return 3;
    case PF_SEED:      *out = seed;     return 2;
    default:           *out = NULL;     return 0;
    }
}

static void build_cell(int cell, char *vbuf, size_t cap, cell_info_t *ci)
{
    const mod_pin_t *pin = focused_pin();
    int src = s.fsrc;

    memset(ci, 0, sizeof *ci);
    vbuf[0] = '\0';

    if (cell == 0) {
        ci->label = "DEPTH";
        if (!pin) return;
        ci->mapped = 1;
        ci->kind = CELL_CONT;
        ci->field = PF_DEPTH;
        ci->raw = pin->depth;
        ci->imin = -100;
        ci->imax = 100;
        ui_snprintf(vbuf, cap, "%+d%%", (int)pin->depth);
        return;
    }
    if (cell > 0 && cell < 4) {
        static const char *const labels[3] = { "CURVE", "POLARITY", "PIN STATE" };
        static const uint8_t fields[3] = { PF_CURVE, PF_POL, PF_MUTE };
        const char *const *names = NULL;
        int n;

        ci->label = labels[cell - 1];
        ci->field = fields[cell - 1];
        if (!pin) return;
        n = enum_list(ci->field, &names);
        ci->mapped = 1;
        ci->kind = CELL_ENUM;
        ci->raw = (cell == 1) ? mod_pin_curve(pin) :
                  (cell == 2) ? mod_pin_polarity(pin) : mod_pin_muted(pin);
        ci->raw = clampi(ci->raw, 0, n - 1);
        ci->imin = 0;
        ci->imax = n - 1;
        ui_snprintf(vbuf, cap, "%s", names[ci->raw]);
        return;
    }
    if (cell == 4) return;

    if (src <= MOD_SRC_L4) {
        const mod_lfo_cfg_t *lfo = &s.v.vm.lfo[s.v.track][src];

        if (cell == 5) {
            ci->label = "SHAPE"; ci->field = PF_SHAPE;
            ci->kind = CELL_ENUM; ci->raw = lfo->shape;
            ci->imin = 0; ci->imax = MOD_LFO_SHAPE_COUNT - 1;
            ui_snprintf(vbuf, cap, "%s",
                        (const char *[]){ "TRI", "SAW", "SQR", "S&H", "RND",
                                          "SINE" }
                            [clampi(lfo->shape, 0, MOD_LFO_SHAPE_COUNT - 1)]);
        } else if (cell == 6) {
            ci->label = "RATE"; ci->field = PF_RATE;
            ci->kind = CELL_RATE;
            if (lfo->rate_mode == MOD_RATE_SYNC) {
                ci->raw = lfo->sync_div;
                ci->imin = 0; ci->imax = MOD_LFO_SYNC_COUNT - 1;
                ui_snprintf(vbuf, cap, "%s", mod_lfo_sync_name(lfo->sync_div));
            } else {
                int tenths = (int)(lfo->rate_hz * 10.0f + 0.5f);

                ci->raw = tenths;
                ci->imin = 1; ci->imax = 200;
                if (lfo->rate_hz < 0.995f) {
                    /* Below 1 Hz two decimals: the 0.25 Hz boot rate is
                     * shown as what the LFO runs, not "0.3 Hz". */
                    int h = (int)(lfo->rate_hz * 100.0f + 0.5f);

                    ui_snprintf(vbuf, cap, "0.%02d Hz", h);
                } else {
                    fmt_hz(vbuf, cap, tenths);
                }
            }
        } else if (cell == 7) {
            ci->label = "RATE MODE"; ci->field = PF_RATE_MODE;
            ci->kind = CELL_ENUM; ci->raw = lfo->rate_mode;
            ci->imin = 0; ci->imax = 1;
            ui_snprintf(vbuf, cap, "%s",
                        lfo->rate_mode == MOD_RATE_SYNC ? "SYNC" : "HZ");
        } else if (cell == 8) {
            int deg = (int)(lfo->phase_off * 360.0f + 0.5f) % 360;

            ci->label = "PHASE"; ci->field = PF_PHASE;
            ci->kind = CELL_CONT; ci->raw = deg;
            ci->imin = 0; ci->imax = 360;
            ui_snprintf(vbuf, cap, "%d DEG", deg);
        } else if (cell == 9) {
            ci->label = "RETRIG"; ci->field = PF_RETRIG;
            ci->kind = CELL_ENUM; ci->raw = lfo->retrig;
            ci->imin = 0; ci->imax = 2;
            ui_snprintf(vbuf, cap, "%s",
                        (const char *[]){ "FREE", "NOTE", "BAR" }
                            [clampi(lfo->retrig, 0, 2)]);
        } else if (cell == 10) {
            ci->label = "FADE-IN"; ci->field = PF_FADE;
            ci->kind = CELL_CONT; ci->raw = lfo->fade_ms;
            ci->imin = 0; ci->imax = (int)MOD_LFO_FADE_MAX_MS;
            fmt_ms(vbuf, cap, lfo->fade_ms, 1);
        } else if (cell == 11) {
            ci->label = "SCOPE"; ci->field = PF_SCOPE;
            ci->kind = CELL_ENUM; ci->raw = lfo->scope;
            ci->imin = 0; ci->imax = 1;
            ui_snprintf(vbuf, cap, "%s",
                        lfo->scope == MOD_SCOPE_TRACK ? "TRACK" : "GLOBAL");
        } else {
            return;
        }
        ci->mapped = 1;
        return;
    }

    if (src == MOD_SRC_E1 || src == MOD_SRC_E2) {
        const mod_env_cfg_t *env = &s.v.vm.env[s.track][src - MOD_SRC_E1];

        if (cell == 5) {
            ci->label = "ATTACK"; ci->field = PF_ATTACK;
            ci->kind = CELL_CONT; ci->raw = ms_of(env->a_ms);
            ci->imin = 1; ci->imax = 4000;
            fmt_ms(vbuf, cap, ci->raw, 0);
        } else if (cell == 6) {
            ci->label = "DECAY"; ci->field = PF_DECAY;
            ci->kind = CELL_CONT; ci->raw = ms_of(env->d_ms);
            ci->imin = 5; ci->imax = 6000;
            fmt_ms(vbuf, cap, ci->raw, 0);
        } else if (cell == 7) {
            ci->label = "SUSTAIN"; ci->field = PF_SUSTAIN;
            ci->kind = CELL_CONT; ci->raw = pct_of(env->s);
            ci->imin = 0; ci->imax = 100;
            ui_snprintf(vbuf, cap, "%d%%", ci->raw);
        } else if (cell == 8) {
            ci->label = "RELEASE"; ci->field = PF_RELEASE;
            ci->kind = CELL_CONT; ci->raw = ms_of(env->r_ms);
            ci->imin = 5; ci->imax = 6000;
            fmt_ms(vbuf, cap, ci->raw, 0);
        } else if (cell == 9) {
            ci->label = "TRIG MODE"; ci->field = PF_TRIG;
            ci->kind = CELL_ENUM; ci->raw = env->trig;
            ci->imin = 0; ci->imax = 2;
            ui_snprintf(vbuf, cap, "%s",
                        (const char *[]){ "RETRIG", "LEGATO", "BAR" }
                            [clampi(env->trig, 0, 2)]);
        } else if (cell == 10) {
            ci->label = "ENV CURVE"; ci->field = PF_ENV_CURVE;
            ci->kind = CELL_ENUM; ci->raw = env_curve_raw(env->shape);
            ci->imin = 0; ci->imax = 3 - 1;
            ui_snprintf(vbuf, cap, "%s",
                        (const char *[]){ "EXP", "LIN", "LOG" }[ci->raw]);
        } else if (cell == 11) {
            ci->label = "ENV LOOP"; ci->field = PF_ENV_LOOP;
            ci->kind = CELL_ENUM; ci->raw = env->loop;
            ci->imin = 0; ci->imax = 1;
            ui_snprintf(vbuf, cap, "%s",
                        env->loop == MOD_ENV_LOOP_AD ? "AD LOOP" : "OFF");
        } else {
            return;
        }
        ci->mapped = 1;
        return;
    }

    if (src == MOD_SRC_STEP) {
        const mod_step_cfg_t *step = &s.v.vm.step[s.track];

        if (cell == 5) {
            ci->label = "SMOOTH"; ci->field = PF_SMOOTH;
            ci->kind = CELL_CONT; ci->raw = ms_of(step->smooth_ms);
            ci->imin = 0; ci->imax = (int)MOD_STEP_SMOOTH_MAX_MS;
            fmt_ms(vbuf, cap, ci->raw, 0);
        } else if (cell == 6) {
            ci->label = "DIRECTION"; ci->field = PF_DIR;
            ci->kind = CELL_ENUM; ci->raw = step->dir;
            ci->imin = 0; ci->imax = 2;
            ui_snprintf(vbuf, cap, "%s",
                        (const char *[]){ "FWD", "REV", "TRI" }
                            [clampi(step->dir, 0, 2)]);
        } else if (cell == 7) {
            ci->label = "DIVIDER"; ci->field = PF_DIV;
            ci->kind = CELL_CONT; ci->raw = step->divider;
            ci->imin = 1; ci->imax = (int)MOD_STEP_DIVIDER_MAX;
            ui_snprintf(vbuf, cap, "x%d", ci->raw);
        } else {
            return;
        }
        ci->mapped = 1;
        return;
    }

    {
        const mod_rand_cfg_t *rnd = &s.v.vm.rnd[s.track];

        if (cell == 5) {
            ci->label = "SLEW"; ci->field = PF_SLEW;
            ci->kind = CELL_CONT; ci->raw = ms_of(rnd->slew_ms);
            ci->imin = 0; ci->imax = (int)MOD_RAND_SLEW_MAX_MS;
            fmt_ms(vbuf, cap, ci->raw, 0);
        } else if (cell == 6) {
            ci->label = "TRIG SRC"; ci->field = PF_TRIG_SRC;
            ci->kind = CELL_ENUM; ci->raw = rnd->trig;
            ci->imin = 0; ci->imax = 2;
            ui_snprintf(vbuf, cap, "%s",
                        (const char *[]){ "STEP", "NOTE", "BAR" }
                            [clampi(rnd->trig, 0, 2)]);
        } else if (cell == 7) {
            ci->label = "SEED MODE"; ci->field = PF_SEED;
            ci->kind = CELL_ENUM; ci->raw = rnd->seed_mode;
            ci->imin = 0; ci->imax = 1;
            ui_snprintf(vbuf, cap, "%s",
                        rnd->seed_mode == MOD_RAND_LOCKED ? "LOCKED" : "FREE");
        } else {
            return;
        }
        ci->mapped = 1;
    }
}

static int send_editor(int field, int raw)
{
    if (s.fsrc <= MOD_SRC_L4) {
        int lfo = s.fsrc;

        switch (field) {
        case PF_SHAPE:
            return send_cmd(MOD_CMD_LFO, lfo, MOD_LFO_P_SHAPE, raw, 0.0f);
        case PF_RATE:
            if (s.v.vm.lfo[s.v.track][lfo].rate_mode == MOD_RATE_HZ)
                return send_cmd(MOD_CMD_LFO, lfo, MOD_LFO_P_RATE_HZ, 0,
                                (float)raw * 0.1f);
            return send_cmd(MOD_CMD_LFO, lfo, MOD_LFO_P_SYNC, raw, 0.0f);
        case PF_RATE_MODE:
            return send_cmd(MOD_CMD_LFO, lfo, MOD_LFO_P_RATE_MODE, raw, 0.0f);
        case PF_PHASE:
            return send_cmd(MOD_CMD_LFO, lfo, MOD_LFO_P_PHASE, 0,
                            (float)raw / 360.0f);
        case PF_RETRIG:
            return send_cmd(MOD_CMD_LFO, lfo, MOD_LFO_P_RETRIG, raw, 0.0f);
        case PF_FADE:
            return send_cmd(MOD_CMD_LFO, lfo, MOD_LFO_P_FADE, 0,
                            (float)raw);
        case PF_SCOPE:
            return send_cmd(MOD_CMD_LFO, lfo, MOD_LFO_P_SCOPE, raw, 0.0f);
        default:
            return 0;
        }
    }
    if (s.fsrc == MOD_SRC_E1 || s.fsrc == MOD_SRC_E2) {
        int env = s.fsrc - MOD_SRC_E1;

        switch (field) {
        case PF_ATTACK:
            return send_cmd(MOD_CMD_ENV, env, MOD_ENV_P_ATTACK, 0,
                            (float)raw);
        case PF_DECAY:
            return send_cmd(MOD_CMD_ENV, env, MOD_ENV_P_DECAY, 0,
                            (float)raw);
        case PF_SUSTAIN:
            return send_cmd(MOD_CMD_ENV, env, MOD_ENV_P_SUSTAIN, 0,
                            (float)raw * 0.01f);
        case PF_RELEASE:
            return send_cmd(MOD_CMD_ENV, env, MOD_ENV_P_RELEASE, 0,
                            (float)raw);
        case PF_TRIG:
            return send_cmd(MOD_CMD_ENV, env, MOD_ENV_P_TRIG, raw, 0.0f);
        case PF_ENV_CURVE:
            return send_cmd(MOD_CMD_ENV, env, MOD_ENV_P_SHAPE,
                            s_env_curve_order[clampi(raw, 0, 2)], 0.0f);
        case PF_ENV_LOOP:
            return send_cmd(MOD_CMD_ENV, env, MOD_ENV_P_LOOP, raw, 0.0f);
        default:
            return 0;
        }
    }
    if (s.fsrc == MOD_SRC_STEP) {
        switch (field) {
        case PF_SMOOTH:
            return send_cmd(MOD_CMD_STEP, 0, MOD_STEP_P_SMOOTH, 0,
                            (float)raw);
        case PF_DIR:
            return send_cmd(MOD_CMD_STEP, 0, MOD_STEP_P_DIR, raw, 0.0f);
        case PF_DIV:
            return send_cmd(MOD_CMD_STEP, 0, MOD_STEP_P_DIVIDER, raw, 0.0f);
        default:
            return 0;
        }
    }
    switch (field) {
    case PF_SLEW:
        return send_cmd(MOD_CMD_RAND, 0, MOD_RAND_P_SLEW, 0, (float)raw);
    case PF_TRIG_SRC:
        return send_cmd(MOD_CMD_RAND, 0, MOD_RAND_P_TRIG, raw, 0.0f);
    case PF_SEED:
        return send_cmd(MOD_CMD_RAND, 0, MOD_RAND_P_SEED_MODE, raw, 0.0f);
    default:
        return 0;
    }
}

/* The PUSH reset value of one field (the model default), or 0 if the field
 * has none. */
static int field_default(int field, int *raw)
{
    switch (field) {
    case PF_DEPTH: *raw = 35; break;
    case PF_CURVE: *raw = MOD_CURVE_LIN; break;
    case PF_POL: *raw = MOD_POL_BIP; break;
    case PF_MUTE: *raw = 0; break;
    case PF_SHAPE:                      /* each LFO's own boot shape (seq/mod/mod.c) */
        *raw = (s.fsrc >= 0 && s.fsrc < 4) ? s.fsrc % MOD_LFO_SHAPE_COUNT
                                            : MOD_LFO_TRI;
        break;
    case PF_RATE: *raw = (int)MOD_LFO_BOOT_SYNC_DIV; break;  /* apply_rate */
    case PF_RATE_MODE: *raw = MOD_RATE_HZ; break;
    case PF_PHASE: *raw = 0; break;
    case PF_RETRIG: *raw = MOD_RETRIG_FREE; break;
    case PF_FADE: *raw = 0; break;
    case PF_SCOPE: *raw = MOD_SCOPE_TRACK; break;
    case PF_ATTACK: *raw = 10; break;
    case PF_DECAY: *raw = 300; break;
    case PF_SUSTAIN: *raw = 70; break;
    case PF_RELEASE: *raw = 400; break;
    case PF_TRIG: *raw = MOD_TRIG_RETRIG; break;
    case PF_ENV_CURVE: *raw = 1; break;
    case PF_ENV_LOOP: *raw = MOD_ENV_LOOP_OFF; break;
    case PF_SMOOTH: *raw = 0; break;
    case PF_DIR: *raw = MOD_STEP_FWD; break;
    case PF_DIV: *raw = 1; break;
    case PF_SLEW: *raw = 0; break;
    case PF_TRIG_SRC: *raw = 0; break;
    case PF_SEED: *raw = MOD_RAND_LOCKED; break;
    default: return 0;
    }
    return 1;
}

/* LFO RATE.  Reset returns to the rate the LFO boots with (L1 0.25 Hz ...,
 * SYNC 1/4), the owner's rule.  In Hz a detent moves 0.1 Hz on the 0.1 Hz
 * grid; an off-grid rate (the 0.25 Hz boot rate) steps onto the grid in the
 * turn's direction, and a fine turn back across the boot rate stops on it. */
static int apply_rate(const cell_info_t *ci, int delta, int shift, int reset)
{
    const mod_lfo_cfg_t *lfo = &s.v.vm.lfo[s.v.track][s.fsrc];
    float def = mod_lfo_boot_rate_hz(s.fsrc), cur = lfo->rate_hz, hz;
    int ok;

    if (lfo->rate_mode != MOD_RATE_HZ) {
        int raw = reset ? (int)MOD_LFO_BOOT_SYNC_DIV
                        : clampi(ci->raw + delta, ci->imin, ci->imax);

        ok = send_cmd(MOD_CMD_LFO, s.fsrc, MOD_LFO_P_SYNC, raw, 0.0f);
    } else {
        if (reset) {
            hz = def;
        } else {
            /* rates are positive: a cast is floor (no libm on the board) */
            float t = cur * 10.0f;
            int lo = (int)(t - 1e-3f);
            int base = delta > 0 ? (int)(t + 1e-3f)
                                 : lo + ((t - 1e-3f) > (float)lo ? 1 : 0);
            int step = shift ? 20 : 1;

            hz = (float)clampi(base + delta * step, ci->imin, ci->imax) * 0.1f;
            if (!shift && delta >= -2 && delta <= 2 &&
                ((cur < def && hz > def) || (cur > def && hz < def)))
                hz = def;
        }
        if (hz == cur) return 0;
        ok = send_cmd(MOD_CMD_LFO, s.fsrc, MOD_LFO_P_RATE_HZ, 0, hz);
    }
    if (ok) refresh();
    return ok;
}

static int apply_cell(int cell, int delta, int shift, int reset)
{
    char vbuf[20];
    cell_info_t ci;
    int raw = 0, def = 0;
    int slot;

    build_cell(cell, vbuf, sizeof vbuf, &ci);
    if (!ci.mapped) return 0;
    if (ci.field == PF_RATE && s.fsrc <= MOD_SRC_L4)
        return apply_rate(&ci, delta, shift, reset);
    if (reset) {
        /* Defaults are the model defaults for the same field. */
        if (!field_default(ci.field, &raw)) return 0;
    } else if (ci.kind == CELL_ENUM) {
        raw = clampi(ci.raw + delta, ci.imin, ci.imax);
    } else {
        int span = ci.imax - ci.imin;
        int step = span > 0
            ? (shift ? (span + 5) / 10 : (span + 128) / 256) : 1;

        if (step < 1) step = 1;
        raw = clampi(ci.raw + delta * step, ci.imin, ci.imax);
        /* A fine turn (one or two detents) that crosses the default stops
         * on it, like FILTER, SOUND and FX (RATE: apply_rate). */
        if (!shift && delta >= -2 && delta <= 2 &&
            field_default(ci.field, &def) &&
            ((ci.raw < def && raw > def) || (ci.raw > def && raw < def)))
            raw = def;
    }

    if (cell <= 3) {
        int ok;

        slot = focused_slot();
        if (slot < 0) return 0;
        switch (cell) {
        case 0: ok = send_cmd(MOD_CMD_PIN_DEPTH, slot, 0, 0, (float)raw); break;
        case 1: ok = send_cmd(MOD_CMD_PIN_CURVE, slot, raw, 0, 0.0f); break;
        case 2: ok = send_cmd(MOD_CMD_PIN_POLARITY, slot, raw, 0, 0.0f); break;
        default: ok = send_cmd(MOD_CMD_PIN_MUTE, slot, raw, 0, 0.0f); break;
        }
        if (ok) refresh();
        return ok;
    }
    if (send_editor(ci.field, raw)) {
        refresh();
        return 1;
    }
    return 0;
}

/* ----------------------------------------------------------- MATRIX draw --- */

static const char *const s_src_short[MOD_SRC_COUNT] = {
    "L1", "L2", "L3", "L4", "E1", "E2", "ST", "RN"
};

static void copy_upper(char *dst, size_t cap, const char *src)
{
    size_t k = 0;

    if (!dst || cap == 0) return;
    for (; src && src[k] && k + 1u < cap; k++) {
        char ch = src[k];

        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        if (ch == '_') ch = ' ';
        dst[k] = ch;
    }
    dst[k] = '\0';
}

static void row_label(int dest, char *out, size_t cap)
{
    int kind;

    out[0] = '\0';
    if (dest < 0 || dest >= s.v.n_dest) return;
    kind = mod_dest_kind(s.v.engine_type, dest);
    if (kind == MOD_DEST_KIND_MIX)
        ui_snprintf(out, cap, "MIX: %s", mod_dest_name(s.v.engine_type, dest));
    else if (kind == MOD_DEST_KIND_FX)
        ui_snprintf(out, cap, "FX: %s", mod_dest_name(s.v.engine_type, dest));
    else
        copy_upper(out, cap, mod_dest_name(s.v.engine_type, dest));
}

static void draw_matrix(ui_ctx_t *c, const ui_theme_t *t)
{
    char left[48], right[20], rname[32], cell[8];
    int rw, avail, row, col;

    ui_snprintf(left, sizeof left, "T%02d %s // MOD MATRIX", s.track + 1,
                s.v.engine[0] ? s.v.engine : "ENGINE");
    ui_snprintf(right, sizeof right, "SLOTS %d/16",
                (int)s.v.vm.npins[s.track]);
    rw = gfx_text_w(UI_FONT_BT_9, right);
    avail = UI_MODE_RIGHT - rw - 10;
    ui_mode_copy_fit(left, (int)sizeof left, left, UI_FONT_BT_9, avail);
    gfx_text(c->dl, 6, MX_HDR_Y, UI_FONT_BT_9, t->ink, left, UI_ROLE_INK);
    gfx_text(c->dl, UI_MODE_RIGHT - rw, MX_HDR_Y, UI_FONT_BT_9, t->red,
             right, UI_ROLE_NOW);
    gfx_rect(c->dl, 6, MX_RULE_Y, UI_MODE_RIGHT, MX_RULE_Y + 1, t->split,
             UI_ROLE_SPLIT);

    for (col = 0; col < MOD_COLS; col++) {
        uint32_t rgb = col == s.fsrc ? t->red : t->grey;
        ui_role_t role = col == s.fsrc ? UI_ROLE_NOW : UI_ROLE_GREY;

        gfx_text_box(c->dl, MX_GRID_X + col * MX_COL_W, MX_COL_Y,
                     MX_COL_W, 11, UI_ALIGN_CENTER, UI_FONT_BT_9, rgb,
                     s_src_short[col], role);
    }

    for (row = 0; row < MOD_ROWS; row++) {
        int dest = s.scroll + row;
        int y = MX_TOP + row * MX_ROW_H;
        int focused_row = dest == s.fdest;

        if (dest < s.v.n_dest) {
            row_label(dest, rname, sizeof rname);
            ui_mode_copy_fit(rname, (int)sizeof rname, rname, UI_FONT_BT_9,
                             MX_LABEL_W + 2);
            gfx_text(c->dl, MX_LABEL_X, y + 4, UI_FONT_BT_9,
                     focused_row ? t->ink : t->grey, rname,
                     focused_row ? UI_ROLE_INK : UI_ROLE_GREY);
        }
        for (col = 0; col < MOD_COLS; col++) {
            int x = MX_GRID_X + col * MX_COL_W;
            int slot = dest < s.v.n_dest
                ? mod_view_pin_slot(&s.v, col, dest) : -1;
            const mod_pin_t *pin = slot >= 0 ? &s.v.vm.pin[s.track][slot] : NULL;
            int focused = dest == s.fdest && col == s.fsrc;

            if (focused) {
                gfx_rect(c->dl, x + 1, y + 1, x + MX_COL_W - 1, y + MX_ROW_H - 1,
                         t->red, UI_ROLE_NOW);
            } else if (pin) {
                gfx_rect(c->dl, x + 1, y + 1, x + MX_COL_W - 1, y + MX_ROW_H - 1,
                         t->split, UI_ROLE_SPLIT);
            } else {
                gfx_rect(c->dl, x + 1, y + 1, x + MX_COL_W - 1, y + MX_ROW_H - 1,
                         t->faint, UI_ROLE_FAINT);
            }
            if (!pin) continue;
            if (mod_pin_muted(pin)) {
                ui_snprintf(cell, sizeof cell, "M");
                gfx_text_box(c->dl, x + 1, y + 4, MX_COL_W - 2, 11,
                             UI_ALIGN_CENTER, UI_FONT_BT_9,
                             focused ? t->paper : t->softInk, cell,
                             focused ? UI_ROLE_PAPER : UI_ROLE_GREY);
            } else {
                ui_snprintf(cell, sizeof cell, "%+d", (int)pin->depth);
                gfx_text_box(c->dl, x + 1, y + 4, MX_COL_W - 2, 11,
                             UI_ALIGN_CENTER, UI_FONT_BT_9,
                             focused ? t->paper : t->ink, cell,
                             focused ? UI_ROLE_PAPER : UI_ROLE_INK);
            }
        }
    }

    {
        int track_h = MX_BOT - MX_TOP;
        int thumb_h = track_h * MOD_ROWS /
            (s.v.n_dest > MOD_ROWS ? s.v.n_dest : MOD_ROWS);
        int maxs = dest_max_scroll();
        int thumb_y = MX_TOP;

        if (thumb_h < 14) thumb_h = 14;
        if (thumb_h > track_h) thumb_h = track_h;
        if (maxs > 0)
            thumb_y = MX_TOP + s.scroll * (track_h - thumb_h) / maxs;
        gfx_rect(c->dl, MX_SB_X, MX_TOP, MX_SB_X + MX_SB_W, MX_BOT,
                 t->faint, UI_ROLE_FAINT);
        gfx_rect(c->dl, MX_SB_X, thumb_y, MX_SB_X + MX_SB_W,
                 thumb_y + thumb_h, t->softInk, UI_ROLE_GREY);
    }

    /* The matrix has no extra footer: the shared frame draws PREV / PLAY or
     * STOP / NEXT, and nothing else owns the bottom strip. */
}

static void draw_knobs(ui_ctx_t *c, const ui_theme_t *t)
{
    ui_knob_slot_t slots[15];
    char left[64], right[24];
    int rw, avail;
    int active = -1;

    ui_snprintf(left, sizeof left, "T%02d KNOBS // %s -> %s", s.track + 1,
                mod_src_name(s.fsrc), focused_dest_name());
    ui_snprintf(right, sizeof right, "BACK: MATRIX");
    rw = gfx_text_w(UI_FONT_BT_9, right);
    avail = UI_MODE_RIGHT - rw - 10;
    ui_mode_copy_fit(left, (int)sizeof left, left, UI_FONT_BT_9, avail);
    gfx_text(c->dl, 6, MX_HDR_Y, UI_FONT_BT_9, t->ink, left, UI_ROLE_INK);
    gfx_text(c->dl, UI_MODE_RIGHT - rw, MX_HDR_Y, UI_FONT_BT_9, t->red,
             right, UI_ROLE_NOW);

    ui_mod_knob_map(c, c->shift != 0, slots);
    if (c->hl >= 0 && c->hl < 15 && slots[c->hl].mapped)
        active = c->hl;
    ui_mode_knob_board(c->dl, t, slots, active, NULL,
                       "DEPTH/CURVE/POL/PIN  THEN THE SOURCE BOARD");
}

/* ------------------------------------------------------------------ API --- */

void ui_mod_enter(ui_ctx_t *c)
{
    int t = (c && c->track >= 0 && c->track < MOD_TRACKS) ? c->track : 0;

    memset(&s, 0, sizeof s);
    s.track = t;
    s.page = UI_MOD_PAGE_MATRIX;
    s.fsrc = 0;
    s.fdest = 0;
    refresh();
    {
        int d, src, found = 0;

        for (d = 0; d < s.v.n_dest && !found; d++) {
            for (src = 0; src < MOD_SRC_COUNT; src++) {
                if (mod_view_pin_slot(&s.v, src, d) >= 0) {
                    s.fdest = d;
                    s.fsrc = src;
                    found = 1;
                    break;
                }
            }
        }
    }
    if (c) c->hl = (int8_t)first_cell();
}

/* The MOD page follows the frame's selected track (columns 16-17 are the
 * normal track pads); it has no track selector of its own. */
void ui_mod_set_track(int t)
{
    if (t < 0 || t >= MOD_TRACKS || t == s.track) return;
    s.track = t;
    s.scroll = 0;
    s.fsrc = 0;
    s.fdest = 0;
    refresh();
    {
        int d, src, found = 0;

        for (d = 0; d < s.v.n_dest && !found; d++) {
            for (src = 0; src < MOD_SRC_COUNT; src++) {
                if (mod_view_pin_slot(&s.v, src, d) >= 0) {
                    s.fdest = d;
                    s.fsrc = src;
                    found = 1;
                    break;
                }
            }
        }
    }
}

void ui_mod_pad(ui_ctx_t *c, int row, int col, int vel, bool down)
{
    int dest;

    (void)vel;
    if (!c || !down) return;
    refresh();

    if (col < 0 || col >= MOD_COLS || row < 0 || row >= MOD_ROWS) return;
    dest = s.scroll + row;
    if (dest >= s.v.n_dest) return;
    focus_cell(col, dest);

    if (c->shift) {
        if (remove_focused()) {
            refresh();
            c->hl = (int8_t)first_cell();
        }
        return;
    }
    if (focused_slot() < 0) {
        if (!patch_focused(col, dest)) return;
        refresh();
    }
    c->hl = (int8_t)first_cell();
}

void ui_mod_button(ui_ctx_t *c, int btn, bool down)
{
    char vbuf[20];
    cell_info_t ci;

    if (!c) return;
    if (btn == UI_BTN_SHIFT) {
        c->shift = down ? 1 : 0;
        return;
    }
    if (!down) return;
    refresh();

    switch (btn) {
    case UI_BTN_A:
        if (s.page == UI_MOD_PAGE_KNOBS) {
            int cur = (c->hl >= 0 && c->hl < 15) ? c->hl : first_cell();
            for (int n = 1; n <= 15; n++) {
                int idx = (cur - n + 15) % 15;
                build_cell(idx, vbuf, sizeof vbuf, &ci);
                if (ci.mapped) { c->hl = (int8_t)idx; break; }
            }
        } else {
            scroll_by(-1);
        }
        break;
    case UI_BTN_B:
        if (s.page == UI_MOD_PAGE_KNOBS) {
            int cur = (c->hl >= 0 && c->hl < 15) ? c->hl : first_cell();
            for (int n = 1; n <= 15; n++) {
                int idx = (cur + n) % 15;
                build_cell(idx, vbuf, sizeof vbuf, &ci);
                if (ci.mapped) { c->hl = (int8_t)idx; break; }
            }
        } else {
            scroll_by(1);
        }
        break;
    case UI_BTN_PAGE_DOWN:
        if (s.page == UI_MOD_PAGE_MATRIX) {
            s.page = UI_MOD_PAGE_KNOBS;
            if (c->hl < 0 || c->hl >= 15) c->hl = (int8_t)first_cell();
        }
        break;
    case UI_BTN_PAGE_UP:
        if (s.page == UI_MOD_PAGE_KNOBS) s.page = UI_MOD_PAGE_MATRIX;
        break;
    case UI_BTN_ENC:
        if (s.page == UI_MOD_PAGE_MATRIX) {
            s.page = UI_MOD_PAGE_KNOBS;
            if (c->hl < 0 || c->hl >= 15) c->hl = (int8_t)first_cell();
            break;
        }
        if (c->hl < 0 || c->hl >= 15) c->hl = (int8_t)first_cell();
        build_cell(c->hl, vbuf, sizeof vbuf, &ci);
        if (!ci.mapped) break;
        if (c->shift) {
            apply_cell(c->hl, 0, 0, 1);
        } else if (ci.kind == CELL_ENUM) {
            int n = ci.imax - ci.imin + 1;
            int next = n > 0 ? (ci.raw - ci.imin + 1) % n + ci.imin : ci.raw;

            (void)apply_cell(c->hl, next - ci.raw, 0, 0);
        }
        break;
    default:
        break;
    }
}

void ui_mod_encoder(ui_ctx_t *c, int delta)
{
    if (!c || delta == 0) return;
    refresh();
    if (s.page == UI_MOD_PAGE_MATRIX) {
        scroll_by(delta);
        return;
    }
    if (c->hl < 0 || c->hl >= 15) c->hl = (int8_t)first_cell();
    if (apply_cell(c->hl, delta, c->shift != 0, 0))
        c->hl = clampi(c->hl, 0, 14);
}

int ui_mod_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    int k;

    (void)c;
    (void)shift;
    if (!out) return -1;
    ui_knob_slot_init15(out);
    refresh();
    if (s.page != UI_MOD_PAGE_KNOBS) return 0;
    for (k = 0; k < 15; k++) {
        char vbuf[20];
        cell_info_t ci;

        build_cell(k, vbuf, sizeof vbuf, &ci);
        if (!ci.mapped) continue;
        /* Declare the cell's own granularity so RANDOMIZE/MUTATE can walk
         * the same board a hand turns: an enum is one table step, a
         * continuous cell a fine step of its range. */
        if (ci.kind == CELL_ENUM)
            ui_knob_slot_set_range_full(&out[k], ci.label, vbuf,
                                        (float)ci.raw, (float)ci.imin,
                                        (float)ci.imax, 1.0f,
                                        UI_CELL_DISCRETE, k);
        else
            ui_knob_slot_set_range_full(&out[k], ci.label, vbuf,
                                        (float)ci.raw, (float)ci.imin,
                                        (float)ci.imax, 0.0f,
                                        UI_CELL_CONTINUOUS, k);
    }
    return 0;
}

int ui_mod_knob(ui_ctx_t *c, int knob, int delta_steps, int shift)
{
    if (!c || knob < 0 || knob >= 15 || delta_steps == 0) return 0;
    if (s.page != UI_MOD_PAGE_KNOBS) return 0;
    refresh();
    if (!apply_cell(knob, delta_steps, shift, 0)) return 0;
    c->hl = (int8_t)knob;
    return 1;
}

int ui_mod_matrix_pages(const ui_ctx_t *c)
{
    (void)c;
    return 1;
}

int ui_mod_page(void) { return s.page; }
int ui_mod_active_track(void) { return s.track; }
int ui_mod_scroll(void) { return s.scroll; }
int ui_mod_focus_src(void) { return s.fsrc; }
int ui_mod_focus_dest(void) { return s.fdest; }

int ui_mod_row_name(const ui_ctx_t *c, int row, char *out, int cap)
{
    int dest;

    (void)c;
    if (!out || cap <= 0 || row < 0 || row >= MOD_ROWS) return -1;
    dest = s.scroll + row;
    if (dest >= s.v.n_dest) {
        out[0] = '\0';
        return -1;
    }
    row_label(dest, out, (size_t)cap);
    return 0;
}

int ui_mod_header_text(const ui_ctx_t *c, char *left, int lcap,
                       char *right, int rcap)
{
    (void)c;
    if (!left || lcap <= 0 || !right || rcap <= 0) return -1;
    refresh();
    if (s.page == UI_MOD_PAGE_MATRIX) {
        ui_snprintf(left, (size_t)lcap, "T%02d %s // MOD MATRIX", s.track + 1,
                    s.v.engine[0] ? s.v.engine : "ENGINE");
        ui_snprintf(right, (size_t)rcap, "SLOTS %d/16",
                    (int)s.v.vm.npins[s.track]);
        return 0;
    }
    ui_snprintf(left, (size_t)lcap, "T%02d KNOBS // %s -> %s", s.track + 1,
                mod_src_name(s.fsrc), focused_dest_name());
    ui_snprintf(right, (size_t)rcap, "BACK: MATRIX");
    return 0;
}

void ui_mod_draw(ui_ctx_t *c)
{
    const ui_theme_t *t;

    if (!c || !c->dl) return;
    t = ui_mode_theme_bt(c);
    refresh();
    if (s.page == UI_MOD_PAGE_MATRIX) draw_matrix(c, t);
    else draw_knobs(c, t);
}

/* CLEAR (VIEW) on the MOD page: remove the focused pin.  The frame only
 * calls this while the MOD overlay is up, so a page with no focused pin
 * reports "nothing cleared" and the button stays silent. */
int ui_mod_clear(ui_ctx_t *c)
{
    if (!c) return 0;
    refresh();
    if (!remove_focused()) return 0;
    refresh();
    c->hl = (int8_t)first_cell();
    return 1;
}

void ui_mod_leds(ui_ctx_t *c, uint8_t led[8][16])
{
    int row, col;

    if (!led) return;
    memset(led, 0, 8u * 16u);
    if (!c) return;
    refresh();

    for (row = 0; row < MOD_ROWS; row++) {
        int dest = s.scroll + row;

        if (dest >= s.v.n_dest) continue;
        for (col = 0; col < MOD_COLS; col++) {
            int slot = mod_view_pin_slot(&s.v, col, dest);
            const mod_pin_t *pin = slot >= 0 ? &s.v.vm.pin[s.track][slot] : NULL;

            if (!pin) continue;
            if (dest == s.fdest && col == s.fsrc)
                led[row][col] = ui_led_make(0, 1, 0);
            else if (mod_pin_muted(pin))
                led[row][col] = ui_led_make(0, 0, 1);
            else
                led[row][col] = ui_led_make(0, 0, 0);
        }
    }
}
