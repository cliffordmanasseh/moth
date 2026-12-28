#include "fx/fx_insert_internal.h"

#include <string.h>
#include <stdatomic.h>

_Static_assert(FX_INS_PARAM_MAX <= FX_INS_PARAM_MAX, "param slots");
_Static_assert(sizeof(InsertTinyState) == FX_INS_TINY_BYTES,
               "InsertTinyState must stay at its declared cap");

/* Forward declaration (the sink section below seeds through it). */
static uint32_t fx_insert_seed(int track);

/* Heavy pool: max 2 instances (Liquid + Shatter combined, storage in
 * fx/inserts/ins_liquid.c and ins_shatter.c).  On PLAY=1 Liquid's Dissolve
 * mode (the sole reader/writer of hist) is compiled out, so skip both
 * 128 KiB history buffers. */
#if !PLAY
static int16_t s_heavy_liq_hist1[FX_LIQUID_HIST_FRAMES] FX_INS_SDRAM;
#endif

static int16_t *liquid_hist_for_slot(int slot)
{
#if PLAY
    (void)slot;
    return NULL;
#else
    return slot == 0 ? fx_liquid_engine_hist() : s_heavy_liq_hist1;
#endif
}

/* Pool ownership (-1 = free, 0..15 = track) */
static int8_t s_slap_owner[FX_INS_SLAP_POOL_SLOTS] FX_INS_SDRAM;
static int8_t s_reso_owner[FX_INS_RESO_POOL_SLOTS] FX_INS_SDRAM;
static int8_t s_chorus_owner[FX_INS_CHORUS_POOL_SLOTS] FX_INS_SDRAM;
static int8_t s_heavy_owner[FX_INS_HEAVY_MAX] FX_INS_SDRAM;
/* Audio-side active pool owners (written only by audio_sync/init, read in
 * control prepare so PendSV never memsets a buffer still rendered by audio). */
static _Atomic int8_t s_audio_slap_owner[FX_INS_SLAP_POOL_SLOTS] FX_INS_SDRAM;
static _Atomic int8_t s_audio_reso_owner[FX_INS_RESO_POOL_SLOTS] FX_INS_SDRAM;
static _Atomic int8_t s_audio_chorus_owner[FX_INS_CHORUS_POOL_SLOTS] FX_INS_SDRAM;
/* Set by audio_sync when the old owner has left the slot. */
static uint8_t s_heavy_free[FX_INS_HEAVY_MAX] FX_INS_SDRAM;

/* Control -> audio shadow */
typedef struct {
    fx_track_insert_t ins;
    fx_liquid_params_t liq_params;
    fx_shatter_params_t sha_params;
    float liq_class_r[FX_LIQUID_RADIUS_CLASSES];
    float liq_class_cdf[FX_LIQUID_RADIUS_CLASSES];
    float liq_class_f0[FX_LIQUID_RADIUS_CLASSES];
    float liq_class_d[FX_LIQUID_RADIUS_CLASSES];
    float liq_class_r_pow_alpha[FX_LIQUID_RADIUS_CLASSES];
    float liq_cached_r_min;
    float liq_cached_r_max;
    float liq_cached_gamma;
    float liq_cached_alpha;
    /* Raw UI values for this type, so a modulated P1/P2 can re-derive the
     * prepared coefficients.  The audio copy lives in fx_ins_audio_ui below. */
    float ui[FX_INS_PARAM_MAX];
    uint8_t ui_n;
    uint32_t reset_gen;
    uint32_t clear_gen;
} fx_ins_shadow_t;

static fx_ins_shadow_t s_ins_shadow[2][FX_MAX_TRACKS] FX_INS_SDRAM;
static _Atomic uint8_t s_ins_pub[FX_MAX_TRACKS] FX_INS_SDRAM;
static _Atomic uint32_t s_ins_seq[FX_MAX_TRACKS] FX_INS_SDRAM;
static uint32_t s_ins_seen[FX_MAX_TRACKS] FX_INS_SDRAM;
static uint32_t s_ins_gen_seen[FX_MAX_TRACKS] FX_INS_SDRAM;
static uint32_t s_ins_clear_seen[FX_MAX_TRACKS] FX_INS_SDRAM;
static _Atomic uint32_t s_ins_any_seq;
static uint32_t s_ins_any_seen;
static uint8_t s_track_type[FX_MAX_TRACKS] FX_INS_SDRAM;
static int8_t s_track_slot[FX_MAX_TRACKS] FX_INS_SDRAM;
static uint32_t s_track_gen[FX_MAX_TRACKS] FX_INS_SDRAM;
static uint32_t s_track_clear_gen[FX_MAX_TRACKS] FX_INS_SDRAM;
static uint8_t s_pool_ready;

