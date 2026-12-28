#include "ui_fxpage.h"
#include "ui_knobs.h"
#include "ui_shift.h"

#include "rt/fastmath.h"
#include "ui/ui_fmt.h"
#include "ui/bt/bt_common.h"

#include <string.h>

#if defined(__arm__)
#define UI_SDRAM_STATE __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define UI_SDRAM_STATE
#endif

/* FX section: the 2-level carousel and direct 3x5 dial boards from
 * the FX section design.  Four fonts only (BT_72 / BT_40 / BT_18 /
 * BT_9, addressed by the legacy aliases that map onto them); red is used
 * only for the active tile, the loaded insert, an exhausted pool, bypass
 * and negative polarity.  Nothing here writes live DSP state: every edit
 * is a ui_fx_cmd_t to the frame's sink.
 */

#define SLOT_COUNT 15
#define FX_EMPTY "\xe2\x80\x94"     /* U+2014 em dash */

enum {
    P_FLOAT = 0,
    P_INT,
    P_ENUM
};

enum {
    U_NONE = 0,
    U_PCT,
    U_HZ,
    U_MS,
    U_DB,
    U_RATIO,
    U_NOTE,
    U_CENTS,
    U_X,
    U_STG,
    U_BITS,
    U_MULT,
    U_DIV,
    U_DELAY_TIME,
    U_TRK
};

typedef struct {
    const char *label;
    float def;
    union {
        struct {
            float min;
            float max;
        } r;
        const char *const *names;
    } u;
    uint8_t type;
    uint8_t unit;
    uint8_t n_names;
} param_t;

static float param_min(const param_t *p)
{
    return p->type == P_ENUM ? 0.0f : p->u.r.min;
}

static float param_max(const param_t *p)
{
    return p->type == P_ENUM ? (float)((int)p->n_names - 1) : p->u.r.max;
}

#define ENT_PCT(lbl, df) \
    { lbl, df, { .r = { 0.0f, 100.0f } }, P_FLOAT, U_PCT, 0 }
#define ENT_HZ(lbl, mn, mx, df) \
    { lbl, df, { .r = { mn, mx } }, P_FLOAT, U_HZ, 0 }
#define ENT_MS(lbl, mn, mx, df) \
    { lbl, df, { .r = { mn, mx } }, P_FLOAT, U_MS, 0 }
#define ENT_DB(lbl, mn, mx, df) \
    { lbl, df, { .r = { mn, mx } }, P_FLOAT, U_DB, 0 }
#define ENT_RATIO(lbl, mn, mx, df) \
    { lbl, df, { .r = { mn, mx } }, P_FLOAT, U_RATIO, 0 }
#define ENT_ENUM(lbl, nms, df) \
    { lbl, df, { .names = nms }, P_ENUM, U_NONE, \
      (uint8_t)(sizeof(nms) / sizeof((nms)[0])) }
#define ENT_UNIT(lbl, unit, mn, mx, df) \
    { lbl, df, { .r = { mn, mx } }, P_FLOAT, unit, 0 }

static const char *const det_names[] = { "PEAK", "RMS" };
static const char *const duck_mode_names[] = { "COMP", "DUCK" };
static const char *const on_off_names[] = { "OFF", "ON" };
static const char *const sc_src_names[] = { "NONE", "TRK", "TRIG" };
static const char *const chord_names[] = { "UNI", "5TH", "MIN", "MAJ", "SUS4" };
static const char *const scale_names[] = {
    "MINOR", "MAJOR", "DORIAN", "PENT-M", "LYDIAN", "PHRYG"
};
static const char *const liquid_chord_names[] = {
    "OFF", "TRI", "7TH", "9TH", "5TH"
};
static const char *const lock_names[] = { "FREE", "LOCK" };
static const char *const on_hold_names[] = { "OFF", "HOLD" };
static const char *const material_names[] = {
    "GLASS", "CERAM", "METAL", "WOOD", "ROCK"
};
static const char *const shatter_preset_names[] = {
    "GLINT", "DRUMS", "CRYST", "CHIME", "MARIM", "ROCKF", "DEBRIS"
};
static const char *const shatter_scale_names[] = {
    "MIN-P", "MAJ-P", "OCT", "CHORD", "TRACK"
};
static const char *const curve_names[] = { "SOFT", "HARD", "TUBE", "RECT" };
static const char *const shape_names[] = { "SINE", "TRI", "SQR" };
static const char *const freq_mode_names[] = { "UP", "DOWN", "BOTH" };
static const char *const vowel_names[] = { "A", "E", "I", "O", "U" };
static const char *const rect_mode_names[] = { "HALF", "FULL", "ASYM" };
static const char *const time_mode_names[] = { "MS", "TEMPO" };
static const char *const ping_names[] = { "MONO", "PING" };
static const char *const phaser_stage_names[] = { "2 STG", "4 STG", "6 STG" };
static const char *const time_div_names[] = {
    "1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4T", "1/4", "1/2"
};

