#include <stdio.h>
#include <string.h>

#include "engine.h"
#include "engine/engines/sample.h"
#include "model/rack.h"
#include "model/project.h"
#include "smp_random.h"
#include "engine/env_ext.h"

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

static void add_tiny(int n)
{
    static int16_t pcm[64];

    for (int i = 0; i < 64; i++) pcm[i] = (int16_t)(i * 200 - 6000);
    (void)sample_pool_add(pcm, 64, 1, 44100.0f, 60);
    (void)n;
}

static void test_compaction_remap(void)
{
    proj_project_t *p = proj_get();
    int smp = engine_type_find("sample");
    proj_pattern_t *pat;
    const rack_slot_t *m;

    sample_pool_reset();
    rack_reset_meta();
    for (int i = 0; i < 6; i++) {
        char path[32];

        add_tiny(i);
        snprintf(path, sizeof path, "T%d.WAV", i);
        CHECK(rack_restore_slot(i, path, 0) == 0, "restore slot");
    }
    CHECK(rack_count() == 6, "six dense slots");
    m = rack_slot(3);
    CHECK(m && strcmp(m->name, "T3.WAV") == 0, "slot info name");

    /* A sample track whose `sample` param and per-step locks point at the
     * slots 3 and 5, plus the removed 2. */
    proj_init(p);
    p->track[0].engine = (uint8_t)smp;
    p->track[0].type = (uint8_t)smp;
    p->track[0].param_count = (uint16_t)SMP_PARAM_COUNT;
    p->track[0].param[SMP_PARAM_SAMPLE] = 3.0f;
    pat = proj_pattern(p, 0, 0);
    {
        static const uint8_t slots[3] = { 5u, 3u, 2u };
        for (int s = 0; s < 3; s++) {
            seq_lane_step_t *lc = seq_lane_cell(&pat->lanes, 0, s);
            if (lc) {
                lc->flags = (uint8_t)(SEQ_LANE_FLAG_ON | SEQ_LANE_FLAG_SAMPLE);
                lc->glide = slots[s];
            }
        }
    }

    CHECK(rack_unload(2) == 0, "unload slot 2");
    CHECK(rack_count() == 5, "rack compacted to five");
    CHECK((int)(rack_slot(2)->name[1] - '0') == 3, "slot 3 shifted to 2");
    CHECK((int)(p->track[0].param[SMP_PARAM_SAMPLE] + 0.5f) == 2,
          "track sample param 3 -> 2");
    CHECK(seq_lane_cell_const(&pat->lanes, 0, 0)->glide == 4u &&
          seq_lane_cell_const(&pat->lanes, 0, 1)->glide == 2u &&
          seq_lane_cell_const(&pat->lanes, 0, 2)->glide == 0u,
          "lane sample slot lock remaps 5->4, 3->2, 2->0");
    CHECK(rack_remap_id(7, 2) == 6 && rack_remap_id(0, 2) == 0,
          "remap rule");
}

static void test_project_round_trip(void)
{
    proj_project_t *p = proj_get();
    static uint8_t buf[1 << 20];
    size_t len;

    sample_pool_reset();
    rack_reset_meta();
    (void)rack_restore_slot(0, "SAMPLES/AMEN.WAV", 0);
    (void)rack_restore_slot(1, "SAMPLES/808.WAV", 1);
    (void)rack_restore_slot(2, "SAMPLES/VOX.WAV", 0);

    len = proj_save(p, buf, sizeof buf);
    CHECK(len > 0, "save with a rack");

    rack_reset_meta();
    CHECK(proj_load(p, buf, len) == 2, "load with a rack");
    CHECK(rack_count() == 3, "rack count round trip");
    CHECK(strcmp(rack_slot(0)->path, "SAMPLES/AMEN.WAV") == 0,
          "slot 0 path round trip");
    CHECK(strcmp(rack_slot(1)->path, "SAMPLES/808.WAV") == 0,
          "slot 1 path round trip");
    CHECK(rack_slot(1)->eco == 1, "slot 1 eco round trip");
    CHECK(rack_slot(0)->eco == 0, "slot 0 full-rate round trip");
    CHECK(rack_restore_pending(), "project load queues a card restore");
}

