#include "ui_knobs.h"
#include "model/autom.h"
#include "rt/tempo.h"
#include "rt/fastmath.h"
#include "engine.h"
#include "rt/cmd.h"
#include "seq/harmony/scales.h"
#include "seq/types.h"
#include "step_lane.h"
#include "gen_board.h"

#include <ctype.h>
#include <math.h>
#include "ui/ui_fmt.h"
#include <string.h>

#if defined(__arm__)
#define UI_KNOB_SDRAM __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define UI_KNOB_SDRAM
#endif

/* Contextual knob state kept in SDRAM so stack frames stay small under the
 * project's 256-byte stack-local cap. */
static const ui_knob_env_t *s_env UI_KNOB_SDRAM;

void ui_knobs_attach(const ui_knob_env_t *env)
{
    s_env = env;
}

int ui_knob_is_fixed(int knob)
{
    return knob == 0 || knob == 5;
}

static float clamp01(float v)
{
    if (!(v >= 0.0f)) return 0.0f;   /* also maps NaN ("no value") to 0 */
    if (v > 1.0f) return 1.0f;
    return v;
}

static int clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void slot_clear(ui_knob_slot_t *s)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    ui_snprintf(s->label, sizeof s->label, "-");
    ui_snprintf(s->value, sizeof s->value, "-");
    s->norm = 0.0f;
    s->mapped = 0;
    s->field = -1;
}

static void slot_set_field(ui_knob_slot_t *s, const char *label,
                           const char *value, float norm, int field)
{
    int i;
    if (!s) return;
    memset(s, 0, sizeof *s);
    if (label && label[0]) {
        for (i = 0; i < (int)sizeof(s->label) - 1 && label[i]; i++) {
            unsigned char ch = (unsigned char)label[i];
            if (ch == '_') ch = ' ';
            else ch = (unsigned char)toupper(ch);
            s->label[i] = (char)ch;
        }
        s->label[i] = '\0';
    } else {
        ui_snprintf(s->label, sizeof s->label, "-");
    }
    ui_snprintf(s->value, sizeof s->value, "%s",
             (value && value[0]) ? value : "-");
    s->norm = clamp01(norm);
    s->mapped = 1;
    s->field = (int8_t)field;
}

static void slot_set(ui_knob_slot_t *s, const char *label,
                     const char *value, float norm)
{
    slot_set_field(s, label, value, norm, -1);
}

static void fmt_fixed1(char *out, size_t cap, float v)
{
    int neg = v < 0.0f;
    float av = neg ? -v : v;
    int t = (int)(av * 10.0f + 0.5f);
    if (t == 0) neg = 0;
    ui_snprintf(out, cap, "%s%d.%d", neg ? "-" : "", t / 10, t % 10);
}

static void fmt_db(char *out, size_t cap, float linear)
{
    float db = linear > 0.001f ? 20.0f * fast_log10f(linear) : -60.0f;
    int t;
    if (db < -59.9f) {
        ui_snprintf(out, cap, "-INF");
        return;
    }
    t = (int)(db * 10.0f + (db >= 0.0f ? 0.5f : -0.5f));
    ui_snprintf(out, cap, "%s%d.%ddB", t < 0 ? "-" : "",
             (t < 0 ? -t : t) / 10, (t < 0 ? -t : t) % 10);
}

static void fmt_pan(char *out, size_t cap, float pan)
{
    if (fast_fabsf(pan) < 0.03f) {
        ui_snprintf(out, cap, "C");
    } else if (pan < 0.0f) {
        ui_snprintf(out, cap, "L%d", (int)(-pan * 50.0f + 0.5f));
    } else {
        ui_snprintf(out, cap, "R%d", (int)(pan * 50.0f + 0.5f));
    }
}

/* A discrete parameter whose unit string lists alternatives
 * ("BYPASS/LP/BP/HP/COMB") prints the selected name, never its index. */
static int eng_legend(const char *unit, int idx, char *out, size_t cap)
{
    const char *p = unit;

    if (!unit || !strchr(unit, '/')) return 0;
    while (p && *p && idx-- > 0) p = strchr(p, '/'), p = p ? p + 1 : NULL;
    if (!p || !*p) {
        /* Out of range: show the last alternative, not a blank. */
        p = unit;
        while (strchr(p, '/')) p = strchr(p, '/') + 1;
    }
    {
        size_t n = 0;

        while (p[n] && p[n] != '/' && n + 1 < cap) {
            char ch = p[n];

            if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
            out[n] = ch;
            n++;
        }
        out[n] = '\0';
    }
    return out[0] != '\0';
}

/* The one engine-parameter formatter used by every non-SOUND board (MIX,
 * AUTOM): the unit in the engine table is the unit in the popup and tile. */
