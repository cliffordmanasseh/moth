#include <math.h>
#include "fx/fx.h"
#include "rt/fastmath.h"
#include <string.h>
#include <stdint.h>

void fx_init(fx_t *fx)
{
    memset(fx, 0, sizeof(*fx));

    for (int t = 0; t < FX_MAX_TRACKS; t++) {
        fx_track_comp_init(&fx->trk_comp[t]);
        fx_sends_default(&fx->trk_sends[t]);
    }
    fx_insert_init_all(fx);

    fx_reverb_init(&fx->reverb);
    fx_delay_init(&fx->delay);
    fx->rev_duck.gain = 1.0f;
    fx->rev_duck.depth = 0.8f;
    fx->rev_duck.rel_ms = 220.0f;
    fx->rev_duck.rel_coef =
        fast_expf(-((float)FX_BLOCK_FRAMES / FX_SAMPLE_RATE) / 0.220f);
    fx_tail_init(&fx->tail);
}

void fx_attach_lines(fx_t *fx, fx_lines_t *lines)
{
    if (!fx || !lines) return;
    fx_reverb_attach(&fx->reverb, &lines->reverb);
    fx_delay_attach(&fx->delay, &lines->delay);
}

FX_RAMFUNC void fx_block_start(fx_t *fx)
{
    uint32_t i;

    if (fx->sends_dirty & 1u) {
        float *al = fx->send_a_l;
#if !PLAY
        float *ar = fx->send_a_r;
#endif
#pragma GCC unroll 1
        for (i = 0u; i < FX_BLOCK_FRAMES; i += 4u) {
            al[i]      = 0.0f;
            al[i + 1u] = 0.0f;
            al[i + 2u] = 0.0f;
            al[i + 3u] = 0.0f;
#if !PLAY
            ar[i]      = 0.0f;
            ar[i + 1u] = 0.0f;
            ar[i + 2u] = 0.0f;
            ar[i + 3u] = 0.0f;
#endif
        }
    }
    if (fx->sends_dirty & 2u) {
        float *bl = fx->send_b_l;
        float *br = fx->send_b_r;
#pragma GCC unroll 1
        for (i = 0u; i < FX_BLOCK_FRAMES; i += 4u) {
            bl[i]      = 0.0f; br[i]      = 0.0f;
            bl[i + 1u] = 0.0f; br[i + 1u] = 0.0f;
            bl[i + 2u] = 0.0f; br[i + 2u] = 0.0f;
            bl[i + 3u] = 0.0f; br[i + 3u] = 0.0f;
        }
    }
    fx->sends_dirty = 0u;
}

/* Flash: the board uses the fused fx_sends_mix_track() below.  This separate
 * accumulator is only the host/tools path, so it does not need SRAM_L and
 * its modulation branches would otherwise push the window over. */
void fx_sends_accumulate_track(fx_t *fx, int track,
                              const float *bus_pre, const float *bus_post,
                              uint32_t frames)
{
    if (track < 0 || track >= FX_MAX_TRACKS) {
        return;
    }

    const fx_track_sends_t *s = &fx->trk_sends[track];
    const float send_a = fx_sends_eff(s->send_a + s->send_a_mod);
    const float send_b = fx_sends_eff(s->send_b + s->send_b_mod);
    if (send_a == 0.0f && send_b == 0.0f) {
        return;
    }
    if (send_a != 0.0f) fx->sends_dirty |= 1u;
    if (send_b != 0.0f) fx->sends_dirty |= 2u;
    const float *bus_a = (s->pre_comp_a) ? bus_pre : bus_post;
    const float *bus_b = (s->pre_comp_b) ? bus_pre : bus_post;

    float pan = s->pan + s->pan_mod;
    if (pan < -1.0f) pan = -1.0f;
    if (pan > 1.0f) pan = 1.0f;
    float pan_l = (pan <= 0.0f) ? 1.0f : (1.0f - pan);
    float pan_r = (pan >= 0.0f) ? 1.0f : (1.0f + pan);

    float ga_l = send_a * pan_l;
    float ga_r = send_a * pan_r;
    float gb_l = send_b * pan_l;
    float gb_r = send_b * pan_r;

    if (bus_a == bus_b) {
        fx_sends_accumulate(ga_l, ga_r, gb_l, gb_r, bus_a,
                            fx->send_a_l, fx->send_a_r,
                            fx->send_b_l, fx->send_b_r,
                            frames);
    } else {
        fx_sends_accumulate(ga_l, ga_r, 0.0f, 0.0f, bus_a,
                            fx->send_a_l, fx->send_a_r,
                            fx->send_b_l, fx->send_b_r,
                            frames);
        fx_sends_accumulate(0.0f, 0.0f, gb_l, gb_r, bus_b,
                            fx->send_a_l, fx->send_a_r,
                            fx->send_b_l, fx->send_b_r,
                            frames);
    }
}

