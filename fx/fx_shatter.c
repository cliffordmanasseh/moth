/* fx/fx_shatter.c - Shatter v2: fracturing tuned material shards & bounce physics
 *
 * Clean-room implementation based on PhISEM (Cook 1997) and modal synthesis
 * (van den Doel & Pai):
 *   - 64 ms mono input history in SRAM (no SDRAM, no delay line, no feedback)
 *   - Onset detector (fast/slow ratio, 10 ms lock) + optional synthetic rate
 *   - Shards = (1 - glint) * windowed_slice + glint * impulse_click
 *   - Scale-locked 2-pole material resonators (glass, ceramic, metal, wood, rock)
 *   - Geometric bounce physics: dt_{n+1} = dt_n * e, energy_{n+1} = energy_n * e^2
 *   - Hot inner loops in ENGINE_FLASHFUNC (zero bl/vdiv/vsqrt)
 */

#include "fx/fx_shatter.h"
#include "fx/fx_types.h"
#include "rt/fastmath.h"
#include "engine/ram.h"

/* This file deliberately keeps the render loops in flash (ENGINE_FLASHFUNC),
 * unlike FX_RAMFUNC's .ramfunc default, so use the sample-rate constant from
 * fx_types.h without adopting its section attribute. */
#ifdef FX_RAMFUNC
#undef FX_RAMFUNC
#endif
#define FX_RAMFUNC ENGINE_FLASHFUNC

#if defined(__GNUC__) && !defined(__clang__)
#define FX_NO_LDP __attribute__((optimize("no-tree-loop-distribute-patterns")))
#else
#define FX_NO_LDP
#endif

#include <math.h>
#include <string.h>

#define FX_SHAT_PI             3.14159265358979323846f
#define FX_SHAT_HIST_MASK      (FX_SHATTER_HIST_FRAMES - 1u)
#define FX_SHAT_SNAP_MASK      (FX_SHATTER_SNAP_SLOTS - 1u)
#define FX_SHAT_BOUNCE_STOP_E  0.0031622777f /* -50 dB */
#define FX_SHAT_ROCK_SILENCE   3.16227766e-4f /* -70 dB */

_Static_assert((FX_SHATTER_HIST_FRAMES & (FX_SHATTER_HIST_FRAMES - 1u)) == 0u,
               "FX_SHATTER_HIST_FRAMES must be a power of 2");
_Static_assert((FX_SHATTER_SNAP_SLOTS & (FX_SHATTER_SNAP_SLOTS - 1u)) == 0u,
               "FX_SHATTER_SNAP_SLOTS must be a power of 2");

/* 4-shard SRAM excitation staging buffer (512 bytes vs 2 KB in .sdram_bss):
 * eliminates all SDRAM excitation writes/reads and keeps audio stack flat. */
static float s_ex_sram[4][FX_SHATTER_BLOCK] __attribute__((aligned(8)));

/* Octave 0 (MIDI 0..11, C-1..B-1) in Hz for exact table+shift MIDI->Hz. */
static const float k_oct0_hz[12] = {
    8.175798916f,  8.661957218f,  9.177023997f,  9.722718241f,
    10.300861154f, 10.913382232f, 11.562325710f, 12.249857374f,
    12.978271799f, 13.750000000f, 14.567617547f, 15.433853164f
};

static inline uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    if (x == 0u) x = 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static inline float rand_f01(uint32_t *state)
{
    return (float)(xorshift32(state) >> 8) * (1.0f / 16777216.0f);
}

