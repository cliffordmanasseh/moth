#ifndef COMPOSER_UI_SOUND_H
#define COMPOSER_UI_SOUND_H

/* SOUND mode.
 *
 * Screen: one parameter page built from the engine's own table
 * (engine_param_info: name, range, unit, kind).  Item 0 of the list is the
 * track's ENGINE, so the engine is selectable on page 0; items 1..N are
 * every parameter of that engine in table order, nine per page.
 *   A / B           highlight up / down (scrolls to the next page)
 *   Shift + A / B   previous / next page
 *   encoder         change the highlighted value (Shift = x10 coarse)
 *   encoder push    no-op on a value, confirms an engine change
 *   Shift + push    reset the value to the engine default
 *
 * Grid:
 *   rows 0-1       16 preset slots for this track (one 1x2 column per slot)
 *                  tap = load, Save + tap = store; empty slots stay dark
 *   rows 2-7       audition keyboard locked to the project scale: synth
 *                  tracks use the isomorphic layout; drum tracks put their
 *                  16 lanes on the bottom two rows, one pad per lane.
 *
 * Knobs keep their printed legends: a knob turn edits the
 * engine parameter that the legend names, found by name in the engine's own
 * table, so no engine gets a hand-written knob page.  Knobs the frame owns
 * (master, tempo, level/pan, sends, chance, length, ...) are not touched here.
 *
 * The mode never calls the engine directly.  It writes the project's copy of
 * the sound (proj_track_t.param[]) and reports each change to the frame
 * through the sinks below; the frame turns them into CMD_PARAM_SET /
 * CMD_ENGINE / CMD_NOTE_ON|OFF, which is the existing audio path.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* The shared frame contract (ui_mode.h) owns ui_ctx_t, UI_BTN_*, the LED
 * byte and the small screen helpers; the frame calls the six ui_sound_*
 * entry points declared below. */
#include "ui_mode.h"
#include "model/preset_lib.h"

#define UI_SOUND_ROWS        4   /* values on one Big Type page */
#define UI_SOUND_SLOTS      16   /* preset pads per track */

/* The FM ENVELOPE page's virtual cells, as ui_sound_cell_param()
 * answers them: the target-dependent row 1/2 controls, the velocity row
 * and the patch randomizer.  The wavetable ENVELOPES page and the sample
 * engine's SHAPE & ENV use the same cells
 * (same layout, different engine); env_engine() picks the values behind
 * them.  They resolve to engine parameters when the target's envelope is
 * the engine's own (FM OP1..OP4 AMP, wavetable AMP, the sample
 * engine's AMP and its target-switched set) and to the engine's envelope
 * extension otherwise.  SND_ENV_PRE is the fifth cell: pre-delay on the FM
 * and wavetable pages, and the HOLD stage of the sample engine's AHDSR.
 * The overlays match their knobs on these ids.
 *
 * NOTE: these ids are NEGATIVE and DESCENDING (PRE -12 .. INVERT -16),
 * so a per-knob field table must be indexed [SND_ENV_PRE - id]:
 * [id - SND_ENV_PRE] is negative and read out of bounds (the bug that
 * made K6 edit the release and K1..K3 all edit the attack). */
#define SND_ENV_TGT (-7)     /* K4:  which envelope rows 1-2 edit          */
#define SND_ENV_A    (-8)     /* K0:  attack of the target                 */
#define SND_ENV_D    (-9)     /* K1:  decay                               */
#define SND_ENV_S    (-10)    /* K2:  sustain                             */
#define SND_ENV_R    (-11)    /* K3:  release                             */
#define SND_ENV_PRE  (-12)    /* K5:  pre-delay before the envelope starts */
#define SND_ENV_SNA  (-13)    /* K6:  attack curve, snappy .. convex      */
#define SND_ENV_SNR  (-14)    /* K7:  decay/release curve                 */
#define SND_ENV_STR  (-15)    /* K8:  time scale, 0.25x .. 4x             */
#define SND_ENV_INV  (-16)    /* K9:  polarity flip                       */
#define SND_ENV_VEL  (-17)    /* K10..K13: OPn amplitude velocity         */
#define SND_RAND     (-18)    /* K14: one step = one complete new patch   */

/* Live-audio sinks.  The frame installs them once; `user` is its own state
 * (for example the command ring).  All of them run in the UI context. */
