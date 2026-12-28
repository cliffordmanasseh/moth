#include "sample.h"
#include "sample_sinc_table.h"
#include "../engine.h"
#include "../dsp.h"
#include "../dsp_lut.h"
#include "../ram.h"
#include "../env_curve.h"
#include "../env_ext.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>

/* Control/block-rate code is compiled for size on the board (flash is the
 * scarce resource); the per-sample loops stay in .ramfunc and are not
 * affected by this. */
#if defined(__arm__)
#define SMP_COLD __attribute__((optimize("Os")))
#else
#define SMP_COLD
#endif

/* ------------------------------------------------------------- parameters --- */

static const engine_param_info_t sample_param_info[SMP_PARAM_COUNT] = {
    { SMP_PARAM_SAMPLE,        ENGINE_PARAM_DISCRETE,   0.0f,   63.0f,   0.0f,  "sample", "" },
    { SMP_PARAM_SLICE,         ENGINE_PARAM_DISCRETE,   0.0f,   16.0f,   0.0f,  "slice", "" },
    { SMP_PARAM_TUNE,          ENGINE_PARAM_CONTINUOUS, -24.0f,  24.0f,   0.0f,  "tune", "st" },
    { SMP_PARAM_FINE,          ENGINE_PARAM_CONTINUOUS, -100.0f, 100.0f,  0.0f,  "fine", "ct" },
    { SMP_PARAM_START,         ENGINE_PARAM_CONTINUOUS, 0.0f,   0.95f,   0.0f,  "start", "" },
    { SMP_PARAM_END,           ENGINE_PARAM_CONTINUOUS, 0.05f,  1.0f,    1.0f,  "end", "" },
    { SMP_PARAM_REVERSE,       ENGINE_PARAM_DISCRETE,   0.0f,   1.0f,    0.0f,  "reverse", "" },
    { SMP_PARAM_LOOP_MODE,     ENGINE_PARAM_DISCRETE,   0.0f,   2.0f,    0.0f,  "loop_mode", "OFF/FWD/P-PONG" },
    { SMP_PARAM_LEVEL,         ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.88f, "level", "" },
    { SMP_PARAM_LOOP_START,    ENGINE_PARAM_CONTINUOUS, 0.0f,   0.9f,    0.20f, "loop_start", "" },
    { SMP_PARAM_LOOP_END,      ENGINE_PARAM_CONTINUOUS, 0.1f,   1.0f,    0.78f, "loop_end", "" },
    { SMP_PARAM_LOOP_XFADE,    ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.22f, "loop_xfade", "" },
    { SMP_PARAM_AUTO_SLICE,    ENGINE_PARAM_DISCRETE,   0.0f,   4.0f,    0.0f,  "auto_slice", "OFF/4/8/16/TRANS" },
    { SMP_PARAM_ECO,           ENGINE_PARAM_DISCRETE,   0.0f,   1.0f,    0.0f,  "eco", "" },
    { SMP_PARAM_ATTACK,        ENGINE_PARAM_CONTINUOUS, 0.001f, 2.0f,    0.004f, "attack", "s" },
    { SMP_PARAM_DECAY,         ENGINE_PARAM_CONTINUOUS, 0.02f,  3.5f,    0.65f, "decay", "s" },
    { SMP_PARAM_SUSTAIN,       ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.72f, "sustain", "" },
    { SMP_PARAM_RELEASE,       ENGINE_PARAM_CONTINUOUS, 0.01f,  3.5f,    0.38f, "release", "s" },
    { SMP_PARAM_HOLD,          ENGINE_PARAM_CONTINUOUS, 0.0f,   1.5f,    0.24f, "hold", "s" },
    { SMP_PARAM_ATTACK_SNAP,   ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.5f,  "attack_snap", "" },
    { SMP_PARAM_RELEASE_SNAP,  ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.38f, "release_snap", "" },
    { SMP_PARAM_TIME_SCALE,    ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.5f,  "time_scale", "x" },
    { SMP_PARAM_INVERT,        ENGINE_PARAM_DISCRETE,   0.0f,   1.0f,    0.0f,  "invert", "" },
    { SMP_PARAM_ENV_SLOT,      ENGINE_PARAM_DISCRETE,   0.0f,   1.0f,    0.0f,  "env_slot", "internal" },
    { SMP_PARAM_VEL_AMP,       ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.72f, "vel_amp", "" },
    { SMP_PARAM_VEL_START,     ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.18f, "vel_start", "" },
    { SMP_PARAM_CHOKE,         ENGINE_PARAM_DISCRETE,   0.0f,   16.0f,   0.0f,  "choke", "" },
    { SMP_PARAM_RAND,          ENGINE_PARAM_DISCRETE,   0.0f,  100.0f,   0.0f,  "rand", "" },
    { SMP_PARAM_GRAIN_SIZE,    ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.0f,  "grain_size", "" },
    { SMP_PARAM_GRAIN_SCAN,    ENGINE_PARAM_CONTINUOUS, -2.0f,  2.0f,    1.0f,  "grain_scan", "x" },
    { SMP_PARAM_GRAIN_SPRAY,   ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.0f,  "grain_spray", "" },
    { SMP_PARAM_GRAIN_JITTER,  ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.0f,  "grain_jitter", "" },
    { SMP_PARAM_GRAIN_SHAPE,   ENGINE_PARAM_CONTINUOUS, 0.0f,   1.0f,    0.25f, "grain_shape", "" },
};

/* ------------------------------------------------------------ sample pool --- */

#define SAMPLE_POOL_MAX_WORDS (6u * 1024u * 1024u) /* 6M samples = 12 MiB */

#if defined(__arm__)
#define SAMPLE_POOL_SECTION __attribute__((section(".sample_bss"), aligned(16)))
#define SAMPLE_ENTRY_SECTION __attribute__((section(".project_bss"), aligned(16)))
#else
#define SAMPLE_POOL_SECTION
#define SAMPLE_ENTRY_SECTION
#endif

SAMPLE_POOL_SECTION
static int16_t s_pool_pcm[SAMPLE_POOL_MAX_WORDS];

SAMPLE_ENTRY_SECTION
static sample_entry_t s_entries[SAMPLE_POOL_MAX_SAMPLES];
static uint32_t s_pool_allocated_words = 0;
static int s_pool_count = 0;

/* 31-tap linear-phase symmetric FIR decimation filter (fc = 9500 Hz,
 * stopband > 45 dB).  Taps 0..15 store the centre tap and one side. */
static const float s_dec_taps[16] = {
     0.43024171f, 0.30727486f, 0.06425087f, -0.07683269f,
    -0.05145556f, 0.02279651f, 0.03485702f, -0.00133112f,
    -0.01927237f, -0.00527311f, 0.00812187f,  0.00490243f,
    -0.00226414f, -0.00278260f, 0.00020358f,  0.00168360f,
};

static int16_t s_silent_pcm[32];
static const sample_entry_t s_silent_entry = {
    .pcm = s_silent_pcm,
    .pcm_dec = s_silent_pcm,
    .frames = 32,
    .dec_frames = 16,
    .channels = 1,
    .root_note = 60,
    .in_use = 1,
    .sample_rate = 44100.0f,
    .slice_count = 1,
    .slices = { { 0, 32 } }
};

static _Atomic uint32_t s_pool_gen;

void sample_pool_reset(void)
{
    s_pool_allocated_words = 0;
    s_pool_count = 0;
    memset(s_entries, 0, sizeof s_entries);
    atomic_fetch_add_explicit(&s_pool_gen, 1u, memory_order_release);
}

int sample_pool_count(void)
{
    return s_pool_count;
}

uint32_t sample_pool_bytes_used(void)
{
    return s_pool_allocated_words * (uint32_t)sizeof(int16_t);
}

uint32_t sample_pool_bytes_total(void)
{
    return (uint32_t)SAMPLE_POOL_MAX_WORDS * (uint32_t)sizeof(int16_t);
}

static uint32_t entry_words(const sample_entry_t *e)
{
    uint32_t full = e->frames * (uint32_t)e->channels;
    uint32_t dec = e->dec_frames * (uint32_t)e->channels;

    return e->eco ? dec : full + dec;
}

const sample_entry_t *sample_pool_get(int id)
{
    if (id >= 0 && id < SAMPLE_POOL_MAX_SAMPLES && s_entries[id].in_use)
        return &s_entries[id];
    if (id == 0 && s_pool_count > 0 && s_entries[0].in_use)
        return &s_entries[0];
    return &s_silent_entry;
}

sample_entry_t *sample_pool_get_mut(int id)
{
    if (id >= 0 && id < SAMPLE_POOL_MAX_SAMPLES && s_entries[id].in_use)
        return &s_entries[id];
    return NULL;
}

/* ------------------------------------------------------- transient slicing --- */

SMP_COLD int sample_pool_detect_transients(int id, uint32_t *starts, int max_slices)
{
    const sample_entry_t *e = sample_pool_get(id);
    uint32_t win = 64, hop = 32;
    uint32_t pos, last, min_gap;
    float prev;
    int count = 1;

    if (!starts || !e || !e->pcm || e->frames < win * 2u) return -1;
    if (max_slices < 2) max_slices = 2;
    if (max_slices > SAMPLE_MAX_SLICES) max_slices = SAMPLE_MAX_SLICES;
    min_gap = e->frames / (uint32_t)max_slices;
    if (min_gap < win) min_gap = win;
    starts[0] = 0;
    last = 0;
    {
        uint32_t f, ch;
        float sum = 0.0f;

        for (f = 0; f < win; f++)
            for (ch = 0; ch < e->channels; ch++) {
                float v = (float)e->pcm[f * e->channels + ch];

                sum += v < 0.0f ? -v : v;
            }
        prev = sum / (float)(win * e->channels);
    }
    for (pos = hop; pos + win <= e->frames; pos += hop) {
        uint32_t f, ch;
        float sum = 0.0f, energy;

        for (f = 0; f < win; f++)
            for (ch = 0; ch < e->channels; ch++) {
                float v = (float)e->pcm[(pos + f) * e->channels + ch];

                sum += v < 0.0f ? -v : v;
            }
        energy = sum / (float)(win * e->channels);
        if (energy > prev * 1.5f && pos - last >= min_gap &&
            count < max_slices) {
            starts[count++] = pos;
            last = pos;
        }
        prev = prev * 0.35f + energy * 0.65f;
    }
    return count;
}

SMP_COLD static void sample_pool_transients(int id)
{
    sample_entry_t *e = sample_pool_get_mut(id);

    if (!e) return;
    if (e->pcm && e->frames >= 128u) {
        int n = sample_pool_detect_transients(id, e->trans_starts,
                                              SAMPLE_MAX_SLICES);

        e->trans_count = (uint8_t)(n > 0 ? n : 1);
    } else {
        e->trans_count = 1;
        e->trans_starts[0] = 0;
    }
}

/* --------------------------------------------------------------- pool ops --- */

static void sample_pool_compact(void)
{
    uint32_t dst = 0;
    int i;

    for (i = 0; i < s_pool_count; i++) {
        sample_entry_t *e = &s_entries[i];
        uint32_t words;

        if (!e->in_use || !e->frames || e->words == 0) continue;
        words = entry_words(e);
        if (e->eco) {
            if (e->pcm_dec && e->pcm_dec != s_pool_pcm + dst)
                memmove(s_pool_pcm + dst, e->pcm_dec,
                        (size_t)words * sizeof(int16_t));
            e->pcm = NULL;
            e->pcm_dec = s_pool_pcm + dst;
        } else {
            uint32_t full = e->frames * (uint32_t)e->channels;
            uint32_t dec = e->dec_frames * (uint32_t)e->channels;

            /* dst <= the old base, so the full-block move never overwrites
             * the old decimated block that follows it. */
            if (e->pcm != s_pool_pcm + dst)
                memmove(s_pool_pcm + dst, e->pcm,
                        (size_t)full * sizeof(int16_t));
            if (e->pcm_dec != s_pool_pcm + dst + full)
                memmove(s_pool_pcm + dst + full, e->pcm_dec,
                        (size_t)dec * sizeof(int16_t));
            e->pcm = s_pool_pcm + dst;
            e->pcm_dec = s_pool_pcm + dst + full;
        }
        e->words = words;
        dst += words;
    }
    s_pool_allocated_words = dst;
}

SMP_COLD int sample_pool_remove(int slot)
{
    int i;

    if (slot < 0 || slot >= s_pool_count) return s_pool_count;
    s_entries[slot].in_use = 0;
    s_entries[slot].words = 0;
    s_entries[slot].pcm = NULL;
    s_entries[slot].pcm_dec = NULL;
    sample_pool_compact();
    for (i = slot; i < s_pool_count - 1; i++) s_entries[i] = s_entries[i + 1];
    memset(&s_entries[s_pool_count - 1], 0, sizeof s_entries[0]);
    s_pool_count--;
    atomic_fetch_add_explicit(&s_pool_gen, 1u, memory_order_release);
    return s_pool_count;
}

SMP_COLD int sample_pool_set_eco(int id, int eco)
{
    sample_entry_t *e = sample_pool_get_mut(id);
    uint32_t dec;

    if (!e) return -1;
    if (!eco) {
        if (e->pcm) {
            e->eco = 0;
            atomic_fetch_add_explicit(&s_pool_gen, 1u, memory_order_release);
            return 0;
        }
        return -1;              /* needs the source file (rack reload) */
    }
    if (e->eco) return 0;
    if (!e->pcm || !e->pcm_dec) return -1;
    dec = e->dec_frames * (uint32_t)e->channels;
    /* Publish eco = 1 before clearing pcm so an audio preemption sees pcm_dec. */
    e->eco = 1;
    atomic_signal_fence(memory_order_release);
    atomic_fetch_add_explicit(&s_pool_gen, 1u, memory_order_release);
    e->pcm = NULL;
    e->words = dec;
    sample_pool_compact();
    atomic_fetch_add_explicit(&s_pool_gen, 1u, memory_order_release);
    return 0;
}