void ui_knob_fmt_eng_val(char *out, size_t cap,
                         const engine_param_info_t *pi, float val)
{
    const char *u = pi && pi->unit ? pi->unit : "";
    int iv = (int)(val + (val >= 0.0f ? 0.5f : -0.5f));

    if (!out || cap == 0) return;
    if (!pi) {
        ui_snprintf(out, cap, "-");
        return;
    }
    if (pi->kind == ENGINE_PARAM_DISCRETE) {
        if (eng_legend(u, iv, out, cap)) return;
        if (u[0] && strcmp(u, "internal") != 0)
            ui_snprintf(out, cap, "%d%s%s", iv, strchr(u, '/') ? "" : " ", u);
        else
            ui_snprintf(out, cap, "%d", iv);
        return;
    }
    if (!u[0] || strcmp(u, "internal") == 0) {
        if (pi->max - pi->min <= 1.05f && pi->min >= 0.0f) {
            ui_snprintf(out, cap, "%d%%", (int)(val * 100.0f + 0.5f));
            return;
        }
        if (fast_fabsf(val) >= 100.0f) {
            ui_snprintf(out, cap, "%d", iv);
            return;
        }
        fmt_fixed1(out, cap, val);
        return;
    }
    if (strcmp(u, "Hz") == 0) {
        if (fast_fabsf(val) >= 1000.0f)
            ui_snprintf(out, cap, "%.1DkHz", ui_fix((val * 0.001f), 1));
        else
            ui_snprintf(out, cap, "%dHz", iv);
    } else if (strcmp(u, "s") == 0) {
        if (val < 0.9995f) ui_snprintf(out, cap, "%dms", (int)(val * 1000.0f + 0.5f));
        else ui_snprintf(out, cap, "%.2Ds", ui_fix(val, 2));
    } else if (strcmp(u, "ms") == 0) {
        ui_snprintf(out, cap, "%dms", iv);
    } else if (strcmp(u, "dB") == 0) {
        ui_snprintf(out, cap, "%.1DdB", ui_fix(val, 1));
    } else if (strcmp(u, "ct") == 0 || strcmp(u, "cents") == 0) {
        ui_snprintf(out, cap, "%+dct", iv);
    } else if (strcmp(u, "st") == 0 || strcmp(u, "semitone") == 0) {
        ui_snprintf(out, cap, "%+dst", iv);
    } else if (strcmp(u, "%") == 0) {
        ui_snprintf(out, cap, "%d%%", iv);
    } else if (strcmp(u, "x") == 0) {
        ui_snprintf(out, cap, "%.2Dx", ui_fix(val, 2));
    } else if (strcmp(u, "seed") == 0) {
        ui_snprintf(out, cap, "SEED %d", iv);
    } else if (strlen(u) <= 4) {
        ui_snprintf(out, cap, "%d %s", iv,
                    strchr(u, '/') ? "" : u);
    } else {
        ui_snprintf(out, cap, "%d", iv);
    }
}

static int find_param_names(int ttype, const char *const names[], int n)
{
    const engine_vtable_t *vt = engine_type(ttype);
    if (!vt) return -1;
    for (int j = 0; j < n; j++) {
        for (int i = 0; i < (int)vt->param_count; i++) {
            if (vt->param_info[i].name &&
                strcmp(vt->param_info[i].name, names[j]) == 0) {
                return vt->param_info[i].id;
            }
        }
    }
    return -1;
}

int ui_knob_find_filter_param(int engine_type_id)
{
    static const char *const k_names[] = {
        "cutoff", "flt_cut", "freq", "lp_cutoff"
    };
    return find_param_names(engine_type_id, k_names, 4);
}

int ui_knob_find_reso_param(int engine_type_id)
{
    static const char *const k_names[] = {
        "resonance", "res", "q"
    };
    return find_param_names(engine_type_id, k_names, 3);
}

int ui_knob_find_attack_param(int engine_type_id)
{
    static const char *const k_names[] = {
        "attack", "amp_attack", "amp_att", "amp_atk", "atk"
    };
    return find_param_names(engine_type_id, k_names,
                            (int)(sizeof k_names / sizeof k_names[0]));
}

int ui_knob_find_release_param(int engine_type_id)
{
    static const char *const k_names[] = {
        "release", "amp_release", "amp_rel", "rel"
    };
    return find_param_names(engine_type_id, k_names,
                            (int)(sizeof k_names / sizeof k_names[0]));
}

static int track_engine_of(const ui_ctx_t *c, int tr)
{
    if (c && c->p && tr >= 0 && tr < PROJ_TRACKS) {
        return (int)c->p->track[tr].engine;
    }
    return 0;
}

static float get_eng_val(const ui_ctx_t *c, int tr, int id)
{
    if (s_env && s_env->get_eng_param) {
        return s_env->get_eng_param(tr, id);
    }
    if (c && c->p && tr >= 0 && tr < PROJ_TRACKS && id >= 0 && id < PROJ_PARAMS) {
        return c->p->track[tr].param[id];
    }
    return 0.0f;
}

static float get_eng_norm(const ui_ctx_t *c, int tr, int tt, int id)
{
    const engine_param_info_t *pi = engine_param_info(tt, id);
    if (!pi) return 0.5f;
    return ui_knob_norm_range(get_eng_val(c, tr, id), pi->min, pi->max);
}