/* ------------------------------------------------------------------ sink -- */

/* Pool family: 0 none, 1 slap, 2 reso, 3 chorus, 4 heavy.  Two types of the
 * same family share their slot (LIQUID <-> SHATTER reuse one heavy slot). */
static int fx_ins_pool_family(int type)
{
    if (type == FX_INS_SLAP) return 1;
    if (type == FX_INS_RESO) return 2;
    if (type == FX_INS_CHORUS) return 3;
    if (fx_ins_is_heavy(type)) return 4;
    return 0;
}

static int alloc_heavy_slot(int track){
    for (int i = 0; i < FX_INS_HEAVY_MAX; i++) {
        if (s_heavy_owner[i] == track) return i;
    }
    for (int i = 0; i < FX_INS_HEAVY_MAX; i++) {
        if (s_heavy_owner[i] < 0 && s_heavy_free[i]) return i;
    }
    return -1;
}

static int alloc_pool_slot(int8_t *owners, const _Atomic int8_t *audio_owners,
                           int cap, int track)
{
    for (int i = 0; i < cap; i++) {
        if (owners[i] == track) return i;
    }
    /* Prefer a slot already retired on the audio side so PendSV can clear it
     * without deferring a memset into audio_sync(). */
    for (int i = 0; i < cap; i++) {
        if (owners[i] < 0 &&
            atomic_load_explicit(&audio_owners[i], memory_order_acquire) < 0) {
            owners[i] = (int8_t)track;
            return i;
        }
    }
    for (int i = 0; i < cap; i++) {
        if (owners[i] < 0) {
            owners[i] = (int8_t)track;
            return i;
        }
    }
    return -1;
}

/* Called from audio_sync, after the audio side has left the slot. */
static void release_audio_slot(int track, int type, int slot)
{
    if (slot < 0) return;
    if (type == FX_INS_SLAP && slot < FX_INS_SLAP_POOL_SLOTS) {
        if (s_slap_owner[slot] == track) s_slap_owner[slot] = -1;
        if (atomic_load_explicit(&s_audio_slap_owner[slot],
                                 memory_order_relaxed) == track)
            atomic_store_explicit(&s_audio_slap_owner[slot], -1,
                                  memory_order_release);
    } else if (type == FX_INS_RESO && slot < FX_INS_RESO_POOL_SLOTS) {
        if (s_reso_owner[slot] == track) s_reso_owner[slot] = -1;
        if (atomic_load_explicit(&s_audio_reso_owner[slot],
                                 memory_order_relaxed) == track)
            atomic_store_explicit(&s_audio_reso_owner[slot], -1,
                                  memory_order_release);
    } else if (type == FX_INS_CHORUS && slot < FX_INS_CHORUS_POOL_SLOTS) {
        if (s_chorus_owner[slot] == track) s_chorus_owner[slot] = -1;
        if (atomic_load_explicit(&s_audio_chorus_owner[slot],
                                 memory_order_relaxed) == track)
            atomic_store_explicit(&s_audio_chorus_owner[slot], -1,
                                  memory_order_release);
    } else if (fx_ins_is_heavy(type) && slot < FX_INS_HEAVY_MAX) {
        if (s_heavy_owner[slot] == track) {
            s_heavy_owner[slot] = -1;
            s_heavy_free[slot] = 1;
        }
    }
}

