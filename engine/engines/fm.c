#include "../engine.h"
#include "../dsp.h"
#include "../ram.h"
#include "fm.h"
#include "../env_curve.h"

#include <string.h>

/* FM: always four operators, sixteen algorithms generated from the single
 * table list in fm.h (FM_ALGORITHM_LIST_X), per-operator
 * ratio/level/ADSR/detune and feedback on the algorithm's own feedback
 * operator.
 *
 * FM_ALGORITHM_LIST_X is expanded below into the fm_algorithms[] data
 * table (what the UI, the X/Y macro and the tests read) and into the
 * sixteen leaf render loops, so the routing the engine renders IS the
 * table.  Algorithms 0..7 keep the exact arithmetic of the original
 * specialised loops, so their sound is bit-identical. */

enum {
    FM_ALG = 0,
    FM_RATIO1,
    FM_RATIO2,
    FM_RATIO3,
    FM_RATIO4,
    FM_LEVEL1,
    FM_LEVEL2,
    FM_LEVEL3,
    FM_LEVEL4,
    FM_FEEDBACK,
    FM_ATTACK1,
    FM_ATTACK2,
    FM_ATTACK3,
    FM_ATTACK4,
    FM_DECAY1,
    FM_DECAY2,
    FM_DECAY3,
    FM_DECAY4,
    FM_SUSTAIN1,
    FM_SUSTAIN2,
    FM_SUSTAIN3,
    FM_SUSTAIN4,
    FM_RELEASE1,
    FM_RELEASE2,
    FM_RELEASE3,
    FM_RELEASE4,
    /* Fine detune per operator, in cents. */
    FM_DETUNE1,
    FM_DETUNE2,
    FM_DETUNE3,
    FM_DETUNE4,
    /* FM ENVELOPE extension registration (engine/engines/fm.h): the UI
     * writes the track's own index here so fm_track_prepare() finds the
     * track's extension slot; unit "internal" keeps it off the knob
     * pages.  Kept last so the enum block stays clearly separated. */
    FM_ENV_SLOT,
    FM_PARAM_COUNT
};

static const engine_param_info_t fm_param_info[FM_PARAM_COUNT] = {
    { FM_ALG,      ENGINE_PARAM_DISCRETE,   0.0f, 15.0f, 0.0f, "algorithm", "" },
    { FM_RATIO1,   ENGINE_PARAM_CONTINUOUS, 0.25f, 16.0f, 1.0f, "ratio1", "x" },
    { FM_RATIO2,   ENGINE_PARAM_CONTINUOUS, 0.25f, 16.0f, 2.0f, "ratio2", "x" },
    { FM_RATIO3,   ENGINE_PARAM_CONTINUOUS, 0.25f, 16.0f, 1.0f, "ratio3", "x" },
    { FM_RATIO4,   ENGINE_PARAM_CONTINUOUS, 0.25f, 16.0f, 3.0f, "ratio4", "x" },
    { FM_LEVEL1,   ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 1.0f, "level1", "" },
    { FM_LEVEL2,   ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.5f, "level2", "" },
    { FM_LEVEL3,   ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.5f, "level3", "" },
    { FM_LEVEL4,   ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.5f, "level4", "" },
    { FM_FEEDBACK, ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.0f, "feedback", "" },
    { FM_ATTACK1,  ENGINE_PARAM_CONTINUOUS, 0.001f, 4.0f, 0.005f, "attack1", "s" },
    { FM_ATTACK2,  ENGINE_PARAM_CONTINUOUS, 0.001f, 4.0f, 0.005f, "attack2", "s" },
    { FM_ATTACK3,  ENGINE_PARAM_CONTINUOUS, 0.001f, 4.0f, 0.005f, "attack3", "s" },
    { FM_ATTACK4,  ENGINE_PARAM_CONTINUOUS, 0.001f, 4.0f, 0.005f, "attack4", "s" },
    { FM_DECAY1,   ENGINE_PARAM_CONTINUOUS, 0.001f, 8.0f, 0.40f, "decay1", "s" },
    { FM_DECAY2,   ENGINE_PARAM_CONTINUOUS, 0.001f, 8.0f, 0.40f, "decay2", "s" },
    { FM_DECAY3,   ENGINE_PARAM_CONTINUOUS, 0.001f, 8.0f, 0.40f, "decay3", "s" },
    { FM_DECAY4,   ENGINE_PARAM_CONTINUOUS, 0.001f, 8.0f, 0.40f, "decay4", "s" },
    { FM_SUSTAIN1, ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.70f, "sustain1", "" },
    { FM_SUSTAIN2, ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.70f, "sustain2", "" },
    { FM_SUSTAIN3, ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.70f, "sustain3", "" },
    { FM_SUSTAIN4, ENGINE_PARAM_CONTINUOUS, 0.0f,  1.0f, 0.70f, "sustain4", "" },
    { FM_RELEASE1, ENGINE_PARAM_CONTINUOUS, 0.001f, 8.0f, 0.30f, "release1", "s" },
    { FM_RELEASE2, ENGINE_PARAM_CONTINUOUS, 0.001f, 8.0f, 0.30f, "release2", "s" },
    { FM_RELEASE3, ENGINE_PARAM_CONTINUOUS, 0.001f, 8.0f, 0.30f, "release3", "s" },
    { FM_RELEASE4, ENGINE_PARAM_CONTINUOUS, 0.001f, 8.0f, 0.30f, "release4", "s" },
    { FM_DETUNE1,  ENGINE_PARAM_CONTINUOUS, -50.0f, 50.0f, 0.0f, "detune1", "ct" },
    { FM_DETUNE2,  ENGINE_PARAM_CONTINUOUS, -50.0f, 50.0f, 0.0f, "detune2", "ct" },
    { FM_DETUNE3,  ENGINE_PARAM_CONTINUOUS, -50.0f, 50.0f, 0.0f, "detune3", "ct" },
    { FM_DETUNE4,  ENGINE_PARAM_CONTINUOUS, -50.0f, 50.0f, 0.0f, "detune4", "ct" },
    { FM_ENV_SLOT, ENGINE_PARAM_DISCRETE,    0.0f, 15.0f, 0.0f, "env_slot", "internal" },
};

#define FM_VOICE_GAIN 0.32f
/* Phase deviation in cycles at level 1.0.  The level curve below squares the
 * modulator level, so 1.0 is the maximum and the lower half stays usable. */
#define FM_MOD_INDEX  1.0f
#define FM_FB_INDEX   0.5f
#define FM_KEY_TRACK  600.0f

/* ------------------------------------------------------ algorithm data ---
 * One mod row per destination operator, from the step mask: position s
 * set = operator s modulates this row's operator.  The feedback bit
 * (0x10) is not part of the matrix; it selects the feedback operator.
 * The data feedback field comes from the same bit: the operator whose
 * step carries it. */
#define FM_MODROW(m)                                                        \
    { (uint8_t)(((m) >> 0) & 1), (uint8_t)(((m) >> 1) & 1),                \
      (uint8_t)(((m) >> 2) & 1), (uint8_t)(((m) >> 3) & 1) }

