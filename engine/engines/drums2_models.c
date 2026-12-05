#include "drums2_models.h"

#include "../dsp_lut.h"

/* ------------------------------------------------------------- models --- */
const drum_model_desc_t drum_models[DRUM_MODEL_COUNT] = {
    { DRUM_MODEL_KICK,    "Kick",        "KICK", "KICK",
      "Overtones",   "Sine -> 2nd/3rd Saturated",
      "Sub-Punch",   "Low Bloom & 2nd Dip" },
    { DRUM_MODEL_SNARE,   "Snare",       "SNAR", "SNARE",
      "Shell Ratio", "Tight Marching <-> Hollow",
      "Wire Tension","Crisp Wires <-> Loose Rattle" },
    { DRUM_MODEL_CLAP,    "Clap",        "CLAP", "CLAP",
      "Clap Spread", "Bandpass Resonance Width",
      "Multi-Flam",  "2 to 5 Micro-Bursts" },
    { DRUM_MODEL_C_HAT,   "Closed Hat",  "CHAT", "C-HAT",
      "Metal Detune","6-Osc 808 <-> Trashy",
      "Metal Ring",  "Filtered Noise <-> Clang" },
    { DRUM_MODEL_O_HAT,   "Open Hat",    "OHAT", "O-HAT",
      "Metal Detune","6-Osc 808 <-> Trashy",
      "Metal Ring",  "Filtered Noise <-> Clang" },
    { DRUM_MODEL_TOM,     "Tom",         "TOM",  "TOM",
      "Rim Overtones","Pure Head <-> Inharmonic",
      "Head Tension","Pitch Rebound & Shell" },
    { DRUM_MODEL_RIM,     "Rim / Clave", "RIM",  "RIM",
      "Twin Interval","Woodblock <-> Rimshot",
      "Shell Ring",  "Dry Wood <-> Hollow Ping" },
    { DRUM_MODEL_FM_PERC, "FM Perc",     "FMP",  "FM PERC",
      "FM Ratio",    "Harmonic <-> Bell / Gong",
      "FM Chaos",    "Clean Mallet <-> Industrial" }
};

