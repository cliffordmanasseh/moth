#include "../engine.h"
#include "rt/fastmath.h"
#include "../dsp.h"
#include "../ram.h"
#include "../osc_table.h"
#include "../env_ext.h"
#include "../env_curve.h"
#include "wavetable.h"
#include "wavetable_table.h"

#include <string.h>

/* Wavetable engine (the merged core of the old subtractive and wave
 * engines).  Two wavetable oscillators with a position crossfade, a clean
 * sine sub one octave down, spectrally tilted noise, and four routing
 * interactions (FREE soft-drive, SYNC, RING, X-FM) with per-osc coarse tune
 * and symmetric detune.  The mix goes straight into the amp envelopes: a
 * common filter for every engine comes later as its own section.
 *
 * Per-block prepare computes every division and table lookup; the render
 * loops have no divide, no call and no branch except the loop-invariant
 * noise/sub gates.  Envelopes are prepared once per block and linearly
 * ramped in the loop, exactly like the other engines. */

#define WT_VOICE_GAIN   0.35f
#define WT_UNISON_MAX_CT 50.0f    /* unison spread at Unison = 1 */
#define WT_XFM_BETA     1.0f     /* X-FM: cycles of phase deviation at 1 */

static const engine_param_info_t wt_param_info[WT_PARAM_COUNT] = {
    { WT_O1_TABLE,   ENGINE_PARAM_DISCRETE,   0.0f, 19.0f, 0.0f, "o1_table", "BASIC/PWM/ANLG/VOCAL/GLASS/FOLD/RESO/CRUSH/GRWL1/GRWL2/GRWL3/GROAN/SCRM/DIRTY/ACID/EBASS/SQSWP/SCRAP/FMSYN/ROBOT" },
    { WT_O1_POS,     ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.67f, "o1_pos", "" },
    { WT_O2_TABLE,   ENGINE_PARAM_DISCRETE,   0.0f, 19.0f, 0.0f, "o2_table", "BASIC/PWM/ANLG/VOCAL/GLASS/FOLD/RESO/CRUSH/GRWL1/GRWL2/GRWL3/GROAN/SCRM/DIRTY/ACID/EBASS/SQSWP/SCRAP/FMSYN/ROBOT" },
    { WT_O2_POS,     ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 1.0f, "o2_pos", "" },
    { WT_ROUTING,    ENGINE_PARAM_DISCRETE,   0.0f,  3.0f, 0.0f, "routing", "FREE/SYNC/RING/X-FM" },
    { WT_O1_LEVEL,   ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.7f, "o1_level", "" },
    { WT_O2_LEVEL,   ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.5f, "o2_level", "" },
    { WT_SUB_LEVEL,  ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.0f, "sub_level", "" },
    { WT_NOISE_LEVEL, ENGINE_PARAM_CONTINUOUS, 0.0f, 1.0f, 0.0f, "noise_level", "" },
    { WT_UNISON,     ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.0f, "unison", "" },
    { WT_O1_TUNE,    ENGINE_PARAM_CONTINUOUS, -24.0f, 24.0f, 0.0f, "o1_tune", "st" },
    { WT_O2_TUNE,    ENGINE_PARAM_CONTINUOUS, -24.0f, 24.0f, 0.0f, "o2_tune", "st" },
    { WT_DETUNE,     ENGINE_PARAM_CONTINUOUS, 0.0f, 50.0f, 0.0f, "detune", "ct" },
    { WT_NOISE_COLOR, ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.5f, "noise_color", "" },
    { WT_XMOD,       ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.0f, "xmod", "" },
    /* ENV page: GLOBAL AMP's ADSR (the one amp envelope). */
    { WT_A_ATTACK,   ENGINE_PARAM_CONTINUOUS, 0.001f, 4.0f, 0.005f, "amp_attack", "s" },
    { WT_A_DECAY,    ENGINE_PARAM_CONTINUOUS, 0.001f, 8.0f, 0.30f, "amp_decay", "s" },
    { WT_A_SUSTAIN,  ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.75f, "amp_sustain", "" },
    { WT_A_RELEASE,  ENGINE_PARAM_CONTINUOUS, 0.001f, 8.0f, 0.25f, "amp_release", "s" },
    /* ENV page registration only (unit "internal" keeps it off the knob
     * pages): the UI writes the track's own index here and the write rebuilds
     * the track cache, exactly like the FM engine's env_slot. */
    { WT_ENV_SLOT,   ENGINE_PARAM_DISCRETE,   0.0f, 15.0f, 0.0f, "env_slot", "internal" },
};

/* ------------------------------------------------- ENVELOPES extension ---
 *
 * The nine targets' values, packed to millisecond words and bytes and held
 * per track in SDRAM: sixteen tracks cost 1.7 KiB instead of 16 tracks x
 * nine targets x nine floats (5 KiB), and a cleared table is exactly the
 * neutral default (zero bytes = every envelope off, snaps linear, stretch
 * 1x, velocity off), so the NOLOAD section needs no startup hook.
 *
 * GLOBAL AMP's ADSR fields are stored but unused: that target's ADSR is the
 * engine's own amp envelope (amp_attack .. amp_release), which keeps the
 * existing playable default.  Its shape fields (pre-delay, snaps, stretch,
 * invert) apply to the amp envelope like every other target's.
 *
 * Quantisation follows the FM extension's conventions except for the snap,
 * which stores the design gamma = 2^(4(s-0.5)) directly: the byte holds
 * log2(gamma) * 25, so -50..50 is gamma 0.25..4 and 0 is exactly linear. */
typedef struct {
    uint16_t a_ms[WTENV_TARGETS];     /* 0..4000                         */
    uint16_t d_ms[WTENV_TARGETS];     /* 1..8000                         */
    uint16_t r_ms[WTENV_TARGETS];     /* 1..8000                         */
    uint8_t  sus[WTENV_TARGETS];      /* 0..255                          */
    uint8_t  pre_2ms[WTENV_TARGETS];  /* 0..510 ms in 2 ms steps         */
    int8_t   snap[WTENV_TARGETS][2];  /* log2(gamma) * 25, -50..50       */
    int8_t   str[WTENV_TARGETS];      /* log2(stretch) * 50, -100..100   */
    int16_t  inv;                     /* bit per target                  */
    uint8_t  vel[WTENV_VEL_COUNT];    /* per-source velocity 0..100 %    */
} wt_env_pack_t;

_Static_assert(sizeof(wt_env_pack_t) + 1 <= WT_ENV_BLOB_BYTES,
               "wavetable envelope blob too small");

static wt_env_pack_t wt_envx[ENGINE_MAX_TRACKS] ENGINE_SDRAM;
static uint32_t wt_envx_rev[ENGINE_MAX_TRACKS];

#ifdef SIM_BUILD
/* Simulator test harness only: the live envelope extension for a track. */
const void *wt_env_sim_state(int track, size_t *n)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS) return NULL;
    if (n) *n = sizeof wt_envx[track];
    return &wt_envx[track];
}
#endif

static int wt_env_bipolar(int target)
{
    return target == WTENV_GLOBAL_PITCH || target == WTENV_O1_PITCH ||
           target == WTENV_O2_PITCH || target == WTENV_XMOD_DEPTH;
}

static int wt_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static int wt_roundf(float v)
{
    return (int)(v + (v < 0.0f ? -0.5f : 0.5f));
}

ENGINE_COLD void wt_env_set(int track, int target, int field, float value)
{
    wt_env_pack_t *x;

    if (track < 0 || track >= ENGINE_MAX_TRACKS) return;
    if (target < 0 || target >= WTENV_TARGETS) return;
    wt_envx_rev[track]++;
    x = &wt_envx[track];
    switch (field) {
    case ENVX_A:
        x->a_ms[target] = (uint16_t)wt_clampi(wt_roundf(value * 1000.0f),
                                              0, 4000);
        return;
    case ENVX_D:
        x->d_ms[target] = (uint16_t)wt_clampi(wt_roundf(value * 1000.0f),
                                              1, 8000);
        return;
    case ENVX_S:
        x->sus[target] = (uint8_t)wt_clampi(wt_roundf(value * 255.0f),
                                            0, 255);
        return;
    case ENVX_R:
        x->r_ms[target] = (uint16_t)wt_clampi(wt_roundf(value * 1000.0f),
                                              1, 8000);
        return;
    case ENVX_PRE:
        /* 0..500 ms in 2 ms steps: the stored byte holds 0..250. */
        x->pre_2ms[target] = (uint8_t)wt_clampi(wt_roundf(value * 500.0f),
                                                0, 250);
        return;
    case ENVX_ATK_SNAP:
        x->snap[target][0] = (int8_t)wt_clampi(
            wt_roundf((value - 0.5f) * 100.0f), -50, 50);
        return;
    case ENVX_REL_SNAP:
        x->snap[target][1] = (int8_t)wt_clampi(
            wt_roundf((value - 0.5f) * 100.0f), -50, 50);
        return;
    case ENVX_STRETCH: {
        float v = dsp_clampf(value, ENVX_STRETCH_MIN, ENVX_STRETCH_MAX);

        x->str[target] = (int8_t)wt_clampi(wt_roundf(dsp_lut_log2(v) *
                                                     50.0f), -100, 100);
        return;
    }
    case ENVX_INVERT:
        if (value >= 0.5f) x->inv |= (int16_t)(1u << (unsigned)target);
        else x->inv &= (int16_t)~(1u << (unsigned)target);
        return;
    default:
        return;
    }
}

ENGINE_COLD float wt_env_get(int track, int target, int field)
{
    const wt_env_pack_t *x;

    if (track < 0 || track >= ENGINE_MAX_TRACKS) return 0.0f;
    if (target < 0 || target >= WTENV_TARGETS) return 0.0f;
    x = &wt_envx[track];
    switch (field) {
    case ENVX_A:   return (float)x->a_ms[target] * 0.001f;
    case ENVX_D:   return (float)(x->d_ms[target] > 0u ? x->d_ms[target] : 1u)
                          * 0.001f;
    case ENVX_S:   return (float)x->sus[target] * (1.0f / 255.0f);
    case ENVX_R:   return (float)(x->r_ms[target] > 0u ? x->r_ms[target] : 1u)
                          * 0.001f;
    case ENVX_PRE: return (float)x->pre_2ms[target] * 0.002f;
    case ENVX_ATK_SNAP:
        return 0.5f + (float)x->snap[target][0] * 0.01f;
    case ENVX_REL_SNAP:
        return 0.5f + (float)x->snap[target][1] * 0.01f;
    case ENVX_STRETCH:
        return dsp_lut_exp2((float)x->str[target] * (1.0f / 50.0f));
    case ENVX_INVERT:
        return (x->inv & (int16_t)(1u << (unsigned)target)) ? 1.0f : 0.0f;
    default: return 0.0f;
    }
}

ENGINE_COLD void wt_env_set_vel(int track, int source, float value)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS) return;
    if (source < 0 || source >= WTENV_VEL_COUNT) return;
    wt_envx[track].vel[source] = (uint8_t)wt_clampi(wt_roundf(value * 100.0f),
                                                    0, 100);
    wt_envx_rev[track]++;
}

ENGINE_COLD float wt_env_get_vel(int track, int source)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS) return 0.0f;
    if (source < 0 || source >= WTENV_VEL_COUNT) return 0.0f;
    return (float)wt_envx[track].vel[source] * 0.01f;
}

ENGINE_COLD void wt_env_reset(int track)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS) return;
    memset(&wt_envx[track], 0, sizeof wt_envx[track]);
    wt_envx_rev[track]++;
}

ENGINE_COLD void wt_env_reset_all(void)
{
    int i;
    memset(wt_envx, 0, sizeof wt_envx);
    for (i = 0; i < ENGINE_MAX_TRACKS; i++) wt_envx_rev[i]++;
}

/* Every stored field back into its range (the packed types cannot carry
 * NaN, so clamping integers is enough). */
static ENGINE_COLD void wt_env_sanitise(wt_env_pack_t *x)
{
    int i;

    for (i = 0; i < WTENV_TARGETS; i++) {
        if (x->a_ms[i] > 4000u) x->a_ms[i] = 4000u;
        /* Preserve 0 (never set) so imported tables match cleared ones. */
        if (x->d_ms[i] > 8000u) x->d_ms[i] = 8000u;
        if (x->r_ms[i] > 8000u) x->r_ms[i] = 8000u;
        x->snap[i][0] = (int8_t)wt_clampi(x->snap[i][0], -50, 50);
        x->snap[i][1] = (int8_t)wt_clampi(x->snap[i][1], -50, 50);
        x->str[i] = (int8_t)wt_clampi(x->str[i], -100, 100);
        if (x->pre_2ms[i] > 250u) x->pre_2ms[i] = 250u;
    }
    for (i = 0; i < WTENV_VEL_COUNT; i++)
        if (x->vel[i] > 100u) x->vel[i] = 100u;
}

