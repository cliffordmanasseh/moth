#ifndef ENGINE_ENGINES_FM_H
#define ENGINE_ENGINES_FM_H

/* FM engine: the algorithm table is the single source of truth.
 *
 * The engine renders from this table (engine/engines/fm.c builds the voice
 * routing from it), the X/Y macro reads the carrier masks
 * (apps/composer/patch/fm_xy.c) and the UI screens read the routing
 * (engine/engine_ui.h).  Nothing else may keep its own copy of the
 * topologies.
 *
 * Operators are numbered 0..3 (panel 1..4).  mod[dst][src] is nonzero when
 * operator src modulates operator dst; carriers bit i is set when operator
 * i is heard directly; feedback names the one operator that feeds itself
 * (FM_FB_NONE when the algorithm has no feedback path); order packs the
 * per-sample evaluation order as four 2-bit operator indices, first step
 * in the low bits, so every modulator is computed before the operator it
 * feeds.
 *
 * Algorithms 0..7 are the original four-operator topologies and keep their
 * numbers and exact behaviour; 8..15 were added with the 2-op mode's
 * removal (always four operators, sixteen algorithms). */

#include <stdint.h>
#include <stddef.h>

#define FM_ALGORITHM_COUNT 16
#define FM_FB_NONE 0xFFu

/* op at evaluation step k is (order >> (2 * k)) & 3. */
#define FM_ORDER(a, b, c, d) \
    ((uint8_t)((a) | ((b) << 2) | ((c) << 4) | ((d) << 6)))

/* The sixteen algorithms, one list, expanded twice: engine/engines/fm.c
 * builds the fm_algorithms[] data table (below) and the sixteen
 * register-resident render loops from these same rows, so the data and
 * the DSP can never drift apart.
 *
 * Each row: index, carrier mask (decimal, bit i = operator i is heard),
 * then the four evaluation steps in dependency order: (operator,
 * modulator-source mask).  A step mask bit s set (s = 0..3) = operator s
 * modulates that step's operator; bit 0x10 set = this step's operator is
 * the algorithm's feedback operator (it feeds itself).  The first-listed
 * step runs first each sample, so every modulator is computed before the
 * operator it feeds.
 *
 * Rows 0..7 are the original four-operator topologies and keep their
 * numbers and exact behaviour.  Rows 8..15 extend the set: a reversed
 * serial chain, two parallel stacks, one modulator feeding three
 * carriers, a shared-modulator pair, a serial chain with a mid carrier
 * tap, a stack plus an extra modulator, a feedback pair over additive
 * carriers, and a cross-feeding modulator. */
