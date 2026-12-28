#ifndef MODEL_BOUNDARY_H
#define MODEL_BOUNDARY_H

/* Quantized boundary engine of the session/arranger model.
 *
 * The master transport clock is the sequencer's 96 PPQN tick.  At every bar
 * boundary and every pattern boundary the engine evaluates pending work in
 * the spec's strict priority order:
 *
 *   1. queued clip swaps        (queued_clips[16]; INST / 1 BAR / PAT)
 *   2. armed A<->B deck handoff (arm_swap == ARMED; BAR / PAT / NOW)
 *   3. queued pattern jump      (queued_pat; 1B / 2B / 4B / PAT END)
 *   4. song timeline advance    (slot_rep_done >= reps on the pattern wrap;
 *                                INF never advances; Loop Start..Loop End
 *                                when Play Mode == LOOP, else stop at the end)
 *
 * INST/NOW quanta are applied by the command that carries them; they never
 * sit in a queue.  When a bar boundary and a pattern boundary fall on the
 * same tick the bar actions (1 BAR clip swaps, BAR handoff) run first, then
 * the pattern actions (PAT clip swaps, PAT handoff, pattern jump, timeline).
 *
 * Clip end behaviour: a clip shorter than its pattern wraps modulo its own
 * length when end_mode == LOOP and rests (SES_TRK_STOPPED) until the next
 * pattern boundary when end_mode == STOP.  A track's clip timeline starts
 * at the tick the clip was launched (pattern activation or a live swap), so
 * phase = (tick - clip_start) % clip_len.
 *
 * Deck handoff: the active deck flips, playback re-enters the standby song
 * at `cue_slot`, Tempo Sync LOCK keeps the master BPM and SONG ramps to the
 * incoming song's BPM linearly over one bar; Tail Mode RING leaves the
 * master reverb/delay buffers alone, CUT calls the 5 ms fade-and-flush hook
 * (fx/fx_tail.h); ARM resets to IDLE.  A clip patch-state change on the
 * boundary asks for the same 5 ms crossfade, with no audio-thread
 * allocation.
 *
 * Everything here runs in the sequencer/control context.  No allocation, no
 * I/O, no locks: the UI only reads ses_view_snapshot().
 */

#include <stdint.h>

#include "model/session.h"

#define SES_XFADE_FRAMES 220u   /* 5 ms at 44.1 kHz */

/* Events raised since the last tick read; the app consumes them to drive
 * fx (CUT/RING), the patch crossfade and its own diagnostics. */
#define SES_EV_CLIP_SWAP    0x0001u
#define SES_EV_CLIP_STOP    0x0002u
#define SES_EV_DECK_SWAP    0x0004u
#define SES_EV_TAIL_CUT     0x0008u
#define SES_EV_TAIL_RING    0x0010u
#define SES_EV_PAT_JUMP     0x0020u
#define SES_EV_SLOT         0x0040u
#define SES_EV_SONG_END     0x0080u
#define SES_EV_CAPTURE      0x0100u
#define SES_EV_PATCH_XFADE  0x0200u

/* ses_transport_t is declared in model/session.h so the engine owns it. */

typedef struct {
    /* A track's live clip changed at a boundary. */
    void (*bind)(void *user, int track, int clip);
    /* Tail Mode CUT: fade and flush master delay/reverb over `frames`. */
    void (*tail_cut)(void *user, uint32_t frames);
    /* A clip patch-state change: crossfade `mask` tracks over `frames`. */
    void (*patch_xfade)(void *user, uint32_t frames, uint16_t mask);
} ses_hooks_t;

void ses_set_hooks(ses_t *s, const ses_hooks_t *hooks, void *user);
void ses_get_hooks(const ses_t *s, const ses_hooks_t **hooks, void **user);
void ses_hooks_reset(ses_t *s);

/* Transport.  Start (re-)enters at the current slot, or loop_start; stop
 * freezes the state but keeps the queues; locate realigns boundaries after
 * a song-position jump (MIDI SPP / CONTINUE). */
int ses_transport_start(ses_t *s, uint32_t tick);
void ses_transport_stop(ses_t *s, uint32_t tick);
void ses_transport_locate(ses_t *s, uint32_t tick);

/* The one per-tick call from the control context (master 96 PPQN clock).
 * Applies every due bar/pattern boundary in order. */
void ses_transport_tick(ses_t *s, uint32_t tick);

/* Read and clear the events raised since the previous call. */
uint32_t ses_take_events(ses_t *s);

