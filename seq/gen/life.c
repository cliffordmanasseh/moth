#include "types.h"
#include "rt/fastmath.h"

#include <math.h>

#include <string.h>
#include "ufill.h"

/* ---- unified gen ------------------------------------------------------ */

/* The fills are control-context code, not the audio path: size matters on
 * this 2 MiB part, so this new block is built for size. */
static const char *const life_wrap_names[] = { "TORUS", "WALL" };
static const char *const life_axis_names[] = { "ROW", "COL", "DIAG" };

static const seq_ugen_param_t life_ugen_params[SEQ_UGEN_PARAMS] = {
    UP("BIRTH RULE", "BRTH", SEQ_UGEN_I8, 1.0f, 8.0f, 3.0f),
    UP("SURVIVE", "SURV", SEQ_UGEN_I8, 1.0f, 8.0f, 2.0f),
    UP("INIT DENS", "INIT", SEQ_UGEN_PCT, 0.0f, 100.0f, 35.0f),
    UP("GEN SPEED", "GSPD", SEQ_UGEN_I8, 1.0f, 4.0f, 1.0f),
    UPE("WRAP", "WRAP", life_wrap_names, 0.0f),
    UPE("PITCH AXIS", "AXIS", life_axis_names, 0.0f),
    UP("INJECT", "INJ", SEQ_UGEN_PCT, 0.0f, 100.0f, 15.0f)
};

/* Conway-style colony on an 8-lane x 16-step torus, re-evolved GEN SPEED
 * times per 16-step page so the colony keeps moving across a long Steps.
 * BIRTH/SURVIVE are neighbour counts, INJECT re-seeds dead cells, and PITCH
 * AXIS maps the cell to a degree over the row, the column or the diagonal. */
static int life_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int birth = u_val_i(f, 0, 1, 8);
    int surv = u_val_i(f, 1, 1, 8);
    int dens = u_pct(f, 2);
    int speed = u_val_i(f, 3, 1, 4);
    int wrap = u_val_i(f, 4, 0, 1);
    int axis = u_val_i(f, 5, 0, 2);
    int inject = u_pct(f, 6);
    uint8_t *board = f->scratch->board[0];
    uint8_t *nb = f->scratch->board[1];
    int y, x, g, page, page_n, step, written = 0;

    for (y = 0; y < SEQ_LANE_COUNT; y++)
        for (x = 0; x < 16; x++)
            board[y * 16 + x] = u_chance(f, dens, SEQ_R_U_GEN,
                                         (y * 16 + x)) ? 1u : 0u;
    page_n = (f->steps + 15) / 16;
    for (page = 0; page < page_n; page++) {
        int first = page * 16;
        int last = first + 16;

        if (last > f->steps) last = f->steps;
        for (y = 0; y < f->lanes; y++) {
            for (x = 0; x < 16; x++) {
                int yy, xx, cnt = 0;

                for (yy = -1; yy <= 1; yy++)
                    for (xx = -1; xx <= 1; xx++) {
                        int ny, nx;

                        if (!xx && !yy) continue;
                        ny = y + yy;
                        nx = x + xx;
                        if (wrap == 0) {
                            ny = (ny + SEQ_LANE_COUNT) % SEQ_LANE_COUNT;
                            nx = (nx + 16) % 16;
                        } else if (ny < 0 || ny >= f->lanes ||
                                   nx < 0 || nx >= 16) {
                            continue;
                        }
                        cnt += board[ny * 16 + nx];
                    }
                if (board[y * 16 + x])
                    nb[y * 16 + x] = cnt == surv || cnt == surv + 1 ? 1u : 0u;
                else
                    nb[y * 16 + x] = cnt == birth ? 1u : 0u;
                if (!nb[y * 16 + x] &&
                    u_chance(f, inject / 4, SEQ_R_U_GEN,
                             page * 256 + y * 16 + x))
                    nb[y * 16 + x] = 1u;
            }
        }
        for (g = 1; g < speed; g++) {
            memcpy(board, nb, SEQ_LANE_COUNT * 16);
            for (y = 0; y < f->lanes; y++)
                for (x = 0; x < 16; x++) {
                    int yy, xx, cnt = 0;

                    for (yy = -1; yy <= 1; yy++)
                        for (xx = -1; xx <= 1; xx++) {
                            int ny, nx;

                            if (!xx && !yy) continue;
                            ny = y + yy;
                            nx = x + xx;
                            if (wrap == 0) {
                                ny = (ny + SEQ_LANE_COUNT) % SEQ_LANE_COUNT;
                                nx = (nx + 16) % 16;
                            } else if (ny < 0 || ny >= f->lanes ||
                                       nx < 0 || nx >= 16) {
                                continue;
                            }
                            cnt += board[ny * 16 + nx];
                        }
                    if (board[y * 16 + x])
                        nb[y * 16 + x] =
                            cnt == surv || cnt == surv + 1 ? 1u : 0u;
                    else
                        nb[y * 16 + x] = cnt == birth ? 1u : 0u;
                }
        }
        memcpy(board, nb, SEQ_LANE_COUNT * 16);
        for (step = first; step < last; step++) {
            int cell = step - first;
            int lane;

            for (lane = 0; lane < f->lanes; lane++) {
                int deg, vel = 90;

                if (!board[lane * 16 + cell]) continue;
                if (axis == 1) deg = cell % 8;
                else if (axis == 2) deg = (lane + cell) % 8;
                else deg = lane * 2;
                if (u_energy(f, step) < 0.5f) vel = 78;
                written += u_put_deg(f, lane, step, deg, vel, 75);
            }
        }
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_life = {
    "life", "LIFE", "2D-CA", "Conway Game of Life colony",
    {
        life_ugen_params[0], life_ugen_params[1], life_ugen_params[2],
        life_ugen_params[3], life_ugen_params[4], life_ugen_params[5],
        life_ugen_params[6]
    },
    life_fill, NULL
};

