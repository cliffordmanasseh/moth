#include "types.h"
#include "rt/fastmath.h"

#include <math.h>
#include <string.h>
#include "ufill.h"

/* ---- unified gen ------------------------------------------------------ */

/* The fills are control-context code, not the audio path: size matters on
 * this 2 MiB part, so this new block is built for size. */
static const char *const conductor_curve_names[] = {
    "BUILD", "ARCH", "DROP", "WAVE", "STEP"
};
static const char *const conductor_fill_names[] = {
    "OFF", "END", "HALF", "BOTH"
};

static const seq_ugen_param_t conductor_ugen_params[SEQ_UGEN_PARAMS] = {
    UPE("CURVE", "CURV", conductor_curve_names, 0.0f),
    UP("CYCLE BARS", "CYCL", SEQ_UGEN_BARS, 1.0f, 16.0f, 1.0f),
    UP("PEAK", "PEAK", SEQ_UGEN_PCT, 0.0f, 100.0f, 90.0f),
    UP("FLOOR", "FLOR", SEQ_UGEN_PCT, 0.0f, 100.0f, 20.0f),
    UP("BREAK PROB", "BRK", SEQ_UGEN_PCT, 0.0f, 100.0f, 25.0f),
    UPE("FILL TRIG", "FTRG", conductor_fill_names, 1.0f),
    UP("TARGET MASK", "MASK", SEQ_UGEN_I8, 1.0f, 15.0f, 15.0f)
};

/* The band leader.  Writes a normalised energy curve over CYCLE BARS to the
 * shared bus for the groups in TARGET MASK, and stamps a sparse line that
 * follows the curve.  BREAK PROB drops the second half of a bar; FILL TRIG
 * adds an accent at the half and/or end of every cycle. */
static int conductor_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int curve = u_val_i(f, 0, 0, 4);
    int bars = u_val_i(f, 1, 1, 16);
    int peak = u_pct(f, 2);
    int floorp = u_pct(f, 3);
    int brk = u_pct(f, 4);
    int ftrig = u_val_i(f, 5, 0, 3);
    int mask = u_val_i(f, 6, 1, 15);
    int cycle = bars * SEQ_LANE_STEPS;
    int steps = f->steps, i, written = 0;
    float curvebuf[SEQ_LANE_MAX_STEPS];
    float flo = (float)floorp * 0.01f;
    float pek = (float)peak * 0.01f;

    if (cycle > SEQ_LANE_MAX_STEPS) cycle = SEQ_LANE_MAX_STEPS;
    if (cycle < 1) cycle = 1;
    for (i = 0; i < steps; i++) {
        int t = i % cycle;
        float u = (float)t / (float)(cycle > 1 ? cycle - 1 : 1);
        float e;

        switch (curve) {
        case 1: e = fast_sinf(u * 3.14159265f); break;
        case 2: e = 1.0f - u; break;
        case 3: e = 0.5f + 0.5f * fast_sinf(u * 6.28318531f); break;
        case 4: e = fast_floorf(u * 4.0f) * (1.0f / 3.0f); break;
        default: e = u; break;
        }
        if (u > 0.5f && u_chance(f, brk * 0.25f, SEQ_R_U_GEN, 1024 + i))
            e *= 0.25f;
        if (f->energy) e = e * (0.6f + 0.4f * u_energy(f, i));
        curvebuf[i] = flo + e * (pek > flo ? pek - flo : 0.0f);
    }
    if (steps < 1) return 0;
    if (curvebuf[steps - 1] < flo) curvebuf[steps - 1] = flo;
    seq_ugen_bus_publish(mask, curvebuf, steps);

    for (i = 0; i < steps; i++) {
        float e = curvebuf[i];
        int active = 1 + (int)(e * (float)(f->lanes - 1) + 0.5f);
        int deg = (int)(e * 10.0f);
        int vel = 60 + (int)(e * 60.0f);
        int accent = 0;
        int v;

        if (active > f->lanes) active = f->lanes;
        if (active < 1) active = 1;
        accent = (ftrig == 1 && (i % cycle) == cycle - 1) ||
                 (ftrig == 2 && (i % cycle) == cycle / 2) ||
                 (ftrig == 3 && ((i % cycle) == cycle - 1 ||
                                 (i % cycle) == cycle / 2));
        if (accent) {
            for (v = 0; v < active; v++) {
                int av = 124 - v * 6;
                if (av < 64) av = 64;
                written += u_put_deg(f, v, i, deg + v * 2, av, 50);
            }
            continue;
        }
        if (u_chance(f, (int)(e * 100.0f), SEQ_R_U_GEN, 2048 + i)) {
            for (v = 0; v < active; v++) {
                int vv = vel - v * 5;
                if (vv < 48) vv = 48;
                written += u_put_deg(f, v, i, deg + v * 2, vv, 75);
            }
        }
    }
    if (written == 0 && steps > 0) {
        written += u_put_deg(f, 0, 0, 0, 100, 75);
        if (steps >= 4) {
            int l2 = f->lanes > 1 ? 1 : 0;
            written += u_put_deg(f, l2, steps / 2, 4, 90, 75);
        }
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_conductor = {
    "conductor", "CONDUCTOR", "MACRO", "Multi-bar energy bus director",
    {
        conductor_ugen_params[0], conductor_ugen_params[1],
        conductor_ugen_params[2], conductor_ugen_params[3],
        conductor_ugen_params[4], conductor_ugen_params[5],
        conductor_ugen_params[6]
    },
    conductor_fill, NULL
};

