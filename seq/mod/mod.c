#include "mod.h"
#include "rt/tempo.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>

#include "fastmath.h"
#include "rng.h"

#if defined(PLAY) && PLAY
#define MOD_RAMFUNC __attribute__((section(".ramfunc")))
#else
#define MOD_RAMFUNC
#endif

#if defined(__GNUC__) && !defined(__clang__)
#define MOD_COLD __attribute__((optimize("Os")))
#else
#define MOD_COLD
#endif

/* ------------------------------------------------------------- constants --- */

#define MOD_DT_EPS 1.0e-30f

static _Atomic uint32_t s_pend_bar;
static _Atomic uint32_t s_pend_step_mask;
static float s_pend_step_target[MOD_TRACKS];

/* Deferred note events (block-prep mode).  With deferral on, the audio ISR
 * only queues note on/off/all-off; the evaluator's context (block prep)
 * applies them in order when it next drains, so the run state has a single
 * owner.  Single producer (audio), single consumer (evaluator). */
#define MOD_EVQ_LEN 64u                     /* power of two */
enum { MOD_EV_ON = 0, MOD_EV_OFF = 1, MOD_EV_ALL_OFF = 2 };
static uint8_t s_evq[MOD_EVQ_LEN];
static _Atomic uint32_t s_evq_head, s_evq_tail;
static _Atomic uint32_t s_evq_dropped;
static _Atomic uint8_t s_defer;
static void note_on_apply(int track);
static void note_off_apply(int track);
static void all_off_apply(int track);

static int ev_defer(int kind, int track)
{
    uint32_t h, t;

    if (!atomic_load_explicit(&s_defer, memory_order_relaxed)) return 0;
    h = atomic_load_explicit(&s_evq_head, memory_order_relaxed);
    t = atomic_load_explicit(&s_evq_tail, memory_order_acquire);
    if (h - t >= MOD_EVQ_LEN) {
        atomic_fetch_add_explicit(&s_evq_dropped, 1u, memory_order_relaxed);
        return 1;
    }
    s_evq[h & (MOD_EVQ_LEN - 1u)] = (uint8_t)((kind << 4) | (track & 15));
    atomic_store_explicit(&s_evq_head, h + 1u, memory_order_release);
    return 1;
}

static void ev_drain(void)
{
    uint32_t t = atomic_load_explicit(&s_evq_tail, memory_order_relaxed);
    uint32_t h = atomic_load_explicit(&s_evq_head, memory_order_acquire);

    while (t != h) {
        uint8_t e = s_evq[t & (MOD_EVQ_LEN - 1u)];
        int track = e & 15;

        switch (e >> 4) {
        case MOD_EV_ON:  note_on_apply(track); break;
        case MOD_EV_OFF: note_off_apply(track); break;
        default:         all_off_apply(track); break;
        }
        t++;
    }
    atomic_store_explicit(&s_evq_tail, t, memory_order_release);
}

static void ev_clear(void)
{
    atomic_store_explicit(&s_evq_tail,
                          atomic_load_explicit(&s_evq_head,
                                               memory_order_acquire),
                          memory_order_release);
}

void mod_defer_events(int on)
{
    if (!on) ev_drain();            /* nothing queued is lost */
    atomic_store_explicit(&s_defer, on ? 1u : 0u, memory_order_release);
}

void mod_events_apply(void)
{
    ev_drain();
}

int mod_events_pending(void)
{
    return atomic_load_explicit(&s_evq_head, memory_order_acquire) !=
           atomic_load_explicit(&s_evq_tail, memory_order_relaxed);
}

uint32_t mod_events_dropped(void)
{
    return atomic_load_explicit(&s_evq_dropped, memory_order_relaxed);
}
#define MOD_FADE_MAX_MS ((float)MOD_LFO_FADE_MAX_MS)
#define MOD_SLEW_MAX_MS MOD_STEP_SMOOTH_MAX_MS
#define MOD_A_MIN_MS MOD_ENV_ATTACK_MIN_MS
#define MOD_A_MAX_MS MOD_ENV_ATTACK_MAX_MS
#define MOD_D_MIN_MS MOD_ENV_DECAY_MIN_MS
#define MOD_D_MAX_MS MOD_ENV_DECAY_MAX_MS
#define MOD_R_MIN_MS MOD_ENV_RELEASE_MIN_MS
#define MOD_R_MAX_MS MOD_ENV_RELEASE_MAX_MS
#define MOD_RATE_HZ_MIN MOD_LFO_RATE_MIN
#define MOD_RATE_HZ_MAX MOD_LFO_RATE_MAX
#define MOD_LFO_MAX 4

static const char *const s_src_names[MOD_SRC_COUNT] = {
    "L1", "L2", "L3", "L4", "E1", "E2", "STEP", "RAND"
};
static const char *const s_mix_names[MOD_DEST_MIX_COUNT] = {
    "VOLUME", "PAN", "SEND A", "SEND B"
};
static const char *const s_fx_names[MOD_DEST_FX_COUNT] = {
    "INSERT D/W", "INSERT P1", "INSERT P2", "DUCK THRS",
    "FLT CUT", "FLT RES"
};
static const float s_sync_beats[MOD_LFO_SYNC_COUNT] = {
    32.0f, 16.0f, 8.0f, 4.0f, 2.0f, 1.0f, 0.5f, 0.25f, 0.125f
};
static const char *const s_sync_names[MOD_LFO_SYNC_COUNT] = {
    "8 BAR", "4 BAR", "2 BAR", "1 BAR", "1/2", "1/4", "1/8", "1/16", "1/32"
};

/* ------------------------------------------------------------------ state -- */

typedef struct {
    float phase;        /* [0, 1) accumulator                              */
    uint32_t wrap;      /* phase wraps so far (RND/S&H history)            */
    uint32_t rng;       /* xorshift32 state for S&H and RND                */
    float sh;           /* value latched on the last wrap                  */
    float rnd_a;        /* value at the start of the current cycle         */
    float rnd_b;        /* value at the end of the current cycle           */
} mod_lfo_run_t;

typedef enum {
    MOD_ENV_IDLE = 0,
    MOD_ENV_ATTACK,
    MOD_ENV_DECAY,
    MOD_ENV_SUSTAIN,
    MOD_ENV_RELEASE
} mod_env_stage_t;

typedef struct {
    uint8_t stage;
    uint8_t pad;
    uint16_t held;      /* voices held on this track (LEGATO / AD LOOP)    */
    float t;            /* progress through the current stage, 0..1        */
    float level;        /* unipolar output 0..1                            */
    float rel_start;
} mod_env_run_t;

typedef struct {
    mod_pin_t pin[MOD_TRACKS][MOD_PINS_PER_TRACK];
    uint8_t npins[MOD_TRACKS];
    uint8_t pad[2];
    mod_lfo_cfg_t lfo[MOD_TRACKS][MOD_LFO_MAX];
    mod_env_cfg_t env[MOD_TRACKS][2];
    mod_step_cfg_t step[MOD_TRACKS];
    mod_rand_cfg_t rnd[MOD_TRACKS];
} mod_cfg_t;

typedef struct {
    mod_lfo_run_t lfo[MOD_LFO_MAX];             /* GLOBAL scope phases       */
    mod_lfo_run_t tlfo[MOD_TRACKS][MOD_LFO_MAX];/* TRACK scope phases        */
    float fade[MOD_TRACKS][MOD_LFO_MAX];
    mod_env_run_t env[MOD_TRACKS][2];
    float step_target[MOD_TRACKS];
    float step_y[MOD_TRACKS];
    float rand_target[MOD_TRACKS];
    float rand_y[MOD_TRACKS];
    uint32_t rand_count[MOD_TRACKS];
    uint32_t rand_rng[MOD_TRACKS];
    float src[MOD_TRACKS][MOD_SRC_COUNT];
} mod_run_t;

#if defined(__arm__)
#define MOD_SDRAM __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define MOD_SDRAM
#endif

static mod_cfg_t g_cfg MOD_SDRAM;
static mod_run_t g_run MOD_SDRAM;

#ifdef SIM_BUILD
/* Simulator test harness: the MOD configuration (pins, sources) for a
 * state snapshot.  Not built into the board image. */
const void *mod_sim_cfg(size_t *n)
{
    if (n) *n = sizeof g_cfg;
    return &g_cfg;
}
#endif

static float g_fs = 44100.0f;
static float g_fblk = 44100.0f / (float)MOD_BLOCK_FRAMES;
static float g_inv_fblk = (float)MOD_BLOCK_FRAMES / 44100.0f;
static float g_bpm = 120.0f;
static uint32_t g_seed = 1u;

/* Writer = control thread (command sink), reader = UI thread.  The audio
 * block only reads configuration and writes g_run. */
static _Atomic uint32_t g_view_seq;

/* ---------------------------------------------------------------- helpers -- */

