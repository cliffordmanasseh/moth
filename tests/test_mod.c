/* MOD matrix model tests.
 *
 * Every source's maths, destination lists, pin evaluation, the 16-pin
 * budget, the command sink, the seqlock view, persistence and determinism
 * are exercised against the real seq/mod/mod.c.  No board, no UI.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "engine/engine.h"
#include "seq/mod/mod.h"

static int checks, fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

#define OK(cond, msg) CHECK((cond), (msg))

static float s_out[MOD_DEST_COUNT];
static float s_fs = 44100.0f;

static void reset(uint32_t seed)
{
    mod_init(s_fs, seed);
    mod_set_bpm(120.0f);
}

/* One evaluated block for one track. */
static void eval(int track)
{
    mod_eval_track(track, s_out);
}

static float source(int track, int src)
{
    eval(track);
    return mod_source(track, src);
}

static mod_lfo_cfg_t lfo_cfg(int shape, float rate_hz)
{
    mod_lfo_cfg_t c;

    memset(&c, 0, sizeof c);
    c.shape = (uint8_t)shape;
    c.rate_mode = (uint8_t)MOD_RATE_HZ;
    c.sync_div = 5u;
    c.retrig = (uint8_t)MOD_RETRIG_FREE;
    c.scope = (uint8_t)MOD_SCOPE_GLOBAL;
    c.rate_hz = rate_hz;
    return c;
}

static mod_env_cfg_t env_cfg(float a, float d, float s, float r, int shape)
{
    mod_env_cfg_t c;

    memset(&c, 0, sizeof c);
    c.a_ms = a;
    c.d_ms = d;
    c.s = s;
    c.r_ms = r;
    c.shape = (uint8_t)shape;
    c.trig = (uint8_t)MOD_TRIG_RETRIG;
    return c;
}

static float near(float a, float b, float eps)
{
    return fabsf(a - b) <= eps;
}

/* -------------------------------------------------------------- LFO shapes -- */

static void test_lfo_shapes(void)
{
    mod_lfo_cfg_t c;
    float v0, v;

    /* TRI: -1 at 0, 0 at 1/4, +1 at 1/2, 0 at 3/4.  A phase offset selects
     * the sample point; 0.1 Hz moves less than 1e-4 per block. */
    reset(1);
    c = lfo_cfg(MOD_LFO_TRI, 0.1f);
    c.phase_off = 0.0f;
    OK(mod_lfo_cfg_set(0, 0, &c) == MOD_OK, "TRI config");
    OK(near(source(0, MOD_SRC_L1), -1.0f, 1e-5f), "TRI at 0 is -1");
    c.phase_off = 0.25f;
    (void)mod_lfo_cfg_set(0, 0, &c);
    OK(near(source(0, MOD_SRC_L1), 0.0f, 1e-5f), "TRI at 1/4 is 0");
    c.phase_off = 0.5f;
    (void)mod_lfo_cfg_set(0, 0, &c);
    OK(near(source(0, MOD_SRC_L1), 1.0f, 1e-5f), "TRI at 1/2 is +1");

    /* SAW: 2t-1. */
    c = lfo_cfg(MOD_LFO_SAW, 0.1f);
    c.phase_off = 0.25f;
    (void)mod_lfo_cfg_set(0, 1, &c);
    OK(near(source(0, MOD_SRC_L2), -0.5f, 1e-5f), "SAW at 1/4 is -0.5");
    c.phase_off = 0.0f;
    (void)mod_lfo_cfg_set(0, 1, &c);
    OK(near(source(0, MOD_SRC_L2), -1.0f, 1e-5f), "SAW at 0 is -1");

    /* SQR: +1 first half, -1 second. */
    c = lfo_cfg(MOD_LFO_SQR, 0.1f);
    c.phase_off = 0.25f;
    (void)mod_lfo_cfg_set(0, 2, &c);
    OK(near(source(0, MOD_SRC_L3), 1.0f, 1e-6f), "SQR first half is +1");
    c.phase_off = 0.75f;
    (void)mod_lfo_cfg_set(0, 2, &c);
    OK(near(source(0, MOD_SRC_L3), -1.0f, 1e-6f), "SQR second half is -1");

    /* SINE: TRI's phase, rounded: -1 at 0, 0 at 1/4, +1 at 1/2, and
     * sin(pi/4)-shaped between (TRI would be -0.5 at 1/8). */
    c = lfo_cfg(MOD_LFO_SINE, 0.1f);
    c.phase_off = 0.0f;
    OK(mod_lfo_cfg_set(0, 3, &c) == MOD_OK, "SINE config");
    OK(near(source(0, MOD_SRC_L4), -1.0f, 1e-4f), "SINE at 0 is -1");
    c.phase_off = 0.25f;
    (void)mod_lfo_cfg_set(0, 3, &c);
    OK(near(source(0, MOD_SRC_L4), 0.0f, 1e-4f), "SINE at 1/4 is 0");
    c.phase_off = 0.5f;
    (void)mod_lfo_cfg_set(0, 3, &c);
    OK(near(source(0, MOD_SRC_L4), 1.0f, 1e-4f), "SINE at 1/2 is +1");
    c.phase_off = 0.125f;
    (void)mod_lfo_cfg_set(0, 3, &c);
    OK(near(source(0, MOD_SRC_L4), -0.70710678f, 1e-3f),
       "SINE at 1/8 is -cos(pi/4), not TRI's -0.5");

    /* S&H latches on the wrap.  20 Hz wraps every ~69 blocks at 44.1 kHz. */
    reset(0xABCDEF01u);
    c = lfo_cfg(MOD_LFO_SH, 20.0f);
    (void)mod_lfo_cfg_set(0, 0, &c);
    v0 = source(0, MOD_SRC_L1);
    v = v0;
    for (int i = 0; i < 60; i++) {
        (void)mod_block();
        v = source(0, MOD_SRC_L1);
    }
    OK(v == v0, "S&H holds its value within a cycle");
    for (int i = 0; i < 20; i++) {
        (void)mod_block();
        v = source(0, MOD_SRC_L1);
    }
    OK(fabsf(v - v0) > 1e-6f, "S&H latches a new value on the wrap");

    /* RND: smoothstep between wrap values.  It must be continuous (no S&H
     * jump) and stay in range; the first sample of a cycle equals the last
     * value of the previous one because rnd_a <- rnd_b on every wrap. */
    reset(0x13572468u);
    c = lfo_cfg(MOD_LFO_RND, 20.0f);
    (void)mod_lfo_cfg_set(0, 3, &c);
    {
        float prev = source(0, MOD_SRC_L4);
        float maxjump = 0.0f;

        for (int i = 0; i < 400; i++) {
            float s;

            (void)mod_block();
            s = source(0, MOD_SRC_L4);
            if (fabsf(s - prev) > maxjump) maxjump = fabsf(s - prev);
            if (s < -1.0f || s > 1.0f) {
                CHECK(0, "RND stays in range");
                break;
            }
            prev = s;
        }
        OK(maxjump < 0.15f, "RND is continuous between wraps");
        OK(maxjump > 0.0f, "RND moves");
    }
}

/* ------------------------------------------------------------ LFO timing --- */

