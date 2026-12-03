#ifndef COMPOSER_GEN_BOARD_H
#define COMPOSER_GEN_BOARD_H

/* Unified STEP page, GEN half: the SOURCE carousel and the fifteen-knob
 * generator board.
 *
 * Every track stores a source id: 0 = STEP (manual), 1..17 = a generator.
 * With a generator engaged the STEP page keeps its 8x16 lane pads and swaps
 * the 3x5 dial board for this one:
 *
 *   row 1  ROOT | SCALE | VOICES | SEED | ZOOM
 *   row 2  ALGO 1 | ALGO 2 | ALGO 3 | ALGO 4 | STEPS
 *   row 3  ALGO 5 | ALGO 6 | ALGO 7 | OCT RANGE | PLAYHEAD
 *
 * ALGO 1..7 are the generator's seven-matrix parameters, so every knob is
 * used and there is no page 2.  SEED (0..999) is the fill seed and restamps
 * the unlocked cells on every turn; OCT RANGE (1..4) bounds every generated
 * pitch above the root.
 *
 * This module is the page's controller.  The source state, the parameter
 * matrix, the deterministic fill and the actions all come from the unified
 * generator core (seq/gen_unified.h).  What stays here is the page
 * only: the carousel focus and open state, the "a source has been chosen"
 * rule, the board's knob formatting/turn rules and the mirror of the core's
 * lane cells into the STEP page's lane store - the store the rc/base pattern plays from
 * (proj_pattern_t.notes) until the lane core is wired into the sequencer.
 *
 * Plain C11, no libplay, no allocation.
 */

#include <stdint.h>
#include <stddef.h>

#include "model/project.h"
#include "ui_mode.h"            /* ui_knob_slot_t, UI knob board slots */

#define GEN_SOURCES      18     /* STEP + 17 generators                 */
#define GEN_PARAMS       7      /* ALGO 1..7                            */
#define GEN_LANES        8
#define GEN_PARAM_COUNT  15     /* the fifteen board knobs              */
#define GEN_SCALES       10

/* The seven-matrix knob types, as the core declares them (seq_ugen_ptype_t)
 * translated for the board's formatter. */
typedef enum {
    GEN_P_I8 = 0,
    GEN_P_PCT,
    GEN_P_ENUM,
    GEN_P_SEMI,
    GEN_P_STEPS,
    GEN_P_BARS,
    GEN_P_OCT
} gen_param_kind_t;

typedef struct {
    const char *label;          /* full label, <= 11 chars              */
    const char *short_label;    /* 4-char fallback for a 59 px tile     */
    float min;
    float max;
    uint8_t kind;               /* gen_param_kind_t                     */
    const char *const *names;   /* enum labels, NULL for numbers        */
    uint8_t nnames;
} gen_param_t;

/* Source ids, in carousel order. */
enum {
    GEN_SRC_STEP = 0,
    GEN_SRC_ANTS,
    GEN_SRC_ARP,
    GEN_SRC_CALL,
    GEN_SRC_CANON,
    GEN_SRC_CONDUCTOR,
    GEN_SRC_ECA,
    GEN_SRC_EUCLID,
    GEN_SRC_LIFE,
    GEN_SRC_LIQUID,
    GEN_SRC_LOGISTIC,
    GEN_SRC_LSYS,
    GEN_SRC_MARKOV,
    GEN_SRC_MATHSEQ,
    GEN_SRC_PATTERN,
    GEN_SRC_PHYSICS,
    GEN_SRC_SHIFT,
    GEN_SRC_STEPGEN,
    GEN_SRC_COUNT
};

/* ------------------------------------------------------------- the data --- */
int gen_board_source_count(void);
const char *gen_board_source_name(int source);   /* full, upper case     */
const char *gen_board_source_abbr(int source);   /* <= 4 chars, tiles    */
const gen_param_t *gen_board_param(int source, int idx); /* idx 0..6     */
const char *gen_board_scale_name(int idx);       /* <= 6 chars           */
const char *gen_board_playhead_name(int idx);
int gen_board_scale_type(int idx);

/* ------------------------------------------------------------ the state --- */
/* The page's own state; the generator state lives in the project's
 * proj_track_t.ugen (seq_ugen_state_t) and the grid in proj_pattern_t.lanes. */
typedef struct {
    uint8_t focus;              /* carousel focus 0..17                 */
    uint8_t car_open;           /* SOURCE carousel on screen            */
    uint8_t car_auto;           /* opened because no source chosen yet  */
    uint8_t chosen;             /* source committed at least once       */
    uint8_t dirty;              /* lanes changed: mirror on next view    */
    int16_t last_page;          /* armed-switch bookkeeping             */
    int32_t last_rel;           /* loop-wrap detection                  */
    uint8_t free_run;           /* 0=LOCKED (once), 1=FREE (each cycle) */
} gen_page_t;

void gen_board_init(void);
gen_page_t *gen_board_page(int track);
/* Entering the STEP page: a persisted choice closes an auto-opened
 * carousel; a fresh track keeps it up until the first click. */
