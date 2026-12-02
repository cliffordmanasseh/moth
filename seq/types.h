#ifndef SEQ_TYPES_H
#define SEQ_TYPES_H

/* Shared sequencer types. */

#include <stdint.h>

#include "event.h"
#include "harmony/scales.h"

#define SEQ_MAX_TRACKS 16
#define SEQ_PPQN 96
/* Note-ons one track can start in one block (the lookahead sizes its
 * note-off headroom with it). */
#define SEQ_MAX_CANDIDATES 8

/* Per-track transport state. */
typedef struct {
    uint8_t mute;
    uint8_t pad[3];
} seq_track_cfg_t;

#endif
