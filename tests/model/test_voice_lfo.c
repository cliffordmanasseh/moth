#include <stdio.h>
#include <string.h>
#include <math.h>

#include "engine.h"
#include "engines/sample.h"

/* The sampler redesign removed its per-voice LFO and filter section: those
 * controls are not on PLAY & CHOP or SHAPE & ENV.  This test pins the
 * removal (the ids are gone, not silently half-working) and keeps a
 * determinism check on a looped sample. */

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

static void render_notes(engine_t *e, float *out, int blocks)
{
    float l[32], r[32];

    for (int b = 0; b < blocks; b++) {
        engine_render_raw(e, l, r, 32);
        if (out) memcpy(out + b * 32, l, sizeof l);
    }
}

static int pid(engine_t *e, const char *name)
{
    const engine_vtable_t *vt = e->tracks[0].vt;
    int i;

    for (i = 0; i < (int)vt->param_count; i++)
        if (strcmp(vt->param_info[i].name, name) == 0) return i;
    return -1;
}

static void init_engine(engine_t *e, const char *name)
{
    engine_config_t cfg;

    engine_config_defaults(&cfg);
    cfg.max_voices = 4;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.track_type[0] = (uint8_t)engine_type_find(name);
    cfg.track_polyphony[0] = 4;
    CHECK(engine_init(e, &cfg) == 0, "engine init");
}

static void test_sample_no_lfo(void)
{
    engine_t e;
    static int16_t pcm[2048];
    static float a[32 * 8], b[32 * 8];
    int i, id;

    for (i = 0; i < 2048; i++) pcm[i] = (int16_t)((i & 1023) * 32 - 16384);
    sample_pool_reset();
    id = sample_pool_add(pcm, 512, 1, 44100.0f, 60);
    CHECK(id >= 0, "sample added");

    init_engine(&e, "sample");
    CHECK(pid(&e, "lfo_rate") < 0, "sample LFO removed");
    CHECK(pid(&e, "cutoff") < 0, "sample filter removed");
    CHECK(pid(&e, "stereo") < 0, "no stereo flag (channels are per sample)");
    CHECK(pid(&e, "play_mode") < 0, "no play mode: always the pitched sampler");
    CHECK(pid(&e, "pan") < 0, "no pan: MIX PAN places the sampler");
    CHECK(pid(&e, "hold") >= 0, "hold present");
    CHECK(pid(&e, "env_slot") >= 0, "env target select present");

    engine_param(&e, 0, SMP_PARAM_SAMPLE, (float)id);
    engine_param(&e, 0, SMP_PARAM_LOOP_MODE, 1.0f);
    engine_flush_params(&e);
    engine_note_on(&e, 0, 60, 0.9f);
    render_notes(&e, a, 8);

    init_engine(&e, "sample");
    engine_param(&e, 0, SMP_PARAM_SAMPLE, (float)id);
    engine_param(&e, 0, SMP_PARAM_LOOP_MODE, 1.0f);
    engine_flush_params(&e);
    engine_note_on(&e, 0, 60, 0.9f);
    render_notes(&e, b, 8);
    CHECK(memcmp(a, b, sizeof a) == 0, "sample rendering is deterministic");
    for (i = 0; i < 32 * 8; i++)
        CHECK(isfinite(b[i]), "sample output finite");
}

int main(void)
{
    test_sample_no_lfo();

    printf("voice LFO: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
