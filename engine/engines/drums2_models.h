#ifndef ENGINE_DRUMS2_MODELS_H
#define ENGINE_DRUMS2_MODELS_H

/* Drum engine, shared model + parameter metadata.
 *
 * This is the single list both the DSP (engine/engines/drums2.c) and the UI
 * (SOUND pages, twist overlays) use.  The canonical control surface is the
 * mockup's two pages of fifteen knobs:
 * the same 30 parameters exist for all eight models, and a model change loads
 * that model's defaults.  Parameter ids are the declaration order below and
 * are stable; nothing outside this table is a drum parameter.
 *
 * Plain C11, no libplay and no floating-point libm: it is safe to include
 * from the engine, the model/project layer and the UI.
 */

#include <stddef.h>
#include <stdint.h>

#define DRUM_MODEL_COUNT 8
#define DRUM_PARAM_COUNT 30
#define DRUM_PAGE_KNOBS  15
#define DRUM_PAGE_COUNT  2

enum {
    DRUM_MODEL_KICK = 0,
    DRUM_MODEL_SNARE,
    DRUM_MODEL_CLAP,
    DRUM_MODEL_C_HAT,
    DRUM_MODEL_O_HAT,
    DRUM_MODEL_TOM,
    DRUM_MODEL_RIM,
    DRUM_MODEL_FM_PERC
};

/* Parameter ids, CORE page first (K1..K15), then DYNAMICS (K1..K15). */
enum {
    DRUM_PARAM_TUNE = 0,
    DRUM_PARAM_P_ENV,
    DRUM_PARAM_P_DEC,
    DRUM_PARAM_HARM,
    DRUM_PARAM_MODEL,
    DRUM_PARAM_BODY_LVL,
    DRUM_PARAM_CLICK_LVL,
    DRUM_PARAM_NOISE_LVL,
    DRUM_PARAM_CHAR,
    DRUM_PARAM_DRIVE,
    DRUM_PARAM_BODY_DEC,
    DRUM_PARAM_CLICK_TONE,
    DRUM_PARAM_NOISE_DEC,
    DRUM_PARAM_NOISE_COL,
    DRUM_PARAM_TIGHT,
    DRUM_PARAM_ATK,
    DRUM_PARAM_BODY_SNAP,
    DRUM_PARAM_NOISE_SNAP,
    DRUM_PARAM_FLAM,
    DRUM_PARAM_TRIG,
    DRUM_PARAM_VEL_LVL,
    DRUM_PARAM_VEL_PITCH,
    DRUM_PARAM_VEL_CLICK,
    DRUM_PARAM_VEL_DEC,
    DRUM_PARAM_ACCENT,
    DRUM_PARAM_HUMAN,
    DRUM_PARAM_DRIFT,
    DRUM_PARAM_GRIT,
    DRUM_PARAM_PAN,         /* reserved: hidden and ignored (MIX PAN) */
    DRUM_PARAM_RAND
};

/* Trigger mode (DRUM_PARAM_TRIG). */
enum {
    DRUM_TRIG_ONE_SHOT = 0,
    DRUM_TRIG_GATE,
    DRUM_TRIG_CHOKE,
    DRUM_TRIG_COUNT
};

/* Value formatter the OLED overlay uses.  Kept as data, not code, so the UI
 * can draw the same units as the mockup without a second table. */
enum {
    DRUM_FMT_HZ = 0,
    DRUM_FMT_SEMI,
    DRUM_FMT_MS,
    DRUM_FMT_PCT,
    DRUM_FMT_MODEL,
    DRUM_FMT_SNAP,
    DRUM_FMT_TIGHT,
    DRUM_FMT_PAN,
    DRUM_FMT_COLOR,
    DRUM_FMT_CLICKTONE,
    DRUM_FMT_FLAM,
    DRUM_FMT_TRIG,
    DRUM_FMT_SEED
};

typedef struct {
    uint8_t id;
    const char *name;       /* canonical engine parameter name */
    const char *code;       /* 5-character OLED code, e.g. "P ENV" */
    const char *label;      /* page label, e.g. "Pitch Env" */
    float min;
    float max;
    float step;
    float def;              /* model 0 (KICK) default; see table below */
    uint8_t fmt;
} drum_param_desc_t;

typedef struct {
    uint8_t id;
    const char *name;       /* "Kick", "FM Perc" */
    const char *short_name; /* "KICK", "FMP" (<= 5 characters) */
    const char *id_name;    /* "KICK", "FM PERC" (the mockup's pill text) */
    const char *harm_label;
    const char *harm_desc;
    const char *char_label;
    const char *char_desc;
} drum_model_desc_t;

extern const drum_model_desc_t drum_models[DRUM_MODEL_COUNT];
extern const drum_param_desc_t drum_params[DRUM_PARAM_COUNT];

/* Parameter ids for the two 15-knob pages (CORE, DYNAMICS). */
extern const int8_t drum_page_core[DRUM_PAGE_KNOBS];
extern const int8_t drum_page_dynamics[DRUM_PAGE_KNOBS];

const drum_model_desc_t *drum_model_desc(int model);
const drum_param_desc_t *drum_param_desc(int id);

/* The model's default patch for all 30 parameters: the mockup's per-model
 * CORE values, the model id, and the mockup's global DYNAMICS defaults.
 * The engine applies this on a MODEL parameter change; the UI uses it for
 * the knob double-click reset. */
void drum_model_defaults(int model, float out[DRUM_PARAM_COUNT]);

/* Deterministic model-locked randomizer (as in the mockup): Mulberry32 with
 * the mockup's integer seed  round(step)*9973 + (model+1)*131 + 17, jittering
 * the model defaults.  Seed 0 is "leave alone" and returns without touching
 * out[].  For step != 0 the result is a pure function of (model, step) given
 * the same untouched DYNAMICS values in out[] (atk..pan are not randomized,
 * exactly as in the mockup).  Pure integer/float32 arithmetic: same seed and
 * model give the same patch on the PC and on the MK66. */
void drum_randomize(int model, int step, float out[DRUM_PARAM_COUNT]);

#endif /* ENGINE_DRUMS2_MODELS_H */
