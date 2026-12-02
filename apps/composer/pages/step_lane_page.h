#ifndef COMPOSER_STEP_LANE_PAGE_H
#define COMPOSER_STEP_LANE_PAGE_H

/* The STEP idle page: the 3x5 dial board under the slim 16-step mini-bar.
 * The pads show the lane grid; this file only draws the panel. */

#include "ui/gfx.h"
#include "ui/theme.h"
#include "step_lane.h"

void step_lane_page_draw(ui_dl_t *dl, const ui_theme_t *t,
                         const step_page_view_t *v);

#endif /* COMPOSER_STEP_LANE_PAGE_H */
