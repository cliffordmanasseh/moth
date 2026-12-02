#ifndef COMPOSER_SESSION_VIEW_H
#define COMPOSER_SESSION_VIEW_H

/* Read-only Session & Arranger view + the single command-send function.
 *
 * The UI never touches the model or the playback pointers directly.  It
 * reads this snapshot (built from model/session.h's `ses_view_t` seqlock
 * snapshot plus the active bank's read-only pointer/occupancy tables) and
 * every edit travels through `session_view_send()`, which maps 1:1 onto
 * `ui_cmd_session()` / CMD_SES_*.
 *
 * The static bank tables are only used to draw "populated" pads and the
 * pattern pointer table; the real playback state always comes from
 * ses_view_snapshot().  A later core change can publish those tables in
 * ses_view_t and only the small fill function here changes.
 */

#include <stdint.h>

#include "model/session.h"

#define SESSION_TRACKS   16
#define SESSION_CLIPS    128
#define SESSION_PATTERNS 128
#define SESSION_SLOTS    128

#define SESSION_SLOT_EMPTY 0xFF
#define SESSION_REPS_INF   SES_REPS_INF
#define SESSION_NO_PATTERN 0xFF

typedef enum {
    SESSION_END_LOOP = SES_CLIP_LOOP,
    SESSION_END_STOP = SES_CLIP_STOP
} session_end_mode_t;

typedef enum {
    SESSION_LEN_LONGEST = SES_LEN_LONGEST,
    SESSION_LEN_ANCHOR  = SES_LEN_ANCHOR
} session_len_mode_t;

typedef enum {
    SESSION_PLAY_SONG = SES_PLAY_SONG,
    SESSION_PLAY_LOOP = SES_PLAY_LOOP
} session_play_mode_t;

typedef enum {
    SESSION_SWAP_INST = SES_QUANT_INST,
    SESSION_SWAP_1BAR = SES_QUANT_BAR,
    SESSION_SWAP_PAT  = SES_QUANT_PAT
} session_clip_quant_t;

typedef enum {
    SESSION_PATQ_1BAR = SES_PATQUANT_1B,
    SESSION_PATQ_2BAR = SES_PATQUANT_2B,
    SESSION_PATQ_4BAR = SES_PATQUANT_4B,
    SESSION_PATQ_END  = SES_PATQUANT_END
} session_pat_quant_t;

typedef enum {
    SESSION_SONGQ_BAR = SES_QUANT_BAR,
    SESSION_SONGQ_PAT = SES_QUANT_PAT,
    SESSION_SONGQ_NOW = SES_QUANT_NOW
} session_song_quant_t;

typedef enum {
    SESSION_TAIL_RING = SES_TAIL_RING,
    SESSION_TAIL_CUT  = SES_TAIL_CUT
} session_tail_mode_t;

typedef enum {
    SESSION_SYNC_LOCK = SES_SYNC_LOCK,
    SESSION_SYNC_SONG = SES_SYNC_SONG
} session_tempo_sync_t;

typedef struct {
    uint8_t active_deck;                  /* 0 = SONG A, 1 = SONG B */
    uint8_t playing;

    uint8_t active_pattern;               /* 0..127, SESSION_NO_PATTERN */
    uint8_t queued_pattern;               /* 0..127, SESSION_NO_PATTERN */
    uint8_t live_dirty;                   /* active pattern shows P001* */
    uint8_t active_slot;                  /* timeline slot being edited */

    /* CLIPS: one 128-slot bank per track (active song only). */
    uint8_t clip_used[SESSION_TRACKS][SESSION_CLIPS];
    uint8_t clip_end[SESSION_TRACKS][SESSION_CLIPS];
    uint8_t clip_bars[SESSION_TRACKS][SESSION_CLIPS];
    int8_t  playing_clip[SESSION_TRACKS];   /* pad column, -1 = none */
    int8_t  queued_clip[SESSION_TRACKS];    /* pad column, -1 = none */
    uint8_t clip_rest[SESSION_TRACKS];    /* STOP boundary reached */
    uint8_t live_ptr[SESSION_TRACKS];     /* current live combination */

    /* PATTERNS: pointer table, no sequence data. */
    uint8_t pattern_used[SESSION_PATTERNS];
    int8_t  pattern_ptr[SESSION_PATTERNS][SESSION_TRACKS];
    uint8_t pattern_len_mode[SESSION_PATTERNS];
    uint8_t pattern_anchor[SESSION_PATTERNS];
    uint8_t pattern_bars[SESSION_PATTERNS];

    /* SONG: one linear timeline for the active deck. */
    uint8_t slot_pat[SESSION_SLOTS];       /* SESSION_SLOT_EMPTY = empty */
    uint8_t slot_reps[SESSION_SLOTS];
    uint8_t loop_start;
    uint8_t loop_end;
    uint8_t play_mode;

    /* Edit settings that live with the song/deck. */
    uint8_t clip_quant;
    uint8_t pat_quant;
    uint8_t song_quant;
    uint8_t tail_mode;
    uint8_t tempo_sync;
    uint8_t arm_swap;
    uint8_t cue_slot;
    uint8_t pool_full;
    uint16_t pool_used;
    uint16_t pool_cap;
    uint16_t revision;                    /* view tick, for reactive redraw */
} session_view_t;

