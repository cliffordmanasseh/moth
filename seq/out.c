#include "out.h"

#include <string.h>

#include "param_pages.h"

/* The adapter owns the lane voices.  They live in the audio context's
 * seq_out_state_t, never in seq_t: the control context is the only writer of
 * seq_t, and the audio callback only reads the event snapshot. */

typedef struct {
    engine_t *engine;
    seq_out_state_t *state;
} seq_out_t;

#if defined(__GNUC__) && !defined(__clang__)
#define OUT_COLD __attribute__((optimize("Os")))
#else
#define OUT_COLD
#endif

OUT_COLD void seq_out_state_init(seq_out_state_t *st)
{
    if (st) memset(st, 0, sizeof *st);
}

/* A lane note-on.  The lane is monophonic: it keeps its voice across a
 * glide or a legato tie, and a per-step sample slot rides in as a voice
 * lock on a Sample track. */
static void lane_note_on(seq_out_t *o, const seq_event_t *ev)
{
    seq_out_state_t *st = o->state;
    engine_lock_t vl[1];
    int n = 0;
    int cents = ev->cents;
    int glide_ms = (int)ev->lane_glide_ms;
    float vel = (float)ev->velocity * (1.0f / 127.0f);
    seq_out_lane_t *ls;
    int lane = (int)ev->lane - 1;

    if (lane < 0 || lane >= SEQ_LANE_COUNT) return;
    ls = &st->lane[ev->track & 15u][lane];
    /* A glide or a legato tie keeps the lane's voice: retarget it and
     * let the engine's cents ramp slew the pitch.  Any other attack (or
     * a per-step sample slot) starts a new voice. */
    /* A glide link from another lane is a new attack that slides from the
     * linked note, so it never takes over this lane's own voice. */
    if (ev->lane_sample == 0u && ev->lane_glide_from == 0u &&
        (ev->flags & (SEQ_EVF_SLIDE | SEQ_EVF_TIE)) && ls->active &&
        engine_voice_alive(o->engine, ls->handle)) {
        if (engine_voice_retarget(o->engine, ls->handle, ev->note,
                                  (int16_t)cents,
                                  (uint16_t)(glide_ms > 0 ? glide_ms : 0)) == 0) {
            ls->has_last = 1;
            ls->last_note = ev->note;
            ls->last_cents = (int16_t)cents;
            return;
        }
    }
    if (ev->lane_sample != 0u &&
        o->engine->tracks[ev->track & 15u].type == (uint8_t)ENGINE_ID_SAMPLE) {
        vl[0].id = 0u; /* SMP_PARAM_SAMPLE */
        vl[0].pad = 0u;
        vl[0].value = (float)(ev->lane_sample - 1u);
        n = 1;
    }
    if (ls->active) {
        engine_voice_release(o->engine, ls->handle);
        ls->active = 0;
        ls->handle = ENGINE_VOICE_NONE;
#ifdef MOD_DEST_COUNT
        /* Previous note's SEQ_EVF_OFF was suppressed (SLIDE/TIE) while this
         * step started a replacement voice: balance MOD env held count. */
        mod_note_off(ev->track & 15u);
#endif
    } else if (ls->pending) {
        engine_note_off(o->engine, ev->track, ls->last_note);
#ifdef MOD_DEST_COUNT
        mod_note_off(ev->track & 15u);
#endif
    }
#ifdef MOD_DEST_COUNT
    mod_note_on(ev->track & 15u);
#endif
    ls->handle = engine_note_on_lane_locked_cents(
        o->engine, ev->track, ev->note, vel, (int16_t)cents,
        n > 0 ? vl : NULL, n, ls->bend);
    ls->active = ls->handle != ENGINE_VOICE_NONE;
    /* A note that has to steal a voice starts after the fade and has no handle
     * yet: remember it so its OFF still reaches it by note number (P5). */
    ls->pending = ls->active ? 0u : 1u;
    if (ev->lane_sample == 0u && (ev->flags & SEQ_EVF_SLIDE) &&
        glide_ms > 0 && ev->lane_glide_from != 0u &&
        ls->handle != ENGINE_VOICE_NONE) {
        (void)engine_voice_glide_from(o->engine, ls->handle,
                                      (int)ev->lane_glide_from, 0,
                                      (uint16_t)glide_ms);
    } else if (ev->lane_sample == 0u && (ev->flags & SEQ_EVF_SLIDE) &&
        glide_ms > 0 && ls->has_last && ls->handle != ENGINE_VOICE_NONE) {
        (void)engine_voice_glide_from(o->engine, ls->handle,
                                      (int)ls->last_note, ls->last_cents,
                                      (uint16_t)glide_ms);
    }
    ls->has_last = 1;
    ls->last_note = ev->note;
    ls->last_cents = (int16_t)cents;
}