typedef void (*ui_sound_param_fn)(void *user, int track, int id, float value);
typedef void (*ui_sound_engine_fn)(void *user, int track, int type);
typedef void (*ui_sound_note_fn)(void *user, int track, int note, int vel,
                                 int on);

void ui_sound_set_sinks(ui_sound_param_fn param, ui_sound_engine_fn engine,
                        ui_sound_note_fn note, void *user);

typedef void (*ui_sound_voice_fn)(void *user, int track, int mode);
void ui_sound_set_voice_sink(ui_sound_voice_fn fn, void *user);

/* Channel preset sinks for Page 2 (PRESETS): Filter, per-track MOD, track
 * Insert FX and the synth track gate (armed = 1 after clicking INIT or a
 * preset). */
typedef struct {
    void *user;
    void (*filter_get)(void *user, int track, float out[DSP_FILTER_PARAMS]);
    void (*filter_set)(void *user, int track, const float in[DSP_FILTER_PARAMS]);
    void (*mod_get)(void *user, int track, mod_track_preset_t *out);
    void (*mod_set)(void *user, int track, const mod_track_preset_t *in);
    void (*ins_get)(void *user, int track, uint8_t *type, uint8_t *bypass,
                    float p[FX_INS_PARAM_MAX]);
    /* Returns 0 on success, < 0 if an insert pool is full or invalid. */
    int (*ins_set)(void *user, int track, uint8_t type, uint8_t bypass,
                   const float p[FX_INS_PARAM_MAX]);
    void (*gate)(void *user, int track, int armed);
} ui_sound_channel_sinks_t;

void ui_sound_set_channel_sinks(const ui_sound_channel_sinks_t *sinks);
int ui_sound_engine_chosen(int track);
void ui_sound_set_engine_chosen(int track, int chosen);
int ui_sound_preset_chosen(int track);
void ui_sound_set_preset_chosen(int track, int chosen);
/* The flag alone, without the gate sink: for callers that arm many tracks
 * and then push the audibility once (LOAD / CUE switch). */
void ui_sound_mark_preset_chosen(int track, int chosen);
/* Turn a finished deferred preset bank write into the page message
 * (SAVED / CLEARED / SD WRITE ERR).  Called by preset_bank_service() on
 * completion and on ui_sound_enter(). */
void ui_sound_preset_save_poll(void);
int ui_sound_is_preset_page(const ui_ctx_t *c);

/* Project save/load access to the 16-slot bank.  A record is the
 * private slot layout (proj_preset_t), so no conversion is needed. */
int ui_sound_bank_get(int track, int slot, proj_preset_t *out);
int ui_sound_bank_set(int track, int slot, const proj_preset_t *in);

void ui_sound_enter(ui_ctx_t *c);
/* Release every held audition keyboard note on its original track (midi-1). */
void ui_sound_release_all(void);
/* A frame page change cancels an open Rule E list (NEXT with the engine list
 * open used to leave the list on screen). */
void ui_sound_leave_choice(ui_ctx_t *c);
/* True while a Rule E list or the preset browser is modal on SOUND. */
int ui_sound_choice_open(void);
void ui_sound_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_sound_button(ui_ctx_t *c, int btn, bool down);
void ui_sound_encoder(ui_ctx_t *c, int delta);
void ui_sound_draw(ui_ctx_t *c);
void ui_sound_leds(ui_ctx_t *c, uint8_t led[8][16]);

/* The board: frame page 1 is the START page, the engine selector (no knob
 * board); the pages after it are the parameter banks in the physical 3x5
 * knob layout.  The FM and wavetable engines have three pages (START,
 * CORE, ENV); the sample
 * engine has four (START, RACK, PLAY & CHOP, SHAPE & ENV); the other
 * engines keep the generic SOURCE/FILTER/AMP/FX banks.  The frame's header
 * wants the page count; the host test checks the plan without redrawing. */
int ui_sound_page_count(const ui_ctx_t *c);
/* Section of a bank: 0..3 = SOURCE, FILTER, AMP, FX (the generic engines);
 * 4 = CORE (the FM/WT/ADD core page); 5 = ENV (the FM/WT/ADD envelope
 * page); 6..8 = RACK, PLAY & CHOP and SHAPE & ENV (the sample engine). */