/* Packed 1D board table (only populated slots) indexed by s_board_off[]. */
static const param_t s_board_params[] = {
    /* UI_FX_BOARD_DUCKER (15) */
    ENT_DB("THRESH", -48.0f, 0.0f, -18.0f),
    ENT_RATIO("RATIO", 1.0f, 20.0f, 4.0f),
    ENT_MS("ATTACK", 1.0f, 100.0f, 10.0f),
    ENT_MS("RELEASE", 10.0f, 500.0f, 120.0f),
    ENT_PCT("DRY/WET", 100.0f),
    ENT_DB("KNEE", 0.0f, 18.0f, 6.0f),
    ENT_ENUM("DETECT", det_names, 0.0f),
    ENT_MS("HOLD", 0.0f, 200.0f, 15.0f),
    ENT_ENUM("MODE", duck_mode_names, 1.0f),
    ENT_DB("MAKEUP", 0.0f, 24.0f, 0.0f),
    ENT_ENUM("SC SRC", sc_src_names, 1.0f),
    ENT_UNIT("SC TRK", U_TRK, 1.0f, 16.0f, 1.0f),
    ENT_HZ("SC HPF", 20.0f, 2000.0f, 120.0f),
    ENT_HZ("SC LPF", 500.0f, 18000.0f, 8000.0f),
    ENT_ENUM("ON", on_off_names, 0.0f),
    /* UI_FX_BOARD_REVERB (13) */
    ENT_MS("PRE-DLY", 0.0f, 150.0f, 24.0f),
    ENT_PCT("SIZE", 68.0f),
    ENT_PCT("DECAY", 72.0f),
    ENT_PCT("DAMP", 42.0f),
    ENT_PCT("DRY/WET", 100.0f),
    ENT_HZ("MOD RATE", 0.05f, 5.0f, 1.4f),
    ENT_PCT("MOD DEPTH", 35.0f),
    ENT_HZ("LOW CUT", 20.0f, 800.0f, 110.0f),
    ENT_PCT("WIDTH", 85.0f),
    ENT_ENUM("DUCK", on_off_names, 0.0f),
    ENT_UNIT("DUCK TRK", U_TRK, 1.0f, 16.0f, 1.0f),
    ENT_PCT("DUCK AMT", 80.0f),
    ENT_MS("DUCK REL", 20.0f, 1000.0f, 220.0f),
    /* UI_FX_BOARD_DELAY (9) */
    ENT_UNIT("TIME", U_DELAY_TIME, 0.0f, 100.0f, 40.0f),
    ENT_ENUM("TIME MODE", time_mode_names, 1.0f),
    ENT_PCT("FDBK", 52.0f),
    ENT_ENUM("PING", ping_names, 1.0f),
    ENT_PCT("DRY/WET", 100.0f),
    ENT_HZ("IN HPF", 20.0f, 2500.0f, 180.0f),
    ENT_HZ("IN LPF", 800.0f, 18000.0f, 6200.0f),
    ENT_PCT("WOW", 28.0f),
    ENT_PCT("SAT", 25.0f),
    /* UI_FX_BOARD_SLAP (7) */
    ENT_MS("TIME", 10.0f, 180.0f, 68.0f),   /* DSP clamps at 180 ms */
    ENT_PCT("FDBK", 28.0f),
    ENT_PCT("TONE", 65.0f),
    ENT_HZ("LOW CUT", 20.0f, 1500.0f, 140.0f),
    ENT_PCT("DRY/WET", 42.0f),
    ENT_HZ("HIGH CUT", 1200.0f, 18000.0f, 7200.0f),
    ENT_PCT("SAT", 20.0f),
    /* UI_FX_BOARD_RESONATOR (8) */
    ENT_UNIT("PITCH", U_NOTE, 36.0f, 84.0f, 60.0f),
    ENT_UNIT("FINE", U_CENTS, -50.0f, 50.0f, 0.0f),
    ENT_PCT("DECAY", 62.0f),
    ENT_PCT("DAMP", 35.0f),
    ENT_PCT("DRY/WET", 48.0f),
    ENT_ENUM("CHORD", chord_names, 1.0f),
    ENT_PCT("BRIGHT", 68.0f),
    ENT_ENUM("FREEZE", on_hold_names, 0.0f),
    /* UI_FX_BOARD_CHORUS (7) */
    ENT_HZ("RATE", 0.05f, 5.0f, 1.1f),
    ENT_PCT("DEPTH", 48.0f),
    ENT_MS("DELAY", 2.0f, 20.0f, 9.0f),
    ENT_PCT("FDBK", 18.0f),
    ENT_PCT("DRY/WET", 45.0f),
    ENT_PCT("WIDTH", 85.0f),
    ENT_PCT("TONE", 70.0f),
    /* UI_FX_BOARD_LIQUID (11) */
    ENT_UNIT("ROOT", U_NOTE, 36.0f, 72.0f, 48.0f),
    ENT_ENUM("SCALE", scale_names, 0.0f),
    ENT_ENUM("CHORD", liquid_chord_names, 1.0f),
    ENT_ENUM("PITCH LK", lock_names, 1.0f),
    ENT_PCT("DRY/WET", 50.0f),
    ENT_PCT("DENSITY", 62.0f),
    ENT_MS("GRAIN SZ", 15.0f, 350.0f, 95.0f),
    ENT_PCT("RES CLD", 58.0f),
    ENT_PCT("SPRAY", 40.0f),
    ENT_PCT("DAMPING", 40.0f),
    ENT_ENUM("FREEZE", on_hold_names, 0.0f),
    /* UI_FX_BOARD_SHATTER (11) */
    ENT_ENUM("MATERIAL", material_names, 0.0f),
    ENT_ENUM("PRESET", shatter_preset_names, 0.0f),
    ENT_ENUM("SCALE", shatter_scale_names, 0.0f),
    ENT_UNIT("ROOT", U_NOTE, 36.0f, 72.0f, 48.0f),
    ENT_PCT("DRY/WET", 46.0f),
    ENT_PCT("IMPACT", 70.0f),
    ENT_PCT("SHARDS", 65.0f),
    ENT_PCT("SCATTER", 50.0f),
    ENT_PCT("DECAY", 60.0f),
    ENT_PCT("BRIGHT", 72.0f),
    ENT_ENUM("FREEZE", on_hold_names, 0.0f),
    /* UI_FX_BOARD_WAVEFOLDER (6) */
    ENT_PCT("FOLD", 55.0f),
    ENT_UNIT("SYMM", U_PCT, -50.0f, 50.0f, 0.0f),
    ENT_PCT("PRE-DRV", 35.0f),
    ENT_UNIT("STAGES", U_STG, 1.0f, 4.0f, 2.0f),
    ENT_PCT("DRY/WET", 65.0f),
    ENT_HZ("POST-LPF", 600.0f, 18000.0f, 8200.0f),
    /* UI_FX_BOARD_BITCRUSH (6) */
    ENT_UNIT("BITS", U_BITS, 1.0f, 16.0f, 8.0f),
    ENT_UNIT("DOWN", U_MULT, 1.0f, 64.0f, 8.0f),
    ENT_PCT("JITTER", 15.0f),
    ENT_PCT("NOISE", 10.0f),
    ENT_PCT("DRY/WET", 60.0f),
    ENT_HZ("POST-LPF", 600.0f, 18000.0f, 9000.0f),
    /* UI_FX_BOARD_OVERDRIVE (7) */
    ENT_PCT("DRIVE", 48.0f),
    ENT_ENUM("CURVE", curve_names, 2.0f),
    ENT_UNIT("BIAS", U_PCT, -40.0f, 40.0f, 0.0f),
    ENT_PCT("TONE", 65.0f),
    ENT_PCT("DRY/WET", 75.0f),
    ENT_HZ("LOW CUT", 20.0f, 800.0f, 85.0f),
    ENT_DB("OUT GAIN", -12.0f, 12.0f, 0.0f),
    /* UI_FX_BOARD_PHASER (7) */
    ENT_HZ("RATE", 0.05f, 5.0f, 0.9f),
    ENT_PCT("DEPTH", 62.0f),
    ENT_UNIT("FDBK", U_PCT, -85.0f, 85.0f, 45.0f),
    ENT_HZ("CENTER", 120.0f, 4500.0f, 820.0f),
    ENT_PCT("DRY/WET", 50.0f),
    ENT_ENUM("STAGES", phaser_stage_names, 1.0f),
    ENT_PCT("STEREO", 60.0f),
    /* UI_FX_BOARD_RINGMOD (6) */
    ENT_HZ("FREQ", 20.0f, 4000.0f, 320.0f),
    ENT_ENUM("SHAPE", shape_names, 0.0f),
    ENT_PCT("ENV", 25.0f),
    ENT_PCT("SUB", 20.0f),
    ENT_PCT("DRY/WET", 55.0f),
    ENT_PCT("TONE", 72.0f),
    /* UI_FX_BOARD_FREQSHIFT (6) */
    ENT_UNIT("SHIFT", U_HZ, -500.0f, 500.0f, 42.0f),
    ENT_UNIT("FINE", U_HZ, -20.0f, 20.0f, 0.0f),
    ENT_PCT("FDBK", 25.0f),
    ENT_ENUM("MODE", freq_mode_names, 0.0f),
    ENT_PCT("DRY/WET", 55.0f),
    ENT_PCT("SPREAD", 50.0f),
    /* UI_FX_BOARD_FORMANT (6) */
    ENT_ENUM("VOWEL", vowel_names, 0.0f),
    ENT_UNIT("SHIFT", U_X, 0.5f, 2.0f, 1.0f),
    ENT_PCT("RESON", 68.0f),
    ENT_PCT("ENV", 35.0f),
    ENT_PCT("DRY/WET", 70.0f),
    ENT_PCT("DRIVE", 25.0f),
    /* UI_FX_BOARD_MELT (6) */
    ENT_PCT("RISE", 45.0f),
    ENT_PCT("FALL", 60.0f),
    ENT_UNIT("BIAS", U_PCT, -50.0f, 50.0f, 0.0f),
    ENT_PCT("PRE-GN", 40.0f),
    ENT_PCT("DRY/WET", 70.0f),
    ENT_HZ("POST-HPF", 20.0f, 1000.0f, 65.0f),
    /* UI_FX_BOARD_DROPOUT (6) */
    ENT_PCT("RATE", 35.0f),
    ENT_MS("LENGTH", 5.0f, 250.0f, 65.0f),
    ENT_PCT("DEPTH", 75.0f),
    ENT_PCT("CRACKLE", 30.0f),
    ENT_PCT("DRY/WET", 85.0f),
    ENT_PCT("MUFFLE", 55.0f),
    /* UI_FX_BOARD_RECTIFIER (6) */
    ENT_ENUM("MODE", rect_mode_names, 1.0f),
    ENT_PCT("SUB OCT", 30.0f),
    ENT_UNIT("BIAS", U_PCT, -50.0f, 50.0f, 0.0f),
    ENT_PCT("TONE", 62.0f),
    ENT_PCT("DRY/WET", 65.0f),
    ENT_PCT("GATE", 12.0f)
};

