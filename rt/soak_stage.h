#ifndef RT_SOAK_STAGE_H
#define RT_SOAK_STAGE_H

#include <stdint.h>

/* SOAK stall-detector limits, in milliseconds.
 *
 * The load stages are 1..9 (app_sd.c SOAK_STAGE), plus 60..63 for the
 * in-place apply.  Stage 9 is set after the project model is applied but
 * before the project-list refresh; a slow card read and that refresh share
 * one main-loop pass, so stage 9 needs the same generous limit as the read
 * itself.  Everything else is a normal 8 s stall. */
#define SOAK_LOAD_LIMIT_MS 90000u
#define SOAK_IDLE_LIMIT_MS  8000u

static inline int soak_stage_is_load(uint32_t stage)
{
    return (stage >= 1u && stage <= 9u) ||
           (stage >= 60u && stage <= 63u);
}

static inline uint32_t soak_stage_limit_ms(uint32_t stage)
{
    return soak_stage_is_load(stage) ? SOAK_LOAD_LIMIT_MS : SOAK_IDLE_LIMIT_MS;
}

#endif /* RT_SOAK_STAGE_H */
