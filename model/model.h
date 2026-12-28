#ifndef MODEL_MODEL_H
#define MODEL_MODEL_H

/* The project file: the PSYN chunk container (seq/persist.h) with the MOD
 * matrix (MODS), the engine sound settings (ENGN) and the project chunks
 * (model/project.h). */

#include <stdint.h>

#include "engine.h"
#include "param.h"
#include "persist.h"
#include "project.h"

#define ENGN_CHUNK_VERSION 2u

int engine_persist_add_engn(seq_persist_writer_t *w, const engine_t *e);
int engine_persist_read_engn(engine_t *e, const void *data, size_t size);

/* Load a single-track patch into track. */
int engine_patch_load(engine_t *e, int track, const void *buf, size_t len);

/* Build the project container chunks without computing the trailing CRC32 so
 * callers can release realtime locks before calling seq_persist_finish(w_out).
 * Returns the chunk payload byte count (> 0) or 0 on failure. */
size_t project_file_build(const engine_t *e, const proj_project_t *p,
                          void *buf, size_t cap, seq_persist_writer_t *w_out);
/* Save the whole project; returns the byte count, 0 on failure. */
size_t project_file_save(const engine_t *e, const proj_project_t *p,
                         void *buf, size_t cap);
/* Load a project file.  Returns proj_load()'s result (> 0) or -1. */
int project_file_load(engine_t *e, proj_project_t *p, const void *buf,
                      size_t len);

#endif