/* ------------------------------------------------------------ params --- */
const drum_param_desc_t drum_params[DRUM_PARAM_COUNT] = {
    /* CORE: pitch, model, three-layer mix, time & colour. */
    { DRUM_PARAM_TUNE,       "tune",       "TUNE",  "Tune",        30.0f,  900.0f, 1.0f,   52.0f,  DRUM_FMT_HZ },
    { DRUM_PARAM_P_ENV,      "p_env",      "P ENV", "Pitch Env",   -24.0f, 48.0f,  1.0f,   34.0f,  DRUM_FMT_SEMI },
    { DRUM_PARAM_P_DEC,      "p_dec",      "P DEC", "Pitch Decay",  0.005f, 0.5f,  0.005f, 0.065f, DRUM_FMT_MS },
    { DRUM_PARAM_HARM,       "harm",       "HARM",  "Harmonics",    0.0f,  1.0f,   0.01f,  0.24f,  DRUM_FMT_PCT },
    { DRUM_PARAM_MODEL,      "model",      "MODEL", "Drum Model",   0.0f,  7.0f,   1.0f,   0.0f,   DRUM_FMT_MODEL },
    { DRUM_PARAM_BODY_LVL,   "body_lvl",   "BODY",  "Body Level",   0.0f,  1.0f,   0.01f,  0.94f,  DRUM_FMT_PCT },
    { DRUM_PARAM_CLICK_LVL,  "click_lvl",  "CLICK", "Click Level",  0.0f,  1.0f,   0.01f,  0.42f,  DRUM_FMT_PCT },
    { DRUM_PARAM_NOISE_LVL,  "noise_lvl",  "NOISE", "Noise Level",  0.0f,  1.0f,   0.01f,  0.08f,  DRUM_FMT_PCT },
    { DRUM_PARAM_CHAR,       "char",       "CHAR",  "Character",    0.0f,  1.0f,   0.01f,  0.58f,  DRUM_FMT_PCT },
    { DRUM_PARAM_DRIVE,      "drive",      "DRIVE", "Drive",        0.0f,  1.0f,   0.01f,  0.28f,  DRUM_FMT_PCT },
    { DRUM_PARAM_BODY_DEC,   "body_dec",   "B DEC", "Body Decay",   0.015f, 2.0f,  0.005f, 0.42f,  DRUM_FMT_MS },
    { DRUM_PARAM_CLICK_TONE, "click_tone", "C TON", "Click Tone",   0.0f,  1.0f,   0.01f,  0.48f,  DRUM_FMT_CLICKTONE },
    { DRUM_PARAM_NOISE_DEC,  "noise_dec",  "N DEC", "Noise Decay",  0.015f, 2.0f,  0.005f, 0.06f,  DRUM_FMT_MS },
    { DRUM_PARAM_NOISE_COL,  "noise_col",  "N COL", "Noise Color",  0.0f,  1.0f,   0.01f,  0.35f,  DRUM_FMT_COLOR },
    { DRUM_PARAM_TIGHT,      "tight",      "TIGHT", "Tightness",    0.0f,  1.0f,   0.01f,  0.50f,  DRUM_FMT_TIGHT },
    /* DYNAMICS: shape, trigger, velocity matrix, organic & grit. */
    { DRUM_PARAM_ATK,        "atk",        "ATK",   "Attack",       0.0f,  0.12f,  0.002f, 0.002f, DRUM_FMT_MS },
    { DRUM_PARAM_BODY_SNAP,  "body_snap",  "B SNP", "Body Snap",    0.0f,  1.0f,   0.01f,  0.32f,  DRUM_FMT_SNAP },
    { DRUM_PARAM_NOISE_SNAP, "noise_snap", "N SNP", "Noise Snap",   0.0f,  1.0f,   0.01f,  0.38f,  DRUM_FMT_SNAP },
    { DRUM_PARAM_FLAM,       "flam",       "FLAM",  "Flam / Delay", 0.0f,  0.08f,  0.001f, 0.0f,   DRUM_FMT_FLAM },
    { DRUM_PARAM_TRIG,       "trig",       "TRIG",  "Trigger Mode", 0.0f,  2.0f,   1.0f,   0.0f,   DRUM_FMT_TRIG },
    { DRUM_PARAM_VEL_LVL,    "vel_lvl",    "V LVL", "Vel -> Level", 0.0f,  1.0f,   0.01f,  0.75f,  DRUM_FMT_PCT },
    { DRUM_PARAM_VEL_PITCH,  "vel_pitch",  "V PTC", "Vel -> Pitch", 0.0f,  1.0f,   0.01f,  0.28f,  DRUM_FMT_PCT },
    { DRUM_PARAM_VEL_CLICK,  "vel_click",  "V CLK", "Vel -> Click", 0.0f,  1.0f,   0.01f,  0.62f,  DRUM_FMT_PCT },
    { DRUM_PARAM_VEL_DEC,    "vel_dec",    "V DEC", "Vel -> Decay", 0.0f,  1.0f,   0.01f,  0.35f,  DRUM_FMT_PCT },
    { DRUM_PARAM_ACCENT,     "accent",     "ACCNT", "Accent",       0.0f,  1.0f,   0.01f,  0.40f,  DRUM_FMT_PCT },
    { DRUM_PARAM_HUMAN,      "human",      "HUMAN", "Humanize",     0.0f,  1.0f,   0.01f,  0.18f,  DRUM_FMT_PCT },
    { DRUM_PARAM_DRIFT,      "drift",      "DRIFT", "Tone Drift",   0.0f,  1.0f,   0.01f,  0.15f,  DRUM_FMT_PCT },
    { DRUM_PARAM_GRIT,       "grit",       "GRIT",  "Grit / Crush", 0.0f,  1.0f,   0.01f,  0.10f,  DRUM_FMT_PCT },
    { DRUM_PARAM_PAN,        "pan",        "PAN",   "Stereo Pan",   0.0f,  1.0f,   0.01f,  0.50f,  DRUM_FMT_PAN },
    { DRUM_PARAM_RAND,       "rand",       "RAND",  "Randomizer",   0.0f,  100.0f, 1.0f,   0.0f,   DRUM_FMT_SEED }
};

const int8_t drum_page_core[DRUM_PAGE_KNOBS] = {
    DRUM_PARAM_TUNE, DRUM_PARAM_P_ENV, DRUM_PARAM_P_DEC, DRUM_PARAM_HARM,
    DRUM_PARAM_MODEL, DRUM_PARAM_BODY_LVL, DRUM_PARAM_CLICK_LVL,
    DRUM_PARAM_NOISE_LVL, DRUM_PARAM_CHAR, DRUM_PARAM_DRIVE,
    DRUM_PARAM_BODY_DEC, DRUM_PARAM_CLICK_TONE, DRUM_PARAM_NOISE_DEC,
    DRUM_PARAM_NOISE_COL, DRUM_PARAM_TIGHT
};

