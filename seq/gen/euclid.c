#include "types.h"
#include "rt/fastmath.h"

#include <math.h>
#include <string.h>
#include "ufill.h"

/* ---- unified gen ------------------------------------------------------ */

/* The fills are control-context code, not the audio path: size matters on
 * this 2 MiB part, so this new block is built for size. */
static const char *const eu_pitch_names[] = { "ROOT", "WALK", "UP" };

static const seq_ugen_param_t eu_ugen_params[SEQ_UGEN_PARAMS] = {
    UP("HITS", "HITS", SEQ_UGEN_I8, 1.0f, 16.0f, 5.0f),
    UP("ROTATE", "ROT", SEQ_UGEN_I8, 0.0f, 15.0f, 0.0f),
    UP("ACCENT", "ACNT", SEQ_UGEN_PCT, 0.0f, 100.0f, 50.0f),
    UP("SUB-HITS", "SUB", SEQ_UGEN_I8, 0.0f, 8.0f, 0.0f),
    UP("SUB-ROT", "SROT", SEQ_UGEN_I8, 0.0f, 15.0f, 2.0f),
    UPE("PITCH MODE", "PMOD", eu_pitch_names, 1.0f),
    UP("BAR SHIFT", "BSHF", SEQ_UGEN_I8, 0.0f, 7.0f, 0.0f)
};

/* Bjorklund's even distribution (the same closed form as the page's
 * EuSP-notation: floor((i+1)h/s) > floor(i*h/s)).  HITS on a 16-step bar with
 * ROTATE and a per-bar BAR SHIFT, ACCENT on the bar's downbeat, and an
 * optional SUB-HITS layer on lane 1 with its own rotation. */
static int euclid_hit(int i, int hits, int steps, int rot)
{
    int pos = (i - rot) % steps;

    if (hits <= 0 || steps <= 0) return 0;
    if (hits >= steps) return 1;
    if (pos < 0) pos += steps;
    return ((pos * hits) % steps) < hits;
}

static int eu_ugen_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int hits = u_val_i(f, 0, 1, 16);
    int rot = u_val_i(f, 1, 0, 15);
    int accent = u_pct(f, 2);
    int sub = u_val_i(f, 3, 0, 8);
    int subrot = u_val_i(f, 4, 0, 15);
    int pmode = u_val_i(f, 5, 0, 2);
    int bshift = u_val_i(f, 6, 0, 7);
    int step, walk = 0, written = 0;

    for (step = 0; step < f->steps; step++) {
        int bar = step / 16;
        int idx = step % 16;
        int r = (rot + bar * bshift) % 16;
        int deg = 0, vel = 84;

        if (euclid_hit(idx, hits, 16, r)) {
            if (pmode == 1) {
                walk += (int)(u_rand(f, SEQ_R_U_GEN, 1024 + step) & 1u) ? 1 : -1;
                deg = walk;
            } else if (pmode == 2) {
                deg = idx % 8;
            }
            if (idx == 0 && u_chance(f, accent, SEQ_R_U_GEN, 2048 + bar))
                vel = 122;
            else if (idx % 4 == 0)
                vel = 100;
            /* Spread the hits over the voices, downbeat on lane 0. */
            int lane = (int)(u_rand(f, SEQ_R_U_GEN, 3072 + step) %
                             (uint32_t)f->lanes);
            if (idx == 0) lane = 0;
            written += u_put_deg(f, lane, step, deg, vel, 60);
        }
        if (sub > 0 && f->lanes > 1 &&
            euclid_hit(idx, sub, 16, subrot) &&
            !euclid_hit(idx, hits, 16, r)) {
            int slane = (f->lanes > 2) ? (1 + (step % (f->lanes - 1))) : 1;
            written += u_put_deg(f, slane, step, (idx % 5) + 2, 68, 50);
        }
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_euclid = {
    "euclid", "EUCLID", "RHYTHM", "Bjorklund even hit distribution",
    {
        eu_ugen_params[0], eu_ugen_params[1], eu_ugen_params[2],
        eu_ugen_params[3], eu_ugen_params[4], eu_ugen_params[5],
        eu_ugen_params[6]
    },
    eu_ugen_fill, NULL
};

