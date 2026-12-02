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
static const char *const math_seq_names[] = {
    "FIB", "PRIME", "COLLATZ", "TRIANG", "POW2"
};
static const char *const math_bit_names[] = { "OFF", "LSB", "PAR" };
static const char *const math_fold_names[] = { "WRAP", "BNCE", "OCT" };

static const seq_ugen_param_t mathseq_ugen_params[SEQ_UGEN_PARAMS] = {
    UPE("SEQUENCE", "SEQ", math_seq_names, 0.0f),
    UP("MODULO", "MOD", SEQ_UGEN_I8, 3.0f, 16.0f, 7.0f),
    UP("STRIDE", "STRD", SEQ_UGEN_I8, 1.0f, 5.0f, 1.0f),
    UP("DENSITY", "DENS", SEQ_UGEN_PCT, 0.0f, 100.0f, 60.0f),
    UP("OFFSET", "OFFS", SEQ_UGEN_I8, 0.0f, 32.0f, 0.0f),
    UPE("BIT GATE", "BGAT", math_bit_names, 0.0f),
    UPE("FOLD", "FOLD", math_fold_names, 0.0f)
};

/* An integer sequence (Fibonacci, primes, Collatz, triangular, powers of
 * two) modulo MODULO, sampled by STRIDE and OFFSET, folded into the scale.
 * BIT GATE drops by parity or low bit and FOLD handles a degree that leaves
 * the range (wrap, bounce or octave).  Velocity follows the integer too
 * (72..112 by its residue mod 5), with an accent every fourth step and a
 * dip where the conductor bus is low. */
static int mathseq_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int mode = u_val_i(f, 0, 0, 4);
    int mod = u_val_i(f, 1, 3, 16);
    int stride = u_val_i(f, 2, 1, 5);
    int dens = u_pct(f, 3);
    int offs = u_val_i(f, 4, 0, 32);
    int bgate = u_val_i(f, 5, 0, 2);
    int fold = u_val_i(f, 6, 0, 2);
    static const int primes[16] = {
        2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53
    };
    int a = 1, b = 1, c = 7 + offs, step, written = 0;

    for (step = 0; step < f->steps; step++) {
        int val, deg, lane, vel;

        switch (mode) {
        case 1:
            val = primes[(step * stride + offs) % 16];
            break;
        case 2:
            val = c;
            c = (c % 2 == 0) ? c / 2 : 3 * c + 1;
            if (c <= 1) c = 9 + step + offs;
            break;
        case 3:
            val = ((step + offs) * (step + offs + 1)) / 2;
            break;
        case 4:
            val = 1 << ((step + offs) % 6);
            break;
        default:
            val = a + offs;
            {
                int t = a + b;

                a = b;
                b = t % 64;
            }
            break;
        }
        if (bgate == 1 && (val & 1) == 0) continue;
        if (bgate == 2 && (val % 3) == 0) continue;
        if (!u_chance(f, dens, SEQ_R_U_GEN, 1024 + step)) continue;
        deg = val % mod;
        if (fold == 1 && deg > 7) deg = 14 - deg;
        else if (fold == 2) deg = (deg % 7) + (val % 2) * 7;
        lane = (int)((uint32_t)val % (uint32_t)f->lanes);
        vel = 72 + (int)((uint32_t)val % 5u) * 10;
        if ((step & 3) == 0) vel += 10;
        if (u_energy(f, step) < 0.5f) vel -= 12;
        written += u_put_deg(f, lane, step, deg, vel, 75);
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_mathseq = {
    "mathseq", "MATHSEQ", "INT", "Integer sequences mapped to scale",
    {
        mathseq_ugen_params[0], mathseq_ugen_params[1], mathseq_ugen_params[2],
        mathseq_ugen_params[3], mathseq_ugen_params[4], mathseq_ugen_params[5],
        mathseq_ugen_params[6]
    },
    mathseq_fill, NULL
};

