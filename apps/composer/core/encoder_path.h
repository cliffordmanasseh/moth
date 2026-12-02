#ifndef APPS_COMPOSER_ENCODER_PATH_H
#define APPS_COMPOSER_ENCODER_PATH_H

/* Signed multi-detent encoder delta for the composer main loop.
 *
 * libplay's hal_encoder_poll() historically returned only -1/0/+1 and
 * advanced its internal counter, so a fast turn lost every extra detent.
 * hal_encoder_detents() exposes the cumulative signed count; this helper
 * turns it into a per-iteration delta and clamps absurd jumps (a wrap or a
 * glitch) to one UI page.  Call encoder_path_reset() once before the loop.
 *
 * Reset/read are main-loop only; no audio or ISR use. */

#include <stdint.h>

#define ENCODER_PATH_MAX_STEP 16

void encoder_path_reset(int32_t total);
int encoder_path_delta(int32_t total);

#endif /* APPS_COMPOSER_ENCODER_PATH_H */