void fx_insert_control_init(void)
{
    for (int i = 0; i < FX_INS_SLAP_POOL_SLOTS; i++) {
        s_slap_owner[i] = -1;
        atomic_store_explicit(&s_audio_slap_owner[i], -1, memory_order_relaxed);
    }
    for (int i = 0; i < FX_INS_RESO_POOL_SLOTS; i++) {
        s_reso_owner[i] = -1;
        atomic_store_explicit(&s_audio_reso_owner[i], -1, memory_order_relaxed);
    }
    for (int i = 0; i < FX_INS_CHORUS_POOL_SLOTS; i++) {
        s_chorus_owner[i] = -1;
        atomic_store_explicit(&s_audio_chorus_owner[i], -1, memory_order_relaxed);
    }
    for (int i = 0; i < FX_INS_HEAVY_MAX; i++) {
        s_heavy_owner[i] = -1;
        s_heavy_free[i] = 1;
    }
    for (int t = 0; t < FX_MAX_TRACKS; t++) {
        memset(&s_ins_shadow[0][t], 0, sizeof(s_ins_shadow[0][t]));
        memset(&s_ins_shadow[1][t], 0, sizeof(s_ins_shadow[1][t]));
        s_ins_shadow[0][t].ins.pool_slot = -1;
        s_ins_shadow[1][t].ins.pool_slot = -1;
        atomic_store_explicit(&s_ins_pub[t], 0u, memory_order_relaxed);
        atomic_store_explicit(&s_ins_seq[t], 0u, memory_order_relaxed);
        s_ins_seen[t] = 0u;
        s_ins_gen_seen[t] = 0u;
        s_ins_clear_seen[t] = 0u;
        s_track_type[t] = FX_INS_OFF;
        s_track_slot[t] = -1;
        s_track_gen[t] = 0u;
        s_track_clear_gen[t] = 0u;
    }
    s_pool_ready = 1;
    s_ins_any_seen = atomic_load_explicit(&s_ins_any_seq,
                                          memory_order_relaxed);
}

void fx_insert_init_all(fx_t *fx)
{
    if (!fx) return;
    for (int t = 0; t < FX_MAX_TRACKS; t++) {
        memset(&fx->trk_ins[t], 0, sizeof(fx->trk_ins[t]));
        fx->trk_ins[t].type = FX_INS_OFF;
        fx->trk_ins[t].pool_slot = -1;
        fx->trk_ins[t].rng = fx_insert_seed(t);
    }
    fx_insert_control_init();
}

/* Per-track deterministic seed: never zero, and different per track. */
static uint32_t fx_insert_seed(int track)
{
    return 0x5EED0001u + (uint32_t)track * 0x9E3779B9u;
}

/* Control-side release: the slot leaves the track at the same instant the
 * new type is committed, so a following allocation can take it:
 * release before allocate.  The audio side switches at the next block-start
 * sync; release_audio_slot() below is the ownership-guarded safety net. */
static void release_control_slot(int track, int type, int slot)
{
    if (slot < 0) return;
    if (type == FX_INS_SLAP && slot < FX_INS_SLAP_POOL_SLOTS) {
        if (s_slap_owner[slot] == track) s_slap_owner[slot] = -1;
    } else if (type == FX_INS_RESO && slot < FX_INS_RESO_POOL_SLOTS) {
        if (s_reso_owner[slot] == track) s_reso_owner[slot] = -1;
    } else if (type == FX_INS_CHORUS && slot < FX_INS_CHORUS_POOL_SLOTS) {
        if (s_chorus_owner[slot] == track) s_chorus_owner[slot] = -1;
    } else if (fx_ins_is_heavy(type) && slot < FX_INS_HEAVY_MAX) {
        if (s_heavy_owner[slot] == track) {
            s_heavy_owner[slot] = -1;
            s_heavy_free[slot] = 1;
        }
    }
}

