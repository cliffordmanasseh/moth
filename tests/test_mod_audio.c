/* Host test for the block-rate MOD application layer (apps/composer/
 * mod_audio.c): smoothing, base preservation, enum exclusion, track
 * independence, engine-switch cleanup, zero-pin bit-identity, mixer/sends/FX
 * application and determinism.  The source side is injected so the test can
 * drive exact M_d ramps; tests/mod/test_mod_matrix.c covers the matrix. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "engine.h"
#include "fx/fx.h"
#include "mod_audio.h"
#include "seq/mod/mod.h"

static int checks, failures;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

#define BLOCK ENGINE_BLOCK_FRAMES
#define SR 44100.0f

typedef struct {
    int npins[16];
    float v[16][MOD_AUDIO_DEST_COUNT];
} ev_t;

static int ev_eval(void *user, int track, float out[MOD_AUDIO_DEST_COUNT])
{
    ev_t *e = user;

    if (track < 0 || track >= 16) return 0;
    if (e->npins[track] <= 0) return 0;
    memcpy(out, e->v[track], sizeof e->v[track]);
    return e->npins[track];
}

typedef struct {
    engine_t e;
    fx_t fx;
    mod_audio_t m;
    ev_t ev;
} rig_t;

static void rig_note(rig_t *r, int track, int note)
{
    engine_note_on(&r->e, track, note, 1.0f);
}

static void rig_render(rig_t *r, float *l, float *rr, int blocks)
{
    int i;

    for (i = 0; i < blocks; i++) {
        float bl[BLOCK], br[BLOCK];

        engine_render_raw(&r->e, bl, br, BLOCK);
        if (l) memcpy(l + i * BLOCK, bl, sizeof bl);
        if (rr) memcpy(rr + i * BLOCK, br, sizeof br);
    }
}

static void rig_init(rig_t *r, int hook)
{
    engine_config_t cfg;

    memset(r, 0, sizeof *r);
    engine_config_defaults(&cfg);
    cfg.sample_rate = SR;
    cfg.max_voices = 32;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.seed = 0x1234u;
    CHECK(engine_init(&r->e, &cfg) == 0, "engine init");
    engine_set_type(&r->e, 0, ENGINE_ID_WAVETABLE);
    engine_set_type(&r->e, 1, ENGINE_ID_WAVETABLE);
    engine_set_volume(&r->e, 0, 0.8f);
    engine_set_volume(&r->e, 1, 0.8f);
    engine_set_pan(&r->e, 0, 0.0f);
    engine_set_pan(&r->e, 1, 0.0f);
    engine_flush_params(&r->e);
    fx_init(&r->fx);
    mod_audio_init(&r->m, &r->e, &r->fx);
    mod_audio_set_eval(&r->m, ev_eval, &r->ev);
    if (hook) engine_set_block_hook(&r->e, mod_audio_block, &r->m);
}

static int wt_id(const char *name)
{
    const engine_vtable_t *vt = engine_type(ENGINE_ID_WAVETABLE);
    int i;

    for (i = 0; i < (int)vt->param_count; i++)
        if (strcmp(vt->param_info[i].name, name) == 0)
            return vt->param_info[i].id;
    return -1;
}

static float rms(const float *x, int n)
{
    float s = 0.0f;
    int i;

    for (i = 0; i < n; i++) s += x[i] * x[i];
    return sqrtf(s / (float)n);
}

/* L1 -> continuous engine parameter: a full-scale ramp step must be slewed
 * and must return to the base when the pin is cleared. */
