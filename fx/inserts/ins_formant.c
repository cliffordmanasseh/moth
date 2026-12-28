/* FORMANT: three vowel band-passes with drive and envelope -> vowel. */

#include "fx/fx_insert_internal.h"
#include "fx/fx_insert_dsp.h"

/* tanh table for the FORMANT insert's input drive. */
static inline float ins_tanh_lut(float x)
{
    static const float lut[65] = {
        0.000000f, 0.062419f, 0.124353f, 0.185333f, 0.244919f, 0.302710f, 0.358357f, 0.411570f,
        0.462117f, 0.509830f, 0.554600f, 0.596374f, 0.635149f, 0.670967f, 0.703906f, 0.734072f,
        0.761594f, 0.786619f, 0.809301f, 0.829802f, 0.848284f, 0.864907f, 0.879827f, 0.893193f,
        0.905148f, 0.915825f, 0.925346f, 0.933828f, 0.941376f, 0.948085f, 0.954045f, 0.959335f,
        0.964028f, 0.968187f, 0.971873f, 0.975137f, 0.978026f, 0.980583f, 0.982845f, 0.984846f,
        0.986614f, 0.988178f, 0.989560f, 0.990781f, 0.991860f, 0.992813f, 0.993655f, 0.994398f,
        0.995055f, 0.995635f, 0.996147f, 0.996599f, 0.996998f, 0.997350f, 0.997661f, 0.997936f,
        0.998178f, 0.998392f, 0.998581f, 0.998747f, 0.998894f, 0.999024f, 0.999139f, 0.999240f,
        0.999329f
    };
    float ax = x < 0.0f ? -x : x;
    if (ax >= 4.0f) return x < 0.0f ? -0.999329f : 0.999329f;
    float pos = ax * 16.0f;
    uint32_t idx = (uint32_t)pos;
    float frac = pos - (float)idx;
    float y = lut[idx] + frac * (lut[idx + 1u] - lut[idx]);
    return x < 0.0f ? -y : y;
}

float fx_insert_tanh_ref(float x)
{
    return ins_tanh_lut(x);
}

/* 5-vowel table. */
static const float s_vowel_f[5][3] = {
    {  730.0f, 1090.0f, 2440.0f },   /* A */
    {  530.0f, 1840.0f, 2480.0f },   /* E */
    {  270.0f, 2290.0f, 3010.0f },   /* I */
    {  570.0f,  840.0f, 2410.0f },   /* O */
    {  300.0f,  870.0f, 2240.0f }    /* U */
};
static const float s_vowel_g[5][3] = {
    { 1.0f, 0.50f, 0.28f },
    { 1.0f, 0.40f, 0.25f },
    { 1.0f, 0.30f, 0.20f },
    { 1.0f, 0.45f, 0.22f },
    { 1.0f, 0.35f, 0.18f }
};

void fx_ins_formant_ref(float vowel, float shift, float *f1, float *f2,
                        float *f3, float *g1, float *g2, float *g3)
{
    int v0, v1;
    float t;

    if (!(vowel == vowel)) vowel = 0.0f;
    if (vowel < 0.0f) vowel = 0.0f;
    if (vowel > 4.0f) vowel = 4.0f;
    v0 = (int)vowel;
    if (v0 > 3) v0 = 3;
    v1 = v0 + 1;
    t = vowel - (float)v0;
    for (int k = 0; k < 3; k++) {
        float f = s_vowel_f[v0][k] + t * (s_vowel_f[v1][k] - s_vowel_f[v0][k]);
        float g = s_vowel_g[v0][k] + t * (s_vowel_g[v1][k] - s_vowel_g[v0][k]);
        f *= shift;
        if (f < 20.0f) f = 20.0f;
        if (f > FX_SAMPLE_RATE * 0.45f) f = FX_SAMPLE_RATE * 0.45f;
        if (k == 0 && f1) *f1 = f;
        if (k == 1 && f2) *f2 = f;
        if (k == 2 && f3) *f3 = f;
        if (k == 0 && g1) *g1 = g;
        if (k == 1 && g2) *g2 = g;
        if (k == 2 && g3) *g3 = g;
    }
}