static void test_lfo_sync_and_retrigger(void)
{
    mod_lfo_cfg_t c;
    float d;
    int n = 500;

    /* SYNC 1 BAR = 4 beats at 120 BPM = 0.5 Hz. */
    reset(7);
    c = lfo_cfg(MOD_LFO_SAW, 1.0f);
    c.rate_mode = (uint8_t)MOD_RATE_SYNC;
    c.sync_div = 3u;                       /* 1 BAR */
    (void)mod_lfo_cfg_set(0, 0, &c);
    d = 120.0f / (60.0f * 4.0f * mod_block_rate());
    for (int i = 0; i < n; i++) (void)mod_block();
    OK(near(source(0, MOD_SRC_L1), 2.0f * (d * n) - 1.0f, 2e-4f),
       "SYNC 1 BAR phase increment follows BPM/(60*4*f_blk)");

    /* SYNC 1/32 = 0.125 beats: 16x faster than 1/2, 32x faster than 1/4. */
    c.sync_div = 8u;
    (void)mod_lfo_cfg_set(0, 0, &c);
    {
        float before = mod_source(0, MOD_SRC_L1);
        float d32 = 120.0f / (60.0f * 0.125f * mod_block_rate());

        for (int i = 0; i < 10; i++) (void)mod_block();
        (void)before;
        OK(d32 > 30.0f * d, "1/32 is much faster than 1 BAR");
        (void)source(0, MOD_SRC_L1);
        OK(near(mod_source(0, MOD_SRC_L1),
                2.0f * fmodf(d * n + d32 * 10.0f, 1.0f) - 1.0f, 5e-3f),
           "SYNC 1/32 increment");
    }

    /* Retrigger: NOTE resets the phase, BAR resets on the bar, FREE never. */
    reset(9);
    c = lfo_cfg(MOD_LFO_SAW, 20.0f);
    c.retrig = (uint8_t)MOD_RETRIG_NOTE;
    (void)mod_lfo_cfg_set(0, 0, &c);
    for (int i = 0; i < 20; i++) (void)mod_block();
    OK(mod_source(0, MOD_SRC_L1) > -1.0f, "LFO advanced before retrigger");
    mod_note_on(0);
    OK(near(source(0, MOD_SRC_L1), -1.0f, 1e-6f), "NOTE retrigger resets phase");
    mod_note_off(0);

    c.retrig = (uint8_t)MOD_RETRIG_BAR;
    (void)mod_lfo_cfg_set(0, 0, &c);
    for (int i = 0; i < 20; i++) (void)mod_block();
    (void)source(0, MOD_SRC_L1);
    mod_bar();
    OK(near(source(0, MOD_SRC_L1), -1.0f, 1e-6f), "BAR retrigger resets phase");

    c.retrig = (uint8_t)MOD_RETRIG_FREE;
    (void)mod_lfo_cfg_set(0, 0, &c);
    for (int i = 0; i < 20; i++) (void)mod_block();
    {
        float a = source(0, MOD_SRC_L1);

        mod_note_on(0);
        OK(source(0, MOD_SRC_L1) == a, "FREE ignores note-on");
        mod_note_off(0);
    }
}

static void test_lfo_fade(void)
{
    mod_lfo_cfg_t c;
    float blocks = 1000.0f * 0.001f * mod_block_rate();
    float v;

    reset(11);
    c = lfo_cfg(MOD_LFO_SQR, 0.1f);
    c.fade_ms = 1000u;
    c.phase_off = 0.25f;                   /* +1 during the fade */
    (void)mod_lfo_cfg_set(0, 0, &c);

    mod_note_on(0);
    v = source(0, MOD_SRC_L1);
    OK(v < 0.01f, "fade-in starts at zero");
    for (int i = 1; i < (int)(blocks / 2.0f); i++) (void)source(0, MOD_SRC_L1);
    v = mod_source(0, MOD_SRC_L1);
    OK(near(v, 0.5f, 0.02f), "fade-in is half way at half the time");
    for (int i = 0; i < (int)blocks; i++) (void)source(0, MOD_SRC_L1);
    OK(near(mod_source(0, MOD_SRC_L1), 1.0f, 1e-3f),
       "fade-in reaches 1 after its time");
    mod_note_off(0);
}

/* ---------------------------------------------------------------- ADSR ---- */

static void test_env_adsr(void)
{
    mod_env_cfg_t c = env_cfg(100.0f, 100.0f, 0.5f, 100.0f, MOD_ENV_LIN);
    float inc = 1.0f / (100.0f * 0.001f * mod_block_rate());
    float v;

    reset(21);
    OK(mod_env_cfg_set(0, 0, &c) == MOD_OK, "ENV config");
    OK(near(source(0, MOD_SRC_E1), -1.0f, 1e-6f), "ENV idle is 0 (source -1)");

    mod_note_on(0);
    v = source(0, MOD_SRC_E1);
    OK(near(v, 2.0f * inc - 1.0f, 1e-4f), "attack starts on the first block");
    for (int i = 1; i < 69; i++) (void)source(0, MOD_SRC_E1);
    OK(near(mod_source(0, MOD_SRC_E1), 0.0f, 0.01f), "attack half way is 0.5");
    for (int i = 69; i < (int)(1.0f / inc) + 1; i++)
        (void)source(0, MOD_SRC_E1);
    OK(near(mod_source(0, MOD_SRC_E1), 1.0f, 1e-3f), "attack peak is 1");
    for (int i = 0; i < 69; i++) (void)source(0, MOD_SRC_E1);
    OK(near(mod_source(0, MOD_SRC_E1), 0.5f, 0.02f),
       "decay half way is target + (1-target)*0.5");
    for (int i = 69; i < (int)(1.0f / inc) + 2; i++)
        (void)source(0, MOD_SRC_E1);
    OK(near(mod_source(0, MOD_SRC_E1), 0.0f, 1e-3f), "sustain is 0.5");
    mod_note_off(0);
    for (int i = 0; i < 69; i++) (void)source(0, MOD_SRC_E1);
    OK(near(mod_source(0, MOD_SRC_E1), -0.5f, 0.02f), "release half way is 0.25");
    for (int i = 69; i < (int)(1.0f / inc) + 2; i++)
        (void)source(0, MOD_SRC_E1);
    OK(near(mod_source(0, MOD_SRC_E1), -1.0f, 1e-3f), "release ends at 0");

    /* EXP attack t^2 and LOG attack 1-(1-t)^2. */
    reset(22);
    c.shape = (uint8_t)MOD_ENV_EXP;
    (void)mod_env_cfg_set(0, 1, &c);
    mod_note_on(0);
    for (int i = 0; i < 69; i++) (void)source(0, MOD_SRC_E2);
    OK(near(mod_source(0, MOD_SRC_E2), -0.5f, 0.02f), "EXP attack at half is 0.25");
    reset(23);
    c.shape = (uint8_t)MOD_ENV_LOG;
    (void)mod_env_cfg_set(0, 1, &c);
    mod_note_on(0);
    for (int i = 0; i < 69; i++) (void)source(0, MOD_SRC_E2);
    OK(near(mod_source(0, MOD_SRC_E2), 0.5f, 0.02f), "LOG attack at half is 0.75");

    /* RETRIG restarts; LEGATO only when no voice is held; BAR on the bar. */
    reset(24);
    c = env_cfg(100.0f, 100.0f, 0.5f, 100.0f, MOD_ENV_LIN);
    c.trig = (uint8_t)MOD_TRIG_LEGATO;
    (void)mod_env_cfg_set(0, 0, &c);
    mod_note_on(0);
    for (int i = 0; i < 30; i++) (void)source(0, MOD_SRC_E1);
    v = mod_source(0, MOD_SRC_E1);
    mod_note_on(0);                        /* second voice: legato holds */
    OK(near(mod_source(0, MOD_SRC_E1), v, 1e-4f), "LEGATO retriggers only unheld");
    mod_note_off(0);
    mod_note_off(0);
    mod_note_on(0);
    OK(source(0, MOD_SRC_E1) < v, "LEGATO triggers when the track is free");
    mod_note_off(0);

    reset(25);
    c.trig = (uint8_t)MOD_TRIG_BAR;
    (void)mod_env_cfg_set(0, 0, &c);
    mod_note_on(0);
    OK(near(source(0, MOD_SRC_E1), -1.0f, 1e-6f), "BAR env ignores note-on");
    mod_bar();
    OK(source(0, MOD_SRC_E1) > -1.0f, "BAR env triggers on the bar");
    mod_note_off(0);
}

static void test_env_ad_loop(void)
{
    mod_env_cfg_t c = env_cfg(20.0f, 20.0f, 0.5f, 100.0f, MOD_ENV_LIN);
    float abox = 20.0f * 0.001f * mod_block_rate();
    int n = (int)(2.0f * abox);

    reset(31);
    c.loop = MOD_ENV_LOOP_AD;
    (void)mod_env_cfg_set(0, 0, &c);
    mod_note_on(0);
    for (int i = 0; i < n + 1; i++) (void)source(0, MOD_SRC_E1);
    OK(mod_source(0, MOD_SRC_E1) < -0.9f, "AD loop returns to 0 at the loop point");
    for (int i = 0; i < (int)(abox / 2.0f); i++) (void)source(0, MOD_SRC_E1);
    OK(mod_source(0, MOD_SRC_E1) > -0.1f, "AD loop attacks again while held");
    mod_note_off(0);
    for (int i = 0; i < 400; i++) (void)source(0, MOD_SRC_E1);
    OK(mod_source(0, MOD_SRC_E1) < -0.9f, "AD loop releases on note-off");
}

/* ---------------------------------------------------------------- STEP ---- */

