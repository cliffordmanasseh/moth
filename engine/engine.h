#ifndef ENGINE_H
#define ENGINE_H

/* Moth engine core: one shared voice pool, 16 tracks, pluggable engines.
 *
 * Plain C11, no libplay includes.  The same source builds for the PC and for
 * the MK66.  The audio path (engine_render and everything it calls) does no
 * allocation, no locking, no I/O and no printf.
 */

#include <stddef.h>
#include <stdint.h>

#include "dsp_filter.h"

#define ENGINE_MAX_TRACKS      16
#ifndef ENGINE_MAX_VOICES
#define ENGINE_MAX_VOICES      128
#endif
#define ENGINE_DEFAULT_SLOTS    64  /* hard slot ceiling */
#define ENGINE_VOICE_BUDGET_DEFAULT 2450 /* cycles/sample, about 60% */
#define ENGINE_BUDGET_UNLIMITED     0xFFFFu /* 0 means no new voices */
#define ENGINE_MAX_PARAMS      37
#define ENGINE_MAX_VOICE_LOCKS 8

/* One per-note sound lock: engine parameter id and its value for this note
 * only.  Locks never edit the track params; a new unlocked note on the same
 * track renders from the track sound again. */
typedef struct {
    uint16_t id;
    uint16_t pad;
    float value;
} engine_lock_t;
/* 480 bytes.  The wavetable voice carries the ENVELOPES page's eight Q16
 * envelope levels, their stage bitfield, the per-source gains, the base
 * increments the pitch envelopes modulate and a pointer to the track
 * cache: 456 bytes on the MK66, 472 with the host's 64-bit pointers. */
#define ENGINE_MAX_VOICE_BYTES 480
/* 352 bytes.  The wavetable track cache carries the nine targets' envelope
 * coefficients, shape constants and pre-delays (332 bytes); the other
 * engines' caches stay far below. */
#define ENGINE_MAX_TRACK_STATE_BYTES 400
#if PLAY
#define ENGINE_BLOCK_FRAMES    64
#else
#define ENGINE_BLOCK_FRAMES    32
#endif

/* ------------------------------------------------------------------ types --- */
typedef enum {
    ENGINE_PARAM_CONTINUOUS = 0,
    ENGINE_PARAM_DISCRETE = 1
} engine_param_kind_t;

typedef struct {
    uint8_t id;
    uint8_t kind;
    float min;
    float max;
    float def;
    const char *name;
    const char *unit;
} engine_param_info_t;

typedef void (*engine_render_fn)(void *voice, float *restrict out,
                                 uint32_t frames, const float *params);

/* Per-track bus tap, called after the track filter and before the dry mix.
 * The callback may modify the bus in place (track compressor) and accumulate
 * sends; it never allocates. */
typedef void (*engine_bus_fn)(void *user, int track, float *bus,
                              uint32_t frames);

/* Called once at the start of every ENGINE_BLOCK_FRAMES block, before any
 * voice renders.  The MOD matrix uses it to evaluate its block-rate sources
 * and write the per-track overlay; it must not allocate, lock or do I/O. */
typedef void (*engine_block_fn)(void *user, uint32_t frames);

/* Optional fused per-track bus callback: does the FX tap (compressor, sends)
 * AND the dry mix into left/right, so the bus is read once.  gl/gr are the
 * block's start gains, dl/dr the per-sample ramp (0 when the gain is
 * steady).  When set it replaces bus_tap + the engine's mix loop. */
typedef void (*engine_mix_fn)(void *user, int track, const float *bus,
                              float *left, float *right, uint32_t frames,
                              float gl, float gr, float dl, float dr);

