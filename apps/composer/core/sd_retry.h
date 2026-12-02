#ifndef COMPOSER_SD_RETRY_H
#define COMPOSER_SD_RETRY_H
/* SD single-sector read with retry and clock fallback.
 *
 * The card runs at 6 MHz after mount.  A marginal card (or bus) can time
 * out one read at that clock; without a retry the FAT layer reports the
 * error upwards and, for example, the PROJECT page shows "NO SD CARD"
 * (BUG_HUNT 56).  Policy for one read:
 *   1. read; on success done
 *   2. read again at the same clock
 *   3. if still failing at the fast clock: drop to the slow clock for the
 *      rest of the session and read once more
 * Pure logic over callbacks, so the host tests drive it with a fake card. */
#include <stdint.h>

typedef struct {
    int (*read)(uint32_t lba, void *buf);   /* 0 = ok */
    int (*set_clock)(int fast);             /* 0 = ok */
    int fast;                               /* current clock: 1 = 6 MHz */
    uint32_t retries;                       /* reads that needed a retry */
    uint32_t downshifts;                    /* fast -> slow switches */
    uint32_t failures;                      /* reads that failed for good */
} sd_retry_t;

/* Returns 0 on success, else the last read error.  *downshifted is set to
 * 1 when this call switched the card to the slow clock (may be NULL). */
int sd_retry_read(sd_retry_t *r, uint32_t lba, void *buf, int *downshifted);

#endif
