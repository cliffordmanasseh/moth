/* STEP/GEN lane playback.  See step_play.h for the contract.
 *
 * Plain C11, no libplay: the same file builds for the board and for the host
 * tests.  The lane clock is the sequencer clock's 96 PPQN tick; this module
 * does not run its own timer.
 */

#include "step_play.h"

#include <string.h>

#include "model/session.h"
#include "seq/gen_unified.h"
#include "seq/lane.h"
#include "seq/rng.h"
#include "seq/seq.h"
#include "seq/stepseq.h"

#define STEP_PLAY_SDRAM __attribute__((section(".project_bss"), aligned(16)))
#define STEP_PLAY_RESCAN_BLOCKS 512u   /* safety rescan while playing */
#define STEP_PLAY_MAX_JUMP 4096u       /* ticks accepted in one block */

static step_play_t s_play STEP_PLAY_SDRAM;

step_play_t *step_play_global(void)
{
    return &s_play;
}

void step_play_init(step_play_t *sp)
{
    if (!sp) return;
    memset(sp, 0, sizeof *sp);
    sp->emit_la = NULL;
    sp->emit_block = 0;
}

/* ------------------------------------------------------------------ grid --- */

static const seq_lane_pattern_t *active_lanes(const proj_project_t *p,
                                              int track)
{
    int active;

    if (!p || track < 0 || track >= STEP_PLAY_TRACKS) return NULL;
    active = (int)p->track[track].active;
    if (active < 0 || active >= PROJ_PATTERNS) active = 0;
    return &p->track[track].pattern[active].lanes;
}

/* First ON cell in the pattern, early-exits, so an empty grid is the only
 * full scan (8 x N).  Called on edits, pattern changes and one safety scan,
 * never for every track on every block. */
static int lanes_have_on(const seq_lane_pattern_t *pat)
{
    int lane, step, n;

    if (!pat) return 0;
    n = (int)pat->steps;
    if (n < 1) n = 1;
    if (n > SEQ_LANE_MAX_STEPS) n = SEQ_LANE_MAX_STEPS;
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        for (step = 0; step < n; step++) {
            const seq_lane_step_t *c = seq_lane_cell_const(pat, lane, step);

            if (c && (c->flags & SEQ_LANE_FLAG_ON)) return 1;
        }
    }
    return 0;
}

/* The core's R-NOTE set is an absolute semitone mask; the project scale mask
 * is relative to its root, so rotate it once per block. */
static uint16_t rotated_scale(const seq_t *s)
{
    uint16_t mask = s ? s->scale.mask : 0u;
    uint32_t m, r, out;

    if (!mask) return 0x0AB5u;      /* C major, the core's default */
    r = s->scale.root;
    if (r >= 12u) r %= 12u;
    m = (uint32_t)(mask & 0x0FFFu);
    out = ((m << r) | (m >> (12u - r))) & 0x0FFFu;
    return out ? (uint16_t)out : mask;
}

/* Convert a global transport tick to a track's clip-relative tick so launched
 * clips, song pattern transitions, and mid-clip unmutes align to
 * (tick - clip_start) instead of the global clock. */
static uint32_t clip_rel_tick(const proj_project_t *proj, int track,
                              uint32_t tick)
{
    const ses_t *ses = proj_get_session();

    if (ses && ses->live.attached && ses->live.p == proj &&
        track >= 0 && track < SES_TRACKS) {
        uint32_t origin = ses->tr.clip_start[track];

        if (origin <= tick) return tick - origin;
    }
    return tick;
}

/* --------------------------------------------------------------- emit ----- */

static void lane_emit(void *user, const seq_event_t *ev)
{
    step_play_t *sp = user;

    if (!sp || !sp->emit_la || !ev) return;
    (void)seq_la_push_event(sp->emit_la, sp->emit_block, ev);
}

/* ---------------------------------------------------------------- bind ---- */

/* (Re)bind a track to its active pattern.  A pattern switch releases the old
 * lanes first, then starts the new grid at `tick`.  N/zoom/playhead changes
 * are read live by the core; only the pattern pointer, seed and scale need
 * a rebind. */
