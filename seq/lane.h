#ifndef SEQ_LANE_H
#define SEQ_LANE_H

/* Step-sequencer lane model (the STEP page).
 *
 * A pattern carries 8 independent monophonic voice lanes.  A lane is not
 * bound to a pitch row: every cell holds a complete event, so any note can
 * sit on any step of any lane.  The storage lives in the project pattern
 * (proj_pattern_t.lanes) and in SDRAM on the board; the sequencer core
 * (seq/stepseq.h) only reads it.
 *
 * UNLIMITED LENGTH: a pattern's steps are held
 * in 16-step pages.  Page 0 lives inline in seq_lane_pattern_t, so every
 * pattern has 16 steps without any allocation and old files load unchanged.
 * Steps 17..SEQ_LANE_MAX_STEPS live in a shared pool of SEQ_LANE_POOL_PAGES
 * 16-step pages in SDRAM (128 pages = 256 KiB), granted in one contiguous
 * run per pattern.  SEQ_LANE_MAX_PAGES = 16, so the cap is 256 steps
 * (16 bars at 1/16); a grant failure truncates the pattern to the pages the
 * pool can still serve instead of failing the load.
 *
 * One cell is 16 bytes.  The cell is the persisted format: every field is an
 * integer with a stated range and seq_lane_sanitise() clamps a loaded
 * project to it.
 *
 * Access a cell through seq_lane_cell()/seq_lane_cell_const(); direct
 * p->step[lane][s] indexing is only valid for s < SEQ_LANE_STEPS (page 0).
 */

#include <stdint.h>

#define SEQ_LANE_COUNT 8
#define SEQ_LANE_STEPS 16           /* one page; also page 0 inline          */
#define SEQ_LANE_MAX_PAGES 16
#define SEQ_LANE_MAX_STEPS (SEQ_LANE_MAX_PAGES * SEQ_LANE_STEPS)  /* 256      */
#define SEQ_LANE_POOL_PAGES 128     /* 128 * 1792 B = 224 KiB of SDRAM      */

/* Playing range: C1 .. C6 (MIDI 24 .. 84). */
#define SEQ_LANE_NOTE_MIN 24
#define SEQ_LANE_NOTE_MAX 84

/* The per-note pitch offset the engine accepts (ENGINE_CENTS_MAX).  Kept
 * here so seq/ does not have to include engine.h. */
#define SEQ_LANE_CENTS_MAX 2400

/* Step actions, in the page's knob order. */
typedef enum {
    SEQ_LANE_ACT_PLAY = 0,
    SEQ_LANE_ACT_SKIP,
    SEQ_LANE_ACT_OCT_UP,
    SEQ_LANE_ACT_OCT_DOWN,
    SEQ_LANE_ACT_R_NOTE,        /* re-pick the note from the scale set      */
    SEQ_LANE_ACT_R_VEL,         /* randomise the velocity +-20%             */
    SEQ_LANE_ACT_RATCH,         /* fire the ratchet burst                   */
    SEQ_LANE_ACT_JUMP,          /* jump the shared playhead to `jump`       */
    SEQ_LANE_ACT_COUNT
} seq_lane_action_t;

/* Step rate: the 6 zoom values of the spec, expressed as note values.  The
 * zoom is a per-pattern parameter and sets the playhead tick rate in 96 PPQN
 * ticks: 96, 48, 32, 24, 16, 12. */
typedef enum {
    SEQ_LANE_ZOOM_4 = 0,        /* 1/4      = 96 ticks */
    SEQ_LANE_ZOOM_8,            /* 1/8      = 48       */
    SEQ_LANE_ZOOM_8T,           /* 1/8T     = 32       */
    SEQ_LANE_ZOOM_16,           /* 1/16     = 24       */
    SEQ_LANE_ZOOM_16T,          /* 1/16T    = 16       */
    SEQ_LANE_ZOOM_32,           /* 1/32     = 12       */
    SEQ_LANE_ZOOM_COUNT
} seq_lane_zoom_t;