static void test_sweep_and_return(void)
{
    rig_t r;
    int id = wt_id("o1_pos");
    float base, prev, max_delta = 0.0f;
    int i, k;

    rig_init(&r, 1);
    engine_param(&r.e, 0, id, 0.35f);
    rig_note(&r, 0, 60);
    {
        int settle;

        for (settle = 0; settle < 32; settle++) {
            float l[BLOCK], rr[BLOCK];

            engine_render_raw(&r.e, l, rr, BLOCK);
        }
    }
    base = engine_param_value(&r.e, 0, id);
    CHECK(fabsf(base - 0.35f) < 1.0e-4f, "base settled");
    r.ev.npins[0] = 1;
    r.ev.v[0][id] = 0.6f;
    prev = base;
    for (k = 0; k < 40; k++) {
        float l[BLOCK], rr[BLOCK];
        float v;

        engine_render_raw(&r.e, l, rr, BLOCK);
        v = engine_modulated_value(&r.e, 0, id);
        if (k > 0) {
            float d = fabsf(v - prev);

            if (d > max_delta) max_delta = d;
        }
        prev = v;
        for (i = 0; i < BLOCK; i++)
            CHECK(isfinite(l[i]) && isfinite(rr[i]), "sweep output finite");
    }
    /* The one-pole never steps more than MOD_AUDIO_SLEW of the full range. */
    CHECK(max_delta <= MOD_AUDIO_SLEW + 1.0e-5f, "slew bound per block");
    CHECK(engine_modulated_value(&r.e, 0, id) > base + 0.3f,
          "modulation reached the destination");
    CHECK(engine_param_value(&r.e, 0, id) == base, "base value untouched");
    CHECK(r.e.tracks[0].params_target[id] == 0.35f,
          "user base target untouched");

    /* Clear the pin: the overlay must glide back and then detach. */
    r.ev.npins[0] = 0;
    for (k = 0; k < 64; k++) {
        float l[BLOCK], rr[BLOCK];

        engine_render_raw(&r.e, l, rr, BLOCK);
    }
    CHECK(!engine_mod_active(&r.e, 0), "overlay detached after clear");
    CHECK(fabsf(engine_modulated_value(&r.e, 0, id) - 0.35f) < 1.0e-4f,
          "cleared pin returns to base");
    {
        float snap[MOD_AUDIO_DEST_COUNT];

        mod_audio_snapshot(&r.m, 0, snap);
        CHECK(snap[id] == 0.0f, "snapshot is zero after the pin clears");
    }
}

/* A discrete (enum) destination is excluded: its effective value must stay
 * on the base value for every block. */
static void test_enum_stable(void)
{
    rig_t r;
    int id = wt_id("o1_table");
    float base;
    int k;

    rig_init(&r, 1);
    base = engine_param_value(&r.e, 0, id);
    rig_note(&r, 0, 60);
    r.ev.npins[0] = 1;
    r.ev.v[0][id] = 1.0f;
    for (k = 0; k < 32; k++) {
        float l[BLOCK], rr[BLOCK];

        engine_render_raw(&r.e, l, rr, BLOCK);
        CHECK(engine_modulated_value(&r.e, 0, id) == base,
              "enum destination does not wobble");
    }
}

/* A track with no pins must be bit-identical to a build with no MOD hook. */
static void test_zero_pin_bit_identical(void)
{
    rig_t a, b;
    float la[16 * BLOCK], ra[16 * BLOCK];
    float lb[16 * BLOCK], rb[16 * BLOCK];

    rig_init(&a, 1);
    rig_init(&b, 0);
    rig_note(&a, 0, 60);
    rig_note(&b, 0, 60);
    rig_render(&a, la, ra, 16);
    rig_render(&b, lb, rb, 16);
    CHECK(memcmp(la, lb, sizeof la) == 0, "left bit-identical with no pins");
    CHECK(memcmp(ra, rb, sizeof ra) == 0, "right bit-identical with no pins");
}