static const uint8_t s_board_off[UI_FX_BOARD_COUNT + 1] = {
    [UI_FX_BOARD_NONE]       = 0,
    [UI_FX_BOARD_DUCKER]     = 0,
    [UI_FX_BOARD_REVERB]     = 15,
    [UI_FX_BOARD_DELAY]      = 28,
    [UI_FX_BOARD_SLAP]       = 37,
    [UI_FX_BOARD_RESONATOR]  = 44,
    [UI_FX_BOARD_CHORUS]     = 52,
    [UI_FX_BOARD_LIQUID]     = 59,
    [UI_FX_BOARD_SHATTER]    = 70,
    [UI_FX_BOARD_WAVEFOLDER] = 81,
    [UI_FX_BOARD_BITCRUSH]   = 87,
    [UI_FX_BOARD_OVERDRIVE]  = 93,
    [UI_FX_BOARD_PHASER]     = 100,
    [UI_FX_BOARD_RINGMOD]    = 107,
    [UI_FX_BOARD_FREQSHIFT]  = 113,
    [UI_FX_BOARD_FORMANT]    = 119,
    [UI_FX_BOARD_MELT]       = 125,
    [UI_FX_BOARD_DROPOUT]    = 131,
    [UI_FX_BOARD_RECTIFIER]  = 137,
    [UI_FX_BOARD_COUNT]      = 143
};

_Static_assert(sizeof(s_board_params) / sizeof(s_board_params[0]) == 143,
               "s_board_params count must match s_board_off[UI_FX_BOARD_COUNT]");
_Static_assert(UI_FX_BOARD_RECTIFIER == 18 && UI_FX_BOARD_COUNT == 19,
               "ui_fx_board_t order changed; update s_board_off");

static const char *const s_board_names[UI_FX_BOARD_COUNT] = {
    [UI_FX_BOARD_NONE] = "EMPTY",
    [UI_FX_BOARD_DUCKER] = "DUCKER",
    [UI_FX_BOARD_REVERB] = "REVERB",
    [UI_FX_BOARD_DELAY] = "DELAY",
    [UI_FX_BOARD_SLAP] = "SLAP DELAY",
    [UI_FX_BOARD_RESONATOR] = "RESONATOR",
    [UI_FX_BOARD_CHORUS] = "CHORUS",
    [UI_FX_BOARD_LIQUID] = "LIQUID",
    [UI_FX_BOARD_SHATTER] = "SHATTER",
    [UI_FX_BOARD_WAVEFOLDER] = "WAVEFOLDER",
    [UI_FX_BOARD_BITCRUSH] = "BITCRUSH",
    [UI_FX_BOARD_OVERDRIVE] = "OVERDRIVE",
    [UI_FX_BOARD_PHASER] = "PHASER",
    [UI_FX_BOARD_RINGMOD] = "RING MOD",
    [UI_FX_BOARD_FREQSHIFT] = "FREQ SHIFT",
    [UI_FX_BOARD_FORMANT] = "FORMANT",
    [UI_FX_BOARD_MELT] = "MELT",
    [UI_FX_BOARD_DROPOUT] = "DROPOUT",
    [UI_FX_BOARD_RECTIFIER] = "RECTIFIER"
};

static const char *const s_root_names[4] = {
    "INSERT", "DUCKER", "REVERB", "DELAY"
};
static const char *const s_root_tags[4] = {
    "TRACK SLOT", "PER-TRACK", "SEND A", "SEND B"
};

static const char *const s_insert_tags[UI_FX_INSERT_COUNT] = {
    "CLEAR", "4x32K", "8x4K", "4x4K", "GRAIN", "MATERIAL", "0 B",
    "16 B", "16 B", "64 B", "32 B", "64 B", "48 B", "16 B", "32 B", "24 B"
};

static const char *const s_insert_short[UI_FX_INSERT_COUNT] = {
    "EMPTY", "SLAP", "RESO", "CHORUS", "LIQUID", "SHATTER", "FOLDER",
    "CRUSH", "DRIVE", "PHASER", "RING", "SHIFT", "FORMANT", "MELT",
    "DROPOUT", "RECT"
};

static const char *const s_insert_desc[UI_FX_INSERT_COUNT] = {
    "No insert loaded. Frees the pooled RAM slot.",
    "Pooled short stereo slapback delay.",
    "Pooled tuned modal resonator.",
    "Pooled quadrature stereo chorus.",
    "Grain and resonator cloud with pitch lock.",
    "Material fracture resonator.",
    "Cascaded sine wavefolder with symmetry.",
    "Bit reduction plus jittered decimation.",
    "Four-curve waveshaper with tone.",
    "Modulated allpass phaser with feedback.",
    "Envelope-tracked ring modulator.",
    "Bode/Hilbert single-sideband shifter.",
    "Three-band TPT vowel filter.",
    "Asymmetric rise/fall slew limiter.",
    "Stochastic tape/radio dropout fault.",
    "Half/full/asym rectifier with sub octave."
};

typedef struct {
    ui_fxpage_sinks_t sinks;
    void *user;

    float vals[UI_FX_TRACKS][UI_FX_BOARD_COUNT][SLOT_COUNT];
    uint8_t insert[UI_FX_TRACKS];

    uint8_t level;          /* 0 CAROUSEL_1, 1 CAROUSEL_2, 2 PARAMS */
    uint8_t root;           /* 0 INSERT, 1 DUCKER, 2 REVERB, 3 DELAY   */
    uint8_t c2;             /* 0..15                                   */
    int8_t hl;              /* highlighted parameter tile              */
    uint8_t bypass;
    uint8_t pool_full;
    uint8_t ready;
    uint8_t track;

    const telemetry_t *meter;
    telemetry_snapshot_t snap;
    float peak_db;
    float hold_db;
} fxpage_state_t;

static fxpage_state_t s UI_SDRAM_STATE;

/* ------------------------------------------------------------- tables --- */

static int board_is_global(int board)
{
    return board == UI_FX_BOARD_REVERB || board == UI_FX_BOARD_DELAY;
}

static int board_is_insert(int board)
{
    return board >= UI_FX_BOARD_SLAP && board < UI_FX_BOARD_COUNT;
}

int ui_fxpage_slot_populated(int board, int slot)
{
    if (board <= UI_FX_BOARD_NONE || board >= UI_FX_BOARD_COUNT ||
        slot < 0 || slot >= SLOT_COUNT)
        return 0;
    return slot < (int)(s_board_off[board + 1] - s_board_off[board]);
}

const char *ui_fxpage_board_name(int board)
{
    if (board < 0 || board >= UI_FX_BOARD_COUNT) return "EMPTY";
    return s_board_names[board];
}

static const param_t *slot_param(int board, int slot)
{
    if (!ui_fxpage_slot_populated(board, slot)) return NULL;
    return &s_board_params[s_board_off[board] + slot];
}

