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
static const char *const canon_tscl_names[] = { "1/2x", "1x", "2x" };
static const char *const canon_inv_names[] = { "OFF", "INV", "REV" };

static const seq_ugen_param_t canon_ugen_params[SEQ_UGEN_PARAMS] = {
    UP("DELAY", "DLY", SEQ_UGEN_STEPS, 1.0f, 8.0f, 4.0f),
    UP("TRANSPOSE", "TRNS", SEQ_UGEN_SEMI, -12.0f, 12.0f, 7.0f),
    UP("DECAY", "DCAY", SEQ_UGEN_PCT, 0.0f, 100.0f, 25.0f),
    UP("DENSITY", "DENS", SEQ_UGEN_PCT, 0.0f, 100.0f, 55.0f),
    UPE("TIME SCALE", "TSCL", canon_tscl_names, 1.0f),
    UPE("INVERT", "INV", canon_inv_names, 0.0f),
    UP("SPAN", "SPAN", SEQ_UGEN_STEPS, 4.0f, 24.0f, 12.0f)
};

/* A seed melody on lane 0, answered DELAY steps later on lanes 1.. by the
 * same figure transposed.  TIME SCALE stretches the answer (1/2x, 1x, 2x),
 * INVERT flips or reverses it, SPAN sets the melodic range, DECAY thins the
 * later voices and DENSITY sets the seed's rest rate. */
static int canon_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int dly = u_val_i(f, 0, 1, 8);
    int trans = u_val_i(f, 1, -12, 12);
    int dec = u_pct(f, 2);
    int dens = u_pct(f, 3);
    int tscale = u_val_i(f, 4, 0, 2);
    int inv = u_val_i(f, 5, 0, 2);
    int span = u_val_i(f, 6, 4, 24);
    int16_t *mel = f->scratch->mel;
    int steps = f->steps, i, v, written = 0;
    int deg = 0, leapmax;

    if (steps < 1) return 0;
    leapmax = span / 4 + 1;
    for (i = 0; i < steps; i++) {
        mel[i] = -100;
        if (!u_chance(f, dens, SEQ_R_U_GEN, 32 + i)) continue;
        deg += (int)(u_rand(f, SEQ_R_U_GEN, 2048 + i) %
                     (uint32_t)(2 * leapmax + 1)) - leapmax;
        if (deg > 14) deg = 14;
        if (deg < -7) deg = -7;
        mel[i] = (int16_t)deg;
        written += u_put_deg(f, 0, i, deg, 108 - i % 3 * 2, 75);
    }
    for (v = 1; v < f->lanes; v++) {
        int delay = dly * v;
        int wrap = delay >= steps;
        int off = wrap ? (delay % steps) : delay;

        if (wrap && off == 0) off = v % steps;
        for (i = 0; i < steps; i++) {
            int src, sdeg, note, vel, skip;

            if (!wrap && i < off) continue;
            src = (i - off + steps) % steps;
            if (tscale == 0) src /= 2;
            else if (tscale == 2) src = (src * 2) % steps;
            if (inv == 2) src = steps - 1 - src;
            if (src < 0 || src >= steps) continue;
            sdeg = mel[src];
            if (sdeg == -100) continue;
            if (inv == 1) sdeg = -sdeg;
            note = u_note(f, sdeg) + trans * v;
            if (note < SEQ_LANE_NOTE_MIN) note += 12;
            if (note > SEQ_LANE_NOTE_MAX) note -= 12;
            skip = dec * v / 2;
            if (u_chance(f, skip > 90 ? 90 : skip, SEQ_R_U_GEN,
                         4096 + v * 512 + i))
                continue;
            vel = 108 - dec * v / 8;
            if (vel < 40) vel = 40;
            written += u_put(f, v, i, note, vel, 75);
        }
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_canon = {
    "canon", "CANON", "DELAY", "Delayed & transposed self-melody",
    {
        canon_ugen_params[0], canon_ugen_params[1], canon_ugen_params[2],
        canon_ugen_params[3], canon_ugen_params[4], canon_ugen_params[5],
        canon_ugen_params[6]
    },
    canon_fill, NULL
};