/* VOLUME, PAN and SEND A must change the output/state and return. */
static void test_mixer_and_sends(void)
{
    rig_t r;
    float l0[8 * BLOCK], l1[8 * BLOCK];
    float r0[8 * BLOCK], r1[8 * BLOCK];
    int k;

    rig_init(&r, 1);
    rig_note(&r, 0, 60);
    rig_render(&r, NULL, NULL, 16);      /* settle the amp attack */
    rig_render(&r, l0, r0, 8);

    r.ev.npins[0] = 3;
    r.ev.v[0][MOD_AUDIO_VOLUME] = -0.5f;
    r.ev.v[0][MOD_AUDIO_PAN] = -0.8f;
    r.ev.v[0][MOD_AUDIO_SEND_A] = 0.5f;
    rig_render(&r, l1, r1, 8);
    CHECK(rms(l1, 8 * BLOCK) < rms(l0, 8 * BLOCK), "volume mod lowers the level");
    CHECK(engine_modulated_pan(&r.e, 0) < -0.3f, "pan modulation applied");
    CHECK(r.fx.trk_sends[0].send_a_mod > 0.2f, "send A mod applied");
    CHECK(r.fx.trk_sends[0].send_a == 0.0f, "stored send A base untouched");

    /* Clear: overlay and send offset return to zero. */
    r.ev.npins[0] = 0;
    for (k = 0; k < 64; k++) {
        float l[BLOCK], rr[BLOCK];

        engine_render_raw(&r.e, l, rr, BLOCK);
    }
    CHECK(r.fx.trk_sends[0].send_a_mod == 0.0f, "send A returns to base");
    CHECK(engine_modulated_pan(&r.e, 0) == 0.0f, "pan returns to base");
    CHECK(engine_modulated_volume(&r.e, 0) > 0.7f, "volume returns to base");
}

/* Insert D/W + P1 and the ducker threshold are applied through the FX
 * overlay without editing the stored base. */
static void test_track_fx(void)
{
    rig_t r;
    float base_mix, base_p0;
    int k;

    rig_init(&r, 1);
    /* OVERDRIVE: P1 = drive %, D/W = slot 5 (see fx_insert). */
    CHECK(fx_insert_control_prepare_track(0, FX_INS_OVERDRIVE,
                                          (const float[]){35.0f, 0.0f, 0.0f,
                                                          7000.0f, 100.0f},
                                          5, 0) == FX_INS_OK,
          "insert prepared");
    fx_insert_audio_sync(&r.fx);
    base_mix = r.fx.trk_ins[0].mix;
    base_p0 = r.fx.trk_ins[0].p[0];
    rig_note(&r, 0, 60);
    r.ev.npins[0] = 2;
    r.ev.v[0][MOD_AUDIO_INS_MIX] = -0.5f;
    r.ev.v[0][MOD_AUDIO_INS_P1] = 0.5f;
    r.ev.v[0][MOD_AUDIO_DUCK_THRS] = 0.25f;
    for (k = 0; k < 24; k++) {
        float l[BLOCK], rr[BLOCK];

        engine_render_raw(&r.e, l, rr, BLOCK);
    }
    CHECK(r.fx.trk_ins[0].mix == base_mix, "insert base D/W untouched");
    CHECK(r.fx.trk_ins[0].mix_mod < -0.2f, "insert D/W modulated");
    CHECK(r.fx.trk_ins[0].p[0] != base_p0, "insert P1 re-prepared");
    CHECK(r.fx.trk_comp[0].threshold_mod_db > 1.0f,
          "ducker threshold modulated");

    r.ev.npins[0] = 0;
    for (k = 0; k < 64; k++) {
        float l[BLOCK], rr[BLOCK];

        engine_render_raw(&r.e, l, rr, BLOCK);
    }
    CHECK(r.fx.trk_ins[0].mix_mod == 0.0f, "insert D/W returns to base");
    CHECK(r.fx.trk_ins[0].p[0] == base_p0, "insert P1 returns to base");
    CHECK(r.fx.trk_comp[0].threshold_mod_db == 0.0f,
          "ducker threshold returns to base");
}

/* T00 pins must not touch T01, and an engine switch must not leave an old
 * parameter id modulated. */