#define FM_ALG(IDX, CARS, SA, MA, SB, MB, SC, MC, SD, MD)                   \
    { { [SA] = FM_MODROW(MA), [SB] = FM_MODROW(MB),                        \
        [SC] = FM_MODROW(MC), [SD] = FM_MODROW(MD) },                       \
      (uint8_t)(CARS),                                                      \
      (uint8_t)(((MA) & 0x10) ? (SA) :                                     \
                ((MB) & 0x10) ? (SB) :                                      \
                ((MC) & 0x10) ? (SC) :                                      \
                ((MD) & 0x10) ? (SD) : (int)FM_FB_NONE),                    \
      FM_ORDER(SA, SB, SC, SD) },

const fm_algorithm_t fm_algorithms[FM_ALGORITHM_COUNT] = {
    FM_ALGORITHM_LIST_X
};

#undef FM_ALG

static const uint8_t fm_env_ids[4][4] = {
    { FM_ATTACK1, FM_DECAY1, FM_SUSTAIN1, FM_RELEASE1 },
    { FM_ATTACK2, FM_DECAY2, FM_SUSTAIN2, FM_RELEASE2 },
    { FM_ATTACK3, FM_DECAY3, FM_SUSTAIN3, FM_RELEASE3 },
    { FM_ATTACK4, FM_DECAY4, FM_SUSTAIN4, FM_RELEASE4 },
};


/* The extension and the block preparation are cold code: compile them
 * size-optimised (the render loops below pop back to the normal setting). */
#pragma GCC push_options
#pragma GCC optimize("Os")

/* Pitch-envelope depth: one octave, fixed by design (the FM ENVELOPE page
 * has no depth knob).  level 0..1 -> 2^-level (invert off bends down),
 * applied at block rate. */
#define FM_PITCH_DEPTH 1.0f

/* ---------------------------------------------------- envelope extension ---
 *
 * Zero-encoded per-track storage: a cleared block is already the neutral
 * default, so the NOLOAD SDRAM section needs no startup hook and a stale
 * slot can never make a sound that was not asked for.
 *   adsr: attack s, decay s, sustain 0..1, release s.  A pitch envelope
 *         is off at attack 0 sustain 0; the global amp envelope is off
 *         (passthrough) at attack 0 sustain 0 as well, and attack 0 with
 *         the envelope on means an instant attack.
 *   shape: pre-delay s, attack snap - 0.5, release snap - 0.5,
 *          log2(stretch) -- all 0 = neutral.
 *   snap/str: signed offsets; 0 = neutral.
 *
 * Packed to bytes and 16-bit words (the knobs resolve to 0..255
 * anyway): sixteen tracks cost 1.6 KiB of SDRAM instead of 4.3 KiB of
 * floats, and a cleared table is the neutral default.  Lengths are in
 * milliseconds. */
typedef struct {
    int8_t   snap[FMENV_TARGETS][2]; /* atk, rel offset -100..100         */
    int8_t   str[FMENV_TARGETS];     /* log2(stretch) * 50                */
    uint16_t pre_ms[FMENV_TARGETS];  /* 0..500                            */
    uint16_t inv;                    /* bit per target (10 targets)       */
    uint8_t  vel[4];                 /* per-op velocity 0..100 %          */
    uint16_t a_ms[6];                /* 0..4000                           */
    uint16_t d_ms[6];                /* 0 = never set, 1..8000           */
    uint8_t  sus[6];                 /* 0..255                            */
    uint16_t r_ms[6];                /* 0 = never set, 1..8000           */
} fm_env_pack_t;

_Static_assert(sizeof(fm_env_pack_t) + 1 <= FM_ENV_BLOB_BYTES,
               "FM envelope blob too small");

static fm_env_pack_t fm_envx[ENGINE_MAX_TRACKS] ENGINE_SDRAM;
static uint32_t fm_envx_rev[ENGINE_MAX_TRACKS];

#ifdef SIM_BUILD
/* Simulator test harness only: the live envelope extension for a track.
 * It is not part of proj/eng (the project's env_ext is only a save blob),
 * so the memory probe must snapshot it here. */
const void *fm_env_sim_state(int track, size_t *n)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS) return NULL;
    if (n) *n = sizeof fm_envx[track];
    return &fm_envx[track];
}
#endif

/* Integer clamp helpers shared by the setter and the load sanitiser. */
static int clampi8(int v)
{
    return v < -100 ? -100 : (v > 100 ? 100 : v);
}

static uint16_t clampms(int ms, int lo, int hi)
{
    return (uint16_t)(ms < lo ? lo : (ms > hi ? hi : ms));
}

/* Every field to its stored range: the load path's sanitiser (a packed
 * table can only carry integers, so there is no NaN to clear). */
static void fm_env_sanitise(fm_env_pack_t *x)
{
    int i;

    for (i = 0; i < FMENV_TARGETS; i++) {
        x->snap[i][0] = (int8_t)clampi8(x->snap[i][0]);
        x->snap[i][1] = (int8_t)clampi8(x->snap[i][1]);
        x->str[i] = (int8_t)clampi8(x->str[i]);
        if (x->pre_ms[i] > 500u) x->pre_ms[i] = 500u;
    }
    for (i = 0; i < 4; i++)
        if (x->vel[i] > 100u) x->vel[i] = 100u;
    for (i = 0; i < 6; i++) {
        if (x->a_ms[i] > 4000u) x->a_ms[i] = 4000u;
        /* 0 = never set (a cleared table); kept so a loaded table behaves
         * like the one that was saved. */
        if (x->d_ms[i] > 8000u) x->d_ms[i] = 8000u;
        if (x->r_ms[i] > 8000u) x->r_ms[i] = 8000u;
    }
}

/* The operator envelopes' default decay/release (fm_param_info). */
#define FMENV_GLOBAL_SEED_D_MS 400u
#define FMENV_GLOBAL_SEED_R_MS 300u

void fm_env_set(int track, int target, int field, float value)
{
    fm_env_pack_t *x;
    int i;

    if (track < 0 || track >= ENGINE_MAX_TRACKS) return;
    if (target < 0 || target >= FMENV_TARGETS) return;
    fm_envx_rev[track]++;
    x = &fm_envx[track];
    i = fm_env_adr_index(target);
    /* GLOBAL AMP is off while its attack and sustain are both 0.  An ADSR
     * edit engages it as a held envelope (sustain 100 %), so touching A, D
     * or R alone never turns the note into a blip.  Decay and release keep
     * whatever was set before; only a never-set one (0, a cleared table)
     * starts at the operator default. */
    if (target == FMENV_GLOBAL_AMP && i >= 0 && field <= FMENV_R &&
        x->a_ms[i] == 0u && x->sus[i] == 0u) {
        x->sus[i] = 255u;
        if (x->d_ms[i] == 0u) x->d_ms[i] = FMENV_GLOBAL_SEED_D_MS;
        if (x->r_ms[i] == 0u) x->r_ms[i] = FMENV_GLOBAL_SEED_R_MS;
    }
    switch (field) {
    case FMENV_A:
        if (i >= 0) x->a_ms[i] = clampms((int)(value * 1000.0f + 0.5f),
                                         0, 4000);
        return;
    case FMENV_D:
        if (i >= 0) x->d_ms[i] = clampms((int)(value * 1000.0f + 0.5f),
                                         1, 8000);
        return;
    case FMENV_S:
        if (i >= 0) {
            int v = (int)(value * 255.0f + 0.5f);

            x->sus[i] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
        }
        return;
    case FMENV_R:
        if (i >= 0) x->r_ms[i] = clampms((int)(value * 1000.0f + 0.5f),
                                         1, 8000);
        return;
    case FMENV_PRE:
        x->pre_ms[target] = clampms((int)(value * 1000.0f + 0.5f), 0, 500);
        return;
    case FMENV_ATK_SNAP:
        x->snap[target][0] = (int8_t)clampi8(
            (int)((value - 0.5f) * 200.0f + (value >= 0.5f ? 0.5f : -0.5f)));
        return;
    case FMENV_REL_SNAP:
        x->snap[target][1] = (int8_t)clampi8(
            (int)((value - 0.5f) * 200.0f + (value >= 0.5f ? 0.5f : -0.5f)));
        return;
    case FMENV_STRETCH: {
        float v = dsp_clampf(value, FMENV_STR_MIN, FMENV_STR_MAX);

        x->str[target] = (int8_t)clampi8((int)(dsp_lut_log2(v) * 50.0f +
                                               (v >= 1.0f ? 0.5f : -0.5f)));
        return;
    }
    case FMENV_INVERT:
        if (value >= 0.5f) x->inv |= (uint16_t)(1u << (unsigned)target);
        else x->inv &= (uint16_t)~(1u << (unsigned)target);
        return;
    default:
        return;
    }
}

