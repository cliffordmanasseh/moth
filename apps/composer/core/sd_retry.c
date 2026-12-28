/* SD read retry and clock fallback.  See sd_retry.h. */
#include "sd_retry.h"

#include <stddef.h>

#if defined(__arm__)
#pragma GCC optimize("Os")
#endif

int sd_retry_read(sd_retry_t *r, uint32_t lba, void *buf, int *downshifted)
{
    int rc;

    if (downshifted) *downshifted = 0;
    if (r == NULL || r->read == NULL || buf == NULL) return -1;

    rc = r->read(lba, buf);
    if (rc == 0) return 0;

    r->retries++;
    rc = r->read(lba, buf);
    if (rc == 0) return 0;

    if (r->fast && r->set_clock && r->set_clock(0) == 0) {
        r->fast = 0;
        r->downshifts++;
        if (downshifted) *downshifted = 1;
        rc = r->read(lba, buf);
        if (rc == 0) return 0;
    }
    r->failures++;
    return rc;
}
