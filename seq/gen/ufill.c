#include "ufill.h"

#include <string.h>

#pragma GCC optimize("Os")

#include "rt/fastmath.h"

/* Shared helpers for the 17 fills.  Integer decisions, single-precision
 * shapes, and only seq_rng_draw() for randomness. */

static int clamp_i(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

uint32_t u_rand(seq_ufill_t *f, int purpose, int slot)
{
    if (!f) return 0;
    return seq_rng_draw(f->key, (uint32_t)purpose, (uint32_t)slot);
}

static int u_ival(seq_ufill_t *f, int i)
{
    const seq_ugen_param_t *pi;
    float v;

    if (!f || !f->st || i < 0 || i >= SEQ_UGEN_PARAMS) return 0;
    pi = seq_ugen_param(f->st->source, i);
    v = f->algo[i];
    if (!(v == v)) v = pi ? pi->def : 0.0f;
    if (pi) {
        if (v < pi->min) v = pi->min;
        if (v > pi->max) v = pi->max;
    }
    return (int)fast_floorf(v + 0.5f);
}

int u_pct(seq_ufill_t *f, int i)
{
    return clamp_i(u_ival(f, i), 0, 100);
}

float u_val(seq_ufill_t *f, int i)
{
    const seq_ugen_param_t *pi;
    float v;

    if (!f || !f->st || i < 0 || i >= SEQ_UGEN_PARAMS) return 0.0f;
    pi = seq_ugen_param(f->st->source, i);
    v = f->algo[i];
    if (!(v == v)) v = pi ? pi->def : 0.0f;
    if (pi) {
        if (v < pi->min) v = pi->min;
        if (v > pi->max) v = pi->max;
    }
    return v;
}

int u_chance(seq_ufill_t *f, int prob, int purpose, int slot)
{
    if (prob <= 0) return 0;
    if (prob >= 100) return 1;
    return seq_chance(u_rand(f, purpose, slot),
                      seq_q32((float)prob * 0.01f));
}

int u_note(seq_ufill_t *f, int degree)
{
    int note;

    if (!f) return 60;
    note = f->root + seq_scale_degree(&f->scale_s, degree);
    return seq_ugen_fold_note(f->root, f->oct_range, note);
}

static int u_free(const seq_ufill_t *f, int lane, int step)
{
    const seq_lane_step_t *c;

    if (!f || !f->pat) return 0;
    if (lane < 0 || lane >= f->lanes) return 0;
    if (step < 0 || step >= f->steps) return 0;
    c = seq_lane_cell_const(f->pat, lane, step);
    if (!c) return 0;
    return (c->flags & SEQ_LANE_FLAG_LOCKED) ? 0 : 1;
}

int u_put(seq_ufill_t *f, int lane, int step, int note, int vel, int len)
{
    seq_lane_step_t *c;

    if (!u_free(f, lane, step)) return 0;
    c = seq_lane_cell(f->pat, lane, step);
    if (!c) return 0;
    seq_lane_defaults(c);
    c->flags = (uint8_t)(SEQ_LANE_FLAG_ON | (c->flags & SEQ_LANE_FLAG_LOCKED));
    /* One fold point for all 17 generators: Oct Range is honoured here. */
    c->note = (uint8_t)seq_ugen_fold_note(f->root, f->oct_range, note);
    c->velocity = (uint8_t)clamp_i(vel, 1, 127);
    c->length = (uint8_t)clamp_i(len, 10, 200);
    c->ratchet = 1;
    c->glide = 0;
    return 1;
}

int u_put_deg(seq_ufill_t *f, int lane, int step, int degree, int vel,
              int len)
{
    return u_put(f, lane, step, u_note(f, degree), vel, len);
}

float u_energy(const seq_ufill_t *f, int step)
{
    if (!f || !f->energy || f->energy_len <= 0) return 1.0f;
    if (step < 0) step = 0;
    return f->energy[step % f->energy_len];
}

int u_val_i(seq_ufill_t *f, int i, int lo, int hi)
{
    return clamp_i(u_ival(f, i), lo, hi);
}
