/* FILTER page: per-track SVF + COMB stage.  See dsp_filter.h. */

#include "dsp_filter.h"
#include "ram.h"
#include "engine.h"

#include <string.h>

/* One line per track.  ENGINE_SDRAM is the board's NOLOAD .sdram_bss, so the
 * 512 KiB cost no flash image bytes; on the host it is ordinary static
 * storage. */
static float s_comb_lines[ENGINE_MAX_TRACKS][DSP_COMB2_LINE] ENGINE_SDRAM_PRJ;

#define FILTER_C4_HZ 261.625565f

static void dsp_filter_prepare(dsp_filter_t *f);

void dsp_filter_defaults(float p[DSP_FILTER_PARAMS])
{
    if (!p) return;
    p[DSP_FILTER_CUTOFF] = 100.0f;   /* 20 kHz: open                */
    p[DSP_FILTER_RESON] = 0.0f;
    p[DSP_FILTER_MORPH] = 0.0f;      /* LP                           */
    p[DSP_FILTER_DRIVE] = 0.0f;
    p[DSP_FILTER_SVF_KEY] = 0.0f;
    p[DSP_FILTER_PITCH] = 0.0f;
    p[DSP_FILTER_DECAY] = 65.0f;
    p[DSP_FILTER_HICUT] = 100.0f;    /* 20 kHz: bright               */
    p[DSP_FILTER_GATE] = 35.0f;
    p[DSP_FILTER_COMB_MIX] = 0.0f;   /* comb bypassed                */
    p[DSP_FILTER_AP_TUNE] = 0.0f;
    p[DSP_FILTER_AP_RES] = 0.0f;
    p[DSP_FILTER_COMB_KEY] = 100.0f;
    p[DSP_FILTER_PM] = 0.0f;
    p[DSP_FILTER_ROUTE] = 0.0f;
}

void dsp_filter_clamp(float p[DSP_FILTER_PARAMS])
{
    if (!p) return;
    p[DSP_FILTER_CUTOFF] = dsp_clampf(p[DSP_FILTER_CUTOFF], 0.0f, 100.0f);
    p[DSP_FILTER_RESON] = dsp_clampf(p[DSP_FILTER_RESON], 0.0f, 100.0f);
    p[DSP_FILTER_MORPH] = dsp_clampf(p[DSP_FILTER_MORPH], 0.0f, 100.0f);
    p[DSP_FILTER_DRIVE] = dsp_clampf(p[DSP_FILTER_DRIVE], 0.0f, 100.0f);
    p[DSP_FILTER_SVF_KEY] = dsp_clampf(p[DSP_FILTER_SVF_KEY], 0.0f, 100.0f);
    p[DSP_FILTER_PITCH] = dsp_clampf(p[DSP_FILTER_PITCH], -24.0f, 36.0f);
    p[DSP_FILTER_DECAY] = dsp_clampf(p[DSP_FILTER_DECAY], -100.0f, 100.0f);
    p[DSP_FILTER_HICUT] = dsp_clampf(p[DSP_FILTER_HICUT], 0.0f, 100.0f);
    p[DSP_FILTER_GATE] = dsp_clampf(p[DSP_FILTER_GATE], 0.0f, 100.0f);
    p[DSP_FILTER_COMB_MIX] = dsp_clampf(p[DSP_FILTER_COMB_MIX], 0.0f, 100.0f);
    p[DSP_FILTER_AP_TUNE] = dsp_clampf(p[DSP_FILTER_AP_TUNE], 0.0f, 100.0f);
    p[DSP_FILTER_AP_RES] = dsp_clampf(p[DSP_FILTER_AP_RES], 0.0f, 100.0f);
    p[DSP_FILTER_COMB_KEY] = dsp_clampf(p[DSP_FILTER_COMB_KEY], 0.0f, 100.0f);
    p[DSP_FILTER_PM] = dsp_clampf(p[DSP_FILTER_PM], 0.0f, 100.0f);
    p[DSP_FILTER_ROUTE] = dsp_clampf(p[DSP_FILTER_ROUTE], 0.0f, 2.0f);
}

