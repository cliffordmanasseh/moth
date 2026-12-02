#include "fx/fx_sends.h"
#include "fx/fx.h"

void fx_sends_default(fx_track_sends_t *s)
{
    s->send_a = 0.0f;
    s->send_b = 0.0f;
    s->send_c = 0.0f;
    s->pan = 0.0f;
    s->send_a_mod = 0.0f;
    s->send_b_mod = 0.0f;
    s->pan_mod = 0.0f;
    s->pre_comp_a = 0;
    s->pre_comp_b = 0;
    s->pre_comp_c = 0;
    s->post_fader = 0;
}

void fx_sends_accumulate(float ga_l, float ga_r,
                         float gb_l, float gb_r,
                         const float *restrict bus,
                         float *restrict send_a_l,
                         float *restrict send_a_r,
                         float *restrict send_b_l,
                         float *restrict send_b_r,
                         uint32_t frames)
{
    if (ga_l == 0.0f && ga_r == 0.0f && gb_l == 0.0f && gb_r == 0.0f) {
        return;
    }

    for (uint32_t i = 0; i < frames; i++) {
        float s = bus[i];

#if !PLAY
        s = fx_flush_denormal(s);
        if (fx_is_nonfinite(s)) s = 0.0f;
#endif
        send_a_l[i] += s * ga_l;
        send_a_r[i] += s * ga_r;
        send_b_l[i] += s * gb_l;
        send_b_r[i] += s * gb_r;
    }
}
