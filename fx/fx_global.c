#include <math.h>
#include "fx/fx_global.h"
#include "rt/fastmath.h"

#include <string.h>
#include <stdatomic.h>

/* The value array is control-only state; SDRAM per the memory rule. */
#if defined(__arm__)
#define FX_GLOBAL_SECTION __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define FX_GLOBAL_SECTION
#endif

static float s_vals[FX_PARAM_GLOB_COUNT] FX_GLOBAL_SECTION;
static uint8_t s_ready;

static void fx_global_control_ensure(void);

static void fx_global_defaults(float *v, int n)
{
    fx_reverb_params_t rp;
    fx_delay_params_t dp;
    int i;

    if (!v) return;
    if (n > FX_PARAM_GLOB_COUNT) n = FX_PARAM_GLOB_COUNT;
    for (i = 0; i < n; i++) v[i] = 0.0f;

    fx_reverb_params_default(&rp);
    fx_delay_params_default(&dp);

    if (n > FX_PARAM_GLOB_REV_PREDELAY) v[FX_PARAM_GLOB_REV_PREDELAY] = rp.predelay_ms;
    if (n > FX_PARAM_GLOB_REV_DECAY) v[FX_PARAM_GLOB_REV_DECAY] = rp.decay_s;
    if (n > FX_PARAM_GLOB_REV_DAMP) v[FX_PARAM_GLOB_REV_DAMP] = rp.damping_hz;
    if (n > FX_PARAM_GLOB_REV_SIZE) v[FX_PARAM_GLOB_REV_SIZE] = rp.size * 100.0f;
    if (n > FX_PARAM_GLOB_REV_MOD_DEPTH) v[FX_PARAM_GLOB_REV_MOD_DEPTH] = rp.mod_depth * 100.0f;
    if (n > FX_PARAM_GLOB_REV_MOD_RATE) v[FX_PARAM_GLOB_REV_MOD_RATE] = rp.mod_rate_hz;
    if (n > FX_PARAM_GLOB_REV_WIDTH) v[FX_PARAM_GLOB_REV_WIDTH] = rp.width * 100.0f;
    if (n > FX_PARAM_GLOB_REV_LOWCUT) v[FX_PARAM_GLOB_REV_LOWCUT] = rp.lowcut_hz;
    if (n > FX_PARAM_GLOB_REV_MIX) v[FX_PARAM_GLOB_REV_MIX] = rp.mix * 100.0f;

    if (n > FX_PARAM_GLOB_DEL_TIME) v[FX_PARAM_GLOB_DEL_TIME] = dp.time_ms;
    if (n > FX_PARAM_GLOB_DEL_SYNC) v[FX_PARAM_GLOB_DEL_SYNC] = (float)dp.sync_div;
    if (n > FX_PARAM_GLOB_DEL_FEEDBACK) v[FX_PARAM_GLOB_DEL_FEEDBACK] = dp.feedback * 100.0f;
    if (n > FX_PARAM_GLOB_DEL_HPF) v[FX_PARAM_GLOB_DEL_HPF] = dp.hpf_hz;
    if (n > FX_PARAM_GLOB_DEL_LPF) v[FX_PARAM_GLOB_DEL_LPF] = dp.lpf_hz;
    if (n > FX_PARAM_GLOB_DEL_SAT) v[FX_PARAM_GLOB_DEL_SAT] = dp.sat_drive * 100.0f;
    if (n > FX_PARAM_GLOB_DEL_WOW) v[FX_PARAM_GLOB_DEL_WOW] = dp.wow_depth * 100.0f;
    if (n > FX_PARAM_GLOB_DEL_MIX) v[FX_PARAM_GLOB_DEL_MIX] = dp.mix * 100.0f;
    if (n > FX_PARAM_GLOB_DEL_PINGPONG)
        v[FX_PARAM_GLOB_DEL_PINGPONG] = dp.pingpong ? 1.0f : 0.0f;

    if (n > FX_PARAM_GLOB_REV_DUCK_ON)    v[FX_PARAM_GLOB_REV_DUCK_ON] = 0.0f;
    if (n > FX_PARAM_GLOB_REV_DUCK_TRACK) v[FX_PARAM_GLOB_REV_DUCK_TRACK] = 0.0f;
    if (n > FX_PARAM_GLOB_REV_DUCK_DEPTH) v[FX_PARAM_GLOB_REV_DUCK_DEPTH] = 80.0f;
    if (n > FX_PARAM_GLOB_REV_DUCK_REL)   v[FX_PARAM_GLOB_REV_DUCK_REL] = 220.0f;
}

