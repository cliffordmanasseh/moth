#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <assert.h>

#include "fx/fx.h"
#include "fx/fx_global.h"
#include "host/wav.h"

static int g_tests_run = 0;
static int g_tests_passed = 0;

#define TEST_ASSERT(cond, msg) do { \
    g_tests_run++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d): %s\n", __func__, __LINE__, msg); \
        return 0; \
    } else { \
        g_tests_passed++; \
    } \
} while (0)

/* Helper PRNG for tests */
static uint32_t test_rng_state = 0x12345678u;
static float test_randf(float min, float max)
{
    test_rng_state ^= test_rng_state << 13;
    test_rng_state ^= test_rng_state >> 17;
    test_rng_state ^= test_rng_state << 5;
    float u = (float)(test_rng_state >> 8) * (1.0f / 16777216.0f);
    return min + u * (max - min);
}

/* ---------------------------------------------------------------- Compressor Tests -- */
static int test_compressor_static_curve(void)
{
    float ratios[3] = { 2.0f, 4.0f, 8.0f };
    float knees[2]  = { 0.0f, 6.0f };
    float thresh = -20.0f;

    fx_track_comp_t comp;
    fx_comp_params_t p;
    fx_comp_params_default(&p);
    p.enabled = 1;
    p.threshold_db = thresh;
    p.attack_ms = 0.5f;   /* Fast for steady state test */
    p.release_ms = 10.0f;
    p.mix = 1.0f;
    p.makeup_db = 0.0f;
    p.detector = FX_COMP_DET_PEAK;
    p.sc_source = FX_COMP_SC_NONE;
    p.sc_hpf_hz = 10.0f;

    for (int r = 0; r < 3; r++) {
        p.ratio = ratios[r];
        for (int k = 0; k < 2; k++) {
            p.knee_db = knees[k];
            fx_track_comp_init(&comp);
            fx_track_comp_prepare(&comp, &p);

            /* Test levels from -60 dBFS to 0 dBFS */
            for (int l = -60; l <= 0; l++) {
                float in_db = (float)l;
                float expected_out_db = fx_comp_static_curve(in_db, thresh, p.ratio, p.knee_db);
                float in_amp = fx_db_to_lin(in_db);

                /* Feed enough samples to reach steady state */
                float bus[FX_BLOCK_FRAMES];
                for (int rep = 0; rep < 40; rep++) {
                    for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                        bus[i] = in_amp;
                    }
                    fx_track_comp_process(&comp, bus, NULL, FX_BLOCK_FRAMES);
                }

                float out_amp = fabsf(bus[FX_BLOCK_FRAMES - 1]);
                float out_db = fx_lin_to_db(out_amp);
                float err = fabsf(out_db - expected_out_db);

                if (err > 0.1f) {
                    fprintf(stderr, "Static curve mismatch at %d dBFS (R=%.1f, W=%.1f): got %.3f, expected %.3f (err=%.3f dB)\n",
                            l, (double)p.ratio, (double)p.knee_db, (double)out_db, (double)expected_out_db, (double)err);
                    TEST_ASSERT(err <= 0.1f, "Compressor static curve within 0.1 dB");
                }
            }
        }
    }
    TEST_ASSERT(1, "Compressor static curve matches formula within 0.1 dB for 3 ratios and 2 knees");
    return 1;
}

static int test_compressor_ballistics(void)
{
    fx_track_comp_t comp;
    fx_comp_params_t p;
    fx_comp_params_default(&p);
    p.enabled = 1;
    p.threshold_db = -20.0f;
    p.ratio = 4.0f;
    p.knee_db = 0.0f;
    p.attack_ms = 10.0f;
    p.release_ms = 100.0f;
    p.makeup_db = 0.0f;
    p.mix = 1.0f;
    p.sc_source = FX_COMP_SC_NONE;
    p.sc_hpf_hz = 10.0f;

    fx_track_comp_init(&comp);
    fx_track_comp_prepare(&comp, &p);

    /* 1. Attack test: step from silence to 0 dBFS (amplitude 1.0) */
    /* Target gain reduction: at 0 dBFS with thresh -20 dB and ratio 4:
     * delta = 20 dB -> GR = (1 - 1/4) * 20 = 15 dB.
     * 1 - 1/e of 15 dB is 15 * 0.63212 = 9.48 dB.
     */
    float target_gr = 15.0f * (1.0f - 1.0f / 2.7182818f);
    int attack_sample = -1;
    int total_samples = 0;

    for (int b = 0; b < 100; b++) {
        float bus[FX_BLOCK_FRAMES];
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            bus[i] = 1.0f;
        }
        fx_track_comp_process(&comp, bus, NULL, FX_BLOCK_FRAMES);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            total_samples++;
            float gr = -fx_lin_to_db(bus[i]);
            if (attack_sample < 0 && gr >= target_gr) {
                attack_sample = total_samples;
            }
        }
    }

    float measured_att_ms = (float)attack_sample * 1000.0f / FX_SAMPLE_RATE;
    float att_err = fabsf(measured_att_ms - p.attack_ms) / p.attack_ms;
    TEST_ASSERT(att_err <= 0.10f, "Compressor attack time constant within 10%");

    /* 2. Release test: step down to -40 dBFS */
    /* Wait for full compression first */
    for (int b = 0; b < 200; b++) {
        float bus[FX_BLOCK_FRAMES];
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus[i] = 1.0f;
        fx_track_comp_process(&comp, bus, NULL, FX_BLOCK_FRAMES);
    }
    float initial_gr = comp.env_db;

    int release_sample = -1;
    total_samples = 0;
    float rel_target = initial_gr * (1.0f / 2.7182818f); /* drops to 1/e */

    for (int b = 0; b < 300; b++) {
        float bus[FX_BLOCK_FRAMES];
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            bus[i] = fx_db_to_lin(-40.0f);
        }
        fx_track_comp_process(&comp, bus, NULL, FX_BLOCK_FRAMES);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            total_samples++;
            if (release_sample < 0 && comp.env_db <= rel_target) {
                release_sample = total_samples;
            }
        }
    }

    float measured_rel_ms = (float)release_sample * 1000.0f / FX_SAMPLE_RATE;
    float rel_err = fabsf(measured_rel_ms - p.release_ms) / p.release_ms;
    TEST_ASSERT(rel_err <= 0.10f, "Compressor release time constant within 10%");

    return 1;
}

static int test_compressor_sidechain(void)
{
    /* Test sidechain from another track */
    fx_track_comp_t comp;
    fx_comp_params_t p;
    fx_comp_params_default(&p);
    p.enabled = 1;
    p.threshold_db = -10.0f;
    p.ratio = 4.0f;
    p.knee_db = 0.0f;
    p.attack_ms = 1.0f;
    p.release_ms = 50.0f;
    p.sc_source = FX_COMP_SC_TRACK;
    p.sc_hpf_hz = 10.0f;

    fx_track_comp_init(&comp);
    fx_track_comp_prepare(&comp, &p);

    float bus[FX_BLOCK_FRAMES];
    float sc[FX_BLOCK_FRAMES];

    /* Quiet bus (-20 dBFS), loud SC (0 dBFS) */
    /* Target GR from SC at 0 dBFS is (1 - 1/4) * 10 = 7.5 dB */
    float expected_gr = 7.5f;

    for (int b = 0; b < 100; b++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            bus[i] = fx_db_to_lin(-20.0f);
            sc[i]  = 1.0f;
        }
        fx_track_comp_process(&comp, bus, sc, FX_BLOCK_FRAMES);
    }

    float measured_gr = comp.env_db;
    float err = fabsf(measured_gr - expected_gr);
    TEST_ASSERT(err <= 0.1f, "Sidechain from another track ducks by expected amount");

    /* Test trigger sidechain sample accuracy */
    p.sc_source = FX_COMP_SC_TRIGGER;
    p.trigger_depth = 1.0f;
    p.trigger_att_ms = 2.0f;
    p.trigger_dec_ms = 50.0f;

    fx_track_comp_init(&comp);
    fx_track_comp_prepare(&comp, &p);

    /* Note-on trigger at sample 17 */
    fx_track_comp_trigger(&comp, 17);

    for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
        bus[i] = 1.0f;
    }
    fx_track_comp_process(&comp, bus, NULL, FX_BLOCK_FRAMES);

    /* Before sample 17 (e.g. 0..15), gain was 1.0 */
    TEST_ASSERT(bus[0] == 1.0f, "Trigger sidechain idle before trigger offset");
    TEST_ASSERT(bus[15] == 1.0f, "Trigger sidechain idle immediately before trigger");
    /* At sample 17+, gain is ducked (< 1.0) */
    TEST_ASSERT(bus[24] < 0.99f, "Trigger sidechain active after trigger offset");

    return 1;
}

static int test_comp_demo_sidechain_pumping(void)
{
    fx_track_comp_t comp;
    fx_comp_params_t cp;
    fx_comp_params_default(&cp);
    cp.enabled = 1;
    cp.threshold_db = -18.0f;
    cp.ratio = 6.0f;
    cp.knee_db = 0.0f;
    cp.attack_ms = 1.0f;
    cp.release_ms = 150.0f;
    cp.sc_source = FX_COMP_SC_TRACK;

    fx_track_comp_init(&comp);
    fx_track_comp_prepare(&comp, &cp);

    float kick[FX_BLOCK_FRAMES] = {0};
    float pad[FX_BLOCK_FRAMES]  = {0};

    /* 4 beats at 120 bpm = 2 seconds = 88200 samples */
    for (uint32_t f = 0; f < 88200; f += FX_BLOCK_FRAMES) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            uint32_t frame = f + i;
            uint32_t beat_phase = frame % 22050;
            if (beat_phase < 2000) {
                float env = expf(-(float)beat_phase / 500.0f);
                float f_kick = 120.0f * env + 45.0f;
                kick[i] = 0.8f * env * sinf(2.0f * 3.14159265f * f_kick * (float)beat_phase / 44100.0f);
            } else {
                kick[i] = 0.0f;
            }
            pad[i] = 0.3f;
        }
        fx_track_comp_process(&comp, pad, kick, FX_BLOCK_FRAMES);

        /* Verify that within 5 ms (220 samples) of each kick, gain reduction >= 6 dB */
        for (int beat = 0; beat < 4; beat++) {
            uint32_t check_frame = beat * 22050 + 220;
            if (f <= check_frame && check_frame < f + FX_BLOCK_FRAMES) {
                TEST_ASSERT(comp.env_db >= 6.0f, "Pad gain reduction reaches >= 6 dB within 5 ms of kick");
                TEST_ASSERT(comp.env_db <= 10.0f, "Pad gain reduction stays within 6-10 dB target range");
            }
        }
    }
    return 1;
}

/* ---------------------------------------------------------------- Reverb Tests -- */
/* Bit-exact regression for the whole reverb: 128 blocks of deterministic input
 * through the FDN reverb, FNV-1a over every output bit.
 * - size=1.5 (full prime buffer lengths) pins the exact historical golden hash
 *   0x0717FF60u, proving zero unintended change to the tank/halfband/LFO math.
 * - size=1.0 (default) and size=0.5 pin the size-scaled lengths (fx-7 fix) and
 *   assert all three room sizes produce distinct output. */
