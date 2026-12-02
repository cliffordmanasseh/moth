#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <assert.h>

#include "fx/fx_liquid.h"

static int g_checks = 0;

static void check(int cond, const char *msg)
{
    g_checks++;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        exit(1);
    }
}

static float cents_to_allowed(float hz, fx_liquid_lock_t lock, uint8_t root_note)
{
    float midi = 69.0f + 12.0f * log2f(hz / 440.0f);
    int root_pc = (int)(root_note % 12u);
    uint16_t mask = 0x0001u;
    if (lock == FX_LIQ_LOCK_SCALE) {
        mask = (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) |
               (1u << 7) | (1u << 8) | (1u << 10);
    } else if (lock == FX_LIQ_LOCK_CHORD) {
        mask = (1u << 0) | (1u << 3) | (1u << 7) | (1u << 10);
    }
    float best_cents = 1e9f;
    for (int m = 0; m <= 127; m++) {
        int pc = ((m - root_pc) % 12 + 12) % 12;
        if (mask & (1u << pc)) {
            float c = fabsf(midi - (float)m) * 100.0f;
            if (c < best_cents) best_cents = c;
        }
    }
    return best_cents;
}

int main(void)
{
    const float sr = 44100.0f;

    /* 1. Formula tests */
    {
        float f0 = fx_liquid_f0(0.003f);
        check(fabsf(f0 - 1000.0f) < 0.01f, "f0(3mm) == 1000 Hz");
        float d = fx_liquid_damping(0.003f);
        float expected_d = 0.13f / 0.003f + 0.0072f * powf(0.003f, -1.5f);
        check(fabsf(d - expected_d) < 0.01f, "damping(3mm) matches van den Doel (2005)");
    }

    /* 2. Bypass: mix = 0 gives bit-exact dry signal */
    {
        fx_liquid_t fx;
        fx_liquid_init(&fx, sr, 0x12345678u);
        fx.params.mix = 0.0f;
        float in_l[256], in_r[256], out_l[256], out_r[256];
        for (int i = 0; i < 256; i++) {
            in_l[i] = 0.5f * sinf((float)i * 0.11f);
            in_r[i] = 0.4f * cosf((float)i * 0.07f);
        }
        fx_liquid_process(&fx, in_l, in_r, out_l, out_r, 256u);
        check(memcmp(in_l, out_l, sizeof(in_l)) == 0, "bypass L bit-exact");
        check(memcmp(in_r, out_r, sizeof(in_r)) == 0, "bypass R bit-exact");
    }

    /* 3. Pitch lock: every bubble start pitch within +/- 1 cent of allowed pitch */
    {
        fx_liquid_lock_t locks[3] = { FX_LIQ_LOCK_OCTAVE, FX_LIQ_LOCK_SCALE, FX_LIQ_LOCK_CHORD };
        for (int l = 0; l < 3; l++) {
            fx_liquid_t fx;
            fx_liquid_init(&fx, sr, 0x99887766u + (uint32_t)l);
            fx_liquid_set_preset(&fx, FX_LIQ_BROOK, 1);
            fx.params.lock = locks[l];
            fx.params.root_note = 60u;
            fx.params.rate = 200.0f;

            float zero[64];
            float out_l[64], out_r[64];
            memset(zero, 0, sizeof(zero));
            uint32_t prev_births = 0;
            int checked_births = 0;
            for (int b = 0; b < 400; b++) {
                fx_liquid_process(&fx, zero, zero, out_l, out_r, 64u);
                if (fx.births_total != prev_births) {
                    prev_births = fx.births_total;
                    float cents = cents_to_allowed(fx.last_birth_hz, locks[l], 60u);
                    check(cents <= 1.0f, "pitch lock within +/- 1 cent");
                    checked_births++;
                }
            }
            check(checked_births > 20, "enough pitch-locked births observed");
        }
    }

    /* 4. Follow: monotonic in input level, zero births on silence when follow = 1 */
    {
        fx_liquid_t fx;
        fx_liquid_init(&fx, sr, 0xCAFEBABEu);
        fx_liquid_set_preset(&fx, FX_LIQ_BUBBLING_DRUMS, 1);
        fx.params.follow = 1.0f;
        fx.params.rate = 120.0f;

        float in_l[1024], in_r[1024], out_l[1024], out_r[1024];
        memset(in_l, 0, sizeof(in_l));
        memset(in_r, 0, sizeof(in_r));
        for (int b = 0; b < 50; b++) {
            fx_liquid_process(&fx, in_l, in_r, out_l, out_r, 1024u);
        }
        check(fx.births_total == 0u, "zero births on silence with follow = 1");

        float levels[3] = { 0.05f, 0.25f, 0.80f };
        uint32_t counts[3] = { 0, 0, 0 };
        for (int k = 0; k < 3; k++) {
            fx_liquid_init(&fx, sr, 0xCAFEBABEu);
            fx_liquid_set_preset(&fx, FX_LIQ_BUBBLING_DRUMS, 1);
            fx.params.follow = 1.0f;
            fx.params.rate = 120.0f;
            for (int b = 0; b < 80; b++) {
                for (int i = 0; i < 1024; i++) {
                    float s = levels[k] * sinf((float)(b * 1024 + i) * 0.04f);
                    in_l[i] = s;
                    in_r[i] = s;
                }
                fx_liquid_process(&fx, in_l, in_r, out_l, out_r, 1024u);
            }
            counts[k] = fx.births_total;
        }
        check(counts[0] < counts[1] && counts[1] <= counts[2], "birth rate monotonic in input level");
    }

    /* 5. Stability: 60s noise input at max density -> no NaN/Inf, bounded peak */
    {
        fx_liquid_t fx;
        fx_liquid_init(&fx, sr, 0xDEADBEEFu);
        fx_liquid_set_preset(&fx, FX_LIQ_BROOK, 1);
        fx.params.source = FX_LIQ_SRC_INPUT_NOISE;
        fx.params.rate = 400.0f;
        fx.params.mix = 1.0f;

        float in_l[1024], in_r[1024], out_l[1024], out_r[1024];
        uint32_t rng = 0x13572468u;
        float max_pk = 0.0f;
        uint32_t total_blocks = (uint32_t)((44100u * 60u) / 1024u);
        for (uint32_t b = 0; b < total_blocks; b++) {
            for (int i = 0; i < 1024; i++) {
                rng = rng * 1664525u + 1013904223u;
                in_l[i] = ((float)(int32_t)rng / 2147483648.0f) * 0.5f;
                rng = rng * 1664525u + 1013904223u;
                in_r[i] = ((float)(int32_t)rng / 2147483648.0f) * 0.5f;
            }
            fx_liquid_process(&fx, in_l, in_r, out_l, out_r, 1024u);
            for (int i = 0; i < 1024; i++) {
                check(!isnan(out_l[i]) && !isinf(out_l[i]), "no NaN/Inf L");
                check(!isnan(out_r[i]) && !isinf(out_r[i]), "no NaN/Inf R");
                float al = fabsf(out_l[i]);
                float ar = fabsf(out_r[i]);
                if (al > max_pk) max_pk = al;
                if (ar > max_pk) max_pk = ar;
            }
        }
        check(max_pk <= 2.1f, "bounded peak over 60s max-density noise");
        printf("stability 60s max peak: %.4f\n", (double)max_pk);
    }

    /* 6. Determinism: same seed + same input -> bit-identical output */
    {
        fx_liquid_t a, b;
        fx_liquid_init(&a, sr, 0x42424242u);
        fx_liquid_init(&b, sr, 0x42424242u);
        fx_liquid_set_preset(&a, FX_LIQ_RAIN_ON_GLASS, 1);
        fx_liquid_set_preset(&b, FX_LIQ_RAIN_ON_GLASS, 1);

        float in_l[512], in_r[512], oa_l[512], oa_r[512], ob_l[512], ob_r[512];
        for (int i = 0; i < 512; i++) {
            in_l[i] = 0.3f * sinf((float)i * 0.05f);
            in_r[i] = 0.3f * cosf((float)i * 0.06f);
        }
        fx_liquid_process(&a, in_l, in_r, oa_l, oa_r, 512u);
        fx_liquid_process(&b, in_l, in_r, ob_l, ob_r, 512u);
        check(memcmp(oa_l, ob_l, sizeof(oa_l)) == 0, "deterministic L");
        check(memcmp(oa_r, ob_r, sizeof(oa_r)) == 0, "deterministic R");
    }

    /* 7. Cost weights match Renode M4F measurements (idle 43/49, 12-res max 301/307) */
    check(fx_liquid_weight(0) > 0u && fx_liquid_weight(0) <= 320u, "mono weight within Renode bound");
    check(fx_liquid_weight(1) > 0u && fx_liquid_weight(1) <= 320u, "stereo weight within Renode bound");

    /* 8. Mode B: Dissolve tests (bypass, pitch lock, stability, determinism) */
    {
        fx_liquid_t fx;
        fx_liquid_init(&fx, sr, 0xD1550101u);
        fx_liquid_set_preset(&fx, FX_LIQ_DISS_DROPLETS, 0);
        fx.params.mix = 0.0f;
        float in_l[256], in_r[256], out_l[256], out_r[256];
        for (int i = 0; i < 256; i++) {
            in_l[i] = 0.4f * sinf((float)i * 0.09f);
            in_r[i] = 0.3f * cosf((float)i * 0.05f);
        }
        fx_liquid_process(&fx, in_l, in_r, out_l, out_r, 256u);
        check(memcmp(in_l, out_l, sizeof(in_l)) == 0, "dissolve bypass L bit-exact");
        check(memcmp(in_r, out_r, sizeof(in_r)) == 0, "dissolve bypass R bit-exact");
    }
    {
        fx_liquid_t fx;
        fx_liquid_init(&fx, sr, 0xD1550202u);
        fx_liquid_set_preset(&fx, FX_LIQ_DISS_SCALE_RAIN, 1);
        fx.params.follow = 0.0f;
        fx.params.rate = 200.0f;
        float in_l[64], in_r[64], out_l[64], out_r[64];
        for (int i = 0; i < 64; i++) {
            in_l[i] = 0.3f * sinf((float)i * 0.07f);
            in_r[i] = in_l[i];
        }
        uint32_t prev_b = 0;
        int checked = 0;
        for (int b = 0; b < 400; b++) {
            fx_liquid_process(&fx, in_l, in_r, out_l, out_r, 64u);
            if (fx.births_total != prev_b) {
                prev_b = fx.births_total;
                float cents = cents_to_allowed(fx.last_birth_hz, FX_LIQ_LOCK_SCALE, 60u);
                check(cents <= 1.0f, "dissolve scale lock within +/- 1 cent");
                checked++;
            }
        }
        check(checked > 20, "dissolve enough pitch-locked births");
    }
    {
        fx_liquid_t a, b;
        float in_l[1024], in_r[1024], oa_l[1024], oa_r[1024], ob_l[1024], ob_r[1024];
        for (int i = 0; i < 1024; i++) {
            in_l[i] = 0.5f * sinf((float)i * 0.05f);
            in_r[i] = 0.5f * cosf((float)i * 0.08f);
        }
        fx_liquid_init(&a, sr, 0xD1550303u);
        fx_liquid_set_preset(&a, FX_LIQ_DISS_FIZZ, 1);
        a.params.rate = 400.0f;
        for (int k = 0; k < 20; k++) {
            fx_liquid_process(&a, in_l, in_r, oa_l, oa_r, 1024u);
        }
        fx_liquid_init(&b, sr, 0xD1550303u);
        fx_liquid_set_preset(&b, FX_LIQ_DISS_FIZZ, 1);
        b.params.rate = 400.0f;
        for (int k = 0; k < 20; k++) {
            fx_liquid_process(&b, in_l, in_r, ob_l, ob_r, 1024u);
        }
        check(memcmp(oa_l, ob_l, sizeof(oa_l)) == 0, "dissolve deterministic L");
        check(memcmp(oa_r, ob_r, sizeof(oa_r)) == 0, "dissolve deterministic R");
        float max_pk = 0.0f;
        for (int i = 0; i < 1024; i++) {
            check(isfinite(oa_l[i]) && isfinite(oa_r[i]), "dissolve finite");
            if (fabsf(oa_l[i]) > max_pk) max_pk = fabsf(oa_l[i]);
            if (fabsf(oa_r[i]) > max_pk) max_pk = fabsf(oa_r[i]);
        }
        check(max_pk <= 2.1f, "dissolve bounded peak");
    }
    check(fx_liquid_dissolve_weight(1) > 0u && fx_liquid_dissolve_weight(1) <= 480u,
          "dissolve stereo weight within Renode bound");

    printf("fx_liquid tests: %d checks, 0 failures (mono weight=%u, stereo weight=%u)\n",
           g_checks, fx_liquid_weight(0), fx_liquid_weight(1));
    return 0;
}