typedef struct engine_vtable {
    const char *name;
    uint16_t voice_bytes;       /* must be <= ENGINE_MAX_VOICE_BYTES          */
    uint8_t param_count;
    const engine_param_info_t *param_info;

    void (*init)(void *voice, float sample_rate, uint32_t seed);
    void (*prepare)(void *voice, uint32_t frames, const float *params);
    /* Optional: choose the leaf render loop for the current voice state.
     * The core calls this once per voice per block, so the leaf loops can be
     * branch-free and are easy to audit for per-sample cost. */
    engine_render_fn (*select_render)(const void *voice);
    /* The track cache is the per-track coefficient block filled by
     * track_prepare(); a note-on copies its constants instead of running
     * expf/powf in the audio callback. */
    /* `cents` is the per-note pitch offset (already clamped to
     * +-ENGINE_CENTS_MAX).  The engine folds 2^(cents/1200) into its own
     * pitch path; 0 must leave the sound bit-identical. */
    void (*note_on)(void *voice, const void *track_cache, const float *params,
                    int note, float velocity, int16_t cents);
    void (*note_off)(void *voice, const float *params, int note);
    void (*render_block)(void *voice, float *restrict out, uint32_t frames,
                   const float *params);
    float (*level)(const void *voice);
    int (*done)(const void *voice);
    void (*set_param)(float *params, int id, float value);
    uint16_t track_state_bytes; /* optional per-track filter/cache state    */
    uint16_t weight;            /* cycle weight for this engine             */
    uint16_t (*voice_weight)(const float *params);
    /* Called once per track when its params change (and at init).  Expensive
     * constants (ADSR expf/powf, detune/tune ratios, drum decay) belong
     * here, never in note_on or the per-sample path. */
    void (*track_prepare)(void *state, const float *params, float sample_rate);
    /* Optional: prepare with the track's param epoch.  The epoch changes
     * whenever the voice's params may have changed, so an engine can skip
     * its per-block recompute while it stays the same. */
    void (*prepare_ep)(void *voice, uint32_t frames, const float *params,
                       uint32_t epoch);
    /* Optional combined per-voice block: prepare + leaf select + render +
     * done in one call.  The core uses it instead of prepare_ep/select_render/
     * render_block/done.  Returns nonzero when the voice is finished. */
    int (*render_voice)(void *voice, float *restrict out, uint32_t frames,
                        const float *params, uint32_t epoch);
    /* Optional: move a live voice to another note / per-note cents offset
     * without retriggering it.  The core's glide ramp calls
     * this at block rate (engine_voice_retarget / engine_voice_pitch), so a
     * pitched engine only re-derives its frequency, never its envelope or
     * phase.  cents is already rounded and clamped.  A NULL retune means the
     * engine ignores pitch movement (the drum one-shot engine). */
    void (*retune)(void *voice, int note, int16_t cents);
    /* Optional destructor: release external resources (pools, caches)
     * attached to a voice state before the slot is re-initialized by ANY
     * engine.  The core calls the *previous* engine's free_state when a
     * voice is stolen or retriggered, so an engine never interprets a
     * state layout it did not create.  NULL when the engine keeps all
     * voice state inline. */
    void (*free_state)(void *voice);
} engine_vtable_t;

struct engine;

/* One voice.  The engine-specific state lives in state[]; the core owns the
 * allocation, stealing, fade and track bookkeeping. */
typedef struct {
    uint8_t active;
    uint8_t owner;              /* track that owns the voice (active count) */
    uint8_t render_track;       /* track whose params render the current sound */
    uint8_t type;               /* engine type index                        */
    uint8_t note;
    uint8_t releasing;
    uint8_t pending;
    uint8_t pending_track;
    uint8_t pending_note;
    uint16_t weight;            /* budget weight of this voice              */
    uint8_t retiring;           /* fading out for good; slot still busy     */
    uint8_t use_snapshot;       /* render from params[] instead of the track */
    int16_t cents;              /* per-note pitch offset, clamped at note-on */
    int16_t pending_cents;      /* the same for a pending (stolen) note     */
    uint16_t uid;               /* generation, for the sequencer's handle    */
    uint16_t cents_blocks;      /* blocks left in the glide ramp             */
    float cents_cur;            /* the ramp's current cents offset           */
    float cents_step;           /* cents added per block                     */
    int16_t pitch_applied;      /* cents last handed to the engine           */
    int16_t bend;               /* extra cents on top (lane pitch automation) */
    int16_t pending_bend;       /* the same for a pending (stolen) lane note */
    int16_t pad_bend;
    uint32_t age;
    float pending_velocity;
    float fade;                 /* 1 -> 0 while a stolen voice fades out     */
    float fade_step;
    const struct engine_vtable *vt;
    struct engine *engine;      /* back-pointer to owning engine            */
    float params[ENGINE_MAX_PARAMS]; /* snapshot for a fading old sound      */
    _Alignas(16) uint8_t state[ENGINE_MAX_VOICE_BYTES];
} engine_voice_t;