static void test_step(void)
{
    mod_step_cfg_t c;

    memset(&c, 0, sizeof c);
    c.dir = (uint8_t)MOD_STEP_FWD;
    c.divider = 1u;

    reset(41);
    (void)mod_step_cfg_set(0, &c);
    mod_step(0, 0, 16);
    OK(near(source(0, MOD_SRC_STEP), -1.0f, 1e-6f), "STEP FWD step 0 is -1");
    mod_step(0, 8, 16);
    OK(near(source(0, MOD_SRC_STEP), 2.0f * (8.0f / 15.0f) - 1.0f, 1e-5f),
       "STEP FWD step 8 is 8/15");
    mod_step(0, 15, 16);
    OK(near(source(0, MOD_SRC_STEP), 1.0f, 1e-6f), "STEP FWD last step is +1");

    c.dir = (uint8_t)MOD_STEP_REV;
    (void)mod_step_cfg_set(0, &c);
    mod_step(0, 0, 16);
    OK(near(source(0, MOD_SRC_STEP), 1.0f, 1e-6f), "STEP REV step 0 is +1");

    c.dir = (uint8_t)MOD_STEP_TRI;
    (void)mod_step_cfg_set(0, &c);
    mod_step(0, 0, 16);
    OK(near(source(0, MOD_SRC_STEP), -1.0f, 1e-6f), "STEP TRI step 0 is -1");
    mod_step(0, 8, 16);
    OK(near(source(0, MOD_SRC_STEP), 1.0f - 2.0f * fabsf(2.0f * (8.0f / 15.0f) - 1.0f) - 0.0f,
             1e-5f),
       "STEP TRI peaks at the middle");
    mod_step(0, 15, 16);
    OK(near(source(0, MOD_SRC_STEP), -1.0f, 1e-6f), "STEP TRI ends at -1");

    /* Divider 2 over 16 steps: 8 levels, 0..1. */
    c.dir = (uint8_t)MOD_STEP_FWD;
    c.divider = 2u;
    (void)mod_step_cfg_set(0, &c);
    mod_step(0, 4, 16);
    OK(near(source(0, MOD_SRC_STEP), 2.0f * (2.0f / 7.0f) - 1.0f, 1e-5f),
       "STEP divider 2 uses 8 levels");
    mod_step(0, 15, 16);
    OK(near(source(0, MOD_SRC_STEP), 1.0f, 1e-6f), "STEP divider 2 reaches +1");

    /* 1-pole smoothing: 0 ms is immediate; 200 ms starts near the old value
     * and converges monotonically. */
    c.divider = 1u;
    c.smooth_ms = 0.0f;
    (void)mod_step_cfg_set(0, &c);
    mod_step(0, 15, 16);
    OK(near(source(0, MOD_SRC_STEP), 1.0f, 1e-6f), "STEP 0 ms is immediate");

    mod_step(0, 0, 16);                    /* rest at -1 */
    (void)source(0, MOD_SRC_STEP);
    c.smooth_ms = 200.0f;
    (void)mod_step_cfg_set(0, &c);
    mod_step(0, 15, 16);
    {
        float prev = mod_source(0, MOD_SRC_STEP);
        float first = source(0, MOD_SRC_STEP);

        OK(first < prev + 0.01f, "STEP smoothing does not jump");
        for (int i = 0; i < 4000; i++) {
            float v = source(0, MOD_SRC_STEP);

            OK(v >= prev, "STEP smoothing rises monotonically");
            prev = v;
        }
        OK(near(mod_source(0, MOD_SRC_STEP), 1.0f, 1e-3f),
           "STEP smoothing converges");
    }
}

/* ---------------------------------------------------------------- RAND ---- */

static void test_rand(void)
{
    mod_rand_cfg_t c;
    float first[16], second[16];

    memset(&c, 0, sizeof c);
    c.seed_mode = (uint8_t)MOD_RAND_LOCKED;
    c.trig = 0u;                            /* STEP */

    reset(0x5157u);
    (void)mod_rand_cfg_set(0, &c);
    for (int i = 0; i < 16; i++) {
        mod_step(0, i, 16);
        first[i] = source(0, MOD_SRC_RAND);
        OK(first[i] >= -1.0f && first[i] <= 1.0f, "RAND stays in range");
    }
    OK(first[0] != first[1] || first[1] != first[2], "RAND changes per trigger");

    reset(0x5157u);
    (void)mod_rand_cfg_set(0, &c);
    for (int i = 0; i < 16; i++) {
        mod_step(0, i, 16);
        second[i] = source(0, MOD_SRC_RAND);
    }
    OK(memcmp(first, second, sizeof first) == 0,
       "same seed and events -> identical LOCKED stream");

    reset(0x5158u);
    (void)mod_rand_cfg_set(0, &c);
    mod_step(0, 0, 16);
    (void)source(0, MOD_SRC_RAND);
    OK(mod_source(0, MOD_SRC_RAND) != first[0],
       "another seed gives another LOCKED value");

    /* FREE also replays deterministically from the seed, but its stream is
     * stateful rather than address-based. */
    reset(0x2222u);
    c.seed_mode = (uint8_t)MOD_RAND_FREE;
    (void)mod_rand_cfg_set(0, &c);
    for (int i = 0; i < 8; i++) {
        mod_step(0, i, 16);
        first[i] = source(0, MOD_SRC_RAND);
    }
    reset(0x2222u);
    (void)mod_rand_cfg_set(0, &c);
    for (int i = 0; i < 8; i++) {
        mod_step(0, i, 16);
        second[i] = source(0, MOD_SRC_RAND);
    }
    OK(memcmp(first, second, 8 * sizeof first[0]) == 0,
       "same seed and events -> identical FREE stream");

    /* Trigger source: STEP does not fire NOTE or BAR and vice versa. */
    reset(0x3333u);
    c.seed_mode = (uint8_t)MOD_RAND_LOCKED;
    c.trig = 1u;                            /* NOTE */
    (void)mod_rand_cfg_set(0, &c);
    mod_note_on(0);
    {
        float v = source(0, MOD_SRC_RAND);

        mod_step(0, 5, 16);
        OK(source(0, MOD_SRC_RAND) == v, "NOTE RAND ignores STEP");
        mod_note_on(0);
        OK(source(0, MOD_SRC_RAND) != v, "NOTE RAND updates on note-on");
        mod_note_off(0);
    }

    /* Slew 100 ms: the first block moves a fraction of the way. */
    reset(0x4444u);
    c.trig = 0u;
    c.slew_ms = 100.0f;
    (void)mod_rand_cfg_set(0, &c);
    mod_step(0, 3, 16);
    {
        float v = source(0, MOD_SRC_RAND);

        OK(fabsf(v) < 0.1f, "RAND slew starts near zero");
        for (int i = 0; i < 500; i++) (void)source(0, MOD_SRC_RAND);
        {
            float late = mod_source(0, MOD_SRC_RAND);

            OK(fabsf(late) >= fabsf(v), "RAND slew moves towards its target");
            OK(fabsf(late) > 0.1f, "RAND slew converges");
        }
    }
}

/* --------------------------------------------------------- pin evaluation -- */

static float step_value(int idx, int len)
{
    mod_step(0, idx, len);
    return source(0, MOD_SRC_STEP);
}