static void test_independence_and_switch(void)
{
    rig_t a, b;
    float la[8 * BLOCK], ra[8 * BLOCK];
    float lb[8 * BLOCK], rb[8 * BLOCK];
    int pos = wt_id("o1_pos");
    int k;

    rig_init(&a, 1);
    rig_init(&b, 1);
    rig_note(&a, 1, 64);
    rig_note(&b, 1, 64);
    a.ev.npins[0] = 1;
    a.ev.v[0][pos] = 0.9f;
    rig_render(&a, la, ra, 8);
    rig_render(&b, lb, rb, 8);
    CHECK(memcmp(la, lb, sizeof la) == 0, "T00 pins do not affect T01");
    CHECK(memcmp(ra, rb, sizeof ra) == 0, "T00 pins do not affect T01 (R)");

    /* Engine switch on the modulated track.  Start on SAMPLE with a
     * destination (grain_shape, id 33) that the FM engine does not have;
     * after the switch the pin must contribute nothing. */
    {
        int smp_id = 32;      /* a continuous sampler-only id */
        int l;

        engine_set_type(&a.e, 0, ENGINE_ID_SAMPLE);
        for (l = 0; l < 8; l++) {
            float bl[BLOCK], br2[BLOCK];

            engine_render_raw(&a.e, bl, br2, BLOCK);
        }
        a.ev.npins[0] = 1;
        memset(a.ev.v[0], 0, sizeof a.ev.v[0]);
        a.ev.v[0][smp_id] = 0.9f;
        for (k = 0; k < 8; k++) {
            float bl[BLOCK], br2[BLOCK];

            engine_render_raw(&a.e, bl, br2, BLOCK);
        }
        CHECK(engine_param_info(ENGINE_ID_SAMPLE, smp_id) != NULL &&
              engine_param_info(ENGINE_ID_SAMPLE, smp_id)->kind ==
                  ENGINE_PARAM_CONTINUOUS, "SAMPLE destination exists");
        CHECK(engine_param_info(ENGINE_ID_FM, smp_id) == NULL,
              "FM lacks the SAMPLE destination id");
        CHECK(engine_modulated_value(&a.e, 0, smp_id) !=
              engine_param_value(&a.e, 0, smp_id),
              "SAMPLE destination was modulated");
        engine_set_type(&a.e, 0, ENGINE_ID_FM);
        for (k = 0; k < 8; k++) {
            float bl[BLOCK], br2[BLOCK];

            engine_render_raw(&a.e, bl, br2, BLOCK);
        }
        CHECK(engine_modulated_value(&a.e, 0, smp_id) ==
              engine_param_value(&a.e, 0, smp_id),
              "engine switch does not leave the old id modulated");
    }
}

/* Real matrix pins (ui/mod-core model) through the default evaluator. */
static void rig_matrix(rig_t *r)
{
    rig_init(r, 1);
    mod_audio_set_eval(&r->m, NULL, NULL);
    mod_init(SR, 0x1234u);
    mod_audio_reset(&r->m);
}

static void run_blocks(rig_t *r, int n)
{
    int k;

    for (k = 0; k < n; k++) {
        float l[BLOCK], rr[BLOCK];

        engine_render_raw(&r->e, l, rr, BLOCK);
    }
}

/* L1 -> a continuous engine parameter is a smooth block-rate sweep and the
 * cleared pin returns to the user's base. */
static void test_matrix_l1_sweep(void)
{
    rig_t r;
    mod_lfo_cfg_t lc;
    int id = wt_id("o1_pos");
    float prev, lo = 1.0f, hi = -1.0f, max_delta = 0.0f;
    int k;

    rig_matrix(&r);
    memset(&lc, 0, sizeof lc);
    lc.shape = MOD_LFO_SAW;
    lc.rate_mode = MOD_RATE_HZ;
    lc.rate_hz = 2.0f;
    lc.scope = MOD_SCOPE_GLOBAL;
    CHECK(mod_lfo_cfg_set(0, 0, &lc) == MOD_OK, "LFO config accepted");
    engine_param(&r.e, 0, id, 0.5f);
    run_blocks(&r, 2);
    CHECK(mod_pin_set(0, 0, MOD_SRC_L1, MOD_DEST_ENGINE(id), 60) == MOD_OK,
          "L1 -> engine pin patched");
    rig_note(&r, 0, 60);
    prev = engine_modulated_value(&r.e, 0, id);
    for (k = 0; k < 128; k++) {
        float v;

        run_blocks(&r, 1);
        v = engine_modulated_value(&r.e, 0, id);
        if (v < lo) lo = v;
        if (v > hi) hi = v;
        if (k > 0 && fabsf(v - prev) > max_delta) max_delta = fabsf(v - prev);
        prev = v;
        CHECK(isfinite(v), "L1 sweep effective value finite");
    }
    CHECK(hi - lo > 0.15f, "L1 sweep moves the destination");
    CHECK(max_delta <= MOD_AUDIO_SLEW + 1.0e-5f, "L1 sweep block slope bound");
    CHECK(r.e.tracks[0].params_target[id] == 0.5f, "L1 base untouched");

    CHECK(mod_pin_clear(0, 0) == MOD_OK, "L1 pin cleared");
    run_blocks(&r, 64);
    CHECK(fabsf(engine_modulated_value(&r.e, 0, id) - 0.5f) < 1.0e-4f,
          "L1 clear returns to base");
    CHECK(!engine_mod_active(&r.e, 0), "L1 overlay detached");
}

