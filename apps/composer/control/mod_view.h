#ifndef COMPOSER_MOD_VIEW_H
#define COMPOSER_MOD_VIEW_H

/* The one adapter between the MOD page and the model.
 *
 * `seq/mod/mod.h` owns the 8 sources, the per-track 16-pin table, the named
 * Engine + MIX + FX destination list, the LFO/ENV/STEP/RAND configuration,
 * the seqlock view and the MOD_CMD::* command sink.  This file is the thin
 * UI-side wrapper:
 *
 *   mod_view_read()   copies the real seqlock view plus the track's engine
 *                     type and destination count.
 *   mod_view_send()   sends one MOD_CMD::* through the sink installed by the
 *                     frame; the page never mutates live model state.
 *
 * The destination rows are always `mod_dest_count/id/name/kind`, so an engine
 * switch updates the labels immediately and enum parameters are never
 * offered (the model excludes ENGINE_PARAM_DISCRETE from its list).
 */

#include <stdint.h>

#include "seq/mod/mod.h"

typedef struct {
    mod_view_t vm;       /* the real seqlock snapshot                       */
    int track;           /* 0..15                                           */
    int engine_type;     /* proj track's engine type                        */
    int n_dest;          /* mod_dest_count(engine_type)                     */
    char engine[12];     /* WAVETABLE / FM / DRUMS / SAMPLE                 */
} modv_view_t;

/* One MOD_CMD.  `index` is the pin / LFO / ENV slot, `a`/`b` the payload
 * words and `value` the float payload; see mod_cmd_kind_t. */
typedef int (*mod_view_send_fn)(void *user, int track, int kind, int index,
                                int a, int b, float value);

void mod_view_set_sink(mod_view_send_fn fn, void *user);

/* Copy the real seqlock view for one track.  No allocation, UI thread only. */
void mod_view_read(int track, modv_view_t *out);

/* The only write path.  Returns 1 when the sink accepted the command. */
int mod_view_send(int kind, int track, int index, int a, int b, float value);

/* Slot of the pin at (source, destination index), or -1. */
int mod_view_pin_slot(const modv_view_t *v, int src, int dest_index);

#endif /* COMPOSER_MOD_VIEW_H */