/* The 11 playhead modes of the spec. */
typedef enum {
    SEQ_PH_FWD = 0,
    SEQ_PH_REV,
    SEQ_PH_PING,
    SEQ_PH_PING_PLUS,
    SEQ_PH_ODD_EVN,
    SEQ_PH_IN_OUT,
    SEQ_PH_OUT_IN,
    SEQ_PH_2F_1B,
    SEQ_PH_DRUNK,
    SEQ_PH_SHUF,
    SEQ_PH_RAND,
    SEQ_PH_COUNT
} seq_playhead_mode_t;

typedef struct {
    int16_t cents;      /* per-note pitch offset, +-SEQ_LANE_CENTS_MAX      */
    uint8_t note;       /* C1..C6, MIDI 24..84                             */
    uint8_t velocity;   /* 1..127                                          */
    uint8_t length;     /* 10..200 % of the step; >100 = legato tie        */
    uint8_t glide;      /* 0..100, in 10 ms units (0 = OFF, 100 = 1000 ms) */
    uint8_t ratchet;    /* bits 0-3: 1..8 repeats; bits 4-7: RATCH RATE   */
    int8_t  rslope;     /* -100..+100 % ratchet velocity slope             */
    int8_t  rpitch;     /* -12..+12 semitones rise across the burst        */
    int8_t  nudge;      /* -50..+50 % of one step                          */
    uint8_t chance;     /* 0..100 %                                        */
    uint8_t action;     /* seq_lane_action_t                               */
    uint8_t jump;       /* JUMP target step, 0..255                        */
    uint8_t flags;      /* SEQ_LANE_FLAG_*                                 */
} seq_lane_step_t;

#define SEQ_LANE_FLAG_ON     0x01u   /* the step has an event            */
#define SEQ_LANE_FLAG_LOCKED 0x02u   /* USER_LOCK: generators skip it    */
#define SEQ_LANE_FLAG_SAMPLE 0x04u   /* glide holds 0-based rack slot 0..63 */
/* Glide link (STEP pad gesture): the step glides from the previous note of
 * another lane, held in bits 4..6, instead of its own lane's.  A link to the
 * step's own lane is stored as plain glide, without this flag.  Older
 * firmware clears the bits on load and keeps the note and its glide time. */
#define SEQ_LANE_FLAG_LINK   0x08u
#define SEQ_LANE_LINK_SHIFT  4
#define SEQ_LANE_LINK_MASK   0x70u
/* Extended 13-bit note length (1..8192 in 1/32-step units, 1/32 ST..16 BARS):
 * stored as (len32 - 1) across action[7:3] (high 5 bits) and length[7:0]
 * (low 8 bits).  When clear (all v0.5.5 files), length uses the legacy
 * 3..200% / 201..255 multi-step encoding verbatim. */
#define SEQ_LANE_FLAG_EXTLEN 0x80u
#define SEQ_LANE_ACT_MASK    0x07u
#define SEQ_LANE_LENHI_SHIFT 3
#define SEQ_LANE_LEN32_MIN   1
#define SEQ_LANE_LEN32_MAX   8192
#define SEQ_LANE_LEN32_DEF   24      /* 3/4 ST (matches legacy 75%) */

/* Per-step glide split range (non-sample tracks):
 *   0       = OFF
 *   1..100  = 10..1000 ms (10 ms units, legacy v0.5.5 range)
 *   101..113 = 13 tempo-synced divisions (1/4 ST .. 4 BARS) */
#define SEQ_GLIDE_MS_MAX     100
#define SEQ_GLIDE_SYNC_BASE  101
#define SEQ_GLIDE_SYNC_COUNT 13
#define SEQ_GLIDE_MAX        (SEQ_GLIDE_SYNC_BASE + SEQ_GLIDE_SYNC_COUNT - 1)

static inline int seq_lane_action(const seq_lane_step_t *s)
{
    return s ? (int)(s->action & SEQ_LANE_ACT_MASK) : SEQ_LANE_ACT_PLAY;
}

static inline void seq_lane_set_action(seq_lane_step_t *s, int act)
{
    if (!s) return;
    if (act < 0) act = 0;
    if (act >= SEQ_LANE_ACT_COUNT) act = SEQ_LANE_ACT_COUNT - 1;
    s->action = (uint8_t)((s->action & (uint8_t)~SEQ_LANE_ACT_MASK) |
                          ((uint8_t)act & SEQ_LANE_ACT_MASK));
}