void dsp_filter_init(dsp_filter_t *f, int slot, float sr)
{
    if (!f) return;
    memset(f, 0, sizeof *f);
    f->sr = sr > 0.0f ? sr : 44100.0f;
    f->note = 60;
    f->key_down = 1;
    dsp_filter_defaults(f->p);
    if (slot < 0) slot = 0;
    if (slot >= ENGINE_MAX_TRACKS) slot = ENGINE_MAX_TRACKS - 1;
    dsp_comb2_init(&f->comb, s_comb_lines[slot], DSP_COMB2_LINE, f->sr);
    f->route = DSP_FILTER_ROUTE_SER;
    dsp_svf_reset(&f->svf);
    dsp_filter_prepare(f);
}

void dsp_filter_reset(dsp_filter_t *f)
{
    if (!f) return;
    dsp_svf_reset(&f->svf);
    dsp_comb2_reset(&f->comb);
    dsp_filter_prepare(f);
}

void dsp_filter_set_params(dsp_filter_t *f, const float p[DSP_FILTER_PARAMS])
{
    if (!f || !p) return;
    if (f->prepared && memcmp(f->p, p, sizeof f->p) == 0) return;
    memcpy(f->p, p, sizeof f->p);
    dsp_filter_clamp(f->p);
    dsp_filter_prepare(f);
}

void dsp_filter_set_note(dsp_filter_t *f, int note)
{
    int note_changed, gate_changed;

    if (!f) return;
    if (note < 0) note = 0;
    if (note > 127) note = 127;
    note_changed = (f->note != (uint8_t)note);
    gate_changed = (f->key_down != 1u);
    f->note = (uint8_t)note;
    f->key_down = 1u;
    if (!note_changed && !gate_changed) return;
    if (f->bypass && f->prepared) return;
    if (f->prepared) {
        int need_note = note_changed &&
                        (f->p[DSP_FILTER_SVF_KEY] > 0.005f ||
                         (f->p[DSP_FILTER_COMB_MIX] > 0.5f &&
                          f->p[DSP_FILTER_COMB_KEY] > 0.005f));
        int need_gate = gate_changed &&
                        (f->p[DSP_FILTER_COMB_MIX] > 0.5f &&
                         f->p[DSP_FILTER_GATE] > 0.005f);
        if (!need_note && !need_gate) return;
    }
    dsp_filter_prepare(f);
}

void dsp_filter_set_gate(dsp_filter_t *f, int key_down)
{
    uint8_t k = key_down ? 1u : 0u;

    if (!f) return;
    if (f->key_down != k) {
        f->key_down = k;
        if (f->bypass && f->prepared) return;
        if (f->prepared &&
            (f->p[DSP_FILTER_COMB_MIX] <= 0.5f ||
             f->p[DSP_FILTER_GATE] <= 0.005f))
            return;
        dsp_filter_prepare(f);
    }
}