static uint32_t reverb_output_hash_for_size(float size)
{
    fx_reverb_t rev;
    fx_reverb_params_t p;
    uint32_t h = 2166136261u;
    static float in_l[FX_BLOCK_FRAMES], in_r[FX_BLOCK_FRAMES];
    static float out_l[FX_BLOCK_FRAMES], out_r[FX_BLOCK_FRAMES];

    fx_reverb_params_default(&p);
    p.size = size;
    fx_reverb_init(&rev);
    fx_reverb_prepare(&rev, &p);

    test_rng_state = 0xC0FFEEu;
    for (int b = 0; b < 128; b++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            in_l[i] = test_randf(-0.5f, 0.5f);
            in_r[i] = test_randf(-0.5f, 0.5f);
        }
        fx_reverb_process(&rev, in_l, in_r, out_l, out_r, FX_BLOCK_FRAMES);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            uint32_t bl, br;

            memcpy(&bl, &out_l[i], sizeof bl);
            memcpy(&br, &out_r[i], sizeof br);
            h = (h ^ bl) * 16777619u;
            h = (h ^ br) * 16777619u;
        }
    }
    return h;
}

static int test_reverb_output_hash(void)
{
    uint32_t h_max = reverb_output_hash_for_size(1.5f);
    uint32_t h_def = reverb_output_hash_for_size(1.0f);
    uint32_t h_sm  = reverb_output_hash_for_size(0.5f);

    TEST_ASSERT(h_max == 0x0717FF60u, "Reverb size=1.5 matches the original golden hash");
    TEST_ASSERT(h_def == 0xABE8345Eu, "Reverb size=1.0 matches the default golden hash");
    TEST_ASSERT(h_sm == 0xF802650Cu, "Reverb size=0.5 matches the small-room golden hash");
    TEST_ASSERT(h_sm != h_def && h_def != h_max, "Reverb SIZE audibly changes output");
    return 1;
}

static int test_reverb_rt60_and_stability(void)
{
    fx_reverb_t rev;
    fx_reverb_params_t p;
    fx_reverb_params_default(&p);
    p.predelay_ms = 0.0f;
    p.decay_s = 1.0f; /* 1.0 second RT60 */
    p.damping_hz = 15000.0f;
    p.mix = 1.0f;

    fx_reverb_init(&rev);
    fx_reverb_prepare(&rev, &p);

    /* Memory verification: the 4-line FDN halves the tank.  The float line
     * mirror in fx_reverb_lines_t is bench-only; both it and the fp16 tank
     * must stay under the old Dattorro sizes. */
    size_t mem = fx_reverb_memory_bytes();
    TEST_ASSERT(mem <= 64 * 1024, "Reverb lines <= 64 KB (old tank was 87 KB)");
    TEST_ASSERT(sizeof(fx_reverb_tank_t) <= 20 * 1024,
                "Reverb fp16 tank <= 20 KB (old tank was 34 KB)");

    /* Feed 10 ms noise burst */
    uint32_t burst_samples = 441;
    uint32_t total_samples = 3 * 44100; /* 3 seconds */
    float *in = calloc(total_samples, sizeof(float));
    float *out_l = calloc(total_samples, sizeof(float));
    float *out_r = calloc(total_samples, sizeof(float));

    for (uint32_t i = 0; i < burst_samples; i++) {
        in[i] = test_randf(-0.5f, 0.5f);
    }

    for (uint32_t i = 0; i < total_samples; i += FX_BLOCK_FRAMES) {
        fx_reverb_process(&rev, &in[i], &in[i], &out_l[i], &out_r[i], FX_BLOCK_FRAMES);
    }

    /* Schroeder energy integration to measure RT60:
     * E(t) = integral from t to total_samples of (out_l^2 + out_r^2)
     */
    float *energy = calloc(total_samples, sizeof(float));
    float running_e = 0.0f;
    for (int32_t i = (int32_t)total_samples - 1; i >= 0; i--) {
        running_e += out_l[i] * out_l[i] + out_r[i] * out_r[i];
        energy[i] = running_e;
    }

    float e0 = energy[burst_samples + 100];
    int t_minus5 = -1;
    int t_minus25 = -1;

    for (uint32_t i = burst_samples + 100; i < total_samples; i++) {
        float db = 10.0f * log10f(energy[i] / (e0 + 1e-12f));
        if (t_minus5 < 0 && db <= -5.0f) {
            t_minus5 = i;
        }
        if (t_minus25 < 0 && db <= -25.0f) {
            t_minus25 = i;
        }
    }

    float dt_20db_s = (float)(t_minus25 - t_minus5) / FX_SAMPLE_RATE;
    float measured_rt60 = dt_20db_s * 3.0f; /* Extrapolate 20 dB drop to 60 dB */
    float rt60_err = fabsf(measured_rt60 - p.decay_s) / p.decay_s;
    TEST_ASSERT(rt60_err <= 0.10f, "Reverb measured RT60 within 10% of parameter");

    free(in);
    free(out_l);
    free(out_r);
    free(energy);

    /* 60 seconds stability test at maximum decay */
    p.decay_s = 20.0f;
    fx_reverb_init(&rev);
    fx_reverb_prepare(&rev, &p);

    float block_in[FX_BLOCK_FRAMES] = {0};
    float b_out_l[FX_BLOCK_FRAMES];
    float b_out_r[FX_BLOCK_FRAMES];
    block_in[0] = 1.0f; /* Unit impulse */

    uint32_t frames_60s = 60 * 44100;
    int has_nan_inf = 0;
    float max_amp = 0.0f;

    for (uint32_t f = 0; f < frames_60s; f += FX_BLOCK_FRAMES) {
        fx_reverb_process(&rev, block_in, block_in, b_out_l, b_out_r, FX_BLOCK_FRAMES);
        block_in[0] = 0.0f; /* Clear impulse after first block */

        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            if (isnan(b_out_l[i]) || isinf(b_out_l[i]) || isnan(b_out_r[i]) || isinf(b_out_r[i])) {
                has_nan_inf = 1;
            }
            float a = fabsf(b_out_l[i]);
            if (a > max_amp) max_amp = a;
            a = fabsf(b_out_r[i]);
            if (a > max_amp) max_amp = a;
        }
    }

    TEST_ASSERT(!has_nan_inf, "Reverb output free of NaN and Inf for 60 seconds");
    TEST_ASSERT(max_amp < 10.0f, "Reverb energy bounded at max decay for 60 seconds");

    return 1;
}

/* ---------------------------------------------------------------- Delay Tests -- */
static int test_delay_accuracy_and_stability(void)
{
    fx_delay_t del;
    fx_delay_params_t p;
    fx_delay_params_default(&p);

    /* 1. 1-sample accuracy at 3 tempos */
    float tempos[3] = { 90.0f, 120.0f, 140.0f };
    fx_delay_sync_t divs[3] = { FX_DELAY_SYNC_1_8, FX_DELAY_SYNC_1_4, FX_DELAY_SYNC_1_16 };

    for (int t = 0; t < 3; t++) {
        p.bpm = tempos[t];
        p.sync_div = divs[t];
        p.feedback = 0.0f;
        p.mix = 1.0f;
        p.wow_depth = 0.0f;

        fx_delay_init(&del);
        fx_delay_prepare(&del, &p);

        uint32_t expected_delay = (uint32_t)fx_delay_calc_sync_samples(divs[t], tempos[t]);

        /* Impulse at sample 0 */
        float in_l[FX_BLOCK_FRAMES] = {0};
        float in_r[FX_BLOCK_FRAMES] = {0};
        float out_l[FX_BLOCK_FRAMES];
        float out_r[FX_BLOCK_FRAMES];
        in_l[0] = 1.0f;

        int peak_sample = -1;
        uint32_t elapsed = 0;

        for (uint32_t f = 0; f < expected_delay + 200; f += FX_BLOCK_FRAMES) {
            fx_delay_process(&del, in_l, in_r, out_l, out_r, FX_BLOCK_FRAMES);
            in_l[0] = 0.0f;

            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                if ((elapsed + i) > 0 && out_l[i] > 0.5f && peak_sample < 0) {
                    peak_sample = (int)(elapsed + i);
                }
            }
            elapsed += FX_BLOCK_FRAMES;
        }

        int diff = abs(peak_sample - (int)expected_delay);
        TEST_ASSERT(diff <= 1, "Delay time accurate to 1 sample at tested tempo");
    }

    /* 2. Maximum feedback stability for 60 seconds */
    p.bpm = 120.0f;
    p.sync_div = FX_DELAY_SYNC_1_16;
    p.feedback = 1.05f; /* 105% feedback */
    p.sat_drive = 0.3f;
    p.mix = 1.0f;
    p.wow_depth = 0.0f;

    fx_delay_init(&del);
    fx_delay_prepare(&del, &p);

    float in_l[FX_BLOCK_FRAMES] = {0};
    float in_r[FX_BLOCK_FRAMES] = {0};
    float out_l[FX_BLOCK_FRAMES];
    float out_r[FX_BLOCK_FRAMES];
    in_l[0] = 1.0f;

    uint32_t frames_60s = 60 * 44100;
    int has_nan_inf = 0;
    float max_val = 0.0f;

    for (uint32_t f = 0; f < frames_60s; f += FX_BLOCK_FRAMES) {
        fx_delay_process(&del, in_l, in_r, out_l, out_r, FX_BLOCK_FRAMES);
        in_l[0] = 0.0f;

        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            if (isnan(out_l[i]) || isinf(out_l[i]) || isnan(out_r[i]) || isinf(out_r[i])) {
                has_nan_inf = 1;
            }
            float m = fabsf(out_l[i]);
            if (m > max_val) max_val = m;
        }
    }

    TEST_ASSERT(!has_nan_inf, "Delay output free of NaN and Inf for 60 seconds");
    TEST_ASSERT(max_val < 2.0f, "Delay maximum feedback stable (bounded) for 60 seconds");

    return 1;
}

/* ---------------------------------------------------------------- P2 budget -- */
static int test_fx_budget_and_bypass(void)
{
    fx_t fx;
    float l[FX_BLOCK_FRAMES], r[FX_BLOCK_FRAMES], ol[FX_BLOCK_FRAMES], or_[FX_BLOCK_FRAMES];

    fx_init(&fx);
    uint32_t all = fx_active_weight(&fx);
    TEST_ASSERT(all > FX_WEIGHT_REVERB, "FX weight includes reverb");

    fx.reverb.enabled = 0;
    uint32_t no_rev = fx_active_weight(&fx);
    TEST_ASSERT(all - no_rev == fx_reverb_weight(&fx.reverb),
                "Disabling reverb lowers the budget by fx_reverb_weight()");

    /* Full bypass: every master unit disabled is a bit-exact pass-through. */
    fx.delay.enabled = 0;
    for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
        l[i] = ol[i] = test_randf(-0.5f, 0.5f);
        r[i] = or_[i] = test_randf(-0.5f, 0.5f);
    }
    fx_master_process(&fx, l, r, FX_BLOCK_FRAMES);
    TEST_ASSERT(memcmp(l, ol, sizeof l) == 0, "FX bypass is bit-exact on Left");
    TEST_ASSERT(memcmp(r, or_, sizeof r) == 0, "FX bypass is bit-exact on Right");
    return 1;
}