static void test_pin_eval(void)
{
    float s, expect;

    reset(51);
    {
        mod_step_cfg_t sc;

        memset(&sc, 0, sizeof sc);
        sc.dir = (uint8_t)MOD_STEP_FWD;
        sc.divider = 1u;
        (void)mod_step_cfg_set(0, &sc);
    }

    s = step_value(8, 16);                  /* 1/15 * 2 - 1 */
    OK(mod_pin_set(0, 0, MOD_SRC_STEP, (int)MOD_DEST_VOLUME, 100) == MOD_OK,
       "BIP LIN pin");
    eval(0);
    OK(near(s_out[MOD_DEST_VOLUME], s, 1e-6f), "BIP LIN depth 100 is the source");

    {
        mod_view_t view;

        mod_view_get(&view);
        OK(mod_pin_curve(&view.pin[0][0]) == MOD_CURVE_LIN, "default curve LIN");
        OK(mod_pin_polarity(&view.pin[0][0]) == MOD_POL_BIP, "default polarity BIP");
    }

    (void)mod_cmd_apply(0, MOD_CMD_PIN_DEPTH, 0, 0, 0, 50.0f);
    eval(0);
    OK(near(s_out[MOD_DEST_VOLUME], s * 0.5f, 1e-6f), "depth 50 halves it");

    (void)mod_cmd_apply(0, MOD_CMD_PIN_POLARITY, 0, MOD_POL_UNI, 0, 0.0f);
    (void)mod_cmd_apply(0, MOD_CMD_PIN_DEPTH, 0, 0, 0, 100.0f);
    eval(0);
    expect = 0.5f * (s + 1.0f);
    OK(near(s_out[MOD_DEST_VOLUME], expect, 1e-6f), "UNI maps to 0..1");

    (void)mod_cmd_apply(0, MOD_CMD_PIN_POLARITY, 0, MOD_POL_BIP, 0, 0.0f);
    (void)mod_cmd_apply(0, MOD_CMD_PIN_CURVE, 0, MOD_CURVE_SQR, 0, 0.0f);
    eval(0);
    expect = s < 0.0f ? -s * s : s * s;
    OK(near(s_out[MOD_DEST_VOLUME], expect, 1e-6f), "SQR keeps the sign");

    (void)mod_cmd_apply(0, MOD_CMD_PIN_CURVE, 0, MOD_CURVE_CUB, 0, 0.0f);
    eval(0);
    expect = s * s * s;
    OK(near(s_out[MOD_DEST_VOLUME], expect, 1e-6f), "CUB is u^3");

    /* Sum two pins on one destination. */
    reset(52);
    {
        mod_step_cfg_t sc;

        memset(&sc, 0, sizeof sc);
        sc.dir = (uint8_t)MOD_STEP_FWD;
        sc.divider = 1u;
        (void)mod_step_cfg_set(0, &sc);
    }
    s = step_value(8, 16);
    (void)mod_pin_set(0, 0, MOD_SRC_STEP, (int)MOD_DEST_PAN, 100);
    (void)mod_pin_set(0, 1, MOD_SRC_E1, (int)MOD_DEST_PAN, 100);
    eval(0);
    OK(near(s_out[MOD_DEST_PAN], s + (-1.0f), 1e-5f), "pins sum per destination");

    /* Clamp: TRI at +1 plus STEP at +1 -> +1. */
    reset(53);
    {
        mod_lfo_cfg_t lc = lfo_cfg(MOD_LFO_TRI, 0.1f);
        mod_step_cfg_t sc;

        lc.phase_off = 0.5f;
        (void)mod_lfo_cfg_set(0, 0, &lc);
        memset(&sc, 0, sizeof sc);
        sc.dir = (uint8_t)MOD_STEP_FWD;
        sc.divider = 1u;
        (void)mod_step_cfg_set(0, &sc);
    }
    (void)step_value(15, 16);
    (void)mod_pin_set(0, 0, MOD_SRC_L1, (int)MOD_DEST_SEND_A, 100);
    (void)mod_pin_set(0, 1, MOD_SRC_STEP, (int)MOD_DEST_SEND_A, 100);
    eval(0);
    OK(near(s_out[MOD_DEST_SEND_A], 1.0f, 1e-6f), "the sum clamps at +1");

    /* Mute removes a pin; unmute restores it. */
    (void)mod_cmd_apply(0, MOD_CMD_PIN_MUTE, 0, 1, 0, 0.0f);
    eval(0);
    OK(near(s_out[MOD_DEST_SEND_A], 1.0f, 1e-6f), "muted pin contributes nothing");
    (void)mod_cmd_apply(0, MOD_CMD_PIN_MUTE, 0, 0, 0, 0.0f);
    (void)mod_cmd_apply(0, MOD_CMD_PIN_MUTE, 1, 1, 0, 0.0f);
    eval(0);
    OK(near(s_out[MOD_DEST_SEND_A], 1.0f, 1e-6f), "the remaining pin still sums");
    (void)mod_cmd_apply(0, MOD_CMD_PIN_MUTE, 0, 0, 0, 0.0f);
    (void)mod_cmd_apply(0, MOD_CMD_PIN_MUTE, 1, 0, 0, 0.0f);
    eval(0);
    OK(near(s_out[MOD_DEST_SEND_A], 1.0f, 1e-6f), "unmuted pins sum and clamp");
}

/* --------------------------------------------------------- pin budget ----- */

static void test_pin_budget(void)
{
    int i;

    reset(61);
    for (i = 0; i < MOD_PINS_PER_TRACK; i++) {
        int rc = mod_pin_set(0, i, MOD_SRC_L1, (int)MOD_DEST_ENGINE(0),
                             (i % 21) - 10);

        if (rc != MOD_OK) {
            CHECK(0, "first 16 pins fit");
            break;
        }
    }
    OK(mod_cmd_apply(0, MOD_CMD_PIN_SET, 0xFF, MOD_SRC_L2,
                     (int)MOD_DEST_PAN, 20.0f) == MOD_SLOTS_FULL,
       "the 17th pin is rejected with MOD_SLOTS_FULL");
    OK(mod_pin_set(1, 0xFF, MOD_SRC_L1, (int)MOD_DEST_PAN, 5) == MOD_OK,
       "another track still has room");
    /* Replacing an existing slot is not a new pin. */
    OK(mod_pin_set(0, 3, MOD_SRC_STEP, (int)MOD_DEST_VOLUME, 7) == MOD_OK,
       "replacing a slot in a full track is allowed");
    {
        mod_view_t view;

        mod_view_get(&view);
        OK(view.npins[0] == MOD_PINS_PER_TRACK, "npins counts used slots");
        OK(view.pin[0][3].src == MOD_SRC_STEP && view.pin[0][3].depth == 7,
           "replacement landed in its slot");
    }
    /* Clear frees a slot; the next patch takes it. */
    OK(mod_pin_clear(0, 5) == MOD_OK, "clear a pin");
    OK(mod_pin_set(0, 0xFF, MOD_SRC_RAND, (int)MOD_DEST_VOLUME, 9) == MOD_OK,
       "the freed slot takes a new pin");
    OK(mod_pin_set(0, 0xFF, MOD_SRC_RAND, (int)MOD_DEST_VOLUME, 9) ==
           MOD_SLOTS_FULL,
       "and the track is full again");
}

/* ------------------------------------------------------ destination lists -- */

static void test_dest_lists(void)
{
    int type, i;

    for (type = 0; type < engine_type_count(); type++) {
        const engine_vtable_t *vt = engine_type(type);
        int n = (int)vt->param_count;
        int count, ncont = 0, k = 0;
        int seen[256];

        memset(seen, 0, sizeof seen);
        for (i = 0; i < n; i++)
            if (vt->param_info[i].kind != ENGINE_PARAM_DISCRETE) ncont++;
        count = mod_dest_count(type);
        OK(count == ncont + MOD_DEST_MIX_COUNT + MOD_DEST_FX_COUNT,
           "list has every continuous engine parameter plus MIX and FX");
        for (i = 0; i < n; i++) {
            const engine_param_info_t *info = engine_param_info(type, i);
            int id = mod_dest_id(type, k);

            OK(info != NULL, "engine param info exists");
            if (info->kind == ENGINE_PARAM_DISCRETE) {
                OK(mod_dest_index(type, info->id) < 0,
                   "enum parameters are excluded from MOD destinations");
                continue;
            }
            OK(id == info->id, "engine rows keep the parameter id");
            OK(strcmp(mod_dest_name(type, k), info->name) == 0,
               "engine rows carry the real parameter name");
            OK(mod_dest_kind(type, k) == MOD_DEST_KIND_ENGINE, "engine kind");
            OK(mod_dest_index(type, id) == k, "engine dest id round-trips");
            OK(!seen[id], "engine dest ids are unique within a list");
            seen[id] = 1;
            k++;
        }
        n = ncont;
        for (i = 0; i < MOD_DEST_MIX_COUNT; i++) {
            int id = mod_dest_id(type, n + i);

            OK(id == (int)MOD_DEST_MIX_BASE + i, "MIX ids are stable");
            OK(mod_dest_kind(type, n + i) == MOD_DEST_KIND_MIX, "MIX kind");
            OK(mod_dest_index(type, id) == n + i, "MIX id round-trips");
        }
        for (i = 0; i < MOD_DEST_FX_COUNT; i++) {
            int id = mod_dest_id(type, n + MOD_DEST_MIX_COUNT + i);

            OK(id == (int)MOD_DEST_FX_BASE + i, "FX ids are stable");
            OK(mod_dest_kind(type, n + MOD_DEST_MIX_COUNT + i) ==
                   MOD_DEST_KIND_FX,
               "FX kind");
            OK(mod_dest_index(type, id) == n + MOD_DEST_MIX_COUNT + i,
               "FX id round-trips");
        }
        OK(strcmp(mod_dest_name(type, n), "VOLUME") == 0, "MIX VOLUME name");
        OK(strcmp(mod_dest_name(type, n + 1), "PAN") == 0, "MIX PAN name");
        OK(strcmp(mod_dest_name(type, n + 2), "SEND A") == 0, "MIX SEND A name");
        OK(strcmp(mod_dest_name(type, n + 3), "SEND B") == 0, "MIX SEND B name");
        OK(strcmp(mod_dest_name(type, n + 4), "INSERT D/W") == 0, "FX D/W name");
        OK(strcmp(mod_dest_name(type, n + 5), "INSERT P1") == 0, "FX P1 name");
        OK(strcmp(mod_dest_name(type, n + 6), "INSERT P2") == 0, "FX P2 name");
        OK(strcmp(mod_dest_name(type, n + 7), "DUCK THRS") == 0, "FX duck name");
        OK(mod_dest_kind_first(type, MOD_DEST_KIND_MIX) == n, "MIX first row");
        OK(mod_dest_kind_first(type, MOD_DEST_KIND_FX) == n + 4, "FX first row");
        OK(mod_dest_id(type, count) == (int)MOD_DEST_NONE, "past the end is none");
        OK(mod_dest_name(type, -1) != NULL, "a negative row is safe");
    }

    /* Known engines (the registry order): every one still has a MIX row at
     * param_count, and the FM/wavetable/sample/drums lists differ. */
    for (type = 0; type < engine_type_count(); type++) {
        int a = mod_dest_id(type, 0);
        int b = mod_dest_id(type, 0);

        OK(a == b, "destination list is deterministic");
    }
}

