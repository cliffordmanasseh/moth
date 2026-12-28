#ifndef COMPOSER_UI_MODE_H
#define COMPOSER_UI_MODE_H

/* Shared screen/frame interface for the composer modes.
 *
 * The frame owns the header, the four side columns, the A/B highlight
 * conventions and the transport.  It calls exactly the six ui_<mode>_*
 * entry points declared below; this header is the contract between the
 * frame and the modes.
 *
 * Screen coordinates are the composer panel (320 x 240, UI_SCREEN_W/H).  The
 * frame draws the 20 px header; a mode draws only y = 24..240.
 *
 * LEDs use one byte per pad.  0 is off; otherwise bit 7 marks a lit cell,
 * bits 0..3 are the colour index (ui_theme_t.track_colors), bit 5 means
 * bright and bit 6 asks the frame to blink the pad.
 */

#include <stdint.h>
#include "ui/ui_fmt.h"
#include <stdbool.h>
#include <string.h>
#include <stdio.h>

#include "ui/gfx.h"
#include "ui/theme.h"
#include "model/project.h"
#include "model/play.h"
#include "model/session.h"
#include "model/boundary.h"

#ifndef UI_SIZE
#if defined(__arm__)
#define UI_SIZE __attribute__((cold, optimize("Os")))
#else
#define UI_SIZE
#endif
#endif

#define UI_MODE_X      14
#define UI_MODE_RIGHT  308
#define UI_MODE_TOP    24
#define UI_MODE_BOTTOM 240

/* Buttons.  The numeric values are local to this interface; the frame
 * translates its BTN_* ids when it calls ui_<mode>_button(). */
typedef enum {
    UI_BTN_A = 0,       /* screen key A: highlight up */
    UI_BTN_B,           /* screen key B: highlight down */
    UI_BTN_ENC,         /* encoder push */
    UI_BTN_SHIFT,
    UI_BTN_FILL,        /* Fill/Delete */
    UI_BTN_COPY,        /* Copy/Paste */
    UI_BTN_PASTE,       /* frame may synthesise Shift+Copy as this */
    UI_BTN_SAVE,
    UI_BTN_PATTERNS,
    UI_BTN_CLEAR,       /* View key: clear the current page */
    UI_BTN_PLAY,        /* STOP key */
    UI_BTN_PAGE_UP,
    UI_BTN_PAGE_DOWN,
    UI_BTN_COUNT
} ui_btn_t;

typedef struct {
    proj_project_t *p;      /* active project */
    play_t *play;           /* per-track pattern launch, may be NULL in tests */
    ses_t *ses;             /* session engine (CLIPS/PATTERNS/SONG) */

    int mode;               /* UI_MODE_* for the shared session screens */
    int track;              /* selected track 0..15 (side column 16/17) */
    int focus_track;        /* session track pad asked for this track, -1 */
    int shift;              /* Shift currently held */
    int fine;               /* Fine-tune active (encoder hold+turn or toggle) */
    int playing;            /* frame transport state (play->running wins) */
    int blink;              /* frame blink phase 0/1, for screen cursors */
    int bar;                /* 1-based bar for the header/screen */
    int page;               /* mode page, where a mode has pages */
    int step_pages;         /* STEP/AUTOM page count from the pattern */
    int step_first;         /* STEP: first step on the pads            */
    int hl;                 /* highlighted screen row/item */


    const ui_theme_t *theme;
    ui_dl_t *dl;            /* screen display list, may be NULL in tests */
} ui_ctx_t;

/* LED byte helpers. */
#define UI_LED_LIT    0x80u
#define UI_LED_BRIGHT 0x20u
#define UI_LED_BLINK  0x40u

static inline uint8_t ui_led_make(int colour, int bright, int blink)
{
    return (uint8_t)(UI_LED_LIT | ((unsigned)colour & 0x0Fu) |
                     (bright ? UI_LED_BRIGHT : 0u) |
                     (blink ? UI_LED_BLINK : 0u));
}

/* Wrap a menu index for a signed, possibly multi-detent encoder delta.
 * Negative turns must walk backwards by |delta|, not by one. */
static inline int ui_wrap_index(int v, int n)
{
    if (n <= 0) return 0;
    v %= n;
    if (v < 0) v += n;
    return v;
}

static inline int ui_led_is_lit(uint8_t v) { return (v & UI_LED_LIT) != 0; }
static inline int ui_led_colour(uint8_t v) { return v & 0x0Fu; }
static inline int ui_led_is_bright(uint8_t v) { return (v & UI_LED_BRIGHT) != 0; }
static inline int ui_led_is_blink(uint8_t v) { return (v & UI_LED_BLINK) != 0; }