/* ------------------------------------------------ wet returns mix invariants -- */
static int test_returns_mix_order(void)
{
    fx_t fx;
    float l[32], r[32], ref_l[32], ref_r[32];

    fx_init(&fx);
    fx.rev_awake = 1u;
    fx.del_awake = 1u;
    for (int i = 0; i < 32; i++) {
        fx.rev_out_l[i] = test_randf(-0.3f, 0.3f);
        fx.rev_out_r[i] = test_randf(-0.3f, 0.3f);
        fx.del_out_l[i] = test_randf(-0.3f, 0.3f);
        fx.del_out_r[i] = test_randf(-0.3f, 0.3f);
        l[i] = ref_l[i] = test_randf(-0.5f, 0.5f);
        r[i] = ref_r[i] = test_randf(-0.5f, 0.5f);
    }
    for (int i = 0; i < 32; i++) {
        ref_l[i] += fx.rev_out_l[i];
        ref_r[i] += fx.rev_out_r[i];
        ref_l[i] += fx.del_out_l[i];
        ref_r[i] += fx.del_out_r[i];
    }
    fx_mix_returns(&fx, l, r, 32);
    TEST_ASSERT(memcmp(l, ref_l, sizeof l) == 0, "Returns mix is bit-exact on Left");
    TEST_ASSERT(memcmp(r, ref_r, sizeof r) == 0, "Returns mix is bit-exact on Right");
    return 1;
}

/* --------------------------------------------------- track mix + sends fusion -- */
static int test_sends_mix_fusion(void)
{
    static const struct {
        float send_a, send_b;
        int pre_a, pre_b;
    } cfg[4] = {
        { 0.0f, 0.0f, 0, 0 },
        { 0.20f, 0.14f, 0, 0 },
        { 0.20f, 0.14f, 1, 1 },
        { 0.20f, 0.14f, 1, 0 },
    };

    for (int c = 0; c < 4; c++) {
        fx_t a, b;
        float bus[FX_BLOCK_FRAMES], pre[FX_BLOCK_FRAMES];
        float la[FX_BLOCK_FRAMES], ra[FX_BLOCK_FRAMES];
        float lb[FX_BLOCK_FRAMES], rb[FX_BLOCK_FRAMES];
        float gl0 = 0.3f, gr0 = 0.6f;

        fx_init(&a);
        fx_init(&b);
        for (int t = 0; t < 2; t++) {
            fx_t *f = t ? &b : &a;

            f->trk_sends[0].send_a = cfg[c].send_a;
            f->trk_sends[0].send_b = cfg[c].send_b;
            f->trk_sends[0].pan = -0.25f;
            f->trk_sends[0].pre_comp_a = (uint8_t)cfg[c].pre_a;
            f->trk_sends[0].pre_comp_b = (uint8_t)cfg[c].pre_b;
        }

        for (int blk = 0; blk < 8; blk++) {
            float target_l = gl0 + 0.05f * (float)(blk + 1);
            float target_r = gr0 + 0.04f * (float)(blk + 1);
            float dl = (target_l - gl0) / (float)FX_BLOCK_FRAMES;
            float dr = (target_r - gr0) / (float)FX_BLOCK_FRAMES;

            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                bus[i] = test_randf(-0.7f, 0.7f);
                pre[i] = test_randf(-0.7f, 0.7f);
            }
            memset(la, 0, sizeof la); memset(ra, 0, sizeof ra);
            memset(lb, 0, sizeof lb); memset(rb, 0, sizeof rb);

            /* Reference: the old separate sends pass + engine mix loop. */
            fx_sends_accumulate_track(&a, 0, pre, bus, FX_BLOCK_FRAMES);
            {
                float gl = gl0, gr = gr0;

                for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                    la[i] += bus[i] * gl;
                    ra[i] += bus[i] * gr;
                    gl += dl;
                    gr += dr;
                }
            }
            /* Fused. */
            fx_sends_mix_track(&b, 0, bus, pre, lb, rb, FX_BLOCK_FRAMES,
                               gl0, gr0, dl, dr);

            TEST_ASSERT(memcmp(la, lb, sizeof la) == 0,
                        "Fused mix+sends is bit-exact on Left");
            TEST_ASSERT(memcmp(ra, rb, sizeof ra) == 0,
                        "Fused mix+sends is bit-exact on Right");
            TEST_ASSERT(memcmp(a.send_a_l, b.send_a_l, sizeof a.send_a_l) == 0,
                        "Fused mix+sends is bit-exact on send A L");
            TEST_ASSERT(memcmp(a.send_a_r, b.send_a_r, sizeof a.send_a_r) == 0,
                        "Fused mix+sends is bit-exact on send A R");
            TEST_ASSERT(memcmp(a.send_b_l, b.send_b_l, sizeof a.send_b_l) == 0,
                        "Fused mix+sends is bit-exact on send B L");
            TEST_ASSERT(memcmp(a.send_b_r, b.send_b_r, sizeof a.send_b_r) == 0,
                        "Fused mix+sends is bit-exact on send B R");

            gl0 = target_l;
            gr0 = target_r;
        }
    }
    return 1;
}

/* W-16: a post-fader send follows the track fader; a pre-fader send does not. */
static int test_post_fader_send(void)
{
    static fx_t fx;
    float bus[FX_BLOCK_FRAMES], l[FX_BLOCK_FRAMES], r[FX_BLOCK_FRAMES];
    float acc[2];

    for (int mode = 0; mode < 2; mode++) {
        fx_init(&fx);
        fx.trk_sends[0].send_a = 1.0f;
        fx.trk_sends[0].post_fader = (uint8_t)mode;
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus[i] = 0.5f;
        memset(l, 0, sizeof l); memset(r, 0, sizeof r);
        memset(fx.send_a_l, 0, sizeof fx.send_a_l);
        fx_sends_mix_track(&fx, 0, bus, bus, l, r, FX_BLOCK_FRAMES,
                           0.35f, 0.35f, 0.0f, 0.0f);       /* fader about 0.5 */
        acc[mode] = 0.0f;
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) acc[mode] += fx.send_a_l[i];
    }
    TEST_ASSERT(acc[0] > 0.0f, "the pre-fader send reaches the bus");
    TEST_ASSERT(acc[1] < 0.6f * acc[0] && acc[1] > 0.3f * acc[0],
                "the post-fader send follows the fader (about half)");
    return 1;
}

/* W-15: the reverb return ducks on the key track's note-on and recovers. */
static int test_reverb_return_duck(void)
{
    static fx_t fx;
    float l[FX_BLOCK_FRAMES], r[FX_BLOCK_FRAMES];
    float base = 0.0f, ducked = 0.0f, later = 0.0f;

    fx_init(&fx);
    fx.reverb.enabled = 1;
    fx.rev_duck.on = 1;
    fx.rev_duck.key = 3;
    fx.rev_duck.depth = 1.0f;
    fx.rev_duck.rel_coef = 0.97f;
    for (int blk = 0; blk < 400; blk++) {
        float acc = 0.0f;

        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            fx.send_a_l[i] = fx.send_a_r[i] = test_randf(-0.3f, 0.3f);
            l[i] = r[i] = 0.0f;
        }
        fx.sends_dirty = 1u;
        if (blk == 200) fx_duck_notify_note_on(&fx, 3, 0u);
        if (blk == 150) fx_duck_notify_note_on(&fx, 5, 0u);   /* another track: no duck */
        fx_master_process(&fx, l, r, FX_BLOCK_FRAMES);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) acc += l[i] * l[i];
        if (blk == 149) base = acc;
        if (blk == 151) TEST_ASSERT(acc > 0.5f * base, "another track does not duck the return");
        if (blk == 201) ducked = acc;
        if (blk == 399) later = acc;
    }
    TEST_ASSERT(base > 0.0f, "the reverb return has signal");
    TEST_ASSERT(ducked < 0.25f * base, "the key track's note-on ducks the reverb return");
    TEST_ASSERT(later > 0.5f * base, "the return recovers after the release");
    return 1;
}

/* ---------------------------------------------------------------- Global Invariants -- */
static int test_invariants_and_random_sweeps(void)
{
    fx_t fx;
    fx_init(&fx);

    /* 1. Silence in gives silence out */
    float silence[FX_BLOCK_FRAMES] = {0};
    float out_l[FX_BLOCK_FRAMES] = {0};
    float out_r[FX_BLOCK_FRAMES] = {0};

    for (int rep = 0; rep < 20; rep++) {
        fx_block_start(&fx);
        for (int t = 0; t < FX_MAX_TRACKS; t++) {
            float bus[FX_BLOCK_FRAMES] = {0};
            fx_track_comp_process(&fx.trk_comp[t], bus, NULL, FX_BLOCK_FRAMES);
            fx_sends_accumulate_track(&fx, t, bus, bus, FX_BLOCK_FRAMES);
        }
        memcpy(out_l, silence, sizeof(out_l));
        memcpy(out_r, silence, sizeof(out_r));
        fx_master_process(&fx, out_l, out_r, FX_BLOCK_FRAMES);

        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            TEST_ASSERT(fabsf(out_l[i]) == 0.0f, "Silence in gives silence out (Left)");
            TEST_ASSERT(fabsf(out_r[i]) == 0.0f, "Silence in gives silence out (Right)");
        }
    }

    /* 2. Determinism test: identical input gives bit-identical output */
    fx_t fx1, fx2;
    fx_init(&fx1);
    fx_init(&fx2);

    float pass1_l[128], pass1_r[128];
    float pass2_l[128], pass2_r[128];

    for (int i = 0; i < 128; i++) {
        pass1_l[i] = pass2_l[i] = test_randf(-0.5f, 0.5f);
        pass1_r[i] = pass2_r[i] = test_randf(-0.5f, 0.5f);
    }

    for (int b = 0; b < 4; b++) {
        fx_master_process(&fx1, &pass1_l[b * 32], &pass1_r[b * 32], 32);
        fx_master_process(&fx2, &pass2_l[b * 32], &pass2_r[b * 32], 32);
    }

    TEST_ASSERT(memcmp(pass1_l, pass2_l, sizeof(pass1_l)) == 0, "Bit-identical determinism on Left");
    TEST_ASSERT(memcmp(pass1_r, pass2_r, sizeof(pass1_r)) == 0, "Bit-identical determinism on Right");

    /* 3. 1,000 random parameter sweeps with no NaN/Inf */
    fx_init(&fx);
    int sweep_has_nan = 0;

    for (int sweep = 0; sweep < 1000; sweep++) {
        /* Randomize parameters */
        fx_comp_params_t cp;
        fx_comp_params_default(&cp);
        cp.enabled = (sweep % 2);
        cp.threshold_db = test_randf(-60.0f, 0.0f);
        cp.ratio = test_randf(1.0f, 20.0f);
        cp.knee_db = test_randf(0.0f, 20.0f);
        cp.attack_ms = test_randf(0.1f, 100.0f);
        cp.release_ms = test_randf(10.0f, 500.0f);
        cp.makeup_db = test_randf(0.0f, 18.0f);
        cp.mix = test_randf(0.0f, 1.0f);
        fx_track_comp_prepare(&fx.trk_comp[0], &cp);

        fx_reverb_params_t rp;
        fx_reverb_params_default(&rp);
        rp.decay_s = test_randf(0.1f, 10.0f);
        rp.damping_hz = test_randf(500.0f, 15000.0f);
        rp.mix = test_randf(0.0f, 1.0f);
        fx_reverb_prepare(&fx.reverb, &rp);

        fx_delay_params_t dp;
        fx_delay_params_default(&dp);
        dp.feedback = test_randf(0.0f, 1.0f);
        dp.mix = test_randf(0.0f, 1.0f);
        fx_delay_prepare(&fx.delay, &dp);

        /* Process a block */
        float l[FX_BLOCK_FRAMES];
        float r[FX_BLOCK_FRAMES];
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            l[i] = test_randf(-1.0f, 1.0f);
            r[i] = test_randf(-1.0f, 1.0f);
        }

        fx_track_comp_process(&fx.trk_comp[0], l, NULL, FX_BLOCK_FRAMES);
        fx_master_process(&fx, l, r, FX_BLOCK_FRAMES);

        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            if (isnan(l[i]) || isinf(l[i]) || isnan(r[i]) || isinf(r[i])) {
                sweep_has_nan = 1;
            }
        }
    }

    TEST_ASSERT(!sweep_has_nan, "1,000 random parameter sweeps with no NaN/Inf");
    return 1;
}