static void values_ready(void)
{
    if (!s_ready) {
        fx_global_defaults(s_vals, FX_PARAM_GLOB_COUNT);
        s_ready = 1;
    }
}

static int apply_values(fx_t *fx, const float *v, int n, float bpm)
{
    if (!fx || !v) return -1;
    if (n < FX_PARAM_GLOB_COUNT) return -1;

    {
        fx_reverb_params_t p;

        fx_reverb_params_default(&p);
        p.predelay_ms = v[FX_PARAM_GLOB_REV_PREDELAY];
        p.decay_s = v[FX_PARAM_GLOB_REV_DECAY];
        p.damping_hz = v[FX_PARAM_GLOB_REV_DAMP];
        p.size = v[FX_PARAM_GLOB_REV_SIZE] * 0.01f;
        p.mod_depth = v[FX_PARAM_GLOB_REV_MOD_DEPTH] * 0.01f;
        p.mod_rate_hz = v[FX_PARAM_GLOB_REV_MOD_RATE];
        p.width = v[FX_PARAM_GLOB_REV_WIDTH] * 0.01f;
        p.lowcut_hz = v[FX_PARAM_GLOB_REV_LOWCUT];
        p.mix = v[FX_PARAM_GLOB_REV_MIX] * 0.01f;
        fx_reverb_prepare(&fx->reverb, &p);
    }
    {
        fx_delay_params_t p;

        fx_delay_params_default(&p);
        p.time_ms = v[FX_PARAM_GLOB_DEL_TIME];
        p.sync_div = (uint8_t)(v[FX_PARAM_GLOB_DEL_SYNC] + 0.5f);
        p.bpm = (bpm > 1.0f) ? bpm : 120.0f;
        p.feedback = v[FX_PARAM_GLOB_DEL_FEEDBACK] * 0.01f;
        p.hpf_hz = v[FX_PARAM_GLOB_DEL_HPF];
        p.lpf_hz = v[FX_PARAM_GLOB_DEL_LPF];
        p.sat_drive = v[FX_PARAM_GLOB_DEL_SAT] * 0.01f;
        p.wow_depth = v[FX_PARAM_GLOB_DEL_WOW] * 0.01f;
        p.mix = v[FX_PARAM_GLOB_DEL_MIX] * 0.01f;
        p.pingpong = v[FX_PARAM_GLOB_DEL_PINGPONG] >= 0.5f ? 1u : 0u;
        fx_delay_prepare(&fx->delay, &p);
    }
    {
        float rel = v[FX_PARAM_GLOB_REV_DUCK_REL];
        float depth = v[FX_PARAM_GLOB_REV_DUCK_DEPTH] * 0.01f;

        if (!(depth == depth) || depth < 0.0f) depth = 0.0f;
        if (depth > 1.0f) depth = 1.0f;
        if (!(rel == rel) || rel < 20.0f) rel = 20.0f;
        if (rel > 1000.0f) rel = 1000.0f;
        fx->rev_duck.on = v[FX_PARAM_GLOB_REV_DUCK_ON] >= 0.5f ? 1u : 0u;
        fx->rev_duck.key =
            (uint8_t)((int)(v[FX_PARAM_GLOB_REV_DUCK_TRACK] + 0.5f) & 15);
        fx->rev_duck.depth = depth;
        if (rel != fx->rev_duck.rel_ms || fx->rev_duck.rel_coef == 0.0f) {
            fx->rev_duck.rel_ms = rel;
            fx->rev_duck.rel_coef =
                fast_expf(-((float)FX_BLOCK_FRAMES / FX_SAMPLE_RATE) /
                          (rel * 0.001f));
        }
    }

    return 0;
}