float fm_env_get(int track, int target, int field)
{
    const fm_env_pack_t *x;
    int i;

    if (track < 0 || track >= ENGINE_MAX_TRACKS) return 0.0f;
    if (target < 0 || target >= FMENV_TARGETS) return 0.0f;
    x = &fm_envx[track];
    i = fm_env_adr_index(target);
    switch (field) {
    case FMENV_A:   return i >= 0 ? (float)x->a_ms[i] * 0.001f : 0.0f;
    case FMENV_D:   return i >= 0 ? (float)x->d_ms[i] * 0.001f : 0.001f;
    case FMENV_S:   return i >= 0 ? (float)x->sus[i] * (1.0f / 255.0f) : 0.0f;
    case FMENV_R:   return i >= 0 ? (float)x->r_ms[i] * 0.001f : 0.001f;
    case FMENV_PRE: return (float)x->pre_ms[target] * 0.001f;
    case FMENV_ATK_SNAP:
        return 0.5f + (float)x->snap[target][0] * 0.005f;
    case FMENV_REL_SNAP:
        return 0.5f + (float)x->snap[target][1] * 0.005f;
    case FMENV_STRETCH:
        return dsp_lut_exp2((float)x->str[target] * (1.0f / 50.0f));
    case FMENV_INVERT:
        return (x->inv & (uint16_t)(1u << (unsigned)target)) ? 1.0f : 0.0f;
    default: return 0.0f;
    }
}

void fm_env_set_op_vel(int track, int op, float value)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS || op < 0 || op > 3) return;
    if (value < 0.0f) value = 0.0f;
    if (value > 1.0f) value = 1.0f;
    fm_envx[track].vel[op] = (uint8_t)(value * 100.0f + 0.5f);
    fm_envx_rev[track]++;
}

float fm_env_get_op_vel(int track, int op)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS || op < 0 || op > 3)
        return 0.0f;
    return (float)fm_envx[track].vel[op] * 0.01f;
}

void fm_env_reset(int track)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS) return;
    memset(&fm_envx[track], 0, sizeof fm_envx[track]);
    fm_envx_rev[track]++;
}

void fm_env_reset_all(void)
{
    int i;
    memset(fm_envx, 0, sizeof fm_envx);
    for (i = 0; i < ENGINE_MAX_TRACKS; i++) fm_envx_rev[i]++;
}

int fm_env_export(int track, uint8_t *buf, int len)
{
    if (!buf || len < FM_ENV_BLOB_BYTES || track < 0 ||
        track >= ENGINE_MAX_TRACKS)
        return -1;
    memset(buf, 0, (size_t)len);
    buf[0] = FM_ENV_BLOB_VERSION;
    memcpy(buf + 1, &fm_envx[track], sizeof fm_envx[track]);
    return 0;
}

int fm_env_import(int track, const uint8_t *buf, int len)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS) return -1;
    fm_envx_rev[track]++;
    if (!buf || len < FM_ENV_BLOB_BYTES || buf[0] != FM_ENV_BLOB_VERSION) {
        memset(&fm_envx[track], 0, sizeof fm_envx[track]);
        return -1;
    }
    memcpy(&fm_envx[track], buf + 1, sizeof fm_envx[track]);
    fm_env_sanitise(&fm_envx[track]);
    return 0;
}

/* ------------------------------------------------------------ the cache ---
 * Per-track envelope constants rebuilt by fm_track_prepare() on every
 * parameter epoch.  The times are PRIMED (stretch applied) and stored in
 * milliseconds, the snaps as signed offsets (0 = straight): one 11-byte
 * record per target, so all ten envelopes cost 110 B of the 256-byte
 * track-state budget.  The voice keeps only a small playhead per target. */
#define FM_CACHE_MAGIC 0x334d4546u

typedef struct {
    uint16_t pre_ms, a_ms, d_ms, r_ms;
    uint8_t  s;          /* sustain 0..255                           */
    int8_t   sa;         /* attack snap offset, -100..100            */
    int8_t   sr;         /* release snap offset, -100..100           */
    uint8_t  inv;        /* polarity flip                            */
    uint8_t  on;         /* target engaged (off pitch = no bend)     */
} fm_envraw_t;

typedef struct {
    uint32_t magic;
    uint8_t  x_any;      /* any stage beyond the plain ADSR engaged  */
    uint8_t  op_vel[4];  /* per-op velocity 0..100                    */
    int8_t   env_slot;
    uint8_t  valid;
    uint8_t  pitch_any;  /* any pitch envelope (targets 5..9) engaged */
    uint32_t env_rev;
    float    adsr_cache[16];
    float    detune_mul[4];
    float    detune_cache[4];
    fm_envraw_t tgt[FMENV_TARGETS];
} fm_track_cache_t;

_Static_assert(sizeof(fm_track_cache_t) <= ENGINE_MAX_TRACK_STATE_BYTES,
               "fm_track_cache_t fits in ENGINE_MAX_TRACK_STATE_BYTES");

/* Per-note envelope playhead: blocks since note-on, blocks since
 * note-off and the level the release started from (Q10). */
typedef struct {
    uint16_t t_blk;
    uint16_t off_blk;
    uint16_t lvl;
    uint8_t  rel;
    uint8_t  pad;
} fm_envst_t;

typedef struct {
    float sr;
    uint32_t ph[4];
    uint32_t inc[4];
    float env_start[4];
    float env_step[4];
    float level[4];
    float fb_state;
    float fb_coef;
    float key_scale;
    float vel;
    float out_gain;
    float base_hz;
    int note;
    int note_last;
    uint8_t alg;
    uint8_t first;
    fm_envst_t st[FMENV_TARGETS];
    const fm_track_cache_t *xc;
    float xpv[4];           /* this block's OPn PITCH envelope values     */
    float xgpv;             /* this block's GLOBAL PITCH envelope value   */
    float inv_sr;
    uint32_t epoch;
    /* Per-note pitch offset (engine_note_on_cents): the cents value and its
     * 2^(cents/1200) frequency multiplier, folded into base_hz when the
     * note's pitch is derived.  Both are 0/1.0f for a plain note-on. */
    int16_t cents;
    float pitch_mul;
    float c_rat[4], c_det[4];
    uint8_t c_inc_ok;
} fm_voice_t;