ENGINE_COLD int wt_env_export(int track, uint8_t *buf, int len)
{
    if (!buf || len < WT_ENV_BLOB_BYTES || track < 0 ||
        track >= ENGINE_MAX_TRACKS)
        return -1;
    memset(buf, 0, (size_t)len);
    buf[0] = WT_ENV_BLOB_VERSION;
    memcpy(buf + 1, &wt_envx[track], sizeof wt_envx[track]);
    return 0;
}

ENGINE_COLD int wt_env_import(int track, const uint8_t *buf, int len)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS) return -1;
    wt_envx_rev[track]++;
    if (!buf || len < WT_ENV_BLOB_BYTES || buf[0] != WT_ENV_BLOB_VERSION) {
        memset(&wt_envx[track], 0, sizeof wt_envx[track]);
        return -1;
    }
    memcpy(&wt_envx[track], buf + 1, sizeof wt_envx[track]);
    wt_env_sanitise(&wt_envx[track]);
    return 0;
}


/* tanh(x) ~ x(27 + x^2)/(27 + 9x^2), saturating past |x| = 3.  The
 * rational form is a standard Pad-type approximation from the literature;
 * the error is under 3 % inside the drive range, which the knob cannot
 * resolve.  No libm on the board. */
ENGINE_INLINE float wt_tanh(float x)
{
#if PLAY
    /* Reuse division-free Pade [3/2] (max error 1.88e-4, monotonic, exact
     * +-1.0f for |x| >= 3, zero vdiv.f32, zero LUT loads). */
    return dsp_tanh_approx(x);
#else
    float x2 = x * x;

    if (x2 > 9.0f) return x > 0.0f ? 1.0f : -1.0f;
    return x * (27.0f + x2) * dsp_lut_recip(27.0f + 9.0f * x2);
#endif
}

/* ----------------------------------------------------------------- voice --- */

/* One read from a voice frame array: shift, two int16 loads, one
 * interpolation (the voice keeps raw pointers, not wt_band_t, so the
 * struct fits the 384-byte voice slot). */
ENGINE_INLINE float wt_read(const int16_t *data, uint32_t shift, uint32_t ph)
{
    uint32_t idx = ph >> shift;
    uint32_t frac = (ph >> (shift - 16u)) & 0xFFFFu;
    int32_t a = data[idx];
    int32_t c = data[idx + 1u];
    int32_t v = a + (((c - a) * (int32_t)frac) >> 16);

    return (float)v * (1.0f / 16384.0f);
}

typedef struct {
    /* Oscillator section, per block (wt_prepare_full).  Raw frame arrays
     * of the two crossfade frames per oscillator, at the band-group
     * length. */
    const int16_t *o1_a, *o1_b, *o2_a, *o2_b;
    uint8_t o1_shift, o2_shift;
    float o1_alpha, o2_alpha;
    uint32_t ph1[5], inc1[5];       /* unison pointers, osc 1 */
    uint32_t ph2[5], inc2[5];       /* unison pointers, osc 2 */
    /* The pitch envelopes move the phase increments; the increment is
     * ramped linearly across the block (one add per pointer per sample) so
     * a fast pitch envelope is a glide, not a per-block staircase. */
    int32_t inc1_step[5], inc2_step[5];
    int32_t inc_s_step;
    /* Routing constants: FREE -> (g, 1/tanh(g)); RING -> (1-d, d);
     * X-FM -> (beta, unused); SYNC -> unused (inc2 carries the sweep).
     * The levels, sub and noise gains are read from the params in the
     * leaves, so they cost no voice bytes. */
    float route_a, route_b;
    /* Sub: clean sine at 0.5 f0. */
    uint32_t ph_s, inc_s;
    /* Noise: white through a one-pole LP or HP, flat at color 0.5. */
    float noise_a, noise_lp;
    /* Envelopes: the ENVELOPES page's nine targets (GLOBAL AMP included)
     * evaluated from the shared env_eval() at block rate.  env_t is the
     * shared time since note-on, env_tr the time since note-off; env_rel[]
     * holds each target's level at note-off (Q8), the release's starting
     * level. */
    float amp_start, amp_step, amp_level;
    float env_t, env_tr;
    uint8_t env_rel[WTENV_TARGETS];     /* level at note-off, Q8         */
    uint8_t env_off;                    /* released                      */
    uint8_t amp_done;                   /* the amp release finished      */
    float gain;
    float vel;                      /* raw note velocity, 0..1 */
    float l1_g, l2_g, sub_g, noise_g;   /* knob x velocity x level env   */
    float f1b, f2b, fsb;                /* base Hz after tune/detune     */
    float uni_r[5];                     /* unison ratio per pointer      */
    uint16_t pos_q[2];                  /* last applied position, Q16    */
    const struct wt_track_cache_s *xc;  /* this track's envelope cache   */
    float sr, inv_sr, base_hz;
    uint32_t epoch;
    uint8_t uni_n;                  /* 1 / 3 / 5 */
    uint8_t routing;                /* 0 FREE 1 SYNC 2 RING 3 X-FM */
    uint8_t noise_mode;             /* 0 flat 1 low-pass 2 high-pass */
    uint8_t first;
    uint8_t note;
    /* Per-note pitch offset: cents and its 2^(cents/1200) multiplier, folded
     * into base_hz in wt_prepare_full().  0 / 1.0f for a plain note-on. */
    int16_t cents;
    float pitch_mul;
    dsp_rng_t rng;
    float c_detune, c_t1, c_t2, c_unison, c_ncol;
    float c_xmod, c_pos1, c_pos2;
    uint8_t c_routing, c_tbl1, c_tbl2;
    uint8_t c_init;
} wt_voice_t;

_Static_assert(sizeof(wt_voice_t) <= ENGINE_MAX_VOICE_BYTES,
               "wt_voice_t fits in ENGINE_MAX_VOICE_BYTES");

/* Per-track coefficient block: the envelope objects, filled by
 * wt_track_prepare().  The ENVELOPES page's per-target coefficients and
 * shape constants live here too: the voice keeps only the 3-bit stages and
 * Q16 levels and reads this block once per block. */
#define WT_CACHE_MAGIC 0x34545757u     /* 'WWT4' */

struct wt_track_cache_s {
    uint32_t magic;
    uint8_t valid;
    uint8_t env_any;       /* any extension work at all (mask or velocity)  */
    uint16_t env_mask;     /* bit t: extension envelope t is engaged       */
    uint16_t env_inv;      /* bit t: target t inverted                      */
    int8_t env_slot;
    uint8_t pad[1];
    uint32_t env_rev;
    float amp_a, amp_d, amp_s, amp_r;
    /* One primed curve per target (target 0 = GLOBAL AMP).  The engine and
     * the overlay both evaluate these with engine/env_curve.c. */
    env_curve_t env[WTENV_TARGETS];
    float vel_sens[WTENV_VEL_COUNT];   /* g(V) = (1-s) + s*V per source */
};
typedef struct wt_track_cache_s wt_track_cache_t;

_Static_assert(sizeof(wt_track_cache_t) <= ENGINE_MAX_TRACK_STATE_BYTES,
               "wt_track_cache_t fits in ENGINE_MAX_TRACK_STATE_BYTES");

static const float wt_uni_gain_tab[3] = { 1.0f, 0.57735027f, 0.44721360f };

/* The amp envelope's value at a moment of its own timeline, with the
 * page's polarity.  The amp is target 0 of the shared envelope curves, so
 * it uses the same env_eval() as every modulation target. */
static ENGINE_RAMCODE_HI float wt_amp_value(const wt_voice_t *v,
                                            const wt_track_cache_t *c,
                                            float th, float tr)
{
    const env_curve_t *cur = &c->env[WTENV_GLOBAL_AMP];
    float e = env_eval(cur, th, v->env_off ? tr : -1.0f,
                       (float)v->env_rel[WTENV_GLOBAL_AMP] * (1.0f / 255.0f));

    return env_eval_invert(e, (c->env_inv >> WTENV_GLOBAL_AMP) & 1u, 0);
}

/* Frame crossfade descriptors for one oscillator: the band group arrays of
 * frames k and k+1 at the oscillator's current band. */
ENGINE_INLINE int wt_table_index(float v)
{
    int t = (int)(v + 0.5f);

    if (t < 0) t = 0;
    if (t >= WT_TABLES) t = WT_TABLES - 1;
    return t;
}

static ENGINE_RAMCODE_HI void wt_set_frames(wt_voice_t *v, int which, int table,
                                            float pos, float hz)
{
    const wt_table_t *t = &wt_tables[table];
    int m = t->count;
    int band = dsp_mip_band(hz);
    int group = wt_band_group[band];
    float kf = dsp_clampf(pos, 0.0f, 1.0f) * (float)(m - 1);
    int k = (int)kf;

    if (k > m - 2) k = m - 2;
    if (k < 0) k = 0;

    if (which) {
        v->o2_a = t->frame[k].band[group].data;
        v->o2_b = t->frame[k + 1].band[group].data;
        v->o2_shift = t->frame[k].band[group].shift;
        v->o2_alpha = kf - (float)k;
    } else {
        v->o1_a = t->frame[k].band[group].data;
        v->o1_b = t->frame[k + 1].band[group].data;
        v->o1_shift = t->frame[k].band[group].shift;
        v->o1_alpha = kf - (float)k;
    }
}

/* -------------------------------------------------- envelope block tail ---
 *
 * Per block: advance the shared envelope clock, ramp GLOBAL AMP between this
 * block's two endpoints, and fold the eight modulation targets into the
 * constants the render loops read.  Everything is evaluated with the shared
 * env_eval() (engine/env_curve.h), the same function the overlay draws with.
 *
 *   GLOBAL PITCH, O1/O2 PITCH  bipolar, +-12 semitones: the phase
 *                              increments are rebuilt from the base
 *                              frequency, never scaled in place
 *   O1/O2 POS                  unipolar, added to the position knob
 *   SUB/NOISE LEVEL            unipolar gain, multiplies the source
 *   X-MOD DEPTH                bipolar, added to the X-Mod knob (and, in
 *                              SYNC, an extra sweep on osc 2's increment)
 */
static inline const wt_track_cache_t *wt_valid_xc(const wt_voice_t *v)
{
    const wt_track_cache_t *c = v->xc;

    return (c && c->magic == WT_CACHE_MAGIC) ? c : NULL;
}