/* E1 -> engine and RAND -> PAN, VOLUME and SEND A. */
static void test_matrix_env_rand_mix(void)
{
    rig_t r;
    mod_env_cfg_t ec;
    mod_rand_cfg_t rc;
    int id = wt_id("o1_pos");

    rig_matrix(&r);
    memset(&ec, 0, sizeof ec);
    ec.a_ms = 1.0f;
    ec.d_ms = 10.0f;
    ec.s = 1.0f;
    ec.r_ms = 50.0f;
    ec.shape = MOD_ENV_LIN;
    ec.trig = MOD_TRIG_RETRIG;
    CHECK(mod_env_cfg_set(0, 0, &ec) == MOD_OK, "E1 config accepted");
    engine_param(&r.e, 0, id, 0.2f);
    CHECK(mod_pin_set(0, 0, MOD_SRC_E1, MOD_DEST_ENGINE(id), 50) == MOD_OK,
          "E1 -> engine pin patched");
    rig_note(&r, 0, 60);
    mod_note_on(0);
    run_blocks(&r, 32);
    CHECK(engine_modulated_value(&r.e, 0, id) > 0.4f,
          "E1 sustain drives the destination");

    mod_init(SR, 0x1234u);
    mod_audio_reset(&r.m);
    memset(&rc, 0, sizeof rc);
    rc.trig = 1;                    /* NOTE */
    rc.seed_mode = MOD_RAND_FREE;
    CHECK(mod_rand_cfg_set(0, &rc) == MOD_OK, "RAND config accepted");
    CHECK(mod_pin_set(0, 0, MOD_SRC_RAND, MOD_DEST_PAN, 80) == MOD_OK,
          "RAND -> PAN pin patched");
    mod_note_on(0);
    run_blocks(&r, 32);
    CHECK(fabsf(engine_modulated_pan(&r.e, 0)) > 0.02f,
          "RAND modulates PAN");
    CHECK(r.e.tracks[0].pan_target == 0.0f, "PAN base untouched");

    mod_init(SR, 0x1234u);
    mod_audio_reset(&r.m);
    CHECK(mod_pin_set(0, 0, MOD_SRC_L1, MOD_DEST_VOLUME, -60) == MOD_OK,
          "L1 -> VOLUME pin patched");
    CHECK(mod_pin_set(0, 1, MOD_SRC_L1, MOD_DEST_SEND_A, 70) == MOD_OK,
          "L1 -> SEND A pin patched");
    run_blocks(&r, 16);
    CHECK(fabsf(engine_modulated_volume(&r.e, 0) -
                r.e.tracks[0].volume_target) > 0.05f,
          "VOLUME modulation applied");
    CHECK(r.fx.trk_sends[0].send_a_mod != 0.0f,
          "SEND A modulation applied");
    CHECK(r.fx.trk_sends[0].send_a == 0.0f, "SEND A base untouched");
}

/* Same seed and events render bit-identically. */
static void test_determinism(void)
{
    rig_t a, b;
    float la[16 * BLOCK], ra[16 * BLOCK];
    float lb[16 * BLOCK], rb[16 * BLOCK];
    int pos = wt_id("o1_pos");

    rig_init(&a, 1);
    rig_init(&b, 1);
    a.ev.npins[0] = b.ev.npins[0] = 1;
    a.ev.v[0][pos] = b.ev.v[0][pos] = 0.4f;
    a.ev.v[0][MOD_AUDIO_PAN] = b.ev.v[0][MOD_AUDIO_PAN] = -0.3f;
    rig_note(&a, 0, 60);
    rig_note(&b, 0, 60);
    rig_render(&a, la, ra, 16);
    rig_render(&b, lb, rb, 16);
    CHECK(memcmp(la, lb, sizeof la) == 0, "deterministic left");
    CHECK(memcmp(ra, rb, sizeof ra) == 0, "deterministic right");
}