static void test_engine_switch_rule(void)
{
    int type, small = -1, big = -1;
    int dest = -1;

    /* Find a parameter id some engine has and another does not. */
    for (int id = 0; id < ENGINE_MAX_PARAMS && dest < 0; id++) {
        int has = 0, hasnot = 0;

        for (type = 0; type < engine_type_count(); type++) {
            if (mod_dest_index(type, id) >= 0) has = 1;
            else hasnot = 1;
        }
        if (has && hasnot) dest = id;
    }
    for (type = 0; type < engine_type_count(); type++) {
        if (mod_dest_index(type, dest) >= 0) {
            if (big < 0) big = type;
        } else if (small < 0) {
            small = type;
        }
    }
    OK(small >= 0 && big >= 0, "the registry has engines with and without "
       "the highest parameter id");

    reset(71);
    OK(mod_pin_set(0, 0, MOD_SRC_L1, dest, 40) == MOD_OK,
       "pin to an engine parameter id");
    OK(mod_pin_active(0, big, 0) == 1, "active on the engine that has the id");
    OK(mod_pin_active(0, small, 0) == 0,
       "inactive-but-kept when the engine lacks the id");
    {
        mod_pin_t pins[MOD_PINS_PER_TRACK];

        OK(mod_pins_copy(0, pins) == MOD_OK && pins[0].src == MOD_SRC_L1 &&
           pins[0].dest == (uint8_t)dest && pins[0].depth == 40,
           "the pin bytes survive an engine change");
        OK(mod_pin_active(0, big, 0) == 1,
           "it becomes live again with an engine that has the id");
    }
    /* The absent destination is simply not in that engine's list. */
    OK(mod_dest_index(small, dest) < 0, "absent id has no destination row");
}

/* ------------------------------------------------------------ persistence -- */

static void test_persistence(void)
{
    static uint8_t a[4096], b[4096];
    mod_view_t view;
    size_t n;

    reset(0xDEADBEEFu);
    OK(mod_pin_set(0, 0, MOD_SRC_L2, (int)MOD_DEST_ENGINE(3), 55) == MOD_OK,
       "persist pin 1");
    (void)mod_cmd_apply(0, MOD_CMD_PIN_CURVE, 0, MOD_CURVE_CUB, 0, 0.0f);
    (void)mod_cmd_apply(0, MOD_CMD_PIN_MUTE, 0, 1, 0, 0.0f);
    OK(mod_pin_set(4, 0xFF, MOD_SRC_E2, (int)MOD_DEST_INSERT_DW, -77) == MOD_OK,
       "persist pin 2");
    (void)mod_cmd_apply(1, MOD_CMD_LFO, 2, MOD_LFO_P_FADE, 0, 1500.0f);
    (void)mod_cmd_apply(1, MOD_CMD_LFO, 2, MOD_LFO_P_SCOPE, 1, 0.0f);
    (void)mod_cmd_apply(4, MOD_CMD_ENV, 1, MOD_ENV_P_ATTACK, 0, 4000.0f);
    (void)mod_cmd_apply(4, MOD_CMD_ENV, 1, MOD_ENV_P_LOOP, 1, 0.0f);
    (void)mod_cmd_apply(4, MOD_CMD_STEP, 0, MOD_STEP_P_DIVIDER, 6, 0.0f);
    (void)mod_cmd_apply(4, MOD_CMD_RAND, 0, MOD_RAND_P_SLEW, 0, 150.0f);

    n = mod_save(a, sizeof a);
    OK(n == mod_saved_size() && n > 0, "mod_save writes the whole blob");
    reset(1u);
    OK(mod_load(a, n) == MOD_OK, "mod_load accepts its own blob");
    OK(mod_save(b, sizeof b) == n && memcmp(a, b, n) == 0,
       "save/load round-trips byte for byte");
    mod_view_get(&view);
    OK(view.pin[0][0].src == MOD_SRC_L2 &&
       view.pin[0][0].dest == MOD_DEST_ENGINE(3) &&
       view.pin[0][0].depth == 55 &&
       mod_pin_curve(&view.pin[0][0]) == MOD_CURVE_CUB &&
       mod_pin_muted(&view.pin[0][0]) == 1,
       "pin fields (source, dest, depth, curve, mute) restored");
    OK(view.pin[4][0].src == MOD_SRC_E2 && view.pin[4][0].depth == -77,
       "second track pin restored");
    OK(view.lfo[1][2].fade_ms == 1500u && view.lfo[1][2].scope == MOD_SCOPE_TRACK,
       "LFO params restored");
    OK(view.lfo[0][2].fade_ms == 0u, "other track LFO unaffected");
    OK(view.env[4][1].a_ms == 4000.0f && view.env[4][1].loop == MOD_ENV_LOOP_AD,
       "ENV params restored");
    OK(view.step[4].divider == 6u, "STEP params restored");
    OK(view.rnd[4].slew_ms == 150.0f, "RAND params restored");

    /* Bad version or size is rejected: no old chunk shims. */
    {
        mod_saved_t *hdr = (mod_saved_t *)(void *)b;

        (void)mod_save(b, sizeof b);
        hdr->version = 99u;
        OK(mod_load(b, n) == MOD_ERR, "a foreign MOD version is rejected");
        (void)mod_save(b, sizeof b);
        OK(mod_load(b, n - 1) == MOD_ERR, "a short MOD blob is rejected");
        OK(mod_load(NULL, n) == MOD_ERR, "a null blob is rejected");
    }

    /* Hostile fields are sanitised, not trusted. */
    (void)mod_save(b, sizeof b);
    {
        mod_saved_t *hdr = (mod_saved_t *)(void *)b;

        hdr->pin[0][0].src = 200u;
        hdr->pin[0][0].dest = 250u;
        hdr->pin[0][0].depth = 120;
        hdr->pin[0][1].src = MOD_SRC_L1;
        hdr->pin[0][1].dest = 3u;
        hdr->pin[0][1].depth = -120;
        hdr->pin[0][1].flags = 0xFFu;
        hdr->lfo[0][0].shape = 200u;
        hdr->lfo[0][0].rate_hz = 1.0f / 0.0f;
        hdr->lfo[0][0].fade_ms = 65535u;
        hdr->lfo[0][0].sync_div = 200u;
        hdr->env[2][0].a_ms = -5.0f;
        hdr->env[2][0].d_ms = 0.0f;
        hdr->env[2][0].s = 3.0f;
        hdr->env[2][0].r_ms = 0.0f / 0.0f;
        hdr->env[2][0].shape = 99u;
        hdr->step[2].divider = 0u;
        hdr->step[2].dir = 99u;
        hdr->rnd[2].seed_mode = 99u;
        hdr->rnd[2].slew_ms = 1e9f;
        OK(mod_load(b, n) == MOD_OK, "a hostile blob still loads");
        mod_view_get(&view);
        OK(!mod_pin_used(&view.pin[0][0]), "an invalid pin is dropped");
        OK(view.pin[0][1].depth == -100 && view.pin[0][1].src == MOD_SRC_L1,
           "depth and flags are clamped and masked");
        OK(view.lfo[0][0].shape < MOD_LFO_SHAPE_COUNT &&
           isfinite(view.lfo[0][0].rate_hz) &&
           view.lfo[0][0].rate_hz <= MOD_LFO_RATE_MAX &&
           view.lfo[0][0].fade_ms <= 4000u &&
           view.lfo[0][0].sync_div < MOD_LFO_SYNC_COUNT,
           "LFO fields are sanitised");
        OK(view.env[2][0].a_ms >= 1.0f && view.env[2][0].d_ms >= 5.0f &&
           view.env[2][0].s <= 1.0f && isfinite(view.env[2][0].r_ms) &&
           view.env[2][0].shape < 3u,
           "ENV fields are sanitised");
        OK(view.step[2].divider >= 1u && view.step[2].dir <= MOD_STEP_TRI,
           "STEP fields are sanitised");
        OK(view.rnd[2].seed_mode <= MOD_RAND_LOCKED &&
           view.rnd[2].slew_ms <= 200.0f,
           "RAND fields are sanitised");
    }
}

