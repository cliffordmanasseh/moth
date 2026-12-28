#include <string.h>
#include "ui_sound_internal.h"

/* ------------------------------------------------- FM X/Y macro (K9) ---
 *
 * The FM core page's K9 is a UI MACRO, not an engine parameter: one knob
 * that sets the balance between the carrier and modulator levels live.
 * The carrier/modulator split comes from the engine's own algorithm
 * table (engine/engines/fm.h, the single source of truth), the share maths
 * lives in apps/composer/patch/fm_xy.c (its header has the exact curves), and
 * the writes go through ui_sound_param_changed(), so the level cells, the sound
 * and saved projects all follow.
 *
 * Stored state, UI layer only (never engine state, never saved):
 *   xy_x[track]      the share the macro last applied
 *   xy_active[track] the macro was the last writer of the levels
 * The cell always displays the share derived from the current levels,
 * so hand edits and algorithm changes can never make it jump.  An
 * active macro is re-applied when the ALGORITHM parameter changes (the
 * new carrier/modulator split takes the same share of the same pool);
 * a direct LEVEL edit deactivates it. */

/* The carrier mask of the track's current algorithm, from the engine's
 * own table (fm.h).  The engine is always four-operator. */
static uint8_t fm_track_split(const ui_ctx_t *c, int *ops)
{
    proj_track_t *tr = ui_sound_track_of(c);
    int ia;
    float a;

    *ops = 4;
    if (!tr) return 0x0Fu;
    ia = engine_ui_param_id((int)tr->engine, "algorithm");
    if (ia < 0) return 0x0Fu;
    a = tr->param[ia];
    return fm_carrier_mask((int)(a + (a < 0.0f ? -0.5f : 0.5f)));
}

/* The active operators' current levels and the algorithm's mask. */
static uint8_t fm_levels_read(const ui_ctx_t *c, float lv[4], int *ops)
{
    proj_track_t *tr = ui_sound_track_of(c);
    uint8_t carriers = fm_track_split(c, ops);
    int op;

    for (op = 0; op < 4; op++) lv[op] = 0.0f;
    if (!tr) return carriers;
    for (op = 0; op < *ops; op++) {
        int il = engine_ui_param_suffix((int)tr->engine, "level", op + 1);

        if (il >= 0 && il < PROJ_PARAMS) lv[op] = tr->param[il];
    }
    return carriers;
}

/* What the X/Y cell shows: the modulator share of the level pool,
 * derived from the levels themselves (0.5 when the pool is empty). */
float ui_sound_fm_xy_shown(const ui_ctx_t *c)
{
    float lv[4];
    int ops;
    uint8_t carriers = fm_levels_read(c, lv, &ops);

    return fm_xy_share(lv, ops, carriers);
}

/* Write the active operators' levels through the normal parameter path. */
static void fm_xy_write(ui_ctx_t *c, const float lv[4], int ops)
{
    proj_track_t *tr = ui_sound_track_of(c);
    int op;

    if (!tr) return;
    for (op = 0; op < ops; op++) {
        int il = engine_ui_param_suffix((int)tr->engine, "level", op + 1);

        if (il >= 0 && il < PROJ_PARAMS)
            ui_sound_param_changed(c, il, lv[op]);
    }
}

/* Turn the macro.  The knob continues from the stored share while the
 * macro is active and from the derived one after hand edits, so it never
 * jumps; the stored share is the one the levels actually achieved (a
 * saturated group clamps short of the request).  One detent is 1/256 of
 * the 0..1 share, Shift is 10% (ui_shift.h). */
void ui_sound_fm_xy_step(ui_ctx_t *c, int delta, int coarse)
{
    float lv[4];
    float dv, x;
    int ops;
    uint8_t carriers = fm_levels_read(c, lv, &ops);

    if (ops <= 0) return;
    dv = (float)ui_sound_clamp_int(delta, -32, 32);
    /* Remember the levels the macro started from and always scale THOSE, so
     * turning away and back to the same share restores them (BUG_HUNT 7). */
    if (!ui_sound_s.xy_active[c->track])
        memcpy(ui_sound_s.xy_base[c->track], lv, sizeof lv);
    memcpy(lv, ui_sound_s.xy_base[c->track], sizeof lv);
    x = ui_sound_s.xy_active[c->track] ? ui_sound_s.xy_x[c->track]
                               : fm_xy_share(lv, ops, carriers);
    x += coarse ? ui_shift_step_frac((int)dv) : dv * (1.0f / 256.0f);
    fm_xy_scale(lv, ops, carriers, x);
    fm_xy_write(c, lv, ops);
    ui_sound_s.xy_x[c->track] = fm_xy_share(lv, ops, carriers);
    ui_sound_s.xy_active[c->track] = 1;
}

void ui_sound_fm_xy_reset(ui_ctx_t *c)
{
    float lv[4];
    int ops;
    uint8_t carriers = fm_levels_read(c, lv, &ops);

    if (ops <= 0) return;
    if (!ui_sound_s.xy_active[c->track])
        memcpy(ui_sound_s.xy_base[c->track], lv, sizeof lv);
    memcpy(lv, ui_sound_s.xy_base[c->track], sizeof lv);
    fm_xy_scale(lv, ops, carriers, 0.5f);
    fm_xy_write(c, lv, ops);
    ui_sound_s.xy_x[c->track] = fm_xy_share(lv, ops, carriers);
    ui_sound_s.xy_active[c->track] = 1;
}

/* An algorithm change with an active macro: the stored share is applied
 * to the new carrier/modulator split, keeping the level pool. */
static void fm_xy_reapply(ui_ctx_t *c)
{
    float lv[4];
    int ops;
    uint8_t carriers;

    if (!ui_sound_s.xy_active[c->track]) return;
    carriers = fm_levels_read(c, lv, &ops);
    if (ops <= 0) return;
    fm_xy_scale(lv, ops, carriers, ui_sound_s.xy_x[c->track]);
    fm_xy_write(c, lv, ops);
    ui_sound_s.xy_x[c->track] = fm_xy_share(lv, ops, carriers);
}

/* After a direct edit of an FM parameter: a LEVEL edit means the macro
 * is no longer the last writer (deactivate); an ALGORITHM edit re-applies
 * an active macro to the new routing. */
void ui_sound_fm_param_edited(ui_ctx_t *c, int id)
{
    proj_track_t *tr = ui_sound_track_of(c);
    int type = tr ? (int)tr->engine : -1;
    int i;

    if (!tr || type != ui_sound_fm_id()) return;
    for (i = 0; i < 4; i++) {
        int il = engine_ui_param_suffix(type, "level", i + 1);

        if (il == id) {
            ui_sound_s.xy_active[c->track] = 0;
            return;
        }
    }
    if (id == engine_ui_param_id(type, "algorithm"))
        fm_xy_reapply(c);
}

/* -------------------------------------------------------- ENVELOPES page ---
 *
 * One page, two engines.  FM has ten targets (fm.h): OP1..OP4 AMP, OP1..OP4
 * PITCH, GLOBAL AMP, GLOBAL PITCH; the wavetable has nine (wavetable.h):
 * GLOBAL AMP, GLOBAL PITCH, O1/O2 POS, O1/O2 PITCH, SUB LEVEL, NOISE LEVEL,
 * X-MOD DEPTH.  Rows 1 and 2 always edit the TARGET envelope; a target
 * whose ADSR is the engine's own parameter (FM OPn AMP, wavetable GLOBAL
 * AMP) reuses it, everything else lives in the engine's envelope extension
 * (fm.h / wavetable.h).  Row 3 (per-source velocity) and K14 (the patch
 * randomizer) do not depend on the target. */

