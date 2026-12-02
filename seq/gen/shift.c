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
static const char *const shift_dir_names[] = { "RIGHT", "LEFT", "ALT" };
static const char *const shift_reset_names[] = { "OFF", "2B", "4B", "8B", "16B" };

static const seq_ugen_param_t shift_ugen_params[SEQ_UGEN_PARAMS] = {
    UP("HITS", "HITS", SEQ_UGEN_I8, 1.0f, 16.0f, 6.0f),
    UP("SHIFT AMT", "SHFT", SEQ_UGEN_I8, 1.0f, 7.0f, 1.0f),
    UP("EVERY N", "EVRY", SEQ_UGEN_BARS, 1.0f, 4.0f, 1.0f),
    UPE("DIR", "DIR", shift_dir_names, 0.0f),
    UP("PITCH SHIFT", "PSHF", SEQ_UGEN_I8, -4.0f, 4.0f, 1.0f),
    UPE("RESET BARS", "RSTB", shift_reset_names, 2.0f),
    UP("ACCENT", "ACNT", SEQ_UGEN_PCT, 0.0f, 100.0f, 50.0f)
};

/* A Bjorklund rhythm that rotates one bar at a time: SHIFT AMT steps every
 * EVERY N bars, RIGHT/LEFT/ALT (alternating), with PITCH SHIFT degrees per
 * rotation.  RESET BARS snaps the rotation back, ACCENT lifts the first hit
 * of each step of the cycle. */
static int shift_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int hits = u_val_i(f, 0, 1, 16);
    int amt = u_val_i(f, 1, 1, 7);
    int every = u_val_i(f, 2, 1, 4);
    int dir = u_val_i(f, 3, 0, 2);
    int pshift = u_val_i(f, 4, -4, 4);
    int rst = u_val_i(f, 5, 0, 4);
    int accent = u_pct(f, 6);
    static const int reset_bars[5] = { 999, 2, 4, 8, 16 };
    int rbars = reset_bars[rst];
    int step, written = 0;

    for (step = 0; step < f->steps; step++) {
        int bar = step / 16;
        int rotbar = bar % rbars;
        int shift = (rotbar / every) * amt;
        int idx, deg, vel, lane = bar % f->lanes;

        if (dir == 1) shift = -shift;
        else if (dir == 2 && (rotbar / every) % 2) shift = -shift;
        idx = (step - shift) % 16;
        if (idx < 0) idx += 16;
        if (!((idx * hits) % 16 < hits)) continue;
        deg = (idx % 6) + (rotbar / every) * pshift;
        vel = (idx == 0 && u_chance(f, accent, SEQ_R_U_GEN, 256 + bar))
                  ? 95 + accent * 30 / 100 : 82;
        written += u_put_deg(f, lane, step, deg, vel, 70);
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_shift = {
    "shift", "SHIFT", "ROTATE", "Pattern that rotates each bar",
    {
        shift_ugen_params[0], shift_ugen_params[1], shift_ugen_params[2],
        shift_ugen_params[3], shift_ugen_params[4], shift_ugen_params[5],
        shift_ugen_params[6]
    },
    shift_fill, NULL
};

