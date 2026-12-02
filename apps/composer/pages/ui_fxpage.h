#ifndef COMPOSER_UI_FXPAGE_H
#define COMPOSER_UI_FXPAGE_H

/* FX section (View/Master FX): the 2-level Clicky Encoder carousel and the
 * direct 3x5 dial boards of the FX section.
 *
 *   CAROUSEL_1  INSERT FX -> CAROUSEL_2 | DUCKER | REVERB | DELAY -> PARAMS
 *   CAROUSEL_2  00 EMPTY + fifteen insert cartridges
 *   PARAMS      the active board fills the 15 physical knobs; Row 1 Col 5 is
 *               always DRY / WET.  Empty slots are dimmed and ignore input.
 *
 * The page never writes live DSP state.  Every edit, insert load/unload,
 * bypass and reset is a ui_fx_cmd_t handed to the frame's FX command sink.
 * The frame maps board/slot to the DSP command space; when the ui/fx-dsp
 * branch lands only that mapping changes.
 */

#include "ui_sound.h"   /* ui_ctx_t */

#include "rt/telemetry.h"

#define UI_FX_TRACKS 16

typedef enum {
    UI_FX_BOARD_NONE = 0,
    UI_FX_BOARD_DUCKER,
    UI_FX_BOARD_REVERB,
    UI_FX_BOARD_DELAY,
    /* Fifteen insert boards, in CAROUSEL_2 order 01..15. */
    UI_FX_BOARD_SLAP,
    UI_FX_BOARD_RESONATOR,
    UI_FX_BOARD_CHORUS,
    UI_FX_BOARD_LIQUID,
    UI_FX_BOARD_SHATTER,
    UI_FX_BOARD_WAVEFOLDER,
    UI_FX_BOARD_BITCRUSH,
    UI_FX_BOARD_OVERDRIVE,
    UI_FX_BOARD_PHASER,
    UI_FX_BOARD_RINGMOD,
    UI_FX_BOARD_FREQSHIFT,
    UI_FX_BOARD_FORMANT,
    UI_FX_BOARD_MELT,
    UI_FX_BOARD_DROPOUT,
    UI_FX_BOARD_RECTIFIER,
    UI_FX_BOARD_COUNT
} ui_fx_board_t;

#define UI_FX_INSERT_COUNT 16          /* 00 EMPTY + 01..15 */
#define UI_FX_INSERT_BOARD(i) \
    ((i) <= 0 ? UI_FX_BOARD_NONE : (ui_fx_board_t)((i) + UI_FX_BOARD_DELAY))

typedef enum {
    UI_FX_OP_SET = 0,      /* one parameter value                       */
    UI_FX_OP_LOAD,         /* load/release the per-track insert (board) */
    UI_FX_OP_BYPASS,       /* toggle the effect/section bypass          */
    UI_FX_OP_INIT          /* reset the active board to its defaults    */
} ui_fx_op_t;

typedef struct {
    uint8_t op;            /* ui_fx_op_t */
    uint8_t board;         /* ui_fx_board_t */
    uint8_t slot;          /* 0..14 parameter tile, 255 when unused */
    uint8_t track;         /* 0..15 for per-track boards */
    float value;
} ui_fx_cmd_t;

/* The frame's FX command sink.  `command` is required; the getters are
 * optional read-only snapshots used when the page opens or the track
 * changes.  No getter ever writes DSP state. */
typedef int (*ui_fx_cmd_fn)(void *user, const ui_fx_cmd_t *cmd);
typedef int (*ui_fx_get_fn)(void *user, int board, int slot, int track,
                             float *out);
typedef int (*ui_fx_pool_fn)(void *user, int board, int *used, int *cap);
typedef int (*ui_fx_insert_fn)(void *user, int track);
typedef int (*ui_fx_bypass_fn)(void *user);

typedef struct {
    ui_fx_cmd_fn command;
    ui_fx_get_fn get;
    ui_fx_pool_fn pool;
    ui_fx_insert_fn insert_type;
    ui_fx_bypass_fn bypass;
    /* Optional: the DSP's default for a slot, in board units (same
     * conversion as `get`).  -1 = use the board table's default. */
    ui_fx_get_fn get_default;
} ui_fxpage_sinks_t;

void ui_fxpage_set_sinks(const ui_fxpage_sinks_t *sinks, void *user);

/* Screen contract (the shared frame). */
void ui_fxpage_enter(ui_ctx_t *c);
/* The selected track changed while the section is open: show that track's
 * FX without leaving the current level. */
void ui_fxpage_follow_track(ui_ctx_t *c, int track);
void ui_fxpage_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_fxpage_button(ui_ctx_t *c, int btn, bool down);
void ui_fxpage_encoder(ui_ctx_t *c, int delta);
void ui_fxpage_draw(ui_ctx_t *c);
void ui_fxpage_leds(ui_ctx_t *c, uint8_t led[8][16]);
int  ui_fxpage_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_fxpage_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

/* Page flow: 0 CAROUSEL_1, 1 CAROUSEL_2, 2 PARAMS. */
int ui_fxpage_page_count(void);
int ui_fxpage_page_first(int page);
int ui_fxpage_step(ui_ctx_t *c, int dir);
void ui_fxpage_back(ui_ctx_t *c);
int ui_fxpage_clear(ui_ctx_t *c);

/* State and table accessors, for the frame and the host tests. */
int ui_fxpage_level(void);                 /* 0/1/2, above                */
int ui_fxpage_root(void);                  /* 0 INSERT, 1 DUCKER, 2 REV, 3 DLY */
int ui_fxpage_c2_index(void);              /* 0..15                       */
int ui_fxpage_active_board(void);          /* ui_fx_board_t               */
int ui_fxpage_insert_of(int track);        /* ui_fx_board_t               */
int ui_fxpage_pool_full(void);
int ui_fxpage_bypassed(void);
float ui_fxpage_param(int board, int slot);
float ui_fxpage_param_default(int board, int slot);
int ui_fxpage_slot_populated(int board, int slot);
const char *ui_fxpage_board_name(int board);
const char *ui_fxpage_slot_label(int board, int slot);
int ui_fxpage_slot_text(int board, int slot, float value, char *out,
                        size_t cap);
void ui_fxpage_reset(void);

#endif /* COMPOSER_UI_FXPAGE_H */