static void test_eco(void)
{
    static int16_t pcm[4096];
    uint32_t full;

    sample_pool_reset();
    rack_reset_meta();
    for (int i = 0; i < 4096; i++) pcm[i] = (int16_t)((i * 37) & 0x7FFF);
    CHECK(sample_pool_add(pcm, 4096, 1, 44100.0f, 60) == 0, "eco sample add");
    CHECK(rack_restore_slot(0, "SAMPLES/ECO.WAV", 0) == 0, "eco slot");
    full = sample_pool_bytes_used();
    CHECK(rack_set_eco(0, 1) == 0, "convert to eco");
    CHECK(sample_pool_bytes_used() < full / 2u, "eco frees most of the pool");
    CHECK(rack_bytes_used() < full / 2u, "rack meter follows");
    CHECK(rack_slot(0)->eco == 1, "slot eco flag");
    CHECK(sample_pool_set_eco(0, 0) != 0, "eco cannot restore full rate");
    rack_clear();
    CHECK(rack_count() == 0, "clear all");
}

static void test_randomizer(void)
{
    uint8_t slices[8] = { 1, 16, 0, 8, 16, 2, 1, 4 };
    smp_rand_patch_t a, b, c;
    int i;

    smp_random_patch(37, slices, 8, &a);
    smp_random_patch(37, slices, 8, &b);
    smp_random_patch(38, slices, 8, &c);
    CHECK(memcmp(&a, &b, sizeof a) == 0, "randomizer is pure in S");
    CHECK(memcmp(&a, &c, sizeof a) != 0, "different steps differ");
    for (i = 1; i <= 100; i++) {
        smp_random_patch(i, slices, 8, &a);
        CHECK(a.slot >= 0 && a.slot < 8, "slot in range");
        CHECK(a.amp_sustain >= 0.45f, "always audible sustain");
        CHECK(a.start < a.end, "start before end");
        CHECK(a.slice >= 0 && a.slice <= slices[a.slot], "slice in range");
        CHECK(a.tune >= -7.0f && a.tune <= 7.0f, "tune bounded");
    }
}

static void test_env_blob(void)
{
    uint8_t blob[SMP_ENV_BLOB_BYTES];
    uint8_t bad[SMP_ENV_BLOB_BYTES];

    smp_env_reset(2);
    smp_env_set(2, SMP_ENV_AMP, ENVX_A, 0.012f);
    smp_env_set(2, SMP_ENV_AMP, ENVX_HOLD, 0.3f);
    smp_env_set(2, SMP_ENV_AMP, ENVX_S, 0.6f);
    smp_env_set(2, SMP_ENV_PITCH, ENVX_D, 0.2f);
    smp_env_set(2, SMP_ENV_PITCH, ENVX_INVERT, 1.0f);
    CHECK(smp_env_export(2, blob, sizeof blob) == 0, "env blob export");
    smp_env_reset(2);
    CHECK(smp_env_import(2, blob, sizeof blob) == 0, "env blob import");
    CHECK(smp_env_get(2, SMP_ENV_AMP, ENVX_A) >= 0.011f &&
          smp_env_get(2, SMP_ENV_AMP, ENVX_A) <= 0.013f,
          "amp attack round trip");
    CHECK(smp_env_get(2, SMP_ENV_AMP, ENVX_HOLD) >= 0.29f,
          "hold round trip");
    CHECK(smp_env_get(2, SMP_ENV_AMP, ENVX_S) >= 0.59f, "sustain round trip");
    CHECK(smp_env_get(2, SMP_ENV_PITCH, ENVX_D) >= 0.19f, "pitch decay round trip");
    CHECK(smp_env_get(2, SMP_ENV_PITCH, ENVX_INVERT) == 1.0f, "invert round trip");
    memcpy(bad, blob, sizeof bad);
    bad[0] = 0x7Fu;
    CHECK(smp_env_import(2, bad, sizeof bad) != 0, "bad env version rejected");
    smp_env_reset(2);
}

int main(void)
{
    test_compaction_remap();
    test_env_blob();
    test_project_round_trip();
    test_eco();
    test_randomizer();
    printf("rack: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
