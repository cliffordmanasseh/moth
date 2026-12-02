#include "rt/metro_sched.h"

void metro_countin_reset(metro_countin_t *c)
{
    if (!c) return;
    c->remaining = 0u;
    c->beats_per_bar = 4u;
    c->active = 0u;
}

int metro_countin_active(const metro_countin_t *c)
{
    return c && c->active != 0u;
}

uint32_t metro_countin_start(metro_countin_t *c, uint8_t bars, uint8_t ts_num,
                             int *accent)
{
    uint32_t beats;

    if (accent) *accent = 0;
    if (!c) return 0u;
    if (bars > 2u) bars = 2u;
    if (ts_num == 0u) ts_num = 4u;
    beats = (uint32_t)bars * (uint32_t)ts_num;
    c->beats_per_bar = ts_num;
    c->active = beats > 0u ? 1u : 0u;
    /* The caller clicks once immediately; this is what is left after it. */
    c->remaining = beats > 0u ? beats - 1u : 0u;
    /* The first click lands on a bar start, so it is the accented one. */
    if (accent && beats > 0u)
        *accent = ((beats % (uint32_t)ts_num) == 0u) ? 1 : 0;
    return beats;
}

int metro_countin_tick(metro_countin_t *c, int *accent)
{
    if (accent) *accent = 0;
    if (!c || !c->active) return -1;
    if (c->remaining == 0u) {
        /* Every count-in beat has clicked; the transport starts now, one
         * beat after the last click. */
        c->active = 0u;
        return 0;
    }
    c->remaining--;
    if (accent)
        *accent = (((c->remaining + 1u) % c->beats_per_bar) == 0u) ? 1 : 0;
    return 1;
}

void metro_play_init(metro_play_t *p)
{
    if (!p) return;
    p->last_beat = 0u;
    p->was_playing = 0u;
}

int metro_play_beat(metro_play_t *p, int enabled, int playing, uint32_t beat,
                    uint32_t beats_per_bar, int *accent)
{
    int start_edge, click;

    if (accent) *accent = 0;
    if (!p) return 0;
    if (beats_per_bar == 0u) beats_per_bar = 4u;
    start_edge = playing && !p->was_playing;
    p->was_playing = playing ? 1u : 0u;
    if (!enabled || !playing) {
        p->last_beat = beat;
        return 0;
    }
    click = start_edge || (beat != p->last_beat);
    p->last_beat = beat;
    if (!click) return 0;
    if (accent) *accent = ((beat % beats_per_bar) == 0u) ? 1 : 0;
    return 1;
}