/* ---------------------------------------------------------------- Parameter Registry Test -- */
static int test_fx_parameters(void)
{
    param_desc_t d;

    /* Verify track parameter lookup */
    for (int t = 0; t < 16; t++) {
        for (int i = 0; i < FX_PARAM_TRK_COUNT; i++) {
            param_addr_t addr = param_make(t, PARAM_DOMAIN_FX, i);
            int rc = fx_param_desc(addr, &d);
            TEST_ASSERT(rc == 0, "Valid track parameter address lookup");
            TEST_ASSERT(strlen(d.name) <= 10, "Parameter name <= 10 chars");
            if (d.short_name) {
                TEST_ASSERT(strlen(d.short_name) <= 5, "Parameter short_name <= 5 chars");
            }
            TEST_ASSERT(d.def >= d.min && d.def <= d.max, "Default value within [min, max]");
        }
    }

    /* Verify global parameter lookup */
    for (int i = 0; i < FX_PARAM_GLOB_COUNT; i++) {
        param_addr_t addr = param_make(PARAM_SCOPE_GLOBAL, PARAM_DOMAIN_FX, i);
        int rc = fx_param_desc(addr, &d);
        TEST_ASSERT(rc == 0, "Valid global parameter address lookup");
        TEST_ASSERT(strlen(d.name) <= 10, "Parameter name <= 10 chars");
        if (d.short_name) {
            TEST_ASSERT(strlen(d.short_name) <= 5, "Parameter short_name <= 5 chars");
        }
        TEST_ASSERT(d.def >= d.min && d.def <= d.max, "Default value within [min, max]");
    }

    int total_fx_params = fx_param_count();
    TEST_ASSERT(total_fx_params == 16 * FX_PARAM_TRK_COUNT + FX_PARAM_GLOB_COUNT, "Total parameter count matches");

    return 1;
}

/* ---------------------------------------------------------------- Compressor Defaults & Weights Test -- */
static int test_compressor_default_off_and_weights(void)
{
    /* 1. Track compressor defaults off */
    fx_comp_params_t p;
    fx_comp_params_default(&p);
    TEST_ASSERT(p.enabled == 0, "Track compressor defaults off in params");

    fx_track_comp_t comp;
    fx_track_comp_init(&comp);
    TEST_ASSERT(comp.enabled == 0, "Track compressor defaults off on init");
    TEST_ASSERT(fx_track_comp_weight(&comp) == 0, "Disabled track compressor weight is 0");

    /* 2. When disabled, input passes through bit-identical without distortion */
    float bus[FX_BLOCK_FRAMES];
    float copy[FX_BLOCK_FRAMES];
    for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
        bus[i] = 0.5f * sinf(2.0f * 3.14159265f * 440.0f * (float)i / 44100.0f);
        copy[i] = bus[i];
    }
    fx_track_comp_process(&comp, bus, NULL, FX_BLOCK_FRAMES);
    int bit_identical = 1;
    for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
        if (bus[i] != copy[i]) {
            bit_identical = 0;
            break;
        }
    }
    TEST_ASSERT(bit_identical, "Disabled track compressor leaves audio bit-identical");

    /* 3. Weight when enabled in each mode */
    p.enabled = 1;
    p.sc_source = FX_COMP_SC_NONE;
    p.sc_hpf_hz = 0.0f;
    fx_track_comp_prepare(&comp, &p);
    TEST_ASSERT(fx_track_comp_weight(&comp) == FX_WEIGHT_TRACK_COMP_PEAK, "Track comp peak weight == 33");

    p.sc_hpf_hz = 80.0f;
    fx_track_comp_prepare(&comp, &p);
    TEST_ASSERT(fx_track_comp_weight(&comp) == FX_WEIGHT_TRACK_COMP_HPF, "Track comp HPF weight == 40");

    p.sc_source = FX_COMP_SC_TRIGGER;
    fx_track_comp_prepare(&comp, &p);
    TEST_ASSERT(fx_track_comp_weight(&comp) == 17, "Track comp trigger weight == 17");

    /* 4. Composer app configuration: four active sends, no track
     * compressors, reverb, delay and mix.  The weights are the
     * board-measured numbers. */
    fx_t fx;
    fx_init(&fx);
    for (int t = 0; t < 4; t++) {
        fx.trk_sends[t].send_a = 0.20f;
        fx.trk_sends[t].send_b = (t < 2) ? 0.14f : 0.0f;
    }
    uint32_t typ_cost = fx_active_weight(&fx);
    TEST_ASSERT(typ_cost <= 900, "P2 demo FX weight <= 900 cycles/sample (calibrated S27)");

    return 1;
}

/* ---------------------------------------------------------------- Send C ------ */
static int test_sendc_bus_and_effect(void)
{
    /* Send C is retired; replaced by per-track inserts. */
    return 1;
}

static int test_ducker_note_trigger_and_budget(void)
{
    fx_t fx;
    float bus1[FX_BLOCK_FRAMES], bus2[FX_BLOCK_FRAMES];

    fx_init(&fx);
    fx.reverb.enabled = 0;
    fx.delay.enabled = 0;
    TEST_ASSERT(fx_active_weight(&fx) == 0u,
                "disabled ducker adds 0 weight");

    /* Track 1 ducks from track 0 (kick), depth 0.8, release 100 ms. */
    fx_track_control_init();
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_ON, 1.0f) == 0,
                "duck on set");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_SRC, 0.0f) == 0,
                "duck src set");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_DEPTH, 0.8f) == 0,
                "duck depth set");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_REL, 100.0f) == 0,
                "duck rel set");
    fx_track_audio_sync(&fx);
    TEST_ASSERT(fx_active_weight(&fx) == FX_WEIGHT_TRACK_DUCK,
                "1 ducked track adds 17 cycles/sample");

    /* Offset accuracy: note-on on track 0 at offset 16 leaves samples 0..15 dry. */
    for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
        bus1[i] = 1.0f;
        bus2[i] = 1.0f;
    }
    fx_duck_notify_note_on(&fx, 0u, 16u);
    fx_track_duck_process(&fx.trk_comp[1], bus1, FX_BLOCK_FRAMES);
    fx_track_duck_process(&fx.trk_comp[2], bus2, FX_BLOCK_FRAMES);
    TEST_ASSERT(fabsf(bus1[0] - 1.0f) < 1e-6f && fabsf(bus1[15] - 1.0f) < 1e-6f,
                "ducker stays unity before in-block offset 16");
    TEST_ASSERT(bus1[23] < 0.99f,
                "ducker attenuates after in-block offset 16");
    TEST_ASSERT(fabsf(bus2[23] - 1.0f) < 1e-6f,
                "non-ducked track 2 stays unity");

    /* 16 ducked tracks all triggered by track 0 note-on. */
    for (int t = 0; t < FX_MAX_TRACKS; t++) {
        fx_track_control_set(t, FX_PARAM_TRK_DUCK_ON, 1.0f);
        fx_track_control_set(t, FX_PARAM_TRK_DUCK_SRC, 0.0f);
        fx_track_control_set(t, FX_PARAM_TRK_DUCK_DEPTH, 0.5f);
    }
    fx_track_audio_sync(&fx);
    TEST_ASSERT(fx_active_weight(&fx) == 16u * FX_WEIGHT_TRACK_DUCK,
                "16 ducked tracks add 16 * 17 cycles/sample");
    fx_duck_notify_note_on(&fx, 0u, 0u);
    for (int t = 0; t < FX_MAX_TRACKS; t++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus1[i] = 1.0f;
        fx_track_duck_process(&fx.trk_comp[t], bus1, FX_BLOCK_FRAMES);
        TEST_ASSERT(bus1[31] < 0.99f, "all 16 ducked tracks attenuate");
    }

    /* DUCK mode must honour THRESH (-40 dB) and RATIO (20:1) from the board. */
    fx_track_control_init();
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_ON, 1.0f) == 0,
                "duck on set for thresh/ratio check");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_MODE,
                                     (float)FX_COMP_MODE_DUCK) == 0,
                "duck mode set to DUCK");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_SRC, 0.0f) == 0,
                "duck src set to track 0");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_ATTACK, 1.0f) == 0,
                "duck attack set to 1 ms");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_REL, 200.0f) == 0,
                "duck release set to 200 ms");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_THRESH, -40.0f) == 0,
                "duck thresh set to -40 dB");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_RATIO, 20.0f) == 0,
                "duck ratio set to 20:1");
    fx_track_audio_sync(&fx);
    fx_duck_notify_note_on(&fx, 0u, 0u);
    float min_gain = 1.0f;
    for (int b = 0; b < 16; b++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus1[i] = 1.0f;
        fx_track_duck_process_sc(&fx.trk_comp[1], bus1, NULL, FX_BLOCK_FRAMES);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            if (bus1[i] < min_gain) min_gain = bus1[i];
        }
    }
    TEST_ASSERT(min_gain < 0.03f,
                "DUCK mode with -40 dB / 20:1 attenuates by > 30 dB");

    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_THRESH, 0.0f) == 0,
                "duck thresh set to 0 dB");
    fx_track_audio_sync(&fx);
    fx_duck_notify_note_on(&fx, 0u, 0u);
    for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus1[i] = 1.0f;
    fx_track_duck_process_sc(&fx.trk_comp[1], bus1, NULL, FX_BLOCK_FRAMES);
    TEST_ASSERT(fabsf(bus1[31] - 1.0f) < 1e-4f,
                "DUCK mode with 0 dB thresh produces no attenuation");

    /* COMP mode + SC SRC = TRK must follow external sc, not self-compress. */
    fx_init(&fx);
    fx.reverb.enabled = 0;
    fx.delay.enabled = 0;
    fx_track_control_init();
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_ON, 1.0f) == 0,
                "comp sc on");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_MODE,
                                     (float)FX_COMP_MODE_COMP) == 0,
                "comp mode set");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_SC_SOURCE,
                                     (float)FX_COMP_SC_TRACK) == 0,
                "sc source set to TRK");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_SC_TRACK, 0.0f) == 0,
                "sc track set to 0");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_THRESH, -40.0f) == 0,
                "comp thresh -40 dB");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_RATIO, 20.0f) == 0,
                "comp ratio 20:1");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_ATTACK, 1.0f) == 0,
                "comp attack 1 ms");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_KNEE, 0.0f) == 0,
                "comp hard knee");
    fx_track_audio_sync(&fx);

    float sc_zero[FX_BLOCK_FRAMES];
    float sc_loud[FX_BLOCK_FRAMES];
    for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
        sc_zero[i] = 0.0f;
        sc_loud[i] = 0.8f;
        bus1[i] = 0.5f;
    }
    fx_track_duck_process_sc(&fx.trk_comp[1], bus1, sc_zero, FX_BLOCK_FRAMES);
    TEST_ASSERT(fabsf(bus1[31] - 0.5f) < 1e-4f,
                "COMP + SC TRK with silent sc does not self-compress");

    float sc_min = 1.0f;
    for (int b = 0; b < 16; b++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus1[i] = 0.5f;
        fx_track_duck_process_sc(&fx.trk_comp[1], bus1, sc_loud, FX_BLOCK_FRAMES);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            if (bus1[i] < sc_min) sc_min = bus1[i];
        }
    }
    TEST_ASSERT(sc_min < 0.05f,
                "COMP + SC TRK ducks strongly when external sc is loud");

    return 1;
}