int fx_insert_control_prepare_track(int track, int type, const float *p,
                                    int n, int bypass)
{
    uint8_t dst;
    fx_ins_shadow_t *sh;
    int type_changed;
    int slot;
    uint8_t defer_clear = 0u;

    if (track < 0 || track >= FX_MAX_TRACKS) return FX_INS_BAD_ARG;
    if (type < 0 || type >= FX_INS_COUNT) type = FX_INS_OFF;
    if (!s_pool_ready) fx_insert_control_init();

    slot = s_track_slot[track];
    type_changed = (s_track_type[track] != (uint8_t)type);
    if (type_changed) {
        int new_slot = -1;
        int old_slot = s_track_slot[track];
        int old_type = s_track_type[track];

        /* Allocate first: a full pool returns POOL_FULL with nothing
         * changed.  Only then does the old slot leave the track:
         * release before allocate, atomically.  If the claimed slot is still
         * rendered by an old audio-side track until the next audio_sync(),
         * defer memset to audio_sync() so PendSV never wipes live audio. */
        switch (type) {
        case FX_INS_SLAP:
            new_slot = alloc_pool_slot(s_slap_owner, s_audio_slap_owner,
                                       FX_INS_SLAP_POOL_SLOTS, track);
            if (new_slot < 0) return FX_INS_POOL_FULL;
            if (atomic_load_explicit(&s_audio_slap_owner[new_slot],
                                     memory_order_acquire) < 0)
                memset(fx_ins_slap_pool[new_slot], 0, sizeof(fx_ins_slap_pool[new_slot]));
            else
                defer_clear = 1u;
            break;
        case FX_INS_RESO:
            new_slot = alloc_pool_slot(s_reso_owner, s_audio_reso_owner,
                                       FX_INS_RESO_POOL_SLOTS, track);
            if (new_slot < 0) return FX_INS_POOL_FULL;
            if (atomic_load_explicit(&s_audio_reso_owner[new_slot],
                                     memory_order_acquire) < 0)
                memset(fx_ins_reso_pool[new_slot], 0, sizeof(fx_ins_reso_pool[new_slot]));
            else
                defer_clear = 1u;
            break;
        case FX_INS_CHORUS:
            new_slot = alloc_pool_slot(s_chorus_owner, s_audio_chorus_owner,
                                       FX_INS_CHORUS_POOL_SLOTS, track);
            if (new_slot < 0) return FX_INS_POOL_FULL;
            if (atomic_load_explicit(&s_audio_chorus_owner[new_slot],
                                     memory_order_acquire) < 0)
                memset(fx_ins_chorus_pool[new_slot], 0,
                       sizeof(fx_ins_chorus_pool[new_slot]));
            else
                defer_clear = 1u;
            break;
        case FX_INS_LIQUID:
        case FX_INS_SHATTER:
            new_slot = alloc_heavy_slot(track);
            if (new_slot < 0) return FX_INS_POOL_FULL;
            /* Claim ownership in control; runtime reset runs on the audio
             * thread in fx_insert_audio_sync() via reset_gen so PendSV never
             * clobbers a heavy slot that the audio ISR may still be using. */
            s_heavy_owner[new_slot] = (int8_t)track;
            s_heavy_free[new_slot] = 0;
            break;
        default:
            break;
        }
        if (fx_ins_pool_family(old_type) != fx_ins_pool_family(type))
            release_control_slot(track, old_type, old_slot);
        slot = new_slot;
        s_track_type[track] = (uint8_t)type;
        s_track_slot[track] = (int8_t)slot;
        s_track_gen[track]++;
        if (defer_clear) s_track_clear_gen[track]++;
    }

    dst = (uint8_t)(atomic_load_explicit(&s_ins_pub[track],
                                         memory_order_relaxed) ^ 1u);
    sh = &s_ins_shadow[dst][track];
    memset(sh, 0, sizeof(*sh));
    sh->ins.type = (uint8_t)type;
    sh->ins.pool_slot = (int8_t)slot;
    sh->ins.bypass = bypass ? 1u : 0u;
    sh->ins.rng = fx_insert_seed(track);
    sh->reset_gen = s_track_gen[track];
    sh->clear_gen = s_track_clear_gen[track];
    sh->ui_n = (uint8_t)((n < 0) ? 0 : (n > FX_INS_PARAM_MAX ? FX_INS_PARAM_MAX : n));
    for (int k = 0; k < FX_INS_PARAM_MAX; k++) {
        sh->ui[k] = (p && k < n && p[k] == p[k]) ? p[k] : 0.0f;
    }
    fx_insert_prepare(&sh->ins, p, n);

    if (type == FX_INS_LIQUID) {
        static fx_liquid_t prep FX_INS_SDRAM;

        fx_ins_prepare_liquid_params(&sh->liq_params, p, n);
        prep.params = sh->liq_params;
        fx_liquid_rebuild_classes(&prep);
        memcpy(sh->liq_class_r, prep.class_r, sizeof sh->liq_class_r);
        memcpy(sh->liq_class_cdf, prep.class_cdf, sizeof sh->liq_class_cdf);
        memcpy(sh->liq_class_f0, prep.class_f0, sizeof sh->liq_class_f0);
        memcpy(sh->liq_class_d, prep.class_d, sizeof sh->liq_class_d);
        memcpy(sh->liq_class_r_pow_alpha, prep.class_r_pow_alpha,
               sizeof sh->liq_class_r_pow_alpha);
        sh->liq_cached_r_min = prep.cached_r_min;
        sh->liq_cached_r_max = prep.cached_r_max;
        sh->liq_cached_gamma = prep.cached_gamma;
        sh->liq_cached_alpha = prep.cached_alpha;
        sh->ins.mix = sh->liq_params.mix;
    } else if (type == FX_INS_SHATTER) {
        fx_ins_prepare_shatter_params(&sh->sha_params, p, n);
        sh->ins.mix = sh->sha_params.mix;
    }

    if (sh->ins.mix < 0.0f) sh->ins.mix = 0.0f;
    if (sh->ins.mix > 1.0f) sh->ins.mix = 1.0f;

    atomic_store_explicit(&s_ins_pub[track], dst, memory_order_relaxed);
    atomic_store_explicit(&s_ins_seq[track],
                          atomic_load_explicit(&s_ins_seq[track],
                                               memory_order_relaxed) + 1u,
                          memory_order_release);
    atomic_store_explicit(&s_ins_any_seq,
                          atomic_load_explicit(&s_ins_any_seq,
                                               memory_order_relaxed) + 1u,
                          memory_order_release);
    return FX_INS_OK;
}