/* BUG_HUNT P7: the MOD pass of one block is time-capped.  A fake counter
 * advances 10,000 per read; with a 25,000 cap a block serves 3 tracks, the
 * next block starts where it stopped, and every track is reached. */
static uint32_t s_fake_clock;
static uint32_t fake_cycles(void)
{
    s_fake_clock += 10000u;
    return s_fake_clock;
}

static int served_tracks(const rig_t *r)
{
    int t, n = 0;

    for (t = 0; t < 16; t++)
        if (r->fx.trk_sends[t].send_a_mod != 0.0f) n++;
    return n;
}

static void test_cycle_cap(void)
{
    static rig_t r;
    int t, b;

    rig_init(&r, 0);
    for (t = 0; t < 16; t++) {
        r.ev.npins[t] = 1;
        r.ev.v[t][MOD_AUDIO_SEND_A] = 0.5f;
    }
    r.m.cycles = fake_cycles;
    r.m.cap = 25000u;
    mod_audio_block(&r.m, BLOCK);
    CHECK(served_tracks(&r) == 3, "a capped block serves only the tracks that fit");
    CHECK(r.m.capped == 1u, "the capped block is counted");
    for (b = 0; b < 8; b++) mod_audio_block(&r.m, BLOCK);
    CHECK(served_tracks(&r) == 16, "the next blocks reach every track");

    rig_init(&r, 0);
    for (t = 0; t < 16; t++) {
        r.ev.npins[t] = 1;
        r.ev.v[t][MOD_AUDIO_SEND_A] = 0.5f;
    }
    mod_audio_block(&r.m, BLOCK);
    CHECK(served_tracks(&r) == 16 && r.m.capped == 0u,
          "no counter, no cap: all 16 tracks in one block");
}


/* ------------------------------------------------------ block-prep mode -- */

/* One 128-frame callback: the audio renders MOD_PREP_HORIZON blocks, then
 * the control PendSV runs the prep (as on the board). */
static void prep_callback(rig_t *r, float *vals, int id, int *k)
{
    uint32_t i;

    for (i = 0; i < MOD_PREP_HORIZON; i++) {
        run_blocks(r, 1);
        if (vals && k) vals[(*k)++] = engine_modulated_value(&r->e, 0, id);
    }
    (void)mod_audio_prep_run(&r->m, MOD_PREP_HORIZON + MOD_PREP_CATCHUP);
}

static void l1_patch(rig_t *r, int id)
{
    mod_lfo_cfg_t lc;

    memset(&lc, 0, sizeof lc);
    lc.shape = MOD_LFO_SAW;
    lc.rate_mode = MOD_RATE_HZ;
    lc.rate_hz = 3.0f;
    lc.scope = MOD_SCOPE_GLOBAL;
    (void)mod_lfo_cfg_set(0, 0, &lc);
    engine_param(&r->e, 0, id, 0.5f);
    (void)mod_pin_set(0, 0, MOD_SRC_L1, MOD_DEST_ENGINE(id), 60);
    (void)mod_pin_set(0, 1, MOD_SRC_L1, MOD_DEST_PAN, 40);
}

/* Prepared frames reproduce the direct path block for block (targets are
 * Q15 in the frame, so within a few LSB), and every block is a hit. */