typedef struct {
    uint8_t type;
    uint8_t polyphony;
    uint8_t polyphony_base;     /* value POLY restores */
    uint8_t pad8;
    uint16_t active;
    uint16_t render_active;     /* voices rendering into this track now   */
    uint16_t pad;
    float volume;
    float volume_target;
    float pan;
    float pan_target;
    float gain_l;
    float gain_r;
    float params[ENGINE_MAX_PARAMS];
    float params_target[ENGINE_MAX_PARAMS];
    /* Block-rate MOD overlay (seq/mod/mod_apply.c).  The user's base stays in
     * params_target/params; when mod_on the voices read params_eff instead.
     * The overlay is refreshed once per ENGINE_BLOCK_FRAMES by the audio
     * callback, never by the UI. */
    float params_eff[ENGINE_MAX_PARAMS];
    float mod_volume;           /* real units, added to the smoothed volume   */
    float mod_pan;              /* real units, added to the smoothed pan      */
    uint8_t mod_on;
    uint8_t mod_pad[3];
    float param_eps[ENGINE_MAX_PARAMS];  /* PLAY convergence threshold        */
    uint64_t param_dirty_mask;           /* bit id: param moving / discrete   */
    uint64_t param_discrete_mask;        /* bit id: discrete parameter        */
    const engine_vtable_t *vt;  /* cached type vtable                    */
    uint8_t pad2[4];
    uint32_t param_epoch;       /* bumped on every write to params[]       */
    float gain_pan_ep, gain_vol_ep;   /* pan/volume the cached gains are for */
    float gain_l_c, gain_r_c;         /* cached equal-power gains            */
    /* FILTER page: displayed parameter values and the per-track stage.  The
     * held-note mask/count is exact: GATE acts on the comb feedback while no
     * key is down on this track (release tails included). */
    float filt_p[DSP_FILTER_PARAMS];
    uint32_t filt_held[4];
    uint16_t filt_key_notes;
    uint8_t comb_tail;          /* blocks left to drain active comb tail */
    uint8_t bus_tail;           /* 1 while bus_mix insert/ducker tail rings */
    dsp_filter_t filt;
    _Alignas(16) uint8_t track_state[ENGINE_MAX_TRACK_STATE_BYTES];
} engine_track_t;

typedef struct engine {
    uint16_t max_voices;        /* slot ceiling, not a compile-time pool size */
    uint16_t voice_budget;      /* cycles/sample; 0 = unlimited              */
    uint32_t budget_used;
    uint16_t active_voices;
    float sample_rate;
    uint32_t seed;
    uint32_t age;
    uint16_t voice_uid;         /* generation counter for voice handles      */
    uint16_t uid_pad;
    uint32_t frames;
    float pre_peak;             /* peak before the master soft clip          */
    float post_peak;
    uint32_t nonfinite;         /* samples repaired by the output guard      */
    uint32_t active_mask[4];    /* one bit per voice slot, ascending order   */
    /* Per-note locks for stolen notes waiting for their fade to finish.
     * Kept out of engine_voice_t to protect SRAM stack headroom. */
    uint8_t pending_lock_voice[4];
    uint8_t pending_lock_n[4];
    engine_lock_t pending_lock[4][ENGINE_MAX_VOICE_LOCKS];
    int16_t note_bend;          /* bend of the lane note being started (transient) */
    int16_t pad_note_bend;
    engine_bus_fn bus_tap;      /* optional FX tap before the dry mix        */
    engine_mix_fn bus_mix;      /* optional fused tap + dry mix              */
    void *bus_user;
    engine_block_fn block_hook; /* block-rate MOD evaluation (optional)      */
    void *block_user;
    uint8_t params_dirty[ENGINE_MAX_TRACKS];
    uint8_t gain_dirty[ENGINE_MAX_TRACKS];
    engine_track_t tracks[ENGINE_MAX_TRACKS];
    engine_voice_t voices[ENGINE_MAX_VOICES];
} engine_t;