static SMP_COLD int sample_pool_rebuild_dec_entry(sample_entry_t *entry)
{
    uint32_t ch, k;

    if (!entry || !entry->pcm || entry->frames == 0 ||
        (entry->channels != 1 && entry->channels != 2))
        return -1;
    entry->dec_frames = (entry->frames + 1u) >> 1;
    for (ch = 0; ch < entry->channels; ch++) {
        for (k = 0; k < entry->dec_frames; k++) {
            uint32_t src_k = k << 1;
            float sum = s_dec_taps[0] *
                        (float)entry->pcm[src_k * (uint32_t)entry->channels + ch];
            int t;

            for (t = 1; t <= 15; t++) {
                int32_t idx_m = (int32_t)src_k - t;
                int32_t idx_p = (int32_t)src_k + t;
                float v_m, v_p;

                if (idx_m < 0) idx_m = 0;
                if (idx_p >= (int32_t)entry->frames)
                    idx_p = (int32_t)entry->frames - 1;
                v_m = (float)entry->pcm[(uint32_t)idx_m *
                                        (uint32_t)entry->channels + ch];
                v_p = (float)entry->pcm[(uint32_t)idx_p *
                                        (uint32_t)entry->channels + ch];
                sum += s_dec_taps[t] * (v_m + v_p);
            }
            if (sum < -32768.0f) sum = -32768.0f;
            if (sum > 32767.0f) sum = 32767.0f;
            entry->pcm_dec[k * (uint32_t)entry->channels + ch] =
                (int16_t)(sum >= 0.0f ? (sum + 0.5f) : (sum - 0.5f));
        }
    }
    return 0;
}

SMP_COLD int sample_pool_rebuild_dec(int id)
{
    int rc = sample_pool_rebuild_dec_entry(sample_pool_get_mut(id));
    if (rc != 0) return rc;
    sample_pool_build_overview(id);
    atomic_fetch_add_explicit(&s_pool_gen, 1u, memory_order_release);
    return 0;
}

SMP_COLD void sample_pool_build_overview(int id)
{
    sample_entry_t *e = sample_pool_get_mut(id);
    const int16_t *pcm;
    uint32_t frames;
    uint8_t ch;

    if (!e) return;
    pcm = (e->eco || !e->pcm) ? e->pcm_dec : e->pcm;
    frames = (e->eco || !e->pcm) ? e->dec_frames : e->frames;
    ch = e->channels;
    if (!pcm || frames == 0u || (ch != 1u && ch != 2u)) {
        memset(e->overview, 0, sizeof e->overview);
        return;
    }
    for (uint32_t col = 0; col < SAMPLE_OVERVIEW_COLS; col++) {
        uint32_t f0 = (uint32_t)(((uint64_t)frames * col) / SAMPLE_OVERVIEW_COLS);
        uint32_t f1 = (uint32_t)(((uint64_t)frames * (col + 1u)) / SAMPLE_OVERVIEW_COLS);
        int32_t peak = 0;

        if (f1 <= f0) f1 = f0 + 1u;
        if (f1 > frames) f1 = frames;
        /* Subsample large spans so overview build stays fast on long WAVs. */
        uint32_t span = f1 - f0;
        uint32_t step = (span > 256u) ? (span >> 8) : 1u;

        for (uint32_t f = f0; f < f1; f += step) {
            int32_t s = pcm[f * ch];
            if (s < 0) s = -s;
            if (s > peak) peak = s;
            if (ch == 2u) {
                int32_t r = pcm[f * 2u + 1u];
                if (r < 0) r = -r;
                if (r > peak) peak = r;
            }
        }
        uint32_t v = (uint32_t)peak >> 7;
        e->overview[col] = (uint8_t)(v > 255u ? 255u : v);
    }
}

void sample_compute_slice_bounds(const sample_entry_t *e,
                                 float start_p, float end_p,
                                 int auto_slice, int slice_sel,
                                 uint32_t *out_start, uint32_t *out_end,
                                 int *out_slice_count)
{
    uint32_t frames, g_st, g_en, g_span;
    int n_slices;

    if (!e || e->frames == 0u) {
        if (out_start) *out_start = 0u;
        if (out_end) *out_end = 1u;
        if (out_slice_count) *out_slice_count = 1;
        return;
    }
    frames = e->frames;
    if (start_p < 0.0f) start_p = 0.0f;
    if (start_p > 0.95f) start_p = 0.95f;
    if (end_p <= start_p + 0.01f) end_p = start_p + 0.01f;
    if (end_p > 1.0f) end_p = 1.0f;

    g_st = (uint32_t)(start_p * (float)frames);
    g_en = (uint32_t)(end_p * (float)frames);
    if (g_en > frames) g_en = frames;
    if (g_en <= g_st + 16u) {
        g_en = frames;
        if (g_en <= g_st) g_st = 0u;
    }
    g_span = g_en - g_st;

    if (auto_slice == SMP_AUTO_4EQ) n_slices = 4;
    else if (auto_slice == SMP_AUTO_8EQ) n_slices = 8;
    else if (auto_slice == SMP_AUTO_16EQ) n_slices = 16;
    else if (auto_slice == SMP_AUTO_TRANS) n_slices = (e->trans_count > 0) ? (int)e->trans_count : 1;
    else n_slices = (e->slice_count > 0) ? (int)e->slice_count : 1;

    if (n_slices < 1) n_slices = 1;
    if (n_slices > SAMPLE_MAX_SLICES) n_slices = SAMPLE_MAX_SLICES;
    if (out_slice_count) *out_slice_count = n_slices;

    if (slice_sel <= 0) {
        if (out_start) *out_start = g_st;
        if (out_end) *out_end = g_en;
        return;
    }

    int si = slice_sel - 1;
    uint32_t s0, s1;

    if (si >= n_slices) si = n_slices - 1;
    if (auto_slice == SMP_AUTO_TRANS && e->trans_count >= 2) {
        uint32_t raw0 = e->trans_starts[si];
        uint32_t raw1 = (si + 1 < n_slices) ? e->trans_starts[si + 1] : frames;

        s0 = g_st + (uint32_t)(((uint64_t)raw0 * g_span) / frames);
        s1 = g_st + (uint32_t)(((uint64_t)raw1 * g_span) / frames);
    } else if (auto_slice == SMP_AUTO_OFF && e->auto_applied == 0xFEu) {
        uint32_t raw0 = e->slices[si].start;
        uint32_t raw1 = e->slices[si].end;

        s0 = g_st + (uint32_t)(((uint64_t)raw0 * g_span) / frames);
        s1 = g_st + (uint32_t)(((uint64_t)raw1 * g_span) / frames);
    } else {
        s0 = g_st + (uint32_t)(((uint64_t)g_span * (uint64_t)si) / (uint64_t)n_slices);
        s1 = g_st + (uint32_t)(((uint64_t)g_span * (uint64_t)(si + 1)) / (uint64_t)n_slices);
    }
    if (s1 <= s0) s1 = g_en;
    if (s1 <= s0) { s0 = g_st; s1 = g_en; }
    if (out_start) *out_start = s0;
    if (out_end) *out_end = s1;
}

SMP_COLD int sample_pool_auto_slice(int id, int count)
{
    if (id < 0 || id >= SAMPLE_POOL_MAX_SAMPLES) return -1;
    if (!s_entries[id].in_use) return -1;
    if (count <= 0 || count > SAMPLE_MAX_SLICES) count = SAMPLE_MAX_SLICES;
    uint32_t frames = s_entries[id].frames;
    for (int i = 0; i < count; i++) {
        uint32_t st = (uint32_t)(((uint64_t)frames * (uint64_t)i) / (uint64_t)count);
        uint32_t en = (uint32_t)(((uint64_t)frames * (uint64_t)(i + 1)) / (uint64_t)count);
        s_entries[id].slices[i].start = st;
        s_entries[id].slices[i].end = en;
    }
    s_entries[id].slice_count = (uint8_t)count;
    s_entries[id].auto_applied = 0xFEu;   /* manual, do not re-chop */
    return 0;
}

/* Apply the AUTO-SLICE knob's markers once per sample.  Equal counts are
 * trivial; TRANS copies the load-time transient table, so this can run from
 * the block prepare without walking the PCM. */
static __attribute__((noinline)) void sample_apply_auto_slice(sample_entry_t *e, int mode)
{
    if (!e || mode <= SMP_AUTO_OFF || mode >= SMP_AUTO_SLICE_COUNT) return;
    if (e->auto_applied == (uint8_t)mode) return;
    if (mode == SMP_AUTO_TRANS) {
        int n = e->trans_count > 0 ? e->trans_count : 1;
        int i;

        if (n < 2) {
            sample_pool_auto_slice((int)(e - s_entries), SAMPLE_MAX_SLICES);
        } else {
            for (i = 0; i < n; i++) {
                e->slices[i].start = e->trans_starts[i];
                e->slices[i].end = (i + 1 < n) ? e->trans_starts[i + 1]
                                               : e->frames;
            }
            e->slice_count = (uint8_t)n;
            e->auto_applied = (uint8_t)mode;
        }
        return;
    }
    {
        int n = mode == SMP_AUTO_4EQ ? 4 : (mode == SMP_AUTO_8EQ ? 8 : 16);
        int id = (int)(e - s_entries);

        sample_pool_auto_slice(id, n);
        e->auto_applied = (uint8_t)mode;
    }
}

SMP_COLD static int sample_pool_install(int id, const int16_t *pcm, uint32_t frames,
                               uint8_t channels, float sr, uint8_t root_note)
{
    sample_entry_t *entry;
    int i;

    if (!pcm || frames == 0 || (channels != 1 && channels != 2) || sr <= 0.0f)
        return -1;
    if (id < 0 || id >= SAMPLE_POOL_MAX_SAMPLES) return -1;

    if (s_pool_count <= id) {
        for (i = s_pool_count; i <= id; i++)
            memset(&s_entries[i], 0, sizeof s_entries[i]);
        s_pool_count = id + 1;
    }
    entry = &s_entries[id];
    if (entry->in_use) {
        entry->words = 0;
        entry->pcm = NULL;
        entry->pcm_dec = NULL;
        entry->frames = 0;
        entry->in_use = 0;
        sample_pool_compact();
    }

    {
        uint32_t words_full = frames * (uint32_t)channels;
        uint32_t dec_frames = (frames + 1u) >> 1;
        uint32_t words_dec = dec_frames * (uint32_t)channels;
        uint32_t total = words_full + words_dec;
        int16_t *base;

        if (total > SAMPLE_POOL_MAX_WORDS ||
            s_pool_allocated_words > SAMPLE_POOL_MAX_WORDS - total)
            return -1;
        base = &s_pool_pcm[s_pool_allocated_words];
        entry->pcm = base;
        entry->pcm_dec = base + words_full;
        entry->frames = frames;
        entry->dec_frames = dec_frames;
        entry->channels = channels;
        entry->sample_rate = sr;
        entry->root_note = root_note ? root_note : 60;
        entry->eco = 0;
        entry->words = total;
        entry->slice_count = 1;
        entry->auto_applied = 0xFFu;
        entry->slices[0].start = 0;
        entry->slices[0].end = frames;
        s_pool_allocated_words += total;
    }
    memcpy(entry->pcm, pcm,
           (size_t)frames * channels * sizeof(int16_t));

    (void)sample_pool_rebuild_dec_entry(entry);

    /* Publish PCM & decimated copy before exposing entry->in_use to audio ISR. */
    atomic_signal_fence(memory_order_release);
    entry->in_use = 1;
    sample_pool_build_overview(id);
    sample_pool_transients(id);
    sample_pool_auto_slice(id, SAMPLE_MAX_SLICES);
    entry->auto_applied = 0xFFu;   /* load default, not an AUTO knob result */
    atomic_fetch_add_explicit(&s_pool_gen, 1u, memory_order_release);
    return id;
}

int sample_pool_add(const int16_t *pcm, uint32_t frames, uint8_t channels,
                    float sr, uint8_t root_note)
{
    if (s_pool_count >= SAMPLE_POOL_MAX_SAMPLES) return -1;
    return sample_pool_install(s_pool_count, pcm, frames, channels, sr,
                               root_note);
}

int sample_pool_add_at(int id, const int16_t *pcm, uint32_t frames,
                       uint8_t channels, float sr, uint8_t root_note)
{
    return sample_pool_install(id, pcm, frames, channels, sr, root_note);
}

/* -------------------------------------------- envelope extension table ---
 *
 * Two targets, packed to milliseconds/bytes exactly like the wavetable
 * table.  This is the audio truth for the sample envelope; the nine
 * target-switched engine parameters are mirrored into it by
 * sample_track_prepare() (a UI/param write) and by smp_env_set() (the
 * shared envelope overlay).  A table whose version byte is not current is
 * filled with the mockup defaults, so boot and a fresh track are audible
 * without a project load.
 */

typedef struct {
    uint8_t ver;
    uint8_t inv;                  /* bit per target                     */
    uint8_t sus[SMP_ENV_TARGETS];
    int8_t snap[SMP_ENV_TARGETS][2];
    int8_t str[SMP_ENV_TARGETS];
    uint16_t a_ms[SMP_ENV_TARGETS];
    uint16_t h_ms[SMP_ENV_TARGETS];
    uint16_t d_ms[SMP_ENV_TARGETS];
    uint16_t r_ms[SMP_ENV_TARGETS];
} smp_env_pack_t;

