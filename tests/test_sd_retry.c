/* Host test for apps/composer/core/sd_retry.c (BUG_HUNT 56): a read that
 * times out at the fast SD clock is retried and then the card drops to the
 * slow clock, so the PROJECT list no longer reports "NO SD CARD".  Includes
 * the real libplay FAT32 listing over a tiny in-memory volume. */
#include "sd_retry.h"
#include "fat32.h"

#include <stdio.h>
#include <string.h>

static int g_fail, g_checks;
#define CHECK(c, m) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s: %s\n", #c, m); } } while (0)

/* ---- fake card: 8 sectors, one FAT32 volume, no MBR ------------------- */
#define NSECT 8u
#define ROOT_LBA 2u              /* reserved 1 + 1 FAT sector */

static uint8_t disk[NSECT][512];
static int card_fast;            /* clock the fake card runs at */
static int fail_fast_lba = -1;   /* this LBA times out at the fast clock */
static int fail_slow_lba = -1;   /* this LBA also fails at the slow clock */
static int fail_once_lba = -1;   /* this LBA fails exactly once */
static int reads, clock_sets;

static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void make_volume(void)
{
    uint8_t *b = disk[0], *e = disk[ROOT_LBA];

    memset(disk, 0, sizeof disk);
    wr16(b + 11, 512);           /* bytes per sector */
    b[13] = 1;                   /* sectors per cluster */
    wr16(b + 14, 1);             /* reserved */
    b[16] = 1;                   /* FATs */
    wr32(b + 32, NSECT);         /* total sectors */
    wr32(b + 36, 1);             /* FAT size */
    wr32(b + 44, 2);             /* root cluster */
    b[510] = 0x55; b[511] = 0xAA;
    wr32(disk[1] + 0, 0x0FFFFFF8u);
    wr32(disk[1] + 4, 0x0FFFFFFFu);
    wr32(disk[1] + 8, 0x0FFFFFFFu);   /* root: one cluster, end of chain */
    memcpy(e, "DNB     PS2", 11);
    e[11] = 0x20;
    wr32(e + 28, 100);
}

static int fake_read(uint32_t lba, void *buf)
{
    reads++;
    if (lba >= NSECT) return -1;
    if ((int)lba == fail_once_lba) { fail_once_lba = -1; return -3; }
    if (card_fast && (int)lba == fail_fast_lba) return -3;
    if ((int)lba == fail_slow_lba) return -3;
    memcpy(buf, disk[lba], 512);
    return 0;
}

static int fake_set_clock(int fast)
{
    clock_sets++;
    card_fast = fast;
    return 0;
}

static void reset_card(int fast)
{
    card_fast = fast;
    fail_fast_lba = fail_slow_lba = fail_once_lba = -1;
    reads = clock_sets = 0;
}

/* ---- FAT32 device glue, as app_sd.c wires it -------------------------- */
static sd_retry_t g_r;

static int dev_read_retry(void *ctx, uint32_t lba, void *buf)
{
    (void)ctx;
    return sd_retry_read(&g_r, lba, buf, NULL);
}

static int dev_read_raw(void *ctx, uint32_t lba, void *buf)
{
    (void)ctx;
    return fake_read(lba, buf);
}

static int g_seen;
static void list_cb(void *ctx, const fat32_entry_t *e)
{
    (void)ctx;
    if (strcmp((const char *)e->name, "DNB.PS2") == 0) g_seen++;
}

int main(void)
{
    uint8_t buf[512];
    int down;

    make_volume();

    /* 1. clean read: no retry, clock untouched */
    reset_card(1);
    g_r = (sd_retry_t){ fake_read, fake_set_clock, 1, 0, 0, 0 };
    CHECK(sd_retry_read(&g_r, ROOT_LBA, buf, &down) == 0, "clean read");
    CHECK(reads == 1 && g_r.retries == 0 && !down && clock_sets == 0,
          "clean read costs one read");

    /* 2. one transient failure: the retry succeeds at the fast clock */
    reset_card(1);
    fail_once_lba = ROOT_LBA;
    g_r = (sd_retry_t){ fake_read, fake_set_clock, 1, 0, 0, 0 };
    CHECK(sd_retry_read(&g_r, ROOT_LBA, buf, &down) == 0, "transient read");
    CHECK(g_r.retries == 1 && g_r.fast == 1 && !down && clock_sets == 0,
          "transient: retried, stays fast");

    /* 3. fails at 6 MHz every time: drop to the slow clock and succeed */
    reset_card(1);
    fail_fast_lba = ROOT_LBA;
    g_r = (sd_retry_t){ fake_read, fake_set_clock, 1, 0, 0, 0 };
    CHECK(sd_retry_read(&g_r, ROOT_LBA, buf, &down) == 0, "downshift read");
    CHECK(down == 1 && g_r.fast == 0 && card_fast == 0 &&
          g_r.downshifts == 1 && g_r.failures == 0,
          "downshift: card now slow");
    CHECK(memcmp(buf, disk[ROOT_LBA], 512) == 0, "downshift: data correct");
    /* the slow clock is sticky: the next read is a single read */
    reads = 0;
    CHECK(sd_retry_read(&g_r, ROOT_LBA, buf, &down) == 0 && reads == 1 &&
          !down, "slow clock sticks for the session");

    /* 4. bad at every clock: one real failure, error returned */
    reset_card(1);
    fail_fast_lba = fail_slow_lba = ROOT_LBA;
    g_r = (sd_retry_t){ fake_read, fake_set_clock, 1, 0, 0, 0 };
    CHECK(sd_retry_read(&g_r, ROOT_LBA, buf, &down) != 0, "dead sector fails");
    CHECK(g_r.failures == 1 && g_r.downshifts == 1 && reads == 3,
          "dead sector: read, retry, slow read");

    /* 5. already slow: no clock change, two reads */
    reset_card(0);
    fail_slow_lba = ROOT_LBA;
    g_r = (sd_retry_t){ fake_read, fake_set_clock, 0, 0, 0, 0 };
    CHECK(sd_retry_read(&g_r, ROOT_LBA, buf, &down) != 0 && reads == 2 &&
          clock_sets == 0 && !down, "slow card: retry only");

    /* 6. the bug: the PROJECT list reads the root directory at 6 MHz */
    {
        static fat32_t fs;
        fat32_dev_t raw = { dev_read_raw, NULL, NULL, NULL, NULL, NULL };
        fat32_dev_t retry = { dev_read_retry, NULL, NULL, NULL, NULL, NULL };

        reset_card(1);
        fail_fast_lba = ROOT_LBA;
        g_seen = 0;
        CHECK(fat32_mount(&fs, &raw) == 0, "mount (raw)");
        CHECK(fat32_list(&fs, "/", list_cb, NULL) != 0,
              "without retry the root listing fails (NO SD CARD)");

        reset_card(1);
        fail_fast_lba = ROOT_LBA;
        g_seen = 0;
        g_r = (sd_retry_t){ fake_read, fake_set_clock, 1, 0, 0, 0 };
        CHECK(fat32_mount(&fs, &retry) == 0, "mount (retry)");
        CHECK(fat32_list(&fs, "/", list_cb, NULL) == 0 && g_seen == 1,
              "with retry the root listing finds DNB.PS2");
        CHECK(g_r.downshifts == 1, "listing dropped the card to slow");
    }

    printf("test_sd_retry: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
