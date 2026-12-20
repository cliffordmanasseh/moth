#ifndef ASM_RUNNER_H
#define ASM_RUNNER_H

#include <stdint.h>
#include <string.h>
#include "engine/engine.h"
#include "engine/engines/drums2.h"
#include "engine/engines/sample.h"
#include "tests/asm/asm_vectors.h"

typedef void (*asm_emit_fn)(const char *name, const float *buf_a,
                            const float *buf_b, uint32_t count,
                            uint32_t cyc_or_zero);

static uint32_t asm_dwt_read(void)
{
#if defined(__arm__)
    return *(volatile uint32_t *)0xE000E018u; /* SysTick->VAL (counts down) */
#else
    return 0u;
#endif
}

static uint32_t asm_elapsed(uint32_t t0, uint32_t t1)
{
    return (t0 - t1) & 0x00FFFFFFu;
}

static void asm_dwt_init(void)
{
#if defined(__arm__)
    *(volatile uint32_t *)0xE000E014u = 0x00FFFFFFu; /* SysTick->LOAD */
    *(volatile uint32_t *)0xE000E018u = 0u;          /* SysTick->VAL */
    *(volatile uint32_t *)0xE000E010u = 5u;          /* CLKSOURCE | ENABLE */
#endif
}

static void asm_run_sample_cases(asm_emit_fn emit)
{
    static int16_t mono_pcm[ASM_SAMPLE_LEN];
    static int16_t stereo_pcm[ASM_SAMPLE_LEN * 2u];
    static uint8_t voice_state[1024];
    static float out_l[ASM_TEST_FRAMES];
    static float out_r[ASM_TEST_FRAMES];
    float params[SMP_PARAM_COUNT];

    asm_dwt_init();
    asm_build_test_pcm(mono_pcm, stereo_pcm);

    sample_pool_reset();
    int id_mono = sample_pool_add(mono_pcm, ASM_SAMPLE_LEN, 1, 44100.0f, 60);
    int id_stereo = sample_pool_add(stereo_pcm, ASM_SAMPLE_LEN, 2, 44100.0f, 60);

    for (int i = 0; i < SMP_PARAM_COUNT; i++) params[i] = 0.0f;
    params[SMP_PARAM_END] = 1.0f;
    params[SMP_PARAM_LOOP_END] = 1.0f;
    params[SMP_PARAM_ATTACK] = 0.0005f;
    params[SMP_PARAM_DECAY] = 0.2f;
    params[SMP_PARAM_SUSTAIN] = 0.8f;
    params[SMP_PARAM_RELEASE] = 0.2f;
    params[SMP_PARAM_LEVEL] = 1.0f;

    /* Case 1: sample_sinc_pitch (+9.68 st -> ratio ~1.75) */
    memset(voice_state, 0, sizeof(voice_state));
    params[SMP_PARAM_SAMPLE] = (float)id_mono;
    params[SMP_PARAM_TUNE] = 9.0f;
    params[SMP_PARAM_FINE] = 68.0f;
    engine_sample.init(voice_state, 44100.0f, 0);
    engine_sample.note_on(voice_state, NULL, params, 60, 1.0f, 0);
    asm_init_out(out_l, ASM_TEST_FRAMES, 0);
    engine_sample.prepare(voice_state, ASM_TEST_FRAMES, params);
    uint32_t t0 = asm_dwt_read();
    sample_sinc_render(voice_state, out_l, ASM_TEST_FRAMES, params);
    uint32_t t1 = asm_dwt_read();
    emit("sample_sinc_pitch", out_l, NULL, ASM_TEST_FRAMES, asm_elapsed(t0, t1));

    /* Case 2: sample_sinc_env_ramp (non-zero out + attack ramp) */
    memset(voice_state, 0, sizeof(voice_state));
    params[SMP_PARAM_TUNE] = 4.0f;
    params[SMP_PARAM_FINE] = 0.0f;
    params[SMP_PARAM_ATTACK] = 0.002f;
    engine_sample.init(voice_state, 44100.0f, 0);
    engine_sample.note_on(voice_state, NULL, params, 60, 1.0f, 0);
    asm_init_out(out_l, ASM_TEST_FRAMES, 1);
    engine_sample.prepare(voice_state, ASM_TEST_FRAMES, params);
    t0 = asm_dwt_read();
    sample_sinc_render(voice_state, out_l, ASM_TEST_FRAMES, params);
    t1 = asm_dwt_read();
    emit("sample_sinc_env_ramp", out_l, NULL, ASM_TEST_FRAMES, asm_elapsed(t0, t1));

    /* Case 3: sample_sinc_alias_high (+11.9 st, just below 2.0 switch) */
    memset(voice_state, 0, sizeof(voice_state));
    params[SMP_PARAM_TUNE] = 11.0f;
    params[SMP_PARAM_FINE] = 90.0f;
    params[SMP_PARAM_ATTACK] = 0.0005f;
    engine_sample.init(voice_state, 44100.0f, 0);
    engine_sample.note_on(voice_state, NULL, params, 60, 1.0f, 0);
    asm_init_out(out_l, ASM_TEST_FRAMES, 0);
    engine_sample.prepare(voice_state, ASM_TEST_FRAMES, params);
    t0 = asm_dwt_read();
    sample_sinc_render(voice_state, out_l, ASM_TEST_FRAMES, params);
    t1 = asm_dwt_read();
    emit("sample_sinc_alias_high", out_l, NULL, ASM_TEST_FRAMES, asm_elapsed(t0, t1));

    /* Case 4: sample_render_stereo (true stereo sinc) */
    memset(voice_state, 0, sizeof(voice_state));
    params[SMP_PARAM_SAMPLE] = (float)id_stereo;
    params[SMP_PARAM_TUNE] = 6.0f;
    params[SMP_PARAM_FINE] = 0.0f;
    engine_sample.init(voice_state, 44100.0f, 0);
    engine_sample.note_on(voice_state, NULL, params, 60, 1.0f, 0);
    asm_init_out(out_l, ASM_TEST_FRAMES, 1);
    asm_init_out(out_r, ASM_TEST_FRAMES, 0);
    engine_sample.prepare(voice_state, ASM_TEST_FRAMES, params);
    t0 = asm_dwt_read();
    sample_render_stereo(voice_state, out_l, out_r, ASM_TEST_FRAMES, params);
    t1 = asm_dwt_read();
    emit("sample_render_stereo", out_l, out_r, ASM_TEST_FRAMES, asm_elapsed(t0, t1));
}