_Static_assert(sizeof(smp_env_pack_t) + 1 <= SMP_ENV_BLOB_BYTES,
               "sample envelope blob too small");

static const smp_env_pack_t s_env_default = {
    .ver = SMP_ENV_BLOB_VERSION,
    .inv = 0,
    .sus = { 184, 0 },            /* 0.72, 0.00 */
    .snap = { { 0, -12 }, { -20, -18 } },
    .str = { 0, 0 },
    .a_ms = { 4, 2 },
    .h_ms = { 240, 40 },
    .d_ms = { 650, 180 },
    .r_ms = { 380, 120 },
};

SAMPLE_ENTRY_SECTION
static smp_env_pack_t smp_envx[ENGINE_MAX_TRACKS];
static env_curve_t s_smp_curve_cache[ENGINE_MAX_TRACKS][SMP_ENV_TARGETS];
static uint8_t s_smp_curve_valid[ENGINE_MAX_TRACKS];

#ifdef SIM_BUILD
/* Simulator test harness only: the live envelope table for a track (not
 * part of proj/eng), so the memory probe can snapshot it. */
const void *smp_env_sim_state(int track, size_t *n)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS) return NULL;
    if (n) *n = sizeof smp_envx[track];
    return &smp_envx[track];
}
#endif

static int smp_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static int smp_roundf(float v)
{
    return (int)(v + (v < 0.0f ? -0.5f : 0.5f));
}

static SMP_COLD void smp_env_default(smp_env_pack_t *x)
{
    memcpy(x, &s_env_default, sizeof *x);
}

static SMP_COLD void smp_env_ensure(int track)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS) return;
    if (smp_envx[track].ver != SMP_ENV_BLOB_VERSION) {
        smp_env_default(&smp_envx[track]);
        s_smp_curve_valid[track] = 0;
    }
}

SAMPLE_ENTRY_SECTION
static float s_par_cache[ENGINE_MAX_TRACKS][9];
SAMPLE_ENTRY_SECTION
static uint8_t s_par_slot[ENGINE_MAX_TRACKS];
SAMPLE_ENTRY_SECTION
static uint8_t s_par_valid[ENGINE_MAX_TRACKS];

SMP_COLD void smp_env_reset(int track)
{
    if (track < 0 || track >= ENGINE_MAX_TRACKS) return;
    smp_env_default(&smp_envx[track]);
    s_smp_curve_valid[track] = 0;
    s_par_valid[track] = 0;
}

SMP_COLD void smp_env_set(int track, int target, int field, float value)
{
    smp_env_pack_t *x;

    if (track < 0 || track >= ENGINE_MAX_TRACKS) return;
    if (target < 0 || target >= SMP_ENV_TARGETS) return;
    smp_env_ensure(track);
    s_smp_curve_valid[track] = 0;
    x = &smp_envx[track];
    switch (field) {
    case ENVX_A:
        x->a_ms[target] = (uint16_t)smp_clampi(smp_roundf(value * 1000.0f),
                                               0, 4000);
        break;
    case ENVX_D:
        x->d_ms[target] = (uint16_t)smp_clampi(smp_roundf(value * 1000.0f),
                                               1, 8000);
        break;
    case ENVX_S:
        x->sus[target] = (uint8_t)smp_clampi(smp_roundf(value * 255.0f),
                                             0, 255);
        break;
    case ENVX_R:
        x->r_ms[target] = (uint16_t)smp_clampi(smp_roundf(value * 1000.0f),
                                               1, 8000);
        break;
    case ENVX_HOLD:
        x->h_ms[target] = (uint16_t)smp_clampi(smp_roundf(value * 1000.0f),
                                               0, 5000);
        break;
    case ENVX_ATK_SNAP:
        x->snap[target][0] = (int8_t)smp_clampi(
            smp_roundf((value - 0.5f) * 100.0f), -50, 50);
        break;
    case ENVX_REL_SNAP:
        x->snap[target][1] = (int8_t)smp_clampi(
            smp_roundf((value - 0.5f) * 100.0f), -50, 50);
        break;
    case ENVX_STRETCH: {
        float v = dsp_clampf(value, ENVX_STRETCH_MIN, ENVX_STRETCH_MAX);

        x->str[target] = (int8_t)smp_clampi(smp_roundf(dsp_lut_log2(v) *
                                                       50.0f), -100, 100);
        break;
    }
    case ENVX_INVERT:
        if (value >= 0.5f) x->inv |= (uint8_t)(1u << (unsigned)target);
        else x->inv &= (uint8_t)~(1u << (unsigned)target);
        break;
    default:
        break;
    }
}

SMP_COLD float smp_env_get(int track, int target, int field)
{
    const smp_env_pack_t *x;

    if (track < 0 || track >= ENGINE_MAX_TRACKS) return 0.0f;
    if (target < 0 || target >= SMP_ENV_TARGETS) return 0.0f;
    smp_env_ensure(track);
    x = &smp_envx[track];
    switch (field) {
    case ENVX_A:   return (float)x->a_ms[target] * 0.001f;
    case ENVX_D:   return (float)(x->d_ms[target] ? x->d_ms[target] : 1u)
                          * 0.001f;
    case ENVX_S:   return (float)x->sus[target] * (1.0f / 255.0f);
    case ENVX_R:   return (float)(x->r_ms[target] ? x->r_ms[target] : 1u)
                          * 0.001f;
    case ENVX_HOLD: return (float)x->h_ms[target] * 0.001f;
    case ENVX_ATK_SNAP:
        return 0.5f + (float)x->snap[target][0] * 0.01f;
    case ENVX_REL_SNAP:
        return 0.5f + (float)x->snap[target][1] * 0.01f;
    case ENVX_STRETCH:
        return dsp_lut_exp2((float)x->str[target] * (1.0f / 50.0f));
    case ENVX_INVERT:
        return (x->inv & (uint8_t)(1u << (unsigned)target)) ? 1.0f : 0.0f;
    default: return 0.0f;
    }
}

SMP_COLD int smp_env_export(int track, uint8_t *buf, int len)
{
    if (!buf || len < SMP_ENV_BLOB_BYTES || track < 0 ||
        track >= ENGINE_MAX_TRACKS)
        return -1;
    smp_env_ensure(track);
    memset(buf, 0, (size_t)len);
    buf[0] = SMP_ENV_BLOB_VERSION;
    memcpy(buf + 1, &smp_envx[track], sizeof smp_envx[track]);
    return 0;
}

SMP_COLD int smp_env_import(int track, const uint8_t *buf, int len)
{
    smp_env_pack_t *x;
    int i;

    if (track < 0 || track >= ENGINE_MAX_TRACKS) return -1;
    s_smp_curve_valid[track] = 0;
    if (!buf || len < SMP_ENV_BLOB_BYTES || buf[0] != SMP_ENV_BLOB_VERSION) {
        smp_env_default(&smp_envx[track]);
        return -1;
    }
    x = &smp_envx[track];
    memset(x, 0, sizeof *x);
    memcpy(x, buf + 1, sizeof *x);
    x->ver = SMP_ENV_BLOB_VERSION;
    if (x->inv & (uint8_t)~3u) x->inv &= 3u;
    for (i = 0; i < SMP_ENV_TARGETS; i++) {
        if (x->a_ms[i] > 4000u) x->a_ms[i] = 4000u;
        if (x->h_ms[i] > 5000u) x->h_ms[i] = 5000u;
        if (x->d_ms[i] < 1u) x->d_ms[i] = 1u;
        if (x->d_ms[i] > 8000u) x->d_ms[i] = 8000u;
        if (x->r_ms[i] < 1u) x->r_ms[i] = 1u;
        if (x->r_ms[i] > 8000u) x->r_ms[i] = 8000u;
        x->snap[i][0] = (int8_t)smp_clampi(x->snap[i][0], -50, 50);
        x->snap[i][1] = (int8_t)smp_clampi(x->snap[i][1], -50, 50);
        x->str[i] = (int8_t)smp_clampi(x->str[i], -100, 100);
    }
    return 0;
}

static SMP_COLD __attribute__((noinline)) void smp_env_curve_build(int track)
{
    const smp_env_pack_t *x;
    int target;

    smp_env_ensure(track);
    x = &smp_envx[track];
    for (target = 0; target < SMP_ENV_TARGETS; target++) {
        env_curve_t *c = &s_smp_curve_cache[track][target];
        c->t_pre = 0.0f;
        c->t_a = (float)x->a_ms[target] * 0.001f;
        c->t_d = (float)(x->d_ms[target] ? x->d_ms[target] : 1u) * 0.001f;
        c->t_r = (float)(x->r_ms[target] ? x->r_ms[target] : 1u) * 0.001f;
        c->t_h = (float)x->h_ms[target] * 0.001f;
        c->s = (float)x->sus[target] * (1.0f / 255.0f);
        c->s_atk = 0.5f + (float)x->snap[target][0] * 0.01f;
        c->s_rel = 0.5f + (float)x->snap[target][1] * 0.01f;
        env_curve_prime(c, 0.5f + (float)x->str[target] * (1.0f / 200.0f));
    }
    s_smp_curve_valid[track] = 1;
}

static inline const env_curve_t *smp_env_curve_get(int track, int target)
{
    if (!s_smp_curve_valid[track]) smp_env_curve_build(track);
    return &s_smp_curve_cache[track][target];
}

static int smp_env_invert_bit(int track, int target)
{
    smp_env_ensure(track);
    return (smp_envx[track].inv & (uint8_t)(1u << (unsigned)target)) ? 1 : 0;
}

/* 1 when the pitch target is configured.  smp_env_set clamps D and R to
 * >= 1 ms, so zeroing all pitch fields leaves d_ms == 1 && r_ms == 1. */
static int smp_pitch_active(int track)
{
    const smp_env_pack_t *x;

    smp_env_ensure(track);
    x = &smp_envx[track];
    return (x->a_ms[SMP_ENV_PITCH] || x->h_ms[SMP_ENV_PITCH] ||
            x->d_ms[SMP_ENV_PITCH] > 1u || x->r_ms[SMP_ENV_PITCH] > 1u ||
            x->sus[SMP_ENV_PITCH]) ? 1 : 0;
}

/* Mirror the nine target-switched engine params into the packed table when
 * the operator edits them.  A target switch alone does not overwrite the
 * new target's stored envelope; the UI pushes that target's values. */
static SMP_COLD __attribute__((noinline)) void smp_mirror_params(int track, const float *p)
{
    static const int fields[9] = {
        ENVX_A, ENVX_D, ENVX_S, ENVX_R, ENVX_HOLD,
        ENVX_ATK_SNAP, ENVX_REL_SNAP, ENVX_STRETCH, ENVX_INVERT
    };
    float cur[9];
    int slot = p[SMP_PARAM_ENV_SLOT] >= 0.5f ? 1 : 0;
    int i;

    if (track < 0 || track >= ENGINE_MAX_TRACKS) return;
    cur[0] = p[SMP_PARAM_ATTACK];
    cur[1] = p[SMP_PARAM_DECAY];
    cur[2] = p[SMP_PARAM_SUSTAIN];
    cur[3] = p[SMP_PARAM_RELEASE];
    cur[4] = p[SMP_PARAM_HOLD];
    cur[5] = p[SMP_PARAM_ATTACK_SNAP];
    cur[6] = p[SMP_PARAM_RELEASE_SNAP];
    cur[7] = dsp_lut_exp2((p[SMP_PARAM_TIME_SCALE] - 0.5f) * 4.0f);
    cur[8] = p[SMP_PARAM_INVERT];
    if (!s_par_valid[track]) {
        s_par_valid[track] = 1;
        s_par_slot[track] = (uint8_t)slot;
        for (i = 0; i < 9; i++) smp_env_set(track, slot, fields[i], cur[i]);
        memcpy(s_par_cache[track], cur, sizeof cur);
        return;
    }
    if (s_par_slot[track] != (uint8_t)slot) {
        s_par_slot[track] = (uint8_t)slot;
        memcpy(s_par_cache[track], cur, sizeof cur);
        return;
    }
    for (i = 0; i < 9; i++)
        if (cur[i] != s_par_cache[track][i]) break;
    if (i == 9) return;
    for (i = 0; i < 9; i++) smp_env_set(track, slot, fields[i], cur[i]);
    memcpy(s_par_cache[track], cur, sizeof cur);
}

/* ------------------------------------------------------------- voice type --- */

