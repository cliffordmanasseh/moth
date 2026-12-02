#ifndef ASM_PERF_CASES_H
#define ASM_PERF_CASES_H

#include <stdint.h>
#include <string.h>

#if defined(__arm__)
#include <stddef.h>
#else
#include <time.h>
#endif

#include "engine.h"
#include "fx/fx.h"

typedef void (*asm_perf_emit_fn)(const char *name, uint64_t value,
                                 uint32_t samples, const char *unit);

#if defined(__arm__)
#define ASM_PERF_UNIT "CYC"
static uint64_t asm_perf_time_start(void)
{
    return (uint64_t)*(volatile uint32_t *)0xE000E018u; /* SysTick VAL */
}
static uint64_t asm_perf_time_end(uint64_t t0)
{
    uint32_t now = *(volatile uint32_t *)0xE000E018u;
    return (uint64_t)(((uint32_t)t0 - now) & 0x00FFFFFFu);
}
#else
#define ASM_PERF_UNIT "NS"
static uint64_t asm_perf_time_start(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static uint64_t asm_perf_time_end(uint64_t t0)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return ((uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec) - t0;
}
#endif

static asm_perf_emit_fn perf_emit_cb;

#define PERF_RUN(name, samples, reps, code) do { \
    uint64_t _t0 = asm_perf_time_start(); \
    for (uint32_t _r = 0; _r < (uint32_t)(reps); _r++) { code; } \
    perf_emit_cb(name, asm_perf_time_end(_t0), \
                 (uint32_t)(samples) * (uint32_t)(reps), ASM_PERF_UNIT); \
} while (0)

static engine_t perf_engine;
static fx_t perf_fx;
static fx_lines_t perf_lines __attribute__((section(".sdram_bss")));
static float perf_bus[FX_BLOCK_FRAMES];
static float perf_l[FX_BLOCK_FRAMES];
static float perf_r[FX_BLOCK_FRAMES];
static float perf_copy[FX_BLOCK_FRAMES];
static float perf_sa_l[FX_BLOCK_FRAMES], perf_sa_r[FX_BLOCK_FRAMES];
static float perf_sb_l[FX_BLOCK_FRAMES], perf_sb_r[FX_BLOCK_FRAMES];

static void perf_fill_bus(void)
{
    for (int i = 0; i < FX_BLOCK_FRAMES; i++)
        perf_bus[i] = ((float)(i & 7) - 3.5f) * 0.05f;
}

static void perf_engine_init(int voices)
{
    engine_config_t cfg;

    engine_config_defaults(&cfg);
    cfg.max_voices = ENGINE_MAX_VOICES;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.track_type[0] = (uint8_t)engine_type_find("wavetable");
    cfg.track_polyphony[0] = (uint8_t)(voices > 8 ? 32 : 8);
    cfg.seed = 1u;
    if (engine_init(&perf_engine, &cfg) != 0)
        return;
    for (int i = 0; i < voices; i++)
        (void)engine_note_on(&perf_engine, 0, 36 + (i % 60), 0.9f);
}

static void perf_fx_init(void)
{
    fx_reverb_params_t rp;
    fx_delay_params_t dp;

    fx_init(&perf_fx);
    fx_attach_lines(&perf_fx, &perf_lines);

    fx_reverb_params_default(&rp);
    fx_reverb_prepare(&perf_fx.reverb, &rp);
    perf_fx.reverb.enabled = 1;
    fx_delay_params_default(&dp);
    fx_delay_prepare(&perf_fx.delay, &dp);
    perf_fx.delay.enabled = 1;

    perf_fill_bus();
    for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
        perf_l[i] = perf_bus[i];
        perf_r[i] = -perf_bus[i];
        perf_fx.rev_out_l[i] = perf_bus[i] * 0.2f;
        perf_fx.rev_out_r[i] = perf_bus[i] * 0.2f;
        perf_fx.del_out_l[i] = perf_bus[i] * 0.1f;
        perf_fx.del_out_r[i] = perf_bus[i] * 0.1f;
    }
}

static void perf_fx_insert_prep(int type, float p1, float p2, float p3)
{
    float p[FX_INS_PARAM_MAX] = { 0.0f };

    p[0] = p1;
    p[1] = p2;
    p[2] = p3;
    p[4] = p3;
    fx_insert_control_init();
    fx_insert_init_all(&perf_fx);
    fx_insert_control_prepare_track(0, type, p, FX_INS_PARAM_MAX, 0);
    fx_insert_audio_sync(&perf_fx);
    perf_fill_bus();
}

#include "tests/asm/sub_cases.h"

static void perf_fx_master(void)
{
    memcpy(perf_l, perf_bus, sizeof perf_l);
    memcpy(perf_r, perf_bus, sizeof perf_r);
    fx_master_process(&perf_fx, perf_l, perf_r, FX_BLOCK_FRAMES);
}

static void perf_fx_sends_live(void)
{
    fx_sends_accumulate(0.2f, 0.2f, 0.14f, 0.14f, perf_bus,
                        perf_sa_l, perf_sa_r, perf_sb_l, perf_sb_r,
                        FX_BLOCK_FRAMES);
}

