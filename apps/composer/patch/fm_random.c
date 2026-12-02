#include "fm_random.h"
#include "fm_xy.h"
#include "engine/engines/fm.h"

/* The FM patch randomizer (see fm_random.h).  Every decision is a pure
 * function of the xorshift32 stream, in a fixed draw order, so the same
 * seed and the same number of steps always give the same patch,
 * envelopes included.  The carrier/modulator split of the drawn
 * algorithm comes from the same routing masks the engine renders
 * (fm_xy.h). */

__attribute__((noinline))
static uint32_t xs32(uint32_t *s)
{
    uint32_t x = *s ? *s : 0x6D2B79F5u;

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

/* The curated ratio set: musical harmonics with a rare inharmonic
 * bell/metal pick (about one draw in eight). */
static const float k_harm[9] = {
    0.5f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f
};
static const float k_inharm[3] = { 1.41f, 2.76f, 3.5f };

__attribute__((noinline))
static float pick_ratio(uint32_t *s)
{
    uint32_t r = xs32(s);

    if ((r & 7u) == 0u)
        return k_inharm[(r >> 8) % 3u];
    return k_harm[(r >> 8) % 9u];
}

/* 0..1 with most of the weight near the middle: a uniform draw shrunk
 * toward 0.5 by another uniform factor. */
__attribute__((noinline))
static float mid_weighted(uint32_t *s)
{
    float u = u01(s);
    float w = u01(s);

    return 0.5f + (u - 0.5f) * w;
}

__attribute__((noinline))
static float rangef(uint32_t *s, float lo, float hi)
{
    return lo + (hi - lo) * u01(s);
}

static int patch_eq(const fm_rand_patch_t *a, const fm_rand_patch_t *b)
{
    int i, j;

    if (a->algorithm != b->algorithm) return 0;
    if (a->feedback != b->feedback) return 0;
    if (a->pitch_target != b->pitch_target) return 0;
    for (i = 0; i < 3; i++)
        if (a->ratio[i] != b->ratio[i]) return 0;
    for (i = 0; i < 4; i++)
        if (a->level[i] != b->level[i]) return 0;
    for (i = 0; i < 4; i++) {
        if (a->atk_snap[i] != b->atk_snap[i]) return 0;
        if (a->rel_snap[i] != b->rel_snap[i]) return 0;
        for (j = 0; j < 4; j++)
            if (a->adsr[i][j] != b->adsr[i][j]) return 0;
    }
    if (a->pitch_target >= 0) {
        for (j = 0; j < 4; j++)
            if (a->pitch_adsr[j] != b->pitch_adsr[j]) return 0;
    }
    return 1;
}

static void draw(uint32_t *seed, const float cur_level[4],
                 fm_rand_patch_t *out)
{
    uint8_t carriers;
    int op;

    out->algorithm = (int)(xs32(seed) % (uint32_t)FM_ALGORITHM_COUNT);
    carriers = fm_carrier_mask(out->algorithm);
    out->ratio[0] = pick_ratio(seed);
    out->ratio[1] = pick_ratio(seed);
    out->ratio[2] = pick_ratio(seed);
    for (op = 0; op < 4; op++) {
        if (carriers & (1u << (unsigned)op)) {
            /* Carriers keep their level; a usable, mostly short attack. */
            out->level[op] = cur_level[op];
            out->adsr[op][0] = 0.001f +
                rangef(seed, 0.0f, 0.059f) * u01(seed);
            out->adsr[op][1] = rangef(seed, 0.10f, 1.5f);
            out->adsr[op][2] = rangef(seed, 0.3f, 1.0f);
            out->adsr[op][3] = rangef(seed, 0.05f, 1.2f);
        } else {
            /* Modulators: a more varied shape so the timbre evolves. */
            out->level[op] = 0.1f + 0.8f * u01(seed) * u01(seed);
            out->adsr[op][0] = rangef(seed, 0.001f, 0.2f);
            out->adsr[op][1] = rangef(seed, 0.05f, 1.0f);
            out->adsr[op][2] = rangef(seed, 0.0f, 0.8f);
            out->adsr[op][3] = rangef(seed, 0.05f, 0.8f);
        }
        out->atk_snap[op] = mid_weighted(seed);
        out->rel_snap[op] = mid_weighted(seed);
    }
    /* Usability guards: at least one audible carrier, and a carrier with
     * no sustain must decay slowly enough to be heard. */
    {
        int audible = 0;
        int first = -1;

        for (op = 0; op < 4; op++) {
            if (!(carriers & (1u << (unsigned)op))) continue;
            if (first < 0) first = op;
            if (out->level[op] >= 0.5f) audible = 1;
            if (out->adsr[op][2] < 0.05f && out->adsr[op][1] < 0.3f)
                out->adsr[op][1] = 0.3f;
        }
        if (!audible && first >= 0) out->level[first] = 0.7f;
    }
    /* Feedback: usually off, never harsh. */
    out->feedback = (xs32(seed) % 10u < 3u) ? rangef(seed, 0.0f, 0.3f)
                                            : 0.0f;
    /* Pitch: four draws in five leave every pitch envelope alone; the
     * fifth gives ONE modulator or the global pitch a short downward
     * blip (attack ~1 ms, decay 30..150 ms, sustain 0, invert off, so
     * there is never an endless bend).  OP1 PITCH, the fundamental
     * carrier, is never drawn. */
    if (xs32(seed) % 5u == 0u) {
        static const int tgt[4] = { 0, 1, 2, 3 };
        int pick = (int)(tgt[xs32(seed) % 4u]);

        out->pitch_target = pick;
        out->pitch_adsr[0] = 0.001f;
        out->pitch_adsr[1] = rangef(seed, 0.03f, 0.15f);
        out->pitch_adsr[2] = 0.0f;
        out->pitch_adsr[3] = rangef(seed, 0.08f, 0.2f);
    } else {
        out->pitch_target = -1;
    }
}

void fm_random_patch(uint32_t *seed,
                     const float cur_level[4],
                     const fm_rand_patch_t *prev, fm_rand_patch_t *out)
{
    int tries;

    if (!seed || !cur_level || !out) return;
    for (tries = 0; tries < 4; tries++) {
        draw(seed, cur_level, out);
        if (!prev || !patch_eq(prev, out)) return;
    }
    /* Four identical draws in a row (a corner of the stream): force a
     * change so the knob always does something audible. */
    draw(seed, cur_level, out);
    out->algorithm = (out->algorithm + 1) & (FM_ALGORITHM_COUNT - 1);
}