typedef struct {
    float sr;
    float inv_sr;

    uint8_t active;
    uint8_t done;
    uint8_t fading;
    uint8_t note;

    uint8_t choke_group;
    uint8_t sample_id;
    uint8_t use_decimated;
    int8_t direction;

    uint8_t loop_mode;
    uint8_t eco;
    uint8_t stereo;
    uint8_t kill_after;
    uint8_t fixed_slice;        /* 1..16, 0 = region */
    uint8_t track;

    uint32_t play_start;
    uint32_t play_end;
    uint32_t loop_start;
    uint32_t loop_end;
    uint32_t xfade_len;

    uint64_t phase;
    uint64_t blk_phase;
    uint64_t blk_phase_inc;

    float env_t;                /* seconds since note-on                */
    float rel_t;                /* -1 while held                        */
    float rel_level;
    float pitch_rel_level;
    float env_level;
    float env_start;
    float env_step;
    float pitch_start;          /* semitones ramp for this block        */
    float pitch_step;

    float gain;
    float vel;
    float fade;
    float fade_step;
    /* Per-note pitch offset in semitones (cents/100), added to the tune/fine
     * sum in the note-on span decision and in every block's ratio.  Exactly
     * 0.0f for a plain note-on and then not added at all. */
    float cents_st;
    const sample_entry_t *c_entry;
    uint32_t c_total;
    uint32_t c_pool_gen;
    uint32_t c_epoch;
    float c_smp, c_lm, c_ls, c_le, c_xf, c_st, c_en, c_sl, c_as;
    float c_tune, c_fine, c_ratio;
    uint8_t c_note;
    uint8_t c_ratio_ok;
    uint8_t c_setup_ok;
    uint8_t c_eco;

    /* 2-grain overlap-add granular state (zero cost when grain_on == 0). */
    uint8_t grain_on;
    int8_t grain_scan_dir;
    uint8_t g_channels;
    uint32_t grain_rng;
    float grain_scan;
    const int16_t *g_pcm;
    uint32_t g_max_frames;
    uint32_t g_reg_start_u;
    uint32_t g_reg_end_u;
    float g_reg_start_f;
    float g_reg_end_f;
    float g_reg_span_f;
    float g_pos[2];
    float g_inc[2];
    uint32_t g_age[2];
    uint32_t g_len[2];
    uint32_t g_act[2];
    float g_inv_ramp[2];
} sample_voice_t;

_Static_assert(sizeof(sample_voice_t) <= ENGINE_MAX_VOICE_BYTES,
               "sample_voice_t fits in ENGINE_MAX_VOICE_BYTES");

/* Scratch buffer in SRAM for inner-loop rendering (SDRAM rule). */
#if PLAY
#define SAMPLE_SCRATCH_CAP 1024u
#else
#define SAMPLE_SCRATCH_CAP 512u
#endif
_Alignas(16) static int16_t s_scratch[SAMPLE_SCRATCH_CAP];   /* mono fold for the mixer path */
#if SAMPLE_ENABLE_SINC_STEREO
_Alignas(16) static int16_t s_scratch_l[SAMPLE_SCRATCH_CAP]; /* true-stereo API left          */
_Alignas(16) static int16_t s_scratch_r[SAMPLE_SCRATCH_CAP]; /* true-stereo API right         */
#endif

/* ------------------------------------------------------------- helpers --- */

static inline int16_t sample_read_pcm(const sample_entry_t *entry, uint8_t use_dec, uint32_t f)
{
    const int16_t *buf = (use_dec || entry->eco) ? entry->pcm_dec : entry->pcm;
    uint32_t max_f = (use_dec || entry->eco) ? entry->dec_frames : entry->frames;
    if (!buf || max_f == 0u) return 0;
    if (f >= max_f) f = max_f - 1u;

    if (entry->channels == 1) {
        return buf[f];
    } else {
        int32_t l = buf[f * 2u];
        int32_t r = buf[f * 2u + 1u];
        return (int16_t)((l + r) >> 1);
    }
}

#if SAMPLE_ENABLE_SINC_STEREO
static inline void sample_read_pcm_stereo(const sample_entry_t *entry, uint8_t use_dec, uint32_t f,
                                          int16_t *out_l, int16_t *out_r)
{
    const int16_t *buf = (use_dec || entry->eco) ? entry->pcm_dec : entry->pcm;
    uint32_t max_f = (use_dec || entry->eco) ? entry->dec_frames : entry->frames;
    if (!buf || max_f == 0u) {
        *out_l = 0;
        *out_r = 0;
        return;
    }
    if (f >= max_f) f = max_f - 1u;

    if (entry->channels == 1) {
        int16_t s = buf[f];
        *out_l = s;
        *out_r = s;
    } else {
        *out_l = buf[f * 2u];
        *out_r = buf[f * 2u + 1u];
    }
}
#endif

static __attribute__((noinline)) int16_t sample_fetch_frame(const sample_voice_t *v, const sample_entry_t *entry, int32_t f)
{
    if (v->loop_mode == 0) {
        int32_t target_f;
        if (v->direction > 0) {
            target_f = f;
        } else {
            target_f = (int32_t)v->play_end - 1 - (f - (int32_t)v->play_start);
        }
        if (target_f < (int32_t)v->play_start || target_f >= (int32_t)v->play_end)
            return 0;
        return sample_read_pcm(entry, v->use_decimated, (uint32_t)target_f);
    } else if (v->loop_mode == 1) {
        if (f < (int32_t)v->loop_start) {
            if (f < (int32_t)v->play_start) return 0;
            if (v->direction < 0) {
                int32_t rf = (int32_t)v->play_end - 1 - (f - (int32_t)v->play_start);
                if (rf < (int32_t)v->play_start || rf >= (int32_t)v->play_end) return 0;
                return sample_read_pcm(entry, v->use_decimated, (uint32_t)rf);
            }
            return sample_read_pcm(entry, v->use_decimated, (uint32_t)f);
        }
        uint32_t len = v->loop_end - v->loop_start;
        uint32_t xfade = v->xfade_len;
        if (xfade >= len >> 1) xfade = (len >> 1);
        if (xfade > 0) {
            uint32_t P = len - xfade;
            if (P == 0) P = 1;
            uint32_t k = (uint32_t)(f - (int32_t)v->loop_start) % P;
            if (v->direction > 0) {
                if (k < P - xfade) {
                    return sample_read_pcm(entry, v->use_decimated, v->loop_start + xfade + k);
                } else {
                    uint32_t d = k - (P - xfade);
                    float alpha = (float)d / (float)xfade;
                    float s_end = (float)sample_read_pcm(entry, v->use_decimated, v->loop_end - xfade + d);
                    float s_st = (float)sample_read_pcm(entry, v->use_decimated, v->loop_start + d);
                    float b = (1.0f - alpha) * s_end + alpha * s_st;
                    return (int16_t)(b >= 0.0f ? (b + 0.5f) : (b - 0.5f));
                }
            } else {
                if (k < P - xfade) {
                    return sample_read_pcm(entry, v->use_decimated, v->loop_end - 1u - xfade - k);
                } else {
                    uint32_t d = k - (P - xfade);
                    float alpha = (float)d / (float)xfade;
                    float s_st = (float)sample_read_pcm(entry, v->use_decimated, v->loop_start + xfade - 1u - d);
                    float s_end = (float)sample_read_pcm(entry, v->use_decimated, v->loop_end - 1u - d);
                    float b = (1.0f - alpha) * s_st + alpha * s_end;
                    return (int16_t)(b >= 0.0f ? (b + 0.5f) : (b - 0.5f));
                }
            }
        } else {
            if (len == 0) len = 1;
            uint32_t k = (uint32_t)(f - (int32_t)v->loop_start) % len;
            uint32_t idx = (v->direction > 0) ? (v->loop_start + k)
                                              : (v->loop_end - 1u - k);
            return sample_read_pcm(entry, v->use_decimated, idx);
        }
    } else {
        if (f < (int32_t)v->loop_start) {
            if (f < (int32_t)v->play_start) return 0;
            if (v->direction < 0) {
                int32_t rf = (int32_t)v->play_end - 1 - (f - (int32_t)v->play_start);
                if (rf < (int32_t)v->play_start || rf >= (int32_t)v->play_end) return 0;
                return sample_read_pcm(entry, v->use_decimated, (uint32_t)rf);
            }
            return sample_read_pcm(entry, v->use_decimated, (uint32_t)f);
        }
        uint32_t len = v->loop_end - v->loop_start;
        if (len == 0) len = 1;
        uint32_t cycle = len << 1;
        uint32_t k = (uint32_t)(f - (int32_t)v->loop_start) % cycle;
        if (v->direction > 0) {
            if (k < len) {
                return sample_read_pcm(entry, v->use_decimated, v->loop_start + k);
            } else {
                return sample_read_pcm(entry, v->use_decimated, v->loop_end - (k - len));
            }
        } else {
            if (k < len) {
                return sample_read_pcm(entry, v->use_decimated, v->loop_end - 1u - k);
            } else {
                return sample_read_pcm(entry, v->use_decimated, v->loop_start + (k - len));
            }
        }
    }
}

#if SAMPLE_ENABLE_SINC_STEREO
static __attribute__((noinline)) void sample_fetch_frame_stereo(const sample_voice_t *v, const sample_entry_t *entry,
                                             int32_t f, int16_t *out_l, int16_t *out_r)
{
    if (v->loop_mode == 0) {
        int32_t target_f;
        if (v->direction > 0) {
            target_f = f;
        } else {
            target_f = (int32_t)v->play_end - 1 - (f - (int32_t)v->play_start);
        }
        if (target_f < (int32_t)v->play_start || target_f >= (int32_t)v->play_end) {
            *out_l = 0;
            *out_r = 0;
            return;
        }
        sample_read_pcm_stereo(entry, v->use_decimated, (uint32_t)target_f, out_l, out_r);
    } else if (v->loop_mode == 1) {
        if (f < (int32_t)v->loop_start) {
            if (f < (int32_t)v->play_start) {
                *out_l = 0;
                *out_r = 0;
                return;
            }
            if (v->direction < 0) {
                int32_t rf = (int32_t)v->play_end - 1 - (f - (int32_t)v->play_start);
                if (rf < (int32_t)v->play_start || rf >= (int32_t)v->play_end) {
                    *out_l = 0;
                    *out_r = 0;
                    return;
                }
                sample_read_pcm_stereo(entry, v->use_decimated, (uint32_t)rf, out_l, out_r);
                return;
            }
            sample_read_pcm_stereo(entry, v->use_decimated, (uint32_t)f, out_l, out_r);
            return;
        }
        uint32_t len = v->loop_end - v->loop_start;
        uint32_t xfade = v->xfade_len;
        if (xfade >= len >> 1) xfade = (len >> 1);
        if (xfade > 0) {
            uint32_t P = len - xfade;
            if (P == 0) P = 1;
            uint32_t k = (uint32_t)(f - (int32_t)v->loop_start) % P;
            if (v->direction > 0) {
                if (k < P - xfade) {
                    sample_read_pcm_stereo(entry, v->use_decimated, v->loop_start + xfade + k, out_l, out_r);
                } else {
                    uint32_t d = k - (P - xfade);
                    float alpha = (float)d / (float)xfade;
                    int16_t el, er, sl, sr;
                    sample_read_pcm_stereo(entry, v->use_decimated, v->loop_end - xfade + d, &el, &er);
                    sample_read_pcm_stereo(entry, v->use_decimated, v->loop_start + d, &sl, &sr);
                    float bl = (1.0f - alpha) * (float)el + alpha * (float)sl;
                    float br = (1.0f - alpha) * (float)er + alpha * (float)sr;
                    *out_l = (int16_t)(bl >= 0.0f ? (bl + 0.5f) : (bl - 0.5f));
                    *out_r = (int16_t)(br >= 0.0f ? (br + 0.5f) : (br - 0.5f));
                }
            } else {
                if (k < P - xfade) {
                    sample_read_pcm_stereo(entry, v->use_decimated, v->loop_end - 1u - xfade - k, out_l, out_r);
                } else {
                    uint32_t d = k - (P - xfade);
                    float alpha = (float)d / (float)xfade;
                    int16_t sl, sr, el, er;
                    sample_read_pcm_stereo(entry, v->use_decimated, v->loop_start + xfade - 1u - d, &sl, &sr);
                    sample_read_pcm_stereo(entry, v->use_decimated, v->loop_end - 1u - d, &el, &er);
                    float bl = (1.0f - alpha) * (float)sl + alpha * (float)el;
                    float br = (1.0f - alpha) * (float)sr + alpha * (float)er;
                    *out_l = (int16_t)(bl >= 0.0f ? (bl + 0.5f) : (bl - 0.5f));
                    *out_r = (int16_t)(br >= 0.0f ? (br + 0.5f) : (br - 0.5f));
                }
            }
        } else {
            if (len == 0) len = 1;
            uint32_t k = (uint32_t)(f - (int32_t)v->loop_start) % len;
            uint32_t idx = (v->direction > 0) ? (v->loop_start + k)
                                              : (v->loop_end - 1u - k);
            sample_read_pcm_stereo(entry, v->use_decimated, idx, out_l, out_r);
        }
    } else {
        if (f < (int32_t)v->loop_start) {
            if (f < (int32_t)v->play_start) {
                *out_l = 0;
                *out_r = 0;
                return;
            }
            if (v->direction < 0) {
                int32_t rf = (int32_t)v->play_end - 1 - (f - (int32_t)v->play_start);
                if (rf < (int32_t)v->play_start || rf >= (int32_t)v->play_end) {
                    *out_l = 0;
                    *out_r = 0;
                    return;
                }
                sample_read_pcm_stereo(entry, v->use_decimated, (uint32_t)rf, out_l, out_r);
                return;
            }
            sample_read_pcm_stereo(entry, v->use_decimated, (uint32_t)f, out_l, out_r);
            return;
        }
        uint32_t len = v->loop_end - v->loop_start;
        if (len == 0) len = 1;
        uint32_t cycle = len << 1;
        uint32_t k = (uint32_t)(f - (int32_t)v->loop_start) % cycle;
        if (v->direction > 0) {
            if (k < len) {
                sample_read_pcm_stereo(entry, v->use_decimated, v->loop_start + k, out_l, out_r);
            } else {
                sample_read_pcm_stereo(entry, v->use_decimated, v->loop_end - (k - len), out_l, out_r);
            }
        } else {
            if (k < len) {
                sample_read_pcm_stereo(entry, v->use_decimated, v->loop_end - 1u - k, out_l, out_r);
            } else {
                sample_read_pcm_stereo(entry, v->use_decimated, v->loop_start + (k - len), out_l, out_r);
            }
        }
    }
}
#endif