static int fx_global_apply_values(fx_t *fx, const float *v, int n, float bpm)
{
    return apply_values(fx, v, n, bpm);
}

/* Shadow: a full fx_t prepared in control; the audio copies only the
 * coefficient fields. */
typedef struct {
    fx_t fx;
} fx_shadow_t;

static fx_shadow_t s_shadow[2] FX_GLOBAL_SECTION;
/* Publish index + sequence.  Two buffers: control always prepares into the
 * buffer that is not published, so the audio ISR can copy the published one
 * without ever seeing a half-written struct. */
static _Atomic uint8_t s_shadow_pub FX_GLOBAL_SECTION;
static _Atomic uint32_t s_shadow_seq;
static uint32_t s_shadow_seen;

static void shadow_prepare(float bpm)
{
    uint8_t dst = (uint8_t)(atomic_load_explicit(&s_shadow_pub,
                                                 memory_order_relaxed) ^ 1u);

    (void)apply_values(&s_shadow[dst].fx, s_vals, FX_PARAM_GLOB_COUNT, bpm);
    atomic_store_explicit(&s_shadow_pub, dst, memory_order_relaxed);
    atomic_store_explicit(&s_shadow_seq,
                          atomic_load_explicit(&s_shadow_seq,
                                               memory_order_relaxed) + 1u,
                          memory_order_release);
}

static void fx_global_control_ensure(void)
{
    if (atomic_load_explicit(&s_shadow_seq, memory_order_relaxed)) return;
    values_ready();
    fx_init(&s_shadow[0].fx);
    fx_init(&s_shadow[1].fx);
    atomic_store_explicit(&s_shadow_pub, 0u, memory_order_relaxed);
    (void)apply_values(&s_shadow[0].fx, s_vals, FX_PARAM_GLOB_COUNT, 120.0f);
    atomic_store_explicit(&s_shadow_seq, 1u, memory_order_release);
    s_shadow_seen = 1u;
}

void fx_global_init(void)
{
    fx_global_defaults(s_vals, FX_PARAM_GLOB_COUNT);
    s_ready = 1;
    atomic_store_explicit(&s_shadow_seq, 0u, memory_order_relaxed);
    fx_global_control_ensure();
}

static float s_trk_vals[FX_MAX_TRACKS][FX_PARAM_TRK_COUNT] FX_GLOBAL_SECTION;
static uint8_t s_trk_vals_ready;
static fx_track_comp_t s_duck_shadow[2][FX_MAX_TRACKS] FX_GLOBAL_SECTION;

#ifdef SIM_BUILD
/* Simulator test harness only: the stored FX values for a snapshot. */
const float *fx_sim_glob(size_t *n)
{
    if (n) *n = sizeof s_vals;
    return s_vals;
}

const float *fx_sim_trk(size_t *n)
{
    if (n) *n = sizeof s_trk_vals;
    return &s_trk_vals[0][0];
}
#endif
static _Atomic uint8_t s_duck_pub[FX_MAX_TRACKS] FX_GLOBAL_SECTION;
static _Atomic uint32_t s_duck_seq[FX_MAX_TRACKS] FX_GLOBAL_SECTION;
static uint32_t s_duck_seen[FX_MAX_TRACKS] FX_GLOBAL_SECTION;
static _Atomic uint32_t s_duck_any_seq;
static uint32_t s_duck_any_seen;

static float duck_depth_from_thresh_ratio(float thresh_db, float ratio)
{
    float slope = (ratio > 1.0f) ? (1.0f - 1.0f / ratio) : 0.0f;
    float gr_db = (thresh_db < 0.0f) ? (slope * (-thresh_db)) : 0.0f;
    float depth = 1.0f - fx_db_to_lin(-gr_db);
    if (depth < 0.0f) depth = 0.0f;
    if (depth > 1.0f) depth = 1.0f;
    return depth;
}