static void step_eng_param(ui_ctx_t *c, int tr, int tt, int id, int delta_steps)
{
    const engine_param_info_t *pi = engine_param_info(tt, id);
    float cur, v, next_norm;

    if (!pi || delta_steps == 0) return;
    cur = get_eng_val(c, tr, id);
    if (pi->kind == ENGINE_PARAM_DISCRETE) {
        v = (float)((int)(cur + (cur >= 0.0f ? 0.5f : -0.5f)) + delta_steps);
        if (v < pi->min) v = pi->min;
        if (v > pi->max) v = pi->max;
    } else if (pi->max > pi->min) {
        float n = clamp01((cur - pi->min) / (pi->max - pi->min));
        n = clamp01(n + (float)delta_steps * (1.0f / 64.0f));
        v = pi->min + n * (pi->max - pi->min);
        if (pi->kind == ENGINE_PARAM_DISCRETE) {
            v = (float)((int)(v + (v >= 0.0f ? 0.5f : -0.5f)));
        }
    } else {
        return;
    }
    if (c && c->p && tr >= 0 && tr < PROJ_TRACKS && id >= 0 && id < PROJ_PARAMS) {
        c->p->track[tr].param[id] = v;
    }
    if (s_env && s_env->set_eng_param) {
        s_env->set_eng_param(tr, id, v);
    }
    if (s_env && s_env->record_autom && pi->max > pi->min) {
        next_norm = clamp01((v - pi->min) / (pi->max - pi->min));
        s_env->record_autom(tr, PROJ_DEST_ENGINE, (uint16_t)id, next_norm);
    }
}

static void push_seq_cmd_safe(uint8_t type, uint8_t scope, uint8_t domain,
                              uint16_t a, uint16_t b, float value)
{
    if (s_env && s_env->seq_cmd) {
        (void)s_env->seq_cmd(type, scope, domain, a, b, value);
    }
}

static proj_pattern_t *active_pat_of(ui_ctx_t *c)
{
    int tr;
    if (!c || !c->p) return NULL;
    tr = clamp_int(c->track, 0, PROJ_TRACKS - 1);
    return proj_pattern(c->p, tr, (int)c->p->track[tr].active);
}

static float get_mix_level(const ui_ctx_t *c, int tr)
{
    if (s_env && s_env->trk_base_vol && tr >= 0 && tr < PROJ_TRACKS) {
        return s_env->trk_base_vol[tr];
    }
    if (c && c->p && tr >= 0 && tr < PROJ_TRACKS) {
        return c->p->track[tr].level;
    }
    return 0.60f;
}

static float get_mix_pan(const ui_ctx_t *c, int tr)
{
    if (s_env && s_env->get_fx_send) {
        return s_env->get_fx_send(tr, 2);
    }
    if (c && c->p && tr >= 0 && tr < PROJ_TRACKS) {
        return c->p->track[tr].pan;
    }
    return 0.0f;
}

static float get_mix_send(const ui_ctx_t *c, int tr, int which)
{
    if (s_env && s_env->get_fx_send) {
        return s_env->get_fx_send(tr, which);
    }
    if (c && c->p && tr >= 0 && tr < PROJ_TRACKS) {
        return which == 0 ? c->p->track[tr].send_a : c->p->track[tr].send_b;
    }
    return 0.0f;
}

static void step_mix_param(ui_ctx_t *c, int tr, int which, int delta_steps,
                           int shift)
{
    composer_ui_state_t *st = s_env ? s_env->st : NULL;
    /* Shift is the 10% step: no second layer, no remap. */
    float d = (float)delta_steps * (shift ? 0.10f : 0.02f);

    if (tr < 0 || tr >= PROJ_TRACKS || delta_steps == 0) return;
    if (which == 0) { /* LEVEL */
        float n = clamp01(get_mix_level(c, tr) / MIX_LEVEL_FULL + d);
        float vol = n * MIX_LEVEL_FULL;
        int tv = clamp_int((int)(n * 127.0f + 0.5f), 0, 127);
        composer_undo_push_track(tr, 0u, "LEVEL");
        if (s_env && s_env->trk_base_vol) s_env->trk_base_vol[tr] = vol;
        if (st) st->track_vol[tr] = (uint8_t)tv;
        if (c && c->p) c->p->track[tr].level = vol;
        if (s_env && s_env->apply_audibility) s_env->apply_audibility();
        else if (s_env && s_env->set_mix) s_env->set_mix(tr, CMD_DOMAIN_LEVEL, vol);
        if (s_env && s_env->record_autom) s_env->record_autom(tr, PROJ_DEST_LEVEL, 0, n);
    } else if (which == 1) { /* PAN */
        float pan = get_mix_pan(c, tr) + d * 2.0f;
        if (pan < -1.0f) pan = -1.0f;
        if (pan > 1.0f) pan = 1.0f;
        composer_undo_push_track(tr, 0u, "PAN");
        if (c && c->p) c->p->track[tr].pan = pan;
        if (s_env && s_env->set_mix) s_env->set_mix(tr, CMD_DOMAIN_PAN, pan);
        if (s_env && s_env->record_autom) s_env->record_autom(tr, PROJ_DEST_PAN, 0, (pan + 1.0f) * 0.5f);
    } else if (which == 2 || which == 3) { /* SEND A / SEND B */
        float v = clamp01(get_mix_send(c, tr, which - 2) + d);
        composer_undo_push_track(tr, 0u, which == 2 ? "SEND A" : "SEND B");
        if (c && c->p) {
            if (which == 2) c->p->track[tr].send_a = v;
            else c->p->track[tr].send_b = v;
        }
        if (s_env && s_env->set_mix) {
            s_env->set_mix(tr, which == 2 ? CMD_DOMAIN_SEND_A : CMD_DOMAIN_SEND_B, v);
        }
        if (s_env && s_env->record_autom) {
            s_env->record_autom(tr, which == 2 ? PROJ_DEST_SEND_A : PROJ_DEST_SEND_B, 0, v);
        }
    }
}