static void bind_track(step_play_t *sp, seq_la_t *la,
                       const proj_project_t *proj, int track, uint32_t tick,
                       int transport, uint16_t proj_scale)
{
    const seq_lane_pattern_t *pat = active_lanes(proj, track);
    /* R-NOTE picks from the project scale, or any semitone on a CHROM
     * track. */
    uint16_t mask = (proj && track >= 0 && track < PROJ_TRACKS &&
                     proj->track[track].ugen.scale == SEQ_UGEN_SCALE_CHROMATIC)
        ? 0x0FFFu : proj_scale;

    if (!sp || !la || !pat) return;
    seq_stepseq_set_bpm_milli(&sp->ss[track], la->seq.bpm_milli);
    if (sp->bound[track] && sp->pat[track] == pat) {
        if (sp->scale_mask[track] != mask) {
            sp->ss[track].scale_mask = mask ? mask : 0x0AB5u;
            sp->scale_mask[track] = mask;
        }
        if (sp->seed[track] != pat->seed) {
            sp->ss[track].seed = pat->seed;
            sp->ss[track].rng_key =
                seq_rng_key(pat->seed, sp->ss[track].track, 0u, 0u);
            sp->seed[track] = pat->seed;
        }
        return;
    }
    if (sp->running[track]) {
        seq_stepseq_stop(&sp->ss[track], lane_emit, sp);
        sp->running[track] = 0;
    }
    {
        seq_stepseq_cfg_t cfg;

        seq_stepseq_cfg_defaults(&cfg);
        cfg.track = (uint8_t)track;
        cfg.scale_mask = mask;
        cfg.seed = pat->seed;
        seq_stepseq_bind(&sp->ss[track], pat, &cfg);
        seq_stepseq_set_bpm_milli(&sp->ss[track], la->seq.bpm_milli);
    }
    sp->pat[track] = pat;
    sp->seed[track] = pat->seed;
    sp->scale_mask[track] = mask;
    sp->bound[track] = 1;
    sp->last_tick[track] = tick;
    if (transport && sp->has_lane[track] &&
        !la->seq.track[track].cfg.mute) {
        seq_stepseq_start(&sp->ss[track], clip_rel_tick(proj, track, tick),
                          lane_emit, sp);
        sp->running[track] = 1;
    }
}

/* ------------------------------------------------------------------ API --- */

void step_play_start(step_play_t *sp, seq_la_t *la, proj_project_t *proj,
                     uint32_t block)
{
    uint32_t tick;
    uint16_t proj_scale;
    int t;

    if (!sp || !la) return;
    /* Use the control-owned sequencer clock directly: reading tick_at_block
     * for the live audio block races with audio DMA ISR preemption and with
     * pre-reset snapshots, skipping step 0 whenever the block tick > 0. */
    tick = la->seq.tick;
    proj_scale = rotated_scale(&la->seq);
    sp->emit_la = la;
    sp->emit_block = block;
    sp->transport = 1;
    sp->armed = 1;
    for (t = 0; t < STEP_PLAY_TRACKS; t++) {
        sp->has_lane[t] = (uint8_t)lanes_have_on(active_lanes(proj, t));
        sp->check[t] = 0;
        bind_track(sp, la, proj, t, tick, 1, proj_scale);
        /* bind_track() returns early when already bound to the active pattern
         * (e.g. after boot idle scan or STOP -> PLAY); start the lane clock
         * here at tick 0 so step 0 is never skipped. */
        if (!sp->running[t] && sp->has_lane[t] &&
            !la->seq.track[t].cfg.mute) {
            seq_stepseq_start(&sp->ss[t], clip_rel_tick(proj, t, tick),
                              lane_emit, sp);
            sp->running[t] = 1;
        }
        sp->last_tick[t] = tick;
    }
}

void step_play_stop(step_play_t *sp, seq_la_t *la, uint32_t block)
{
    int t;

    if (!sp || !la) return;
    sp->emit_la = la;
    sp->emit_block = block;
    sp->transport = 0;
    sp->armed = 0;
    for (t = 0; t < STEP_PLAY_TRACKS; t++) {
        if (!sp->running[t]) continue;
        seq_stepseq_stop(&sp->ss[t], lane_emit, sp);
        sp->running[t] = 0;
    }
}