static void duck_shadow_prepare(int track)
{
    uint8_t dst = (uint8_t)(atomic_load_explicit(&s_duck_pub[track],
                                                 memory_order_relaxed) ^ 1u);
    const float *v = s_trk_vals[track];
    fx_comp_params_t p;

    fx_comp_params_default(&p);
    p.enabled = (uint8_t)(v[FX_PARAM_TRK_DUCK_ON] >= 0.5f);
    p.threshold_db = v[FX_PARAM_TRK_DUCK_THRESH];
    p.ratio = v[FX_PARAM_TRK_DUCK_RATIO];
    p.attack_ms = v[FX_PARAM_TRK_DUCK_ATTACK];
    p.release_ms = v[FX_PARAM_TRK_DUCK_REL];
    p.knee_db = v[FX_PARAM_TRK_DUCK_KNEE];
    p.detector = (uint8_t)(v[FX_PARAM_TRK_DUCK_DETECTOR] + 0.5f);
    p.hold_ms = v[FX_PARAM_TRK_DUCK_HOLD];
    p.mode = (uint8_t)(v[FX_PARAM_TRK_DUCK_MODE] + 0.5f);
    p.sc_source = (uint8_t)(v[FX_PARAM_TRK_DUCK_SC_SOURCE] + 0.5f);
    p.sc_track_idx = (uint8_t)(v[FX_PARAM_TRK_DUCK_SC_TRACK] + 0.5f);
    p.sc_hpf_hz = v[FX_PARAM_TRK_DUCK_SC_HPF];
    p.sc_lpf_hz = v[FX_PARAM_TRK_DUCK_SC_LPF];
    p.makeup_db = v[FX_PARAM_TRK_DUCK_MAKEUP];
    p.mix = v[FX_PARAM_TRK_DUCK_MIX] * 0.01f;
    p.trigger_depth = v[FX_PARAM_TRK_DUCK_DEPTH];
    p.trigger_att_ms = v[FX_PARAM_TRK_DUCK_ATTACK];
    p.trigger_dec_ms = v[FX_PARAM_TRK_DUCK_REL];
    /* A triggered ducker always keys from the SC track. */
    if (p.mode == FX_COMP_MODE_DUCK) p.sc_source = FX_COMP_SC_TRIGGER;

    fx_track_comp_prepare(&s_duck_shadow[dst][track], &p);
    atomic_store_explicit(&s_duck_pub[track], dst, memory_order_relaxed);
    atomic_store_explicit(&s_duck_seq[track],
                          atomic_load_explicit(&s_duck_seq[track],
                                               memory_order_relaxed) + 1u,
                          memory_order_release);
    atomic_store_explicit(&s_duck_any_seq,
                          atomic_load_explicit(&s_duck_any_seq,
                                               memory_order_relaxed) + 1u,
                          memory_order_release);
}

static void trk_vals_ready(void)
{
    int t, i;
    param_desc_t d;

    if (s_trk_vals_ready) return;
    for (t = 0; t < FX_MAX_TRACKS; t++) {
        for (i = 0; i < FX_PARAM_TRK_COUNT; i++) {
            if (fx_param_desc(param_make(t, PARAM_DOMAIN_FX, i), &d) == 0)
                s_trk_vals[t][i] = d.def;
            else
                s_trk_vals[t][i] = 0.0f;
        }
        s_trk_vals[t][FX_PARAM_TRK_DUCK_DEPTH] = duck_depth_from_thresh_ratio(
            s_trk_vals[t][FX_PARAM_TRK_DUCK_THRESH],
            s_trk_vals[t][FX_PARAM_TRK_DUCK_RATIO]);
        fx_track_comp_init(&s_duck_shadow[0][t]);
        fx_track_comp_init(&s_duck_shadow[1][t]);
        atomic_store_explicit(&s_duck_pub[t], 0u, memory_order_relaxed);
        atomic_store_explicit(&s_duck_seq[t], 0u, memory_order_relaxed);
        s_duck_seen[t] = 0u;
    }
    s_trk_vals_ready = 1;
}

