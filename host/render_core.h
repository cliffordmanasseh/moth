#ifndef HOST_RENDER_CORE_H
#define HOST_RENDER_CORE_H

#include "engine.h"
#include "script.h"

/* Apply a script to an initialized engine and render its duration.
 * Events are applied at 32-frame block boundaries.  raw != 0 leaves the master
 * soft clip out (tests use it to inspect the unclipped signal). */
void render_script(engine_t *e, const script_t *s, float *left, float *right,
                   size_t frames, int raw);

#endif
