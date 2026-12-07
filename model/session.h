#ifndef MODEL_SESSION_H
#define MODEL_SESSION_H

/* Session & arranger data model.
 *
 * Three levels, exactly as the spec:
 *
 *   Clip    128 per track, 2048 per song (C001..C128 per T01..T16).  A clip
 *           owns 8 lanes of 16-step pages from its song's sparse SDRAM page
 *           pool, so it reaches the same 256-step / 16-page cap as the STEP
 *           sequencer (seq/lane.h) with the same 14-byte cell format.
 *           `end_mode` is LOOP or STOP.
 *   Pattern 128 per song (P001..P128).  It only holds `clip_ptrs[16]`
 *           (int16, -1 = empty), `len_mode` LONGEST/ANCHOR and `anchor_trk`.
 *           The length is resolved with the spec's two formulas; no sequence
 *           data is duplicated.
 *   Song    128 timeline slots (S001..S128), each { pat_idx, reps } or EMPTY.
 *           `live_pointers[16]` + `live_dirty` are the transient live
 *           combination behind the `P001*` asterisk; CAPTURE snapshots them
 *           into the next empty (or a named empty) Pattern slot.
 *
 * Both songs (SONG A and SONG B) are resident in SDRAM: two `ses_bank_t`
 * instances inside `ses_t` (`section(".session_bss")`, 6 MiB at 0x70000000).
 * Background load only ever writes the standby bank and sets an atomic
 * `standby_ready` when the chunk stream is complete.
 *
 * Memory:
 *   page                1,792 B  = 8 lanes x 16 steps x 14 B (seq_lane_page_t;
 *                                  the page header is kept in the descriptor)
 *   SES_POOL_PAGES      1,408 per song = 2,523,136 B
 *   clip descriptor        16 B x 2048 = 32,768 B
 *   pattern                40 B x 128  =  5,120 B
 *   timeline slot           4 B x 128  =    512 B
 *   patch snapshot        136 B x 16   =  2,176 B
 *   bank total                       ~ 2.79 MiB; two banks ~ 5.58 MiB.
 * A song can therefore hold up to 1,408 non-empty clips (of the 2,048 index
 * space) or fewer longer clips; the 1,409th page allocation fails with
 * SES_POOL_FULL and the UI shows "POOL FULL".
 *
 * Plain C11, no libplay, no malloc, no I/O.  Every UI edit arrives here as a
 * command (rt/cmd.h CMD_SES_*) and is applied in the sequencer domain; the
 * UI only reads a `ses_view_t` snapshot.
 */

#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>

#include "seq/lane.h"
#include "seq/types.h"

#define SES_TRACKS          16
#define SES_CLIPS_PER_TRACK 128
#define SES_CLIPS           (SES_TRACKS * SES_CLIPS_PER_TRACK)   /* 2048   */
#define SES_PATTERNS        128
#define SES_SLOTS           128
#define SES_STEPS_PER_PAGE  SEQ_LANE_STEPS                        /* 16    */
#define SES_MAX_PAGES       SEQ_LANE_MAX_PAGES                    /* 16    */
#define SES_MAX_STEPS       SEQ_LANE_MAX_STEPS                    /* 256   */
#define SES_POOL_PAGES      1408
#define SES_PATCH_SLOTS     16
#define SES_PATCH_PARAMS    24
#define SES_AUTO_SLOTS      64
#define SES_AUTO_LANES      2
#define SES_AUTO_EVENTS     16
#define SES_NAME_LEN        8

#define SES_REPS_INF        0xFFu
#define SES_REPS_MAX        32u
#define SES_BAR_TICKS       (96u * 4u)          /* 96 PPQN, one 4/4 bar   */
#define SES_NONE            (-1)

/* Clip end behaviour when the clip is shorter than its pattern. */
enum { SES_CLIP_LOOP = 0, SES_CLIP_STOP = 1 };

/* Pattern length rule. */
enum { SES_LEN_LONGEST = 0, SES_LEN_ANCHOR = 1 };

/* Quantise values. */
enum { SES_QUANT_INST = 0, SES_QUANT_BAR = 1, SES_QUANT_PAT = 2,
       SES_QUANT_NOW = 3 };