/* Current master BPM (the ramp is advanced by ses_transport_tick). */
float ses_bpm(const ses_t *s);

/* ---- command sink (sequencer domain) ----------------------------------- */
/* Every entry point validates its arguments and returns SES_* status.  A
 * queued action is quantised; `now` (or an INST quantum) applies it at the
 * current tick.  Editing is locked to the active bank. */

int ses_cmd_clip_launch(ses_t *s, int track, int clip, int now);
int ses_cmd_clip_stop(ses_t *s, int track, int now);
int ses_cmd_clip_delete(ses_t *s, int track, int clip);
/* Duplicate a clip into an empty destination slot (clip data, end mode,
 * patch snapshot and automation).  SES_POOL_FULL when the page pool has no
 * room; the destination is left empty. */
int ses_cmd_clip_duplicate(ses_t *s, int src_track, int src_clip,
                           int dst_track, int dst_clip);
/* Create a blank clip (16 steps at 1/16, LOOP, no notes) in an empty slot
 * and launch it like ses_cmd_clip_launch, so STEP edits go into it.
 * SES_ERR_STATE when the slot is used, SES_POOL_FULL when the page pool has
 * no room (nothing changes). */
int ses_cmd_clip_new(ses_t *s, int track, int clip, int now);
/* Give `track` a clip a generator can write into and PLAY will play.
 * Playing: the playing clip; with none, a blank clip in the first empty
 * column, launched at once and added to the current pattern where that has
 * no clip on the track.  Stopped: the start pattern's clip on the track
 * (launched if it is not live yet); with none, a new clip as above, added
 * to the start pattern.  When it launches or creates a clip it asks the UI
 * to fill the generator into it (ses_live_take_refill).  Returns 0 (nothing
 * to do), 1 (created), 2 (launched the start pattern's clip),
 * SES_ERR_FULL (no empty column) or SES_POOL_FULL. */
int ses_cmd_clip_ensure(ses_t *s, int track);
int ses_cmd_clip_end_mode(ses_t *s, int track, int clip, int end_mode);
int ses_cmd_clip_zoom(ses_t *s, int track, int clip, int zoom);
int ses_cmd_clip_steps(ses_t *s, int track, int clip, int steps);
int ses_cmd_capture(ses_t *s, int dst_pattern);
int ses_cmd_pattern_queue(ses_t *s, int pat, int now);
int ses_cmd_pattern_delete(ses_t *s, int pat);
/* Duplicate a pattern's pointer table into an empty destination slot. */
int ses_cmd_pattern_duplicate(ses_t *s, int src_pat, int dst_pat);
int ses_cmd_pattern_len_mode(ses_t *s, int len_mode, int anchor_trk);
int ses_cmd_pattern_anchor(ses_t *s, int track);    /* Set Anchor shortcut */
int ses_cmd_slot_stamp(ses_t *s, int slot, int pat, int reps);
int ses_cmd_slot_clear(ses_t *s, int slot);
int ses_cmd_loop_range(ses_t *s, int start, int end);
int ses_cmd_play_mode(ses_t *s, int mode);
int ses_cmd_cue_slot(ses_t *s, int slot);
int ses_cmd_swap_quant(ses_t *s, int quant);
int ses_cmd_pat_quant(ses_t *s, int quant);
int ses_cmd_tail_mode(ses_t *s, int mode);
int ses_cmd_tempo_sync(ses_t *s, int mode);
int ses_cmd_arm(ses_t *s, int deck);        /* deck 0/1; -1 disarms        */
int ses_deck_handoff_now(ses_t *s, uint32_t at);
/* 1 if a pattern end of the running song lies in (prev, cur], 0 if not,
 * -1 if the song transport has no live pattern (caller falls back to BAR).
 * A backward jump (cur < prev: LOCATE, STOP + START) is never a crossing. */
int ses_pat_boundary_crossed(const ses_t *s, uint32_t prev, uint32_t cur);
int ses_cmd_focus(ses_t *s, int track);

/* One-level undo for CLEAR: the delete commands snapshot the focused clip,
 * pattern or timeline slot; the app's FILL/undo calls this. */
void ses_undo_clear(void);
/* Mark the next CLEAR delete as undoable (one level). */
void ses_undo_arm(void);
int ses_undo_can_undo(const ses_t *s);
int ses_undo_can_redo(const ses_t *s);
int ses_undo_apply(ses_t *s, int redo);

int ses_track_state(const ses_t *s, int track);     /* SES_TRK_*           */
int ses_playing_pattern(const ses_t *s);

#endif /* MODEL_BOUNDARY_H */
