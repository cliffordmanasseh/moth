/* Sound reference harness (Step 4): RMS + 1/3-octave Goertzel spectrum
 * for the 4 shipping engines (wavetable, fm, sample, drums2).
 *
 * Run with --print to dump the reference table on an unchanged build.
 * Default mode verifies RMS and all active 1/3-octave bands stay within
 * tolerance of the recorded baseline.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "engine/engine.h"
#include "engine/engines/wavetable.h"
#include "engine/engines/drums2.h"
#include "engine/engines/sample.h"

#define SR       44100.0f
#define BLK      32u
#define N_BLOCKS 1378u   /* 44,096 samples (~1.0 s) */
#define N_SMPS   (BLK * N_BLOCKS)
#define N_BANDS  12

static const float s_bands[N_BANDS] = {
    63.0f, 100.0f, 160.0f, 250.0f, 400.0f, 630.0f,
    1000.0f, 1600.0f, 2500.0f, 4000.0f, 6300.0f, 10000.0f
};

static int16_t s_pcm[1024];

typedef struct {
    const char *name;
    float rms_db;
    float band_db[N_BANDS];
} sound_ref_t;

/* Baseline captured on post-Phase-1 clean build. */
static const sound_ref_t s_ref[4] = {
    { "wavetable", -17.3827f, { -79.0019f, -72.4323f, -83.3155f, -53.5911f, -80.2202f, -83.3810f, -83.7781f, -87.4681f, -101.8696f, -97.9303f, -103.9957f, -112.4582f } },
    { "fm", -18.2261f, { -83.2098f, -82.6931f, -73.8766f, -52.5820f, -88.5465f, -88.4762f, -86.6592f, -109.5614f, -101.4013f, -103.1464f, -104.3338f, -113.4335f } },
    /* Drums2 ref updated after audio-22/23 fixes: default Kick (CHAR=0.58,
     * HARM=0.24, HUMAN=0.18) previously bypassed HARM (+3.5 dB at 100 Hz 2nd
     * harmonic) and ate initial transient during HUMAN delay. */
    { "drums2", -9.9770f, { -49.4606f, -32.4911f, -40.9514f, -55.3810f, -70.7777f, -78.1695f, -74.1056f, -74.7468f, -87.1378f, -81.8053f, -99.4511f, -96.4624f } },
    /* Sample ref updated after audio-2 fix: FWD loop with default XFADE=0.22
     * previously stalled at play_end-1 instead of looping the 61 Hz saw+sine. */
    { "sample", -30.9019f, { -60.1007f, -64.9711f, -61.3119f, -67.0641f, -72.3473f, -84.5592f, -90.5187f, -106.6404f, -98.8583f, -95.1364f, -127.6135f, -133.0143f } },
};

