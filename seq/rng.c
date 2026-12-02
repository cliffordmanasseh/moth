#include "rng.h"

/* lowbias32: the public-domain 32-bit hash finaliser from Chris Wellons'
 * "hash prospector" (see THIRD_PARTY.md).  It is a bijection with good
 * avalanche in one round. */
static uint32_t lowbias32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

/* One full-quality key per track step.  The step's draws then cost one
 * finalising round each instead of a fresh six-word mix. */
uint32_t seq_rng_key(uint32_t seed, uint32_t track, uint32_t step,
                     uint32_t cycle)
{
    uint32_t h = lowbias32(seed ^ (track * 0x9E3779B9u));

    h = lowbias32(h ^ (step * 0x85EBCA6Bu));
    h = lowbias32(h ^ (cycle * 0xC2B2AE35u));
    return h;
}

uint32_t seq_rng_draw(uint32_t key, uint32_t purpose, uint32_t slot)
{
    return lowbias32(key + purpose * 0x9E3779B9u + slot * 0x85EBCA6Bu);
}

uint32_t seq_hash(uint32_t seed, uint32_t track, uint32_t purpose,
                  uint32_t step, uint32_t cycle, uint32_t slot)
{
    return seq_rng_draw(seq_rng_key(seed, track, step, cycle), purpose, slot);
}

uint32_t seq_q32(float p)
{
    if (!(p > 0.0f)) return 0u;
    if (p >= 1.0f) return 0xFFFFFFFFu;
    return (uint32_t)(p * 4294967296.0f);
}

int seq_chance(uint32_t r, uint32_t p_q32)
{
    return r < p_q32;
}

uint32_t seq_next_seed(uint32_t seed, uint32_t n)
{
    return seq_rng_key(seed, n, 0, 0);
}
