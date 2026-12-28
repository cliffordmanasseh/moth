#include "types.h"
#include "rt/fastmath.h"

#include <math.h>

#include <string.h>

/* Control-context generator code: size over speed on this 2 MiB part. */
#pragma GCC optimize("Os")

#include "ufill.h"

/* ---- unified gen ------------------------------------------------------ */

/* The fills are control-context code, not the audio path: size matters on
 * this 2 MiB part, so this new block is built for size. */
static const seq_ugen_param_t ants_ugen_params[SEQ_UGEN_PARAMS] = {
    UP("COLONY", "CLNY", SEQ_UGEN_I8, 1.0f, 8.0f, 4.0f),
    UP("EVAP RATE", "EVAP", SEQ_UGEN_PCT, 0.0f, 100.0f, 35.0f),
    UP("TRAIL BIAS", "BIAS", SEQ_UGEN_PCT, 0.0f, 100.0f, 65.0f),
    UP("THRESHOLD", "THRS", SEQ_UGEN_PCT, 0.0f, 100.0f, 45.0f),
    UP("STEP SIZE", "STSZ", SEQ_UGEN_I8, 1.0f, 4.0f, 1.0f),
    UP("FOOD NODES", "FOOD", SEQ_UGEN_I8, 1.0f, 4.0f, 2.0f),
    UP("WANDER", "WNDR", SEQ_UGEN_PCT, 0.0f, 100.0f, 30.0f)
};

/* Pheromone-trace walk on the steps x lanes torus.  Ants deposit, follow the
 * strongest of the three cells ahead with TRAIL BIAS, otherwise wander (the
 * WANDER knob), evaporate every EVAP tick, and the THRESHOLD turns the
 * visitation count into notes.  FOOD NODES are fixed attractive cells; each
 * one lifts the note an octave.  STEP SIZE strides the pitch walk. */
static int ants_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int colony = u_val_i(f, 0, 1, 8);
    int evap = u_pct(f, 1);
    int bias = u_pct(f, 2);
    int thr = u_pct(f, 3);
    int stride = u_val_i(f, 4, 1, 4);
    int food = u_val_i(f, 5, 1, 4);
    int wander = u_pct(f, 6);
    int lanes = f->lanes, steps = f->steps, cells;
    float *trail = f->scratch->trail;
    uint8_t *hits = f->scratch->mark;
    int i, t, lane, step, written = 0;
    float decay;

    if (lanes < 1 || steps < 1) return 0;
    cells = lanes * steps;
    memset(trail, 0, (size_t)cells * sizeof(float));
    memset(hits, 0, (size_t)cells);
    decay = 1.0f - (0.02f + (float)evap * 0.004f);
    decay *= decay;
    for (i = 0; i < colony; i++) {
        int x = (int)(u_rand(f, SEQ_R_U_GEN, i * 3) % (uint32_t)steps);
        int y = (int)(u_rand(f, SEQ_R_U_GEN, i * 3 + 1) % (uint32_t)lanes);

        for (t = 0; t < steps; t++) {
            int idx = y * steps + x;
            int x1 = (x + 1) % steps;
            int d;

            if (hits[idx] < 255) hits[idx]++;
            trail[idx] += 1.0f + (float)((x % (steps / food + 1)) == 0) * 0.5f;
            if (u_chance(f, 100 - bias, SEQ_R_U_GEN, 4096 + i * 512 + t)) {
                if (u_chance(f, wander, SEQ_R_U_GEN, 8192 + i * 512 + t))
                    d = (int)(u_rand(f, SEQ_R_U_GEN, 12288 + i * 512 + t) %
                              3u) - 1;
                else
                    d = 0;
            } else {
                int cand[3], k;
                float bestv = -1.0f;

                cand[0] = (y + lanes - 1) % lanes;
                cand[1] = y;
                cand[2] = (y + 1) % lanes;
                d = 0;
                for (k = 0; k < 3; k++) {
                    float v = trail[cand[k] * steps + x1];

                    if (v > bestv) { bestv = v; d = k - 1; }
                }
            }
            y = (y + d + lanes) % lanes;
            x = x1;
        }
        /* Evaporate once between ants instead of every 4 ticks inside the
         * walk: a single ant never revisits a column and uniform scaling
         * preserves the 3-cell argmax, cutting SDRAM traffic up to 64x. */
        if (i + 1 < colony) {
            int k;

            for (k = 0; k < cells; k++)
                trail[k] *= decay;
        }
    }
    /* Normalise the visits: a cell visited by two ants reaches ~100. */
    for (lane = 0; lane < lanes; lane++) {
        for (step = 0; step < steps; step++) {
            int h = hits[lane * steps + step];
            int scale_l = lanes > 3 ? lanes : 3;
            int p = h * 100 * scale_l / (colony * 6);
            int deg, vel;

            if (h == 0 || p < thr) continue;
            deg = (lane * 2 + step / stride) % 11 - 2;
            if (food > 1 && (step % (steps / food + 1)) == 0) deg += 7;
            vel = 70 + p / 3 + lane * 3;
            if (vel > 127) vel = 127;
            written += u_put_deg(f, lane, step, deg, vel, 75);
        }
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_ants = {
    "ANTS",
    {
        ants_ugen_params[0], ants_ugen_params[1], ants_ugen_params[2],
        ants_ugen_params[3], ants_ugen_params[4], ants_ugen_params[5],
        ants_ugen_params[6]
    },
    ants_fill
};

