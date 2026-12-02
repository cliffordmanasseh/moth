/* Unified STEP page: the generator data the GEN board reads.
 *
 * This is a thin wrapper over the unified generator core (seq/gen_unified.h,
 * which owns the data).  The seven-parameter matrix, the ranges, the enum tables, the ten
 * board scales and the source order all live in the core; this file only
 * translates the core's descriptors into the board's small view type and adds
 * the four-character carousel tags.
 *
 * No allocation, no printing, no libplay; the same file serves the board and
 * the host tests.
 */

#include "gen_board.h"

#include <string.h>

#include "seq/gen_unified.h"

/* Carousel tile tags: the source names compressed to four characters, in the
 * core's source order (STEP, Ants, Arp, ...). */
static const char *const s_abbr[GEN_SOURCES] = {
    "STEP", "ANTS", "ARP", "CALL", "CANO", "COND", "ECA", "EUCL",
    "LIFE", "LIQ", "LOGI", "LSYS", "MRKV", "MATH", "PATN",
    "PHYS", "SHFT", "STGN"
};

/* The translated descriptor the board reads.  One at a time is enough: the
 * main loop is single-threaded and every caller finishes with it before the
 * next call. */
static gen_param_t s_param;

int gen_board_source_count(void)
{
    return seq_ugen_source_count();
}

const char *gen_board_source_name(int source)
{
    const char *n = seq_ugen_source_name(source);

    return n ? n : "?";
}

const char *gen_board_source_abbr(int source)
{
    if (source < 0 || source >= GEN_SOURCES) return "?";
    return s_abbr[source];
}

const gen_param_t *gen_board_param(int source, int idx)
{
    const seq_ugen_param_t *p = seq_ugen_param(source, idx);

    if (!p) return NULL;
    s_param.label = p->name ? p->name : "ALGO";
    s_param.short_label = p->short_name ? p->short_name : "ALGO";
    s_param.min = p->min;
    s_param.max = p->max;
    s_param.kind = p->type;
    s_param.names = p->names;
    s_param.nnames = p->nnames;
    return &s_param;
}

const char *gen_board_scale_name(int idx)
{
    return seq_ugen_scale_name(idx);
}

int gen_board_scale_type(int idx)
{
    return seq_ugen_scale_type(idx);
}

const char *gen_board_playhead_name(int idx)
{
    return seq_lane_playhead_name(idx);
}