typedef struct {
    uint16_t max_voices;
    uint16_t voice_budget;
    float sample_rate;
    uint32_t seed;
    uint8_t track_type[ENGINE_MAX_TRACKS];
    uint8_t track_polyphony[ENGINE_MAX_TRACKS];
    float track_volume[ENGINE_MAX_TRACKS];
    float track_pan[ENGINE_MAX_TRACKS];
} engine_config_t;

/* -------------------------------------------------------------- registry --- */
/* The engines, in table order.  A saved id is one of these; an
 * out-of-range id reads as the default engine (see model/project.c). */
enum {
    ENGINE_ID_WAVETABLE = 0,
    ENGINE_ID_FM,             /* 1 */
    ENGINE_ID_DRUMS2,         /* 2 */
    ENGINE_ID_SAMPLE,         /* 3 */
    ENGINE_ID_COUNT
};
int engine_type_count(void);
const engine_vtable_t *engine_type(int index);
const char *engine_type_name(int index);
int engine_type_find(const char *name);

/* ------------------------------------------------------------------- API --- */
void engine_config_defaults(engine_config_t *cfg);
int engine_init(engine_t *e, const engine_config_t *cfg);

void engine_set_type(engine_t *e, int track, int type);
void engine_set_polyphony(engine_t *e, int track, int cap);
int engine_polyphony_base(const engine_t *e, int track);
/* Fade the oldest voices until the projected budget fits voice_budget.  Used
 * by the adaptive guard when the measured callback cost forces a cut. */
void engine_trim_budget(engine_t *e);
/* Sum of the weights of the sounding (not retiring) voices, cycles/sample. */
uint32_t engine_voice_weight_sum(const engine_t *e);
void engine_set_volume(engine_t *e, int track, float volume);
void engine_set_bus_tap(engine_t *e, engine_bus_fn fn, void *user);
void engine_set_bus_mix(engine_t *e, engine_mix_fn fn, void *user);
const float *engine_render_bus(int track);
void engine_set_block_hook(engine_t *e, engine_block_fn fn, void *user);
void engine_set_pan(engine_t *e, int track, float pan);


int engine_note_on(engine_t *e, int track, int note, float velocity);

/* Per-note pitch offset (the composer's microtonal step value): the voice's
 * fundamental is multiplied by 2^(cents/1200).  `cents` is clamped here to
 * +-ENGINE_CENTS_MAX (two octaves), the one limit every engine inherits.
 * cents == 0 takes exactly the engine_note_on() path (bit-identical). */
#define ENGINE_CENTS_MAX 2400
int engine_note_on_cents(engine_t *e, int track, int note, float velocity,
                         int16_t cents);

/* Note-on with a per-note pitch offset and up to ENGINE_MAX_VOICE_LOCKS
 * per-note sound locks (the lane's sample slot).  The locks apply to this
 * voice only (the engine copies the track params into the voice snapshot and
 * overlays them); other voices and the track params are untouched.  Cents is
 * a pitch, not a lock: it stays an explicit argument. */
int engine_note_on_locked_cents(engine_t *e, int track, int note,
                                float velocity, int16_t cents,
                                const engine_lock_t *locks, int n);
/* Step-sequencer lane voices.  A lane keeps its voice across steps: a glide
 * or legato step retargets the live voice instead of allocating a new one.
 *
 * A handle is (generation << 16) | slot; 0 means "none".  A handle stops
 * being alive when the voice ends or is recycled for another note.
 *
 * engine_note_on_lane_cents: a normal note-on that returns the new voice's
 * handle (0 when the voice only begins
 * after a steal fade, or when the note-on failed).
 *
 * engine_voice_retarget: keep the voice and move it to `note` + `cents`,
 * slewing the pitch from its current value over glide_ms (0 = immediate).
 * The ramp is interpolated once per 32-frame block by the core; the engine
 * only re-derives its frequency through the optional retune hook.
 *
 * engine_voice_release: note-off for exactly this voice, not by note number.
 */