static void dsp_filter_prepare(dsp_filter_t *f)
{
    const float *p;
    float cutoff_hz, q, res, drive, key, note, fc, t;

    if (!f) return;
    p = f->p;
    res = p[DSP_FILTER_RESON] * 0.01f;
    drive = p[DSP_FILTER_DRIVE] * 0.01f;
    key = p[DSP_FILTER_SVF_KEY] * 0.01f;
    note = (float)f->note;

    /* Neutral settings are a true bypass: the stage costs nothing and a
     * project that never touched the FILTER page sounds exactly as before. */
    f->bypass = (uint8_t)(p[DSP_FILTER_CUTOFF] >= 99.5f && res <= 0.005f &&
                          p[DSP_FILTER_MORPH] <= 0.5f && drive <= 0.005f &&
                          p[DSP_FILTER_COMB_MIX] <= 0.5f);
    if (f->bypass) {
        f->comb.active = 0;
        f->prepared = 1;
        return;
    }

    /* Stage 1: TPT SVF.  Cutoff is the spec's 20 Hz..20 kHz log map, then
     * the SVF KEY tracking: +1 octave of cutoff per octave of note. */
    cutoff_hz = 20.0f * dsp_lut_pow_inl(1000.0f,
                                        p[DSP_FILTER_CUTOFF] * 0.01f);
    if (key != 0.0f && f->note != 60u)
        cutoff_hz *= dsp_lut_exp2(key * (note - 60.0f) * (1.0f / 12.0f));
    if (cutoff_hz > f->sr * 0.45f) cutoff_hz = f->sr * 0.45f;
    if (cutoff_hz < 20.0f) cutoff_hz = 20.0f;
    /* Q 0.5 .. 40: the top of the range rings hard but the TPT integrator
     * stays stable (damping k = 1/Q >= 0.025). */
    q = 0.5f + 39.5f * res * res;
    dsp_svf_coeff(cutoff_hz, q, f->sr, &f->sc);
    f->morph = p[DSP_FILTER_MORPH] * 0.01f;

    if (!f->prepared || drive != f->drive) {
        f->drive = drive;
        if (drive > 0.0f) {
            float r;

            f->drive_k = 1.0f + 9.0f * drive;
            r = dsp_tanh_approx(f->drive_k);
            f->drive_norm = r > 1.0e-6f ? 1.0f / r : 1.0f;
        } else {
            f->drive_k = 1.0f;
            f->drive_norm = 1.0f;
        }
    }

    /* Stage 2: COMB.  Only compute comb coefficients when mix is non-zero. */
    f->comb_mix = p[DSP_FILTER_COMB_MIX] * 0.01f;
    if (f->comb_mix < 1.0e-4f) {
        f->comb_mix = 0.0f;
        f->comb.active = 0;
    } else {
        float min_fc = f->sr * (1.0f / ((float)DSP_COMB2_LINE - 4.0f));
        float comb_semi = p[DSP_FILTER_PITCH] +
                          p[DSP_FILTER_COMB_KEY] * 0.01f * (note - 60.0f);

        fc = (comb_semi != 0.0f)
                 ? FILTER_C4_HZ * dsp_lut_exp2(comb_semi * (1.0f / 12.0f))
                 : FILTER_C4_HZ;
        if (fc < min_fc) fc = min_fc;
        if (fc > 20000.0f) fc = 20000.0f;
        f->comb_delay = f->sr / fc;

        f->comb_fb = p[DSP_FILTER_DECAY] * 0.01f * 0.98f;
        /* GATE damper: the exact rule is in dsp_filter.h / the report.  While
         * no key is down the loop gain is scaled by (1 - 0.95 * GATE). */
        if (!f->key_down)
            f->comb_fb *= (1.0f - 0.95f * p[DSP_FILTER_GATE] * 0.01f);

        {
            const float inv_sr = 1.0f / f->sr;

            t = dsp_lut_exp(-6.28318531f * (200.0f *
                            dsp_lut_pow_inl(100.0f, p[DSP_FILTER_HICUT] * 0.01f)) *
                            inv_sr);
            f->comb_damp = dsp_clampf(1.0f - t, 0.001f, 1.0f);

            t = dsp_lut_tanpi(dsp_clampf((100.0f * dsp_lut_pow_inl(
                    200.0f, p[DSP_FILTER_AP_TUNE] * 0.01f)) * inv_sr, 0.0f, 0.45f));
        }
        f->comb_ap_a = (1.0f - t) / (1.0f + t);
        f->comb_ap_mix = p[DSP_FILTER_AP_RES] * 0.01f;
        f->comb_pm = p[DSP_FILTER_PM] * 0.01f * 0.002f * f->sr;
    }

    f->route = (uint8_t)(p[DSP_FILTER_ROUTE] + 0.5f);
    if (f->route > 2u) f->route = 2u;
    f->prepared = 1;
}