static inline float clampf(float x, float lo, float hi)
{
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

static inline float midi_int_to_hz(int m)
{
    if (m < 0) m = 0;
    if (m > 143) m = 143;
    int oct = m / 12;
    return k_oct0_hz[m - oct * 12] * (float)(1u << oct);
}

static inline int shatter_max_shards(const fx_shatter_t *fx)
{
    int cap = (fx->params.eco || fx->params.material == FX_SHATTER_MAT_ROCK)
                  ? FX_SHATTER_ECO_SHARDS : FX_SHATTER_MAX_SHARDS;
    if (fx->params.max_shards > 0u && (int)fx->params.max_shards < cap)
        cap = (int)fx->params.max_shards;
    return cap;
}

static inline void shatter_cache_sr(fx_shatter_t *fx)
{
    if (fx->cached_sr == fx->sr) return;
    float sr = (fx->sr > 1000.0f) ? fx->sr : 44100.0f;
    float inv_sr = 1.0f / sr;
    fx->sr = sr;
    fx->inv_sr = inv_sr;
    fx->cached_sr = sr;
    fx->c_fast = 1.0f - fast_expf(-1000.0f * inv_sr);
    fx->c_slow = 1.0f - fast_expf(-25.0f * inv_sr);
    fx->lock_samples = (uint32_t)(0.010f * sr);
}

static int mat_num_modes(fx_shatter_material_t mat)
{
    switch (mat) {
    case FX_SHATTER_MAT_GLASS:   return 1;
    case FX_SHATTER_MAT_CERAMIC: return 2;
    case FX_SHATTER_MAT_METAL:   return 3;
    case FX_SHATTER_MAT_WOOD:    return 2;
    case FX_SHATTER_MAT_ROCK:    return 2;
    default:                     return 1;
    }
}

static float fx_shatter_mode_ratio(fx_shatter_material_t mat, int mode_idx)
{
    static const float ratios[FX_SHATTER_MAT_COUNT][FX_SHATTER_MAX_MODES] = {
        { 1.000f, 0.000f, 0.000f }, /* GLASS: pure 1-mode */
        { 1.000f, 2.320f, 0.000f }, /* CERAMIC */
        { 1.000f, 2.756f, 5.404f }, /* METAL */
        { 1.000f, 4.000f, 0.000f }, /* WOOD */
        { 1.000f, 1.000f, 0.000f }, /* ROCK: modal + Q=4 noise BP */
    };
    int mi = (int)mat;
    if (mi < 0 || mi >= (int)FX_SHATTER_MAT_COUNT) mi = 0;
    if (mode_idx < 0 || mode_idx >= FX_SHATTER_MAX_MODES) return 1.0f;
    return ratios[mi][mode_idx];
}

static float fx_shatter_mode_amp(fx_shatter_material_t mat, int mode_idx)
{
    static const float amps[FX_SHATTER_MAT_COUNT][FX_SHATTER_MAX_MODES] = {
        { 1.00f, 0.00f, 0.00f }, /* GLASS */
        { 1.00f, 0.35f, 0.00f }, /* CERAMIC */
        { 1.00f, 0.50f, 0.25f }, /* METAL */
        { 1.00f, 0.30f, 0.00f }, /* WOOD */
        { 0.30f, 0.70f, 0.00f }, /* ROCK */
    };
    int mi = (int)mat;
    if (mi < 0 || mi >= (int)FX_SHATTER_MAT_COUNT) mi = 0;
    if (mode_idx < 0 || mode_idx >= FX_SHATTER_MAX_MODES) return 0.0f;
    return amps[mi][mode_idx];
}

static float mat_base_t60(fx_shatter_material_t mat)
{
    switch (mat) {
    case FX_SHATTER_MAT_GLASS:   return 0.060f; /* -20 dB at ~20 ms */
    case FX_SHATTER_MAT_CERAMIC: return 0.150f; /* 100-200 ms */
    case FX_SHATTER_MAT_METAL:   return 0.300f; /* 200-400 ms */
    case FX_SHATTER_MAT_WOOD:    return 0.060f; /* 40-80 ms */
    case FX_SHATTER_MAT_ROCK:    return 0.022f; /* 15-30 ms */
    default:                     return 0.060f;
    }
}

float fx_shatter_snap_hz(fx_shatter_scale_t scale, uint8_t root_note,
                         uint8_t oct_min, uint8_t oct_max, float u_norm)
{
    static const uint8_t s_min_pent[5] = { 0, 3, 5, 7, 10 };
    static const uint8_t s_maj_pent[5] = { 0, 2, 4, 7, 9 };
    static const uint8_t s_octave[1]   = { 0 };
    static const uint8_t s_chord[4]    = { 0, 3, 7, 10 };
    static const uint8_t s_track[7]    = { 0, 2, 3, 5, 7, 8, 10 };

    const uint8_t *tbl = s_min_pent;
    int len = 5;
    switch (scale) {
    case FX_SHATTER_SCALE_MINOR_PENT: tbl = s_min_pent; len = 5; break;
    case FX_SHATTER_SCALE_MAJOR_PENT: tbl = s_maj_pent; len = 5; break;
    case FX_SHATTER_SCALE_OCTAVE:     tbl = s_octave;   len = 1; break;
    case FX_SHATTER_SCALE_CHORD:      tbl = s_chord;    len = 4; break;
    case FX_SHATTER_SCALE_TRACK:      tbl = s_track;    len = 7; break;
    default: break;
    }

    if (oct_max < oct_min) oct_max = oct_min;
    int n_oct = (int)(oct_max - oct_min) + 1;
    int total = n_oct * len;
    float u = clampf(u_norm, 0.0f, 1.0f);
    int idx = (int)(u * (float)(total - 1) + 0.5f);
    if (idx < 0) idx = 0;
    if (idx >= total) idx = total - 1;

    int oct = (int)oct_min + idx / len;
    int deg = idx % len;
    int midi = (oct + 1) * 12 + (int)(root_note % 12u) + (int)tbl[deg];
    if (midi < 24) midi = 24;
    if (midi > 130) midi = 130; /* <= 14917 Hz..15804 Hz */

    return midi_int_to_hz(midi);
}

static void shard_update_coeffs(fx_shatter_t *fx, fx_shatter_shard_t *sh)
{
    fx_shatter_material_t mat = fx->params.material;
    int nmodes = mat_num_modes(mat);
    sh->num_modes = (uint8_t)nmodes;
    sh->is_rock = (mat == FX_SHATTER_MAT_ROCK) ? 1u : 0u;

    float base_t60 = mat_base_t60(mat) * clampf(fx->params.length, 0.25f, 2.0f) * sh->ring_scale;
    float max_f = 0.45f * fx->sr;
    float two_pi_inv_sr = 2.0f * FX_SHAT_PI * fx->inv_sr;
    float neg_ln1000_inv_sr = -6.907755f * fx->inv_sr;

    for (int m = 0; m < FX_SHATTER_MAX_MODES; m++) {
        fx_shatter_modal_t *md = &sh->modes[m];
        if (m >= nmodes) {
            md->c1 = 0.0f;
            md->r2 = 0.0f;
            md->gain = 0.0f;
            md->f_hz = 0.0f;
            md->t60 = 0.0f;
            continue;
        }
        float ratio = fx_shatter_mode_ratio(mat, m);
        float fk = sh->f0_hz * ratio;
        if (mat == FX_SHATTER_MAT_METAL && m > 0) {
            /* 1-3 Hz detune shimmer on upper partials */
            fk += (m == 1) ? 1.7f : -2.3f;
        }
        if (fk > max_f) fk = max_f;
        if (fk < 30.0f) fk = 30.0f;

        float t60 = base_t60 / (1.0f + 0.35f * (float)m);
        if (mat == FX_SHATTER_MAT_ROCK && m == 1) {
            /* Q ~ 4 band-pass resonator */
            t60 = (6.907755f * 4.0f / FX_SHAT_PI) / fk;
        }
        if (t60 < 0.005f) t60 = 0.005f;

        float w = two_pi_inv_sr * fk;
        float r = fast_expf(neg_ln1000_inv_sr / t60);
        if (r > 0.9997f) r = 0.9997f;

        md->f_hz = fk;
        md->t60 = t60;
        md->c1 = 2.0f * r * fast_cosf(w);
        md->r2 = r * r;
        md->gain = fx_shatter_mode_amp(mat, m) * fast_sinf(w);
    }
    /* Normalize mode gains so mode 0 gain = 1.0f (baked into ex_buf) */
    if (sh->modes[0].gain > 1e-9f) {
        float inv_g0 = 1.0f / sh->modes[0].gain;
        for (int m = 1; m < nmodes; m++) {
            sh->modes[m].gain *= inv_g0;
        }
    }
}

static void capture_snapshot(fx_shatter_t *fx, uint16_t slice_samples)
{
    if (slice_samples > FX_SHATTER_SNAP_FRAMES) slice_samples = FX_SHATTER_SNAP_FRAMES;
    if (slice_samples < 32u) slice_samples = 32u;

    uint8_t slot = fx->snap_next;
    fx->snap_next = (uint8_t)((slot + 1u) & FX_SHAT_SNAP_MASK);
    fx->snap_len[slot] = slice_samples;

    uint32_t start = (fx->hist_pos - (uint32_t)slice_samples) & FX_SHAT_HIST_MASK;
    int16_t *dst = fx->snap[slot];
    uint32_t tail = FX_SHATTER_HIST_FRAMES - start;
    if (tail >= (uint32_t)slice_samples) {
        memcpy(dst, &fx->hist[start], (size_t)slice_samples * sizeof(int16_t));
    } else {
        memcpy(dst, &fx->hist[start], (size_t)tail * sizeof(int16_t));
        memcpy(dst + tail, fx->hist, (size_t)((uint32_t)slice_samples - tail) * sizeof(int16_t));
    }
}

static void shard_spawn(fx_shatter_t *fx, float energy, float u_size,
                        uint16_t delay_samples, uint8_t snap_slot,
                        uint8_t note_override)
{
    int max_shards = shatter_max_shards(fx);

    /* Find free shard or steal quietest */
    int best = -1;
    float lowest_score = 1e30f;
    for (int s = 0; s < max_shards; s++) {
        if (!fx->shards[s].active) {
            best = s;
            break;
        }
        float score = fx->shards[s].energy
                    + fast_fabsf(fx->shards[s].modes[0].y1)
                    + fast_fabsf(fx->shards[s].modes[0].y2);
        if (score < lowest_score) {
            lowest_score = score;
            best = s;
        }
    }
    if (best < 0) best = 0;

    fx_shatter_shard_t *sh = &fx->shards[best];
    memset(sh, 0, sizeof(*sh));
    sh->active = 1u;
    sh->snap_slot = snap_slot;
    sh->delay_samples = delay_samples;
    sh->exc_len = fx->snap_len[snap_slot];
    sh->exc_pos = 0u;
    sh->slice_offset = 0u;
    sh->click_len = 2u; /* ultra-crisp impulse click for full 2-16 kHz brightness */
    sh->energy = clampf(energy, 0.05f, 1.5f);
    sh->exc_amp = sh->energy;

    /* Bigger shards (u_size near 0) -> lower pitch & slightly longer ring */
    sh->ring_scale = 1.20f - 0.40f * clampf(u_size, 0.0f, 1.0f);

    if (note_override > 0u) {
        int shifted = (int)note_override + ((int)fx->params.oct_min - 4) * 12;
        sh->base_f0_hz = midi_int_to_hz(shifted);
    } else {
        sh->base_f0_hz = fx_shatter_snap_hz(fx->params.scale,
                                            fx->params.root_note,
                                            fx->params.oct_min,
                                            fx->params.oct_max,
                                            u_size);
    }
    sh->f0_hz = sh->base_f0_hz;

    /* Equal-power stereo pan via SCATTER (full L..R at scatter >= 0.85) */
    float pan = clampf((rand_f01(&fx->rng) - 0.5f) * clampf(fx->params.scatter, 0.0f, 1.0f) * 1.18f,
                       -0.5f, 0.5f);
    float ang = (pan + 0.5f) * (FX_SHAT_PI * 0.5f);
    sh->pan_l = fast_cosf(ang);
    sh->pan_r = fast_sinf(ang);

    /* Bounce physics: dt_0 in [30, 150] ms */
    if (fx->params.bounce > 0.01f) {
        float dt0 = 30.0f + rand_f01(&fx->rng) * 120.0f;
        sh->bounce_dt_ms = dt0;
        sh->bounce_timer = (uint32_t)delay_samples + (uint32_t)(dt0 * 0.001f * fx->sr);
    } else {
        sh->bounce_dt_ms = 0.0f;
        sh->bounce_timer = 0u;
    }

    shard_update_coeffs(fx, sh);
}

void fx_shatter_trigger(fx_shatter_t *fx, float energy, uint8_t note_override)
{
    if (!fx || fx->params.freeze) return;
    float shat_amt = clampf(fx->params.shatter, 0.0f, 1.0f);
    if (shat_amt <= 0.0f) return;

    uint16_t slice_smp = (uint16_t)(clampf(fx->params.slice_ms, 5.0f, 40.0f) * 0.001f * fx->sr);
    capture_snapshot(fx, slice_smp);
    uint8_t snap_slot = (uint8_t)((fx->snap_next + FX_SHATTER_SNAP_SLOTS - 1u) & FX_SHAT_SNAP_MASK);

    int max_shards = shatter_max_shards(fx);
    int count = 1 + (int)(shat_amt * (float)(max_shards - 1) + 0.5f);
    if (count > max_shards) count = max_shards;

    float spread_smp = (0.040f * shat_amt) * fx->sr;
    float inv_count = 1.0f / (float)count;

    /* Distribute shard sizes across [0, 1] with jitter */
    float per_shard_e = clampf(energy, 0.05f, 1.5f) / fast_sqrtf((float)count * 0.35f + 0.65f);
    for (int i = 0; i < count; i++) {
        float u = ((float)i + rand_f01(&fx->rng)) * inv_count;
        uint16_t d = (i == 0) ? 0u : (uint16_t)(rand_f01(&fx->rng) * spread_smp);
        shard_spawn(fx, per_shard_e, u, d, snap_slot, note_override);
    }
    fx->fractures_total++;
}

void fx_shatter_init(fx_shatter_t *fx, float sr, uint32_t seed)
{
    if (!fx) return;
    memset(fx, 0, sizeof(*fx));
    fx->sr = (sr > 1000.0f) ? sr : 44100.0f;
    shatter_cache_sr(fx);
    fx->rng = (seed != 0u) ? seed : 0x51A77E21u;
    fx->prev_ratio = 1.0f;
    fx_shatter_set_preset(fx, FX_SHATTER_PRESET_GLINT, 0);
}

void fx_shatter_reset_runtime(fx_shatter_t *fx, uint32_t seed)
{
    if (!fx) return;
    fx->sr = FX_SAMPLE_RATE;
    fx->cached_sr = 0.0f;
    shatter_cache_sr(fx);
    fx->rng = seed ? seed : 0x51A77E21u;
    fx->env_fast = 0.0f;
    fx->env_slow = 0.0f;
    fx->prev_ratio = 0.0f;
    fx->refractory = 0;
    fx->rate_timer = 0;
    fx->fractures_total = 0;
    fx->hist_pos = 0;
    fx->snap_next = 0;
    memset(fx->hist, 0, sizeof fx->hist);
    memset(fx->snap_len, 0, sizeof fx->snap_len);
    memset(fx->shards, 0, sizeof fx->shards);
}

void fx_shatter_set_preset(fx_shatter_t *fx, fx_shatter_preset_t preset, int is_send)
{
    if (!fx) return;
    fx_shatter_preset_params(&fx->params, preset, is_send);
    if (fx->params.rate > 0.0f) {
        fx->rate_timer = (uint32_t)(0.35f * fx->sr);
    } else {
        fx->rate_timer = 0u;
    }
}

void fx_shatter_preset_params(fx_shatter_params_t *p, fx_shatter_preset_t preset, int is_send)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->root_note = 60u;
    p->slice_ms = 12.0f;
    p->length = 1.0f;
    p->threshold = 0.35f;
    p->mix = is_send ? 1.0f : 0.75f;

    switch (preset) {
    case FX_SHATTER_PRESET_GLINT:
        p->material = FX_SHATTER_MAT_GLASS;
        p->scale = FX_SHATTER_SCALE_MINOR_PENT;
        p->oct_min = 7u;
        p->oct_max = 9u;
        p->shatter = 0.75f;
        p->glint = 1.0f;
        p->bounce = 0.65f;
        p->scatter = 0.90f;
        p->rate = 1.15f;
        p->rate_jitter = 0.50f;
        p->mix = 1.0f;
        break;
    case FX_SHATTER_PRESET_SHATTERED_DRUMS:
        p->material = FX_SHATTER_MAT_GLASS;
        p->scale = FX_SHATTER_SCALE_MINOR_PENT;
        p->oct_min = 6u;
        p->oct_max = 8u;
        p->shatter = 0.85f;
        p->glint = 0.20f;
        p->bounce = 0.50f;
        p->scatter = 0.75f;
        p->length = 0.90f;
        p->threshold = 0.30f;
        break;
    case FX_SHATTER_PRESET_CRYSTAL_HIT:
        p->material = FX_SHATTER_MAT_CERAMIC;
        p->scale = FX_SHATTER_SCALE_MAJOR_PENT;
        p->oct_min = 6u;
        p->oct_max = 8u;
        p->shatter = 0.65f;
        p->glint = 0.65f;
        p->bounce = 0.45f;
        p->scatter = 0.60f;
        p->slice_ms = 14.0f;
        break;
    case FX_SHATTER_PRESET_WIND_CHIMES:
        p->material = FX_SHATTER_MAT_METAL;
        p->scale = FX_SHATTER_SCALE_MAJOR_PENT;
        p->oct_min = 5u;
        p->oct_max = 8u;
        p->shatter = 0.70f;
        p->glint = 0.80f;
        p->bounce = 0.35f;
        p->scatter = 0.70f;
        p->slice_ms = 10.0f;
        p->rate = 1.20f;
        p->rate_jitter = 0.60f;
        break;
    case FX_SHATTER_PRESET_MARIMBA_SCATTER:
        p->material = FX_SHATTER_MAT_WOOD;
        p->scale = FX_SHATTER_SCALE_MINOR_PENT;
        p->oct_min = 4u;
        p->oct_max = 7u;
        p->shatter = 0.60f;
        p->glint = 0.35f;
        p->bounce = 0.65f;
        p->scatter = 0.65f;
        p->threshold = 0.30f;
        break;
    case FX_SHATTER_PRESET_ROCKFALL:
        p->material = FX_SHATTER_MAT_ROCK;
        p->scale = FX_SHATTER_SCALE_CHORD;
        p->oct_min = 4u;
        p->oct_max = 6u;
        p->shatter = 0.90f;
        p->glint = 0.50f;
        p->bounce = 0.75f;
        p->scatter = 0.80f;
        p->slice_ms = 16.0f;
        p->rate = 1.50f;
        p->rate_jitter = 0.70f;
        break;
    case FX_SHATTER_PRESET_DEBRIS:
    default:
        p->material = FX_SHATTER_MAT_CERAMIC;
        p->scale = FX_SHATTER_SCALE_TRACK;
        p->oct_min = 5u;
        p->oct_max = 8u;
        p->shatter = 0.95f;
        p->glint = 0.40f;
        p->bounce = 0.80f;
        p->scatter = 0.95f;
        p->slice_ms = 10.0f;
        p->length = 0.85f;
        p->threshold = 0.25f;
        break;
    }
}