static void asm_run_drums2_cases(asm_emit_fn emit)
{
    static uint8_t voice_state[1024];
    static float out_l[ASM_TEST_FRAMES];
    float params[DRUM_PARAM_COUNT];
    uint32_t t0, t1;

    /* Case 1: Kick body2_on (default CHAR=0.58, dual interpolated sine). */
    drum_model_defaults(DRUM_MODEL_KICK, params);
    params[DRUM_PARAM_CLICK_LVL] = 0.0f;
    params[DRUM_PARAM_NOISE_LVL] = 0.0f;
    params[DRUM_PARAM_DRIVE] = 0.0f;
    params[DRUM_PARAM_GRIT] = 0.0f;
    params[DRUM_PARAM_HUMAN] = 0.0f;
    params[DRUM_PARAM_ATK] = 0.0f;
    memset(voice_state, 0, sizeof(voice_state));
    engine_drums2.init(voice_state, 44100.0f, 0x1234u);
    engine_drums2.note_on(voice_state, NULL, params, 36, 0.9f, 0);
    asm_init_out(out_l, ASM_TEST_FRAMES, 1);
    engine_drums2.prepare(voice_state, ASM_TEST_FRAMES, params);
    t0 = asm_dwt_read();
    engine_drums2.render_block(voice_state, out_l, ASM_TEST_FRAMES, params);
    t1 = asm_dwt_read();
    emit("drm_kick_body2", out_l, NULL, ASM_TEST_FRAMES, asm_elapsed(t0, t1));

    /* Case 2: Kick harm2x (CHAR=0, HARM=0.35, fundamental + 2nd harmonic). */
    params[DRUM_PARAM_CHAR] = 0.0f;
    params[DRUM_PARAM_HARM] = 0.35f;
    memset(voice_state, 0, sizeof(voice_state));
    engine_drums2.init(voice_state, 44100.0f, 0x1234u);
    engine_drums2.note_on(voice_state, NULL, params, 36, 0.9f, 0);
    asm_init_out(out_l, ASM_TEST_FRAMES, 1);
    engine_drums2.prepare(voice_state, ASM_TEST_FRAMES, params);
    t0 = asm_dwt_read();
    engine_drums2.render_block(voice_state, out_l, ASM_TEST_FRAMES, params);
    t1 = asm_dwt_read();
    emit("drm_kick_harm2x", out_l, NULL, ASM_TEST_FRAMES, asm_elapsed(t0, t1));

    /* Case 3: Single-oscillator body loop (harm2x=0, body2_on=0). */
    memset(voice_state, 0, sizeof(voice_state));
    engine_drums2.init(voice_state, 44100.0f, 0x1234u);
    engine_drums2.note_on(voice_state, NULL, params, 36, 0.9f, 0);
    ((drums2_voice_t *)voice_state)->harm2x = 0;
    asm_init_out(out_l, ASM_TEST_FRAMES, 1);
    engine_drums2.prepare(voice_state, ASM_TEST_FRAMES, params);
    t0 = asm_dwt_read();
    engine_drums2.render_block(voice_state, out_l, ASM_TEST_FRAMES, params);
    t1 = asm_dwt_read();
    emit("drm_kick_single", out_l, NULL, ASM_TEST_FRAMES, asm_elapsed(t0, t1));
}

#endif
