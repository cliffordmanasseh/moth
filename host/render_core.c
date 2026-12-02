#include "render_core.h"

#include <stddef.h>

static uint32_t s_lane[ENGINE_MAX_TRACKS][8];   /* lane voice handles */

static void apply_event(engine_t *e, const script_event_t *ev)
{
    switch (ev->type) {
    case SCRIPT_NOTE_ON:
        (void)engine_note_on(e, ev->track, ev->note, ev->velocity);
        break;
    case SCRIPT_NOTE_OFF:
        engine_note_off(e, ev->track, ev->note);
        break;
    case SCRIPT_PARAM:
        engine_param(e, ev->track, ev->id, ev->value);
        break;
    case SCRIPT_ENGINE:
        engine_set_type(e, ev->track, (int)ev->value);
        break;
    case SCRIPT_VOLUME:
        engine_set_volume(e, ev->track, ev->value);
        break;
    case SCRIPT_PAN:
        engine_set_pan(e, ev->track, ev->value);
        break;
    case SCRIPT_LANE_ON:
        s_lane[ev->track][ev->id & 7] =
            engine_note_on_lane_cents(e, ev->track, ev->note, ev->velocity,
                                      0, 0);
        break;
    case SCRIPT_LANE_GLIDE:
        (void)engine_voice_retarget(e, s_lane[ev->track][ev->id & 7],
                                    ev->note, 0, (uint16_t)ev->value, 0);
        break;
    case SCRIPT_LANE_OFF:
        engine_voice_release(e, s_lane[ev->track][ev->id & 7]);
        s_lane[ev->track][ev->id & 7] = 0;
        break;
    case SCRIPT_FILTER:
        engine_filter_param(e, ev->track, ev->id, ev->value);
        break;
    case SCRIPT_POLY:
        engine_set_polyphony(e, ev->track, (int)ev->value);
        break;
    default:
        break;
    }
}

void render_script(engine_t *e, const script_t *s, float *left, float *right,
                   size_t frames, int raw)
{
    size_t pos = 0;
    int ev = 0;
    float rate;

    if (!e || !s || !left || !right) return;
    rate = s->cfg.sample_rate;

    while (pos < frames) {
        size_t block = frames - pos;
        if (block > ENGINE_BLOCK_FRAMES) block = ENGINE_BLOCK_FRAMES;

        while (ev < s->event_count &&
               script_event_sample(&s->events[ev], rate) <= pos) {
            apply_event(e, &s->events[ev]);
            ev++;
        }

        if (raw) {
            engine_render_raw(e, left + pos, right + pos, block);
        } else {
            engine_render(e, left + pos, right + pos, block);
        }
        pos += block;
    }
}
