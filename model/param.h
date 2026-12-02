#ifndef MODEL_PARAM_H
#define MODEL_PARAM_H

/* Parameter system: addresses, descriptors and 16-bit normalised values.
 * Descriptors borrow the engine tables rather than copying them. */

#include <stdint.h>

#include "engine.h"

typedef uint16_t param_addr_t;

enum {
    PARAM_DOMAIN_ENG = 0,
    PARAM_DOMAIN_FX
};

#define PARAM_SCOPE_GLOBAL 16

enum {
    PARAM_CURVE_LIN = 0,
    PARAM_CURVE_EXP,
    PARAM_CURVE_BIPOLAR,
    PARAM_CURVE_INT,
    PARAM_CURVE_ENUM
};

enum {
    PARAM_LOCKABLE = 1u << 0,
    PARAM_AUTOMATABLE = 1u << 1,
    PARAM_MODULATABLE = 1u << 2,
    PARAM_STRUCTURAL = 1u << 3
};

typedef struct {
    param_addr_t addr;
    const char *name;           /* borrowed, <= 10 chars ideally           */
    const char *short_name;     /* optional, may be NULL                   */
    const char *unit;
    float min;
    float max;
    float def;
    uint8_t curve;
    uint8_t flags;
    uint8_t enum_count;
    const char *const *enum_names;
} param_desc_t;

static inline param_addr_t param_make(int scope, int domain, int index)
{
    return (param_addr_t)(((uint32_t)(scope & 31) << 11) |
                          ((uint32_t)(domain & 7) << 8) |
                          (uint32_t)(index & 0xFF));
}

static inline int param_scope(param_addr_t a) { return (int)(a >> 11) & 31; }
static inline int param_domain(param_addr_t a) { return (int)(a >> 8) & 7; }
static inline int param_index(param_addr_t a) { return (int)a & 0xFF; }

/* Look up an engine parameter descriptor; engine_type is the track's
 * engine. */
int param_desc(param_addr_t addr, int engine_type, param_desc_t *out);

uint16_t param_to_norm(const param_desc_t *d, float v);
float param_from_norm(const param_desc_t *d, uint16_t n);


#endif