static const char *const s_fmenv_name[FMENV_TARGETS] = {
    "OP1 AMP", "OP2 AMP", "OP3 AMP", "OP4 AMP",
    "OP1 PITCH", "OP2 PITCH", "OP3 PITCH", "OP4 PITCH",
    "GLOBAL AMP", "GLOBAL PITCH"
};

static const char *const s_wtenv_name[WTENV_TARGETS] = {
    "GLOBAL AMP", "GLOBAL PITCH", "O1 POS", "O2 POS", "O1 PITCH",
    "O2 PITCH", "SUB LEVEL", "NOISE LEVEL", "X-MOD DEPTH"
};

/* The sample engine's two envelopes: the amplitude
 * AHDSR the voice plays, and the pitch envelope. */
static const char *const s_smpenv_name[SMP_ENV_TARGETS] = {
    "AMP", "PITCH"
};

const char *const ui_sound_wtenv_vel[WTENV_VEL_COUNT] = {
    "O1 VEL", "O2 VEL", "SUB VEL", "NOISE VEL"
};

/* Which engine owns the ENVELOPES page on this track. */
int ui_sound_env_engine_of(const ui_ctx_t *c)
{
    int type = ui_sound_engine_type_of(c);

    if (type >= 0 && type == ui_sound_fm_id()) return ENV_FM;
    if (type >= 0 && type == ui_sound_wt_id()) return ENV_WT;
    if (type >= 0 && type == ui_sound_smp_id()) return ENV_SMP;
    return ENV_NONE;
}

int ui_sound_env_target_count_of(int eng)
{
    if (eng == ENV_FM) return FMENV_TARGETS;
    if (eng == ENV_WT) return WTENV_TARGETS;
    if (eng == ENV_SMP) return SMP_ENV_TARGETS;
    return 0;
}

const char *ui_sound_env_target_name_of(int eng, int target)
{
    if (eng == ENV_FM && target >= 0 && target < FMENV_TARGETS)
        return s_fmenv_name[target];
    if (eng == ENV_WT && target >= 0 && target < WTENV_TARGETS)
        return s_wtenv_name[target];
    if (eng == ENV_SMP && target >= 0 && target < SMP_ENV_TARGETS)
        return s_smpenv_name[target];
    return "-";
}

/* Does the sample engine keep one target-switched envelope parameter set
 * (sample_names.h: `env_slot` selects AMP or PITCH and the nine attack..
 * invert parameters read/write that target)?  The pre-redesign table has no
 * env_slot, so only AMP's stages are parameters there. */
static int smp_switched(int type)
{
    return type == ui_sound_smp_id() &&
           engine_ui_param_id(type, "env_slot") >= 0;
}

/* Point the engine at the envelope target the page is editing.  The engine
 * keeps one parameter set per target and switches on `env_slot`
 * (sample_names.h), so the UI writes the target through the normal
 * parameter path before it reads or writes a target-switched field. */
static void smp_env_select(ui_ctx_t *c, int target)
{
    int type = (int)ui_sound_track_of(c)->engine;
    int id = engine_ui_param_id(type, "env_slot");

    if (!smp_switched(type) || id < 0 || id >= PROJ_PARAMS) return;
    if ((int)(ui_sound_value(c, id) + 0.5f) != target)
        ui_sound_param_changed(c, id, (float)target);
}

/* The engine parameter behind one target-switched envelope field, or -1 when
 * the field lives in the engine's envelope extension.  The sample engine's
 * AMP is the engine's own AHDSR (both targets when the set is switched); the
 * FM OP1..OP4 AMPs and the wavetable AMP follow suit. */
int ui_sound_env_amp_param(int type, int target, int field)
{
    static const char *const base[4] = {
        "attack", "decay", "sustain", "release"
    };
    static const char *const amp[4] = {
        "amp_attack", "amp_decay", "amp_sustain", "amp_release"
    };

    if (field < 0 || field > 3) return -1;
    if (type == ui_sound_wt_id() && target == WTENV_GLOBAL_AMP)
        return engine_ui_param_id(type, amp[field]);
    if (type == ui_sound_smp_id() &&
        (target == SMP_ENV_AMP || smp_switched(type)))
        return engine_ui_param_id(type, base[field]);
    if (type == ui_sound_fm_id() && target >= 0 && target <= 3)
        return engine_ui_param_suffix(type, base[field], target + 1);
    return -1;
}

/* The sample engine's target-switched fields, by the design doc's names: the
 * nine parameters the engine mirrors into its packed envelope table.  PRE has
 * no sample equivalent (the AHDSR's extra stage is HOLD). */
static const char *const s_smp_env_name[ENVX_FIELD_COUNT] = {
    [ENVX_A]        = "attack",
    [ENVX_D]        = "decay",
    [ENVX_S]        = "sustain",
    [ENVX_R]        = "release",
    [ENVX_PRE]      = NULL,
    [ENVX_ATK_SNAP] = "attack_snap",
    [ENVX_REL_SNAP] = "release_snap",
    [ENVX_STRETCH]  = "time_scale",
    [ENVX_INVERT]   = "invert",
    [ENVX_HOLD]     = "hold"
};

/* The sample engine's target-switched parameters. */
static int env_shape_param(int type, int field)
{
    if (!smp_switched(type) || field < 0 || field >= ENVX_FIELD_COUNT)
        return -1;
    if (!s_smp_env_name[field]) return -1;
    return engine_ui_param_id(type, s_smp_env_name[field]);
}

/* The parameter behind one envelope field of one target, or -1 when the
 * extension owns it. */
int ui_sound_env_field_param(int type, int target, int field);

/* One extension field's range, in user units (both pages share them).  The
 * sample engine's HOLD stage is the fifth cell of its page. */
void ui_sound_env_field_range(int eng, int field, float *lo, float *hi)
{
    switch (field) {
    case ENVX_A:       *lo = ENVX_A_MIN;       *hi = ENVX_A_MAX;       break;
    case ENVX_D:       *lo = ENVX_D_MIN;       *hi = ENVX_D_MAX;       break;
    case ENVX_S:       *lo = ENVX_S_MIN;       *hi = ENVX_S_MAX;       break;
    case ENVX_R:       *lo = ENVX_R_MIN;       *hi = ENVX_R_MAX;       break;
    case ENVX_PRE:     *lo = ENVX_PRE_MIN;     *hi = ENVX_PRE_MAX;     break;
    case ENVX_HOLD:
        if (eng == ENV_SMP) { *lo = ENVX_HOLD_MIN; *hi = 1.5f; }
        else { *lo = 0.0f; *hi = 1.0f; }
        break;
    case ENVX_ATK_SNAP:
    case ENVX_REL_SNAP:*lo = ENVX_SNAP_MIN;    *hi = ENVX_SNAP_MAX;    break;
    case ENVX_STRETCH: *lo = ENVX_STRETCH_MIN; *hi = ENVX_STRETCH_MAX; break;
    default:           *lo = 0.0f;             *hi = 1.0f;             break;
    }
}

/* The neutral value a cleared extension holds: the fine-turn stop.  ATTACK,
 * SUSTAIN, PRE-DLY and HOLD rest at 0, DECAY and RELEASE at their 1 ms
 * minimum (a cleared table reads 0 ms there; with ATTACK and SUSTAIN at 0
 * the envelope is off either way). */