void fx_track_control_init(void)
{
    s_trk_vals_ready = 0;
    trk_vals_ready();
    s_duck_any_seen = atomic_load_explicit(&s_duck_any_seq,
                                           memory_order_relaxed);
    fx_insert_control_init();
}

int fx_track_insert_heavy_count(void)
{
    int t, n = 0;

    trk_vals_ready();
    for (t = 0; t < FX_MAX_TRACKS; t++) {
        int ty = (int)(s_trk_vals[t][FX_PARAM_TRK_INS_TYPE] + 0.5f);
        if (fx_ins_is_heavy(ty)) n++;
    }
    return n;
}

static int fx_track_insert_type_count(int ins_type)
{
    int t, n = 0;

    if (ins_type < 0 || ins_type >= FX_INS_COUNT) return 0;
    trk_vals_ready();
    for (t = 0; t < FX_MAX_TRACKS; t++) {
        int ty = (int)(s_trk_vals[t][FX_PARAM_TRK_INS_TYPE] + 0.5f);
        if (ty == ins_type) n++;
    }
    return n;
}

int fx_track_insert_pool_info(int ins_type, int *used, int *cap)
{
    int u = 0, c = FX_MAX_TRACKS;

    if (fx_ins_is_pooled(ins_type) || fx_ins_is_heavy(ins_type)) {
        int limited = fx_insert_pool_info(ins_type, &u, &c);

        if (used) *used = u;
        if (cap) *cap = c;
        return limited ? 1 : 0;
    }
    if (ins_type >= 0 && ins_type < FX_INS_COUNT) {
        u = fx_track_insert_type_count(ins_type);
    }
    if (used) *used = u;
    if (cap) *cap = c;
    return 0;
}

int fx_track_can_set_insert(int track, int ins_type)
{
    int cur;
    int used = 0, cap = 0;

    if (track < 0 || track >= FX_MAX_TRACKS) return 0;
    if (ins_type < 0 || ins_type >= FX_INS_COUNT) return 0;
    trk_vals_ready();
    cur = (int)(s_trk_vals[track][FX_PARAM_TRK_INS_TYPE] + 0.5f);
    if (!fx_ins_is_pooled(ins_type) && !fx_ins_is_heavy(ins_type)) return 1;
    if (cur == ins_type) return 1;
    if (fx_ins_is_heavy(ins_type) && fx_ins_is_heavy(cur)) return 1;
    (void)fx_track_insert_pool_info(ins_type, &used, &cap);
    return used < cap;
}

static uint32_t s_trk_set_calls;

void fx_track_control_reset_count(void)
{
    s_trk_set_calls = 0;
}

uint32_t fx_track_control_set_count(void)
{
    return s_trk_set_calls;
}