int seq_lane_length_32(const seq_lane_step_t *s);
void seq_lane_set_length_32(seq_lane_step_t *s, int len32);
uint32_t seq_lane_length_ticks(const seq_lane_step_t *s, uint32_t step_ticks);
int seq_lane_is_tie(const seq_lane_step_t *s);

static inline int seq_lane_glide_is_sync(int glide)
{
    return glide >= SEQ_GLIDE_SYNC_BASE && glide <= SEQ_GLIDE_MAX;
}

const char *seq_lane_glide_sync_name(int glide);
uint32_t seq_lane_glide_ticks(int glide, uint32_t step_ticks);
uint16_t seq_lane_glide_ms(int glide, uint32_t step_ticks, uint32_t bpm_milli);
int seq_lane_glide_scale(int glide, int factor);

/* The lane a step glides from through a link, or -1. */
static inline int seq_lane_link_src(const seq_lane_step_t *s)
{
    if (!s || !(s->flags & 0x08u)) return -1;
    return (int)((s->flags & 0x70u) >> 4);
}

/* One 16-step page of all 8 lanes (1792 bytes). */
typedef struct {
    seq_lane_step_t cell[SEQ_LANE_COUNT][SEQ_LANE_STEPS];
} seq_lane_page_t;

/* One pattern's lane block.  `steps` is N (1..SEQ_LANE_MAX_STEPS), `zoom` the
 * tick rate and `playhead` the shared playhead mode.  `seed` is the pattern's
 * RNG seed: the playhead bag/walk and the action randomisers draw from it, so
 * the same seed and the same pattern always play the same way.
 *
 * `pages` counts the 16-step pages granted to the pattern (1..MAX_PAGES);
 * `page_base` is the pool index of pages 1..pages-1 (-1 = none).  Page 0 is
 * `step[][]`.  Both are runtime grants, rebuilt on load. */
typedef struct {
    uint32_t seed;
    uint16_t steps;
    uint8_t zoom;
    uint8_t playhead;
    uint8_t pages;
    uint8_t pad;
    int16_t page_base;
    uint16_t grant;         /* pool grant id; 0 = none.  Copies of a pattern
                             * share the grant (undo), and a stale grant is
                             * rejected instead of aliasing another pattern. */
    seq_lane_step_t step[SEQ_LANE_COUNT][SEQ_LANE_STEPS];
} seq_lane_pattern_t;

/* Defaults: a fresh pattern is 16 steps at 1/16, FWD playhead, seed 1, with
 * no cell set.  The per-cell defaults are the page's brush defaults. */
void seq_lane_defaults(seq_lane_step_t *s);
void seq_lane_pattern_defaults(seq_lane_pattern_t *p);

/* Clamp a whole block to the stated ranges.  Called on load; a
 * NaN cannot exist here (every field is an integer), so this is a range
 * check, not a numeric guard. */
void seq_lane_pattern_sanitise(seq_lane_pattern_t *p);

/* ---- the 16-step page pool (SDRAM) ------------------------------------- */

/* Zero the pool (boot, tests).  Never called from the audio path. */
void seq_lane_pool_init(void);
int seq_lane_pool_used(void);
/* Pointer to page `index` of a grant, or NULL when out of range.  The
 * caller that owns the pattern should use seq_lane_cell(), which also checks
 * that the grant is still the pattern's. */
seq_lane_step_t *seq_lane_pool_page(int base, int index);

/* Give the pattern room for `steps` steps, growing/shrinking its grant.
 * Returns the number of steps the pattern can hold (<= requested).  Locked
 * cells in a page that is released are lost; callers free at the end. */
int seq_lane_pattern_resize(seq_lane_pattern_t *p, int steps);
/* Release the pattern's pooled pages (page 0 is inline and stays). */
void seq_lane_pattern_release(seq_lane_pattern_t *p);

