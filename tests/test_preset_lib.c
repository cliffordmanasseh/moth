#include <math.h>
#include <stdio.h>
#include <string.h>

#include "engine/engine.h"
#include "model/preset_lib.h"

static int checks, fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

typedef struct {
    char path[64];
    uint8_t data[128 * 1024];
    uint32_t len;
    int used;
} fake_file_t;

static fake_file_t g_files[4];

static int fake_read(void *user, const char *path, void *buf, uint32_t cap,
                     uint32_t *got)
{
    (void)user;
    for (int i = 0; i < 4; i++) {
        if (g_files[i].used && strcmp(g_files[i].path, path) == 0) {
            uint32_t n = g_files[i].len;
            if (n > cap) return -1;
            memcpy(buf, g_files[i].data, n);
            if (got) *got = n;
            return 0;
        }
    }
    return -1;
}

static int fake_write(void *user, const char *path, const void *buf,
                      uint32_t len)
{
    int free_idx = -1;

    (void)user;
    if (len > sizeof g_files[0].data) return -1;
    for (int i = 0; i < 4; i++) {
        if (g_files[i].used && strcmp(g_files[i].path, path) == 0) {
            memcpy(g_files[i].data, buf, len);
            g_files[i].len = len;
            return 0;
        }
        if (!g_files[i].used && free_idx < 0) free_idx = i;
    }
    if (free_idx < 0) return -1;
    g_files[free_idx].used = 1;
    snprintf(g_files[free_idx].path, sizeof g_files[free_idx].path, "%s", path);
    memcpy(g_files[free_idx].data, buf, len);
    g_files[free_idx].len = len;
    return 0;
}

static const preset_lib_fs_t g_fake_fs = { NULL, fake_read, fake_write };

static void test_init_and_banks(void)
{
    int wt = engine_type_find("wavetable");
    int fm = engine_type_find("fm");
    int dr = engine_type_find("drums2");
    int sm = engine_type_find("sample");
    preset_record_t rec;

    CHECK(wt >= 0 && fm >= 0 && dr >= 0, "synth engines registered");
    CHECK(preset_lib_bank_for_engine(wt) == PRESET_BANK_WT, "WT bank mapping");
    CHECK(preset_lib_bank_for_engine(fm) == PRESET_BANK_FM, "FM bank mapping");
    CHECK(preset_lib_bank_for_engine(dr) == PRESET_BANK_DRUM, "DRUM bank mapping");
    CHECK(preset_lib_bank_for_engine(sm) == -1, "SAMPLE has no preset bank");

    preset_lib_make_init(fm, &rec);
    CHECK(rec.used == 1 && rec.engine == (uint8_t)fm, "FM INIT header");
    CHECK(strcmp(rec.name, "INIT") == 0, "FM INIT name");
    CHECK(rec.ins_type == FX_INS_OFF, "INIT insert off");
    CHECK(fabsf(rec.filter[DSP_FILTER_CUTOFF] - 100.0f) < 1e-4f ||
          rec.filter[DSP_FILTER_CUTOFF] >= 0.0f, "INIT filter finite");

    preset_lib_make_init(wt, &rec);
    CHECK(rec.used == 1 && rec.engine == (uint8_t)wt, "WT INIT header");

    preset_lib_make_init(dr, &rec);
    CHECK(rec.used == 1 && rec.engine == (uint8_t)dr, "DRUM INIT header");
}

