/* FM X/Y macro maths (fm_xy.h has the definition).  UI-layer code: it is
 * never on the audio path, but it stays float-only, allocation-free and
 * deterministic like everything else in the app. */

#include "fm_xy.h"

/* The carrier masks come from the engine's own algorithm table
 * (engine/engines/fm.h), the single source of truth, so algorithms
 * 8..15 are covered too. */

uint8_t fm_carrier_mask(int algorithm)
{
    return fm_algorithm_carrier_mask(algorithm);      /* clamps 0..15 */
}

float fm_xy_share(const float levels[4], int ops, uint8_t carriers)
{
    float pool = 0.0f, mods = 0.0f;
    int op;

    if (!levels) return 0.5f;
    if (ops < 0) ops = 0;
    if (ops > 4) ops = 4;
    for (op = 0; op < ops; op++) {
        pool += levels[op];
        if (!(carriers & (1u << op))) mods += levels[op];
    }
    if (pool <= 0.0f) return 0.5f;
    return mods / pool;
}

/* Clamp one group's members to 0..1 and hand the excess to the other
 * members of the same group, in proportion to their room, until it fits
 * or the group is saturated (then the excess is dropped and the caller's
 * displayed share follows what was achieved). */
static void group_clamp(float levels[4], const int *group_of, int ops, int g)
{
    int pass, op;

    for (pass = 0; pass < 4; pass++) {
        float excess = 0.0f, room = 0.0f;

        for (op = 0; op < ops; op++) {
            if (group_of[op] != g) continue;
            if (levels[op] > 1.0f) {
                excess += levels[op] - 1.0f;
                levels[op] = 1.0f;
            } else if (levels[op] < 0.0f) {
                excess += levels[op];
                levels[op] = 0.0f;
            }
            if (levels[op] < 1.0f) room += levels[op];
        }
        if (excess <= 0.0f || room <= 0.0f) break;
        for (op = 0; op < ops; op++) {
            if (group_of[op] != g) continue;
            if (levels[op] < 1.0f)
                levels[op] += excess * (levels[op] / room);
        }
    }
    for (op = 0; op < ops; op++)
        if (group_of[op] == g && levels[op] > 1.0f) levels[op] = 1.0f;
}

void fm_xy_scale(float levels[4], int ops, uint8_t carriers, float x)
{
    float share[2], cur[2], pool = 0.0f;
    int group_of[4];
    int n[2] = { 0, 0 };
    int op, g;

    if (!levels) return;
    if (ops < 0) ops = 0;
    if (ops > 4) ops = 4;
    if (x < 0.0f) x = 0.0f;
    if (x > 1.0f) x = 1.0f;

    for (op = 0; op < ops; op++) {
        group_of[op] = (carriers & (1u << op)) ? 0 : 1;  /* 0 carrier, 1 mod */
        n[group_of[op]]++;
        pool += levels[op];
    }
    /* Nothing to balance: the additive algorithms have no modulators. */
    if (n[0] == 0 || n[1] == 0) return;

    share[1] = x * pool;                        /* modulators */
    share[0] = pool - share[1];                 /* carriers: the pool is kept */
    for (g = 0; g < 2; g++) {
        cur[g] = 0.0f;
        for (op = 0; op < ops; op++)
            if (group_of[op] == g) cur[g] += levels[op];
        if (cur[g] > 0.0f) {
            float f = share[g] / cur[g];

            for (op = 0; op < ops; op++)
                if (group_of[op] == g) levels[op] *= f;
        } else {
            /* An empty (all-zero) group splits its share equally. */
            float each = share[g] / (float)n[g];

            for (op = 0; op < ops; op++)
                if (group_of[op] == g) levels[op] = each;
        }
        group_clamp(levels, group_of, ops, g);
    }
}