ENGINE_INLINE void fm_curve_of(const fm_envraw_t *r, env_curve_t *c)
{
    c->t_pre = (float)r->pre_ms * 0.001f;
    c->t_a = (float)r->a_ms * 0.001f;
    c->t_d = (float)r->d_ms * 0.001f;
    c->t_r = (float)r->r_ms * 0.001f;
    c->t_h = 0.0f;          /* FM has no hold stage */
    c->s = (float)r->s * (1.0f / 255.0f);
    c->s_atk = 0.5f + (float)r->sa * 0.005f;
    c->s_rel = 0.5f + (float)r->sr * 0.005f;
}

/* The value at a playhead position, in seconds.  rel < 0 = held. */
static float fm_env_value(const fm_envraw_t *r, const fm_envst_t *st,
                          float step)
{
    env_curve_t c;

    fm_curve_of(r, &c);
    return env_eval(&c, (float)st->t_blk * step,
                    st->rel ? (float)st->off_blk * step : -1.0f,
                    (float)st->lvl * (1.0f / 1024.0f));
}

static void fm_voice_init(void *state, float sample_rate, uint32_t seed)
{
    fm_voice_t *v = state;

    memset(v, 0, sizeof *v);
    v->sr = sample_rate;
    v->inv_sr = 1.0f / sample_rate;
    v->first = 1;
    (void)seed;
}

static void fm_note_on(void *state, const void *track_cache,
                       const float *p, int note, float velocity, int16_t cents)
{
    fm_voice_t *v = state;
    const fm_track_cache_t *c = track_cache;
    int op, alg;

    v->note = note;
    v->note_last = -1;
    v->vel = velocity;
    v->first = 1;
    v->c_inc_ok = 0;
    v->fb_state = 0.0f;
    /* One multiplier for the whole voice: every operator keeps its ratio and
     * the carrier base pitch moves, so the note plays in tune with itself.
     * cents == 0 keeps pitch_mul at exactly 1.0f and the multiply below is
     * skipped, so a plain note-on is bit-identical. */
    v->cents = cents;
    v->pitch_mul = cents ? dsp_lut_exp2((float)cents * (1.0f / 1200.0f))
                         : 1.0f;
    alg = (int)p[FM_ALG];
    if (alg < 0) alg = 0;
    if (alg > FM_ALGORITHM_COUNT - 1) alg = FM_ALGORITHM_COUNT - 1;
    v->alg = (uint8_t)alg;
    /* A cache from another engine (or a cleared one) never feeds this
     * voice: the magic guard keeps a fading snapshot voice on the
     * neutral defaults instead of reading foreign floats. */
    v->xc = (c && c->magic == FM_CACHE_MAGIC) ? c : NULL;
    memset(v->st, 0, sizeof v->st);
    for (op = 0; op < 4; op++) v->ph[op] = 0;
}

/* Block-rate pitch: change the note and cents and invalidate note_last so the
 * next prepare re-derives base_hz.  No envelope or phase is touched. */
static void fm_retune(void *state, int note, int16_t cents)
{
    fm_voice_t *v = state;

    v->note = note;
    v->cents = cents;
    v->pitch_mul = cents ? dsp_lut_exp2((float)cents * (1.0f / 1200.0f))
                         : 1.0f;
    v->note_last = -1;
    v->first = 1;               /* the epoch fast path must run fm_prepare */
    v->c_inc_ok = 0;
}

static inline const fm_track_cache_t *fm_valid_xc(const fm_voice_t *v)
{
    const fm_track_cache_t *c = v->xc;

    return (c && c->magic == FM_CACHE_MAGIC) ? c : NULL;
}

static void fm_note_off(void *state, const float *p, int note)
{
    fm_voice_t *v = state;
    const fm_track_cache_t *c = fm_valid_xc(v);
    float step = (float)ENGINE_BLOCK_FRAMES * v->inv_sr;
    int i;

    (void)p;
    (void)note;
    for (i = 0; i < FMENV_TARGETS; i++) {
        fm_envst_t *st = &v->st[i];

        if (st->rel) continue;
        /* Capture the level the release starts from BEFORE switching the
         * playhead to release: env_eval with rel_t = 0 returns the
         * release level, so reading it afterwards would latch 0 and cut
         * the note (the old bug: an 8 ms release instead of 200 ms). */
        if (c)
            st->lvl = (uint16_t)(fm_env_value(&c->tgt[i], st, step) *
                                 1024.0f + 0.5f);
        st->rel = 1;
        st->off_blk = 0;
    }
}

/* --------------------------------------------------------- block tail ---
 * Envelopes are evaluated, not coefficient-stepped: once per block each of
 * the ten targets is sampled at the block's two ends with env_eval() (the
 * same function the overlay draws), the four OPn AMP targets become the
 * per-sample linear ramp the render loops use, the global amp envelope is
 * folded into that ramp and the pitch envelopes become this block's phase
 * multipliers.  The neutral extension (x_any == 0) still only evaluates
 * the four operator envelopes. */
ENGINE_INLINE float m4_mac(float acc, float a, float b)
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

