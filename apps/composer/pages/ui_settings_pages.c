/* The five settings pages: R1 MIDI, R2 SYNC,
 * R3 RECORD SETUP, R4 DISPLAY, R5 SYSTEM in column 18.
 *
 * Each page is a mode of its own on the shared 3x5 dial board.  A page is a
 * short row table over the one settings store (ui_settings.c); the rows use
 * the same field ids, commands, backend setters and clamps the old single
 * SETTINGS screen used.  MIDI keeps the 16-column pad map on rows 0/1.
 */

#include "ui_settings.h"
#include "version.h"

#include "midi_io.h"
#include "seq/harmony/scales.h"

#include <string.h>

typedef enum {
    SET_BOOL = 1,
    SET_CHOICE,
    SET_RANGE,
    SET_TEMPO,
    SET_INFO,
    SET_ACTION
} set_kind_t;

typedef struct {
    const char *label;           /* dial tile caption */
    const char *name;            /* full row name */
    uint8_t id;                  /* UI_SET_* field */
    uint8_t kind;                /* set_kind_t */
} set_row_t;

typedef struct {
    const char *title;
    const char *ctx;
    const set_row_t *rows;
    uint8_t count;
} set_page_t;

enum {
    SET_PAGE_MIDI = 0,
    SET_PAGE_SYNC,
    SET_PAGE_RECSETUP,
    SET_PAGE_DISPLAY,
    SET_PAGE_SYSTEM,
    SET_PAGE_COUNT
};

static const set_row_t s_midi_rows[] = {
    { "OUT", "OUT", UI_SET_TRACK_OUT, SET_RANGE },
    { "IN",  "IN",  UI_SET_TRACK_IN,  SET_RANGE }
};

static const set_row_t s_sync_rows[] = {
    { "CLOCK",   "CLOCK",       UI_SET_CLOCK,     SET_CHOICE },
    { "CLK USB", "CLK OUT USB", UI_SET_CLK_USB,   SET_BOOL },
    { "CLK DIN", "CLK OUT DIN", UI_SET_CLK_DIN,   SET_BOOL },
    { "TRANSP",  "START/STOP",  UI_SET_TRANSPORT, SET_BOOL },
    { "TEMPO",   "TEMPO",       UI_SET_TEMPO,     SET_TEMPO }
};

static const set_row_t s_rec_rows[] = {
    { "METRO PL", "METRO PLAY",  UI_SET_METRO_PLAY, SET_BOOL },
    { "METRO RC", "METRO REC",   UI_SET_METRO_REC,  SET_BOOL },
    { "METRO LV", "METRO LEVEL", UI_SET_METRO_LVL,  SET_RANGE },
    { "COUNT-IN", "COUNT-IN",    UI_SET_COUNT_IN,   SET_CHOICE },
    { "REC QUANT", "REC QUANT",  UI_SET_REC_QUANT,  SET_CHOICE }
};

static const set_row_t s_display_rows[] = {
    { "SCREEN",  "SCREEN BRT", UI_SET_SCREEN_BRT, SET_RANGE },
    { "LED",     "LED BRT",    UI_SET_LED_BRT,    SET_RANGE },
    { "STEP VIEW", "STEP VIEW", UI_SET_STEP_VIEW, SET_CHOICE }
};

/* The SYSTEM board keeps the five controls on row 1.  The read-only values are
 * drawn as a text block in the space the other two board rows would use. */
static const set_row_t s_system_rows[] = {
    /* The one project scale: every track LOCKs to it or plays CHROM. */
    { "ROOT",     "ROOT",            UI_SET_DEF_ROOT,      SET_CHOICE },
    { "SCALE",    "SCALE",           UI_SET_DEF_SCALE,     SET_CHOICE },
    { "AUTOSAVE", "AUTOSAVE",        UI_SET_AUTOSAVE,      SET_BOOL },
    { "RESET",    "FACTORY RESET",   UI_SET_FACTORY_RESET, SET_ACTION },
    { "FW UPD",   "FIRMWARE UPDATE", UI_SET_FW_UPDATE,     SET_ACTION }
};

static const set_row_t s_system_info[] = {
    { "SD FREE",  "SD FREE",    UI_SET_SD_FREE,    SET_INFO },
    { "SAMPLE",   "SAMPLE MEM", UI_SET_SAMPLE_MEM, SET_INFO },
    { "VERSION",  "VERSION",    UI_SET_VERSION,    SET_INFO },
    { "LOOP MAX", "LOOP MAX",   UI_SET_LOOP_MAX,   SET_INFO }
};

static const set_page_t s_pages[SET_PAGE_COUNT] = {
    { "MIDI",   "T01",             s_midi_rows,    2u },
    { "SYNC",   "CLOCK SOURCE",    s_sync_rows,    5u },
    { "RECORD", "CLICK \xc2\xb7 QUANT", s_rec_rows, 5u },
    { "DISPLAY", "SCREEN \xc2\xb7 LEDS", s_display_rows, 3u },
    { "SYSTEM", "SETUP \xc2\xb7 INFO", s_system_rows, 5u }
};