#define FM_ALGORITHM_LIST_X                                              \
    /* 0: 4 -> 3 -> 2 -> 1 */                                            \
    FM_ALG(0,  1,  3, 0x10, 2, 0x8, 1, 0x4, 0, 0x2)                       \
    /* 1: 4 -> 3, 2 -> 1 */                                              \
    FM_ALG(1,  5,  3, 0x10, 2, 0x8, 1, 0x0, 0, 0x2)                       \
    /* 2: 4, 3, 2 -> 1 */                                                \
    FM_ALG(2,  1,  3, 0x10, 2, 0x0, 1, 0x0, 0, 0xE)                       \
    /* 3: 4, 3 -> 2 -> 1 */                                              \
    FM_ALG(3,  1,  3, 0x10, 2, 0xC, 1, 0x4, 0, 0x2)                       \
    /* 4: 4 -> 3 -> 2, 4 -> 1 */                                         \
    FM_ALG(4,  3,  3, 0x10, 2, 0x8, 1, 0x4, 0, 0x8)                       \
    /* 5: 3 -> 4 -> 1, 2 -> 1 */                                         \
    FM_ALG(5,  1,  2, 0x0, 3, 0x14, 1, 0x0, 0, 0xA)                       \
    /* 6: 4 -> 3, 3, 2 -> 1 */                                           \
    FM_ALG(6,  1,  3, 0x10, 2, 0x8, 1, 0x0, 0, 0x6)                       \
    /* 7: additive 1 + 2 + 3 + 4 */                                      \
    FM_ALG(7,  15, 3, 0x10, 2, 0x0, 1, 0x0, 0, 0x0)                       \
    /* 8: 1 -> 2 -> 3 -> 4 (reversed serial chain) */                     \
    FM_ALG(8,  8,  0, 0x10, 1, 0x1, 2, 0x2, 3, 0x4)                       \
    /* 9: 1 -> 2, 3 -> 4 (two parallel stacks) */                          \
    FM_ALG(9,  10, 0, 0x10, 2, 0x0, 1, 0x1, 3, 0x4)                       \
    /* 10: 4 -> 1, 4 -> 2, 4 -> 3 (one modulator, three carriers) */      \
    FM_ALG(10, 7,  3, 0x10, 2, 0x8, 1, 0x8, 0, 0x8)                       \
    /* 11: 4 -> 3, 3 -> 1, 4 -> 2 (shared-modulator pair) */              \
    FM_ALG(11, 3,  3, 0x10, 2, 0x8, 0, 0x4, 1, 0x8)                       \
    /* 12: 4 -> 3 -> 2 -> 1 with 2 a mid carrier tap */                   \
    FM_ALG(12, 3,  3, 0x10, 2, 0x8, 1, 0x4, 0, 0x2)                       \
    /* 13: 4 -> 2, 2 -> 1, 3 -> 1 (stack plus an extra modulator) */      \
    FM_ALG(13, 1,  3, 0x10, 2, 0x0, 1, 0x8, 0, 0x6)                       \
    /* 14: 2 -> 1 with feedback on 2, 3 and 4 additive */                  \
    FM_ALG(14, 13, 1, 0x10, 0, 0x2, 2, 0x0, 3, 0x0)                       \
    /* 15: 2 -> 1, 4 -> 3, 2 -> 3 (a modulator cross-feeding) */          \
    FM_ALG(15, 5,  1, 0x10, 3, 0x0, 2, 0xA, 0, 0x2)

typedef struct {
    uint8_t mod[4][4];   /* mod[dst][src] */
    uint8_t carriers;    /* bit mask */
    uint8_t feedback;    /* operator index, or FM_FB_NONE */
    uint8_t order;       /* FM_ORDER(a, b, c, d) */
} fm_algorithm_t;

/* Defined in engine/engines/fm.c from FM_ALGORITHM_LIST_X. */
extern const fm_algorithm_t fm_algorithms[FM_ALGORITHM_COUNT];

static inline int fm_algorithm_count(void)
{
    return FM_ALGORITHM_COUNT;
}

/* Bit i set = operator i is a carrier.  Out-of-range algorithms clamp. */
static inline uint8_t fm_algorithm_carrier_mask(int alg)
{
    if (alg < 0) alg = 0;
    if (alg >= FM_ALGORITHM_COUNT) alg = FM_ALGORITHM_COUNT - 1;
    return fm_algorithms[alg].carriers;
}

/* FM envelope extension: the FM ENVELOPE SOUND page's ten targets.
 *
 * ENGINE_MAX_PARAMS is 37 and the FM engine already uses 35 ids, so the
 * envelope page's ~95 values cannot become engine parameters.  They live
 * in an engine-owned per-track extension table instead (fm.c,
 * fm_envx[]), PACKED to bytes and 16-bit words (the knobs resolve to
 * 0..255 anyway) so sixteen tracks cost 1.6 KiB of SDRAM rather than
 * 4.3 KiB of floats.  Per-operator velocity lives here too: it replaces
 * the removed global velocity parameter, same (1-q+q*vel) curve.
 *
 * The channel into the engine is the one spare parameter, "env_slot" (id
 * 35): the UI writes the track's own index through the normal parameter
 * path, fm_track_prepare() reads it to find the track's extension slot,
 * and the write doubles as the epoch poke that rebuilds the cache after
 * an extension edit.  A cleared table (zero bytes) is the neutral
 * default: pitch envelopes off, global amp passthrough, snaps linear,
 * stretch 1x, velocity off.
 *
 * Persistence: fm_env_export()/fm_env_import() move the packed table as
 * a versioned blob (fm_env_blob_t); projects and presets store it in
 * their per-track extension block and import() sanitises every field
 * (clamps; the packed types cannot carry NaN).  There are no old
 * projects, so the blob is simply version 1 with no compatibility path.
 */

#define FMENV_TARGETS 10