/* Shared screen helpers (implemented out-of-line in ui_mode.c, compiled -Os). */
int ui_mode_clamp(int v, int lo, int hi);
float ui_mode_clampf(float v, float lo, float hi);
void ui_mode_rule(ui_dl_t *dl, const ui_theme_t *t, int y);
void ui_mode_name(ui_dl_t *dl, const ui_theme_t *t,
                  int x, int y, const char *s);
void ui_mode_value(ui_dl_t *dl, const ui_theme_t *t,
                   int x, int y, const char *s);
void ui_mode_hint(ui_dl_t *dl, const ui_theme_t *t, int y, const char *s);

static inline const ui_theme_t *ui_mode_theme(const ui_ctx_t *c)
{
    return (c && c->theme) ? c->theme : ui_theme_bigtype();
}

const ui_theme_t *ui_mode_theme_bt(const ui_ctx_t *c);

/* "BUSY" badge for a command that could not be queued (no sink / ring full).
 * Top-right, above the hero value. */
void ui_mode_busy_badge(ui_dl_t *dl, const ui_theme_t *t);

/* --------------------------------------------------------------------------
 * Design Rule D1 shared big-type layout & encoder-push helpers.
 * Fits cleanly in y = 24..220 between bt_header() and ui_mode_hint()/bt_keys()
 * across 320x240 without full-screen tables or stack buffers > 64 bytes.
 * -------------------------------------------------------------------------- */

typedef struct {
    const char *name;   /* neighbour label / item title (NULL or "" = blank slot) */
    const char *value;  /* optional right-aligned value (NULL or "" = none) */
} ui_mode_row_t;

typedef struct {
    const char *name;   /* cell caption in caps below value */
    const char *value;  /* cell value */
    const char *unit;   /* optional small unit next to value (NULL or "" = none) */
    int active;         /* non-zero marks highlighted cell caption */
    int selected;       /* non-zero inverts the value cell (A/B selection) */
} ui_mode_cell_t;

typedef enum {
    UI_PARAM_CONTINUOUS = 0, /* plain number -> push does nothing */
    UI_PARAM_BOOL,           /* on/off setting -> push toggles */
    UI_PARAM_CHOICE,         /* choice / enum -> push opens choice list */
    UI_PARAM_LIST,           /* list item -> push opens/loads/confirms */
    UI_PARAM_ACTION          /* action row -> push runs it */
} ui_param_kind_t;

typedef enum {
    UI_PUSH_NONE = 0,
    UI_PUSH_TOGGLE_BOOL,     /* caller toggles boolean state */
    UI_PUSH_OPEN_CHOICE,     /* caller opens choice list (turn picks, push confirms) */
    UI_PUSH_CONFIRM,         /* caller opens/loads/confirms/runs item */
    UI_PUSH_RESET_DEFAULT    /* Shift+push -> caller resets to default */
} ui_push_action_t;

void ui_mode_copy_fit(char *out, int cap, const char *src,
                      int font_id, int max_w);

/* Draw the D1 hero section (y = 28..137). */
void ui_mode_hero(ui_dl_t *dl, const ui_theme_t *t,
                  const char *value, const char *unit,
                  const char *name, const char *context);

/* Draw previous 2 and next 2 neighbour rows below the hero (y = 141..206). */
void ui_mode_neighbours(ui_dl_t *dl, const ui_theme_t *t,
                        const ui_mode_row_t prev[2],
                        const ui_mode_row_t next[2]);

/* Draw a 4-row choice window below the hero.  The window always contains
 * the selected option (the engine list used to omit it). */
void ui_mode_choice_window(ui_dl_t *dl, const ui_theme_t *t,
                           const char *const items[4], int n, int sel);

/* Draw up to 4 related labelled cells below the hero (y = 152..197). */
void ui_mode_cells(ui_dl_t *dl, const ui_theme_t *t,
                   const ui_mode_cell_t *cells, int count);
/* Four values per page with exactly one selected (A/B): the selected value
 * cell is inverted the same way on every screen. */
void ui_mode_value_page(ui_dl_t *dl, const ui_theme_t *t,
                        const ui_mode_cell_t *cells, int count, int selected);

/* Shared choice-list view for encoder rule E: turn picks, push confirms. */
void ui_mode_choice(ui_dl_t *dl, const ui_theme_t *t,
                    const char *title, const char *const *labels,
                    int count, int selected);