void fx_ins_formant_prepare(fx_track_insert_t *ins, const float *p, int n)
{
    float res = ins_clampf(ins_pv(p, n, 2, 60.0f) * 0.01f, 0.0f, 1.0f);
    float drive = ins_clampf(ins_pv(p, n, 5, 20.0f) * 0.01f, 0.0f, 1.0f);
    float dg = 1.0f + 9.0f * drive;

    ins->p[0] = ins_clampf(ins_pv(p, n, 0, 0.0f), 0.0f, 4.0f);
    ins->p[1] = ins_clampf(ins_pv(p, n, 1, 100.0f) * 0.01f, 0.5f, 2.0f);
    ins->p[2] = 1.0f / (0.7f + 7.3f * res);   /* k = 1 / Q (hoisted vdiv) */
    ins->p[3] = ins_clampf(ins_pv(p, n, 3, 0.0f) * 0.01f, 0.0f, 1.0f);
    ins->p[4] = dg;
    ins->p[5] = ins_onepole(30.0f);
    ins->p[6] = 1.0f / dg;                    /* dgi (hoisted vdiv) */
}

void fx_ins_formant_process(fx_track_insert_t *ins, float *restrict bus,
                            uint32_t frames, float mix, float dry_g)
{
    fx_ins_formant_state_t *st = &ins->tiny.formant;
    float vowel = ins->p[0];
    const float shift = ins->p[1];
    const float k = ins->p[2];
    const float gamma = ins->p[3];
    const float dg = ins->p[4];
    const float ea = ins->p[5];
    const float dgi = ins->p[6];
    float env = st->env;
    float a1[3], a2[3], g2[3], gn[3];

    /* Envelope -> vowel uses the previous block's follower, so the
     * coefficients are block-rate and cached when (vowel, shift, k) are
     * unchanged (skipping formant_ref, 3x tanpi and 4x vdiv every block when
     * env->vowel == 0 or idle). */
    if (gamma > 0.0f)
        vowel = ins_clampf(vowel + gamma * 2.0f * env, 0.0f, 4.0f);
    if (st->last_k != k || st->last_vowel != vowel || st->last_shift != shift) {
        float f[3], g[3];
        float sum = 0.0f;

        fx_ins_formant_ref(vowel, shift, &f[0], &f[1], &f[2],
                           &g[0], &g[1], &g[2]);
        for (int b = 0; b < 3; b++) {
            float gt = dsp_lut_tanpi(f[b] * (1.0f / FX_SAMPLE_RATE));

            st->a1[b] = 1.0f / (1.0f + gt * (gt + k));
            st->a2[b] = gt * st->a1[b];
            st->g2[b] = 2.0f * gt;
            sum += g[b];
        }
        if (sum < 1.0e-6f) sum = 1.0f;
        {
            float nrm = k / sum;

            st->gn_base[0] = g[0] * nrm;
            st->gn_base[1] = g[1] * nrm;
            st->gn_base[2] = g[2] * nrm;
        }
        st->last_vowel = vowel;
        st->last_shift = shift;
        st->last_k = k;
    }
    for (int b = 0; b < 3; b++) {
        a1[b] = st->a1[b];
        a2[b] = st->a2[b];
        g2[b] = st->g2[b];
        gn[b] = st->gn_base[b] * mix;
    }
    {
        float i1_0 = st->ic1[0], i2_0 = st->ic2[0];
        float i1_1 = st->ic1[1], i2_1 = st->ic2[1];
        float i1_2 = st->ic1[2], i2_2 = st->ic2[2];

        /* Algebraic SVF identity: since a2 = gt*a1 and a3 = gt*a2,
         * 2*v2 - i2 == i2 + (2*gt)*v1, cutting 6 muls + 6 adds per sample. */
        for (uint32_t i = 0; i < frames; i++) {
            float dry = bus[i];
            float x = ins_tanh_lut(dry * dg) * dgi;

            float v1_0 = a1[0] * i1_0 + a2[0] * (x - i2_0);
            i1_0 = 2.0f * v1_0 - i1_0;
            i2_0 += g2[0] * v1_0;

            float v1_1 = a1[1] * i1_1 + a2[1] * (x - i2_1);
            i1_1 = 2.0f * v1_1 - i1_1;
            i2_1 += g2[1] * v1_1;

            float v1_2 = a1[2] * i1_2 + a2[2] * (x - i2_2);
            i1_2 = 2.0f * v1_2 - i1_2;
            i2_2 += g2[2] * v1_2;

            float out = dry_g * dry + gn[0] * v1_0 + gn[1] * v1_1 + gn[2] * v1_2;
            bus[i] = out;
            if (gamma > 0.0f) {
                float ax = out < 0.0f ? -out : out;
                env += ea * (ax - env);
            }
        }
        st->ic1[0] = fx_flush_denormal(i1_0);
        st->ic2[0] = fx_flush_denormal(i2_0);
        st->ic1[1] = fx_flush_denormal(i1_1);
        st->ic2[1] = fx_flush_denormal(i2_1);
        st->ic1[2] = fx_flush_denormal(i1_2);
        st->ic2[2] = fx_flush_denormal(i2_2);
    }
    st->env = fx_flush_denormal(env);
}
