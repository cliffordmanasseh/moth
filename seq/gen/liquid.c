#include "engine/dsp_lut.h"
#include "rt/fastmath.h"
#include "types.h"
#include "rng.h"

#include <math.h>
#include <string.h>

/* Control-context generator code: size over speed on this 2 MiB part. */
#pragma GCC optimize("Os")

#include "ufill.h"

/* ---- unified gen ------------------------------------------------------ */

/* The fills are control-context code, not the audio path: size matters on
 * this 2 MiB part, so this new block is built for size. */
static const seq_ugen_param_t liquid_ugen_params[SEQ_UGEN_PARAMS] = {
    UP("BUBBLE RATE", "RATE", SEQ_UGEN_PCT, 0.0f, 100.0f, 55.0f),
    UP("RISE SPEED", "RISE", SEQ_UGEN_PCT, 0.0f, 100.0f, 60.0f),
    UP("CLUSTER", "CLST", SEQ_UGEN_PCT, 0.0f, 100.0f, 40.0f),
    UP("TURBULENCE", "TURB", SEQ_UGEN_PCT, 0.0f, 100.0f, 30.0f),
    UP("BUOYANCY", "BUOY", SEQ_UGEN_PCT, 0.0f, 100.0f, 65.0f),
    UP("POP HEIGHT", "POPH", SEQ_UGEN_I8, 1.0f, 12.0f, 7.0f),
    UP("VISCOSITY", "VISC", SEQ_UGEN_PCT, 0.0f, 100.0f, 35.0f)
};

/* Bubbles rise from lane 0 and pop at POP HEIGHT, leaving a note on the lane
 * they burst at.  BUBBLE RATE spawns (CLUSTER makes them arrive in groups),
 * RISE SPEED and VISCOSITY set the climb, TURBULENCE jitters the lane and
 * BUOYANCY lifts the pitch and velocity. */
static int liquid_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int rate = u_pct(f, 0);
    int rise = u_pct(f, 1);
    int cluster = u_pct(f, 2);
    int turb = u_pct(f, 3);
    int buoy = u_pct(f, 4);
    int poph = u_val_i(f, 5, 1, 12);
    int visc = u_pct(f, 6);
    float pos[SEQ_LANE_COUNT], vel[SEQ_LANE_COUNT];
    uint8_t live[SEQ_LANE_COUNT];
    int i, step, written = 0;
    /* A bubble crosses the whole POP HEIGHT in roughly 8..20 steps, so a
     * 16-step page always shows several pops. */
    float inc = (0.22f + (float)rise * 0.009f) *
                (1.0f - (float)visc * 0.006f);

    if (poph > SEQ_LANE_COUNT) poph = SEQ_LANE_COUNT;
    for (i = 0; i < SEQ_LANE_COUNT; i++) {
        pos[i] = 0.0f;
        vel[i] = 0.0f;
        live[i] = 0;
    }
    for (step = 0; step < f->steps; step++) {
        int spawn = u_chance(f, rate, SEQ_R_U_GEN, 4096 + step);
        int lane;

        if (cluster && spawn) {
            int extra = (int)(u_rand(f, SEQ_R_U_GEN, 8192 + step) % 3u);

            spawn += extra;
        }
        for (lane = 0; lane < f->lanes && spawn > 0; lane++) {
            if (live[lane]) continue;
            live[lane] = 1;
            pos[lane] = 0.5f;
            vel[lane] = (float)buoy * 0.01f;
            written += u_put_deg(f, lane, step, buoy / 20, 60, 50);
            spawn--;
        }
        for (lane = 0; lane < f->lanes; lane++) {
            float jitter;
            int at;

            if (!live[lane]) continue;
            pos[lane] += inc + vel[lane] * 0.05f;
            jitter = (float)(u_rand(f, SEQ_R_U_GEN,
                                    (uint32_t)(lane * 256 + step)) & 7u) *
                     0.01f * (float)turb / 100.0f;
            pos[lane] += jitter - 0.035f * (float)turb / 100.0f;
            at = (int)pos[lane];
            if (at < 0) at = 0;
            if (at >= poph) {
                int deg = (lane * 2 + at) % 11 - 2;
                int v = 76 + at * 3 + buoy / 4;

                if (v > 127) v = 127;
                written += u_put_deg(f, at - 1 < f->lanes ? at - 1 : lane,
                                     step, deg, v, 60);
                live[lane] = 0;
                pos[lane] = 0.0f;
            }
        }
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_liquid = {
    "liquid", "LIQUID", "BUBBLE", "Rising bubble harmonic density",
    {
        liquid_ugen_params[0], liquid_ugen_params[1], liquid_ugen_params[2],
        liquid_ugen_params[3], liquid_ugen_params[4], liquid_ugen_params[5],
        liquid_ugen_params[6]
    },
    liquid_fill, NULL
};

