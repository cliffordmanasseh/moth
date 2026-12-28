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
static const char *const phys_model_names[] = { "BOUNCE", "PENDUL", "ORBIT" };
static const char *const phys_trig_names[] = { "FLOOR", "PEAK", "BOTH" };

static const seq_ugen_param_t physics_ugen_params[SEQ_UGEN_PARAMS] = {
    UPE("MODEL", "MODL", phys_model_names, 0.0f),
    UP("GRAVITY", "GRAV", SEQ_UGEN_PCT, 0.0f, 100.0f, 60.0f),
    UP("BOUNCE", "BNCE", SEQ_UGEN_PCT, 0.0f, 100.0f, 75.0f),
    UP("ENERGY", "ENRG", SEQ_UGEN_PCT, 0.0f, 100.0f, 80.0f),
    UP("BODIES", "BODY", SEQ_UGEN_I8, 1.0f, 4.0f, 2.0f),
    UP("FRICTION", "FRIC", SEQ_UGEN_PCT, 0.0f, 100.0f, 20.0f),
    UPE("TRIG MODE", "TRIG", phys_trig_names, 0.0f)
};

/* Bouncing bodies across the pattern.  BOUNCE is a lossy parabola (GRAVITY
 * pulls, BOUNCE and FRICTION set the loss), PENDULUM a triangle swing and
 * ORBIT a repeating ramp.  ENERGY sets the horizontal speed and TRIG MODE
 * chooses which impacts (floor, peak, both) make a note.  A floor hit's
 * velocity is the impact speed (each lossy bounce lands softer); a peak
 * hit's is the height. */
static int physics_fill(void *vf)
{
    seq_ufill_t *f = vf;
    int model = u_val_i(f, 0, 0, 2);
    int grav = u_pct(f, 1);
    int bounce = u_pct(f, 2);
    int energy = u_pct(f, 3);
    int bodies = u_val_i(f, 4, 1, 4);
    int fric = u_pct(f, 5);
    int trig = u_val_i(f, 6, 0, 2);
    int b, step, written = 0;
    float height[4], vel[4], pos[4];
    int dir[4];

    if (bodies > f->lanes) bodies = f->lanes;
    /* The starting heights, speeds and phases come from the SEED stream, so
     * a new seed is a new run of the same toy rather than the same film. */
    for (b = 0; b < 4; b++) {
        height[b] = (float)(u_rand(f, SEQ_R_U_GEN, 0x100 + b) % 101u) * 0.01f;
        vel[b] = ((float)(u_rand(f, SEQ_R_U_GEN, 0x200 + b) % 101u) - 50.0f) *
                 0.0004f;
        pos[b] = f->steps > 1
            ? (float)(u_rand(f, SEQ_R_U_GEN, 0x300 + b) %
                      (uint32_t)f->steps)
            : 0.0f;
        dir[b] = 1;
    }
    for (step = 0; step < f->steps; step++) {
        for (b = 0; b < bodies; b++) {
            int lane, at_peak = 0, at_floor = 0;
            float impact = 0.0f;
            float g = 0.02f + (float)grav * 0.0006f;
            float inc = 0.5f + (float)energy * 0.03f;

            if (model == 1) {
                float swing = 0.06f + (float)grav * 0.0012f;

                height[b] += (float)dir[b] * swing;
                if (height[b] >= 1.0f) {
                    height[b] = 1.0f;
                    dir[b] = -1;
                    at_peak = 1;
                } else if (height[b] <= 0.0f) {
                    height[b] = 0.0f;
                    dir[b] = 1;
                    at_floor = 1;
                    /* The swing lands at the speed it fell with: GRAVITY. */
                    impact = 0.05f + (float)grav * 0.002f;
                }
            } else if (model == 2) {
                float prev = height[b];
                float step_o = 0.04f + (float)grav * 0.0008f;

                height[b] += step_o;
                if (height[b] >= 1.0f) {
                    height[b] -= 1.0f;
                    at_peak = 1;
                }
                if (prev < 0.5f && height[b] >= 0.5f) {
                    at_floor = 1;
                    impact = 0.08f + (float)energy * 0.002f;
                }
            } else {
                float prev_vel = vel[b];

                vel[b] -= g;
                height[b] += vel[b];
                if (height[b] <= 0.0f) {
                    height[b] = 0.0f;
                    impact = -vel[b];
                    vel[b] = -vel[b] * (0.45f + (float)bounce * 0.0055f);
                    if (vel[b] < 0.02f) vel[b] = 0.02f + (float)energy * 0.001f;
                    at_floor = 1;
                } else if (height[b] >= 1.0f) {
                    height[b] = 1.0f;
                    vel[b] = -vel[b] * (0.6f - (float)fric * 0.003f);
                    at_peak = 1;
                } else if (prev_vel > 0.0f && vel[b] <= 0.0f) {
                    at_peak = 1;
                }
            }
            pos[b] += inc * (1.0f - (float)fric * 0.004f);
            if (pos[b] >= (float)f->steps) pos[b] -= (float)f->steps;
            lane = (int)(height[b] * (float)(f->lanes > 1 ? f->lanes - 1 : 0));
            if (lane < 0) lane = 0;
            if (lane >= f->lanes) lane = f->lanes - 1;
            if ((trig == 0 && at_floor) || (trig == 1 && at_peak) ||
                (trig == 2 && (at_floor || at_peak))) {
                int at = (int)pos[b];
                int deg = (int)(height[b] * 12.0f) - 2;
                int v = at_floor && !at_peak
                    ? 58 + (int)(impact * 240.0f)
                    : 70 + (int)(height[b] * 55.0f);

                if (at < 0 || at >= f->steps) continue;
                if (v > 127) v = 127;
                written += u_put_deg(f, lane, at, deg, v, 60);
            }
        }
    }
    return written;
}

const seq_ugen_gen_t seq_ugen_physics = {
    "PHYSICS",
    {
        physics_ugen_params[0], physics_ugen_params[1], physics_ugen_params[2],
        physics_ugen_params[3], physics_ugen_params[4], physics_ugen_params[5],
        physics_ugen_params[6]
    },
    physics_fill
};