typedef enum {
    SESSION_CMD_CLIP_LAUNCH = 0,   /* a = track, b = clip */
    SESSION_CMD_CLIP_STOP,         /* a = track */
    SESSION_CMD_CLIP_DELETE,       /* a = track, b = clip */
    SESSION_CMD_CLIP_DUPLICATE,    /* a = src (track<<7)|clip, b = dst pair */
    SESSION_CMD_CLIP_END,          /* a = track, b = clip, c = end mode */
    SESSION_CMD_CLIP_QUANT,        /* a = session_clip_quant_t */
    SESSION_CMD_SET_ANCHOR,        /* a = 0 OFF / 1 ON, b = track */
    SESSION_CMD_CAPTURE,           /* a = pattern slot, -1 = next empty */
    SESSION_CMD_PATTERN_SWITCH,    /* a = slot */
    SESSION_CMD_PATTERN_DELETE,    /* a = slot */
    SESSION_CMD_PATTERN_DUPLICATE, /* a = source slot, b = destination */
    SESSION_CMD_PATTERN_LEN,       /* a = slot, b = len mode */
    SESSION_CMD_PATTERN_ANCHOR,    /* a = slot, b = track */
    SESSION_CMD_PAT_QUANT,         /* a = session_pat_quant_t */
    SESSION_CMD_SONG_STAMP,        /* a = slot, b = pattern, c = reps */
    SESSION_CMD_SONG_CLEAR,        /* a = slot */
    SESSION_CMD_SONG_LOOP_START,   /* a = slot */
    SESSION_CMD_SONG_LOOP_END,     /* a = slot */
    SESSION_CMD_SONG_PLAY_MODE,    /* a = session_play_mode_t */
    SESSION_CMD_SONG_CUE,          /* a = slot */
    SESSION_CMD_SONG_SWAP_QUANT,   /* a = session_song_quant_t */
    SESSION_CMD_SONG_TAIL,         /* a = session_tail_mode_t */
    SESSION_CMD_SONG_TEMPO_SYNC,   /* a = session_tempo_sync_t */
    SESSION_CMD_SONG_ARM,          /* a = 0 IDLE / 1 ARMED */
    SESSION_CMD_CLIP_NEW           /* a = track, b = empty clip */
} session_cmd_op_t;

typedef struct {
    uint8_t op;    /* session_cmd_op_t */
    int16_t a;
    int16_t b;
    int16_t c;
} session_cmd_t;

/* The current read-only snapshot.  The returned pointer is stable until the
 * next call on the same thread; the UI never writes it. */
const session_view_t *session_view_get(void);

/* Lightweight UI redraw revision for CLIPS/PATTERNS/SONG screens without
 * scanning all 2,048 clips or reacting to raw audio transport ticks. */
uint32_t session_view_ui_revision(void);

/* Queue one UI edit.  Returns 0 when accepted, -1 on invalid arguments or a
 * full command ring.  This is the only mutation path the screens use. */
int session_view_send(const session_cmd_t *cmd);

/* ---- read-only clip contents and playheads for the graphic views ------ */

typedef struct {
    uint8_t  used;
    uint8_t  end_mode;      /* session_end_mode_t */
    uint8_t  zoom;          /* seq_lane_zoom_t */
    uint8_t  pad;
    uint16_t steps;         /* 1..256 */
    uint16_t step_ticks;    /* 96 PPQN ticks per step */
} session_clip_info_t;

/* 0 and *out filled when (track, clip) is a used clip, -1 otherwise. */
int session_view_clip_info(int track, int clip, session_clip_info_t *out);
/* One cell of a clip (lane 0..7, step 0..steps-1), NULL when out of range.
 * The pointer is into the active bank; the UI only reads it. */
const seq_lane_step_t *session_view_clip_cell(int track, int clip, int lane,
                                              int step);
/* Ticks played into the live pattern and its length.  0 when running. */
int session_view_pattern_pos(uint32_t *pos, uint32_t *len);
/* The playing step of `clip` on `track` (it must be the one playing),
 * -1 when the clip is not playing or the transport is stopped. */
int session_view_clip_step(int track, int clip);
/* Ticks per bar, for timelines. */
#define SESSION_BAR_TICKS SES_BAR_TICKS

/* Host tests and the screenshot harness only. */
void session_view_test_reset(void);
void session_view_test_seed(void);
/* Apply UI_CMD_SESSION directly to the engine for tests that have no ring. */
void session_view_test_install_direct_sink(void);
/* Put notes into the seeded clips and set the transport position. */
void session_view_test_seed_notes(void);
void session_view_test_set_tick(uint32_t tick, int running);

#endif /* COMPOSER_SESSION_VIEW_H */