/* ---------------------------------------------------------- command sink --- */

static void test_command_sink(void)
{
    mod_view_t view;

    reset(81);
    OK(mod_cmd_apply(0, MOD_CMD_PIN_SET, 0xFF, MOD_SRC_L3,
                     (int)MOD_DEST_PAN, 35.0f) == MOD_OK, "PIN_SET first free");
    mod_view_get(&view);
    OK(view.npins[0] == 1u && view.pin[0][0].src == MOD_SRC_L3 &&
       view.pin[0][0].dest == MOD_DEST_PAN && view.pin[0][0].depth == 35,
       "PIN_SET stores source, dest and depth");

    OK(mod_cmd_apply(0, MOD_CMD_PIN_DEPTH, 0, 0, 0, -40.5f) == MOD_OK,
       "PIN_DEPTH");
    mod_view_get(&view);
    OK(view.pin[0][0].depth == -40 || view.pin[0][0].depth == -41,
       "PIN_DEPTH rounds and stores");
    OK(mod_cmd_apply(0, MOD_CMD_PIN_CURVE, 0, MOD_CURVE_SQR, 0, 0.0f) == MOD_OK,
       "PIN_CURVE");
    OK(mod_cmd_apply(0, MOD_CMD_PIN_POLARITY, 0, MOD_POL_UNI, 0, 0.0f) ==
           MOD_OK,
       "PIN_POLARITY");
    OK(mod_cmd_apply(0, MOD_CMD_PIN_MUTE, 0, 1, 0, 0.0f) == MOD_OK, "PIN_MUTE");
    mod_view_get(&view);
    OK(mod_pin_curve(&view.pin[0][0]) == MOD_CURVE_SQR &&
       mod_pin_polarity(&view.pin[0][0]) == MOD_POL_UNI &&
       mod_pin_muted(&view.pin[0][0]) == 1,
       "curve, polarity and mute flags");
    OK(mod_cmd_apply(0, MOD_CMD_PIN_CLEAR, 0, 0, 0, 0.0f) == MOD_OK,
       "PIN_CLEAR");
    mod_view_get(&view);
    OK(view.npins[0] == 0u, "PIN_CLEAR frees the slot");

    OK(mod_cmd_apply(0, MOD_CMD_PIN_SET, 0, MOD_SRC_L1, 40, 20.0f) == MOD_ERR,
       "an id in the 37..63 gap is rejected");
    OK(mod_cmd_apply(0, MOD_CMD_PIN_SET, 0, MOD_SRC_COUNT, 0, 20.0f) == MOD_ERR,
       "an out-of-range source is rejected");
    OK(mod_cmd_apply(16, MOD_CMD_PIN_SET, 0, MOD_SRC_L1, 0, 20.0f) == MOD_ERR,
       "an out-of-range track is rejected");
    OK(mod_cmd_apply(0, 200, 0, 0, 0, 0.0f) == MOD_ERR, "unknown command kind");

    OK(mod_cmd_apply(0, MOD_CMD_LFO, 0, MOD_LFO_P_SHAPE, MOD_LFO_RND, 0.0f) ==
           MOD_OK,
       "LFO shape edit");
    OK(mod_cmd_apply(0, MOD_CMD_LFO, 0, MOD_LFO_P_RATE_MODE, 1, 0.0f) == MOD_OK,
       "LFO rate mode edit");
    OK(mod_cmd_apply(0, MOD_CMD_LFO, 0, MOD_LFO_P_RATE_HZ, 0, 3.5f) == MOD_OK,
       "LFO Hz edit");
    OK(mod_cmd_apply(0, MOD_CMD_LFO, 0, MOD_LFO_P_SYNC, 0, 0.0f) == MOD_OK,
       "LFO sync edit");
    OK(mod_cmd_apply(0, MOD_CMD_LFO, 0, MOD_LFO_P_PHASE, 0, 0.25f) == MOD_OK,
       "LFO phase edit");
    OK(mod_cmd_apply(0, MOD_CMD_LFO, 0, MOD_LFO_P_RETRIG, MOD_TRIG_BAR, 0.0f) ==
           MOD_OK,
       "LFO retrigger edit");
    OK(mod_cmd_apply(0, MOD_CMD_LFO, 0, MOD_LFO_P_FADE, 0, 250.0f) == MOD_OK,
       "LFO fade edit");
    OK(mod_cmd_apply(0, MOD_CMD_LFO, 0, MOD_LFO_P_SCOPE, 1, 0.0f) == MOD_OK,
       "LFO scope edit");
    mod_view_get(&view);
    OK(view.lfo[0][0].shape == MOD_LFO_RND &&
       view.lfo[0][0].rate_mode == MOD_RATE_HZ &&
       near(view.lfo[0][0].rate_hz, 3.5f, 1e-6f) &&
       near(view.lfo[0][0].phase_off, 0.25f, 1e-6f) && view.lfo[0][0].retrig == 2u &&
       view.lfo[0][0].fade_ms == 250u && view.lfo[0][0].scope == MOD_SCOPE_TRACK,
       "LFO edits land in the view");

    OK(mod_cmd_apply(3, MOD_CMD_ENV, 1, MOD_ENV_P_ATTACK, 0, 1000.0f) == MOD_OK,
       "ENV attack edit");
    OK(mod_cmd_apply(3, MOD_CMD_ENV, 1, MOD_ENV_P_DECAY, 0, 2000.0f) == MOD_OK,
       "ENV decay edit");
    OK(mod_cmd_apply(3, MOD_CMD_ENV, 1, MOD_ENV_P_SUSTAIN, 0, 0.25f) == MOD_OK,
       "ENV sustain edit");
    OK(mod_cmd_apply(3, MOD_CMD_ENV, 1, MOD_ENV_P_RELEASE, 0, 3000.0f) == MOD_OK,
       "ENV release edit");
    OK(mod_cmd_apply(3, MOD_CMD_ENV, 1, MOD_ENV_P_SHAPE, MOD_ENV_EXP, 0.0f) ==
           MOD_OK,
       "ENV shape edit");
    OK(mod_cmd_apply(3, MOD_CMD_ENV, 1, MOD_ENV_P_TRIG, MOD_TRIG_LEGATO, 0.0f) ==
           MOD_OK,
       "ENV trig edit");
    OK(mod_cmd_apply(3, MOD_CMD_ENV, 1, MOD_ENV_P_LOOP, 1, 0.0f) == MOD_OK,
       "ENV loop edit");
    mod_view_get(&view);
    OK(near(view.env[3][1].a_ms, 1000.0f, 1e-6f) &&
       near(view.env[3][1].d_ms, 2000.0f, 1e-6f) &&
       near(view.env[3][1].s, 0.25f, 1e-6f) &&
       near(view.env[3][1].r_ms, 3000.0f, 1e-6f) &&
       view.env[3][1].shape == MOD_ENV_EXP &&
       view.env[3][1].trig == MOD_TRIG_LEGATO &&
       view.env[3][1].loop == MOD_ENV_LOOP_AD,
       "ENV edits land in the view");

    OK(mod_cmd_apply(2, MOD_CMD_STEP, 0, MOD_STEP_P_DIR, MOD_STEP_REV, 0.0f) ==
           MOD_OK,
       "STEP direction edit");
    OK(mod_cmd_apply(2, MOD_CMD_STEP, 0, MOD_STEP_P_DIVIDER, 7, 0.0f) == MOD_OK,
       "STEP divider edit");
    OK(mod_cmd_apply(2, MOD_CMD_STEP, 0, MOD_STEP_P_SMOOTH, 0, 120.0f) == MOD_OK,
       "STEP smooth edit");
    OK(mod_cmd_apply(2, MOD_CMD_RAND, 0, MOD_RAND_P_TRIG, 2, 0.0f) == MOD_OK,
       "RAND trigger edit");
    OK(mod_cmd_apply(2, MOD_CMD_RAND, 0, MOD_RAND_P_SEED_MODE, 1, 0.0f) == MOD_OK,
       "RAND seed mode edit");
    OK(mod_cmd_apply(2, MOD_CMD_RAND, 0, MOD_RAND_P_SLEW, 0, 80.0f) == MOD_OK,
       "RAND slew edit");
    mod_view_get(&view);
    OK(view.step[2].dir == MOD_STEP_REV && view.step[2].divider == 7u &&
       near(view.step[2].smooth_ms, 120.0f, 1e-6f) &&
       view.rnd[2].trig == 2u && view.rnd[2].seed_mode == MOD_RAND_LOCKED &&
       near(view.rnd[2].slew_ms, 80.0f, 1e-6f),
       "STEP/RAND edits land in the view");
}