static inline float m4_mac(float acc, float a, float b)
{
#if defined(__arm__)
    float p;
    __asm__("vmul.f32 %0, %1, %2" : "=t"(p) : "t"(a), "t"(b));
    __asm__("vadd.f32 %0, %1, %2" : "=t"(acc) : "t"(acc), "t"(p));
    return acc;
#else
    return acc + a * b;
#endif
}

FX_RAMFUNC_HI void fx_sends_mix_track(struct fx *fx, int track,
                                   const float *restrict bus,
                                   const float *restrict bus_pre,
                                   float *restrict left, float *restrict right,
                                   uint32_t frames, float gl, float gr,
                                   float dl, float dr)
{
    const fx_track_sends_t *snd = NULL;
    const float *bus_a = bus, *bus_b = bus;
    float ga_l = 0.0f, ga_r = 0.0f, gb_l = 0.0f, gb_r = 0.0f;
    int has_a = 0, has_b = 0;

    if (fx && track >= 0 && track < FX_MAX_TRACKS) {
        snd = &fx->trk_sends[track];
        {
            const float send_a = fx_sends_eff(snd->send_a + snd->send_a_mod);
            const float send_b = fx_sends_eff(snd->send_b + snd->send_b_mod);

            if (send_a != 0.0f || send_b != 0.0f) {
                float pan = snd->pan + snd->pan_mod;

                if (pan < -1.0f) pan = -1.0f;
                if (pan > 1.0f) pan = 1.0f;
                float pan_l = (pan <= 0.0f) ? 1.0f : (1.0f - pan);
                float pan_r = (pan >= 0.0f) ? 1.0f : (1.0f + pan);

                float fader = 1.0f;

                if (snd->post_fader) {      /* W-16: the sends follow the track fader */
                    float g2 = gl * gl + gr * gr;

                    fader = g2 > 0.0f ? sqrtf(g2) : 0.0f;
                    if (fader > 1.0f) fader = 1.0f;
                }
                ga_l = send_a * pan_l * fader;
                ga_r = send_a * pan_r * fader;
                gb_l = send_b * pan_l * fader;
                gb_r = send_b * pan_r * fader;
                bus_a = snd->pre_comp_a ? bus_pre : bus;
                bus_b = snd->pre_comp_b ? bus_pre : bus;
                if (send_a != 0.0f) {
                    fx->sends_dirty |= 1u;
                    has_a = 1;
                }
                if (send_b != 0.0f) {
                    fx->sends_dirty |= 2u;
                    has_b = 1;
                }
            }
        }
    }

    if (!has_a && !has_b) {
        if (dl == 0.0f && dr == 0.0f) {
            uint32_t i = 0;
            for (; i + 4u <= frames; i += 4u) {
                float v0 = bus[i];
                float v1 = bus[i + 1u];
                float v2 = bus[i + 2u];
                float v3 = bus[i + 3u];

                left[i]       = m4_mac(left[i],       v0, gl);
                right[i]      = m4_mac(right[i],      v0, gr);
                left[i + 1u]  = m4_mac(left[i + 1u],  v1, gl);
                right[i + 1u] = m4_mac(right[i + 1u], v1, gr);
                left[i + 2u]  = m4_mac(left[i + 2u],  v2, gl);
                right[i + 2u] = m4_mac(right[i + 2u], v2, gr);
                left[i + 3u]  = m4_mac(left[i + 3u],  v3, gl);
                right[i + 3u] = m4_mac(right[i + 3u], v3, gr);
            }
            for (; i < frames; i++) {
                float v = bus[i];

                left[i]  = m4_mac(left[i],  v, gl);
                right[i] = m4_mac(right[i], v, gr);
            }
        } else {
            for (uint32_t i = 0; i < frames; i++) {
                float v = bus[i];

                left[i] += v * gl;
                right[i] += v * gr;
                gl += dl;
                gr += dr;
            }
        }
    } else if (has_a && has_b && bus_a == bus && bus_b == bus) {
        /* Common case: both sends post-compressor (or no compressor). */
        float *restrict sal = fx->send_a_l;
        float *restrict sar = fx->send_a_r;
        float *restrict sbl = fx->send_b_l;
        float *restrict sbr = fx->send_b_r;

        if (dl == 0.0f && dr == 0.0f) {
            uint32_t i = 0;
#if PLAY
            const float ga_m = 0.5f * (ga_l + ga_r);
            (void)sar;
#endif
            for (; i + 4u <= frames; i += 4u) {
                float v0 = bus[i];
                float v1 = bus[i + 1u];
                float v2 = bus[i + 2u];
                float v3 = bus[i + 3u];
                float sv0 = v0, sv1 = v1, sv2 = v2, sv3 = v3;

#if !PLAY
                sv0 = fx_flush_denormal(sv0);
                sv1 = fx_flush_denormal(sv1);
                sv2 = fx_flush_denormal(sv2);
                sv3 = fx_flush_denormal(sv3);
                if (fx_is_nonfinite(sv0)) sv0 = 0.0f;
                if (fx_is_nonfinite(sv1)) sv1 = 0.0f;
                if (fx_is_nonfinite(sv2)) sv2 = 0.0f;
                if (fx_is_nonfinite(sv3)) sv3 = 0.0f;
#endif
#if PLAY
                left[i]       = m4_mac(left[i],       v0, gl);  right[i]       = m4_mac(right[i],       v0, gr);
                left[i + 1u]  = m4_mac(left[i + 1u],  v1, gl);  right[i + 1u]  = m4_mac(right[i + 1u],  v1, gr);
                left[i + 2u]  = m4_mac(left[i + 2u],  v2, gl);  right[i + 2u]  = m4_mac(right[i + 2u],  v2, gr);
                left[i + 3u]  = m4_mac(left[i + 3u],  v3, gl);  right[i + 3u]  = m4_mac(right[i + 3u],  v3, gr);
                sal[i]        = m4_mac(sal[i],        sv0, ga_m);
                sal[i + 1u]   = m4_mac(sal[i + 1u],   sv1, ga_m);
                sal[i + 2u]   = m4_mac(sal[i + 2u],   sv2, ga_m);
                sal[i + 3u]   = m4_mac(sal[i + 3u],   sv3, ga_m);
                sbl[i]        = m4_mac(sbl[i],        sv0, gb_l); sbr[i]       = m4_mac(sbr[i],       sv0, gb_r);
                sbl[i + 1u]   = m4_mac(sbl[i + 1u],   sv1, gb_l); sbr[i + 1u]  = m4_mac(sbr[i + 1u],  sv1, gb_r);
                sbl[i + 2u]   = m4_mac(sbl[i + 2u],   sv2, gb_l); sbr[i + 2u]  = m4_mac(sbr[i + 2u],  sv2, gb_r);
                sbl[i + 3u]   = m4_mac(sbl[i + 3u],   sv3, gb_l); sbr[i + 3u]  = m4_mac(sbr[i + 3u],  sv3, gb_r);
#else
                left[i]       += v0 * gl;  right[i]       += v0 * gr;
                left[i + 1u]  += v1 * gl;  right[i + 1u]  += v1 * gr;
                left[i + 2u]  += v2 * gl;  right[i + 2u]  += v2 * gr;
                left[i + 3u]  += v3 * gl;  right[i + 3u]  += v3 * gr;
                sal[i]        += sv0 * ga_l; sar[i]       += sv0 * ga_r;
                sal[i + 1u]   += sv1 * ga_l; sar[i + 1u]  += sv1 * ga_r;
                sal[i + 2u]   += sv2 * ga_l; sar[i + 2u]  += sv2 * ga_r;
                sal[i + 3u]   += sv3 * ga_l; sar[i + 3u]  += sv3 * ga_r;
                sbl[i]        += sv0 * gb_l; sbr[i]       += sv0 * gb_r;
                sbl[i + 1u]   += sv1 * gb_l; sbr[i + 1u]  += sv1 * gb_r;
                sbl[i + 2u]   += sv2 * gb_l; sbr[i + 2u]  += sv2 * gb_r;
                sbl[i + 3u]   += sv3 * gb_l; sbr[i + 3u]  += sv3 * gb_r;
#endif
            }
            for (; i < frames; i++) {
                float v = bus[i];
                float sv = v;

#if !PLAY
                sv = fx_flush_denormal(sv);
                if (fx_is_nonfinite(sv)) sv = 0.0f;
#endif
                left[i] += v * gl;
                right[i] += v * gr;
#if PLAY
                sal[i] += sv * ga_m;
#else
                sal[i] += sv * ga_l;
                sar[i] += sv * ga_r;
#endif
                sbl[i] += sv * gb_l;
                sbr[i] += sv * gb_r;
            }
        } else {
#if PLAY
            const float ga_m = 0.5f * (ga_l + ga_r);
            (void)sar;
#endif
            for (uint32_t i = 0; i < frames; i++) {
                float v = bus[i];
                float sv = v;

#if !PLAY
                sv = fx_flush_denormal(sv);
                if (fx_is_nonfinite(sv)) sv = 0.0f;
#endif
                left[i] += v * gl;
                right[i] += v * gr;
#if PLAY
                sal[i] += sv * ga_m;
#else
                sal[i] += sv * ga_l;
                sar[i] += sv * ga_r;
#endif
                sbl[i] += sv * gb_l;
                sbr[i] += sv * gb_r;
                gl += dl;
                gr += dr;
            }
        }
    } else if (has_a != has_b && dl == 0.0f && dr == 0.0f) {
        /* Single send active at steady gain: skip the silent send bus. */
        const float *sbus = has_a ? bus_a : bus_b;
        uint32_t i = 0;

#if PLAY
        if (has_a) {
            float *restrict sl = fx->send_a_l;
            const float ga_m = 0.5f * (ga_l + ga_r);

            for (; i + 4u <= frames; i += 4u) {
                float v0 = bus[i],      sv0 = sbus[i];
                float v1 = bus[i + 1u], sv1 = sbus[i + 1u];
                float v2 = bus[i + 2u], sv2 = sbus[i + 2u];
                float v3 = bus[i + 3u], sv3 = sbus[i + 3u];

                left[i]       = m4_mac(left[i],       v0, gl);  right[i]       = m4_mac(right[i],       v0, gr);
                left[i + 1u]  = m4_mac(left[i + 1u],  v1, gl);  right[i + 1u]  = m4_mac(right[i + 1u],  v1, gr);
                left[i + 2u]  = m4_mac(left[i + 2u],  v2, gl);  right[i + 2u]  = m4_mac(right[i + 2u],  v2, gr);
                left[i + 3u]  = m4_mac(left[i + 3u],  v3, gl);  right[i + 3u]  = m4_mac(right[i + 3u],  v3, gr);
                sl[i]         = m4_mac(sl[i],         sv0, ga_m);
                sl[i + 1u]    = m4_mac(sl[i + 1u],    sv1, ga_m);
                sl[i + 2u]    = m4_mac(sl[i + 2u],    sv2, ga_m);
                sl[i + 3u]    = m4_mac(sl[i + 3u],    sv3, ga_m);
            }
            for (; i < frames; i++) {
                float v = bus[i];

                left[i]  = m4_mac(left[i],  v, gl);
                right[i] = m4_mac(right[i], v, gr);
                sl[i]    = m4_mac(sl[i],    sbus[i], ga_m);
            }
        } else {
            float *restrict sl = fx->send_b_l;
            float *restrict sr = fx->send_b_r;

            for (; i + 4u <= frames; i += 4u) {
                float v0 = bus[i],      sv0 = sbus[i];
                float v1 = bus[i + 1u], sv1 = sbus[i + 1u];
                float v2 = bus[i + 2u], sv2 = sbus[i + 2u];
                float v3 = bus[i + 3u], sv3 = sbus[i + 3u];

                left[i]       = m4_mac(left[i],       v0, gl);  right[i]       = m4_mac(right[i],       v0, gr);
                left[i + 1u]  = m4_mac(left[i + 1u],  v1, gl);  right[i + 1u]  = m4_mac(right[i + 1u],  v1, gr);
                left[i + 2u]  = m4_mac(left[i + 2u],  v2, gl);  right[i + 2u]  = m4_mac(right[i + 2u],  v2, gr);
                left[i + 3u]  = m4_mac(left[i + 3u],  v3, gl);  right[i + 3u]  = m4_mac(right[i + 3u],  v3, gr);
                sl[i]         = m4_mac(sl[i],         sv0, gb_l); sr[i]        = m4_mac(sr[i],          sv0, gb_r);
                sl[i + 1u]    = m4_mac(sl[i + 1u],    sv1, gb_l); sr[i + 1u]   = m4_mac(sr[i + 1u],     sv1, gb_r);
                sl[i + 2u]    = m4_mac(sl[i + 2u],    sv2, gb_l); sr[i + 2u]   = m4_mac(sr[i + 2u],     sv2, gb_r);
                sl[i + 3u]    = m4_mac(sl[i + 3u],    sv3, gb_l); sr[i + 3u]   = m4_mac(sr[i + 3u],     sv3, gb_r);
            }
            for (; i < frames; i++) {
                float v = bus[i];
                float sv = sbus[i];

                left[i]  = m4_mac(left[i],  v, gl);
                right[i] = m4_mac(right[i], v, gr);
                sl[i]    = m4_mac(sl[i],    sv, gb_l);
                sr[i]    = m4_mac(sr[i],    sv, gb_r);
            }
        }
#else
        float *restrict sl = has_a ? fx->send_a_l : fx->send_b_l;
        float *restrict sr = has_a ? fx->send_a_r : fx->send_b_r;
        const float sgl = has_a ? ga_l : gb_l;
        const float sgr = has_a ? ga_r : gb_r;

        for (; i < frames; i++) {
            float v = bus[i];
            float sv = sbus[i];

            sv = fx_flush_denormal(sv);
            if (fx_is_nonfinite(sv)) sv = 0.0f;
            left[i] += v * gl;
            right[i] += v * gr;
            sl[i] += sv * sgl;
            sr[i] += sv * sgr;
        }
#endif
    } else if (has_a && has_b && bus_a == bus_b) {
#if PLAY
        const float ga_m = 0.5f * (ga_l + ga_r);
#endif
        /* Both sends pre-compressor: dry uses the post bus. */
        for (uint32_t i = 0; i < frames; i++) {
            float v = bus[i];
            float sv = bus_a[i];

#if !PLAY
            sv = fx_flush_denormal(sv);
            if (fx_is_nonfinite(sv)) sv = 0.0f;
#endif
            left[i] += v * gl;
            right[i] += v * gr;
#if PLAY
            fx->send_a_l[i] += sv * ga_m;
#else
            fx->send_a_l[i] += sv * ga_l;
            fx->send_a_r[i] += sv * ga_r;
#endif
            fx->send_b_l[i] += sv * gb_l;
            fx->send_b_r[i] += sv * gb_r;
            gl += dl;
            gr += dr;
        }
    } else {
#if PLAY
        const float ga_m = 0.5f * (ga_l + ga_r);
#endif
        /* One send pre, the other post. */
        for (uint32_t i = 0; i < frames; i++) {
            float v = bus[i];
            float va = bus_a[i];
            float vb = bus_b[i];

#if !PLAY
            va = fx_flush_denormal(va);
            vb = fx_flush_denormal(vb);
            if (fx_is_nonfinite(va)) va = 0.0f;
            if (fx_is_nonfinite(vb)) vb = 0.0f;
#endif
            left[i] += v * gl;
            right[i] += v * gr;
#if PLAY
            fx->send_a_l[i] += va * ga_m;
#else
            fx->send_a_l[i] += va * ga_l;
            fx->send_a_r[i] += va * ga_r;
#endif
            fx->send_b_l[i] += vb * gb_l;
            fx->send_b_r[i] += vb * gb_r;
            gl += dl;
            gr += dr;
        }
    }
}

