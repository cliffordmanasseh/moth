#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "model/sample_lib.h"
#include "engine/engines/sample.h"

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

/* ----------------------------------------------------------- fake FS ----- */

typedef struct {
    const char *name;
    const uint8_t *data;
    uint32_t len;
} fake_file_t;

static fake_file_t s_files[8];
static int s_file_count;
static int s_open_file = -1;
static uint32_t s_open_pos;

static int fake_scan(void *user, sample_lib_name_cb cb, void *cb_user)
{
    int i;

    (void)user;
    for (i = 0; i < s_file_count; i++)
        cb(cb_user, s_files[i].name, s_files[i].len);
    return s_file_count;
}

static int fake_open(void *user, const char *name, uint32_t *size)
{
    int i;

    (void)user;
    for (i = 0; i < s_file_count; i++) {
        if (strcmp(s_files[i].name, name) == 0) {
            s_open_file = i;
            s_open_pos = 0;
            *size = s_files[i].len;
            return 0;
        }
    }
    return -1;
}

static int fake_read(void *user, void *buf, uint32_t len, uint32_t *got)
{
    uint32_t left;

    (void)user;
    if (s_open_file < 0) return -1;
    left = s_files[s_open_file].len - s_open_pos;
    if (len > left) len = left;
    memcpy(buf, s_files[s_open_file].data + s_open_pos, len);
    s_open_pos += len;
    *got = len;
    return 0;
}

static void fake_close(void *user)
{
    (void)user;
    s_open_file = -1;
}

static const sample_lib_fs_t s_fs = {
    NULL, fake_scan, fake_open, fake_read, fake_close
};

/* --------------------------------------------------------------- WAV ----- */

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t make_wav(uint8_t *out, const int16_t *pcm, uint32_t frames,
                         uint8_t channels, uint16_t bits, uint16_t format,
                         uint32_t rate)
{
    uint32_t data_bytes = frames * channels * (uint32_t)(bits / 8u);

    memset(out, 0, 44);
    memcpy(out, "RIFF", 4);
    put32(out + 4, 36u + data_bytes);
    memcpy(out + 8, "WAVE", 4);
    memcpy(out + 12, "fmt ", 4);
    put32(out + 16, 16);
    put16(out + 20, format);
    put16(out + 22, channels);
    put32(out + 24, rate);
    put32(out + 28, rate * channels * (uint32_t)(bits / 8u));
    put16(out + 32, (uint16_t)(channels * (bits / 8u)));
    put16(out + 34, bits);
    memcpy(out + 36, "data", 4);
    put32(out + 40, data_bytes);
    memcpy(out + 44, pcm, data_bytes);
    return 44u + data_bytes;
}