/* ----------------------------------------------------------- vtable hooks --- */

static void sample_init(void *state, float sample_rate, uint32_t seed)
{
    sample_voice_t *v = state;
    memset(v, 0, sizeof *v);
    v->sr = sample_rate;
    v->inv_sr = 1.0f / sample_rate;
    v->blk_phase = (3u << 8);
    v->rel_t = -1.0f;
    (void)seed;
}

/* The voice state lives inside an engine_voice_t; recover the owning track
 * the same way engine_track_siblings() does.  A standalone state (the asm
 * bench, a unit test) has no engine and reads track 0. */
static int sample_voice_track(const void *state)
{
    if (!state) return 0;
    {
        const engine_voice_t *ev = (const engine_voice_t *)(
            (const char *)state - offsetof(engine_voice_t, state));
        engine_t *e = ev->engine;

        if (e && ev >= &e->voices[0] && ev < &e->voices[ENGINE_MAX_VOICES])
            return ev->render_track;
    }
    return 0;
}

SMP_COLD static void sample_note_on(void *state, const void *track_cache, const float *p,
                           int note, float velocity, int16_t cents)
{
    sample_voice_t *v = state;
    int sample_id = (int)(p[SMP_PARAM_SAMPLE] + 0.5f);
    const sample_entry_t *entry;
    int n = sample_pool_count();

    (void)track_cache;
    v->track = (uint8_t)sample_voice_track(v);
    smp_mirror_params((int)v->track, p);
    if (n <= 0) {
        v->active = 0;
        v->done = 1;
        return;
    }
    if (sample_id < 0) sample_id = 0;
    if (sample_id >= n) sample_id = n - 1;
    entry = sample_pool_get(sample_id);

    v->note = (uint8_t)note;
    v->vel = velocity;
    /* The per-note offset sits next to TUNE/FINE in the ratio, so it does not
     * disturb the sample's own pitch envelope (pitch_start/step). */
    v->cents_st = (cents != 0) ? (float)cents * 0.01f : 0.0f;
    v->sample_id = (uint8_t)sample_id;
    v->active = 1;
    v->done = 0;
    v->c_setup_ok = 0;
    v->c_ratio_ok = 0;
    v->fading = 0;
    v->kill_after = 0;
    v->fade = 1.0f;
    v->fade_step = 0.0f;
    v->choke_group = (uint8_t)(p[SMP_PARAM_CHOKE] + 0.5f);
    v->env_t = 0.0f;
    v->rel_t = -1.0f;
    v->rel_level = 0.0f;
    v->pitch_rel_level = 0.0f;
    v->env_level = 0.0f;
    v->c_epoch = 0xFFFFFFFEu;
    v->env_start = 0.0f;
    v->env_step = 0.0f;
    v->pitch_start = 0.0f;
    v->pitch_step = 0.0f;

    /* Slice: 1..16 fixed; 0 = whole region. */
    v->fixed_slice = 0;
    if (p[SMP_PARAM_SLICE] >= 0.5f) {
        v->fixed_slice = (uint8_t)(p[SMP_PARAM_SLICE] + 0.5f);
        if (v->fixed_slice > SAMPLE_MAX_SLICES) v->fixed_slice = SAMPLE_MAX_SLICES;
    }

    /* Choke & retrigger handling via engine_track_siblings. */
    {
        engine_voice_t *siblings[ENGINE_MAX_VOICES];
        int n_sibs = engine_track_siblings(state, siblings, ENGINE_MAX_VOICES);
        int i;

        for (i = 0; i < n_sibs; i++) {
            sample_voice_t *other = (sample_voice_t *)siblings[i]->state;
            if (!other->active || other->fading) continue;

            int same_inst = (other->sample_id == v->sample_id &&
                             other->fixed_slice == v->fixed_slice &&
                             other->note == v->note);
            int same_choke = (v->choke_group > 0 && other->choke_group == v->choke_group);

            if (same_inst) {
                other->fading = 1;
                other->fade = 1.0f;
                other->fade_step = 1.0f / (0.0008f * other->sr);
            } else if (same_choke) {
                other->fading = 1;
                other->fade = 1.0f;
                other->fade_step = 1.0f / (0.0018f * other->sr);
            }
        }
    }

    v->play_start = 0;
    v->play_end = entry->frames ? entry->frames : 1u;
    v->phase = 0;
    v->direction = (p[SMP_PARAM_REVERSE] >= 0.5f) ? -1 : 1;
    v->loop_mode = 0;
    v->use_decimated = entry->eco;
    v->grain_on = (p[SMP_PARAM_GRAIN_SIZE] >= 0.01f) ? 1u : 0u;
    v->grain_scan_dir = 1;
    v->grain_rng = 0x9E3779B9u ^ ((uint32_t)note * 2654435761u) ^
                   ((uint32_t)sample_id * 2246822519u);
    v->grain_scan = 0.0f;
    v->g_len[0] = 0u;
    v->g_len[1] = 0u;
    v->g_age[0] = 0u;
    v->g_age[1] = 0u;
    v->g_act[0] = 0u;
    v->g_act[1] = 0u;
}

/* Block-rate pitch: the prepare/render paths fold v->note and v->cents_st
 * into the playback ratio every block, so no other state changes. */
static void sample_retune(void *state, int note, int16_t cents)
{
    sample_voice_t *v = state;

    v->note = (uint8_t)note;
    v->cents_st = (cents != 0) ? (float)cents * 0.01f : 0.0f;
    v->c_ratio_ok = 0;
}

static void sample_note_off(void *state, const float *p, int note)
{
    sample_voice_t *v = state;
    (void)p;
    (void)note;
    if (v->active && !v->done && v->rel_t < 0.0f) {
        const env_curve_t *ca = smp_env_curve_get(v->track, SMP_ENV_AMP);
        v->rel_t = 0.0f;
        /* Latch raw (uninverted) envelope levels for AMP and PITCH separately
         * so release does not double-invert AMP or inject AMP level into PITCH. */
        v->rel_level = env_eval(ca, v->env_t, -1.0f, 0.0f);
        if (smp_pitch_active(v->track)) {
            const env_curve_t *cp = smp_env_curve_get(v->track, SMP_ENV_PITCH);
            v->pitch_rel_level = env_eval(cp, v->env_t, -1.0f, 0.0f);
        } else {
            v->pitch_rel_level = 0.0f;
        }
    }
}

/* Resolve the sample + slice + region for this block.  Shared by prepare and
 * the note identity. */
static __attribute__((noinline)) const sample_entry_t *sample_resolve(sample_voice_t *v, const float *p,
                                            uint32_t *total_frames,
                                            uint32_t *start, uint32_t *end)
{
    int sample_id = v->sample_id;
    const sample_entry_t *entry;
    int n = sample_pool_count();

    if (n <= 0) return NULL;
    if (sample_id < 0) sample_id = 0;
    if (sample_id >= n) sample_id = n - 1;
    entry = sample_pool_get(sample_id);
    if (!entry || !entry->in_use || entry->frames == 0) return NULL;
    v->sample_id = (uint8_t)sample_id;
    v->stereo = entry->channels == 2;

    v->use_decimated = entry->eco;
    {
        float base = (entry->sample_rate * v->inv_sr);
        float pitch = v->pitch_start;
        int delta_note = v->note - (int)entry->root_note;
        float delta;

        delta = (float)delta_note + p[SMP_PARAM_TUNE] +
                p[SMP_PARAM_FINE] * 0.01f + pitch;
        if (v->cents_st != 0.0f) delta += v->cents_st;
        base *= dsp_lut_exp2(delta * (1.0f / 12.0f));
        if (entry->eco) {
            v->use_decimated = 1;
        } else if (base > 2.0f) {
            v->use_decimated = 1;
        }
        *total_frames = v->use_decimated ? entry->dec_frames : entry->frames;
    }

    if (v->fixed_slice > 0) {
        uint32_t s0, s1;

        sample_compute_slice_bounds(entry, p[SMP_PARAM_START], p[SMP_PARAM_END],
                                    (int)(p[SMP_PARAM_AUTO_SLICE] + 0.5f),
                                    (int)v->fixed_slice, &s0, &s1, NULL);
        *start = s0;
        *end = s1;
        if (v->use_decimated) {
            *start >>= 1;
            *end >>= 1;
            if (*end <= *start)
                *end = (*start < *total_frames) ? (*start + 1u) : *total_frames;
        }
    } else {
        float st = p[SMP_PARAM_START];
        float en = p[SMP_PARAM_END];

        if (en <= st + 0.01f) en = st + 0.01f;
        if (en > 1.0f) en = 1.0f;
        st += p[SMP_PARAM_VEL_START] * (1.0f - v->vel) * (en - st);
        if (st > en - 0.01f) st = en - 0.01f;
        if (st < 0.0f) st = 0.0f;
        *start = (uint32_t)(st * (float)*total_frames);
        *end = (uint32_t)(en * (float)*total_frames);
        if (*end <= *start + 16u) *end = *total_frames;
    }
    if (*end > *total_frames) *end = *total_frames;
    if (*start >= *end) *start = 0;
    return entry;
}

static ENGINE_FLASHFUNC __attribute__((noinline))
const sample_entry_t *sample_prepare_setup(sample_voice_t *v, const float *p,
                                           uint32_t *total_frames)
{
    const sample_entry_t *entry;
    uint32_t st = 0, en = 0;
    int track;

    {
        sample_entry_t *mut = sample_pool_get_mut(v->sample_id);
        int want_auto = (int)(p[SMP_PARAM_AUTO_SLICE] + 0.5f);

        if (mut && want_auto > 0 && mut->auto_applied != (uint8_t)want_auto)
            sample_apply_auto_slice(mut, want_auto);
    }

    track = sample_voice_track(v);
    v->track = (uint8_t)track;
    smp_mirror_params(track, p);

    entry = sample_resolve(v, p, total_frames, &st, &en);
    if (!entry) return NULL;

    v->play_start = st;
    v->play_end = en;
    v->loop_mode = (uint8_t)(p[SMP_PARAM_LOOP_MODE] + 0.5f);
    if (v->loop_mode > SMP_LOOP_PPONG) v->loop_mode = SMP_LOOP_PPONG;
    if (v->loop_mode > 0) {
        uint32_t span = v->play_end - v->play_start;
        uint32_t ls = (uint32_t)(p[SMP_PARAM_LOOP_START] * (float)span);
        uint32_t le = (uint32_t)(p[SMP_PARAM_LOOP_END] * (float)span);

        v->loop_start = v->play_start + ls;
        v->loop_end = v->play_start + le;
        if (v->loop_end <= v->loop_start + 16u) v->loop_end = v->play_end;
        {
            uint32_t loop_len = v->loop_end - v->loop_start;

            v->xfade_len = (uint32_t)(p[SMP_PARAM_LOOP_XFADE] * 0.25f *
                                      (float)loop_len);
            if (v->xfade_len > 1024u) v->xfade_len = 1024u;
            if (v->xfade_len < 32u && p[SMP_PARAM_LOOP_XFADE] > 0.01f &&
                loop_len > 64u)
                v->xfade_len = 32u;
        }
    } else {
        v->loop_start = v->play_start;
        v->loop_end = v->play_end;
        v->xfade_len = 0;
    }
    v->c_entry = entry;
    v->c_total = *total_frames;
    v->c_pool_gen = atomic_load_explicit(&s_pool_gen, memory_order_acquire);
    v->c_eco = entry->eco;
    v->c_smp = p[SMP_PARAM_SAMPLE];
    v->c_as = p[SMP_PARAM_AUTO_SLICE];
    v->c_lm = p[SMP_PARAM_LOOP_MODE];
    v->c_ls = p[SMP_PARAM_LOOP_START];
    v->c_le = p[SMP_PARAM_LOOP_END];
    v->c_xf = p[SMP_PARAM_LOOP_XFADE];
    v->c_st = p[SMP_PARAM_START];
    v->c_en = p[SMP_PARAM_END];
    v->c_sl = p[SMP_PARAM_SLICE];
    v->c_ratio_ok = 0;
    v->c_setup_ok = 1;
    return entry;
}

static ENGINE_FLASHFUNC __attribute__((noinline))
void sample_fetch_slow(const sample_voice_t *v, const sample_entry_t *entry,
                       const int16_t *buf, int32_t base_frame,
                       uint32_t span_frames)
{
#if SAMPLE_ENABLE_SINC_STEREO
    if (v->stereo) {
        int16_t l, r;

        for (uint32_t j = 0; j < span_frames; j++) {
            sample_fetch_frame_stereo(v, entry, base_frame + (int32_t)j, &l, &r);
            s_scratch_l[j] = l;
            s_scratch_r[j] = r;
            s_scratch[j] = (int16_t)(((int32_t)l + (int32_t)r) >> 1);
        }
    } else
#endif
    if (v->direction > 0 && v->loop_mode == 1 &&
               v->xfade_len == 0 && entry->channels == 1 &&
               base_frame >= (int32_t)v->loop_start &&
               v->loop_end > v->loop_start) {
        uint32_t len = v->loop_end - v->loop_start;
        uint32_t k = (uint32_t)(base_frame - (int32_t)v->loop_start) % len;
        uint32_t max_f = (v->use_decimated || entry->eco)
                         ? entry->dec_frames : entry->frames;

        if (v->loop_end <= max_f) {
            for (uint32_t j = 0; j < span_frames; j++) {
                s_scratch[j] = buf[v->loop_start + k];
                if (++k >= len) k = 0;
            }
        } else {
            for (uint32_t j = 0; j < span_frames; j++)
                s_scratch[j] = sample_fetch_frame(v, entry, base_frame + (int32_t)j);
        }
    } else {
        for (uint32_t j = 0; j < span_frames; j++)
            s_scratch[j] = sample_fetch_frame(v, entry, base_frame + (int32_t)j);
    }
}