static void test_prep_matches_direct(void)
{
    static rig_t a, b;
    static float va[64], vb[64];
    float pa[64], pb[64], worst = 0.0f, wpan = 0.0f;
    int id = wt_id("o1_pos"), k, n = 0;

    rig_matrix(&a);
    l1_patch(&a, id);
    rig_note(&a, 0, 60);
    for (k = 0; k < 64; k++) {
        run_blocks(&a, 1);
        va[k] = engine_modulated_value(&a.e, 0, id);
        pa[k] = engine_modulated_pan(&a.e, 0);
    }

    rig_matrix(&b);
    l1_patch(&b, id);
    rig_note(&b, 0, 60);
    mod_audio_prep_enable(&b.m, 1);
    (void)mod_audio_prep_run(&b.m, MOD_PREP_HORIZON);   /* before audio */
    for (k = 0; k < 64 / (int)MOD_PREP_HORIZON; k++) {
        uint32_t i;

        for (i = 0; i < MOD_PREP_HORIZON; i++) {
            run_blocks(&b, 1);
            vb[n] = engine_modulated_value(&b.e, 0, id);
            pb[n] = engine_modulated_pan(&b.e, 0);
            n++;
        }
        (void)mod_audio_prep_run(&b.m, MOD_PREP_HORIZON + MOD_PREP_CATCHUP);
    }
    for (k = 0; k < 64; k++) {
        if (fabsf(va[k] - vb[k]) > worst) worst = fabsf(va[k] - vb[k]);
        if (fabsf(pa[k] - pb[k]) > wpan) wpan = fabsf(pa[k] - pb[k]);
    }
    CHECK(fabsf(va[63] - va[0]) > 0.05f, "prep: the direct reference moves");
    CHECK(worst < 4.0e-4f, "prep: engine value matches the direct path");
    CHECK(wpan < 4.0e-4f, "prep: PAN matches the direct path");
    CHECK(b.m.prep_hits == 64u && b.m.prep_misses == 0u,
          "prep: every block served by a prepared frame");
    mod_audio_prep_enable(&b.m, 0);
}

/* E1 -> engine pin; a note-on issued before block `note_at` (from the audio
 * side), rendered direct or prepared.  Values per block in v[0..15]. */
static void env_run(int prep, int note_at, float v[16], rig_t *r)
{
    mod_env_cfg_t ec;
    int id = wt_id("o1_pos"), b;

    rig_matrix(r);
    memset(&ec, 0, sizeof ec);
    ec.a_ms = 0.0f;
    ec.d_ms = 50.0f;
    ec.s = 1.0f;
    ec.r_ms = 50.0f;
    ec.shape = MOD_ENV_LIN;
    ec.trig = MOD_TRIG_RETRIG;
    (void)mod_env_cfg_set(0, 0, &ec);
    engine_param(&r->e, 0, id, 0.2f);
    (void)mod_pin_set(0, 0, MOD_SRC_E1, MOD_DEST_ENGINE(id), 50);
    rig_note(r, 0, 60);
    if (prep) {
        mod_audio_prep_enable(&r->m, 1);
        (void)mod_audio_prep_run(&r->m, MOD_PREP_HORIZON);
    }
    for (b = 0; b < 16; b++) {
        if (b == note_at) mod_note_on(0);
        run_blocks(r, 1);
        v[b] = engine_modulated_value(&r->e, 0, id);
        if (prep && (b % (int)MOD_PREP_HORIZON) == (int)MOD_PREP_HORIZON - 1)
            (void)mod_audio_prep_run(&r->m,
                                     MOD_PREP_HORIZON + MOD_PREP_CATCHUP);
    }
    if (prep) mod_audio_prep_enable(&r->m, 0);
}

/* A note-on from the audio side in block 5 lands exactly where a direct
 * note-on at block 8 (the next callback's first block) lands. */
static void test_prep_event_latency(void)
{
    static rig_t r;
    float direct8[16], direct5[16], prep5[16], worst = 0.0f;
    int b, differs = 0;

    env_run(0, 8, direct8, &r);
    env_run(0, 5, direct5, &r);
    env_run(1, 5, prep5, &r);
    for (b = 0; b < 16; b++) {
        if (fabsf(prep5[b] - direct8[b]) > worst)
            worst = fabsf(prep5[b] - direct8[b]);
        if (fabsf(direct5[b] - direct8[b]) > 1.0e-3f) differs = 1;
    }
    CHECK(differs, "prep: the trigger block is visible in the output");
    CHECK(worst < 4.0e-4f,
          "prep: a note-on in block 5 lands at block 8 (next callback)");
    CHECK(r.m.prep_misses == 0u, "prep: no miss in steady state");
}