const char *ui_fxpage_slot_label(int board, int slot)
{
    const param_t *p = slot_param(board, slot);

    return p ? p->label : "";
}

/* A slot's default: the DSP's when the frame provides it (so RESET lands
 * where the sound starts), the board table's otherwise. */
static float board_def(int board, int slot, int track)
{
    const param_t *p = slot_param(board, slot);
    float v;

    if (!p) return 0.0f;
    if (s.sinks.get_default &&
        s.sinks.get_default(s.user, board, slot, track, &v) == 0)
        return v;
    return p->def;
}

float ui_fxpage_param_default(int board, int slot)
{
    return board_def(board, slot, board_is_global(board) ? 0 : (int)s.track);
}

static float *slot_value(int board, int slot)
{
    int t = board_is_global(board) ? 0 : (int)s.track;

    if (t < 0) t = 0;
    if (t >= UI_FX_TRACKS) t = UI_FX_TRACKS - 1;
    return &s.vals[t][board][slot];
}

float ui_fxpage_param(int board, int slot)
{
    if (!ui_fxpage_slot_populated(board, slot)) return 0.0f;
    return *slot_value(board, slot);
}

static void set_defaults(int board, int track)
{
    for (int i = 0; i < SLOT_COUNT; i++) {
        const param_t *p = slot_param(board, i);

        s.vals[track][board][i] = p ? board_def(board, i, track)
                                    : 0.0f;
    }
}

static int round_int(float v)
{
    return (int)(v + (v >= 0.0f ? 0.5f : -0.5f));
}

static void note_name(int note, char *out, size_t cap)
{
    static const char *const names[12] = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
    };
    int n = note % 12;
    int oct = note / 12 - 1;

    if (n < 0) n += 12;
    ui_snprintf(out, cap, "%s%d", names[n], oct);
}

int ui_fxpage_slot_text(int board, int slot, float value, char *out,
                        size_t cap)
{
    const param_t *p = slot_param(board, slot);
    int iv;
    int time_mode = 0;

    if (!out || cap == 0) return -1;
    out[0] = '\0';
    if (!p) return -1;
    if (p->type == P_ENUM) {
        iv = round_int(value);
        if (iv < 0) iv = 0;
        if (p->n_names && iv >= (int)p->n_names) iv = (int)p->n_names - 1;
        ui_snprintf(out, cap, "%s",
                    (p->u.names && p->u.names[iv]) ? p->u.names[iv] : "-");
        return 0;
    }
    if (board == UI_FX_BOARD_DELAY && slot == 0)
        time_mode = round_int(*slot_value(UI_FX_BOARD_DELAY, 1));
    switch (p->unit) {
    case U_PCT:
        ui_snprintf(out, cap, "%d%%", round_int(value));
        break;
    case U_HZ:
        if (value >= 1000.0f) {
            float k = value * 0.001f;

            if (k >= 10.0f) ui_snprintf(out, cap, "%dkHz", round_int(k));
            else ui_snprintf(out, cap, "%.1DkHz", ui_fix(k, 1));
        } else if (value < 10.0f) {
            ui_snprintf(out, cap, "%.2DHz", ui_fix(value, 2));
        } else {
            ui_snprintf(out, cap, "%dHz", round_int(value));
        }
        break;
    case U_MS:
        ui_snprintf(out, cap, "%dms", round_int(value));
        break;
    case U_DB:
        ui_snprintf(out, cap, "%+.1DdB", ui_fix(value, 1));
        break;
    case U_RATIO:
        ui_snprintf(out, cap, "%.1D:1", ui_fix(value, 1));
        break;
    case U_NOTE:
        note_name(round_int(value), out, cap);
        break;
    case U_CENTS:
        ui_snprintf(out, cap, "%+dct", round_int(value));
        break;
    case U_X:
        ui_snprintf(out, cap, "%.2Dx", ui_fix(value, 2));
        break;
    case U_STG:
        ui_snprintf(out, cap, "%d STG", round_int(value));
        break;
    case U_BITS: {
        int whole = round_int(value);

        if (value > (float)whole - 0.05f && value < (float)whole + 0.05f)
            ui_snprintf(out, cap, "%db", whole);
        else
            ui_snprintf(out, cap, "%.1Db", ui_fix(value, 1));
        break;
    }
    case U_MULT:
        ui_snprintf(out, cap, "%dx", round_int(value));
        break;
    case U_DIV: {
        int div = round_int(value);

        if (div < 0) div = 0;
        if (div >= 8) div = 7;
        ui_snprintf(out, cap, "%s", time_div_names[div]);
        break;
    }
    case U_TRK:
        ui_snprintf(out, cap, "TRK %d", round_int(value));
        break;
    case U_DELAY_TIME:
        if (time_mode == 1) {
            int div = (int)(value * 8.0f / 100.0f);

            if (div < 0) div = 0;
            if (div > 7) div = 7;
            ui_snprintf(out, cap, "%s", time_div_names[div]);
        } else {
            ui_snprintf(out, cap, "%dms", round_int(20.0f + value * 9.8f));
        }
        break;
    default:
        if (p->type == P_INT)
            ui_snprintf(out, cap, "%d", round_int(value));
        else
            ui_snprintf(out, cap, "%.1D", ui_fix(value, 1));
        break;
    }
    return 0;
}

/* -------------------------------------------------------------- sinks --- */

void ui_fxpage_set_sinks(const ui_fxpage_sinks_t *sinks, void *user)
{
    if (sinks) s.sinks = *sinks;
    else memset(&s.sinks, 0, sizeof s.sinks);
    s.user = user;
}

static int emit(int op, int board, int slot, int track, float value)
{
    ui_fx_cmd_t cmd;

    if (!s.sinks.command) return 0;
    cmd.op = (uint8_t)op;
    cmd.board = (uint8_t)board;
    cmd.slot = (uint8_t)slot;
    cmd.track = (uint8_t)track;
    cmd.value = value;
    return s.sinks.command(s.user, &cmd);
}

static void load_board(int board, int track)
{
    if (!s.sinks.get || board <= UI_FX_BOARD_NONE) return;
    for (int i = 0; i < SLOT_COUNT; i++) {
        float v;

        if (!ui_fxpage_slot_populated(board, i)) continue;
        if (s.sinks.get(s.user, board, i, track, &v) == 0)
            s.vals[track][board][i] = v;
    }
}

void ui_fxpage_reset(void)
{
    ui_fxpage_sinks_t sinks = s.sinks;
    void *user = s.user;
    const telemetry_t *meter = s.meter;

    memset(&s, 0, sizeof s);
    s.sinks = sinks;
    s.user = user;
    s.meter = meter;
    for (int b = 1; b < UI_FX_BOARD_COUNT; b++)
        for (int t = 0; t < UI_FX_TRACKS; t++)
            set_defaults(b, t);
    for (int t = 0; t < UI_FX_TRACKS; t++) s.insert[t] = UI_FX_BOARD_NONE;
    s.level = 0;
    s.root = 0;
    s.c2 = 0;
    s.hl = -1;
    s.track = 0;
    s.peak_db = -120.0f;
    s.hold_db = -120.0f;
    s.ready = 1;
}

/* ---------------------------------------------------------- navigation --- */

static void ensure_ready(void)
{
    if (!s.ready) ui_fxpage_reset();
}

static int insert_index_of(int board)
{
    if (!board_is_insert(board)) return 0;
    return (int)board - (int)UI_FX_BOARD_DELAY;
}

static int root_board(void)
{
    switch (s.root) {
    case 1: return UI_FX_BOARD_DUCKER;
    case 2: return UI_FX_BOARD_REVERB;
    case 3: return UI_FX_BOARD_DELAY;
    default: return s.insert[s.track];
    }
}