enum { SES_PATQUANT_1B = 0, SES_PATQUANT_2B = 1, SES_PATQUANT_4B = 2,
       SES_PATQUANT_END = 3 };

/* Transport settings. */
enum { SES_PLAY_SONG = 0, SES_PLAY_LOOP = 1 };
enum { SES_TAIL_RING = 0, SES_TAIL_CUT = 1 };
enum { SES_SYNC_LOCK = 0, SES_SYNC_SONG = 1 };
enum { SES_ARM_IDLE = 0, SES_ARM_ARMED = 1 };

/* Per-track view state (the pad LEDs and the track columns). */
enum {
    SES_TRK_EMPTY = 0,      /* no clip in the live combination             */
    SES_TRK_PLAYING,        /* the clip is running                         */
    SES_TRK_QUEUED,         /* a swap waits for its quantum                */
    SES_TRK_STOPPED         /* STOP end_mode: resting until pattern wrap   */
};

/* Status codes. */
enum {
    SES_OK = 0,
    SES_ERR_ARG = -1,
    SES_POOL_FULL = -2,
    SES_ERR_FULL = -3,
    SES_ERR_EMPTY = -4,
    SES_ERR_STATE = -5
};

/* One optional instrument/insert snapshot.  The base DSP engine and the
 * pooled insert RAM stay bound to the track; a clip only stores the values
 * so a live swap can re-apply them at the boundary (zero audio-thread
 * allocation).  `used == 0` means "no snapshot" (the track keeps its patch).
 */
typedef struct {
    uint8_t used;
    uint8_t engine;
    uint8_t ins;
    uint8_t count;
    float v[SES_PATCH_PARAMS];
} ses_patch_t;                              /* 100 B */

/* One clip.  16 bytes, saved field by field in the P2CA/P2CB chunk. */
typedef struct {
    uint16_t first_page;    /* pool index of page 0, 0xFFFF = not allocated */
    uint16_t pages;         /* 1..SES_MAX_PAGES                             */
    uint16_t steps;         /* 1..SES_MAX_STEPS                             */
    uint16_t seed;
    int16_t  patch;         /* snapshot index, -1 = none                    */
    int16_t  autom;         /* automation slot, -1 = none                   */
    uint8_t  zoom;
    uint8_t  playhead;
    uint8_t  end_mode;
    uint8_t  used;
} ses_clip_t;

/* One per-clip automation lane.  The clip owns its lanes, so they loop with
 * the clip (and STOP clips follow the pattern boundary); the live binding
 * mirrors them into the project pattern the lane player and the automation
 * window already read. */
typedef struct {
    uint16_t tick;
    float value;
} ses_auto_ev_t;

typedef struct {
    uint8_t used;
    uint8_t kind;           /* proj_dest_kind_t                           */
    uint8_t res;            /* proj_lane_t.res (0 = 1/16)                 */
    uint8_t has_default;
    uint16_t addr;
    uint16_t count;
    float def;
    ses_auto_ev_t ev[SES_AUTO_EVENTS];
} ses_auto_lane_t;

typedef struct {
    uint8_t used;
    uint8_t mask;           /* bit i = lane i used                        */
    uint8_t pad[2];
    ses_auto_lane_t lane[SES_AUTO_LANES];
} ses_auto_t;

/* One pattern: a pointer table plus the length rule. */
typedef struct {
    int16_t clip[SES_TRACKS];
    uint8_t len_mode;
    uint8_t anchor_trk;
    uint8_t used;
    uint8_t pad;
} ses_pattern_t;                            /* 36 B -> 36 (2-align) */

/* One timeline slot.  pat < 0 = EMPTY. */
typedef struct {
    int16_t pat;
    uint8_t reps;           /* 1..32 or SES_REPS_INF                       */
    uint8_t pad;
} ses_slot_t;                               /* 4 B */