enum {
    FMENV_OP1_AMP = 0,
    FMENV_OP2_AMP,
    FMENV_OP3_AMP,
    FMENV_OP4_AMP,
    FMENV_OP1_PITCH,
    FMENV_OP2_PITCH,
    FMENV_OP3_PITCH,
    FMENV_OP4_PITCH,
    FMENV_GLOBAL_AMP,
    FMENV_GLOBAL_PITCH
};

/* One envelope target's ADSR slot in the extension, 0..5: OP1..OP4 pitch,
 * global amp, global pitch.  Targets 0..3 have no extension ADSR (they use
 * the engine parameters attack1..4 etc.). */
static inline int fm_env_adr_index(int target)
{
    if (target >= FMENV_OP1_PITCH && target <= FMENV_OP4_PITCH)
        return target - FMENV_OP1_PITCH;
    if (target == FMENV_GLOBAL_AMP) return 4;
    if (target == FMENV_GLOBAL_PITCH) return 5;
    return -1;
}

/* Shape and ADSR fields, shared by all ten targets.  All values are in
 * user units at this API; the storage quantises. */
enum {
    FMENV_A = 0,        /* attack, s; 0 = instant (and off at S=0)      */
    FMENV_D,            /* decay, s                                     */
    FMENV_S,            /* sustain, 0..1                                */
    FMENV_R,            /* release, s                                   */
    FMENV_PRE,          /* pre-delay before the envelope starts, s     */
    FMENV_ATK_SNAP,     /* attack curve, 0 snappy .. 1 convex, 0.5 lin  */
    FMENV_REL_SNAP,     /* decay/release curve, 0 snappy, 0.5 neutral  */
    FMENV_STRETCH,      /* time scale, 0.25x .. 4x, 1 neutral           */
    FMENV_INVERT,       /* polarity flip, 0/1                           */
    FMENV_FIELD_COUNT
};

/* Ranges the UI steps in (seconds / 0..1). */
#define FMENV_A_MIN      0.0f
#define FMENV_A_MAX      4.0f
#define FMENV_D_MIN      0.001f
#define FMENV_D_MAX      8.0f
#define FMENV_S_MIN      0.0f
#define FMENV_S_MAX      1.0f
#define FMENV_R_MIN      0.001f
#define FMENV_R_MAX      8.0f
#define FMENV_PRE_MIN    0.0f
#define FMENV_PRE_MAX    0.5f
#define FMENV_SNAP_MIN   0.0f
#define FMENV_SNAP_MAX   1.0f
#define FMENV_STR_MIN    0.25f
#define FMENV_STR_MAX    4.0f
#define FMENV_VEL_MAX    1.0f

/* The stored blob: one version byte plus the packed table (see fm.c for
 * the layout).  The model keeps a generous per-track block (128 B) and
 * memcpys this blob into it. */
#define FM_ENV_BLOB_VERSION 1u
#define FM_ENV_BLOB_BYTES   104

/* Write one field of one target's envelope (user units; clamped and
 * quantised to the stored range).  Track -1..15.  Reads answer the
 * current value. */
void fm_env_set(int track, int target, int field, float value);
float fm_env_get(int track, int target, int field);

/* Per-operator amplitude velocity, 0..1 (0 = off, the default).  Packed
 * extension values; they replace the old global velocity parameter. */
void fm_env_set_op_vel(int track, int op, float value);
float fm_env_get_op_vel(int track, int op);

/* Reset every extension value of one track (or all tracks). */
void fm_env_reset(int track);
void fm_env_reset_all(void);

/* Persistence: copy the packed table out / in.  import() sanitises every
 * field (clamp to the stored range) and resets the target to neutral on
 * a wrong version or size.  Returns 0 on success, -1 on a bad input. */
int fm_env_export(int track, uint8_t *buf, int len);
int fm_env_import(int track, const uint8_t *buf, int len);

#ifdef SIM_BUILD
/* Simulator test harness only: the live envelope extension for a track. */
const void *fm_env_sim_state(int track, size_t *n);
#endif

/* Bind a track's FM_ENV_SLOT parameter to its track index so each FM
 * track reads its own fm_envx[track] slot instead of sharing slot 0. */
void fm_bind_track_slot(float *params, float *params_target, int track);


#endif /* ENGINE_ENGINES_FM_H */