int ui_fxpage_level(void) { return (int)s.level; }
int ui_fxpage_root(void) { return (int)s.root; }
int ui_fxpage_c2_index(void) { return (int)s.c2; }
int ui_fxpage_pool_full(void) { return s.pool_full ? 1 : 0; }
int ui_fxpage_bypassed(void) { return s.bypass ? 1 : 0; }

int ui_fxpage_insert_of(int track)
{
    if (track < 0 || track >= UI_FX_TRACKS) return UI_FX_BOARD_NONE;
    return (int)s.insert[track];
}

int ui_fxpage_active_board(void)
{
    if (s.level == 0) {
        if (s.root != 0) return root_board();
        return s.insert[s.track];
    }
    if (s.level == 1) return UI_FX_INSERT_BOARD(s.c2);
    if (s.root != 0) return root_board();
    return s.insert[s.track];
}

static void sync_ctx(ui_ctx_t *c)
{
    if (!c) return;
    c->page = (int)s.level;
    c->hl = (s.hl >= 0) ? (int)s.hl : -1;
    c->track = (int)s.track;
}

static void set_level(ui_ctx_t *c, int level)
{
    s.level = (uint8_t)level;
    s.pool_full = 0;
    sync_ctx(c);
}

static int first_slot(int board)
{
    for (int i = 0; i < SLOT_COUNT; i++)
        if (ui_fxpage_slot_populated(board, i)) return i;
    return -1;
}

static void open_params(ui_ctx_t *c, int board)
{
    if (board <= UI_FX_BOARD_NONE) return;
    load_board(board,
               (board == UI_FX_BOARD_REVERB || board == UI_FX_BOARD_DELAY)
                   ? 0 : (int)s.track);
    s.hl = (int8_t)first_slot(board);
    set_level(c, 2);
}

static int pool_used(int board, int *cap)
{
    int used = 0;
    int c = 0;

    if (s.sinks.pool && s.sinks.pool(s.user, board, &used, &c) == 0) {
        if (cap) *cap = c;
        return used;
    }
    if (cap) {
        if (board == UI_FX_BOARD_SLAP) *cap = 4;
        else if (board == UI_FX_BOARD_RESONATOR) *cap = 8;
        else if (board == UI_FX_BOARD_CHORUS) *cap = 4;
        else *cap = UI_FX_TRACKS;
    }
    for (int t = 0; t < UI_FX_TRACKS; t++)
        if (s.insert[t] == board) used++;
    return used;
}

static int pool_can_load(int board)
{
    int cur = (int)s.insert[s.track];
    int cap = 0;
    int used;

    if (board != UI_FX_BOARD_SLAP && board != UI_FX_BOARD_RESONATOR &&
        board != UI_FX_BOARD_CHORUS)
        return 1;
    if (cur == board) return 1;
    used = pool_used(board, &cap);
    return used < cap;
}

static void init_active(ui_ctx_t *c)
{
    int board = ui_fxpage_active_board();
    int track = (int)s.track;

    (void)c;
    if (board <= UI_FX_BOARD_NONE) return;
    (void)emit(UI_FX_OP_INIT, board, 255, track, 0.0f);
    for (int i = 0; i < SLOT_COUNT; i++) {
        const param_t *p = slot_param(board, i);

        if (!p) continue;
        *slot_value(board, i) = board_def(board, i, track);
        (void)emit(UI_FX_OP_SET, board, i, track, *slot_value(board, i));
    }
}

static void do_next(ui_ctx_t *c)
{
    if (s.level == 0) {
        if (s.root == 0) {
            if (s.insert[s.track] != UI_FX_BOARD_NONE && !(c && c->shift)) {
                open_params(c, s.insert[s.track]);
            } else {
                s.c2 = (uint8_t)insert_index_of(s.insert[s.track]);
                set_level(c, 1);
            }
        } else {
            open_params(c, root_board());
        }
        return;
    }
    if (s.level == 1) {
        int board = UI_FX_INSERT_BOARD(s.c2);
        int prev = (int)s.insert[s.track];

        s.pool_full = 0;
        if (board == UI_FX_BOARD_NONE) {
            s.insert[s.track] = UI_FX_BOARD_NONE;
            (void)emit(UI_FX_OP_LOAD, UI_FX_BOARD_NONE, 255,
                       (int)s.track, 0.0f);
            set_level(c, 0);
            return;
        }
        if (!pool_can_load(board)) {
            s.pool_full = 1;
            return;
        }
        if (emit(UI_FX_OP_LOAD, board, 255, (int)s.track, 0.0f) != 0) {
            s.pool_full = 1;
            return;
        }
        s.insert[s.track] = (uint8_t)board;
        if (board != prev) {
            /* FX_PARAM_TRK_INS_TYPE is queued asynchronously via PendSV, so do
             * not read back stale parameters from the previous insert. */
            set_defaults(board, (int)s.track);
            for (int i = 0; i < SLOT_COUNT; i++) {
                if (slot_param(board, i))
                    (void)emit(UI_FX_OP_SET, board, i, (int)s.track,
                               s.vals[s.track][board][i]);
            }
            s.hl = (int8_t)first_slot(board);
            set_level(c, 2);
        } else {
            open_params(c, board);
        }
        return;
    }
    if (s.level == 2 && s.root == 0 && c && c->shift) {
        s.c2 = (uint8_t)insert_index_of(s.insert[s.track]);
        set_level(c, 1);
        return;
    }
    /* PARAMS: the plain encoder click has no NEXT to run.  PATTERN is the
     * one reset gesture. */
}

void ui_fxpage_back(ui_ctx_t *c)
{
    ensure_ready();
    if (s.level == 2) {
        if (s.root == 0) {
            s.c2 = (uint8_t)insert_index_of(s.insert[s.track]);
            set_level(c, 1);
        } else {
            set_level(c, 0);
        }
    } else if (s.level == 1) {
        set_level(c, 0);
    }
}

int ui_fxpage_clear(ui_ctx_t *c)
{
    ensure_ready();
    if (s.root != 0 || s.insert[s.track] == UI_FX_BOARD_NONE)
        return 0;
    s.insert[s.track] = UI_FX_BOARD_NONE;
    (void)emit(UI_FX_OP_LOAD, UI_FX_BOARD_NONE, 255, (int)s.track, 0.0f);
    s.c2 = 0;
    s.hl = -1;
    set_level(c, 0);
    return 1;
}

void ui_fxpage_enter(ui_ctx_t *c)
{
    ensure_ready();
    if (c && c->track >= 0 && c->track < UI_FX_TRACKS) s.track = (uint8_t)c->track;
    if (s.sinks.insert_type) {
        for (int t = 0; t < UI_FX_TRACKS; t++) {
            int b = s.sinks.insert_type(s.user, t);

            if (b >= 0 && b < UI_FX_BOARD_COUNT) s.insert[t] = (uint8_t)b;
        }
    }
    load_board(UI_FX_BOARD_DUCKER, (int)s.track);
    load_board(UI_FX_BOARD_REVERB, 0);
    load_board(UI_FX_BOARD_DELAY, 0);
    load_board(s.insert[s.track], (int)s.track);
    if (s.sinks.bypass) s.bypass = s.sinks.bypass(s.user) ? 1u : 0u;
    s.c2 = (uint8_t)insert_index_of(s.insert[s.track]);
    s.hl = -1;
    s.pool_full = 0;
    set_level(c, 0);
    s.root = 0;
    sync_ctx(c);
}

