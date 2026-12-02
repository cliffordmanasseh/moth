#ifndef MODEL_SAMPLE_EDIT_H
#define MODEL_SAMPLE_EDIT_H

/* Sample editor backend: in-place PCM edits and slice markers.
 *
 * The browser/SOUND pages call these; the audio engine sees the same
 * sample_entry_t pool.  No allocation, no libm, control context only.
 */

#include <stdint.h>
#include <stddef.h>


/* Peak-normalise to `peak` (0..1). */
int sample_edit_normalize(int id, float peak);
int sample_edit_reverse(int id);

int sample_edit_slice_equal(int id, int count);
int sample_edit_slice_add(int id, uint32_t frame);
int sample_edit_slice_clear(int id);
/* starts[0] must be 0; the last slice ends at frames. */
int sample_edit_slice_manual(int id, const uint32_t *starts, int count);
/* Simple energy-onset detector; fills up to max_slices. */
int sample_edit_slice_transient(int id, int max_slices, float threshold);

#endif /* MODEL_SAMPLE_EDIT_H */
