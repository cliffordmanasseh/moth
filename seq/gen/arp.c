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
static const char *const arp_dir_names[] = {
    "UP", "DOWN", "UP-DN", "CONVG", "RAND"
};
static const char *const arp_chord_names[] = { "TRI", "7TH", "9TH", "SUS4" };
static const char *const arp_accent_names[] = { "DOWN", "OFF", "PEAK" };

static const seq_ugen_param_t arp_ugen_params[SEQ_UGEN_PARAMS] = {
    UPE("DIRECTION", "DIR", arp_dir_names, 0.0f),
    UP("OCT SPAN", "SPAN", SEQ_UGEN_OCT, 1.0f, 4.0f, 2.0f),
    UP("STRIDE", "STRD", SEQ_UGEN_I8, 1.0f, 5.0f, 1.0f),
    UP("GATE", "GATE", SEQ_UGEN_PCT, 0.0f, 100.0f, 70.0f),
    UPE("CHORD SHAPE", "CHRD", arp_chord_names, 0.0f),
    UP("SKIP PROB", "SKIP", SEQ_UGEN_PCT, 0.0f, 100.0f, 10.0f),
    UPE("ACCENT PAT", "ACNT", arp_accent_names, 0.0f)
};

/* Scale arpeggio: a chord pool over OCT SPAN octaves, walked by STRIDE in
 * one of five DIRECTIONS, one note per step on lane (step % Voices).  GATE
 * sets the length and SKIP PROB thins the line.  Notes stay scale degrees,
 * so changing Root or Scale re-voices the whole arpeggio. */
static int arp_fill(void *vf)
{
    seq_ufill_t *f = vf;
    static const uint8_t tri[3] = { 0, 2, 4 };
    static const uint8_t sev[4] = { 0, 2, 4, 6 };
    static const uint8_t nin[5] = { 0, 2, 4, 6, 8 };
    static const uint8_t sus[3] = { 0, 3, 4 };
    const uint8_t *chord = tri;
    int nchord = 3, span, stride, gate, shape, skip, accent;
    int dir = u_val_i(f, 0, 0, 4);
    int pool_len, step, written = 0;

    span = u_val_i(f, 1, 1, 4);
    stride = u_val_i(f, 2, 1, 5);
    gate = u_pct(f, 3);
    shape = u_val_i(f, 4, 0, 3);
    skip = u_pct(f, 5);
    accent = u_val_i(f, 6, 0, 2);
    switch (shape) {
    case 1: chord = sev; nchord = 4; break;
    case 2: chord = nin; nchord = 5; break;
    case 3: chord = sus; nchord = 3; break;
    default: break;
    }
    pool_len = nchord * span;
    if (pool_len < 1) return 0;
    for (step = 0; step < f->steps; step++) {
        int idx, deg, vel, len;

        if (u_chance(f, skip, SEQ_R_U_GEN, 2048 + step)) continue;
        idx = (step * stride) % pool_len;
        switch (dir) {
        case 1:
            idx = pool_len - 1 - idx;
            break;
        case 2: {
            int p = (step * stride) % (pool_len * 2);

            idx = p < pool_len ? p : pool_len * 2 - 1 - p;
            break;
        }
        case 3:
            idx = (step % 2 == 0) ? (step / 2) % pool_len
                                  : pool_len - 1 - (step / 2) % pool_len;
            break;
        case 4:
            idx = (int)(u_rand(f, SEQ_R_U_GEN, 512 + step) % (uint32_t)pool_len);
            break;
        default:
            break;
        }
        deg = chord[idx % nchord] + (idx / nchord) * 7;
        vel = 88;
        if ((accent == 0 && step % 4 == 0) ||
            (accent == 1 && step % 4 == 2) ||
            (accent == 2 && idx == pool_len - 1))
            vel = 118;
        len = 25 + gate;
        written += u_put_deg(f, step % f->lanes, step, deg, vel, len);
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_arp = {
    "arp", "ARP", "SCALE", "Scale arpeggiator over root",
    {
        arp_ugen_params[0], arp_ugen_params[1], arp_ugen_params[2],
        arp_ugen_params[3], arp_ugen_params[4], arp_ugen_params[5],
        arp_ugen_params[6]
    },
    arp_fill, NULL
};