static float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Flush denormals and any non-finite value: nothing but [-1, 1] leaves. */
static float flushf(float v)
{
    if (!isfinite(v)) return 0.0f;
    if (fabsf(v) < MOD_DT_EPS) return 0.0f;
    return v;
}

static float flush01(float v)
{
    if (!isfinite(v)) return 0.0f;
    if (fabsf(v) < MOD_DT_EPS) return 0.0f;
    return clampf(v, 0.0f, 1.0f);
}

static uint32_t xs32(uint32_t *s)
{
    uint32_t x = *s;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x ? x : 0x9E3779B9u;
    return *s;
}

/* 24-bit uniform in [-1, +1). */
static float xs_value(uint32_t *s)
{
    return (float)(xs32(s) >> 8) * (1.0f / 8388608.0f) - 1.0f;
}

static float hash01(uint32_t seed, uint32_t track, uint32_t n, uint32_t slot)
{
    return (float)seq_hash(seed, track, SEQ_R_MOD, n, 0u, slot) *
           (1.0f / 4294967296.0f);
}

static void cfg_wr_begin(void)
{
    atomic_fetch_add_explicit(&g_view_seq, 1u, memory_order_relaxed);
}

static void cfg_wr_end(void)
{
    atomic_fetch_add_explicit(&g_view_seq, 1u, memory_order_release);
}

static int track_ok(int track)
{
    return track >= 0 && track < MOD_TRACKS;
}

static int dest_valid(int dest)
{
    if (dest >= 0 && dest < ENGINE_MAX_PARAMS) return 1;
    if (dest >= (int)MOD_DEST_MIX_BASE &&
        dest < (int)MOD_DEST_MIX_BASE + MOD_DEST_MIX_COUNT) return 1;
    if (dest >= (int)MOD_DEST_FX_BASE &&
        dest < (int)MOD_DEST_FX_BASE + MOD_DEST_FX_COUNT) return 1;
    return 0;
}

MOD_COLD static int lfo_cfg_sanitize(mod_lfo_cfg_t *c)
{
    if (!c) return -1;
    if (c->shape >= MOD_LFO_SHAPE_COUNT) c->shape = MOD_LFO_TRI;
    if (c->rate_mode > MOD_RATE_HZ) c->rate_mode = MOD_RATE_SYNC;
    if (c->sync_div >= MOD_LFO_SYNC_COUNT) c->sync_div = 5;   /* 1/4      */
    if (c->retrig > MOD_RETRIG_BAR) c->retrig = MOD_RETRIG_FREE;
    if (c->scope > MOD_SCOPE_TRACK) c->scope = MOD_SCOPE_GLOBAL;
    if (c->pad != 0u) c->pad = 0;
    if (!isfinite(c->rate_hz)) c->rate_hz = 1.0f;
    c->rate_hz = clampf(c->rate_hz, MOD_RATE_HZ_MIN, MOD_RATE_HZ_MAX);
    if (!isfinite(c->phase_off)) c->phase_off = 0.0f;
    c->phase_off = clampf(c->phase_off, 0.0f, 1.0f);
    c->fade_ms = (uint16_t)(c->fade_ms > (uint16_t)MOD_FADE_MAX_MS
                                ? (uint16_t)MOD_FADE_MAX_MS : c->fade_ms);
    return 0;
}

MOD_COLD static int env_cfg_sanitize(mod_env_cfg_t *c)
{
    if (!c) return -1;
    if (!isfinite(c->a_ms)) c->a_ms = 10.0f;
    if (!isfinite(c->d_ms)) c->d_ms = 300.0f;
    if (!isfinite(c->s)) c->s = 0.7f;
    if (!isfinite(c->r_ms)) c->r_ms = 400.0f;
    c->a_ms = clampf(c->a_ms, MOD_A_MIN_MS, MOD_A_MAX_MS);
    c->d_ms = clampf(c->d_ms, MOD_D_MIN_MS, MOD_D_MAX_MS);
    c->s = clampf(c->s, 0.0f, 1.0f);
    c->r_ms = clampf(c->r_ms, MOD_R_MIN_MS, MOD_R_MAX_MS);
    if (c->shape >= MOD_ENV_LIN + 3u) c->shape = MOD_ENV_LIN;
    if (c->trig > MOD_TRIG_BAR) c->trig = MOD_TRIG_RETRIG;
    if (c->loop > MOD_ENV_LOOP_AD) c->loop = MOD_ENV_LOOP_OFF;
    c->pad = 0;
    return 0;
}

MOD_COLD static int step_cfg_sanitize(mod_step_cfg_t *c)
{
    if (!c) return -1;
    if (c->dir > MOD_STEP_TRI) c->dir = MOD_STEP_FWD;
    if (c->divider < 1u) c->divider = 1u;
    if (c->divider > 8u) c->divider = 8u;
    c->pad = 0;
    if (!isfinite(c->smooth_ms)) c->smooth_ms = 0.0f;
    c->smooth_ms = clampf(c->smooth_ms, 0.0f, MOD_SLEW_MAX_MS);
    return 0;
}

MOD_COLD static int rand_cfg_sanitize(mod_rand_cfg_t *c)
{
    if (!c) return -1;
    if (c->trig > 2u) c->trig = 0;
    if (c->seed_mode > MOD_RAND_LOCKED) c->seed_mode = MOD_RAND_LOCKED;
    c->pad = 0;
    if (!isfinite(c->slew_ms)) c->slew_ms = 0.0f;
    c->slew_ms = clampf(c->slew_ms, 0.0f, MOD_SLEW_MAX_MS);
    return 0;
}

MOD_COLD static int pin_sanitize(mod_pin_t *p)
{
    if (!p) return -1;
    if (p->src != MOD_SRC_NONE && p->src >= MOD_SRC_COUNT)
        p->src = MOD_SRC_NONE;
    if (!dest_valid(p->dest)) p->dest = (uint8_t)MOD_DEST_NONE;
    if (p->src == MOD_SRC_NONE || p->dest == MOD_DEST_NONE) {
        memset(p, 0, sizeof *p);
        p->src = MOD_SRC_NONE;
        p->dest = (uint8_t)MOD_DEST_NONE;
        return 0;
    }
    if (p->depth < -100) p->depth = -100;
    if (p->depth > 100) p->depth = 100;
    p->flags &= (uint8_t)(MOD_PIN_CURVE_MASK | MOD_PIN_POL_MASK |
                          MOD_PIN_MUTE_MASK);
    if ((p->flags & MOD_PIN_CURVE_MASK) > MOD_CURVE_CUB)
        p->flags &= (uint8_t)~MOD_PIN_CURVE_MASK;
    return 0;
}

MOD_COLD static uint8_t pins_count(const mod_pin_t *pin)
{
    uint8_t n = 0;
    int i;

    for (i = 0; i < MOD_PINS_PER_TRACK; i++)
        if (mod_pin_used(&pin[i])) n++;
    return n;
}

/* ------------------------------------------------------------------- LFOs -- */

MOD_COLD float mod_lfo_sync_beats(int index)
{
    if (index < 0 || index >= MOD_LFO_SYNC_COUNT) return 1.0f;
    return s_sync_beats[index];
}

MOD_COLD const char *mod_lfo_sync_name(int index)
{
    if (index < 0 || index >= MOD_LFO_SYNC_COUNT) return "?";
    return s_sync_names[index];
}

MOD_COLD int mod_lfo_sync_index_from_beats(float beats)
{
    int best = 0, i;
    float bestd = 1.0e30f;

    for (i = 0; i < MOD_LFO_SYNC_COUNT; i++) {
        float d = fabsf(s_sync_beats[i] - beats);

        if (d < bestd) {
            bestd = d;
            best = i;
        }
    }
    return best;
}

static float lfo_delta(const mod_lfo_cfg_t *c)
{
    if (c->rate_mode == MOD_RATE_SYNC) {
        float beats = s_sync_beats[c->sync_div];
        float d = g_bpm / (60.0f * beats * g_fblk);

        return clampf(d, 0.0f, 0.5f);
    }
    return clampf(c->rate_hz / g_fblk, 0.0f, 0.5f);
}

MOD_COLD static void lfo_run_seed(mod_lfo_run_t *r, uint32_t seed)
{
    memset(r, 0, sizeof *r);
    r->rng = seed ? seed : 0x1234567u;
    r->sh = xs_value(&r->rng);
    r->rnd_a = xs_value(&r->rng);
    r->rnd_b = xs_value(&r->rng);
}

static void lfo_advance(mod_lfo_run_t *r, const mod_lfo_cfg_t *c)
{
    r->phase += lfo_delta(c);
    if (r->phase >= 1.0f) {
        r->phase -= fast_floorf(r->phase);
        r->wrap++;
        r->sh = xs_value(&r->rng);
        r->rnd_a = r->rnd_b;
        r->rnd_b = xs_value(&r->rng);
    }
    if (!isfinite(r->phase) || r->phase < 0.0f || r->phase >= 1.0f)
        r->phase = 0.0f;
}