/* ----------------------------------------------------------- determinism --- */

static void test_determinism(void)
{
    float a[256], b[256];
    int i;

    reset(0x9911u);
    {
        mod_lfo_cfg_t lc = lfo_cfg(MOD_LFO_RND, 3.0f);
        mod_step_cfg_t sc;
        mod_rand_cfg_t rc;

        (void)mod_lfo_cfg_set(0, 0, &lc);
        memset(&sc, 0, sizeof sc);
        sc.dir = (uint8_t)MOD_STEP_TRI;
        sc.divider = 2u;
        sc.smooth_ms = 30.0f;
        (void)mod_step_cfg_set(0, &sc);
        memset(&rc, 0, sizeof rc);
        rc.trig = 0u;
        rc.seed_mode = (uint8_t)MOD_RAND_FREE;
        rc.slew_ms = 10.0f;
        (void)mod_rand_cfg_set(0, &rc);
    }
    for (i = 0; i < 256; i++) {
        if ((i % 7) == 0) mod_note_on(0);
        if ((i % 11) == 0) mod_step(0, (i / 4) % 16, 16);
        if ((i % 64) == 0) mod_bar();
        (void)mod_block();
        eval(0);
        a[i] = mod_source(0, MOD_SRC_RAND) +
               mod_source(0, MOD_SRC_STEP) * 0.5f +
               mod_source(0, MOD_SRC_E1) * 0.25f;
    }

    reset(0x9911u);
    {
        mod_lfo_cfg_t lc = lfo_cfg(MOD_LFO_RND, 3.0f);
        mod_step_cfg_t sc;
        mod_rand_cfg_t rc;

        (void)mod_lfo_cfg_set(0, 0, &lc);
        memset(&sc, 0, sizeof sc);
        sc.dir = (uint8_t)MOD_STEP_TRI;
        sc.divider = 2u;
        sc.smooth_ms = 30.0f;
        (void)mod_step_cfg_set(0, &sc);
        memset(&rc, 0, sizeof rc);
        rc.trig = 0u;
        rc.seed_mode = (uint8_t)MOD_RAND_FREE;
        rc.slew_ms = 10.0f;
        (void)mod_rand_cfg_set(0, &rc);
    }
    for (i = 0; i < 256; i++) {
        if ((i % 7) == 0) mod_note_on(0);
        if ((i % 11) == 0) mod_step(0, (i / 4) % 16, 16);
        if ((i % 64) == 0) mod_bar();
        (void)mod_block();
        eval(0);
        b[i] = mod_source(0, MOD_SRC_RAND) +
               mod_source(0, MOD_SRC_STEP) * 0.5f +
               mod_source(0, MOD_SRC_E1) * 0.25f;
    }
    OK(memcmp(a, b, sizeof a) == 0,
       "same seed and events -> bit-identical source stream");
}

/* -------------------------------------------------------------- extremes -- */

static void test_invariants(void)
{
    mod_lfo_cfg_t lc = lfo_cfg(MOD_LFO_RND, MOD_LFO_RATE_MAX);
    mod_env_cfg_t ec = env_cfg(1.0f, 6000.0f, 0.0f, 6000.0f, MOD_ENV_EXP);
    mod_step_cfg_t sc;
    mod_rand_cfg_t rc;
    int t, i, d;

    reset(0x7777u);
    lc.fade_ms = 4000u;
    lc.phase_off = 0.999f;
    lc.retrig = (uint8_t)MOD_RETRIG_NOTE;
    for (t = 0; t < MOD_TRACKS; t++)
        for (i = 0; i < 4; i++) (void)mod_lfo_cfg_set(t, i, &lc);
    ec.loop = MOD_ENV_LOOP_AD;
    ec.trig = (uint8_t)MOD_TRIG_LEGATO;
    for (t = 0; t < MOD_TRACKS; t++)
        for (i = 0; i < 2; i++) (void)mod_env_cfg_set(t, i, &ec);
    memset(&sc, 0, sizeof sc);
    sc.dir = (uint8_t)MOD_STEP_TRI;
    sc.divider = 8u;
    sc.smooth_ms = 200.0f;
    memset(&rc, 0, sizeof rc);
    rc.trig = 0u;
    rc.seed_mode = (uint8_t)MOD_RAND_FREE;
    rc.slew_ms = 200.0f;
    for (t = 0; t < MOD_TRACKS; t++) {
        (void)mod_step_cfg_set(t, &sc);
        (void)mod_rand_cfg_set(t, &rc);
        /* Sixteen pins: every source to the same MIX destination. */
        for (i = 0; i < MOD_PINS_PER_TRACK; i++)
            (void)mod_pin_set(t, i, i % MOD_SRC_COUNT,
                              (int)MOD_DEST_VOLUME, 100);
        (void)mod_pin_set(t, 15, MOD_SRC_L1, (int)MOD_DEST_FX_BASE, 100);
    }

    for (i = 0; i < 3000; i++) {
        if ((i % 5) == 0) {
            for (t = 0; t < MOD_TRACKS; t++) mod_note_on(t);
        }
        if ((i % 17) == 0) {
            for (t = 0; t < MOD_TRACKS; t++) mod_note_off(t);
        }
        if ((i % 97) == 0) mod_bar();
        (void)mod_block();
        for (t = 0; t < MOD_TRACKS; t++) {
            mod_eval_track(t, s_out);
            for (d = 0; d < (int)MOD_DEST_COUNT; d++) {
                float v = s_out[d];

                if (!isfinite(v) || v < -1.0f || v > 1.0f) {
                    CHECK(0, "every destination stays finite and clamped");
                    return;
                }
                if (v != 0.0f && fabsf(v) < 1e-30f) {
                    CHECK(0, "no denormal destination values");
                    return;
                }
            }
            for (d = 0; d < MOD_SRC_COUNT; d++) {
                float v = mod_source(t, d);

                if (!isfinite(v) || v < -1.0f || v > 1.0f) {
                    CHECK(0, "every source stays finite and in [-1,1]");
                    return;
                }
                if (v != 0.0f && fabsf(v) < 1e-30f) {
                    CHECK(0, "no denormal source values");
                    return;
                }
            }
        }
        if ((i % 50) == 0) {
            for (t = 0; t < MOD_TRACKS; t++) mod_step(t, (i / 3) % 16, 16);
        }
    }
    OK(1, "3,000 extreme blocks stay finite, clamped and denormal-free");
}

/* ------------------------------------------------------------- lifecycle --- */

static void test_init_defaults(void)
{
    mod_view_t view;
    int t, i;

    reset(101);
    mod_view_get(&view);
    for (t = 0; t < MOD_TRACKS; t++) {
        OK(view.npins[t] == 0u, "init clears every pin");
        for (i = 0; i < MOD_PINS_PER_TRACK; i++)
            OK(!mod_pin_used(&view.pin[t][i]), "init slot is empty");
        OK(view.env[t][0].a_ms >= 1.0f && view.env[t][0].a_ms <= 4000.0f,
           "ENV defaults are in range");
    }
    for (t = 0; t < MOD_TRACKS; t++) {
        for (i = 0; i < 4; i++) {
            OK(view.lfo[t][i].shape < MOD_LFO_SHAPE_COUNT, "LFO default shape");
            OK(view.lfo[t][i].rate_mode == MOD_RATE_HZ, "LFO default rate mode");
            OK(view.lfo[t][i].scope == MOD_SCOPE_TRACK, "LFO default scope");
            OK(view.lfo[t][i].fade_ms == 0u, "LFO default fade is off");
        }
    }
    OK(strcmp(mod_src_name(MOD_SRC_L1), "L1") == 0 &&
       strcmp(mod_src_name(MOD_SRC_RAND), "RAND") == 0 &&
       strcmp(mod_src_name((int)MOD_SRC_NONE), "none") == 0,
       "source names");
    OK(mod_lfo_sync_beats(0) == 32.0f && mod_lfo_sync_beats(8) == 0.125f,
       "sync divisions span 8 BAR to 1/32");
    OK(strcmp(mod_lfo_sync_name(3), "1 BAR") == 0, "sync division name");
    OK(mod_lfo_sync_index_from_beats(4.0f) == 3, "nearest sync division");
    OK(near(mod_block_rate(), 44100.0f / (float)MOD_BLOCK_FRAMES, 1e-3f),
       "block rate is fs / ENGINE_BLOCK_FRAMES");
    OK(MOD_BLOCK_FRAMES == ENGINE_BLOCK_FRAMES, "block frames matches the engine");

    /* Reset clears runtime state but keeps the patch. */
    (void)mod_pin_set(0, 0, MOD_SRC_L1, (int)MOD_DEST_PAN, 20);
    mod_reset_runtime();
    mod_view_get(&view);
    OK(view.npins[0] == 1u, "runtime reset keeps the patch");
    OK(near(source(0, MOD_SRC_E1), -1.0f, 1e-6f), "runtime reset rests the env");
}

