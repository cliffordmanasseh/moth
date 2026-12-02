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
static const seq_ugen_param_t markov_ugen_params[SEQ_UGEN_PARAMS] = {
    UP("ORDER", "ORDR", SEQ_UGEN_I8, 1.0f, 2.0f, 1.0f),
    UP("STEP BIAS", "BIAS", SEQ_UGEN_PCT, 0.0f, 100.0f, 65.0f),
    UP("REST PROB", "REST", SEQ_UGEN_PCT, 0.0f, 100.0f, 25.0f),
    UP("TEMP", "TEMP", SEQ_UGEN_PCT, 0.0f, 100.0f, 45.0f),
    UP("GRAVITY", "GRAV", SEQ_UGEN_PCT, 0.0f, 100.0f, 50.0f),
    UP("LEAP LIMIT", "LEAP", SEQ_UGEN_SEMI, 2.0f, 12.0f, 7.0f),
    UP("SELF-LOOP", "LOOP", SEQ_UGEN_PCT, 0.0f, 100.0f, 20.0f)
};

/* A degree chain.  ORDER 2 makes the previous interval bias the next move;
 * STEP BIAS prefers a one-degree step, TEMP widens the draw, LEAP LIMIT caps
 * the interval in semitones, GRAVITY pulls back to the root and SELF-LOOP
 * holds the current degree.  REST PROB leaves gaps. */
static int markov_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int order = u_val_i(f, 0, 1, 2);
    int bias = u_pct(f, 1);
    int rest = u_pct(f, 2);
    int temp = u_pct(f, 3);
    int grav = u_pct(f, 4);
    int leap = u_val_i(f, 5, 2, 12);
    int loop = u_pct(f, 6);
    int deg = 0, prev = 0, step, written = 0;
    int leap_deg = leap / 2 + 1;

    for (step = 0; step < f->steps; step++) {
        int lane, dir, v;

        if (u_chance(f, rest, SEQ_R_U_GEN, 256 + step)) continue;
        if (u_chance(f, loop, SEQ_R_U_GEN, 512 + step)) {
            /* hold */
        } else if (u_chance(f, bias, SEQ_R_U_GEN, 768 + step)) {
            dir = (u_rand(f, SEQ_R_U_GEN, 1024 + step) & 1u) ? 1 : -1;
            if (order == 2 && deg != prev)
                dir = deg > prev ? 1 : -1;
            deg += dir;
        } else {
            int span = 1 + (leap_deg - 1) * (100 - temp) / 100;

            dir = (int)(u_rand(f, SEQ_R_U_GEN, 1280 + step) %
                        (uint32_t)(2 * span + 1)) - span;
            deg += dir;
        }
        if (u_chance(f, grav / 2, SEQ_R_U_GEN, 1536 + step)) deg = 0;
        if (deg > 16) deg = 16;
        if (deg < -12) deg = -12;
        prev = deg;
        lane = step % f->lanes;
        v = 88 + (int)(u_rand(f, SEQ_R_U_GEN, 1792 + step) % 25u);
        written += u_put_deg(f, lane, step, deg, v, 75);
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_markov = {
    "markov", "MARKOV", "CHAIN", "Note-to-note transition chain",
    {
        markov_ugen_params[0], markov_ugen_params[1], markov_ugen_params[2],
        markov_ugen_params[3], markov_ugen_params[4], markov_ugen_params[5],
        markov_ugen_params[6]
    },
    markov_fill, NULL
};