static ENGINE_FLASHFUNC __attribute__((noinline)) void
sample_grain_prepare(sample_voice_t *v, const sample_entry_t *entry,
                     const float *p, uint32_t total_frames, uint32_t frames,
                     float ratio)
{
    uint32_t rs = (v->loop_mode > 0) ? v->loop_start : v->play_start;
    uint32_t re = (v->loop_mode > 0) ? v->loop_end : v->play_end;
    float rs_f, re_f, span_f;
    uint32_t g_len;
    float scan_p, spray_p, jitter_p, shape_p;

    if (re > total_frames) re = total_frames;
    if (re <= rs + 4u) {
        rs = v->play_start;
        re = v->play_end;
        if (re > total_frames) re = total_frames;
        if (re <= rs) rs = 0u;
    }
    rs_f = (float)rs;
    re_f = (float)re;
    span_f = re_f - rs_f;
    if (span_f < 1.0f) span_f = 1.0f;

    v->g_pcm = (v->use_decimated || entry->eco) ? entry->pcm_dec : entry->pcm;
    v->g_max_frames = total_frames;
    v->g_channels = entry->channels;
    v->g_reg_start_u = rs;
    v->g_reg_end_u = re;
    v->g_reg_start_f = rs_f;
    v->g_reg_end_f = re_f;
    v->g_reg_span_f = span_f;

    g_len = (uint32_t)((0.015f + p[SMP_PARAM_GRAIN_SIZE] * 0.235f) * v->sr);
    if (g_len < 64u) g_len = 64u;

    scan_p = p[SMP_PARAM_GRAIN_SCAN];
    spray_p = p[SMP_PARAM_GRAIN_SPRAY];
    jitter_p = p[SMP_PARAM_GRAIN_JITTER];
    shape_p = p[SMP_PARAM_GRAIN_SHAPE];

    if (v->g_len[0] == 0u) {
        v->grain_scan = (scan_p < 0.0f) ? (re_f - 1.0f) : rs_f;
        v->grain_scan_dir = 1;
        v->g_age[0] = g_len;
        v->g_len[0] = g_len;
        v->g_age[1] = g_len >> 1;
        v->g_len[1] = g_len;
    } else if (v->grain_scan < rs_f || v->grain_scan >= re_f) {
        v->grain_scan = (scan_p < 0.0f) ? (re_f - 1.0f) : rs_f;
    }

    for (int k = 0; k < 2; k++) {
        if (v->g_age[k] >= v->g_len[k]) {
            float duty = (shape_p <= 0.5f) ? 1.0f : (1.0f - (shape_p - 0.5f) * 1.5f);
            float ramp_frac = (shape_p <= 0.5f) ? (0.5f - shape_p * 0.7f) : 0.15f;
            uint32_t act, ramp;
            float pos, j_ratio = 1.0f;
            uint32_t x;

            if (duty < 0.25f) duty = 0.25f;
            act = (uint32_t)((float)g_len * duty);
            if (act < 32u) act = 32u;
            ramp = (uint32_t)((float)act * ramp_frac);
            if (ramp < 8u) ramp = 8u;
            if (ramp > (act >> 1)) ramp = act >> 1;
            if (ramp == 0u) ramp = 1u;

            v->g_len[k] = g_len;
            v->g_age[k] = 0u;
            v->g_act[k] = act;
            v->g_inv_ramp[k] = 1.0f / (float)ramp;

            x = v->grain_rng;
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            if (x == 0u) x = 0x9E3779B9u;
            pos = v->grain_scan +
                  ((float)(int32_t)x * (1.0f / 2147483648.0f)) *
                  (spray_p * 0.5f * span_f);
            if (pos >= re_f) pos -= span_f;
            else if (pos < rs_f) pos += span_f;
            if (pos >= re_f || pos < rs_f) pos = rs_f;

            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            if (x == 0u) x = 0x9E3779B9u;
            v->grain_rng = x;
            if (jitter_p > 0.001f) {
                float u2 = (float)(int32_t)x * (1.0f / 2147483648.0f);
                j_ratio = dsp_lut_exp2(u2 * jitter_p);
            }
            v->g_pos[k] = pos;
            v->g_inc[k] = ratio * j_ratio * (float)v->direction;
        }
    }

    {
        float scan_step = scan_p * (float)frames *
                          (v->use_decimated ? 0.5f : 1.0f) *
                          (float)v->grain_scan_dir;
        v->grain_scan += scan_step;
        if (v->loop_mode == SMP_LOOP_OFF) {
            if (scan_p > 0.001f && v->grain_scan >= re_f) {
                v->grain_scan = re_f;
                v->done = 2u;
            } else if (scan_p < -0.001f && v->grain_scan <= rs_f) {
                v->grain_scan = rs_f;
                v->done = 2u;
            }
        } else if (v->loop_mode == SMP_LOOP_FWD) {
            if (v->grain_scan >= re_f) {
                float d = v->grain_scan - rs_f;

                v->grain_scan = rs_f + (d - (float)(uint32_t)(d / span_f) * span_f);
            } else if (v->grain_scan < rs_f) {
                float d = rs_f - v->grain_scan;

                v->grain_scan = re_f - (d - (float)(uint32_t)(d / span_f) * span_f);
            }
            if (v->grain_scan >= re_f || v->grain_scan < rs_f)
                v->grain_scan = rs_f;
        } else {
            if (v->grain_scan >= re_f) {
                v->grain_scan = re_f - (v->grain_scan - re_f);
                v->grain_scan_dir = -v->grain_scan_dir;
            } else if (v->grain_scan < rs_f) {
                v->grain_scan = rs_f + (rs_f - v->grain_scan);
                v->grain_scan_dir = -v->grain_scan_dir;
            }
            if (v->grain_scan >= re_f) v->grain_scan = re_f - 1.0f;
            if (v->grain_scan < rs_f) v->grain_scan = rs_f;
        }
        v->phase = ((uint64_t)(uint32_t)v->grain_scan) << 32;
    }
}

