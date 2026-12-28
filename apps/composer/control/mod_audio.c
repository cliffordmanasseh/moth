#include "mod_audio.h"

#include <string.h>

#include "fx/fx_params.h"
#include "model/param.h"
#include "seq/mod/mod.h"

/* The matrix model (ui/mod-core) defines MOD_DEST_COUNT and the destination
 * id space.  When it is present, the applier reads it directly; the injected
 * eval callback stays available for tests. */
#ifdef MOD_DEST_COUNT
#define MOD_AUDIO_HAVE_MATRIX 1
#endif

static float clampf(float v, float lo, float hi)
{
    if (!(v == v)) return lo;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static float norm_of(float v, float min, float span)
{
    if (!(span > 0.0f)) return 0.0f;
    return clampf((v - min) / span, 0.0f, 1.0f);
}

static float denorm_of(float n, float min, float span)
{
    return min + clampf(n, 0.0f, 1.0f) * span;
}

void mod_audio_init(mod_audio_t *m, engine_t *e, fx_t *fx)
{
    if (!m) return;
    memset(m, 0, sizeof *m);
    m->engine = e;
    m->fx = fx;
    m->duck_min = -48.0f;
    m->duck_max = 0.0f;
    {
        param_desc_t d;

        if (fx_param_desc(param_make(PARAM_SCOPE_GLOBAL, PARAM_DOMAIN_FX,
                                     FX_PARAM_TRK_DUCK_THRESH), &d) == 0) {
            m->duck_min = d.min;
            m->duck_max = d.max;
        }
    }
}

void mod_audio_set_eval(mod_audio_t *m, mod_audio_eval_fn fn, void *user)
{
    if (!m) return;
    m->eval = fn;
    m->eval_user = user;
}

/* An engine switch invalidates every engine-param destination: a pin is a
 * parameter of the old engine, so it must not keep modulating whatever id
 * the new engine happens to use.  Mixer and FX pins stay (their bases are
 * independent of the engine). */
static void note_engine_type(mod_audio_t *m, int track)
{
    engine_t *e = m->engine;
    uint8_t type;

    if (!e) return;
    type = e->tracks[track].type;
    if (m->cache_valid[track] && m->cached_type[track] == type) return;
    memset(m->slew[track], 0, sizeof(int16_t) * MOD_AUDIO_ENGINE_MAX);
    if (m->cache_valid[track]) engine_mod_clear(e, track);
    m->cached_type[track] = type;
    m->cache_valid[track] = 1;
}

static void clear_track(mod_audio_t *m, int track, int had_engine_params)
{
    if (m->engine) {
        if (had_engine_params) engine_mod_clear(m->engine, track);
        engine_mix_mod(m->engine, track, 0.0f, 0.0f);
        if (m->flt_was[track]) {
            dsp_filter_set_params(&m->engine->tracks[track].filt,
                                  m->engine->tracks[track].filt_p);
            m->flt_was[track] = 0;
        }
    }
    if (m->fx) {
        m->fx->trk_sends[track].send_a_mod = 0.0f;
        m->fx->trk_sends[track].send_b_mod = 0.0f;
        m->fx->trk_sends[track].pan_mod = 0.0f;
        fx_insert_mod_clear(m->fx, track);
        fx_duck_mod_threshold(&m->fx->trk_comp[track], 0.0f);
    }
    m->ins_p_was[track] = 0;
    m->had_pins[track] = 0;
    m->had_pins_mask &= (uint16_t)~(1u << track);
}

void mod_audio_reset(mod_audio_t *m)
{
    int t;

    if (!m) return;
    for (t = 0; t < MOD_AUDIO_TRACKS; t++)
        clear_track(m, t, m->engine && engine_mod_active(m->engine, t));
    if (m->engine) {
        for (t = 0; t < MOD_AUDIO_TRACKS; t++)
            engine_mix_mod(m->engine, t, 0.0f, 0.0f);
    }
    memset(m->slew, 0, sizeof m->slew);
    memset(m->had_pins, 0, sizeof m->had_pins);
    m->had_pins_mask = 0u;
    memset(m->ins_p_was, 0, sizeof m->ins_p_was);
    memset(m->cache_valid, 0, sizeof m->cache_valid);
    for (t = 0; t < (int)MOD_PREP_SLOTS; t++)
        atomic_store_explicit(&m->frame[t].published, 0u,
                              memory_order_release);
}

/* Map the accumulated normalised offset for one insert slot to the slot's
 * real UI units.  Unpopulated slots are ignored (the dial board shows "-"). */
static int insert_ui(const mod_audio_t *m, int track, int idx,
                     float offset, float *out)
{
    const fx_track_insert_t *ins = &m->fx->trk_ins[track];
    param_desc_t d;
    float span;

    if (idx < 0 || idx > 1) return 0;
    if (ins->type == FX_INS_OFF) return 0;
    if (fx_ins_param_desc(ins->type, idx, &d) != 0) return 0;
    span = d.max - d.min;
    if (!(span > 0.0f)) return 0;
    *out = denorm_of(norm_of(fx_insert_base_ui(m->fx, track, idx),
                             d.min, span) + offset,
                     d.min, span);
    return 1;
}

static void apply_track(mod_audio_t *m, int track,
                        const float target[MOD_AUDIO_DEST_COUNT])
{
    engine_t *e = m->engine;
    fx_t *fx = m->fx;
    float s[MOD_AUDIO_DEST_COUNT];
    int any = 0;
    int eng = 0;
    int d;

    for (d = 0; d < MOD_AUDIO_DEST_COUNT; d++) {
        float tv = target[d];
        float v;

        if (!(tv == tv) || tv < -1.0f || tv > 1.0f) tv = 0.0f;
        v = (float)m->slew[track][d] * MOD_AUDIO_QLSB;
        v += (tv - v) * MOD_AUDIO_SLEW;
        if (tv == 0.0f && v < MOD_AUDIO_EPS && v > -MOD_AUDIO_EPS) v = 0.0f;
        v = clampf(v, -1.0f, 1.0f);
        m->slew[track][d] = (int16_t)(v * MOD_AUDIO_Q15);
        if (v != 0.0f) any = 1;
        s[d] = v;
        if (d < MOD_AUDIO_ENGINE_MAX && v != 0.0f) eng = 1;
    }

    if (!any) {
        if (m->had_pins[track])
            clear_track(m, track, m->had_pins[track] > 1);
        return;
    }
    m->had_pins[track] = (uint8_t)(eng ? 2 : 1);
    m->had_pins_mask |= (uint16_t)(1u << track);

    if (e) {
        if (eng) {
            engine_mod_begin(e, track);
            for (d = 0; d < MOD_AUDIO_ENGINE_MAX; d++) {
                const engine_param_info_t *pi;
                float span;

                if (s[d] == 0.0f) continue;
                pi = engine_param_info(e->tracks[track].type, d);
                /* Enum/step parameters are excluded: see mod_audio.h. */
                if (!pi || pi->kind != ENGINE_PARAM_CONTINUOUS) continue;
                span = pi->max - pi->min;
                if (!(span > 0.0f)) continue;
                engine_param_mod(e, track, d,
                    denorm_of(norm_of(engine_param_value(e, track, d),
                                      pi->min, span) + s[d],
                              pi->min, span));
            }
        } else if (engine_mod_active(e, track)) {
            engine_mod_clear(e, track);
        }
        /* VOLUME and PAN share the engine's smoothed mixer ramp. */
        engine_mix_mod(e, track, s[MOD_AUDIO_VOLUME], s[MOD_AUDIO_PAN] * 2.0f);
        if (s[MOD_AUDIO_FLT_CUTOFF] != 0.0f || s[MOD_AUDIO_FLT_RESO] != 0.0f) {
            float fp[DSP_FILTER_PARAMS];

            memcpy(fp, e->tracks[track].filt_p, sizeof fp);
            fp[DSP_FILTER_CUTOFF] = clampf(
                fp[DSP_FILTER_CUTOFF] + s[MOD_AUDIO_FLT_CUTOFF] * 100.0f,
                0.0f, 100.0f);
            fp[DSP_FILTER_RESON] = clampf(
                fp[DSP_FILTER_RESON] + s[MOD_AUDIO_FLT_RESO] * 100.0f,
                0.0f, 100.0f);
            dsp_filter_set_params(&e->tracks[track].filt, fp);
            m->flt_was[track] = 1;
        } else if (m->flt_was[track]) {
            dsp_filter_set_params(&e->tracks[track].filt,
                                  e->tracks[track].filt_p);
            m->flt_was[track] = 0;
        }
    }

    if (fx) {
        fx_track_sends_t *snd = &fx->trk_sends[track];
        fx_track_insert_t *ins = &fx->trk_ins[track];

        snd->send_a_mod = s[MOD_AUDIO_SEND_A];
        snd->send_b_mod = s[MOD_AUDIO_SEND_B];
        snd->pan_mod = s[MOD_AUDIO_PAN];
        (void)ins;
        fx_insert_mod_mix(fx, track, s[MOD_AUDIO_INS_MIX]);
        if (s[MOD_AUDIO_INS_P1] != 0.0f || s[MOD_AUDIO_INS_P2] != 0.0f) {
            float v;

            fx_insert_mod_begin(fx, track);
            if (insert_ui(m, track, 0, s[MOD_AUDIO_INS_P1], &v))
                fx_insert_mod_value(fx, track, 0, v);
            if (insert_ui(m, track, 1, s[MOD_AUDIO_INS_P2], &v))
                fx_insert_mod_value(fx, track, 1, v);
            fx_insert_mod_commit(fx, track);
            m->ins_p_was[track] = 1;
        } else if (m->ins_p_was[track]) {
            /* Last P1/P2 pin cleared: restore the prepared base once. */
            fx_insert_mod_clear(fx, track);
            fx_insert_mod_mix(fx, track, s[MOD_AUDIO_INS_MIX]);
            m->ins_p_was[track] = 0;
        }
        if (s[MOD_AUDIO_DUCK_THRS] != 0.0f)
            fx_duck_mod_threshold(&fx->trk_comp[track],
                                  s[MOD_AUDIO_DUCK_THRS] *
                                  (m->duck_max - m->duck_min));
        else
            fx_duck_mod_threshold(&fx->trk_comp[track], 0.0f);
    }
}

#ifdef MOD_AUDIO_HAVE_MATRIX
/* Real matrix evaluator: count this track's active pins first (0 -> the
 * applier does nothing), then evaluate once into the model's destination
 * array and compact it into this layer's layout.  Engine destinations keep
 * their param id; MIX/FX move to the compact tail. */
static int matrix_eval(void *user, int track, float out[MOD_AUDIO_DEST_COUNT])
{
    mod_audio_t *m = user;
    float raw[MOD_DEST_COUNT];
    int pins = 0;
    int type;
    int slot;
    int d;

    if (!m || !m->engine || track < 0 || track >= MOD_AUDIO_TRACKS) return 0;
    type = m->engine->tracks[track].type;
    for (slot = 0; slot < MOD_PINS_PER_TRACK; slot++)
        if (mod_pin_active(track, type, slot)) pins++;
    if (pins <= 0) return 0;
    mod_eval_track(track, raw);
    memset(out, 0, sizeof(float) * MOD_AUDIO_DEST_COUNT);
    for (d = 0; d < MOD_AUDIO_ENGINE_MAX; d++) out[d] = raw[d];
    out[MOD_AUDIO_VOLUME] = raw[MOD_DEST_VOLUME];
    out[MOD_AUDIO_PAN] = raw[MOD_DEST_PAN];
    out[MOD_AUDIO_SEND_A] = raw[MOD_DEST_SEND_A];
    out[MOD_AUDIO_SEND_B] = raw[MOD_DEST_SEND_B];
    out[MOD_AUDIO_INS_MIX] = raw[MOD_DEST_INSERT_DW];
    out[MOD_AUDIO_INS_P1] = raw[MOD_DEST_INSERT_P1];
    out[MOD_AUDIO_INS_P2] = raw[MOD_DEST_INSERT_P2];
    out[MOD_AUDIO_DUCK_THRS] = raw[MOD_DEST_DUCK_THRS];
    out[MOD_AUDIO_FLT_CUTOFF] = raw[MOD_DEST_FLT_CUTOFF];
    out[MOD_AUDIO_FLT_RESO] = raw[MOD_DEST_FLT_RESO];
    return pins;
}
#endif

#if defined(__arm__)
#define MOD_AUDIO_RAMFUNC_HI __attribute__((section(".ramfunc_hi")))
#else
#define MOD_AUDIO_RAMFUNC_HI
#endif

static void block_prepared(mod_audio_t *m);

MOD_AUDIO_RAMFUNC_HI void mod_audio_block(void *user, uint32_t frames)
{
    mod_audio_t *m = user;
    float target[MOD_AUDIO_DEST_COUNT];
    mod_audio_eval_fn eval;
    uint32_t t0;
    int t, k;

    (void)frames;
    if (!m) return;
    if (m->prep_on) {
        block_prepared(m);
        return;
    }
    eval = m->eval;
#ifdef MOD_AUDIO_HAVE_MATRIX
    if (!eval) eval = matrix_eval;
#endif
    if (!eval) return;
#ifdef MOD_AUDIO_HAVE_MATRIX
    if (!m->eval) {
        uint16_t mask = mod_active_track_mask() | m->had_pins_mask;

        if (!mask) {
            m->blocks++;
            return;
        }
        /* Global-scope LFO phases advance once per block, before the tracks. */
        mod_block();
        t0 = m->cycles ? m->cycles() : 0u;
        for (k = 0; k < MOD_AUDIO_TRACKS; k++) {
            int pins;

            t = (m->rr + k) % MOD_AUDIO_TRACKS;
            if (k > 0 && m->cycles && (uint32_t)(m->cycles() - t0) > m->cap) {
                m->rr = (uint8_t)t;
                m->capped++;
                break;
            }
            if (!((mask >> t) & 1u)) continue;
            note_engine_type(m, t);
            memset(target, 0, sizeof target);
            pins = eval(m, t, target);
            if (pins <= 0 && !m->had_pins[t]) continue;
            apply_track(m, t, target);
        }
        if (k == MOD_AUDIO_TRACKS) m->rr = 0u;
        m->blocks++;
        return;
    }
#endif
    t0 = m->cycles ? m->cycles() : 0u;
    for (k = 0; k < MOD_AUDIO_TRACKS; k++) {
        int pins;

        t = (m->rr + k) % MOD_AUDIO_TRACKS;
        if (k > 0 && m->cycles && (uint32_t)(m->cycles() - t0) > m->cap) {
            m->rr = (uint8_t)t;
            m->capped++;
            break;
        }
        note_engine_type(m, t);
        memset(target, 0, sizeof target);
        pins = eval(m->eval_user ? m->eval_user : m, t, target);
        if (pins <= 0 && !m->had_pins[t]) continue;
        apply_track(m, t, target);
    }
    if (k == MOD_AUDIO_TRACKS) m->rr = 0u;
    m->blocks++;
}

/* ------------------------------------------------------ block-prep mode -- */

static uint32_t blocks_now(const mod_audio_t *m)
{
    return *(const volatile uint32_t *)&m->blocks;
}

static uint16_t had_mask_now(const mod_audio_t *m)
{
    return *(const volatile uint16_t *)&m->had_pins_mask;
}

static int16_t q15_of(float v)
{
    float s;

    if (!(v == v)) return 0;
    s = v * MOD_AUDIO_Q15;
    if (s >= 32767.0f) return 32767;
    if (s <= -32768.0f) return -32768;
    return (int16_t)(s < 0.0f ? s - 0.5f : s + 0.5f);
}

/* Prep context: evaluate block b into its ring slot and publish it. */
static void prep_block(mod_audio_t *m, uint32_t b)
{
    mod_prep_frame_t *f = &m->frame[b & (MOD_PREP_SLOTS - 1u)];
    float target[MOD_AUDIO_DEST_COUNT];
    mod_audio_eval_fn eval = m->eval;
    void *user = m->eval_user ? m->eval_user : m;
    uint16_t mask = 0xFFFFu;
    int t, d;

    atomic_store_explicit(&f->published, 0u, memory_order_relaxed);
    atomic_signal_fence(memory_order_seq_cst);
    f->mask = 0u;
#ifdef MOD_AUDIO_HAVE_MATRIX
    if (!eval) {
        eval = matrix_eval;
        user = m;
        mask = (uint16_t)(mod_active_track_mask() | had_mask_now(m));
        if (mask) mod_block();      /* global LFOs: once per block */
    }
#endif
    if (eval) {
        for (t = 0; t < MOD_AUDIO_TRACKS; t++) {
            if (!((mask >> t) & 1u)) continue;
            f->type[t] = m->engine ? m->engine->tracks[t].type : 0u;
            memset(target, 0, sizeof target);
            if (eval(user, t, target) <= 0) continue;
            for (d = 0; d < MOD_AUDIO_DEST_COUNT; d++)
                f->q[t][d] = q15_of(target[d]);
            f->mask |= (uint16_t)(1u << t);
        }
    }
    atomic_store_explicit(&f->published, b + 1u, memory_order_release);
}

void mod_audio_prep_enable(mod_audio_t *m, int on)
{
    int i;

    if (!m) return;
    for (i = 0; i < (int)MOD_PREP_SLOTS; i++)
        atomic_store_explicit(&m->frame[i].published, 0u,
                              memory_order_relaxed);
    m->prep_next = m->blocks;
    m->prep_hits = m->prep_misses = 0u;
#ifdef MOD_AUDIO_HAVE_MATRIX
    mod_defer_events(on);
#endif
    m->prep_on = on ? 1u : 0u;
}

int mod_audio_prep_pending(const mod_audio_t *m)
{
    if (!m || !m->prep_on) return 0;
#ifdef MOD_AUDIO_HAVE_MATRIX
    if (!m->eval && !mod_active_track_mask() && !had_mask_now(m) &&
        !mod_events_pending())
        return 0;
#endif
    return (int32_t)(m->prep_next - (blocks_now(m) + MOD_PREP_HORIZON)) < 0;
}

int mod_audio_prep_run(mod_audio_t *m, uint32_t max_blocks)
{
    uint32_t now, end, n = 0u;

    if (!m || !m->prep_on) return 0;
#ifdef MOD_AUDIO_HAVE_MATRIX
    mod_events_apply();             /* note events even with no pins */
#endif
    now = blocks_now(m);
    end = now + MOD_PREP_HORIZON;
    /* Behind the audio: keep at most MOD_PREP_CATCHUP missed blocks so the
     * LFO time keeps up; further back (idle, or a long stall) skip. */
    if ((int32_t)(now - m->prep_next) > (int32_t)MOD_PREP_CATCHUP)
        m->prep_next = now - MOD_PREP_CATCHUP;
    while ((int32_t)(m->prep_next - end) < 0 && n < max_blocks) {
        prep_block(m, m->prep_next);
        m->prep_next++;
        n++;
    }
    return (int32_t)(m->prep_next - end) < 0;
}

/* Audio hook in block-prep mode: apply the frame published for this block,
 * or keep the applied values when it is not there. */
static void block_prepared(mod_audio_t *m)
{
    uint32_t b = m->blocks;
    const mod_prep_frame_t *f = &m->frame[b & (MOD_PREP_SLOTS - 1u)];
    float target[MOD_AUDIO_DEST_COUNT];
    uint16_t mask;
    uint32_t t0;
    int t, k, d;

#ifdef MOD_AUDIO_HAVE_MATRIX
    if (!m->eval && !mod_active_track_mask() && !m->had_pins_mask) {
        m->blocks = b + 1u;         /* idle: nothing to apply or hold */
        return;
    }
#endif
    if (atomic_load_explicit(&f->published, memory_order_acquire) != b + 1u) {
        m->prep_misses++;
        m->blocks = b + 1u;
        return;
    }
    m->prep_hits++;
    mask = (uint16_t)(f->mask | m->had_pins_mask);
    t0 = m->cycles ? m->cycles() : 0u;
    for (k = 0; k < MOD_AUDIO_TRACKS; k++) {
        t = (m->rr + k) % MOD_AUDIO_TRACKS;
        if (k > 0 && m->cycles && (uint32_t)(m->cycles() - t0) > m->cap) {
            m->rr = (uint8_t)t;
            m->capped++;
            break;
        }
        if (!((mask >> t) & 1u)) continue;
        note_engine_type(m, t);
        if ((f->mask >> t) & 1u) {
            for (d = 0; d < MOD_AUDIO_DEST_COUNT; d++)
                target[d] = (float)f->q[t][d] * MOD_AUDIO_QLSB;
            /* Pins read for another engine type: not this engine's ids. */
            if (m->engine && f->type[t] != m->engine->tracks[t].type)
                memset(target, 0, sizeof(float) * MOD_AUDIO_ENGINE_MAX);
        } else {
            if (!m->had_pins[t]) continue;
            memset(target, 0, sizeof target);
        }
        apply_track(m, t, target);
    }
    if (k == MOD_AUDIO_TRACKS) m->rr = 0u;
    m->blocks = b + 1u;
}

void mod_audio_snapshot(const mod_audio_t *m, int track, float out[MOD_AUDIO_DEST_COUNT])
{
    int d;

    if (!m || !out || track < 0 || track >= MOD_AUDIO_TRACKS) return;
    for (d = 0; d < MOD_AUDIO_DEST_COUNT; d++)
        out[d] = (float)m->slew[track][d] * MOD_AUDIO_QLSB;
}
