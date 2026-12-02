/* Host profile harness for the block-rate MOD apply layer.
 *
 *   make modprof
 *
 * Two modes:
 *   (default)  injected M_d: idle (no pins) and 16 tracks x 16 pins.
 *   matrix     the real ui/mod-core evaluator: no pins, then 16 pins on all
 *              16 tracks.  This includes the pin scan and mod_eval_track().
 *
 * The board number in the report scales the host wall time by the 180 MHz
 * clock; the ratio between idle and the worst case is what matters.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "engine.h"
#include "fx/fx.h"
#include "mod_audio.h"
#include "seq/mod/mod.h"

#define BLOCKS 20000

static int eval(void *user, int track, float out[MOD_AUDIO_DEST_COUNT])
{
    int pins = *(int *)user;
    int p;

    (void)track;
    if (pins <= 0) return 0;
    for (p = 0; p < pins; p++) out[p] = 0.25f;
    out[MOD_AUDIO_VOLUME] = 0.1f;
    out[MOD_AUDIO_SEND_A] = 0.2f;
    out[MOD_AUDIO_INS_P1] = 0.1f;
    return pins;
}

static double now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * (double)1000000000LL + (double)ts.tv_nsec;
}

static double run(engine_t *e, fx_t *fx, int pins)
{
    mod_audio_t m;
    double t0, t1;
    int i;

    mod_audio_init(&m, e, fx);
    mod_audio_set_eval(&m, eval, &pins);
    for (i = 0; i < 1000; i++) mod_audio_block(&m, 32);
    t0 = now_ns();
    for (i = 0; i < BLOCKS; i++) mod_audio_block(&m, 32);
    t1 = now_ns();
    return (t1 - t0) / (double)BLOCKS;
}

static double run_matrix(engine_t *e, fx_t *fx, int pins_per_track)
{
    mod_audio_t m;
    double t0, t1;
    int t, p;
    int i;

    mod_init(44100.0f, 0x1234u);
    if (pins_per_track > 0) {
        static const int dests[4] = {
            MOD_DEST_ENGINE(1), MOD_DEST_VOLUME, MOD_DEST_SEND_A,
            MOD_DEST_INSERT_P1
        };

        for (t = 0; t < MOD_TRACKS; t++) {
            for (p = 0; p < pins_per_track; p++) {
                int dest = (p < 12) ? MOD_DEST_ENGINE(1)
                                    : dests[p & 3];

                (void)mod_pin_set(t, p, MOD_SRC_L1, dest, 35);
            }
        }
    }
    mod_audio_init(&m, e, fx);
    /* eval == NULL selects the real matrix evaluator. */
    for (i = 0; i < 1000; i++) mod_audio_block(&m, 32);
    t0 = now_ns();
    for (i = 0; i < BLOCKS; i++) mod_audio_block(&m, 32);
    t1 = now_ns();
    return (t1 - t0) / (double)BLOCKS;
}

int main(int argc, char **argv)
{
    engine_config_t cfg;
    engine_t e;
    fx_t fx;
    double idle, worst;
    int matrix = (argc > 1 && strcmp(argv[1], "matrix") == 0);
    int t;

    engine_config_defaults(&cfg);
    cfg.max_voices = 64;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    if (engine_init(&e, &cfg)) return 1;
    for (t = 0; t < ENGINE_MAX_TRACKS; t++)
        engine_set_type(&e, t, ENGINE_ID_WAVETABLE);
    fx_init(&fx);

    if (matrix) {
        idle = run_matrix(&e, &fx, 0);
        worst = run_matrix(&e, &fx, 16);
        printf("MOD matrix: idle %.1f ns/block, 16t x 16pins %.1f ns/block\n",
               idle, worst);
    } else {
        idle = run(&e, &fx, 0);
        worst = run(&e, &fx, 16);
        printf("MOD apply: idle %.1f ns/block, 16t x 16pins %.1f ns/block\n",
               idle, worst);
    }
    printf("MOD %s: %.2f ns/block/track worst case\n",
           matrix ? "matrix" : "apply", worst / (double)16);
    printf("MOD %s 180 MHz projection: idle %.0f, worst %.0f cycles/block\n",
           matrix ? "matrix" : "apply",
           idle * (double)180 / (double)1000,
           worst * (double)180 / (double)1000);
    return 0;
}