/* TRI starts at -1 and peaks at +1 half way; SAW rises; SQR is high in the
 * first half; S&H is latched on each wrap; RND interpolates between wraps
 * with the cubic smoothstep 3t^2 - 2t^3. */
static float lfo_shape_value(const mod_lfo_cfg_t *c, const mod_lfo_run_t *r)
{
    float th = r->phase + c->phase_off;

    th -= fast_floorf(th);
    switch (c->shape) {
    case MOD_LFO_TRI:
        return 1.0f - 4.0f * fabsf(th - 0.5f);
    case MOD_LFO_SAW:
        return 2.0f * th - 1.0f;
    case MOD_LFO_SQR:
        return th < 0.5f ? 1.0f : -1.0f;
    case MOD_LFO_SH:
        return r->sh;
    case MOD_LFO_RND: {
        float s = th * th * (3.0f - 2.0f * th);

        return r->rnd_a + (r->rnd_b - r->rnd_a) * s;
    }
    case MOD_LFO_SINE:
        /* TRI rounded off, in TRI's phase: -1 at 0, +1 at a half cycle, so
         * switching TRI <-> SINE never jumps the modulation. */
        return -fast_cosf(th * 6.28318531f);
    default:
        return 0.0f;
    }
}

/* -------------------------------------------------------------- envelopes -- */

static float env_shape(int shape, float t)
{
    t = clampf(t, 0.0f, 1.0f);
    switch (shape) {
    case MOD_ENV_EXP:
        return t * t;
    case MOD_ENV_LOG:
        return 1.0f - (1.0f - t) * (1.0f - t);
    default:
        return t;
    }
}

static float ms_blocks(float ms)
{
    float blocks = ms * 0.001f * g_fblk;

    return blocks < 1.0f ? 1.0f : blocks;
}

static void env_trigger(mod_env_run_t *r)
{
    r->stage = (uint8_t)MOD_ENV_ATTACK;
    r->t = 0.0f;
    r->level = 0.0f;
    r->rel_start = 0.0f;
}

static void env_advance(mod_env_run_t *r, const mod_env_cfg_t *c)
{
    float inc;

    switch (r->stage) {
    case MOD_ENV_ATTACK:
        inc = 1.0f / ms_blocks(c->a_ms);
        r->t += inc;
        if (r->t >= 1.0f) {
            r->t = 0.0f;
            r->level = 1.0f;
            r->stage = (uint8_t)MOD_ENV_DECAY;
        } else {
            r->level = env_shape(c->shape, r->t);
        }
        break;
    case MOD_ENV_DECAY: {
        float target = c->loop == MOD_ENV_LOOP_AD ? 0.0f : c->s;

        inc = 1.0f / ms_blocks(c->d_ms);
        r->t += inc;
        if (r->t >= 1.0f) {
            r->t = 0.0f;
            if (c->loop == MOD_ENV_LOOP_AD && r->held > 0u) {
                r->level = 0.0f;
                r->stage = (uint8_t)MOD_ENV_ATTACK;
            } else {
                r->level = target;
                r->stage = (uint8_t)MOD_ENV_SUSTAIN;
            }
        } else {
            r->level = target + (1.0f - target) *
                                    (1.0f - env_shape(c->shape, r->t));
        }
        break;
    }
    case MOD_ENV_SUSTAIN:
        r->level = c->s;
        break;
    case MOD_ENV_RELEASE:
        inc = 1.0f / ms_blocks(c->r_ms);
        r->t += inc;
        if (r->t >= 1.0f) {
            r->t = 0.0f;
            r->level = 0.0f;
            r->stage = (uint8_t)MOD_ENV_IDLE;
        } else {
            r->level = r->rel_start * (1.0f - env_shape(c->shape, r->t));
        }
        break;
    default:
        r->level = 0.0f;
        break;
    }
    r->level = flush01(r->level);
    if (!isfinite(r->t)) r->t = 0.0f;
}

/* ---------------------------------------------------------------- STEP/RAND */

static float step_map(int dir, float p)
{
    p = clampf(p, 0.0f, 1.0f);
    switch (dir) {
    case MOD_STEP_REV:
        return 1.0f - p;
    case MOD_STEP_TRI:
        return 1.0f - fabsf(2.0f * p - 1.0f);
    default:
        return p;
    }
}

static void rand_trigger(int track)
{
    const mod_rand_cfg_t *c = &g_cfg.rnd[track];
    uint32_t n = g_run.rand_count[track]++;

    if (c->seed_mode == MOD_RAND_LOCKED)
        g_run.rand_target[track] = hash01(g_seed, (uint32_t)track, n, 23u) *
                                   2.0f - 1.0f;
    else
        g_run.rand_target[track] = xs_value(&g_run.rand_rng[track]);
    g_run.rand_target[track] = flushf(g_run.rand_target[track]);
}

/* One-pole smoothing: k = dt / (tau + dt), dt = 1 / f_blk.  tau = 0 -> k = 1,
 * so 0 ms is a hard step. */
static float smooth_coeff(float ms)
{
    float tau = ms * 0.001f;
    float dt;

    if (tau <= 0.0f) return 1.0f;
    dt = g_inv_fblk;
    return dt / (tau + dt);
}

/* -------------------------------------------------------------- lifecycle -- */

MOD_COLD void mod_defaults(void)
{
    int t, i;

    memset(&g_cfg, 0, sizeof g_cfg);
    for (t = 0; t < MOD_TRACKS; t++) {
        for (i = 0; i < MOD_PINS_PER_TRACK; i++) {
            g_cfg.pin[t][i].src = (uint8_t)MOD_SRC_NONE;
            g_cfg.pin[t][i].dest = (uint8_t)MOD_DEST_NONE;
        }
        for (i = 0; i < 2; i++) {
            mod_env_cfg_t *e = &g_cfg.env[t][i];

            e->a_ms = 10.0f;
            e->d_ms = 300.0f;
            e->s = 0.7f;
            e->r_ms = 400.0f;
            e->shape = (uint8_t)MOD_ENV_LIN;
            e->trig = (uint8_t)MOD_TRIG_RETRIG;
            e->loop = MOD_ENV_LOOP_OFF;
        }
        g_cfg.step[t].dir = (uint8_t)MOD_STEP_FWD;
        g_cfg.step[t].divider = 1u;
        g_cfg.step[t].smooth_ms = 0.0f;
        g_cfg.rnd[t].trig = 0u;                     /* STEP                 */
        g_cfg.rnd[t].seed_mode = (uint8_t)MOD_RAND_LOCKED;
        g_cfg.rnd[t].slew_ms = 0.0f;
        for (i = 0; i < MOD_LFO_MAX; i++) {
            mod_lfo_cfg_t *c = &g_cfg.lfo[t][i];

            c->shape = (uint8_t)(i % MOD_LFO_SHAPE_COUNT);
            c->rate_mode = (uint8_t)MOD_RATE_HZ;
            c->sync_div = (uint8_t)MOD_LFO_BOOT_SYNC_DIV;   /* 1/4          */
            c->retrig = (uint8_t)MOD_RETRIG_FREE;
            c->scope = (uint8_t)MOD_SCOPE_TRACK;
            c->fade_ms = 0u;
            c->rate_hz = mod_lfo_boot_rate_hz(i);
            c->phase_off = 0.0f;
        }
    }
}

MOD_COLD static void run_reset(void)
{
    int t, i;

    memset(&g_run, 0, sizeof g_run);
    for (i = 0; i < MOD_LFO_MAX; i++)
        lfo_run_seed(&g_run.lfo[i], g_seed + (uint32_t)i * 0x9E3779B9u);
    for (t = 0; t < MOD_TRACKS; t++) {
        for (i = 0; i < MOD_LFO_MAX; i++) {
            lfo_run_seed(&g_run.tlfo[t][i],
                         g_seed + (uint32_t)(t * 4 + i) * 0x85EBCA6Bu);
            g_run.fade[t][i] = 1.0f;
        }
        g_run.rand_rng[t] = g_seed ^ (0x6C8E9CF5u * (uint32_t)(t + 1));
        if (g_run.rand_rng[t] == 0u) g_run.rand_rng[t] = 0x2545F491u;
        for (i = 0; i < 2; i++) {
            g_run.env[t][i].stage = (uint8_t)MOD_ENV_IDLE;
            g_run.env[t][i].held = 0u;
        }
    }
}

MOD_COLD void mod_init(float sample_rate, uint32_t seed)
{
    g_seed = seed;
    mod_set_sample_rate(sample_rate);
    g_bpm = 120.0f;
    cfg_wr_begin();
    mod_defaults();
    cfg_wr_end();
    atomic_store_explicit(&s_pend_bar, 0u, memory_order_relaxed);
    atomic_store_explicit(&s_pend_step_mask, 0u, memory_order_relaxed);
    ev_clear();
    run_reset();
}