/* =========================================================================
 * Resonator inner kernels (zero bl, zero vdiv, zero vsqrt)
 * ========================================================================= */

/* 4-shard 1-mode glass kernel with excitation (24+6 = 30 FPU regs) */
static FX_RAMFUNC FX_NO_LDP void glass_accum_4_ex(
    fx_shatter_shard_t *sh0, fx_shatter_shard_t *sh1,
    fx_shatter_shard_t *sh2, fx_shatter_shard_t *sh3,
    const float *restrict ex0, const float *restrict ex1,
    const float *restrict ex2, const float *restrict ex3,
    float *restrict wet_l, float *restrict wet_r, uint32_t frames)
{
    float c0 = sh0->modes[0].c1, r0 = sh0->modes[0].r2;
    float y1_0 = sh0->modes[0].y1, y2_0 = sh0->modes[0].y2;
    float pl0 = sh0->pan_l, pr0 = sh0->pan_r;

    float c1 = sh1->modes[0].c1, r1 = sh1->modes[0].r2;
    float y1_1 = sh1->modes[0].y1, y2_1 = sh1->modes[0].y2;
    float pl1 = sh1->pan_l, pr1 = sh1->pan_r;

    float c2 = sh2->modes[0].c1, r2 = sh2->modes[0].r2;
    float y1_2 = sh2->modes[0].y1, y2_2 = sh2->modes[0].y2;
    float pl2 = sh2->pan_l, pr2 = sh2->pan_r;

    float c3 = sh3->modes[0].c1, r3 = sh3->modes[0].r2;
    float y1_3 = sh3->modes[0].y1, y2_3 = sh3->modes[0].y2;
    float pl3 = sh3->pan_l, pr3 = sh3->pan_r;

    uint32_t i = 0;
    for (; i + 1u < frames; i += 2u) {
        float y0a = ex0[i] + c0 * y1_0 - r0 * y2_0;
        float y1a = ex1[i] + c1 * y1_1 - r1 * y2_1;
        float y2a = ex2[i] + c2 * y1_2 - r2 * y2_2;
        float y3a = ex3[i] + c3 * y1_3 - r3 * y2_3;
        wet_l[i] += y0a * pl0 + y1a * pl1 + y2a * pl2 + y3a * pl3;
        wet_r[i] += y0a * pr0 + y1a * pr1 + y2a * pr2 + y3a * pr3;

        float y0b = ex0[i + 1u] + c0 * y0a - r0 * y1_0;
        float y1b = ex1[i + 1u] + c1 * y1a - r1 * y1_1;
        float y2b = ex2[i + 1u] + c2 * y2a - r2 * y1_2;
        float y3b = ex3[i + 1u] + c3 * y3a - r3 * y1_3;
        wet_l[i + 1u] += y0b * pl0 + y1b * pl1 + y2b * pl2 + y3b * pl3;
        wet_r[i + 1u] += y0b * pr0 + y1b * pr1 + y2b * pr2 + y3b * pr3;

        y2_0 = y0a; y1_0 = y0b;
        y2_1 = y1a; y1_1 = y1b;
        y2_2 = y2a; y1_2 = y2b;
        y2_3 = y3a; y1_3 = y3b;
    }
    for (; i < frames; i++) {
        float y0 = ex0[i] + c0 * y1_0 - r0 * y2_0; y2_0 = y1_0; y1_0 = y0;
        float y1 = ex1[i] + c1 * y1_1 - r1 * y2_1; y2_1 = y1_1; y1_1 = y1;
        float y2 = ex2[i] + c2 * y1_2 - r2 * y2_2; y2_2 = y1_2; y1_2 = y2;
        float y3 = ex3[i] + c3 * y1_3 - r3 * y2_3; y2_3 = y1_3; y1_3 = y3;
        wet_l[i] += y0 * pl0 + y1 * pl1 + y2 * pl2 + y3 * pl3;
        wet_r[i] += y0 * pr0 + y1 * pr1 + y2 * pr2 + y3 * pr3;
    }

    sh0->modes[0].y1 = y1_0; sh0->modes[0].y2 = y2_0;
    sh1->modes[0].y1 = y1_1; sh1->modes[0].y2 = y2_1;
    sh2->modes[0].y1 = y1_2; sh2->modes[0].y2 = y2_2;
    sh3->modes[0].y1 = y1_3; sh3->modes[0].y2 = y2_3;
}

