#include "fx/fx_params.h"
#include <string.h>

static const char *const pre_names[] = { "post", "pre" };
static const char *const on_off_names[] = { "off", "on" };
static const char *const liq_scale_names[] = { "minor", "major", "dorian", "pent-m", "lydian", "phryg" };
static const char *const liq_chord_names[] = { "off", "tri", "7th", "9th", "5th" };
static const char *const sha_material_names[] = { "glass", "ceram", "metal", "wood", "rock" };
static const char *const sha_preset_names[] = { "glint", "drums", "cryst", "chime", "marim", "rockf", "debris" };
static const char *const sha_scale_names[] = { "min-p", "maj-p", "oct", "chord", "track" };
static const char *const reso_chord_names[] = { "uni", "5th", "min", "maj", "sus4" };
static const char *const det_names[] = { "peak", "rms" };
static const char *const duck_mode_names[] = { "comp", "duck" };
static const char *const sc_names[] = { "none", "trk", "trig" };
static const char *const pp_names[] = { "mono", "ping" };
static const char *const curve_names[] = { "soft", "hard", "tube", "rect" };
static const char *const shape_names[] = { "sin", "tri", "sqr" };
static const char *const stages_names[] = { "2", "4", "6" };
static const char *const fs_mode_names[] = { "up", "dn", "both" };
static const char *const rect_names[] = { "half", "full", "asym" };

static const char *const ins_type_names[FX_INS_COUNT] = {
    "off", "reso", "slap", "liquid", "shatter",
    "chorus", "wfold", "bcrush", "odrive", "phaser", "ringmod", "fshift",
    "formant", "melt", "dropout", "rectify"
};

static const char *const sync_div_names[] = {
    "free", "1/32", "1/16T", "1/16", "1/16D", "1/8T", "1/8", "1/8D",
    "1/4T", "1/4", "1/4D", "1/2T", "1/2", "1/2D", "1/1"
};

typedef struct {
    const char *name;
    const char *short_name;
    const char *unit;
    float min, max, def;
    uint8_t curve;
    uint8_t flags;
    uint8_t enum_count;
    const char *const *enum_names;
} fx_desc_entry_t;

#define FXF (PARAM_LOCKABLE | PARAM_AUTOMATABLE)
#define FXFM (PARAM_LOCKABLE | PARAM_AUTOMATABLE | PARAM_MODULATABLE)
#define FXA PARAM_AUTOMATABLE

