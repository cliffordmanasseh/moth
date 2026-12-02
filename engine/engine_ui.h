#ifndef ENGINE_UI_H
#define ENGINE_UI_H

/* Read-only UI data for the graphical engine screens.
 *
 * Header-only on purpose: the UI calls these a few dozen times per frame and
 * the firmware is flash-tight, so no new .text is pulled in unless a screen
 * uses a getter.  All functions are pure: a type + a params[] block, no
 * engine/voice state and no allocation.  They mirror the DSP parameter
 * tables in the per-engine sources; tests/test_engine.c checks the ids. */

#include <string.h>

#include "engine.h"
#include "engine/dsp_lut.h"
#include "engine/osc_table.h"
#include "engine/sine_table.h"
#include "engine/engines/drums2.h"
#include "engine/engines/fm.h"
#include "engine/engines/sample.h"

/* Franchise-free name lookup: parameter ids are stable, names are not. */
static inline int engine_ui_param_id(int type, const char *name)
{
    const engine_vtable_t *vt = engine_type(type);
    int i;

    if (!vt || !name) return -1;
    for (i = 0; i < (int)vt->param_count; i++)
        if (vt->param_info[i].name &&
            strcmp(vt->param_info[i].name, name) == 0)
            return (int)vt->param_info[i].id;
    return -1;
}

static inline int engine_ui_param_suffix(int type, const char *prefix,
                                         int digit)
{
    const engine_vtable_t *vt = engine_type(type);
    char name[18];
    size_t n = 0;
    int i;

    if (!vt || !prefix) return -1;
    while (n + 1u < sizeof name && prefix[n]) {
        name[n] = prefix[n];
        n++;
    }
    if (n + 1u >= sizeof name) return -1;
    name[n++] = (char)('0' + (digit % 10));
    name[n] = '\0';
    for (i = 0; i < (int)vt->param_count; i++)
        if (vt->param_info[i].name &&
            strcmp(vt->param_info[i].name, name) == 0)
            return (int)vt->param_info[i].id;
    return -1;
}

/* Envelope curve.  which 0 = amp, 1 = filter (Subtractive), 0..3 = operator
 * (FM).  out = {attack, decay, sustain,
 * release} in seconds / 0..1.  Returns 0, or -1 when the engine has no such
 * envelope. */
static inline int engine_env_shape(int type, const float *params, int which,
                                   float out[4])
{
    const engine_vtable_t *vt = engine_type(type);
    const char *names[4];
    int ids[4];
    int i;

    if (!vt || !params || !out || which < 0) return -1;
    if (vt->name && strcmp(vt->name, "fm") == 0) {
        if (which > 3) return -1;
        ids[0] = engine_ui_param_suffix(type, "attack", which + 1);
        ids[1] = engine_ui_param_suffix(type, "decay", which + 1);
        ids[2] = engine_ui_param_suffix(type, "sustain", which + 1);
        ids[3] = engine_ui_param_suffix(type, "release", which + 1);
    } else if (vt->name && strcmp(vt->name, "wavetable") == 0) {
        if (which > 1) return -1;
        names[0] = which ? "filter_attack" : "amp_attack";
        names[1] = which ? "filter_decay" : "amp_decay";
        names[2] = which ? "filter_sustain" : "amp_sustain";
        names[3] = which ? "filter_release" : "amp_release";
        for (i = 0; i < 4; i++)
            ids[i] = engine_ui_param_id(type, names[i]);
    } else {
        if (which != 0) return -1;
        names[0] = "attack";
        names[1] = "decay";
        names[2] = "sustain";
        names[3] = "release";
        for (i = 0; i < 4; i++)
            ids[i] = engine_ui_param_id(type, names[i]);
    }
    for (i = 0; i < 4; i++) {
        if (ids[i] < 0) return -1;
        out[i] = params[ids[i]];
    }
    return 0;
}

/* FM routing: the engine's own algorithm table (engine/engines/fm.h),
 * the single source of truth.  Algorithms 0..15. */
typedef fm_algorithm_t engine_ui_fm_algo_t;

static inline const engine_ui_fm_algo_t *engine_ui_fm_algo(int algorithm)
{
    if (algorithm < 0 || algorithm >= FM_ALGORITHM_COUNT) return NULL;
    return &fm_algorithms[algorithm];
}

/* Operator field ids: 0 ratio, 1 level, 2 attack, 3 decay, 4 sustain,
 * 5 release.  Uses the FM parameter table's declared order (alg,
 * ratio1..4, level1..4, feedback, attack1..4, ...). */
static inline int engine_ui_fm_op_param(int op, int field)
{
    static const uint8_t base[6] = { 1u, 5u, 10u, 14u, 18u, 22u };

    if (op < 0 || op > 3 || field < 0 || field > 5) return -1;
    return (int)base[field] + op;
}

/* Drums (old 3-voice): the model is chosen by note; the UI shows the name. */
static inline int engine_ui_drums_model(int note)
{
    switch (note) {
    case 35: case 36: return 0;             /* kick */
    case 37: case 38: case 39: case 40: return 1; /* snare */
    case 42: case 44: return 2;             /* closed hat */
    case 46: case 49: return 3;             /* open hat */
    default: return 2;
    }
}

static inline const char *engine_ui_drums_model_name(int model)
{
    switch (model) {
    case 0: return "KICK";
    case 1: return "SNARE";
    case 2: return "HAT CL";
    case 3: return "HAT OP";
    default: return "---";
    }
}

/* Drums2: the eight canonical models (drums2_models.h).  One model per track;
 * the SOUND pages print the id name and the adaptive HARM/CHAR labels. */
static inline int engine_ui_drums2_model_count(void)
{
    return DRUM_MODEL_COUNT;
}

static inline const char *engine_ui_drums2_model_name(int model)
{
    return drum_model_desc(model)->id_name;
}

static inline const char *engine_ui_drums2_model_short_name(int model)
{
    return drum_model_desc(model)->short_name;
}

static inline const char *engine_ui_drums2_harm_label(int model)
{
    return drum_model_desc(model)->harm_label;
}

static inline const char *engine_ui_drums2_char_label(int model)
{
    return drum_model_desc(model)->char_label;
}

/* Hats choke each other by default (C-HAT and O-HAT share group 1); every
 * other model only chokes in TRIG=CHOKE (group 2). */
static inline int engine_ui_drums2_choke(int model)
{
    return (model == DRUM_MODEL_C_HAT || model == DRUM_MODEL_O_HAT) ? 1 : 0;
}

/* Sample-playhead position 0..1 for the first active sample voice on a track.
 * Returns 0 and writes pos01, or -1 when the track has no sample voice. */
static inline int engine_ui_sample_playhead(const engine_t *e, int track,
                                            float *pos01)
{
    int i;

    if (!e || !pos01 || track < 0 || track >= ENGINE_MAX_TRACKS) return -1;
    for (i = 0; i < (int)e->max_voices && i < ENGINE_MAX_VOICES; i++) {
        const engine_voice_t *v = &e->voices[i];
        uint32_t pos, frames;

        if (!v->active || v->retiring) continue;
        if (v->render_track != track || v->vt != &engine_sample) continue;
        if (sample_voice_playhead(v->state, &pos, &frames) != 0) continue;
        *pos01 = (float)pos / (float)frames;
        return 0;
    }
    return -1;
}

#endif /* ENGINE_UI_H */