int fx_track_control_set(int track, int addr, float value)
{
    param_desc_t d;
    int cur_type;

    if (track < 0 || track >= FX_MAX_TRACKS) return -2;
    if (addr < 0 || addr >= FX_PARAM_TRK_COUNT) return -2;
    trk_vals_ready();

    cur_type = (int)(s_trk_vals[track][FX_PARAM_TRK_INS_TYPE] + 0.5f);
    if (addr >= FX_PARAM_TRK_INS_P1 && addr <= FX_PARAM_TRK_INS_P15) {
        int p_idx = addr - FX_PARAM_TRK_INS_P1;

        if (fx_ins_param_desc(cur_type, p_idx, &d) != 0)
            return -2;                  /* unpopulated slot: no-op */
    } else {
        if (fx_param_desc(param_make(track, PARAM_DOMAIN_FX, addr), &d) != 0)
            return -2;
    }

    if (!(value == value)) return -2;          /* NaN never enters */
    if (value < d.min) value = d.min;
    if (value > d.max) value = d.max;

    if (addr == FX_PARAM_TRK_INS_TYPE) {
        int new_type = (int)(value + 0.5f);
        int rc;
        int old_type = cur_type;

        if (new_type < 0) new_type = 0;
        if (new_type >= FX_INS_COUNT) new_type = FX_INS_COUNT - 1;
        if (!fx_track_can_set_insert(track, new_type))
            return FX_INS_POOL_FULL;
        value = (float)new_type;
        if (new_type != cur_type) {
            for (int p = 0; p < FX_INS_PARAM_MAX; p++) {
                param_desc_t pd;

                s_trk_vals[track][FX_PARAM_TRK_INS_P1 + p] =
                    (fx_ins_param_desc(new_type, p, &pd) == 0) ? pd.def : 0.0f;
            }
        }
        s_trk_set_calls++;
        s_trk_vals[track][addr] = value;
        rc = fx_insert_control_prepare_track(
            track, new_type,
            &s_trk_vals[track][FX_PARAM_TRK_INS_P1], FX_INS_PARAM_MAX,
            (int)(s_trk_vals[track][FX_PARAM_TRK_INS_BYPASS] + 0.5f));
        if (rc != FX_INS_OK) {
            s_trk_vals[track][addr] = (float)old_type;
            return rc;
        }
        return 0;
    } else if (addr == FX_PARAM_TRK_DUCK_SRC) {
        int src = (int)(value + 0.5f);
        if (src < 0) src = 0;
        if (src >= FX_MAX_TRACKS) src = FX_MAX_TRACKS - 1;
        value = (float)src;
        /* Legacy shorthand: SRC also selects the sidechain track. */
        s_trk_vals[track][FX_PARAM_TRK_DUCK_SC_TRACK] = value;
    } else if (addr == FX_PARAM_TRK_DUCK_SC_SOURCE ||
               addr == FX_PARAM_TRK_DUCK_MODE ||
               addr == FX_PARAM_TRK_DUCK_DETECTOR) {
        value = (float)(int)(value + 0.5f);
    } else if (addr == FX_PARAM_TRK_DUCK_SC_TRACK) {
        int src = (int)(value + 0.5f);
        if (src < 0) src = 0;
        if (src >= FX_MAX_TRACKS) src = FX_MAX_TRACKS - 1;
        value = (float)src;
        s_trk_vals[track][FX_PARAM_TRK_DUCK_SRC] = value;
    }

    s_trk_set_calls++;
    s_trk_vals[track][addr] = value;
    if (addr == FX_PARAM_TRK_DUCK_THRESH || addr == FX_PARAM_TRK_DUCK_RATIO) {
        s_trk_vals[track][FX_PARAM_TRK_DUCK_DEPTH] = duck_depth_from_thresh_ratio(
            s_trk_vals[track][FX_PARAM_TRK_DUCK_THRESH],
            s_trk_vals[track][FX_PARAM_TRK_DUCK_RATIO]);
    }
    if (addr >= FX_PARAM_TRK_DUCK_ON && addr <= FX_PARAM_TRK_DUCK_MIX) {
        duck_shadow_prepare(track);
    } else if (addr == FX_PARAM_TRK_INS_BYPASS ||
               (addr >= FX_PARAM_TRK_INS_P1 && addr <= FX_PARAM_TRK_INS_P15)) {
        (void)fx_insert_control_prepare_track(
            track, cur_type,
            &s_trk_vals[track][FX_PARAM_TRK_INS_P1], FX_INS_PARAM_MAX,
            (int)(s_trk_vals[track][FX_PARAM_TRK_INS_BYPASS] + 0.5f));
    }
    return 0;
}

void fx_track_audio_sync(fx_t *fx)
{
    uint32_t any;
    int t;

    if (!fx) return;
    any = atomic_load_explicit(&s_duck_any_seq, memory_order_acquire);
    if (any != s_duck_any_seen) {
        for (t = 0; t < FX_MAX_TRACKS; t++) {
            uint32_t seq = atomic_load_explicit(&s_duck_seq[t],
                                                memory_order_acquire);
            uint8_t pub;

            if (seq == s_duck_seen[t]) continue;
            pub = atomic_load_explicit(&s_duck_pub[t], memory_order_relaxed);
            fx_track_comp_copy_prepared(&fx->trk_comp[t],
                                        &s_duck_shadow[pub][t]);
            s_duck_seen[t] = seq;
        }
        s_duck_any_seen = any;
    }
    fx_insert_audio_sync(fx);
}