static ENGINE_RAMCODE_HI void wt_env_tail(wt_voice_t *v, uint32_t frames,
                                          const float *p)
{
    const wt_track_cache_t *c = wt_valid_xc(v);
    float e[WTENV_TARGETS];
    float th, tr, a0, a1;
    int t, j, n;

    if (!c) {
        /* Fading snapshot voice after engine_set_type() overwrote track_state:
         * hold last amp level so engine.c's 1.5 ms fade ramps cleanly to 0. */
        v->amp_start = v->amp_level;
        v->amp_step = 0.0f;
        return;
    }

    /* The block's two amplitude endpoints (the ramp runs inside the block);
     * the extension targets take the block-end value. */
    th = v->env_t;
    tr = v->env_tr;
#if PLAY
    if (th > 0.0f && (!v->env_off || tr > 0.0f))
        a0 = v->amp_level;
    else
        a0 = wt_amp_value(v, c, th, tr);
#else
    a0 = wt_amp_value(v, c, th, tr);
#endif
    v->env_t = th + (float)frames * v->inv_sr;
    if (v->env_off) v->env_tr = tr + (float)frames * v->inv_sr;
    th = v->env_t;
    tr = v->env_tr;
    a1 = wt_amp_value(v, c, th, tr);
    v->amp_start = a0;
    v->amp_step = (frames == ENGINE_BLOCK_FRAMES) ? (a1 - a0) * (1.0f / (float)ENGINE_BLOCK_FRAMES)
                                  : (a1 - a0) / (float)frames;
    v->amp_level = a1;
    if (v->env_off && tr >= c->env[WTENV_GLOBAL_AMP].t_r + 0.0005f)
        v->amp_done = 1;

#if PLAY
    if ((c->env_mask & ~1u) == 0u) {
        if (!c->env_any) {
            v->l1_g = p[WT_O1_LEVEL];
            v->l2_g = p[WT_O2_LEVEL];
            v->sub_g = p[WT_SUB_LEVEL];
            v->noise_g = p[WT_NOISE_LEVEL];
            return;
        }
        {
            float g1 = (1.0f - c->vel_sens[WTENV_VEL_O1]) +
                       c->vel_sens[WTENV_VEL_O1] * v->vel;
            float g2 = (1.0f - c->vel_sens[WTENV_VEL_O2]) +
                       c->vel_sens[WTENV_VEL_O2] * v->vel;
            float gs = (1.0f - c->vel_sens[WTENV_VEL_SUB]) +
                       c->vel_sens[WTENV_VEL_SUB] * v->vel;
            float gn = (1.0f - c->vel_sens[WTENV_VEL_NOISE]) +
                       c->vel_sens[WTENV_VEL_NOISE] * v->vel;

            v->l1_g = p[WT_O1_LEVEL] * g1;
            v->l2_g = p[WT_O2_LEVEL] * g2;
            v->sub_g = p[WT_SUB_LEVEL] * gs;
            v->noise_g = p[WT_NOISE_LEVEL] * gn;
        }
        return;
    }
#endif

    e[WTENV_GLOBAL_AMP] = 1.0f;
    for (t = 1; t < WTENV_TARGETS; t++) {
        float raw;

        if (!(c->env_mask & (1u << t))) {
            e[t] = 0.0f;
            continue;
        }
        raw = env_eval(&c->env[t], th, v->env_off ? tr : -1.0f,
                       (float)v->env_rel[t] * (1.0f / 255.0f));
        e[t] = env_eval_invert(raw, (c->env_inv >> t) & 1u,
                               wt_env_bipolar(t));
    }

    /* The per-source gains: knob x velocity x level envelope. */
    {
        float g1 = (1.0f - c->vel_sens[WTENV_VEL_O1]) +
                   c->vel_sens[WTENV_VEL_O1] * v->vel;
        float g2 = (1.0f - c->vel_sens[WTENV_VEL_O2]) +
                   c->vel_sens[WTENV_VEL_O2] * v->vel;
        float gs = (1.0f - c->vel_sens[WTENV_VEL_SUB]) +
                   c->vel_sens[WTENV_VEL_SUB] * v->vel;
        float gn = (1.0f - c->vel_sens[WTENV_VEL_NOISE]) +
                   c->vel_sens[WTENV_VEL_NOISE] * v->vel;

        v->l1_g = p[WT_O1_LEVEL] * g1;
        v->l2_g = p[WT_O2_LEVEL] * g2;
        v->sub_g = p[WT_SUB_LEVEL] * gs;
        v->noise_g = p[WT_NOISE_LEVEL] * gn;
    }
    if (c->env_mask & (1u << WTENV_SUB_LEVEL)) v->sub_g *= e[WTENV_SUB_LEVEL];
    if (c->env_mask & (1u << WTENV_NOISE_LEVEL))
        v->noise_g *= e[WTENV_NOISE_LEVEL];

    /* Pitch (and, in SYNC, the X-Mod sweep): rebuild the increments. */
    if (c->env_mask & ((1u << WTENV_GLOBAL_PITCH) |
                       (1u << WTENV_O1_PITCH) | (1u << WTENV_O2_PITCH) |
                       (1u << WTENV_XMOD_DEPTH))) {
        float eg = (c->env_mask & (1u << WTENV_GLOBAL_PITCH))
                       ? e[WTENV_GLOBAL_PITCH] : 0.0f;
        float e1 = (c->env_mask & (1u << WTENV_O1_PITCH))
                       ? e[WTENV_O1_PITCH] : 0.0f;
        float e2 = (c->env_mask & (1u << WTENV_O2_PITCH))
                       ? e[WTENV_O2_PITCH] : 0.0f;
        float ex = (c->env_mask & (1u << WTENV_XMOD_DEPTH))
                       ? e[WTENV_XMOD_DEPTH] : 0.0f;
        float scale = 4294967296.0f * v->inv_sr;
        float p1e = eg + e1;
        float p2e = eg + e2 + (v->routing == 1 ? 2.0f * ex : 0.0f);
        float m1 = (p1e != 0.0f) ? dsp_lut_exp2(p1e) : 1.0f;
        float m2 = (p2e != 0.0f) ? dsp_lut_exp2(p2e) : 1.0f;
        float ms = (eg != 0.0f) ? dsp_lut_exp2(eg) : 1.0f;

        n = v->uni_n;
        for (j = 0; j < n; j++) {
            uint32_t t1 = (uint32_t)(v->f1b * v->uni_r[j] * m1 * scale);
            uint32_t t2 = (uint32_t)(v->f2b * v->uni_r[j] * m2 * scale);

            /* The increment ramps from this block's start value to the new
             * target over the block: 32 samples, so step = (target - now)/32
             * (the leaf adds it once per sample and lands on the target to
             * within the integer truncation). */
            {
                int32_t d1 = (int32_t)(t1 - v->inc1[j]);
                int32_t d2 = (int32_t)(t2 - v->inc2[j]);

                v->inc1_step[j] = (frames == ENGINE_BLOCK_FRAMES) ? (d1 / (int32_t)ENGINE_BLOCK_FRAMES) : (d1 / (int32_t)frames);
                v->inc2_step[j] = (frames == ENGINE_BLOCK_FRAMES) ? (d2 / (int32_t)ENGINE_BLOCK_FRAMES) : (d2 / (int32_t)frames);
            }
        }
        {
            uint32_t ts = (uint32_t)(v->fsb * ms * scale);
            int32_t ds = (int32_t)(ts - v->inc_s);

            v->inc_s_step = (frames == ENGINE_BLOCK_FRAMES) ? (ds / (int32_t)ENGINE_BLOCK_FRAMES) : (ds / (int32_t)frames);
        }
    }

    /* Wavetable position: added to the knob, reaching the last frame. */
    if (c->env_mask & ((1u << WTENV_O1_POS) | (1u << WTENV_O2_POS))) {
        float p1 = p[WT_O1_POS];
        float p2 = p[WT_O2_POS];
        uint16_t q1, q2;

        if (c->env_mask & (1u << WTENV_O1_POS))
            p1 = dsp_clampf(p1 + e[WTENV_O1_POS] * (1.0f - p1), 0.0f, 1.0f);
        if (c->env_mask & (1u << WTENV_O2_POS))
            p2 = dsp_clampf(p2 + e[WTENV_O2_POS] * (1.0f - p2), 0.0f, 1.0f);
        q1 = (uint16_t)(p1 * 65535.0f + 0.5f);
        q2 = (uint16_t)(p2 * 65535.0f + 0.5f);
        if (q1 != v->pos_q[0]) {
            wt_set_frames(v, 0, wt_table_index(p[WT_O1_TABLE]), p1, v->f1b);
            v->pos_q[0] = q1;
        }
        if (q2 != v->pos_q[1]) {
            wt_set_frames(v, 1, wt_table_index(p[WT_O2_TABLE]), p2, v->f2b);
            v->pos_q[1] = q2;
        }
    }

    /* X-Mod depth: the routing constants, except SYNC (handled above). */
    if ((c->env_mask & (1u << WTENV_XMOD_DEPTH)) && v->routing != 1) {
        float d = dsp_clampf(p[WT_XMOD] + e[WTENV_XMOD_DEPTH], 0.0f, 1.0f);

        if (v->routing == 0) {
            float g = 1.0f + 8.0f * d;

            v->route_a = g;
            v->route_b = dsp_lut_recip(wt_tanh(g));
        } else if (v->routing == 2) {
            v->route_a = 1.0f - d;
            v->route_b = d;
        } else {
            v->route_a = WT_XFM_BETA * d;
        }
    }
}

static void wt_voice_init(void *state, float sample_rate, uint32_t seed)
{
    wt_voice_t *v = state;

    memset(v, 0, sizeof *v);
    v->sr = sample_rate;
    v->inv_sr = 1.0f / sample_rate;
    v->first = 1;
    dsp_rng_seed(&v->rng, seed);
}

static void wt_note_on(void *state, const void *track_cache,
                       const float *p, int note, float velocity, int16_t cents)
{
    wt_voice_t *v = state;
    const wt_track_cache_t *c = track_cache;
    int i;

    (void)p;
    v->note = (uint8_t)note;
    v->vel = velocity;
    /* The per-note offset must not move the table position or the envelope:
     * it is one frequency multiplier on the voice's f0. */
    v->cents = cents;
    v->pitch_mul = cents ? dsp_lut_exp2((float)cents * (1.0f / 1200.0f))
                         : 1.0f;
    v->ph_s = 0;
    v->noise_lp = 0.0f;
    v->first = 1;
    v->c_init = 0;
    for (i = 0; i < 5; i++) {
        v->ph1[i] = 0;
        v->ph2[i] = 0;
        v->inc1_step[i] = 0;
        v->inc2_step[i] = 0;
    }
    v->inc_s_step = 0;
    /* The per-source velocity of the ENV page's row 3 scales the sources
     * (wt_env_tail); the voice gain itself is the fixed engine gain. */
    (void)velocity;
    v->gain = WT_VOICE_GAIN;
    dsp_rng_seed(&v->rng, v->sr == 0.0f ? 1u : (uint32_t)note * 0x9E3779B9u);

    /* The track's envelope extension: a cache from another engine (or a
     * cleared one) never feeds this voice, so a fading snapshot voice
     * renders the neutral defaults instead of reading foreign floats. */
    v->xc = (c && c->magic == WT_CACHE_MAGIC) ? c : NULL;
    v->env_t = 0.0f;
    v->env_tr = 0.0f;
    v->env_off = 0;
    v->amp_done = 0;
    v->amp_level = 0.0f;
    v->pos_q[0] = 0;
    v->pos_q[1] = 0;
    for (i = 0; i < WTENV_TARGETS; i++) v->env_rel[i] = 0;
}

/* Block-rate pitch (glide): re-derive the base frequencies and scale
 * the running phase increments by the ratio.  The envelopes, the wavetable
 * position and the phases are untouched, so a glide never retriggers. */
static void wt_retune(void *state, int note, int16_t cents)
{
    wt_voice_t *v = state;
    float mul = cents ? dsp_lut_exp2((float)cents * (1.0f / 1200.0f))
                      : 1.0f;
    float base = dsp_midi_hz(note) * mul;
    float old = v->base_hz > 0.0f ? v->base_hz : 1.0f;
    float ratio = base / old;
    int j, n;

    v->note = (uint8_t)note;
    v->cents = cents;
    v->pitch_mul = mul;
    v->base_hz = base;
    v->c_init = 0;
    v->first = 1;
    if (ratio == 1.0f) return;
    v->f1b *= ratio;
    v->f2b *= ratio;
    v->fsb *= ratio;
    n = v->uni_n ? (int)v->uni_n : 1;
    for (j = 0; j < n && j < 5; j++) {
        v->inc1[j] = (uint32_t)((float)v->inc1[j] * ratio);
        v->inc2[j] = (uint32_t)((float)v->inc2[j] * ratio);
    }
    v->inc_s = (uint32_t)((float)v->inc_s * ratio);
}

static void wt_note_off(void *state, const float *p, int note)
{
    wt_voice_t *v = state;
    const wt_track_cache_t *c = wt_valid_xc(v);
    int t;

    (void)p;
    (void)note;
    if (v->env_off) return;
    /* The release starts from where each envelope is right now: the shared
     * eval gives the level at the note-off instant, which becomes L. */
    v->env_off = 1;
    v->env_tr = 0.0f;
    for (t = 0; t < WTENV_TARGETS; t++) {
        float e;

        if (t > 0 && !(c && (c->env_mask & (1u << t)))) {
            v->env_rel[t] = 0;
            continue;
        }
        if (!c) {
            v->env_rel[t] = 0;
            continue;
        }
        e = env_eval(&c->env[t], v->env_t, -1.0f, 0.0f);
        if (e < 0.0f) e = 0.0f;
        if (e > 1.0f) e = 1.0f;
        v->env_rel[t] = (uint8_t)(e * 255.0f + 0.5f);
    }
}