enum {
    FW_UI_OFF = 0,
    FW_UI_PICK,
    FW_UI_CONFIRM,
    FW_UI_MSG
};

#define FW_UI_MAX_FILES 32

typedef struct {
    uint8_t choice_open;
    uint8_t choice_page;
    uint8_t choice_row;
    uint8_t reset_confirm;
    uint8_t reset_page;
    int16_t choice_pending;
    uint8_t fw_state;
    uint8_t fw_count;
    int16_t fw_sel;
    const char *fw_dir;
    char fw_names[FW_UI_MAX_FILES][24];
    char fw_paths[FW_UI_MAX_FILES][32];
    char fw_summary[48];
    char fw_msg[48];
    char name[24];
    const char *labels[48];
} set_state_t;

#if defined(__arm__)
static set_state_t s __attribute__((section(".sdram_bss"), aligned(4)));
#else
static set_state_t s;
#endif

static const char *const s_root_names[12] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};
static const char *const s_clk_names[3] = { "INT", "DIN", "USB" };
static const char *const s_count_in_names[3] = { "OFF", "1 BAR", "2 BARS" };
static const char *const s_rec_quant_names[5] = {
    "OFF", "1/32", "1/16", "1/16T", "1/8"
};
#define SET_REC_QUANT_COUNT 5

static midi_io_settings_t *midi(void) { return midi_io_settings(); }

static int metro_bit(int id)
{
    return id == UI_SET_METRO_PLAY ? 1 : (id == UI_SET_METRO_REC ? 2 : 0);
}

static int is_midi_row(int id)
{
    return id == UI_SET_TRACK_OUT || id == UI_SET_TRACK_IN;
}

static int page_clamp(int page)
{
    if (page < 0) return 0;
    if (page >= SET_PAGE_COUNT) return SET_PAGE_COUNT - 1;
    return page;
}

/* ---------------------------------------------------------------- names --- */

static const char *row_label(const ui_ctx_t *c, const set_row_t *r)
{
    if (is_midi_row(r->id)) {
        ui_snprintf(s.name, sizeof s.name, "T%02d %s",
                    (c ? c->track : 0) + 1, r->label);
        return s.name;
    }
    return r->label;
}

static const char *row_name(const ui_ctx_t *c, const set_row_t *r)
{
    if (is_midi_row(r->id)) {
        ui_snprintf(s.name, sizeof s.name, "T%02d %s",
                    (c ? c->track : 0) + 1, r->label);
        return s.name;
    }
    return r->name;
}

/* ------------------------------------------------------------ choices --- */

static int choice_count(int id)
{
    if (id == UI_SET_CLOCK) return 3;
    if (id == UI_SET_COUNT_IN) return 3;
    if (id == UI_SET_REC_QUANT) return SET_REC_QUANT_COUNT;
    if (id == UI_SET_DEF_ROOT) return 12;
    if (id == UI_SET_DEF_SCALE) return seq_scale_type_count();
    if (id == UI_SET_STEP_VIEW) return 2;
    return 0;
}

static int choice_get(const ui_ctx_t *c, int id)
{
    midi_io_settings_t *m = midi();

    if (id == UI_SET_CLOCK && m) return (int)m->clock_src;
    if (id == UI_SET_COUNT_IN && c && c->p)
        return ui_mode_clamp((int)c->p->count_in, 0, 2);
    if (id == UI_SET_REC_QUANT && c && c->p)
        return ui_mode_clamp((int)c->p->rec_quantise, 0,
                             SET_REC_QUANT_COUNT - 1);
    if (id == UI_SET_DEF_ROOT && c && c->p) return (int)c->p->scale_root;
    if (id == UI_SET_DEF_SCALE && c && c->p) return (int)c->p->scale_type;
    if (id == UI_SET_STEP_VIEW) return ui_settings_step_view();
    return 0;
}

static const char *choice_label(int id, int v)
{
    if (id == UI_SET_CLOCK) return s_clk_names[ui_wrap_index(v, 3)];
    if (id == UI_SET_COUNT_IN)
        return s_count_in_names[ui_mode_clamp(v, 0, 2)];
    if (id == UI_SET_REC_QUANT)
        return s_rec_quant_names[ui_wrap_index(v, SET_REC_QUANT_COUNT)];
    if (id == UI_SET_DEF_ROOT) return s_root_names[ui_wrap_index(v, 12)];
    if (id == UI_SET_DEF_SCALE) return seq_scale_type_name(v);
    if (id == UI_SET_STEP_VIEW) return v ? "PIANO" : "LANES";
    return "";
}