/* One wet return value: the host builds also repair denormals / non-finite
 * values (the board sets FPSCR.FZ/DN and compiles these checks out). */
static inline float fx_mix_return(float v)
{
#if !PLAY
    v = fx_flush_denormal(v);
    if (fx_is_nonfinite(v)) v = 0.0f;
#endif
    return v;
}

FX_RAMFUNC_HI void fx_mix_returns(fx_t *fx, float *restrict l,
                               float *restrict r, uint32_t frames)
{
    const int rev = fx->reverb.enabled && (fx->rev_awake || fx->tail.active);
    const int del = fx->delay.enabled && (fx->del_awake || fx->tail.active);
    uint32_t i = 0;

    /* Hoisted enables + 4x unroll; per element the reverb add still comes
     * before the delay add, so the result is bit-identical. */
    if (rev && del) {
        for (; i + 4u <= frames; i += 4u) {
            float rl0 = fx_mix_return(fx->rev_out_l[i]);
            float rr0 = fx_mix_return(fx->rev_out_r[i]);
            float dl0 = fx_mix_return(fx->del_out_l[i]);
            float dr0 = fx_mix_return(fx->del_out_r[i]);
            float rl1 = fx_mix_return(fx->rev_out_l[i + 1u]);
            float rr1 = fx_mix_return(fx->rev_out_r[i + 1u]);
            float dl1 = fx_mix_return(fx->del_out_l[i + 1u]);
            float dr1 = fx_mix_return(fx->del_out_r[i + 1u]);
            float rl2 = fx_mix_return(fx->rev_out_l[i + 2u]);
            float rr2 = fx_mix_return(fx->rev_out_r[i + 2u]);
            float dl2 = fx_mix_return(fx->del_out_l[i + 2u]);
            float dr2 = fx_mix_return(fx->del_out_r[i + 2u]);
            float rl3 = fx_mix_return(fx->rev_out_l[i + 3u]);
            float rr3 = fx_mix_return(fx->rev_out_r[i + 3u]);
            float dl3 = fx_mix_return(fx->del_out_l[i + 3u]);
            float dr3 = fx_mix_return(fx->del_out_r[i + 3u]);

            l[i] += rl0; r[i] += rr0; l[i] += dl0; r[i] += dr0;
            l[i + 1u] += rl1; r[i + 1u] += rr1;
            l[i + 1u] += dl1; r[i + 1u] += dr1;
            l[i + 2u] += rl2; r[i + 2u] += rr2;
            l[i + 2u] += dl2; r[i + 2u] += dr2;
            l[i + 3u] += rl3; r[i + 3u] += rr3;
            l[i + 3u] += dl3; r[i + 3u] += dr3;
        }
        for (; i < frames; i++) {
            l[i] += fx_mix_return(fx->rev_out_l[i]);
            r[i] += fx_mix_return(fx->rev_out_r[i]);
            l[i] += fx_mix_return(fx->del_out_l[i]);
            r[i] += fx_mix_return(fx->del_out_r[i]);
        }
    } else if (rev) {
        for (; i + 4u <= frames; i += 4u) {
            l[i]      += fx_mix_return(fx->rev_out_l[i]);
            r[i]      += fx_mix_return(fx->rev_out_r[i]);
            l[i + 1u] += fx_mix_return(fx->rev_out_l[i + 1u]);
            r[i + 1u] += fx_mix_return(fx->rev_out_r[i + 1u]);
            l[i + 2u] += fx_mix_return(fx->rev_out_l[i + 2u]);
            r[i + 2u] += fx_mix_return(fx->rev_out_r[i + 2u]);
            l[i + 3u] += fx_mix_return(fx->rev_out_l[i + 3u]);
            r[i + 3u] += fx_mix_return(fx->rev_out_r[i + 3u]);
        }
        for (; i < frames; i++) {
            l[i] += fx_mix_return(fx->rev_out_l[i]);
            r[i] += fx_mix_return(fx->rev_out_r[i]);
        }
    } else if (del) {
        for (; i + 4u <= frames; i += 4u) {
            l[i]      += fx_mix_return(fx->del_out_l[i]);
            r[i]      += fx_mix_return(fx->del_out_r[i]);
            l[i + 1u] += fx_mix_return(fx->del_out_l[i + 1u]);
            r[i + 1u] += fx_mix_return(fx->del_out_r[i + 1u]);
            l[i + 2u] += fx_mix_return(fx->del_out_l[i + 2u]);
            r[i + 2u] += fx_mix_return(fx->del_out_r[i + 2u]);
            l[i + 3u] += fx_mix_return(fx->del_out_l[i + 3u]);
            r[i + 3u] += fx_mix_return(fx->del_out_r[i + 3u]);
        }
        for (; i < frames; i++) {
            l[i] += fx_mix_return(fx->del_out_l[i]);
            r[i] += fx_mix_return(fx->del_out_r[i]);
        }
    }
}