static int test_inserts_and_cpu_guard(void)
{
    fx_t fx;
    float bus[FX_BLOCK_FRAMES];

    fx_init(&fx);
    fx.reverb.enabled = 0;
    fx.delay.enabled = 0;
    fx_track_control_init();

    /* Test each insert type alters non-zero sine input and stays finite. */
    for (int ty = FX_INS_OFF + 1; ty < FX_INS_COUNT; ty++) {
        fx_track_control_init();
        fx_init(&fx);
        fx.reverb.enabled = 0;
        fx.delay.enabled = 0;

        TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)ty) == 0,
                    "set insert type");
        fx_track_audio_sync(&fx);
        TEST_ASSERT(fx_active_weight(&fx) ==
                    (uint32_t)fx_insert_weight(&fx.trk_ins[0]),
                    "active weight includes only active insert");

        int differs = 0;
        for (int blk = 0; blk < 16; blk++) {
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                float s = 0.4f * sinf(2.0f * 3.14159265f * 220.0f *
                                      (float)(blk * FX_BLOCK_FRAMES + i) / 44100.0f);
                bus[i] = s;
            }
            fx_insert_process_track(&fx.trk_ins[0], bus, FX_BLOCK_FRAMES);
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                float orig = 0.4f * sinf(2.0f * 3.14159265f * 220.0f *
                                         (float)(blk * FX_BLOCK_FRAMES + i) / 44100.0f);
                TEST_ASSERT(isfinite(bus[i]), "insert output finite");
                if (fabsf(bus[i] - orig) > 1e-5f) differs = 1;
            }
        }
        TEST_ASSERT(differs, "insert modifies signal");
    }

    /* Input-only check for LIQUID and SHATTER: silence in -> silence out. */
    for (int ty = FX_INS_LIQUID; ty <= FX_INS_SHATTER; ty++) {
        fx_track_control_init();
        fx_init(&fx);
        fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)ty);
        fx_track_audio_sync(&fx);
        for (int blk = 0; blk < 8; blk++) {
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus[i] = 0.0f;
            fx_insert_process_track(&fx.trk_ins[0], bus, FX_BLOCK_FRAMES);
            for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                TEST_ASSERT(fabsf(bus[i]) < 1e-6f,
                            "heavy insert generates no noise on silent input");
            }
        }
    }

    /* SLAP LOW CUT / HIGH CUT / SAT (BUG_HUNT 18): wet-path RMS of a sine. */
    {
        static const struct { float hz, lcut, hcut, sat; } cases[] = {
            { 100.0f, 20.0f, 18000.0f, 0.0f },     /* 0 reference 100 Hz   */
            { 100.0f, 1500.0f, 18000.0f, 0.0f },   /* 1 LOW CUT removes it */
            { 8000.0f, 20.0f, 18000.0f, 0.0f },    /* 2 reference 8 kHz    */
            { 8000.0f, 20.0f, 1200.0f, 0.0f },     /* 3 HIGH CUT removes it*/
            { 300.0f, 20.0f, 18000.0f, 0.0f },     /* 4 reference level    */
            { 300.0f, 20.0f, 18000.0f, 100.0f },   /* 5 SAT lifts the level */
        };
        float rms[6];

        for (int c = 0; c < 6; c++) {
            float acc = 0.0f;

            fx_track_control_init();
            fx_init(&fx);
            fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SLAP);
            fx_track_control_set(0, FX_PARAM_TRK_INS_P1, 10.0f);      /* TIME  */
            fx_track_control_set(0, FX_PARAM_TRK_INS_P2, 0.0f);       /* FDBK  */
            fx_track_control_set(0, FX_PARAM_TRK_INS_P3, 100.0f);     /* MIX   */
            fx_track_control_set(0, FX_PARAM_TRK_INS_P4, 18000.0f);   /* TONE  */
            fx_track_control_set(0, FX_PARAM_TRK_INS_P5, cases[c].lcut);
            fx_track_control_set(0, FX_PARAM_TRK_INS_P6, cases[c].hcut);
            fx_track_control_set(0, FX_PARAM_TRK_INS_P7, cases[c].sat);
            fx_track_audio_sync(&fx);
            for (int blk = 0; blk < 64; blk++) {
                for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                    bus[i] = 0.1f * sinf(2.0f * 3.14159265f * cases[c].hz *
                                         (float)(blk * FX_BLOCK_FRAMES + i) / 44100.0f);
                fx_insert_process_track(&fx.trk_ins[0], bus, FX_BLOCK_FRAMES);
                if (blk >= 32)
                    for (int i = 0; i < FX_BLOCK_FRAMES; i++) acc += bus[i] * bus[i];
            }
            rms[c] = sqrtf(acc / (32.0f * FX_BLOCK_FRAMES));
        }
        TEST_ASSERT(rms[0] > 0.01f && rms[1] < 0.3f * rms[0], "SLAP LOW CUT removes the lows");
        TEST_ASSERT(rms[2] > 0.01f && rms[3] < 0.3f * rms[2], "SLAP HIGH CUT removes the highs");
        TEST_ASSERT(fabsf(rms[5] - rms[4]) > 0.1f * rms[4], "SLAP SAT changes the wet path");
    }

    /* RESONATOR CHORD / BRIGHT (BUG_HUNT 18): they change the sound, stay stable. */
    {
        float peak[3], rms[3];
        static const struct { float chord, bright; } rc[3] = { {0.0f, 50.0f}, {3.0f, 50.0f}, {0.0f, 100.0f} };

        for (int c = 0; c < 3; c++) {
            float acc = 0.0f, pk = 0.0f;

            fx_track_control_init();
            fx_init(&fx);
            fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_RESO);
            fx_track_control_set(0, FX_PARAM_TRK_INS_P1, 220.0f);
            fx_track_control_set(0, FX_PARAM_TRK_INS_P2, 90.0f);
            fx_track_control_set(0, FX_PARAM_TRK_INS_P3, 100.0f);
            fx_track_control_set(0, FX_PARAM_TRK_INS_P4, 20.0f);
            fx_track_control_set(0, FX_PARAM_TRK_INS_P6, rc[c].chord);
            fx_track_control_set(0, FX_PARAM_TRK_INS_P7, rc[c].bright);
            fx_track_audio_sync(&fx);
            for (int blk = 0; blk < 200; blk++) {
                for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                    bus[i] = (blk == 0 && i < 4) ? 0.5f : 0.0f;
                fx_insert_process_track(&fx.trk_ins[0], bus, FX_BLOCK_FRAMES);
                for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                    acc += bus[i] * bus[i];
                    if (fabsf(bus[i]) > pk) pk = fabsf(bus[i]);
                    TEST_ASSERT(isfinite(bus[i]), "RESONATOR output finite");
                }
            }
            peak[c] = pk;
            rms[c] = sqrtf(acc / (200.0f * FX_BLOCK_FRAMES));
        }
        TEST_ASSERT(rms[0] > 1e-4f && peak[1] < 2.0f && peak[2] < 2.0f, "RESONATOR stable with chord and bright");
        TEST_ASSERT(fabsf(rms[1] - rms[0]) > 0.02f * rms[0], "RESONATOR CHORD changes the sound");
        TEST_ASSERT(fabsf(rms[2] - rms[0]) > 0.02f * rms[0], "RESONATOR BRIGHT changes the sound");
    }

    /* LIQUID and SHATTER board knobs reach the DSP (BUG_HUNT 18): each one
     * changes the rendered output of the same noise burst. */
    {
        struct knob { int type; int idx; float a, b; const char *name; };
        static const struct knob k[] = {
            { FX_INS_LIQUID, 7, 0.0f, 3.0f, "LIQUID SCALE" },
            { FX_INS_LIQUID, 8, 0.0f, 2.0f, "LIQUID CHORD" },
            { FX_INS_LIQUID, 9, 20.0f, 300.0f, "LIQUID GRAIN SZ" },
            { FX_INS_LIQUID, 1, 10.0f, 90.0f, "LIQUID RES CLD" },
            { FX_INS_LIQUID, 10, 0.0f, 100.0f, "LIQUID DAMPING" },
            { FX_INS_LIQUID, 11, 0.0f, 1.0f, "LIQUID FREEZE" },
            { FX_INS_SHATTER, 9, 0.0f, 2.0f, "SHATTER MATERIAL" },
            { FX_INS_SHATTER, 10, 0.0f, 3.0f, "SHATTER PRESET" },
            { FX_INS_SHATTER, 11, 0.0f, 3.0f, "SHATTER SCALE" },
        };

        for (unsigned ki = 0; ki < sizeof k / sizeof k[0]; ki++) {
            double sum[2];

            for (int v = 0; v < 2; v++) {
                uint32_t rng = 12345u;
                double acc = 0.0;

                fx_track_control_init();
                fx_init(&fx);
                fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)k[ki].type);
                fx_track_control_set(0, FX_PARAM_TRK_INS_P3, 100.0f);          /* MIX */
                if (k[ki].type == FX_INS_LIQUID)
                    fx_track_control_set(0, FX_PARAM_TRK_INS_P5, 1.0f);        /* PITCH LK on */
                if (k[ki].type == FX_INS_LIQUID && k[ki].idx != 8)
                    fx_track_control_set(0, FX_PARAM_TRK_INS_P9, 0.0f);        /* CHORD off: SCALE rules */
                fx_track_control_set(0, FX_PARAM_TRK_INS_P1 + k[ki].idx,
                                     v ? k[ki].b : k[ki].a);
                fx_track_audio_sync(&fx);
                for (int blk = 0; blk < 300; blk++) {
                    for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
                        rng = rng * 1664525u + 1013904223u;
                        bus[i] = (blk < 100 && (blk % 20) < 3)
                            ? ((float)(rng >> 9) * (1.0f / 4194304.0f) - 1.0f) * 0.4f
                            : 0.0f;
                    }
                    fx_insert_process_track(&fx.trk_ins[0], bus, FX_BLOCK_FRAMES);
                    for (int i = 0; i < FX_BLOCK_FRAMES; i++)
                        acc += (double)(bus[i] * bus[i]) * (double)((blk * 7 + i) % 13 + 1);
                }
                sum[v] = acc;
            }
            TEST_ASSERT(sum[1] != sum[0] && !isnan(sum[0]) && !isnan(sum[1]),
                        k[ki].name);
        }
    }

    /* Max 2 heavy instances (LIQUID + SHATTER combined). */
    fx_track_control_init();
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_LIQUID) == 0,
                "1st heavy (LIQUID) allowed");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SHATTER) == 0,
                "2nd heavy (SHATTER) allowed");
    TEST_ASSERT(fx_track_insert_heavy_count() == 2, "heavy count == 2");
    TEST_ASSERT(fx_track_can_set_insert(2, FX_INS_LIQUID) == 0,
                "3rd heavy refused by can_set");
    TEST_ASSERT(fx_track_control_set(2, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_LIQUID) == -1,
                "3rd heavy returns -1");
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_OVERDRIVE) == 0,
                "switching track 0 to OVERDRIVE frees heavy slot");
    TEST_ASSERT(fx_track_insert_heavy_count() == 1, "heavy count == 1");
    TEST_ASSERT(fx_track_control_set(2, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_LIQUID) == 0,
                "now track 2 can take LIQUID");
    {
        int used = 0, cap = 0;
        TEST_ASSERT(fx_track_insert_pool_info(FX_INS_LIQUID, &used, &cap) == 1 &&
                    used == 2 && cap == FX_INS_HEAVY_MAX,
                    "heavy pool info reports 2/2");
        TEST_ASSERT(fx_track_insert_pool_info(FX_INS_OVERDRIVE, &used, &cap) == 0,
                    "OVERDRIVE is not pool-limited");
    }

    /* SLAP pool limit: max FX_INS_SLAP_POOL_SLOTS (4). */
    fx_track_control_init();
    for (int t = 0; t < FX_INS_SLAP_POOL_SLOTS; t++) {
        TEST_ASSERT(fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SLAP) == 0,
                    "SLAP within pool allowed");
    }
    {
        int used = 0, cap = 0;
        TEST_ASSERT(fx_track_insert_pool_info(FX_INS_SLAP, &used, &cap) == 1 &&
                    used == 4 && cap == 4,
                    "SLAP pool info reports 4/4");
    }
    TEST_ASSERT(fx_track_can_set_insert(4, FX_INS_SLAP) == 0,
                "5th SLAP refused by can_set");
    TEST_ASSERT(fx_track_control_set(4, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SLAP) == -1,
                "5th SLAP returns -1");
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SLAP) == 0,
                "re-setting SLAP on track already holding SLAP succeeds");
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_OFF) == 0,
                "freeing SLAP slot");
    TEST_ASSERT(fx_track_control_set(4, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SLAP) == 0,
                "now 5th track can take SLAP");

    /* RESO pool limit: max FX_INS_RESO_POOL_SLOTS (8). */
    fx_track_control_init();
    for (int t = 0; t < FX_INS_RESO_POOL_SLOTS; t++) {
        TEST_ASSERT(fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_RESO) == 0,
                    "RESO within pool allowed");
    }
    {
        int used = 0, cap = 0;
        TEST_ASSERT(fx_track_insert_pool_info(FX_INS_RESO, &used, &cap) == 1 &&
                    used == 8 && cap == 8,
                    "RESO pool info reports 8/8");
    }
    TEST_ASSERT(fx_track_can_set_insert(8, FX_INS_RESO) == 0,
                "9th RESO refused by can_set");
    TEST_ASSERT(fx_track_control_set(8, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_RESO) == -1,
                "9th RESO returns -1");
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_OFF) == 0,
                "freeing RESO slot");
    TEST_ASSERT(fx_track_control_set(8, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_RESO) == 0,
                "now 9th track can take RESO");

    /* CPU guard test: 14 tracks cheap inserts + 2 heavy inserts. */
    fx_track_control_init();
    fx_init(&fx);
    fx.reverb.enabled = 1;
    fx.delay.enabled = 1;
    static const int cheap[5] = {
        FX_INS_OVERDRIVE, FX_INS_WAVEFOLD, FX_INS_BITCRUSH, FX_INS_RINGMOD,
        FX_INS_RECTIFIER
    };
    for (int t = 0; t < 14; t++) {
        int ty = cheap[t % 5];
        TEST_ASSERT(fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE, (float)ty) == 0,
                    "cheap insert set on 14 tracks");
    }
    TEST_ASSERT(fx_track_control_set(14, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_LIQUID) == 0,
                "heavy 1 set");
    TEST_ASSERT(fx_track_control_set(15, FX_PARAM_TRK_INS_TYPE, (float)FX_INS_SHATTER) == 0,
                "heavy 2 set");
    fx_track_audio_sync(&fx);
    uint32_t w = fx_active_weight(&fx);
    TEST_ASSERT(w > 1000u && w < 2857u,
                "16 tracks of inserts + 2 heavy + master fits within 2857 cycle budget");

    return 1;
}
static void generate_demo_wavs(void)
{
    /* Generate 3 demo pairs (dry and wet) into build/reports/fx/:
     * 1. drum_dry.wav / drum_wet.wav: drum beat with sidechained pad
     * 2. reverb_dry.wav / reverb_wet.wav: synth chords with plate reverb
     * 3. delay_dry.wav / delay_wet.wav: synth lead with ping-pong delay
     */
    uint32_t sr = 44100;
    uint32_t duration_s = 4;
    uint32_t total_frames = duration_s * sr;

    float *dry_l = calloc(total_frames, sizeof(float));
    float *dry_r = calloc(total_frames, sizeof(float));
    float *wet_l = calloc(total_frames, sizeof(float));
    float *wet_r = calloc(total_frames, sizeof(float));

    /* --- Demo 1: Sidechained Pad (ducked by kick) --- */
    fx_t fx;
    fx_init(&fx);
    fx_comp_params_t cp;
    fx_comp_params_default(&cp);
    cp.enabled = 1;
    cp.threshold_db = -18.0f;
    cp.ratio = 6.0f;
    cp.knee_db = 0.0f;
    cp.attack_ms = 1.0f;
    cp.release_ms = 150.0f;
    cp.sc_source = FX_COMP_SC_TRACK;
    cp.sc_track_idx = 0; /* Kick on track 0 ducks pad on track 1 */
    fx_track_comp_prepare(&fx.trk_comp[1], &cp);

    for (uint32_t f = 0; f < total_frames; f += FX_BLOCK_FRAMES) {
        float kick_bus[FX_BLOCK_FRAMES] = {0};
        float pad_bus[FX_BLOCK_FRAMES]  = {0};

        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            uint32_t frame = f + i;
            /* 4-on-the-floor kick at 120 bpm (every 22050 frames) */
            uint32_t beat_phase = frame % 22050;
            if (beat_phase < 2000) {
                float env = expf(-(float)beat_phase / 500.0f);
                float f_kick = 120.0f * env + 45.0f;
                kick_bus[i] = 0.8f * env * sinf(2.0f * 3.14159265f * f_kick * (float)beat_phase / 44100.0f);
            }
            /* Lush pad chord (C minor: C, Eb, G) */
            float t = (float)frame / 44100.0f;
            float pad = 0.15f * (sinf(2.0f * 3.14159265f * 261.63f * t)
                               + sinf(2.0f * 3.14159265f * 311.13f * t)
                               + sinf(2.0f * 3.14159265f * 392.00f * t));
            pad_bus[i] = pad;

            /* Dry is pad on its own */
            dry_l[frame] = pad;
            dry_r[frame] = pad;
        }

        /* Process pad with track sidechain from kick */
        fx_track_comp_process(&fx.trk_comp[1], pad_bus, kick_bus, FX_BLOCK_FRAMES);

        /* Wet is ducked pad on its own */
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            wet_l[f + i] = pad_bus[i];
            wet_r[f + i] = pad_bus[i];
        }
    }

    wav_writer_t w;
    wav_open(&w, "build/reports/fx/sidechain_dry.wav", sr);
    wav_write(&w, dry_l, dry_r, total_frames);
    wav_close(&w);

    wav_open(&w, "build/reports/fx/sidechain_wet.wav", sr);
    wav_write(&w, wet_l, wet_r, total_frames);
    wav_close(&w);

    /* --- Demo 2: Reverb on Synth Plucks --- */
    fx_reverb_t rev;
    fx_reverb_params_t rp;
    fx_reverb_params_default(&rp);
    rp.decay_s = 2.5f;
    rp.damping_hz = 5000.0f;
    rp.mix = 0.4f;
    fx_reverb_init(&rev);
    fx_reverb_prepare(&rev, &rp);

    for (uint32_t f = 0; f < total_frames; f++) {
        float s = 0.0f;
        uint32_t step = f % 11025; /* 8th notes at 120 bpm */
        if (step < 2000) {
            float env = expf(-(float)step / 400.0f);
            float freq = ((f / 11025) % 4 == 0) ? 440.0f : (((f / 11025) % 4 == 1) ? 523.25f : 659.25f);
            s = 0.4f * env * sinf(2.0f * 3.14159265f * freq * (float)step / 44100.0f);
        }
        dry_l[f] = s;
        dry_r[f] = s;
    }

    for (uint32_t f = 0; f < total_frames; f += FX_BLOCK_FRAMES) {
        fx_reverb_process(&rev, &dry_l[f], &dry_r[f], &wet_l[f], &wet_r[f], FX_BLOCK_FRAMES);
    }

    wav_open(&w, "build/reports/fx/reverb_dry.wav", sr);
    wav_write(&w, dry_l, dry_r, total_frames);
    wav_close(&w);

    wav_open(&w, "build/reports/fx/reverb_wet.wav", sr);
    wav_write(&w, wet_l, wet_r, total_frames);
    wav_close(&w);

    /* --- Demo 3: Delay on Synth Arp --- */
    fx_delay_t del;
    fx_delay_params_t dp;
    fx_delay_params_default(&dp);
    dp.bpm = 120.0f;
    dp.sync_div = FX_DELAY_SYNC_1_8D; /* Dotted 8th note delay */
    dp.feedback = 0.5f;
    dp.mix = 0.35f;
    dp.wow_depth = 0.15f;
    fx_delay_init(&del);
    fx_delay_prepare(&del, &dp);

    for (uint32_t f = 0; f < total_frames; f++) {
        float s = 0.0f;
        uint32_t step = f % 5512; /* 16th notes */
        if (step < 1500) {
            float env = expf(-(float)step / 300.0f);
            float freq = 330.0f * (1.0f + 0.25f * (float)((f / 5512) % 4));
            s = 0.35f * env * sinf(2.0f * 3.14159265f * freq * (float)step / 44100.0f);
        }
        dry_l[f] = s;
        dry_r[f] = s;
    }

    for (uint32_t f = 0; f < total_frames; f += FX_BLOCK_FRAMES) {
        fx_delay_process(&del, &dry_l[f], &dry_r[f], &wet_l[f], &wet_r[f], FX_BLOCK_FRAMES);
    }

    wav_open(&w, "build/reports/fx/delay_dry.wav", sr);
    wav_write(&w, dry_l, dry_r, total_frames);
    wav_close(&w);

    wav_open(&w, "build/reports/fx/delay_wet.wav", sr);
    wav_write(&w, wet_l, wet_r, total_frames);
    wav_close(&w);

    free(dry_l);
    free(dry_r);
    free(wet_l);
    free(wet_r);

    printf("Generated demo WAVs in build/reports/fx/\n");
}

