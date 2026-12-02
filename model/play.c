#include "model/play.h"

#include <stdatomic.h>
#include <string.h>

static uint32_t play_rng(uint32_t *s)
{
    uint32_t x = *s;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x ? x : 0x9E3779B9u;
    return *s;
}

static uint32_t quantum_ticks(const proj_project_t *p)
{
    switch (p->launch) {
    case PROJ_LAUNCH_BEAT: return PROJ_PPQN;
    case PROJ_LAUNCH_PATTERN: return 0;     /* each track's pattern end */
    default: return PROJ_BAR_TICKS;
    }
}

static uint32_t track_len(const play_t *pl, int t)
{
    uint32_t len = pl->p->track[t].pattern[pl->track[t].active].length;

    return len ? len : PROJ_BAR_TICKS;
}

static void track_switched(play_t *pl, int t, int pattern)
{
    play_track_t *tr = &pl->track[t];

    int changed;

    if (pattern < 0 || pattern >= PROJ_PATTERNS) return;
    changed = pl->p->track[t].active != (uint8_t)pattern;
    pl->p->track[t].active = (uint8_t)pattern;
    tr->active = (uint8_t)pattern;
    tr->queued = 0xFF;
    tr->follow_count = 0;
    tr->last_cycle = pl->tick / track_len(pl, t);
    if (changed) {
        /* Publish the new pattern before the revision the audio waits on. */
        atomic_signal_fence(memory_order_release);
        proj_autom_rev++;
    }
}

static void apply_queued(play_t *pl, int all)
{
    proj_project_t *p = pl->p;
    int t;

    (void)p;
    for (t = 0; t < PROJ_TRACKS; t++) {
        if (pl->track[t].queued != 0xFF && all)
            track_switched(pl, t, pl->track[t].queued);
    }
}

static void follow_action(play_t *pl, int t)
{
    proj_project_t *p = pl->p;
    play_track_t *tr = &pl->track[t];
    proj_pattern_t *pat = &p->track[t].pattern[tr->active];
    int next = tr->active;
    uint32_t roll;

    tr->follow_count++;
    if (pat->follow == PROJ_FOLLOW_STAY || pat->follow_n == 0 ||
        tr->follow_count < pat->follow_n)
        return;
    tr->follow_count = 0;
    roll = play_rng(&pl->rng) % 100u;
    if (roll >= pat->follow_chance && pat->follow_chance < 100u)
        return;
    switch (pat->follow) {
    case PROJ_FOLLOW_NEXT:
        next = (tr->active + 1) % PROJ_PATTERNS;
        break;
    case PROJ_FOLLOW_PREV:
        next = (tr->active + PROJ_PATTERNS - 1) % PROJ_PATTERNS;
        break;
    case PROJ_FOLLOW_RANDOM:
        next = (int)(play_rng(&pl->rng) % PROJ_PATTERNS);
        break;
    case PROJ_FOLLOW_FIRST:
        next = 0;
        break;
    default:
        return;
    }
    track_switched(pl, t, next);
}

void play_advance(play_t *pl, uint32_t tick)
{
    proj_project_t *p;
    uint32_t q;
    int t, force, quantum, bar_tick;

    if (!pl || !pl->p) return;
    p = pl->p;
    pl->tick = tick;
    if (!pl->running) {
        pl->last_tick = tick;
        return;
    }

    force = !pl->started;
    pl->started = 1;
    q = quantum_ticks(p);
    quantum = force || (q != 0 && (tick / q) != (pl->last_tick / q));
    bar_tick = !force &&
               (tick / PROJ_BAR_TICKS) != (pl->last_tick / PROJ_BAR_TICKS);

    (void)bar_tick;
    if (q == 0) {
        /* Pattern-end launch: each track switches when its own pattern
         * wraps. */
        for (t = 0; t < PROJ_TRACKS; t++) {
            play_track_t *tr = &pl->track[t];
            uint32_t len = track_len(pl, t);
            uint32_t cycle = tick / len;

            if (cycle != tr->last_cycle) {
                tr->last_cycle = cycle;
                if (tr->queued != 0xFF) {
                    track_switched(pl, t, tr->queued);
                } else {
                    follow_action(pl, t);
                }
            }
        }
    } else if (quantum) {
        apply_queued(pl, 1);
    }

    for (t = 0; t < PROJ_TRACKS; t++) {
        play_track_t *tr = &pl->track[t];
        uint32_t len = track_len(pl, t);
        uint32_t cycle = tick / len;

        if (cycle != tr->last_cycle) {
            tr->last_cycle = cycle;
            if (tr->queued == 0xFF && q != 0) follow_action(pl, t);
        }
    }
    pl->last_tick = tick;
}

void play_init(play_t *pl, proj_project_t *p)
{
    int t;

    if (!pl) return;
    memset(pl, 0, sizeof *pl);
    pl->p = p;
    pl->rng = 0x12345678u;
    for (t = 0; t < PROJ_TRACKS; t++) {
        pl->track[t].active = p ? p->track[t].active : 0;
        pl->track[t].queued = 0xFF;
    }
}

void play_set_project(play_t *pl, proj_project_t *p)
{
    int t;

    if (!pl) return;
    pl->p = p;
    for (t = 0; t < PROJ_TRACKS; t++) {
        pl->track[t].active = p ? p->track[t].active : 0;
        pl->track[t].queued = 0xFF;
        pl->track[t].follow_count = 0;
        pl->track[t].last_cycle = 0;
    }
}

void play_set_running(play_t *pl, int running)
{
    if (!pl) return;
    pl->running = running ? 1 : 0;
    if (!pl->running) pl->started = 0;
}

int play_queue_pattern(play_t *pl, int track, int pattern)
{
    if (!pl || track < 0 || track >= PROJ_TRACKS) return -1;
    if (pattern >= PROJ_PATTERNS) return -1;
    pl->track[track].queued = (uint8_t)(pattern < 0 ? 0xFF : pattern);
    return 0;
}

int play_launch_now(play_t *pl, int track, int pattern)
{
    if (!pl || !pl->p) return -1;
    if (track < 0 || track >= PROJ_TRACKS) return -1;
    if (pattern < 0 || pattern >= PROJ_PATTERNS) return -1;
    track_switched(pl, track, pattern);
    return 0;
}