MOD_COLD void mod_reset_runtime(void)
{
    atomic_store_explicit(&s_pend_bar, 0u, memory_order_relaxed);
    atomic_store_explicit(&s_pend_step_mask, 0u, memory_order_relaxed);
    ev_clear();
    run_reset();
}

MOD_COLD void mod_set_bpm(float bpm)
{
    if (!isfinite(bpm)) return;
    g_bpm = moth_tempo_clamp(bpm);
}

MOD_COLD void mod_set_sample_rate(float sample_rate)
{
    if (!isfinite(sample_rate) || sample_rate < 8000.0f) sample_rate = 44100.0f;
    if (sample_rate > 192000.0f) sample_rate = 192000.0f;
    g_fs = sample_rate;
    g_fblk = sample_rate / (float)MOD_BLOCK_FRAMES;
    g_inv_fblk = (float)MOD_BLOCK_FRAMES / sample_rate;
}

float mod_block_rate(void)
{
    return g_fblk;
}

/* ----------------------------------------------------------------- events -- */

void mod_note_on(int track)
{
    if (!track_ok(track)) return;
    if (ev_defer(MOD_EV_ON, track)) return;
    note_on_apply(track);
}

void mod_note_off(int track)
{
    if (!track_ok(track)) return;
    if (ev_defer(MOD_EV_OFF, track)) return;
    note_off_apply(track);
}

void mod_track_all_notes_off(int track)
{
    if (!track_ok(track)) return;
    if (ev_defer(MOD_EV_ALL_OFF, track)) return;
    all_off_apply(track);
}

static void note_on_apply(int track)
{
    int i;

    for (i = 0; i < MOD_LFO_MAX; i++) {
        const mod_lfo_cfg_t *c = &g_cfg.lfo[track][i];

        if (c->fade_ms > 0u) g_run.fade[track][i] = 0.0f;
        if (c->retrig == MOD_RETRIG_NOTE) {
            if (c->scope == MOD_SCOPE_GLOBAL)
                g_run.lfo[i].phase = 0.0f;
            else
                g_run.tlfo[track][i].phase = 0.0f;
        }
    }
    for (i = 0; i < 2; i++) {
        mod_env_cfg_t *c = &g_cfg.env[track][i];
        mod_env_run_t *r = &g_run.env[track][i];

        if (c->trig == MOD_TRIG_RETRIG ||
            (c->trig == MOD_TRIG_LEGATO && r->held == 0u))
            env_trigger(r);
        if (r->held < 0xFFFFu) r->held++;
    }
    if (g_cfg.rnd[track].trig == 1u) rand_trigger(track);
}

static void note_off_apply(int track)
{
    int i;

    for (i = 0; i < 2; i++) {
        mod_env_run_t *r = &g_run.env[track][i];

        if (r->held > 0u) r->held--;
        if (r->held == 0u &&
            r->stage != (uint8_t)MOD_ENV_IDLE &&
            r->stage != (uint8_t)MOD_ENV_RELEASE) {
            r->stage = (uint8_t)MOD_ENV_RELEASE;
            r->t = 0.0f;
            r->rel_start = r->level;
        }
    }
}

static void all_off_apply(int track)
{
    int i;

    for (i = 0; i < 2; i++) {
        mod_env_run_t *r = &g_run.env[track][i];

        r->held = 0u;
        if (r->stage != (uint8_t)MOD_ENV_IDLE &&
            r->stage != (uint8_t)MOD_ENV_RELEASE) {
            r->stage = (uint8_t)MOD_ENV_RELEASE;
            r->t = 0.0f;
            r->rel_start = r->level;
        }
    }
}

MOD_COLD static const mod_lfo_cfg_t *global_lfo_cfg(int lfo)
{
    int t;

    for (t = 0; t < MOD_TRACKS; t++) {
        if (g_cfg.lfo[t][lfo].scope == MOD_SCOPE_GLOBAL)
            return &g_cfg.lfo[t][lfo];
    }
    return &g_cfg.lfo[0][lfo];
}

MOD_COLD __attribute__((noinline)) static void mod_bar_apply(void)
{
    int t, i;

    for (i = 0; i < MOD_LFO_MAX; i++) {
        const mod_lfo_cfg_t *c = global_lfo_cfg(i);

        if (c->scope == MOD_SCOPE_GLOBAL && c->retrig == MOD_RETRIG_BAR)
            g_run.lfo[i].phase = 0.0f;
    }
    for (t = 0; t < MOD_TRACKS; t++) {
        for (i = 0; i < MOD_LFO_MAX; i++) {
            const mod_lfo_cfg_t *c = &g_cfg.lfo[t][i];

            if (c->scope == MOD_SCOPE_TRACK && c->retrig == MOD_RETRIG_BAR)
                g_run.tlfo[t][i].phase = 0.0f;
        }
        for (i = 0; i < 2; i++)
            if (g_cfg.env[t][i].trig == MOD_TRIG_BAR)
                env_trigger(&g_run.env[t][i]);
        if (g_cfg.rnd[t].trig == 2u) rand_trigger(t);
    }
}

void mod_bar(void)
{
    atomic_store_explicit(&s_pend_bar, 1u, memory_order_release);
}

void mod_step(int track, int step_idx, int steps)
{
    const mod_step_cfg_t *c;
    int ndiv, q;
    float p;

    int div;

    if (!track_ok(track)) return;
    c = &g_cfg.step[track];
    /* A caller may reach a step before mod_init() (the lane-player tests
     * bind seq_stepseq directly); a zero divider must not divide by zero. */
    div = (int)c->divider;
    if (div < 1) div = 1;
    ndiv = steps / div;
    if (steps % div) ndiv++;
    if (ndiv < 1) ndiv = 1;
    q = step_idx / div;
    if (q < 0) q = 0;
    p = ndiv <= 1 ? 0.0f : (float)q / (float)(ndiv - 1);
    p = clampf(p, 0.0f, 1.0f);
    s_pend_step_target[track] = step_map(c->dir, p);
    atomic_fetch_or_explicit(&s_pend_step_mask, 1u << (unsigned)track,
                             memory_order_release);
}

static void mod_drain_pending(void)
{
    uint32_t sm;

    ev_drain();

    if (atomic_load_explicit(&s_pend_bar, memory_order_relaxed) &&
        atomic_exchange_explicit(&s_pend_bar, 0u, memory_order_acquire))
        mod_bar_apply();
    if (atomic_load_explicit(&s_pend_step_mask, memory_order_relaxed)) {
        sm = atomic_load_explicit(&s_pend_step_mask, memory_order_acquire);
        if (sm) {
            float vals[MOD_TRACKS];
            int t;

            for (t = 0; t < MOD_TRACKS; t++) {
                if (sm & (1u << (unsigned)t)) vals[t] = s_pend_step_target[t];
            }
            (void)atomic_fetch_and_explicit(&s_pend_step_mask, ~sm,
                                            memory_order_acq_rel);
            for (t = 0; t < MOD_TRACKS; t++) {
                if (!(sm & (1u << (unsigned)t))) continue;
                g_run.step_target[t] = vals[t];
                if (g_cfg.rnd[t].trig == 0u) rand_trigger(t);
            }
        }
    }
}

void mod_block(void)
{
    int i;

    mod_drain_pending();
    for (i = 0; i < MOD_LFO_MAX; i++)
        lfo_advance(&g_run.lfo[i], global_lfo_cfg(i));
}

/* -------------------------------------------------------------- evaluation -- */

static float pin_curve(float u, int curve)
{
    u = clampf(u, -1.0f, 1.0f);
    switch (curve) {
    case MOD_CURVE_SQR:
        return u < 0.0f ? -u * u : u * u;
    case MOD_CURVE_CUB:
        return u * u * u;
    default:
        return u;
    }
}