/* One resident song.  The big page array must stay last. */
typedef struct {
    /* Song header. */
    char name[SES_NAME_LEN];
    float bpm;              /* native BPM for Tempo Sync == SONG           */
    int16_t live[SES_TRACKS];   /* transient live combination              */
    uint8_t live_dirty;     /* the P001* asterisk                          */
    uint8_t valid;          /* init/load completed                         */
    uint8_t defaults;       /* the fresh-project C001 set was created      */
    uint16_t pool_used;     /* pages in use                                */
    uint32_t rev;           /* structural/metadata mutation counter        */
    uint8_t page_used[(SES_POOL_PAGES + 7) / 8];

    ses_clip_t clip[SES_CLIPS];
    ses_auto_t auto_slot[SES_AUTO_SLOTS];
    ses_pattern_t pat[SES_PATTERNS];
    ses_slot_t slot[SES_SLOTS];
    ses_patch_t patch[SES_PATCH_SLOTS];

    /* Sparse page pool: contiguous first-fit runs, LIFO-free (deterministic
     * in allocation order, never by address). */
    seq_lane_page_t page[SES_POOL_PAGES];
} ses_bank_t;

/* Read-only snapshot the UI renders.  Published by the sequencer domain
 * through a seqlock (ses_view_snapshot). */
typedef struct {
    uint8_t  active_deck;       /* 0 = SONG A, 1 = SONG B                  */
    uint8_t  arm;               /* SES_ARM_IDLE / SES_ARM_ARMED            */
    uint8_t  armed_deck;        /* the deck ARM will switch to             */
    uint8_t  standby_ready;
    int8_t   focused_track;     /* echoes the UI's selected track          */
    int16_t  clip[SES_TRACKS];  /* playing clip INDEX (track*128+col)      */
    int16_t  queued[SES_TRACKS];/* queued clip COLUMN (pad column), -1     */
    uint8_t  track_state[SES_TRACKS];   /* SES_TRK_*                      */
    uint8_t  len_mode;
    uint8_t  anchor_trk;
    uint32_t pat_ticks;         /* resolved pattern length                 */
    int16_t  live_pat;          /* active pattern, -1 = none               */
    uint8_t  live_dirty;        /* P001*                                   */
    uint16_t playing_slot;      /* 0 = none, else 1..128                   */
    uint8_t  slot_rep_done;
    uint8_t  slot_reps;
    uint16_t loop_start;        /* 1..128                                  */
    uint16_t loop_end;
    uint8_t  play_mode;
    uint8_t  swap_quant;
    uint8_t  pat_quant;
    uint8_t  tail_mode;
    uint8_t  tempo_sync;
    uint8_t  running;
    uint16_t pool_used;
    uint16_t pool_cap;
    uint8_t  pool_full;
    uint8_t  xfade_active;      /* a 5 ms clip-patch crossfade is running  */
    float    bpm;               /* current master BPM (the tempo ramp)     */
    uint32_t tick;
} ses_view_t;

/* ---- model -------------------------------------------------------------- */

void ses_bank_clear(ses_bank_t *b);
/* Deterministic defaults: empty song, BPM 120, live combination empty. */
void ses_bank_defaults(ses_bank_t *b, const char *name, float bpm);

/* Clip addressing: clip index = track * SES_CLIPS_PER_TRACK + column. */
int ses_clip_index(int track, int column);
int ses_clip_column(int clip);

/* Allocate/grow a clip to `steps` steps (1..256) at `zoom`.  Returns SES_OK,
 * SES_POOL_FULL or SES_ERR_ARG; on pool full nothing changes.  The clip's
 * length is `steps` steps, so `steps * seq_lane_zoom_ticks(zoom)` ticks. */
int ses_clip_resize(ses_bank_t *b, int clip, int steps, int zoom);
/* Free the clip's pages and mark it empty. */
void ses_clip_free(ses_bank_t *b, int clip);
/* The one legal cell accessor: NULL when the clip has no page for `step`. */
seq_lane_step_t *ses_clip_cell(ses_bank_t *b, int clip, int lane, int step);
const seq_lane_step_t *ses_clip_cell_const(const ses_bank_t *b, int clip,
                                           int lane, int step);
/* Length in 96 PPQN ticks (0 for an empty clip). */
uint32_t ses_clip_ticks(const ses_bank_t *b, int clip);
uint32_t ses_clip_ticks_c(const ses_clip_t *c);