/* The whole 16 x FX_PARAM_TRK_COUNT block, for the P2TX chunk. */
const float *fx_track_values(void)
{
    trk_vals_ready();
    return &s_trk_vals[0][0];
}

static int trk_pool_family(int type)
{
    if (type == FX_INS_SLAP) return 1;
    if (type == FX_INS_RESO) return 2;
    if (type == FX_INS_CHORUS) return 3;
    if (fx_ins_is_heavy(type)) return 4;
    return 0;
}

int fx_track_values_apply(const float *vals, int count)
{
    if (!vals || count != FX_MAX_TRACKS * FX_PARAM_TRK_COUNT) return -1;
    /* No init here.  It would reset the insert pools and histories
     * while audio may be live; only write values that actually differ.
     * Pass 1 releases pooled/heavy inserts whose track is changing to another
     * pool family so lower-numbered tracks in the incoming project never hit
     * POOL_FULL against slots about to be vacated by higher-numbered tracks. */
    for (int t = 0; t < FX_MAX_TRACKS; t++) {
        const float *row = &vals[t * FX_PARAM_TRK_COUNT];
        float raw = row[FX_PARAM_TRK_INS_TYPE];
        int cur = (int)(fx_track_control_get(t, FX_PARAM_TRK_INS_TYPE) + 0.5f);
        int tgt;

        if (!(raw == raw)) continue;
        tgt = (int)(raw + 0.5f);
        if (tgt < 0) tgt = 0;
        if (tgt >= FX_INS_COUNT) tgt = FX_INS_COUNT - 1;
        if (cur == tgt) continue;
        if (trk_pool_family(cur) != 0 &&
            trk_pool_family(cur) != trk_pool_family(tgt)) {
            int rel = (trk_pool_family(tgt) == 0) ? tgt : FX_INS_OFF;

            (void)fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE, (float)rel);
        }
    }
    for (int t = 0; t < FX_MAX_TRACKS; t++) {
        const float *row = &vals[t * FX_PARAM_TRK_COUNT];

        for (int a = 0; a < FX_PARAM_TRK_COUNT; a++) {
            if (fx_track_control_get(t, a) != row[a])
                (void)fx_track_control_set(t, a, row[a]);
        }
        /* THRESH/RATIO follow DEPTH in enum order and recompute it,
         * so re-apply an explicit saved DEPTH afterward. */
        if (fx_track_control_get(t, FX_PARAM_TRK_DUCK_DEPTH) !=
            row[FX_PARAM_TRK_DUCK_DEPTH]) {
            (void)fx_track_control_set(t, FX_PARAM_TRK_DUCK_DEPTH,
                                       row[FX_PARAM_TRK_DUCK_DEPTH]);
        }
    }
    return 0;
}

float fx_track_control_get(int track, int addr)
{
    if (track < 0 || track >= FX_MAX_TRACKS) return 0.0f;
    if (addr < 0 || addr >= FX_PARAM_TRK_COUNT) return 0.0f;
    trk_vals_ready();
    return s_trk_vals[track][addr];
}

float fx_track_control_default(int track, int addr)
{
    param_desc_t d;

    if (track < 0 || track >= FX_MAX_TRACKS) return 0.0f;
    if (addr < 0 || addr >= FX_PARAM_TRK_COUNT) return 0.0f;
    if (fx_param_desc(param_make(track, PARAM_DOMAIN_FX, addr), &d) == 0)
        return d.def;
    return 0.0f;
}