ENGINE_RAMFUNC_HI static void fm_env_tail(fm_voice_t *v, uint32_t frames, const float *p)
{
    const fm_track_cache_t *c = fm_valid_xc(v);
    float step = (float)frames * v->inv_sr;
    float inv_n = (frames == ENGINE_BLOCK_FRAMES) ? (1.0f / (float)ENGINE_BLOCK_FRAMES) : (1.0f / (float)frames);
    int i, op;
    float g0 = 1.0f, g1 = 1.0f;

    (void)p;
    if (!c) {
        if (v->xc) {
            /* Fading snapshot voice after engine_set_type() overwrote
             * track_state: hold last operator levels so engine.c's 1.5 ms
             * fade ramps smoothly to zero without reading foreign memory. */
            for (i = 0; i < 4; i++) {
                v->env_start[i] = m4_mac(v->env_start[i], v->env_step[i],
                                         (float)frames);
                v->env_step[i] = 0.0f;
            }
        } else {
            for (i = 0; i < 4; i++) {
                v->env_start[i] = 0.0f;
                v->env_step[i] = 0.0f;
            }
        }
        return;
    }
    for (i = 0; i < FMENV_TARGETS; i++) {
        fm_envst_t *st = &v->st[i];
        env_curve_t cu;
        float rel_t0, rel_t1, lvl, e0, e1;

        /* Targets 4..9 are the extension (fm.h order: OP1..OP4 PITCH,
         * GLOBAL AMP, GLOBAL PITCH).  None engaged: the pitch values a
         * previous cache may have left behind are cleared and the global
         * amp is a passthrough. */
        if (i == FMENV_OP1_PITCH && !c->x_any) {
            v->xpv[0] = 0.0f;
            v->xpv[1] = 0.0f;
            v->xpv[2] = 0.0f;
            v->xpv[3] = 0.0f;
            v->xgpv = 0.0f;
            break;
        }
        if (i >= FMENV_OP1_PITCH && !c->tgt[i].on) {
            if (i <= FMENV_OP4_PITCH) v->xpv[i - FMENV_OP1_PITCH] = 0.0f;
            else if (i == FMENV_GLOBAL_PITCH) v->xgpv = 0.0f;
            continue;
        }
        fm_curve_of(&c->tgt[i], &cu);
        if (i < 4) {
            float t0 = (float)st->t_blk * step;
            if (!st->rel && t0 >= cu.t_pre + cu.t_a + cu.t_d && !c->tgt[i].inv) {
                v->env_start[i] = cu.s;
                v->env_step[i] = 0.0f;
                if (st->t_blk < 0xFFFFu) st->t_blk++;
                continue;
            }
#if PLAY
            if (st->rel && (float)st->off_blk * step >= cu.t_r && !c->tgt[i].inv) {
                v->env_start[i] = 0.0f;
                v->env_step[i] = 0.0f;
                if (st->t_blk < 0xFFFFu) st->t_blk++;
                if (st->off_blk < 0xFFFFu) st->off_blk++;
                continue;
            }
#endif
        }
        lvl = (float)st->lvl * (1.0f / 1024.0f);
        rel_t0 = st->rel ? (float)st->off_blk * step : -1.0f;
        rel_t1 = st->rel ? rel_t0 + step : -1.0f;
#if PLAY
        if (i < 4 && st->t_blk > 0u && (!st->rel || st->off_blk > 0u) &&
            !c->tgt[FMENV_GLOBAL_AMP].on) {
            e0 = m4_mac(v->env_start[i], v->env_step[i], (float)frames);
            e1 = env_eval(&cu, (float)(st->t_blk + 1) * step, rel_t1, lvl);
            e1 = env_eval_invert(e1, c->tgt[i].inv, 0);
            if (st->t_blk < 0xFFFFu) st->t_blk++;
            if (st->rel && st->off_blk < 0xFFFFu) st->off_blk++;
            v->env_start[i] = e0;
            v->env_step[i] = (e1 - e0) * inv_n;
            continue;
        }
#endif
        e0 = env_eval(&cu, (float)st->t_blk * step, rel_t0, lvl);
        e1 = env_eval(&cu, (float)(st->t_blk + 1) * step, rel_t1, lvl);
        if (st->t_blk < 0xFFFFu) st->t_blk++;
        if (st->rel && st->off_blk < 0xFFFFu) st->off_blk++;

        if (i < 4) {
            /* OPn AMP: unipolar, invertable, ends up as the ramp. */
            e0 = env_eval_invert(e0, c->tgt[i].inv, 0);
            e1 = env_eval_invert(e1, c->tgt[i].inv, 0);
            v->env_start[i] = e0;
            v->env_step[i] = (e1 - e0) * inv_n;
        } else if (i <= FMENV_OP4_PITCH) {
            /* OPn PITCH: bipolar, per-block phase multiplier. */
            v->xpv[i - FMENV_OP1_PITCH] =
                env_eval_invert(e0, c->tgt[i].inv, 1);
        } else if (i == FMENV_GLOBAL_AMP) {
            /* GLOBAL AMP: unipolar, folded into every ramp below. */
            g0 = env_eval_invert(e0, c->tgt[i].inv, 0);
            g1 = env_eval_invert(e1, c->tgt[i].inv, 0);
        } else {
            /* GLOBAL PITCH. */
            v->xgpv = env_eval_invert(e0, c->tgt[i].inv, 1);
        }
    }
    /* Bias for the neutral case: the global amp envelope off is a
     * passthrough; on, its block ramp multiplies the operator ramps. */
    if (g0 != 1.0f || g1 != 1.0f) {
        for (op = 0; op < 4; op++) {
            float e0 = v->env_start[op];
            float es0 = v->env_step[op];

            v->env_start[op] = e0 * g0;
            v->env_step[op] = m4_mac(es0 * g1, e0 * (g1 - g0), inv_n);
        }
    }
}

/* Phase increments from the base frequency plus the pitch envelope values
 * fm_env_tail() stashed for this block. */
static __attribute__((noinline))
void fm_inc_update(fm_voice_t *v, const float *p, float base)
{
    const fm_track_cache_t *c = fm_valid_xc(v);
    int op;

    if (v->xgpv != 0.0f)
        base = base * dsp_lut_exp2(-FM_PITCH_DEPTH * v->xgpv);
    for (op = 0; op < 4; op++) {
        float det = (c && c->valid && c->detune_cache[op] == p[FM_DETUNE1 + op])
            ? c->detune_mul[op]
            : (p[FM_DETUNE1 + op] != 0.0f
                   ? dsp_lut_exp2(p[FM_DETUNE1 + op] * (1.0f / 1200.0f))
                   : 1.0f);
        float inc = base * p[FM_RATIO1 + op] * det * v->inv_sr;

        if (v->xpv[op] != 0.0f)
            inc = inc * dsp_lut_exp2(-FM_PITCH_DEPTH * v->xpv[op]);
        if (inc > 0.45f) inc = 0.45f;
        v->inc[op] = (uint32_t)(inc * 4294967296.0f);
    }
}

static void fm_prepare(void *state, uint32_t frames, const float *p)
{
    fm_voice_t *v = state;
    const fm_track_cache_t *c = fm_valid_xc(v);
    float base;
    int alg, op;

    alg = (int)p[FM_ALG];
    if (alg < 0) alg = 0;
    if (alg > FM_ALGORITHM_COUNT - 1) alg = FM_ALGORITHM_COUNT - 1;
    v->alg = (uint8_t)alg;

    int inc_dirty = !v->c_inc_ok || (v->note != v->note_last) ||
                    (c && (c->pitch_any || v->xgpv != 0.0f));

    if (v->note != v->note_last) {
        v->base_hz = dsp_note_hz[v->note & 127];
        v->note_last = v->note;
        v->key_scale = FM_KEY_TRACK / (FM_KEY_TRACK + v->base_hz);
        if (v->key_scale > 1.0f) v->key_scale = 1.0f;
        if (v->key_scale < 0.25f) v->key_scale = 0.25f;
        /* Key tracking follows the key, not the microtuning: fold the
         * per-note offset in after key_scale is derived. */
        if (v->cents) v->base_hz *= v->pitch_mul;
    }
    fm_env_tail(v, frames, p);
    base = v->base_hz;
    if (!inc_dirty) {
        for (op = 0; op < 4; op++) {
            if (p[FM_RATIO1 + op] != v->c_rat[op] ||
                p[FM_DETUNE1 + op] != v->c_det[op]) {
                inc_dirty = 1;
                break;
            }
        }
    }
    if (inc_dirty) {
        fm_inc_update(v, p, base);
        for (op = 0; op < 4; op++) {
            v->c_rat[op] = p[FM_RATIO1 + op];
            v->c_det[op] = p[FM_DETUNE1 + op];
        }
        v->c_inc_ok = 1;
    }
    for (op = 0; op < 4; op++) {
        v->level[op] = p[FM_LEVEL1 + op];
        /* Per-operator amplitude velocity (extension table): the same
         * (1-q+q*vel) curve, folded into the level so the modulation
         * index follows the note's velocity too.  q = 0 skips it. */
        if (c && c->op_vel[op] != 0u) {
            float q = (float)c->op_vel[op] * 0.01f;
            float fold = 1.0f - q + q * v->vel;

            v->level[op] *= fold;
        }
    }
    v->out_gain = FM_VOICE_GAIN;
    v->fb_coef = p[FM_FEEDBACK] * FM_FB_INDEX * v->key_scale;
}