void ui_frame_knob_fill(const ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    char vbuf[16];
    float vol_norm = 0.67f;
    float bpm = c && c->p ? c->p->tempo : 120.0f;

    if (!out) return;
    if (s_env && s_env->master_vol && s_env->master_max > 0.0f) {
        vol_norm = ui_knob_norm_range(*s_env->master_vol, 0.0f,
                                      s_env->master_max);
    }
    if (shift) {
        uint8_t cue = (s_env && s_env->cue_level) ? *s_env->cue_level : 80u;
        ui_snprintf(vbuf, sizeof vbuf, "%u%%", (unsigned)cue);
        slot_set(&out[0], "CUE", vbuf,
                 ui_knob_norm_range((float)cue, 0.0f, 100.0f));
    } else {
        ui_snprintf(vbuf, sizeof vbuf, "%d%%", (int)(vol_norm * 100.0f + 0.5f));
        slot_set(&out[0], "VOL", vbuf, vol_norm);
    }

    if (s_env && s_env->get_bpm_milli) {
        bpm = (float)s_env->get_bpm_milli() * 0.001f;
    }
    /* Shift + knob 6 is unassigned (the old SWING knob is gone). */
    if (!shift) {
        float bn = ui_knob_norm_range(bpm, MOTH_TEMPO_MIN, MOTH_TEMPO_MAX);
        ui_snprintf(vbuf, sizeof vbuf, "%d BPM", (int)(bpm + 0.5f));
        slot_set(&out[5], "TEMPO", vbuf, bn);
    }
    /* The frame's fixed pair is never a randomize target: master volume,
     * tempo and cue are global and unsafe to draw. */
    out[0].flags |= UI_CELL_NO_RAND;
    out[5].flags |= UI_CELL_NO_RAND;
}

int ui_frame_knob_turn(ui_ctx_t *c, int knob, int delta_steps, int shift)
{
    if (delta_steps == 0) return 0;
    if (knob == 0) {
        if (shift) {
            if (s_env && s_env->cue_level) {
                int cl = clamp_int((int)*s_env->cue_level + delta_steps, 0, 100);
                *s_env->cue_level = (uint8_t)cl;
            }
        } else {
            float vmax = (s_env && s_env->master_max > 0.0f) ? s_env->master_max : 1.5f;
            float cur = (s_env && s_env->master_vol) ? (*s_env->master_vol / vmax) : 0.67f;
            float next = clamp01(cur + (float)delta_steps * 0.01f) * vmax;
            if (s_env && s_env->set_master) s_env->set_master(next);
            else if (s_env && s_env->master_vol) *s_env->master_vol = next;
        }
        return 1;
    }
    if (knob == 5) {
        if (shift) return 0;    /* Shift + knob 6: unassigned */
        {
            float cur = (s_env && s_env->get_bpm_milli)
                ? ((float)s_env->get_bpm_milli() * 0.001f)
                : (c && c->p ? c->p->tempo : 120.0f);
            float next = cur + (float)delta_steps;
            next = moth_tempo_clamp(next);
            if (c && c->p) c->p->tempo = next;
            push_seq_cmd_safe(CMD_SEQ_TEMPO, 0u, 0u, 0u, 0u, next);
        }
        return 1;
    }
    return 0;
}

/* ------------------------------------------- Fallback: SOUND page 1 map --- */

/* Helper shared across modes to fill an engine param slot cleanly. */
static void fill_eng_slot_field(const ui_ctx_t *c, ui_knob_slot_t *dst,
                                const char *label, int tr, int tt, int id,
                                int field)
{
    const engine_param_info_t *pi = id >= 0 ? engine_param_info(tt, id) : NULL;
    char vbuf[16];
    if (!pi) {
        slot_clear(dst);
        return;
    }
    ui_knob_fmt_eng_val(vbuf, sizeof vbuf, pi, get_eng_val(c, tr, id));
    slot_set_field(dst, label, vbuf, get_eng_norm(c, tr, tt, id), field);
}

static void fill_eng_slot(const ui_ctx_t *c, ui_knob_slot_t *dst,
                          const char *label, int tr, int tt, int id)
{
    fill_eng_slot_field(c, dst, label, tr, tt, id, -1);
}

/* ----------------------------------------------------------- STEP mode ---- */

/* The STEP board is exactly the spec's fifteen cells: NOTE, VELOCITY, LENGTH,
 * GLIDE/SAMPLE, ZOOM / RATCHET, RATCH SLOPE, RATCH PITCH, VIBRATO, STEPS /
 * NUDGE, HUMANIZE, CHANCE, ACTION, PLAYHEAD.  With no step selected the
 * knobs set the brush defaults stamped onto newly placed steps; with a step
 * selected (Step Lock) they edit only that step and mark it locked.  Column
 * five is track-global and ignores the selection. */

static int step_track_is_sample(const ui_ctx_t *c, int tr)
{
    return composer_is_sample_track(track_engine_of(c, tr));
}

