#ifndef RT_CMD_H
#define RT_CMD_H

/* Single-producer single-consumer command ring.  The UI pushes,
 * the audio callback drains at most 64 per block.  16-byte commands, 256
 * slots, no locks. */

#include <stdatomic.h>
#include <stdint.h>

#define CMD_RING_SIZE 256

typedef enum {
    CMD_NONE = 0,
    CMD_PARAM_SET,
    CMD_PARAM_LOCK,
    CMD_STEP_REFRESH,
    CMD_TRACK_MUTE,
    CMD_PATTERN_SELECT,
    CMD_ENGINE,
    /* MOD matrix (seq/mod/mod.h): domain = mod_cmd_kind_t, scope = track,
     * index = pin/LFO/env index, a/b = payload words, value = float. */
    CMD_MOD,
    CMD_NOTE_ON,
    CMD_NOTE_OFF,
    CMD_SEQ_START,
    CMD_SEQ_STOP,
    CMD_SEQ_TEMPO,
    CMD_SEQ_LOCATE,
    /* Pattern launch (per-track pattern switching). */
    CMD_PLAY_LAUNCH,        /* scope = track, a = pattern                  */
    CMD_VOICE_MODE,         /* scope = track, a = 0 poly / 1 mono          */
    CMD_FX_APPLY_ALL,       /* Apply the staged project master FX blob      */
    CMD_FX_TRACK_APPLY,     /* apply the staged P2TX track-FX blob          */
    /* Session & arranger: every UI edit of
     * the CLIPS/PATTERNS/SONG sections arrives here and is applied in the
     * sequencer domain.  The UI never mutates playback pointers.
     *   scope = track (0..15) where a command is per track.
     *   a/b   = the two payload words, documented per command. */
    CMD_SES_CLIP_LAUNCH,    /* scope = track, a = clip C001..C128, b = 1 now */
    CMD_SES_CLIP_STOP,      /* scope = track, b = 1 now                     */
    CMD_SES_CLIP_DELETE,    /* scope = track, a = clip                      */
    CMD_SES_CLIP_DUPLICATE, /* a = (src trk<<7)|clip, b = (dst trk<<7)|clip */
    CMD_SES_CLIP_END_MODE,  /* scope = track, a = clip, b = LOOP/STOP       */
    CMD_SES_CLIP_STEPS,     /* scope = track, a = clip, b = steps 1..256    */
    CMD_SES_CLIP_ZOOM,      /* scope = track, a = clip, b = zoom 0..5       */
    CMD_SES_CAPTURE,        /* a = destination pattern slot, 0xFF = next    */
    CMD_SES_PAT_QUEUE,      /* a = pattern, b = 1 now                       */
    CMD_SES_PAT_DELETE,     /* a = pattern                                  */
    CMD_SES_PAT_DUPLICATE,  /* a = source pattern, b = destination pattern  */
    CMD_SES_PAT_LEN_MODE,   /* a = LONGEST/ANCHOR, b = anchor track         */
    CMD_SES_PAT_ANCHOR,     /* scope = track: Set Anchor ON                 */
    CMD_SES_SLOT_STAMP,     /* a = slot 1..128, b = pattern, index = reps   */
    CMD_SES_SLOT_CLEAR,     /* a = slot 1..128                              */
    CMD_SES_LOOP_RANGE,     /* a = loop start slot, b = loop end slot       */
    CMD_SES_PLAY_MODE,      /* a = SONG / LOOP                              */
    CMD_SES_CUE_SLOT,       /* a = standby entry slot 1..128                */
    CMD_SES_SWAP_QUANT,     /* a = INST / 1 BAR / PAT / NOW                 */
    CMD_SES_PAT_QUANT,      /* a = 1B / 2B / 4B / PAT END                   */
    CMD_SES_TAIL_MODE,      /* a = RING / CUT                               */
    CMD_SES_TEMPO_SYNC,     /* a = LOCK / SONG                              */
    CMD_SES_ARM,            /* a = deck 0/1 to hand over, b = 1 disarm      */
    CMD_SES_FOCUS,          /* scope = focused track (view echo)           */
    CMD_SES_CLIP_NEW,       /* scope = track, a = empty clip, b = 1 now     */
    CMD_SAMPLE_EDIT,        /* scope = track, a = op, b = arg               */
    /* Performance/edit commands (backend wrappers; UI may use them). */
    CMD_TAP_TEMPO,          /* pad = now_ms, a = 1 resets the tap history   */
    CMD_TEMPO_NUDGE,        /* value = signed BPM delta (clamped 20..300)   */
    CMD_MUTE_GROUP,         /* a = 16-bit track mask, b = CMD_MUTE_MODE_*   */
    CMD_TRACK_SNAPSHOT,     /* scope = track, applies g_cue_snap[scope]     */
    CMD_SES_CLIP_ENSURE     /* scope = track: give it a clip if it has none */
} cmd_type_t;

