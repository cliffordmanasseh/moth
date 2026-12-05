/* FILTER page: the 3x5 SVF + COMB board.  See ui_filter.h. */

#include "ui_filter.h"
#include "ui_shift.h"
#include "engine/dsp_filter.h"

#include <string.h>

typedef struct {
    const char *label;
    float min;
    float max;
    uint8_t discrete;
    float def;
} filter_meta_t;

/* The spec's exact ladder.  The order is the physical 3x5 board, row by row. */
static const filter_meta_t s_meta[DSP_FILTER_PARAMS] = {
    { "CUTOFF",   0.0f, 100.0f, 0, 100.0f },  /* 20 * 1000^(v/100) Hz */
    { "RES",      0.0f, 100.0f, 0,   0.0f },
    { "MORPH",    0.0f, 100.0f, 0,   0.0f },
    { "DRIVE",    0.0f, 100.0f, 0,   0.0f },
    { "SVF KEY",  0.0f, 100.0f, 0,   0.0f },
    { "PITCH",  -24.0f,  36.0f, 0,   0.0f },
    { "DECAY", -100.0f, 100.0f, 0,  65.0f },
    { "HI CUT",   0.0f, 100.0f, 0, 100.0f },  /* 200 * 100^(v/100) Hz  */
    { "GATE",     0.0f, 100.0f, 0,  35.0f },
    { "COMB MIX", 0.0f, 100.0f, 0,   0.0f },
    { "AP TUNE",  0.0f, 100.0f, 0,   0.0f },  /* 100 * 200^(v/100) Hz  */
    { "AP RES",   0.0f, 100.0f, 0,   0.0f },
    { "COMB KEY", 0.0f, 100.0f, 0, 100.0f },
    { "PM",       0.0f, 100.0f, 0,   0.0f },
    { "ROUTE",    0.0f,   2.0f, 1,   0.0f }
};

static struct {
    ui_filter_sinks_t sinks;
    void *user;
} s;

void ui_filter_set_sinks(const ui_filter_sinks_t *sinks, void *user)
{
    if (sinks) s.sinks = *sinks;
    else memset(&s.sinks, 0, sizeof s.sinks);
    s.user = user;
}

static float fget(int track, int id)
{
    float v = s.sinks.get ? s.sinks.get(s.user, track, id)
                          : s_meta[id].def;
    if (!(v == v)) v = s_meta[id].def;
    if (v < s_meta[id].min) v = s_meta[id].min;
    if (v > s_meta[id].max) v = s_meta[id].max;
    return v;
}

static void fset(ui_ctx_t *c, int id, float v)
{
    if (!c) return;
    if (v < s_meta[id].min) v = s_meta[id].min;
    if (v > s_meta[id].max) v = s_meta[id].max;
    if (s_meta[id].discrete) v = (float)(int)(v + 0.5f);
    if (s.sinks.set) s.sinks.set(s.user, c->track, id, v);
}

/* The spec's display strings; the dial tile has 11 characters. */
static void filter_text(int id, float v, char *out, size_t cap)
{
    int n;

    if (!out || cap == 0) return;
    switch (id) {
    case DSP_FILTER_CUTOFF:
        n = (int)(20.0f * dsp_lut_pow_inl(1000.0f, v * 0.01f) + 0.5f);
        if (n >= 1000) ui_snprintf(out, cap, "%d.%dkHz", n / 1000, (n % 1000) / 100);
        else ui_snprintf(out, cap, "%dHz", n);
        break;
    case DSP_FILTER_HICUT:
        n = (int)(200.0f * dsp_lut_pow_inl(100.0f, v * 0.01f) + 0.5f);
        if (n >= 1000) ui_snprintf(out, cap, "%d.%dkHz", n / 1000, (n % 1000) / 100);
        else ui_snprintf(out, cap, "%dHz", n);
        break;
    case DSP_FILTER_AP_TUNE:
        n = (int)(100.0f * dsp_lut_pow_inl(200.0f, v * 0.01f) + 0.5f);
        if (n >= 1000) ui_snprintf(out, cap, "%d.%dkHz", n / 1000, (n % 1000) / 100);
        else ui_snprintf(out, cap, "%dHz", n);
        break;
    case DSP_FILTER_PITCH:
        ui_snprintf(out, cap, "%+dst", (int)(v + (v < 0.0f ? -0.5f : 0.5f)));
        break;
    case DSP_FILTER_DECAY:
        ui_snprintf(out, cap, "%+d%%", (int)(v + (v < 0.0f ? -0.5f : 0.5f)));
        break;
    case DSP_FILTER_MORPH:
        if (v < 25.0f) ui_snprintf(out, cap, "LP %d%%", (int)(v + 0.5f));
        else if (v < 75.0f) ui_snprintf(out, cap, "BP %d%%", (int)(v + 0.5f));
        else ui_snprintf(out, cap, "HP %d%%", (int)(v + 0.5f));
        break;
    case DSP_FILTER_ROUTE:
        ui_snprintf(out, cap, "%s",
                    v < 0.5f ? "SER" : (v < 1.5f ? "REV" : "PAR"));
        break;
    default:
        ui_snprintf(out, cap, "%d%%", (int)(v + 0.5f));
        break;
    }
}

