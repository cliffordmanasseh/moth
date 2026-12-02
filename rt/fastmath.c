/* The pinned libplay audio-output helper still calls powf().
 * Provide the symbol from our LUT implementation on the board so libm is not
 * pulled into the image.  Host builds keep libm (no definition here). */
#include <math.h>

#include "rt/fastmath.h"

#if defined(__arm__)
float powf(float a, float b)
{
    return dsp_lut_pow(a, b);
}
#endif