void mod_eval_track(int track, float out[MOD_DEST_COUNT])
{
    float src[MOD_SRC_COUNT];
    int i, d;

    if (!out) return;
    for (d = 0; d < (int)MOD_DEST_COUNT; d++) out[d] = 0.0f;
    if (!track_ok(track)) return;
    mod_drain_pending();

    /* Per-track sources advance once per block. */
    for (i = 0; i < MOD_LFO_MAX; i++) {
        const mod_lfo_cfg_t *c = &g_cfg.lfo[track][i];
        float fade = g_run.fade[track][i];

        if (c->fade_ms > 0u && fade < 1.0f) {
            fade += 1.0f / ms_blocks((float)c->fade_ms);
            if (fade > 1.0f) fade = 1.0f;
            g_run.fade[track][i] = fade;
        } else if (c->fade_ms == 0u) {
            fade = 1.0f;
            g_run.fade[track][i] = 1.0f;
        }
        if (c->scope == MOD_SCOPE_TRACK)
            lfo_advance(&g_run.tlfo[track][i], c);
    }
    for (i = 0; i < MOD_LFO_MAX; i++) {
        const mod_lfo_cfg_t *c = &g_cfg.lfo[track][i];
        const mod_lfo_run_t *r = c->scope == MOD_SCOPE_TRACK
                                     ? &g_run.tlfo[track][i]
                                     : &g_run.lfo[i];

        src[i] = flushf(lfo_shape_value(c, r) * g_run.fade[track][i]);
    }
    for (i = 0; i < 2; i++) {
        mod_env_run_t *r = &g_run.env[track][i];

        env_advance(r, &g_cfg.env[track][i]);
        src[MOD_SRC_E1 + i] = flushf(2.0f * r->level - 1.0f);
    }

    {
        float k = smooth_coeff(g_cfg.step[track].smooth_ms);

        g_run.step_y[track] += (g_run.step_target[track] -
                                g_run.step_y[track]) * k;
        g_run.step_y[track] = flush01(g_run.step_y[track]);
        src[MOD_SRC_STEP] = flushf(2.0f * g_run.step_y[track] - 1.0f);
    }
    {
        float k = smooth_coeff(g_cfg.rnd[track].slew_ms);

        g_run.rand_y[track] += (g_run.rand_target[track] -
                                g_run.rand_y[track]) * k;
        g_run.rand_y[track] = flushf(g_run.rand_y[track]);
        src[MOD_SRC_RAND] = g_run.rand_y[track];
    }
    for (i = 0; i < MOD_SRC_COUNT; i++)
        g_run.src[track][i] = src[i];

    /* Sum every active pin that targets a valid destination id. */
    for (i = 0; i < MOD_PINS_PER_TRACK; i++) {
        const mod_pin_t *p = &g_cfg.pin[track][i];
        float u, c;

        if (!mod_pin_used(p) || mod_pin_muted(p)) continue;
        if (p->src >= MOD_SRC_COUNT) continue;
        if (!dest_valid(p->dest)) continue;
        u = src[p->src];
        if (mod_pin_polarity(p) == MOD_POL_UNI) u = 0.5f * (u + 1.0f);
        c = pin_curve(u, mod_pin_curve(p));
        out[p->dest] += c * ((float)p->depth * (1.0f / 100.0f));
    }
    for (d = 0; d < (int)MOD_DEST_COUNT; d++)
        out[d] = flushf(clampf(out[d], -1.0f, 1.0f));
}

MOD_COLD float mod_source(int track, int src)
{
    if (!track_ok(track) || src < 0 || src >= MOD_SRC_COUNT) return 0.0f;
    return g_run.src[track][src];
}

/* ----------------------------------------------------------- destinations -- */

MOD_COLD const char *mod_src_name(int src)
{
    if (src == (int)MOD_SRC_NONE) return "none";
    if (src < 0 || src >= MOD_SRC_COUNT) return "?";
    return s_src_names[src];
}

static const engine_vtable_t *mod_engine(int type)
{
    if (type < 0 || type >= engine_type_count()) return NULL;
    return engine_type(type);
}

/* Destinations are the engine's continuous parameters only.  A discrete
 * selector cannot take a normalised offset (it would wobble between enum
 * values every block), so it is excluded here once and every caller -
 * labels, counts, index lookup, pin activation and the UI - agrees. */
MOD_COLD static int mod_nparams(int type)
{
    const engine_vtable_t *vt = mod_engine(type);
    int i, n = 0;

    if (!vt) return 0;
    for (i = 0; i < (int)vt->param_count && i < ENGINE_MAX_PARAMS; i++)
        if (vt->param_info[i].kind != ENGINE_PARAM_DISCRETE) n++;
    return n;
}

/* Continuous index -> the engine table index (or -1). */
MOD_COLD static int mod_param_at(int type, int index)
{
    const engine_vtable_t *vt = mod_engine(type);
    int i;

    if (!vt || index < 0) return -1;
    for (i = 0; i < (int)vt->param_count && i < ENGINE_MAX_PARAMS; i++) {
        if (vt->param_info[i].kind == ENGINE_PARAM_DISCRETE) continue;
        if (index-- == 0) return i;
    }
    return -1;
}

MOD_COLD int mod_dest_count(int type)
{
    return mod_nparams(type) + MOD_DEST_MIX_COUNT + MOD_DEST_FX_COUNT;
}

MOD_COLD int mod_dest_id(int type, int index)
{
    const engine_vtable_t *vt = mod_engine(type);
    int n, pi;

    if (!vt || index < 0) return (int)MOD_DEST_NONE;
    n = mod_nparams(type);
    if (index < n) {
        pi = mod_param_at(type, index);
        return pi >= 0 ? (int)vt->param_info[pi].id : (int)MOD_DEST_NONE;
    }
    index -= n;
    if (index < MOD_DEST_MIX_COUNT)
        return (int)MOD_DEST_MIX_BASE + index;
    index -= MOD_DEST_MIX_COUNT;
    if (index < MOD_DEST_FX_COUNT)
        return (int)MOD_DEST_FX_BASE + index;
    return (int)MOD_DEST_NONE;
}

MOD_COLD const char *mod_dest_name(int type, int index)
{
    const engine_vtable_t *vt = mod_engine(type);
    int n, pi;

    if (!vt || index < 0) return "?";
    n = mod_nparams(type);
    if (index < n) {
        const engine_param_info_t *info;

        pi = mod_param_at(type, index);
        if (pi < 0) return "?";
        info = &vt->param_info[pi];
        return info->name ? info->name : "?";
    }
    index -= n;
    if (index < MOD_DEST_MIX_COUNT) return s_mix_names[index];
    index -= MOD_DEST_MIX_COUNT;
    if (index < MOD_DEST_FX_COUNT) return s_fx_names[index];
    return "?";
}

MOD_COLD int mod_dest_kind(int type, int index)
{
    int n = mod_nparams(type);

    if (index < 0) return -1;
    if (index < n) return MOD_DEST_KIND_ENGINE;
    if (index < n + MOD_DEST_MIX_COUNT) return MOD_DEST_KIND_MIX;
    if (index < n + MOD_DEST_MIX_COUNT + MOD_DEST_FX_COUNT)
        return MOD_DEST_KIND_FX;
    return -1;
}

MOD_COLD int mod_dest_kind_first(int type, int kind)
{
    int n = mod_nparams(type);

    switch (kind) {
    case MOD_DEST_KIND_ENGINE:
        return n > 0 ? 0 : -1;
    case MOD_DEST_KIND_MIX:
        return n;
    case MOD_DEST_KIND_FX:
        return n + MOD_DEST_MIX_COUNT;
    default:
        return -1;
    }
}

/* engine destination id -> continuous index, one table per engine type, built
 * on first use.  mod_pin_active() asks once per pin per audio block (256 times
 * on a full matrix); the loop it replaced cost more than the rest of the MOD
 * pass on the board (BUG_HUNT P7).  The engine parameter tables never change,
 * and a racing builder writes the same values, so no lock is needed. */
#define MOD_IDX_TYPES 16
static int8_t s_didx[MOD_IDX_TYPES][ENGINE_MAX_PARAMS];
static volatile uint8_t s_didx_ready[MOD_IDX_TYPES];

MOD_COLD static void didx_build(int type, const engine_vtable_t *vt)
{
    int i, k = 0;

    for (i = 0; i < ENGINE_MAX_PARAMS; i++) s_didx[type][i] = -1;
    for (i = 0; i < (int)vt->param_count && i < ENGINE_MAX_PARAMS; i++) {
        int id = (int)vt->param_info[i].id;

        if (vt->param_info[i].kind == ENGINE_PARAM_DISCRETE) continue;
        if (id >= 0 && id < ENGINE_MAX_PARAMS && s_didx[type][id] < 0)
            s_didx[type][id] = (int8_t)k;
        k++;
    }
    s_didx_ready[type] = 1u;
}

MOD_COLD int mod_dest_index(int type, int dest_id)
{
    const engine_vtable_t *vt = mod_engine(type);
    int n;

    if (!vt || dest_id < 0 || dest_id >= (int)MOD_DEST_COUNT) return -1;
    if (dest_id < ENGINE_MAX_PARAMS) {
        if (type < MOD_IDX_TYPES) {
            if (!s_didx_ready[type]) didx_build(type, vt);
            return s_didx[type][dest_id];
        }
        {
            int i, k = 0;

            for (i = 0; i < (int)vt->param_count && i < ENGINE_MAX_PARAMS; i++) {
                if (vt->param_info[i].kind == ENGINE_PARAM_DISCRETE) continue;
                if ((int)vt->param_info[i].id == dest_id) return k;
                k++;
            }
            return -1;
        }
    }
    n = mod_nparams(type);
    if (dest_id >= (int)MOD_DEST_MIX_BASE &&
        dest_id < (int)MOD_DEST_MIX_BASE + MOD_DEST_MIX_COUNT)
        return n + (dest_id - (int)MOD_DEST_MIX_BASE);
    if (dest_id >= (int)MOD_DEST_FX_BASE &&
        dest_id < (int)MOD_DEST_FX_BASE + MOD_DEST_FX_COUNT)
        return n + MOD_DEST_MIX_COUNT + (dest_id - (int)MOD_DEST_FX_BASE);
    return -1;
}

