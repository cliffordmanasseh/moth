#include "seq.h"
#include "rt/tempo.h"

#include <string.h>

#if defined(__GNUC__) && !defined(__clang__)
#define SEQ_COLD __attribute__((optimize("Os")))
#else
#define SEQ_COLD
#endif

/* ------------------------------------------------------------------ init --- */

SEQ_COLD void seq_config_defaults(seq_config_t *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof *cfg);
    cfg->sample_rate = 44100.0f;
    cfg->bpm = 120.0f;
    cfg->seed = 1;
    cfg->track_count = SEQ_MAX_TRACKS;
    seq_scale_init(&cfg->scale, 0, 0);
}

SEQ_COLD int seq_init(seq_t *s, const seq_config_t *cfg)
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
    s->mod_bar = 0xFFFFFFFFu;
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

SEQ_COLD void seq_stop(seq_t *s)
{
    int i;

    if (!s) return;
    s->running = 0;
    for (i = 0; i < s->ntracks; i++) seq_track_notes_off(s, i);
}

SEQ_COLD void seq_panic(seq_t *s)
{
    int i;

    if (!s) return;
    for (i = 0; i < s->ntracks; i++) seq_track_notes_off(s, i);
}

SEQ_COLD void seq_set_tempo(seq_t *s, float bpm)
{
    if (!s) return;
    bpm = moth_tempo_clamp(bpm);
    s->bpm_milli = (uint32_t)(bpm * 1000.0f + 0.5f);
    /* 96 / 60000 = 2 / 1250 (exact): keeps tick_den + tick_num in uint32_t
     * so seq_process_block() uses hardware 32-bit udiv instead of __aeabi_uldivmod. */
    s->tick_num = 2ull * (uint64_t)s->bpm_milli;
    s->tick_den = 1250ull * (uint64_t)(uint32_t)(s->sample_rate + 0.5f);
    mod_set_bpm(bpm);            /* SYNC LFOs follow the transport tempo */
}

SEQ_COLD void seq_set_mute(seq_t *s, int track, int mute)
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
    {
        uint32_t tn = (uint32_t)s->tick_num;
        uint32_t td = (uint32_t)s->tick_den;

        while (frame < end) {
            uint64_t rem = end - frame;
            uint32_t need = td - (uint32_t)frac;
            uint32_t ft;

            if (rem * (uint64_t)tn < (uint64_t)need) {
                frac += rem * (uint64_t)tn;
                frame = end;
                break;
            }
            ft = (need + tn - 1u) / tn;
            if (frame + (uint64_t)ft > end) {
                frac += (end - frame) * (uint64_t)tn;
                frame = end;
                break;
            }
            frame += (uint64_t)ft;
            frac += (uint64_t)ft * (uint64_t)tn;
            frac -= (uint64_t)td;
            tick++;
        }
    }
    s->frame = frame;
    s->frac = frac;
    s->tick = tick;
}

/* Exact floor(num / den) for 32-bit den > 0 without pulling __aeabi_uldivmod. */
SEQ_COLD static uint64_t div_u64_u32(uint64_t num, uint32_t den)
{
    uint64_t q = 0, rem = 0;
    int i;

    for (i = 63; i >= 0; i--) {
        rem = (rem << 1) | ((num >> i) & 1ull);
        if (rem >= (uint64_t)den) {
            rem -= (uint64_t)den;
            q |= (1ull << i);
        }
    }
    return q;
}

SEQ_COLD void seq_locate(seq_t *s, uint32_t tick)
{
    if (!s) return;
    s->tick = tick;
    s->frac = 0;
    s->frame = (s->tick_num > 0ull)
        ? div_u64_u32((uint64_t)tick * s->tick_den, (uint32_t)s->tick_num)
        : 0ull;
    s->ctrl_count = 0;
    s->mod_bar = (tick == 0u) ? 0xFFFFFFFFu : (tick / 384u);
    mod_reset_runtime();
}
