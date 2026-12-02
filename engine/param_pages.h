#ifndef ENGINE_PARAM_PAGES_H
#define ENGINE_PARAM_PAGES_H

/* Read-only front-panel parameter pages.  Each page is 15 parameter ids in
 * the order they appear under knobs K1..K15; -1 marks an empty slot. */

#include <stdint.h>

#define ENGINE_PAGE_KNOBS 15
#define ENGINE_KNOB_PAGE  13

const int8_t *engine_page(int type, int page);

/* Contextual knobs (K): page 0 = the 13 most useful parameters, later pages
 * = the rest in declaration order.  Returns the number of pages for a type. */
int engine_knob_pages(int type);
/* Fill out_ids[13] with parameter ids (-1 = empty).  Returns 1 when the page
 * exists, 0 past the last page. */
int engine_knob_page(int type, int page, int8_t out_ids[ENGINE_KNOB_PAGE]);

#endif