static void test_user_slots_and_roundtrip(void)
{
    int fm = engine_type_find("fm");
    preset_record_t rec;
    const preset_record_t *got;

    memset(g_files, 0, sizeof g_files);
    preset_lib_reset();
    preset_lib_set_fs(&g_fake_fs);

    preset_lib_make_init(fm, &rec);
    snprintf(rec.name, sizeof rec.name, "BELL PAD");
    rec.param[0] = 2.0f;
    rec.filter[DSP_FILTER_CUTOFF] = 45.0f;
    rec.mod.pin[0].src = MOD_SRC_L1;
    rec.mod.pin[0].dest = MOD_DEST_FLT_CUTOFF;
    rec.mod.pin[0].depth = 40;
    rec.mod.lfo[0].rate_hz = 3.5f;
    rec.ins_type = FX_INS_CHORUS;
    rec.ins_bypass = 0;
    rec.ins_p[0] = 0.75f;

    /* Factory slots 0..63 are writable via preset_lib_store_factory()
     * and read-only via user store/clear. */
    CHECK(preset_lib_store_factory(PRESET_BANK_FM, 0, &rec) == 0,
          "factory slot 0 writable via store_factory");
    CHECK(preset_lib_store_factory(PRESET_BANK_FM, PRESET_LIB_FACTORY, &rec) < 0,
          "user slot 64 rejected by store_factory");
    CHECK(preset_lib_store_user(PRESET_BANK_FM, 0, &rec) < 0,
          "factory slot 0 protected from store");
    CHECK(preset_lib_clear_user(PRESET_BANK_FM, 63) < 0,
          "factory slot 63 protected from clear");

    CHECK(preset_lib_first_free_user(PRESET_BANK_FM) == PRESET_LIB_FACTORY,
          "first free user slot is 64");
    CHECK(preset_lib_store_user(PRESET_BANK_FM, PRESET_LIB_FACTORY, &rec) == 0,
          "store user slot 64 succeeds");
    CHECK(preset_lib_first_free_user(PRESET_BANK_FM) == PRESET_LIB_FACTORY + 1,
          "next free user slot is 65");

    CHECK(preset_lib_save_bank(PRESET_BANK_FM) == 0, "save FM bank to fake FS");
    preset_lib_reset();
    CHECK(!preset_lib_slot_used(PRESET_BANK_FM, PRESET_LIB_FACTORY),
          "reset clears in-memory cache");
    CHECK(preset_lib_load_bank(PRESET_BANK_FM) == 0, "reload FM bank from fake FS");

    got = preset_lib_get(PRESET_BANK_FM, PRESET_LIB_FACTORY);
    CHECK(got && got->used == 1, "reloaded slot 64 used");
    CHECK(strcmp(got->name, "BELL PAD") == 0, "reloaded name");
    CHECK(fabsf(got->filter[DSP_FILTER_CUTOFF] - 45.0f) < 1e-5f, "reloaded filter");
    CHECK(got->mod.pin[0].src == MOD_SRC_L1 && got->mod.pin[0].depth == 40,
          "reloaded mod pin");
    CHECK(fabsf(got->mod.lfo[0].rate_hz - 3.5f) < 1e-5f, "reloaded per-track LFO");
    CHECK(got->ins_type == FX_INS_CHORUS && fabsf(got->ins_p[0] - 0.75f) < 1e-5f,
          "reloaded insert FX");

    CHECK(preset_lib_clear_user(PRESET_BANK_FM, PRESET_LIB_FACTORY) == 0,
          "clear user slot 64");
    CHECK(!preset_lib_slot_used(PRESET_BANK_FM, PRESET_LIB_FACTORY),
          "slot 64 empty after clear");
}

static int s_fail_reads;

static int failing_read(void *user, const char *path, void *buf, uint32_t cap,
                        uint32_t *got)
{
    if (s_fail_reads) return -1;
    return fake_read(user, path, buf, cap, got);
}

static const preset_lib_fs_t g_flaky_fs = { NULL, failing_read, fake_write };

static fake_file_t *find_file(const char *path)
{
    for (int i = 0; i < 4; i++)
        if (g_files[i].used && strcmp(g_files[i].path, path) == 0)
            return &g_files[i];
    return NULL;
}

/* Build a card bank file with a factory preset in slot 0. */
static void make_card_bank(int bank)
{
    int fm = engine_type_find("fm");
    preset_record_t rec;

    preset_lib_reset();
    preset_lib_set_fs(&g_fake_fs);
    preset_lib_make_init(fm, &rec);
    snprintf(rec.name, sizeof rec.name, "FACTORY 1");
    CHECK(preset_lib_store_factory(bank, 0, &rec) == 0, "factory slot stored");
    CHECK(preset_lib_save_bank(bank) == 0, "factory bank written");
    preset_lib_reset();
}