/* The master units live in the second SRAM_L window (.ramfunc_hi), so the
 * orchestration can call them directly; no flash veneer and no pointer
 * indirection in the block path. */

/* The Tail Mode CUT gate/fade/flush lives in flash: indirect calls for the
 * same reason.  Both return immediately when no cut is due. */
static void (*volatile fx_tail_gate_fn)(fx_t *) = fx_tail_gate;
static void (*volatile fx_tail_fn)(fx_t *, uint32_t) = fx_tail_block;

/* Silence sleep thresholds at 44.1 kHz:
 * reverb ~743 ms (32768 frames) after both send and output hit <= -140 dB;
 * delay covers the active delay line length + ~500 ms margin so short delays
 * sleep quickly while 4 s PLAY=1 delays never cut off their first echo. */
#define FX_WAKE_EPS            1e-7f
#define FX_REV_SLEEP_BLOCKS    (32768u / (uint32_t)FX_BLOCK_FRAMES)
#define FX_DEL_SLEEP_MARGIN    (22050u / (uint32_t)FX_BLOCK_FRAMES)

#if PLAY
static __attribute__((noinline)) int
fx_mono_nonzero(const float *a, uint32_t n)
{
    uint32_t i;

    for (i = 0u; i < n; i++) {
        float va = a[i];

        if (va > FX_WAKE_EPS || va < -FX_WAKE_EPS)
            return 1;
    }
    return 0;
}
#endif