/* 4-shard 1-mode glass ring-out kernel (zero ex loads, zero ex adds) */
static FX_RAMFUNC FX_NO_LDP void glass_accum_4_ring(
    fx_shatter_shard_t *sh0, fx_shatter_shard_t *sh1,
    fx_shatter_shard_t *sh2, fx_shatter_shard_t *sh3,
    float *restrict wet_l, float *restrict wet_r, uint32_t frames)
{
    float c0 = sh0->modes[0].c1, r0 = sh0->modes[0].r2;
    float y1_0 = sh0->modes[0].y1, y2_0 = sh0->modes[0].y2;
    float pl0 = sh0->pan_l, pr0 = sh0->pan_r;

    float c1 = sh1->modes[0].c1, r1 = sh1->modes[0].r2;
    float y1_1 = sh1->modes[0].y1, y2_1 = sh1->modes[0].y2;
    float pl1 = sh1->pan_l, pr1 = sh1->pan_r;

    float c2 = sh2->modes[0].c1, r2 = sh2->modes[0].r2;
    float y1_2 = sh2->modes[0].y1, y2_2 = sh2->modes[0].y2;
    float pl2 = sh2->pan_l, pr2 = sh2->pan_r;

    float c3 = sh3->modes[0].c1, r3 = sh3->modes[0].r2;
    float y1_3 = sh3->modes[0].y1, y2_3 = sh3->modes[0].y2;
    float pl3 = sh3->pan_l, pr3 = sh3->pan_r;

    uint32_t i = 0;
    for (; i + 1u < frames; i += 2u) {
        float y0a = c0 * y1_0 - r0 * y2_0;
        float y1a = c1 * y1_1 - r1 * y2_1;
        float y2a = c2 * y1_2 - r2 * y2_2;
        float y3a = c3 * y1_3 - r3 * y2_3;
        wet_l[i] += y0a * pl0 + y1a * pl1 + y2a * pl2 + y3a * pl3;
        wet_r[i] += y0a * pr0 + y1a * pr1 + y2a * pr2 + y3a * pr3;

        float y0b = c0 * y0a - r0 * y1_0;
        float y1b = c1 * y1a - r1 * y1_1;
        float y2b = c2 * y2a - r2 * y1_2;
        float y3b = c3 * y3a - r3 * y1_3;
        wet_l[i + 1u] += y0b * pl0 + y1b * pl1 + y2b * pl2 + y3b * pl3;
        wet_r[i + 1u] += y0b * pr0 + y1b * pr1 + y2b * pr2 + y3b * pr3;

        y2_0 = y0a; y1_0 = y0b;
        y2_1 = y1a; y1_1 = y1b;
        y2_2 = y2a; y1_2 = y2b;
        y2_3 = y3a; y1_3 = y3b;
    }
    for (; i < frames; i++) {
        float y0 = c0 * y1_0 - r0 * y2_0; y2_0 = y1_0; y1_0 = y0;
        float y1 = c1 * y1_1 - r1 * y2_1; y2_1 = y1_1; y1_1 = y1;
        float y2 = c2 * y1_2 - r2 * y2_2; y2_2 = y1_2; y1_2 = y2;
        float y3 = c3 * y1_3 - r3 * y2_3; y2_3 = y1_3; y1_3 = y3;
        wet_l[i] += y0 * pl0 + y1 * pl1 + y2 * pl2 + y3 * pl3;
        wet_r[i] += y0 * pr0 + y1 * pr1 + y2 * pr2 + y3 * pr3;
    }

    sh0->modes[0].y1 = y1_0; sh0->modes[0].y2 = y2_0;
    sh1->modes[0].y1 = y1_1; sh1->modes[0].y2 = y2_1;
    sh2->modes[0].y1 = y1_2; sh2->modes[0].y2 = y2_2;
    sh3->modes[0].y1 = y1_3; sh3->modes[0].y2 = y2_3;
}

/* 1-shard 1-mode kernel (remainder glass shards + quiet rock mode 0) */
static FX_RAMFUNC FX_NO_LDP void mode1_accum_ex(
    fx_shatter_shard_t *sh, const float *restrict ex,
    float *restrict wet_l, float *restrict wet_r, uint32_t frames)
{
    float c0 = sh->modes[0].c1, r0 = sh->modes[0].r2;
    float y1_0 = sh->modes[0].y1, y2_0 = sh->modes[0].y2;
    float pl = sh->pan_l, pr = sh->pan_r;

    uint32_t i = 0;
    for (; i + 3u < frames; i += 4u) {
        float y0a = ex[i + 0u] + c0 * y1_0 - r0 * y2_0;
        wet_l[i + 0u] += y0a * pl; wet_r[i + 0u] += y0a * pr;
        float y0b = ex[i + 1u] + c0 * y0a - r0 * y1_0;
        wet_l[i + 1u] += y0b * pl; wet_r[i + 1u] += y0b * pr;
        float y0c = ex[i + 2u] + c0 * y0b - r0 * y0a;
        wet_l[i + 2u] += y0c * pl; wet_r[i + 2u] += y0c * pr;
        float y0d = ex[i + 3u] + c0 * y0c - r0 * y0b;
        wet_l[i + 3u] += y0d * pl; wet_r[i + 3u] += y0d * pr;
        y2_0 = y0c; y1_0 = y0d;
    }
    for (; i < frames; i++) {
        float y0 = ex[i] + c0 * y1_0 - r0 * y2_0; y2_0 = y1_0; y1_0 = y0;
        wet_l[i] += y0 * pl; wet_r[i] += y0 * pr;
    }
    sh->modes[0].y1 = y1_0; sh->modes[0].y2 = y2_0;
}

static FX_RAMFUNC FX_NO_LDP void mode1_accum_ring(
    fx_shatter_shard_t *sh,
    float *restrict wet_l, float *restrict wet_r, uint32_t frames)
{
    float c0 = sh->modes[0].c1, r0 = sh->modes[0].r2;
    float y1_0 = sh->modes[0].y1, y2_0 = sh->modes[0].y2;
    float pl = sh->pan_l, pr = sh->pan_r;

    uint32_t i = 0;
    for (; i + 3u < frames; i += 4u) {
        float y0a = c0 * y1_0 - r0 * y2_0;
        wet_l[i + 0u] += y0a * pl; wet_r[i + 0u] += y0a * pr;
        float y0b = c0 * y0a - r0 * y1_0;
        wet_l[i + 1u] += y0b * pl; wet_r[i + 1u] += y0b * pr;
        float y0c = c0 * y0b - r0 * y0a;
        wet_l[i + 2u] += y0c * pl; wet_r[i + 2u] += y0c * pr;
        float y0d = c0 * y0c - r0 * y0b;
        wet_l[i + 3u] += y0d * pl; wet_r[i + 3u] += y0d * pr;
        y2_0 = y0c; y1_0 = y0d;
    }
    for (; i < frames; i++) {
        float y0 = c0 * y1_0 - r0 * y2_0; y2_0 = y1_0; y1_0 = y0;
        wet_l[i] += y0 * pl; wet_r[i] += y0 * pr;
    }
    sh->modes[0].y1 = y1_0; sh->modes[0].y2 = y2_0;
}

/* 1-shard 2-mode kernels (CERAMIC, WOOD, and ROCK ring-out) */
static FX_RAMFUNC FX_NO_LDP void mode2_accum_ex(
    fx_shatter_shard_t *sh, const float *restrict ex,
    float *restrict wet_l, float *restrict wet_r, uint32_t frames)
{
    float c0 = sh->modes[0].c1, r0 = sh->modes[0].r2;
    float y1_0 = sh->modes[0].y1, y2_0 = sh->modes[0].y2;
    float c1 = sh->modes[1].c1, r1 = sh->modes[1].r2, g1 = sh->modes[1].gain;
    float y1_1 = sh->modes[1].y1, y2_1 = sh->modes[1].y2;
    float pl = sh->pan_l, pr = sh->pan_r;

    uint32_t i = 0;
    for (; i + 3u < frames; i += 4u) {
        float e0 = ex[i + 0u];
        float y0a = e0 + c0 * y1_0 - r0 * y2_0;
        float y1a = g1 * e0 + c1 * y1_1 - r1 * y2_1;
        float sa = y0a + y1a;
        wet_l[i + 0u] += sa * pl; wet_r[i + 0u] += sa * pr;

        float e1 = ex[i + 1u];
        float y0b = e1 + c0 * y0a - r0 * y1_0;
        float y1b = g1 * e1 + c1 * y1a - r1 * y1_1;
        float sb = y0b + y1b;
        wet_l[i + 1u] += sb * pl; wet_r[i + 1u] += sb * pr;

        float e2 = ex[i + 2u];
        float y0c = e2 + c0 * y0b - r0 * y0a;
        float y1c = g1 * e2 + c1 * y1b - r1 * y1a;
        float sc = y0c + y1c;
        wet_l[i + 2u] += sc * pl; wet_r[i + 2u] += sc * pr;

        float e3 = ex[i + 3u];
        float y0d = e3 + c0 * y0c - r0 * y0b;
        float y1d = g1 * e3 + c1 * y1c - r1 * y1b;
        float sd = y0d + y1d;
        wet_l[i + 3u] += sd * pl; wet_r[i + 3u] += sd * pr;

        y2_0 = y0c; y1_0 = y0d;
        y2_1 = y1c; y1_1 = y1d;
    }
    for (; i < frames; i++) {
        float e = ex[i];
        float y0 = e + c0 * y1_0 - r0 * y2_0; y2_0 = y1_0; y1_0 = y0;
        float y1 = g1 * e + c1 * y1_1 - r1 * y2_1; y2_1 = y1_1; y1_1 = y1;
        float sum = y0 + y1;
        wet_l[i] += sum * pl; wet_r[i] += sum * pr;
    }
    sh->modes[0].y1 = y1_0; sh->modes[0].y2 = y2_0;
    sh->modes[1].y1 = y1_1; sh->modes[1].y2 = y2_1;
}

