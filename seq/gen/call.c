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
static const char *const call_ans_names[] = { "ECHO", "INV", "FIFTH", "VAR" };

static const seq_ugen_param_t call_ugen_params[SEQ_UGEN_PARAMS] = {
    UP("PHRASE LEN", "PLEN", SEQ_UGEN_STEPS, 2.0f, 8.0f, 4.0f),
    UPE("ANSWER", "ANSW", call_ans_names, 0.0f),
    UP("GAP", "GAP", SEQ_UGEN_STEPS, 0.0f, 4.0f, 1.0f),
    UP("VARIATION", "VAR", SEQ_UGEN_PCT, 0.0f, 100.0f, 30.0f),
    UP("CALL DENS", "CDNS", SEQ_UGEN_PCT, 0.0f, 100.0f, 65.0f),
    UP("ANS SHIFT", "ASHF", SEQ_UGEN_OCT, -2.0f, 2.0f, 0.0f),
    UP("RESOLVE", "RSLV", SEQ_UGEN_PCT, 0.0f, 100.0f, 60.0f)
};

/* Call-and-response: a PHRASE LEN motif on lane 0 at CALL DENS, then its
 * ANSWER (echo, inversion, a fifth up or a varied restatement) on lane 1
 * after GAP steps, shifted ANS SHIFT octaves.  The last answer note resolves
 * to the root with RESOLVE.  The cycle repeats to fill Steps. */
static int call_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int plen = u_val_i(f, 0, 2, 8);
    int ans = u_val_i(f, 1, 0, 3);
    int gap = u_val_i(f, 2, 0, 4);
    int vary = u_pct(f, 3);
    int dens = u_pct(f, 4);
    int shift = u_val_i(f, 5, -2, 2);
    int resolve = u_pct(f, 6);
    int motif[8];
    int cycle = plen * 2 + gap;
    int word, i, step, written = 0;

    for (i = 0; i < 8; i++) motif[i] = -1;
    for (i = 0; i < plen; i++)
        if (u_chance(f, dens, SEQ_R_U_GEN, 64 + i))
            motif[i] = (int)(u_rand(f, SEQ_R_U_GEN, 96 + i) % 8u);
    /* At least one call so the phrase is audible. */
    if (motif[0] < 0) motif[0] = 0;
    for (word = 0, step = 0; step < f->steps; step++) {
        int pos = (unsigned)step % (unsigned)cycle;
        int deg;

        if (pos < plen) {
            deg = motif[pos];
            if (deg >= 0) {
                int l;
                for (l = 0; l < f->lanes; l += 2) {
                    int k = l / 2;
                    int vel = 102 - k * 8;
                    if (vel < 56) vel = 56;
                    written += u_put_deg(f, l, step, deg + k * 2, vel, 75);
                }
            }
        } else if (pos >= plen + gap) {
            i = pos - (plen + gap);
            if (i >= plen) continue;
            deg = motif[i];
            if (deg < 0) continue;
            switch (ans) {
            case 1: deg = 7 - deg; break;
            case 2: deg += 4; break;
            case 3:
                if (u_chance(f, vary, SEQ_R_U_GEN, 256 + step))
                    deg = (int)(u_rand(f, SEQ_R_U_GEN, 512 + step) % 8u);
                break;
            default: break;
            }
            if (i == plen - 1 && u_chance(f, resolve, SEQ_R_U_GEN, 768 + step))
                deg = 0;
            if (f->lanes <= 1) {
                written += u_put_deg(f, 0, step, deg + shift * 7, 88, 75);
            } else {
                int l;
                for (l = 1; l < f->lanes; l += 2) {
                    int k = l / 2;
                    int vel = 88 - k * 8;
                    if (vel < 48) vel = 48;
                    written += u_put_deg(f, l, step,
                                         deg + shift * 7 + k * 2, vel, 75);
                }
            }
        }
        word += 0;
    }
    (void)word;
    return written;
}

const seq_ugen_gen_t seq_ugen_call = {
    "call", "CALL", "PHRASE", "Call-and-response phrasing",
    {
        call_ugen_params[0], call_ugen_params[1], call_ugen_params[2],
        call_ugen_params[3], call_ugen_params[4], call_ugen_params[5],
        call_ugen_params[6]
    },
    call_fill, NULL
};