/* Per-block setup: divisions, expf and table lookups are allowed here,
 * never in render.  The full path runs on note-ons and param changes (the
 * epoch moved); the steady path only steps the envelopes. */
static __attribute__((optimize("O2")))
void wt_prepare_full(void *state, uint32_t frames, const float *p, uint32_t epoch)
{
    wt_voice_t *v = state;
    int t1 = (int)(p[WT_O1_TABLE] + 0.5f);
    int t2 = (int)(p[WT_O2_TABLE] + 0.5f);
    float inc_scale = 4294967296.0f * v->inv_sr;
    float max_hz = v->sr * 0.45f;
    float f1, f2, fsub;
    int n, gi;

    v->first = 0;
    v->epoch = epoch;

    if (t1 < 0) t1 = 0;
    if (t1 >= WT_TABLES) t1 = WT_TABLES - 1;
    if (t2 < 0) t2 = 0;
    if (t2 >= WT_TABLES) t2 = WT_TABLES - 1;
    v->routing = (uint8_t)(int)(p[WT_ROUTING] + 0.5f);
    if (v->routing > 3) v->routing = 0;
    /* Per-source velocity lives in the ENV page's extension (wt_env_tail),
     * so the voice gain is the fixed engine gain. */
    v->gain = WT_VOICE_GAIN;

    int pitch_dirty = (!v->c_init || v->routing == 1 ||
                       p[WT_DETUNE] != v->c_detune ||
                       p[WT_O1_TUNE] != v->c_t1 ||
                       p[WT_O2_TUNE] != v->c_t2 ||
                       p[WT_UNISON] != v->c_unison);

    if (pitch_dirty) {
        /* Pitch: coarse tune per oscillator plus the symmetric detune spread
         * (osc 1 down, osc 2 up, the cents/2400 maths). */
        v->base_hz = dsp_midi_hz(v->note);
        if (v->cents) v->base_hz *= v->pitch_mul;
        {
            float det = p[WT_DETUNE];
            float d1r = (det != 0.0f) ? dsp_lut_exp2(-det * (1.0f / 2400.0f)) : 1.0f;
            float d2r = (det != 0.0f) ? dsp_lut_exp2(det * (1.0f / 2400.0f)) : 1.0f;
            float t1r = (p[WT_O1_TUNE] != 0.0f) ? dsp_lut_exp2(p[WT_O1_TUNE] * (1.0f / 12.0f)) : 1.0f;
            float t2r = (p[WT_O2_TUNE] != 0.0f) ? dsp_lut_exp2(p[WT_O2_TUNE] * (1.0f / 12.0f)) : 1.0f;

            f1 = v->base_hz * t1r * d1r;
            f2 = v->base_hz * t2r * d2r;
        }
    } else {
        f1 = v->f1b;
        f2 = v->f2b;
    }

    /* Routing depth (skip wt_tanh/dsp_lut_recip when FREE xmod is unchanged). */
    if (!v->c_init || v->routing == 1 ||
        v->routing != v->c_routing || p[WT_XMOD] != v->c_xmod) {
        float d = p[WT_XMOD];

        if (v->routing == 0) {                    /* FREE: tanh drive */
            float g = 1.0f + 8.0f * d;

            v->route_a = g;
            v->route_b = dsp_lut_recip(wt_tanh(g));
        } else if (v->routing == 1) {             /* SYNC: osc 2 sweep */
            if (d != 0.0f) f2 *= dsp_lut_exp2(2.0f * d);
        } else if (v->routing == 2) {             /* RING: dry/wet */
            v->route_a = 1.0f - d;
            v->route_b = d;
        } else {                                  /* X-FM: phase index */
            v->route_a = WT_XFM_BETA * d;
        }
        v->c_routing = v->routing;
        v->c_xmod = d;
    }
    if (pitch_dirty) {
        f1 = dsp_clampf(f1, 0.1f, max_hz);
        f2 = dsp_clampf(f2, 0.1f, max_hz);
        fsub = dsp_clampf(v->base_hz * 0.5f, 0.1f, max_hz);
        v->f1b = f1;
        v->f2b = f2;
        v->fsb = fsub;

        {
            float u = p[WT_UNISON];
            static const float delta5[5] = { -1.0f, -0.5f, 0.0f, 0.5f, 1.0f };
            static const float delta3[3] = { -1.0f, 0.0f, 1.0f };
            const float *delta;
            float spread = WT_UNISON_MAX_CT * u;

            if (u >= 0.5f) n = 5;
            else if (u > 0.0f) n = 3;
            else n = 1;
            v->uni_n = (uint8_t)n;
            delta = (n == 5) ? delta5 : (n == 3) ? delta3 : delta5 + 2;
            for (gi = 0; gi < n; gi++) {
                float r = (delta[gi] != 0.0f && spread != 0.0f)
                              ? dsp_lut_exp2(delta[gi] * spread * (1.0f / 1200.0f))
                              : 1.0f;

                v->uni_r[gi] = r;
                v->inc1[gi] = (uint32_t)(f1 * r * inc_scale);
                v->inc2[gi] = (uint32_t)(f2 * r * inc_scale);
                v->inc1_step[gi] = 0;
                v->inc2_step[gi] = 0;
            }
        }
        v->inc_s = (uint32_t)(fsub * inc_scale);
        v->inc_s_step = 0;
        v->c_detune = p[WT_DETUNE];
        v->c_t1 = p[WT_O1_TUNE];
        v->c_t2 = p[WT_O2_TUNE];
        v->c_unison = p[WT_UNISON];
    }

    if (!v->c_init || pitch_dirty || (uint8_t)t1 != v->c_tbl1 ||
        p[WT_O1_POS] != v->c_pos1) {
        v->pos_q[0] = 0xFFFFu;          /* force the envelope's frame refresh */
        wt_set_frames(v, 0, t1, p[WT_O1_POS], f1);
        v->c_tbl1 = (uint8_t)t1;
        v->c_pos1 = p[WT_O1_POS];
    }
    if (!v->c_init || pitch_dirty || (uint8_t)t2 != v->c_tbl2 ||
        p[WT_O2_POS] != v->c_pos2) {
        v->pos_q[1] = 0xFFFFu;          /* force the envelope's frame refresh */
        wt_set_frames(v, 1, t2, p[WT_O2_POS], f2);
        v->c_tbl2 = (uint8_t)t2;
        v->c_pos2 = p[WT_O2_POS];
    }

    /* Per-source gains: the knob, the velocity curve and (through the tail)
     * the level envelope.  At the neutral extension these are exactly the
     * parameters the render loops used to read. */
    v->l1_g = p[WT_O1_LEVEL];
    v->l2_g = p[WT_O2_LEVEL];
    v->sub_g = p[WT_SUB_LEVEL];
    v->noise_g = p[WT_NOISE_LEVEL];

    /* Noise filter coefficient (only when WT_NOISE_COLOR moves). */
    if (!v->c_init || p[WT_NOISE_COLOR] != v->c_ncol) {
        float col = p[WT_NOISE_COLOR];
        float x, fc, alpha;

        if (col < 0.495f) v->noise_mode = 1;      /* low-pass */
        else if (col > 0.505f) v->noise_mode = 2; /* high-pass */
        else v->noise_mode = 0;                   /* flat */
        x = 2.0f * (col < 0.5f ? 0.5f - col : col - 0.5f);
        fc = 50.0f * dsp_lut_pow(240.0f, x);       /* 50 Hz .. 12 kHz */
        alpha = 1.0f - dsp_lut_exp(-6.2831853f * fc * v->inv_sr);
        v->noise_a = dsp_clampf(alpha, 0.0f, 0.99f);
        v->c_ncol = col;
    }
    v->c_init = 1;

    /* The ENVELOPES page's modulation, from the current envelope values. */
    wt_env_tail(v, frames, p);
}

ENGINE_RAMFUNC_HI static void wt_prepare_ep(void *state, uint32_t frames,
                                            const float *p, uint32_t epoch)
{
    wt_voice_t *v = state;

    if (__builtin_expect(
            (v->first | (uint8_t)(v->epoch != epoch)) != 0u, 0)) {
        /* Fast path in SRAM_L for MOD/automation updates that only move
         * oscillator positions or mixer levels (e.g. L1 -> WT_O1_POS):
         * avoids jumping to Flash wt_prepare_full() every block. */
        if (!v->first && v->c_init && v->routing == 0u &&
            p[WT_ROUTING] < 0.5f &&
            p[WT_DETUNE] == v->c_detune &&
            p[WT_O1_TUNE] == v->c_t1 &&
            p[WT_O2_TUNE] == v->c_t2 &&
            p[WT_UNISON] == v->c_unison &&
            p[WT_XMOD] == v->c_xmod &&
            p[WT_NOISE_COLOR] == v->c_ncol &&
            p[WT_O1_TABLE] == (float)v->c_tbl1 &&
            p[WT_O2_TABLE] == (float)v->c_tbl2) {
            v->epoch = epoch;
            if (p[WT_O1_POS] != v->c_pos1) {
                v->pos_q[0] = 0xFFFFu;
                wt_set_frames(v, 0, (int)v->c_tbl1, p[WT_O1_POS], v->f1b);
                v->c_pos1 = p[WT_O1_POS];
            }
            if (p[WT_O2_POS] != v->c_pos2) {
                v->pos_q[1] = 0xFFFFu;
                wt_set_frames(v, 1, (int)v->c_tbl2, p[WT_O2_POS], v->f2b);
                v->c_pos2 = p[WT_O2_POS];
            }
            v->l1_g = p[WT_O1_LEVEL];
            v->l2_g = p[WT_O2_LEVEL];
            v->sub_g = p[WT_SUB_LEVEL];
            v->noise_g = p[WT_NOISE_LEVEL];
            wt_env_tail(v, frames, p);
            return;
        }
        wt_prepare_full(state, frames, p, epoch);
        return;
    }

    /* Steady path: the envelope page's amp ramp and every engaged target. */
    wt_env_tail(v, frames, p);
}

/* Engines without an epoch (old vtable path) always take the full path. */
static ENGINE_RAMFUNC_HI void wt_prepare(void *state, uint32_t frames,
                                         const float *p)
{
    wt_voice_t *v = state;

    wt_prepare_ep(state, frames, p, v->epoch + 1u);
}

/* ------------------------------------------------------------ rendering --- */

static ENGINE_RAMFUNC void wt_free_mono_clean(void *state, float *restrict out,
                                            uint32_t frames, const float *p)
{
    wt_voice_t *v = state;
    const int16_t *a1 = v->o1_a, *a2 = v->o2_a;
    uint32_t sh1 = v->o1_shift, sh2 = v->o2_shift;
    uint32_t sh1_16 = sh1 - 16u, sh2_16 = sh2 - 16u;
    uint32_t q1 = v->ph1[0], q2 = v->ph2[0];
    uint32_t i1 = v->inc1[0], i2 = v->inc2[0];
    int32_t s1 = v->inc1_step[0], s2 = v->inc2_step[0];
    float ra = v->route_a, rb = v->route_b;
    float amp = v->amp_start * v->gain, astep = v->amp_step * v->gain;
#if PLAY
    float l1 = v->l1_g * (1.0f / 16384.0f), l2 = v->l2_g * (1.0f / 16384.0f);
#else
    float l1 = v->l1_g, l2 = v->l2_g;
#endif
    uint32_t i;

    (void)p;
#if PLAY
    if (ra <= 1.05f) {
        const float r = ra * rb;
        const float l1r = l1 * r, l2r = l2 * r;

        for (i = 0; i < frames; i++) {
            uint32_t idx2 = q2 >> sh2;
            int32_t f2 = (int32_t)((q2 >> sh2_16) & 0xFFFFu);
            int32_t v2 = a2[idx2];
            v2 += ((a2[idx2 + 1u] - v2) * f2) >> 16;

            uint32_t idx1 = q1 >> sh1;
            int32_t f1 = (int32_t)((q1 >> sh1_16) & 0xFFFFu);
            int32_t v1 = a1[idx1];
            v1 += ((a1[idx1 + 1u] - v1) * f1) >> 16;

            i1 = (uint32_t)((int32_t)i1 + s1);
            i2 = (uint32_t)((int32_t)i2 + s2);
            q1 += i1;
            q2 += i2;
            out[i] += (l1r * (float)v1 + l2r * (float)v2) * amp;
            amp += astep;
        }
        v->ph1[0] = q1; v->ph2[0] = q2;
        v->inc1[0] = i1; v->inc2[0] = i2;
        return;
    }
#endif
    for (i = 0; i < frames; i++) {
        uint32_t idx2 = q2 >> sh2;
        int32_t f2 = (int32_t)((q2 >> sh2_16) & 0xFFFFu);
        int32_t v2 = a2[idx2];
        v2 += ((a2[idx2 + 1u] - v2) * f2) >> 16;

        uint32_t idx1 = q1 >> sh1;
        int32_t f1 = (int32_t)((q1 >> sh1_16) & 0xFFFFu);
        int32_t v1 = a1[idx1];
        v1 += ((a1[idx1 + 1u] - v1) * f1) >> 16;

        i1 = (uint32_t)((int32_t)i1 + s1);
        i2 = (uint32_t)((int32_t)i2 + s2);
        q1 += i1;
        q2 += i2;
#if PLAY
        float s = wt_tanh(ra * (l1 * (float)v1 + l2 * (float)v2)) * rb;
#else
        float x1 = (float)v1 * (1.0f / 16384.0f);
        float x2 = (float)v2 * (1.0f / 16384.0f);
        float s = wt_tanh(ra * (l1 * x1 + l2 * x2)) * rb;
#endif
        out[i] += s * amp;
        amp += astep;
    }
    v->ph1[0] = q1; v->ph2[0] = q2;
    v->inc1[0] = i1; v->inc2[0] = i2;
}

