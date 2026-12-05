#ifndef COMPOSER_UI_CMD_H
#define COMPOSER_UI_CMD_H

/* The one way a screen changes transport/playback state.
 *
 * A mode never calls play_* / seq_* from the UI loop.  It calls ui_cmd_*;
 * the frame installs a sink that turns the op into a cmd_t on the existing
 * control-context ring.  Session edits (CLIPS/PATTERNS/SONG) all travel
 * through ui_cmd_session(), which maps to the CMD_SES_* set.
 *
 * Ops are local to this interface so the UI files do not include rt/cmd.h.
 */

#include <stdint.h>

typedef enum {
    UI_CMD_PLAY_LAUNCH = 0,     /* a = track, b = pattern, c = 1 launch now  */
    /* Session & arranger: a = UI_SES_* op, b/c/d are the payload. */
    UI_CMD_SESSION,
    UI_CMD_SAMPLE_EDIT,         /* a = track, b = op, c = arg                */
    UI_CMD_TEMPO_NUDGE,         /* value = signed BPM delta                 */
    UI_CMD_MUTE_GROUP,          /* a = 16-bit mask, b = CMD_MUTE_* mode     */
    UI_CMD_COUNT
} ui_cmd_op_t;

/* Return 0 when queued, -1 when the ring is full / no sink. */
typedef int (*ui_cmd_fn)(void *user, int op, int a, int b, int c, float value);

void ui_cmd_set_sink(ui_cmd_fn fn, void *user);

/* Session op codes (the UI_SES_* set maps 1:1 to rt/cmd.h CMD_SES_*). */
typedef enum {
    UI_SES_CLIP_LAUNCH = 0,     /* track, a = clip column, b = 1 now         */
    UI_SES_CLIP_STOP,           /* track, b = 1 now                          */
    UI_SES_CLIP_DELETE,         /* track, a = clip column                    */
    UI_SES_CLIP_DUPLICATE,      /* a = src (track<<7)|clip, b = dst pair     */
    UI_SES_CLIP_END_MODE,       /* track, a = clip, b = LOOP/STOP            */
    UI_SES_CLIP_STEPS,          /* track, a = clip, b = steps                */
    UI_SES_CLIP_ZOOM,           /* track, a = clip, b = zoom                 */
    UI_SES_CAPTURE,             /* a = 0xFF next empty, else the pattern     */
    UI_SES_PAT_QUEUE,           /* a = pattern, b = 1 now                    */
    UI_SES_PAT_DELETE,          /* a = pattern                               */
    UI_SES_PAT_DUPLICATE,       /* a = source pattern, b = destination       */
    UI_SES_PAT_LEN_MODE,        /* a = LONGEST/ANCHOR, b = anchor track      */
    UI_SES_PAT_ANCHOR,          /* track                                     */
    UI_SES_SLOT_STAMP,          /* a = slot 1..128, b = pattern, c = reps    */
    UI_SES_SLOT_CLEAR,          /* a = slot 1..128                           */
    UI_SES_LOOP_RANGE,          /* a = start 1..128, b = end 1..128          */
    UI_SES_PLAY_MODE,           /* a = SONG/LOOP                             */
    UI_SES_CUE_SLOT,            /* a = slot 1..128                           */
    UI_SES_SWAP_QUANT,          /* a = INST/BAR/PAT/NOW                      */
    UI_SES_PAT_QUANT,           /* a = 1B/2B/4B/PAT END                      */
    UI_SES_TAIL_MODE,           /* a = RING/CUT                              */
    UI_SES_TEMPO_SYNC,          /* a = LOCK/SONG                             */
    UI_SES_ARM,                 /* a = deck 0/1, b = 1 disarm                */
    UI_SES_FOCUS,               /* track                                     */
    UI_SES_CLIP_NEW,            /* track, a = empty clip column, b = 1 now   */
    UI_SES_COUNT
} ui_ses_op_t;

/* One entry point for the three session sections: op = ui_ses_op_t,
 * track = T01..T16 index (-1 when the op is not per track), a/b the two
 * payload words.  UI_SES_SLOT_STAMP packs b = (repetitions << 8) | pattern
 * so the slot, pattern and repeat count all fit one command. */
int ui_cmd_session(int op, int track, int a, int b);

int ui_cmd_mute_group(uint16_t mask, int mode);

/* True for a few draws after a command could not be queued; the screen
 * draws a "BUSY" badge. */
int ui_cmd_busy_tick(void);

#endif /* COMPOSER_UI_CMD_H */