static __attribute__((noinline)) int
fx_pair_nonzero(const float *a, const float *b, uint32_t n)
{
    uint32_t i;

    for (i = 0u; i < n; i++) {
        float va = a[i];
        float vb = b[i];

        if (va > FX_WAKE_EPS || va < -FX_WAKE_EPS ||
            vb > FX_WAKE_EPS || vb < -FX_WAKE_EPS)
            return 1;
    }
    return 0;
}

static __attribute__((noinline)) void
fx_pair_zero(float *a, float *b, uint32_t n)
{
    uint32_t i = 0u;

    for (; i + 4u <= n; i += 4u) {
        a[i]      = 0.0f; b[i]      = 0.0f;
        a[i + 1u] = 0.0f; b[i + 1u] = 0.0f;
        a[i + 2u] = 0.0f; b[i + 2u] = 0.0f;
        a[i + 3u] = 0.0f; b[i + 3u] = 0.0f;
    }
    for (; i < n; i++) {
        a[i] = 0.0f;
        b[i] = 0.0f;
    }
}

FX_RAMFUNC_HI void fx_master_process(fx_t *fx, float *restrict l,
                                  float *restrict r, uint32_t frames)
{
    /* A pending Tail Mode CUT mutes the sends before the wet units run. */
    if (fx->tail.active ||
        atomic_load_explicit(&fx->tail.req_frames, memory_order_relaxed))
        fx_tail_gate_fn(fx);

    /* Once the 5 ms CUT fade has hit zero and line flushing is underway,
     * skip reverb/delay/mix so neither unit can re-dirty already-flushed
     * memory or burn audio-ISR cycles during the bounded flush. */
    if (fx->tail.active && fx->tail.flushing) {
        fx_tail_fn(fx, frames);
        return;
    }

    /* 1. Send A: Reverb */
    if (fx->reverb.enabled) {
        const int has_send_a = (fx->sends_dirty & 1u) != 0u;

        if (!fx->rev_awake && has_send_a &&
#if PLAY
            fx_mono_nonzero(fx->send_a_l, frames)
#else
            fx_pair_nonzero(fx->send_a_l, fx->send_a_r, frames)
#endif
            ) {
            fx->rev_awake = 1u;
            fx->rev_silent = 0u;
        }
        if (fx->rev_awake) {
            fx_reverb_process(&fx->reverb,
                              fx->send_a_l, fx->send_a_r,
                              fx->rev_out_l, fx->rev_out_r,
                              frames);
            if ((!has_send_a ||
#if PLAY
                 !fx_mono_nonzero(fx->send_a_l, frames)
#else
                 !fx_pair_nonzero(fx->send_a_l, fx->send_a_r, frames)
#endif
                 ) &&
                !fx_pair_nonzero(fx->rev_out_l, fx->rev_out_r, frames)) {
                if (++fx->rev_silent >= FX_REV_SLEEP_BLOCKS) {
                    fx->rev_awake = 0u;
                    fx->rev_silent = 0u;
                    fx_pair_zero(fx->rev_out_l, fx->rev_out_r, frames);
                }
            } else {
                fx->rev_silent = 0u;
            }
        }
    } else if (fx->rev_awake) {
        fx->rev_awake = 0u;
        fx->rev_silent = 0u;
        fx_pair_zero(fx->rev_out_l, fx->rev_out_r, frames);
    }
    if (fx->rev_duck.on && fx->rev_awake) {
        /* W-15: the reverb return ducks on the key track's note-ons. */
        float g1, g0 = fx->rev_duck.gain, dg;
        uint32_t i = 0u;

        if (fx->rev_duck.trig) {
            fx->rev_duck.trig = 0u;
            fx->rev_duck.env = 1.0f;
        }
        g1 = 1.0f - fx->rev_duck.depth * fx->rev_duck.env;
        if (g1 < 0.0f) g1 = 0.0f;
        if (g0 != 1.0f || g1 != 1.0f) {
            dg = (frames == FX_BLOCK_FRAMES)
                     ? (g1 - g0) * (1.0f / (float)FX_BLOCK_FRAMES)
                     : (g1 - g0) / (float)frames;
            for (; i + 4u <= frames; i += 4u) {
                g0 += dg; fx->rev_out_l[i]      *= g0; fx->rev_out_r[i]      *= g0;
                g0 += dg; fx->rev_out_l[i + 1u] *= g0; fx->rev_out_r[i + 1u] *= g0;
                g0 += dg; fx->rev_out_l[i + 2u] *= g0; fx->rev_out_r[i + 2u] *= g0;
                g0 += dg; fx->rev_out_l[i + 3u] *= g0; fx->rev_out_r[i + 3u] *= g0;
            }
            for (; i < frames; i++) {
                g0 += dg;
                fx->rev_out_l[i] *= g0;
                fx->rev_out_r[i] *= g0;
            }
        }
        fx->rev_duck.gain = g1;
        fx->rev_duck.env *= fx->rev_duck.rel_coef;
        if (fx->rev_duck.env < 1.0e-6f) fx->rev_duck.env = 0.0f;
    } else {
        fx->rev_duck.trig = 0u;
        fx->rev_duck.gain = 1.0f;
        fx->rev_duck.env = 0.0f;
    }
    /* 2. Send B: Delay */
    if (fx->delay.enabled) {
        const int has_send_b = (fx->sends_dirty & 2u) != 0u;

        if (!fx->del_awake && has_send_b &&
            fx_pair_nonzero(fx->send_b_l, fx->send_b_r, frames)) {
            fx->del_awake = 1u;
            fx->del_silent = 0u;
        }
        if (fx->del_awake) {
            fx_delay_process(&fx->delay,
                             fx->send_b_l, fx->send_b_r,
                             fx->del_out_l, fx->del_out_r,
                             frames);
            if ((!has_send_b ||
                 !fx_pair_nonzero(fx->send_b_l, fx->send_b_r, frames)) &&
                !fx_pair_nonzero(fx->del_out_l, fx->del_out_r, frames)) {
                uint32_t del_frames = (uint32_t)fx->delay.delay_samples;
#if PLAY
                del_frames <<= 1;
#endif
                uint32_t del_sleep = del_frames / (uint32_t)FX_BLOCK_FRAMES +
                                     FX_DEL_SLEEP_MARGIN;
                if (++fx->del_silent >= del_sleep) {
                    fx->del_awake = 0u;
                    fx->del_silent = 0u;
                    fx_pair_zero(fx->del_out_l, fx->del_out_r, frames);
                }
            } else {
                fx->del_silent = 0u;
            }
        }
    } else if (fx->del_awake) {
        fx->del_awake = 0u;
        fx->del_silent = 0u;
        fx_pair_zero(fx->del_out_l, fx->del_out_r, frames);
    }
    /* 3. Tail Mode CUT: fade the wet returns and flush the lines (no-op
     * when no cut is pending).  It runs before the returns are mixed. */
    if (fx->tail.active)
        fx_tail_fn(fx, frames);
    /* 4. Mix returns into master L/R bus */
    if ((fx->reverb.enabled && fx->rev_awake) ||
        (fx->delay.enabled && fx->del_awake) ||
        fx->tail.active)
        fx_mix_returns(fx, l, r, frames);
}

