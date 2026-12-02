#include "types.h"
#include "rt/fastmath.h"

#include <math.h>

#include <string.h>
#include "ufill.h"

/* ---- unified gen ------------------------------------------------------ */

/* The fills are control-context code, not the audio path: size matters on
 * this 2 MiB part, so this new block is built for size. */
static const char *const eca_wrap_names[] = { "TORUS", "ZERO", "MIRR" };
static const char *const eca_pmap_names[] = { "COL", "SUM", "AGE" };
static const char *const eca_inv_names[] = { "OFF", "ON" };

static const seq_ugen_param_t eca_ugen_params[SEQ_UGEN_PARAMS] = {
    UP("RULE #", "RULE", SEQ_UGEN_I8, 0.0f, 255.0f, 110.0f),
    UP("INIT DENS", "INIT", SEQ_UGEN_PCT, 0.0f, 100.0f, 40.0f),
    UP("READ ROW", "ROW", SEQ_UGEN_I8, 1.0f, 16.0f, 4.0f),
    UPE("WRAP", "WRAP", eca_wrap_names, 0.0f),
    UPE("PITCH MAP", "PMAP", eca_pmap_names, 0.0f),
    UP("ROW STRIDE", "RSTR", SEQ_UGEN_I8, 1.0f, 4.0f, 1.0f),
    UPE("INVERT", "INV", eca_inv_names, 0.0f)
};

/* One-dimensional elementary cellular automaton: INIT DENS seeds the 16-cell
 * row, RULE # evolves it, READ ROW x ROW STRIDE generations are run before
 * the row is read out across Steps.  WRAP picks the edge rule, PITCH MAP
 * turns the neighbourhood into a degree, INVERT silences the live cells. */
static int eca_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int rule = u_val_i(f, 0, 0, 255);
    int init = u_pct(f, 1);
    int row_read = u_val_i(f, 2, 1, 16);
    int wrap = u_val_i(f, 3, 0, 2);
    int pmap = u_val_i(f, 4, 0, 2);
    int rstride = u_val_i(f, 5, 1, 4);
    int inv = u_val_i(f, 6, 0, 1);
    uint8_t row[16], next[16], age[16];
    int i, r, any = 0, step, written = 0;

    for (i = 0; i < 16; i++) {
        row[i] = u_chance(f, init, SEQ_R_U_GEN, 256 + i) ? 1u : 0u;
        age[i] = 0;
        any |= row[i];
    }
    if (!any) row[8] = 1;
    for (r = 0; r < row_read * rstride; r++) {
        for (i = 0; i < 16; i++) {
            int l, c = row[i], rr;

            if (wrap == 1) {
                l = i > 0 ? row[i - 1] : 0;
                rr = i < 15 ? row[i + 1] : 0;
            } else if (wrap == 2) {
                l = row[i > 0 ? i - 1 : 1];
                rr = row[i < 15 ? i + 1 : 14];
            } else {
                l = row[(i + 15) & 15];
                rr = row[(i + 1) & 15];
            }
            next[i] = (uint8_t)((rule >> ((l << 2) | (c << 1) | rr)) & 1);
            age[i] = next[i] ? (uint8_t)(age[i] + 1) : 0;
        }
        memcpy(row, next, sizeof row);
    }
    for (step = 0; step < f->steps; step++) {
        int idx = step % 16;
        int bit = inv ? 1 - row[idx] : row[idx];
        int lane, deg, vel = 95;

        if (!bit) continue;
        lane = (int)(u_rand(f, SEQ_R_U_GEN, 512 + step) % (uint32_t)f->lanes);
        switch (pmap) {
        case 1:
            deg = row[(idx + 15) & 15] + row[(idx + 1) & 15] + lane * 2;
            break;
        case 2:
            deg = age[idx] % 8;
            break;
        default:
            deg = idx % 8;
            break;
        }
        if (u_energy(f, step) < 0.5f) vel = 84;
        written += u_put_deg(f, lane, step, deg, vel, 75);
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_eca = {
    "eca", "ECA", "1D-CA", "Elementary cellular automaton",
    {
        eca_ugen_params[0], eca_ugen_params[1], eca_ugen_params[2],
        eca_ugen_params[3], eca_ugen_params[4], eca_ugen_params[5],
        eca_ugen_params[6]
    },
    eca_fill, NULL
};