const int8_t drum_page_dynamics[DRUM_PAGE_KNOBS] = {
    DRUM_PARAM_ATK, DRUM_PARAM_BODY_SNAP, DRUM_PARAM_NOISE_SNAP,
    DRUM_PARAM_FLAM, DRUM_PARAM_TRIG, DRUM_PARAM_VEL_LVL,
    DRUM_PARAM_VEL_PITCH, DRUM_PARAM_VEL_CLICK, DRUM_PARAM_VEL_DEC,
    DRUM_PARAM_ACCENT, DRUM_PARAM_HUMAN, DRUM_PARAM_DRIFT,
    DRUM_PARAM_GRIT, -1 /* was PAN: MIX PAN is the one pan */, DRUM_PARAM_RAND
};

const drum_model_desc_t *drum_model_desc(int model)
{
    if (model < 0 || model >= DRUM_MODEL_COUNT) return &drum_models[0];
    return &drum_models[model];
}

const drum_param_desc_t *drum_param_desc(int id)
{
    if (id < 0 || id >= DRUM_PARAM_COUNT) return NULL;
    return &drum_params[id];
}

/* ------------------------------------------- per-model default patch --- */
/* The mockup's defaults{} rows: tune, pEnv, pDec, harm, bLvl, cLvl, nLvl,
 * char, drive, bDec, cTon, nDec, nCol, tight. */
static const float model_core_defaults[DRUM_MODEL_COUNT][14] = {
    { 52.0f,  34.0f, 0.065f, 0.24f, 0.94f, 0.42f, 0.08f, 0.58f, 0.28f, 0.42f,  0.48f, 0.06f,  0.35f, 0.50f },
    { 185.0f, 14.0f, 0.035f, 0.46f, 0.78f, 0.56f, 0.84f, 0.62f, 0.22f, 0.19f,  0.72f, 0.28f,  0.68f, 0.48f },
    { 420.0f, 4.0f,  0.020f, 0.55f, 0.28f, 0.68f, 0.92f, 0.66f, 0.18f, 0.12f,  0.78f, 0.34f,  0.64f, 0.46f },
    { 640.0f, 0.0f,  0.015f, 0.52f, 0.45f, 0.62f, 0.86f, 0.72f, 0.12f, 0.06f,  0.88f, 0.075f, 0.86f, 0.34f },
    { 620.0f, 0.0f,  0.020f, 0.58f, 0.52f, 0.55f, 0.90f, 0.78f, 0.16f, 0.38f,  0.82f, 0.52f,  0.84f, 0.62f },
    { 118.0f, 20.0f, 0.090f, 0.36f, 0.92f, 0.48f, 0.16f, 0.50f, 0.18f, 0.36f,  0.52f, 0.11f,  0.42f, 0.52f },
    { 510.0f, 6.0f,  0.018f, 0.64f, 0.84f, 0.88f, 0.22f, 0.44f, 0.24f, 0.085f, 0.85f, 0.05f,  0.72f, 0.36f },
    { 240.0f, 18.0f, 0.055f, 0.68f, 0.88f, 0.54f, 0.25f, 0.64f, 0.32f, 0.32f,  0.74f, 0.18f,  0.62f, 0.50f }
};

void drum_model_defaults(int model, float out[DRUM_PARAM_COUNT])
{
    int i;

    if (!out) return;
    if (model < 0 || model >= DRUM_MODEL_COUNT) model = 0;

    for (i = 0; i < DRUM_PARAM_COUNT; i++) out[i] = drum_params[i].def;
    out[DRUM_PARAM_TUNE]       = model_core_defaults[model][0];
    out[DRUM_PARAM_P_ENV]      = model_core_defaults[model][1];
    out[DRUM_PARAM_P_DEC]      = model_core_defaults[model][2];
    out[DRUM_PARAM_HARM]       = model_core_defaults[model][3];
    out[DRUM_PARAM_BODY_LVL]   = model_core_defaults[model][4];
    out[DRUM_PARAM_CLICK_LVL]  = model_core_defaults[model][5];
    out[DRUM_PARAM_NOISE_LVL]  = model_core_defaults[model][6];
    out[DRUM_PARAM_CHAR]       = model_core_defaults[model][7];
    out[DRUM_PARAM_DRIVE]      = model_core_defaults[model][8];
    out[DRUM_PARAM_BODY_DEC]   = model_core_defaults[model][9];
    out[DRUM_PARAM_CLICK_TONE] = model_core_defaults[model][10];
    out[DRUM_PARAM_NOISE_DEC]  = model_core_defaults[model][11];
    out[DRUM_PARAM_NOISE_COL]  = model_core_defaults[model][12];
    out[DRUM_PARAM_TIGHT]      = model_core_defaults[model][13];
    out[DRUM_PARAM_MODEL]      = (float)model;
}

/* --------------------------------------------------------- randomizer --- */
/* Mulberry32, the mockup's PRNG: the 32-bit multiply is Math.imul. */
typedef struct {
    uint32_t a;
} drum_rng_t;