static FX_RAMFUNC FX_NO_LDP void mode2_accum_ring(
    fx_shatter_shard_t *sh,
    float *restrict wet_l, float *restrict wet_r, uint32_t frames)
{
    float c0 = sh->modes[0].c1, r0 = sh->modes[0].r2;
    float y1_0 = sh->modes[0].y1, y2_0 = sh->modes[0].y2;
    float c1 = sh->modes[1].c1, r1 = sh->modes[1].r2;
    float y1_1 = sh->modes[1].y1, y2_1 = sh->modes[1].y2;
    float pl = sh->pan_l, pr = sh->pan_r;

    uint32_t i = 0;
    for (; i + 3u < frames; i += 4u) {
        float y0a = c0 * y1_0 - r0 * y2_0;
        float y1a = c1 * y1_1 - r1 * y2_1;
        float sa = y0a + y1a;
        wet_l[i + 0u] += sa * pl; wet_r[i + 0u] += sa * pr;

        float y0b = c0 * y0a - r0 * y1_0;
        float y1b = c1 * y1a - r1 * y1_1;
        float sb = y0b + y1b;
        wet_l[i + 1u] += sb * pl; wet_r[i + 1u] += sb * pr;

        float y0c = c0 * y0b - r0 * y0a;
        float y1c = c1 * y1b - r1 * y1a;
        float sc = y0c + y1c;
        wet_l[i + 2u] += sc * pl; wet_r[i + 2u] += sc * pr;

        float y0d = c0 * y0c - r0 * y0b;
        float y1d = c1 * y1c - r1 * y1b;
        float sd = y0d + y1d;
        wet_l[i + 3u] += sd * pl; wet_r[i + 3u] += sd * pr;

        y2_0 = y0c; y1_0 = y0d;
        y2_1 = y1c; y1_1 = y1d;
    }
    for (; i < frames; i++) {
        float y0 = c0 * y1_0 - r0 * y2_0; y2_0 = y1_0; y1_0 = y0;
        float y1 = c1 * y1_1 - r1 * y2_1; y2_1 = y1_1; y1_1 = y1;
        float sum = y0 + y1;
        wet_l[i] += sum * pl; wet_r[i] += sum * pr;
    }
    sh->modes[0].y1 = y1_0; sh->modes[0].y2 = y2_0;
    sh->modes[1].y1 = y1_1; sh->modes[1].y2 = y2_1;
}

/* 1-shard 3-mode kernels (METAL) */
static FX_RAMFUNC FX_NO_LDP void mode3_accum_ex(
    fx_shatter_shard_t *sh, const float *restrict ex,
    float *restrict wet_l, float *restrict wet_r, uint32_t frames)
{
    float c0 = sh->modes[0].c1, r0 = sh->modes[0].r2;
    float y1_0 = sh->modes[0].y1, y2_0 = sh->modes[0].y2;
    float c1 = sh->modes[1].c1, r1 = sh->modes[1].r2, g1 = sh->modes[1].gain;
    float y1_1 = sh->modes[1].y1, y2_1 = sh->modes[1].y2;
    float c2 = sh->modes[2].c1, r2 = sh->modes[2].r2, g2 = sh->modes[2].gain;
    float y1_2 = sh->modes[2].y1, y2_2 = sh->modes[2].y2;
    float pl = sh->pan_l, pr = sh->pan_r;

    uint32_t i = 0;
    for (; i + 3u < frames; i += 4u) {
        float e0 = ex[i + 0u];
        float y0a = e0 + c0 * y1_0 - r0 * y2_0;
        float y1a = g1 * e0 + c1 * y1_1 - r1 * y2_1;
        float y2a = g2 * e0 + c2 * y1_2 - r2 * y2_2;
        float sa = y0a + y1a + y2a;
        wet_l[i + 0u] += sa * pl; wet_r[i + 0u] += sa * pr;

        float e1 = ex[i + 1u];
        float y0b = e1 + c0 * y0a - r0 * y1_0;
        float y1b = g1 * e1 + c1 * y1a - r1 * y1_1;
        float y2b = g2 * e1 + c2 * y2a - r2 * y1_2;
        float sb = y0b + y1b + y2b;
        wet_l[i + 1u] += sb * pl; wet_r[i + 1u] += sb * pr;

        float e2 = ex[i + 2u];
        float y0c = e2 + c0 * y0b - r0 * y0a;
        float y1c = g1 * e2 + c1 * y1b - r1 * y1a;
        float y2c = g2 * e2 + c2 * y2b - r2 * y2a;
        float sc = y0c + y1c + y2c;
        wet_l[i + 2u] += sc * pl; wet_r[i + 2u] += sc * pr;

        float e3 = ex[i + 3u];
        float y0d = e3 + c0 * y0c - r0 * y0b;
        float y1d = g1 * e3 + c1 * y1c - r1 * y1b;
        float y2d = g2 * e3 + c2 * y2c - r2 * y2b;
        float sd = y0d + y1d + y2d;
        wet_l[i + 3u] += sd * pl; wet_r[i + 3u] += sd * pr;

        y2_0 = y0c; y1_0 = y0d;
        y2_1 = y1c; y1_1 = y1d;
        y2_2 = y2c; y1_2 = y2d;
    }
    for (; i < frames; i++) {
        float e = ex[i];
        float y0 = e + c0 * y1_0 - r0 * y2_0; y2_0 = y1_0; y1_0 = y0;
        float y1 = g1 * e + c1 * y1_1 - r1 * y2_1; y2_1 = y1_1; y1_1 = y1;
        float y2 = g2 * e + c2 * y1_2 - r2 * y2_2; y2_2 = y1_2; y1_2 = y2;
        float sum = y0 + y1 + y2;
        wet_l[i] += sum * pl; wet_r[i] += sum * pr;
    }
    sh->modes[0].y1 = y1_0; sh->modes[0].y2 = y2_0;
    sh->modes[1].y1 = y1_1; sh->modes[1].y2 = y2_1;
    sh->modes[2].y1 = y1_2; sh->modes[2].y2 = y2_2;
}

static FX_RAMFUNC FX_NO_LDP void mode3_accum_ring(
    fx_shatter_shard_t *sh,
    float *restrict wet_l, float *restrict wet_r, uint32_t frames)
{
    float c0 = sh->modes[0].c1, r0 = sh->modes[0].r2;
    float y1_0 = sh->modes[0].y1, y2_0 = sh->modes[0].y2;
    float c1 = sh->modes[1].c1, r1 = sh->modes[1].r2;
    float y1_1 = sh->modes[1].y1, y2_1 = sh->modes[1].y2;
    float c2 = sh->modes[2].c1, r2 = sh->modes[2].r2;
    float y1_2 = sh->modes[2].y1, y2_2 = sh->modes[2].y2;
    float pl = sh->pan_l, pr = sh->pan_r;

    uint32_t i = 0;
    for (; i + 3u < frames; i += 4u) {
        float y0a = c0 * y1_0 - r0 * y2_0;
        float y1a = c1 * y1_1 - r1 * y2_1;
        float y2a = c2 * y1_2 - r2 * y2_2;
        float sa = y0a + y1a + y2a;
        wet_l[i + 0u] += sa * pl; wet_r[i + 0u] += sa * pr;

        float y0b = c0 * y0a - r0 * y1_0;
        float y1b = c1 * y1a - r1 * y1_1;
        float y2b = c2 * y2a - r2 * y1_2;
        float sb = y0b + y1b + y2b;
        wet_l[i + 1u] += sb * pl; wet_r[i + 1u] += sb * pr;

        float y0c = c0 * y0b - r0 * y0a;
        float y1c = c1 * y1b - r1 * y1a;
        float y2c = c2 * y2b - r2 * y2a;
        float sc = y0c + y1c + y2c;
        wet_l[i + 2u] += sc * pl; wet_r[i + 2u] += sc * pr;

        float y0d = c0 * y0c - r0 * y0b;
        float y1d = c1 * y1c - r1 * y1b;
        float y2d = c2 * y2c - r2 * y2b;
        float sd = y0d + y1d + y2d;
        wet_l[i + 3u] += sd * pl; wet_r[i + 3u] += sd * pr;

        y2_0 = y0c; y1_0 = y0d;
        y2_1 = y1c; y1_1 = y1d;
        y2_2 = y2c; y1_2 = y2d;
    }
    for (; i < frames; i++) {
        float y0 = c0 * y1_0 - r0 * y2_0; y2_0 = y1_0; y1_0 = y0;
        float y1 = c1 * y1_1 - r1 * y2_1; y2_1 = y1_1; y1_1 = y1;
        float y2 = c2 * y1_2 - r2 * y2_2; y2_2 = y1_2; y1_2 = y2;
        float sum = y0 + y1 + y2;
        wet_l[i] += sum * pl; wet_r[i] += sum * pr;
    }
    sh->modes[0].y1 = y1_0; sh->modes[0].y2 = y2_0;
    sh->modes[1].y1 = y1_1; sh->modes[1].y2 = y2_1;
    sh->modes[2].y1 = y1_2; sh->modes[2].y2 = y2_2;
}