static float env_field_default(int field, float lo)
{
    switch (field) {
    case ENVX_ATK_SNAP:
    case ENVX_REL_SNAP: return 0.5f;
    case ENVX_STRETCH:  return 1.0f;
    default:            return lo > 0.0f ? lo : 0.0f;
    }
}

/* The value string the ENV cells draw (same style as put_value). */
int ui_sound_env_field_value(int field, float v, char *out, size_t cap)
{
    if (field == ENVX_PRE || field == ENVX_HOLD) {
        if (v < 0.9995f)
            ui_snprintf(out, cap, "%d ms", (int)(v * 1000.0f + 0.5f));
        else
            ui_snprintf(out, cap, "%.2D s", ui_fix(v, 2));
        return 0;
    }
    if (field == ENVX_ATK_SNAP || field == ENVX_REL_SNAP) {
        ui_snprintf(out, cap, "%d%%",
                    (int)((v - 0.5f) * 100.0f + 50.5f));
        return 0;
    }
    if (field == ENVX_STRETCH) {
        ui_snprintf(out, cap, "%.2Dx", ui_fix(v, 2));
        return 0;
    }
    if (field == ENVX_S) {
        ui_snprintf(out, cap, "%d%%", (int)(v * 100.0f + 0.5f));
        return 0;
    }
    if (field == ENVX_INVERT) {
        ui_snprintf(out, cap, "%s", v >= 0.5f ? "ON" : "OFF");
        return 0;
    }
    /* A, D, R: seconds. */
    if (v < 0.0005f) {
        ui_snprintf(out, cap, "0 ms");
    } else if (v < 0.9995f) {
        ui_snprintf(out, cap, "%d ms", (int)(v * 1000.0f + 0.5f));
    } else {
        ui_snprintf(out, cap, "%.2D s", ui_fix(v, 2));
    }
    return 0;
}

/* The extension behind this track's engine. */
float ui_sound_env_ext_get(const ui_ctx_t *c, int target, int field)
{
    if (ui_sound_env_engine_of(c) == ENV_WT) return wt_env_get(c->track, target, field);
    if (ui_sound_env_engine_of(c) == ENV_FM) return fm_env_get(c->track, target, field);
    if (ui_sound_env_engine_of(c) == ENV_SMP) return smp_env_get(c->track, target, field);
    return 0.0f;
}

void ui_sound_env_ext_set(const ui_ctx_t *c, int target, int field, float v)
{
    if (ui_sound_env_engine_of(c) == ENV_WT) wt_env_set(c->track, target, field, v);
    else if (ui_sound_env_engine_of(c) == ENV_FM) fm_env_set(c->track, target, field, v);
    else if (ui_sound_env_engine_of(c) == ENV_SMP)
        smp_env_set(c->track, target, field, v);
}

/* The parameter behind one envelope field of one target, or -1 when the
 * extension owns it. */
int ui_sound_env_field_param(int type, int target, int field)
{
    if (field <= ENVX_R) return ui_sound_env_amp_param(type, target, field);
    return env_shape_param(type, field);
}

/* Point the engine at `target` and show its stored envelope: the nine
 * target-switched parameters hold the SELECTED target's values (the engine
 * mirrors them into its packed table), so a target switch loads the new
 * target's values into them. */
void ui_sound_smp_env_push(ui_ctx_t *c, int target)
{
    int type = (int)ui_sound_track_of(c)->engine;
    int slot;

    if (!smp_switched(type)) return;
    slot = engine_ui_param_id(type, "env_slot");
    if (slot >= 0 && (int)(ui_sound_value(c, slot) + 0.5f) != target)
        ui_sound_param_changed(c, slot, (float)target);
    for (int f = 0; f < ENVX_FIELD_COUNT; f++) {
        int id = env_shape_param(type, f);
        float v;

        if (id < 0) continue;
        v = smp_env_get(c->track, target, f);
        /* The table keeps STRETCH as the ratio; the parameter is the
         * time_scale position (0.5 = 1.00x, exp2(4 * (p - 0.5))). */
        if (f == ENVX_STRETCH) v = 0.5f + 0.25f * dsp_lut_log2(v);
        if (ui_sound_value(c, id) != v) ui_sound_param_changed(c, id, v);
    }
}

/* Store one target-switched parameter in the target's packed table now.
 * The engine also mirrors the set on note-on, but with nothing playing a
 * TRGT switch would reload the parameters from a table that never saw the
 * edit. */
void ui_sound_smp_param_to_table(ui_ctx_t *c, int target, int field, int id)
{
    float v = ui_sound_value(c, id);

    if (field == ENVX_STRETCH) v = dsp_lut_exp2(4.0f * (v - 0.5f));
    smp_env_set(c->track, target, field, v);
}

/* The field a rows-1-2 cell edits: K5 is pre-delay on the FM/WT pages and the
 * HOLD stage of the sample engine's AHDSR. */
int ui_sound_env_cell_field(const ui_ctx_t *c, int id)
{
    static const int fld[5] = {
        ENVX_PRE, ENVX_ATK_SNAP, ENVX_REL_SNAP, ENVX_STRETCH, ENVX_INVERT
    };

    if (id > SND_ENV_PRE || id < SND_ENV_INV) return -1;
    if (id == SND_ENV_PRE && ui_sound_env_engine_of(c) == ENV_SMP) return ENVX_HOLD;
    return fld[SND_ENV_PRE - id];
}

/* The value behind one envelope field of one target, wherever it lives. */
static float env_field_value_of(const ui_ctx_t *c, int target, int field)
{
    int type = (int)ui_sound_track_of(c)->engine;
    int id = ui_sound_env_field_param(type, target, field);

    if (id >= 0) return ui_sound_value(c, id);
    return ui_sound_env_ext_get(c, target, field);
}

/* The target's ADSR value, wherever it lives. */
float ui_sound_env_adsr_value(const ui_ctx_t *c, int target, int field)
{
    return env_field_value_of(c, target, field);
}

/* Write one extension field and make the engine rebuild: the
 * "env_slot" parameter write registers the track's extension slot and
 * bumps the parameter epoch in one step (fm.h / wavetable.h).  The sample
 * engine's env_slot is its TARGET selector instead (sample_names.h), so it
 * follows the page's selection. */
void ui_sound_env_commit(ui_ctx_t *c)
{
    proj_track_t *tr = ui_sound_track_of(c);
    int type = tr ? (int)tr->engine : -1;
    int id;

    if (!tr || ui_sound_env_engine_of(c) == ENV_NONE) return;
    id = engine_ui_param_id(type, "env_slot");
    if (id < 0 || id >= PROJ_PARAMS) return;
    if (ui_sound_env_engine_of(c) == ENV_SMP) {
        ui_sound_param_changed(c, id, (float)ui_sound_clamp_int(ui_sound_s.env_tgt[c->track], 0,
                                              SMP_ENV_TARGETS - 1));
        return;
    }
    ui_sound_param_changed(c, id, (float)c->track);
}

float ui_sound_quantise(ui_ctx_t *c, int id, const param_desc_t *d, float v)
{
    if (v < d->min) v = d->min;
    if (v > d->max) v = d->max;
    if (ui_sound_discrete_param(c, id, d))
        v = (float)(int)(v + (v < 0.0f ? -0.5f : 0.5f));
    return v;
}

/* Musical harmonic ratio grid for FM operators (0.25 .. 16.0):
 * quarter-steps up to 2.0, half-steps up to 8.0, integers up to 16.0. */
