/* Host profile harness for FX units (callgrind Ir per sample).
 *
 * Usage:
 *   valgrind-wrap --tool=callgrind ./build/fxprof <unit> <blocks>
 *
 * Units:
 *   0: all
 *   1: track compressor (peak, no HPF)
 *   2: track compressor (peak + HPF)
 *   3: track compressor (trigger)
 *   4: track sends (16 tracks)
 *   5: send A reverb
 *   6: send B delay
 *   7: full 16-track + master pipeline
 *   8: typical configuration (4 compressors + sends + returns)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <valgrind/callgrind.h>
#include "fx/fx.h"

int main(int argc, char **argv)
{
    int unit = (argc > 1) ? atoi(argv[1]) : 0;
    int num_blocks = (argc > 2) ? atoi(argv[2]) : 2048;

    fx_t fx;
    fx_init(&fx);

    float bus_l[FX_BLOCK_FRAMES];
    float bus_r[FX_BLOCK_FRAMES];
    float trk_bus[16][FX_BLOCK_FRAMES];

    /* Fill inputs with realistic signals */
    for (int t = 0; t < 16; t++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            trk_bus[t][i] = 0.2f * sinf(2.0f * 3.14159265f * (110.0f * (float)(t + 1)) * (float)i / 44100.0f);
        }
    }

    if (unit == 1) {
        /* Track comp (peak, no hpf) */
        fx_track_comp_t comp;
        fx_comp_params_t p;
        fx_comp_params_default(&p);
        p.enabled = 1;
        p.sc_hpf_hz = 0.0f;
        fx_track_comp_init(&comp);
        fx_track_comp_prepare(&comp, &p);

        CALLGRIND_START_INSTRUMENTATION;
        for (int b = 0; b < num_blocks; b++) {
            fx_track_comp_process(&comp, trk_bus[0], NULL, FX_BLOCK_FRAMES);
        }
        CALLGRIND_STOP_INSTRUMENTATION;
    } else if (unit == 2) {
        /* Track comp (peak + hpf) */
        fx_track_comp_t comp;
        fx_comp_params_t p;
        fx_comp_params_default(&p);
        p.enabled = 1;
        p.sc_hpf_hz = 80.0f;
        fx_track_comp_init(&comp);
        fx_track_comp_prepare(&comp, &p);

        CALLGRIND_START_INSTRUMENTATION;
        for (int b = 0; b < num_blocks; b++) {
            fx_track_comp_process(&comp, trk_bus[0], NULL, FX_BLOCK_FRAMES);
        }
        CALLGRIND_STOP_INSTRUMENTATION;
    } else if (unit == 3) {
        /* Track comp (trigger) */
        fx_track_comp_t comp;
        fx_comp_params_t p;
        fx_comp_params_default(&p);
        p.enabled = 1;
        p.sc_source = FX_COMP_SC_TRIGGER;
        fx_track_comp_init(&comp);
        fx_track_comp_prepare(&comp, &p);

        CALLGRIND_START_INSTRUMENTATION;
        for (int b = 0; b < num_blocks; b++) {
            if ((b % 32) == 0) fx_track_comp_trigger(&comp, 0);
            fx_track_comp_process(&comp, trk_bus[0], NULL, FX_BLOCK_FRAMES);
        }
        CALLGRIND_STOP_INSTRUMENTATION;
    } else if (unit == 4) {
        /* Track sends (single track accumulation) */
        float sa_l[FX_BLOCK_FRAMES] = {0};
        float sa_r[FX_BLOCK_FRAMES] = {0};
        float sb_l[FX_BLOCK_FRAMES] = {0};
        float sb_r[FX_BLOCK_FRAMES] = {0};

        CALLGRIND_START_INSTRUMENTATION;
        for (int b = 0; b < num_blocks; b++) {
            fx_sends_accumulate(0.5f, 0.5f, 0.5f, 0.5f,
                                trk_bus[0], sa_l, sa_r, sb_l, sb_r, FX_BLOCK_FRAMES);
        }
        CALLGRIND_STOP_INSTRUMENTATION;
    } else if (unit == 5) {
        /* Send A Reverb */
        fx_reverb_t rev;
        fx_reverb_params_t p;
        fx_reverb_params_default(&p);
        fx_reverb_init(&rev);
        fx_reverb_prepare(&rev, &p);
        float out_l[FX_BLOCK_FRAMES], out_r[FX_BLOCK_FRAMES];

        CALLGRIND_START_INSTRUMENTATION;
        for (int b = 0; b < num_blocks; b++) {
            fx_reverb_process(&rev, trk_bus[0], trk_bus[1], out_l, out_r, FX_BLOCK_FRAMES);
        }
        CALLGRIND_STOP_INSTRUMENTATION;
    } else if (unit == 6) {
        /* Send B Delay */
        fx_delay_t del;
        fx_delay_params_t p;
        fx_delay_params_default(&p);
        fx_delay_init(&del);
        fx_delay_prepare(&del, &p);
        float out_l[FX_BLOCK_FRAMES], out_r[FX_BLOCK_FRAMES];

        CALLGRIND_START_INSTRUMENTATION;
        for (int b = 0; b < num_blocks; b++) {
            fx_delay_process(&del, trk_bus[0], trk_bus[1], out_l, out_r, FX_BLOCK_FRAMES);
        }
        CALLGRIND_STOP_INSTRUMENTATION;
    } else if (unit == 7) {
        /* Full pipeline: all 16 track comps enabled + 16 sends + reverb + delay */
        fx_comp_params_t cp;
        fx_comp_params_default(&cp);
        cp.enabled = 1;
        for (int t = 0; t < 16; t++) {
            fx_track_comp_prepare(&fx.trk_comp[t], &cp);
        }

        CALLGRIND_START_INSTRUMENTATION;
        for (int b = 0; b < num_blocks; b++) {
            fx_block_start(&fx);
            for (int t = 0; t < 16; t++) {
                fx_track_comp_process(&fx.trk_comp[t], trk_bus[t], NULL, FX_BLOCK_FRAMES);
                fx_sends_accumulate_track(&fx, t, trk_bus[t], trk_bus[t], FX_BLOCK_FRAMES);
            }
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                bus_l[i] = 0.0f;
                bus_r[i] = 0.0f;
            }
            fx_master_process(&fx, bus_l, bus_r, FX_BLOCK_FRAMES);
        }
        CALLGRIND_STOP_INSTRUMENTATION;
    } else if (unit == 8) {
        /* Typical configuration: 4 track comps enabled + 16 sends + reverb + delay */
        fx_comp_params_t cp;
        fx_comp_params_default(&cp);
        cp.enabled = 1;
        for (int t = 0; t < 4; t++) {
            fx_track_comp_prepare(&fx.trk_comp[t], &cp);
        }

        CALLGRIND_START_INSTRUMENTATION;
        for (int b = 0; b < num_blocks; b++) {
            fx_block_start(&fx);
            for (int t = 0; t < 16; t++) {
                fx_track_comp_process(&fx.trk_comp[t], trk_bus[t], NULL, FX_BLOCK_FRAMES);
                fx_sends_accumulate_track(&fx, t, trk_bus[t], trk_bus[t], FX_BLOCK_FRAMES);
            }
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                bus_l[i] = 0.0f;
                bus_r[i] = 0.0f;
            }
            fx_master_process(&fx, bus_l, bus_r, FX_BLOCK_FRAMES);
        }
        CALLGRIND_STOP_INSTRUMENTATION;
    }

    return 0;
}
