#include "param_pages.h"
#include "engine.h"

#include <string.h>

static const int8_t wt_page[ENGINE_PAGE_KNOBS] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14
};
static const int8_t fm_page[ENGINE_PAGE_KNOBS] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 14, 18, 22, 26
};
static const int8_t drums2_page[ENGINE_PAGE_KNOBS] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14
};
/* PLAY & CHOP page, in the mockup's knob order (rows read left to right). */
static const int8_t sample_page[ENGINE_PAGE_KNOBS] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14
};

/* Indexed by engine id (ENGINE_ID_*); an id outside the table answers "no
 * preferred order" (engine_page()/engine_knob_page()). */
static const int8_t *const pages[] = {
    wt_page, fm_page, drums2_page, sample_page
};

_Static_assert(sizeof pages / sizeof pages[0] == ENGINE_ID_COUNT,
               "one page table per engine id");

#define ENGINE_PAGE_COUNT ((int)(sizeof pages / sizeof pages[0]))

const int8_t *engine_page(int type, int page)
{
    if (page != 0 || type < 0 || type >= ENGINE_PAGE_COUNT) return 0;
    return pages[type];
}

/* Contextual knob pages (K): page 0 is the 13 most useful parameters in the
 * per-engine order above; later pages continue with the remaining
 * parameters in declaration order.  Every parameter appears exactly once. */
static int knob_param_count(int type)
{
    const engine_vtable_t *vt = engine_type(type);

    return vt ? (int)vt->param_count : 0;
}

int engine_knob_pages(int type)
{
    int count = knob_param_count(type);

    if (count <= 0) return 0;
    return (count + ENGINE_KNOB_PAGE - 1) / ENGINE_KNOB_PAGE;
}

int engine_knob_page(int type, int page, int8_t out_ids[ENGINE_KNOB_PAGE])
{
    uint32_t seen[8];           /* 256 parameter ids */
    int count = knob_param_count(type);
    int wanted = page * ENGINE_KNOB_PAGE;
    int emitted = 0;
    int i;

    if (!out_ids || count <= 0 || page < 0) return 0;
    if (wanted >= count) return 0;
    memset(out_ids, -1, ENGINE_KNOB_PAGE);
    memset(seen, 0, sizeof seen);

    /* Preferred order first (the page table is at most 15 long). */
    if (type >= 0 && type < ENGINE_PAGE_COUNT) {
        const int8_t *pref = pages[type];

        for (i = 0; i < ENGINE_PAGE_KNOBS; i++) {
            int id = pref[i];

            if (id < 0 || id >= count || (seen[id >> 5] & (1u << (id & 31))))
                continue;
            seen[id >> 5] |= 1u << (id & 31);
            if (wanted > 0) { wanted--; continue; }
            if (emitted < ENGINE_KNOB_PAGE) out_ids[emitted++] = (int8_t)id;
        }
    }
    /* Then every remaining parameter in declaration order.  Parameters
     * whose engine table unit is "internal" (the FM envelope extension's
     * env_slot registration) are engine plumbing, not playable controls:
     * they stay off the contextual knob pages. */
    for (i = 0; i < count && emitted < ENGINE_KNOB_PAGE; i++) {
        const engine_param_info_t *pi = engine_param_info(type, i);

        if (engine_param_is_internal(pi)) {
            seen[i >> 5] |= 1u << (i & 31);
            continue;
        }
        if (seen[i >> 5] & (1u << (i & 31))) continue;
        seen[i >> 5] |= 1u << (i & 31);
        if (wanted > 0) { wanted--; continue; }
        out_ids[emitted++] = (int8_t)i;
    }
    return emitted > 0;
}