void ui_fxpage_follow_track(ui_ctx_t *c, int track)
{
    ensure_ready();
    if (!c || track < 0 || track >= UI_FX_TRACKS) return;
    if ((int)s.track == track) {
        c->track = track;
        return;
    }
    s.track = (uint8_t)track;
    if (s.sinks.insert_type) {
        int b = s.sinks.insert_type(s.user, track);

        if (b >= 0 && b < UI_FX_BOARD_COUNT) s.insert[track] = (uint8_t)b;
    }
    load_board(UI_FX_BOARD_DUCKER, track);
    load_board(s.insert[track], track);
    s.hl = -1;
    if (s.level == 2 && s.root == 0) {
        if (s.insert[track] == UI_FX_BOARD_NONE) {
            s.c2 = 0;
            set_level(c, 1);
        } else {
            open_params(c, s.insert[track]);
        }
    }
    sync_ctx(c);
}

void ui_fxpage_pad(ui_ctx_t *c, int row, int col, int vel, bool down)
{
    (void)c;
    (void)row;
    (void)col;
    (void)vel;
    (void)down;
}

void ui_fxpage_button(ui_ctx_t *c, int btn, bool down)
{
    ensure_ready();
    if (!c || !down) return;
    switch (btn) {
    case UI_BTN_A:
        if (s.level == 2) {
            int board = ui_fxpage_active_board();
            int i = (s.hl < 0) ? first_slot(board) : (int)s.hl;

            for (int n = 0; n < SLOT_COUNT; n++) {
                i = (i + SLOT_COUNT - 1) % SLOT_COUNT;
                if (ui_fxpage_slot_populated(board, i)) break;
            }
            s.hl = (int8_t)i;
            sync_ctx(c);
        } else {
            ui_fxpage_encoder(c, -1);     /* carousel: same as the encoder */
        }
        break;
    case UI_BTN_B:
        if (s.level == 2) {
            int board = ui_fxpage_active_board();
            int i = (s.hl < 0) ? first_slot(board) : (int)s.hl;

            for (int n = 0; n < SLOT_COUNT; n++) {
                i = (i + 1) % SLOT_COUNT;
                if (ui_fxpage_slot_populated(board, i)) break;
            }
            s.hl = (int8_t)i;
            sync_ctx(c);
        } else {
            ui_fxpage_encoder(c, 1);      /* carousel: same as the encoder */
        }
        break;
    case UI_BTN_ENC:
        do_next(c);
        break;
    case UI_BTN_FILL:
        s.hl = -1;
        s.root = 0;
        set_level(c, 0);
        break;
    case UI_BTN_PATTERNS:
        init_active(c);
        break;
    case UI_BTN_PLAY:
        break;
    case UI_BTN_PAGE_UP:
        if (s.level == 2) {
            int board = ui_fxpage_active_board();
            int i = (s.hl < 0) ? first_slot(board) : (int)s.hl;

            for (int n = 0; n < SLOT_COUNT; n++) {
                i = (i + SLOT_COUNT - 1) % SLOT_COUNT;
                if (ui_fxpage_slot_populated(board, i)) break;
            }
            s.hl = (int8_t)i;
            sync_ctx(c);
        } else {
            ui_fxpage_encoder(c, -1);
        }
        break;
    case UI_BTN_PAGE_DOWN:
        if (s.level == 2) {
            int board = ui_fxpage_active_board();
            int i = (s.hl < 0) ? first_slot(board) : (int)s.hl;

            for (int n = 0; n < SLOT_COUNT; n++) {
                i = (i + 1) % SLOT_COUNT;
                if (ui_fxpage_slot_populated(board, i)) break;
            }
            s.hl = (int8_t)i;
            sync_ctx(c);
        } else {
            ui_fxpage_encoder(c, 1);
        }
        break;
    default:
        break;
    }
    sync_ctx(c);
}

static void step_param(ui_ctx_t *c, int knob, int delta, int shift);

void ui_fxpage_encoder(ui_ctx_t *c, int delta)
{
    ensure_ready();
    if (!c || delta == 0) return;
    if (s.level == 0) {
        int r = ((int)s.root + delta) % 4;

        if (r < 0) r += 4;
        s.root = (uint8_t)r;
    } else if (s.level == 1) {
        int i = ((int)s.c2 + delta) % UI_FX_INSERT_COUNT;

        if (i < 0) i += UI_FX_INSERT_COUNT;
        s.c2 = (uint8_t)i;
        s.pool_full = 0;
    } else {
        /* PARAMS: like FILTER/SOUND, the encoder edits the highlighted
         * tile; A/B and PAGE move the highlight. */
        int board = ui_fxpage_active_board();
        int i = (s.hl < 0) ? first_slot(board) : (int)s.hl;

        if (i >= 0 && ui_fxpage_slot_populated(board, i)) {
            step_param(c, i, delta, c->shift != 0);
            return;
        }
    }
    sync_ctx(c);
}

int ui_fxpage_step(ui_ctx_t *c, int dir)
{
    ensure_ready();
    if (!c || dir == 0) return 0;
    if (dir > 0) do_next(c);
    else ui_fxpage_back(c);
    return 1;
}

int ui_fxpage_page_count(void) { return 3; }
int ui_fxpage_page_first(int page) { (void)page; return 0; }

/* ------------------------------------------------------------- editing --- */

static void step_param(ui_ctx_t *c, int knob, int delta, int shift)
{
    int board = ui_fxpage_active_board();
    const param_t *p = slot_param(board, knob);
    float *v;
    float nv;

    if (!p) return;
    v = slot_value(board, knob);
    if (p->type == P_ENUM || p->type == P_INT) {
        int step = delta;
        float mn = param_min(p);
        float mx = param_max(p);

        if (shift) step = delta > 0 ? 1 : -1;
        nv = *v + (float)step;
        if (nv < mn) nv = mn;
        if (nv > mx) nv = mx;
        nv = (float)round_int(nv);
    } else {
        float mn = param_min(p);
        float mx = param_max(p);
        float span = mx - mn;
        int snapped = 0;

        if (!(span > 0.0f)) return;
        if (p->unit == U_DELAY_TIME) {
            int mode = round_int(*slot_value(UI_FX_BOARD_DELAY, 1));

            if (mode == 1) {
                nv = *v + (float)delta * (100.0f / 8.0f);
                if (!shift) {
                    /* Snap to the division centre. */
                    int div = (int)(nv * 8.0f / 100.0f);

                    if (div < 0) div = 0;
                    if (div > 7) div = 7;
                    nv = ((float)div + 0.5f) * (100.0f / 8.0f);
                    snapped = 1;
                }
            } else {
                nv = *v + (float)delta * (span * ((shift || (c && c->fine)) ? 0.001f : 0.01f));
            }
        } else {
            nv = *v + (float)delta * (span * ((shift || (c && c->fine)) ? 0.001f : 0.01f));
        }
        /* FX boards move 1 % of the range per detent, so the shared
         * ui_knob_step_to_default() fine-turn threshold (2.5/256) would call
         * even a single detent coarse.  A one/two-detent turn that crosses
         * the board default stops exactly on it, like FILTER and SOUND.
         * Not for a TEMPO delay time: it already sits on a division centre,
         * and stopping on the default (inside a division) ate a detent. */
        {
            float def = ui_fxpage_param_default(board, knob);

            if (!shift && !snapped && delta >= -2 && delta <= 2 &&
                ((*v < def && nv > def) || (*v > def && nv < def)))
                nv = def;
        }
        if (nv < mn) nv = mn;
        if (nv > mx) nv = mx;
    }
    if (nv != *v) {
        *v = nv;
        (void)emit(UI_FX_OP_SET, board, knob, (int)s.track, nv);
    }
    s.hl = (int8_t)knob;
    sync_ctx(c);
}