static void choice_apply(ui_ctx_t *c, int id, int v)
{
    midi_io_settings_t *m = midi();
    int cnt = choice_count(id);

    if (cnt <= 0) return;
    v = ui_wrap_index(v, cnt);
    if (id == UI_SET_CLOCK && m) m->clock_src = (uint8_t)v;
    else if (id == UI_SET_COUNT_IN && c && c->p) c->p->count_in = (uint8_t)v;
    else if (id == UI_SET_REC_QUANT && c && c->p)
        c->p->rec_quantise = (uint8_t)v;
    else if ((id == UI_SET_DEF_ROOT || id == UI_SET_DEF_SCALE) && c && c->p) {
        if (id == UI_SET_DEF_ROOT) c->p->scale_root = (uint8_t)v;
        else c->p->scale_type = (uint8_t)v;
        ui_settings_notify_scale(c);
    } else if (id == UI_SET_STEP_VIEW) {
        ui_settings_set_step_view(v);
    }
}

/* -------------------------------------------------------------- values --- */

typedef struct {
    int lo, hi, step, sstep, def;
} range_meta_t;

static int range_meta(int id, range_meta_t *m)
{
    if (id == UI_SET_SCREEN_BRT) {
        *m = (range_meta_t){ 10, 100, 10, 20, 100 };
        return 1;
    }
    if (id == UI_SET_LED_BRT) {
        *m = (range_meta_t){ 10, 100, 10, 20, 100 };
        return 1;
    }
    if (id == UI_SET_METRO_LVL) {
        *m = (range_meta_t){ 0, 100, 5, 20, 60 };
        return 1;
    }
    return 0;
}

static int bool_get(const ui_ctx_t *c, int id)
{
    midi_io_settings_t *m = midi();

    if (metro_bit(id))
        return c && c->p ? ((c->p->metronome_flags & (uint8_t)metro_bit(id)) != 0) : 0;
    if (id == UI_SET_CLK_USB) return m && m->clock_out[MIDI_IO_PORT_USB];
    if (id == UI_SET_CLK_DIN) return m && m->clock_out[MIDI_IO_PORT_DIN];
    if (id == UI_SET_TRANSPORT) return m && m->send_transport;
    if (id == UI_SET_AUTOSAVE) return ui_settings_autosave();
    return 0;
}

static int bool_default(int id)
{
    if (id == UI_SET_CLK_USB || id == UI_SET_CLK_DIN) return 1;
    if (id == UI_SET_TRANSPORT) return 1;
    if (id == UI_SET_AUTOSAVE) return 1;
    return 0;
}

static void bool_set(ui_ctx_t *c, int id, int on)
{
    midi_io_settings_t *m = midi();

    if (metro_bit(id)) {
        if (c && c->p) {
            if (on) c->p->metronome_flags |= (uint8_t)metro_bit(id);
            else c->p->metronome_flags &= (uint8_t)~metro_bit(id);
        }
    } else if (id == UI_SET_CLK_USB && m) {
        m->clock_out[MIDI_IO_PORT_USB] = (uint8_t)(on != 0);
    } else if (id == UI_SET_CLK_DIN && m) {
        m->clock_out[MIDI_IO_PORT_DIN] = (uint8_t)(on != 0);
    } else if (id == UI_SET_TRANSPORT && m) {
        m->send_transport = (uint8_t)(on != 0);
    } else if (id == UI_SET_AUTOSAVE) {
        ui_settings_set_autosave(on);
    }
}

static int track_channel(const ui_ctx_t *c, int id)
{
    midi_io_settings_t *m = midi();
    int t = c ? c->track : 0;

    if (!m || t < 0 || t >= MIDI_IO_TRACKS) return 0;
    return id == UI_SET_TRACK_IN ? (int)m->in_ch[t] : (int)m->out_ch[t];
}

static void track_channel_set(const ui_ctx_t *c, int id, int v)
{
    midi_io_settings_t *m = midi();
    int t = c ? c->track : 0;

    if (!m || t < 0 || t >= MIDI_IO_TRACKS) return;
    v = ui_mode_clamp(v, 0, 16);
    if (id == UI_SET_TRACK_IN) m->in_ch[t] = (uint8_t)v;
    else m->out_ch[t] = (uint8_t)v;
}

/* The popup string: the value with its real unit (ON/OFF, %, bpm, channel,
 * bars, note division, scale name, MB, ...). */