static float goertzel_db(const float *buf, uint32_t n, float freq_hz)
{
    float w = 2.0f * 3.14159265f * freq_hz / SR;
    float coeff = 2.0f * cosf(w);
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f;
    uint32_t i;

    for (i = 0; i < n; i++) {
        s0 = buf[i] + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    float p = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    if (p < 1.0e-20f) p = 1.0e-20f;
    float rms = sqrtf(p) / (float)n;
    return 20.0f * log10f(rms + 1.0e-10f);
}

static void render_engine(int id, float *mono_out)
{
    static engine_t e;
    static float left[N_SMPS], right[N_SMPS];
    engine_config_t cfg;
    uint32_t b;
    int smp_id = -1;

    for (b = 0; b < 1024u; b++) {
        float ph = (float)b / 1024.0f;
        /* Saw + fundamental so harmonics span all 1/3-octave bands. */
        float v = 0.6f * (2.0f * ph - 1.0f) + 0.4f * sinf(2.0f * 3.14159265f * ph);
        s_pcm[b] = (int16_t)(v * 20000.0f);
    }

    sample_pool_reset();
    smp_id = sample_pool_add(s_pcm, 1024, 1, 44100, 60);

    engine_config_defaults(&cfg);
    cfg.max_voices = 8;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.track_type[0] = (uint8_t)id;
    cfg.track_polyphony[0] = 4;
    engine_init(&e, &cfg);
    engine_set_volume(&e, 0, 0.8f);

    if (id == ENGINE_ID_WAVETABLE) {
        engine_param(&e, 0, WT_O1_TABLE, 1.0f);
        engine_param(&e, 0, WT_O1_POS, 0.45f);
        engine_param(&e, 0, WT_O2_TABLE, 2.0f);
        engine_param(&e, 0, WT_O2_POS, 0.65f);
        engine_param(&e, 0, WT_O1_LEVEL, 0.7f);
        engine_param(&e, 0, WT_O2_LEVEL, 0.6f);
        engine_param(&e, 0, WT_SUB_LEVEL, 0.3f);
        engine_param(&e, 0, WT_A_SUSTAIN, 0.9f);
    } else if (id == ENGINE_ID_FM) {
        engine_param(&e, 0, 0, 0.0f);
        engine_param(&e, 0, 9, 0.35f);
    } else if (id == ENGINE_ID_SAMPLE) {
        engine_param(&e, 0, SMP_PARAM_SAMPLE, (float)smp_id);
        engine_param(&e, 0, SMP_PARAM_LOOP_MODE, (float)SMP_LOOP_FWD);
        engine_param(&e, 0, SMP_PARAM_LOOP_START, 0.05f);
        engine_param(&e, 0, SMP_PARAM_LOOP_END, 0.95f);
        engine_param(&e, 0, SMP_PARAM_SUSTAIN, 0.9f);
    } else if (id == ENGINE_ID_DRUMS2) {
        engine_param(&e, 0, 4, 0.0f);
        engine_param(&e, 0, 10, 1.8f);
        engine_param(&e, 0, 12, 1.2f);
    }
    engine_flush_params(&e);

    if (id == ENGINE_ID_DRUMS2) {
        (void)engine_note_on(&e, 0, 36, 0.90f);
    } else {
        (void)engine_note_on(&e, 0, 60, 0.85f);
    }

    for (b = 0; b < N_BLOCKS; b++) {
        if (id == ENGINE_ID_DRUMS2 && (b == 344u || b == 688u || b == 1032u))
            (void)engine_note_on(&e, 0, 36, 0.90f);
        engine_render_raw(&e, left + b * BLK, right + b * BLK, BLK);
    }

    for (b = 0; b < N_SMPS; b++)
        mono_out[b] = 0.5f * (left[b] + right[b]);
}

int main(int argc, char **argv)
{
    static float mono[N_SMPS];
    int print_mode = (argc > 1 && strcmp(argv[1], "--print") == 0);
    int fails = 0;
    int id;

    for (id = 0; id < 4; id++) {
        float sum2 = 0.0f;
        float rms_db;
        float bands[N_BANDS];
        uint32_t i;
        int k;

        render_engine(id, mono);
        for (i = 0; i < N_SMPS; i++)
            sum2 += mono[i] * mono[i];
        rms_db = 20.0f * log10f(sqrtf(sum2 / (float)N_SMPS) + 1.0e-10f);
        for (k = 0; k < N_BANDS; k++)
            bands[k] = goertzel_db(mono, N_SMPS, s_bands[k]);

        if (print_mode) {
            printf("    { \"%s\", %.4ff, {", s_ref[id].name, (double)rms_db);
            for (k = 0; k < N_BANDS; k++)
                printf(" %.4ff%s", (double)bands[k], (k + 1 < N_BANDS) ? "," : "");
            printf(" } },\n");
        } else {
            float d_rms = fabsf(rms_db - s_ref[id].rms_db);
            if (d_rms > 0.5f) {
                printf("FAIL %s RMS: got %.3f dB, ref %.3f dB (delta %.3f dB)\n",
                       s_ref[id].name, (double)rms_db, (double)s_ref[id].rms_db,
                       (double)d_rms);
                fails++;
            }
            for (k = 0; k < N_BANDS; k++) {
                /* Only check bands with meaningful energy (> -80 dBFS). */
                if (s_ref[id].band_db[k] > -80.0f) {
                    float d_b = fabsf(bands[k] - s_ref[id].band_db[k]);
                    if (d_b > 1.0f) {
                        printf("FAIL %s @ %.0f Hz: got %.3f dB, ref %.3f dB (delta %.3f dB)\n",
                               s_ref[id].name, (double)s_bands[k],
                               (double)bands[k], (double)s_ref[id].band_db[k],
                               (double)d_b);
                        fails++;
                    }
                }
            }
            printf("sound_ref %-10s: rms %.2f dBFS (ref %.2f, delta %+.3f dB)\n",
                   s_ref[id].name, (double)rms_db, (double)s_ref[id].rms_db,
                   (double)(rms_db - s_ref[id].rms_db));
        }
    }

    if (!print_mode && fails == 0)
        printf("sound_ref: all 4 engines within tolerance\n");
    return fails ? 1 : 0;
}