/* ------------------------------------------------------------------- pins -- */

int mod_pin_active(int track, int engine_type, int slot)
{
    const mod_pin_t *p;

    if (!track_ok(track) || slot < 0 || slot >= MOD_PINS_PER_TRACK) return 0;
    p = &g_cfg.pin[track][slot];
    if (!mod_pin_used(p) || mod_pin_muted(p)) return 0;
    if (!dest_valid(p->dest)) return 0;
    if (p->dest < ENGINE_MAX_PARAMS)
        return mod_dest_index(engine_type, (int)p->dest) >= 0;
    return 1;
}

MOD_RAMFUNC uint16_t mod_active_track_mask(void)
{
    uint16_t mask = 0u;
    int t;

    for (t = 0; t < MOD_TRACKS; t++) {
        if (g_cfg.npins[t] > 0u) mask |= (uint16_t)(1u << t);
    }
    return mask;
}

MOD_COLD static int pin_take_slot(int track, int slot)
{
    int i;

    if (slot >= 0 && slot < MOD_PINS_PER_TRACK) return slot;
    if (slot != 0x7F && slot != 0xFF) return -1;
    if (g_cfg.npins[track] >= MOD_PINS_PER_TRACK) {
        for (i = 0; i < MOD_PINS_PER_TRACK; i++)
            if (!mod_pin_used(&g_cfg.pin[track][i])) return i;
        return (int)MOD_SLOTS_FULL;
    }
    for (i = 0; i < MOD_PINS_PER_TRACK; i++)
        if (!mod_pin_used(&g_cfg.pin[track][i])) return i;
    return (int)MOD_SLOTS_FULL;
}

MOD_COLD int mod_pin_set(int track, int slot, int src, int dest, int depth)
{
    mod_pin_t p;
    int at, rc = MOD_OK;

    if (!track_ok(track)) return MOD_ERR;
    if (src != (int)MOD_SRC_NONE && (src < 0 || src >= MOD_SRC_COUNT))
        return MOD_ERR;
    if (!dest_valid(dest)) return MOD_ERR;
    memset(&p, 0, sizeof p);
    p.src = (uint8_t)src;
    p.dest = (uint8_t)dest;
    p.depth = (int8_t)(depth < -100 ? -100 : depth > 100 ? 100 : depth);
    if (src == (int)MOD_SRC_NONE || dest == (int)MOD_DEST_NONE)
        return mod_pin_clear(track, slot);
    at = pin_take_slot(track, slot);
    if (at == (int)MOD_SLOTS_FULL) return MOD_SLOTS_FULL;
    if (at < 0) return MOD_ERR;
    cfg_wr_begin();
    if (!mod_pin_used(&g_cfg.pin[track][at]))
        g_cfg.npins[track]++;
    g_cfg.pin[track][at] = p;
    cfg_wr_end();
    return rc;
}

MOD_COLD int mod_pins_copy(int track, mod_pin_t out[MOD_PINS_PER_TRACK])
{
    if (!track_ok(track) || !out) return MOD_ERR;
    memcpy(out, g_cfg.pin[track], sizeof g_cfg.pin[track]);
    return MOD_OK;
}

MOD_COLD int mod_pins_restore(int track, const mod_pin_t in[MOD_PINS_PER_TRACK])
{
    int i;

    if (!track_ok(track) || !in) return MOD_ERR;
    cfg_wr_begin();
    for (i = 0; i < MOD_PINS_PER_TRACK; i++) {
        g_cfg.pin[track][i] = in[i];
        pin_sanitize(&g_cfg.pin[track][i]);
    }
    g_cfg.npins[track] = pins_count(g_cfg.pin[track]);
    cfg_wr_end();
    return MOD_OK;
}

MOD_COLD int mod_pin_clear(int track, int slot)
{
    if (!track_ok(track) || slot < 0 || slot >= MOD_PINS_PER_TRACK)
        return MOD_ERR;
    cfg_wr_begin();
    if (mod_pin_used(&g_cfg.pin[track][slot]) && g_cfg.npins[track] > 0u)
        g_cfg.npins[track]--;
    memset(&g_cfg.pin[track][slot], 0, sizeof g_cfg.pin[track][slot]);
    g_cfg.pin[track][slot].src = (uint8_t)MOD_SRC_NONE;
    g_cfg.pin[track][slot].dest = (uint8_t)MOD_DEST_NONE;
    cfg_wr_end();
    return MOD_OK;
}

/* ---------------------------------------------------------- config setters -- */

MOD_COLD int mod_lfo_cfg_set(int track, int lfo, const mod_lfo_cfg_t *cfg)
{
    if (!cfg || !track_ok(track) || lfo < 0 || lfo >= MOD_LFO_MAX)
        return MOD_ERR;
    cfg_wr_begin();
    g_cfg.lfo[track][lfo] = *cfg;
    lfo_cfg_sanitize(&g_cfg.lfo[track][lfo]);
    if (g_cfg.lfo[track][lfo].scope == MOD_SCOPE_GLOBAL) {
        const mod_lfo_cfg_t *g = &g_cfg.lfo[track][lfo];
        int t;

        /* Shared global-LFO clock settings apply to all tracks currently
         * subscribed to GLOBAL scope on this LFO without disturbing TRACK-
         * scoped LFOs on other tracks. */
        for (t = 0; t < MOD_TRACKS; t++) {
            if (t == track || g_cfg.lfo[t][lfo].scope != MOD_SCOPE_GLOBAL)
                continue;
            g_cfg.lfo[t][lfo].rate_mode = g->rate_mode;
            g_cfg.lfo[t][lfo].sync_div = g->sync_div;
            g_cfg.lfo[t][lfo].rate_hz = g->rate_hz;
            g_cfg.lfo[t][lfo].retrig = g->retrig;
        }
    }
    cfg_wr_end();
    return MOD_OK;
}

MOD_COLD int mod_env_cfg_set(int track, int env, const mod_env_cfg_t *cfg)
{
    if (!cfg || !track_ok(track) || env < 0 || env > 1) return MOD_ERR;
    cfg_wr_begin();
    g_cfg.env[track][env] = *cfg;
    env_cfg_sanitize(&g_cfg.env[track][env]);
    cfg_wr_end();
    return MOD_OK;
}

MOD_COLD int mod_step_cfg_set(int track, const mod_step_cfg_t *cfg)
{
    if (!cfg || !track_ok(track)) return MOD_ERR;
    cfg_wr_begin();
    g_cfg.step[track] = *cfg;
    step_cfg_sanitize(&g_cfg.step[track]);
    cfg_wr_end();
    return MOD_OK;
}

MOD_COLD int mod_rand_cfg_set(int track, const mod_rand_cfg_t *cfg)
{
    if (!cfg || !track_ok(track)) return MOD_ERR;
    cfg_wr_begin();
    g_cfg.rnd[track] = *cfg;
    rand_cfg_sanitize(&g_cfg.rnd[track]);
    cfg_wr_end();
    return MOD_OK;
}

/* ----------------------------------------------------------- command sink -- */

MOD_COLD static int mod_cmd_pin(int track, int kind, int index, int a, int b,
                       float value)
{
    mod_pin_t *p;
    int at = index;

    if (!track_ok(track)) return MOD_ERR;
    if (kind == MOD_CMD_PIN_SET) {
        float dep = isfinite(value) ? value : 0.0f;

        if (a != (int)MOD_SRC_NONE && (a < 0 || a >= MOD_SRC_COUNT))
            return MOD_ERR;
        if (!dest_valid(b)) return MOD_ERR;
        return mod_pin_set(track, index, a, b, (int)dep);
    }
    if (index == 0x7F || index == 0xFF) {
        int i;

        at = -1;
        for (i = 0; i < MOD_PINS_PER_TRACK; i++) {
            if (mod_pin_used(&g_cfg.pin[track][i])) {
                at = i;
                break;
            }
        }
        if (at < 0) return MOD_ERR;
    }
    if (at < 0 || at >= MOD_PINS_PER_TRACK) return MOD_ERR;
    p = &g_cfg.pin[track][at];
    if (!mod_pin_used(p)) return MOD_ERR;
    cfg_wr_begin();
    switch (kind) {
    case MOD_CMD_PIN_CLEAR:
        if (g_cfg.npins[track] > 0u) g_cfg.npins[track]--;
        memset(p, 0, sizeof *p);
        p->src = (uint8_t)MOD_SRC_NONE;
        p->dest = (uint8_t)MOD_DEST_NONE;
        break;
    case MOD_CMD_PIN_MUTE:
        if (a) p->flags |= MOD_PIN_MUTE_MASK;
        else p->flags &= (uint8_t)~MOD_PIN_MUTE_MASK;
        break;
    case MOD_CMD_PIN_DEPTH: {
        float dep = isfinite(value) ? value : 0.0f;
        int d = (int)(dep < 0.0f ? dep - 0.5f : dep + 0.5f);

        if (d < -100) d = -100;
        if (d > 100) d = 100;
        p->depth = (int8_t)d;
        break;
    }
    case MOD_CMD_PIN_CURVE:
        p->flags = (uint8_t)((p->flags & (uint8_t)~MOD_PIN_CURVE_MASK) |
                             (a & 3));
        break;
    case MOD_CMD_PIN_POLARITY:
        if (a == MOD_POL_UNI) p->flags |= MOD_PIN_POL_MASK;
        else p->flags &= (uint8_t)~MOD_PIN_POL_MASK;
        break;
    default:
        cfg_wr_end();
        return MOD_ERR;
    }
    cfg_wr_end();
    return MOD_OK;
}

