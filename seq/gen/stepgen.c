#include "ufill.h"

#include <string.h>

#pragma GCC optimize("Os")

/* Step-Gen: conditional logic and clock gates.
 * Two divisor clocks A and B are combined by a logic op; RESET DIV restarts
 * the pair, INVERT flips the result and SHIFT offsets the grid.  GATE sets
 * the note length.  No randomness is needed for the rhythm, but the pitch
 * and velocity still draw from the seeded stream so a new SEED re-colours the
 * line without moving the gates.
 */

static const char *const sg_op_names[] = { "AND", "OR", "XOR", "NAND" };
static const char *const sg_inv_names[] = { "OFF", "ON" };

static const seq_ugen_param_t stepgen_ugen_params[SEQ_UGEN_PARAMS] = {
    UPE("LOGIC OP", "OP", sg_op_names, 2.0f),
    UP("DIV A", "DIVA", SEQ_UGEN_I8, 1.0f, 8.0f, 3.0f),
    UP("DIV B", "DIVB", SEQ_UGEN_I8, 1.0f, 8.0f, 5.0f),
    UP("GATE", "GATE", SEQ_UGEN_PCT, 0.0f, 100.0f, 65.0f),
    UP("RESET DIV", "RST", SEQ_UGEN_I8, 4.0f, 32.0f, 16.0f),
    UPE("INVERT", "INV", sg_inv_names, 0.0f),
    UP("SHIFT", "SHFT", SEQ_UGEN_I8, 0.0f, 15.0f, 0.0f)
};

static int stepgen_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int op = u_val_i(f, 0, 0, 3);
    int diva = u_val_i(f, 1, 1, 8);
    int divb = u_val_i(f, 2, 1, 8);
    int gate = u_pct(f, 3);
    int reset = u_val_i(f, 4, 4, 32);
    int inv = u_val_i(f, 5, 0, 1);
    int shift = u_val_i(f, 6, 0, 15);
    int step, written = 0;

    for (step = 0; step < f->steps; step++) {
        int k = (step + shift) % reset;
        int a = (k % diva) == 0;
        int b = (k % divb) == 0;
        int fire, lane, deg, vel;
        uint32_t r = u_rand(f, SEQ_R_U_GEN, 0x400 + step);

        switch (op) {
        case 0: fire = a && b; break;
        case 1: fire = a || b; break;
        case 2: fire = a != b; break;
        default: fire = !(a && b); break;
        }
        if (inv) fire = !fire;
        if (!fire) continue;
        lane = a && b ? 0 : (a ? 0 : 1) % f->lanes;
        /* The gates are the logic; pitch and velocity draw from the seeded
         * stream, so a new seed re-colours the line without moving them. */
        deg = (k % 7) + (b ? 2 : 0) + (int)((r >> 8) % 3u) - 1;
        vel = (a && b ? 115 : 88) + (int)(r % 9u) - 4;
        written += u_put_deg(f, lane, step, deg, vel, 25 + gate);
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_stepgen = {
    "stepgen", "STEP-GEN", "LOGIC", "Conditional logic & clock gates",
    {
        stepgen_ugen_params[0], stepgen_ugen_params[1], stepgen_ugen_params[2],
        stepgen_ugen_params[3], stepgen_ugen_params[4], stepgen_ugen_params[5],
        stepgen_ugen_params[6]
    },
    stepgen_fill, NULL
};