static const float k_fm_ratios[] = {
    0.25f, 0.50f, 0.75f, 1.00f, 1.25f, 1.50f, 1.75f, 2.00f,
    2.50f, 3.00f, 3.50f, 4.00f, 4.50f, 5.00f, 5.50f, 6.00f,
    6.50f, 7.00f, 7.50f, 8.00f, 9.00f, 10.0f, 11.0f, 12.0f,
    13.0f, 14.0f, 15.0f, 16.0f
};
#define FM_RATIO_COUNT ((int)(sizeof k_fm_ratios / sizeof k_fm_ratios[0]))

static int is_fm_ratio_param(const param_desc_t *d)
{
    return d && d->unit && strcmp(d->unit, "x") == 0 &&
           d->min >= 0.24f && d->min <= 0.26f &&
           d->max >= 15.9f && d->max <= 16.1f;
}

static int is_semitone_param(const param_desc_t *d)
{
    return d && d->unit &&
           (strcmp(d->unit, "st") == 0 || strcmp(d->unit, "semitone") == 0);
}

static float step_fm_ratio(float v, int delta, int coarse, int fine)
{
    if (fine) {
        int dv = ui_sound_clamp_int(delta, -32, 32);
        float nv = v + (float)dv * 0.01f;

        nv = (float)(int)(nv * 100.0f + (nv >= 0.0f ? 0.5f : -0.5f)) * 0.01f;
        if (nv < 0.25f) nv = 0.25f;
        if (nv > 16.0f) nv = 16.0f;
        return nv;
    }
    if (coarse) {
        static const float k_int_ratios[] = {
            0.25f, 0.50f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f,
            9.0f, 10.0f, 11.0f, 12.0f, 13.0f, 14.0f, 15.0f, 16.0f
        };
        int n = (int)(sizeof k_int_ratios / sizeof k_int_ratios[0]);
        int dv = ui_sound_clamp_int(delta, -8, 8);
        int idx;

        if (dv > 0) {
            idx = n - 1;
            for (int i = 0; i < n; i++) {
                if (k_int_ratios[i] > v + 0.005f) { idx = i + dv - 1; break; }
            }
        } else {
            idx = 0;
            for (int i = n - 1; i >= 0; i--) {
                if (k_int_ratios[i] < v - 0.005f) { idx = i + dv + 1; break; }
            }
        }
        return k_int_ratios[ui_sound_clamp_int(idx, 0, n - 1)];
    }
    {
        int dv = ui_sound_clamp_int(delta, -8, 8);
        int idx;

        if (dv > 0) {
            idx = FM_RATIO_COUNT - 1;
            for (int i = 0; i < FM_RATIO_COUNT; i++) {
                if (k_fm_ratios[i] > v + 0.005f) { idx = i + dv - 1; break; }
            }
        } else {
            idx = 0;
            for (int i = FM_RATIO_COUNT - 1; i >= 0; i--) {
                if (k_fm_ratios[i] < v - 0.005f) { idx = i + dv + 1; break; }
            }
        }
        return k_fm_ratios[ui_sound_clamp_int(idx, 0, FM_RATIO_COUNT - 1)];
    }
}

static float step_semitone(float v, const param_desc_t *d,
                           int delta, int coarse, int fine)
{
    float nv;

    if (fine) {
        int dv = ui_sound_clamp_int(delta, -32, 32);

        nv = v + (float)dv * 0.1f;
        nv = (float)(int)(nv * 10.0f + (nv >= 0.0f ? 0.5f : -0.5f)) * 0.1f;
    } else if (coarse) {
        int dv = ui_sound_clamp_int(delta, -8, 8);
        int cur = (int)(v + (v >= 0.0f ? 0.5f : -0.5f));

        nv = (float)(cur + dv * 12);
    } else {
        int dv = ui_sound_clamp_int(delta, -8, 8);

        if (dv > 0) {
            int base = (int)v;
            if ((float)base > v + 0.005f) base--;
            nv = (float)(base + dv);
        } else {
            int base = (int)v;
            if ((float)base < v - 0.005f) base++;
            nv = (float)(base + dv);
        }
    }
    if (nv < d->min) nv = d->min;
    if (nv > d->max) nv = d->max;
    return nv;
}

void ui_sound_step_value(ui_ctx_t *c, int id, int delta, int coarse)
{
    param_desc_t d;
    float v;
    float old;
    int fine = c ? (c->fine != 0) : 0;

    if (ui_sound_desc_for(c, id, &d) != 0) return;
    v = ui_sound_value(c, id);
    old = v;
    if (ui_sound_discrete_param(c, id, &d)) {
        /* Discrete: one detent is one table step; Shift is 10% of the steps
         * (min one), the shared Shift rule. */
        int steps = (int)(d.max - d.min + 0.5f);
        int n = coarse ? ui_shift_step_count(steps) : 1;

        v = v + (float)(ui_sound_clamp_int(delta, -8, 8) * n);
    } else if (is_fm_ratio_param(&d)) {
        v = step_fm_ratio(v, delta, coarse, fine);
    } else if (is_semitone_param(&d)) {
        v = step_semitone(v, &d, delta, coarse, fine);
    } else {
        /* Continuous: one detent is 1/256 of the declared range, Shift is
         * 10%, and encoder fine-tune is 1/1024 (4x finer). */
        int dv = ui_sound_clamp_int(delta, -32, 32);
        float dnorm = fine ? (float)dv * (1.0f / 1024.0f)
                           : (coarse ? ui_shift_step_frac(dv)
                                     : (float)dv * (1.0f / 256.0f));

        if (!(d.max > d.min)) return;
        v = ui_knob_step_to_default(v, d.min, d.max, d.def, dnorm);
    }
    /* The exact default is kept as it is, never rounded off it. */
    ui_sound_param_changed(c, id, v == d.def ? v
                                             : ui_sound_quantise(c, id, &d, v));
    ui_sound_fm_param_edited(c, id);
    ui_sound_drum_param_edited(c, id, old);
}

/* Turn one ENVELOPES cell.  Rows 1-2 edit the TARGET envelope: a target
 * whose ADSR is an engine parameter takes the normal parameter path, every
 * other value lives in the extension.  One detent is 1/256 of the field's
 * range; Shift is exactly 10%.  INVERT flips on any
 * movement. */