void fx_insert_audio_sync(fx_t *fx)
{
    uint32_t any;

    if (!fx) return;
    any = atomic_load_explicit(&s_ins_any_seq, memory_order_acquire);
    if (any == s_ins_any_seen) return;
    for (int t = 0; t < FX_MAX_TRACKS; t++) {
        uint32_t seq = atomic_load_explicit(&s_ins_seq[t],
                                            memory_order_acquire);
        uint8_t pub;
        const fx_ins_shadow_t *sh;
        fx_track_insert_t *dst;

        if (seq == s_ins_seen[t]) continue;
        pub = atomic_load_explicit(&s_ins_pub[t], memory_order_relaxed);
        sh = &s_ins_shadow[pub][t];
        dst = &fx->trk_ins[t];

        int need_reset = (dst->type != sh->ins.type ||
                          dst->pool_slot != sh->ins.pool_slot ||
                          sh->reset_gen != s_ins_gen_seen[t]);
        int need_clear = (sh->clear_gen != s_ins_clear_seen[t]);

        if (need_reset) {
            if (fx_ins_pool_family(dst->type) != fx_ins_pool_family(sh->ins.type))
                release_audio_slot(t, dst->type, dst->pool_slot);
            memset(&dst->tiny, 0, sizeof dst->tiny);
            dst->idx = 0u;
            dst->period = 0u;
            dst->rng = fx_insert_seed(t);
            /* Fresh-state defaults: unity dropout gain, comparator up. */
            if (sh->ins.type == FX_INS_DROPOUT)
                dst->tiny.dropout.gain = 1.0f;
            else if (sh->ins.type == FX_INS_RECTIFIER) {
                dst->tiny.rectifier.q = 1.0f;
                dst->tiny.rectifier.armed = 0u;
            }
            if (need_clear && sh->ins.pool_slot >= 0) {
                if (sh->ins.type == FX_INS_SLAP &&
                    sh->ins.pool_slot < FX_INS_SLAP_POOL_SLOTS)
                    memset(fx_ins_slap_pool[sh->ins.pool_slot], 0,
                           sizeof(fx_ins_slap_pool[sh->ins.pool_slot]));
                else if (sh->ins.type == FX_INS_RESO &&
                         sh->ins.pool_slot < FX_INS_RESO_POOL_SLOTS)
                    memset(fx_ins_reso_pool[sh->ins.pool_slot], 0,
                           sizeof(fx_ins_reso_pool[sh->ins.pool_slot]));
                else if (sh->ins.type == FX_INS_CHORUS &&
                         sh->ins.pool_slot < FX_INS_CHORUS_POOL_SLOTS)
                    memset(fx_ins_chorus_pool[sh->ins.pool_slot], 0,
                           sizeof(fx_ins_chorus_pool[sh->ins.pool_slot]));
            }
            if (sh->ins.pool_slot >= 0) {
                if (sh->ins.type == FX_INS_SLAP &&
                    sh->ins.pool_slot < FX_INS_SLAP_POOL_SLOTS)
                    atomic_store_explicit(&s_audio_slap_owner[sh->ins.pool_slot],
                                          (int8_t)t, memory_order_release);
                else if (sh->ins.type == FX_INS_RESO &&
                         sh->ins.pool_slot < FX_INS_RESO_POOL_SLOTS)
                    atomic_store_explicit(&s_audio_reso_owner[sh->ins.pool_slot],
                                          (int8_t)t, memory_order_release);
                else if (sh->ins.type == FX_INS_CHORUS &&
                         sh->ins.pool_slot < FX_INS_CHORUS_POOL_SLOTS)
                    atomic_store_explicit(&s_audio_chorus_owner[sh->ins.pool_slot],
                                          (int8_t)t, memory_order_release);
            }
        }
        dst->type = sh->ins.type;
        dst->pool_slot = sh->ins.pool_slot;
        dst->bypass = sh->ins.bypass;
        dst->mix = sh->ins.mix;
        dst->period = sh->ins.period;
        dst->mix_mod = 0.0f;
        fx_ins_mod_mask[t] = 0;
        fx_ins_audio_ui_n[t] = sh->ui_n;
        for (int k = 0; k < FX_INS_PARAM_MAX; k++)
            fx_ins_audio_ui[t][k] = sh->ui[k];
        for (int k = 0; k < FX_INS_PREP_MAX; k++) dst->p[k] = sh->ins.p[k];

        if (dst->type == FX_INS_LIQUID && dst->pool_slot >= 0 &&
            dst->pool_slot < FX_INS_HEAVY_MAX) {
            fx_liquid_t *liq = &fx_ins_heavy_liq[dst->pool_slot];

            liq->sr = FX_SAMPLE_RATE;
            liq->inv_sr = 1.0f / FX_SAMPLE_RATE;
            liq->hist = liquid_hist_for_slot(dst->pool_slot);
            if (need_reset)
                fx_liquid_reset_runtime(liq, 0x12340000u + (uint32_t)t);
            liq->params = sh->liq_params;
            memcpy(liq->class_r, sh->liq_class_r, sizeof liq->class_r);
            memcpy(liq->class_cdf, sh->liq_class_cdf,
                   sizeof liq->class_cdf);
            memcpy(liq->class_f0, sh->liq_class_f0, sizeof liq->class_f0);
            memcpy(liq->class_d, sh->liq_class_d, sizeof liq->class_d);
            memcpy(liq->class_r_pow_alpha, sh->liq_class_r_pow_alpha,
                   sizeof liq->class_r_pow_alpha);
            liq->cached_r_min = sh->liq_cached_r_min;
            liq->cached_r_max = sh->liq_cached_r_max;
            liq->cached_gamma = sh->liq_cached_gamma;
            liq->cached_alpha = sh->liq_cached_alpha;
            s_heavy_free[dst->pool_slot] = 0;
        } else if (dst->type == FX_INS_SHATTER && dst->pool_slot >= 0 &&
                   dst->pool_slot < FX_INS_HEAVY_MAX) {
            if (need_reset)
                fx_shatter_reset_runtime(&fx_ins_heavy_sha[dst->pool_slot],
                                         0x56780000u + (uint32_t)t);
            fx_ins_heavy_sha[dst->pool_slot].params = sh->sha_params;
            s_heavy_free[dst->pool_slot] = 0;
        }
        s_ins_gen_seen[t] = sh->reset_gen;
        s_ins_clear_seen[t] = sh->clear_gen;
        s_ins_seen[t] = seq;
    }
    s_ins_any_seen = any;
}