/* 1-shard ROCK kernel with noise-modulated excitation (g1 folded into scales) */
static FX_RAMFUNC FX_NO_LDP void rock_accum_ex(
    fx_shatter_t *fx, fx_shatter_shard_t *sh, int shard_idx,
    const float *restrict ex,
    float *restrict wet_l, float *restrict wet_r, uint32_t frames)
{
    float c0 = sh->modes[0].c1, r0 = sh->modes[0].r2;
    float y1_0 = sh->modes[0].y1, y2_0 = sh->modes[0].y2;
    float c1 = sh->modes[1].c1, r1 = sh->modes[1].r2;
    float y1_1 = sh->modes[1].y1, y2_1 = sh->modes[1].y2;
    float pl = sh->pan_l, pr = sh->pan_r;

    const float g1 = sh->modes[1].gain;
    const float g1_dc = g1 * 0.35f;
    const float g1_n  = g1 * (0.85f * (1.0f / 2147483648.0f));
    uint32_t rng = fx->rng + (uint32_t)shard_idx * 2654435761u;
    if (rng == 0u) rng = 0x9E3779B9u;

    uint32_t i = 0;
    for (; i + 3u < frames; i += 4u) {
        float e0 = ex[i + 0u];
        float y0a = e0 + c0 * y1_0 - r0 * y2_0;
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        float y1a = e0 * (g1_dc + (float)(int32_t)rng * g1_n) + c1 * y1_1 - r1 * y2_1;
        float sa = y0a + y1a;
        wet_l[i + 0u] += sa * pl; wet_r[i + 0u] += sa * pr;

        float e1 = ex[i + 1u];
        float y0b = e1 + c0 * y0a - r0 * y1_0;
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        float y1b = e1 * (g1_dc + (float)(int32_t)rng * g1_n) + c1 * y1a - r1 * y1_1;
        float sb = y0b + y1b;
        wet_l[i + 1u] += sb * pl; wet_r[i + 1u] += sb * pr;

        float e2 = ex[i + 2u];
        float y0c = e2 + c0 * y0b - r0 * y0a;
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        float y1c = e2 * (g1_dc + (float)(int32_t)rng * g1_n) + c1 * y1b - r1 * y1a;
        float sc = y0c + y1c;
        wet_l[i + 2u] += sc * pl; wet_r[i + 2u] += sc * pr;

        float e3 = ex[i + 3u];
        float y0d = e3 + c0 * y0c - r0 * y0b;
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        float y1d = e3 * (g1_dc + (float)(int32_t)rng * g1_n) + c1 * y1c - r1 * y1b;
        float sd = y0d + y1d;
        wet_l[i + 3u] += sd * pl; wet_r[i + 3u] += sd * pr;

        y2_0 = y0c; y1_0 = y0d;
        y2_1 = y1c; y1_1 = y1d;
    }
    for (; i < frames; i++) {
        float e = ex[i];
        float y0 = e + c0 * y1_0 - r0 * y2_0; y2_0 = y1_0; y1_0 = y0;
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        float y1 = e * (g1_dc + (float)(int32_t)rng * g1_n) + c1 * y1_1 - r1 * y2_1;
        y2_1 = y1_1; y1_1 = y1;
        float sum = y0 + y1;
        wet_l[i] += sum * pl; wet_r[i] += sum * pr;
    }
    sh->modes[0].y1 = y1_0; sh->modes[0].y2 = y2_0;
    sh->modes[1].y1 = y1_1; sh->modes[1].y2 = y2_1;
    fx->rng = rng;
}

static inline void modal_render_one(fx_shatter_t *fx, fx_shatter_shard_t *sh,
                                    int shard_idx, const float *ex, int has_ex,
                                    float *wet_l, float *wet_r, uint32_t frames)
{
    if (sh->is_rock) {
        if (!has_ex) {
            float m1_state = fast_fabsf(sh->modes[1].y1) + fast_fabsf(sh->modes[1].y2);
            if (m1_state < FX_SHAT_ROCK_SILENCE) {
                sh->modes[1].y1 = 0.0f;
                sh->modes[1].y2 = 0.0f;
                mode1_accum_ring(sh, wet_l, wet_r, frames);
            } else {
                /* Zero excitation -> pure 2-mode ring-out (no RNG needed) */
                mode2_accum_ring(sh, wet_l, wet_r, frames);
            }
        } else {
            float burst_peak = fast_fabsf(sh->modes[1].y1) + fast_fabsf(sh->modes[1].y2);
            if (burst_peak < FX_SHAT_ROCK_SILENCE) {
                for (uint32_t i = 0; i < frames; i++) {
                    float ae = fast_fabsf(ex[i]);
                    if (ae > burst_peak) burst_peak = ae;
                }
            }
            if (burst_peak < FX_SHAT_ROCK_SILENCE) {
                sh->modes[1].y1 = 0.0f;
                sh->modes[1].y2 = 0.0f;
                mode1_accum_ex(sh, ex, wet_l, wet_r, frames);
            } else {
                rock_accum_ex(fx, sh, shard_idx, ex, wet_l, wet_r, frames);
            }
        }
        return;
    }

    if (sh->num_modes <= 1u) {
        if (has_ex) mode1_accum_ex(sh, ex, wet_l, wet_r, frames);
        else        mode1_accum_ring(sh, wet_l, wet_r, frames);
    } else if (sh->num_modes == 2u) {
        if (has_ex) mode2_accum_ex(sh, ex, wet_l, wet_r, frames);
        else        mode2_accum_ring(sh, wet_l, wet_r, frames);
    } else {
        if (has_ex) mode3_accum_ex(sh, ex, wet_l, wet_r, frames);
        else        mode3_accum_ring(sh, wet_l, wet_r, frames);
    }
}

/* Public 1-mode glass render (compatible with direct bench/test callers) */
FX_RAMFUNC FX_NO_LDP void fx_shatter_glass_render(
    fx_shatter_t *restrict fx,
    const float (*restrict ex_buf)[FX_SHATTER_BLOCK],
    float *restrict wet_l,
    float *restrict wet_r,
    uint32_t frames)
{
    for (uint32_t i = 0; i < frames; i++) {
        wet_l[i] = 0.0f;
        wet_r[i] = 0.0f;
    }

    int max_shards = fx->params.eco ? FX_SHATTER_ECO_SHARDS : FX_SHATTER_MAX_SHARDS;
    int ring_idx[FX_SHATTER_MAX_SHARDS];
    int ex_idx[FX_SHATTER_MAX_SHARDS];
    int nr = 0;
    int ne = 0;

    for (int s = 0; s < max_shards; s++) {
        if (!fx->shards[s].active) continue;
        if (fx->shards[s].ex_silent || !ex_buf) {
            ring_idx[nr++] = s;
        } else {
            ex_idx[ne++] = s;
        }
    }

    int k = 0;
    for (; k + 4 <= ne; k += 4) {
        int s0 = ex_idx[k + 0], s1 = ex_idx[k + 1];
        int s2 = ex_idx[k + 2], s3 = ex_idx[k + 3];
        glass_accum_4_ex(&fx->shards[s0], &fx->shards[s1],
                         &fx->shards[s2], &fx->shards[s3],
                         ex_buf[s0], ex_buf[s1], ex_buf[s2], ex_buf[s3],
                         wet_l, wet_r, frames);
    }
    for (; k < ne; k++) {
        int s = ex_idx[k];
        mode1_accum_ex(&fx->shards[s], ex_buf[s], wet_l, wet_r, frames);
    }

    k = 0;
    for (; k + 4 <= nr; k += 4) {
        glass_accum_4_ring(&fx->shards[ring_idx[k + 0]],
                           &fx->shards[ring_idx[k + 1]],
                           &fx->shards[ring_idx[k + 2]],
                           &fx->shards[ring_idx[k + 3]],
                           wet_l, wet_r, frames);
    }
    for (; k < nr; k++) {
        mode1_accum_ring(&fx->shards[ring_idx[k]], wet_l, wet_r, frames);
    }
}