void ui_sound_env_field_step(ui_ctx_t *c, int target, int field,
                           int delta, int coarse)
{
    proj_track_t *tr = ui_sound_track_of(c);
    int type = tr ? (int)tr->engine : -1;
    float lo, hi, span, v, old;
    int id;
    int dv, n;

    if (delta == 0 || ui_sound_env_engine_of(c) == ENV_NONE) return;
    id = ui_sound_env_field_param(type, target, field);
    if (id >= 0) {
        /* The engine keeps the value as a parameter: the sample engine's
         * target-switched set must first be pointed at this target. */
        int smp = ui_sound_env_engine_of(c) == ENV_SMP && smp_switched(type);

        if (ui_sound_env_engine_of(c) == ENV_SMP) smp_env_select(c, target);
        if (field == ENVX_INVERT)
            ui_sound_param_changed(c, id, ui_sound_value(c, id) >= 0.5f ? 0.0f : 1.0f);
        else
            ui_sound_step_value(c, id, delta, coarse);
        if (smp) ui_sound_smp_param_to_table(c, target, field, id);
        return;
    }
    if (field == ENVX_INVERT) {
        float cur = ui_sound_env_ext_get(c, target, ENVX_INVERT);

        composer_undo_push_track(c->track, 0u, "ENV");
        ui_sound_env_ext_set(c, target, ENVX_INVERT, cur >= 0.5f ? 0.0f : 1.0f);
        ui_sound_env_commit(c);
        return;
    }
    ui_sound_env_field_range(ui_sound_env_engine_of(c), field, &lo, &hi);
    span = hi - lo;
    if (!(span > 0.0f)) return;
    old = ui_sound_env_ext_get(c, target, field);
    dv = ui_sound_clamp_int(delta, -32, 32);
    composer_undo_push_track(c->track, 0u, "ENV");
    /* A cleared table reads DECAY/RELEASE as 0 ms, under the 1 ms floor:
     * step from the floor, so the first detent is a real step. */
    v = ui_knob_step_to_default(old < lo ? lo : (old > hi ? hi : old),
                                lo, hi, env_field_default(field, lo),
                                (c && c->fine) ? (float)dv * (1.0f / 1024.0f)
                                               : (coarse ? ui_shift_step_frac(dv)
                                                         : (float)dv * (1.0f / 256.0f)));
    ui_sound_env_ext_set(c, target, field, v);
    /* The extension is packed (2 ms, int8 offsets): a detent that rounded
     * back to the stored byte steps on until the value moves. */
    for (n = 0; n < 32 && ui_sound_env_ext_get(c, target, field) == old &&
                v > lo && v < hi; n++) {
        v += (dv > 0 ? 1.0f : -1.0f) * (span * (1.0f / 256.0f));
        if (v < lo) v = lo;
        if (v > hi) v = hi;
        ui_sound_env_ext_set(c, target, field, v);
    }
    ui_sound_env_commit(c);
}

/* Row 3: per-source amplitude velocity, 0..100%, independent of TARGET.
 * FM: the four per-operator values; wavetable: O1, O2, SUB, NOISE. */
float ui_sound_env_vel_get(const ui_ctx_t *c, int source)
{
    if (ui_sound_env_engine_of(c) == ENV_WT) return wt_env_get_vel(c->track, source);
    return fm_env_get_op_vel(c->track, source);
}

static void env_vel_set(ui_ctx_t *c, int source, float v)
{
    if (ui_sound_env_engine_of(c) == ENV_WT) wt_env_set_vel(c->track, source, v);
    else fm_env_set_op_vel(c->track, source, v);
}

void ui_sound_env_vel_step(ui_ctx_t *c, int source, int delta, int coarse)
{
    float old = ui_sound_env_vel_get(c, source), v;
    int dv, n;

    if (delta == 0 || ui_sound_env_engine_of(c) == ENV_NONE) return;
    composer_undo_push_track(c->track, 0u, "ENV");
    dv = ui_sound_clamp_int(delta, -32, 32);
    v = ui_knob_step_to_default(old, 0.0f, ENVX_VEL_MAX, 0.0f,
                                coarse ? ui_shift_step_frac(dv)
                                       : (float)dv * (1.0f / 256.0f));
    env_vel_set(c, source, v);
    /* Stored in whole percent: 1/256 of the range rounds back to the same
     * percent, so a detent steps on until the stored value moves. */
    for (n = 0; n < 32 && ui_sound_env_vel_get(c, source) == old &&
                v > 0.0f && v < ENVX_VEL_MAX; n++) {
        v += (dv > 0 ? 1.0f : -1.0f) * (ENVX_VEL_MAX * (1.0f / 256.0f));
        if (v < 0.0f) v = 0.0f;
        if (v > ENVX_VEL_MAX) v = ENVX_VEL_MAX;
        env_vel_set(c, source, v);
    }
    ui_sound_env_commit(c);
}

void ui_sound_env_reset_cell(ui_ctx_t *c, int id)
{
    int eng = ui_sound_env_engine_of(c);
    int tgt;
    int field = -1;

    if (!c || eng == ENV_NONE) return;
    tgt = ui_sound_s.env_tgt[c->track];
    if (id == SND_ENV_VEL) {
        int src = ui_sound_clamp_int(c->hl - 10, 0, 3);

        composer_undo_push_track(c->track, 0u, "ENV");
        env_vel_set(c, src, 0.0f);
        ui_sound_env_commit(c);
        return;
    }
    if (id <= SND_ENV_A && id >= SND_ENV_R) {
        static const int fld[4] = { ENVX_A, ENVX_D, ENVX_S, ENVX_R };

        field = fld[SND_ENV_A - id];
    } else if (id <= SND_ENV_PRE && id >= SND_ENV_INV) {
        field = ui_sound_env_cell_field(c, id);
    }
    if (field < 0) return;
    {
        proj_track_t *tr = ui_sound_track_of(c);
        int type = tr ? (int)tr->engine : -1;
        int pid = ui_sound_env_field_param(type, tgt, field);

        if (pid >= 0) {
            param_desc_t d;

            if (eng == ENV_SMP) smp_env_select(c, tgt);
            if (ui_sound_desc_for(c, pid, &d) == 0) {
                ui_sound_param_changed(c, pid, d.def);
                if (eng == ENV_SMP && smp_switched(type))
                    ui_sound_smp_param_to_table(c, tgt, field, pid);
            }
            return;
        }
    }
    {
        float lo, hi, def;

        composer_undo_push_track(c->track, 0u, "ENV");
        if (field == ENVX_INVERT) {
            def = 0.0f;
        } else {
            ui_sound_env_field_range(eng, field, &lo, &hi);
            def = env_field_default(field, lo);
        }
        ui_sound_env_ext_set(c, tgt, field, def);
        ui_sound_env_commit(c);
    }
}

/* TARGET: pick which envelope rows 1-2 edit.  Pure UI state; one detent is
 * one target. */
void ui_sound_env_tgt_step(ui_ctx_t *c, int delta)
{
    int n = ui_sound_env_target_count_of(ui_sound_env_engine_of(c));
    int t = ui_sound_s.env_tgt[c->track];

    if (n < 1) return;
    t += delta > 0 ? 1 : -1;
    if (t < 0) t = n - 1;
    if (t >= n) t = 0;
    ui_sound_s.env_tgt[c->track] = (uint8_t)t;
    /* A target-switched engine (the sample engine's env_slot) follows the
     * selection, so the page's rows 1-2 read and write the new target. */
    if (ui_sound_env_engine_of(c) == ENV_SMP) ui_sound_smp_env_push(c, t);
}

/* K14 RANDOM, FM: one knob step = one complete new FM patch (fm_random.h),
 * written through the normal parameter-change path so the sound, the core
 * page cells, saved projects and the undoable path all follow.  The knob
 * position is not a stored value: the cell counts the patches (the dice
 * readout) and the frame's pickup logic keeps every detent live. */
