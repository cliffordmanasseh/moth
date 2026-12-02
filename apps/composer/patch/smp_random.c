#include "smp_random.h"

/* The sampler randomizer (see smp_random.h).  A fixed draw order on one
 * xorshift32 stream seeded with the step number, so the patch is a pure
 * function of S and the rack shape. */

__attribute__((noinline))
static uint32_t xs32(uint32_t *s)
{
    uint32_t x = *s;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static float u01(uint32_t *s)
{
    return (float)(xs32(s) >> 8) * (1.0f / 16777216.0f);
}

static float rangef(uint32_t *s, float lo, float hi)
{
    return lo + (hi - lo) * u01(s);
}

void smp_random_patch(int step, const uint8_t *slot_slices, int count,
                      smp_rand_patch_t *out)
{
    uint32_t s;
    int i;
    int avail = count;

    if (!out) return;
    i = step < 1 ? 1 : step;
    s = 0x9E3779B9u ^ ((uint32_t)i * 2654435761u);
    (void)xs32(&s);             /* one warm-up draw */

    if (count < 1) count = 1;
    out->slot = (int)(xs32(&s) % (uint32_t)count);
    {
        int slices = (slot_slices && out->slot < avail)
                     ? (int)slot_slices[out->slot] : 0;

        if (slices > 1 && (xs32(&s) % 3u) != 0u)
            out->slice = 1 + (int)(xs32(&s) % (uint32_t)slices);
        else
            out->slice = 0;
    }
    out->tune = (float)((int)(xs32(&s) % 15u) - 7);
    out->fine = rangef(&s, -20.0f, 20.0f);
    out->start = rangef(&s, 0.0f, 0.35f);
    out->end = rangef(&s, 0.65f, 1.0f);
    out->reverse = (xs32(&s) % 4u) == 0u;
    out->loop_mode = (xs32(&s) % 4u) == 0u ? 1 : 0;
    out->eco = (xs32(&s) % 4u) == 0u;

    /* A playable amp envelope: short attack, real sustain, moderate release. */
    out->amp_attack = rangef(&s, 0.001f, 0.08f);
    out->amp_decay = rangef(&s, 0.12f, 1.1f);
    out->amp_sustain = rangef(&s, 0.45f, 0.95f);
    out->amp_release = rangef(&s, 0.05f, 0.8f);
    out->amp_hold = rangef(&s, 0.0f, 0.25f);

    /* Pitch sweep three times in four; the fourth leaves the target off. */
    if ((xs32(&s) % 4u) != 0u) {
        out->pitch_on = 1;
        out->pitch_attack = rangef(&s, 0.001f, 0.03f);
        out->pitch_decay = rangef(&s, 0.03f, 0.6f);
        out->pitch_sustain = rangef(&s, 0.0f, 0.35f);
        out->pitch_release = rangef(&s, 0.03f, 0.5f);
    } else {
        out->pitch_on = 0;
        out->pitch_attack = 0.0f;
        out->pitch_decay = 0.0f;
        out->pitch_sustain = 0.0f;
        out->pitch_release = 0.0f;
    }

    out->vel_amp = rangef(&s, 0.25f, 0.85f);
    out->vel_start = rangef(&s, 0.0f, 0.45f);
}