/* Public multi-mode render (compatible with direct bench/test callers) */
FX_RAMFUNC FX_NO_LDP void fx_shatter_modal_render(
    fx_shatter_t *restrict fx,
    const float (*restrict ex_buf)[FX_SHATTER_BLOCK],
    float *restrict wet_l,
    float *restrict wet_r,
    uint32_t frames)
{
    for (uint32_t i = 0; i < frames; i++) {
        wet_l[i] = 0.0f;
        wet_r[i] = 0.0f;
    }

    int max_shards = fx->params.eco ? FX_SHATTER_ECO_SHARDS : FX_SHATTER_MAX_SHARDS;
    int rock_shards = 0;

    for (int s = 0; s < max_shards; s++) {
        fx_shatter_shard_t *sh = &fx->shards[s];
        if (!sh->active) continue;
        if (sh->is_rock) {
            if (rock_shards >= FX_SHATTER_ECO_SHARDS) continue;
            rock_shards++;
        }
        int has_ex = (!sh->ex_silent && ex_buf != NULL);
        modal_render_one(fx, sh, s, has_ex ? ex_buf[s] : NULL, has_ex,
                         wet_l, wet_r, frames);
    }
}

/* =========================================================================
 * Block preparation: input history, onset detector, per-shard excitation
 * ========================================================================= */

static void shatter_prepare_input(fx_shatter_t *fx,
                                  const float *in_l, const float *in_r,
                                  uint32_t frames)
{
    shatter_cache_sr(fx);

    const float c_fast = fx->c_fast;
    const float c_slow = fx->c_slow;
    const float thresh_ratio = 1.8f + (1.0f - clampf(fx->params.threshold, 0.05f, 0.95f)) * 4.5f;
    const uint32_t lock_samples = fx->lock_samples;
    const int rate_on = (fx->params.rate > 0.001f && !fx->params.freeze);

    float env_fast = fx->env_fast;
    float env_slow = fx->env_slow;
    float prev_ratio = fx->prev_ratio;
    uint32_t refractory = fx->refractory;
    uint32_t rate_timer = fx->rate_timer;
    uint32_t hist_pos = fx->hist_pos;
    int16_t *hist = fx->hist;

    /* Fast contiguous history write when block does not cross ring wrap */
    uint32_t hp = hist_pos & FX_SHAT_HIST_MASK;
    int contiguous = (hp + frames <= FX_SHATTER_HIST_FRAMES);

    for (uint32_t i = 0; i < frames; i++) {
        float m = 0.5f * (in_l[i] + in_r[i]);
        int32_t q = (int32_t)(clampf(m, -1.0f, 1.0f) * 32767.0f);
        if (contiguous) {
            hist[hp + i] = (int16_t)q;
        } else {
            hist[(hist_pos + i) & FX_SHAT_HIST_MASK] = (int16_t)q;
        }

        float a = fast_fabsf(m);
        env_fast += c_fast * (a - env_fast);
        env_slow += c_slow * (a - env_slow);

        if (refractory > 0u) {
            refractory--;
        } else if (env_fast > 0.004f) {
            float rhs = thresh_ratio * (env_slow + 0.002f);
            int above = (env_fast > rhs);
            if (above && prev_ratio <= thresh_ratio) {
                refractory = lock_samples;
                fx->hist_pos = hist_pos + i + 1u;
                fx_shatter_trigger(fx, clampf(env_fast * 2.5f, 0.15f, 1.2f), 0u);
            }
            prev_ratio = above ? (thresh_ratio + 1.0f) : 0.0f;
        } else {
            prev_ratio = 1.0f;
        }

        if (rate_on) {
            if (rate_timer > 0u) {
                rate_timer--;
            } else {
                float base_period = fx->sr / clampf(fx->params.rate, 0.05f, 20.0f);
                float jit = clampf(fx->params.rate_jitter, 0.0f, 1.0f);
                float mult = 1.0f + (rand_f01(&fx->rng) - 0.5f) * 1.4f * jit;
                if (mult < 0.25f) mult = 0.25f;
                rate_timer = (uint32_t)(base_period * mult);
                fx->hist_pos = hist_pos + i + 1u;
                fx_shatter_trigger(fx, 0.70f + 0.30f * rand_f01(&fx->rng), 0u);
            }
        }
    }

    fx->hist_pos = hist_pos + frames;
    fx->env_fast = env_fast;
    fx->env_slow = env_slow;
    fx->prev_ratio = prev_ratio;
    fx->refractory = refractory;
    fx->rate_timer = rate_timer;
}

/* Prepare one shard's excitation into SRAM `ex_dst` (only written if return == 1).
 * Returns 1 if `ex_dst` contains non-zero excitation, 0 if guaranteed all-zero. */
static int shatter_prepare_shard_ex(fx_shatter_t *fx,
                                    fx_shatter_shard_t *sh,
                                    float *restrict ex_dst,
                                    uint32_t frames,
                                    float slice_gain,
                                    float click_gain,
                                    float bounce_p,
                                    float e_rest,
                                    float scatter)
{
    /* Flush denormals & measure tail energy once per block */
    float energy_state = 0.0f;
    for (int m = 0; m < (int)sh->num_modes; m++) {
        float y1 = sh->modes[m].y1;
        float y2 = sh->modes[m].y2;
        if (fast_fabsf(y1) < 1e-12f) { y1 = 0.0f; sh->modes[m].y1 = 0.0f; }
        if (fast_fabsf(y2) < 1e-12f) { y2 = 0.0f; sh->modes[m].y2 = 0.0f; }
        energy_state += fast_fabsf(y1) + fast_fabsf(y2);
    }

    const int16_t *snap = fx->snap[sh->snap_slot];
    const uint16_t slen = sh->exc_len;
    const uint16_t fade = (slen > 88u) ? 44u : (uint16_t)(slen >> 2);
    const float inv_fade = 1.0f / (float)(fade + 1u);

    int bounce_in_block = (bounce_p > 0.01f && sh->bounce_timer > 0u && sh->bounce_timer <= frames);

    if (!bounce_in_block) {
        if (bounce_p > 0.01f && sh->bounce_timer > frames) {
            sh->bounce_timer -= frames;
        }

        /* Case 1: still waiting on initial fracture delay */
        if (sh->delay_samples >= frames) {
            sh->delay_samples = (uint16_t)(sh->delay_samples - frames);
            sh->ex_silent = 1u;
            return 0;
        }

        uint32_t start_i = sh->delay_samples;
        sh->delay_samples = 0u;
        uint32_t rem = frames - start_i;

        /* Case 2: excitation already finished -> pure ring-out */
        if (sh->exc_pos >= slen) {
            sh->ex_silent = 1u;
            if (sh->bounce_timer == 0u && energy_state < 1e-6f) {
                sh->active = 0u;
            }
            return 0;
        }

        /* Case 3: pure glint click (slice_gain == 0) -> only exc_pos 0..1 non-zero */
        if (slice_gain <= 0.0f) {
            if (sh->exc_pos >= 2u) {
                uint32_t adv = sh->exc_pos + rem;
                sh->exc_pos = (adv < slen) ? (uint16_t)adv : slen;
                sh->ex_silent = 1u;
                if (sh->exc_pos >= slen && sh->bounce_timer == 0u && energy_state < 1e-6f) {
                    sh->active = 0u;
                }
                return 0;
            }
            memset(ex_dst, 0, frames * sizeof(float));
            float cl_base = sh->modes[0].gain * sh->exc_amp * (click_gain * 0.45f);
            uint32_t i = start_i;
            if (sh->exc_pos == 0u && i < frames) {
                ex_dst[i++] = cl_base;
                sh->exc_pos = 1u;
            }
            if (sh->exc_pos == 1u && i < frames && 1u < slen) {
                ex_dst[i++] = cl_base * 0.35f;
                sh->exc_pos = 2u;
            }
            if (i < frames) {
                uint32_t adv = sh->exc_pos + (frames - i);
                sh->exc_pos = (adv < slen) ? (uint16_t)adv : slen;
            }
            sh->ex_silent = 0u;
            return 1;
        }

        /* Case 4: windowed input slice (+ optional 2-sample click) */
        for (uint32_t i = 0; i < start_i; i++) ex_dst[i] = 0.0f;

        uint32_t avail = (uint32_t)(slen - sh->exc_pos);
        uint32_t count = (rem < avail) ? rem : avail;
        uint32_t ep0 = sh->exc_pos;
        float base_g = sh->modes[0].gain * sh->exc_amp;
        float sl_scale = base_g * slice_gain * (0.12f / 32768.0f);
        float cl_scale = base_g * click_gain * 0.45f;

        if (ep0 >= (uint32_t)fade && ep0 >= 2u && (ep0 + count) <= (uint32_t)(slen - fade)) {
            /* Flat window interior: completely branchless */
            const int16_t *src = &snap[ep0];
            float *dst = &ex_dst[start_i];
            for (uint32_t k = 0; k < count; k++) {
                dst[k] = (float)src[k] * sl_scale;
            }
        } else {
            for (uint32_t k = 0; k < count; k++) {
                uint32_t ep = ep0 + k;
                float sl = (float)snap[ep] * sl_scale;
                if (ep < (uint32_t)fade) {
                    sl *= (float)(ep + 1u) * inv_fade;
                } else if (ep >= (uint32_t)(slen - fade)) {
                    sl *= (float)(slen - ep) * inv_fade;
                }
                if (ep == 0u) sl += cl_scale;
                else if (ep == 1u) sl += cl_scale * 0.35f;
                ex_dst[start_i + k] = sl;
            }
        }

        for (uint32_t i = start_i + count; i < frames; i++) ex_dst[i] = 0.0f;
        sh->exc_pos = (uint16_t)(ep0 + count);
        sh->ex_silent = 0u;
        return 1;
    }

    /* Rare path: bounce triggers inside this 32-sample block */
    memset(ex_dst, 0, frames * sizeof(float));
    int has_ex = 0;
    const float e2 = e_rest * e_rest;
    float base_g = sh->modes[0].gain * sh->exc_amp;
    float sl_scale = base_g * slice_gain * (0.12f / 32768.0f);
    float cl_scale = base_g * click_gain * 0.45f;

    for (uint32_t i = 0; i < frames; i++) {
        if (sh->bounce_timer > 0u) {
            sh->bounce_timer--;
            if (sh->bounce_timer == 0u && !fx->params.freeze) {
                sh->energy *= e2;
                sh->bounce_dt_ms *= e_rest;
                if (sh->energy >= FX_SHAT_BOUNCE_STOP_E && sh->bounce_dt_ms >= 5.0f) {
                    sh->exc_pos = 0u;
                    sh->exc_amp = sh->energy;

                    /* Pan scatter on bounce */
                    float pan = clampf((rand_f01(&fx->rng) - 0.5f) * scatter * 1.18f, -0.5f, 0.5f);
                    float ang = (pan + 0.5f) * (FX_SHAT_PI * 0.5f);
                    sh->pan_l = fast_cosf(ang);
                    sh->pan_r = fast_sinf(ang);

                    /* Slight pitch drift (up to +-10 cents): 2nd-order exp(x) is <1e-7 err */
                    float cents = (rand_f01(&fx->rng) - 0.5f) * 20.0f * scatter;
                    float x = cents * (0.69314718f / 1200.0f);
                    sh->f0_hz = sh->base_f0_hz * (1.0f + x * (1.0f + 0.5f * x));
                    shard_update_coeffs(fx, sh);

                    base_g = sh->modes[0].gain * sh->exc_amp;
                    sl_scale = base_g * slice_gain * (0.12f / 32768.0f);
                    cl_scale = base_g * click_gain * 0.45f;

                    float jit_dt = 1.0f + (rand_f01(&fx->rng) - 0.5f) * 0.25f * scatter;
                    sh->bounce_timer = (uint32_t)(sh->bounce_dt_ms * jit_dt * 0.001f * fx->sr);
                    if (sh->bounce_timer < 1u) sh->bounce_timer = 1u;
                } else {
                    sh->bounce_timer = 0u;
                }
            }
        }

        if (sh->delay_samples > 0u) {
            sh->delay_samples--;
            continue;
        }

        if (sh->exc_pos < slen) {
            uint32_t ep = sh->exc_pos;
            float val = 0.0f;
            if (slice_gain > 0.0f) {
                float sl = (float)snap[ep] * sl_scale;
                if (ep < (uint32_t)fade) {
                    sl *= (float)(ep + 1u) * inv_fade;
                } else if (ep >= (uint32_t)(slen - fade)) {
                    sl *= (float)(slen - ep) * inv_fade;
                }
                val = sl;
            }
            if (ep == 0u) val += cl_scale;
            else if (ep == 1u) val += cl_scale * 0.35f;
            if (val != 0.0f) {
                ex_dst[i] = val;
                has_ex = 1;
            }
            sh->exc_pos++;
        }
    }

    if (sh->delay_samples == 0u && sh->exc_pos >= slen
        && sh->bounce_timer == 0u && energy_state < 1e-6f && !has_ex) {
        sh->active = 0u;
    }
    sh->ex_silent = (uint8_t)(has_ex ? 0u : 1u);
    return has_ex;
}