static void fm_random_go(ui_ctx_t *c)
{
    proj_track_t *tr = ui_sound_track_of(c);
    static const char *const adsr_nm[4] = {
        "attack", "decay", "sustain", "release"
    };
    int type = tr ? (int)tr->engine : -1;
    int t = c->track;
    fm_rand_patch_t pat;
    float cur[4];
    int ia, ifb, op, j;

    if (!tr || type != ui_sound_fm_id()) return;
    ia = engine_ui_param_id(type, "algorithm");
    ifb = engine_ui_param_id(type, "feedback");
    for (op = 0; op < 4; op++) {
        int il = engine_ui_param_suffix(type, "level", op + 1);

        cur[op] = (il >= 0) ? ui_sound_value(c, il) : 0.0f;
    }
    {
        uint32_t seed = ui_sound_s.rand_seed[t];
        fm_rand_patch_t prev = ui_sound_s.rand_prev[t];

        fm_random_patch(&seed, cur, &prev, &pat);
        ui_sound_s.rand_seed[t] = seed;
    }
    if (ia >= 0) ui_sound_param_changed(c, ia, (float)pat.algorithm);
    for (op = 0; op < 3; op++) {
        int ir = engine_ui_param_suffix(type, "ratio", op + 2);

        if (ir >= 0) ui_sound_param_changed(c, ir, pat.ratio[op]);
    }
    for (op = 0; op < 4; op++) {
        int il = engine_ui_param_suffix(type, "level", op + 1);

        if (il >= 0) ui_sound_param_changed(c, il, pat.level[op]);
    }
    if (ifb >= 0) ui_sound_param_changed(c, ifb, pat.feedback);
    for (op = 0; op < 4; op++) {
        for (j = 0; j < 4; j++) {
            int ip = engine_ui_param_suffix(type, adsr_nm[j], op + 1);

            if (ip >= 0) ui_sound_param_changed(c, ip, pat.adsr[op][j]);
        }
    }
    /* Envelope shapes through the extension.  PRE-DLY, STRETCH and
     * INVERT are performance settings and stay untouched, the global
     * amp envelope and the velocity row are left alone, and a pitch
     * blip only ever sets its one target (OP1 PITCH, the fundamental
     * carrier's sustained pitch, is never touched).  Reset the packed
     * table around preserved fields so cleared pitch targets return to
     * true 0 ms decay/release without accumulating blips (sound-17). */
    {
        float pre[FMENV_TARGETS], str[FMENV_TARGETS], inv[FMENV_TARGETS];
        float snap[FMENV_TARGETS][2], vel[4], op1p[4], gamp[4];
        int op1p_on = 0, gamp_on = 0;

        for (int ti = 0; ti < FMENV_TARGETS; ti++) {
            pre[ti] = fm_env_get(t, ti, FMENV_PRE);
            str[ti] = fm_env_get(t, ti, FMENV_STRETCH);
            inv[ti] = fm_env_get(t, ti, FMENV_INVERT);
            snap[ti][0] = fm_env_get(t, ti, FMENV_ATK_SNAP);
            snap[ti][1] = fm_env_get(t, ti, FMENV_REL_SNAP);
        }
        for (op = 0; op < 4; op++) vel[op] = fm_env_get_op_vel(t, op);
        for (j = 0; j < 4; j++) {
            op1p[j] = fm_env_get(t, FMENV_OP1_PITCH, j);
            gamp[j] = fm_env_get(t, FMENV_GLOBAL_AMP, j);
            if (op1p[j] > 0.0f) op1p_on = 1;
            if (gamp[j] > 0.0f) gamp_on = 1;
        }
        fm_env_reset(t);
        for (int ti = 0; ti < FMENV_TARGETS; ti++) {
            if (pre[ti] > 0.0f) fm_env_set(t, ti, FMENV_PRE, pre[ti]);
            if (str[ti] != 1.0f) fm_env_set(t, ti, FMENV_STRETCH, str[ti]);
            if (ti < FMENV_OP2_PITCH || ti == FMENV_GLOBAL_AMP) {
                if (inv[ti] >= 0.5f) fm_env_set(t, ti, FMENV_INVERT, inv[ti]);
            }
            if (ti >= 4) {
                if (snap[ti][0] != 0.5f)
                    fm_env_set(t, ti, FMENV_ATK_SNAP, snap[ti][0]);
                if (snap[ti][1] != 0.5f)
                    fm_env_set(t, ti, FMENV_REL_SNAP, snap[ti][1]);
            }
        }
        for (op = 0; op < 4; op++) {
            if (vel[op] > 0.0f) fm_env_set_op_vel(t, op, vel[op]);
        }
        if (op1p_on) {
            for (j = 0; j < 4; j++) fm_env_set(t, FMENV_OP1_PITCH, j, op1p[j]);
        }
        if (gamp_on) {
            for (j = 0; j < 4; j++) fm_env_set(t, FMENV_GLOBAL_AMP, j, gamp[j]);
        }
    }
    for (op = 0; op < 4; op++) {
        fm_env_set(t, op, FMENV_ATK_SNAP, pat.atk_snap[op]);
        fm_env_set(t, op, FMENV_REL_SNAP, pat.rel_snap[op]);
    }
    if (pat.pitch_target >= 0) {
        int tgt = (pat.pitch_target < 3)
            ? FMENV_OP2_PITCH + pat.pitch_target : FMENV_GLOBAL_PITCH;

        for (j = 0; j < 4; j++)
            fm_env_set(t, tgt, j, pat.pitch_adsr[j]);
        fm_env_set(t, tgt, FMENV_INVERT, 0.0f);
    }
    ui_sound_env_commit(c);
    ui_sound_s.rand_step[t]++;
    ui_sound_s.rand_prev[t] = pat;
    ui_sound_s.xy_active[t] = 0;        /* the levels changed wholesale */
}

/* K14 RANDOM, wavetable: the knob's travel maps to the integer step S in
 * 0..100 and the patch is a pure function of S (wt_random.h), so turning
 * back to a step reproduces that step's sound exactly.  Every value goes
 * through the normal parameter-change path; the extension is reset first so
 * the patch is complete and its state does not depend on what was playing.
 * S = 0 leaves the patch alone (the caller does not call us). */
static void wt_random_go(ui_ctx_t *c, int step)
{
    proj_track_t *tr = ui_sound_track_of(c);
    int type = tr ? (int)tr->engine : -1;
    int t = c->track;
    wt_rand_patch_t pat;
    static const char *const amp_nm[4] = {
        "amp_attack", "amp_decay", "amp_sustain", "amp_release"
    };
    int id, i;

    if (!tr || type != ui_sound_wt_id() || step <= 0) return;
    wt_random_patch(step, &pat);

    id = engine_ui_param_id(type, "o1_table");
    if (id >= 0) ui_sound_param_changed(c, id, (float)pat.o1_table);
    id = engine_ui_param_id(type, "o2_table");
    if (id >= 0) ui_sound_param_changed(c, id, (float)pat.o2_table);
    id = engine_ui_param_id(type, "o2_tune");
    if (id >= 0) ui_sound_param_changed(c, id, (float)pat.o2_tune_st);
    id = engine_ui_param_id(type, "routing");
    if (id >= 0) ui_sound_param_changed(c, id, (float)pat.routing);
    id = engine_ui_param_id(type, "xmod");
    if (id >= 0) ui_sound_param_changed(c, id, pat.xmod);
    id = engine_ui_param_id(type, "unison");
    if (id >= 0) ui_sound_param_changed(c, id, pat.unison);
    id = engine_ui_param_id(type, "o1_level");
    if (id >= 0) ui_sound_param_changed(c, id, pat.o1_level);
    id = engine_ui_param_id(type, "o2_level");
    if (id >= 0) ui_sound_param_changed(c, id, pat.o2_level);
    for (i = 0; i < 4; i++) {
        id = engine_ui_param_id(type, amp_nm[i]);
        if (id >= 0) ui_sound_param_changed(c, id, pat.amp_adsr[i]);
    }

    /* One complete extension state: neutral shapes, then the patch's amp
     * envelope defaults are the engine parameters above, and its one
     * modulation envelope (if any). */
    wt_env_reset(t);
    if (pat.env_target >= 0) {
        for (i = 0; i < 4; i++)
            wt_env_set(t, pat.env_target, i, pat.env_adsr[i]);
        wt_env_set(t, pat.env_target, ENVX_INVERT, 0.0f);
    }
    if (pat.vel_source >= 0) wt_env_set_vel(t, pat.vel_source, pat.vel);
    ui_sound_env_commit(c);
    ui_sound_s.rand_step[t] = (uint16_t)step;
    ui_sound_s.xy_active[t] = 0;        /* the levels changed wholesale */
}