static int test_liquid_slots_keep_history(void)
{
    int16_t *h0;
    int16_t *h1;

    {
        float liq_p[FX_INS_PARAM_MAX] = { 50.0f, 40.0f, 50.0f, 60.0f, 0.0f };

        fx_insert_control_init();
        fx_insert_control_prepare_track(0, FX_INS_LIQUID, liq_p,
                                        FX_INS_PARAM_MAX, 0);
    }
    h0 = fx_insert_test_liquid_hist(0);
    TEST_ASSERT(h0 != NULL, "liquid slot 0 history");
    for (int i = 0; i < 128; i++) h0[i] = (int16_t)(1000 + i);

    {
        float liq_p[FX_INS_PARAM_MAX] = { 50.0f, 40.0f, 50.0f, 60.0f, 0.0f };

        fx_insert_control_prepare_track(1, FX_INS_LIQUID, liq_p,
                                        FX_INS_PARAM_MAX, 0);
    }
    h1 = fx_insert_test_liquid_hist(1);
    TEST_ASSERT(h1 != NULL && h1 != h0,
                "liquid slots use different histories");
    for (int i = 0; i < 128; i++)
        TEST_ASSERT(h0[i] == (int16_t)(1000 + i),
                    "a second liquid slot does not wipe the first history");
    return 1;
}