static const fx_desc_entry_t trk_params[FX_PARAM_TRK_COUNT] = {
    [FX_PARAM_TRK_SEND_A]       = { "send a", "sndA", "%", 0.0f, 100.0f, 0.0f,
                                    PARAM_CURVE_LIN, FXFM, 0, NULL },
    [FX_PARAM_TRK_SEND_B]       = { "send b", "sndB", "%", 0.0f, 100.0f, 0.0f,
                                    PARAM_CURVE_LIN, FXFM, 0, NULL },
    [FX_PARAM_TRK_SEND_A_PRE]   = { "sndA pre", "preA", NULL, 0.0f, 1.0f, 0.0f,
                                    PARAM_CURVE_ENUM, FXF, 2, pre_names },
    [FX_PARAM_TRK_SEND_B_PRE]   = { "sndB pre", "preB", NULL, 0.0f, 1.0f, 0.0f,
                                    PARAM_CURVE_ENUM, FXF, 2, pre_names },
    [FX_PARAM_TRK_DUCK_ON]      = { "duck on", "dOn", NULL, 0.0f, 1.0f, 0.0f,
                                    PARAM_CURVE_ENUM, FXF, 2, on_off_names },
    [FX_PARAM_TRK_DUCK_SRC]     = { "duck src", "dSrc", NULL, 0.0f, 15.0f, 0.0f,
                                    PARAM_CURVE_INT, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_DEPTH]   = { "depth", "dep", NULL, 0.0f, 1.0f, 0.5f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_REL]     = { "release", "rel", "ms", 10.0f, 1000.0f, 150.0f,
                                    PARAM_CURVE_EXP, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_THRESH]  = { "thresh", "thr", "dB", -48.0f, 0.0f, -18.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_RATIO]   = { "ratio", "rat", ":1", 1.0f, 20.0f, 4.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_ATTACK]  = { "attack", "att", "ms", 1.0f, 100.0f, 10.0f,
                                    PARAM_CURVE_EXP, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_KNEE]    = { "knee", "knee", "dB", 0.0f, 18.0f, 6.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_DETECTOR]= { "detector", "det", NULL, 0.0f, 1.0f, 0.0f,
                                    PARAM_CURVE_ENUM, FXF, 2, det_names },
    [FX_PARAM_TRK_DUCK_HOLD]    = { "hold", "hold", "ms", 0.0f, 200.0f, 0.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_MODE]    = { "mode", "mode", NULL, 0.0f, 1.0f, 1.0f,
                                    PARAM_CURVE_ENUM, FXF, 2, duck_mode_names },
    [FX_PARAM_TRK_DUCK_SC_SOURCE]={ "sc source", "scSrc", NULL, 0.0f, 2.0f, 0.0f,
                                    PARAM_CURVE_ENUM, FXF, 3, sc_names },
    [FX_PARAM_TRK_DUCK_SC_TRACK] = { "sc track", "scTrk", NULL, 0.0f, 15.0f, 0.0f,
                                    PARAM_CURVE_INT, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_SC_HPF]  = { "sc hpf", "scHpf", "Hz", 20.0f, 2000.0f, 80.0f,
                                    PARAM_CURVE_EXP, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_SC_LPF]  = { "sc lpf", "scLpf", "Hz", 500.0f, 18000.0f, 18000.0f,
                                    PARAM_CURVE_EXP, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_MAKEUP]  = { "makeup", "mak", "dB", 0.0f, 24.0f, 0.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_DUCK_MIX]     = { "duck mix", "dMix", "%", 0.0f, 100.0f, 100.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_TYPE]     = { "insert", "ins", NULL, 0.0f, (float)(FX_INS_COUNT - 1), 0.0f,
                                    PARAM_CURVE_ENUM, PARAM_STRUCTURAL, FX_INS_COUNT, ins_type_names },
    [FX_PARAM_TRK_INS_BYPASS]   = { "bypass", "byp", NULL, 0.0f, 1.0f, 0.0f,
                                    PARAM_CURVE_ENUM, FXF, 2, on_off_names },
    [FX_PARAM_TRK_INS_P1]       = { "param 1", "p1", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXFM, 0, NULL },
    [FX_PARAM_TRK_INS_P2]       = { "param 2", "p2", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXFM, 0, NULL },
    [FX_PARAM_TRK_INS_P3]       = { "param 3", "p3", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXFM, 0, NULL },
    [FX_PARAM_TRK_INS_P4]       = { "param 4", "p4", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_P5]       = { "param 5", "p5", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_P6]       = { "param 6", "p6", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_P7]       = { "param 7", "p7", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_P8]       = { "param 8", "p8", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_P9]       = { "param 9", "p9", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_P10]      = { "param 10", "p10", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_P11]      = { "param 11", "p11", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_P12]      = { "param 12", "p12", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_P13]      = { "param 13", "p13", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_P14]      = { "param 14", "p14", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
    [FX_PARAM_TRK_INS_P15]      = { "param 15", "p15", "%", 0.0f, 100.0f, 50.0f,
                                    PARAM_CURVE_LIN, FXF, 0, NULL },
};

/* Per-insert populated dial entries, flattened into one dense array (107 vs
 * 16x15 = 240 slots, saving ~4.2 KB of flash rodata).  Each insert type
 * indexes a contiguous range [ins_p_off[t], ins_p_off[t + 1]) for p_idx
 * 0..count-1; any p_idx >= count is an unpopulated dimmed "-" tile. */
static const fx_desc_entry_t ins_p_entries[] = {
    /* FX_INS_RESO (7: 0..6) */
    { "pitch", "ptc", "Hz", 50.0f, 2000.0f, 220.0f, PARAM_CURVE_EXP, FXFM, 0, NULL },
    { "decay", "dec", "%", 0.0f, 98.0f, 70.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "mix", "mix", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "damp", "dmp", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "freeze", "frz", NULL, 0.0f, 1.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 2, on_off_names },
    { "chord", "chd", NULL, 0.0f, 4.0f, 1.0f, PARAM_CURVE_ENUM, FXF, 5, reso_chord_names },
    { "bright", "brt", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    /* FX_INS_SLAP (7: 7..13) */
    { "time", "tim", "ms", 5.0f, 180.0f, 80.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    { "fback", "fb", "%", 0.0f, 85.0f, 25.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "mix", "mix", "%", 0.0f, 100.0f, 40.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "tone", "tone", "Hz", 300.0f, 18000.0f, 12000.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    { "low cut", "lcut", "Hz", 20.0f, 1500.0f, 20.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    { "high cut", "hcut", "Hz", 1200.0f, 18000.0f, 18000.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    { "sat", "sat", "%", 0.0f, 100.0f, 0.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    /* FX_INS_LIQUID (12: 14..25) */
    { "depth", "dep", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "rate", "rat", "%", 0.0f, 100.0f, 40.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "mix", "mix", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "root", "root", NULL, 0.0f, 127.0f, 60.0f, PARAM_CURVE_INT, FXF, 0, NULL },
    { "pitch lk", "lock", NULL, 0.0f, 1.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 2, on_off_names },
    { "width", "wid", "%", 0.0f, 100.0f, 0.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "spray", "spr", "%", 0.0f, 100.0f, 25.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "scale", "scl", NULL, 0.0f, 5.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 6, liq_scale_names },
    { "chord", "chd", NULL, 0.0f, 4.0f, 1.0f, PARAM_CURVE_ENUM, FXF, 5, liq_chord_names },
    { "grain", "grn", "ms", 15.0f, 350.0f, 95.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    { "damping", "dmp", "%", 0.0f, 100.0f, 40.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "freeze", "frz", NULL, 0.0f, 1.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 2, on_off_names },
    /* FX_INS_SHATTER (12: 26..37) */
    { "density", "den", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "decay", "dec", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "mix", "mix", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "root", "root", NULL, 0.0f, 127.0f, 60.0f, PARAM_CURVE_INT, FXF, 0, NULL },
    { "impact", "imp", "%", 0.0f, 100.0f, 35.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "shards", "shrd", NULL, 1.0f, 8.0f, 8.0f, PARAM_CURVE_INT, FXF, 0, NULL },
    { "scatter", "sct", "%", 0.0f, 100.0f, 25.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "bright", "brt", "%", 0.0f, 100.0f, 35.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "freeze", "frz", NULL, 0.0f, 1.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 2, on_off_names },
    { "material", "mat", NULL, 0.0f, 4.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 5, sha_material_names },
    { "preset", "pre", NULL, 0.0f, 6.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 7, sha_preset_names },
    { "scale", "scl", NULL, 0.0f, 4.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 5, sha_scale_names },
    /* FX_INS_CHORUS (7: 38..44) */
    { "rate", "rate", "Hz", 0.05f, 5.0f, 0.6f, PARAM_CURVE_EXP, FXFM, 0, NULL },
    { "depth", "dep", "%", 0.0f, 100.0f, 40.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "delay", "dly", "ms", 1.0f, 20.0f, 8.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    { "fdbk", "fb", "%", 0.0f, 70.0f, 20.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "dry/wet", "mix", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "width", "wid", "%", 0.0f, 100.0f, 60.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "tone", "tone", "Hz", 300.0f, 18000.0f, 9000.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    /* FX_INS_WAVEFOLD (6: 45..50) */
    { "fold", "fld", "%", 0.0f, 100.0f, 40.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "symmetry", "sym", "%", -100.0f, 100.0f, 0.0f, PARAM_CURVE_BIPOLAR, FXF, 0, NULL },
    { "pre-drive", "drv", "%", 0.0f, 100.0f, 30.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "stages", "stg", NULL, 1.0f, 4.0f, 2.0f, PARAM_CURVE_INT, FXF, 0, NULL },
    { "dry/wet", "mix", "%", 0.0f, 100.0f, 100.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "post-lpf", "lpf", "Hz", 200.0f, 18000.0f, 12000.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    /* FX_INS_BITCRUSH (6: 51..56) */
    { "bits", "bit", "bit", 1.0f, 16.0f, 8.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "downsmp", "ds", "%", 0.0f, 100.0f, 35.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "jitter", "jit", "%", 0.0f, 50.0f, 0.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "noise", "noi", "%", 0.0f, 100.0f, 0.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "dry/wet", "mix", "%", 0.0f, 100.0f, 100.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "post-lpf", "lpf", "Hz", 200.0f, 18000.0f, 12000.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    /* FX_INS_OVERDRIVE (7: 57..63) */
    { "drive", "drv", "%", 0.0f, 100.0f, 40.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "curve", "crv", NULL, 0.0f, 3.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 4, curve_names },
    { "bias", "bias", "%", -40.0f, 40.0f, 0.0f, PARAM_CURVE_BIPOLAR, FXF, 0, NULL },
    { "tone", "tone", "Hz", 200.0f, 18000.0f, 7000.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    { "dry/wet", "mix", "%", 0.0f, 100.0f, 100.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "low cut", "hpf", "Hz", 20.0f, 1000.0f, 60.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    { "out gain", "gain", "dB", -12.0f, 24.0f, 0.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    /* FX_INS_PHASER (7: 64..70) */
    { "rate", "rate", "Hz", 0.05f, 5.0f, 0.5f, PARAM_CURVE_EXP, FXFM, 0, NULL },
    { "depth", "dep", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "feedback", "fb", "%", -85.0f, 85.0f, 40.0f, PARAM_CURVE_BIPOLAR, FXF, 0, NULL },
    { "center hz", "ctr", "Hz", 100.0f, 4000.0f, 600.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    { "dry/wet", "mix", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "stages", "stg", NULL, 0.0f, 2.0f, 1.0f, PARAM_CURVE_ENUM, FXF, 3, stages_names },
    { "stereo", "st", "deg", 0.0f, 180.0f, 90.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    /* FX_INS_RINGMOD (6: 71..76) */
    { "freq", "frq", "Hz", 10.0f, 5000.0f, 440.0f, PARAM_CURVE_EXP, FXFM, 0, NULL },
    { "shape", "shp", NULL, 0.0f, 2.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 3, shape_names },
    { "env>freq", "env", "%", 0.0f, 100.0f, 0.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "sub", "sub", "%", 0.0f, 100.0f, 0.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "dry/wet", "mix", "%", 0.0f, 100.0f, 100.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "tone", "tone", "Hz", 200.0f, 18000.0f, 9000.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    /* FX_INS_FREQSHIFT (6: 77..82) */
    { "shift hz", "shft", "Hz", -2000.0f, 2000.0f, 50.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "fine", "fine", "Hz", -500.0f, 500.0f, 0.0f, PARAM_CURVE_BIPOLAR, FXF, 0, NULL },
    { "feedback", "fb", "%", -92.0f, 92.0f, 0.0f, PARAM_CURVE_BIPOLAR, FXF, 0, NULL },
    { "mode", "mode", NULL, 0.0f, 2.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 3, fs_mode_names },
    { "dry/wet", "mix", "%", 0.0f, 100.0f, 100.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "l/r spread", "spr", "%", 0.0f, 100.0f, 0.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    /* FX_INS_FORMANT (6: 83..88) */
    { "vowel", "vwl", NULL, 0.0f, 4.0f, 0.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "shift", "shft", "%", 50.0f, 200.0f, 100.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "resonance", "res", "%", 0.0f, 100.0f, 60.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "env>vowel", "env", "%", 0.0f, 100.0f, 0.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "dry/wet", "mix", "%", 0.0f, 100.0f, 100.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "drive", "drv", "%", 0.0f, 100.0f, 20.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    /* FX_INS_MELT (6: 89..94) */
    { "rise slew", "rise", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "fall slew", "fall", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "bias", "bias", "%", -50.0f, 50.0f, 0.0f, PARAM_CURVE_BIPOLAR, FXF, 0, NULL },
    { "pre-gain", "gain", "%", 0.0f, 100.0f, 20.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "dry/wet", "mix", "%", 0.0f, 100.0f, 100.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "post-hpf", "hpf", "Hz", 20.0f, 2000.0f, 120.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    /* FX_INS_DROPOUT (6: 95..100) */
    { "drop rate", "rate", "Hz", 0.0f, 20.0f, 4.0f, PARAM_CURVE_LIN, FXFM, 0, NULL },
    { "drop len", "len", "ms", 5.0f, 250.0f, 60.0f, PARAM_CURVE_EXP, FXFM, 0, NULL },
    { "depth", "dep", "%", 0.0f, 100.0f, 70.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "crackle", "crk", "%", 0.0f, 100.0f, 20.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "dry/wet", "mix", "%", 0.0f, 100.0f, 100.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "muffle", "muf", "%", 0.0f, 100.0f, 50.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    /* FX_INS_RECTIFIER (6: 101..106) */
    { "mode", "mode", NULL, 0.0f, 2.0f, 0.0f, PARAM_CURVE_ENUM, FXF, 3, rect_names },
    { "sub oct", "sub", "%", 0.0f, 100.0f, 0.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "bias", "bias", "%", -50.0f, 50.0f, 0.0f, PARAM_CURVE_BIPOLAR, FXF, 0, NULL },
    { "tone", "tone", "Hz", 200.0f, 18000.0f, 8000.0f, PARAM_CURVE_EXP, FXF, 0, NULL },
    { "dry/wet", "mix", "%", 0.0f, 100.0f, 100.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
    { "gate", "gate", "dB", -60.0f, 0.0f, -60.0f, PARAM_CURVE_LIN, FXF, 0, NULL },
};

static const uint8_t ins_p_off[FX_INS_COUNT + 1] = {
    [FX_INS_OFF]       = 0,
    [FX_INS_RESO]      = 0,
    [FX_INS_SLAP]      = 7,
    [FX_INS_LIQUID]    = 14,
    [FX_INS_SHATTER]   = 26,
    [FX_INS_CHORUS]    = 38,
    [FX_INS_WAVEFOLD]  = 45,
    [FX_INS_BITCRUSH]  = 51,
    [FX_INS_OVERDRIVE] = 57,
    [FX_INS_PHASER]    = 64,
    [FX_INS_RINGMOD]   = 71,
    [FX_INS_FREQSHIFT] = 77,
    [FX_INS_FORMANT]   = 83,
    [FX_INS_MELT]      = 89,
    [FX_INS_DROPOUT]   = 95,
    [FX_INS_RECTIFIER] = 101,
    [FX_INS_COUNT]     = 107,
};
_Static_assert(sizeof(ins_p_entries) / sizeof(ins_p_entries[0]) == 107,
               "ins_p_off sentinel must match ins_p_entries length");

static const fx_desc_entry_t glob_params[FX_PARAM_GLOB_COUNT] = {
    /* Reverb: Send A, 8-line tank (board of 9 parameters). */
    [FX_PARAM_GLOB_REV_PREDELAY]  = { "rev pre", "pre", "ms", 0.0f, 150.0f, 20.0f,
                                      PARAM_CURVE_LIN, FXA, 0, NULL },
    [FX_PARAM_GLOB_REV_DECAY]     = { "rev decay", "dec", "s", 0.1f, 20.0f, 2.0f,
                                      PARAM_CURVE_EXP, FXA, 0, NULL },
    [FX_PARAM_GLOB_REV_DAMP]      = { "rev damp", "dmp", "Hz", 500.0f, 18000.0f, 6000.0f,
                                      PARAM_CURVE_EXP, FXA, 0, NULL },
    [FX_PARAM_GLOB_REV_SIZE]      = { "rev size", "siz", "%", 50.0f, 150.0f, 100.0f,
                                      PARAM_CURVE_LIN, FXA, 0, NULL },
    [FX_PARAM_GLOB_REV_MOD_DEPTH] = { "rev depth", "mod", "%", 0.0f, 100.0f, 30.0f,
                                      PARAM_CURVE_LIN, FXA, 0, NULL },
    [FX_PARAM_GLOB_REV_MOD_RATE]  = { "rev rate", "rate", "Hz", 0.05f, 5.0f, 1.0f,
                                      PARAM_CURVE_LIN, FXA, 0, NULL },
    [FX_PARAM_GLOB_REV_WIDTH]     = { "rev width", "wid", "%", 0.0f, 100.0f, 100.0f,
                                      PARAM_CURVE_LIN, FXA, 0, NULL },
    [FX_PARAM_GLOB_REV_LOWCUT]    = { "rev locut", "cut", "Hz", 20.0f, 800.0f, 80.0f,
                                      PARAM_CURVE_EXP, FXA, 0, NULL },
    [FX_PARAM_GLOB_REV_MIX]       = { "rev mix", "rMix", "%", 0.0f, 100.0f, 30.0f,
                                      PARAM_CURVE_LIN, FXA, 0, NULL },

    /* Delay: Send B (board of 9 parameters). */
    [FX_PARAM_GLOB_DEL_TIME]      = { "del time", "time", "ms", 1.0f, 2000.0f, 375.0f,
                                      PARAM_CURVE_EXP, FXA, 0, NULL },
    [FX_PARAM_GLOB_DEL_SYNC]      = { "del sync", "sync", NULL, 0.0f, 14.0f, 7.0f,
                                      PARAM_CURVE_ENUM, FXA, 15, sync_div_names },
    [FX_PARAM_GLOB_DEL_FEEDBACK]  = { "del fback", "fb", "%", 0.0f, 110.0f, 40.0f,
                                      PARAM_CURVE_LIN, FXA, 0, NULL },
    [FX_PARAM_GLOB_DEL_HPF]       = { "del hpf", "hpf", "Hz", 20.0f, 2500.0f, 100.0f,
                                      PARAM_CURVE_EXP, FXA, 0, NULL },
    [FX_PARAM_GLOB_DEL_LPF]       = { "del lpf", "lpf", "Hz", 800.0f, 20000.0f, 8000.0f,
                                      PARAM_CURVE_EXP, FXA, 0, NULL },
    [FX_PARAM_GLOB_DEL_SAT]       = { "del sat", "sat", "%", 0.0f, 100.0f, 20.0f,
                                      PARAM_CURVE_LIN, FXA, 0, NULL },
    [FX_PARAM_GLOB_DEL_WOW]       = { "del wow", "wow", "%", 0.0f, 100.0f, 10.0f,
                                      PARAM_CURVE_LIN, FXA, 0, NULL },
    [FX_PARAM_GLOB_DEL_PINGPONG]  = { "del ping", "png", NULL, 0.0f, 1.0f, 1.0f,
                                      PARAM_CURVE_ENUM, FXA, 2, pp_names },

    /* Reverb return ducker (W-15). */
    [FX_PARAM_GLOB_REV_DUCK_ON]    = { "rev duck", "rdk", NULL, 0.0f, 1.0f, 0.0f,
                                       PARAM_CURVE_ENUM, FXA, 2, on_off_names },
    [FX_PARAM_GLOB_REV_DUCK_TRACK] = { "duck trk", "rdt", NULL, 0.0f, 15.0f, 0.0f,
                                       PARAM_CURVE_INT, FXA, 0, NULL },
    [FX_PARAM_GLOB_REV_DUCK_DEPTH] = { "duck amt", "rda", "%", 0.0f, 100.0f, 80.0f,
                                       PARAM_CURVE_LIN, FXA, 0, NULL },
    [FX_PARAM_GLOB_REV_DUCK_REL]   = { "duck rel", "rdr", "ms", 20.0f, 1000.0f, 220.0f,
                                       PARAM_CURVE_EXP, FXA, 0, NULL },
    [FX_PARAM_GLOB_DEL_MIX]       = { "del mix", "dMix", "%", 0.0f, 100.0f, 30.0f,
                                      PARAM_CURVE_LIN, FXA, 0, NULL },
};

static void fill_desc(param_addr_t addr, const fx_desc_entry_t *e,
                      param_desc_t *out)
{
    out->addr = addr;
    out->name = e->name;
    out->short_name = e->short_name;
    out->unit = e->unit;
    out->min = e->min;
    out->max = e->max;
    out->def = e->def;
    out->curve = e->curve;
    out->flags = e->flags;
    out->enum_count = e->enum_count;
    out->enum_names = e->enum_names;
}

int fx_param_desc(param_addr_t addr, param_desc_t *out)
{
    if (!out || param_domain(addr) != PARAM_DOMAIN_FX) {
        return -1;
    }
    int scope = param_scope(addr);
    int idx = param_index(addr);

    const fx_desc_entry_t *e = NULL;

    if (scope < 16) {
        /* Track scope 0..15 */
        if (idx < 0 || idx >= FX_PARAM_TRK_COUNT) {
            return -1;
        }
        e = &trk_params[idx];
    } else if (scope == PARAM_SCOPE_GLOBAL) {
        /* Global scope 16 */
        if (idx < 0 || idx >= FX_PARAM_GLOB_COUNT) {
            return -1;
        }
        e = &glob_params[idx];
    } else {
        return -1;
    }

    fill_desc(addr, e, out);
    return 0;
}

int fx_ins_param_desc(int ins_type, int p_idx, param_desc_t *out)
{
    uint8_t base, count;

    if (!out || ins_type < 0 || ins_type >= FX_INS_COUNT ||
        p_idx < 0 || p_idx >= FX_INS_PARAM_MAX) {
        return -1;
    }
    base = ins_p_off[ins_type];
    count = (uint8_t)(ins_p_off[ins_type + 1] - base);
    if (p_idx >= (int)count) {
        return -1;      /* unpopulated: a dimmed "-" tile */
    }
    fill_desc(param_make(0, PARAM_DOMAIN_FX, FX_PARAM_TRK_INS_P1 + p_idx),
              &ins_p_entries[base + p_idx], out);
    return 0;
}

int fx_ins_param_mapped(int ins_type, int p_idx)
{
    param_desc_t d;

    return fx_ins_param_desc(ins_type, p_idx, &d) == 0;
}

int fx_param_count(void)
{
    return 16 * FX_PARAM_TRK_COUNT + FX_PARAM_GLOB_COUNT;
}