static void perf_fx_sends_copy(void)
{
    memcpy(perf_copy, perf_bus, sizeof perf_copy);
    fx_sends_accumulate(0.2f, 0.2f, 0.14f, 0.14f, perf_copy,
                        perf_sa_l, perf_sa_r, perf_sb_l, perf_sb_r,
                        FX_BLOCK_FRAMES);
}

static void asm_run_perf_cases(asm_perf_emit_fn emit)
{
    const engine_vtable_t *wt = engine_type(engine_type_find("wavetable"));

    perf_emit_cb = emit;

    /* Zero voices and one wavetable voice: whole engine_render. */
    perf_engine_init(0);
    for (int i = 0; i < 16; i++)
        engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES);
    PERF_RUN("engine_zero", FX_BLOCK_FRAMES, 100,
             engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES));

    perf_engine_init(1);
    for (int i = 0; i < 16; i++)
        engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES);
    PERF_RUN("engine_1voice", FX_BLOCK_FRAMES, 100,
             engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES));

    perf_engine_init(2);
    for (int i = 0; i < 16; i++)
        engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES);
    PERF_RUN("engine_2voice", FX_BLOCK_FRAMES, 100,
             engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES));

    perf_engine_init(4);
    for (int i = 0; i < 16; i++)
        engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES);
    PERF_RUN("engine_4voice", FX_BLOCK_FRAMES, 50,
             engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES));

    perf_engine_init(16);
    for (int i = 0; i < 16; i++)
        engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES);
    PERF_RUN("engine_16voice", FX_BLOCK_FRAMES, 20,
             engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES));

    perf_engine_init(32);
    for (int i = 0; i < 16; i++)
        engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES);
    PERF_RUN("engine_32voice", FX_BLOCK_FRAMES, 10,
             engine_render(&perf_engine, perf_l, perf_r, FX_BLOCK_FRAMES));

    if (wt) {
        void *state = perf_engine.voices[0].state;
        const float *params = perf_engine.tracks[0].params;

        PERF_RUN("wt_prepare", FX_BLOCK_FRAMES, 100,
                 wt->prepare(state, FX_BLOCK_FRAMES, params));
        wt->prepare(state, FX_BLOCK_FRAMES, params);
        PERF_RUN("wt_render", FX_BLOCK_FRAMES, 100,
                 wt->render_block(state, perf_l, FX_BLOCK_FRAMES, params));
    }

    perf_fx_init();
    PERF_RUN("sends_live", FX_BLOCK_FRAMES, 500, perf_fx_sends_live());
    PERF_RUN("sends_copy", FX_BLOCK_FRAMES, 500, perf_fx_sends_copy());

    PERF_RUN("reverb", FX_BLOCK_FRAMES, 100,
             fx_reverb_process(&perf_fx.reverb, perf_bus, perf_bus,
                               perf_l, perf_r, FX_BLOCK_FRAMES));
    PERF_RUN("delay", FX_BLOCK_FRAMES, 100,
             fx_delay_process(&perf_fx.delay, perf_bus, perf_bus,
                              perf_l, perf_r, FX_BLOCK_FRAMES));
    PERF_RUN("mix", FX_BLOCK_FRAMES, 100,
             fx_mix_returns(&perf_fx, perf_l, perf_r, FX_BLOCK_FRAMES));
    PERF_RUN("fx_master", FX_BLOCK_FRAMES, 20, perf_fx_master());

    fx_track_duck_prepare(&perf_fx.trk_comp[0], 1, 0, 0.7f, 150.0f);
    fx_track_duck_trigger(&perf_fx.trk_comp[0], 0u);
    PERF_RUN("ducker", FX_BLOCK_FRAMES, 100,
             fx_track_duck_process(&perf_fx.trk_comp[0], perf_l,
                                   FX_BLOCK_FRAMES));

    perf_fx_insert_prep(FX_INS_RESO, 0.5f, 0.7f, 1.0f);
    PERF_RUN("ins_reso", FX_BLOCK_FRAMES, 100,
             fx_insert_process_track(&perf_fx.trk_ins[0], perf_bus,
                                     FX_BLOCK_FRAMES));

    perf_fx_insert_prep(FX_INS_SLAP, 0.4f, 0.3f, 1.0f);
    PERF_RUN("ins_slap", FX_BLOCK_FRAMES, 100,
             fx_insert_process_track(&perf_fx.trk_ins[0], perf_bus,
                                     FX_BLOCK_FRAMES));

    perf_fx_insert_prep(FX_INS_LIQUID, 0.5f, 0.4f, 1.0f);
    PERF_RUN("ins_liquid", FX_BLOCK_FRAMES, 40,
             fx_insert_process_track(&perf_fx.trk_ins[0], perf_bus,
                                     FX_BLOCK_FRAMES));

    perf_fx_insert_prep(FX_INS_SHATTER, 0.5f, 0.4f, 1.0f);
    PERF_RUN("ins_shatter", FX_BLOCK_FRAMES, 40,
             fx_insert_process_track(&perf_fx.trk_ins[0], perf_bus,
                                     FX_BLOCK_FRAMES));

    perf_fx_new_inserts();
    perf_fx_worst_case();
}

#endif /* ASM_PERF_CASES_H */
