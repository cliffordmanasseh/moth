#ifndef COMPOSER_FM_XY_H
#define COMPOSER_FM_XY_H

/* FM X/Y: the carrier/modulator balance macro of the FM core SOUND page
 * (cell K9).  Pure maths over a level block: no engine state, no UI
 * state, no allocation, float-only, deterministic -- so other screens
 * (the FM algorithm overlay) can reuse the routing masks and the share
 * computation.
 *
 * The masks are the engine algorithm table's own carrier bits
 * (engine/engines/fm.h, the single source of truth: sixteen algorithms,
 * operators 1..4 on the panel and 0..3 in the masks; bit i set means
 * operator i+1 is a carrier (heard), clear means a modulator (shapes the
 * tone).
 *
 * X/Y, the exact curves:
 *   x in 0..1 is the MODULATOR SHARE of the level pool.  Let L1..L4 be
 *   the levels of the algorithm's active operators and P their sum (the
 *   pool).  After fm_apply_xy(..., x):
 *     sum(levels of the modulators) = x    * P
 *     sum(levels of the carriers)   = (1 - x) * P
 *   and within each group the operators keep their current RELATIVE
 *   proportions (the group is scaled, never flattened to equal values);
 *   a group whose current sum is 0 splits its share equally among its
 *   members.  P itself never changes while turning X/Y: the share moves
 *   from one group to the other.  Every level clamps to 0..1; clamp
 *   excess is redistributed inside its own group while there is room,
 *   and a fully saturated group keeps the clamp (the pool then shrinks
 *   by the unavoidable loss, so the caller displays the achieved share,
 *   fm_mod_share of the result).
 *   An algorithm with no modulators (the additive ones) or no carriers
 *   has nothing to balance and leaves the levels unchanged.
 */

#include <stdint.h>

#include "engine/engines/fm.h"

/* All sixteen algorithms (the FM engine is always four-operator). */
uint8_t fm_carrier_mask(int algorithm);

/* The same maths over the four operators and any carrier mask. */
float fm_xy_share(const float levels[4], int ops, uint8_t carriers);
void fm_xy_scale(float levels[4], int ops, uint8_t carriers, float x);

#endif /* COMPOSER_FM_XY_H */