/* Uniform encoder push dispatcher for Rule E (Push = SELECT):
 *   Shift+push -> UI_PUSH_RESET_DEFAULT
 *   continuous -> UI_PUSH_NONE (plain number does nothing)
 *   bool       -> UI_PUSH_TOGGLE_BOOL
 *   choice     -> UI_PUSH_OPEN_CHOICE (turn picks, push confirms)
 *   list/act   -> UI_PUSH_CONFIRM */
static inline ui_push_action_t ui_mode_push_action(ui_param_kind_t kind,
                                                   int shift_held)
{
    if (shift_held) return UI_PUSH_RESET_DEFAULT;
    switch (kind) {
    case UI_PARAM_CONTINUOUS:
        return UI_PUSH_NONE;
    case UI_PARAM_BOOL:
        return UI_PUSH_TOGGLE_BOOL;
    case UI_PARAM_CHOICE:
        return UI_PUSH_OPEN_CHOICE;
    case UI_PARAM_LIST:
    case UI_PARAM_ACTION:
        return UI_PUSH_CONFIRM;
    default:
        return UI_PUSH_NONE;
    }
}

/* Draw a 4-row choice-list selector below the header (y = 28..214), the
 * same window size as the Rule E list. */
void ui_mode_choice_list(ui_dl_t *dl, const ui_theme_t *t,
                         const char *title, const char *pos_str,
                         const char *const items[4], int active_slot);

/* Shared paged row-list drawing helper for UX v2 modes. */
typedef void (*ui_mode_row_fmt_fn)(const void *ctx, int idx,
                                   char *lbl, size_t lcap,
                                   char *val, size_t vcap);

/* K2 contextual knob slot & 15-cell physical overlay (3 rows x 5 cols).
 * Slots 0 (VOL/CUE) and 5 (TEMPO) are fixed by the frame;
 * slots 1..4 and 6..14 belong to the active screen (or SOUND page 1 fallback).
 *
 * A slot also carries the declared range of its cell.  The board names it
 * once through ui_knob_slot_set_range(), and RANDOMIZE/MUTATE (randomize.c)
 * reads the same range back, so the two can never invent different scales. */
typedef struct {
    char label[16];    /* room for the popup's full caption; the tile fits
                        * it with ui_mode_copy_fit */
    char value[20];    /* the exact string the tile and popup both draw */
    float norm;        /* 0..1 normalised fill */
    float ghost_norm;  /* 0..1 physical pot position when has_ghost != 0 */
    float min;         /* declared raw range of the cell */
    float max;
    float step;        /* raw units per detent; 0 = (max-min)/256 */
    uint8_t mapped;    /* 1 = active knob function, 0 = unmapped */
    uint8_t has_ghost; /* 1 = draw pickup ghost marker at ghost_norm */
    int8_t field;      /* active page row/field index, or -1 if no row */
    uint8_t kind;      /* ui_cell_kind_t */
    uint8_t flags;     /* UI_CELL_* */
} ui_knob_slot_t;

/* What a cell is, for RANDOMIZE/MUTATE. */
typedef enum {
    UI_CELL_CONTINUOUS = 0, /* a pot: a random target inside min..max */
    UI_CELL_DISCRETE,       /* a selector: one detent = one table step */
    UI_CELL_ACTION          /* RANDOM/dice: one step runs the engine's own
                             * randomizer; never walked generically */
} ui_cell_kind_t;

/* Cell opt-outs.  These are the controls a page-wide randomizer must never
 * touch: master volume and tempo (the frame's fixed pair), mode/carousel
 * selectors, destructive selectors such as a drum MODEL, and virtual
 * gestures that are not stored values (the FM X/Y macro). */
#define UI_CELL_NO_RAND 0x01u
/* The cell's current value must not be cleared by the page CLEAR action. */
#define UI_CELL_NO_CLEAR 0x02u

extern const int8_t ui_knob_ctx_order[13];

void ui_knob_slot_clear(ui_knob_slot_t *s);
void ui_knob_slot_init15(ui_knob_slot_t out[15]);
void ui_knob_slot_set(ui_knob_slot_t *s, const char *label, const char *value,
                      float norm, int field);

/* The one dial norm rule: a slot's norm is
 * the value's position in its own declared range, (v - min) / (max - min),
 * clamped to 0..1.  Bipolar parameters therefore start at the bottom of the
 * arc (min) and reach the middle at zero; a discrete selector is its index
 * over count - 1.  The arc, the takeover bar and the pickup percentage all
 * read this same norm, and every board fills its slots through
 * ui_knob_slot_set_range() so no board can invent a second scale. */