/* K14 on either page: FM draws one patch per detent, the wavetable steps S
 * along the knob's travel. */
/* K14 RAND, sample engine: the knob travel is the step 0..100 and the patch
 * is a pure function of the step plus the rack shape (smp_random.h), so
 * turning back to a step reproduces that step's sound exactly.  Every value
 * goes through the normal parameter-change path; the two envelopes go to the
 * engine's packed table (the parameters only hold the selected target), and
 * the selected target's parameters are reloaded afterwards. */
static void smp_rand_go(ui_ctx_t *c, int step)
{
    proj_track_t *tr = ui_sound_track_of(c);
    int type = tr ? (int)tr->engine : -1;
    int t = c->track;
    uint8_t slices[RACK_MAX_SLOTS] = { 0 };
    smp_rand_patch_t pat;
    int n, i, id;

    if (!tr || type != ui_sound_smp_id() || step <= 0) return;
    n = rack_count();
    if (n > RACK_MAX_SLOTS) n = RACK_MAX_SLOTS;
    for (i = 0; i < n; i++) {
        const rack_slot_t *rs = rack_slot(i);

        slices[i] = rs ? rs->slices : 0;
    }
    smp_random_patch(step, n > 0 ? slices : NULL, n, &pat);

    id = engine_ui_param_id(type, "sample");
    if (id >= 0) ui_sound_param_changed(c, id, (float)pat.slot);
    id = engine_ui_param_id(type, "slice");
    if (id >= 0) ui_sound_param_changed(c, id, (float)pat.slice);
    id = engine_ui_param_id(type, "tune");
    if (id >= 0) ui_sound_param_changed(c, id, pat.tune);
    id = engine_ui_param_id(type, "fine");
    if (id >= 0) ui_sound_param_changed(c, id, pat.fine);
    id = engine_ui_param_id(type, "start");
    if (id >= 0) ui_sound_param_changed(c, id, pat.start);
    id = engine_ui_param_id(type, "end");
    if (id >= 0) ui_sound_param_changed(c, id, pat.end);
    id = engine_ui_param_id(type, "reverse");
    if (id >= 0) ui_sound_param_changed(c, id, (float)pat.reverse);
    id = engine_ui_param_id(type, "loop_mode");
    if (id >= 0) ui_sound_param_changed(c, id, (float)pat.loop_mode);
    id = engine_ui_param_id(type, "eco");
    if (id >= 0) ui_sound_param_changed(c, id, (float)pat.eco);
    id = engine_ui_param_id(type, "vel_amp");
    if (id >= 0) ui_sound_param_changed(c, id, pat.vel_amp);
    id = engine_ui_param_id(type, "vel_start");
    if (id >= 0) ui_sound_param_changed(c, id, pat.vel_start);

    /* The AMP envelope, and the PITCH one only when the patch has it. */
    smp_env_set(t, SMP_ENV_AMP, ENVX_A, pat.amp_attack);
    smp_env_set(t, SMP_ENV_AMP, ENVX_D, pat.amp_decay);
    smp_env_set(t, SMP_ENV_AMP, ENVX_S, pat.amp_sustain);
    smp_env_set(t, SMP_ENV_AMP, ENVX_R, pat.amp_release);
    smp_env_set(t, SMP_ENV_AMP, ENVX_HOLD, pat.amp_hold);
    if (pat.pitch_on) {
        smp_env_set(t, SMP_ENV_PITCH, ENVX_A, pat.pitch_attack);
        smp_env_set(t, SMP_ENV_PITCH, ENVX_D, pat.pitch_decay);
        smp_env_set(t, SMP_ENV_PITCH, ENVX_S, pat.pitch_sustain);
        smp_env_set(t, SMP_ENV_PITCH, ENVX_R, pat.pitch_release);
        smp_env_set(t, SMP_ENV_PITCH, ENVX_HOLD, 0.0f);
        smp_env_set(t, SMP_ENV_PITCH, ENVX_INVERT, 0.0f);
    } else {
        smp_env_set(t, SMP_ENV_PITCH, ENVX_A, 0.0f);
        smp_env_set(t, SMP_ENV_PITCH, ENVX_D, 0.0f);
        smp_env_set(t, SMP_ENV_PITCH, ENVX_S, 0.0f);
        smp_env_set(t, SMP_ENV_PITCH, ENVX_R, 0.0f);
        smp_env_set(t, SMP_ENV_PITCH, ENVX_HOLD, 0.0f);
        smp_env_set(t, SMP_ENV_PITCH, ENVX_INVERT, 0.0f);
    }
    /* Show the newly stored envelope of the target the page is editing. */
    ui_sound_smp_env_push(c, ui_sound_s.env_tgt[t]);
}

void ui_sound_env_random_step(ui_ctx_t *c, int delta)
{
    int eng = ui_sound_env_engine_of(c);

    if (eng == ENV_FM) fm_random_go(c);
    else if (eng == ENV_WT && delta != 0) {
        int sv = (int)ui_sound_s.rand_step[c->track] + (delta > 0 ? 1 : -1);

        if (sv < 0) sv = 0;
        if (sv > 100) sv = 100;
        ui_sound_s.rand_step[c->track] = (uint16_t)sv;
        if (sv > 0) wt_random_go(c, sv);
    } else if (eng == ENV_SMP && delta != 0) {
        /* The sample page's randomizer: the knob travel is the step 0..100,
         * stored in the engine's "rand" parameter, and each step applies
         * smp_random_patch(step) through the normal parameter path. */
        int type = (int)ui_sound_track_of(c)->engine;
        int id = engine_ui_param_id(type, "rand");
        int step;

        if (id < 0) return;
        step = (int)(ui_sound_value(c, id) + 0.5f) + (delta > 0 ? 1 : -1);
        if (step < 0) step = 0;
        if (step > 100) step = 100;
        if (step > 0) smp_rand_go(c, step);
        ui_sound_param_changed(c, id, (float)step);
    }
}

/* The engine parameter behind a sample page cell, by name (the design doc's
 * canonical names), or -1 when the track is not on the sample engine. */
int ui_sound_smp_param(const ui_ctx_t *c, const char *name)
{
    proj_track_t *tr = ui_sound_track_of(c);

    if (!tr || (int)tr->engine != ui_sound_smp_id()) return -1;
    return engine_ui_param_id((int)tr->engine, name);
}

/* The PLAY & CHOP page's SAMPLE cell: the knob steps through the loaded
 * slots only.  The cassette rack is always compacted (slot 0..count-1, no
 * gaps, model/rack.h), so the cell clamps at the ends and can never land on
 * an empty tape. */
