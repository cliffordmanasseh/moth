#ifndef COMPOSER_UI_SHIFT_H
#define COMPOSER_UI_SHIFT_H

/* The one Shift + encoder rule:
 * with Shift held, one encoder detent moves a continuous value
 * by 10% of its range and a discrete value by max(1, 10% of its steps).
 *
 * Every encoder path uses these helpers, so the coarse step cannot drift
 * between screens again (SOUND and MASTER FX used 3.9%, GEN 10%, MOD 10
 * counts and 45 degrees of LFO phase).  The unshifted step stays whatever the
 * screen already used: this rule only defines the Shift layer. */

#define UI_SHIFT_STEP_TENTHS 10

/* 10% of a range as a fraction, for callers that work in floats. */
static inline float ui_shift_step_frac(int delta_steps)
{
    return (float)delta_steps * 0.1f;
}

/* 10% of a normalised 0..65535 range, in normalised units.  6554 is
 * round(65535 / 10), so one detent is 10.0% of the range. */
static inline int ui_shift_step_u16(int delta_steps)
{
    return delta_steps * 6554;
}

/* max(1, 10% of the steps) for a discrete value spanning `steps` steps
 * (max - min).  Rounded to the nearest step, and never below one, so a short
 * list still moves on every detent. */
static inline int ui_shift_step_count(int steps)
{
    int step;

    if (steps < 0) steps = -steps;
    step = (steps + 5) / 10;
    return step < 1 ? 1 : step;
}

#endif /* COMPOSER_UI_SHIFT_H */
