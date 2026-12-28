#include <stdio.h>
#include <string.h>

#include "engine.h"
#include "engine/engines/sample.h"
#include "model/rack.h"
#include "model/sample_lib.h"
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

typedef struct {
    uint8_t wav[44 + 64];
    uint32_t wav_len;
    uint32_t pos;
    int scanned_samples_drums;
    int scanned_bare_drums;
} sub_fs_t;

static int sub_fs_scan(void *user, sample_lib_name_cb cb, void *cb_user)
{
    sub_fs_t *fs = (sub_fs_t *)user;
    const char *dir = sample_lib_dir();

    if (strcmp(dir, "SAMPLES/DRUMS") == 0) {
        fs->scanned_samples_drums++;
        cb(cb_user, "KICK.WAV", fs->wav_len);
        return 1;
    }
    if (strcmp(dir, "SAMPLES") == 0) return 0;
    if (strcmp(dir, "DRUMS") == 0) fs->scanned_bare_drums++;
    return -1;
}

static int sub_fs_open(void *user, const char *name, uint32_t *size)
{
    sub_fs_t *fs = (sub_fs_t *)user;

    if (strcmp(sample_lib_dir(), "SAMPLES/DRUMS") != 0 ||
        strcmp(name, "KICK.WAV") != 0)
        return -1;
    fs->pos = 0;
    *size = fs->wav_len;
    return 0;
}

static int sub_fs_read(void *user, void *buf, uint32_t len, uint32_t *got)
{
    sub_fs_t *fs = (sub_fs_t *)user;
    uint32_t left = fs->wav_len - fs->pos;

    if (len > left) len = left;
    memcpy(buf, fs->wav + fs->pos, len);
    fs->pos += len;
    *got = len;
    return 0;
}

static void sub_fs_close(void *user) { (void)user; }

static void build_tiny_wav(uint8_t *b, uint32_t *len_out)
{
    static const uint8_t hdr[44] = {
        'R','I','F','F', 100,0,0,0, 'W','A','V','E',
        'f','m','t',' ', 16,0,0,0, 1,0, 1,0,
        0x44,0xAC,0,0, 0x88,0x58,1,0, 2,0, 16,0,
        'd','a','t','a', 64,0,0,0
    };

    memcpy(b, hdr, 44);
    for (int i = 0; i < 32; i++) {
        int16_t s = (int16_t)(i * 200);
        b[44 + i * 2] = (uint8_t)(s & 0xFF);
        b[44 + i * 2 + 1] = (uint8_t)((s >> 8) & 0xFF);
    }
    *len_out = 44u + 64u;
}

static void test_audit_rack_fixes(void)
{
    static int16_t pcm[1024];
    int guard = 0;

    /* store-13: missing sample during rack_restore_service marks loaded=2
     * and terminates instead of looping infinitely. */
    sample_pool_reset();
    rack_reset_meta();
    CHECK(rack_restore_slot(0, "SAMPLES/MISSING.WAV", 0) == 0,
          "store-13: queue missing slot");
    while (rack_restore_pending() && guard++ < 100) rack_restore_service();
    CHECK(!rack_restore_pending() && guard < 100 && rack_slot(0)->loaded == 2u,
          "store-13: missing restore finishes without infinite loop");

    /* store-13: board-like subfolder path "DRUMS/KICK.WAV" (no SAMPLES/
     * prefix) scans "SAMPLES/DRUMS", loads slot 0, and restores "SAMPLES". */
    {
        sub_fs_t sfs;
        sample_lib_fs_t fs = {
            &sfs, sub_fs_scan, sub_fs_open, sub_fs_read, sub_fs_close
        };

        memset(&sfs, 0, sizeof sfs);
        build_tiny_wav(sfs.wav, &sfs.wav_len);
        sample_pool_reset();
        sample_lib_clear_slots();
        rack_reset_meta();
        sample_lib_set_fs(&fs);
        sample_lib_set_dir("SAMPLES");
        (void)sample_lib_scan();
        CHECK(rack_restore_slot(0, "DRUMS/KICK.WAV", 0) == 0,
              "store-13: queue subfolder slot DRUMS/KICK.WAV");
        guard = 0;
        while (rack_restore_pending() && guard++ < 100) rack_restore_service();
        CHECK(sfs.scanned_samples_drums > 0 && sfs.scanned_bare_drums == 0,
              "store-13: subfolder restore scans SAMPLES/DRUMS (not bare DRUMS)");
        CHECK(rack_slot(0)->loaded == 1u,
              "store-13: subfolder slot loaded cleanly");
        CHECK(strcmp(sample_lib_dir(), "SAMPLES") == 0,
              "store-13: sample_lib_dir restored to SAMPLES after restore");
        sample_lib_set_fs(NULL);
    }

    /* store-13: rack_set_eco(slot, 0) keeps eco=1 until reload succeeds. */
    sample_pool_reset();
    rack_reset_meta();
    for (int i = 0; i < 1024; i++) pcm[i] = (int16_t)(i * 17);
    (void)sample_pool_add(pcm, 1024, 1, 44100.0f, 60);
    (void)rack_restore_slot(0, "SAMPLES/ECO.WAV", 0);
    CHECK(rack_set_eco(0, 1) == 0 && rack_slot(0)->eco == 1u,
          "store-13: slot set to eco");
    CHECK(rack_set_eco(0, 0) == 0 && rack_slot(0)->eco == 1u,
          "store-13: eco flag stays 1 until full-rate reload finishes");
    rack_clear();
}

int main(void)
{
    test_compaction_remap();
    test_env_blob();
    test_project_round_trip();
    test_eco();
    test_randomizer();
    test_audit_rack_fixes();
    printf("rack: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
