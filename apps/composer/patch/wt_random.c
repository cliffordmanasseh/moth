#include "wt_random.h"

#include "engine/engines/wavetable.h"
#include "engine/engines/wavetable_table.h"

/* The wavetable patch randomizer (see wt_random.h).  Every decision is a
 * fixed draw order on one xorshift32 stream seeded with the step number, so
 * the patch is a pure function of S -- no stored RNG state, no rand(), and
 * the same step always gives the same sound. */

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

/* One uniform 0..1 draw (24 bits). */
__attribute__((noinline))
static float u01(uint32_t *s)
{
    return (float)(xs32(s) >> 8) * (1.0f / 16777216.0f);
}

__attribute__((noinline))
static float rangef(uint32_t *s, float lo, float hi)
{
    return lo + (hi - lo) * u01(s);
}

/* Consonant intervals only: the randomizer makes musical two-oscillator
 * patches, not clusters.  Mixed unison/octave/fifth/third material. */
static const int8_t k_interval[12] = {
    0, 0, 12, 12, -12, 7, 5, 4, 3, 19, 24, -5
};

/* The one envelope the patch may add, weighted towards position movement;
 * pitch is used less often so the patch stays a usable chord. */
static const uint8_t k_env_pick[8] = {
    WTENV_O1_POS, WTENV_O1_POS, WTENV_O2_POS, WTENV_O1_POS,
    WTENV_XMOD_DEPTH, WTENV_O1_PITCH, WTENV_O2_PITCH, WTENV_SUB_LEVEL
};

void wt_random_patch(int step, wt_rand_patch_t *out)
{
    uint32_t s;
    uint32_t r;
    int i;

    if (!out) return;
    s = 0x9E3779B9u ^ ((uint32_t)(step < 1 ? 1 : step) * 2654435761u);
    (void)xs32(&s);             /* one warm-up draw */

    out->o1_table = (int)(xs32(&s) % (uint32_t)WT_TABLES);
    out->o2_table = (int)(xs32(&s) % (uint32_t)WT_TABLES);
    if (out->o2_table == out->o1_table && (xs32(&s) & 1u))
        out->o2_table = (out->o2_table + 1) % WT_TABLES;
    out->o2_tune_st = k_interval[xs32(&s) % 12u];
    out->routing = (int)(xs32(&s) % 4u);
    out->xmod = rangef(&s, 0.0f, 1.0f);
    out->unison = (xs32(&s) % 4u == 0u) ? 0.0f : rangef(&s, 0.0f, 1.0f);

    /* Levels: O1 never falls below 0.65, so the patch is always audible. */
    out->o1_level = rangef(&s, 0.65f, 1.0f);
    out->o2_level = rangef(&s, 0.15f, 0.85f);

    /* A playable amp envelope: short attack, a real sustain, a moderate
     * release; the sustain is never zero so a held note keeps sounding. */
    out->amp_adsr[0] = rangef(&s, 0.001f, 0.06f);
    out->amp_adsr[1] = rangef(&s, 0.08f, 0.8f);
    out->amp_adsr[2] = rangef(&s, 0.45f, 0.9f);
    out->amp_adsr[3] = rangef(&s, 0.08f, 0.7f);

    /* One modulation envelope, four times in five. */
    r = xs32(&s);
    if ((r & 3u) != 0u) {
        out->env_target = k_env_pick[(r >> 8) % 8u];
        out->env_adsr[0] = rangef(&s, 0.0f, 0.05f);
        out->env_adsr[1] = rangef(&s, 0.05f, 0.9f);
        out->env_adsr[2] = rangef(&s, 0.0f, 0.6f);
        out->env_adsr[3] = rangef(&s, 0.05f, 0.6f);
    } else {
        out->env_target = -1;
        for (i = 0; i < 4; i++) out->env_adsr[i] = 0.0f;
    }

    /* Velocity: two draws in three leave it alone; otherwise a light
     * sensitivity on one source (never a silent-at-low-velocity patch). */
    r = xs32(&s);
    if ((r % 3u) != 0u) {
        out->vel_source = (int)((r >> 8) % 4u);
        out->vel = rangef(&s, 0.2f, 0.7f);
    } else {
        out->vel_source = -1;
        out->vel = 0.0f;
    }
}
