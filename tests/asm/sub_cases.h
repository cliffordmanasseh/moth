#ifndef ASM_SUB_CASES_H
#define ASM_SUB_CASES_H

/* FX section insert perf cases.
 *
 * Included at the end of tests/asm/perf_cases.h, so PERF_RUN and the
 * perf_* buffers are already defined.  Each insert is prepared with its
 * spec-board defaults and run over 32-frame blocks; the host prints NS and
 * the Renode twin prints SysTick cycles.
 *
 * The worst case is the pool-limit configuration: eight tracks running
 * DUCKER + the heaviest insert (FREQ SHIFT), with the master reverb and
 * delay enabled. */

#include "fx/fx_insert.h"


static void perf_fx_insert_prep_full(int type, const float *p)
{
    fx_insert_control_init();
    fx_insert_init_all(&perf_fx);
    (void)fx_insert_control_prepare_track(0, type, p, FX_INS_PARAM_MAX, 0);
    fx_insert_audio_sync(&perf_fx);
    perf_fill_bus();
}

static void perf_fx_new_inserts(void)
{
    /* Slots follow the 3 x 5 FX boards (P1..P5 = row 1). */
    static const struct {
        const char *name;
        int type;
        float p[FX_INS_PARAM_MAX];
    } cases[] = {
        { "ins_chorus",    FX_INS_CHORUS,
          { 0.6f, 40.0f, 8.0f, 20.0f, 50.0f } },
        { "ins_wavefold",  FX_INS_WAVEFOLD,
          { 100.0f, 0.0f, 100.0f, 4.0f, 100.0f, 12000.0f } },
        { "ins_bitcrush",  FX_INS_BITCRUSH,
          { 4.0f, 100.0f, 50.0f, 50.0f, 100.0f, 12000.0f } },
        { "ins_overdrive", FX_INS_OVERDRIVE,
          { 100.0f, 0.0f, 20.0f, 7000.0f, 100.0f, 60.0f, 6.0f } },
        { "ins_phaser",    FX_INS_PHASER,
          { 0.5f, 100.0f, 85.0f, 600.0f, 50.0f, 2.0f, 90.0f } },
        { "ins_ringmod",   FX_INS_RINGMOD,
          { 440.0f, 0.0f, 100.0f, 50.0f, 100.0f, 9000.0f } },
        { "ins_freqshift", FX_INS_FREQSHIFT,
          { 50.0f, 0.0f, 92.0f, 2.0f, 100.0f, 100.0f } },
        { "ins_formant",   FX_INS_FORMANT,
          { 2.0f, 100.0f, 100.0f, 50.0f, 100.0f, 20.0f } },
        { "ins_melt",      FX_INS_MELT,
          { 90.0f, 90.0f, 20.0f, 100.0f, 100.0f, 120.0f } },
        { "ins_dropout",   FX_INS_DROPOUT,
          { 20.0f, 5.0f, 100.0f, 100.0f, 100.0f, 100.0f } },
        { "ins_rectifier", FX_INS_RECTIFIER,
          { 0.0f, 100.0f, 20.0f, 8000.0f, 100.0f, -60.0f } },
    };

    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        perf_fx_insert_prep_full(cases[i].type, cases[i].p);
        PERF_RUN(cases[i].name, FX_BLOCK_FRAMES, 100,
                 fx_insert_process_track(&perf_fx.trk_ins[0], perf_bus,
                                         FX_BLOCK_FRAMES));
    }
}

/* Pool-limit worst case: 8 x (DUCKER COMP + FREQ SHIFT) + master reverb and
 * delay + the mix returns.  Reported per sample (the weight is per sample). */
static void perf_fx_worst_case(void)
{
    static const float shift_p[FX_INS_PARAM_MAX] = {
        50.0f, 0.0f, 92.0f, 2.0f, 100.0f, 100.0f
    };
    fx_comp_params_t cp;

    fx_insert_control_init();
    fx_init(&perf_fx);
    fx_attach_lines(&perf_fx, &perf_lines);
    perf_fx.reverb.enabled = 1;
    perf_fx.delay.enabled = 1;

    fx_comp_params_default(&cp);
    cp.enabled = 1;
    cp.mode = FX_COMP_MODE_COMP;
    cp.sc_source = FX_COMP_SC_NONE;
    cp.threshold_db = -24.0f;
    cp.ratio = 4.0f;
    cp.mix = 1.0f;

    for (int t = 0; t < 8; t++) {
        fx_track_comp_prepare(&perf_fx.trk_comp[t], &cp);
        (void)fx_insert_control_prepare_track(t, FX_INS_FREQSHIFT, shift_p,
                                              FX_INS_PARAM_MAX, 0);
    }
    fx_insert_audio_sync(&perf_fx);
    perf_fill_bus();

    PERF_RUN("worst_8trk", FX_BLOCK_FRAMES, 50, ({
        for (int t = 0; t < 8; t++) {
            fx_insert_process_track(&perf_fx.trk_ins[t], perf_bus,
                                    FX_BLOCK_FRAMES);
            fx_track_duck_process(&perf_fx.trk_comp[t], perf_bus,
                                  FX_BLOCK_FRAMES);
        }
        memcpy(perf_l, perf_bus, sizeof perf_l);
        memcpy(perf_r, perf_bus, sizeof perf_r);
        fx_master_process(&perf_fx, perf_l, perf_r, FX_BLOCK_FRAMES);
    }));
}

#endif /* ASM_SUB_CASES_H */
