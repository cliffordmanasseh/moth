/* Generate 192 factory presets (64 Wavetable, 64 FM, 64 Drums) as SD-ready
 * .BNK files (PRESET_W.BNK, PRESET_F.BNK, PRESET_D.BNK) and audit every preset
 * through the real engine + filter + MOD + insert FX DSP chain.
 *
 * Usage:
 *   gen_factory_presets [--out-dir DIR] [--verify]
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "apps/composer/control/mod_audio.h"
#include "engine/dsp_filter.h"
#include "engine/engine.h"
#include "engine/env_ext.h"
#include "engine/engines/drums2_models.h"
#include "engine/engines/fm.h"
#include "engine/engines/wavetable.h"
#include "fx/fx.h"
#include "fx/fx_global.h"
#include "fx/fx_insert.h"
#include "fx/fx_params.h"
#include "model/param.h"
#include "model/preset_lib.h"
#include "seq/mod/mod.h"

/* Wavetable tables (wavetable.c). */
enum {
    WTT_BASIC = 0, WTT_PWM, WTT_ANLG, WTT_VOCAL, WTT_GLASS,
    WTT_FOLD, WTT_RESO, WTT_CRUSH, WTT_GRWL1, WTT_GRWL2,
    WTT_GRWL3, WTT_GROAN, WTT_SCRM, WTT_DIRTY, WTT_ACID,
    WTT_EBASS, WTT_SQSWP, WTT_SCRAP, WTT_FMSYN, WTT_ROBOT
};

/* FM param indices matching engine/engines/fm.c fm_param_info[]. */
enum {
    FMP_ALG = 0,
    FMP_RATIO1, FMP_RATIO2, FMP_RATIO3, FMP_RATIO4,
    FMP_LEVEL1, FMP_LEVEL2, FMP_LEVEL3, FMP_LEVEL4,
    FMP_FEEDBACK,
    FMP_ATTACK1, FMP_ATTACK2, FMP_ATTACK3, FMP_ATTACK4,
    FMP_DECAY1,  FMP_DECAY2,  FMP_DECAY3,  FMP_DECAY4,
    FMP_SUSTAIN1, FMP_SUSTAIN2, FMP_SUSTAIN3, FMP_SUSTAIN4,
    FMP_RELEASE1, FMP_RELEASE2, FMP_RELEASE3, FMP_RELEASE4,
    FMP_DETUNE1, FMP_DETUNE2, FMP_DETUNE3, FMP_DETUNE4,
    FMP_ENV_SLOT
};

enum {
    NOTE_BASS = 36,  /* C2 */
    NOTE_MID  = 60,  /* C4 */
    NOTE_HIGH = 72   /* C5 */
};

static char g_out_dir[512] = "presets/banks";
static int g_wt_id = -1;
static int g_fm_id = -1;
static int g_dr_id = -1;

/* ----------------------------------------------------------- file FS ------ */

static int disk_read_file(void *user, const char *path, void *buf,
                          uint32_t cap, uint32_t *got)
{
    char full[600];
    FILE *f;
    size_t n;

    (void)user;
    snprintf(full, sizeof full, "%s/%s", g_out_dir, path);
    f = fopen(full, "rb");
    if (!f) return -1;
    n = fread(buf, 1, cap, f);
    fclose(f);
    if (got) *got = (uint32_t)n;
    return 0;
}

static int disk_write_file(void *user, const char *path, const void *buf,
                           uint32_t len)
{
    char full[600];
    FILE *f;
    size_t n;

    (void)user;
    snprintf(full, sizeof full, "%s/%s", g_out_dir, path);
    f = fopen(full, "wb");
    if (!f) return -1;
    n = fwrite(buf, 1, len, f);
    fclose(f);
    return n == (size_t)len ? 0 : -1;
}

static const preset_lib_fs_t g_disk_fs = {
    NULL, disk_read_file, disk_write_file
};

/* ------------------------------------------------------------ helpers ----- */

static void set_name(preset_record_t *r, const char *name)
{
    memset(r->name, 0, sizeof r->name);
    snprintf(r->name, sizeof r->name, "%s", name);
}

static void wt_init(preset_record_t *r, const char *name)
{
    preset_lib_make_init(g_wt_id, r);
    set_name(r, name);
}

static void wt_core(preset_record_t *r, int t1, float p1, int t2, float p2,
                    int route, float l1, float l2, float sub, float noi,
                    float uni, float tune1, float tune2, float detune,
                    float ncol, float xmod)
{
    r->param[WT_O1_TABLE] = (float)t1;
    r->param[WT_O1_POS] = p1;
    r->param[WT_O2_TABLE] = (float)t2;
    r->param[WT_O2_POS] = p2;
    r->param[WT_ROUTING] = (float)route;
    r->param[WT_O1_LEVEL] = l1;
    r->param[WT_O2_LEVEL] = l2;
    r->param[WT_SUB_LEVEL] = sub;
    r->param[WT_NOISE_LEVEL] = noi;
    r->param[WT_UNISON] = uni;
    r->param[WT_O1_TUNE] = tune1;
    r->param[WT_O2_TUNE] = tune2;
    r->param[WT_DETUNE] = detune;
    r->param[WT_NOISE_COLOR] = ncol;
    r->param[WT_XMOD] = xmod;
}

static void wt_adsr(preset_record_t *r, float a, float d, float s, float rel)
{
    r->param[WT_A_ATTACK] = a;
    r->param[WT_A_DECAY] = d;
    r->param[WT_A_SUSTAIN] = s;
    r->param[WT_A_RELEASE] = rel;
}

static void wt_env_p(preset_record_t *r, float pitch_st_env_d, float o1pos_d,
                     float o2pos_d, float vel_o1, float vel_o2)
{
    wt_env_reset(0);
    if (pitch_st_env_d > 0.0f) {
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_A, 0.0f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_D, pitch_st_env_d);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_S, 0.0f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_R, 0.05f);
        wt_env_set(0, WTENV_GLOBAL_PITCH, ENVX_ATK_SNAP, 0.25f);
    }
    if (o1pos_d != 0.0f) {
        wt_env_set(0, WTENV_O1_POS, ENVX_A, 0.005f);
        wt_env_set(0, WTENV_O1_POS, ENVX_D, fabsf(o1pos_d));
        wt_env_set(0, WTENV_O1_POS, ENVX_S, o1pos_d < 0.0f ? 0.5f : 0.0f);
        wt_env_set(0, WTENV_O1_POS, ENVX_R, 0.35f);
    }
    if (o2pos_d != 0.0f) {
        wt_env_set(0, WTENV_O2_POS, ENVX_A, 0.01f);
        wt_env_set(0, WTENV_O2_POS, ENVX_D, fabsf(o2pos_d));
        wt_env_set(0, WTENV_O2_POS, ENVX_S, o2pos_d < 0.0f ? 0.5f : 0.0f);
        wt_env_set(0, WTENV_O2_POS, ENVX_R, 0.35f);
    }
    wt_env_set_vel(0, WTENV_VEL_O1, vel_o1);
    wt_env_set_vel(0, WTENV_VEL_O2, vel_o2);
    wt_env_export(0, r->env_ext, PROJ_ENV_BYTES);
}

static void fm_init(preset_record_t *r, const char *name, int alg, float fb)
{
    preset_lib_make_init(g_fm_id, r);
    set_name(r, name);
    r->param[FMP_ALG] = (float)alg;
    r->param[FMP_FEEDBACK] = fb;
}

static void fm_ops(preset_record_t *r,
                   float r1, float r2, float r3, float r4,
                   float l1, float l2, float l3, float l4,
                   float d1, float d2, float d3, float d4)
{
    r->param[FMP_RATIO1] = r1; r->param[FMP_RATIO2] = r2;
    r->param[FMP_RATIO3] = r3; r->param[FMP_RATIO4] = r4;
    r->param[FMP_LEVEL1] = l1; r->param[FMP_LEVEL2] = l2;
    r->param[FMP_LEVEL3] = l3; r->param[FMP_LEVEL4] = l4;
    r->param[FMP_DETUNE1] = d1; r->param[FMP_DETUNE2] = d2;
    r->param[FMP_DETUNE3] = d3; r->param[FMP_DETUNE4] = d4;
}

static void fm_op_env(preset_record_t *r, int op, float a, float d, float s,
                      float rel)
{
    r->param[FMP_ATTACK1 + op] = a;
    r->param[FMP_DECAY1 + op] = d;
    r->param[FMP_SUSTAIN1 + op] = s;
    r->param[FMP_RELEASE1 + op] = rel;
}

static void fm_all_env(preset_record_t *r, float a, float d, float s, float rel)
{
    for (int i = 0; i < 4; i++) fm_op_env(r, i, a, d, s, rel);
}

static void fm_env_pitch_snap(preset_record_t *r, float d_sec, float v1,
                              float v2, float v3, float v4)
{
    fm_env_reset(0);
    if (d_sec > 0.0f) {
        fm_env_set(0, FMENV_GLOBAL_PITCH, FMENV_A, 0.0f);
        fm_env_set(0, FMENV_GLOBAL_PITCH, FMENV_D, d_sec);
        fm_env_set(0, FMENV_GLOBAL_PITCH, FMENV_S, 0.0f);
        fm_env_set(0, FMENV_GLOBAL_PITCH, FMENV_R, 0.05f);
    }
    fm_env_set_op_vel(0, 0, v1);
    fm_env_set_op_vel(0, 1, v2);
    fm_env_set_op_vel(0, 2, v3);
    fm_env_set_op_vel(0, 3, v4);
    fm_env_export(0, r->env_ext, PROJ_ENV_BYTES);
}

static void drum_init(preset_record_t *r, const char *name, int model)
{
    preset_lib_make_init(g_dr_id, r);
    drum_model_defaults(model, r->param);
    set_name(r, name);
}

static void set_svf(preset_record_t *r, float cutoff, float reson, float morph,
                    float drive, float key)
{
    r->filter[DSP_FILTER_CUTOFF] = cutoff;
    r->filter[DSP_FILTER_RESON] = reson;
    r->filter[DSP_FILTER_MORPH] = morph;
    r->filter[DSP_FILTER_DRIVE] = drive;
    r->filter[DSP_FILTER_SVF_KEY] = key;
}

static void set_comb(preset_record_t *r, float pitch, float decay, float hicut,
                     float mix, int route)
{
    r->filter[DSP_FILTER_PITCH] = pitch;
    r->filter[DSP_FILTER_DECAY] = decay;
    r->filter[DSP_FILTER_HICUT] = hicut;
    r->filter[DSP_FILTER_COMB_MIX] = mix;
    r->filter[DSP_FILTER_ROUTE] = (float)route;
}

static void set_ins(preset_record_t *r, fx_ins_type_t type, int count,
                    const float *vals)
{
    r->ins_type = (uint8_t)type;
    r->ins_bypass = 0;
    for (int i = 0; i < FX_INS_PARAM_MAX; i++) {
        if (i < count && vals) {
            r->ins_p[i] = vals[i];
        } else {
            r->ins_p[i] = 0.0f;
        }
    }
    fx_track_control_init();
    (void)fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)type);
    for (int i = count; i < FX_INS_PARAM_MAX; i++) {
        r->ins_p[i] = fx_track_control_get(0, FX_PARAM_TRK_INS_P1 + i);
    }
}

#define SET_INS(r, type, ...) do { \
    const float _v[] = { __VA_ARGS__ }; \
    set_ins((r), (type), (int)(sizeof(_v) / sizeof(_v[0])), _v); \
} while (0)

static void set_lfo(preset_record_t *r, int idx, int shape, int rate_mode,
                    float hz, int sync_div, int retrig)
{
    if (idx < 0 || idx >= 4) return;
    r->mod.lfo[idx].shape = (uint8_t)shape;
    r->mod.lfo[idx].rate_mode = (uint8_t)rate_mode;
    r->mod.lfo[idx].rate_hz = hz;
    r->mod.lfo[idx].sync_div = (uint8_t)sync_div;
    r->mod.lfo[idx].retrig = (uint8_t)retrig;
    r->mod.lfo[idx].scope = (uint8_t)MOD_SCOPE_TRACK;
}

static void set_menv(preset_record_t *r, int idx, float a_ms, float d_ms,
                     float s, float r_ms, int shape)
{
    if (idx < 0 || idx >= 2) return;
    r->mod.env[idx].a_ms = a_ms;
    r->mod.env[idx].d_ms = d_ms;
    r->mod.env[idx].s = s;
    r->mod.env[idx].r_ms = r_ms;
    r->mod.env[idx].shape = (uint8_t)shape;
    r->mod.env[idx].trig = (uint8_t)MOD_TRIG_RETRIG;
}

static void add_pin(preset_record_t *r, int src, uint8_t dest, int depth,
                    int uni, int curve)
{
    for (int i = 0; i < MOD_PINS_PER_TRACK; i++) {
        if (!mod_pin_used(&r->mod.pin[i])) {
            r->mod.pin[i].src = (uint8_t)src;
            r->mod.pin[i].dest = dest;
            r->mod.pin[i].depth = (int8_t)depth;
            r->mod.pin[i].flags = (uint8_t)((curve & MOD_PIN_CURVE_MASK) |
                                            (uni ? MOD_PIN_POL_MASK : 0u));
            return;
        }
    }
}

/* ----------------------------------------------------- WAVETABLE (64) ----- */

static uint8_t g_wt_notes[PRESET_LIB_FACTORY];