int ui_sound_bank_section(const ui_ctx_t *c, int bank);
const char *ui_sound_bank_name(const ui_ctx_t *c, int bank);
/* Parameter on a cell of a bank: a real id, SND_VOICES (-4), -5 for a
 * reserved blank cell (the removed ENGINE spot) or -1 for an empty cell.
 * The engine has no bank cell: it is chosen on the START page. */
int ui_sound_cell_param(const ui_ctx_t *c, int bank, int knob);
/* Encoded bank * 16 + knob for a parameter, or -1 when this engine has no
 * cell for it. */
int ui_sound_cell_of_param(const ui_ctx_t *c, int id);
/* First mapped cell of a bank (the highlight after a bank move). */
int ui_sound_first_cell(const ui_ctx_t *c, int bank);
/* The complete value string for a parameter, exactly as the board draws
 * it (no pixel truncation). */
#define UI_SOUND_HAS_VALUE_TEXT 1
int ui_sound_value_text(const ui_ctx_t *c, int pid, char *out, size_t cap);
/* The label the board draws (whole, never mid-word cut). */
#define UI_SOUND_HAS_LABEL_TEXT 1
int ui_sound_label_text(const ui_ctx_t *c, int pid, char *out, size_t cap);
/* Turn a printed knob on the board: edits the parameter on that cell of the
 * current bank.  Shift never re-maps a knob; it makes the detent 10% of the
 * range (ui_shift.h).  Returns 1 when the cell holds a parameter. */
int ui_sound_knob(ui_ctx_t *c, int knob, int delta, int shift);
/* The clicky encoder's turn on the highlighted board cell: 1 when that turn
 * is a value edit that should arm the frame's value takeover (so the same
 * knob overlay / strip shows, exactly as a printed knob).  Navigation (the
 * START page, the sample rack row, an open menu) and blank cells answer 0. */
int ui_sound_encoder_takeover_cell(const ui_ctx_t *c, int cell);
int ui_sound_cell_is_choice(const ui_ctx_t *c, int cell);
/* The FM core page: the one board page where every physical knob, K0 and K5
 * included, belongs to the FM engine instead of the frame's VOL/TEMPO.
 * The frame's knob dispatch asks this before routing K0/K5 to the fixed
 * master/tempo pair; the caller owns the mode and overlay checks. */
int ui_sound_core_page(const ui_ctx_t *c);
/* Is the printed knob's cell a discrete engine parameter (a selector such
 * as FM ALGORITHM)?  Discrete selectors jump at the first detent: the
 * frame's soft-takeover pickup would read as a dead knob. */
int ui_sound_knob_discrete(const ui_ctx_t *c, int knob);
/* The envelope page (SOUND page 3, bank 1) of the FM and wavetable
 * engines, and the sample engine's SHAPE & ENV (SOUND page 4,
 * bank 2): every one of them owns all fifteen knobs the same way. */
int ui_sound_env_page(const ui_ctx_t *c);
/* Which engine owns the ENVELOPES page: 0 none, 1 FM, 2 wavetable,
 * 3 sample. */
int ui_sound_env_engine(const ui_ctx_t *c);
/* The selected target index, the target count and the names the overlay
 * prints. */
int ui_sound_env_target(const ui_ctx_t *c);
int ui_sound_env_target_count(const ui_ctx_t *c);
const char *ui_sound_env_target_name(const ui_ctx_t *c, int target);
/* One stored field of the target's envelope, in user units (the extension
 * behind the TARGET-switched rows of the page). */
float ui_sound_env_field(const ui_ctx_t *c, int target, int field);
/* How many patches the randomizer has generated (FM: a count, the
 * wavetable: the current step S 0..100). */
int ui_sound_env_rand_count(int track);
/* The board as 15 knob slots (labels, values, norms) for the frame's slot
 * strip and the takeover. */
void ui_sound_knob_map(const ui_ctx_t *c, ui_knob_slot_t out[15]);
/* The project's copy of one engine parameter (native units). */
float ui_sound_value(const ui_ctx_t *c, int id);
/* Preset slot: 0 = empty, 1 = stored. */
int ui_sound_slot_used(int track, int slot);
const char *ui_sound_preset_name(int track, int slot);
/* Older name used by the preset browser and its tests. */
static inline const char *ui_sound_slot_name(int track, int slot)
{
    return ui_sound_preset_name(track, slot);
}

/* Test hook: forget every stored preset and the held state. */
void ui_sound_reset(void);

#endif /* COMPOSER_UI_SOUND_H */