MOD_COLD static int mod_cmd_lfo(int track, int index, int param, int b, float value)
{
    mod_lfo_cfg_t c;

    if (!track_ok(track) || index < 0 || index >= MOD_LFO_MAX) return MOD_ERR;
    c = g_cfg.lfo[track][index];
    switch (param) {
    case MOD_LFO_P_SHAPE:
        c.shape = (uint8_t)(b < 0 ? 0 : b);
        break;
    case MOD_LFO_P_RATE_MODE:
        c.rate_mode = (uint8_t)(b ? MOD_RATE_HZ : MOD_RATE_SYNC);
        break;
    case MOD_LFO_P_SYNC:
        c.sync_div = (uint8_t)(b < 0 ? 0 : b);
        break;
    case MOD_LFO_P_RATE_HZ:
        if (isfinite(value)) c.rate_hz = value;
        break;
    case MOD_LFO_P_PHASE:
        if (isfinite(value)) c.phase_off = value;
        break;
    case MOD_LFO_P_RETRIG:
        c.retrig = (uint8_t)(b < 0 ? 0 : b);
        break;
    case MOD_LFO_P_FADE:
        if (isfinite(value)) c.fade_ms = (uint16_t)clampf(value, 0.0f, 4000.0f);
        break;
    case MOD_LFO_P_SCOPE:
        c.scope = (uint8_t)(b ? MOD_SCOPE_TRACK : MOD_SCOPE_GLOBAL);
        break;
    default:
        return MOD_ERR;
    }
    return mod_lfo_cfg_set(track, index, &c);
}

MOD_COLD static int mod_cmd_env(int track, int env, int param, int b, float value)
{
    mod_env_cfg_t c;

    if (!track_ok(track) || env < 0 || env > 1) return MOD_ERR;
    c = g_cfg.env[track][env];
    switch (param) {
    case MOD_ENV_P_ATTACK:
        if (isfinite(value)) c.a_ms = value;
        break;
    case MOD_ENV_P_DECAY:
        if (isfinite(value)) c.d_ms = value;
        break;
    case MOD_ENV_P_SUSTAIN:
        if (isfinite(value)) c.s = value;
        break;
    case MOD_ENV_P_RELEASE:
        if (isfinite(value)) c.r_ms = value;
        break;
    case MOD_ENV_P_SHAPE:
        c.shape = (uint8_t)(b < 0 ? 0 : b);
        break;
    case MOD_ENV_P_TRIG:
        c.trig = (uint8_t)(b < 0 ? 0 : b);
        break;
    case MOD_ENV_P_LOOP:
        c.loop = (uint8_t)(b ? MOD_ENV_LOOP_AD : MOD_ENV_LOOP_OFF);
        break;
    default:
        return MOD_ERR;
    }
    return mod_env_cfg_set(track, env, &c);
}

MOD_COLD static int mod_cmd_step(int track, int param, int b, float value)
{
    mod_step_cfg_t c;

    if (!track_ok(track)) return MOD_ERR;
    c = g_cfg.step[track];
    switch (param) {
    case MOD_STEP_P_DIR:
        c.dir = (uint8_t)(b < 0 ? 0 : b);
        break;
    case MOD_STEP_P_DIVIDER:
        c.divider = (uint8_t)(b < 1 ? 1 : b);
        break;
    case MOD_STEP_P_SMOOTH:
        if (isfinite(value)) c.smooth_ms = value;
        break;
    default:
        return MOD_ERR;
    }
    return mod_step_cfg_set(track, &c);
}

MOD_COLD static int mod_cmd_rand(int track, int param, int b, float value)
{
    mod_rand_cfg_t c;

    if (!track_ok(track)) return MOD_ERR;
    c = g_cfg.rnd[track];
    switch (param) {
    case MOD_RAND_P_TRIG:
        c.trig = (uint8_t)(b < 0 ? 0 : b);
        break;
    case MOD_RAND_P_SEED_MODE:
        c.seed_mode = (uint8_t)(b ? MOD_RAND_LOCKED : MOD_RAND_FREE);
        break;
    case MOD_RAND_P_SLEW:
        if (isfinite(value)) c.slew_ms = value;
        break;
    default:
        return MOD_ERR;
    }
    return mod_rand_cfg_set(track, &c);
}

MOD_COLD int mod_cmd_apply(int track, int kind, int index, int a, int b, float value)
{
    switch (kind) {
    case MOD_CMD_PIN_SET:
    case MOD_CMD_PIN_CLEAR:
    case MOD_CMD_PIN_MUTE:
    case MOD_CMD_PIN_DEPTH:
    case MOD_CMD_PIN_CURVE:
    case MOD_CMD_PIN_POLARITY:
        return mod_cmd_pin(track, kind, index, a, b, value);
    case MOD_CMD_LFO:
        return mod_cmd_lfo(track, index, a, b, value);
    case MOD_CMD_ENV:
        return mod_cmd_env(track, index, a, b, value);
    case MOD_CMD_STEP:
        return mod_cmd_step(track, a, b, value);
    case MOD_CMD_RAND:
        return mod_cmd_rand(track, a, b, value);
    default:
        return MOD_ERR;
    }
}

/* ---------------------------------------------------------------- snapshot -- */

MOD_COLD void mod_view_get(mod_view_t *out)
{
    int attempt;

    if (!out) return;
    for (attempt = 0; attempt < 8; attempt++) {
        uint32_t s0 = atomic_load_explicit(&g_view_seq, memory_order_acquire);

        if (s0 & 1u) continue;
        memcpy(out->pin, g_cfg.pin, sizeof out->pin);
        memcpy(out->lfo, g_cfg.lfo, sizeof out->lfo);
        memcpy(out->env, g_cfg.env, sizeof out->env);
        memcpy(out->step, g_cfg.step, sizeof out->step);
        memcpy(out->rnd, g_cfg.rnd, sizeof out->rnd);
        memcpy(out->npins, g_cfg.npins, sizeof out->npins);
        out->pad[0] = 0;
        out->pad[1] = 0;
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&g_view_seq, memory_order_relaxed) == s0)
            return;
    }
    /* A writer is unlikely to be that busy; copy once more, best effort. */
    memcpy(out->pin, g_cfg.pin, sizeof out->pin);
    memcpy(out->lfo, g_cfg.lfo, sizeof out->lfo);
    memcpy(out->env, g_cfg.env, sizeof out->env);
    memcpy(out->step, g_cfg.step, sizeof out->step);
    memcpy(out->rnd, g_cfg.rnd, sizeof out->rnd);
    memcpy(out->npins, g_cfg.npins, sizeof out->npins);
    out->pad[0] = 0;
    out->pad[1] = 0;
}

/* ------------------------------------------------------------ track preset -- */

MOD_COLD void mod_track_preset_defaults(mod_track_preset_t *out)
{
    int i;

    if (!out) return;
    memset(out, 0, sizeof *out);
    for (i = 0; i < MOD_PINS_PER_TRACK; i++) {
        out->pin[i].src = (uint8_t)MOD_SRC_NONE;
        out->pin[i].dest = (uint8_t)MOD_DEST_NONE;
    }
    for (i = 0; i < MOD_LFO_MAX; i++) {
        mod_lfo_cfg_t *c = &out->lfo[i];

        c->shape = (uint8_t)(i % MOD_LFO_SHAPE_COUNT);
        c->rate_mode = (uint8_t)MOD_RATE_HZ;
        c->sync_div = (uint8_t)MOD_LFO_BOOT_SYNC_DIV;
        c->retrig = (uint8_t)MOD_RETRIG_FREE;
        c->scope = (uint8_t)MOD_SCOPE_TRACK;
        c->fade_ms = 0u;
        c->rate_hz = mod_lfo_boot_rate_hz(i);
        c->phase_off = 0.0f;
    }
    for (i = 0; i < 2; i++) {
        mod_env_cfg_t *e = &out->env[i];

        e->a_ms = 10.0f;
        e->d_ms = 300.0f;
        e->s = 0.7f;
        e->r_ms = 400.0f;
        e->shape = (uint8_t)MOD_ENV_LIN;
        e->trig = (uint8_t)MOD_TRIG_RETRIG;
        e->loop = MOD_ENV_LOOP_OFF;
    }
    out->step.dir = (uint8_t)MOD_STEP_FWD;
    out->step.divider = 1u;
    out->step.smooth_ms = 0.0f;
    out->rnd.trig = 0u;
    out->rnd.seed_mode = (uint8_t)MOD_RAND_LOCKED;
    out->rnd.slew_ms = 0.0f;
}

