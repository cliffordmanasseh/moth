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
static const char *const logistic_fold_names[] = { "WRAP", "REFL", "CLMP" };

static const seq_ugen_param_t logistic_ugen_params[SEQ_UGEN_PARAMS] = {
    UP("CHAOS R", "R", SEQ_UGEN_I8, 250.0f, 400.0f, 372.0f),
    UP("DENSITY", "DENS", SEQ_UGEN_PCT, 0.0f, 100.0f, 50.0f),
    UP("SPAN", "SPAN", SEQ_UGEN_STEPS, 4.0f, 24.0f, 12.0f),
    UP("THRESHOLD", "THRS", SEQ_UGEN_PCT, 0.0f, 100.0f, 45.0f),
    UP("INIT X", "INTX", SEQ_UGEN_I8, 5.0f, 95.0f, 40.0f),
    UPE("FOLD MODE", "FOLD", logistic_fold_names, 0.0f),
    UP("VEL COUPLE", "VCPL", SEQ_UGEN_PCT, 0.0f, 100.0f, 60.0f)
};

/* The logistic map x <- r x (1-x).  CHAOS R is the map's r (2.50..4.00; the
 * knob is in hundredths), INIT X the start, THRESHOLD which x values fire,
 * SPAN the pitch range in semitones and FOLD folds an over-range degree.
 * VEL COUPLE ties velocity to x, so a chaotic curve becomes a phrase. */
static int logistic_fill(void *vf)
{
    seq_ufill_t *f = vf;
    float r = u_val(f, 0) * 0.01f;
    int dens = u_pct(f, 1);
    int span = u_val_i(f, 2, 4, 24);
    int thr = u_pct(f, 3);
    float x = u_val(f, 4) * 0.01f;
    int fold = u_val_i(f, 5, 0, 2);
    int vc = u_pct(f, 6);
    int step, written = 0;

    if (x < 0.05f) x = 0.05f;
    if (x > 0.95f) x = 0.95f;
    for (step = 0; step < f->steps; step++) {
        int lane, deg, vel;

        x = r * x * (1.0f - x);
        if (x < 0.0f) x = 0.0f;
        if (x > 1.0f) x = 1.0f;
        if ((int)(x * 100.0f) < thr) continue;
        if (u_chance(f, dens, SEQ_R_U_GEN, 1024 + step) == 0) continue;
        lane = (int)(x * (float)f->lanes);
        if (lane >= f->lanes) lane = f->lanes - 1;
        deg = (int)(x * (float)span);
        if (fold == 1 && deg > 7) deg = 14 - deg;
        else if (fold == 2 && deg > 7) deg = 7;
        else if (fold == 0 && deg > 14) deg -= 15;
        vel = 65 + (int)(x * 60.0f * (float)vc / 100.0f) +
              (30 * (100 - vc) / 100);
        if (vel > 127) vel = 127;
        written += u_put_deg(f, lane, step, deg, vel, 75);
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_logistic = {
    "logistic", "LOGISTIC", "CHAOS", "Chaotic logistic map curve",
    {
        logistic_ugen_params[0], logistic_ugen_params[1],
        logistic_ugen_params[2], logistic_ugen_params[3],
        logistic_ugen_params[4], logistic_ugen_params[5],
        logistic_ugen_params[6]
    },
    logistic_fill, NULL
};