#if PLAY
static ENGINE_RAMFUNC_HI uint32_t wt_osc_write(const int16_t *a, const int16_t *b,
                                            uint32_t sh, float al, float l_s,
                                            uint32_t ph, uint32_t inc,
                                            float *restrict dst, uint32_t frames)
{
    const uint32_t sh16 = sh - 16u;

#if defined(__arm__)
    if (frames == 0u) return ph;
    if (al == 0.0f || a == b) {
        float *p_dst = dst;
        uint32_t pairs = frames >> 1;
        uint32_t t_idx, t_frac, t_va, t_vb;

        if (pairs > 0u) {
            __asm__ volatile(
                "1:\n\t"
                "lsr %[idx], %[ph], %[sh]\n\t"
                "lsr %[frac], %[ph], %[sh16]\n\t"
                "add %[idx], %[a], %[idx], lsl #1\n\t"
                "uxth %[frac], %[frac]\n\t"
                "ldr %[va], [%[idx]]\n\t"
                "add %[ph], %[ph], %[inc]\n\t"
                "asr %[vb], %[va], #16\n\t"
                "sxth %[va], %[va]\n\t"
                "sub %[vb], %[vb], %[va]\n\t"
                "mul %[vb], %[vb], %[frac]\n\t"
                "add %[va], %[va], %[vb], asr #16\n\t"
                "vmov s0, %[va]\n\t"
                "lsr %[idx], %[ph], %[sh]\n\t"
                "lsr %[frac], %[ph], %[sh16]\n\t"
                "add %[idx], %[a], %[idx], lsl #1\n\t"
                "uxth %[frac], %[frac]\n\t"
                "ldr %[va], [%[idx]]\n\t"
                "add %[ph], %[ph], %[inc]\n\t"
                "asr %[vb], %[va], #16\n\t"
                "sxth %[va], %[va]\n\t"
                "sub %[vb], %[vb], %[va]\n\t"
                "mul %[vb], %[vb], %[frac]\n\t"
                "add %[va], %[va], %[vb], asr #16\n\t"
                "vmov s1, %[va]\n\t"
                "vcvt.f32.s32 s0, s0\n\t"
                "vcvt.f32.s32 s1, s1\n\t"
                "vmul.f32 s0, s0, %[ls]\n\t"
                "vmul.f32 s1, s1, %[ls]\n\t"
                "vstmia %[dst]!, {s0, s1}\n\t"
                "subs %[cnt], %[cnt], #1\n\t"
                "bne 1b\n\t"
                : [dst] "+r"(p_dst), [ph] "+r"(ph), [cnt] "+r"(pairs),
                  [idx] "=&r"(t_idx), [frac] "=&r"(t_frac),
                  [va] "=&r"(t_va), [vb] "=&r"(t_vb)
                : [a] "r"(a), [inc] "r"(inc), [sh] "r"(sh), [sh16] "r"(sh16),
                  [ls] "t"(l_s)
                : "s0", "s1", "cc", "memory");
        }
        if (frames & 1u) {
            uint32_t idx = ph >> sh;
            int32_t frac = (int32_t)((ph >> sh16) & 0xFFFFu);
            int32_t va = a[idx];
            va += ((a[idx + 1u] - va) * frac) >> 16;
            *p_dst = l_s * (float)va;
            ph += inc;
        }
        return ph;
    }
    {
        const float wa = l_s * (1.0f - al);
        const float wb = l_s * al;
        float *p_dst = dst;
        uint32_t pairs = frames >> 1;
        uint32_t t_idx, t_frac, t_va, t_vb;

        if (pairs > 0u) {
            __asm__ volatile(
                "1:\n\t"
                "lsr %[idx], %[ph], %[sh]\n\t"
                "lsr %[frac], %[ph], %[sh16]\n\t"
                "lsl %[idx], %[idx], #1\n\t"
                "uxth %[frac], %[frac]\n\t"
                "ldr %[va], [%[a], %[idx]]\n\t"
                "asr %[vb], %[va], #16\n\t"
                "sxth %[va], %[va]\n\t"
                "sub %[vb], %[vb], %[va]\n\t"
                "mul %[vb], %[vb], %[frac]\n\t"
                "add %[va], %[va], %[vb], asr #16\n\t"
                "vmov s0, %[va]\n\t"
                "ldr %[va], [%[b], %[idx]]\n\t"
                "asr %[vb], %[va], #16\n\t"
                "sxth %[va], %[va]\n\t"
                "sub %[vb], %[vb], %[va]\n\t"
                "mul %[vb], %[vb], %[frac]\n\t"
                "add %[va], %[va], %[vb], asr #16\n\t"
                "vmov s1, %[va]\n\t"
                "add %[ph], %[ph], %[inc]\n\t"
                "lsr %[idx], %[ph], %[sh]\n\t"
                "lsr %[frac], %[ph], %[sh16]\n\t"
                "lsl %[idx], %[idx], #1\n\t"
                "uxth %[frac], %[frac]\n\t"
                "ldr %[va], [%[a], %[idx]]\n\t"
                "asr %[vb], %[va], #16\n\t"
                "sxth %[va], %[va]\n\t"
                "sub %[vb], %[vb], %[va]\n\t"
                "mul %[vb], %[vb], %[frac]\n\t"
                "add %[va], %[va], %[vb], asr #16\n\t"
                "vmov s2, %[va]\n\t"
                "ldr %[va], [%[b], %[idx]]\n\t"
                "asr %[vb], %[va], #16\n\t"
                "sxth %[va], %[va]\n\t"
                "sub %[vb], %[vb], %[va]\n\t"
                "mul %[vb], %[vb], %[frac]\n\t"
                "add %[va], %[va], %[vb], asr #16\n\t"
                "vmov s3, %[va]\n\t"
                "add %[ph], %[ph], %[inc]\n\t"
                "vcvt.f32.s32 s0, s0\n\t"
                "vcvt.f32.s32 s1, s1\n\t"
                "vcvt.f32.s32 s2, s2\n\t"
                "vcvt.f32.s32 s3, s3\n\t"
                "vmul.f32 s0, s0, %[wa]\n\t"
                "vmul.f32 s1, s1, %[wb]\n\t"
                "vmul.f32 s2, s2, %[wa]\n\t"
                "vmul.f32 s3, s3, %[wb]\n\t"
                "vadd.f32 s0, s0, s1\n\t"
                "vadd.f32 s1, s2, s3\n\t"
                "vstmia %[dst]!, {s0, s1}\n\t"
                "subs %[cnt], %[cnt], #1\n\t"
                "bne 1b\n\t"
                : [dst] "+r"(p_dst), [ph] "+r"(ph), [cnt] "+r"(pairs),
                  [idx] "=&r"(t_idx), [frac] "=&r"(t_frac),
                  [va] "=&r"(t_va), [vb] "=&r"(t_vb)
                : [a] "r"(a), [b] "r"(b), [inc] "r"(inc),
                  [sh] "r"(sh), [sh16] "r"(sh16), [wa] "t"(wa), [wb] "t"(wb)
                : "s0", "s1", "s2", "s3", "cc", "memory");
        }
        if (frames & 1u) {
            uint32_t idx = ph >> sh;
            int32_t frac = (int32_t)((ph >> sh16) & 0xFFFFu);
            int32_t va = a[idx];
            int32_t vb = b[idx];
            va += ((a[idx + 1u] - va) * frac) >> 16;
            vb += ((b[idx + 1u] - vb) * frac) >> 16;
            *p_dst = wa * (float)va + wb * (float)vb;
            ph += inc;
        }
        return ph;
    }
#else
    if (al == 0.0f || a == b) {
        for (uint32_t i = 0; i < frames; i++) {
            uint32_t idx = ph >> sh;
            int32_t frac = (int32_t)((ph >> sh16) & 0xFFFFu);
            int32_t va = a[idx];

            va += ((a[idx + 1u] - va) * frac) >> 16;
            dst[i] = l_s * (float)va;
            ph += inc;
        }
        return ph;
    }
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t idx = ph >> sh;
        int32_t frac = (int32_t)((ph >> sh16) & 0xFFFFu);
        int32_t va = a[idx];
        int32_t vb = b[idx];

        va += ((a[idx + 1u] - va) * frac) >> 16;
        vb += ((b[idx + 1u] - vb) * frac) >> 16;
        dst[i] = l_s * ((float)va + ((float)vb - (float)va) * al);
        ph += inc;
    }
    return ph;
#endif
}

