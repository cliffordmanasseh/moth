#include "types.h"

#include <string.h>

/* Control-context generator code: size over speed on this 2 MiB part. */
#pragma GCC optimize("Os")

#include "ufill.h"

/* ---- unified gen ------------------------------------------------------ */

/* The fills are control-context code, not the audio path: size matters on
 * this 2 MiB part, so this new block is built for size. */
static const char *const pat_bank_names[] = {
    "4/4", "TRES", "CLAVE", "MOTOR", "BREAK", "SYNC"
};
static const char *const pat_xfrm_names[] = { "NORM", "INV", "REV", "MIRR" };
static const char *const pat_mel_names[] = { "FLAT", "BASS", "ARP" };

static const seq_ugen_param_t pattern_ugen_params[SEQ_UGEN_PARAMS] = {
    UPE("PRESET", "PRST", pat_bank_names, 0.0f),
    UP("ROTATE", "ROT", SEQ_UGEN_I8, 0.0f, 15.0f, 0.0f),
    UPE("TRANSFORM", "XFRM", pat_xfrm_names, 0.0f),
    UP("DENSITY", "DENS", SEQ_UGEN_PCT, 0.0f, 100.0f, 75.0f),
    UP("ACCENT", "ACNT", SEQ_UGEN_PCT, 0.0f, 100.0f, 55.0f),
    UP("GHOST AMT", "GHST", SEQ_UGEN_PCT, 0.0f, 100.0f, 25.0f),
    UPE("MELODIC", "MLDC", pat_mel_names, 1.0f)
};

/* Six classic 16-step banks, ROTATEd and TRANSFORMed, repeated across the
 * pages so a long Steps keeps the groove.  DENSITY thins the bank, ACCENT
 * lifts the downbeats, GHOST AMT adds quiet off-lane notes and MELODIC picks
 * a flat, bass or arpeggiated pitch map. */
static int pattern_fill(void *vf)
{
    seq_ufill_t *f = vf;
    static const uint8_t banks[6][16] = {
        { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 },
        { 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 1, 0, 0, 1, 0, 0 },
        { 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 1, 0, 1, 0, 0, 0 },
        { 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 1, 0, 1 },
        { 1, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 0, 1, 0 },
        { 1, 0, 1, 0, 0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 0, 1 }
    };
    uint8_t pat[16];
    int preset = u_val_i(f, 0, 0, 5);
    int rot = u_val_i(f, 1, 0, 15);
    int xfrm = u_val_i(f, 2, 0, 3);
    int dens = u_pct(f, 3);
    int accent = u_pct(f, 4);
    int ghost = u_pct(f, 5);
    int mel = u_val_i(f, 6, 0, 2);
    int i, step, written = 0;

    for (i = 0; i < 16; i++) pat[i] = banks[preset][i];
    if (xfrm == 1) {
        for (i = 0; i < 16; i++) pat[i] = (uint8_t)(1 - pat[i]);
    } else if (xfrm == 2) {
        for (i = 0; i < 16; i++) pat[i] = banks[preset][15 - i];
    } else if (xfrm == 3) {
        for (i = 0; i < 8; i++) {
            pat[i] = banks[preset][i];
            pat[8 + i] = banks[preset][7 - i];
        }
    }
    for (step = 0; step < f->steps; step++) {
        int idx = (step - rot) % 16;
        int deg, vel;

        if (idx < 0) idx += 16;
        deg = mel == 0 ? 0 : (mel == 1 ? (idx % 4 == 0 ? 3 : 0)
                                        : idx % 7);
        if (pat[idx] && u_chance(f, dens, SEQ_R_U_GEN, 1024 + step)) {
            vel = (idx % 4 == 0) ? 90 + accent * 35 / 100 : 85;
            written += u_put_deg(f, 0, step, deg, vel, 75);
        } else if (!pat[idx] && f->lanes > 1 &&
                   u_chance(f, ghost * 4 / 10, SEQ_R_U_GEN, 2048 + step)) {
            written += u_put_deg(f, 1, step, deg + 2, 52, 50);
        }
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_pattern = {
    "pattern", "PATTERN", "FIXED", "Classic rhythmic & melodic banks",
    {
        pattern_ugen_params[0], pattern_ugen_params[1], pattern_ugen_params[2],
        pattern_ugen_params[3], pattern_ugen_params[4], pattern_ugen_params[5],
        pattern_ugen_params[6]
    },
    pattern_fill, NULL
};