void gen_board_enter(int track);
int gen_board_source(int track);         /* committed source 0..17        */
int gen_board_active(int track);         /* 1 when source != STEP        */
int gen_board_refill(int track, proj_pattern_t *pat, int is_sample);
int gen_board_armed(int track);          /* queued source or -1          */

/* ------------------------------------------------------------ the board --- */
int gen_board_knob_map(int track, ui_knob_slot_t out[GEN_PARAM_COUNT]);
int gen_board_knob(int track, int knob, int detents, int shift,
                   proj_pattern_t *pat, int is_sample,
                   void (*undo)(void *user, const proj_pattern_t *pat),
                   void *user);
int gen_board_value_int(int track, int knob);
float gen_board_value_algo(int track, int wheel);
/* 1 when the knob is a stepped selector (SEED, OCT RANGE) on an active
 * generator board: one value per detent, no pot position. */
int gen_board_knob_discrete(int track, int knob);

/* --------------------------------------------------------- the carousel --- */
int gen_board_carousel_toggle(int track);    /* returns car_open            */
int gen_board_carousel_turn(int detents);    /* moves the white focus frame */
int gen_board_carousel_open(void);
/* Clicky-encoder push: playing queues armed_source (bar boundary), Shift or
 * stopped commits at once.  1 = armed, 2 = committed, 0 = nothing. */
int gen_board_carousel_click(int track, int playing, int shift,
                             proj_pattern_t *pat, int is_sample,
                             void (*undo)(void *user, const proj_pattern_t *pat),
                             void *user);
/* Main-loop service: commit armed_source on a 16-step page boundary or a
 * pattern loop wrap.  Returns the new source, or -1. */
int gen_board_service(int track, uint32_t play_tick, int playing,
                      proj_pattern_t *pat, int is_sample,
                      void (*undo)(void *user, const proj_pattern_t *pat),
                      void *user);
/* Mirror the core's lane cells into the page's lane store (before a draw). */
void gen_board_prepare(int track, proj_pattern_t *pat, int is_sample);

/* ------------------------------------------------------------ the actions --- */
enum {
    GEN_FILL_MUTATE = 0,        /* MUTATE: perturb ~19% unlocked            */
    GEN_FILL_RANDOMIZE,         /* RANDOMIZE: musical patch, keeps root/scale */
    GEN_FILL_COMMIT             /* refill with the current SEED             */
};
int gen_board_fill(int track, proj_pattern_t *pat, int is_sample, int mode,
                   void (*undo)(void *user, const proj_pattern_t *pat),
                   void *user);
/* Pad tap in GEN mode: toggle USER_LOCK (stamping the brush note on an empty
 * cell).  Returns the new lock state, or -1. */
int gen_board_pad(int track, int lane, int step, proj_pattern_t *pat,
                  int is_sample,
                  void (*undo)(void *user, const proj_pattern_t *pat),
                  void *user);
/* The same with an explicit deterministic seed (RANDOMIZE on the STEP page:
 * per-track counter mixed with the project seed). */
int gen_board_step_randomize_seeded(int track, proj_pattern_t *pat, int first,
                                    int is_sample, uint32_t seed,
                                    void (*undo)(void *user,
                                                 const proj_pattern_t *pat),
                                    void *user);
/* `first`: the first of the 16 steps on the pads (STEP scrolls by one). */
/* Number of ON, unlocked cells on the pads (the MUTATE probe). */
int gen_board_step_mutable(int track, int first);
/* MUTATE on the manual STEP page: perturb about 19 % of the unlocked, ON
 * cells on the pads, staying inside root/scale. */
int gen_board_step_mutate(int track, proj_pattern_t *pat, int first,
                          int is_sample, uint32_t seed,
                          void (*undo)(void *user, const proj_pattern_t *pat),
                          void *user);

int gen_board_user_locked(int track, int lane, int step);

/* ------------------------------------------------- the hardware mapping --- */
/* The five screen-edge buttons of the unified STEP page.  The hardware
 * events (app_input.c) are:
 *   ev 8  screen key A        (mux ch 0, left of the screen, top)
 *   ev 11 screen key B        (mux ch 3, left of the screen, middle)
 *   ev 15 PREV (transport row, left of PLAY; also LIVE REC elsewhere)
 *   ev 16 PLAY (STOP key; transport, not a page key)
 *   ev 17 NEXT (FOLLOW on this page)
 *
 * The final map:
 *   A            UP (nav), Shift+A: PAGE UP   - as before the GEN work
 *   B            DOWN (nav), Shift+B: PAGE DOWN
 *   PREV         PAGE PREV (id 15)
 *   NEXT         PAGE NEXT (id 17)
 *   Shift+PREV   SOURCE carousel open/close (the one STEP addition)
 * STOP (id 16) stays the transport key.  There is no UNLOCK/CLEAR or
 * FOLLOW key; both were dropped with this map. */
typedef enum {
    GEN_KEY_NONE = 0,
    GEN_KEY_SOURCE
} gen_key_t;

typedef enum {
    GEN_ACT_NONE = 0,
    GEN_ACT_MUTATE,
    GEN_ACT_RANDOM_PATCH,
    GEN_ACT_RANDOM_PAGE
} gen_act_t;

#endif /* COMPOSER_GEN_BOARD_H */
