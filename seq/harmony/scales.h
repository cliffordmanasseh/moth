#ifndef SEQ_SCALES_H
#define SEQ_SCALES_H

/* Scale and chord quantiser.
 *
 * Scales are 12-bit masks, so a custom scale is just a mask.  The base set is
 * 25 scales; the harmony layer grows it past 40 and adds progressions.
 */

#include <stdint.h>

typedef struct {
    uint8_t root;           /* 0 = C ... 11 = B                          */
    uint8_t nnotes;         /* notes per octave                          */
    uint16_t mask;          /* bit i: semitone i belongs to the scale    */
    uint8_t chord;          /* chord type index                          */
    uint8_t inversion;
} seq_scale_t;

void seq_scale_init(seq_scale_t *s, int root, int type);
void seq_scale_sanitize(seq_scale_t *s);

int seq_scale_type_count(void);
const char *seq_scale_type_name(int type);
int seq_scale_type_find(const char *name);

int seq_scale_chord_count(void);
int seq_scale_chord_notes(int chord);
int seq_scale_chord_interval(int chord, int index);

int seq_scale_degree(const seq_scale_t *s, int degree);
int seq_scale_quantise(const seq_scale_t *s, int note);
int seq_scale_is_note(const seq_scale_t *s, int note);

#endif