int ui_fxpage_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    int board;

    if (!out) return -1;
    ui_knob_slot_init15(out);
    ensure_ready();
    if (!c) return 0;
    if (s.level != 2) {
        ui_frame_knob_fill(c, shift, out);
        return 0;
    }
    board = ui_fxpage_active_board();
    if (board <= UI_FX_BOARD_NONE) return 0;
    for (int i = 0; i < SLOT_COUNT; i++) {
        const param_t *p = slot_param(board, i);
        char val[16];
        float v;

        if (!p) {
            ui_knob_slot_clear(&out[i]);
            ui_snprintf(out[i].label, sizeof out[i].label, "-");
            ui_snprintf(out[i].value, sizeof out[i].value, "%s", FX_EMPTY);
            out[i].mapped = 0;
            out[i].field = -1;
            continue;
        }
        v = *slot_value(board, i);
        if (ui_fxpage_slot_text(board, i, v, val, sizeof val) != 0) continue;
        if (p->type == P_ENUM || p->type == P_INT) {
            ui_knob_slot_set_range(&out[i], p->label, val, v,
                                   param_min(p), param_max(p), i);
            out[i].kind = UI_CELL_DISCRETE;
        } else {
            float mn = param_min(p);
            float mx = param_max(p);
            float span = mx - mn;

            /* One hand detent is 1 % of the declared range (step_param). */
            ui_knob_slot_set_range_full(&out[i], p->label, val, v,
                                        mn, mx, span * 0.01f,
                                        UI_CELL_CONTINUOUS, i);
        }
    }
    return 0;
}

int ui_fxpage_knob(ui_ctx_t *c, int knob, int delta_steps, int shift)
{
    ensure_ready();
    if (!c || knob < 0 || knob >= SLOT_COUNT || delta_steps == 0) return 0;
    if (s.level != 2) {
        if (knob == 0 || knob == 5)
            return ui_frame_knob_turn(c, knob, delta_steps, shift);
        return 0;
    }
    if (!slot_param(ui_fxpage_active_board(), knob)) return 0;
    step_param(c, knob, delta_steps, shift);
    return 1;
}

/* -------------------------------------------------------------- screen --- */

static void meter_read(void)
{
    float db = -120.0f;

    if (s.meter && telemetry_read(s.meter, &s.snap) == 0) {
        float p = s.snap.master_peak;

        if (p > 0.0f && p == p) {
            db = 20.0f * fast_log10f(p);
            if (db < -60.0f) db = -60.0f;
            if (db > 0.0f) db = 0.0f;
        }
    }
    s.peak_db = db;
    if (db >= s.hold_db) s.hold_db = db;
    else {
        s.hold_db -= 0.5f;
        if (s.hold_db < -120.0f) s.hold_db = -120.0f;
    }
}

static void draw_card(ui_dl_t *dl, const ui_theme_t *t, int x, int y, int w,
                      int h, int focus, int loaded)
{
    if (focus) {
        gfx_rect(dl, x, y, x + w, y + h, t->red, UI_ROLE_NOW);
        gfx_rect(dl, x + 1, y + 1, x + w - 1, y + h - 1, t->faint,
                 UI_ROLE_FAINT);
    } else {
        gfx_rect(dl, x, y, x + w, y + h, t->faint, UI_ROLE_FAINT);
        gfx_rect(dl, x + 1, y + 1, x + w - 1, y + h - 1, t->paper,
                 UI_ROLE_PAPER);
    }
    if (loaded) {
        gfx_rect(dl, x + 5, y + 5, x + w - 5, y + 17, t->ink, UI_ROLE_INK);
        gfx_text_box(dl, x + 5, y + 6, w - 10, 10, UI_ALIGN_CENTER,
                     UI_FONT_BT_9, t->onInk, "LOADED", UI_ROLE_ON_INK);
    }
}

static void draw_c1(ui_dl_t *dl, const ui_theme_t *t, const ui_ctx_t *c)
{
    static const int x0 = 8;
    static const int y0 = 56;
    static const int cw = 72;
    static const int ch = 112;
    static const int gap = 8;
    char buf[40];
    int i;

    gfx_text(dl, UI_MODE_X, 38, UI_FONT_BT_9, t->grey,
             "CAROUSEL 1  FX RACK", UI_ROLE_GREY);
    for (i = 0; i < 4; i++) {
        int x = x0 + i * (cw + gap);
        int focus = (i == (int)s.root);
        int loaded = 0;
        const char *status = "";

        const char *tag = s_root_tags[i];
        const char *title = s_root_names[i];

        if (i == 0) {
            loaded = s.insert[s.track] != UI_FX_BOARD_NONE;
            status = s_board_names[s.insert[s.track]];
            if (loaded) {
                tag = "INSERT";
                title = s_insert_short[insert_index_of(s.insert[s.track])];
            }
        } else if (i == 1) {
            float thr = *slot_value(UI_FX_BOARD_DUCKER, 0);

            ui_snprintf(buf, sizeof buf, "THRS %+ddB", round_int(thr));
            status = buf;
        } else {
            int b = (i == 2) ? UI_FX_BOARD_REVERB : UI_FX_BOARD_DELAY;
            float mix = *slot_value(b, 4);

            ui_snprintf(buf, sizeof buf, "D/W %d%%", round_int(mix));
            status = buf;
        }
        draw_card(dl, t, x, y0, cw, ch, focus, loaded);
        gfx_text_box(dl, x + 4, y0 + 20, cw - 8, 10, UI_ALIGN_CENTER,
                     UI_FONT_BT_9, focus ? t->red : t->grey, tag,
                     focus ? UI_ROLE_NOW : UI_ROLE_GREY);
        gfx_text_box(dl, x + 2, y0 + 54, cw - 4, 20, UI_ALIGN_CENTER,
                     (focus && gfx_text_w(UI_FONT_BT_18,
                                          title) <= cw - 6)
                         ? UI_FONT_BT_18 : UI_FONT_BT_9,
                     t->ink, title, UI_ROLE_INK);
        gfx_text_box(dl, x + 3, y0 + 86, cw - 6, 12, UI_ALIGN_CENTER,
                     UI_FONT_BT_9, t->grey, status, UI_ROLE_GREY);
    }

    gfx_rect(dl, UI_MODE_X, 178, UI_MODE_RIGHT, 179, t->faint,
             UI_ROLE_FAINT);
    {
        int ins_loaded = (s.root == 0 && s.insert[s.track] != UI_FX_BOARD_NONE);
        const char *head = ins_loaded ? s_board_names[s.insert[s.track]]
                                      : s_root_names[s.root];

        gfx_text(dl, UI_MODE_X, 186, UI_FONT_BT_18, t->ink, head, UI_ROLE_INK);
        gfx_text(dl, UI_MODE_X, 212, UI_FONT_BT_9, t->grey, s_root_tags[s.root],
                 UI_ROLE_GREY);
    }
    (void)c;
}

static int pool_segment(ui_dl_t *dl, const ui_theme_t *t, int x, int y,
                        const char *name, int used, int cap)
{
    char buf[16];
    int full = cap > 0 && used >= cap;
    int w;

    ui_snprintf(buf, sizeof buf, "%s %d/%d", name, used, cap);
    w = gfx_text_w(UI_FONT_BT_9, buf);
    gfx_text(dl, x, y, UI_FONT_BT_9, full ? t->red : t->grey, buf,
             full ? UI_ROLE_NOW : UI_ROLE_GREY);
    return x + w;
}