static const char *step_param_label(int param, int is_sample)
{
    if (param == STEP_PARAM_GLIDE && is_sample) return "SAMPLE";
    return step_param_info(param)->label;
}
/* ------------------------------------------------------------- GEN board --- */

/* The unified STEP page's GEN half: the source carousel's generator board.
 * Values live in gen_board.c; this only bridges the shared dial framework so
 * the same physical knob, takeover and pickup rule serve both halves. */

static void gen_undo_cb(void *user, const proj_pattern_t *pat)
{
    int tr = (int)(intptr_t)user - 1;

    if (s_env && s_env->push_undo_pat && pat)
        s_env->push_undo_pat(tr, (proj_pattern_t *)pat, 0u, "GEN");
}

/* knob 0 (ROOT) moves only the project's root note and keeps its scale type;
 * knob 1 (SCALE) is the explicit scale choice (BUG_HUNT 40, owner). */
static void gen_sync_scale(ui_ctx_t *c, int tr, int knob)
{
    int root = gen_board_value_int(tr, 0) % 12;
    int type = gen_board_scale_type(gen_board_value_int(tr, 1));

    if (knob == 0 && c && c->p) type = c->p->scale_type;
    if (type < 0) return;
    if (c && c->p) (void)composer_scale_apply(c->p, root, type);
    if (s_env && s_env->seq_cmd)
        (void)s_env->seq_cmd(CMD_TRACK_MUTE, 0u, 4u, (uint16_t)root,
                             (uint16_t)type, 0.0f);
}

int ui_step_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    int tr = c ? clamp_int(c->track, 0, PROJ_TRACKS - 1) : 0;
    int is_sample = step_track_is_sample(c, tr);
    char vbuf[12];

    (void)shift;
    if (!out) return -1;
    if (gen_board_active(tr)) return gen_board_knob_map(tr, out);
    for (int i = 0; i < 15; i++) slot_clear(&out[i]);
    for (int p = 0; p < STEP_PARAM_COUNT; p++) {
        int value = step_lane_value(tr, 0, 0, p);

        step_lane_format(vbuf, sizeof vbuf, p, value, is_sample);
        slot_set_field(&out[p], step_param_label(p, is_sample), vbuf,
                       step_lane_norm(p, value, is_sample), p);
    }
    return 0;
}

int ui_step_knob_disc(int knob, int shift)
{
    (void)shift;
    /* Discrete selectors have no meaningful pot position: the pickup jumps
     * at the first detent instead of reading as a dead knob, exactly like
     * the SOUND board's discrete cells. */
    if (knob < 0 || knob >= STEP_PARAM_COUNT) return 0;
    /* The GEN half's SEED and OCT RANGE are stepped selectors too: one value
     * per detent, so they use the same one-detent pickup rule. */
    if (s_env && s_env->st && gen_board_active(s_env->st->track))
        return gen_board_knob_discrete(s_env->st->track, knob);
    return step_param_info(knob)->kind != STEP_KIND_RANGE ||
           knob == STEP_PARAM_STEPS;
}

int ui_step_knob(ui_ctx_t *c, int knob, int delta_steps, int shift)
{
    composer_ui_state_t *st = s_env ? s_env->st : NULL;
    int tr = c ? clamp_int(c->track, 0, PROJ_TRACKS - 1) : 0;
    int is_sample = step_track_is_sample(c, tr);
    proj_pattern_t *pat = active_pat_of(c);
    int value, next, lane = -1, step = -1;

    if (knob < 0 || knob >= STEP_PARAM_COUNT || delta_steps == 0) return 0;
    if (gen_board_active(tr)) {
        int changed;

        changed = gen_board_knob(tr, knob, delta_steps, shift, pat,
                                 is_sample, gen_undo_cb,
                                 (void *)(intptr_t)(tr + 1));
        if (!changed) return 0;
        if (knob == 0 || knob == 1) gen_sync_scale(c, tr, knob);
        if (pat && s_env && s_env->sync_pattern) s_env->sync_pattern(tr);
        if (st) step_lane_publish(st, tr, -1);
        return 1;
    }
    value = step_lane_value(tr, 0, 0, knob);
    next = step_lane_step_value(knob, value, delta_steps, shift, is_sample);
    if (next == value) return 0;
    if (knob == STEP_PARAM_ZOOM) {
        /* ZOOM is a view; only a refine (zooming finer than the pattern's
         * step rate) or an empty pattern's new rate rewrites the pattern,
         * and only that is an undo step. */
        int rewrites = 0;

        if (step_lane_zoom_target(tr, next, &rewrites) < 0) return 0;
        if (!rewrites) {
            /* A view change: nothing to sync, save or undo. */
            if (!step_lane_set(tr, pat, knob, next, is_sample)) return 0;
            if (st) step_lane_publish(st, tr, -1);
            return 1;
        }
        if (s_env && s_env->push_undo_track)
            s_env->push_undo_track(tr, 0u, "ZOOM");
    }
    if (step_lane_selected(tr, &lane, &step) && s_env &&
        s_env->push_undo_track) {
        s_env->push_undo_track(tr, 0u, "STEP LOCK");
    }
    (void)lane;
    (void)step;
    if (!step_lane_set(tr, pat, knob, next, is_sample)) return 0;
    if (pat && s_env && s_env->sync_pattern) s_env->sync_pattern(tr);
    if (st) step_lane_publish(st, tr, -1);
    return 1;
}