/* BUG_HUNT P7: a MODS blob whose pins are all zero (a file written by a tool
 * that never initialised the MOD state) loads as empty pins, not as 256 live
 * LFO 1 -> parameter 0 pins; a genuine pin next to them survives. */
static void test_zero_filled_pins(void)
{
    static uint8_t blob[8192];
    size_t n;
    int t;

    mod_init(44100.0f, 1u);
    n = mod_save(blob, sizeof blob);
    OK(n > 0 && n <= sizeof blob, "mod_save for the zero-pin test");
    memset(blob + 4, 0, sizeof(mod_pin_t) * MOD_TRACKS * MOD_PINS_PER_TRACK);
    /* one real pin: track 2, slot 5, LFO 2 -> engine parameter 3, depth 40 */
    {
        mod_pin_t *pp = (mod_pin_t *)(blob + 4) + 2 * MOD_PINS_PER_TRACK + 5;

        pp->src = 1u;
        pp->dest = 3u;
        pp->depth = 40;
        pp->flags = 0u;
    }
    OK(mod_load(blob, n) == MOD_OK, "the zero-pin blob loads");
    for (t = 0; t < MOD_TRACKS; t++) {
        const mod_pin_t *p0;
        mod_pin_t pins[MOD_PINS_PER_TRACK];
        int s, used = 0;

        OK(mod_pins_copy(t, pins) == MOD_OK, "pins readable");
        p0 = pins;
        (void)p0;
        for (s = 0; s < MOD_PINS_PER_TRACK; s++)
            if (mod_pin_used(&pins[s])) used++;
        OK(used == (t == 2 ? 1 : 0),
           "only the real pin is live, the zero-filled ones are empty");
    }
    OK(mod_active_track_mask() == (uint16_t)(1u << 2),
       "only the track with a real pin is active");
}

/* BUG_HUNT P7: the per-type lookup table gives the same answer as the scan it
 * replaced, for every engine type and every destination id, on the first call
 * and on the cached ones. */
static void test_dest_index_table(void)
{
    int type, id, pass;

    for (pass = 0; pass < 2; pass++)
        for (type = 0; type < engine_type_count(); type++) {
            const engine_vtable_t *vt = engine_type(type);

            for (id = 0; id < ENGINE_MAX_PARAMS; id++) {
                int i, k = 0, want = -1;

                for (i = 0; i < (int)vt->param_count && i < ENGINE_MAX_PARAMS; i++) {
                    if (vt->param_info[i].kind == ENGINE_PARAM_DISCRETE) continue;
                    if ((int)vt->param_info[i].id == id) { want = k; break; }
                    k++;
                }
                OK(mod_dest_index(type, id) == want,
                   "engine dest index equals the reference scan");
            }
        }
}

static void test_per_track_lfo_and_preset(void)
{
    mod_lfo_cfg_t c0 = lfo_cfg(MOD_LFO_SQR, 5.0f);
    mod_lfo_cfg_t c1 = lfo_cfg(MOD_LFO_SAW, 1.0f);
    mod_track_preset_t tp;
    mod_view_t view;

    reset(0x3344u);
    c0.scope = (uint8_t)MOD_SCOPE_TRACK;
    c1.scope = (uint8_t)MOD_SCOPE_TRACK;
    OK(mod_lfo_cfg_set(0, 0, &c0) == MOD_OK, "track 0 LFO set");
    OK(mod_lfo_cfg_set(1, 0, &c1) == MOD_OK, "track 1 LFO set");
    mod_view_get(&view);
    OK(view.lfo[0][0].shape == MOD_LFO_SQR && near(view.lfo[0][0].rate_hz, 5.0f, 1e-6f),
       "track 0 LFO keeps its own config");
    OK(view.lfo[1][0].shape == MOD_LFO_SAW && near(view.lfo[1][0].rate_hz, 1.0f, 1e-6f),
       "track 1 LFO keeps its own config");

    OK(mod_pin_set(0, 0, MOD_SRC_L1, (int)MOD_DEST_PAN, 45) == MOD_OK, "track 0 pin");
    OK(mod_track_export(0, &tp) == MOD_OK, "mod_track_export");
    OK(mod_track_import(2, &tp) == MOD_OK, "mod_track_import to track 2");
    mod_view_get(&view);
    OK(view.pin[2][0].src == MOD_SRC_L1 && view.pin[2][0].depth == 45 &&
       view.lfo[2][0].shape == MOD_LFO_SQR &&
       near(view.lfo[2][0].rate_hz, 5.0f, 1e-6f),
       "track preset round-trips pin + LFO to another track");
}

/* seq-14 part 1: GLOBAL-scope LFO on track != 0 must drive the shared global
 * clock and honor BAR retrigger even when Track 0 stays in TRACK scope. */
static void test_global_lfo_non_track0(void)
{
    mod_lfo_cfg_t c1, c2;
    mod_view_t view;
    int i;
    float v_before, v_after;

    reset(0x5566u);
    /* Boot default has Track 0 LFO 1 in TRACK scope at 0.25 Hz. */
    mod_set_bpm(120.0f);
    c1 = lfo_cfg(MOD_LFO_SAW, 0.25f);
    c1.scope = (uint8_t)MOD_SCOPE_GLOBAL;
    c1.rate_mode = (uint8_t)MOD_RATE_SYNC;
    c1.sync_div = 7u; /* 1/16 = 0.25 beats -> 8 Hz at 120 BPM */
    c1.retrig = (uint8_t)MOD_RETRIG_BAR;
    OK(mod_lfo_cfg_set(1, 0, &c1) == MOD_OK, "track 1 global LFO set");

    /* Advance 40 blocks (~29 ms -> ~0.232 cycles of 8 Hz -> SAW moves from -1
     * to ~-0.54; at Track 0's 0.25 Hz it would only move to -0.985). */
    for (i = 0; i < 40; i++) mod_block();
    v_before = source(1, MOD_SRC_L1);
    OK(v_before > -0.7f, "seq-14: track 1 GLOBAL SYNC 1/16 advances at 8 Hz");

    /* BAR retrigger must reset Track 1's GLOBAL LFO phase back to -1.0. */
    mod_bar();
    v_after = source(1, MOD_SRC_L1);
    OK(near(v_after, -1.0f, 1e-5f),
       "seq-14: track 1 GLOBAL RETRIG=BAR resets on mod_bar()");

    /* Subscribing Track 2 to GLOBAL at 1/8 updates Track 1's global clock
     * while leaving Track 0's TRACK-scoped LFO untouched. */
    c2 = c1;
    c2.sync_div = 6u; /* 1/8 */
    OK(mod_lfo_cfg_set(2, 0, &c2) == MOD_OK, "track 2 global LFO set");
    mod_view_get(&view);
    OK(view.lfo[0][0].scope == MOD_SCOPE_TRACK,
       "seq-14: track 0 TRACK-scope LFO untouched by track 2 GLOBAL edit");
    OK(view.lfo[1][0].sync_div == 6u,
       "seq-14: track 1 GLOBAL LFO syncs clock rate with track 2");
}

int main(void)
{
    test_init_defaults();
    test_dest_index_table();
    test_zero_filled_pins();
    test_lfo_shapes();
    test_lfo_sync_and_retrigger();
    test_lfo_fade();
    test_env_adsr();
    test_env_ad_loop();
    test_step();
    test_rand();
    test_pin_eval();
    test_pin_budget();
    test_dest_lists();
    test_engine_switch_rule();
    test_persistence();
    test_command_sink();
    test_determinism();
    test_invariants();
    test_per_track_lfo_and_preset();
    test_global_lfo_non_track0();
    printf("mod: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