static void build_wt_factory(void)
{
    preset_record_t r;
    int s = 0;

    /* ---- 12 Basses (0..11) ---- */
    wt_init(&r, "REESE DNB"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_ANLG, 0.35f, WTT_BASIC, 0.35f, 0, 0.72f, 0.72f, 0.50f, 0.0f,
            0.75f, 0.0f, 0.0f, 38.0f, 0.4f, 0.30f);
    wt_adsr(&r, 0.006f, 0.35f, 0.85f, 0.16f);
    set_svf(&r, 56.0f, 22.0f, 0.0f, 32.0f, 30.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 0.45f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 22, 0, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 18, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_CHORUS, 0.45f, 32.0f, 6.0f, 15.0f, 35.0f, 80.0f, 4500.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "ACID 303"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_ACID, 0.28f, WTT_BASIC, 0.33f, 0, 0.82f, 0.25f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.22f);
    wt_adsr(&r, 0.002f, 0.22f, 0.18f, 0.06f);
    set_svf(&r, 34.0f, 68.0f, 0.0f, 38.0f, 25.0f);
    set_menv(&r, 0, 2.0f, 190.0f, 0.0f, 60.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 52, 1, MOD_CURVE_SQR);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_ENGINE(WT_O1_POS), 28, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_OVERDRIVE, 38.0f, 1.0f, 8.0f, 5500.0f, 75.0f, 35.0f, 2.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "ACID SQUELCH"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_ACID, 0.62f, WTT_SQSWP, 0.45f, 1, 0.85f, 0.30f, 0.15f, 0.0f,
            0.0f, 0.0f, 0.0f, 4.0f, 0.5f, 0.48f);
    wt_adsr(&r, 0.001f, 0.18f, 0.08f, 0.05f);
    set_svf(&r, 38.0f, 76.0f, 12.0f, 45.0f, 35.0f);
    set_menv(&r, 0, 1.0f, 160.0f, 0.05f, 40.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 58, 1, MOD_CURVE_SQR);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_ENGINE(WT_XMOD), 25, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_WAVEFOLD, 28.0f, 15.0f, 22.0f, 2.0f, 45.0f, 7000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "SUB WEIGHT"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_BASIC, 0.0f, WTT_ANLG, 0.15f, 0, 0.55f, 0.35f, 0.88f, 0.0f,
            0.0f, 0.0f, 0.0f, 6.0f, 0.3f, 0.15f);
    wt_adsr(&r, 0.004f, 0.32f, 0.82f, 0.14f);
    set_svf(&r, 42.0f, 10.0f, 0.0f, 24.0f, 40.0f);
    wt_env_p(&r, 0.025f, 0.0f, 0.0f, 0.35f, 0.25f);
    SET_INS(&r, FX_INS_OVERDRIVE, 24.0f, 0.0f, 0.0f, 1600.0f, 55.0f, 25.0f, 2.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "NEURO GROWL"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_GRWL1, 0.20f, WTT_GROAN, 0.35f, 3, 0.78f, 0.55f, 0.45f, 0.0f,
            0.35f, 0.0f, 12.0f, 18.0f, 0.5f, 0.42f);
    wt_adsr(&r, 0.015f, 0.45f, 0.85f, 0.14f);
    set_svf(&r, 48.0f, 42.0f, 28.0f, 48.0f, 20.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_SYNC, 1.5f, 6, MOD_RETRIG_NOTE);
    set_menv(&r, 0, 8.0f, 320.0f, 0.3f, 90.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_ENGINE(WT_O1_POS), 55, 1, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 30, 0, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_XMOD), 24, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_FORMANT, 1.2f, 95.0f, 58.0f, 45.0f, 52.0f, 35.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "WOBBLE DUB"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_GRWL2, 0.40f, WTT_BASIC, 0.65f, 0, 0.72f, 0.58f, 0.55f, 0.0f,
            0.35f, 0.0f, -12.0f, 14.0f, 0.4f, 0.28f);
    wt_adsr(&r, 0.008f, 0.40f, 0.90f, 0.12f);
    set_svf(&r, 34.0f, 48.0f, 0.0f, 35.0f, 20.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_SYNC, 2.0f, 6, MOD_RETRIG_NOTE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 45, 1, MOD_CURVE_SQR);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 35, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_PHASER, 0.35f, 35.0f, 25.0f, 420.0f, 30.0f, 1.0f, 80.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "DONK UKG"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_FMSYN, 0.25f, WTT_BASIC, 0.0f, 3, 0.78f, 0.50f, 0.45f, 0.0f,
            0.0f, 0.0f, 19.0f, 4.0f, 0.5f, 0.45f);
    wt_adsr(&r, 0.001f, 0.19f, 0.04f, 0.05f);
    set_svf(&r, 62.0f, 18.0f, 0.0f, 18.0f, 45.0f);
    set_menv(&r, 0, 1.0f, 95.0f, 0.0f, 40.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_ENGINE(WT_XMOD), 42, 1, MOD_CURVE_SQR);
    wt_env_p(&r, 0.018f, 0.09f, 0.0f, 0.35f, 0.35f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "MOOG HOUSE"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_ANLG, 0.38f, WTT_BASIC, 0.33f, 0, 0.75f, 0.65f, 0.42f, 0.0f,
            0.35f, 0.0f, 0.0f, 16.0f, 0.4f, 0.18f);
    wt_adsr(&r, 0.002f, 0.26f, 0.14f, 0.08f);
    set_svf(&r, 42.0f, 24.0f, 0.0f, 28.0f, 35.0f);
    set_menv(&r, 0, 1.0f, 180.0f, 0.10f, 60.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 44, 1, MOD_CURVE_SQR);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "ITALO OCTAVE"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_PWM, 0.25f, WTT_ANLG, 0.40f, 0, 0.72f, 0.68f, 0.30f, 0.0f,
            0.35f, 0.0f, 12.0f, 20.0f, 0.4f, 0.15f);
    wt_adsr(&r, 0.003f, 0.24f, 0.35f, 0.09f);
    set_svf(&r, 52.0f, 18.0f, 0.0f, 20.0f, 40.0f);
    set_menv(&r, 0, 2.0f, 200.0f, 0.15f, 80.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 36, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_CHORUS, 0.7f, 28.0f, 5.0f, 12.0f, 35.0f, 75.0f, 8000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "ELECTRO SAW"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_BASIC, 0.33f, WTT_DIRTY, 0.45f, 0, 0.78f, 0.55f, 0.35f, 0.0f,
            0.35f, 0.0f, -12.0f, 14.0f, 0.5f, 0.35f);
    wt_adsr(&r, 0.002f, 0.28f, 0.55f, 0.10f);
    set_svf(&r, 58.0f, 28.0f, 0.0f, 36.0f, 40.0f);
    set_menv(&r, 0, 1.0f, 170.0f, 0.25f, 70.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 34, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_OVERDRIVE, 32.0f, 0.0f, 0.0f, 6500.0f, 65.0f, 40.0f, 1.5f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "TECHNO RUMBLE"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_FOLD, 0.42f, WTT_BASIC, 0.0f, 0, 0.65f, 0.45f, 0.72f, 0.12f,
            0.35f, 0.0f, -12.0f, 10.0f, 0.15f, 0.30f);
    wt_adsr(&r, 0.015f, 0.38f, 0.75f, 0.18f);
    set_svf(&r, 34.0f, 18.0f, 0.0f, 44.0f, 20.0f);
    set_comb(&r, -12.0f, 45.0f, 45.0f, 24.0f, DSP_FILTER_ROUTE_SER);
    SET_INS(&r, FX_INS_SLAP, 95.0f, 38.0f, 42.0f, 1200.0f, 35.0f, 2200.0f, 45.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "EBASS FUNK"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_EBASS, 0.35f, WTT_ANLG, 0.20f, 0, 0.85f, 0.35f, 0.38f, 0.0f,
            0.0f, 0.0f, 0.0f, 4.0f, 0.4f, 0.16f);
    wt_adsr(&r, 0.002f, 0.32f, 0.45f, 0.09f);
    set_svf(&r, 54.0f, 26.0f, 0.0f, 18.0f, 50.0f);
    set_menv(&r, 0, 2.0f, 150.0f, 0.12f, 50.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 34, 1, MOD_CURVE_LIN);
    wt_env_p(&r, 0.0f, 0.16f, 0.0f, 0.65f, 0.45f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    /* ---- 12 Leads (12..23) ---- */
    wt_init(&r, "SUPERSAW"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_BASIC, 0.33f, WTT_ANLG, 0.38f, 0, 0.72f, 0.72f, 0.18f, 0.0f,
            0.75f, 0.0f, 0.0f, 36.0f, 0.6f, 0.15f);
    wt_adsr(&r, 0.008f, 0.35f, 0.88f, 0.38f);
    set_svf(&r, 82.0f, 12.0f, 0.0f, 14.0f, 55.0f);
    SET_INS(&r, FX_INS_CHORUS, 0.65f, 38.0f, 7.0f, 15.0f, 42.0f, 90.0f, 12000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "HOOVER RAVE"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_PWM, 0.55f, WTT_ANLG, 0.35f, 0, 0.72f, 0.68f, 0.32f, 0.0f,
            0.75f, -12.0f, 0.0f, 44.0f, 0.5f, 0.28f);
    wt_adsr(&r, 0.015f, 0.45f, 0.88f, 0.22f);
    set_svf(&r, 76.0f, 20.0f, 0.0f, 34.0f, 35.0f);
    set_lfo(&r, 0, MOD_LFO_TRI, MOD_RATE_HZ, 4.8f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 38, 0, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_DETUNE), 22, 0, MOD_CURVE_LIN);
    wt_env_p(&r, 0.12f, 0.0f, 0.0f, 0.25f, 0.25f);
    SET_INS(&r, FX_INS_CHORUS, 1.1f, 45.0f, 8.0f, 25.0f, 48.0f, 100.0f, 11000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "SYNC SCREAM"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_BASIC, 0.34f, WTT_ANLG, 0.45f, 1, 0.80f, 0.42f, 0.0f, 0.0f,
            0.35f, 0.0f, 7.0f, 14.0f, 0.5f, 0.62f);
    wt_adsr(&r, 0.006f, 0.35f, 0.80f, 0.18f);
    set_svf(&r, 74.0f, 28.0f, 0.0f, 32.0f, 50.0f);
    set_menv(&r, 0, 8.0f, 280.0f, 0.2f, 120.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_ENGINE(WT_XMOD), 42, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_OVERDRIVE, 36.0f, 1.0f, 0.0f, 8000.0f, 65.0f, 80.0f, 2.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "RAVE STAB"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_ANLG, 0.40f, WTT_SQSWP, 0.55f, 0, 0.72f, 0.68f, 0.22f, 0.0f,
            0.75f, 0.0f, 7.0f, 28.0f, 0.5f, 0.25f);
    wt_adsr(&r, 0.002f, 0.24f, 0.18f, 0.18f);
    set_svf(&r, 64.0f, 24.0f, 0.0f, 26.0f, 45.0f);
    set_menv(&r, 0, 1.0f, 190.0f, 0.1f, 90.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 38, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_SLAP, 110.0f, 32.0f, 34.0f, 6500.0f, 120.0f, 10000.0f, 20.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "HYPER SAW"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_BASIC, 0.35f, WTT_PWM, 0.50f, 0, 0.74f, 0.68f, 0.12f, 0.04f,
            0.75f, 0.0f, 12.0f, 42.0f, 0.8f, 0.20f);
    wt_adsr(&r, 0.012f, 0.45f, 0.86f, 0.42f);
    set_svf(&r, 86.0f, 14.0f, 0.0f, 18.0f, 60.0f);
    SET_INS(&r, FX_INS_OVERDRIVE, 20.0f, 0.0f, 0.0f, 12000.0f, 40.0f, 100.0f, 1.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "RETRO LEAD"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_ANLG, 0.65f, WTT_PWM, 0.35f, 0, 0.75f, 0.55f, 0.0f, 0.0f,
            0.35f, 0.0f, 0.0f, 12.0f, 0.5f, 0.10f);
    wt_adsr(&r, 0.010f, 0.30f, 0.85f, 0.28f);
    set_svf(&r, 70.0f, 22.0f, 0.0f, 16.0f, 65.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 5.2f, 5, MOD_RETRIG_NOTE);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 5.2f, 5, MOD_RETRIG_NOTE);
    r.mod.lfo[0].fade_ms = 240u;
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 18, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_CHORUS, 0.5f, 35.0f, 6.0f, 10.0f, 35.0f, 75.0f, 7000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "ACID LEAD"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_ACID, 0.50f, WTT_RESO, 0.40f, 0, 0.78f, 0.35f, 0.0f, 0.0f,
            0.0f, 0.0f, 12.0f, 6.0f, 0.5f, 0.28f);
    wt_adsr(&r, 0.002f, 0.26f, 0.45f, 0.12f);
    set_svf(&r, 48.0f, 68.0f, 0.0f, 32.0f, 55.0f);
    set_menv(&r, 0, 2.0f, 220.0f, 0.2f, 80.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 46, 1, MOD_CURVE_SQR);
    SET_INS(&r, FX_INS_SLAP, 135.0f, 35.0f, 28.0f, 5000.0f, 160.0f, 9000.0f, 25.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "CHIP SQUARE"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_BASIC, 0.67f, WTT_PWM, 0.18f, 0, 0.76f, 0.42f, 0.0f, 0.0f,
            0.0f, 0.0f, 12.0f, 0.0f, 0.7f, 0.0f);
    wt_adsr(&r, 0.001f, 0.18f, 0.78f, 0.08f);
    set_svf(&r, 92.0f, 0.0f, 0.0f, 8.0f, 0.0f);
    SET_INS(&r, FX_INS_BITCRUSH, 7.0f, 12.0f, 0.0f, 0.0f, 55.0f, 14000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "DIRTY LEAD"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_DIRTY, 0.48f, WTT_SCRM, 0.30f, 0, 0.72f, 0.48f, 0.20f, 0.0f,
            0.35f, 0.0f, 0.0f, 24.0f, 0.5f, 0.45f);
    wt_adsr(&r, 0.004f, 0.35f, 0.80f, 0.16f);
    set_svf(&r, 68.0f, 26.0f, 0.0f, 45.0f, 40.0f);
    SET_INS(&r, FX_INS_OVERDRIVE, 42.0f, 2.0f, 0.0f, 6200.0f, 70.0f, 90.0f, 1.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "VOCAL LEAD"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_VOCAL, 0.30f, WTT_ANLG, 0.42f, 0, 0.78f, 0.40f, 0.0f, 0.0f,
            0.35f, 0.0f, 0.0f, 16.0f, 0.5f, 0.15f);
    wt_adsr(&r, 0.015f, 0.35f, 0.85f, 0.32f);
    set_svf(&r, 74.0f, 22.0f, 0.0f, 16.0f, 45.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 1.4f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 38, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_FORMANT, 1.8f, 110.0f, 52.0f, 35.0f, 48.0f, 18.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "PSY SQUELCH"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_RESO, 0.45f, WTT_FMSYN, 0.40f, 3, 0.72f, 0.55f, 0.0f, 0.0f,
            0.0f, 0.0f, 12.0f, 8.0f, 0.5f, 0.52f);
    wt_adsr(&r, 0.002f, 0.24f, 0.35f, 0.12f);
    set_svf(&r, 52.0f, 64.0f, 25.0f, 25.0f, 45.0f);
    set_lfo(&r, 0, MOD_LFO_SAW, MOD_RATE_SYNC, 3.0f, 7, MOD_RETRIG_NOTE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 44, 1, MOD_CURVE_SQR);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_XMOD), 34, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_PHASER, 1.8f, 62.0f, 55.0f, 950.0f, 45.0f, 2.0f, 120.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "ROBOT TALK"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_ROBOT, 0.25f, WTT_VOCAL, 0.50f, 2, 0.76f, 0.52f, 0.0f, 0.0f,
            0.0f, 0.0f, -12.0f, 6.0f, 0.5f, 0.38f);
    wt_adsr(&r, 0.004f, 0.32f, 0.75f, 0.16f);
    set_svf(&r, 68.0f, 32.0f, 18.0f, 22.0f, 35.0f);
    set_lfo(&r, 0, MOD_LFO_SH, MOD_RATE_SYNC, 4.0f, 6, MOD_RETRIG_NOTE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 48, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_FORMANT, 2.0f, 100.0f, 68.0f, 42.0f, 65.0f, 24.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    /* ---- 12 Chords & Stabs (24..35) ---- */
    wt_init(&r, "DUB CHORD"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_ANLG, 0.35f, WTT_ANLG, 0.42f, 0, 0.65f, 0.65f, 0.0f, 0.05f,
            0.35f, 0.0f, 3.0f, 16.0f, 0.5f, 0.12f);
    wt_adsr(&r, 0.003f, 0.22f, 0.0f, 0.25f);
    set_svf(&r, 34.0f, 38.0f, 0.0f, 22.0f, 35.0f);
    set_menv(&r, 0, 2.0f, 180.0f, 0.0f, 120.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 48, 1, MOD_CURVE_SQR);
    SET_INS(&r, FX_INS_SLAP, 165.0f, 58.0f, 48.0f, 2800.0f, 140.0f, 4500.0f, 35.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "DEEP HOUSE"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_PWM, 0.42f, WTT_ANLG, 0.32f, 0, 0.66f, 0.64f, 0.15f, 0.0f,
            0.35f, 0.0f, 7.0f, 18.0f, 0.4f, 0.14f);
    wt_adsr(&r, 0.004f, 0.30f, 0.12f, 0.28f);
    set_svf(&r, 42.0f, 24.0f, 0.0f, 16.0f, 45.0f);
    set_menv(&r, 0, 2.0f, 240.0f, 0.05f, 140.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 36, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_CHORUS, 0.55f, 42.0f, 8.0f, 16.0f, 45.0f, 85.0f, 6500.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "JUNO CHORD"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_PWM, 0.35f, WTT_BASIC, 0.33f, 0, 0.68f, 0.56f, 0.25f, 0.0f,
            0.35f, 0.0f, 12.0f, 18.0f, 0.5f, 0.10f);
    wt_adsr(&r, 0.008f, 0.42f, 0.72f, 0.45f);
    set_svf(&r, 64.0f, 14.0f, 0.0f, 10.0f, 50.0f);
    set_lfo(&r, 0, MOD_LFO_TRI, MOD_RATE_HZ, 0.7f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 22, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_CHORUS, 0.45f, 48.0f, 7.0f, 12.0f, 55.0f, 95.0f, 9000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "DETROIT STAB"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_ANLG, 0.36f, WTT_BASIC, 0.35f, 0, 0.68f, 0.64f, 0.15f, 0.04f,
            0.35f, 0.0f, 10.0f, 22.0f, 0.5f, 0.22f);
    wt_adsr(&r, 0.002f, 0.20f, 0.0f, 0.22f);
    set_svf(&r, 40.0f, 34.0f, 10.0f, 28.0f, 40.0f);
    set_menv(&r, 0, 1.0f, 160.0f, 0.0f, 100.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 46, 1, MOD_CURVE_SQR);
    SET_INS(&r, FX_INS_SLAP, 130.0f, 48.0f, 38.0f, 3800.0f, 120.0f, 6000.0f, 30.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "LOFI KEYS"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_ANLG, 0.18f, WTT_GLASS, 0.30f, 0, 0.70f, 0.42f, 0.0f, 0.05f,
            0.35f, 0.0f, 12.0f, 14.0f, 0.30f, 0.12f);
    wt_adsr(&r, 0.006f, 0.55f, 0.50f, 0.42f);
    set_svf(&r, 56.0f, 8.0f, 0.0f, 18.0f, 45.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 1.9f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 15, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_DROPOUT, 3.2f, 42.0f, 35.0f, 30.0f, 45.0f, 65.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "FUTURE CHORD"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_ANLG, 0.35f, WTT_PWM, 0.45f, 0, 0.68f, 0.64f, 0.22f, 0.0f,
            0.75f, 0.0f, 7.0f, 34.0f, 0.6f, 0.15f);
    wt_adsr(&r, 0.015f, 0.35f, 0.80f, 0.38f);
    set_svf(&r, 78.0f, 12.0f, 0.0f, 14.0f, 45.0f);
    set_lfo(&r, 0, MOD_LFO_SQR, MOD_RATE_SYNC, 4.0f, 6, MOD_RETRIG_NOTE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 28, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_CHORUS, 0.5f, 40.0f, 7.0f, 12.0f, 40.0f, 80.0f, 12000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "GARAGE ORGAN"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_BASIC, 0.08f, WTT_ANLG, 0.15f, 0, 0.70f, 0.65f, 0.32f, 0.0f,
            0.0f, 0.0f, 7.0f, 8.0f, 0.5f, 0.16f);
    wt_adsr(&r, 0.002f, 0.16f, 0.45f, 0.10f);
    set_svf(&r, 64.0f, 14.0f, 0.0f, 20.0f, 55.0f);
    SET_INS(&r, FX_INS_CHORUS, 1.2f, 35.0f, 4.0f, 10.0f, 35.0f, 70.0f, 7500.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "TRANCE GATE"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_BASIC, 0.34f, WTT_ANLG, 0.35f, 0, 0.72f, 0.68f, 0.0f, 0.0f,
            0.75f, 0.0f, 12.0f, 36.0f, 0.5f, 0.18f);
    wt_adsr(&r, 0.004f, 0.40f, 0.85f, 0.25f);
    set_svf(&r, 52.0f, 24.0f, 0.0f, 18.0f, 40.0f);
    set_lfo(&r, 0, MOD_LFO_SQR, MOD_RATE_SYNC, 4.0f, 7, MOD_RETRIG_NOTE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 44, 1, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_VOLUME, 45, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_SLAP, 140.0f, 45.0f, 35.0f, 7500.0f, 160.0f, 12000.0f, 10.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "AMBIENT CHRD"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_GLASS, 0.35f, WTT_VOCAL, 0.40f, 0, 0.62f, 0.58f, 0.15f, 0.0f,
            0.75f, 0.0f, 7.0f, 24.0f, 0.5f, 0.08f);
    wt_adsr(&r, 0.045f, 0.65f, 0.78f, 1.40f);
    set_svf(&r, 68.0f, 16.0f, 0.0f, 8.0f, 45.0f);
    SET_INS(&r, FX_INS_LIQUID, 48.0f, 32.0f, 44.0f, 60.0f, 0.0f, 65.0f, 30.0f,
            0.0f, 1.0f, 110.0f, 35.0f, 0.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "TAPE BRASS"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_ANLG, 0.35f, WTT_BASIC, 0.33f, 0, 0.70f, 0.65f, 0.15f, 0.04f,
            0.35f, 0.0f, 0.0f, 22.0f, 0.35f, 0.18f);
    wt_adsr(&r, 0.032f, 0.42f, 0.75f, 0.35f);
    set_svf(&r, 46.0f, 18.0f, 0.0f, 22.0f, 45.0f);
    set_menv(&r, 0, 35.0f, 380.0f, 0.3f, 220.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 34, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_MELT, 45.0f, 55.0f, 0.0f, 22.0f, 42.0f, 95.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "JUNGLE STAB"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_SQSWP, 0.42f, WTT_ANLG, 0.35f, 0, 0.72f, 0.62f, 0.0f, 0.0f,
            0.35f, 0.0f, 3.0f, 20.0f, 0.5f, 0.25f);
    wt_adsr(&r, 0.002f, 0.24f, 0.10f, 0.16f);
    set_svf(&r, 58.0f, 28.0f, 0.0f, 28.0f, 45.0f);
    set_menv(&r, 0, 1.0f, 150.0f, 0.0f, 80.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 35, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_SHATTER, 35.0f, 30.0f, 24.0f, 60.0f, 25.0f, 4.0f, 25.0f,
            40.0f, 0.0f, 1.0f, 0.0f, 0.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "MINIMAL PLK"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_RESO, 0.22f, WTT_BASIC, 0.25f, 0, 0.74f, 0.45f, 0.0f, 0.03f,
            0.0f, 0.0f, 7.0f, 8.0f, 0.5f, 0.14f);
    wt_adsr(&r, 0.001f, 0.18f, 0.0f, 0.14f);
    set_svf(&r, 48.0f, 32.0f, 0.0f, 16.0f, 55.0f);
    set_menv(&r, 0, 1.0f, 120.0f, 0.0f, 60.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 42, 1, MOD_CURVE_SQR);
    SET_INS(&r, FX_INS_RESO, 220.0f, 45.0f, 26.0f, 60.0f, 0.0f, 2.0f, 55.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    /* ---- 12 Pads & Atmos (36..47) ---- */
    wt_init(&r, "JUNO PAD"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_PWM, 0.40f, WTT_ANLG, 0.35f, 0, 0.64f, 0.60f, 0.18f, 0.0f,
            0.75f, 0.0f, 0.0f, 26.0f, 0.5f, 0.10f);
    wt_adsr(&r, 0.055f, 0.80f, 0.86f, 1.25f);
    set_svf(&r, 64.0f, 12.0f, 0.0f, 8.0f, 40.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 0.35f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 28, 0, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 14, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_CHORUS, 0.35f, 52.0f, 8.0f, 16.0f, 55.0f, 100.0f, 8500.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "GLASS DRONE"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_GLASS, 0.42f, WTT_VOCAL, 0.35f, 3, 0.68f, 0.54f, 0.12f, 0.0f,
            0.35f, 0.0f, 12.0f, 18.0f, 0.5f, 0.24f);
    wt_adsr(&r, 0.060f, 1.20f, 0.82f, 1.60f);
    set_svf(&r, 72.0f, 18.0f, 0.0f, 6.0f, 35.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 0.25f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 32, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_LIQUID, 55.0f, 25.0f, 48.0f, 60.0f, 0.0f, 80.0f, 35.0f,
            0.0f, 2.0f, 140.0f, 30.0f, 0.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "LIQUID PAD"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_SQSWP, 0.35f, WTT_GLASS, 0.50f, 0, 0.62f, 0.55f, 0.15f, 0.0f,
            0.75f, 0.0f, 7.0f, 22.0f, 0.5f, 0.12f);
    wt_adsr(&r, 0.050f, 0.90f, 0.84f, 1.30f);
    set_svf(&r, 68.0f, 16.0f, 0.0f, 10.0f, 40.0f);
    SET_INS(&r, FX_INS_LIQUID, 62.0f, 38.0f, 52.0f, 60.0f, 0.0f, 75.0f, 40.0f,
            0.0f, 1.0f, 120.0f, 35.0f, 0.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "DARK TECHNO"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_GROAN, 0.35f, WTT_GRWL3, 0.40f, 0, 0.70f, 0.55f, 0.35f, 0.10f,
            0.35f, 0.0f, -12.0f, 20.0f, 0.25f, 0.28f);
    wt_adsr(&r, 0.045f, 0.80f, 0.82f, 0.90f);
    set_svf(&r, 44.0f, 28.0f, 15.0f, 34.0f, 25.0f);
    set_comb(&r, 0.0f, -55.0f, 55.0f, 22.0f, DSP_FILTER_ROUTE_SER);
    set_lfo(&r, 0, MOD_LFO_TRI, MOD_RATE_HZ, 0.28f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 20, 0, MOD_CURVE_LIN);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "VOCAL CHOIR"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_VOCAL, 0.45f, WTT_VOCAL, 0.20f, 0, 0.68f, 0.62f, 0.0f, 0.05f,
            0.75f, 0.0f, 0.0f, 28.0f, 0.6f, 0.08f);
    wt_adsr(&r, 0.065f, 0.90f, 0.86f, 1.15f);
    set_svf(&r, 74.0f, 12.0f, 0.0f, 8.0f, 40.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 0.42f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 35, 0, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O2_POS), -25, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_CHORUS, 0.4f, 45.0f, 9.0f, 20.0f, 48.0f, 95.0f, 9000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "WARM TAPE"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_ANLG, 0.28f, WTT_PWM, 0.32f, 0, 0.65f, 0.60f, 0.18f, 0.05f,
            0.35f, 0.0f, 0.0f, 16.0f, 0.30f, 0.14f);
    wt_adsr(&r, 0.040f, 0.80f, 0.82f, 0.95f);
    set_svf(&r, 56.0f, 10.0f, 0.0f, 18.0f, 40.0f);
    SET_INS(&r, FX_INS_DROPOUT, 2.4f, 35.0f, 28.0f, 25.0f, 40.0f, 62.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "CYBER DRONE"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_FMSYN, 0.45f, WTT_SCRAP, 0.35f, 3, 0.66f, 0.56f, 0.28f, 0.0f,
            0.35f, 0.0f, 7.0f, 22.0f, 0.5f, 0.38f);
    wt_adsr(&r, 0.055f, 1.00f, 0.85f, 1.20f);
    set_svf(&r, 58.0f, 34.0f, 22.0f, 28.0f, 25.0f);
    set_lfo(&r, 0, MOD_LFO_TRI, MOD_RATE_HZ, 0.55f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_XMOD), 30, 0, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 18, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_FREQSHIFT, 12.0f, 0.0f, 25.0f, 0.0f, 38.0f, 75.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "CLOUD WASH"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_GLASS, 0.55f, WTT_ANLG, 0.25f, 0, 0.60f, 0.52f, 0.14f, 0.08f,
            0.75f, 0.0f, 12.0f, 30.0f, 0.70f, 0.06f);
    wt_adsr(&r, 0.065f, 1.10f, 0.85f, 1.80f);
    set_svf(&r, 70.0f, 10.0f, 0.0f, 8.0f, 40.0f);
    SET_INS(&r, FX_INS_SHATTER, 52.0f, 65.0f, 45.0f, 60.0f, 35.0f, 6.0f, 45.0f,
            55.0f, 0.0f, 2.0f, 0.0f, 1.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "VHS STRINGS"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_PWM, 0.45f, WTT_BASIC, 0.33f, 0, 0.64f, 0.58f, 0.0f, 0.04f,
            0.75f, 0.0f, 12.0f, 26.0f, 0.45f, 0.10f);
    wt_adsr(&r, 0.045f, 0.70f, 0.82f, 0.90f);
    set_svf(&r, 64.0f, 12.0f, 0.0f, 14.0f, 45.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 0.95f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 20, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_MELT, 38.0f, 48.0f, 0.0f, 18.0f, 45.0f, 110.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "SUB DRONE"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_BASIC, 0.15f, WTT_ANLG, 0.22f, 0, 0.55f, 0.48f, 0.65f, 0.06f,
            0.35f, 0.0f, -12.0f, 18.0f, 0.20f, 0.22f);
    wt_adsr(&r, 0.050f, 1.20f, 0.88f, 1.40f);
    set_svf(&r, 38.0f, 22.0f, 0.0f, 28.0f, 20.0f);
    set_lfo(&r, 0, MOD_LFO_RND, MOD_RATE_HZ, 0.30f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 18, 0, MOD_CURVE_LIN);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "ALIEN SWEEP"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_RESO, 0.30f, WTT_VOCAL, 0.50f, 2, 0.66f, 0.54f, 0.0f, 0.0f,
            0.35f, 0.0f, 7.0f, 22.0f, 0.5f, 0.35f);
    wt_adsr(&r, 0.040f, 0.80f, 0.78f, 1.10f);
    set_svf(&r, 60.0f, 42.0f, 34.0f, 16.0f, 35.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 0.38f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 30, 0, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(WT_O1_POS), 38, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_PHASER, 0.45f, 70.0f, 52.0f, 650.0f, 55.0f, 2.0f, 140.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "ETHER PAD"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_GLASS, 0.62f, WTT_BASIC, 0.15f, 0, 0.62f, 0.48f, 0.18f, 0.0f,
            0.75f, 0.0f, 12.0f, 28.0f, 0.5f, 0.06f);
    wt_adsr(&r, 0.060f, 1.00f, 0.82f, 1.60f);
    set_svf(&r, 76.0f, 14.0f, 0.0f, 6.0f, 45.0f);
    set_comb(&r, 12.0f, 55.0f, 75.0f, 22.0f, DSP_FILTER_ROUTE_PAR);
    SET_INS(&r, FX_INS_CHORUS, 0.3f, 42.0f, 9.0f, 18.0f, 48.0f, 100.0f, 11000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    /* ---- 10 Plucks & Arps (48..57) ---- */
    wt_init(&r, "MELODIC PLK"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_ANLG, 0.35f, WTT_PWM, 0.25f, 0, 0.72f, 0.56f, 0.12f, 0.0f,
            0.35f, 0.0f, 12.0f, 20.0f, 0.5f, 0.12f);
    wt_adsr(&r, 0.002f, 0.34f, 0.08f, 0.28f);
    set_svf(&r, 42.0f, 18.0f, 0.0f, 14.0f, 55.0f);
    set_menv(&r, 0, 1.0f, 220.0f, 0.0f, 140.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 44, 1, MOD_CURVE_SQR);
    SET_INS(&r, FX_INS_CHORUS, 0.55f, 34.0f, 6.0f, 12.0f, 35.0f, 80.0f, 9500.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "TRANCE PLUCK"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_BASIC, 0.33f, WTT_ANLG, 0.38f, 0, 0.72f, 0.68f, 0.0f, 0.0f,
            0.75f, 0.0f, 0.0f, 32.0f, 0.5f, 0.15f);
    wt_adsr(&r, 0.002f, 0.28f, 0.04f, 0.22f);
    set_svf(&r, 38.0f, 20.0f, 0.0f, 16.0f, 50.0f);
    set_menv(&r, 0, 1.0f, 180.0f, 0.0f, 110.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 52, 1, MOD_CURVE_SQR);
    SET_INS(&r, FX_INS_SLAP, 145.0f, 46.0f, 36.0f, 8500.0f, 180.0f, 12000.0f, 10.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "ARP SAW"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_BASIC, 0.33f, WTT_SQSWP, 0.35f, 0, 0.76f, 0.45f, 0.15f, 0.0f,
            0.35f, 0.0f, 0.0f, 14.0f, 0.5f, 0.14f);
    wt_adsr(&r, 0.001f, 0.19f, 0.06f, 0.10f);
    set_svf(&r, 52.0f, 28.0f, 0.0f, 18.0f, 60.0f);
    set_menv(&r, 0, 1.0f, 140.0f, 0.0f, 60.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 42, 1, MOD_CURVE_SQR);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "GLASS PLUCK"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_GLASS, 0.48f, WTT_FMSYN, 0.25f, 0, 0.78f, 0.40f, 0.0f, 0.0f,
            0.0f, 0.0f, 12.0f, 6.0f, 0.5f, 0.10f);
    wt_adsr(&r, 0.001f, 0.38f, 0.0f, 0.32f);
    set_svf(&r, 82.0f, 10.0f, 0.0f, 6.0f, 50.0f);
    set_comb(&r, 12.0f, 45.0f, 80.0f, 26.0f, DSP_FILTER_ROUTE_PAR);
    wt_env_p(&r, 0.0f, 0.22f, 0.0f, 0.55f, 0.45f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "KALIMBA WT"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_GLASS, 0.15f, WTT_BASIC, 0.0f, 0, 0.74f, 0.45f, 0.0f, 0.04f,
            0.0f, 0.0f, 19.0f, 4.0f, 0.5f, 0.08f);
    wt_adsr(&r, 0.001f, 0.26f, 0.0f, 0.24f);
    set_svf(&r, 68.0f, 14.0f, 0.0f, 8.0f, 55.0f);
    set_comb(&r, 0.0f, 60.0f, 65.0f, 34.0f, DSP_FILTER_ROUTE_SER);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "ACID ARP"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_ACID, 0.44f, WTT_BASIC, 0.33f, 0, 0.80f, 0.35f, 0.15f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.25f);
    wt_adsr(&r, 0.001f, 0.16f, 0.04f, 0.05f);
    set_svf(&r, 36.0f, 72.0f, 0.0f, 35.0f, 40.0f);
    set_menv(&r, 0, 1.0f, 130.0f, 0.0f, 40.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 56, 1, MOD_CURVE_SQR);
    SET_INS(&r, FX_INS_OVERDRIVE, 28.0f, 0.0f, 0.0f, 6800.0f, 55.0f, 60.0f, 1.5f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "BIT ARP"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_CRUSH, 0.35f, WTT_BASIC, 0.67f, 0, 0.74f, 0.45f, 0.0f, 0.0f,
            0.0f, 0.0f, 12.0f, 4.0f, 0.6f, 0.18f);
    wt_adsr(&r, 0.001f, 0.18f, 0.05f, 0.08f);
    set_svf(&r, 78.0f, 18.0f, 0.0f, 14.0f, 45.0f);
    SET_INS(&r, FX_INS_BITCRUSH, 6.0f, 28.0f, 0.0f, 0.0f, 60.0f, 10000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "PLUCK SUB"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_ANLG, 0.25f, WTT_EBASS, 0.20f, 0, 0.66f, 0.44f, 0.58f, 0.0f,
            0.0f, 0.0f, 12.0f, 6.0f, 0.4f, 0.14f);
    wt_adsr(&r, 0.001f, 0.24f, 0.0f, 0.12f);
    set_svf(&r, 44.0f, 18.0f, 0.0f, 20.0f, 50.0f);
    set_menv(&r, 0, 1.0f, 130.0f, 0.0f, 60.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 36, 1, MOD_CURVE_SQR);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "SYNC PLUCK"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_BASIC, 0.35f, WTT_ANLG, 0.40f, 1, 0.78f, 0.40f, 0.0f, 0.0f,
            0.0f, 0.0f, 12.0f, 8.0f, 0.5f, 0.52f);
    wt_adsr(&r, 0.001f, 0.22f, 0.0f, 0.14f);
    set_svf(&r, 70.0f, 22.0f, 0.0f, 16.0f, 50.0f);
    set_menv(&r, 0, 1.0f, 150.0f, 0.0f, 80.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_ENGINE(WT_XMOD), 40, 1, MOD_CURVE_SQR);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "BELL PLUCK"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_GLASS, 0.62f, WTT_FMSYN, 0.35f, 2, 0.70f, 0.52f, 0.0f, 0.0f,
            0.0f, 0.0f, 19.0f, 6.0f, 0.5f, 0.28f);
    wt_adsr(&r, 0.001f, 0.42f, 0.0f, 0.38f);
    set_svf(&r, 84.0f, 12.0f, 0.0f, 6.0f, 55.0f);
    SET_INS(&r, FX_INS_CHORUS, 0.45f, 30.0f, 6.0f, 15.0f, 38.0f, 85.0f, 11000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    /* ---- 6 FX / Industrial (58..63) ---- */
    wt_init(&r, "SCREAM BASS"); g_wt_notes[s] = NOTE_BASS;
    wt_core(&r, WTT_SCRM, 0.55f, WTT_DIRTY, 0.45f, 3, 0.75f, 0.58f, 0.35f, 0.0f,
            0.35f, 0.0f, 0.0f, 18.0f, 0.5f, 0.58f);
    wt_adsr(&r, 0.008f, 0.45f, 0.80f, 0.16f);
    set_svf(&r, 56.0f, 62.0f, 20.0f, 45.0f, 25.0f);
    set_lfo(&r, 0, MOD_LFO_SAW, MOD_RATE_SYNC, 2.0f, 6, MOD_RETRIG_NOTE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 34, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_WAVEFOLD, 48.0f, 10.0f, 35.0f, 3.0f, 55.0f, 9500.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "SCRAP METAL"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_SCRAP, 0.48f, WTT_FMSYN, 0.62f, 2, 0.72f, 0.60f, 0.0f, 0.08f,
            0.0f, 0.0f, 6.0f, 12.0f, 0.7f, 0.55f);
    wt_adsr(&r, 0.001f, 0.36f, 0.25f, 0.28f);
    set_svf(&r, 74.0f, 32.0f, 28.0f, 36.0f, 30.0f);
    set_comb(&r, 7.0f, -72.0f, 75.0f, 38.0f, DSP_FILTER_ROUTE_SER);
    SET_INS(&r, FX_INS_RINGMOD, 290.0f, 1.0f, 40.0f, 20.0f, 45.0f, 9500.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "NOISE RISER"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_SCRAP, 0.35f, WTT_ANLG, 0.50f, 0, 0.35f, 0.20f, 0.0f, 0.78f,
            0.75f, 0.0f, 7.0f, 25.0f, 0.35f, 0.25f);
    wt_adsr(&r, 0.055f, 0.80f, 0.90f, 0.80f);
    set_svf(&r, 40.0f, 45.0f, 32.0f, 20.0f, 0.0f);
    set_menv(&r, 0, 60.0f, 900.0f, 0.9f, 500.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 58, 1, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_ENGINE(WT_NOISE_COLOR), 45, 1, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_PHASER, 1.4f, 65.0f, 55.0f, 900.0f, 55.0f, 2.0f, 120.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "GLITCH ZAP"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_CRUSH, 0.52f, WTT_ROBOT, 0.44f, 3, 0.74f, 0.52f, 0.0f, 0.10f,
            0.0f, 0.0f, 19.0f, 0.0f, 0.75f, 0.62f);
    wt_adsr(&r, 0.001f, 0.18f, 0.15f, 0.09f);
    set_svf(&r, 78.0f, 34.0f, 0.0f, 28.0f, 40.0f);
    wt_env_p(&r, 0.075f, 0.10f, 0.0f, 0.4f, 0.4f);
    SET_INS(&r, FX_INS_BITCRUSH, 5.0f, 45.0f, 20.0f, 10.0f, 65.0f, 11000.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "LASER DUB"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_BASIC, 0.05f, WTT_RESO, 0.60f, 0, 0.72f, 0.44f, 0.0f, 0.0f,
            0.0f, 0.0f, 12.0f, 0.0f, 0.5f, 0.20f);
    wt_adsr(&r, 0.001f, 0.24f, 0.0f, 0.16f);
    set_svf(&r, 64.0f, 48.0f, 0.0f, 20.0f, 40.0f);
    wt_env_p(&r, 0.12f, 0.0f, 0.0f, 0.25f, 0.25f);
    SET_INS(&r, FX_INS_SLAP, 145.0f, 64.0f, 52.0f, 3200.0f, 150.0f, 5200.0f, 35.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    wt_init(&r, "TAPE NOISE"); g_wt_notes[s] = NOTE_MID;
    wt_core(&r, WTT_FOLD, 0.25f, WTT_ANLG, 0.25f, 0, 0.46f, 0.34f, 0.20f, 0.42f,
            0.35f, 0.0f, 7.0f, 22.0f, 0.35f, 0.18f);
    wt_adsr(&r, 0.025f, 0.60f, 0.72f, 0.65f);
    set_svf(&r, 52.0f, 22.0f, 18.0f, 28.0f, 20.0f);
    SET_INS(&r, FX_INS_DROPOUT, 5.5f, 58.0f, 48.0f, 45.0f, 55.0f, 68.0f);
    preset_lib_store_factory(PRESET_BANK_WT, s++, &r);

    if (s != PRESET_LIB_FACTORY) {
        fprintf(stderr, "WT factory count mismatch: %d\n", s);
        exit(1);
    }
}

/* --------------------------------------------------------- FM (64) -------- */

static uint8_t g_fm_notes[PRESET_LIB_FACTORY];

static void build_fm_factory(void)
{
    preset_record_t r;
    int s = 0;

    /* ---- 14 Basses (0..13) ---- */
    /* Classic Solid / Lately TX81Z bass */
    fm_init(&r, "LATELY BASS", 5, 0.32f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 2.0f, 1.0f, 1.0f, 1.0f, 0.72f, 0.78f, 0.68f, 0.0f, -6.0f, 4.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.32f, 0.28f, 0.09f);
    fm_op_env(&r, 1, 0.001f, 0.14f, 0.10f, 0.06f);
    fm_op_env(&r, 2, 0.001f, 0.20f, 0.18f, 0.08f);
    fm_op_env(&r, 3, 0.001f, 0.25f, 0.12f, 0.08f);
    set_svf(&r, 76.0f, 10.0f, 0.0f, 16.0f, 50.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "DONK BASS", 1, 0.24f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 3.0f, 1.0f, 2.0f, 0.95f, 0.75f, 0.55f, 0.65f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.22f, 0.04f, 0.06f);
    fm_op_env(&r, 1, 0.001f, 0.065f, 0.0f, 0.04f);
    fm_op_env(&r, 2, 0.001f, 0.20f, 0.02f, 0.06f);
    fm_op_env(&r, 3, 0.001f, 0.08f, 0.0f, 0.05f);
    fm_env_pitch_snap(&r, 0.016f, 0.45f, 0.65f, 0.35f, 0.50f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "TECHNO SUB", 0, 0.36f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.0f, 0.5f, 2.0f, 1.0f, 0.42f, 0.32f, 0.28f, 0.0f, 4.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.003f, 0.36f, 0.78f, 0.12f);
    fm_op_env(&r, 1, 0.001f, 0.16f, 0.15f, 0.08f);
    fm_op_env(&r, 2, 0.005f, 0.25f, 0.10f, 0.10f);
    fm_op_env(&r, 3, 0.001f, 0.10f, 0.0f, 0.06f);
    set_svf(&r, 46.0f, 14.0f, 0.0f, 34.0f, 40.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "GARAGE WARP", 9, 0.22f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 3.0f, 0.85f, 0.78f, 0.62f, 0.48f, -5.0f, 5.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.028f, 0.32f, 0.45f, 0.08f);
    fm_op_env(&r, 1, 0.001f, 0.26f, 0.35f, 0.08f);
    fm_op_env(&r, 2, 0.012f, 0.28f, 0.25f, 0.08f);
    fm_op_env(&r, 3, 0.002f, 0.18f, 0.0f, 0.06f);
    set_svf(&r, 56.0f, 22.0f, 0.0f, 20.0f, 45.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "NEURO FM", 3, 0.52f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 2.0f, 1.0f, 3.0f, 0.95f, 0.65f, 0.62f, 0.48f, 0.0f, 14.0f, -12.0f, 0.0f);
    fm_all_env(&r, 0.008f, 0.42f, 0.80f, 0.14f);
    set_svf(&r, 54.0f, 36.0f, 22.0f, 36.0f, 25.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 0.9f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(FMP_LEVEL2), 26, 0, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 24, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_FORMANT, 1.4f, 95.0f, 55.0f, 38.0f, 48.0f, 25.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "ELECTRO FM", 2, 0.45f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 4.0f, 1.0f, 0.72f, 0.48f, 0.42f, 0.0f, -8.0f, 8.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.28f, 0.55f, 0.08f);
    fm_op_env(&r, 1, 0.001f, 0.16f, 0.20f, 0.06f);
    fm_op_env(&r, 2, 0.001f, 0.14f, 0.10f, 0.06f);
    fm_op_env(&r, 3, 0.001f, 0.08f, 0.0f, 0.05f);
    SET_INS(&r, FX_INS_OVERDRIVE, 30.0f, 0.0f, 0.0f, 6500.0f, 55.0f, 45.0f, 1.5f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "SLAP FM", 4, 0.30f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 2.0f, 4.0f, 1.0f, 0.85f, 0.75f, 0.55f, 0.52f, 0.0f, 4.0f, -4.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.34f, 0.35f, 0.09f);
    fm_op_env(&r, 1, 0.001f, 0.32f, 0.25f, 0.08f);
    fm_op_env(&r, 2, 0.001f, 0.09f, 0.0f, 0.04f);
    fm_op_env(&r, 3, 0.001f, 0.07f, 0.0f, 0.04f);
    fm_env_pitch_snap(&r, 0.0f, 0.55f, 0.65f, 0.80f, 0.70f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "ACID FM", 0, 0.58f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 3.0f, 1.0f, 0.68f, 0.52f, 0.44f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.22f, 0.14f, 0.06f);
    fm_op_env(&r, 1, 0.001f, 0.14f, 0.08f, 0.05f);
    fm_op_env(&r, 2, 0.001f, 0.12f, 0.0f, 0.05f);
    fm_op_env(&r, 3, 0.001f, 0.09f, 0.0f, 0.05f);
    set_svf(&r, 38.0f, 70.0f, 0.0f, 32.0f, 30.0f);
    set_menv(&r, 0, 1.0f, 175.0f, 0.05f, 50.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 52, 1, MOD_CURVE_SQR);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "REESE FM", 1, 0.34f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.0f, 1.0f, 1.0f, 0.82f, 0.52f, 0.82f, 0.52f, -24.0f, -20.0f, 24.0f, 20.0f);
    fm_all_env(&r, 0.010f, 0.40f, 0.85f, 0.16f);
    set_svf(&r, 56.0f, 20.0f, 0.0f, 28.0f, 35.0f);
    SET_INS(&r, FX_INS_CHORUS, 0.45f, 35.0f, 7.0f, 12.0f, 35.0f, 80.0f, 4500.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "RUBBER BASS", 6, 0.25f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 0.5f, 1.0f, 0.62f, 0.48f, 0.42f, 0.0f, 0.0f, 8.0f, 0.0f);
    fm_op_env(&r, 0, 0.002f, 0.26f, 0.22f, 0.07f);
    fm_op_env(&r, 1, 0.005f, 0.18f, 0.12f, 0.06f);
    fm_op_env(&r, 2, 0.001f, 0.10f, 0.0f, 0.05f);
    fm_op_env(&r, 3, 0.002f, 0.24f, 0.15f, 0.06f);
    set_svf(&r, 52.0f, 26.0f, 0.0f, 14.0f, 45.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "WOBBLE FM", 0, 0.42f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 2.0f, 1.0f, 4.0f, 1.0f, 0.58f, 0.46f, 0.35f, 0.0f, 6.0f, -6.0f, 0.0f);
    fm_all_env(&r, 0.006f, 0.40f, 0.88f, 0.12f);
    set_svf(&r, 42.0f, 34.0f, 0.0f, 26.0f, 25.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_SYNC, 2.0f, 6, MOD_RETRIG_NOTE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(FMP_LEVEL2), 34, 1, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_FLT_CUTOFF, 30, 1, MOD_CURVE_LIN);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "DUB SUB FM", 1, 0.15f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.0f, 0.5f, 1.0f, 0.90f, 0.32f, 0.65f, 0.24f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.004f, 0.38f, 0.72f, 0.14f);
    set_svf(&r, 44.0f, 12.0f, 0.0f, 22.0f, 40.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "ITALO FM", 1, 0.28f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 2.0f, 2.0f, 4.0f, 0.82f, 0.62f, 0.65f, 0.42f, 0.0f, 6.0f, -6.0f, 0.0f);
    fm_op_env(&r, 0, 0.002f, 0.22f, 0.25f, 0.08f);
    fm_op_env(&r, 1, 0.002f, 0.14f, 0.12f, 0.06f);
    fm_op_env(&r, 2, 0.002f, 0.22f, 0.25f, 0.08f);
    fm_op_env(&r, 3, 0.002f, 0.12f, 0.08f, 0.06f);
    SET_INS(&r, FX_INS_CHORUS, 0.65f, 30.0f, 5.0f, 10.0f, 35.0f, 75.0f, 8000.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "DIRTY 808FM", 8, 0.48f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 1.0f, 0.55f, 0.48f, 0.35f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.001f, 0.45f, 0.30f, 0.12f);
    fm_env_pitch_snap(&r, 0.032f, 0.3f, 0.3f, 0.3f, 0.3f);
    SET_INS(&r, FX_INS_WAVEFOLD, 32.0f, 12.0f, 24.0f, 2.0f, 48.0f, 3800.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    /* ---- 12 Keys & EPs (14..25) ---- */
    fm_init(&r, "DX E-PIANO", 1, 0.14f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 1.0f, 14.0f, 0.90f, 0.52f, 0.62f, 0.34f, -4.0f, 4.0f, 6.0f, 0.0f);
    fm_op_env(&r, 0, 0.002f, 1.60f, 0.10f, 0.32f);
    fm_op_env(&r, 1, 0.002f, 0.70f, 0.08f, 0.24f);
    fm_op_env(&r, 2, 0.002f, 1.20f, 0.05f, 0.28f);
    fm_op_env(&r, 3, 0.001f, 0.085f, 0.0f, 0.12f);
    fm_env_pitch_snap(&r, 0.0f, 0.35f, 0.65f, 0.40f, 0.75f);
    SET_INS(&r, FX_INS_CHORUS, 0.45f, 36.0f, 6.0f, 12.0f, 38.0f, 85.0f, 9500.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "LOFI RHODES", 1, 0.12f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 1.0f, 7.0f, 0.88f, 0.46f, 0.54f, 0.22f, -5.0f, 5.0f, 4.0f, 0.0f);
    fm_op_env(&r, 0, 0.004f, 1.30f, 0.12f, 0.34f);
    fm_op_env(&r, 1, 0.004f, 0.65f, 0.08f, 0.22f);
    fm_op_env(&r, 2, 0.004f, 0.95f, 0.05f, 0.26f);
    fm_op_env(&r, 3, 0.001f, 0.11f, 0.0f, 0.10f);
    set_svf(&r, 64.0f, 8.0f, 0.0f, 16.0f, 40.0f);
    SET_INS(&r, FX_INS_DROPOUT, 2.2f, 45.0f, 35.0f, 35.0f, 42.0f, 65.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "HOUSE ORGAN", 7, 0.08f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 3.0f, 4.0f, 0.85f, 0.70f, 0.48f, 0.35f, -3.0f, 3.0f, -4.0f, 4.0f);
    fm_op_env(&r, 0, 0.001f, 0.22f, 0.65f, 0.09f);
    fm_op_env(&r, 1, 0.001f, 0.20f, 0.60f, 0.08f);
    fm_op_env(&r, 2, 0.001f, 0.14f, 0.28f, 0.06f);
    fm_op_env(&r, 3, 0.001f, 0.06f, 0.0f, 0.04f);
    SET_INS(&r, FX_INS_CHORUS, 1.4f, 32.0f, 4.5f, 10.0f, 35.0f, 75.0f, 8500.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "CLAVINET FM", 2, 0.38f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 3.0f, 5.0f, 0.92f, 0.62f, 0.45f, 0.34f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.38f, 0.0f, 0.12f);
    fm_op_env(&r, 1, 0.001f, 0.30f, 0.0f, 0.09f);
    fm_op_env(&r, 2, 0.001f, 0.22f, 0.0f, 0.08f);
    fm_op_env(&r, 3, 0.001f, 0.12f, 0.0f, 0.06f);
    set_svf(&r, 76.0f, 18.0f, 0.0f, 22.0f, 50.0f);
    SET_INS(&r, FX_INS_PHASER, 0.8f, 48.0f, 38.0f, 750.0f, 42.0f, 1.0f, 95.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "WURLI FM", 4, 0.22f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 1.0f, 4.0f, 0.86f, 0.56f, 0.45f, 0.32f, 0.0f, 4.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.002f, 0.90f, 0.15f, 0.22f);
    fm_op_env(&r, 1, 0.002f, 0.70f, 0.10f, 0.18f);
    fm_op_env(&r, 2, 0.001f, 0.22f, 0.02f, 0.10f);
    fm_op_env(&r, 3, 0.001f, 0.16f, 0.0f, 0.08f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 4.5f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_VOLUME, 22, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_OVERDRIVE, 18.0f, 0.0f, 0.0f, 5500.0f, 38.0f, 60.0f, 1.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "GLASS KEYS", 10, 0.15f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 3.0f, 5.0f, 0.65f, 0.45f, 0.35f, 0.42f, -4.0f, 4.0f, -8.0f, 0.0f);
    fm_op_env(&r, 0, 0.002f, 1.10f, 0.22f, 0.42f);
    fm_op_env(&r, 1, 0.002f, 0.90f, 0.15f, 0.36f);
    fm_op_env(&r, 2, 0.002f, 0.65f, 0.10f, 0.28f);
    fm_op_env(&r, 3, 0.001f, 0.45f, 0.05f, 0.22f);
    SET_INS(&r, FX_INS_CHORUS, 0.35f, 40.0f, 7.0f, 15.0f, 45.0f, 90.0f, 12000.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "TAPE PIANO", 1, 0.18f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 3.0f, 0.85f, 0.48f, 0.42f, 0.28f, -6.0f, 6.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.003f, 0.85f, 0.18f, 0.30f);
    fm_op_env(&r, 1, 0.003f, 0.45f, 0.08f, 0.20f);
    fm_op_env(&r, 2, 0.003f, 0.60f, 0.05f, 0.22f);
    fm_op_env(&r, 3, 0.001f, 0.12f, 0.0f, 0.10f);
    SET_INS(&r, FX_INS_MELT, 42.0f, 50.0f, 0.0f, 20.0f, 45.0f, 95.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "DETROIT EP", 14, 0.16f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 1.0f, 0.5f, 0.72f, 0.48f, 0.52f, 0.38f, -5.0f, 0.0f, 5.0f, 0.0f);
    fm_op_env(&r, 0, 0.002f, 0.80f, 0.20f, 0.28f);
    fm_op_env(&r, 1, 0.002f, 0.42f, 0.08f, 0.20f);
    fm_op_env(&r, 2, 0.002f, 0.65f, 0.15f, 0.24f);
    fm_op_env(&r, 3, 0.002f, 0.55f, 0.12f, 0.20f);
    SET_INS(&r, FX_INS_SLAP, 135.0f, 44.0f, 32.0f, 4200.0f, 140.0f, 7000.0f, 25.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "DARK KEYS", 0, 0.35f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 1.0f, 0.90f, 0.55f, 0.38f, 0.28f, -4.0f, 4.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.005f, 0.55f, 0.35f, 0.28f);
    set_svf(&r, 48.0f, 18.0f, 0.0f, 22.0f, 45.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "SYNTH HARP", 11, 0.10f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 1.0f, 4.0f, 0.78f, 0.48f, 0.54f, 0.32f, 0.0f, 3.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.75f, 0.0f, 0.32f);
    fm_op_env(&r, 1, 0.001f, 0.55f, 0.0f, 0.25f);
    fm_op_env(&r, 2, 0.001f, 0.38f, 0.0f, 0.18f);
    fm_op_env(&r, 3, 0.001f, 0.20f, 0.0f, 0.10f);
    set_comb(&r, 0.0f, 52.0f, 72.0f, 28.0f, DSP_FILTER_ROUTE_PAR);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "JAZZ CHORD", 7, 0.06f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.5f, 1.1892f, 1.7818f, 0.75f, 0.55f, 0.50f, 0.42f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.004f, 0.60f, 0.35f, 0.28f);
    set_svf(&r, 72.0f, 12.0f, 0.0f, 12.0f, 45.0f);
    SET_INS(&r, FX_INS_CHORUS, 0.4f, 32.0f, 7.0f, 10.0f, 38.0f, 80.0f, 9000.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "TOY PIANO", 1, 0.12f); g_fm_notes[s] = NOTE_HIGH;
    fm_ops(&r, 1.0f, 3.0f, 2.0f, 7.0f, 0.85f, 0.48f, 0.42f, 0.36f, 0.0f, 5.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.38f, 0.0f, 0.16f);
    fm_op_env(&r, 1, 0.001f, 0.24f, 0.0f, 0.12f);
    fm_op_env(&r, 2, 0.001f, 0.28f, 0.0f, 0.14f);
    fm_op_env(&r, 3, 0.001f, 0.12f, 0.0f, 0.08f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    /* ---- 12 Bells, Mallets & Plucks (26..37) ---- */
    fm_init(&r, "DX BELL", 1, 0.10f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 3.5f, 1.0f, 7.0f, 0.88f, 0.56f, 0.52f, 0.48f, -3.0f, 0.0f, 4.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 1.60f, 0.0f, 0.85f);
    fm_op_env(&r, 1, 0.001f, 1.10f, 0.0f, 0.65f);
    fm_op_env(&r, 2, 0.001f, 1.40f, 0.0f, 0.75f);
    fm_op_env(&r, 3, 0.001f, 0.85f, 0.0f, 0.45f);
    SET_INS(&r, FX_INS_CHORUS, 0.35f, 38.0f, 8.0f, 16.0f, 42.0f, 95.0f, 12000.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "MARIMBA FM", 1, 0.08f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 4.0f, 1.0f, 10.0f, 0.92f, 0.44f, 0.48f, 0.28f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.28f, 0.0f, 0.18f);
    fm_op_env(&r, 1, 0.001f, 0.055f, 0.0f, 0.05f);
    fm_op_env(&r, 2, 0.001f, 0.18f, 0.0f, 0.12f);
    fm_op_env(&r, 3, 0.001f, 0.025f, 0.0f, 0.03f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "KALIMBA FM", 2, 0.10f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 4.0f, 6.5f, 0.90f, 0.40f, 0.36f, 0.32f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.42f, 0.0f, 0.24f);
    fm_op_env(&r, 1, 0.001f, 0.14f, 0.0f, 0.09f);
    fm_op_env(&r, 2, 0.001f, 0.07f, 0.0f, 0.05f);
    fm_op_env(&r, 3, 0.001f, 0.028f, 0.0f, 0.04f);
    set_comb(&r, 0.0f, 45.0f, 70.0f, 22.0f, DSP_FILTER_ROUTE_PAR);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "TUBULAR FM", 5, 0.16f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.756f, 1.0f, 5.404f, 0.92f, 0.58f, 0.52f, 0.42f, -3.0f, 0.0f, 3.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 2.20f, 0.0f, 1.10f);
    fm_op_env(&r, 1, 0.001f, 1.40f, 0.0f, 0.80f);
    fm_op_env(&r, 2, 0.001f, 1.80f, 0.0f, 0.90f);
    fm_op_env(&r, 3, 0.001f, 0.95f, 0.0f, 0.50f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "STEEL DRUM", 4, 0.18f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.5f, 2.0f, 2.83f, 0.88f, 0.52f, 0.52f, 0.36f, -4.0f, 4.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.002f, 0.42f, 0.0f, 0.24f);
    fm_op_env(&r, 1, 0.002f, 0.38f, 0.0f, 0.22f);
    fm_op_env(&r, 2, 0.001f, 0.22f, 0.0f, 0.14f);
    fm_op_env(&r, 3, 0.001f, 0.14f, 0.0f, 0.10f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "VIBRAPHONE", 1, 0.08f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 4.0f, 1.0f, 10.0f, 0.86f, 0.42f, 0.54f, 0.22f, -3.0f, 0.0f, 3.0f, 0.0f);
    fm_op_env(&r, 0, 0.002f, 1.40f, 0.05f, 0.65f);
    fm_op_env(&r, 1, 0.001f, 0.12f, 0.0f, 0.08f);
    fm_op_env(&r, 2, 0.002f, 1.10f, 0.04f, 0.55f);
    fm_op_env(&r, 3, 0.001f, 0.04f, 0.0f, 0.04f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 5.4f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_VOLUME, 24, 0, MOD_CURVE_LIN);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "PLUCK FM", 0, 0.32f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 3.0f, 1.0f, 0.94f, 0.64f, 0.42f, 0.28f, 0.0f, 6.0f, -6.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.34f, 0.0f, 0.22f);
    fm_op_env(&r, 1, 0.001f, 0.19f, 0.0f, 0.14f);
    fm_op_env(&r, 2, 0.001f, 0.12f, 0.0f, 0.09f);
    fm_op_env(&r, 3, 0.001f, 0.08f, 0.0f, 0.06f);
    SET_INS(&r, FX_INS_SLAP, 125.0f, 42.0f, 34.0f, 7500.0f, 150.0f, 11000.0f, 15.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "GLOCKEN FM", 1, 0.06f); g_fm_notes[s] = NOTE_HIGH;
    fm_ops(&r, 1.0f, 5.43f, 2.0f, 14.0f, 0.85f, 0.45f, 0.38f, 0.32f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.95f, 0.0f, 0.48f);
    fm_op_env(&r, 1, 0.001f, 0.65f, 0.0f, 0.35f);
    fm_op_env(&r, 2, 0.001f, 0.70f, 0.0f, 0.35f);
    fm_op_env(&r, 3, 0.001f, 0.22f, 0.0f, 0.12f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "WOODBLOCK", 2, 0.14f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.8f, 4.2f, 1.0f, 0.92f, 0.48f, 0.38f, 0.22f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.09f, 0.0f, 0.06f);
    fm_op_env(&r, 1, 0.001f, 0.045f, 0.0f, 0.04f);
    fm_op_env(&r, 2, 0.001f, 0.03f, 0.0f, 0.03f);
    fm_op_env(&r, 3, 0.001f, 0.02f, 0.0f, 0.02f);
    SET_INS(&r, FX_INS_RESO, 330.0f, 48.0f, 28.0f, 55.0f, 0.0f, 1.0f, 65.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "SHIMMER PLK", 11, 0.12f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 2.0f, 7.0f, 0.78f, 0.45f, 0.48f, 0.34f, -4.0f, 4.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.001f, 0.48f, 0.0f, 0.32f);
    SET_INS(&r, FX_INS_LIQUID, 45.0f, 28.0f, 42.0f, 60.0f, 0.0f, 65.0f, 30.0f,
            0.0f, 1.0f, 110.0f, 35.0f, 0.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "METAL PLUCK", 13, 0.42f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.41f, 3.17f, 1.41f, 0.90f, 0.56f, 0.48f, 0.44f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.52f, 0.0f, 0.28f);
    fm_op_env(&r, 1, 0.001f, 0.34f, 0.0f, 0.20f);
    fm_op_env(&r, 2, 0.001f, 0.22f, 0.0f, 0.14f);
    fm_op_env(&r, 3, 0.001f, 0.18f, 0.0f, 0.12f);
    set_comb(&r, 0.0f, -62.0f, 75.0f, 26.0f, DSP_FILTER_ROUTE_SER);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "DUB CHIME", 9, 0.10f); g_fm_notes[s] = NOTE_HIGH;
    fm_ops(&r, 1.0f, 3.5f, 2.0f, 7.0f, 0.72f, 0.48f, 0.48f, 0.36f, -3.0f, 0.0f, 3.0f, 0.0f);
    fm_all_env(&r, 0.001f, 0.65f, 0.0f, 0.42f);
    SET_INS(&r, FX_INS_SLAP, 160.0f, 62.0f, 52.0f, 4500.0f, 180.0f, 7500.0f, 30.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    /* ---- 12 Leads & Stabs (38..49) ---- */
    fm_init(&r, "FM BRASS", 1, 0.34f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 1.0f, 2.0f, 0.84f, 0.64f, 0.60f, 0.48f, -5.0f, 0.0f, 5.0f, 0.0f);
    fm_op_env(&r, 0, 0.028f, 0.45f, 0.72f, 0.22f);
    fm_op_env(&r, 1, 0.042f, 0.40f, 0.65f, 0.20f);
    fm_op_env(&r, 2, 0.025f, 0.42f, 0.70f, 0.22f);
    fm_op_env(&r, 3, 0.038f, 0.35f, 0.55f, 0.18f);
    SET_INS(&r, FX_INS_CHORUS, 0.4f, 35.0f, 6.0f, 10.0f, 35.0f, 80.0f, 9500.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "RAVE FM STB", 10, 0.38f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.5f, 2.0f, 1.0f, 0.68f, 0.56f, 0.52f, 0.58f, -8.0f, 8.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.002f, 0.22f, 0.10f, 0.16f);
    set_svf(&r, 64.0f, 24.0f, 0.0f, 28.0f, 40.0f);
    SET_INS(&r, FX_INS_SLAP, 130.0f, 45.0f, 34.0f, 6000.0f, 120.0f, 9500.0f, 25.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "TECHNO LEAD", 0, 0.46f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 1.0f, 3.0f, 0.92f, 0.62f, 0.48f, 0.36f, 0.0f, 6.0f, -6.0f, 0.0f);
    fm_all_env(&r, 0.004f, 0.32f, 0.72f, 0.16f);
    set_svf(&r, 68.0f, 26.0f, 0.0f, 30.0f, 45.0f);
    SET_INS(&r, FX_INS_OVERDRIVE, 32.0f, 1.0f, 0.0f, 7500.0f, 58.0f, 80.0f, 1.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "CHIP FM", 4, 0.35f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 4.0f, 0.85f, 0.52f, 0.42f, 0.35f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.001f, 0.22f, 0.65f, 0.08f);
    SET_INS(&r, FX_INS_BITCRUSH, 7.0f, 18.0f, 0.0f, 0.0f, 55.0f, 13000.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "ACID FM LD", 0, 0.56f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 4.0f, 0.95f, 0.66f, 0.45f, 0.38f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.002f, 0.24f, 0.35f, 0.10f);
    fm_op_env(&r, 1, 0.002f, 0.18f, 0.18f, 0.08f);
    fm_op_env(&r, 2, 0.002f, 0.14f, 0.10f, 0.06f);
    fm_op_env(&r, 3, 0.002f, 0.10f, 0.0f, 0.06f);
    set_svf(&r, 46.0f, 68.0f, 0.0f, 28.0f, 45.0f);
    set_menv(&r, 0, 1.0f, 180.0f, 0.1f, 60.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 48, 1, MOD_CURVE_SQR);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "HYPER FM", 7, 0.30f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 1.0f, 0.65f, 0.55f, 0.48f, 0.44f, -14.0f, 14.0f, 4.0f, -6.0f);
    fm_all_env(&r, 0.008f, 0.35f, 0.82f, 0.28f);
    SET_INS(&r, FX_INS_CHORUS, 0.7f, 44.0f, 8.0f, 18.0f, 48.0f, 95.0f, 11000.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "SYNC FM LD", 1, 0.48f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 3.0f, 2.0f, 5.0f, 0.85f, 0.62f, 0.42f, 0.45f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.004f, 0.35f, 0.76f, 0.16f);
    set_menv(&r, 0, 4.0f, 240.0f, 0.2f, 100.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_ENGINE(FMP_RATIO2), 28, 1, MOD_CURVE_LIN);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "DUB STAB FM", 5, 0.28f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.5f, 1.0f, 3.0f, 0.82f, 0.52f, 0.48f, 0.36f, -5.0f, 0.0f, 5.0f, 0.0f);
    fm_all_env(&r, 0.002f, 0.20f, 0.0f, 0.18f);
    set_svf(&r, 40.0f, 38.0f, 0.0f, 24.0f, 35.0f);
    set_menv(&r, 0, 1.0f, 160.0f, 0.0f, 90.0f, MOD_ENV_EXP);
    add_pin(&r, MOD_SRC_E1, MOD_DEST_FLT_CUTOFF, 44, 1, MOD_CURVE_SQR);
    SET_INS(&r, FX_INS_SLAP, 165.0f, 60.0f, 48.0f, 3200.0f, 160.0f, 5200.0f, 30.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "FLUTE FM", 1, 0.12f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 1.0f, 3.0f, 0.88f, 0.28f, 0.35f, 0.16f, 0.0f, 0.0f, 4.0f, 0.0f);
    fm_op_env(&r, 0, 0.042f, 0.45f, 0.80f, 0.24f);
    fm_op_env(&r, 1, 0.035f, 0.35f, 0.65f, 0.18f);
    fm_op_env(&r, 2, 0.045f, 0.40f, 0.70f, 0.20f);
    fm_op_env(&r, 3, 0.008f, 0.09f, 0.05f, 0.08f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 5.2f, 5, MOD_RETRIG_NOTE);
    r.mod.lfo[0].fade_ms = 260u;
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(FMP_DETUNE1), 16, 0, MOD_CURVE_LIN);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "SQUARE FM", 1, 0.10f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 1.0f, 2.0f, 0.86f, 0.54f, 0.42f, 0.38f, -4.0f, 0.0f, 4.0f, 0.0f);
    fm_all_env(&r, 0.003f, 0.28f, 0.76f, 0.14f);
    set_svf(&r, 70.0f, 18.0f, 0.0f, 16.0f, 50.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "SOLO FM", 12, 0.28f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 3.0f, 0.82f, 0.52f, 0.48f, 0.40f, 0.0f, 6.0f, -4.0f, 0.0f);
    fm_all_env(&r, 0.012f, 0.40f, 0.78f, 0.24f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 5.4f, 5, MOD_RETRIG_NOTE);
    r.mod.lfo[0].fade_ms = 220u;
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(FMP_DETUNE1), 18, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_CHORUS, 0.4f, 30.0f, 5.0f, 10.0f, 32.0f, 75.0f, 9500.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "HARD STAB", 3, 0.50f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.5f, 2.0f, 4.0f, 0.94f, 0.62f, 0.54f, 0.46f, 0.0f, 8.0f, -8.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.22f, 0.08f, 0.12f);
    fm_op_env(&r, 1, 0.001f, 0.14f, 0.0f, 0.09f);
    fm_op_env(&r, 2, 0.001f, 0.12f, 0.0f, 0.08f);
    fm_op_env(&r, 3, 0.001f, 0.09f, 0.0f, 0.06f);
    SET_INS(&r, FX_INS_OVERDRIVE, 38.0f, 1.0f, 0.0f, 7500.0f, 65.0f, 80.0f, 1.5f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    /* ---- 8 Pads & Drones (50..57) ---- */
    fm_init(&r, "ICE PAD", 14, 0.12f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 3.0f, 4.0f, 0.65f, 0.42f, 0.36f, 0.28f, -6.0f, 0.0f, 6.0f, -4.0f);
    fm_all_env(&r, 0.055f, 1.10f, 0.80f, 1.25f);
    SET_INS(&r, FX_INS_CHORUS, 0.3f, 48.0f, 9.0f, 18.0f, 48.0f, 100.0f, 12000.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "WARM FM PAD", 1, 0.16f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 1.0f, 2.0f, 0.72f, 0.42f, 0.64f, 0.34f, -8.0f, 4.0f, 8.0f, -4.0f);
    fm_all_env(&r, 0.045f, 0.90f, 0.84f, 1.10f);
    set_svf(&r, 62.0f, 12.0f, 0.0f, 10.0f, 45.0f);
    SET_INS(&r, FX_INS_CHORUS, 0.35f, 45.0f, 8.0f, 16.0f, 45.0f, 90.0f, 8500.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "DARK DRONE", 0, 0.48f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.0f, 0.5f, 1.5f, 0.88f, 0.48f, 0.42f, 0.36f, -6.0f, 6.0f, -4.0f, 4.0f);
    fm_all_env(&r, 0.055f, 1.20f, 0.85f, 1.30f);
    set_svf(&r, 46.0f, 26.0f, 0.0f, 24.0f, 25.0f);
    set_lfo(&r, 0, MOD_LFO_SINE, MOD_RATE_HZ, 0.25f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(FMP_FEEDBACK), 28, 0, MOD_CURVE_LIN);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "GLASS WASH", 10, 0.14f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 3.0f, 5.0f, 0.60f, 0.52f, 0.40f, 0.38f, -5.0f, 5.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.060f, 1.20f, 0.82f, 1.45f);
    SET_INS(&r, FX_INS_LIQUID, 52.0f, 30.0f, 50.0f, 60.0f, 0.0f, 80.0f, 35.0f,
            0.0f, 1.0f, 130.0f, 30.0f, 0.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "EVOLVE PAD", 15, 0.26f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 3.0f, 0.70f, 0.44f, 0.52f, 0.38f, -5.0f, 5.0f, -3.0f, 3.0f);
    fm_all_env(&r, 0.050f, 1.00f, 0.84f, 1.20f);
    set_lfo(&r, 0, MOD_LFO_TRI, MOD_RATE_HZ, 0.32f, 5, MOD_RETRIG_FREE);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(FMP_LEVEL2), 28, 0, MOD_CURVE_LIN);
    add_pin(&r, MOD_SRC_L1, MOD_DEST_ENGINE(FMP_LEVEL4), -24, 0, MOD_CURVE_LIN);
    SET_INS(&r, FX_INS_PHASER, 0.25f, 55.0f, 38.0f, 520.0f, 40.0f, 1.0f, 110.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "RETRO STRNG", 9, 0.14f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 2.0f, 0.70f, 0.46f, 0.48f, 0.38f, -10.0f, 0.0f, 10.0f, 0.0f);
    fm_all_env(&r, 0.045f, 0.80f, 0.84f, 0.90f);
    SET_INS(&r, FX_INS_CHORUS, 0.6f, 45.0f, 7.0f, 15.0f, 48.0f, 90.0f, 9000.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "METALLIC DR", 13, 0.42f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.414f, 2.71f, 3.14f, 0.78f, 0.46f, 0.42f, 0.38f, -4.0f, 0.0f, 4.0f, 0.0f);
    fm_all_env(&r, 0.050f, 1.10f, 0.82f, 1.30f);
    SET_INS(&r, FX_INS_FREQSHIFT, 16.0f, 0.0f, 28.0f, 0.0f, 35.0f, 65.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "DEEP SPACE", 6, 0.24f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 0.5f, 2.0f, 5.0f, 0.74f, 0.45f, 0.36f, 0.28f, -6.0f, 6.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.065f, 1.25f, 0.84f, 1.50f);
    SET_INS(&r, FX_INS_SHATTER, 42.0f, 62.0f, 42.0f, 60.0f, 30.0f, 6.0f, 40.0f,
            45.0f, 0.0f, 2.0f, 0.0f, 1.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    /* ---- 6 FM Perc / FX (58..63) ---- */
    fm_init(&r, "FM KICK", 0, 0.35f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.0f, 2.0f, 4.0f, 1.0f, 0.48f, 0.35f, 0.25f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.28f, 0.0f, 0.08f);
    fm_op_env(&r, 1, 0.001f, 0.045f, 0.0f, 0.04f);
    fm_op_env(&r, 2, 0.001f, 0.025f, 0.0f, 0.02f);
    fm_op_env(&r, 3, 0.001f, 0.015f, 0.0f, 0.02f);
    fm_env_pitch_snap(&r, 0.042f, 0.4f, 0.4f, 0.4f, 0.4f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "FM SNARE", 2, 0.72f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 1.73f, 3.41f, 5.87f, 0.90f, 0.68f, 0.62f, 0.70f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.16f, 0.0f, 0.08f);
    fm_op_env(&r, 1, 0.001f, 0.14f, 0.0f, 0.06f);
    fm_op_env(&r, 2, 0.001f, 0.12f, 0.0f, 0.05f);
    fm_op_env(&r, 3, 0.001f, 0.15f, 0.0f, 0.06f);
    fm_env_pitch_snap(&r, 0.018f, 0.3f, 0.3f, 0.3f, 0.3f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "FM HAT", 13, 0.85f); g_fm_notes[s] = NOTE_HIGH;
    fm_ops(&r, 3.17f, 4.71f, 6.29f, 8.13f, 0.85f, 0.75f, 0.72f, 0.78f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.001f, 0.075f, 0.0f, 0.04f);
    set_svf(&r, 78.0f, 20.0f, 67.0f, 12.0f, 0.0f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "FM TOM", 0, 0.25f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.5f, 2.5f, 1.0f, 0.95f, 0.45f, 0.30f, 0.22f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_op_env(&r, 0, 0.001f, 0.32f, 0.0f, 0.14f);
    fm_op_env(&r, 1, 0.001f, 0.12f, 0.0f, 0.08f);
    fm_op_env(&r, 2, 0.001f, 0.06f, 0.0f, 0.05f);
    fm_op_env(&r, 3, 0.001f, 0.04f, 0.0f, 0.04f);
    fm_env_pitch_snap(&r, 0.036f, 0.35f, 0.35f, 0.35f, 0.35f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "FM ZAP", 0, 0.42f); g_fm_notes[s] = NOTE_MID;
    fm_ops(&r, 1.0f, 2.0f, 4.0f, 7.0f, 0.95f, 0.58f, 0.44f, 0.35f, 0.0f, 0.0f, 0.0f, 0.0f);
    fm_all_env(&r, 0.001f, 0.18f, 0.0f, 0.09f);
    fm_env_pitch_snap(&r, 0.095f, 0.2f, 0.2f, 0.2f, 0.2f);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    fm_init(&r, "FM GONG", 3, 0.48f); g_fm_notes[s] = NOTE_BASS;
    fm_ops(&r, 1.0f, 1.414f, 2.756f, 3.82f, 0.92f, 0.62f, 0.54f, 0.48f, -6.0f, 0.0f, 6.0f, 0.0f);
    fm_all_env(&r, 0.008f, 2.40f, 0.0f, 1.20f);
    set_comb(&r, 0.0f, 48.0f, 68.0f, 25.0f, DSP_FILTER_ROUTE_PAR);
    preset_lib_store_factory(PRESET_BANK_FM, s++, &r);

    if (s != PRESET_LIB_FACTORY) {
        fprintf(stderr, "FM factory count mismatch: %d\n", s);
        exit(1);
    }
}

/* ------------------------------------------------------- DRUMS (64) ------- */

static void dp(preset_record_t *r, float tune, float penv, float pdec,
               float harm, float body, float click, float noise, float ch,
               float drv, float bdec, float cton, float ndec, float ncol,
               float tight)
{
    r->param[DRUM_PARAM_TUNE] = tune;
    r->param[DRUM_PARAM_P_ENV] = penv;
    r->param[DRUM_PARAM_P_DEC] = pdec;
    r->param[DRUM_PARAM_HARM] = harm;
    r->param[DRUM_PARAM_BODY_LVL] = body;
    r->param[DRUM_PARAM_CLICK_LVL] = click;
    r->param[DRUM_PARAM_NOISE_LVL] = noise;
    r->param[DRUM_PARAM_CHAR] = ch;
    r->param[DRUM_PARAM_DRIVE] = drv;
    r->param[DRUM_PARAM_BODY_DEC] = bdec;
    r->param[DRUM_PARAM_CLICK_TONE] = cton;
    r->param[DRUM_PARAM_NOISE_DEC] = ndec;
    r->param[DRUM_PARAM_NOISE_COL] = ncol;
    r->param[DRUM_PARAM_TIGHT] = tight;
}

static void build_drum_factory(void)
{
    preset_record_t r;
    int s = 0;

    /* ---- 14 Kicks (0..13) ---- */
    drum_init(&r, "808 SUB KIK", DRUM_MODEL_KICK);
    dp(&r, 44.0f, 24.0f, 0.045f, 0.12f, 0.98f, 0.16f, 0.0f, 0.65f, 0.16f,
       0.68f, 0.35f, 0.04f, 0.25f, 0.28f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "909 PUNCH", DRUM_MODEL_KICK);
    dp(&r, 56.0f, 38.0f, 0.055f, 0.28f, 0.95f, 0.56f, 0.10f, 0.55f, 0.34f,
       0.34f, 0.56f, 0.05f, 0.40f, 0.58f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "TECHNO KICK", DRUM_MODEL_KICK);
    dp(&r, 50.0f, 40.0f, 0.062f, 0.38f, 0.96f, 0.50f, 0.12f, 0.62f, 0.48f,
       0.42f, 0.48f, 0.08f, 0.28f, 0.55f);
    SET_INS(&r, FX_INS_OVERDRIVE, 32.0f, 0.0f, 0.0f, 4200.0f, 48.0f, 32.0f, 1.5f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "RUMBLE KICK", DRUM_MODEL_KICK);
    dp(&r, 48.0f, 34.0f, 0.070f, 0.32f, 0.94f, 0.42f, 0.18f, 0.72f, 0.42f,
       0.55f, 0.42f, 0.24f, 0.14f, 0.35f);
    SET_INS(&r, FX_INS_SLAP, 95.0f, 45.0f, 42.0f, 950.0f, 35.0f, 1800.0f, 45.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "HOUSE KICK", DRUM_MODEL_KICK);
    dp(&r, 55.0f, 32.0f, 0.048f, 0.20f, 0.95f, 0.44f, 0.06f, 0.50f, 0.24f,
       0.28f, 0.54f, 0.04f, 0.38f, 0.64f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "GABBER KICK", DRUM_MODEL_KICK);
    dp(&r, 54.0f, 44.0f, 0.085f, 0.68f, 0.96f, 0.62f, 0.16f, 0.75f, 0.76f,
       0.46f, 0.62f, 0.09f, 0.50f, 0.45f);
    SET_INS(&r, FX_INS_WAVEFOLD, 44.0f, 12.0f, 40.0f, 2.0f, 62.0f, 5200.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "TRAP 808", DRUM_MODEL_KICK);
    dp(&r, 42.0f, 26.0f, 0.048f, 0.34f, 0.98f, 0.30f, 0.04f, 0.70f, 0.42f,
       0.92f, 0.45f, 0.03f, 0.25f, 0.22f);
    SET_INS(&r, FX_INS_OVERDRIVE, 28.0f, 1.0f, 0.0f, 2800.0f, 45.0f, 25.0f, 1.5f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "DNB PUNCH", DRUM_MODEL_KICK);
    dp(&r, 74.0f, 28.0f, 0.042f, 0.26f, 0.94f, 0.58f, 0.08f, 0.52f, 0.32f,
       0.18f, 0.66f, 0.04f, 0.45f, 0.78f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "UKG KICK", DRUM_MODEL_KICK);
    dp(&r, 62.0f, 28.0f, 0.038f, 0.18f, 0.92f, 0.48f, 0.05f, 0.45f, 0.20f,
       0.17f, 0.58f, 0.03f, 0.38f, 0.80f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "LOFI KICK", DRUM_MODEL_KICK);
    dp(&r, 52.0f, 24.0f, 0.052f, 0.22f, 0.92f, 0.24f, 0.14f, 0.48f, 0.30f,
       0.26f, 0.26f, 0.06f, 0.22f, 0.52f);
    r.param[DRUM_PARAM_GRIT] = 0.28f;
    SET_INS(&r, FX_INS_BITCRUSH, 9.0f, 22.0f, 10.0f, 0.0f, 48.0f, 3800.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "PSY KICK", DRUM_MODEL_KICK);
    dp(&r, 54.0f, 46.0f, 0.068f, 0.14f, 0.96f, 0.60f, 0.0f, 0.45f, 0.22f,
       0.20f, 0.74f, 0.03f, 0.45f, 0.76f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "ELECTRO KIK", DRUM_MODEL_KICK);
    dp(&r, 48.0f, 36.0f, 0.060f, 0.32f, 0.96f, 0.42f, 0.08f, 0.62f, 0.38f,
       0.48f, 0.54f, 0.05f, 0.38f, 0.50f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "INDUSTRIAL", DRUM_MODEL_KICK);
    dp(&r, 46.0f, 38.0f, 0.072f, 0.55f, 0.95f, 0.54f, 0.24f, 0.74f, 0.62f,
       0.44f, 0.50f, 0.16f, 0.45f, 0.42f);
    SET_INS(&r, FX_INS_RECTIFIER, 1.0f, 35.0f, 8.0f, 4200.0f, 45.0f, -55.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "MINIMAL KIK", DRUM_MODEL_KICK);
    dp(&r, 58.0f, 26.0f, 0.036f, 0.08f, 0.94f, 0.38f, 0.0f, 0.38f, 0.12f,
       0.19f, 0.48f, 0.03f, 0.35f, 0.74f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    /* ---- 10 Snares (14..23) ---- */
    drum_init(&r, "909 SNARE", DRUM_MODEL_SNARE);
    dp(&r, 178.0f, 16.0f, 0.040f, 0.35f, 0.68f, 0.38f, 0.84f, 0.72f, 0.28f,
       0.15f, 0.62f, 0.24f, 0.64f, 0.56f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "808 SNARE", DRUM_MODEL_SNARE);
    dp(&r, 190.0f, 12.0f, 0.032f, 0.20f, 0.62f, 0.24f, 0.88f, 0.64f, 0.14f,
       0.14f, 0.58f, 0.22f, 0.70f, 0.58f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "DNB SNARE", DRUM_MODEL_SNARE);
    dp(&r, 212.0f, 22.0f, 0.036f, 0.42f, 0.78f, 0.56f, 0.86f, 0.78f, 0.38f,
       0.13f, 0.70f, 0.18f, 0.68f, 0.68f);
    SET_INS(&r, FX_INS_OVERDRIVE, 24.0f, 0.0f, 0.0f, 9500.0f, 45.0f, 120.0f, 1.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "TRAP SNARE", DRUM_MODEL_SNARE);
    dp(&r, 198.0f, 18.0f, 0.030f, 0.28f, 0.52f, 0.58f, 0.92f, 0.76f, 0.26f,
       0.11f, 0.74f, 0.16f, 0.78f, 0.74f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "LOFI SNARE", DRUM_MODEL_SNARE);
    dp(&r, 162.0f, 14.0f, 0.044f, 0.30f, 0.65f, 0.28f, 0.78f, 0.58f, 0.32f,
       0.18f, 0.36f, 0.22f, 0.42f, 0.48f);
    r.param[DRUM_PARAM_GRIT] = 0.24f;
    SET_INS(&r, FX_INS_BITCRUSH, 8.0f, 28.0f, 15.0f, 0.0f, 52.0f, 6500.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "INDUSTRIAL S", DRUM_MODEL_SNARE);
    dp(&r, 155.0f, 20.0f, 0.055f, 0.58f, 0.74f, 0.52f, 0.90f, 0.85f, 0.58f,
       0.24f, 0.64f, 0.36f, 0.62f, 0.38f);
    SET_INS(&r, FX_INS_RINGMOD, 310.0f, 0.0f, 30.0f, 0.0f, 38.0f, 8000.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "HOUSE SNARE", DRUM_MODEL_SNARE);
    dp(&r, 184.0f, 14.0f, 0.036f, 0.24f, 0.64f, 0.42f, 0.80f, 0.62f, 0.20f,
       0.14f, 0.60f, 0.20f, 0.64f, 0.62f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "DUB SNARE", DRUM_MODEL_SNARE);
    dp(&r, 174.0f, 16.0f, 0.042f, 0.32f, 0.70f, 0.46f, 0.82f, 0.66f, 0.24f,
       0.17f, 0.58f, 0.24f, 0.60f, 0.52f);
    SET_INS(&r, FX_INS_SLAP, 150.0f, 56.0f, 44.0f, 4200.0f, 180.0f, 6500.0f, 25.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "JUNGLE SNR", DRUM_MODEL_SNARE);
    dp(&r, 224.0f, 20.0f, 0.034f, 0.48f, 0.74f, 0.54f, 0.84f, 0.76f, 0.34f,
       0.12f, 0.68f, 0.16f, 0.66f, 0.72f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "AMBIENT SNR", DRUM_MODEL_SNARE);
    dp(&r, 168.0f, 12.0f, 0.048f, 0.26f, 0.58f, 0.30f, 0.82f, 0.60f, 0.14f,
       0.22f, 0.52f, 0.44f, 0.58f, 0.30f);
    SET_INS(&r, FX_INS_SHATTER, 35.0f, 48.0f, 34.0f, 60.0f, 25.0f, 6.0f, 35.0f,
            45.0f, 0.0f, 1.0f, 0.0f, 0.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    /* ---- 8 Claps (24..31) ---- */
    drum_init(&r, "909 CLAP", DRUM_MODEL_CLAP);
    dp(&r, 380.0f, 0.0f, 0.02f, 0.42f, 0.0f, 0.44f, 0.92f, 0.68f, 0.26f,
       0.12f, 0.64f, 0.28f, 0.66f, 0.48f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "808 CLAP", DRUM_MODEL_CLAP);
    dp(&r, 340.0f, 0.0f, 0.02f, 0.36f, 0.0f, 0.36f, 0.90f, 0.78f, 0.14f,
       0.12f, 0.56f, 0.32f, 0.62f, 0.44f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "HOUSE CLAP", DRUM_MODEL_CLAP);
    dp(&r, 410.0f, 0.0f, 0.02f, 0.45f, 0.0f, 0.48f, 0.92f, 0.65f, 0.22f,
       0.10f, 0.68f, 0.22f, 0.70f, 0.58f);
    SET_INS(&r, FX_INS_CHORUS, 0.6f, 28.0f, 4.0f, 10.0f, 32.0f, 85.0f, 9500.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "TRAP CLAP", DRUM_MODEL_CLAP);
    dp(&r, 460.0f, 0.0f, 0.02f, 0.52f, 0.0f, 0.58f, 0.92f, 0.55f, 0.24f,
       0.09f, 0.74f, 0.16f, 0.76f, 0.72f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "TECHNO CLAP", DRUM_MODEL_CLAP);
    dp(&r, 360.0f, 0.0f, 0.02f, 0.48f, 0.0f, 0.52f, 0.94f, 0.74f, 0.42f,
       0.12f, 0.60f, 0.24f, 0.64f, 0.54f);
    SET_INS(&r, FX_INS_OVERDRIVE, 30.0f, 0.0f, 0.0f, 8000.0f, 48.0f, 150.0f, 1.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "DUB CLAP", DRUM_MODEL_CLAP);
    dp(&r, 370.0f, 0.0f, 0.02f, 0.40f, 0.0f, 0.42f, 0.90f, 0.66f, 0.20f,
       0.12f, 0.60f, 0.26f, 0.64f, 0.48f);
    SET_INS(&r, FX_INS_SLAP, 165.0f, 58.0f, 48.0f, 4500.0f, 200.0f, 7500.0f, 30.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "LOFI CLAP", DRUM_MODEL_CLAP);
    dp(&r, 320.0f, 0.0f, 0.02f, 0.34f, 0.0f, 0.34f, 0.88f, 0.60f, 0.26f,
       0.12f, 0.38f, 0.24f, 0.48f, 0.50f);
    r.param[DRUM_PARAM_GRIT] = 0.28f;
    SET_INS(&r, FX_INS_BITCRUSH, 7.0f, 34.0f, 12.0f, 0.0f, 55.0f, 6200.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "BIG CLAP", DRUM_MODEL_CLAP);
    dp(&r, 390.0f, 0.0f, 0.02f, 0.58f, 0.0f, 0.46f, 0.94f, 0.90f, 0.28f,
       0.14f, 0.62f, 0.42f, 0.68f, 0.32f);
    r.param[DRUM_PARAM_FLAM] = 0.022f;
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    /* ---- 8 Closed Hats (32..39) ---- */
    drum_init(&r, "909 C-HAT", DRUM_MODEL_C_HAT);
    dp(&r, 420.0f, 0.0f, 0.02f, 0.45f, 0.0f, 0.32f, 0.86f, 0.62f, 0.14f,
       0.06f, 0.78f, 0.065f, 0.82f, 0.76f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "808 C-HAT", DRUM_MODEL_C_HAT);
    dp(&r, 440.0f, 0.0f, 0.02f, 0.32f, 0.0f, 0.22f, 0.82f, 0.72f, 0.08f,
       0.05f, 0.74f, 0.055f, 0.84f, 0.80f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "TRAP TICK", DRUM_MODEL_C_HAT);
    dp(&r, 520.0f, 0.0f, 0.02f, 0.28f, 0.0f, 0.44f, 0.86f, 0.52f, 0.12f,
       0.04f, 0.86f, 0.038f, 0.90f, 0.88f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "HOUSE HAT", DRUM_MODEL_C_HAT);
    dp(&r, 450.0f, 0.0f, 0.02f, 0.38f, 0.0f, 0.34f, 0.86f, 0.58f, 0.12f,
       0.05f, 0.80f, 0.075f, 0.80f, 0.72f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "TECHNO HAT", DRUM_MODEL_C_HAT);
    dp(&r, 390.0f, 0.0f, 0.02f, 0.58f, 0.0f, 0.42f, 0.90f, 0.74f, 0.30f,
       0.06f, 0.76f, 0.070f, 0.78f, 0.72f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "UKG SHAKER", DRUM_MODEL_C_HAT);
    dp(&r, 480.0f, 0.0f, 0.02f, 0.24f, 0.0f, 0.22f, 0.86f, 0.34f, 0.08f,
       0.04f, 0.72f, 0.085f, 0.76f, 0.66f);
    r.param[DRUM_PARAM_ATK] = 0.008f;
    r.param[DRUM_PARAM_HUMAN] = 0.34f;
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "LOFI HAT", DRUM_MODEL_C_HAT);
    dp(&r, 360.0f, 0.0f, 0.02f, 0.42f, 0.0f, 0.26f, 0.82f, 0.52f, 0.20f,
       0.05f, 0.52f, 0.065f, 0.56f, 0.72f);
    r.param[DRUM_PARAM_GRIT] = 0.32f;
    SET_INS(&r, FX_INS_BITCRUSH, 7.0f, 36.0f, 15.0f, 0.0f, 55.0f, 8000.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "MINIMAL TIK", DRUM_MODEL_C_HAT);
    dp(&r, 560.0f, 0.0f, 0.02f, 0.18f, 0.0f, 0.50f, 0.72f, 0.48f, 0.08f,
       0.03f, 0.82f, 0.030f, 0.86f, 0.92f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    /* ---- 6 Open Hats (40..45) ---- */
    drum_init(&r, "909 O-HAT", DRUM_MODEL_O_HAT);
    dp(&r, 420.0f, 0.0f, 0.02f, 0.46f, 0.0f, 0.32f, 0.88f, 0.66f, 0.16f,
       0.20f, 0.78f, 0.46f, 0.82f, 0.42f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "808 O-HAT", DRUM_MODEL_O_HAT);
    dp(&r, 440.0f, 0.0f, 0.02f, 0.32f, 0.0f, 0.22f, 0.84f, 0.74f, 0.10f,
       0.20f, 0.74f, 0.42f, 0.84f, 0.44f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "HOUSE OHAT", DRUM_MODEL_O_HAT);
    dp(&r, 450.0f, 0.0f, 0.02f, 0.38f, 0.0f, 0.34f, 0.88f, 0.60f, 0.14f,
       0.18f, 0.80f, 0.32f, 0.80f, 0.52f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "TECHNO OHAT", DRUM_MODEL_O_HAT);
    dp(&r, 390.0f, 0.0f, 0.02f, 0.62f, 0.0f, 0.40f, 0.90f, 0.78f, 0.32f,
       0.22f, 0.76f, 0.48f, 0.78f, 0.42f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "DNB RIDE", DRUM_MODEL_O_HAT);
    dp(&r, 470.0f, 0.0f, 0.02f, 0.50f, 0.0f, 0.44f, 0.86f, 0.82f, 0.16f,
       0.25f, 0.82f, 0.58f, 0.76f, 0.36f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "DUB OHAT", DRUM_MODEL_O_HAT);
    dp(&r, 430.0f, 0.0f, 0.02f, 0.40f, 0.0f, 0.28f, 0.86f, 0.66f, 0.16f,
       0.20f, 0.74f, 0.36f, 0.78f, 0.46f);
    SET_INS(&r, FX_INS_SLAP, 140.0f, 54.0f, 42.0f, 6500.0f, 400.0f, 10000.0f, 20.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    /* ---- 6 Toms (46..51) ---- */
    drum_init(&r, "808 LOW TOM", DRUM_MODEL_TOM);
    dp(&r, 82.0f, 14.0f, 0.080f, 0.14f, 0.94f, 0.18f, 0.0f, 0.42f, 0.14f,
       0.38f, 0.40f, 0.05f, 0.35f, 0.48f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "808 HI TOM", DRUM_MODEL_TOM);
    dp(&r, 146.0f, 12.0f, 0.065f, 0.16f, 0.94f, 0.22f, 0.0f, 0.45f, 0.14f,
       0.28f, 0.46f, 0.04f, 0.35f, 0.56f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "909 TOM", DRUM_MODEL_TOM);
    dp(&r, 118.0f, 20.0f, 0.075f, 0.32f, 0.92f, 0.38f, 0.12f, 0.58f, 0.24f,
       0.32f, 0.52f, 0.08f, 0.42f, 0.54f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "SYNTHWAVE T", DRUM_MODEL_TOM);
    dp(&r, 110.0f, 24.0f, 0.095f, 0.36f, 0.90f, 0.42f, 0.24f, 0.62f, 0.28f,
       0.42f, 0.56f, 0.22f, 0.58f, 0.38f);
    SET_INS(&r, FX_INS_CHORUS, 0.5f, 34.0f, 6.0f, 12.0f, 38.0f, 85.0f, 8000.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "TECHNO TOM", DRUM_MODEL_TOM);
    dp(&r, 98.0f, 22.0f, 0.070f, 0.42f, 0.94f, 0.40f, 0.08f, 0.64f, 0.38f,
       0.28f, 0.50f, 0.06f, 0.38f, 0.58f);
    SET_INS(&r, FX_INS_OVERDRIVE, 26.0f, 0.0f, 0.0f, 4500.0f, 52.0f, 40.0f, 1.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "AFRO CONGA", DRUM_MODEL_TOM);
    dp(&r, 168.0f, 10.0f, 0.048f, 0.22f, 0.90f, 0.36f, 0.06f, 0.52f, 0.12f,
       0.24f, 0.44f, 0.04f, 0.36f, 0.62f);
    r.param[DRUM_PARAM_FLAM] = 0.012f;
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    /* ---- 6 Rims & Claves (52..57) ---- */
    drum_init(&r, "808 CLAVE", DRUM_MODEL_RIM);
    dp(&r, 640.0f, 4.0f, 0.012f, 0.18f, 0.92f, 0.28f, 0.0f, 0.28f, 0.08f,
       0.065f, 0.62f, 0.02f, 0.50f, 0.86f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "909 RIM", DRUM_MODEL_RIM);
    dp(&r, 420.0f, 10.0f, 0.016f, 0.68f, 0.82f, 0.62f, 0.18f, 0.64f, 0.26f,
       0.08f, 0.68f, 0.04f, 0.60f, 0.82f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "UKG RIM", DRUM_MODEL_RIM);
    dp(&r, 480.0f, 8.0f, 0.014f, 0.54f, 0.84f, 0.56f, 0.12f, 0.52f, 0.18f,
       0.06f, 0.66f, 0.03f, 0.58f, 0.88f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "DUB RIM", DRUM_MODEL_RIM);
    dp(&r, 450.0f, 10.0f, 0.016f, 0.62f, 0.82f, 0.58f, 0.14f, 0.58f, 0.22f,
       0.075f, 0.66f, 0.04f, 0.58f, 0.80f);
    SET_INS(&r, FX_INS_SLAP, 155.0f, 58.0f, 48.0f, 4200.0f, 220.0f, 6500.0f, 25.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "MINIMAL RIM", DRUM_MODEL_RIM);
    dp(&r, 560.0f, 6.0f, 0.012f, 0.34f, 0.86f, 0.44f, 0.04f, 0.38f, 0.12f,
       0.048f, 0.64f, 0.02f, 0.55f, 0.90f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "AFRO WOOD", DRUM_MODEL_RIM);
    dp(&r, 520.0f, 8.0f, 0.014f, 0.26f, 0.88f, 0.38f, 0.04f, 0.34f, 0.10f,
       0.095f, 0.52f, 0.03f, 0.42f, 0.78f);
    SET_INS(&r, FX_INS_RESO, 520.0f, 44.0f, 24.0f, 55.0f, 0.0f, 1.0f, 55.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    /* ---- 6 FM Perc (58..63) ---- */
    drum_init(&r, "TECHNO BONG", DRUM_MODEL_FM_PERC);
    dp(&r, 150.0f, 16.0f, 0.055f, 0.32f, 0.90f, 0.34f, 0.06f, 0.45f, 0.24f,
       0.22f, 0.54f, 0.06f, 0.45f, 0.62f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "808 COWBELL", DRUM_MODEL_FM_PERC);
    dp(&r, 540.0f, 0.0f, 0.020f, 0.58f, 0.88f, 0.32f, 0.0f, 0.32f, 0.16f,
       0.24f, 0.62f, 0.04f, 0.60f, 0.56f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "IDM CLICK", DRUM_MODEL_FM_PERC);
    dp(&r, 680.0f, 24.0f, 0.025f, 0.74f, 0.72f, 0.68f, 0.18f, 0.68f, 0.24f,
       0.065f, 0.78f, 0.03f, 0.70f, 0.88f);
    SET_INS(&r, FX_INS_BITCRUSH, 7.0f, 35.0f, 25.0f, 0.0f, 55.0f, 11000.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "INDUSTRIAL P", DRUM_MODEL_FM_PERC);
    dp(&r, 210.0f, 18.0f, 0.075f, 0.72f, 0.84f, 0.46f, 0.22f, 0.86f, 0.48f,
       0.32f, 0.58f, 0.16f, 0.52f, 0.44f);
    SET_INS(&r, FX_INS_OVERDRIVE, 38.0f, 1.0f, 0.0f, 7500.0f, 55.0f, 90.0f, 1.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "DUB METAL", DRUM_MODEL_FM_PERC);
    dp(&r, 340.0f, 12.0f, 0.045f, 0.62f, 0.82f, 0.42f, 0.14f, 0.66f, 0.20f,
       0.26f, 0.64f, 0.12f, 0.60f, 0.48f);
    SET_INS(&r, FX_INS_SLAP, 150.0f, 58.0f, 46.0f, 4800.0f, 220.0f, 7500.0f, 25.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    drum_init(&r, "PSY ZAP PRC", DRUM_MODEL_FM_PERC);
    dp(&r, 240.0f, 42.0f, 0.090f, 0.44f, 0.88f, 0.50f, 0.08f, 0.62f, 0.24f,
       0.16f, 0.72f, 0.06f, 0.62f, 0.70f);
    SET_INS(&r, FX_INS_PHASER, 1.6f, 58.0f, 45.0f, 900.0f, 42.0f, 1.0f, 110.0f);
    preset_lib_store_factory(PRESET_BANK_DRUM, s++, &r);

    if (s != PRESET_LIB_FACTORY) {
        fprintf(stderr, "DRUM factory count mismatch: %d\n", s);
        exit(1);
    }
}

/* ----------------------------------------------------------- verification - */

static engine_t g_eng;
static fx_t g_fx;
static mod_audio_t g_ma;

static int audit_one_preset(int bank, int slot, int note)
{
    const preset_record_t *r = preset_lib_get(bank, slot);
    engine_config_t ec;
    float left[ENGINE_BLOCK_FRAMES], right[ENGINE_BLOCK_FRAMES];
    double sum2 = 0.0;
    float peak = 0.0f;
    uint32_t total_frames = 0;
    int blk;

    if (!r || !r->used) return -1;

    mod_init(44100.0f, 0x12345u + (uint32_t)slot);
    mod_set_bpm(125.0f);
    mod_track_import(0, &r->mod);

    engine_config_defaults(&ec);
    ec.sample_rate = 44100.0f;
    ec.seed = 0x9E3779B9u + (uint32_t)slot;
    ec.max_voices = 48;
    if (engine_init(&g_eng, &ec) != 0) return -1;

    fx_track_control_init();
    fx_init(&g_fx);
    g_fx.reverb.enabled = 0;
    g_fx.delay.enabled = 0;

    mod_audio_init(&g_ma, &g_eng, &g_fx);
    engine_set_block_hook(&g_eng, mod_audio_block, &g_ma);

    engine_set_type(&g_eng, 0, (int)r->engine);
    if (r->engine == (uint8_t)g_wt_id)
        (void)wt_env_import(0, r->env_ext, PROJ_ENV_BYTES);
    else if (r->engine == (uint8_t)g_fm_id)
        (void)fm_env_import(0, r->env_ext, PROJ_ENV_BYTES);

    for (int i = 0; i < (int)r->param_count && i < ENGINE_MAX_PARAMS; i++)
        engine_param(&g_eng, 0, i, r->param[i]);

    engine_filter_apply(&g_eng, 0, r->filter);
    engine_set_volume(&g_eng, 0, 1.0f);
    engine_flush_params(&g_eng);

    if (r->ins_type != FX_INS_OFF && !r->ins_bypass) {
        if (fx_insert_control_prepare_track(0, r->ins_type, r->ins_p,
                                            FX_INS_PARAM_MAX, 0) != FX_INS_OK) {
            fprintf(stderr, "FAIL [%d:%d %s] ins prepare err (type=%u)\n",
                    bank, slot, r->name, r->ins_type);
            return -1;
        }
        fx_insert_audio_sync(&g_fx);
    }

    mod_note_on(0);
    engine_note_on(&g_eng, 0, note, 0.85f);

    for (blk = 0; blk < 120; blk++) {
        if (blk == 55) {
            mod_note_off(0);
            engine_note_off(&g_eng, 0, note);
        }
        engine_render(&g_eng, left, right, ENGINE_BLOCK_FRAMES);
        if (r->ins_type != FX_INS_OFF && !r->ins_bypass) {
            float mono[FX_BLOCK_FRAMES];

            for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                mono[i] = 0.5f * (left[i] + right[i]);
            fx_insert_process_track(&g_fx.trk_ins[0], mono, FX_BLOCK_FRAMES);
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                left[i] = mono[i];
                right[i] = mono[i];
            }
        }
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            float a = fabsf(left[i]);
            float b = fabsf(right[i]);

            if (!isfinite(left[i]) || !isfinite(right[i])) {
                fprintf(stderr, "FAIL [%d:%d %s] NaN/Inf at blk=%d\n",
                        bank, slot, r->name, blk);
                return -1;
            }
            if (a > peak) peak = a;
            if (b > peak) peak = b;
            sum2 += (double)left[i] * (double)left[i] +
                    (double)right[i] * (double)right[i];
            total_frames += 2u;
        }
    }

    {
        float rms = (float)sqrt(sum2 / (double)total_frames);

        if (peak < 0.015f || rms < 0.002f || peak > 2.5f) {
            fprintf(stderr,
                    "FAIL [%d:%d %s] out of range peak=%.4f rms=%.4f\n",
                    bank, slot, r->name, (double)peak, (double)rms);
            return -1;
        }
    }
    return 0;
}

static int verify_banks(void)
{
    int fails = 0;
    const uint8_t *notes[PRESET_LIB_ENGINES] = { g_wt_notes, g_fm_notes, NULL };

    preset_lib_reset();
    preset_lib_set_fs(&g_disk_fs);
    for (int b = 0; b < PRESET_LIB_ENGINES; b++) {
        if (preset_lib_load_bank(b) != 0) {
            fprintf(stderr, "FAIL: preset_lib_load_bank(%d) failed\n", b);
            return 1;
        }
        for (int s = 0; s < PRESET_LIB_FACTORY; s++) {
            const preset_record_t *r = preset_lib_get(b, s);

            if (!r || !r->used || !(r->flags & PRESET_FLAG_FACTORY) ||
                strlen(r->name) < 2) {
                fprintf(stderr, "FAIL: bad factory record %d:%d\n", b, s);
                fails++;
                continue;
            }
            for (int j = 0; j < s; j++) {
                const preset_record_t *prev = preset_lib_get(b, j);

                if (prev && strcmp(prev->name, r->name) == 0) {
                    fprintf(stderr, "FAIL: duplicate name '%s' at %d:%d,%d\n",
                            r->name, b, j, s);
                    fails++;
                }
            }
            if (audit_one_preset(b, s, notes[b] ? notes[b][s] : NOTE_MID) != 0)
                fails++;
        }
        for (int s = PRESET_LIB_FACTORY; s < PRESET_LIB_SLOTS; s++) {
            if (preset_lib_slot_used(b, s)) {
                fprintf(stderr, "FAIL: user slot %d:%d should be empty\n", b, s);
                fails++;
            }
        }
    }
    return fails;
}

int main(int argc, char **argv)
{
    int do_verify = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--verify") == 0)
            do_verify = 1;
        else if (strcmp(argv[i], "--out-dir") == 0 && i + 1 < argc)
            snprintf(g_out_dir, sizeof g_out_dir, "%s", argv[++i]);
        else {
            fprintf(stderr, "Usage: %s [--out-dir DIR] [--verify]\n", argv[0]);
            return 2;
        }
    }

    (void)mkdir(g_out_dir, 0775);

    g_wt_id = engine_type_find("wavetable");
    g_fm_id = engine_type_find("fm");
    g_dr_id = engine_type_find("drums2");
    if (g_wt_id < 0 || g_fm_id < 0 || g_dr_id < 0) {
        fprintf(stderr, "Missing engine registrations\n");
        return 1;
    }
    /* Confirm FM enum assumptions against live engine parameter table. */
    if (strcmp(engine_param_info(g_fm_id, FMP_ALG)->name, "algorithm") != 0 ||
        strcmp(engine_param_info(g_fm_id, FMP_FEEDBACK)->name, "feedback") != 0 ||
        strcmp(engine_param_info(g_fm_id, FMP_DETUNE4)->name, "detune4") != 0) {
        fprintf(stderr, "FM parameter layout mismatch\n");
        return 1;
    }

    mod_init(44100.0f, 1u);
    preset_lib_reset();
    preset_lib_set_fs(&g_disk_fs);

    build_wt_factory();
    build_fm_factory();
    build_drum_factory();

    for (int b = 0; b < PRESET_LIB_ENGINES; b++) {
        if (preset_lib_save_bank(b) != 0) {
            fprintf(stderr, "Failed to write %s/%s\n", g_out_dir,
                    preset_lib_bank_path(b));
            return 1;
        }
        printf("wrote %s/%s (64 factory + 64 user slots)\n",
               g_out_dir, preset_lib_bank_path(b));
    }

    if (do_verify) {
        int fails = verify_banks();

        if (fails != 0) {
            fprintf(stderr, "factory preset audit: %d failure(s)\n", fails);
            return 1;
        }
        printf("factory preset audit: 192 presets (64 WT + 64 FM + 64 DRUM) verified clean\n");
    }
    return 0;
}