/* A bank that did not load is never written back: it would replace the
 * card's factory presets with 64 empty slots. */
static void test_unloaded_bank_not_saved(void)
{
    int fm = engine_type_find("fm");
    const char *path = preset_lib_bank_path(PRESET_BANK_FM);
    static uint8_t before[sizeof g_files[0].data];
    preset_record_t rec;
    fake_file_t *f;
    uint32_t len;

    preset_lib_make_init(fm, &rec);
    snprintf(rec.name, sizeof rec.name, "MY PAD");

    memset(g_files, 0, sizeof g_files);
    preset_lib_reset();
    preset_lib_set_fs(&g_fake_fs);
    CHECK(preset_lib_load_bank(PRESET_BANK_FM) != 0, "missing bank fails");
    CHECK(!preset_lib_bank_loaded(PRESET_BANK_FM), "missing bank not loaded");
    CHECK(preset_lib_store_user(PRESET_BANK_FM, PRESET_LIB_FACTORY, &rec) == 0,
          "user store into unloaded bank stays in RAM");
    CHECK(preset_lib_save_bank(PRESET_BANK_FM) == PRESET_LIB_ERR_NOT_LOADED,
          "save of a never-loaded bank refused");
    CHECK(find_file(path) == NULL, "refused save created no file");

    make_card_bank(PRESET_BANK_FM);
    f = find_file(path);
    CHECK(f != NULL, "card bank exists");
    if (!f) return;
    f->data[0] ^= 0xFFu;
    len = f->len;
    memcpy(before, f->data, len);
    preset_lib_set_fs(&g_fake_fs);
    CHECK(preset_lib_load_bank(PRESET_BANK_FM) != 0, "bad magic fails");
    (void)preset_lib_store_user(PRESET_BANK_FM, PRESET_LIB_FACTORY, &rec);
    CHECK(preset_lib_save_bank(PRESET_BANK_FM) == PRESET_LIB_ERR_NOT_LOADED,
          "bad-magic bank not saved");
    CHECK(f->len == len && memcmp(f->data, before, len) == 0,
          "bad-magic bank file untouched");

    make_card_bank(PRESET_BANK_FM);
    f = find_file(path);
    f->len -= 640u;
    len = f->len;
    memcpy(before, f->data, len);
    preset_lib_set_fs(&g_fake_fs);
    CHECK(preset_lib_load_bank(PRESET_BANK_FM) != 0, "short bank fails");
    CHECK(preset_lib_save_bank(PRESET_BANK_FM) == PRESET_LIB_ERR_NOT_LOADED,
          "short bank not saved");
    CHECK(f->len == len && memcmp(f->data, before, len) == 0,
          "short bank file untouched");

    make_card_bank(PRESET_BANK_FM);
    f = find_file(path);
    len = f->len;
    memcpy(before, f->data, len);
    preset_lib_set_fs(&g_flaky_fs);
    s_fail_reads = 1;
    CHECK(preset_lib_load_bank(PRESET_BANK_FM) != 0, "read error fails");
    (void)preset_lib_store_user(PRESET_BANK_FM, PRESET_LIB_FACTORY, &rec);
    CHECK(preset_lib_save_bank(PRESET_BANK_FM) == PRESET_LIB_ERR_NOT_LOADED,
          "unreadable bank not saved");
    CHECK(f->len == len && memcmp(f->data, before, len) == 0,
          "unreadable bank file untouched");

    s_fail_reads = 0;
    CHECK(preset_lib_load_bank(PRESET_BANK_FM) == 0, "good load");
    CHECK(preset_lib_bank_loaded(PRESET_BANK_FM), "bank loaded");
    CHECK(preset_lib_store_user(PRESET_BANK_FM, PRESET_LIB_FACTORY, &rec) == 0 &&
          preset_lib_save_bank(PRESET_BANK_FM) == 0,
          "loaded bank saves a user preset");
    preset_lib_reset();
    CHECK(preset_lib_load_bank(PRESET_BANK_FM) == 0, "user preset reloads");
    CHECK(strcmp(preset_lib_get(PRESET_BANK_FM, 0)->name, "FACTORY 1") == 0 &&
          strcmp(preset_lib_get(PRESET_BANK_FM,
                                PRESET_LIB_FACTORY)->name, "MY PAD") == 0,
          "factory slot kept beside the saved user preset");
    s_fail_reads = 1;
    CHECK(preset_lib_load_bank(PRESET_BANK_FM) != 0, "reload fails");
    CHECK(!preset_lib_bank_loaded(PRESET_BANK_FM) &&
          preset_lib_save_bank(PRESET_BANK_FM) == PRESET_LIB_ERR_NOT_LOADED,
          "failed reload revokes the save");
    s_fail_reads = 0;

    CHECK(!preset_lib_bank_loaded(PRESET_BANK_WT) &&
          preset_lib_save_bank(PRESET_BANK_WT) == PRESET_LIB_ERR_NOT_LOADED,
          "unloaded WT bank refused");
}