static __attribute__((noinline)) void row_value(const ui_ctx_t *c,
                                                const set_row_t *r, char *out,
                                                size_t cap)
{
    int id = r->id;
    range_meta_t rm;

    if (!out || cap == 0) return;
    out[0] = '\0';
    if (is_midi_row(id)) {
        int ch = track_channel(c, id);

        if (ch <= 0) ui_snprintf(out, cap, "OFF");
        else ui_snprintf(out, cap, "CH %02d", ch);
    } else if (metro_bit(id) || r->kind == SET_BOOL) {
        ui_snprintf(out, cap, "%s", bool_get(c, id) ? "ON" : "OFF");
    } else if (r->kind == SET_CHOICE) {
        ui_snprintf(out, cap, "%s", choice_label(id, choice_get(c, id)));
    } else if (r->kind == SET_TEMPO) {
        midi_io_settings_t *m = midi();
        int ext = m && m->clock_src != MIDI_IO_SRC_INT && midi_io_ext_locked();
        float bpm = ext ? midi_io_ext_bpm()
                        : ((c && c->p) ? c->p->tempo : 120.0f);

        if (ext) ui_snprintf(out, cap, "%.1D EXT", ui_fix(bpm, 1));
        else ui_snprintf(out, cap, "%.1D bpm", ui_fix(bpm, 1));
    } else if (range_meta(id, &rm)) {
        int v = id == UI_SET_METRO_LVL && c && c->p
            ? (int)c->p->metronome_level
            : (id == UI_SET_SCREEN_BRT ? ui_settings_screen_brt()
                                       : ui_settings_led_brt());

        ui_snprintf(out, cap, "%d%%", ui_mode_clamp(v, rm.lo, rm.hi));
    } else if (id == UI_SET_SD_FREE) {
        int32_t kb = ui_settings_sd_free_kb();

        if (kb < 0) ui_snprintf(out, cap, "NO SD");
        else if (kb >= 10240) ui_snprintf(out, cap, "%ld MB", (long)(kb / 1024));
        else ui_snprintf(out, cap, "%ld KB", (long)kb);
    } else if (id == UI_SET_SAMPLE_MEM) {
        uint32_t uk = 0u, tk = 0u;

        ui_settings_sample_mem(&uk, &tk);
        if (tk == 0u) ui_snprintf(out, cap, "--");
        else ui_snprintf(out, cap, "%u/%uK", (unsigned)uk, (unsigned)tk);
    } else if (id == UI_SET_VERSION) {
        uint32_t bid = ui_settings_build_id();

        if (bid) ui_snprintf(out, cap, MOTH_VERSION " B%04X", (unsigned)(bid & 0xFFFFu));
        else ui_snprintf(out, cap, MOTH_VERSION);
    } else if (id == UI_SET_LOOP_MAX) {
        ui_snprintf(out, cap, "%u MS %s", (unsigned)ui_settings_loop_max_ms(),
                    ui_settings_loop_op());
    } else if (id == UI_SET_FACTORY_RESET) {
        ui_snprintf(out, cap, "%s",
                    (s.reset_confirm && s.reset_page == SET_PAGE_SYSTEM)
                        ? "CONFIRM?" : "PUSH ENC");
    } else if (id == UI_SET_FW_UPDATE) {
        ui_snprintf(out, cap, "SD .PPF");
    }
}

/* The read-only SYSTEM values sit below the one-row dial board as plain
 * text, in the two board rows the information tiles used to occupy. */
static void system_info_draw(ui_ctx_t *c)
{
    const ui_theme_t *t = ui_mode_theme_bt(c);
    char val[24];

    if (!c || !c->dl || !t) return;
    ui_mode_rule(c->dl, t, 110);
    for (int i = 0; i < (int)(sizeof s_system_info / sizeof s_system_info[0]);
         i++) {
        int x = UI_MODE_X + (i / 2) * 146;
        int y = 124 + (i % 2) * 44;

        row_value(c, &s_system_info[i], val, sizeof val);
        ui_mode_copy_fit(val, sizeof val, val, UI_FONT_BT_11, 140);
        gfx_text(c->dl, x, y, UI_FONT_BT_9, t->grey,
                 s_system_info[i].label, UI_ROLE_GREY);
        gfx_text(c->dl, x, y + 12, UI_FONT_BT_11, t->ink, val, UI_ROLE_INK);
    }
}

static float row_norm(const ui_ctx_t *c, const set_row_t *r)
{
    int id = r->id;
    range_meta_t rm;
    int lo, hi, v;

    if (is_midi_row(id)) {
        lo = 0;
        hi = 16;
        v = track_channel(c, id);
    } else if (r->kind == SET_BOOL) {
        lo = 0;
        hi = 1;
        v = bool_get(c, id);
    } else if (r->kind == SET_CHOICE) {
        int n = choice_count(id);

        lo = 0;
        hi = n > 1 ? n - 1 : 1;
        v = choice_get(c, id);
    } else if (r->kind == SET_TEMPO) {
        lo = 20;
        hi = 300;
        v = (int)((c && c->p ? c->p->tempo : 120.0f) + 0.5f);
    } else if (range_meta(id, &rm)) {
        lo = rm.lo;
        hi = rm.hi;
        v = id == UI_SET_METRO_LVL && c && c->p
            ? (int)c->p->metronome_level
            : (id == UI_SET_SCREEN_BRT ? ui_settings_screen_brt()
                                       : ui_settings_led_brt());
    } else {
        return 0.0f;
    }
    if (hi <= lo) return 0.0f;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return (float)(v - lo) / (float)(hi - lo);
}

static int row_editable(const ui_ctx_t *c, const set_row_t *r)
{
    midi_io_settings_t *m = midi();

    if (!m || !r) return 0;
    if (r->kind == SET_INFO || r->kind == SET_ACTION) return 0;
    if (r->kind == SET_TEMPO) return ui_settings_tempo_editable(c);
    return 1;
}

/* ------------------------------------------------------------- editing --- */