/* ------------------------------------------------------------ test hooks -- */

int16_t *fx_insert_test_liquid_hist(int slot)
{
    if (slot < 0 || slot >= FX_INS_HEAVY_MAX) return NULL;
    return liquid_hist_for_slot(slot);
}

const fx_liquid_t *fx_insert_test_liquid(int slot)
{
    if (slot < 0 || slot >= FX_INS_HEAVY_MAX) return NULL;
    return &fx_ins_heavy_liq[slot];
}

/* ------------------------------------------------------- pool and cost --- */

uint16_t fx_insert_weight(const fx_track_insert_t *ins)
{
    if (!ins || ins->type == FX_INS_OFF || ins->bypass) return 0;
    switch (ins->type) {
    case FX_INS_RESO:      return FX_WEIGHT_INS_RESO;
    case FX_INS_SLAP:      return FX_WEIGHT_INS_SLAP;
    case FX_INS_LIQUID:    return FX_WEIGHT_INS_LIQUID;
    case FX_INS_SHATTER:   return FX_WEIGHT_INS_SHATTER;
    case FX_INS_CHORUS:    return FX_WEIGHT_INS_CHORUS;
    case FX_INS_WAVEFOLD:  return FX_WEIGHT_INS_WAVEFOLD;
    case FX_INS_BITCRUSH:  return FX_WEIGHT_INS_BITCRUSH;
    case FX_INS_OVERDRIVE: return FX_WEIGHT_INS_OVERDRIVE;
    case FX_INS_PHASER:    return FX_WEIGHT_INS_PHASER;
    case FX_INS_RINGMOD:   return FX_WEIGHT_INS_RINGMOD;
    case FX_INS_FREQSHIFT: return FX_WEIGHT_INS_FREQSHIFT;
    case FX_INS_FORMANT:   return FX_WEIGHT_INS_FORMANT;
    case FX_INS_MELT:      return FX_WEIGHT_INS_MELT;
    case FX_INS_DROPOUT:   return FX_WEIGHT_INS_DROPOUT;
    case FX_INS_RECTIFIER: return FX_WEIGHT_INS_RECTIFIER;
    default:               return 0;
    }
}