float ui_knob_norm_range(float value, float min, float max);
/* A continuous knob turn: move `v` by `dnorm` of the range (clamped), but a
 * fine turn (one or two detents) that would cross the parameter's default
 * stops exactly on it, so turning slowly always finds the default.  Fast
 * spins, Shift steps and every other step are unchanged. */
float ui_knob_step_to_default(float v, float min, float max, float def,
                           float dnorm);
void ui_knob_slot_set_range(ui_knob_slot_t *s, const char *label,
                            const char *value, float raw, float min,
                            float max, int field);
/* The same cell with its own detent step and kind (FX boards step 1% of the
 * range, MIX 2%, discrete selectors one table step). */
void ui_knob_slot_set_range_full(ui_knob_slot_t *s, const char *label,
                                 const char *value, float raw, float min,
                                 float max, float step, uint8_t kind,
                                 int field);
int ui_knob_ctx_index(int knob);

/* RANDOMIZE (mutate = 0) and MUTATE (mutate = 1) for the current page.
 * The PATTERNS button calls this: plain = randomize, Shift = mutate.
 * Session pages (CLIPS/PATTERNS/SONG), SETTINGS and the PROJECT overlay are
 * inert.  A page that changes posts one undo step and a toast; an inert page
 * does nothing.
 *
 * The strong definition lives in apps/composer/patch/randomize.c; the weak
 * default is only the placeholder until this file is linked. */
void ui_randomize_page(ui_ctx_t *c, int mutate);

void ui_mode_knob_cell_(ui_dl_t *dl, const ui_theme_t *t, int k,
                        const ui_knob_slot_t *slot, int x0, int y0, int cw,
                        int ch, int selected, int compact);
/* The knob board: every cell is a rotary-dial tile (label top, small
 * hairline 270-degree arc gauge middle, value bottom).  SOUND's page and
 * the long-press Shift map share it. */
void ui_mode_knob_board(ui_dl_t *dl, const ui_theme_t *t,
                        const ui_knob_slot_t slots[15], int active_knob,
                        const char *hero_context, const char *hint);
/* The same board with only the first `rows` (1..3) rows of cells; the area
 * below is left to the page (SESSION draws its clip/pattern views there). */
void ui_mode_knob_board_rows(ui_dl_t *dl, const ui_theme_t *t,
                             const ui_knob_slot_t slots[15], int active_knob,
                             const char *hero_context, const char *hint,
                             int rows);
/* Draw a contiguous band of rows (`first_row..last_row`, 0-indexed in 0..2);
 * rows outside the band are left blank for custom visuals (e.g. waveform). */
void ui_mode_knob_board_band(ui_dl_t *dl, const ui_theme_t *t,
                             const ui_knob_slot_t slots[15], int active_knob,
                             const char *hero_context, const char *hint,
                             int first_row, int last_row);

/* Capture one formatted slot directly from the next ui_mode_knob_board_band()
 * call during ui_build() so ui_popup_build() can reuse the exact tile the page
 * just drew without rebuilding all 15 slots a second time. */
void ui_mode_knob_capture_begin(int knob, ui_knob_slot_t *out);
int  ui_mode_knob_capture_take(void);

/* Draw the K2 contextual knob overlay below the top header (y = 26..216). */
void ui_mode_knob_overlay(ui_dl_t *dl, const ui_theme_t *t,
                          const ui_knob_slot_t slots[15], int active_knob,
                          int show_hero, int shift_held,
                          const char *hero_unit, const char *hero_context);

int ui_step_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int ui_step_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

int ui_autom_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int ui_autom_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

int ui_mix_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int ui_mix_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

#ifdef COMPOSER_FRAME_WEAK_MODES
#define UI_MODE_WEAK __attribute__((weak))
#else
#define UI_MODE_WEAK
#endif

/* Shared page commands.  The frame calls RANDOMIZE (PATTERNS) with mutate=1
 * for Shift and CLEAR (VIEW) on every page.  The defaults below are weak, so
 * RANDOMIZE/MUTATE and the MOD page can replace them without the
 * frame knowing which pages exist.  ui_mod_clear returns 1 when the MOD page
 * handled the clear and 0 when it is not on screen. */
void ui_randomize_page(ui_ctx_t *c, int mutate);
int ui_mod_clear(ui_ctx_t *c);