static void row_reset(ui_ctx_t *c, const set_row_t *r)
{
    int id = r->id;
    range_meta_t rm;

    if (is_midi_row(id)) track_channel_set(c, id, 0);
    else if (metro_bit(id)) bool_set(c, id, 0);
    else if (r->kind == SET_BOOL) bool_set(c, id, bool_default(id));
    else if (r->kind == SET_CHOICE) {
        int v = 0;

        if (id == UI_SET_DEF_SCALE) {
            int i = seq_scale_type_find("chromatic");

            v = i >= 0 ? i : 0;
        }
        choice_apply(c, id, v);
    } else if (r->kind == SET_TEMPO) {
        ui_settings_set_tempo(c, 120.0f);
    } else if (range_meta(id, &rm)) {
        if (id == UI_SET_METRO_LVL) {
            if (c && c->p) c->p->metronome_level = (uint8_t)rm.def;
        } else if (id == UI_SET_SCREEN_BRT) {
            ui_settings_set_screen_brt(rm.def);
        } else {
            ui_settings_set_led_brt(rm.def);
        }
    }
}

static void row_step(ui_ctx_t *c, const set_row_t *r, int delta, int shift)
{
    int id = r->id;
    int dir = delta < 0 ? -1 : 1;
    int n = ui_mode_clamp(delta < 0 ? -delta : delta, 1, 8);
    range_meta_t rm;

    if (!row_editable(c, r) || delta == 0) return;
    if (is_midi_row(id)) {
        track_channel_set(c, id, track_channel(c, id) + dir * n);
    } else if (metro_bit(id)) {
        bool_set(c, id, dir > 0);
    } else if (r->kind == SET_BOOL) {
        /* Clock outs and transport toggle; the saved autosave preference
         * follows the turn direction (the old screen's rule). */
        if (id == UI_SET_AUTOSAVE)
            bool_set(c, id, dir > 0);
        else
            bool_set(c, id, !bool_get(c, id));
    } else if (r->kind == SET_CHOICE) {
        choice_apply(c, id, choice_get(c, id) + delta);
    } else if (r->kind == SET_TEMPO) {
        float step = shift ? 10.0f : 1.0f;
        float bpm = (c && c->p) ? c->p->tempo : 120.0f;

        ui_settings_set_tempo(c, bpm + (float)dir * step * (float)n);
    } else if (range_meta(id, &rm)) {
        int st = (shift ? rm.sstep : rm.step) * n * dir;
        int v;

        if (id == UI_SET_METRO_LVL) {
            if (!c || !c->p) return;
            v = (int)c->p->metronome_level + st;
            c->p->metronome_level = (uint8_t)ui_mode_clamp(v, rm.lo, rm.hi);
        } else if (id == UI_SET_SCREEN_BRT) {
            ui_settings_set_screen_brt(ui_settings_screen_brt() + st);
        } else {
            ui_settings_set_led_brt(ui_settings_led_brt() + st);
        }
    }
}

/* ---------------------------------------------------------------- board --- */

int ui_settings_modal_open(void)
{
    return (s.choice_open != 0u) || (s.fw_state != FW_UI_OFF);
}

static int page_knob_map(ui_ctx_t *c, int page, int shift,
                         ui_knob_slot_t out[15])
{
    const set_page_t *pg;
    int n;

    (void)shift;
    if (!out) return -1;
    ui_knob_slot_init15(out);
    if (!c) return 0;
    page = page_clamp(page);
    pg = &s_pages[page];
    n = (int)pg->count;
    for (int i = 0; i < n && i < 15; i++) {
        const set_row_t *r = &pg->rows[i];
        range_meta_t rm;
        char val[24];
        float mn = 0.0f, mx = 1.0f, stp = 1.0f;
        uint8_t kind = UI_CELL_DISCRETE;

        row_value(c, r, val, sizeof val);
        ui_knob_slot_set(&out[i], row_label(c, r), val, row_norm(c, r), i);
        if (r->kind == SET_TEMPO) {
            mn = 20.0f; mx = 300.0f; stp = 1.0f;
            kind = UI_CELL_CONTINUOUS;
        } else if (is_midi_row(r->id)) {
            mn = 0.0f; mx = 16.0f; stp = 1.0f;
            kind = UI_CELL_DISCRETE;
        } else if (range_meta(r->id, &rm)) {
            mn = (float)rm.lo; mx = (float)rm.hi; stp = (float)rm.step;
            kind = UI_CELL_CONTINUOUS;
        } else if (r->kind == SET_CHOICE) {
            int cnt = choice_count(r->id);
            mn = 0.0f; mx = (float)(cnt > 1 ? cnt - 1 : 1); stp = 1.0f;
            kind = UI_CELL_DISCRETE;
        } else if (r->kind == SET_ACTION) {
            kind = UI_CELL_ACTION;
            out[i].flags |= UI_CELL_NO_RAND;
        }
        out[i].min = mn;
        out[i].max = mx;
        out[i].step = stp;
        out[i].kind = kind;
    }
    return 1;
}