MOD_COLD int mod_track_export(int track, mod_track_preset_t *out)
{
    int i;

    if (!track_ok(track) || !out) return MOD_ERR;
    memset(out, 0, sizeof *out);
    for (i = 0; i < MOD_PINS_PER_TRACK; i++) {
        out->pin[i] = g_cfg.pin[track][i];
        if (!mod_pin_used(&out->pin[i])) {
            out->pin[i].src = (uint8_t)MOD_SRC_NONE;
            out->pin[i].dest = (uint8_t)MOD_DEST_NONE;
        }
    }
    memcpy(out->lfo, g_cfg.lfo[track], sizeof out->lfo);
    memcpy(out->env, g_cfg.env[track], sizeof out->env);
    out->step = g_cfg.step[track];
    out->rnd = g_cfg.rnd[track];
    return MOD_OK;
}

MOD_COLD int mod_track_import(int track, const mod_track_preset_t *in)
{
    mod_track_preset_t tmp;
    int i;

    if (!track_ok(track) || !in) return MOD_ERR;
    memcpy(&tmp, in, sizeof tmp);
    for (i = 0; i < MOD_PINS_PER_TRACK; i++) pin_sanitize(&tmp.pin[i]);
    for (i = 0; i < MOD_LFO_MAX; i++) lfo_cfg_sanitize(&tmp.lfo[i]);
    for (i = 0; i < 2; i++) env_cfg_sanitize(&tmp.env[i]);
    step_cfg_sanitize(&tmp.step);
    rand_cfg_sanitize(&tmp.rnd);

    cfg_wr_begin();
    memcpy(g_cfg.pin[track], tmp.pin, sizeof g_cfg.pin[track]);
    memcpy(g_cfg.lfo[track], tmp.lfo, sizeof g_cfg.lfo[track]);
    memcpy(g_cfg.env[track], tmp.env, sizeof g_cfg.env[track]);
    g_cfg.step[track] = tmp.step;
    g_cfg.rnd[track] = tmp.rnd;
    g_cfg.npins[track] = pins_count(g_cfg.pin[track]);
    cfg_wr_end();
    return MOD_OK;
}

/* ------------------------------------------------------------- persistence -- */

typedef struct {
    uint16_t version;
    uint16_t size;
    mod_pin_t pin[MOD_TRACKS][MOD_PINS_PER_TRACK];
    mod_lfo_cfg_t lfo[4];
    mod_env_cfg_t env[MOD_TRACKS][2];
    mod_step_cfg_t step[MOD_TRACKS];
    mod_rand_cfg_t rnd[MOD_TRACKS];
} mod_saved_v1_t;

size_t mod_saved_size(void)
{
    return sizeof(mod_saved_t);
}

MOD_COLD size_t mod_save(void *buf, size_t cap)
{
    mod_saved_t *b = buf;
    int t, i;

    if (!buf || cap < sizeof(mod_saved_t)) return 0;
    memset(b, 0, sizeof *b);
    b->version = MOD_SAVED_VERSION;
    b->size = (uint16_t)sizeof *b;
    for (t = 0; t < MOD_TRACKS; t++) {
        for (i = 0; i < MOD_PINS_PER_TRACK; i++) {
            b->pin[t][i] = g_cfg.pin[t][i];
            if (!mod_pin_used(&b->pin[t][i])) {
                b->pin[t][i].src = (uint8_t)MOD_SRC_NONE;
                b->pin[t][i].dest = (uint8_t)MOD_DEST_NONE;
            }
        }
    }
    memcpy(b->lfo, g_cfg.lfo, sizeof b->lfo);
    memcpy(b->env, g_cfg.env, sizeof b->env);
    memcpy(b->step, g_cfg.step, sizeof b->step);
    memcpy(b->rnd, g_cfg.rnd, sizeof b->rnd);
    return sizeof *b;
}

MOD_COLD int mod_load(const void *buf, size_t size)
{
    const mod_saved_t *b = buf;
    mod_saved_t tmp;
    int t, i;

    if (!buf || size < 4u) return MOD_ERR;
    if (b->version == 1u && size == sizeof(mod_saved_v1_t)) {
        const mod_saved_v1_t *v1 = buf;

        if (v1->size != (uint16_t)sizeof(mod_saved_v1_t)) return MOD_ERR;
        memset(&tmp, 0, sizeof tmp);
        memcpy(tmp.pin, v1->pin, sizeof tmp.pin);
        for (t = 0; t < MOD_TRACKS; t++)
            memcpy(tmp.lfo[t], v1->lfo, sizeof tmp.lfo[t]);
        memcpy(tmp.env, v1->env, sizeof tmp.env);
        memcpy(tmp.step, v1->step, sizeof tmp.step);
        memcpy(tmp.rnd, v1->rnd, sizeof tmp.rnd);
    } else {
        if (size != sizeof(mod_saved_t)) return MOD_ERR;
        if (b->version != MOD_SAVED_VERSION) return MOD_ERR;
        if (b->size != (uint16_t)sizeof(mod_saved_t)) return MOD_ERR;
        memcpy(&tmp, b, sizeof tmp);
    }
    tmp.version = MOD_SAVED_VERSION;
    tmp.size = (uint16_t)sizeof tmp;
    for (t = 0; t < MOD_TRACKS; t++) {
        for (i = 0; i < MOD_PINS_PER_TRACK; i++) {
            mod_pin_t *pp = &tmp.pin[t][i];

            /* A file built by a tool that never initialised the MOD state
             * stores zeroed pins, which read as LFO 1 -> parameter 0 at depth
             * 0: 256 pins that do nothing audible yet cost a full MOD pass on
             * every audio block (BUG_HUNT P7).  An all-zero pin is the
             * signature; treat it as empty. */
            if (pp->src == 0u && pp->dest == 0u && pp->depth == 0 &&
                pp->flags == 0u) {
                pp->src = (uint8_t)MOD_SRC_NONE;
                pp->dest = (uint8_t)MOD_DEST_NONE;
            }
            pin_sanitize(pp);
        }
    }
    for (t = 0; t < MOD_TRACKS; t++) {
        for (i = 0; i < MOD_LFO_MAX; i++) lfo_cfg_sanitize(&tmp.lfo[t][i]);
        env_cfg_sanitize(&tmp.env[t][0]);
        env_cfg_sanitize(&tmp.env[t][1]);
        step_cfg_sanitize(&tmp.step[t]);
        rand_cfg_sanitize(&tmp.rnd[t]);
    }
    cfg_wr_begin();
    memset(&g_cfg, 0, sizeof g_cfg);
    memcpy(g_cfg.pin, tmp.pin, sizeof g_cfg.pin);
    memcpy(g_cfg.lfo, tmp.lfo, sizeof g_cfg.lfo);
    memcpy(g_cfg.env, tmp.env, sizeof g_cfg.env);
    memcpy(g_cfg.step, tmp.step, sizeof g_cfg.step);
    memcpy(g_cfg.rnd, tmp.rnd, sizeof g_cfg.rnd);
    for (t = 0; t < MOD_TRACKS; t++)
        g_cfg.npins[t] = pins_count(g_cfg.pin[t]);
    cfg_wr_end();
    run_reset();
    return MOD_OK;
}

MOD_COLD void mod_sanitize(void)
{
    int t, i;

    cfg_wr_begin();
    for (t = 0; t < MOD_TRACKS; t++) {
        for (i = 0; i < MOD_LFO_MAX; i++) lfo_cfg_sanitize(&g_cfg.lfo[t][i]);
        for (i = 0; i < MOD_PINS_PER_TRACK; i++)
            pin_sanitize(&g_cfg.pin[t][i]);
        env_cfg_sanitize(&g_cfg.env[t][0]);
        env_cfg_sanitize(&g_cfg.env[t][1]);
        step_cfg_sanitize(&g_cfg.step[t]);
        rand_cfg_sanitize(&g_cfg.rnd[t]);
        g_cfg.npins[t] = pins_count(g_cfg.pin[t]);
    }
    cfg_wr_end();
}
