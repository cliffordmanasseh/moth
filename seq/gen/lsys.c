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
static const char *const lsys_rule_names[] = { "ALGAE", "KOCH", "FERN", "CANTOR" };
static const char *const lsys_axiom_names[] = { "A", "AB", "F", "X" };

static const seq_ugen_param_t lsys_ugen_params[SEQ_UGEN_PARAMS] = {
    UPE("RULE", "RULE", lsys_rule_names, 0.0f),
    UP("ITERATIONS", "ITER", SEQ_UGEN_I8, 1.0f, 5.0f, 3.0f),
    UP("PITCH STEP", "PSTP", SEQ_UGEN_I8, 1.0f, 7.0f, 2.0f),
    UP("DENSITY", "DENS", SEQ_UGEN_PCT, 0.0f, 100.0f, 60.0f),
    UPE("AXIOM", "AXIM", lsys_axiom_names, 0.0f),
    UP("BRANCH OCT", "BOCT", SEQ_UGEN_OCT, -2.0f, 2.0f, 1.0f),
    UP("MUTATE", "MUT", SEQ_UGEN_PCT, 0.0f, 100.0f, 15.0f)
};

/* Lindenmayer rewrite.  A short alphabet (A, B, F, X) is rewritten
 * ITERATIONS times, then walked: A raises the degree, B lowers it, F and X
 * stamp a note, X also jumps a BRANCH OCT octave.  PITCH STEP is the walk
 * increment, DENSITY thins the stamps and MUTATE flips a symbol.  Velocity
 * comes from the walk: a branch (X) hits hardest, a plain stamp (F) is the
 * softest, and the current degree adds a rise-and-fall contour; a low
 * conductor bus dips it. */
static int lsys_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int rule = u_val_i(f, 0, 0, 3);
    int iter = u_val_i(f, 1, 1, 5);
    int pstep = u_val_i(f, 2, 1, 7);
    int dens = u_pct(f, 3);
    int axiom = u_val_i(f, 4, 0, 3);
    int boct = u_val_i(f, 5, -2, 2);
    int mut = u_pct(f, 6);
    char buf[512], next[512];
    int len = 0, i, it, step, deg = 0, oct = 0, written = 0;

    if (axiom == 0) { buf[len++] = 'A'; }
    else if (axiom == 1) { buf[len++] = 'A'; buf[len++] = 'B'; }
    else if (axiom == 2) { buf[len++] = 'F'; }
    else { buf[len++] = 'X'; }
    for (it = 0; it < iter && len > 0; it++) {
        int n = 0;

        for (i = 0; i < len && n < 500; i++) {
            char c = buf[i];

            if (u_chance(f, mut, SEQ_R_U_GEN, it * 64 + i))
                c = (char)('A' + (int)(u_rand(f, SEQ_R_U_GEN,
                                              it * 64 + i) % 3u));
            switch (rule) {
            case 0:                     /* ALGAE: A->AB, B->A          */
                if (c == 'A') { next[n++] = 'A'; next[n++] = 'B'; }
                else next[n++] = 'A';
                break;
            case 1:                     /* KOCH: F->F+F-F              */
                if (c == 'F') {
                    next[n++] = 'F'; next[n++] = 'A';
                    next[n++] = 'F'; next[n++] = 'B'; next[n++] = 'F';
                } else next[n++] = c;
                break;
            case 2:                     /* FERN: X->F+X, F->FF        */
                if (c == 'X') { next[n++] = 'F'; next[n++] = 'X'; }
                else if (c == 'F') { next[n++] = 'F'; next[n++] = 'F'; }
                else next[n++] = c;
                break;
            default:                    /* CANTOR: A->ABA, B->BBB     */
                if (c == 'A') {
                    next[n++] = 'A'; next[n++] = 'B'; next[n++] = 'A';
                } else if (c == 'B') {
                    next[n++] = 'B'; next[n++] = 'B'; next[n++] = 'B';
                } else next[n++] = c;
                break;
            }
        }
        len = n;
        memcpy(buf, next, (size_t)n);
    }
    for (step = 0; step < f->steps; step++) {
        char c = len > 0 ? buf[step % len] : 'F';
        int lane = 0, vel;

        if (c == 'A') deg += pstep;
        else if (c == 'B') deg -= pstep;
        else if (c == 'X') {
            oct += boct;
            if (oct > 2) oct = -2;
        }
        if (deg > 14) deg = 14;
        if (deg < -14) deg = -14;
        if (c != 'F' && c != 'X' && c != 'A') continue;
        if (!u_chance(f, dens, SEQ_R_U_GEN, 2048 + step)) continue;
        lane = (int)(u_rand(f, SEQ_R_U_GEN, 4096 + step) %
                     (uint32_t)f->lanes);
        vel = (c == 'X' ? 110 : c == 'A' ? 94 : 80) + deg * 2;
        if (u_energy(f, step) < 0.5f) vel -= 12;
        if (vel < 40) vel = 40;
        if (vel > 127) vel = 127;
        written += u_put_deg(f, lane, step, deg + oct * 7, vel, 75);
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_lsys = {
    "lsys", "LSYS", "TREE", "Lindenmayer branching rewrite",
    {
        lsys_ugen_params[0], lsys_ugen_params[1], lsys_ugen_params[2],
        lsys_ugen_params[3], lsys_ugen_params[4], lsys_ugen_params[5],
        lsys_ugen_params[6]
    },
    lsys_fill, NULL
};