static int page_knob(ui_ctx_t *c, int page, int knob, int delta_steps,
                     int shift)
{
    const set_page_t *pg;

    page = page_clamp(page);
    pg = &s_pages[page];
    if (!c || knob < 0 || knob >= (int)pg->count || delta_steps == 0) return 0;
    if (!row_editable(c, &pg->rows[knob])) return 0;
    s.choice_open = 0u;
    s.reset_confirm = 0u;
    c->hl = knob;
    row_step(c, &pg->rows[knob], delta_steps, shift);
    return 1;
}

static void page_enter(ui_ctx_t *c, int page)
{
    (void)page;
    s.choice_open = 0u;
    s.reset_confirm = 0u;
    s.fw_state = FW_UI_OFF;
    if (!c) return;
    c->page = 0;
    c->hl = 0;
}

static int page_highlight(const set_page_t *pg, int hl)
{
    return ui_mode_clamp(hl, 0, (int)pg->count - 1);
}

static void fw_open_picker(void)
{
    int n;

    s.fw_dir = "/FIRMWARE";
    n = ui_settings_fw_scan(s.fw_names, s.fw_paths, FW_UI_MAX_FILES, &s.fw_dir);
    if (n < 0) {
        ui_snprintf(s.fw_msg, sizeof s.fw_msg, "SD CARD NOT READY");
        s.fw_state = FW_UI_MSG;
    } else if (n == 0) {
        ui_snprintf(s.fw_msg, sizeof s.fw_msg, "NO .PPF IN / OR /FIRMWARE");
        s.fw_state = FW_UI_MSG;
    } else {
        s.fw_count = (uint8_t)n;
        s.fw_sel = 0;
        s.fw_state = FW_UI_PICK;
    }
}

static void fw_draw_card(ui_ctx_t *c, const char *title,
                         const char *line1, const char *line2,
                         const char *line3, const char *hint)
{
    const ui_theme_t *t = ui_mode_theme_bt(c);
    char hdr[48];
    if (!c || !c->dl || !t) return;
    ui_frame_begin(c->dl, t);
    ui_snprintf(hdr, sizeof hdr, "FIRMWARE // %s", title ? title : "");
    gfx_text(c->dl, UI_MODE_X, 14, UI_FONT_BT_9, t->grey, hdr, UI_ROLE_GREY);
    ui_mode_rule(c->dl, t, 34);
    if (line1 && line1[0])
        gfx_text(c->dl, UI_MODE_X, 56, UI_FONT_BT_18, t->ink, line1, UI_ROLE_INK);
    if (line2 && line2[0])
        gfx_text(c->dl, UI_MODE_X, 92, UI_FONT_BT_11, t->ink, line2, UI_ROLE_INK);
    if (line3 && line3[0])
        gfx_text(c->dl, UI_MODE_X, 124, UI_FONT_BT_9, t->red, line3, UI_ROLE_NOW);
    ui_mode_rule(c->dl, t, 200);
    if (hint && hint[0])
        gfx_text(c->dl, UI_MODE_X, 206, UI_FONT_BT_8, t->grey, hint,
                 UI_ROLE_GREY);
}