/* Steady-block fast path: the routing, ratios, levels and key scale only
 * change with the params (epoch) or a new note (first); the per-block work
 * is the envelope evaluations and (only if pitch envelopes are engaged)
 * the phase increments they feed. */
ENGINE_RAMFUNC_HI static void fm_prepare_ep(void *state, uint32_t frames, const float *p,
                                             uint32_t epoch)
{
    fm_voice_t *v = state;
    const fm_track_cache_t *c = fm_valid_xc(v);

    if (__builtin_expect(v->first || v->epoch != epoch, 0)) {
        v->first = 0;
        v->epoch = epoch;
        fm_prepare(state, frames, p);
        return;
    }
    fm_env_tail(v, frames, p);
    if (__builtin_expect(c && (c->pitch_any || v->xgpv != 0.0f), 0))
        fm_inc_update(v, p, v->base_hz);
}

/* Restore normal speed optimisation for the hot per-sample render loops. */
#pragma GCC pop_options

/* ------------------------------------------------- generated leaf loops ---
 * FM_ALGORITHM_LIST_X expands here into fm4_<n>_render: the per-algorithm
 * unrolled loops.  Every loop keeps the whole voice in registers like the
 * original specialised loops, so the per-sample cost of an algorithm is
 * its own four sine lookups plus its own modulator terms, nothing else.
 *
 * Bit-exactness with the original algorithms 0..7: the modulator sum
 * (FM_TERMS) accumulates in source order 0,1,2,3 with feedback appended
 * last, the carrier sum (FM_ACC_n) accumulates in operator order, and
 * zero terms are constant 0.0f adds, which only ever flip the sign of a
 * zero -- and a zero's sign is erased by the (int32_t) phase conversion
 * before it can reach the sine table. */

#if PLAY
ENGINE_INLINE float fm_op(uint32_t ph, float mod, float el)
{
    /* mod is pre-scaled by 2^28 so |mod| up to 8 cycles stays strictly inside
     * int32_t (no UB on host, no vcvt saturation on Cortex-M4F). */
    uint32_t x = ph + ((uint32_t)(int32_t)mod << 4);

    return dsp_sine_u32_fast(x) * el;
}
#else
ENGINE_INLINE float fm_op(uint32_t ph, float mod, float env, float level)
{
    uint32_t x = ph + ((uint32_t)(int32_t)(mod * 268435456.0f) << 4);

    return dsp_sine_u32_fast(x) * env * level;
}
#endif

/* Carrier sums in operator order, one per possible carrier mask. */
#define FM_ACC_0  (0.0f)
#define FM_ACC_1  (o0)
#define FM_ACC_2  (o1)
#define FM_ACC_3  (o0 + o1)
#define FM_ACC_4  (o2)
#define FM_ACC_5  (o0 + o2)
#define FM_ACC_6  (o1 + o2)
#define FM_ACC_7  ((o0 + o1) + o2)
#define FM_ACC_8  (o3)
#define FM_ACC_9  (o0 + o3)
#define FM_ACC_10 (o1 + o3)
#define FM_ACC_11 ((o0 + o1) + o3)
#define FM_ACC_12 (o2 + o3)
#define FM_ACC_13 ((o0 + o2) + o3)
#define FM_ACC_14 ((o1 + o2) + o3)
#define FM_ACC_15 (((o0 + o1) + o2) + o3)

/* Modulator sums, one exact expression per possible source mask: the
 * sources accumulate in operator order 0,1,2,3.  These are the exact
 * sums the original specialised loops evaluated, with no padding
 * terms.  The two feedback variants (mask bit 0x10) append fb * fbc
 * after the sources, exactly where the old loops had it.  A future
 * algorithm that wants feedback on an operator that also has other
 * modulators adds its variant here. */
#define FM_TERMS_0x0  (0.0f)
#define FM_TERMS_0x1  (o0 * k0)
#define FM_TERMS_0x2  (o1 * k1)
#define FM_TERMS_0x3  m4_mac((o0 * k0), o1, k1)
#define FM_TERMS_0x4  (o2 * k2)
#define FM_TERMS_0x5  m4_mac((o0 * k0), o2, k2)
#define FM_TERMS_0x6  m4_mac((o1 * k1), o2, k2)
#define FM_TERMS_0x7  m4_mac(m4_mac((o0 * k0), o1, k1), o2, k2)
#define FM_TERMS_0x8  (o3 * k3)
#define FM_TERMS_0x9  m4_mac((o0 * k0), o3, k3)
#define FM_TERMS_0xA  m4_mac((o1 * k1), o3, k3)
#define FM_TERMS_0xB  m4_mac(m4_mac((o0 * k0), o1, k1), o3, k3)
#define FM_TERMS_0xC  m4_mac((o2 * k2), o3, k3)
#define FM_TERMS_0xD  m4_mac(m4_mac((o0 * k0), o2, k2), o3, k3)
#define FM_TERMS_0xE  m4_mac(m4_mac((o1 * k1), o2, k2), o3, k3)
#define FM_TERMS_0xF  m4_mac(m4_mac(m4_mac((o0 * k0), o1, k1), o2, k2), o3, k3)
#define FM_TERMS_0x10 (fb * fbc)
#define FM_TERMS_0x14 m4_mac((o2 * k2), fb, fbc)

#if PLAY
#define FM_STEP(OP, M)                                                     \
    do {                                                                  \
        o##OP = fm_op(p##OP, FM_TERMS_##M, e##OP);                         \
        if ((M) & 0x10) fb = o##OP;                                        \
    } while (0)