static uint32_t drum_mulberry(drum_rng_t *r)
{
    uint32_t t;

    r->a += 0x6D2B79F5u;
    t = r->a;
    t = (t ^ (t >> 15)) * (t | 1u);
    t ^= t + (t ^ (t >> 7)) * (t | 61u);
    return t ^ (t >> 14);
}

static float drum_rng_unit(drum_rng_t *r)
{
    return (float)(drum_mulberry(r) >> 8) * (1.0f / 16777216.0f);
}

static float drum_jitter(drum_rng_t *r, float base, float span,
                         float lo, float hi)
{
    float v = base + (drum_rng_unit(r) * 2.0f - 1.0f) * span;

    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return v;
}

static float drum_round_steps(float v, float scale)
{
    if (v >= 0.0f) return (float)(int)(v * scale + 0.5f) / scale;
    return -(float)(int)(-v * scale + 0.5f) / scale;
}

void drum_randomize(int model, int step, float out[DRUM_PARAM_COUNT])
{
    drum_rng_t rng;
    float seed;
    float base[14];
    float v;

    if (!out) return;
    if (model < 0 || model >= DRUM_MODEL_COUNT) model = 0;
    step = (step > 0) ? step : 0;
    if (step == 0) return;             /* SEED 0: leave the patch alone */

    /* round(step)*9973 + (model+1)*131 + 17, as in the mockup.  The seed is
     * small enough that the float holds it exactly; the PRNG is integer. */
    seed = (float)(step * 9973 + (model + 1) * 131 + 17);
    rng.a = (uint32_t)seed;

    for (int i = 0; i < 14; i++) base[i] = model_core_defaults[model][i];

    out[DRUM_PARAM_TUNE] = drum_round_steps(
        drum_jitter(&rng, base[0], base[0] * 0.28f, 30.0f, 900.0f), 1.0f);
    out[DRUM_PARAM_P_ENV] = drum_round_steps(
        drum_jitter(&rng, base[1], 14.0f, -12.0f, 48.0f), 1.0f);
    out[DRUM_PARAM_P_DEC] = drum_round_steps(
        drum_jitter(&rng, base[2], 0.06f, 0.008f, 0.4f), 1000.0f);
    out[DRUM_PARAM_HARM] = drum_round_steps(drum_rng_unit(&rng), 100.0f);
    out[DRUM_PARAM_CHAR] = drum_round_steps(drum_rng_unit(&rng), 100.0f);
    out[DRUM_PARAM_BODY_LVL] = drum_round_steps(
        drum_jitter(&rng, base[4], 0.22f, 0.25f, 1.0f), 100.0f);
    out[DRUM_PARAM_CLICK_LVL] = drum_round_steps(
        drum_jitter(&rng, base[5], 0.32f, 0.05f, 1.0f), 100.0f);
    out[DRUM_PARAM_NOISE_LVL] = drum_round_steps(
        drum_jitter(&rng, base[6], 0.25f, 0.02f, 1.0f), 100.0f);
    out[DRUM_PARAM_DRIVE] = drum_round_steps(drum_rng_unit(&rng) * 0.72f, 100.0f);
    out[DRUM_PARAM_BODY_DEC] = drum_round_steps(
        drum_jitter(&rng, base[9], base[9] * 0.45f, 0.02f, 1.5f), 1000.0f);
    out[DRUM_PARAM_CLICK_TONE] = drum_round_steps(drum_rng_unit(&rng), 100.0f);
    out[DRUM_PARAM_NOISE_DEC] = drum_round_steps(
        drum_jitter(&rng, base[11], base[11] * 0.45f, 0.02f, 1.4f), 1000.0f);
    out[DRUM_PARAM_NOISE_COL] = drum_round_steps(
        drum_jitter(&rng, base[12], 0.28f, 0.05f, 0.95f), 100.0f);
    out[DRUM_PARAM_TIGHT] = drum_round_steps(
        0.25f + drum_rng_unit(&rng) * 0.5f, 100.0f);
    out[DRUM_PARAM_BODY_SNAP] = drum_round_steps(
        0.15f + drum_rng_unit(&rng) * 0.7f, 100.0f);
    out[DRUM_PARAM_NOISE_SNAP] = drum_round_steps(
        0.15f + drum_rng_unit(&rng) * 0.7f, 100.0f);
    v = drum_rng_unit(&rng);
    if (v < 0.6f) v = drum_rng_unit(&rng) * 0.2f;
    else v = drum_rng_unit(&rng) * 0.75f;
    out[DRUM_PARAM_GRIT] = drum_round_steps(v, 100.0f);
}