ENGINE_RAMFUNC_HI static void sample_prepare(void *state, uint32_t frames, const float *p)
{
    sample_voice_t *v = state;
    const sample_entry_t *entry;
    uint32_t total_frames = 0;
    float dt = (float)frames * v->inv_sr;

    if (!v->active || v->done) {
        v->env_start = 0.0f;
        v->env_step = 0.0f;
        v->pitch_start = 0.0f;
        v->pitch_step = 0.0f;
        v->gain = 0.0f;
        return;
    }
    if (v->kill_after) {
        v->done = 1;
        v->active = 0;
        v->env_start = 0.0f;
        v->env_step = 0.0f;
        v->gain = 0.0f;
        return;
    }

    if (v->c_setup_ok && v->c_entry && v->c_entry->in_use &&
        v->c_pool_gen == atomic_load_explicit(&s_pool_gen, memory_order_acquire) &&
        v->c_eco == v->c_entry->eco &&
        p[SMP_PARAM_SAMPLE] == v->c_smp &&
        p[SMP_PARAM_AUTO_SLICE] == v->c_as &&
        p[SMP_PARAM_LOOP_MODE] == v->c_lm &&
        p[SMP_PARAM_LOOP_START] == v->c_ls &&
        p[SMP_PARAM_LOOP_END] == v->c_le &&
        p[SMP_PARAM_LOOP_XFADE] == v->c_xf &&
        p[SMP_PARAM_START] == v->c_st &&
        p[SMP_PARAM_END] == v->c_en &&
        p[SMP_PARAM_SLICE] == v->c_sl) {
        entry = v->c_entry;
        total_frames = v->c_total;
    } else {
        entry = sample_prepare_setup(v, p, &total_frames);
        if (!entry) {
            v->active = 0;
            v->done = 1;
            v->gain = 0.0f;
            v->env_start = 0.0f;
            v->env_step = 0.0f;
            return;
        }
    }

    if (v->phase < (((uint64_t)v->play_start) << 32))
        v->phase = ((uint64_t)v->play_start) << 32;
    if (v->loop_mode == SMP_LOOP_OFF) {
        if ((v->phase >> 32) >= v->play_end)
            v->phase = ((uint64_t)(v->play_end > 0 ? v->play_end - 1u : 0)) << 32;
    } else if (v->loop_mode == SMP_LOOP_FWD && v->loop_end > v->loop_start) {
        uint32_t len = v->loop_end - v->loop_start;
        uint32_t xfade = v->xfade_len;
        if (xfade >= (len >> 1)) xfade = len >> 1;
        uint32_t P = (xfade > 0u) ? (len - xfade) : len;
        if (P == 0u) P = 1u;
        uint32_t cur_p = (uint32_t)(v->phase >> 32);
        if (cur_p >= v->loop_start + P) {
            uint32_t k = (cur_p - v->loop_start) % P;
            v->phase = (((uint64_t)(v->loop_start + k)) << 32) |
                       (v->phase & 0xFFFFFFFFu);
        }
    } else if (v->loop_mode == SMP_LOOP_PPONG && v->loop_end > v->loop_start) {
        uint32_t len = v->loop_end - v->loop_start;
        uint32_t cycle = len << 1;
        uint32_t cur_p = (uint32_t)(v->phase >> 32);
        if (cycle > 0u && cur_p >= v->loop_start + cycle) {
            uint32_t k = (cur_p - v->loop_start) % cycle;
            v->phase = (((uint64_t)(v->loop_start + k)) << 32) |
                       (v->phase & 0xFFFFFFFFu);
        }
    }

    /* Pitch envelope first: the ratio for this block depends on it. */
    if (smp_pitch_active(v->track)) {
        const env_curve_t *cp = smp_env_curve_get(v->track, SMP_ENV_PITCH);
        float rl = v->rel_t >= 0.0f ? v->pitch_rel_level : 0.0f;
        float t0 = v->env_t;
        float t1 = t0 + dt;
        float e0, e1;

        e0 = env_eval(cp, t0, v->rel_t, rl);
        e1 = env_eval(cp, t1, v->rel_t >= 0.0f ? v->rel_t + dt : -1.0f, rl);
        e0 = env_eval_invert(e0, smp_env_invert_bit(v->track, SMP_ENV_PITCH), 1);
        e1 = env_eval_invert(e1, smp_env_invert_bit(v->track, SMP_ENV_PITCH), 1);
        v->pitch_start = e0 * 12.0f;
        v->pitch_step = (e1 - e0) * 12.0f;
    } else {
        v->pitch_start = 0.0f;
        v->pitch_step = 0.0f;
    }

    /* Amp envelope: evaluate both ends of the block from env_eval(), then
     * ramp linearly in the leaf loop. */
    {
        const env_curve_t *ca = smp_env_curve_get(v->track, SMP_ENV_AMP);
        float rl = v->rel_t >= 0.0f ? v->rel_level : 0.0f;
        float e0, e1;
        int inv = smp_env_invert_bit(v->track, SMP_ENV_AMP);

        if (v->rel_t < 0.0f && v->env_t >= ca->t_a + ca->t_h + ca->t_d && !inv) {
            v->env_start = ca->s;
            v->env_step = 0.0f;
        } else {
#if PLAY
            if (v->env_t > 0.0f && v->rel_t != 0.0f) {
                e0 = v->env_level;
            } else {
                e0 = env_eval(ca, v->env_t, v->rel_t, rl);
                e0 = env_eval_invert(e0, inv, 0);
            }
            e1 = env_eval(ca, v->env_t + dt,
                          v->rel_t >= 0.0f ? v->rel_t + dt : -1.0f, rl);
            e1 = env_eval_invert(e1, inv, 0);
#else
            e0 = env_eval(ca, v->env_t, v->rel_t, rl);
            e1 = env_eval(ca, v->env_t + dt,
                          v->rel_t >= 0.0f ? v->rel_t + dt : -1.0f, rl);
            e0 = env_eval_invert(e0, inv, 0);
            e1 = env_eval_invert(e1, inv, 0);
#endif
            if (v->rel_t >= 0.0f && v->rel_t + dt >= ca->t_r) v->kill_after = 1;
            v->env_start = e0;
            v->env_step = (frames == ENGINE_BLOCK_FRAMES) ? (e1 - e0) * (1.0f / (float)ENGINE_BLOCK_FRAMES)
                                          : (e1 - e0) / (float)frames;
        }
    }
    v->env_level = v->env_start + v->env_step * (float)frames;
    v->env_t += dt;
    if (v->rel_t >= 0.0f) v->rel_t += dt;

    /* Voice gain: level * velocity depth * choke fade (ramped per sample). */
    {
        float vel_gain = 1.0f - p[SMP_PARAM_VEL_AMP] +
                         p[SMP_PARAM_VEL_AMP] * v->vel;
        float base_gain = p[SMP_PARAM_LEVEL] * vel_gain;

        if (v->fading) {
            float f0 = v->fade;
            float f1 = f0 - v->fade_step * (float)frames;
            float e0, e1;
            float inv_n = (frames == ENGINE_BLOCK_FRAMES)
                              ? (1.0f / (float)ENGINE_BLOCK_FRAMES)
                              : (1.0f / (float)frames);

            if (f1 <= 0.0f) {
                f1 = 0.0f;
                v->done = 2u;
            }
            e0 = v->env_start * f0;
            e1 = v->env_level * f1;
            v->env_start = e0;
            v->env_step = (e1 - e0) * inv_n;
            v->fade = f1;
        }
        v->gain = base_gain;
    }

    v->eco = (p[SMP_PARAM_ECO] >= 0.5f) ? 1 : 0;
    v->grain_on = (p[SMP_PARAM_GRAIN_SIZE] >= 0.01f) ? 1u : 0u;

    /* SDRAM rule: copy the source span for this block into SRAM scratch. */
    {
        float ratio;

        if (v->c_ratio_ok && v->pitch_start == 0.0f && v->cents_st == 0.0f &&
            v->note == v->c_note && p[SMP_PARAM_TUNE] == v->c_tune &&
            p[SMP_PARAM_FINE] == v->c_fine) {
            ratio = v->c_ratio;
        } else {
            float semis = (v->pitch_start +
                           (float)(v->note - (int)entry->root_note)) +
                          p[SMP_PARAM_TUNE] +
                          p[SMP_PARAM_FINE] * 0.01f;

            if (v->cents_st != 0.0f) semis += v->cents_st;
            ratio = (entry->sample_rate * v->inv_sr) *
                    dsp_lut_exp2(semis * (1.0f / 12.0f));
            if (v->use_decimated) ratio *= 0.5f;
            if (v->pitch_start == 0.0f && v->cents_st == 0.0f) {
                v->c_ratio = ratio;
                v->c_tune = p[SMP_PARAM_TUNE];
                v->c_fine = p[SMP_PARAM_FINE];
                v->c_note = v->note;
                v->c_ratio_ok = 1;
            }
        }

        if (v->grain_on) {
            sample_grain_prepare(v, entry, p, total_frames, frames, ratio);
            return;
        }
        v->g_len[0] = 0u;
        v->g_act[1] = 0u;

        uint32_t cur_pos = (uint32_t)(v->phase >> 32);
        uint32_t cur_frac = (uint32_t)(v->phase & 0xFFFFFFFFu);
#if PLAY
        int32_t base_frame = (int32_t)cur_pos;
        uint32_t span_frames = (uint32_t)((float)frames * ratio) + 3u;
#else
        int32_t base_frame = (int32_t)cur_pos - 3;
        uint32_t span_frames = (uint32_t)((float)frames * ratio) + 12u;
#endif
        int fast_path = 0;
        uint32_t fast_src_frame = 0;
        const int16_t *buf;

        if (span_frames > SAMPLE_SCRATCH_CAP - 12u) span_frames = SAMPLE_SCRATCH_CAP - 12u;
        {
            float max_ratio = (frames == ENGINE_BLOCK_FRAMES)
                ? (float)(SAMPLE_SCRATCH_CAP - 16u) * (1.0f / (float)ENGINE_BLOCK_FRAMES)
                : (float)(SAMPLE_SCRATCH_CAP - 16u) /
                  (float)(frames > 0u ? frames : 32u);
            if (ratio > max_ratio) ratio = max_ratio;
        }

        if (v->direction > 0 && base_frame >= (int32_t)v->play_start) {
            if (v->loop_mode == 0) {
                if (base_frame + (int32_t)span_frames <= (int32_t)v->play_end &&
                    base_frame + (int32_t)span_frames <= (int32_t)total_frames) {
                    fast_path = 1;
                    fast_src_frame = (uint32_t)base_frame;
                }
            } else if (v->loop_mode == 1) {
                if (base_frame + (int32_t)span_frames <= (int32_t)v->loop_start) {
                    fast_path = 1;
                    fast_src_frame = (uint32_t)base_frame;
                } else if (base_frame >= (int32_t)v->loop_start) {
                    uint32_t len = v->loop_end - v->loop_start;
                    uint32_t xfade = v->xfade_len;

                    if (xfade >= len >> 1) xfade = (len >> 1);
                    if (xfade > 0) {
                        uint32_t P = len - xfade;
                        uint32_t k;

                        if (P == 0) P = 1;
                        k = (uint32_t)(base_frame - (int32_t)v->loop_start) % P;
                        if (k + span_frames <= P - xfade) {
                            fast_path = 1;
                            fast_src_frame = v->loop_start + xfade + k;
                        }
                    } else if (base_frame + (int32_t)span_frames <= (int32_t)v->loop_end &&
                               base_frame + (int32_t)span_frames <= (int32_t)total_frames) {
                        fast_path = 1;
                        fast_src_frame = (uint32_t)base_frame;
                    } else if (len > 0) {
                        uint32_t k = (uint32_t)(base_frame -
                                                (int32_t)v->loop_start) % len;
                        if (k + span_frames <= len) {
                            fast_path = 1;
                            fast_src_frame = v->loop_start + k;
                        }
                    }
                }
            }
        }

        buf = (v->use_decimated || entry->eco) ? entry->pcm_dec : entry->pcm;
        if (!buf) {
            v->active = 0;
            v->done = 1;
            v->gain = 0.0f;
            v->env_start = 0.0f;
            v->env_step = 0.0f;
            return;
        }
        if (fast_path) {
#if SAMPLE_ENABLE_SINC_STEREO
            if (v->stereo) {
                const int16_t *src = buf + fast_src_frame * 2u;
                for (uint32_t j = 0; j < span_frames; j++) {
                    int32_t l = src[j * 2u];
                    int32_t r = src[j * 2u + 1u];

                    s_scratch_l[j] = (int16_t)l;
                    s_scratch_r[j] = (int16_t)r;
                    s_scratch[j] = (int16_t)((l + r) >> 1);
                }
            } else
#endif
            if (entry->channels == 1) {
                const int16_t *src = buf + fast_src_frame;
#if defined(__arm__) && PLAY
                if (((uintptr_t)src & 3u) == 0u &&
                    ((uintptr_t)s_scratch & 3u) == 0u &&
                    span_frames >= 8u) {
                    const uint32_t *s = (const uint32_t *)src;
                    uint32_t *d = (uint32_t *)s_scratch;
                    uint32_t n = span_frames >> 3;
                    uint32_t done = n << 3;

                    __asm__ volatile(
                        "1:\n\t"
                        "ldmia %[s]!, {r0-r3}\n\t"
                        "stmia %[d]!, {r0-r3}\n\t"
                        "subs %[n], %[n], #1\n\t"
                        "bne 1b\n\t"
                        : [s] "+r"(s), [d] "+r"(d), [n] "+r"(n)
                        :
                        : "r0", "r1", "r2", "r3", "cc", "memory");
                    for (uint32_t j = done; j < span_frames; j++)
                        s_scratch[j] = src[j];
                } else {
                    typedef uint32_t __attribute__((aligned(2))) u32_u;
                    const u32_u *s32 = (const u32_u *)src;
                    uint32_t *d32 = (uint32_t *)s_scratch;
                    uint32_t n32 = span_frames >> 1;

                    for (uint32_t j = 0; j < n32; j++) d32[j] = s32[j];
                    if (span_frames & 1u)
                        s_scratch[span_frames - 1] = src[span_frames - 1];
                }
#else
                typedef uint32_t __attribute__((aligned(2))) u32_u;
                const u32_u *s32 = (const u32_u *)src;
                uint32_t *d32 = (uint32_t *)s_scratch;
                uint32_t n32 = span_frames >> 1;

                for (uint32_t j = 0; j < n32; j++) d32[j] = s32[j];
                if (span_frames & 1u)
                    s_scratch[span_frames - 1] = src[span_frames - 1];
#endif
            } else {
                const int16_t *src = buf + fast_src_frame * 2u;
                for (uint32_t j = 0; j < span_frames; j++) {
                    int32_t l = src[j * 2u];
                    int32_t r = src[j * 2u + 1u];

                    s_scratch[j] = (int16_t)((l + r) >> 1);
                }
            }
        } else {
            sample_fetch_slow(v, entry, buf, base_frame, span_frames);
        }

        {
            uint32_t frac23 = (uint32_t)(cur_frac >> 9);

#if PLAY
            v->blk_phase = frac23 & 0x007FFFFFu;
#else
            v->blk_phase = (3u << 23) | (frac23 & 0x007FFFFFu);
#endif
            v->blk_phase_inc = (uint32_t)(ratio * 8388608.0f + 0.5f);
        }
        {
            float adv = ratio * (float)frames;

            if (adv >= 1.0f)
                v->phase += (uint64_t)((uint32_t)(adv * 8388608.0f)) << 9;
            else
                v->phase += (uint32_t)(ratio * (float)frames * 4294967296.0f + 0.5f);
        }
    }

    if (v->loop_mode == 0 && (v->phase >> 32) >= v->play_end) {
        v->done = 2u;
    }
}

ENGINE_RAMFUNC_HI static void sample_prepare_ep(void *state, uint32_t frames,
                                                const float *p, uint32_t epoch)
{
    sample_voice_t *v = state;

    if (__builtin_expect(v->c_epoch != epoch, 0)) {
        v->c_epoch = epoch;
        if (v->active && !v->done && v->c_setup_ok)
            smp_mirror_params((int)v->track, p);
    }
    sample_prepare(state, frames, p);
}

/* -------------------------------------------------- .ramfunc render loops --- */

#if SAMPLE_ENABLE_SINC_STEREO
#if PLAY
ENGINE_FLASHFUNC void sample_sinc_render(void *state, float *restrict out,
                                       uint32_t frames, const float *params)
#else
ENGINE_RAMFUNC_HI void sample_sinc_render(void *state, float *restrict out,
                                       uint32_t frames, const float *params)
#endif
{
    sample_voice_t *v = state;
    const float scale = v->gain * (1.0f / 1073741824.0f);
    float g = v->env_start * scale;
    float gstep = v->env_step * scale;
    (void)params;

    /* Unity-speed fast path.  A frame is 2^23 phase units and the sinc phase
     * is bits 15..22, so inc == 1<<23 with a zero sub-frame phase means every
     * sample lands on table row 0, whose only non-zero tap is c[3] = 32767.
     * The 8-tap kernel therefore reduces to one tap; the arithmetic is the
     * same int32 product and the same fmaf, so the output is bit-identical. */
    if ((uint32_t)v->blk_phase_inc == (1u << 23) &&
        ((uint32_t)v->blk_phase & 0x007FFFFFu) == 0u) {
        uint32_t ph = (uint32_t)v->blk_phase;

        for (uint32_t i = 0; i < frames; i++) {
            uint32_t idx = (ph >> 23);
            int32_t acc = (int32_t)s_scratch[idx + 3u] * 32767;

            out[i] = fmaf((float)acc, g, out[i]);
            g += gstep;
            ph += (1u << 23);
        }
        v->blk_phase = ph;
        return;
    }

#if defined(__arm__)
    register float *r_out __asm__("r1") = out;
    register uint32_t r_end __asm__("r2") = (uint32_t)(uintptr_t)(out + frames);
    register uint32_t r_ph __asm__("r4") = (uint32_t)v->blk_phase;
    register uint32_t r_inc __asm__("ip") = (uint32_t)v->blk_phase_inc;
    register float r_g __asm__("s2") = g;
    register float r_gstep __asm__("s3") = gstep;

    __asm__ volatile(
        "movw    lr, #:lower16:s_scratch\n\t"
        "movt    lr, #:upper16:s_scratch\n\t"
        "movw    r5, #:lower16:s_sinc_table\n\t"
        "movt    r5, #:upper16:s_sinc_table\n\t"
        ".p2align 2\n\t"
        "0:\n\t"
        "ubfx    r6, r4, #15, #8\n\t"
        "lsrs    r7, r4, #23\n\t"
        "add.w   r6, r5, r6, lsl #4\n\t"
        "add.w   r7, lr, r7, lsl #1\n\t"
        "ldmia.w r6, {r8, r9, sl, fp}\n\t"
        "ldr.w   r0, [r7]\n\t"
        "ldr.w   r3, [r7, #4]\n\t"
        "smuad   r8, r0, r8\n\t"
        "smlad   r8, r3, r9, r8\n\t"
        "ldr.w   r0, [r7, #8]\n\t"
        "ldr.w   r3, [r7, #12]\n\t"
        "smlad   r8, r0, sl, r8\n\t"
        "smlad   r8, r3, fp, r8\n\t"
        "vmov    s0, r8\n\t"
        "vcvt.f32.s32 s0, s0\n\t"
        "vldr    s1, [r1]\n\t"
        "vmul.f32 s0, s0, s2\n\t"
        "vadd.f32 s1, s1, s0\n\t"
        "vadd.f32 s2, s2, s3\n\t"
        "vstmia  r1!, {s1}\n\t"
        "add.w   r4, r4, ip\n\t"
        "cmp     r1, r2\n\t"
        "bne.n   0b\n\t"
        : "+r" (r_out), "+r" (r_ph), "+t" (r_g)
        : "r" (r_end), "r" (r_inc), "t" (r_gstep)
        : "r0", "r3", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "lr",
          "s0", "s1", "memory", "cc"
    );
    v->blk_phase = r_ph;
#else
    {
        uint32_t ph = (uint32_t)v->blk_phase;
        uint32_t inc = (uint32_t)v->blk_phase_inc;
        uint32_t i;

        for (i = 0; i < frames; i++) {
            uint32_t phase = (ph >> 15) & 0xFFu;
            uint32_t idx = (ph >> 23);
            const int16_t *c = &s_sinc_table[phase][0];
            const int16_t *s = &s_scratch[idx];
            int32_t acc = (int32_t)s[0] * (int32_t)c[0] + (int32_t)s[1] * (int32_t)c[1];

            acc += (int32_t)s[2] * (int32_t)c[2] + (int32_t)s[3] * (int32_t)c[3];
            acc += (int32_t)s[4] * (int32_t)c[4] + (int32_t)s[5] * (int32_t)c[5];
            acc += (int32_t)s[6] * (int32_t)c[6] + (int32_t)s[7] * (int32_t)c[7];
            out[i] = fmaf((float)acc, g, out[i]);
            g += gstep;
            ph += inc;
        }
        v->blk_phase = ph;
    }
#endif
}
#endif /* SAMPLE_ENABLE_SINC_STEREO */