static int test_tanh_lut(void)
{
    float prev = -2.0f;

    for (int i = 0; i <= 64; i++) {
        float x = (float)i / 16.0f;
        float y = fx_insert_tanh_ref(x);
        float ref = tanhf(x);
        float d = y - ref;

        if (d < 0.0f) d = -d;
        TEST_ASSERT(y > prev, "tanh LUT is monotonic");
        TEST_ASSERT(d < 1.0e-4f, "tanh LUT matches tanh");
        prev = y;
    }
    TEST_ASSERT(fx_insert_tanh_ref(-1.5f) == -fx_insert_tanh_ref(1.5f),
                "tanh LUT is odd");
    return 1;
}

static int test_liquid_to_shatter_switch(void)
{
    fx_t global;
    float bus[32];
    int audible = 0;

    fx_init(&global);
    fx_track_control_init();
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE,
                                     (float)FX_INS_LIQUID) == 0,
                "switch starts on liquid");
    fx_track_audio_sync(&global);
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE,
                                     (float)FX_INS_SHATTER) == 0,
                "switch changes to shatter");
    fx_track_audio_sync(&global);
    TEST_ASSERT(global.trk_ins[0].type == FX_INS_SHATTER,
                "audio track runs shatter after the switch");
    TEST_ASSERT(global.trk_ins[0].pool_slot >= 0,
                "switched shatter has a pool slot");
    for (int blk = 0; blk < 12; blk++) {
        for (int i = 0; i < 32; i++)
            bus[i] = (blk == 0 && i == 0) ? 1.0f : 0.3f *
                     sinf((float)(i + blk * 32) * 0.12f);
        fx_insert_process_track(&global.trk_ins[0], bus, 32);
        for (int i = 0; i < 32; i++) {
            TEST_ASSERT(bus[i] == bus[i], "switched shatter output finite");
            if (bus[i] > 1.0e-5f || bus[i] < -1.0e-5f) audible = 1;
        }
    }
    TEST_ASSERT(audible, "switched shatter is not silent");
    return 1;
}

static int test_track_values_apply_is_differential(void)
{
    float block[FX_MAX_TRACKS * FX_PARAM_TRK_COUNT];
    int16_t *h0;
    int16_t *h1;
    uint32_t calls;

    fx_global_init();
    fx_track_control_init();
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE,
                                     (float)FX_INS_LIQUID) == 0,
                "track0 liquid");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_INS_TYPE,
                                     (float)FX_INS_LIQUID) == 0,
                "track1 liquid");
    h0 = fx_insert_test_liquid_hist(0);
    h1 = fx_insert_test_liquid_hist(1);
    TEST_ASSERT(h0 && h1 && h0 != h1, "two liquid histories");
    for (int i = 0; i < 64; i++) {
        h0[i] = (int16_t)(2000 + i);
        h1[i] = (int16_t)(3000 + i);
    }
    memcpy(block, fx_track_values(), sizeof block);

    fx_track_control_reset_count();
    TEST_ASSERT(fx_track_values_apply(block,
                                      FX_MAX_TRACKS * FX_PARAM_TRK_COUNT) == 0,
                "identical block applies");
    calls = fx_track_control_set_count();
    TEST_ASSERT(calls == 0,
                "identical block writes no track-FX value");
    for (int i = 0; i < 64; i++) {
        TEST_ASSERT(h0[i] == (int16_t)(2000 + i),
                    "track0 history untouched");
        TEST_ASSERT(h1[i] == (int16_t)(3000 + i),
                    "track1 history untouched");
    }

    block[FX_PARAM_TRK_INS_P1] += 1.0f;
    fx_track_control_reset_count();
    TEST_ASSERT(fx_track_values_apply(block,
                                      FX_MAX_TRACKS * FX_PARAM_TRK_COUNT) == 0,
                "one-value block applies");
    TEST_ASSERT(fx_track_control_set_count() == 1,
                "only the changed value is written");
    for (int i = 0; i < 64; i++)
        TEST_ASSERT(h1[i] == (int16_t)(3000 + i),
                    "track1 history untouched by track0 edit");
    return 1;
}

static int test_track_values_roundtrip(void)
{
    float copy[FX_MAX_TRACKS * FX_PARAM_TRK_COUNT];
    const float *v;

    fx_global_init();
    fx_track_control_init();
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_INS_TYPE,
                                     (float)FX_INS_LIQUID) == 0,
                "set liquid insert");
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_INS_P1, 12.0f) == 0,
                "set liquid p1");
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_DUCK_ON, 1.0f) == 0,
                "set duck on");
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_DUCK_SRC, 3.0f) == 0,
                "set duck source");
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_DUCK_DEPTH, 0.7f) == 0,
                "set duck depth");
    TEST_ASSERT(fx_track_control_set(0, FX_PARAM_TRK_DUCK_REL, 180.0f) == 0,
                "set duck release");
    v = fx_track_values();
    TEST_ASSERT(v != NULL, "track values exported");
    memcpy(copy, v, sizeof copy);

    fx_track_control_init();
    TEST_ASSERT(fx_track_control_get(0, FX_PARAM_TRK_INS_TYPE) ==
                (float)FX_INS_OFF, "init clears the insert");
    TEST_ASSERT(fx_track_values_apply(copy,
                                      FX_MAX_TRACKS * FX_PARAM_TRK_COUNT) == 0,
                "track values apply");
    TEST_ASSERT(fx_track_control_get(0, FX_PARAM_TRK_INS_TYPE) ==
                (float)FX_INS_LIQUID, "insert type round-trips");
    TEST_ASSERT(fx_track_control_get(0, FX_PARAM_TRK_INS_P1) == 12.0f,
                "insert p1 round-trips");
    TEST_ASSERT(fx_track_control_get(0, FX_PARAM_TRK_DUCK_ON) == 1.0f,
                "duck on round-trips");
    TEST_ASSERT(fx_track_control_get(0, FX_PARAM_TRK_DUCK_SRC) == 3.0f,
                "duck source round-trips");
    TEST_ASSERT(fx_track_control_get(0, FX_PARAM_TRK_DUCK_DEPTH) == 0.7f,
                "duck depth round-trips");
    TEST_ASSERT(fx_track_control_get(0, FX_PARAM_TRK_DUCK_REL) == 180.0f,
                "duck release round-trips");

    /* Explicit DUCK_DEPTH must survive round-trip even with non-default THRESH. */
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_THRESH, -36.0f) == 0,
                "set non-default duck thresh");
    TEST_ASSERT(fx_track_control_set(1, FX_PARAM_TRK_DUCK_DEPTH, 0.42f) == 0,
                "set explicit duck depth after thresh");
    v = fx_track_values();
    memcpy(copy, v, sizeof copy);
    fx_track_control_init();
    TEST_ASSERT(fx_track_values_apply(copy,
                                      FX_MAX_TRACKS * FX_PARAM_TRK_COUNT) == 0,
                "track values apply with explicit depth");
    TEST_ASSERT(fx_track_control_get(1, FX_PARAM_TRK_DUCK_THRESH) == -36.0f,
                "non-default duck thresh round-trips");
    TEST_ASSERT(fabsf(fx_track_control_get(1, FX_PARAM_TRK_DUCK_DEPTH) - 0.42f) < 1e-6f,
                "explicit duck depth preserved across apply");
    return 1;
}

/* Regression for fx-1: Tail Mode CUT must not flush live delay lines mid-fade
 * or let active reverb/delay re-dirty already-flushed memory after fade hits 0. */
static int test_tail_cut_no_midfade_click_or_redirty(void)
{
    static fx_t fx;
    static fx_lines_t lines;
    fx_delay_params_t dp;
    fx_reverb_params_t rp;
    float l[FX_BLOCK_FRAMES], r[FX_BLOCK_FRAMES];

    fx_init(&fx);
    fx_attach_lines(&fx, &lines);
    fx_reverb_params_default(&rp);
    rp.mix = 1.0f;
    fx_reverb_prepare(&fx.reverb, &rp);
    fx_delay_params_default(&dp);
    dp.mix = 1.0f;
    dp.feedback = 0.75f;
    dp.time_ms = 50.0f;
    dp.sync_div = FX_DELAY_SYNC_FREE;
    fx_delay_prepare(&fx.delay, &dp);

    /* Drive past wrap so delay wr_pos lands in [200..400] (both inside the
     * first 16 KB flush chunk and behind flush_pos on subsequent blocks). */
    fx.delay.wr_pos = FX_DELAY_MAX_FRAMES - 60u * FX_BLOCK_FRAMES;
    for (int blk = 0; blk < 68; blk++) {
        fx_block_start(&fx);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            float s = 0.5f * sinf(6.2831853f * (float)(blk * FX_BLOCK_FRAMES + i) / 100.0f);
            fx.send_a_l[i] = fx.send_a_r[i] = s;
            fx.send_b_l[i] = fx.send_b_r[i] = s;
            l[i] = r[i] = 0.0f;
        }
        fx.sends_dirty = 3u;
        fx_master_process(&fx, l, r, FX_BLOCK_FRAMES);
    }
    TEST_ASSERT(fx.delay.wr_pos < 4096u, "delay wr_pos positioned inside first flush chunk");

    /* Arm rev_duck state to confirm reset_state() clears it cleanly. */
    fx.rev_duck.on = 1u;
    fx.rev_duck.trig = 1u;
    fx.rev_duck.env = 0.8f;
    fx.rev_duck.gain = 0.2f;

    float prev_l = l[FX_BLOCK_FRAMES - 1];
    float max_step = 0.0f;
    fx_tail_request(&fx.tail, 220u);
    for (int blk = 0; blk < 64; blk++) {
        fx_block_start(&fx);
        memset(l, 0, sizeof l);
        memset(r, 0, sizeof r);
        fx_master_process(&fx, l, r, FX_BLOCK_FRAMES);
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) {
            float d = fabsf(l[i] - prev_l);
            if (d > max_step) max_step = d;
            prev_l = l[i];
        }
    }
    TEST_ASSERT(!fx_tail_active(&fx.tail), "tail cut completed");
    TEST_ASSERT(max_step < 0.08f, "no mid-fade click from zeroing live delay buffer");

    /* Every single byte of delay lines, reverb lines, and reverb tank must be 0. */
    uint32_t dirty = 0u;
    for (size_t i = 0; i < FX_DELAY_MAX_FRAMES; i++)
        if (fx.delay.lines->buf[i] != 0u) dirty++;
    const uint8_t *rp_bytes = (const uint8_t *)fx.reverb.lines;
    for (size_t i = 0; i < sizeof(*fx.reverb.lines); i++)
        if (rp_bytes[i] != 0u) dirty++;
    const uint8_t *tk_bytes = (const uint8_t *)fx.reverb.tk;
    for (size_t i = 0; i < sizeof(*fx.reverb.tk); i++)
        if (tk_bytes[i] != 0u) dirty++;
    TEST_ASSERT(dirty == 0u, "all delay/reverb buffers strictly zero after CUT");
    TEST_ASSERT(fx.delay.prev_l == 0.0f && fx.delay.prev_r == 0.0f,
                "delay half-rate prev_l/prev_r cleared by reset_state");
    TEST_ASSERT(fx.rev_duck.trig == 0u && fx.rev_duck.env == 0.0f &&
                fx.rev_duck.gain == 1.0f,
                "rev_duck runtime state cleared by reset_state");
    return 1;
}