static void page_button(ui_ctx_t *c, int page, int btn, bool down)
{
    const set_page_t *pg;
    const set_row_t *row;

    if (!c || !down) return;
    page = page_clamp(page);
    if (page == SET_PAGE_SYSTEM && s.fw_state != FW_UI_OFF) {
        if (s.fw_state == FW_UI_MSG) {
            if (btn == UI_BTN_ENC || btn == UI_BTN_FILL) s.fw_state = FW_UI_OFF;
            return;
        }
        if (s.fw_state == FW_UI_PICK) {
            if (btn == UI_BTN_A || btn == UI_BTN_PAGE_UP) {
                s.fw_sel = (int16_t)ui_mode_clamp((int)s.fw_sel - 1, 0,
                                                  (int)s.fw_count - 1);
            } else if (btn == UI_BTN_B || btn == UI_BTN_PAGE_DOWN) {
                s.fw_sel = (int16_t)ui_mode_clamp((int)s.fw_sel + 1, 0,
                                                  (int)s.fw_count - 1);
            } else if (btn == UI_BTN_ENC) {
                int idx = ui_mode_clamp((int)s.fw_sel, 0, (int)s.fw_count - 1);
                if (ui_settings_fw_stage(s.fw_paths[idx],
                                         s.fw_summary, sizeof s.fw_summary,
                                         s.fw_msg, sizeof s.fw_msg) == 0) {
                    s.fw_state = FW_UI_CONFIRM;
                } else {
                    s.fw_state = FW_UI_MSG;
                }
            } else if (btn == UI_BTN_FILL) {
                s.fw_state = FW_UI_OFF;
            }
            return;
        }
        if (s.fw_state == FW_UI_CONFIRM) {
            if (btn == UI_BTN_ENC) {
                if (ui_settings_fw_flash() == 0) {
                    ui_snprintf(s.fw_msg, sizeof s.fw_msg, "SIM: FLASH OK");
                    s.fw_state = FW_UI_MSG;
                } else {
                    ui_snprintf(s.fw_msg, sizeof s.fw_msg, "FLASH FAILED");
                    s.fw_state = FW_UI_MSG;
                }
            } else if (btn == UI_BTN_FILL) {
                s.fw_state = FW_UI_OFF;
            }
            return;
        }
    }
    pg = &s_pages[page];
    c->hl = page_highlight(pg, c->hl);
    row = &pg->rows[c->hl];
    switch (btn) {
    case UI_BTN_A:
    case UI_BTN_B:
    case UI_BTN_PAGE_UP:
    case UI_BTN_PAGE_DOWN: {
        int dir = (btn == UI_BTN_B || btn == UI_BTN_PAGE_DOWN) ? 1 : -1;
        int cnt = choice_count(row->id);

        if (s.choice_open) {
            if (cnt > 0)
                s.choice_pending = (int16_t)ui_mode_clamp(
                    (int)s.choice_pending + dir, 0, cnt - 1);
        } else {
            s.reset_confirm = 0u;
            c->hl = page_highlight(pg, c->hl + dir);
        }
        break;
    }
    case UI_BTN_ENC:
        if (s.choice_open) {
            choice_apply(c, (int)pg->rows[s.choice_row].id,
                         (int)s.choice_pending);
            s.choice_open = 0u;
            break;
        }
        if (c->shift) {
            s.reset_confirm = 0u;
            row_reset(c, row);
            break;
        }
        if (row->id == UI_SET_FACTORY_RESET) {
            if (s.reset_confirm && s.reset_page == page) {
                s.reset_confirm = 0u;
                ui_settings_factory_reset(c);
            } else {
                s.reset_confirm = 1u;
                s.reset_page = (uint8_t)page;
            }
            break;
        }
        if (row->id == UI_SET_FW_UPDATE) {
            s.reset_confirm = 0u;
            fw_open_picker();
            break;
        }
        s.reset_confirm = 0u;
        if (row->kind == SET_BOOL) {
            row_step(c, row, bool_get(c, row->id) ? -1 : 1, 0);
        } else if (row->kind == SET_CHOICE) {
            int cnt = choice_count(row->id);

            if (cnt > 0 && cnt < (int)(sizeof s.labels / sizeof s.labels[0])) {
                s.choice_open = 1u;
                s.choice_page = (uint8_t)page;
                s.choice_row = (uint8_t)c->hl;
                s.choice_pending = (int16_t)choice_get(c, row->id);
            }
        }
        break;
    case UI_BTN_FILL:
        s.choice_open = 0u;
        s.reset_confirm = 0u;
        break;
    default:
        break;
    }
}

static void page_encoder(ui_ctx_t *c, int page, int delta)
{
    const set_page_t *pg;

    if (!c || delta == 0) return;
    page = page_clamp(page);
    if (page == SET_PAGE_SYSTEM && s.fw_state != FW_UI_OFF) {
        if (s.fw_state == FW_UI_PICK && s.fw_count > 0u) {
            s.fw_sel = (int16_t)ui_mode_clamp((int)s.fw_sel + delta, 0,
                                              (int)s.fw_count - 1);
        }
        return;
    }
    pg = &s_pages[page];
    c->hl = page_highlight(pg, c->hl);
    if (s.choice_open) {
        int cnt = choice_count(pg->rows[s.choice_row].id);

        if (cnt > 0)
            s.choice_pending = (int16_t)ui_mode_clamp(
                (int)s.choice_pending + delta, 0, cnt - 1);
        return;
    }
    s.reset_confirm = 0u;
    row_step(c, &pg->rows[c->hl], delta, c->shift != 0);
}