/* Patch snapshots (0..SES_PATCH_SLOTS-1).  -1 clears the clip's slot. */
int ses_clip_set_patch(ses_bank_t *b, int clip, const ses_patch_t *snap);
const ses_patch_t *ses_clip_patch(const ses_bank_t *b, int clip);
int ses_patch_same(const ses_patch_t *a, const ses_patch_t *b);

/* Per-clip automation.  The slot is allocated on the first access (SES_ERR_FULL
 * when the 64 slots are gone) and cleared with `clear`. */
ses_auto_t *ses_clip_auto(ses_bank_t *b, int clip);
const ses_auto_t *ses_clip_auto_const(const ses_bank_t *b, int clip);

/* Patterns. */
void ses_pattern_clear(ses_pattern_t *p);
void ses_pattern_copy(ses_pattern_t *dst, const ses_pattern_t *src);
/* Resolve the length in ticks: LONGEST = max clip length, ANCHOR = the
 * anchor track's clip.  0 resolves to one bar (never a zero-length loop). */
uint32_t ses_pattern_ticks(const ses_bank_t *b, const ses_pattern_t *p);
/* The next empty pattern index, or -1. */
int ses_pattern_next_empty(const ses_bank_t *b);
/* CAPTURE: snapshot live_pointers + len_mode/anchor_trk into `dst`
 * (SES_NONE = the next empty slot).  Returns the slot used or SES_ERR_FULL. */
int ses_capture(ses_bank_t *b, int dst);

/* Timeline. */
void ses_slot_clear(ses_slot_t *s);
int ses_slot_stamp(ses_bank_t *b, int slot, int pat, int reps);

/* Live clip binding: the playing clip of each track is the storage the lane
 * player reads.  See model/session_live.c. */
typedef struct {
    seq_lane_pattern_t *mirror;     /* the project pattern block we drive  */
    int clip;                       /* clip index, -1 = no clip             */
    uint16_t steps;                 /* values we wrote (edit detection)     */
    uint16_t seed;
    uint8_t zoom;
    uint8_t playhead;
    uint8_t bind;                   /* force a player rebind next sync      */
    uint8_t autom_dirty;            /* re-mirror the clip's automation      */
    uint16_t shape1;                /* stopped + unbound: 1 + the clip index
                                     * whose shape we wrote, 0 = none       */
    atomic_uchar refill;            /* a generator track's clip grew: the
                                     * UI must fill again (control -> UI)   */
    uint32_t length;
} ses_live_track_t;

typedef struct {
    struct proj_project_s *p;       /* the project the mirrors belong to    */
    uint32_t autom_rev_seen;
    uint8_t attached;
    uint8_t pad[3];
    uint32_t bind_gen;
    ses_live_track_t tr[SES_TRACKS];
} ses_live_t;

/* ---- the whole engine --------------------------------------------------- */

/* Transport state: owned by model/boundary.c, published for the view. */
typedef struct ses_transport_s {
    uint32_t tick;              /* last master tick seen                   */
    uint32_t pat_start;         /* tick the live pattern started           */
    uint32_t pat_len;           /* resolved length in ticks                */
    uint32_t next_bar;          /* next bar boundary                       */
    uint32_t clip_start[SES_TRACKS];
    int16_t  playing[SES_TRACKS];   /* playing clip, -1 = none             */
    int16_t  queued[SES_TRACKS];    /* queued clip, -1 = none              */
    uint8_t  stop_queued[SES_TRACKS];   /* a quantized track stop            */
    uint8_t  queued_quant[SES_TRACKS];
    uint8_t  resting[SES_TRACKS];   /* STOP boundary reached                */
    int16_t  pat_idx;           /* live pattern in the active bank, -1     */
    int16_t  queued_pat;        /* queued pattern jump, -1 = none          */
    uint16_t slot_pos;          /* 0..SES_SLOTS-1                          */
    uint8_t  slot_rep_done;
    uint16_t loop_start;        /* 0..SES_SLOTS-1                          */
    uint16_t loop_end;
    uint8_t  play_mode;         /* SES_PLAY_SONG / SES_PLAY_LOOP           */
    uint8_t  swap_quant;        /* SES_QUANT_*                             */
    uint8_t  pat_quant;         /* SES_PATQUANT_*                          */
    uint8_t  tail_mode;         /* SES_TAIL_RING / CUT                     */
    uint8_t  tempo_sync;        /* SES_SYNC_LOCK / SONG                    */
    uint8_t  arm;               /* SES_ARM_IDLE / ARMED                    */
    uint8_t  cue_slot;          /* standby entry point, 0..127             */
    uint8_t  running;
    uint8_t  started;
    uint8_t  pad[2];
    uint32_t events;            /* SES_EV_* since the last read            */
    uint16_t xfade_mask;        /* tracks whose patch changed              */
    uint32_t xfade_frames;      /* frames of the 5 ms crossfade left       */
    float    bpm_from;
    float    bpm_to;
    uint32_t ramp_len;
    uint32_t ramp_pos;
} ses_transport_t;