/* Regression for fx-15: rev_duck defaults, shadow sync, stale trig clear, NaN scrubbing. */
static int test_rev_duck_defaults_and_shadow_sync(void)
{
    fx_t fx;
    const float *defs = fx_global_default_values();
    float vals[FX_PARAM_GLOB_COUNT];
    float l[FX_BLOCK_FRAMES], r[FX_BLOCK_FRAMES];

    TEST_ASSERT(defs[FX_PARAM_GLOB_REV_DUCK_DEPTH] == 80.0f,
                "rev_duck depth defaults to 80%");
    TEST_ASSERT(defs[FX_PARAM_GLOB_REV_DUCK_REL] == 220.0f,
                "rev_duck release defaults to 220 ms");

    fx_global_init();
    fx_init(&fx);
    TEST_ASSERT(fx_global_control_set(FX_PARAM_GLOB_REV_DUCK_ON, 1.0f, 120.0f) == 0,
                "enable rev_duck via control");
    TEST_ASSERT(fx_global_control_set(FX_PARAM_GLOB_REV_DUCK_TRACK, 2.0f, 120.0f) == 0,
                "set rev_duck key track 2");
    TEST_ASSERT(fx_global_control_set(FX_PARAM_GLOB_REV_DUCK_REL, 220.0f, 120.0f) == 0,
                "set rev_duck release 220 ms");
    fx_global_audio_sync(&fx);
    TEST_ASSERT(fx.rev_duck.on == 1u && fx.rev_duck.key == 2u &&
                fabsf(fx.rev_duck.depth - 0.8f) < 1e-5f,
                "rev_duck shadow sync propagates prepared params");

    /* Check 220 ms 1/e decay rate matches FX_BLOCK_FRAMES. */
    float env = 1.0f;
    uint32_t blks_220ms = (uint32_t)((0.220f * FX_SAMPLE_RATE) / FX_BLOCK_FRAMES + 0.5f);
    for (uint32_t b = 0; b < blks_220ms; b++) env *= fx.rev_duck.rel_coef;
    TEST_ASSERT(fabsf(env - 0.367879f) < 0.02f,
                "rev_duck rel_coef decays to 1/e in 220 ms for FX_BLOCK_FRAMES");

    /* Trigger while reverb is asleep must be cleared, not latched stale. */
    fx.rev_awake = 0u;
    fx_duck_notify_note_on(&fx, 2u, 0u);
    TEST_ASSERT(fx.rev_duck.trig == 1u, "note-on armed rev_duck.trig");
    fx_block_start(&fx);
    memset(l, 0, sizeof l);
    memset(r, 0, sizeof r);
    fx_master_process(&fx, l, r, FX_BLOCK_FRAMES);
    TEST_ASSERT(fx.rev_duck.trig == 0u && fx.rev_duck.env == 0.0f,
                "stale rev_duck.trig cleared while reverb is asleep");

    /* NaN and out-of-range values are scrubbed by fx_global_control_set_values. */
    memcpy(vals, defs, sizeof vals);
    vals[FX_PARAM_GLOB_REV_MIX] = NAN;
    vals[FX_PARAM_GLOB_DEL_FEEDBACK] = 999.0f;
    TEST_ASSERT(fx_global_control_set_values(vals, FX_PARAM_GLOB_COUNT, 120.0f) == 0,
                "set_values accepts and scrubs dirty array");
    TEST_ASSERT(fx_global_values()[FX_PARAM_GLOB_REV_MIX] == defs[FX_PARAM_GLOB_REV_MIX],
                "NaN global value replaced with default");
    TEST_ASSERT(fx_global_values()[FX_PARAM_GLOB_DEL_FEEDBACK] <= 110.0f,
                "out-of-range global value clamped");
    return 1;
}

/* Regression for fx-8: two-pass fx_track_values_apply() releases old tracks
 * before allocating new ones so pooled/heavy inserts moved to lower track
 * indices never hit false FX_INS_POOL_FULL. */
static int test_track_values_apply_pool_reassignment(void)
{
    float proj_b[FX_MAX_TRACKS * FX_PARAM_TRK_COUNT];

    fx_track_control_init();
    /* Project A: 4 SLAP on tracks 4..7, 2 LIQUID on tracks 14..15. */
    for (int t = 4; t < 8; t++)
        TEST_ASSERT(fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE,
                                         (float)FX_INS_SLAP) == 0,
                    "proj A slap alloc");
    TEST_ASSERT(fx_track_control_set(14, FX_PARAM_TRK_INS_TYPE,
                                     (float)FX_INS_LIQUID) == 0,
                "proj A liquid 14");
    TEST_ASSERT(fx_track_control_set(15, FX_PARAM_TRK_INS_TYPE,
                                     (float)FX_INS_SHATTER) == 0,
                "proj A shatter 15");

    /* Build Project B: 4 SLAP on tracks 0..3, 2 heavy on tracks 8..9. */
    memcpy(proj_b, fx_track_values(), sizeof proj_b);
    for (int t = 0; t < FX_MAX_TRACKS; t++)
        proj_b[t * FX_PARAM_TRK_COUNT + FX_PARAM_TRK_INS_TYPE] = (float)FX_INS_OFF;
    for (int t = 0; t < 4; t++)
        proj_b[t * FX_PARAM_TRK_COUNT + FX_PARAM_TRK_INS_TYPE] = (float)FX_INS_SLAP;
    proj_b[8 * FX_PARAM_TRK_COUNT + FX_PARAM_TRK_INS_TYPE] = (float)FX_INS_LIQUID;
    proj_b[9 * FX_PARAM_TRK_COUNT + FX_PARAM_TRK_INS_TYPE] = (float)FX_INS_SHATTER;

    TEST_ASSERT(fx_track_values_apply(proj_b, FX_MAX_TRACKS * FX_PARAM_TRK_COUNT) == 0,
                "two-pass apply succeeds");
    for (int t = 0; t < 4; t++)
        TEST_ASSERT(fx_track_control_get(t, FX_PARAM_TRK_INS_TYPE) == (float)FX_INS_SLAP,
                    "proj B slap assigned on lower tracks 0..3");
    TEST_ASSERT(fx_track_control_get(8, FX_PARAM_TRK_INS_TYPE) == (float)FX_INS_LIQUID &&
                fx_track_control_get(9, FX_PARAM_TRK_INS_TYPE) == (float)FX_INS_SHATTER,
                "proj B heavy inserts assigned on lower tracks 8..9");
    return 1;
}

/* Regression for fx-17: comp hold_rem preserved across copy_prepared,
 * DUCK mode honors hold_ms and threshold_mod_db, disable clears stale state. */
static int test_comp_hold_and_duck_mod(void)
{
    fx_track_comp_t live, shadow;
    fx_comp_params_t p;
    float bus[FX_BLOCK_FRAMES];

    fx_track_comp_init(&live);
    fx_track_comp_init(&shadow);
    fx_comp_params_default(&p);
    p.enabled = 1;
    p.mode = FX_COMP_MODE_COMP;
    p.hold_ms = 50.0f;
    fx_track_comp_prepare(&live, &p);
    live.hold_rem = 123;
    fx_track_comp_prepare(&shadow, &p);
    fx_track_comp_copy_prepared(&live, &shadow);
    TEST_ASSERT(live.hold_rem == 123, "copy_prepared preserves live hold_rem");

    /* Shrinking hold_ctr clamps hold_rem cleanly. */
    p.hold_ms = 1.0f;
    fx_track_comp_prepare(&shadow, &p);
    fx_track_comp_copy_prepared(&live, &shadow);
    TEST_ASSERT(live.hold_rem == shadow.hold_ctr, "hold_rem clamped to smaller hold_ctr");

    /* Disable clears stale trigger & sidechain states. */
    live.sc_hpf.s = 0.5f;
    live.trigger_state = 2;
    live.trigger_env = 0.7f;
    p.enabled = 0;
    fx_track_comp_prepare(&shadow, &p);
    fx_track_comp_copy_prepared(&live, &shadow);
    TEST_ASSERT(live.sc_hpf.s == 0.0f && live.hold_rem == 0 &&
                live.trigger_state == 0 && live.trigger_env == 0.0f,
                "disable clears stale comp/trigger runtime state");

    /* DUCK mode honors hold_ms before releasing. */
    fx_comp_params_default(&p);
    p.enabled = 1;
    p.mode = FX_COMP_MODE_DUCK;
    p.sc_source = FX_COMP_SC_TRIGGER;
    p.threshold_db = -24.0f;
    p.ratio = 10.0f;
    p.trigger_depth = 0.9f;
    p.trigger_att_ms = 0.5f;
    p.trigger_dec_ms = 10.0f;
    p.hold_ms = 40.0f;
    fx_track_comp_prepare(&live, &p);
    fx_track_duck_trigger(&live, 0u);
    /* Run ~20 ms (still inside 40 ms hold window). */
    for (int b = 0; b < 28; b++) {
        for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus[i] = 1.0f;
        fx_track_duck_process(&live, bus, FX_BLOCK_FRAMES);
    }
    TEST_ASSERT(live.trigger_state == 3 && bus[FX_BLOCK_FRAMES - 1] < 0.15f,
                "DUCK mode stays held at full depth during hold_ms");

    /* DUCK mode honors threshold_mod_db. */
    fx_duck_mod_threshold(&live, 24.0f); /* eff_thr = 0 dB -> depth = 0 */
    for (int i = 0; i < FX_BLOCK_FRAMES; i++) bus[i] = 1.0f;
    fx_track_duck_process(&live, bus, FX_BLOCK_FRAMES);
    TEST_ASSERT(bus[FX_BLOCK_FRAMES - 1] > 0.95f,
                "DUCK mode honors MOD threshold_mod_db");
    return 1;
}

int main(void)
{
    printf("Running FX1 test suite...\n");

    if (!test_compressor_static_curve()) return 1;
    if (!test_compressor_ballistics()) return 1;
    if (!test_compressor_sidechain()) return 1;
    if (!test_comp_demo_sidechain_pumping()) return 1;
    if (!test_reverb_output_hash()) return 1;
    if (!test_reverb_rt60_and_stability()) return 1;
    if (!test_delay_accuracy_and_stability()) return 1;
    if (!test_post_fader_send()) return 1;
    if (!test_reverb_return_duck()) return 1;
    if (!test_invariants_and_random_sweeps()) return 1;
    if (!test_fx_parameters()) return 1;
    if (!test_compressor_default_off_and_weights()) return 1;
    if (!test_fx_budget_and_bypass()) return 1;
    if (!test_sends_mix_fusion()) return 1;
    if (!test_returns_mix_order()) return 1;
    if (!test_sendc_bus_and_effect()) return 1;
    if (!test_ducker_note_trigger_and_budget()) return 1;
    if (!test_inserts_and_cpu_guard()) return 1;
    if (!test_track_values_roundtrip()) return 1;
    if (!test_track_values_apply_is_differential()) return 1;
    if (!test_liquid_to_shatter_switch()) return 1;
    if (!test_tanh_lut()) return 1;
    if (!test_liquid_slots_keep_history()) return 1;
    if (!test_tail_cut_no_midfade_click_or_redirty()) return 1;
    if (!test_rev_duck_defaults_and_shadow_sync()) return 1;
    if (!test_track_values_apply_pool_reassignment()) return 1;
    if (!test_comp_hold_and_duck_mod()) return 1;

    generate_demo_wavs();

    printf("\nALL FX1 TESTS PASSED (%d/%d checks)\n", g_tests_passed, g_tests_run);
    return 0;
}