/* ----------------------------------------------------------- AUTOM mode --- */

int ui_autom_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    composer_ui_state_t *st = s_env ? s_env->st : NULL;
    int tr = c ? clamp_int(c->track, 0, PROJ_TRACKS - 1) : 0;
    int tt = track_engine_of(c, tr);
    proj_pattern_t *pat = active_pat_of(c);
    int li = st ? clamp_int((int)st->autom_lane, 0, PROJ_LANES - 1) : 0;
    proj_lane_t *lane = pat ? proj_lane_get(pat, li) : NULL;
    char vbuf[16], lbuf[24];

    if (!out) return -1;
    for (int i = 0; i < 15; i++) slot_clear(&out[i]);
    ui_frame_knob_fill(c, shift, out);

    if (shift) {
        float vol = get_mix_level(c, tr);
        float pan = get_mix_pan(c, tr);
        float sa = get_mix_send(c, tr, 0);
        float sb = get_mix_send(c, tr, 1);

        fmt_db(vbuf, sizeof vbuf, vol);
        slot_set(&out[1], "LEVEL", vbuf, vol / MIX_LEVEL_FULL);
        fmt_pan(vbuf, sizeof vbuf, pan);
        slot_set(&out[2], "PAN", vbuf, (pan + 1.0f) * 0.5f);
        ui_snprintf(vbuf, sizeof vbuf, "%d%%", (int)(sa * 100.0f + 0.5f));
        slot_set(&out[3], "SEND A", vbuf, sa);
        ui_snprintf(vbuf, sizeof vbuf, "%d%%", (int)(sb * 100.0f + 0.5f));
        slot_set(&out[4], "SEND B", vbuf, sb);
        fill_eng_slot(c, &out[6], "FILTER", tr, tt, ui_knob_find_filter_param(tt));
        fill_eng_slot(c, &out[7], "RESO",   tr, tt, ui_knob_find_reso_param(tt));
        return 0;
    }

    int menu_open = st ? (int)st->autom_menu_open : 0;

    ui_snprintf(vbuf, sizeof vbuf, "L%02d", li + 1);
    slot_set_field(&out[1], "LANE", vbuf, (float)li / (float)(PROJ_LANES - 1),
                   menu_open == 0 ? 0 : -1);

    {
        int kd = 0;
        uint16_t ad = 0;
        int dcnt = composer_autom_dest_count(tt);
        int didx = st ? (int)st->autom_dest_idx : 0;
        if (lane && lane->used) {
            kd = (int)lane->kind;
            ad = lane->addr;
            didx = composer_autom_find_dest_idx(tt, kd, ad);
            if (didx < 0) didx = 0;
        } else {
            (void)composer_autom_dest_at(tt, didx, &kd, &ad, NULL);
        }
        (void)composer_autom_dest_label(tt, kd, ad, lbuf, sizeof lbuf);
        slot_set_field(&out[2], "DEST", lbuf,
                       dcnt > 1 ? (float)didx / (float)(dcnt - 1) : 0.0f,
                       menu_open == 0 ? 1 : -1);
    }

    {
        int res = (lane && lane->used) ? (int)lane->res : 0;
        int rv = (res >= 1 && res <= PROJ_LANE_RES_COUNT)
                 ? res : PROJ_LANE_RES_DEFAULT;

        slot_set_field(&out[3], "RES", composer_autom_res_name(res),
                       (float)(rv - 1) / (float)(PROJ_LANE_RES_COUNT - 1),
                       menu_open == 0 ? 2 : -1);
    }
    {
        int mute = lane ? (lane->mute != 0) : 0;
        if (menu_open == 1) {
            slot_set_field(&out[4], "MUTE", mute ? "ON" : "OFF",
                           mute ? 1.0f : 0.0f, AUTOM_MENU_MUTE);
        } else if (lane && lane->used) {
            int byp = autom_bypassed(tr, lane->kind, lane->addr);

            slot_set_field(&out[4], "BYPASS", byp ? "ON" : "OFF",
                           byp ? 1.0f : 0.0f, 3);
        } else {
            /* Empty lane: nothing to bypass yet (DEST/RES create it). */
            slot_set_field(&out[4], "BYPASS", "\xe2\x80\x94", 0.0f, -1);
        }
    }
    {
        int lock = lane ? (lane->lock != 0) : 0;
        slot_set_field(&out[6], "LOCK", lock ? "ON" : "OFF",
                       lock ? 1.0f : 0.0f,
                       menu_open == 1 ? AUTOM_MENU_LOCK : -1);
    }

    if (st && st->autom_held_col >= 0 && st->autom_held_col < 16) {
        float cur = clamp01(st->autom_col_val[st->autom_held_col]);
        ui_snprintf(vbuf, sizeof vbuf, "%d%%", (int)(cur * 100.0f + 0.5f));
        slot_set(&out[7], "STEP VAL", vbuf, cur);
    } else if (lane) {
        int df = (menu_open == 1) ? AUTOM_MENU_DEFAULT : -1;
        if (!lane->has_default) {
            slot_set_field(&out[7], "DEFAULT", "OFF", 0.0f, df);
        } else {
            float dv = clamp01(lane->def);
            ui_snprintf(vbuf, sizeof vbuf, "%d%%", (int)(dv * 100.0f + 0.5f));
            slot_set_field(&out[7], "DEFAULT", vbuf, dv, df);
        }
    }

    return 0;
}

