#include "param.h"
#include "rt/fastmath.h"

#include <math.h>
#include <string.h>

static uint8_t engine_curve(const engine_param_info_t *pi)
{
    if (pi->min > 0.0f && pi->max / pi->min > 50.0f) return PARAM_CURVE_EXP;
    if (pi->min < 0.0f && pi->max > 0.0f &&
        fast_fabsf(pi->min + pi->max) < 0.01f * pi->max)
        return PARAM_CURVE_BIPOLAR;
    return PARAM_CURVE_LIN;
}

int param_desc(param_addr_t addr, int type, param_desc_t *out)
{
    int domain = param_domain(addr);
    int index = param_index(addr);

    if (!out) return -1;
    memset(out, 0, sizeof *out);
    out->addr = addr;

    if (domain == PARAM_DOMAIN_ENG) {
        const engine_vtable_t *vt = engine_type(type);
        const engine_param_info_t *pi;

        if (!vt || index >= (int)vt->param_count) return -1;
        pi = &vt->param_info[index];
        out->name = pi->name;
        out->unit = pi->unit;
        out->min = pi->min;
        out->max = pi->max;
        out->def = pi->def;
        out->curve = engine_curve(pi);
        out->flags = PARAM_LOCKABLE | PARAM_AUTOMATABLE | PARAM_MODULATABLE;
        return 0;
    }

    return -1;
}

uint16_t param_to_norm(const param_desc_t *d, float v)
{
    float f;

    if (!d) return 0;
    if (v < d->min) v = d->min;
    if (v > d->max) v = d->max;
    if (d->max <= d->min) return 0;
    if (d->curve == PARAM_CURVE_EXP && d->min > 0.0f) {
        f = fast_logf(v / d->min) / fast_logf(d->max / d->min);
    } else {
        f = (v - d->min) / (d->max - d->min);
    }
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    return (uint16_t)(f * 65535.0f + 0.5f);
}

float param_from_norm(const param_desc_t *d, uint16_t n)
{
    float f;

    if (!d) return 0.0f;
    f = (float)n * (1.0f / 65535.0f);
    if (d->curve == PARAM_CURVE_EXP && d->min > 0.0f) {
        return d->min * fast_expf(f * fast_logf(d->max / d->min));
    }
    {
        float v = d->min + f * (d->max - d->min);

        if (d->curve == PARAM_CURVE_INT || d->curve == PARAM_CURVE_ENUM)
            v = fast_floorf(v + 0.5f);
        return v;
    }
}