int ui_filter_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    int i;

    (void)shift;
    if (!out) return -1;
    ui_knob_slot_init15(out);
    if (!c) return 0;
    for (i = 0; i < DSP_FILTER_PARAMS; i++) {
        char val[16];
        float v = fget(c->track, i);

        filter_text(i, v, val, sizeof val);
        ui_knob_slot_set_range(&out[i], s_meta[i].label, val, v,
                               s_meta[i].min, s_meta[i].max, i);
        /* ROUTE is a three-way selector: MUTATE takes one table step and
         * RANDOMIZE picks a mode, never a fractional value. */
        if (s_meta[i].discrete) out[i].kind = UI_CELL_DISCRETE;
    }
    return 1;
}

/* One detent = 1/256 of the declared range (Shift = 10%), the same rule as
 * every other dial board; a turn across the default stops on it
 * (ui_knob_step_to_default); ROUTE steps one of SER/REV/PAR. */
static void filter_step(ui_ctx_t *c, int id, int delta_steps, int shift)
{
    const filter_meta_t *m = &s_meta[id];
    float v = fget(c->track, id);
    float span = m->max - m->min;

    if (m->discrete) {
        int sign = delta_steps < 0 ? -1 : 1;
        int n = delta_steps < 0 ? -delta_steps : delta_steps;
        int steps = shift ? ui_shift_step_count((int)(span + 0.5f)) : 1;

        v += (float)(sign * n * steps);
    } else {
        float d = (c && c->fine)
                ? (float)delta_steps * (1.0f / 1024.0f)
                : (float)delta_steps * (shift ? 0.1f : (1.0f / 256.0f));

        v = ui_knob_step_to_default(v, m->min, m->max, m->def, d);
    }
    fset(c, id, v);
}

int ui_filter_knob(ui_ctx_t *c, int knob, int delta_steps, int shift)
{
    if (!c || knob < 0 || knob >= DSP_FILTER_PARAMS || delta_steps == 0)
        return 0;
    filter_step(c, knob, delta_steps, shift);
    c->hl = (int8_t)knob;
    return 1;
}

void ui_filter_enter(ui_ctx_t *c)
{
    if (!c) return;
    c->page = 0;
    c->hl = 0;
}

void ui_filter_pad(ui_ctx_t *c, int row, int col, int vel, bool down)
{
    (void)c;
    (void)row;
    (void)col;
    (void)vel;
    (void)down;
    /* The board is knob-only.  The frame plays SOUND's keyboard on pad rows
     * 2..7 (app_input.c u4_filter_pad); rows 0..1 reach this and do nothing. */
}

void ui_filter_button(ui_ctx_t *c, int btn, bool down)
{
    if (!c || !down) return;
    switch (btn) {
    case UI_BTN_A:
        c->hl = (int8_t)((c->hl + DSP_FILTER_PARAMS - 1) % DSP_FILTER_PARAMS);
        break;
    case UI_BTN_B:
        c->hl = (int8_t)((c->hl + 1) % DSP_FILTER_PARAMS);
        break;
    case UI_BTN_ENC:
        if (c->hl < 0 || c->hl >= DSP_FILTER_PARAMS) c->hl = 0;
        fset(c, c->hl, s_meta[c->hl].def);
        break;
    default:
        break;
    }
}

void ui_filter_encoder(ui_ctx_t *c, int delta)
{
    if (!c || delta == 0) return;
    if (c->hl < 0 || c->hl >= DSP_FILTER_PARAMS) c->hl = 0;
    filter_step(c, c->hl, delta, c->shift != 0);
}

void ui_filter_draw(ui_ctx_t *c)
{
    ui_knob_slot_t slots[15];
    const ui_theme_t *t;

    if (!c || !c->dl) return;
    t = ui_mode_theme_bt(c);
    (void)ui_filter_knob_map(c, c->shift != 0, slots);
    if (c->hl < 0 || c->hl >= DSP_FILTER_PARAMS) c->hl = 0;
    ui_mode_knob_board(c->dl, t, slots, c->hl, "FILTER // SVF + COMB",
                       "STAGE 1 SVF  STAGE 2 COMB  A/B CELL  PUSH RESET");
}

void ui_filter_leds(ui_ctx_t *c, uint8_t led[8][16])
{
    (void)c;
    if (led) memset(led, 0, 8u * 16u);
}