int ui_autom_knob(ui_ctx_t *c, int knob, int delta_steps, int shift)
{
    composer_ui_state_t *st = s_env ? s_env->st : NULL;
    int tr = c ? clamp_int(c->track, 0, PROJ_TRACKS - 1) : 0;
    int tt = track_engine_of(c, tr);
    proj_pattern_t *pat = active_pat_of(c);
    int li = st ? clamp_int((int)st->autom_lane, 0, PROJ_LANES - 1) : 0;
    proj_lane_t *lane = pat ? proj_lane_get(pat, li) : NULL;
    int dest_kind = PROJ_DEST_ENGINE;
    float step;

    if (delta_steps == 0 || ui_knob_is_fixed(knob)) return 0;
    if (lane && lane->used) dest_kind = (int)lane->kind;
    else if (st) (void)composer_autom_dest_at(tt, (int)st->autom_dest_idx,
                                              &dest_kind, NULL, NULL);

    if (shift) {
        switch (knob) {
        case 1: step_mix_param(c, tr, 0, delta_steps, 0); return 1;
        case 2: step_mix_param(c, tr, 1, delta_steps, 0); return 1;
        case 3: step_mix_param(c, tr, 2, delta_steps, 0); return 1;
        case 4: step_mix_param(c, tr, 3, delta_steps, 0); return 1;
        case 6: {
            int fid = ui_knob_find_filter_param(tt);
            if (fid < 0) return 0;
            step_eng_param(c, tr, tt, fid, delta_steps);
            return 1;
        }
        case 7: {
            int rid = ui_knob_find_reso_param(tt);
            if (rid < 0) return 0;
            step_eng_param(c, tr, tt, rid, delta_steps);
            return 1;
        }
        default:
            return 0;
        }
    }

    switch (knob) {
    case 1:
        if (!st) return 0;
        st->autom_lane = (uint8_t)clamp_int(li + delta_steps, 0, PROJ_LANES - 1);
        if (pat) composer_autom_sync_view(st, pat, 0u);
        return 1;
    case 2: {
        int cnt = composer_autom_dest_count(tt);
        int cur = st ? (int)st->autom_dest_idx : 0;
        int nxt, kd = 0;
        uint16_t ad = 0;
        if (cnt <= 0 || !st) return 0;
        if (lane && lane->used) {
            int f = composer_autom_find_dest_idx(tt, (int)lane->kind, lane->addr);
            if (f >= 0) cur = f;
        }
        nxt = ((cur + delta_steps) % cnt + cnt) % cnt;
        st->autom_dest_idx = (uint8_t)nxt;
        if (composer_autom_dest_at(tt, nxt, &kd, &ad, NULL) == 0 && lane && lane->used) {
            if (s_env && s_env->push_undo_pat) {
                s_env->push_undo_pat(tr, pat, 0u, "AUTOM DEST");
            }
            lane->kind = (uint8_t)kd;
            lane->addr = ad;
            proj_autom_rev++;
        }
        if (pat) composer_autom_sync_view(st, pat, 0u);
        return 1;
    }
    case 3:
        /* RES: how fine the lane's steps are; the pads follow it. */
        if (!pat) return 0;
        if (s_env && s_env->push_undo_pat) {
            s_env->push_undo_pat(tr, pat, 0u, "AUTOM RES");
        }
        if (!lane || !lane->used) lane = composer_autom_ensure_lane(st, pat);
        if (!lane) return 0;
        (void)composer_autom_res_step(lane, pat->length,
                                      delta_steps > 0 ? 1 : -1);
        if (st) {
            st->page = 0;
            composer_autom_sync_view(st, pat, 0u);
        }
        return 1;
    case 4:
        if (!lane || !lane->used) return 0;
        if (st && st->autom_menu_open == 1) {
            if (s_env && s_env->push_undo_pat) s_env->push_undo_pat(tr, pat, 0u, "AUTOM MUTE");
            lane->mute = (uint8_t)(delta_steps > 0 ? 1 : 0);
            proj_autom_rev++;
        } else {
            /* BYPASS: right bypasses, left re-engages the automation. */
            int rc = autom_bypass_set(tr, lane->kind, lane->addr,
                                      delta_steps > 0 ? 1 : 0);

            if (rc < 0) {
                /* 16 destinations are already taken; leave the cell OFF
                 * instead of pretending the turn was applied. */
                if (st) composer_autom_sync_view(st, pat, 0u);
                return 0;
            }
        }
        if (st) composer_autom_sync_view(st, pat, 0u);
        return 1;
    case 6:
        if (!lane) return 0;
        if (s_env && s_env->push_undo_pat) s_env->push_undo_pat(tr, pat, 0u, "AUTOM LOCK");
        lane->lock = (uint8_t)(delta_steps > 0 ? 1 : 0);
        proj_autom_rev++;
        if (st) composer_autom_sync_view(st, pat, 0u);
        return 1;
    case 7:
        /* LANE PITCH moves one semitone per detent; the rest 2 %. */
        step = dest_kind == PROJ_DEST_LANE_PITCH
             ? 1.0f / (2.0f * (float)PROJ_LANE_PITCH_ST) : 0.02f;
        if (st && pat && st->autom_held_col >= 0 && st->autom_held_col < 16) {
            float cur = clamp01(st->autom_col_val[st->autom_held_col]);
            float nxt = clamp01(cur + (float)delta_steps * step);
            if (s_env && s_env->push_undo_pat) s_env->push_undo_pat(tr, pat, 0u, "AUTOM STEP");
            (void)composer_autom_fine_adjust(st, pat, (int)st->autom_held_col, nxt);
            return 1;
        }
        if (lane) {
            float cur = lane->has_default ? clamp01(lane->def) : 0.5f;
            float nxt = clamp01(cur + (float)delta_steps * step);
            if (s_env && s_env->push_undo_pat) s_env->push_undo_pat(tr, pat, 0u, "AUTOM DEF");
            lane->has_default = 1u;
            lane->def = nxt;
            proj_autom_rev++;
            return 1;
        }
        return 0;
    default:
        return 0;
    }
}

