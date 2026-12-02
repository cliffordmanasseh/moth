/* Boot-order regression: the order main() must keep.
 *
 * An early image ran its audio DMA (344 callbacks/s, 0 underruns) while the
 * engine never allocated a voice: the note source was empty, not the audio
 * path.  Two boot-order defects were found around it:
 *   - .project_bss / .sample_bss are NOLOAD and libplay's startup clears only
 *     .sdram_bss, so the SDRAM state the sequencer reads started as garbage;
 *   - proj_init() defaults the lane blocks through the 256 KiB page pool, so
 *     the pool must be initialised first.
 * This test is the contract: the app's recorded sequence must satisfy it and
 * every single violation must be rejected. */

#include "boot_order.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)

/* The order apps/composer/core/main.c records. */
static const uint8_t good[] = {
    BOOT_RAMFUNC, BOOT_CLOCK, BOOT_SDRAM, BOOT_POOLS, BOOT_DISPLAY,
    BOOT_INPUT, BOOT_LANE_POOL, BOOT_PROJECT, BOOT_LANE_STORE,
    BOOT_SESSION, BOOT_GEN_BOARD, BOOT_ENGINE, BOOT_PROJECT_LOAD, BOOT_PUMP,
    BOOT_AUDIO
};

static void feed(const uint8_t *seq, int n)
{
    boot_order_reset();
    for (int i = 0; i < n; i++) boot_order_record(seq[i]);
}

static int find(const uint8_t *seq, int n, uint8_t id)
{
    for (int i = 0; i < n; i++) if (seq[i] == id) return i;
    return -1;
}

/* Swap the first occurrence of a and b: one order violation, nothing else. */
static void swap_ids(uint8_t *seq, int n, uint8_t a, uint8_t b)
{
    int i = find(seq, n, a), j = find(seq, n, b);
    uint8_t t;

    if (i < 0 || j < 0) return;
    t = seq[i];
    seq[i] = seq[j];
    seq[j] = t;
}

int main(void)
{
    uint8_t seq[sizeof good];
    int n = (int)sizeof good;

    fails = 0;

    feed(good, n);
    CHECK(boot_order_check() == 0, "the app's boot order satisfies the rules");
    CHECK(boot_order_audio_count() == 1, "audio starts exactly once at boot");
    CHECK(boot_order_seen(BOOT_POOLS), "the SDRAM pools are cleared");
    CHECK(boot_order_seen(BOOT_ENGINE), "the engine ran before audio");

    /* Audio before the engine (the sine table is built in engine_init). */
    memcpy(seq, good, sizeof good);
    swap_ids(seq, n, BOOT_ENGINE, BOOT_AUDIO);
    feed(seq, n);
    CHECK(boot_order_check() != 0, "audio before engine is rejected");

    /* Project defaults before the lane page pool. */
    memcpy(seq, good, sizeof good);
    swap_ids(seq, n, BOOT_LANE_POOL, BOOT_PROJECT);
    feed(seq, n);
    CHECK(boot_order_check() != 0,
          "proj_init before the lane pool is rejected");

    /* SDRAM state written before it was cleared. */
    memcpy(seq, good, sizeof good);
    swap_ids(seq, n, BOOT_POOLS, BOOT_SDRAM);
    feed(seq, n);
    CHECK(boot_order_check() != 0,
          "pools written before SDRAM init is rejected");

    /* No pump before audio: the first callback would drain an empty FIFO. */
    memcpy(seq, good, sizeof good);
    swap_ids(seq, n, BOOT_PUMP, BOOT_AUDIO);
    feed(seq, n);
    CHECK(boot_order_check() != 0, "audio before the pump is rejected");

    /* A step missing entirely must fail too. */
    feed(good, n - 1);
    CHECK(boot_order_check() != 0, "a missing audio step is rejected");

    /* Two audio starts at boot (a double init) must fail. */
    feed(good, n);
    boot_order_record(BOOT_AUDIO);
    CHECK(boot_order_check() != 0, "a double audio start is rejected");

    /* Re-recording a seen step keeps its first position. */
    feed(good, n);
    boot_order_record(BOOT_CLOCK);
    CHECK(boot_order_check() == 0, "re-recording a step does not move it");

    printf("test_boot_order: %d checks, %d failures\n", 10, fails);
    return fails ? 1 : 0;
}