static void page_draw(ui_ctx_t *c, int page)
{
    const set_page_t *pg;
    char ctx[48];

    if (!c || !c->dl) return;
    page = page_clamp(page);
    if (page == SET_PAGE_SYSTEM && s.fw_state != FW_UI_OFF) {
        if (s.fw_state == FW_UI_PICK) {
            char title[32];
            for (int i = 0; i < (int)s.fw_count; i++) s.labels[i] = s.fw_names[i];
            ui_snprintf(title, sizeof title, "FIRMWARE (%s)",
                        s.fw_dir ? s.fw_dir : "/");
            ui_mode_choice(c->dl, ui_mode_theme_bt(c), title,
                           s.labels, (int)s.fw_count, (int)s.fw_sel);
        } else if (s.fw_state == FW_UI_CONFIRM) {
            int idx = ui_mode_clamp((int)s.fw_sel, 0, (int)s.fw_count - 1);
            fw_draw_card(c, "READY TO FLASH",
                         s.fw_names[idx], s.fw_summary,
                         "DO NOT POWER OFF WHILE FLASHING",
                         "PUSH ENC TO FLASH  \xc2\xb7  FILL CANCEL");
        } else {
            fw_draw_card(c, "STATUS", s.fw_msg, NULL, NULL,
                         "PUSH ENC OR FILL TO CLOSE");
        }
        return;
    }
    pg = &s_pages[page];
    c->hl = page_highlight(pg, c->hl);
    if (s.choice_open && s.choice_page == page) {
        const set_row_t *row = &pg->rows[s.choice_row];
        int cnt = choice_count(row->id);

        if (cnt > 0 && cnt < (int)(sizeof s.labels / sizeof s.labels[0])) {
            for (int i = 0; i < cnt; i++) s.labels[i] = choice_label(row->id, i);
            ui_mode_choice(c->dl, ui_mode_theme_bt(c), row_name(c, row),
                           s.labels, cnt, (int)s.choice_pending);
            return;
        }
        s.choice_open = 0u;
    }
    {
        ui_knob_slot_t slots[15];
        const ui_theme_t *t = ui_mode_theme_bt(c);
        const char *warn = NULL;

        (void)page_knob_map(c, page, c->shift != 0, slots);
        if (page == SET_PAGE_MIDI)
            ui_snprintf(ctx, sizeof ctx, "MIDI // T%02d OUT/IN", c->track + 1);
        else
            ui_snprintf(ctx, sizeof ctx, "%s // %s", pg->title, pg->ctx);
        if (page == SET_PAGE_SYSTEM && s.reset_confirm &&
            s.reset_page == SET_PAGE_SYSTEM)
            warn = "FACTORY RESET ARMED  PUSH AGAIN";
        else if (page == SET_PAGE_SYNC && !ui_settings_tempo_editable(c))
            warn = "EXTERNAL CLOCK  TEMPO LOCKED";
        if (page == SET_PAGE_SYSTEM) {
            ui_mode_knob_board_rows(c->dl, t, slots, (int)c->hl, ctx, NULL, 1);
            system_info_draw(c);
            if (warn)
                gfx_text(c->dl, UI_MODE_X, 204, UI_FONT_BT_9, t->red, warn,
                         UI_ROLE_NOW);
        } else if (page == SET_PAGE_SYNC && warn) {
            ui_mode_knob_board_rows(c->dl, t, slots, (int)c->hl, ctx, NULL, 1);
            gfx_text(c->dl, UI_MODE_X, 114, UI_FONT_BT_9, t->red, warn,
                     UI_ROLE_NOW);
        } else {
            ui_mode_knob_board(c->dl, t, slots, (int)c->hl, ctx, NULL);
        }
    }
}

static void page_pad(ui_ctx_t *c, int page, int row, int col, int vel,
                     bool down)
{
    /* The MIDI pad grid is a read-only overview (test_settings_pages):
     * track selection belongs to columns 16/17. */
    (void)c;
    (void)page;
    (void)row;
    (void)col;
    (void)vel;
    (void)down;
}

static void page_leds(ui_ctx_t *c, int page, uint8_t led[8][16])
{
    midi_io_settings_t *m = midi();
    int focus = c ? ui_mode_clamp(c->track, 0, MIDI_IO_TRACKS - 1) : -1;

    if (!led) return;
    memset(led, 0, 8u * 16u);
    if (page_clamp(page) != SET_PAGE_MIDI || !m) return;
    for (int t = 0; t < MIDI_IO_TRACKS; t++) {
        int out = m->out_ch[t];
        int in = m->in_ch[t];
        int bright = (t == focus);

        if (out > 0) led[0][t] = ui_led_make(out - 1, bright, 0);
        if (in > 0) led[1][t] = ui_led_make(in - 1, bright, 0);
        if (bright && out == 0 && in == 0) led[0][t] = ui_led_make(0, 1, 0);
    }
}

/* ------------------------------------------------------------- wrappers --- */

#define SET_PAGE_OPS(name, idx) \
    void name##_enter(ui_ctx_t *c) { page_enter(c, (idx)); } \
    void name##_pad(ui_ctx_t *c, int row, int col, int vel, bool down) \
    { page_pad(c, (idx), row, col, vel, down); } \
    void name##_button(ui_ctx_t *c, int btn, bool down) \
    { page_button(c, (idx), btn, down); } \
    void name##_encoder(ui_ctx_t *c, int delta) \
    { page_encoder(c, (idx), delta); } \
    void name##_draw(ui_ctx_t *c) { page_draw(c, (idx)); } \
    void name##_leds(ui_ctx_t *c, uint8_t led[8][16]) \
    { page_leds(c, (idx), led); } \
    int name##_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]) \
    { return page_knob_map(c, (idx), shift, out); } \
    int name##_knob(ui_ctx_t *c, int knob, int delta_steps, int shift) \
    { return page_knob(c, (idx), knob, delta_steps, shift); }

SET_PAGE_OPS(ui_midi, SET_PAGE_MIDI)
SET_PAGE_OPS(ui_sync, SET_PAGE_SYNC)
SET_PAGE_OPS(ui_recsetup, SET_PAGE_RECSETUP)
SET_PAGE_OPS(ui_display, SET_PAGE_DISPLAY)
SET_PAGE_OPS(ui_system, SET_PAGE_SYSTEM)