static ENGINE_RAMFUNC uint32_t wt_osc2_tanh(const int16_t *a, const int16_t *b,
                                            uint32_t sh, float al, float l_s,
                                            float ra, float rb, uint32_t ph,
                                            uint32_t inc, float *restrict buf,
                                            uint32_t frames)
{
    const uint32_t sh16 = sh - 16u;

    if (al == 0.0f || a == b) {
#if PLAY
        if (ra <= 1.05f) {
            const float r = ra * rb;

#if defined(__arm__)
            {
                float *p_buf = buf;
                uint32_t pairs = frames >> 1;
                uint32_t t_idx, t_frac, t_va, t_vb;

                if (pairs > 0u) {
                    __asm__ volatile(
                        "1:\n\t"
                        "lsr %[idx], %[ph], %[sh]\n\t"
                        "lsr %[frac], %[ph], %[sh16]\n\t"
                        "add %[idx], %[a], %[idx], lsl #1\n\t"
                        "uxth %[frac], %[frac]\n\t"
                        "ldr %[va], [%[idx]]\n\t"
                        "add %[ph], %[ph], %[inc]\n\t"
                        "asr %[vb], %[va], #16\n\t"
                        "sxth %[va], %[va]\n\t"
                        "sub %[vb], %[vb], %[va]\n\t"
                        "mul %[vb], %[vb], %[frac]\n\t"
                        "add %[va], %[va], %[vb], asr #16\n\t"
                        "vmov s0, %[va]\n\t"
                        "lsr %[idx], %[ph], %[sh]\n\t"
                        "lsr %[frac], %[ph], %[sh16]\n\t"
                        "add %[idx], %[a], %[idx], lsl #1\n\t"
                        "uxth %[frac], %[frac]\n\t"
                        "ldr %[va], [%[idx]]\n\t"
                        "add %[ph], %[ph], %[inc]\n\t"
                        "asr %[vb], %[va], #16\n\t"
                        "sxth %[va], %[va]\n\t"
                        "sub %[vb], %[vb], %[va]\n\t"
                        "mul %[vb], %[vb], %[frac]\n\t"
                        "add %[va], %[va], %[vb], asr #16\n\t"
                        "vmov s1, %[va]\n\t"
                        "vldmia %[buf], {s2, s3}\n\t"
                        "vcvt.f32.s32 s0, s0\n\t"
                        "vcvt.f32.s32 s1, s1\n\t"
                        "vmul.f32 s0, s0, %[ls]\n\t"
                        "vmul.f32 s1, s1, %[ls]\n\t"
                        "vadd.f32 s2, s2, s0\n\t"
                        "vadd.f32 s3, s3, s1\n\t"
                        "vmul.f32 s2, s2, %[r]\n\t"
                        "vmul.f32 s3, s3, %[r]\n\t"
                        "vstmia %[buf]!, {s2, s3}\n\t"
                        "subs %[cnt], %[cnt], #1\n\t"
                        "bne 1b\n\t"
                        : [buf] "+r"(p_buf), [ph] "+r"(ph), [cnt] "+r"(pairs),
                          [idx] "=&r"(t_idx), [frac] "=&r"(t_frac),
                          [va] "=&r"(t_va), [vb] "=&r"(t_vb)
                        : [a] "r"(a), [inc] "r"(inc), [sh] "r"(sh), [sh16] "r"(sh16),
                          [ls] "t"(l_s), [r] "t"(r)
                        : "s0", "s1", "s2", "s3", "cc", "memory");
                }
                if (frames & 1u) {
                    uint32_t idx = ph >> sh;
                    int32_t frac = (int32_t)((ph >> sh16) & 0xFFFFu);
                    int32_t va = a[idx];

                    va += ((a[idx + 1u] - va) * frac) >> 16;
                    *p_buf = (*p_buf + l_s * (float)va) * r;
                    ph += inc;
                }
            }
#else
            for (uint32_t i = 0; i < frames; i++) {
                uint32_t idx = ph >> sh;
                int32_t frac = (int32_t)((ph >> sh16) & 0xFFFFu);
                int32_t va = a[idx];

                va += ((a[idx + 1u] - va) * frac) >> 16;
                buf[i] = (buf[i] + l_s * (float)va) * r;
                ph += inc;
            }
#endif
            return ph;
        }
#endif
        for (uint32_t i = 0; i < frames; i++) {
            uint32_t idx = ph >> sh;
            int32_t frac = (int32_t)((ph >> sh16) & 0xFFFFu);
            int32_t va = a[idx];

            va += ((a[idx + 1u] - va) * frac) >> 16;
            buf[i] = wt_tanh(ra * (buf[i] + l_s * (float)va)) * rb;
            ph += inc;
        }
        return ph;
    }
    {
        const float wa = l_s * (1.0f - al);
        const float wb = l_s * al;

#if PLAY
        if (ra <= 1.05f) {
            const float r = ra * rb;

#if defined(__arm__)
            {
                float *p_buf = buf;
                uint32_t pairs = frames >> 1;
                uint32_t t_idx, t_frac, t_va, t_vb;

                if (pairs > 0u) {
                    __asm__ volatile(
                        "1:\n\t"
                        "lsr %[idx], %[ph], %[sh]\n\t"
                        "lsr %[frac], %[ph], %[sh16]\n\t"
                        "lsl %[idx], %[idx], #1\n\t"
                        "uxth %[frac], %[frac]\n\t"
                        "ldr %[va], [%[a], %[idx]]\n\t"
                        "asr %[vb], %[va], #16\n\t"
                        "sxth %[va], %[va]\n\t"
                        "sub %[vb], %[vb], %[va]\n\t"
                        "mul %[vb], %[vb], %[frac]\n\t"
                        "add %[va], %[va], %[vb], asr #16\n\t"
                        "vmov s0, %[va]\n\t"
                        "ldr %[va], [%[b], %[idx]]\n\t"
                        "asr %[vb], %[va], #16\n\t"
                        "sxth %[va], %[va]\n\t"
                        "sub %[vb], %[vb], %[va]\n\t"
                        "mul %[vb], %[vb], %[frac]\n\t"
                        "add %[va], %[va], %[vb], asr #16\n\t"
                        "vmov s1, %[va]\n\t"
                        "add %[ph], %[ph], %[inc]\n\t"
                        "lsr %[idx], %[ph], %[sh]\n\t"
                        "lsr %[frac], %[ph], %[sh16]\n\t"
                        "lsl %[idx], %[idx], #1\n\t"
                        "uxth %[frac], %[frac]\n\t"
                        "ldr %[va], [%[a], %[idx]]\n\t"
                        "asr %[vb], %[va], #16\n\t"
                        "sxth %[va], %[va]\n\t"
                        "sub %[vb], %[vb], %[va]\n\t"
                        "mul %[vb], %[vb], %[frac]\n\t"
                        "add %[va], %[va], %[vb], asr #16\n\t"
                        "vmov s2, %[va]\n\t"
                        "ldr %[va], [%[b], %[idx]]\n\t"
                        "asr %[vb], %[va], #16\n\t"
                        "sxth %[va], %[va]\n\t"
                        "sub %[vb], %[vb], %[va]\n\t"
                        "mul %[vb], %[vb], %[frac]\n\t"
                        "add %[va], %[va], %[vb], asr #16\n\t"
                        "vmov s3, %[va]\n\t"
                        "add %[ph], %[ph], %[inc]\n\t"
                        "vldmia %[buf], {s4, s5}\n\t"
                        "vcvt.f32.s32 s0, s0\n\t"
                        "vcvt.f32.s32 s1, s1\n\t"
                        "vcvt.f32.s32 s2, s2\n\t"
                        "vcvt.f32.s32 s3, s3\n\t"
                        "vmul.f32 s0, s0, %[wa]\n\t"
                        "vmul.f32 s1, s1, %[wb]\n\t"
                        "vmul.f32 s2, s2, %[wa]\n\t"
                        "vmul.f32 s3, s3, %[wb]\n\t"
                        "vadd.f32 s4, s4, s0\n\t"
                        "vadd.f32 s5, s5, s2\n\t"
                        "vadd.f32 s4, s4, s1\n\t"
                        "vadd.f32 s5, s5, s3\n\t"
                        "vmul.f32 s4, s4, %[r]\n\t"
                        "vmul.f32 s5, s5, %[r]\n\t"
                        "vstmia %[buf]!, {s4, s5}\n\t"
                        "subs %[cnt], %[cnt], #1\n\t"
                        "bne 1b\n\t"
                        : [buf] "+r"(p_buf), [ph] "+r"(ph), [cnt] "+r"(pairs),
                          [idx] "=&r"(t_idx), [frac] "=&r"(t_frac),
                          [va] "=&r"(t_va), [vb] "=&r"(t_vb)
                        : [a] "r"(a), [b] "r"(b), [inc] "r"(inc),
                          [sh] "r"(sh), [sh16] "r"(sh16),
                          [wa] "t"(wa), [wb] "t"(wb), [r] "t"(r)
                        : "s0", "s1", "s2", "s3", "s4", "s5", "cc", "memory");
                }
                if (frames & 1u) {
                    uint32_t idx = ph >> sh;
                    int32_t frac = (int32_t)((ph >> sh16) & 0xFFFFu);
                    int32_t va = a[idx];
                    int32_t vb = b[idx];

                    va += ((a[idx + 1u] - va) * frac) >> 16;
                    vb += ((b[idx + 1u] - vb) * frac) >> 16;
                    *p_buf = (*p_buf + (float)va * wa + (float)vb * wb) * r;
                    ph += inc;
                }
            }
#else
            for (uint32_t i = 0; i < frames; i++) {
                uint32_t idx = ph >> sh;
                int32_t frac = (int32_t)((ph >> sh16) & 0xFFFFu);
                int32_t va = a[idx];
                int32_t vb = b[idx];

                va += ((a[idx + 1u] - va) * frac) >> 16;
                vb += ((b[idx + 1u] - vb) * frac) >> 16;
                buf[i] = (buf[i] + (float)va * wa + (float)vb * wb) * r;
                ph += inc;
            }
#endif
            return ph;
        }
#endif
        for (uint32_t i = 0; i < frames; i++) {
            uint32_t idx = ph >> sh;
            int32_t frac = (int32_t)((ph >> sh16) & 0xFFFFu);
            int32_t va = a[idx];
            int32_t vb = b[idx];

            va += ((a[idx + 1u] - va) * frac) >> 16;
            vb += ((b[idx + 1u] - vb) * frac) >> 16;
            buf[i] = wt_tanh(ra * (buf[i] + (float)va * wa + (float)vb * wb)) * rb;
            ph += inc;
        }
    }
    return ph;
}

static ENGINE_RAMFUNC_HI uint32_t wt_sub_mix(const float *restrict buf,
                                          float *restrict out, uint32_t phs,
                                          uint32_t incs, float sg, float amp,
                                          float astep, uint32_t frames)
{
    if (sg == 0.0f) {
#if defined(__arm__)
        const float *p_b = buf;
        float *p_o = out;
        uint32_t pairs = frames >> 1;

        if (pairs > 0u) {
            __asm__ volatile(
                "1:\n\t"
                "vldmia %[b]!, {s0, s1}\n\t"
                "vldmia %[o], {s2, s3}\n\t"
                "vmul.f32 s0, s0, %[amp]\n\t"
                "vadd.f32 %[amp], %[amp], %[astep]\n\t"
                "vadd.f32 s2, s2, s0\n\t"
                "vmul.f32 s1, s1, %[amp]\n\t"
                "vadd.f32 %[amp], %[amp], %[astep]\n\t"
                "vadd.f32 s3, s3, s1\n\t"
                "vstmia %[o]!, {s2, s3}\n\t"
                "subs %[cnt], %[cnt], #1\n\t"
                "bne 1b\n\t"
                : [b] "+r"(p_b), [o] "+r"(p_o), [cnt] "+r"(pairs),
                  [amp] "+t"(amp)
                : [astep] "t"(astep)
                : "s0", "s1", "s2", "s3", "cc", "memory");
        }
        if (frames & 1u) {
            *p_o += *p_b * amp;
            amp += astep;
        }
#else
        for (uint32_t i = 0; i < frames; i++) {
            out[i] += buf[i] * amp;
            amp += astep;
        }
#endif
        return phs + incs * frames;
    }
#if defined(__arm__)
    {
        const float *tbl = dsp_sine_table;
        const float *p_b = buf;
        float *p_o = out;
        uint32_t pairs = frames >> 1;
        uint32_t t_idx;

        if (pairs > 0u) {
            __asm__ volatile(
                "1:\n\t"
                "vldmia %[b]!, {s0, s1}\n\t"
                "vldmia %[o], {s2, s3}\n\t"
                "lsr %[idx], %[phs], #22\n\t"
                "add %[idx], %[tbl], %[idx], lsl #2\n\t"
                "vldr.f32 s4, [%[idx]]\n\t"
                "add %[phs], %[phs], %[incs]\n\t"
                "lsr %[idx], %[phs], #22\n\t"
                "add %[idx], %[tbl], %[idx], lsl #2\n\t"
                "vldr.f32 s5, [%[idx]]\n\t"
                "add %[phs], %[phs], %[incs]\n\t"
                "vmul.f32 s4, s4, %[sg]\n\t"
                "vmul.f32 s5, s5, %[sg]\n\t"
                "vadd.f32 s0, s0, s4\n\t"
                "vadd.f32 s1, s1, s5\n\t"
                "vmul.f32 s0, s0, %[amp]\n\t"
                "vadd.f32 %[amp], %[amp], %[astep]\n\t"
                "vadd.f32 s2, s2, s0\n\t"
                "vmul.f32 s1, s1, %[amp]\n\t"
                "vadd.f32 %[amp], %[amp], %[astep]\n\t"
                "vadd.f32 s3, s3, s1\n\t"
                "vstmia %[o]!, {s2, s3}\n\t"
                "subs %[cnt], %[cnt], #1\n\t"
                "bne 1b\n\t"
                : [b] "+r"(p_b), [o] "+r"(p_o), [cnt] "+r"(pairs),
                  [phs] "+r"(phs), [idx] "=&r"(t_idx), [amp] "+t"(amp)
                : [tbl] "r"(tbl), [incs] "r"(incs),
                  [sg] "t"(sg), [astep] "t"(astep)
                : "s0", "s1", "s2", "s3", "s4", "s5", "cc", "memory");
        }
        if (frames & 1u) {
            float s = *p_b + dsp_sine_u32_fast(phs) * sg;

            *p_o += s * amp;
            amp += astep;
            phs += incs;
        }
    }
#else
    for (uint32_t i = 0; i < frames; i++) {
        float s = buf[i] + dsp_sine_u32_fast(phs) * sg;

        out[i] += s * amp;
        amp += astep;
        phs += incs;
    }
#endif
    return phs;
}
#endif