ENGINE_RAMFUNC_HI static void sample_linear_render(void *state, float *restrict out,
                                                uint32_t frames, const float *params)
{
    sample_voice_t *v = state;
    uint32_t ph = (uint32_t)v->blk_phase;
    uint32_t inc = (uint32_t)v->blk_phase_inc;
    const float scale = v->gain * (1.0f / 32768.0f);
    float g = v->env_start * scale;
    /* Block-constant: one product, then the loop adds it (bit-identical; the
     * sinc leaf already hoists it this way). */
    const float gstep = v->env_step * scale;
    (void)params;

#if defined(__arm__)
    if (frames >= 2u) {
        register float *r_out __asm__("r1") = out;
        register uint32_t r_end __asm__("r2") = (uint32_t)(uintptr_t)(out + (frames & ~1u));
        register uint32_t r_ph __asm__("r4") = ph;
        register uint32_t r_inc __asm__("ip") = inc;
        register float r_g __asm__("s2") = g;
        register float r_gstep __asm__("s3") = gstep;

        __asm__ volatile(
            "movw    r6, #:lower16:s_scratch\n\t"
            "movt    r6, #:upper16:s_scratch\n\t"
            ".p2align 2\n\t"
            "0:\n\t"
            "lsrs    r5, r4, #23\n\t"
            "add.w   r5, r6, r5, lsl #1\n\t"
            "ldr     r7, [r5]\n\t"
            "ubfx    r9, r4, #8, #15\n\t"
            "add.w   r4, r4, ip\n\t"
            "sxth    r8, r7\n\t"
            "asrs    r7, r7, #16\n\t"
            "sub     r7, r7, r8\n\t"
            "mul     r7, r7, r9\n\t"
            "add     r7, r8, r7, asr #15\n\t"
            "vmov    s0, r7\n\t"
            "lsrs    r5, r4, #23\n\t"
            "add.w   r5, r6, r5, lsl #1\n\t"
            "ldr     r7, [r5]\n\t"
            "ubfx    r9, r4, #8, #15\n\t"
            "add.w   r4, r4, ip\n\t"
            "sxth    r8, r7\n\t"
            "asrs    r7, r7, #16\n\t"
            "sub     r7, r7, r8\n\t"
            "mul     r7, r7, r9\n\t"
            "add     r7, r8, r7, asr #15\n\t"
            "vmov    s1, r7\n\t"
            "vcvt.f32.s32 s0, s0\n\t"
            "vcvt.f32.s32 s1, s1\n\t"
            "vldmia  r1, {s4, s5}\n\t"
            "vmul.f32 s0, s0, s2\n\t"
            "vadd.f32 s2, s2, s3\n\t"
            "vmul.f32 s1, s1, s2\n\t"
            "vadd.f32 s2, s2, s3\n\t"
            "vadd.f32 s4, s4, s0\n\t"
            "vadd.f32 s5, s5, s1\n\t"
            "vstmia  r1!, {s4, s5}\n\t"
            "cmp     r1, r2\n\t"
            "bne.n   0b\n\t"
            : "+r" (r_out), "+r" (r_ph), "+t" (r_g)
            : "r" (r_end), "r" (r_inc), "t" (r_gstep)
            : "r5", "r6", "r7", "r8", "r9", "s0", "s1", "s4", "s5", "memory", "cc"
        );
        ph = r_ph;
        g = r_g;
    }
    if (frames & 1u) {
        uint32_t i = frames - 1u;
        uint32_t idx = (ph >> 23);
        int32_t y1 = s_scratch[idx];
        int32_t y2 = s_scratch[idx + 1u];
        int32_t f15 = (int32_t)((ph >> 8) & 0x7FFFu);
        int32_t s = y1 + (((y2 - y1) * f15) >> 15);
        out[i] += (float)s * g;
        ph += inc;
    }
    v->blk_phase = ph;
#else
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t idx = (ph >> 23);
        int32_t y1 = s_scratch[idx];
        int32_t y2 = s_scratch[idx + 1u];
        int32_t f15 = (int32_t)((ph >> 8) & 0x7FFFu);
        int32_t s = y1 + (((y2 - y1) * f15) >> 15);

        out[i] += (float)s * g;
        g += gstep;
        ph += inc;
    }
    v->blk_phase = ph;
#endif
}

#if SAMPLE_ENABLE_SINC_STEREO
void sample_render_stereo(void *state, float *restrict out_l, float *restrict out_r,
                          uint32_t frames, const float *params)
{
    sample_voice_t *v = state;
    if (!v->active || v->done) return;
    (void)params;

    const float inv_scale = (1.0f / 1073741824.0f);
    float g = (v->env_start + 15.5f * v->env_step) * v->gain;
    uint32_t ph = (uint32_t)v->blk_phase;
    uint32_t inc = (uint32_t)v->blk_phase_inc;
    const int16_t *scratch_l = v->stereo ? s_scratch_l : s_scratch;
    const int16_t *scratch_r = v->stereo ? s_scratch_r : s_scratch;

    if (v->eco) {
        float scale_lin = v->gain * (1.0f / 32768.0f);
        float glin = (v->env_start + 15.5f * v->env_step) * scale_lin;

        for (uint32_t i = 0; i < frames; i++) {
            uint32_t idx = (ph >> 23);
            float t = (float)(ph & 0x007FFFFFu) * (1.0f / 8388608.0f);
            float sl = (float)scratch_l[idx] + t * (float)(scratch_l[idx + 1u] - scratch_l[idx]);
            float sr = (float)scratch_r[idx] + t * (float)(scratch_r[idx + 1u] - scratch_r[idx]);

            out_l[i] += sl * glin;
            out_r[i] += sr * glin;
            ph += inc;
        }
    } else {
        for (uint32_t i = 0; i < frames; i++) {
            uint32_t phase = (ph >> 15) & 0xFFu;
            uint32_t idx = (ph >> 23);
            const int16_t *c = &s_sinc_table[phase][0];
            const int16_t *sl = &scratch_l[idx];
            const int16_t *sr = &scratch_r[idx];
            int32_t accl = (int32_t)sl[0] * (int32_t)c[0] + (int32_t)sl[1] * (int32_t)c[1];
            int32_t accr = (int32_t)sr[0] * (int32_t)c[0] + (int32_t)sr[1] * (int32_t)c[1];

            accl += (int32_t)sl[2] * (int32_t)c[2] + (int32_t)sl[3] * (int32_t)c[3];
            accl += (int32_t)sl[4] * (int32_t)c[4] + (int32_t)sl[5] * (int32_t)c[5];
            accl += (int32_t)sl[6] * (int32_t)c[6] + (int32_t)sl[7] * (int32_t)c[7];
            accr += (int32_t)sr[2] * (int32_t)c[2] + (int32_t)sr[3] * (int32_t)c[3];
            accr += (int32_t)sr[4] * (int32_t)c[4] + (int32_t)sr[5] * (int32_t)c[5];
            accr += (int32_t)sr[6] * (int32_t)c[6] + (int32_t)sr[7] * (int32_t)c[7];

            out_l[i] += (float)accl * inv_scale * g;
            out_r[i] += (float)accr * inv_scale * g;
            ph += inc;
        }
    }
    v->blk_phase = ph;
}
#endif /* SAMPLE_ENABLE_SINC_STEREO */

ENGINE_FLASHFUNC static void sample_silent_render(void *state, float *restrict out,
                                                uint32_t frames, const float *params)
{
    (void)state;
    (void)out;
    (void)frames;
    (void)params;
}

ENGINE_RAMFUNC_HI __attribute__((optimize("Os"))) static void
sample_grain_render(void *state, float *restrict out,
                    uint32_t frames, const float *params)
{
    sample_voice_t *v = state;
    const int16_t *pcm = v->g_pcm;
    uint32_t max_f = v->g_max_frames;
    uint32_t rs_u = v->g_reg_start_u;
    uint32_t re_u = v->g_reg_end_u;
    float rs_f = v->g_reg_start_f;
    float re_f = v->g_reg_end_f;
    float rspan_f = v->g_reg_span_f;
    uint8_t ch = v->g_channels;
    const float scale = v->gain * (1.0f / 32768.0f);
    float g = v->env_start * scale;
    const float gstep = v->env_step * scale;
    (void)params;

    if (!pcm || max_f == 0u || re_u <= rs_u) return;

    for (uint32_t i = 0; i < frames; i++) {
        float sum = 0.0f;

        for (int k = 0; k < 2; k++) {
            uint32_t age = v->g_age[k];
            uint32_t act = v->g_act[k];

            if (age < act) {
                float ir = v->g_inv_ramp[k];
                float w = 1.0f;
                float wr = (float)age * ir;
                float wf = (float)(act - age) * ir;
                float pos = v->g_pos[k];
                uint32_t i0, i1;
                float frac;
                int32_t s0, s1;

                if (wr < w) w = wr;
                if (wf < w) w = wf;
                w = w * w * (3.0f - 2.0f * w);
                if (pos >= re_f) pos -= rspan_f;
                else if (pos < rs_f) pos += rspan_f;
                if (pos >= re_f || pos < rs_f) pos = rs_f;
                i0 = (uint32_t)pos;
                frac = pos - (float)i0;
                i1 = i0 + 1u;
                if (i0 >= max_f) i0 = max_f - 1u;
                if (i1 >= re_u) i1 = rs_u;
                if (i1 >= max_f) i1 = max_f - 1u;
                if (ch == 2u) {
                    s0 = ((int32_t)pcm[i0 * 2u] + (int32_t)pcm[i0 * 2u + 1u]) >> 1;
                    s1 = ((int32_t)pcm[i1 * 2u] + (int32_t)pcm[i1 * 2u + 1u]) >> 1;
                } else {
                    s0 = pcm[i0];
                    s1 = pcm[i1];
                }
                sum += ((float)s0 + frac * (float)(s1 - s0)) * w;
                v->g_pos[k] = pos + v->g_inc[k];
            }
            v->g_age[k] = age + 1u;
        }
        out[i] += sum * g;
        g += gstep;
    }
}

ENGINE_RAMFUNC_HI static engine_render_fn sample_select_render(const void *state)
{
    const sample_voice_t *v = state;
    if (!v->active || v->done == 1u) return sample_silent_render;
    if (v->grain_on) return sample_grain_render;
#if PLAY
    return sample_linear_render;
#else
    return v->eco ? sample_linear_render : sample_sinc_render;
#endif
}

static float sample_level(const void *state)
{
    const sample_voice_t *v = state;
    return (v->active && !v->done) ? (v->env_level * v->gain) : 0.0f;
}

static int sample_done(const void *state)
{
    const sample_voice_t *v = state;
    return v->done || !v->active;
}

static void sample_set_param(float *params, int id, float value)
{
    if (id >= 0 && id < SMP_PARAM_COUNT) params[id] = value;
}

int sample_voice_playhead(const void *voice_state, uint32_t *out_pos,
                          uint32_t *out_frames)
{
    const sample_voice_t *v = voice_state;
    const sample_entry_t *e;
    uint32_t frames;

    if (!v || !out_pos || !out_frames || !v->active || v->done) return -1;
    e = sample_pool_get(v->sample_id);
    if (!e) return -1;
    frames = v->use_decimated ? e->dec_frames : e->frames;
    if (frames == 0u) return -1;
    *out_pos = (uint32_t)(v->phase >> 32);
    if (*out_pos > frames) *out_pos = frames;
    *out_frames = frames;
    return 0;
}

static uint16_t sample_voice_weight(const float *params)
{
    int eco = (params[SMP_PARAM_ECO] >= 0.5f) ? 1 : 0;
    int loop = (params[SMP_PARAM_LOOP_MODE] >= 0.5f) ? 1 : 0;
    int grain = (params[SMP_PARAM_GRAIN_SIZE] >= 0.01f) ? 1 : 0;
    uint16_t render_cost = grain ? 18 : (eco ? 12 : 17);
    uint16_t prep_share = loop ? 8 : 6;

    /* Board = Renode x1.6: constants above are Renode x2. */
    return (uint16_t)(((render_cost + prep_share) * 4u + 2u) / 5u);
}

const engine_vtable_t engine_sample = {
    "sample",
    (uint16_t)sizeof(sample_voice_t),
    (uint8_t)SMP_PARAM_COUNT,
    sample_param_info,
    sample_init,
    sample_prepare,
    sample_select_render,
    sample_note_on,
    sample_note_off,
#if PLAY
    sample_linear_render,
#else
    sample_sinc_render,
#endif
    sample_level,
    sample_done,
    sample_set_param,
    0,                          /* track_state_bytes */
    14,
    sample_voice_weight,
    NULL,                       /* track_prepare */
    sample_prepare_ep,          /* prepare_ep */
    NULL,                       /* render_voice */
    sample_retune,
    NULL,                       /* free_state: voices reference the shared
                                    pool by id, nothing to release */
};

