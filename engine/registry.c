#include "engine.h"

#include <string.h>

/* Adding an engine is one new file plus one line here.  The core (engine.c)
 * does not change. */
extern const engine_vtable_t engine_wavetable;
extern const engine_vtable_t engine_fm;
extern const engine_vtable_t engine_drums2;
extern const engine_vtable_t engine_sample;

/* The order is the saved engine id (ENGINE_ID_*). */
static const engine_vtable_t *const engine_table[] = {
    &engine_wavetable,
    &engine_fm,
    &engine_drums2,
    &engine_sample,
};

_Static_assert(sizeof engine_table / sizeof engine_table[0] == ENGINE_ID_COUNT,
               "registry table and ENGINE_ID_COUNT disagree");

int engine_type_count(void)
{
    return (int)(sizeof engine_table / sizeof engine_table[0]);
}

const engine_vtable_t *engine_type(int index)
{
    if (index < 0 || index >= engine_type_count()) return NULL;
    return engine_table[index];
}

const char *engine_type_name(int index)
{
    const engine_vtable_t *vt = engine_type(index);
    return vt ? vt->name : "?";
}

int engine_type_find(const char *name)
{
    int i;

    if (!name) return -1;
    for (i = 0; i < engine_type_count(); i++) {
        if (strcmp(engine_table[i]->name, name) == 0) return i;
    }
    return -1;
}