static ENGINE_RAMFUNC void wt_free_mono_sub(void *state, float *restrict out,
                                          uint32_t frames, const float *p)
{
    wt_voice_t *v = state;
    const int16_t *a1 = v->o1_a, *b1 = v->o1_b;
    const int16_t *a2 = v->o2_a, *b2 = v->o2_b;
    uint32_t sh1 = v->o1_shift, sh2 = v->o2_shift;
    float al1 = v->o1_alpha, al2 = v->o2_alpha;
    uint32_t q1 = v->ph1[0], q2 = v->ph2[0];
    uint32_t i1 = v->inc1[0], i2 = v->inc2[0];
    int32_t s1 = v->inc1_step[0], s2 = v->inc2_step[0];
    float ra = v->route_a, rb = v->route_b;
    float sg = v->sub_g;
    uint32_t phs = v->ph_s, incs = v->inc_s;
    int32_t incs_step = v->inc_s_step;
    float amp = v->amp_start * v->gain, astep = v->amp_step * v->gain;
#if PLAY
    float l1 = v->l1_g * (1.0f / 16384.0f), l2 = v->l2_g * (1.0f / 16384.0f);
#else
    float l1 = v->l1_g, l2 = v->l2_g;
#endif
    uint32_t i;

    (void)p;
#if PLAY
    if (s1 == 0 && s2 == 0 && incs_step == 0) {
        float tmp[32];
        uint32_t off;

        for (off = 0; off < frames; off += 32u) {
            uint32_t m = frames - off;
            if (m > 32u) m = 32u;
            q1 = wt_osc_write(a1, b1, sh1, al1, l1, q1, i1, tmp, m);
            q2 = wt_osc2_tanh(a2, b2, sh2, al2, l2, ra, rb, q2, i2, tmp, m);
            phs = wt_sub_mix(tmp, out + off, phs, incs, sg, amp, astep, m);
            amp += astep * (float)m;
        }
        v->ph1[0] = q1; v->ph2[0] = q2;
        v->ph_s = phs;
        return;
    }
#endif
    {
        uint32_t sh1_16 = sh1 - 16u, sh2_16 = sh2 - 16u;

#if !PLAY
        if (s1 == 0 && s2 == 0 && incs_step == 0) {
            for (i = 0; i < frames; i++) {
                uint32_t idx2 = q2 >> sh2;
                int32_t f2 = (int32_t)((q2 >> sh2_16) & 0xFFFFu);
                int32_t va2 = a2[idx2]; va2 += ((a2[idx2 + 1u] - va2) * f2) >> 16;
                int32_t vb2 = b2[idx2]; vb2 += ((b2[idx2 + 1u] - vb2) * f2) >> 16;
                float x2 = (float)va2; x2 += ((float)vb2 - x2) * al2;

                uint32_t idx1 = q1 >> sh1;
                int32_t f1 = (int32_t)((q1 >> sh1_16) & 0xFFFFu);
                int32_t va1 = a1[idx1]; va1 += ((a1[idx1 + 1u] - va1) * f1) >> 16;
                int32_t vb1 = b1[idx1]; vb1 += ((b1[idx1 + 1u] - vb1) * f1) >> 16;
                float x1 = (float)va1; x1 += ((float)vb1 - x1) * al1;

                q1 += i1;
                q2 += i2;
                x2 *= (1.0f / 16384.0f);
                x1 *= (1.0f / 16384.0f);
                float s = wt_tanh(ra * (l1 * x1 + l2 * x2)) * rb;
                if (sg > 0.0f) {
                    s += dsp_sine_u32_fast(phs) * sg;
                    phs += incs;
                }
                out[i] += s * amp;
                amp += astep;
            }
        } else
#endif
        {
            for (i = 0; i < frames; i++) {
                i1 = (uint32_t)((int32_t)i1 + s1);
                i2 = (uint32_t)((int32_t)i2 + s2);

                uint32_t idx2 = q2 >> sh2;
                int32_t f2 = (int32_t)((q2 >> sh2_16) & 0xFFFFu);
                int32_t va2 = a2[idx2]; va2 += ((a2[idx2 + 1u] - va2) * f2) >> 16;
                int32_t vb2 = b2[idx2]; vb2 += ((b2[idx2 + 1u] - vb2) * f2) >> 16;
                float x2 = (float)va2; x2 += ((float)vb2 - x2) * al2;

                uint32_t idx1 = q1 >> sh1;
                int32_t f1 = (int32_t)((q1 >> sh1_16) & 0xFFFFu);
                int32_t va1 = a1[idx1]; va1 += ((a1[idx1 + 1u] - va1) * f1) >> 16;
                int32_t vb1 = b1[idx1]; vb1 += ((b1[idx1 + 1u] - vb1) * f1) >> 16;
                float x1 = (float)va1; x1 += ((float)vb1 - x1) * al1;

                q1 += i1;
                q2 += i2;
#if PLAY
                float s = wt_tanh(ra * (l1 * x1 + l2 * x2)) * rb;
#else
                x2 *= (1.0f / 16384.0f);
                x1 *= (1.0f / 16384.0f);
                float s = wt_tanh(ra * (l1 * x1 + l2 * x2)) * rb;
#endif
                if (sg > 0.0f) {
                    s += dsp_sine_u32_fast(phs) * sg;
                    incs = (uint32_t)((int32_t)incs + incs_step);
                    phs += incs;
                }
                out[i] += s * amp;
                amp += astep;
            }
        }
    }
    v->ph1[0] = q1; v->ph2[0] = q2;
    v->inc1[0] = i1; v->inc2[0] = i2;
    v->ph_s = phs;
    v->inc_s = incs;
}

#if PLAY
#define WT_FREE_PLAY_FAST(ROUTING)                                            \
    if ((ROUTING) == 0 && incs_step == 0) {                                   \
        int steady = 1;                                                       \
        for (j = 0; j < n; j++) {                                             \
            if (st1[j] != 0 || st2[j] != 0) { steady = 0; break; }            \
        }                                                                     \
        if (steady) {                                                         \
            const float l1_s = l1 * (1.0f / 16384.0f);                        \
            const float l2_s = l2 * (1.0f / 16384.0f);                        \
            const float ugrb = ug * rb;                                       \
            float sum[32];                                                    \
            float tmp[32];                                                    \
            uint32_t off;                                                     \
            for (off = 0; off < frames; off += 32u) {                         \
                uint32_t m = frames - off;                                    \
                if (m > 32u) m = 32u;                                         \
                ph1[0] = wt_osc_write(a1, b1, sh1, al1, l1_s,                 \
                                      ph1[0], inc1[0], sum, m);               \
                ph2[0] = wt_osc2_tanh(a2, b2, sh2, al2, l2_s, ra, ugrb,       \
                                      ph2[0], inc2[0], sum, m);               \
                for (j = 1; j < n; j++) {                                     \
                    ph1[j] = wt_osc_write(a1, b1, sh1, al1, l1_s,             \
                                          ph1[j], inc1[j], tmp, m);           \
                    ph2[j] = wt_osc2_tanh(a2, b2, sh2, al2, l2_s, ra, ugrb,   \
                                          ph2[j], inc2[j], tmp, m);           \
                    for (uint32_t k = 0; k < m; k++) sum[k] += tmp[k];        \
                }                                                             \
                if (sg <= 0.0f && ng <= 0.0f) {                               \
                    phs = wt_sub_mix(sum, out + off, phs, incs,               \
                                     0.0f, amp, astep, m);                    \
                    amp += astep * (float)m;                                  \
                } else {                                                      \
                    for (uint32_t k = 0; k < m; k++) {                        \
                        float s = sum[k];                                     \
                        if (sg > 0.0f) {                                      \
                            s += dsp_sine_u32(phs) * sg;                      \
                            phs += incs;                                      \
                        }                                                     \
                        if (ng > 0.0f) {                                      \
                            float r = dsp_rng_bipolar(&rng);                  \
                            if (nmode == 0) {                                 \
                                s += r * ng;                                  \
                            } else {                                          \
                                nlp += (r - nlp) * na;                        \
                                s += (nmode == 2 ? (r - nlp) : nlp) * ng;     \
                            }                                                 \
                        }                                                     \
                        out[off + k] += s * amp;                              \
                        amp += astep;                                         \
                    }                                                         \
                }                                                             \
            }                                                                 \
            v->ph_s = phs;                                                    \
            v->noise_lp = nlp;                                                \
            v->rng = rng;                                                     \
            return;                                                           \
        }                                                                     \
    }
#else
#define WT_FREE_PLAY_FAST(ROUTING)
#endif

/* One leaf per routing: the routing is a compile-time constant, so the
 * per-sample path has no routing branch.  The unison pointers are a small
 * loop over loop-invariant n. */
#define WT_LOOP(NAME, ROUTING, ATTR)                                          \
ATTR static void NAME(void *state, float *restrict out,                       \
                      uint32_t frames, const float *p)                        \
{                                                                             \
    wt_voice_t *v = state;                                                    \
    const int16_t *a1 = v->o1_a, *b1 = v->o1_b;                               \
    const int16_t *a2 = v->o2_a, *b2 = v->o2_b;                               \
    uint32_t sh1 = v->o1_shift, sh2 = v->o2_shift;                            \
    float al1 = v->o1_alpha, al2 = v->o2_alpha;                               \
    uint32_t *ph1 = v->ph1, *ph2 = v->ph2;                                     \
    uint32_t *inc1 = v->inc1, *inc2 = v->inc2;                                \
    const int32_t *st1 = v->inc1_step, *st2 = v->inc2_step;                   \
    int n = v->uni_n, j;                                                       \
    float ug = wt_uni_gain_tab[n >> 1];                                       \
    float l1 = v->l1_g, l2 = v->l2_g;                                         \
    float ra = v->route_a, rb = v->route_b;                                   \
    float sg = v->sub_g;                                                      \
    uint32_t phs = v->ph_s, incs = v->inc_s;                                 \
    int32_t incs_step = v->inc_s_step;                                       \
    float ng = v->noise_g, na = v->noise_a, nlp = v->noise_lp;                 \
    int nmode = v->noise_mode;                                                 \
    dsp_rng_t rng = v->rng;                                                    \
    float amp = v->amp_start * v->gain, astep = v->amp_step * v->gain;         \
    const float xfm_scale = ra * l2 * 4294967296.0f;                          \
    uint32_t i;                                                                \
                                                                              \
    (void)p;                                                                   \
    (void)xfm_scale;                                                          \
    WT_FREE_PLAY_FAST(ROUTING)                                                \
    if (!PLAY && __builtin_expect(n == 1 && (ROUTING) == 0, 1)) {                       \
        uint32_t q1 = ph1[0], q2 = ph2[0];                                    \
        uint32_t i1 = inc1[0], i2 = inc2[0];                                  \
        int32_t s1 = st1[0], s2 = st2[0];                                     \
        for (i = 0; i < frames; i++) {                                        \
            float x1, x2, s;                                                  \
                                                                              \
            i1 = (uint32_t)((int32_t)i1 + s1);                                \
            i2 = (uint32_t)((int32_t)i2 + s2);                                \
            x2 = wt_read(a2, sh2, q2);                                        \
            if (al2 > 0.0f) x2 += (wt_read(b2, sh2, q2) - x2) * al2;          \
            x1 = wt_read(a1, sh1, q1);                                        \
            if (al1 > 0.0f) x1 += (wt_read(b1, sh1, q1) - x1) * al1;          \
            q1 += i1;                                                         \
            q2 += i2;                                                         \
            s = wt_tanh(ra * (l1 * x1 + l2 * x2)) * rb;                       \
            if (sg > 0.0f) {                                                  \
                s += dsp_sine_u32(phs) * sg;                                  \
                incs = (uint32_t)((int32_t)incs + incs_step);                 \
                phs += incs;                                                  \
            }                                                                 \
            if (ng > 0.0f) {                                                  \
                float r = dsp_rng_bipolar(&rng);                              \
                                                                              \
                if (nmode == 0) {                                             \
                    s += r * ng;                                              \
                } else {                                                      \
                    nlp += (r - nlp) * na;                                    \
                    s += (nmode == 2 ? (r - nlp) : nlp) * ng;                 \
                }                                                             \
            }                                                                 \
            out[i] += s * amp;                                                \
            amp += astep;                                                     \
        }                                                                     \
        ph1[0] = q1; ph2[0] = q2;                                             \
        inc1[0] = i1; inc2[0] = i2;                                           \
    } else {                                                                  \
        for (i = 0; i < frames; i++) {                                        \
            float s = 0.0f;                                                   \
                                                                              \
            for (j = 0; j < n; j++) {                                         \
                uint32_t q1 = ph1[j], q2 = ph2[j];                            \
                uint32_t i1 = (uint32_t)((int32_t)inc1[j] + st1[j]);          \
                uint32_t i2 = (uint32_t)((int32_t)inc2[j] + st2[j]);          \
                float x1, x2;                                                 \
                                                                              \
                inc1[j] = i1;                                                 \
                inc2[j] = i2;                                                 \
                x2 = wt_read(a2, sh2, q2);                                    \
                if (al2 > 0.0f) x2 += (wt_read(b2, sh2, q2) - x2) * al2;      \
                if (ROUTING == 3) {                                           \
                    uint32_t pm = q1 + (uint32_t)(x2 * xfm_scale);            \
                    float ym = wt_read(a1, sh1, pm);                          \
                                                                              \
                    if (al1 > 0.0f) ym += (wt_read(b1, sh1, pm) - ym) * al1;  \
                    ph1[j] = q1 + i1;                                         \
                    ph2[j] = q2 + i2;                                         \
                    s += l1 * ym;                                             \
                } else {                                                      \
                    x1 = wt_read(a1, sh1, q1);                                \
                    if (al1 > 0.0f) x1 += (wt_read(b1, sh1, q1) - x1) * al1;  \
                    if (ROUTING == 1) {                                       \
                        uint32_t np1 = q1 + i1;                               \
                        uint32_t np2 = q2 + i2;                               \
                                                                              \
                        if (np1 < q1) np2 = 0u;                               \
                        ph1[j] = np1;                                         \
                        ph2[j] = np2;                                         \
                        s += l1 * x1 + l2 * x2;                               \
                    } else if (ROUTING == 2) {                                \
                        ph1[j] = q1 + i1;                                     \
                        ph2[j] = q2 + i2;                                     \
                        s += ra * (l1 * x1 + l2 * x2) + rb * (x1 * x2);       \
                    } else {                                                  \
                        ph1[j] = q1 + i1;                                     \
                        ph2[j] = q2 + i2;                                     \
                        s += wt_tanh(ra * (l1 * x1 + l2 * x2)) * rb;          \
                    }                                                         \
                }                                                             \
            }                                                                 \
            s *= ug;                                                          \
            if (sg > 0.0f) {                                                  \
                s += dsp_sine_u32(phs) * sg;                                  \
                incs = (uint32_t)((int32_t)incs + incs_step);                 \
                phs += incs;                                                  \
            }                                                                 \
            if (ng > 0.0f) {                                                  \
                float r = dsp_rng_bipolar(&rng);                              \
                                                                              \
                if (nmode == 0) {                                             \
                    s += r * ng;                                              \
                } else {                                                      \
                    nlp += (r - nlp) * na;                                    \
                    s += (nmode == 2 ? (r - nlp) : nlp) * ng;                 \
                }                                                             \
            }                                                                 \
            out[i] += s * amp;                                                \
            amp += astep;                                                     \
        }                                                                     \
    }                                                                         \
    v->ph_s = phs;                                                            \
    v->inc_s = incs;                                                          \
    v->noise_lp = nlp;                                                        \
    v->rng = rng;                                                             \
}