static void test_library(void)
{
    static uint8_t mono[512];
    static uint8_t stereo[512];
    static uint8_t pcm24[512];
    static uint8_t zero24[64];
    static uint8_t big[64];
    static int16_t mono_pcm[100];
    static int16_t stereo_pcm[100];
    uint32_t mono_len, stereo_len, pcm24_len;
    const sample_entry_t *e;

    sample_pool_reset();
    sample_lib_reset();
    s_file_count = 0;

    for (int i = 0; i < 100; i++) mono_pcm[i] = (int16_t)(i * 100);
    for (int i = 0; i < 50; i++) {
        stereo_pcm[i * 2] = (int16_t)(i * 10);
        stereo_pcm[i * 2 + 1] = (int16_t)(-i * 10);
    }
    mono_len = make_wav(mono, mono_pcm, 100, 1, 16, 1, 44100);
    stereo_len = make_wav(stereo, stereo_pcm, 50, 2, 16, 1, 44100);
    pcm24_len = make_wav(pcm24, (const int16_t *)zero24, 20, 1, 24, 1,
                         44100);
    for (int i = 0; i < 20; i++) {
        int32_t v = (i * 100000) - 500000;      /* 24-bit signed */
        pcm24[44 + i * 3] = (uint8_t)v;
        pcm24[44 + i * 3 + 1] = (uint8_t)(v >> 8);
        pcm24[44 + i * 3 + 2] = (uint8_t)(v >> 16);
    }

    s_files[s_file_count++] = (fake_file_t){ "KICK.WAV", mono, mono_len };
    s_files[s_file_count++] = (fake_file_t){ "pad stereo.WAV", stereo, stereo_len };
    s_files[s_file_count++] = (fake_file_t){ "24BIT.WAV", pcm24, pcm24_len };
    s_files[s_file_count++] = (fake_file_t){ "BIG.WAV", big, sizeof big };

    sample_lib_set_fs(&s_fs);
    CHECK(sample_lib_scan() == 4, "scan finds four files");
    CHECK(sample_lib_count() == 4, "count");
    CHECK(sample_lib_size(0) == mono_len, "scan stores the file size");
    CHECK(strcmp(sample_lib_name(0), "KICK.WAV") == 0, "name 0");
    CHECK(sample_lib_find("kick.wav") == 0, "find is case-insensitive");
    CHECK(sample_lib_find("nope.wav") == -1, "find missing");

    CHECK(sample_lib_load(0, 3) == 0, "load mono into slot 3");
    CHECK(sample_lib_status() == SAMPLE_LIB_LOADING, "loader busy");
    CHECK(sample_lib_load(1, 0) == -2, "second load is refused while busy");
    {
        int guard = 0;

        while (sample_lib_poll() == 1 && guard++ < 1000) { }
    }
    CHECK(sample_lib_status() == SAMPLE_LIB_DONE, "mono load done");
    CHECK(sample_lib_slot_sample(3) == 3, "slot 3 maps to pool 3");
    e = sample_pool_get(3);
    CHECK(e->in_use && e->frames == 100 && e->channels == 1 &&
          e->sample_rate == 44100.0f, "mono entry fields");
    CHECK(e->pcm[0] == 0 && e->pcm[1] == 100 && e->pcm[99] == 9900,
          "mono PCM copied");
    CHECK(sample_lib_slot_name(3) &&
          strcmp(sample_lib_slot_name(3), "KICK.WAV") == 0, "slot name");

    /* Native-format rule: a 24-bit file is refused at load rather than
     * converted, and a stereo 44.1 kHz file loads normally. */
    CHECK(sample_lib_load(1, 0) == 0, "load stereo into slot 0");
    {
        int guard = 0;

        while (sample_lib_poll() == 1 && guard++ < 1000) { }
    }
    e = sample_pool_get(0);
    CHECK(e->in_use && e->frames == 50 && e->channels == 2 &&
          e->sample_rate == 44100.0f, "stereo entry fields");
    CHECK(e->pcm[0] == 0 && e->pcm[1] == 0 && e->pcm[2] == 10 &&
          e->pcm[3] == -10, "stereo interleaved PCM");

    CHECK(sample_lib_load(2, 5) == 0, "24-bit load starts");
    {
        int guard = 0;

        while (sample_lib_poll() == 1 && guard++ < 1000) { }
    }
    CHECK(sample_lib_status() == SAMPLE_LIB_ERROR, "24-bit file refused");

    /* A rejected file leaves the loader in ERROR and a later load recovers. */
    CHECK(sample_lib_load(3, 1) == 0, "big file load starts");
    {
        int guard = 0;

        while (sample_lib_poll() == 1 && guard++ < 1000) { }
    }
    CHECK(sample_lib_status() == SAMPLE_LIB_ERROR, "bad WAV rejected");
    CHECK(sample_lib_load(0, 1) == 0, "loader recovers after an error");
    {
        int guard = 0;

        while (sample_lib_poll() == 1 && guard++ < 1000) { }
    }
    CHECK(sample_lib_status() == SAMPLE_LIB_DONE, "recovery load done");

    CHECK(sample_pool_bytes_total() == 12u * 1024u * 1024u,
          "sample pool is 12 MB");
    CHECK(sample_pool_bytes_used() > 0 &&
          sample_pool_bytes_used() <= sample_pool_bytes_total(),
          "sample pool usage is within the budget");

    /* Replace an existing slot: the old block is reused when it fits. */
    CHECK(sample_lib_load(0, 3) == 0, "replace slot 3");
    {
        int guard = 0;

        while (sample_lib_poll() == 1 && guard++ < 1000) { }
    }
    e = sample_pool_get(3);
    CHECK(e->in_use && e->frames == 100 && e->pcm[1] == 100,
          "slot replacement keeps the data");
}