#define FM_ALG(IDX, CARS, SA, MA, SB, MB, SC, MC, SD, MD)                  \
ENGINE_RAMFUNC static void fm4_##IDX##_render(                            \
        void *state, float *restrict out, uint32_t frames,                \
        const float *p)                                                    \
{                                                                          \
    fm_voice_t *v = state;                                                 \
    uint32_t p0 = v->ph[0], p1 = v->ph[1], p2 = v->ph[2], p3 = v->ph[3];  \
    uint32_t i0 = v->inc[0], i1 = v->inc[1], i2 = v->inc[2], i3 = v->inc[3]; \
    float l0 = v->level[0], l1 = v->level[1];                              \
    float l2 = v->level[2], l3 = v->level[3];                              \
    float e0 = v->env_start[0] * l0, es0 = v->env_step[0] * l0;            \
    float e1 = v->env_start[1] * l1, es1 = v->env_step[1] * l1;            \
    float e2 = v->env_start[2] * l2, es2 = v->env_step[2] * l2;            \
    float e3 = v->env_start[3] * l3, es3 = v->env_step[3] * l3;            \
    float key = v->key_scale * 268435456.0f;                               \
    float k0 = l0 * key, k1 = l1 * key, k2 = l2 * key, k3 = l3 * key;      \
    float fb = v->fb_state, fbc = v->fb_coef * 268435456.0f;               \
    float out_gain = v->out_gain;                                          \
    float o0 = 0.0f, o1 = 0.0f, o2 = 0.0f, o3 = 0.0f;                       \
    uint32_t i;                                                            \
    (void)p;                                                               \
    (void)k0; (void)k1; (void)k2; (void)k3;                                \
    for (i = 0; i < frames; i++) {                                         \
        FM_STEP(SA, MA);                                                   \
        FM_STEP(SB, MB);                                                   \
        FM_STEP(SC, MC);                                                   \
        FM_STEP(SD, MD);                                                   \
        out[i] = m4_mac(out[i], FM_ACC_##CARS, out_gain);                  \
        p0 += i0; p1 += i1; p2 += i2; p3 += i3;                           \
        e0 += es0; e1 += es1; e2 += es2; e3 += es3;                         \
    }                                                                      \
    v->ph[0] = p0; v->ph[1] = p1; v->ph[2] = p2; v->ph[3] = p3;            \
    v->fb_state = fb;                                                      \
}
#else
#define FM_STEP(OP, M)                                                     \
    do {                                                                  \
        o##OP = fm_op(p##OP, FM_TERMS_##M, e##OP, l##OP);                  \
        if ((M) & 0x10) fb = o##OP;                                        \
    } while (0)

#define FM_ALG(IDX, CARS, SA, MA, SB, MB, SC, MC, SD, MD)                  \
ENGINE_RAMFUNC static void fm4_##IDX##_render(                            \
        void *state, float *restrict out, uint32_t frames,                \
        const float *p)                                                    \
{                                                                          \
    fm_voice_t *v = state;                                                 \
    uint32_t p0 = v->ph[0], p1 = v->ph[1], p2 = v->ph[2], p3 = v->ph[3];  \
    uint32_t i0 = v->inc[0], i1 = v->inc[1], i2 = v->inc[2], i3 = v->inc[3]; \
    float e0 = v->env_start[0], es0 = v->env_step[0];                      \
    float e1 = v->env_start[1], es1 = v->env_step[1];                      \
    float e2 = v->env_start[2], es2 = v->env_step[2];                      \
    float e3 = v->env_start[3], es3 = v->env_step[3];                      \
    float l0 = v->level[0], l1 = v->level[1];                              \
    float l2 = v->level[2], l3 = v->level[3];                              \
    float key = v->key_scale;                                              \
    float k0 = l0 * key, k1 = l1 * key, k2 = l2 * key, k3 = l3 * key;      \
    float fb = v->fb_state, fbc = v->fb_coef;                              \
    float out_gain = v->out_gain;                                          \
    float o0 = 0.0f, o1 = 0.0f, o2 = 0.0f, o3 = 0.0f;                       \
    uint32_t i;                                                            \
    (void)p;                                                               \
    (void)k0; (void)k1; (void)k2; (void)k3;                                \
    for (i = 0; i < frames; i++) {                                         \
        FM_STEP(SA, MA);                                                   \
        FM_STEP(SB, MB);                                                   \
        FM_STEP(SC, MC);                                                   \
        FM_STEP(SD, MD);                                                   \
        out[i] = m4_mac(out[i], FM_ACC_##CARS, out_gain);                  \
        p0 += i0; p1 += i1; p2 += i2; p3 += i3;                           \
        e0 += es0; e1 += es1; e2 += es2; e3 += es3;                         \
    }                                                                      \
    v->ph[0] = p0; v->ph[1] = p1; v->ph[2] = p2; v->ph[3] = p3;            \
    v->fb_state = fb;                                                      \
}
#endif

FM_ALGORITHM_LIST_X

#undef FM_ALG
#undef FM_ACC_0
#undef FM_ACC_1
#undef FM_ACC_2
#undef FM_ACC_3
#undef FM_ACC_4
#undef FM_ACC_5
#undef FM_ACC_6
#undef FM_ACC_7
#undef FM_ACC_8
#undef FM_ACC_9
#undef FM_ACC_10
#undef FM_ACC_11
#undef FM_ACC_12
#undef FM_ACC_13
#undef FM_ACC_14
#undef FM_ACC_15
#undef FM_TERMS_0x0
#undef FM_TERMS_0x1
#undef FM_TERMS_0x2
#undef FM_TERMS_0x3
#undef FM_TERMS_0x4
#undef FM_TERMS_0x5
#undef FM_TERMS_0x6
#undef FM_TERMS_0x7
#undef FM_TERMS_0x8
#undef FM_TERMS_0x9
#undef FM_TERMS_0xA
#undef FM_TERMS_0xB
#undef FM_TERMS_0xC
#undef FM_TERMS_0xD
#undef FM_TERMS_0xE
#undef FM_TERMS_0xF
#undef FM_TERMS_0x10
#undef FM_TERMS_0x14
#undef FM_STEP

static const engine_render_fn fm4_loops[FM_ALGORITHM_COUNT] = {
#define FM_ALG(IDX, CARS, SA, MA, SB, MB, SC, MC, SD, MD) fm4_##IDX##_render,
    FM_ALGORITHM_LIST_X
#undef FM_ALG
};

ENGINE_RAMFUNC static engine_render_fn fm_select(const void *state)
{
    const fm_voice_t *v = state;

    return fm4_loops[v->alg & 15u];
}

/* Direct render_block entry for the hosts and tests that call it without
 * going through select_render. */
ENGINE_RAMFUNC static void fm_block(void *state, float *restrict out,
                                    uint32_t frames, const float *p)
{
    fm_select(state)(state, out, frames, p);
}

static float fm_level(const void *state)
{
    const fm_voice_t *v = state;
    float best = 0.0f;
    float step = (float)ENGINE_BLOCK_FRAMES * v->inv_sr;
    const fm_track_cache_t *c = fm_valid_xc(v);
    int op;

    if (!c) return 0.0f;
    for (op = 0; op < 4; op++) {
        float e = fm_env_value(&c->tgt[op], &v->st[op], step);

        e = env_eval_invert(e, c->tgt[op].inv, 0);
        if (e > best) best = e;
    }
    return best;
}

/* One envelope is finished: after note-off the release time has run, or
 * the level has died; while held, only a decay that reached a zero
 * sustain frees it (the old ADSR reaped those straight away). */
ENGINE_INLINE int fm_env_finished(const fm_envraw_t *r, const fm_envst_t *st, float sr)
{
    if (st->rel) {
        if (st->lvl <= 1u) return 1;
        return (float)st->off_blk * (float)ENGINE_BLOCK_FRAMES >=
               (float)r->r_ms * 0.001f * sr;
    }
    if (r->s != 0u) return 0;
    return (uint32_t)st->t_blk * (uint32_t)ENGINE_BLOCK_FRAMES >=
           (uint32_t)(((float)(r->pre_ms + r->a_ms + r->d_ms)) *
                      (1.0f / 1000.0f) * sr);
}

static ENGINE_RAMFUNC_HI int fm_done(const void *state)
{
    const fm_voice_t *v = state;
    const fm_track_cache_t *c = fm_valid_xc(v);
    float sr = v->sr > 0.0f ? v->sr : 44100.0f;
    int op;

    if (!c) return v->xc ? 0 : 1;
    for (op = 0; op < 4; op++)
        if (!fm_env_finished(&c->tgt[op], &v->st[op], sr)) return 0;
    /* An engaged GLOBAL AMP envelope still in its release (or held) keeps
     * the voice: it is the voice-level envelope the note ends on. */
    if (c->tgt[FMENV_GLOBAL_AMP].on &&
        !fm_env_finished(&c->tgt[FMENV_GLOBAL_AMP],
                         &v->st[FMENV_GLOBAL_AMP], sr))
        return 0;
    return 1;
}

/* Combined per-voice block: prepare, leaf dispatch and done in one call,
 * replacing four indirect calls per voice per block in engine.c. */
static ENGINE_RAMFUNC int fm_render_voice(void *state, float *restrict out,
                                          uint32_t frames, const float *p,
                                          uint32_t epoch)
{
    fm_voice_t *v = state;

    fm_prepare_ep(state, frames, p, epoch);
    fm4_loops[v->alg & 15u](state, out, frames, p);
    return fm_done(state);
}

static void fm_set_param(float *p, int id, float value)
{
    if (id >= 0 && id < FM_PARAM_COUNT) p[id] = value;
}

void fm_bind_track_slot(float *params, float *params_target, int track)
{
    if (track < 0) track = 0;
    if (track >= ENGINE_MAX_TRACKS) track = ENGINE_MAX_TRACKS - 1;
    if (params) params[FM_ENV_SLOT] = (float)track;
    if (params_target) params_target[FM_ENV_SLOT] = (float)track;
}

/* Rebuild the per-track envelope cache.  Times are primed here (STRETCH
 * applied and clamped to their ranges) so the block evaluation only
 * converts ms to seconds. */
static void fm_track_prepare(void *state, const float *p,
                                float sample_rate)
{
    fm_track_cache_t *c = state;
    const fm_env_pack_t *x;
    int track, i;
    uint32_t rev;

    (void)sample_rate;
    track = (int)(p[FM_ENV_SLOT] + 0.5f);
    if (track < 0) track = 0;
    if (track >= ENGINE_MAX_TRACKS) track = ENGINE_MAX_TRACKS - 1;
    x = &fm_envx[track];
    rev = fm_envx_rev[track];

    if (c->magic == FM_CACHE_MAGIC && c->valid &&
        c->env_slot == (int8_t)track && c->env_rev == rev) {
        int env_same = 1;
        for (i = 0; i < 16; i++) {
            if (c->adsr_cache[i] != p[FM_ATTACK1 + i]) {
                env_same = 0;
                break;
            }
        }
        if (env_same) {
            for (i = 0; i < 4; i++) {
                if (c->detune_cache[i] != p[FM_DETUNE1 + i]) {
                    float d = p[FM_DETUNE1 + i];

                    c->detune_cache[i] = d;
                    c->detune_mul[i] = (d != 0.0f)
                        ? dsp_lut_exp2(d * (1.0f / 1200.0f)) : 1.0f;
                }
            }
            return;
        }
    }

    memset(c, 0, sizeof *c);
    c->magic = FM_CACHE_MAGIC;
    c->valid = 1u;
    c->env_slot = (int8_t)track;
    c->env_rev = rev;
    for (i = 0; i < 16; i++) c->adsr_cache[i] = p[FM_ATTACK1 + i];
    for (i = 0; i < 4; i++) {
        float d = p[FM_DETUNE1 + i];

        c->detune_cache[i] = d;
        c->detune_mul[i] = (d != 0.0f)
            ? dsp_lut_exp2(d * (1.0f / 1200.0f)) : 1.0f;
    }

    for (i = 0; i < FMENV_TARGETS; i++) {
        fm_envraw_t *r = &c->tgt[i];
        float k = (x->str[i] != 0)
            ? dsp_lut_exp2((float)x->str[i] * (1.0f / 50.0f)) : 1.0f;
        float pre = (float)x->pre_ms[i] * 0.001f;
        float a, d, sus, rel;
        int adr = fm_env_adr_index(i);
        int on = 1;

        if (i < 4) {
            a = p[fm_env_ids[i][0]];
            d = p[fm_env_ids[i][1]];
            sus = p[fm_env_ids[i][2]];
            rel = p[fm_env_ids[i][3]];
        } else {
            on = (x->a_ms[adr] > 0u || x->d_ms[adr] > 0u ||
                  x->sus[adr] > 0u) ? 1 : 0;
            a = (float)x->a_ms[adr] * 0.001f;
            d = (float)x->d_ms[adr] * 0.001f;
            sus = (float)x->sus[adr] * (1.0f / 255.0f);
            rel = (float)x->r_ms[adr] * 0.001f;
        }
        /* Stretch: the times only, clamped. */
        pre = dsp_clampf(pre * k, 0.0f, 0.5f);
        a = dsp_clampf(a * k, 0.001f, 4.0f);
        d = dsp_clampf(d * k, 0.001f, 8.0f);
        rel = dsp_clampf(rel * k, 0.001f, 8.0f);
        r->pre_ms = (uint16_t)(pre * 1000.0f + 0.5f);
        r->a_ms = (uint16_t)(a * 1000.0f + 0.5f);
        r->d_ms = (uint16_t)(d * 1000.0f + 0.5f);
        r->r_ms = (uint16_t)(rel * 1000.0f + 0.5f);
        {
            int sv = (int)(dsp_clampf(sus, 0.0f, 1.0f) * 255.0f + 0.5f);

            r->s = (uint8_t)sv;
        }
        r->sa = x->snap[i][0];
        r->sr = x->snap[i][1];
        r->inv = (x->inv & (uint16_t)(1u << (unsigned)i)) ? 1u : 0u;
        r->on = (uint8_t)on;
        /* The extension targets count when engaged: `on` tests the RAW
         * stored attack/sustain (the primed r->a_ms is clamped to >= 1 ms
         * and so was always non-zero). */
        if (r->pre_ms > 0u || r->sa != 0 || r->sr != 0 || x->str[i] != 0 ||
            r->inv || (i >= FMENV_OP1_PITCH && on))
            c->x_any = 1u;
        if (on && i >= FMENV_OP1_PITCH && i != FMENV_GLOBAL_AMP)
            c->pitch_any = 1u;
    }
    for (i = 0; i < 4; i++) {
        c->op_vel[i] = x->vel[i];
        if (c->op_vel[i] != 0u) c->x_any = 1u;
    }
}

const engine_vtable_t engine_fm = {
    "fm",
    (uint16_t)sizeof(fm_voice_t),
    (uint8_t)FM_PARAM_COUNT,
    fm_param_info,
    fm_voice_init,
    fm_prepare,
    fm_select,
    fm_note_on,
    fm_note_off,
    fm_block,
    fm_level,
    fm_done,
    fm_set_param,
    (uint16_t)sizeof(fm_track_cache_t),
    71,             /* board weight: the 4-op core + the envelope extension
                     * fully engaged (board benchmark convention) */
    NULL,
    fm_track_prepare,
    fm_prepare_ep,
    fm_render_voice,
    fm_retune,
    NULL,                       /* free_state: all state inline */
};