#define ENGINE_VOICE_NONE 0u
uint32_t engine_note_on_lane_cents(engine_t *e, int track, int note,
                                   float velocity, int16_t cents);
uint32_t engine_note_on_lane_locked_cents(engine_t *e, int track, int note,
                                          float velocity, int16_t cents,
                                          const engine_lock_t *locks, int n,
                                          int16_t bend);
int engine_voice_alive(const engine_t *e, uint32_t handle);
int engine_voice_retarget(engine_t *e, uint32_t handle, int note,
                          int16_t cents, uint16_t glide_ms);
int engine_voice_glide_from(engine_t *e, uint32_t handle,
                            int from_note, int16_t from_cents,
                            uint16_t glide_ms);
/* engine_voice_set_bend: an extra cents offset added on top of the voice's
 * note and glide ramp (LANE PITCH automation).  Takes effect at
 * once, keeps any running glide, and is clamped to +-ENGINE_CENTS_MAX. */
int engine_voice_set_bend(engine_t *e, uint32_t handle, int16_t cents);
void engine_voice_release(engine_t *e, uint32_t handle);

void engine_note_off(engine_t *e, int track, int note);
void engine_track_all_notes_off(engine_t *e, int track);
/* Settle smoothed params to their targets and rebuild every track cache.
 * Called at boot after presets/project load, before hal_audio_start(). */
void engine_flush_params(engine_t *e);
void engine_flush_track_params(engine_t *e, int track);
/* Keep bus_mix running on a zeroed track bus while an insert/ducker tail rings. */
static inline void engine_set_bus_tail(engine_t *e, int track, int active)
{
    if (!e || track < 0 || track >= ENGINE_MAX_TRACKS) return;
    e->tracks[track].bus_tail = active ? 1u : 0u;
}
void engine_all_notes_off(engine_t *e);

void engine_param(engine_t *e, int track, int id, float value);
float engine_param_value(const engine_t *e, int track, int id);
const engine_param_info_t *engine_param_info(int type, int id);
/* 1 for engine plumbing (unit "internal", e.g. env_slot): never a knob,
 * an automation destination or a modulation target. */
int engine_param_is_internal(const engine_param_info_t *pi);

/* -------------------------------------------------- block-rate MOD overlay --
 * The MOD matrix evaluates once per audio block and writes the effective
 * values here.  The base value the user edited and the project stores is
 * never touched: engine_param_value() keeps returning it and the UI keeps
 * showing it.  A track with no pins must never call begin/end, so it stays
 * bit-identical to a build without MOD.
 *
 * engine_mod_begin:  clear this block's overlay (mod_on = 0).
 * engine_param_mod:  set the effective real value of one engine parameter.
 * engine_mix_mod:    volume/pan offsets in real units (volume +-1, pan +-2)
 *                    added to the smoothed base, then clamped.
 * engine_modulated_value: read-only snapshot for the UI (base when quiet).
 */
void engine_mod_begin(engine_t *e, int track);
void engine_param_mod(engine_t *e, int track, int id, float value);
void engine_mix_mod(engine_t *e, int track, float volume_off, float pan_off);
void engine_mod_clear(engine_t *e, int track);
int engine_mod_active(const engine_t *e, int track);
float engine_modulated_value(const engine_t *e, int track, int id);
float engine_modulated_volume(const engine_t *e, int track);
float engine_modulated_pan(const engine_t *e, int track);

/* FILTER page (per track, after the voice mix and before the track bus).
 * Values are the displayed page values in dsp_filter.h's declared ranges;
 * the setter clamps and the audio block re-derives its coefficients. */
void engine_filter_param(engine_t *e, int track, int id, float value);
void engine_filter_apply(engine_t *e, int track,
                         const float p[DSP_FILTER_PARAMS]);