/* Live source redirection (the session model).
 *
 * A pattern block can be a *mirror* of a live clip: the session engine
 * installs one source and registers the project patterns it drives.  Every
 * cell read and write through seq_lane_cell()/seq_lane_cell_const() then
 * resolves to the clip's page pool, so the lane player, the STEP page and the
 * generator all see (and edit) the playing clip with no copy.  `handled` is
 * set to 1 when the pattern is a mirror; a NULL cell then means "no data"
 * (an empty slot or a step past the clip's length) and must not fall back to
 * the pattern's inline page.  With no source installed (host model tests,
 * a project with no session) the inline/pool path is untouched. */
typedef const seq_lane_step_t *(*seq_lane_source_fn)(void *user,
        const seq_lane_pattern_t *p, int lane, int step, int *handled);
void seq_lane_set_source(seq_lane_source_fn fn, void *user);

/* The one legal way to address a cell above page 0.  `step` is clamped to
 * 0..SEQ_LANE_MAX_STEPS-1 and a missing grant falls back to page 0, so a
 * caller can never walk off the pool. */
seq_lane_step_t *seq_lane_cell(seq_lane_pattern_t *p, int lane, int step);
const seq_lane_step_t *seq_lane_cell_const(const seq_lane_pattern_t *p,
                                           int lane, int step);

/* The last step before `step` (not wrapping) that holds a note in `lane`,
 * or -1.  Used to resolve a glide link's source note. */
int seq_lane_prev_on(const seq_lane_pattern_t *p, int lane, int step);

/* Step length in 96 PPQN ticks for a zoom value (unknown -> 1/16). */
uint32_t seq_lane_zoom_ticks(int zoom);

/* RATCH RATE: AUTO spreads the repeats over the note's LENGTH (the old
 * behaviour, and what every saved step reads as: the high nibble was 0);
 * any other value spaces them on the beat, up to one bar apart. */
typedef enum {
    SEQ_RATCH_AUTO = 0,
    SEQ_RATCH_64,       /* 1/64  =   6 ticks */
    SEQ_RATCH_32T,      /* 1/32T =   8       */
    SEQ_RATCH_32,       /* 1/32  =  12       */
    SEQ_RATCH_16T,      /* 1/16T =  16       */
    SEQ_RATCH_16,       /* 1/16  =  24       */
    SEQ_RATCH_8T,       /* 1/8T  =  32       */
    SEQ_RATCH_8,        /* 1/8   =  48       */
    SEQ_RATCH_4T,       /* 1/4T  =  64       */
    SEQ_RATCH_4,        /* 1/4   =  96       */
    SEQ_RATCH_2,        /* 1/2   = 192       */
    SEQ_RATCH_BAR,      /* 1 BAR = 384       */
    SEQ_RATCH_RATE_COUNT
} seq_ratch_rate_t;

#define SEQ_LANE_RATCH_COUNT_MASK 0x0Fu
#define SEQ_LANE_RATCH_RATE_SHIFT 4

/* Ticks between repeats for a rate, 0 for AUTO (or out of range). */
uint32_t seq_lane_ratch_rate_ticks(int rate);
const char *seq_lane_ratch_rate_name(int rate);

static inline int seq_lane_ratchet_count(const seq_lane_step_t *c)
{
    int n = (int)(c->ratchet & SEQ_LANE_RATCH_COUNT_MASK);

    return n < 1 ? 1 : (n > 8 ? 8 : n);
}

static inline int seq_lane_ratchet_rate(const seq_lane_step_t *c)
{
    int r = (int)(c->ratchet >> SEQ_LANE_RATCH_RATE_SHIFT);

    return r < (int)SEQ_RATCH_RATE_COUNT ? r : (int)SEQ_RATCH_AUTO;
}

static inline uint8_t seq_lane_ratchet_pack(int count, int rate)
{
    if (count < 1) count = 1;
    if (count > 8) count = 8;
    if (rate < 0 || rate >= (int)SEQ_RATCH_RATE_COUNT) rate = SEQ_RATCH_AUTO;
    return (uint8_t)(count | (rate << SEQ_LANE_RATCH_RATE_SHIFT));
}
const char *seq_lane_playhead_name(int mode);

#endif /* SEQ_LANE_H */