ENGINE_RAMFUNC void dsp_filter_process(dsp_filter_t *f, float *restrict buf,
                                       uint32_t frames)
{
    uint32_t i;
    int drive_on, comb_on;
    float m, w_lp, w_bp, w_hp;
    float d_dry, d_wet, d_k;

    if (!f || !buf || frames == 0u) return;
    if (f->bypass || !f->prepared) return;

    drive_on = f->drive > 0.0f;
    comb_on = f->comb_mix > 0.0f;

    /* One coefficient pass for the whole block, only when comb is engaged.
     * PAR wants the wet-only comb (the dry branch is the SVF), SER/REV use
     * the panel's wet/dry mix. */
    if (comb_on) {
        dsp_comb2_prepare(&f->comb, f->comb_delay, f->comb_fb, f->comb_damp,
                          f->comb_ap_a, f->comb_ap_mix, f->comb_pm,
                          f->route == DSP_FILTER_ROUTE_PAR ? 1.0f : f->comb_mix);
    }

    /* Hoist the 2-tap MORPH blend weights once per block:
     *   m < 0.5:  LP*(1-2m) + BP*(2m)
     *   m >= 0.5: BP*(2-2m) + HP*(2m-1) */
    m = f->morph;
    if (m < 0.5f) {
        w_bp = 2.0f * m;
        w_lp = 1.0f - w_bp;
        w_hp = 0.0f;
    } else {
        w_hp = 2.0f * m - 1.0f;
        w_bp = 1.0f - w_hp;
        w_lp = 0.0f;
    }

    d_dry = 1.0f - f->drive;
    d_wet = f->drive * f->drive_norm;
    d_k = f->drive_k;

    /* PAR processes the two branches separately; the comb is driven with a
     * wet-only mix and the dry SVF result is added afterwards.  The scratch is
     * one engine block, so a longer caller block is handled in chunks. */
    if (f->route == DSP_FILTER_ROUTE_PAR && comb_on) {
        float tmp[ENGINE_BLOCK_FRAMES];
        float cmix = f->comb_mix;
        uint32_t off;

        for (off = 0; off < frames; off += ENGINE_BLOCK_FRAMES) {
            uint32_t n = frames - off;
            uint32_t n4;
            float *dst = buf + off;

            if (n > ENGINE_BLOCK_FRAMES) n = ENGINE_BLOCK_FRAMES;
            n4 = n & ~3u;
            for (i = 0; i < n4; i += 4) {
                tmp[i] = dst[i];
                tmp[i + 1] = dst[i + 1];
                tmp[i + 2] = dst[i + 2];
                tmp[i + 3] = dst[i + 3];
            }
            for (; i < n; i++) tmp[i] = dst[i];

            dsp_comb2_process(&f->comb, tmp, n);

            if (!drive_on) {
                for (i = 0; i < n; i++) {
                    float lp, bp, hp;

                    dsp_svf_taps(&f->svf, dst[i], &f->sc, &lp, &bp, &hp);
                    dst[i] = (lp * w_lp + bp * w_bp + hp * w_hp) + cmix * tmp[i];
                }
            } else {
                for (i = 0; i < n; i++) {
                    float lp, bp, hp;
                    float in = dst[i];

                    in = in * d_dry + dsp_tanh_approx(in * d_k) * d_wet;
                    dsp_svf_taps(&f->svf, in, &f->sc, &lp, &bp, &hp);
                    dst[i] = (lp * w_lp + bp * w_bp + hp * w_hp) + cmix * tmp[i];
                }
            }
        }
        return;
    }

    if (f->route == DSP_FILTER_ROUTE_REV && comb_on) {
        dsp_comb2_process(&f->comb, buf, frames);
    }

    if (!drive_on) {
        if (m <= 0.0f) {
            for (i = 0; i < frames; i++) {
                float lp, bp, hp;

                dsp_svf_taps(&f->svf, buf[i], &f->sc, &lp, &bp, &hp);
                buf[i] = lp;
            }
        } else {
            for (i = 0; i < frames; i++) {
                float lp, bp, hp;

                dsp_svf_taps(&f->svf, buf[i], &f->sc, &lp, &bp, &hp);
                buf[i] = lp * w_lp + bp * w_bp + hp * w_hp;
            }
        }
    } else if (m <= 0.0f) {
        for (i = 0; i < frames; i++) {
            float lp, bp, hp;
            float in = buf[i];

            /* Pre-filter DRIVE: wet/dry blend with the tanh curve (LP fast path). */
            in = in * d_dry + dsp_tanh_approx(in * d_k) * d_wet;
            dsp_svf_taps(&f->svf, in, &f->sc, &lp, &bp, &hp);
            buf[i] = lp;
        }
    } else {
        for (i = 0; i < frames; i++) {
            float lp, bp, hp;
            float in = buf[i];

            /* Pre-filter DRIVE: wet/dry blend with the tanh curve. */
            in = in * d_dry + dsp_tanh_approx(in * d_k) * d_wet;
            dsp_svf_taps(&f->svf, in, &f->sc, &lp, &bp, &hp);
            buf[i] = lp * w_lp + bp * w_bp + hp * w_hp;
        }
    }

    if (f->route == DSP_FILTER_ROUTE_SER && comb_on) {
        dsp_comb2_process(&f->comb, buf, frames);
    }
}