UI_MODE_WEAK void ui_sound_enter(ui_ctx_t *c);
UI_MODE_WEAK void ui_sound_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
UI_MODE_WEAK void ui_sound_button(ui_ctx_t *c, int btn, bool down);
UI_MODE_WEAK void ui_sound_encoder(ui_ctx_t *c, int delta);
UI_MODE_WEAK void ui_sound_draw(ui_ctx_t *c);
UI_MODE_WEAK void ui_sound_leds(ui_ctx_t *c, uint8_t led[8][16]);

UI_MODE_WEAK void ui_fxpage_enter(ui_ctx_t *c);
UI_MODE_WEAK void ui_fxpage_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
UI_MODE_WEAK void ui_fxpage_button(ui_ctx_t *c, int btn, bool down);
UI_MODE_WEAK void ui_fxpage_encoder(ui_ctx_t *c, int delta);
UI_MODE_WEAK void ui_fxpage_draw(ui_ctx_t *c);
UI_MODE_WEAK void ui_fxpage_leds(ui_ctx_t *c, uint8_t led[8][16]);
UI_MODE_WEAK int  ui_fxpage_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
UI_MODE_WEAK int  ui_fxpage_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

UI_MODE_WEAK void ui_project_enter(ui_ctx_t *c);
UI_MODE_WEAK void ui_project_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
UI_MODE_WEAK void ui_project_button(ui_ctx_t *c, int btn, bool down);
UI_MODE_WEAK void ui_project_encoder(ui_ctx_t *c, int delta);
UI_MODE_WEAK void ui_project_draw(ui_ctx_t *c);
UI_MODE_WEAK void ui_project_leds(ui_ctx_t *c, uint8_t led[8][16]);
UI_MODE_WEAK int  ui_project_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
UI_MODE_WEAK int  ui_project_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

/* The five settings pages (column 18 R1..R5); see ui_settings.h. */
#define UI_SETTINGS_MODE_OPS(name) \
    UI_MODE_WEAK void name##_enter(ui_ctx_t *c); \
    UI_MODE_WEAK void name##_pad(ui_ctx_t *c, int row, int col, int vel, bool down); \
    UI_MODE_WEAK void name##_button(ui_ctx_t *c, int btn, bool down); \
    UI_MODE_WEAK void name##_encoder(ui_ctx_t *c, int delta); \
    UI_MODE_WEAK void name##_draw(ui_ctx_t *c); \
    UI_MODE_WEAK void name##_leds(ui_ctx_t *c, uint8_t led[8][16]); \
    UI_MODE_WEAK int  name##_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]); \
    UI_MODE_WEAK int  name##_knob(ui_ctx_t *c, int knob, int delta_steps, int shift)

UI_SETTINGS_MODE_OPS(ui_midi);
UI_SETTINGS_MODE_OPS(ui_sync);
UI_SETTINGS_MODE_OPS(ui_recsetup);
UI_SETTINGS_MODE_OPS(ui_display);
UI_SETTINGS_MODE_OPS(ui_system);
#undef UI_SETTINGS_MODE_OPS

#undef UI_MODE_WEAK

/* The frame/mode boundary: one stamp per translation unit (abi_stamp.h).
 * A stale object - an incremental build that did not rebuild a TU after a
 * header changed the layout - carries a different word, and
 * tools/check_abi.py fails the build instead of the board corrupting its
 * stack in the first frame. */
#include "abi_stamp.h"
COMPOSER_ABI_STAMP(composer_abi_ui,
    COMPOSER_ABI_TERM(sizeof(ui_knob_slot_t), 1000003u) ^
    COMPOSER_ABI_TERM(offsetof(ui_knob_slot_t, label), 1000033u) ^
    COMPOSER_ABI_TERM(offsetof(ui_knob_slot_t, value), 1000037u) ^
    COMPOSER_ABI_TERM(offsetof(ui_knob_slot_t, norm), 1000039u) ^
    COMPOSER_ABI_TERM(offsetof(ui_knob_slot_t, field), 1000081u) ^
    COMPOSER_ABI_TERM(sizeof(ui_ctx_t), 1000099u) ^
    COMPOSER_ABI_TERM(sizeof(ui_dl_t), 1000117u) ^
    COMPOSER_ABI_TERM(sizeof(proj_project_t), 1000121u) ^
    COMPOSER_ABI_TERM(sizeof(proj_pattern_t), 1000133u) ^
    COMPOSER_ABI_TERM(sizeof(play_t), 1000151u) ^
    COMPOSER_ABI_TERM(sizeof(ses_t), 1000159u) ^
    COMPOSER_ABI_TERM(sizeof(ses_view_t), 1000169u));

#endif /* COMPOSER_UI_MODE_H */
