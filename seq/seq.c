#include "seq.h"
#include "rt/tempo.h"

#include <string.h>

/* ------------------------------------------------------------------ init --- */

void seq_config_defaults(seq_config_t *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof *cfg);
    cfg->sample_rate = 44100.0f;
    cfg->bpm = 120.0f;
    cfg->seed = 1;
    cfg->track_count = SEQ_MAX_TRACKS;
    seq_scale_init(&cfg->scale, 0, 0);
}

int seq_init(seq_t *s, const seq_config_t *cfg)
{
    if (!s || !cfg) return -1;
    memset(s, 0, sizeof *s);
    s->sample_rate = cfg->sample_rate > 0.0f ? cfg->sample_rate : 44100.0f;
    s->seed = cfg->seed;
    s->ntracks = cfg->track_count < 1 ? 1
               : (cfg->track_count > SEQ_MAX_TRACKS ? SEQ_MAX_TRACKS
                                                    : cfg->track_count);
    s->scale = cfg->scale;
    if (s->scale.nnotes == 0) seq_scale_init(&s->scale, 0, 0);
    mod_init(s->sample_rate, s->seed);
    s->running = 1;
    seq_set_tempo(s, cfg->bpm);
    return 0;
}

/* ------------------------------------------------------- control events --- */

void seq_track_notes_off(seq_t *s, int track)
{
    seq_event_t *ev;

    if (!s || track < 0 || track >= s->ntracks) return;
    if (s->ctrl_count >= (uint16_t)(sizeof s->ctrl / sizeof s->ctrl[0])) {
        s->dropped++;
        return;
    }
    ev = &s->ctrl[s->ctrl_count++];
    memset(ev, 0, sizeof *ev);
    ev->track = (uint8_t)track;
    ev->flags = SEQ_EVF_OFF | SEQ_EVF_ALL_OFF;
}

/* ------------------------------------------------------------- transport --- */

void seq_start(seq_t *s)
{
    if (!s) return;
    s->running = 1;
}

void seq_stop(seq_t *s)
{
    int i;

    if (!s) return;
    s->running = 0;
    for (i = 0; i < s->ntracks; i++) seq_track_notes_off(s, i);
}

void seq_panic(seq_t *s)
{
    int i;

    if (!s) return;
    for (i = 0; i < s->ntracks; i++) seq_track_notes_off(s, i);
}

void seq_set_tempo(seq_t *s, float bpm)
{
    if (!s) return;
    bpm = moth_tempo_clamp(bpm);
    s->bpm_milli = (uint32_t)(bpm * 1000.0f + 0.5f);
    s->tick_num = 96ull * (uint64_t)s->bpm_milli;
    s->tick_den = 60000ull * (uint64_t)(uint32_t)(s->sample_rate + 0.5f);
    mod_set_bpm(bpm);            /* SYNC LFOs follow the transport tempo */
}

void seq_set_mute(seq_t *s, int track, int mute)
{
    if (!s || track < 0 || track >= s->ntracks) return;
    s->track[track].cfg.mute = mute ? 1u : 0u;
    if (mute) seq_track_notes_off(s, track);
}

/* ----------------------------------------------------------------- clock --- */

void seq_process_block(seq_t *s, uint32_t frames, seq_emit_fn emit, void *user)
{
    uint64_t end, frame, frac;
    uint32_t tick;
    uint16_t i;

    if (!s) return;
    {
        uint32_t bar = s->tick / 384u;

        if (bar != s->mod_bar) {
            s->mod_bar = bar;
            mod_bar();
        }
    }
    for (i = 0; i < s->ctrl_count; i++)
        if (emit) emit(user, &s->ctrl[i]);
    s->ctrl_count = 0;

    end = s->frame + frames;
    if (!s->running) {
        s->frame = end;
        s->frac = 0;
        return;
    }
    frame = s->frame;
    frac = s->frac;
    tick = s->tick;
    while (frame < end) {
        uint64_t rem = end - frame;
        uint64_t need = s->tick_den - frac;
        uint64_t ft;

        if (rem * s->tick_num < need) {
            frac += rem * s->tick_num;
            frame = end;
            break;
        }
        ft = (need + s->tick_num - 1) / s->tick_num;
        if (frame + ft > end) {
            frac += (end - frame) * s->tick_num;
            frame = end;
            break;
        }
        frame += ft;
        frac += ft * s->tick_num;
        frac -= s->tick_den;
        tick++;
    }
    s->frame = frame;
    s->frac = frac;
    s->tick = tick;
}

void seq_locate(seq_t *s, uint32_t tick)
{
    int running;

    if (!s) return;
    running = s->running;
    s->running = 1;
    s->tick = 0;
    s->frame = 0;
    s->frac = 0;
    s->ctrl_count = 0;
    mod_reset_runtime();
    while (s->tick < tick) seq_process_block(s, 32, NULL, NULL);
    s->running = running;
}