/* A missed prep keeps the applied values (no audio-side evaluation), is
 * counted, and the next run catches up.  Values are the applied offsets. */
static float applied(const rig_t *r, int id)
{
    float out[MOD_AUDIO_DEST_COUNT];

    mod_audio_snapshot(&r->m, 0, out);
    return out[id];
}

static void test_prep_miss_holds(void)
{
    static rig_t r;
    float v[16];
    int id = wt_id("o1_pos"), i;

    rig_matrix(&r);
    l1_patch(&r, id);
    rig_note(&r, 0, 60);
    mod_audio_prep_enable(&r.m, 1);
    (void)mod_audio_prep_run(&r.m, MOD_PREP_HORIZON);
    prep_callback(&r, NULL, id, NULL);              /* blocks 0..3  */
    prep_callback(&r, NULL, id, NULL);              /* blocks 4..7  */
    for (i = 8; i < 16; i++) {                      /* 8..15, no PendSV */
        run_blocks(&r, 1);
        v[i] = applied(&r, id);
    }
    CHECK(r.m.prep_hits == 12u && r.m.prep_misses == 4u,
          "prep: blocks 8..11 prepared, 12..15 missed");
    CHECK(v[11] != v[10], "prep: the offset moves while served");
    for (i = 12; i < 16; i++)
        CHECK(v[i] == v[11], "prep: a missed block holds the last value");
    (void)mod_audio_prep_run(&r.m, MOD_PREP_HORIZON + MOD_PREP_CATCHUP);
    run_blocks(&r, 1);
    CHECK(r.m.prep_hits == 13u && r.m.prep_misses == 4u,
          "prep: the next run serves the audio again");
    CHECK(applied(&r, id) != v[11],
          "prep: modulation moves again after the miss");
    mod_audio_prep_enable(&r.m, 0);
}

/* Frames prepared for one engine type are not applied to the engine-param
 * ids of another type after a switch (the mixer part still applies). */
static void test_prep_engine_switch(void)
{
    static rig_t r;
    int id = wt_id("o1_pos");

    rig_matrix(&r);
    l1_patch(&r, id);
    rig_note(&r, 0, 60);
    mod_audio_prep_enable(&r.m, 1);
    (void)mod_audio_prep_run(&r.m, MOD_PREP_HORIZON);   /* WT frames */
    engine_set_type(&r.e, 0, ENGINE_ID_FM);
    run_blocks(&r, 1);
    CHECK(!engine_mod_active(&r.e, 0),
          "prep: WT pins are not applied to the FM engine");
    CHECK(engine_modulated_pan(&r.e, 0) != r.e.tracks[0].pan_target,
          "prep: the PAN pin still applies after the switch");
    mod_audio_prep_enable(&r.m, 0);
}

/* The queue is bounded: overflow drops and counts; turning deferral off
 * applies what is queued. */
static void test_prep_event_queue(void)
{
    uint32_t d0;
    int i;

    mod_init(SR, 0x1234u);
    mod_defer_events(1);
    d0 = mod_events_dropped();
    for (i = 0; i < 64; i++) mod_note_on(0);
    CHECK(mod_events_dropped() == d0, "queue: 64 events fit");
    mod_note_on(0);
    CHECK(mod_events_dropped() == d0 + 1u, "queue: the 65th is dropped");
    mod_defer_events(0);
    CHECK(!mod_events_pending(), "queue: deferral off drains the queue");
}

int main(void)
{
    test_sweep_and_return();
    test_enum_stable();
    test_zero_pin_bit_identical();
    test_mixer_and_sends();
    test_track_fx();
    test_independence_and_switch();
    test_matrix_l1_sweep();
    test_matrix_env_rand_mix();
    test_determinism();
    test_cycle_cap();
    test_prep_matches_direct();
    test_prep_event_latency();
    test_prep_miss_holds();
    test_prep_engine_switch();
    test_prep_event_queue();

    printf("test_mod_audio: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