WT_LOOP(wt_free_fallback, 0, ENGINE_RAMFUNC)
WT_LOOP(wt_sync, 1, ENGINE_FLASHFUNC)
WT_LOOP(wt_ring, 2, ENGINE_FLASHFUNC)
WT_LOOP(wt_xfm,  3, ENGINE_FLASHFUNC)

static const engine_render_fn wt_leaves[4] = {
    wt_free_fallback, wt_sync, wt_ring, wt_xfm
};

/* ---------------------------------------------------------------- select --- */

static ENGINE_RAMFUNC_HI engine_render_fn wt_select_compute(const wt_voice_t *v)
{
    if (__builtin_expect(v->routing == 0u && v->uni_n == 1u &&
                         v->noise_g <= 0.0f, 1)) {
        if (v->o1_alpha <= 0.0f && v->o2_alpha <= 0.0f && v->sub_g <= 0.0f)
            return wt_free_mono_clean;
        return wt_free_mono_sub;
    }
    return wt_leaves[v->routing];
}

ENGINE_RAMFUNC static engine_render_fn wt_select(const void *state)
{
    return wt_select_compute((const wt_voice_t *)state);
}

ENGINE_RAMFUNC static void wt_block(void *state, float *restrict out,
                                    uint32_t frames, const float *p)
{
    wt_select(state)(state, out, frames, p);
}

/* ------------------------------------------------------------ bookkeeping --- */

static float wt_level(const void *state)
{
    const wt_voice_t *v = state;

    return v->amp_level;
}

static ENGINE_RAMFUNC_HI int wt_done(const void *state)
{
    wt_voice_t *v = (wt_voice_t *)state;
    int done;

    /* The voice lives until the amp envelope's release has finished; the
     * pre-delay and the attack are part of the same curve, so a voice in
     * its pre-delay is never reaped. */
    done = v->amp_done;

    return done;
}

static void wt_set_param(float *p, int id, float value)
{
    if (id >= 0 && id < WT_PARAM_COUNT) p[id] = value;
}

/* Honest allocator weight (cycles/sample per voice, the board benchmark's currency):
 *
 *   osc pair read+crossfade ......... ~35 cycles (FREE pays ~10 more for
 *                                     the tanh shaper)
 *   sub / noise ..................... ~10 / ~15
 *   envelopes (8 targets, block rate)  ~0 idle .. ~11 all engaged
 *
 * The guard uses this to trim voices when the budget fills. */
static uint16_t wt_voice_weight(const float *p)
{
    float u = p[WT_UNISON];
    int n = (u >= 0.5f) ? 5 : (u > 0.0f ? 3 : 1);
    int route = (int)(p[WT_ROUTING] + 0.5f);
    int w = 78 + 35 * (n - 1);

    if (route == 0) w += 10;
    if (p[WT_SUB_LEVEL] > 0.0f) w += 10;
    if (p[WT_NOISE_LEVEL] > 0.0f) w += 15;
    return (uint16_t)w;
}

/* The track's extension slot: the UI writes the track's own index into
 * env_slot through the normal parameter path (the same channel the FM
 * engine uses), and the write doubles as the epoch poke. */
static int wt_env_slot(const float *p)
{
    int slot = (int)(p[WT_ENV_SLOT] + 0.5f);

    if (slot < 0) slot = 0;
    if (slot >= ENGINE_MAX_TRACKS) slot = ENGINE_MAX_TRACKS - 1;
    return slot;
}

/* One target's curve into the cache: stretch scales the four times, the
 * snaps set the two exponents.  GLOBAL AMP's ADSR comes from the engine's
 * own amp parameters (the playable default); every other target from the
 * extension table. */
static void wt_curve_build(env_curve_t *out, float pre_s, float a_s,
                           float d_s, float sust, float r_s, int8_t snap_atk,
                           int8_t snap_rel, int8_t str)
{
    /* The knob 0..1 form of the stored stretch byte (log2(k) * 50). */
    float m = 0.5f + (float)str * (1.0f / 200.0f);

    out->t_pre = pre_s;
    out->t_a = a_s;
    out->t_d = d_s;
    out->t_r = r_s;
    out->t_h = 0.0f;        /* the wavetable page has no hold stage */
    out->s = sust;
    out->s_atk = 0.5f + (float)snap_atk * 0.01f;
    out->s_rel = 0.5f + (float)snap_rel * 0.01f;
    env_curve_prime(out, m);
}

/* Rebuild the per-track envelope cache: nine primed curves (target 0 is
 * GLOBAL AMP, from the engine's amp parameters) and the per-source velocity
 * sensitivities.  Called from wt_track_prepare() on every parameter epoch,
 * never from the sample path. */
static void wt_env_cache_build(wt_track_cache_t *c, const float *p)
{
    const wt_env_pack_t *x = &wt_envx[wt_env_slot(p)];
    int t;

    /* GLOBAL AMP: the engine's amp ADSR with the page's shape. */
    wt_curve_build(&c->env[WTENV_GLOBAL_AMP],
                   (float)x->pre_2ms[WTENV_GLOBAL_AMP] * 0.002f,
                   p[WT_A_ATTACK], p[WT_A_DECAY], p[WT_A_SUSTAIN],
                   p[WT_A_RELEASE],
                   x->snap[WTENV_GLOBAL_AMP][0],
                   x->snap[WTENV_GLOBAL_AMP][1],
                   x->str[WTENV_GLOBAL_AMP]);
    if (x->inv & (int16_t)(1u << WTENV_GLOBAL_AMP))
        c->env_inv |= (uint16_t)(1u << WTENV_GLOBAL_AMP);

    /* Per-source velocity sensitivity: the gain g(V) = (1-s) + s*V is
     * folded in per note (the tail), so only s lives here. */
    for (t = 0; t < WTENV_VEL_COUNT; t++)
        c->vel_sens[t] = (float)x->vel[t] * 0.01f;

    /* The eight extension envelopes (targets 1..8). */
    for (t = 1; t < WTENV_TARGETS; t++) {
        wt_curve_build(&c->env[t],
                       (float)x->pre_2ms[t] * 0.002f,
                       (float)x->a_ms[t] * 0.001f,
                       (float)x->d_ms[t] * 0.001f,
                       (float)x->sus[t] * (1.0f / 255.0f),
                       (float)x->r_ms[t] * 0.001f,
                       x->snap[t][0], x->snap[t][1], x->str[t]);
        if (x->inv & (int16_t)(1u << t)) c->env_inv |= (uint16_t)(1u << t);
        /* Attack 0, sustain 0, and unset/1ms decay is off; any configured
         * attack, sustain, or decay-only (> 1 ms) envelope engages the target. */
        if (x->a_ms[t] > 0u || x->d_ms[t] > 1u || x->sus[t] > 0u) {
            c->env_mask |= (uint16_t)(1u << t);
            c->env_any = 1u;
        }
    }
    for (t = 0; t < WTENV_VEL_COUNT; t++)
        if (x->vel[t] != 0u) c->env_any = 1u;
}

static void wt_track_prepare(void *state, const float *p,
                                float sample_rate)
{
    wt_track_cache_t *c = state;
    int slot = wt_env_slot(p);
    uint32_t rev = wt_envx_rev[slot];

    (void)sample_rate;
    if (c->magic == WT_CACHE_MAGIC && c->valid &&
        c->env_slot == (int8_t)slot && c->env_rev == rev &&
        c->amp_a == p[WT_A_ATTACK] && c->amp_d == p[WT_A_DECAY] &&
        c->amp_s == p[WT_A_SUSTAIN] && c->amp_r == p[WT_A_RELEASE]) {
        return;
    }
    memset(c, 0, sizeof *c);
    c->magic = WT_CACHE_MAGIC;
    c->valid = 1;
    c->env_slot = (int8_t)slot;
    c->env_rev = rev;
    c->amp_a = p[WT_A_ATTACK];
    c->amp_d = p[WT_A_DECAY];
    c->amp_s = p[WT_A_SUSTAIN];
    c->amp_r = p[WT_A_RELEASE];
    wt_env_cache_build(c, p);
}

/* Combined per-voice block: prepare, leaf select, render and done in one
 * call, so the core makes one indirect call per voice per block. */
static ENGINE_RAMFUNC int wt_render_voice(void *state, float *restrict out,
                                          uint32_t frames, const float *p,
                                          uint32_t epoch)
{
    wt_voice_t *v = state;
    engine_render_fn leaf;

    wt_prepare_ep(state, frames, p, epoch);
    leaf = wt_select_compute(v);
    leaf(state, out, frames, p);
    if (!v->amp_done) return 0;
    return wt_done(state);
}

const engine_vtable_t engine_wavetable = {
    "wavetable",
    (uint16_t)sizeof(wt_voice_t),
    (uint8_t)WT_PARAM_COUNT,
    wt_param_info,
    wt_voice_init,
    wt_prepare,
    wt_select,
    wt_note_on,
    wt_note_off,
    wt_block,
    wt_level,
    wt_done,
    wt_set_param,
    (uint16_t)sizeof(wt_track_cache_t),
    90,                         /* default weight */
    wt_voice_weight,
    wt_track_prepare,
    wt_prepare_ep,
    wt_render_voice,
    wt_retune,
    NULL,                       /* free_state: all state inline */
};