uint16_t fx_reverb_weight(const fx_reverb_t *rev)
{
    (void)rev;
    return FX_WEIGHT_REVERB;
}

static uint16_t fx_delay_weight(const fx_delay_t *del)
{
    (void)del;
    return FX_WEIGHT_DELAY;
}

void fx_duck_notify_note_on(fx_t *fx, uint8_t src_track,
                                        uint32_t offset_in_block)
{
    if (!fx || src_track >= FX_MAX_TRACKS) return;
    for (int t = 0; t < FX_MAX_TRACKS; t++) {
        if (fx->trk_comp[t].enabled &&
            fx->trk_comp[t].sc_track_idx == src_track) {
            fx_track_duck_trigger(&fx->trk_comp[t], offset_in_block);
        }
    }
    if (fx->rev_duck.on && fx->rev_duck.key == src_track)
        fx->rev_duck.trig = 1u;                     /* W-15: duck the reverb return */
}

static uint16_t fx_track_sends_weight(const fx_track_sends_t *sends)
{
    (void)sends;
    return FX_WEIGHT_TRACK_SENDS;
}

uint32_t fx_active_weight(const fx_t *fx)
{
    if (!fx) return 0;
    uint32_t w = 0;
    for (int t = 0; t < FX_MAX_TRACKS; t++) {
        w += fx_track_duck_weight(&fx->trk_comp[t]);
        w += fx_insert_weight(&fx->trk_ins[t]);
        if (fx->trk_sends[t].send_a != 0.0f ||
            fx->trk_sends[t].send_b != 0.0f) {
            w += fx_track_sends_weight(&fx->trk_sends[t]);
        }
    }
    if (fx->reverb.enabled) w += fx_reverb_weight(&fx->reverb);
    if (fx->delay.enabled) w += fx_delay_weight(&fx->delay);
    if (fx->reverb.enabled || fx->delay.enabled) w += FX_WEIGHT_MIX;
    return w;
}