/* CMD_MUTE_GROUP modes: replace / add (OR) / remove (AND NOT) edit the
 * project's muted flags (with undo).  AUDIBLE only mirrors the MIX
 * effective audibility (mute ^ momentary, then solo) to the sequencer: it
 * sets every track's sequencer mute to its mask bit and never touches the
 * project or the undo stack, so a solo cannot leak into the saved mutes. */
#define CMD_MUTE_SET     0
#define CMD_MUTE_OR      1
#define CMD_MUTE_CLEAR   2
#define CMD_MUTE_AUDIBLE 3

/* CMD_PARAM_SET domains.  0 is the engine parameter (scope = track).
 * 6 is the global master FX space (scope = CMD_SCOPE_GLOBAL); its address is
 * a FX_PARAM_GLOB_* id, not a unified model/param.h address. */
#define CMD_DOMAIN_ENGINE   0
#define CMD_DOMAIN_LEVEL    1
#define CMD_DOMAIN_PAN      2
#define CMD_DOMAIN_SEND_A   3
#define CMD_DOMAIN_SEND_B   4
#define CMD_DOMAIN_ALL_OFF  5
#define CMD_DOMAIN_FX       6
#define CMD_DOMAIN_TRACK_COMP 7   /* scope = track, value = comp amount 0..1 */
#define CMD_DOMAIN_SEND_C     8   /* scope = track, value = send C level 0..1 */
#define CMD_DOMAIN_FILTER     9   /* scope = track, a = dsp filter id 0..14 */
#define CMD_DOMAIN_SEND_POST  10  /* scope = track, value 0 = sends before the fader, 1 = after (W-16) */
#define CMD_SCOPE_GLOBAL    0xFF

/* CMD_PLAY_LAUNCH / CMD_SES_CLIP_LAUNCH / CMD_SES_PAT_QUEUE / CMD_SES_ARM:
 * b bit 0 means "now" (bypass the quantum). */
#define CMD_PLAY_NOW        0x0001u
#define CMD_SES_NOW         0x0001u

typedef struct {
    uint8_t type;
    uint8_t scope;
    uint8_t domain;
    uint8_t index;
    uint16_t a;
    uint16_t b;
    float value;
    uint32_t pad;
} cmd_t;

typedef struct {
    cmd_t slot[CMD_RING_SIZE];
    _Atomic uint32_t head;
    _Atomic uint32_t tail;
} cmd_ring_t;

void cmd_ring_init(cmd_ring_t *r);
int cmd_push(cmd_ring_t *r, const cmd_t *c);   /* 0 ok, -1 full          */
int cmd_pop(cmd_ring_t *r, cmd_t *c);          /* 0 ok, -1 empty         */
uint32_t cmd_pending(const cmd_ring_t *r);

static inline uint32_t cmd_ring_pending(const cmd_ring_t *r)
{
    uint32_t head, tail;

    if (!r) return 0u;
    tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    head = atomic_load_explicit(&r->head, memory_order_acquire);
    return head - tail;
}

#endif