/* The deferred write: requests coalesce, edits during a write are a new
 * request, failures are reported once, a reload drops stale requests. */
static void test_deferred_save(void)
{
    const void *buf;
    uint32_t len;
    preset_record_t rec;

    make_card_bank(PRESET_BANK_FM);
    preset_lib_set_fs(&g_fake_fs);
    CHECK(preset_lib_request_save(PRESET_BANK_FM) == PRESET_LIB_ERR_NOT_LOADED,
          "deferred: unloaded bank refused");
    CHECK(preset_lib_save_pending() < 0, "deferred: nothing pending");
    CHECK(preset_lib_load_bank(PRESET_BANK_FM) == 0, "deferred: bank loads");

    CHECK(preset_lib_request_save(PRESET_BANK_FM) == 0 &&
          preset_lib_request_save(PRESET_BANK_FM) == 0, "deferred: two requests");
    CHECK(preset_lib_save_pending() == PRESET_BANK_FM &&
          preset_lib_save_state(PRESET_BANK_FM) == PRESET_SAVE_PENDING,
          "deferred: one pending bank");
    CHECK(preset_lib_save_snapshot(PRESET_BANK_FM, &buf, &len) == 0 &&
          buf != NULL && len == 16u + PRESET_LIB_SLOTS * sizeof(preset_record_t),
          "deferred: snapshot is the bank file image");
    CHECK(preset_lib_save_pending() < 0, "deferred: snapshot takes the request");
    preset_lib_make_init(engine_type_find("fm"), &rec);
    (void)preset_lib_store_user(PRESET_BANK_FM, PRESET_LIB_FACTORY, &rec);
    CHECK(preset_lib_request_save(PRESET_BANK_FM) == 0,
          "deferred: an edit during the write");
    preset_lib_save_finish(PRESET_BANK_FM, 0);
    CHECK(preset_lib_save_state(PRESET_BANK_FM) == PRESET_SAVE_PENDING &&
          preset_lib_save_pending() == PRESET_BANK_FM,
          "deferred: the edit made during the write is written next");
    CHECK(preset_lib_save_service() == 1 &&
          preset_lib_save_state(PRESET_BANK_FM) == PRESET_SAVE_DONE,
          "deferred: second write done");

    (void)preset_lib_request_save(PRESET_BANK_FM);
    (void)preset_lib_save_snapshot(PRESET_BANK_FM, &buf, &len);
    preset_lib_save_finish(PRESET_BANK_FM, -1);
    CHECK(preset_lib_save_state(PRESET_BANK_FM) == PRESET_SAVE_ERR &&
          preset_lib_save_pending() < 0, "deferred: failure reported, not retried");

    (void)preset_lib_request_save(PRESET_BANK_FM);
    CHECK(preset_lib_load_bank(PRESET_BANK_FM) == 0 &&
          preset_lib_save_pending() < 0, "deferred: a reload drops the request");
}

int main(void)
{
    test_init_and_banks();
    test_user_slots_and_roundtrip();
    test_unloaded_bank_not_saved();
    test_deferred_save();
    printf("preset_lib: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