/* ------------------------------------------------------------ MIX mode ---- */

int ui_mix_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    int tr = c ? clamp_int(c->track, 0, PROJ_TRACKS - 1) : 0;
    char vbuf[16];
    float lvl, sa, sb, pan;

    (void)shift;   /* Shift is the 10% step, never a second layer. */
    if (!out) return -1;
    for (int i = 0; i < 15; i++) slot_clear(&out[i]);

    /* MIX owns all fifteen cells (app_knobs.c u1_core_knobs), so the frame
     * does not put VOL/TEMPO back.  Four cells are live in Row 1 Col 1..4 =
     * K0..K3: VOL, PAN, SEND A, SEND B. */
    lvl = get_mix_level(c, tr);
    if (c && c->p) {
        sa = c->p->track[tr].send_a;
        sb = c->p->track[tr].send_b;
        pan = c->p->track[tr].pan;
    } else {
        sa = get_mix_send(c, tr, 0);
        sb = get_mix_send(c, tr, 1);
        pan = get_mix_pan(c, tr);
    }

    ui_snprintf(vbuf, sizeof vbuf, "%d%%", (int)(lvl / MIX_LEVEL_FULL * 100.0f + 0.5f));
    ui_knob_slot_set_range_full(&out[0], "VOL", vbuf, lvl / MIX_LEVEL_FULL, 0.0f, 1.0f,
                                0.02f, UI_CELL_CONTINUOUS, 0);
    out[0].flags |= UI_CELL_NO_RAND;
    composer_pan_text(pan, vbuf, sizeof vbuf);
    ui_knob_slot_set_range_full(&out[1], "PAN", vbuf, pan, -1.0f, 1.0f,
                                0.04f, UI_CELL_CONTINUOUS, 1);
    ui_snprintf(vbuf, sizeof vbuf, "%d%%", (int)(sa * 100.0f + 0.5f));
    ui_knob_slot_set_range_full(&out[2], "SEND A", vbuf, sa, 0.0f, 1.0f,
                                0.02f, UI_CELL_CONTINUOUS, 2);
    ui_snprintf(vbuf, sizeof vbuf, "%d%%", (int)(sb * 100.0f + 0.5f));
    ui_knob_slot_set_range_full(&out[3], "SEND B", vbuf, sb, 0.0f, 1.0f,
                                0.02f, UI_CELL_CONTINUOUS, 3);
    {   /* K4: SENDS PRE / POST fader (W-16), per track */
        int post = (c && c->p) ? (c->p->track[tr].send_post ? 1 : 0) : 0;

        ui_knob_slot_set_range(&out[4], "SEND FADER", post ? "POST" : "PRE",
                               (float)post, 0.0f, 1.0f, 4);
        out[4].kind = UI_CELL_DISCRETE;
        out[4].flags |= UI_CELL_NO_RAND;
    }
    return 0;
}

int ui_mix_knob(ui_ctx_t *c, int knob, int delta_steps, int shift)
{
    composer_ui_state_t *st = s_env ? s_env->st : NULL;
    int tr = c ? clamp_int(c->track, 0, PROJ_TRACKS - 1) : 0;

    if (delta_steps == 0) return 0;

    /* K0..K3 = VOL, PAN, SEND A, SEND B, K4 = SEND FADER (PRE/POST); the rest is inert. */
    switch (knob) {
    case 0:
        step_mix_param(c, tr, 0, delta_steps, shift);
        if (st) st->hl_index = 0;
        return 1;
    case 1:
        step_mix_param(c, tr, 1, delta_steps, shift);
        if (st) st->hl_index = 1;
        return 1;
    case 2:
        step_mix_param(c, tr, 2, delta_steps, shift);
        if (st) st->hl_index = 2;
        return 1;
    case 3:
        step_mix_param(c, tr, 3, delta_steps, shift);
        if (st) st->hl_index = 3;
        return 1;
    case 4: {   /* SENDS PRE / POST fader: a turn up = POST, down = PRE */
        uint8_t post = delta_steps > 0 ? 1u : 0u;

        if (c && c->p) c->p->track[tr].send_post = post;
        if (s_env && s_env->set_mix)
            s_env->set_mix(tr, CMD_DOMAIN_SEND_POST, (float)post);
        if (st) st->hl_index = 4;
        return 1;
    }
    default:
        return 0;
    }
}