/* Render in 32-frame blocks.  engine_render writes the finished (soft-clipped)
 * signal; engine_render_raw leaves the master soft clip out so tests can see
 * the unclipped peak.  Both are deterministic for the same event stream. */
void engine_render(engine_t *e, float *left, float *right, size_t frames);
void engine_render_raw(engine_t *e, float *left, float *right, size_t frames);

/* Callback engine binding kept for host callers. */
void engine_set_callback_engine(engine_t *e);

int engine_active_voices(const engine_t *e);
uint32_t engine_budget_used(const engine_t *e);
int engine_used_voices(const engine_t *e);
int engine_track_active(const engine_t *e, int track);
int engine_note_active(const engine_t *e, int track, int note);
float engine_last_post_peak(const engine_t *e);

/* Voice introspection for engines (e.g. drums2 choke and retrigger).
 * Returns the number of active voices on the same track with the same engine type,
 * writing up to max pointers into out. */
int engine_track_siblings(const void *voice_state, engine_voice_t **out, int max);

#define ENGINE_MASTER_GAIN_ALPHA 0.005f
#define ENGINE_MASTER_GAIN_EPS   1.0e-4f

/* Apply master gain (with makeup) to one stereo block.  Takes the 4x unrolled
 * steady-state fast path when *gain == target; otherwise smooths per sample
 * and snaps *gain = target once |target - *gain| < ENGINE_MASTER_GAIN_EPS so
 * float32 rounding never stalls before reaching a non-zero target.
 * Returns 1 when the steady-state fast path ran, 0 when smoothing ran. */
static inline int engine_master_gain_block(float *left, float *right,
                                           size_t frames, float *gain,
                                           float target, float makeup,
                                           float *out_sg)
{
    float g = *gain;
    float sg = g * makeup;
    size_t i;

    if (g == target) {
        size_t n4 = frames & ~(size_t)3u;

        for (i = 0u; i < n4; i += 4u) {
            float l0 = left[i] * sg;
            float r0 = right[i] * sg;
            float l1 = left[i + 1u] * sg;
            float r1 = right[i + 1u] * sg;
            float l2 = left[i + 2u] * sg;
            float r2 = right[i + 2u] * sg;
            float l3 = left[i + 3u] * sg;
            float r3 = right[i + 3u] * sg;

#if !defined(PLAY) || !PLAY
            if (l0 != l0) l0 = 0.0f;
            if (r0 != r0) r0 = 0.0f;
            if (l1 != l1) l1 = 0.0f;
            if (r1 != r1) r1 = 0.0f;
            if (l2 != l2) l2 = 0.0f;
            if (r2 != r2) r2 = 0.0f;
            if (l3 != l3) l3 = 0.0f;
            if (r3 != r3) r3 = 0.0f;
#endif
            left[i] = l0;
            right[i] = r0;
            left[i + 1u] = l1;
            right[i + 1u] = r1;
            left[i + 2u] = l2;
            right[i + 2u] = r2;
            left[i + 3u] = l3;
            right[i + 3u] = r3;
        }
        for (; i < frames; i++) {
            float l = left[i] * sg;
            float r = right[i] * sg;

#if !defined(PLAY) || !PLAY
            if (l != l) l = 0.0f;
            if (r != r) r = 0.0f;
#endif
            left[i] = l;
            right[i] = r;
        }
        if (out_sg) *out_sg = sg;
        return 1;
    }

    for (i = 0u; i < frames; i++) {
        float gs, l, r;

        g += (target - g) * ENGINE_MASTER_GAIN_ALPHA;
        gs = g * makeup;
        l = left[i] * gs;
        r = right[i] * gs;
#if !defined(PLAY) || !PLAY
        if (l != l) l = 0.0f;
        if (r != r) r = 0.0f;
#endif
        left[i] = l;
        right[i] = r;
    }
    {
        float diff = target - g;

        if (diff < 0.0f) diff = -diff;
        if (diff < ENGINE_MASTER_GAIN_EPS) g = target;
    }
    *gain = g;
    if (out_sg) *out_sg = g * makeup;
    return 0;
}

#endif