static void draw_pools(ui_dl_t *dl, const ui_theme_t *t)
{
    int x = UI_MODE_X;
    int y = 50;
    int slap = pool_used(UI_FX_BOARD_SLAP, NULL);
    int res = pool_used(UI_FX_BOARD_RESONATOR, NULL);
    int chr = pool_used(UI_FX_BOARD_CHORUS, NULL);

    x = pool_segment(dl, t, x, y, "SLAP", slap, 4);
    gfx_text(dl, x, y, UI_FONT_BT_9, t->grey, " - ", UI_ROLE_GREY);
    x += gfx_text_w(UI_FONT_BT_9, " - ");
    x = pool_segment(dl, t, x, y, "RES", res, 8);
    gfx_text(dl, x, y, UI_FONT_BT_9, t->grey, " - ", UI_ROLE_GREY);
    x += gfx_text_w(UI_FONT_BT_9, " - ");
    (void)pool_segment(dl, t, x, y, "CHR", chr, 4);
    if (s.pool_full)
        bt_text_right(dl, UI_MODE_RIGHT, y, UI_FONT_BT_9, t->red,
                      "POOL FULL", 0, UI_ROLE_NOW);
}

static void draw_c2(ui_dl_t *dl, const ui_theme_t *t)
{
    static const int x0 = 8;
    static const int y0 = 62;
    static const int cw = 56;
    static const int ch = 100;
    static const int gap = 6;
    char buf[48];
    int base = (int)s.c2 - 2;

    ui_snprintf(buf, sizeof buf, "TRK %02d INSERT  %02d/15",
                (int)s.track + 1, (int)s.c2);
    gfx_text(dl, UI_MODE_X, 36, UI_FONT_BT_9, t->ink, buf, UI_ROLE_INK);
    draw_pools(dl, t);

    for (int off = 0; off < 5; off++) {
        int idx = (base + off + UI_FX_INSERT_COUNT) % UI_FX_INSERT_COUNT;
        int x = x0 + off * (cw + gap);
        int focus = idx == (int)s.c2;
        int loaded = idx != 0 &&
                     s.insert[s.track] == UI_FX_INSERT_BOARD(idx);

        draw_card(dl, t, x, y0, cw, ch, focus, loaded);
        if (!loaded) {
            ui_snprintf(buf, sizeof buf, "%02d", idx);
            gfx_text_box(dl, x + 4, y0 + 5, cw - 8, 10, UI_ALIGN_CENTER,
                         UI_FONT_BT_9, t->grey, buf, UI_ROLE_GREY);
        }
        ui_snprintf(buf, sizeof buf, "%s", s_insert_tags[idx]);
        gfx_text_box(dl, x + 2, y0 + 54, cw - 4, 10, UI_ALIGN_CENTER,
                     UI_FONT_BT_9, focus ? t->red : t->grey, buf,
                     focus ? UI_ROLE_NOW : UI_ROLE_GREY);
        ui_snprintf(buf, sizeof buf, "%s", s_insert_short[idx]);
        gfx_text_box(dl, x + 2, y0 + 72, cw - 4, 12, UI_ALIGN_CENTER,
                     UI_FONT_BT_9, t->ink, buf, UI_ROLE_INK);
    }

    gfx_rect(dl, UI_MODE_X, 174, UI_MODE_RIGHT, 175, t->faint,
             UI_ROLE_FAINT);
    gfx_text(dl, UI_MODE_X, 186, UI_FONT_BT_18, t->ink,
             s_board_names[UI_FX_INSERT_BOARD(s.c2)], UI_ROLE_INK);
    ui_mode_copy_fit(buf, (int)sizeof buf, s_insert_desc[s.c2], UI_FONT_BT_9,
                     UI_MODE_RIGHT - UI_MODE_X);
    gfx_text(dl, UI_MODE_X, 212, UI_FONT_BT_9, t->grey, buf, UI_ROLE_GREY);
}

/* Red border and value bar on the active tile only.  The shared board owns
 * the geometry; this is the spec's in-place highlight, not an overlay. */
static void mark_active_tile(ui_dl_t *dl, const ui_theme_t *t,
                             const ui_knob_slot_t slots[15], int active)
{
    int x0, y0, x1, y1, w;

    if (active < 0 || active >= SLOT_COUNT || !slots[active].mapped) return;
    x0 = 6 + (active % 5) * 62;
    y0 = 50 + (active / 5) * 55;
    x1 = x0 + 59;
    y1 = y0 + 52;
    bt_rect_outline(dl, x0, y0, x1 - 1, y1 - 1, t->red, UI_ROLE_NOW);
    /* Value bar on the tile's right edge: clear of the label and the value
     * text, so the in-place highlight never collides with a glyph box. */
    gfx_rect(dl, x1 - 5, y0 + 24, x1 - 3, y1 - 16, t->deepInk,
             UI_ROLE_SPLIT);
    w = (int)((float)(y1 - 16 - (y0 + 24)) * slots[active].norm + 0.5f);
    if (w > 0) gfx_rect(dl, x1 - 5, y1 - 16 - w, x1 - 3, y1 - 16, t->red,
                        UI_ROLE_NOW);
}

static void draw_params(ui_dl_t *dl, const ui_theme_t *t, const ui_ctx_t *c)
{
    ui_knob_slot_t slots[15];
    int board = ui_fxpage_active_board();
    char ctx[32];
    int active = (int)s.hl;

    (void)ui_fxpage_knob_map((ui_ctx_t *)c, 0, slots);
    if (s.root == 0)
        ui_snprintf(ctx, sizeof ctx, "T%02d %s", (int)s.track + 1,
                    s_board_names[board]);
    else if (s.root == 1)
        ui_snprintf(ctx, sizeof ctx, "T%02d DUCKER", (int)s.track + 1);
    else
        ui_snprintf(ctx, sizeof ctx, "MASTER %s", s_board_names[board]);
    if (s.bypass) {
        gfx_text(dl, UI_MODE_X, 34, UI_FONT_BT_9, t->ink, "BYPASS",
                 UI_ROLE_INK);
        gfx_text(dl, UI_MODE_X + 48, 34, UI_FONT_BT_9, t->grey, ctx,
                 UI_ROLE_GREY);
    } else {
        gfx_text(dl, UI_MODE_X, 34, UI_FONT_BT_9, t->ink, ctx, UI_ROLE_INK);
    }
    ui_mode_knob_board(dl, t, slots, active, NULL, NULL);
    mark_active_tile(dl, t, slots, active);
}

void ui_fxpage_draw(ui_ctx_t *c)
{
    const ui_theme_t *t = ui_mode_theme_bt(c);

    if (!c || !c->dl) return;
    ensure_ready();
    meter_read();
    bt_frame_page((int)s.level + 1, 3);
    sync_ctx(c);
    if (s.level == 0) draw_c1(c->dl, t, c);
    else if (s.level == 1) draw_c2(c->dl, t);
    else draw_params(c->dl, t, c);
}

void ui_fxpage_leds(ui_ctx_t *c, uint8_t led[8][16])
{
    int have;
    int sel = c ? c->track : -1;

    if (!led) return;
    memset(led, 0, 8 * 16);
    have = s.meter && telemetry_read(s.meter, &s.snap) == 0;
    for (int col = 0; col < 16; col++) {
        float p = have ? s.snap.track_peak[col] : 0.0f;
        float db;
        int h;

        if (!(p > 0.0f) || p != p) continue;
        db = 20.0f * fast_log10f(p);
        if (db < -60.0f) db = -60.0f;
        if (db > 0.0f) db = 0.0f;
        h = (int)((db + 60.0f) * (8.0f / 60.0f) + 0.5f);
        if (h < 0) h = 0;
        if (h > 8) h = 8;
        for (int i = 0; i < h; i++) {
            int row = 7 - i;

            led[row][col] = ui_led_make(col, i >= 6 || col == sel, 0);
        }
    }
}