void seq_out_lane_bend(seq_out_state_t *st, engine_t *e, int track, int lane,
                       int16_t cents)
{
    seq_out_lane_t *ls;

    if (!st || track < 0 || track >= SEQ_MAX_TRACKS ||
        lane < 0 || lane >= SEQ_LANE_COUNT)
        return;
    ls = &st->lane[track][lane];
    ls->bend = cents;
    if (e && ls->active && engine_voice_alive(e, ls->handle))
        (void)engine_voice_set_bend(e, ls->handle, cents);
}

/* Every lane back in tune (a fresh project: no LANE PITCH lane holds a
 * bend any more).  Sounding voices keep theirs until they end. */
OUT_COLD void seq_out_lane_bends_clear(seq_out_state_t *st)
{
    int t, l;

    if (!st) return;
    for (t = 0; t < SEQ_MAX_TRACKS; t++)
        for (l = 0; l < SEQ_LANE_COUNT; l++)
            st->lane[t][l].bend = 0;
}

/* A lane note-off releases exactly the lane's voice (its note may have moved
 * during a glide).  A dead handle is simply forgotten. */
static void lane_release(seq_out_t *o, const seq_event_t *ev)
{
    seq_out_state_t *st = o->state;
    seq_out_lane_t *ls;

    if (ev->lane == 0u || ev->lane > SEQ_LANE_COUNT) return;
    ls = &st->lane[ev->track & 15u][ev->lane - 1];
    if (ls->active) engine_voice_release(o->engine, ls->handle);
    else if (ls->pending) engine_note_off(o->engine, ev->track, ls->last_note);
    ls->active = 0;
    ls->pending = 0;
    ls->handle = ENGINE_VOICE_NONE;
}

static void seq_emit_engine(void *user, const seq_event_t *ev)
{
    seq_out_t *o = user;

    if (!o || !o->engine || !o->state || !ev) return;
    if (ev->flags & SEQ_EVF_OFF) {
#ifdef MOD_DEST_COUNT
        if (ev->flags & SEQ_EVF_ALL_OFF)
            mod_track_all_notes_off(ev->track & 15u);
        else
            mod_note_off(ev->track & 15u);
#endif
        if (ev->flags & SEQ_EVF_ALL_OFF) {
            seq_out_state_t *st = o->state;
            int i;

            engine_track_all_notes_off(o->engine, ev->track);
            for (i = 0; i < SEQ_LANE_COUNT; i++) {
                seq_out_lane_t *ls = &st->lane[ev->track & 15u][i];

                ls->active = 0;
                ls->pending = 0;
                ls->has_last = 0;
                ls->handle = ENGINE_VOICE_NONE;
            }
        } else if (ev->lane != 0u) {
            lane_release(o, ev);
        } else {
            engine_note_off(o->engine, ev->track, ev->note);
        }
        return;
    }
    if (ev->flags & SEQ_EVF_ON) {
        if (ev->lane != 0u) {
            lane_note_on(o, ev);
        } else {
#ifdef MOD_DEST_COUNT
            mod_note_on(ev->track & 15u);
#endif
            engine_note_on_cents(o->engine, ev->track, ev->note,
                                 (float)ev->velocity * (1.0f / 127.0f),
                                 ev->cents);
        }
        return;
    }
}

void seq_apply_event_state(engine_t *e, const seq_event_t *ev,
                           seq_out_state_t *st)
{
    seq_out_t o;

    o.engine = e;
    o.state = st;
    seq_emit_engine(&o, ev);
}

/* Single-threaded entry point for the host tests and the persistence
 * fuzzer.  The app uses seq_apply_event_state() with its own audio-owned
 * state. */
void seq_apply_event(seq_t *s, engine_t *e, const seq_event_t *ev)
{
    static seq_out_state_t state;
    static const seq_t *last_s;

    if (s != last_s) {
        seq_out_state_init(&state);
        last_s = s;
    }
    seq_apply_event_state(e, ev, &state);
}