int fx_global_control_set_scoped(int scope, int addr, float value, float bpm)
{
    if (scope >= 0 && scope < FX_MAX_TRACKS)
        return fx_track_control_set(scope, addr, value);
    /* The FX page sends the master space with the command ring's global
     * scope (CMD_SCOPE_GLOBAL, 0xFF; see fx_global.h).  Only the parameter
     * system's scope used to be accepted here, so every REVERB and DELAY
     * edit was dropped. */
    if (scope == PARAM_SCOPE_GLOBAL || scope == FX_SCOPE_CMD_GLOBAL)
        return fx_global_control_set(addr, value, bpm);
    return -2;
}

int fx_global_control_set(int addr, float value, float bpm)
{
    param_desc_t d;
    param_addr_t a;

    if (addr < 0 || addr >= FX_PARAM_GLOB_COUNT) return -1;
    if (!(value == value)) return -1;          /* NaN never enters */
    fx_global_control_ensure();
    a = param_make(PARAM_SCOPE_GLOBAL, PARAM_DOMAIN_FX, addr);
    if (fx_param_desc(a, &d) == 0) {
        if (value < d.min) value = d.min;
        if (value > d.max) value = d.max;
        if (d.curve == PARAM_CURVE_ENUM || d.curve == PARAM_CURVE_INT)
            value = (float)(int)(value + 0.5f);
    }
    s_vals[addr] = value;
    shadow_prepare(bpm);
    return 0;
}

int fx_global_control_apply_all(float bpm)
{
    fx_global_control_ensure();
    shadow_prepare(bpm);
    return 0;
}

int fx_global_control_set_values(const float *v, int n, float bpm)
{
    const float *defs;

    if (!v || n < FX_PARAM_GLOB_COUNT) return -1;
    fx_global_control_ensure();
    defs = fx_global_default_values();
    for (int i = 0; i < FX_PARAM_GLOB_COUNT; i++) {
        float val = v[i];
        param_desc_t d;

        if (!(val == val)) val = defs[i];
        if (fx_param_desc(param_make(PARAM_SCOPE_GLOBAL, PARAM_DOMAIN_FX, i),
                          &d) == 0) {
            if (val < d.min) val = d.min;
            if (val > d.max) val = d.max;
        }
        s_vals[i] = val;
    }
    s_ready = 1;
    shadow_prepare(bpm);
    return 0;
}

void fx_global_audio_sync(fx_t *fx)
{
    uint32_t seq;
    uint8_t pub;
    const fx_rev_duck_t *rd;

    if (!fx ||
        !atomic_load_explicit(&s_shadow_seq, memory_order_relaxed)) return;
    seq = atomic_load_explicit(&s_shadow_seq, memory_order_acquire);
    if (seq == s_shadow_seen) return;
    pub = atomic_load_explicit(&s_shadow_pub, memory_order_relaxed);
    fx_reverb_copy_prepared(&fx->reverb, &s_shadow[pub].fx.reverb);
    fx_delay_copy_prepared(&fx->delay, &s_shadow[pub].fx.delay);
    rd = &s_shadow[pub].fx.rev_duck;
    fx->rev_duck.on = rd->on;
    fx->rev_duck.key = rd->key;
    fx->rev_duck.depth = rd->depth;
    fx->rev_duck.rel_ms = rd->rel_ms;
    fx->rev_duck.rel_coef = rd->rel_coef;
    s_shadow_seen = seq;
}

int fx_global_apply(fx_t *fx, float bpm)
{
    values_ready();
    return fx_global_apply_values(fx, s_vals, FX_PARAM_GLOB_COUNT, bpm);
}

const float *fx_global_values(void)
{
    values_ready();
    return s_vals;
}

const float *fx_global_default_values(void)
{
    static float def[FX_PARAM_GLOB_COUNT] FX_GLOBAL_SECTION;
    static uint8_t ready;

    if (!ready) {
        fx_global_defaults(def, FX_PARAM_GLOB_COUNT);
        ready = 1;
    }
    return def;
}

int fx_global_value_count(void)
{
    return FX_PARAM_GLOB_COUNT;
}

int fx_global_set_values(const float *v, int n)
{
    if (!v || n < FX_PARAM_GLOB_COUNT) return -1;
    memcpy(s_vals, v, sizeof s_vals);
    s_ready = 1;
    return 0;
}