static void test_pool_capacity(void)
{
    static int16_t big_pcm[500000];
    int slot;

    sample_pool_reset();
    CHECK(sample_pool_bytes_total() == 12u * 1024u * 1024u,
          "sample pool total is 12 MiB");

    /* 8 slots x (500000 + 250000) words = 6,000,000 words (~11.44 MiB),
     * well past the old 2 MiB cap, while a 9th slot exceeds 12 MiB. */
    for (slot = 0; slot < 8; slot++) {
        CHECK(sample_pool_add_at(slot, big_pcm, 500000u, 1, 44100.0f, 60) == slot,
              "allocate chunk past 2 MiB cap");
    }
    CHECK(sample_pool_bytes_used() == 6000000u * (uint32_t)sizeof(int16_t),
          "pool usage exceeds 2 MiB accurately");
    CHECK(sample_pool_bytes_used() > 2u * 1024u * 1024u &&
          sample_pool_bytes_used() <= sample_pool_bytes_total(),
          "pool usage sits between 2 MiB and 12 MiB");
    CHECK(sample_pool_add_at(8, big_pcm, 500000u, 1, 44100.0f, 60) == -1,
          "allocation past 12 MiB fails cleanly");

    sample_pool_reset();
}

static void test_audit_sample_lib_fixes(void)
{
    static uint8_t mono[512];
    static uint8_t bad_wav[64];
    static int16_t mono_pcm[64];
    uint32_t mono_len;
    int guard;

    sample_pool_reset();
    sample_lib_reset();
    s_file_count = 0;
    for (int i = 0; i < 64; i++) mono_pcm[i] = (int16_t)(i * 100);
    mono_len = make_wav(mono, mono_pcm, 64, 1, 16, 1, 44100);

    /* Malformed WAV with clen == 0xFFFFFFFFu (store-23 uint32 wrap). */
    memset(bad_wav, 0, sizeof bad_wav);
    memcpy(bad_wav, "RIFF", 4);
    put32(bad_wav + 4, 56u);
    memcpy(bad_wav + 8, "WAVE", 4);
    memcpy(bad_wav + 12, "JUNK", 4);
    put32(bad_wav + 16, 0xFFFFFFFFu);

    s_files[s_file_count++] = (fake_file_t){ "KICK.WAV", mono, mono_len };
    s_files[s_file_count++] = (fake_file_t){ "WRAP.WAV", bad_wav, sizeof bad_wav };
    sample_lib_set_fs(&s_fs);
    CHECK(sample_lib_scan() == 2, "audit: scan 2 files");
    CHECK(sample_lib_load(0, 0) == 0, "audit: load slot 0");
    guard = 0;
    while (sample_lib_poll() == 1 && guard++ < 1000) { }
    CHECK(sample_lib_slot_sample(0) == 0, "store-14: slot 0 loaded");

    /* store-14: directory rescan must keep loaded pool slot occupancy. */
    CHECK(sample_lib_scan() == 2, "store-14: rescan succeeds");
    CHECK(sample_lib_slot_sample(0) == 0,
          "store-14: slot 0 stays occupied after directory rescan");

    /* store-23: clen=0xFFFFFFFFu rejects cleanly without infinite loop. */
    CHECK(sample_lib_load(1, 1) == 0, "store-23: start malformed WAV load");
    guard = 0;
    while (sample_lib_poll() == 1 && guard++ < 1000) { }
    CHECK(sample_lib_status() == SAMPLE_LIB_ERROR && guard < 1000,
          "store-23: clen=0xFFFFFFFFu rejected cleanly");
    sample_pool_reset();
}

int main(void)
{
    test_library();
    test_pool_capacity();
    test_audit_sample_lib_fixes();

    printf("sample lib: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