int fx_insert_pool_info(int type, int *used, int *cap)
{
    int u = 0, c = FX_MAX_TRACKS;

    if (type == FX_INS_SLAP) {
        for (int i = 0; i < FX_INS_SLAP_POOL_SLOTS; i++)
            if (s_slap_owner[i] >= 0) u++;
        c = FX_INS_SLAP_POOL_SLOTS;
    } else if (type == FX_INS_RESO) {
        for (int i = 0; i < FX_INS_RESO_POOL_SLOTS; i++)
            if (s_reso_owner[i] >= 0) u++;
        c = FX_INS_RESO_POOL_SLOTS;
    } else if (type == FX_INS_CHORUS) {
        for (int i = 0; i < FX_INS_CHORUS_POOL_SLOTS; i++)
            if (s_chorus_owner[i] >= 0) u++;
        c = FX_INS_CHORUS_POOL_SLOTS;
    } else if (fx_ins_is_heavy(type)) {
        for (int i = 0; i < FX_INS_HEAVY_MAX; i++)
            if (s_heavy_owner[i] >= 0) u++;
        c = FX_INS_HEAVY_MAX;
    } else if (type > FX_INS_OFF && type < FX_INS_COUNT) {
        c = FX_MAX_TRACKS;
    } else {
        return 0;
    }
    if (used) *used = u;
    if (cap) *cap = c;
    return 1;
}

size_t fx_insert_state_bytes(void)
{
    return sizeof(fx_track_insert_t) * (size_t)FX_MAX_TRACKS;
}

size_t fx_insert_pool_bytes(void)
{
    return sizeof(fx_ins_slap_pool) + sizeof(fx_ins_reso_pool) + sizeof(fx_ins_chorus_pool);
}