void ui_sound_smp_slot_step(ui_ctx_t *c, int id, int delta)
{
    int n = rack_count();
    int slot;

    if (n < 1) return;                    /* nothing loaded: the cell rests */
    slot = (int)(ui_sound_value(c, id) + 0.5f) + (delta > 0 ? 1 : -1);
    if (slot > n - 1) slot = n - 1;
    if (slot < 0) slot = 0;
    ui_sound_param_changed(c, id, (float)slot);
}

/* ------------------------------------------------------- drum pages --- */

_Static_assert(DRUM_PARAM_COUNT <= PROJ_DRUM_PARAMS,
               "a drum sound fits in proj_drum_sound_t");
_Static_assert(DRUM_MODEL_COUNT <= PROJ_DRUM_MODELS,
               "every drum model has a proj_drum_mem_t slot");

static void drum_apply_model_defaults(ui_ctx_t *c, int model);

/* MODEL changed from `old_model`: keep the sound just played under the model
 * left, then bring back this track's own sound for the new model, or the
 * model's stock patch the first time it is chosen. */
static void drum_model_switch(ui_ctx_t *c, int old_model, int model)
{
    proj_track_t *tr = ui_sound_track_of(c);
    proj_drum_mem_t *mem;
    proj_drum_sound_t *keep, *back;

    if (!tr || !c->p || c->track < 0 || c->track >= PROJ_TRACKS) return;
    mem = &c->p->drum_mem[c->track];
    if (old_model >= 0 && old_model < DRUM_MODEL_COUNT) {
        keep = &mem->model[old_model];
        for (int i = 0; i < DRUM_PARAM_COUNT; i++) keep->v[i] = tr->param[i];
        keep->v[DRUM_PARAM_MODEL] = (float)old_model;
        keep->valid = 1u;
    }
    if (model < 0 || model >= DRUM_MODEL_COUNT) return;
    back = &mem->model[model];
    if (!back->valid) {
        drum_apply_model_defaults(c, model);
        return;
    }
    for (int i = 0; i < DRUM_PARAM_COUNT && i < PROJ_PARAMS; i++) {
        float v = (i == DRUM_PARAM_MODEL) ? (float)model : back->v[i];

        if (tr->param[i] != v) ui_sound_param_changed(c, i, v);
    }
}

/* The model's default patch, from the engine's shared metadata
 * (engine/engines/drums2_models.h): all thirty values, written through the
 * normal parameter path by canonical name so the sound, the sinks and a
 * saved project all follow in the same step. */
static void drum_apply_model_defaults(ui_ctx_t *c, int model)
{
    proj_track_t *tr = ui_sound_track_of(c);
    int type = tr ? (int)tr->engine : -1;
    float v[DRUM_PARAM_COUNT];

    if (!tr || !ui_sound_drum_engine(type)) return;
    drum_model_defaults(model, v);
    for (int i = 0; i < DRUM_PARAM_COUNT && i < PROJ_PARAMS; i++)
        ui_sound_param_changed(c, i, v[i]);
}

/* The drum page's K14: the knob's travel is the seed step 0..100, and one
 * step writes one complete model-locked patch through the normal parameter
 * path.  The engine's drum_randomize() leaves the patch alone at seed 0 and
 * jitters the model defaults from the current values otherwise. */
static void drum_random_go(ui_ctx_t *c, int step)
{
    proj_track_t *tr = ui_sound_track_of(c);
    int type = tr ? (int)tr->engine : -1;
    float v[DRUM_PARAM_COUNT];

    if (!tr || !ui_sound_drum_engine(type) || step <= 0) return;
    /* Start from the values that are playing so the untouched DYNAMICS
     * fields (ATK, TRIG, velocity, organic) stay where they are. */
    _Static_assert(DRUM_PARAM_COUNT <= PROJ_PARAMS,
                   "drum params must fit in PROJ_PARAMS");
    for (int i = 0; i < DRUM_PARAM_COUNT; i++)
        v[i] = ui_sound_value(c, i);
    drum_randomize(ui_sound_drum_model(c), step, v);
    for (int i = 0; i < DRUM_PARAM_COUNT && i < PROJ_PARAMS; i++)
        if (tr->param[i] != v[i]) ui_sound_param_changed(c, i, v[i]);
}

/* A direct parameter edit: a drum MODEL change keeps the sound under the
 * model left and brings back the track's sound for the new model (its stock
 * patch the first time), and a RAND seed step applies the engine's
 * model-locked randomizer.  Both go through the normal parameter path, and
 * both act only when the value really changed: a turn at the end of the
 * range (or a repeated pick) is a no-op, so a model change writes once and
 * the loop terminates. */
void ui_sound_drum_param_edited(ui_ctx_t *c, int id, float old_value)
{
    proj_track_t *tr = ui_sound_track_of(c);
    int type = tr ? (int)tr->engine : -1;
    int mid, rid;

    if (!tr || !ui_sound_drum_engine(type)) return;
    mid = DRUM_PARAM_MODEL;
    rid = DRUM_PARAM_RAND;
    if (tr->param[id] == old_value) return;
    if (id == mid) {
        drum_model_switch(c, (int)(old_value + 0.5f), ui_sound_drum_model(c));
        return;
    }
    if (id == rid) {
        int step = (int)(tr->param[id] + (tr->param[id] < 0.0f ? -0.5f : 0.5f));

        drum_random_go(c, step);
    }
}


int ui_sound_env_page(const ui_ctx_t *c)
{
    if (!c) return 0;
    if (ui_sound_smp_shape_bank(c, c->page - 1)) return 1;
    if (c->page != 3) return 0;
    return ui_sound_fm_env_bank(c, 2) || ui_sound_wt_env_bank(c, 2);
}

int ui_sound_env_engine(const ui_ctx_t *c)
{
    return ui_sound_env_engine_of(c);
}

/* The ENV page's selected target and the names the overlay prints. */
int ui_sound_env_target(const ui_ctx_t *c)
{
    if (!c || c->track < 0 || c->track >= PROJ_TRACKS) return 0;
    return ui_sound_s.env_tgt[c->track];
}

int ui_sound_env_target_count(const ui_ctx_t *c)
{
    return ui_sound_env_target_count_of(ui_sound_env_engine_of(c));
}

const char *ui_sound_env_target_name(const ui_ctx_t *c, int target)
{
    return ui_sound_env_target_name_of(ui_sound_env_engine_of(c), target);
}

/* One stored field of the selected engine's envelope extension, in user
 * units.  Shared by the page tests and any overlay that needs the value
 * behind a target-switched cell. */
/* One stored field of the selected engine's envelope extension, in user
 * units.  Shared by the page tests and any overlay that needs the value
 * behind a target-switched cell; a field the engine keeps as a parameter
 * (the sample engine's env_slot set, the AMP ADSRs) is not an extension
 * value and reads through its parameter. */
float ui_sound_env_field(const ui_ctx_t *c, int target, int field)
{
    return ui_sound_env_ext_get(c, target, field);
}

/* The RANDOM cell's dice readout and the overlay's count: FM counts the
 * patches drawn, the wavetable shows its current step S. */
int ui_sound_env_rand_count(int track)
{
    if (track < 0 || track >= PROJ_TRACKS) return 0;
    return (int)ui_sound_s.rand_step[track];
}

/* The pages where the frame's K0/K5 are freed for the engine: the FM and WT
 * core pages (SOUND page 2, bank index 0) and the sample engine's
 * two knob boards (SOUND pages 3 and 4).  The frame's knob dispatch
 * (app_knobs.c) asks this before routing K0/K5 to VOL/TEMPO; the caller
 * owns the mode and overlay checks, this only answers the page. */
