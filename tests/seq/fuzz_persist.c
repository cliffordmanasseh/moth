#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine.h"
#include "model.h"
#include "persist.h"
#include "project.h"
#include "seq/mod/mod.h"

/* Simple PRNG (xoshiro256**) for reproducible fuzz runs */
static uint64_t s_rng[4] = {
    0x123456789ABCDEF0ULL,
    0xFEDCBA9876543210ULL,
    0x0123456789ABCDEFULL,
    0x89ABCDEF01234567ULL
};

static inline uint64_t rotl(const uint64_t x, int k)
{
    return (x << k) | (x >> (64 - k));
}

static uint64_t rng_next(void)
{
    const uint64_t result = rotl(s_rng[1] * 5, 7) * 9;
    const uint64_t t = s_rng[1] << 17;

    s_rng[2] ^= s_rng[0];
    s_rng[3] ^= s_rng[1];
    s_rng[1] ^= s_rng[2];
    s_rng[0] ^= s_rng[3];

    s_rng[2] ^= t;
    s_rng[3] = rotl(s_rng[3], 45);

    return result;
}

static uint32_t rng_u32(void)
{
    return (uint32_t)rng_next();
}

static void recrc(uint8_t *buf, size_t len)
{
    uint32_t crc = seq_crc32(buf + SEQ_PERSIST_HEADER, len - SEQ_PERSIST_HEADER);

    buf[12] = (uint8_t)(crc & 0xFFu);
    buf[13] = (uint8_t)((crc >> 8) & 0xFFu);
    buf[14] = (uint8_t)((crc >> 16) & 0xFFu);
    buf[15] = (uint8_t)((crc >> 24) & 0xFFu);
}

static void render_some(engine_t *e, int blocks)
{
    float l[32], r[32];
    int b;

    engine_note_on(e, 0, 60, 0.8f);
    engine_note_on(e, 5, 48, 0.8f);
    for (b = 0; b < blocks; b++) engine_render(e, l, r, 32);
}

/* The project file the board writes (MODS + ENGN + project chunks): every
 * load path must survive mutated payloads with a valid CRC, truncation and
 * oversize chunk lengths, and an accepted file must render. */
int main(void)
{
    static uint8_t mut_buf[1 << 20];
    static uint8_t full_buf[1 << 20];
    static engine_t e, te;
    proj_project_t *p = proj_get();
    engine_config_t ecfg;
    size_t full_len;
    int i, iter, accepted = 0, rejected = 0;

    printf("fuzz_persist: initializing base state...\n");
    engine_config_defaults(&ecfg);
    ecfg.sample_rate = 44100.0f;
    ecfg.max_voices = 32;
    engine_init(&e, &ecfg);
    for (i = 0; i < 16; i++) {
        engine_set_type(&e, i, i % ENGINE_ID_COUNT);
        engine_set_volume(&e, i, 0.7f);
        engine_set_pan(&e, i, (float)(i - 8) / 8.0f);
    }
    proj_init(p);
    p->tempo = 133.0f;
    for (i = 0; i < 16; i++) {
        seq_lane_step_t *c = seq_lane_cell(&p->track[i].pattern[0].lanes, 0, i);

        if (!c) continue;
        seq_lane_defaults(c);
        c->flags = SEQ_LANE_FLAG_ON;
        c->note = (uint8_t)(40 + i);
        p->track[i].pattern[0].used = 1;
    }
    mod_init(44100.0f, 1u);
    (void)mod_pin_set(0, 0, MOD_SRC_L1, (int)MOD_DEST_VOLUME, 40);

    full_len = project_file_save(&e, p, full_buf, sizeof full_buf);
    if (full_len == 0) {
        fprintf(stderr, "project_file_save failed\n");
        return 1;
    }
    printf("fuzz_persist: base project file is %zu bytes\n", full_len);

    /* 1. Mutated payloads with a valid CRC. */
    printf("fuzz_persist: running 10,000 mutated iterations with valid CRC...\n");
    for (iter = 0; iter < 10000; iter++) {
        uint32_t n_mut = 1u + (rng_u32() % 300u);

        memcpy(mut_buf, full_buf, full_len);
        for (uint32_t k = 0; k < n_mut; k++) {
            size_t off = SEQ_PERSIST_HEADER +
                         (size_t)(rng_u32() % (uint32_t)(full_len - SEQ_PERSIST_HEADER));
            mut_buf[off] = (uint8_t)(rng_u32() & 0xFFu);
        }
        recrc(mut_buf, full_len);
        engine_init(&te, &ecfg);
        if (project_file_load(&te, p, mut_buf, full_len) > 0) {
            accepted++;
            if (iter % 16 == 0) render_some(&te, 64);
        } else {
            rejected++;
        }
    }
    printf("fuzz_persist: 10,000 iterations complete (accepted=%d, rejected=%d)\n",
           accepted, rejected);

    /* 2. Truncation at every byte offset, raw and with a fixed-up header. */
    printf("fuzz_persist: testing truncation at all byte offsets 0..%zu...\n", full_len);
    for (size_t trunc = 0; trunc <= full_len; trunc++)
        (void)project_file_load(&te, p, full_buf, trunc);
    for (size_t trunc = SEQ_PERSIST_HEADER; trunc <= full_len; trunc += 128) {
        memcpy(mut_buf, full_buf, trunc);
        mut_buf[8] = (uint8_t)(trunc & 0xFFu);
        mut_buf[9] = (uint8_t)((trunc >> 8) & 0xFFu);
        mut_buf[10] = (uint8_t)((trunc >> 16) & 0xFFu);
        mut_buf[11] = (uint8_t)((trunc >> 24) & 0xFFu);
        recrc(mut_buf, trunc);
        (void)project_file_load(&te, p, mut_buf, trunc);
        (void)engine_patch_load(&te, 0, mut_buf, trunc);
    }
    printf("fuzz_persist: truncation sweep complete\n");

    /* 3. Oversize chunk lengths in the first chunk header. */
    printf("fuzz_persist: testing oversize chunk lengths...\n");
    {
        const uint32_t bad_sizes[] = {
            0u, 1u, 2u, 3u, 4u, 7u,
            0x7FFFFFFFu, 0x80000000u, 0xFFFFFF00u, 0xFFFFFFFFu,
            (uint32_t)full_len, (uint32_t)full_len + 1u,
            (uint32_t)full_len + 1000u, 0x10000000u
        };

        for (size_t idx = 0; idx < sizeof bad_sizes / sizeof bad_sizes[0]; idx++) {
            uint32_t bad_sz = bad_sizes[idx];

            memcpy(mut_buf, full_buf, full_len);
            mut_buf[20] = (uint8_t)(bad_sz & 0xFFu);
            mut_buf[21] = (uint8_t)((bad_sz >> 8) & 0xFFu);
            mut_buf[22] = (uint8_t)((bad_sz >> 16) & 0xFFu);
            mut_buf[23] = (uint8_t)((bad_sz >> 24) & 0xFFu);
            recrc(mut_buf, full_len);
            (void)project_file_load(&te, p, mut_buf, full_len);
        }
    }
    printf("fuzz_persist: oversize chunk length tests complete\n");
    printf("fuzz_persist: all fuzz tests passed cleanly!\n");
    return 0;
}