typedef struct ses_s {
    uint32_t magic;             /* SES_MAGIC after ses_init()             */
    ses_bank_t bank[2];         /* SONG A, SONG B                         */
    _Atomic uint8_t standby_ready;
    uint8_t active_deck;
    uint8_t pad[2];

    /* Transport (model/boundary.h owns the behaviour). */
    ses_transport_t tr;
    float bpm;                  /* current master BPM, ramped             */

    /* Live clip -> lane player binding (model/session_live.c). */
    ses_live_t live;

    /* Snapshot publication (seqlock). */
    _Atomic uint32_t view_seq;
    uint32_t last_pub_rev;
    ses_view_t view;

    /* Background loader (only ever writes the standby bank). */
    uint8_t bg_deck;
    uint8_t bg_state;
    uint32_t bg_pos;
    const uint8_t *bg_buf;
    size_t bg_len;
} ses_t;

/* Boot: deterministic defaults for both decks (stereo pair A/B). */
void ses_init(ses_t *s);
/* Reading the session without an explicit init is refused, so a caller can
 * never chase a garbage pool. */
int ses_ready(const ses_t *s);

ses_bank_t *ses_active(ses_t *s);
ses_bank_t *ses_standby(ses_t *s);
const ses_bank_t *ses_active_const(const ses_t *s);

/* Bind the session to the project whose patterns mirror the live clips.
 * proj_set_session() calls this, so the app needs no extra wiring. */
struct proj_project_s;
void ses_attach_project(ses_t *s, struct proj_project_s *p);
/* Re-resolve the live combination into the mirror patterns.  Called by the
 * transport tick and by ses_attach_project(); safe to call repeatedly. */
void ses_live_sync(ses_t *s);
/* The STEP view changed the pattern's shape (STEPS/ZOOM).  While stopped the
 * live clip is the edit target, so grow/shrink it to the new shape before the
 * next cell write; without this, cells past the clip's old length were
 * silently dropped (32-step tom fill read back as 16 empty steps). */
void ses_live_adopt_shape(ses_t *s, int track);
/* UI context: 1 once after the control side grew a generator track's clip
 * from a STEPS edit.  The fill ran before the clip had the new steps, so the
 * UI fills again (seq_ugen_fill is not safe in the control interrupt). */
int ses_live_take_refill(ses_t *s, int track);
/* Control context: ask the UI to fill the track's generator again. */
void ses_live_request_refill(ses_t *s, int track);
/* The project pattern block a track's live clip is mirrored into (tests). */
const seq_lane_pattern_t *ses_live_mirror(const ses_t *s, int track);

/* The UI's read-only snapshot.  Returns 0 on success, -1 if the seqlock
 * never settled (the caller keeps its previous copy). */
int ses_view_snapshot(const ses_t *s, ses_view_t *out);
void ses_view_publish(ses_t *s);

/* Background load of the standby bank from an in-memory file chunk stream.
 * `buf` must stay valid until ses_bg_done().  Only the standby bank is ever
 * written; `standby_ready` is cleared at begin and set at done. */
int ses_bg_begin(ses_t *s, const void *buf, size_t len);
int ses_bg_step(ses_t *s, size_t max_bytes);    /* 1 more, 0 done, -1 error */
int ses_bg_done(ses_t *s);

#endif /* MODEL_SESSION_H */