void step_play_touch(step_play_t *sp, int track)
{
    if (!sp || track < 0 || track >= STEP_PLAY_TRACKS) return;
    sp->check[track] = 1;
}

int step_play_scan_track(step_play_t *sp, const proj_project_t *proj,
                         int track)
{
    if (!sp || track < 0 || track >= STEP_PLAY_TRACKS) return 0;
    sp->has_lane[track] =
        (uint8_t)lanes_have_on(active_lanes(proj, track));
    sp->check[track] = 0;
    return sp->has_lane[track] != 0;
}

int step_play_has_lane(const step_play_t *sp, int track)
{
    if (!sp || track < 0 || track >= STEP_PLAY_TRACKS) return 0;
    return sp->has_lane[track] != 0;
}

int step_play_track_step(const step_play_t *sp, int track)
{
    if (!sp || track < 0 || track >= STEP_PLAY_TRACKS) return -1;
    if (!sp->running[track]) return -1;
    return seq_stepseq_step(&sp->ss[track]);
}

void step_play_run(step_play_t *sp, seq_la_t *la, proj_project_t *proj,
                   uint32_t block, uint32_t tick)
{
    uint16_t proj_scale;
    int rescan_trk = -1;
    int t;

    if (!sp || !la) return;
    proj_scale = rotated_scale(&la->seq);
    sp->emit_la = la;
    sp->emit_block = block;
    sp->transport = (la->seq.running && sp->armed) ? 1u : 0u;
    if (sp->transport && ((++sp->rescan & 63u) == 0u))
        rescan_trk = (int)((sp->rescan >> 6) & 15u);

    for (t = 0; t < STEP_PLAY_TRACKS; t++) {
        const seq_lane_pattern_t *pat = active_lanes(proj, t);
        int pat_changed;

        if (!pat) continue;
        pat_changed = (sp->pat[t] != pat);
        if (pat_changed) sp->check[t] = 1;
        if (!sp->transport && !sp->running[t] && !sp->check[t]) {
            sp->last_tick[t] = tick;
            continue;
        }
        if (sp->check[t] || t == rescan_trk) {
            sp->check[t] = 0;
            sp->has_lane[t] = (uint8_t)lanes_have_on(pat);
        }
        if (!sp->has_lane[t] && !sp->running[t] && !pat_changed) {
            sp->last_tick[t] = tick;
            continue;
        }
        /* Bind first: the pattern pointer can change on a clip launch. */
        bind_track(sp, la, proj, t, tick, sp->transport && sp->has_lane[t],
                   proj_scale);

        if (!sp->transport) {
            if (sp->running[t]) {
                seq_stepseq_stop(&sp->ss[t], lane_emit, sp);
                sp->running[t] = 0;
            }
            sp->last_tick[t] = tick;
            continue;
        }
        if (!sp->has_lane[t] || la->seq.track[t].cfg.mute) {
            if (sp->running[t]) {
                seq_stepseq_stop(&sp->ss[t], lane_emit, sp);
                sp->running[t] = 0;
            }
            sp->last_tick[t] = tick;
            continue;
        }
        if (!sp->running[t]) {
            seq_stepseq_start(&sp->ss[t], clip_rel_tick(proj, t, tick),
                              lane_emit, sp);
            sp->running[t] = 1;
            sp->last_tick[t] = tick;
        }
        {
            /* seq_stepseq_advance() processes the half-open interval
             * [ss->tick, ss->tick + d); advancing to tick + 1 fires events
             * due at `tick` on the first block at `tick` (0-tick lag). */
            int32_t d = (int32_t)((tick + 1u) - sp->last_tick[t]);

            if (d <= 0) continue;
            if (d > (int32_t)STEP_PLAY_MAX_JUMP) d = (int32_t)STEP_PLAY_MAX_JUMP;
            seq_stepseq_advance(&sp->ss[t], (uint32_t)d, lane_emit, sp);
            sp->last_tick[t] += (uint32_t)d;
        }
    }
}