void fx_shatter_process(fx_shatter_t *fx,
                        const float *in_l, const float *in_r,
                        float *out_l, float *out_r,
                        uint32_t frames)
{
    if (!fx || !in_l || !in_r || !out_l || !out_r || frames == 0u) return;

    float mix = clampf(fx->params.mix, 0.0f, 1.0f);
    if (mix <= 0.0f) {
        if (out_l != in_l) memcpy(out_l, in_l, frames * sizeof(float));
        if (out_r != in_r) memcpy(out_r, in_r, frames * sizeof(float));
        return;
    }

    float wet_l[FX_SHATTER_BLOCK];
    float wet_r[FX_SHATTER_BLOCK];
    const float dry_g = 1.0f - mix;
    const float wet_g = mix;
    const float shat_amt = clampf(fx->params.shatter, 0.0f, 1.0f);
    const float glint = clampf(fx->params.glint, 0.0f, 1.0f);
    const float slice_gain = 1.0f - glint;
    const float click_gain = glint;
    const float bounce_p = clampf(fx->params.bounce, 0.0f, 1.0f);
    const float e_rest = 0.30f + bounce_p * 0.55f;
    const float scatter = clampf(fx->params.scatter, 0.0f, 1.0f);
    const int max_shards = shatter_max_shards(fx);
    const int is_glass = (fx->params.material == FX_SHATTER_MAT_GLASS);

    uint32_t pos = 0u;
    while (pos < frames) {
        uint32_t n = frames - pos;
        if (n > FX_SHATTER_BLOCK) n = FX_SHATTER_BLOCK;

        shatter_prepare_input(fx, &in_l[pos], &in_r[pos], n);

        if (shat_amt <= 0.0f) {
            for (uint32_t i = 0; i < n; i++) {
                out_l[pos + i] = in_l[pos + i];
                out_r[pos + i] = in_r[pos + i];
            }
            pos += n;
            continue;
        }

        int any_active = 0;

        if (is_glass) {
            int ring_idx[FX_SHATTER_MAX_SHARDS];
            int ex_idx[4];
            int nr = 0;
            int ne = 0;

            for (int s = 0; s < max_shards; s++) {
                fx_shatter_shard_t *sh = &fx->shards[s];
                if (!sh->active) continue;

                int has_ex = shatter_prepare_shard_ex(fx, sh, s_ex_sram[ne], n,
                                                      slice_gain, click_gain,
                                                      bounce_p, e_rest, scatter);
                if (!sh->active) continue;

                if (!any_active) {
                    for (uint32_t i = 0; i < n; i++) {
                        wet_l[i] = 0.0f;
                        wet_r[i] = 0.0f;
                    }
                    any_active = 1;
                }

                if (has_ex) {
                    ex_idx[ne++] = s;
                    if (ne == 4) {
                        glass_accum_4_ex(&fx->shards[ex_idx[0]], &fx->shards[ex_idx[1]],
                                         &fx->shards[ex_idx[2]], &fx->shards[ex_idx[3]],
                                         s_ex_sram[0], s_ex_sram[1],
                                         s_ex_sram[2], s_ex_sram[3],
                                         wet_l, wet_r, n);
                        ne = 0;
                    }
                } else {
                    ring_idx[nr++] = s;
                }
            }

            for (int k = 0; k < ne; k++) {
                mode1_accum_ex(&fx->shards[ex_idx[k]], s_ex_sram[k], wet_l, wet_r, n);
            }
            int k = 0;
            for (; k + 4 <= nr; k += 4) {
                glass_accum_4_ring(&fx->shards[ring_idx[k + 0]],
                                   &fx->shards[ring_idx[k + 1]],
                                   &fx->shards[ring_idx[k + 2]],
                                   &fx->shards[ring_idx[k + 3]],
                                   wet_l, wet_r, n);
            }
            for (; k < nr; k++) {
                mode1_accum_ring(&fx->shards[ring_idx[k]], wet_l, wet_r, n);
            }
        } else {
            int rock_shards = 0;
            for (int s = 0; s < max_shards; s++) {
                fx_shatter_shard_t *sh = &fx->shards[s];
                if (!sh->active) continue;

                int has_ex = shatter_prepare_shard_ex(fx, sh, s_ex_sram[0], n,
                                                      slice_gain, click_gain,
                                                      bounce_p, e_rest, scatter);
                if (!sh->active) continue;

                if (sh->is_rock) {
                    if (rock_shards >= FX_SHATTER_ECO_SHARDS) continue;
                    rock_shards++;
                }

                if (!any_active) {
                    for (uint32_t i = 0; i < n; i++) {
                        wet_l[i] = 0.0f;
                        wet_r[i] = 0.0f;
                    }
                    any_active = 1;
                }

                modal_render_one(fx, sh, s, has_ex ? s_ex_sram[0] : NULL, has_ex,
                                 wet_l, wet_r, n);
            }
        }

        if (!any_active) {
            for (uint32_t i = 0; i < n; i++) {
                out_l[pos + i] = dry_g * in_l[pos + i];
                out_r[pos + i] = dry_g * in_r[pos + i];
            }
        } else {
            for (uint32_t i = 0; i < n; i++) {
                float ol = dry_g * in_l[pos + i] + wet_g * wet_l[i];
                float or_ = dry_g * in_r[pos + i] + wet_g * wet_r[i];
                if (!isfinite(ol)) ol = 0.0f;
                if (!isfinite(or_)) or_ = 0.0f;
                out_l[pos + i] = ol;
                out_r[pos + i] = or_;
            }
        }
        pos += n;
    }
}
