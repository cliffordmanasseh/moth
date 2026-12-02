#include "encoder_path.h"

static int32_t s_last;

void encoder_path_reset(int32_t total)
{
    s_last = total;
}

int encoder_path_delta(int32_t total)
{
    int32_t d = total - s_last;

    s_last = total;
    if (d > ENCODER_PATH_MAX_STEP) d = ENCODER_PATH_MAX_STEP;
    if (d < -ENCODER_PATH_MAX_STEP) d = -ENCODER_PATH_MAX_STEP;
    return (int)d;
}
