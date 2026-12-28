#include "ui_session.h"
#include "session_view.h"
#include "mapping.h"
#include "ui_knobs.h"

#include "ui/ui_fmt.h"
#include "ui/fonts.h"
#include "ui/bt/bt_common.h"
#include "engine.h"
#include "rt/fastmath.h"

#include <string.h>

#if defined(__arm__)
#define SESSION_UI_SDRAM __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define SESSION_UI_SDRAM
#endif

typedef struct {
    int8_t clip_sel;     /* 0..127 */
    int8_t pat_sel;      /* 0..127 */
    int8_t brush_pat;    /* 0..127 */
    int8_t slot_reps;    /* 1..32, 32 = INF */
    int8_t last_knob;    /* -1 = no popup */
    int8_t clip_src_tr;  /* COPY: remembered clip source, -1 = empty */
    int8_t clip_src;
    int8_t pat_src;      /* COPY: remembered pattern, -1 = empty */
    int8_t song_src_pat; /* COPY: remembered song slot pattern */
    uint8_t song_src_reps;
    uint8_t song_src_valid;
    int8_t pat_row;      /* PATTERNS track list cursor, -1 = on the knobs */
    int8_t pat_top;      /* PATTERNS first visible list row */
    int8_t song_top;     /* SONG arrangement: first visible track */
    int8_t song_left;    /* SONG arrangement: first visible slot (stopped) */
    uint8_t initialized;
} session_ui_state_t;

static session_ui_state_t s SESSION_UI_SDRAM;

#ifdef SIM_BUILD
/* Simulator test harness only: the page's local selection state. */
const void *ui_session_sim_state(size_t *n)
{
    if (n) *n = sizeof s;
    return &s;
}
#endif

static int clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int clamp_track(const ui_ctx_t *c)
{
    if (!c) return 0;
    return clamp_int(c->track, 0, SESSION_TRACKS - 1);
}

ui_session_page_t ui_session_page_from(int page)
{
    return page == (int)UI_SESSION_PAGE_PATTERNS ? UI_SESSION_PAGE_PATTERNS
                                                 : UI_SESSION_PAGE_CLIPS;
}

static int is_song(const ui_ctx_t *c)
{
    return c && c->mode == UI_MODE_SONG;
}

static ui_session_page_t page_of(const ui_ctx_t *c)
{
    return ui_session_page_from(c ? c->page : 0);
}

static void fmt_clip(char *out, size_t cap, int idx)
{
    ui_snprintf(out, cap, "C%03d", idx + 1);
}

static void fmt_pat(char *out, size_t cap, int idx, int star)
{
    ui_snprintf(out, cap, "P%03d%s", idx + 1, star ? "*" : "");
}

static void fmt_track(char *out, size_t cap, int idx)
{
    ui_snprintf(out, cap, "T%02d", idx + 1);
}

static void fmt_reps(char *out, size_t cap, int reps)
{
    /* The UI's Slot Repeats knob is 1..32 where 32 means INF; the model
     * stores 0xFF for INF and 1..32 for a finite count. */
    if (reps >= 32 || reps == SESSION_REPS_INF)
        ui_snprintf(out, cap, "INF");
    else
        ui_snprintf(out, cap, "%dx", reps);
}

static void send_cmd(int op, int a, int b, int c)
{
    session_cmd_t cmd;

    memset(&cmd, 0, sizeof cmd);
    cmd.op = (uint8_t)op;
    cmd.a = (int16_t)a;
    cmd.b = (int16_t)b;
    cmd.c = (int16_t)c;
    (void)session_view_send(&cmd);
}

static void dim_slot(ui_knob_slot_t *slot)
{
    ui_knob_slot_clear(slot);
    ui_snprintf(slot->value, sizeof slot->value, "\xe2\x80\x94");
}

static const char *end_mode_name(int v)
{
    return v == SESSION_END_STOP ? "STOP" : "LOOP";
}

static const char *clip_quant_name(int v)
{
    switch (v) {
    case SESSION_SWAP_INST: return "INST";
    case SESSION_SWAP_PAT: return "PAT";
    default: return "1 BAR";
    }
}

static const char *len_mode_name(int v)
{
    return v == SESSION_LEN_ANCHOR ? "ANCHOR" : "LONGEST";
}

static const char *pat_quant_name(int v)
{
    switch (v) {
    case SESSION_PATQ_1BAR: return "1 BAR";
    case SESSION_PATQ_2BAR: return "2 BAR";
    case SESSION_PATQ_4BAR: return "4 BAR";
    default: return "PAT END";
    }
}

static const char *song_quant_name(int v)
{
    switch (v) {
    case SESSION_SONGQ_BAR: return "BAR";
    case SESSION_SONGQ_PAT: return "PAT";
    default: return "NOW";
    }
}

static const char *sync_name(int v)
{
    return v == SESSION_SYNC_SONG ? "SONG" : "LOCK";
}

static void setup_defaults(void)
{
    if (!s.initialized) {
        s.initialized = 1u;
        s.clip_src_tr = -1;
        s.clip_src = -1;
        s.pat_src = -1;
        s.pat_row = -1;
    }
    if (s.clip_sel < 0) s.clip_sel = 0;
    if (s.pat_sel < 0) s.pat_sel = 0;
    if (s.brush_pat < 0) s.brush_pat = 0;
    if (s.slot_reps < 1 || s.slot_reps > 32) s.slot_reps = 2;
    if (s.last_knob < -1 || s.last_knob > 14) s.last_knob = -1;
    if (s.clip_src_tr < -1 || s.clip_src_tr >= SESSION_TRACKS)
        s.clip_src_tr = -1;
    if (s.clip_src < -1) s.clip_src = -1;
    if (s.pat_src < -1) s.pat_src = -1;
    if (s.pat_row < -1 || s.pat_row >= SESSION_TRACKS) s.pat_row = -1;
    if (s.pat_top < 0 || s.pat_top > SESSION_TRACKS - 1) s.pat_top = 0;
    if (s.song_top < 0 || s.song_top > SESSION_TRACKS - 1) s.song_top = 0;
    if (s.song_left < 0) s.song_left = 0;
}

static int is_song_arrange(const ui_ctx_t *c)
{
    return is_song(c) && c->page == (int)UI_SONG_PAGE_ARRANGE;
}

static int session_knob_count(const ui_ctx_t *c)
{
    if (is_song_arrange(c)) return 1;
    if (is_song(c)) return 6;
    return page_of(c) == UI_SESSION_PAGE_PATTERNS ? 5 : 4;
}

/* ------------------------------------------------- graphic view geometry --- */

#define ARR_ROWS     8          /* SONG arrangement: visible tracks */
#define ARR_SLOTS    4          /* SONG arrangement: visible slots */
#define PAT_ROWS     8          /* PATTERNS list: visible tracks */
#define PAT_COLS     4          /* PATTERNS list: visible patterns */
#define DL_WORDS_CAP 1900u      /* ui/backend_hal.c frame budget */
#define DL_RESERVE   220u       /* frame popup, toast and page counter */

/* The arrangement's first visible track: the stored scroll, moved just
 * enough to show the selected track (the view follows the track). */
static int song_top_for(const ui_ctx_t *c)
{
    int top = clamp_int(s.song_top, 0, SESSION_TRACKS - ARR_ROWS);
    int tr = clamp_track(c);

    if (tr < top) top = tr;
    if (tr > top + ARR_ROWS - 1) top = tr - (ARR_ROWS - 1);
    return clamp_int(top, 0, SESSION_TRACKS - ARR_ROWS);
}

/* The arrangement's first visible slot: follows the playhead while playing,
 * else the encoder scroll. */
static int song_left_for(const session_view_t *v)
{
    if (v->playing) return ((int)v->active_slot / ARR_SLOTS) * ARR_SLOTS;
    return clamp_int(s.song_left, 0, SESSION_SLOTS - ARR_SLOTS);
}

static int pat_top_for(void)
{
    int top = clamp_int(s.pat_top, 0, SESSION_TRACKS - PAT_ROWS);

    if (s.pat_row >= 0) {
        if (s.pat_row < top) top = s.pat_row;
        if (s.pat_row > top + PAT_ROWS - 1) top = s.pat_row - (PAT_ROWS - 1);
    }
    return clamp_int(top, 0, SESSION_TRACKS - PAT_ROWS);
}

void ui_session_page_changed(ui_ctx_t *c)
{
    setup_defaults();
    s.pat_row = -1;
    if (c) {
        int n = session_knob_count(c);

        if (c->hl < 0 || c->hl >= n) c->hl = 0;
    }
}

#if !defined(__arm__)
/* Host tests only: the board image never reads the list cursor. */
int ui_session_pattern_row(void)
{
    setup_defaults();
    return s.pat_row;
}
#endif

void ui_session_enter(ui_ctx_t *c)
{
    const session_view_t *v = session_view_get();
    int n;

    setup_defaults();
    if (c) {
        c->page = 0;
        n = session_knob_count(c);
        c->hl = (s.last_knob >= 0 && s.last_knob < n) ? (int8_t)s.last_knob : 0;
        s.pat_row = -1;
        s.brush_pat = (int8_t)clamp_int(s.brush_pat, 0, SESSION_PATTERNS - 1);
        if (v->active_pattern < SESSION_PATTERNS)
            s.pat_sel = (int8_t)v->active_pattern;
    }
}

/* ---------------------------------------------------------------- pads --- */

static void clips_pad(ui_ctx_t *c, int idx)
{
    const session_view_t *v = session_view_get();
    int tr = clamp_track(c);

    if (c->shift) {
        if (v->clip_used[tr][idx])
            send_cmd(SESSION_CMD_CLIP_DELETE, tr, idx, 0);
        return;
    }
    /* The tapped pad becomes the CLIP # selection, so the knob, COPY,
     * PASTE and CLEAR all act on the clip the user just touched. */
    s.clip_sel = (int8_t)idx;
    if (v->playing_clip[tr] == idx) {
        send_cmd(SESSION_CMD_CLIP_STOP, tr, 0, 0);
        return;
    }
    if (v->clip_used[tr][idx])
        send_cmd(SESSION_CMD_CLIP_LAUNCH, tr, idx, 0);
    else
        /* An empty pad makes a new blank clip there and plays it, so the
         * next STEP edits go into the new clip. */
        send_cmd(SESSION_CMD_CLIP_NEW, tr, idx, 0);
}

static void patterns_pad(ui_ctx_t *c, int idx)
{
    const session_view_t *v = session_view_get();

    if (c->shift) {
        if (v->pattern_used[idx] && idx != (int)v->active_pattern)
            send_cmd(SESSION_CMD_PATTERN_DELETE, idx, 0, 0);
        return;
    }
    if (v->pattern_used[idx]) {
        s.pat_sel = (int8_t)idx;
        send_cmd(SESSION_CMD_PATTERN_SWITCH, idx, 0, 0);
    } else {
        send_cmd(SESSION_CMD_CAPTURE, idx, 0, 0);
    }
}

static void song_pad(ui_ctx_t *c, int idx)
{
    const session_view_t *v = session_view_get();

    if (c->shift || v->slot_pat[idx] == s.brush_pat)
        send_cmd(SESSION_CMD_SONG_CLEAR, idx, 0, 0);
    else
        send_cmd(SESSION_CMD_SONG_STAMP, idx, s.brush_pat,
                 s.slot_reps >= 32 ? (uint8_t)SESSION_REPS_INF
                                   : (uint8_t)s.slot_reps);
}

void ui_session_pad(ui_ctx_t *c, int row, int col, int vel, bool down)
{
    const session_view_t *v;
    int song;
    ui_session_page_t page;
    int idx;
    int tr;

    (void)vel;
    if (!c || !down || row < 0 || row > 7) return;
    setup_defaults();
    v = session_view_get();
    song = is_song(c);
    page = page_of(c);

    if (col >= 16 && col <= 17) {
        tr = (col == 16) ? row : 8 + row;
        if (!song && page == UI_SESSION_PAGE_PATTERNS &&
            v->pattern_len_mode[s.pat_sel] == SESSION_LEN_ANCHOR) {
            send_cmd(SESSION_CMD_PATTERN_ANCHOR, s.pat_sel, tr, 0);
        } else {
            c->focus_track = (int8_t)tr;
        }
        return;
    }
    if (col < 0 || col > 15) return;
    idx = row * 16 + col;

    if (song) song_pad(c, idx);
    else if (page == UI_SESSION_PAGE_PATTERNS) patterns_pad(c, idx);
    else clips_pad(c, idx);
}

/* ------------------------------------------------------------- buttons --- */

static void session_capture_for(const ui_ctx_t *c)
{
    const session_view_t *v = session_view_get();
    int slot = -1;

    if (!is_song(c) && page_of(c) == UI_SESSION_PAGE_PATTERNS &&
        s.pat_sel >= 0 && !v->pattern_used[s.pat_sel])
        slot = s.pat_sel;
    send_cmd(SESSION_CMD_CAPTURE, slot, 0, 0);
}

void ui_session_button(ui_ctx_t *c, int btn, bool down)
{
    int song;
    ui_session_page_t page;

    if (!c || !down) return;
    setup_defaults();
    song = is_song(c);
    page = page_of(c);
    switch (btn) {
    case UI_BTN_ENC:
        if (!song)
            session_capture_for(c);
        break;
    case UI_BTN_COPY: {
        const session_view_t *v = session_view_get();
        int tr = clamp_track(c);

        if (!song && page == UI_SESSION_PAGE_CLIPS) {
            if (v->clip_used[tr][s.clip_sel]) {
                s.clip_src_tr = (int8_t)tr;
                s.clip_src = s.clip_sel;
            }
        } else if (!song && page == UI_SESSION_PAGE_PATTERNS) {
            if (v->pattern_used[s.pat_sel]) s.pat_src = s.pat_sel;
        } else if (song) {
            int slot = (c->hl >= 0 && c->hl < SESSION_SLOTS) ? c->hl : 0;

            if (v->slot_pat[slot] != SESSION_SLOT_EMPTY) {
                s.song_src_pat = v->slot_pat[slot];
                s.song_src_reps = v->slot_reps[slot] ? v->slot_reps[slot] : 1u;
                s.song_src_valid = 1u;
            }
        }
        break;
    }
    case UI_BTN_PASTE: {
        const session_view_t *v = session_view_get();
        int tr = clamp_track(c);

        if (!song && page == UI_SESSION_PAGE_CLIPS) {
            if (s.clip_src_tr >= 0 && s.clip_src >= 0 &&
                v->clip_used[s.clip_src_tr][s.clip_src]) {
                int dst = s.clip_sel;

                if (v->clip_used[tr][dst]) {
                    dst = -1;
                    for (int i = 0; i < SESSION_CLIPS; i++) {
                        if (!v->clip_used[tr][i]) { dst = i; break; }
                    }
                }
                if (dst >= 0 && !v->clip_used[tr][dst]) {
                    send_cmd(SESSION_CMD_CLIP_DUPLICATE,
                             (s.clip_src_tr << 7) | s.clip_src,
                             (tr << 7) | dst, 0);
                    s.clip_sel = (int8_t)dst;
                }
            }
        } else if (!song && page == UI_SESSION_PAGE_PATTERNS) {
            if (s.pat_src >= 0 && v->pattern_used[s.pat_src]) {
                int dst = s.pat_sel;

                if (v->pattern_used[dst]) {
                    dst = -1;
                    for (int i = 0; i < SESSION_PATTERNS; i++) {
                        if (!v->pattern_used[i]) { dst = i; break; }
                    }
                }
                if (dst >= 0 && !v->pattern_used[dst]) {
                    send_cmd(SESSION_CMD_PATTERN_DUPLICATE, s.pat_src, dst, 0);
                    s.pat_sel = (int8_t)dst;
                }
            }
        } else if (song && s.song_src_valid) {
            int dst = (c->hl >= 0 && c->hl < SESSION_SLOTS) ? c->hl : 0;

            if (v->slot_pat[dst] != SESSION_SLOT_EMPTY) {
                for (int i = dst + 1; i < SESSION_SLOTS; i++) {
                    if (v->slot_pat[i] == SESSION_SLOT_EMPTY) {
                        dst = i;
                        break;
                    }
                }
            }
            send_cmd(SESSION_CMD_SONG_STAMP, dst,
                     s.song_src_pat, s.song_src_reps);
            c->hl = dst;
        }
        break;
    }
    case UI_BTN_CLEAR: {
        const session_view_t *v = session_view_get();
        int tr = clamp_track(c);

        if (!song && page == UI_SESSION_PAGE_CLIPS) {
            if (v->clip_used[tr][s.clip_sel])
                send_cmd(SESSION_CMD_CLIP_DELETE, tr, s.clip_sel, 0);
        } else if (!song && page == UI_SESSION_PAGE_PATTERNS) {
            if (v->pattern_used[s.pat_sel] &&
                s.pat_sel != (int)v->active_pattern)
                send_cmd(SESSION_CMD_PATTERN_DELETE, s.pat_sel, 0, 0);
        } else if (song) {
            int slot = v->active_slot < SESSION_SLOTS
                       ? (int)v->active_slot : 0;

            if (v->slot_pat[slot] != SESSION_SLOT_EMPTY)
                send_cmd(SESSION_CMD_SONG_CLEAR, slot, 0, 0);
        }
        break;
    }
    case UI_BTN_A:
    case UI_BTN_B: {
        int n = session_knob_count(c);
        int hl = (c->hl >= 0 && c->hl < n) ? (int)c->hl : 0;
        int dir = btn == UI_BTN_A ? -1 : 1;

        if (is_song_arrange(c)) {
            /* A/B walk the 16 tracks; the view follows the track. */
            int tr = clamp_int(clamp_track(c) + dir, 0, SESSION_TRACKS - 1);

            c->focus_track = (int8_t)tr;
            s.song_top = (int8_t)song_top_for(c);
            break;
        }
        if (!song && page == UI_SESSION_PAGE_PATTERNS &&
            (s.pat_row >= 0 || (dir > 0 && hl == n - 1))) {
            /* Past the last knob, A/B walk the track list below. */
            int r = s.pat_row + dir;

            if (r < 0) {
                s.pat_row = -1;
                c->hl = (int8_t)(n - 1);
                s.last_knob = c->hl;
            } else {
                s.pat_row = (int8_t)clamp_int(r, 0, SESSION_TRACKS - 1);
                s.pat_top = (int8_t)pat_top_for();
            }
            break;
        }
        hl = (hl + n + dir) % n;
        c->hl = (int8_t)hl;
        s.last_knob = (int8_t)hl;
        break;
    }
    default:
        break;
    }
}

void ui_session_encoder(ui_ctx_t *c, int delta)
{
    int n;
    int hl;

    if (!c || delta == 0) return;
    setup_defaults();
    if (is_song_arrange(c)) {
        /* The timeline scrolls by whole views; it follows the playhead
         * while playing. */
        s.song_left = (int8_t)clamp_int(
            song_left_for(session_view_get()) + (delta > 0 ? 1 : -1) * ARR_SLOTS,
            0, SESSION_SLOTS - ARR_SLOTS);
        return;
    }
    if (!is_song(c) && page_of(c) == UI_SESSION_PAGE_PATTERNS &&
        s.pat_row >= 0) {
        s.pat_row = (int8_t)clamp_int(s.pat_row + (delta > 0 ? 1 : -1), 0,
                                      SESSION_TRACKS - 1);
        s.pat_top = (int8_t)pat_top_for();
        return;
    }
    n = session_knob_count(c);
    hl = (c->hl >= 0 && c->hl < n) ? (int)c->hl : 0;
    (void)ui_session_knob(c, hl, delta, c->shift != 0);
}

/* --------------------------------------------------------------- knobs --- */

static int active_pattern_slot(void)
{
    const session_view_t *v = session_view_get();

    return v->active_pattern < SESSION_PATTERNS ? v->active_pattern : 0;
}

int ui_session_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    const session_view_t *v = session_view_get();
    char val[20];
    int i;
    int tr;
    int song;
    ui_session_page_t page;

    (void)shift;
    if (!out) return -1;
    setup_defaults();
    ui_knob_slot_init15(out);
    for (i = 0; i < 15; i++) dim_slot(&out[i]);
    if (!c) return 0;
    tr = clamp_track(c);
    song = is_song(c);
    page = page_of(c);

    if (song && c->page == (int)UI_SONG_PAGE_ARRANGE) {
        /* The arrangement page has no knobs: nothing invisible is edited. */
        return 0;
    }
    if (song) {
        /* Fill K0 (VOL/CUE) and K5 (TEMPO) directly into `out` — no 900 B
         * local frame[15] and no uninitialised frame[5] under Shift (pages-1).
         * K5 stays TEMPO under Shift to match ui_session_knob() case 5. */
        ui_frame_knob_fill(c, 0, out);
        if (shift) {
            ui_knob_slot_t tempo = out[5];
            ui_frame_knob_fill(c, 1, out);
            out[5] = tempo;
        }
        out[0].field = 0;
        if (shift) {
            fmt_reps(val, sizeof val, s.slot_reps);
            ui_knob_slot_set_range(&out[1], "SLOT REPS", val,
                                   (float)s.slot_reps, 1.0f, 32.0f, 1);
        } else {
            fmt_pat(val, sizeof val, s.brush_pat, 0);
            ui_knob_slot_set_range(&out[1], "BRUSH PAT", val,
                                   (float)s.brush_pat, 0.0f,
                                   (float)(SESSION_PATTERNS - 1), 1);
        }
        ui_snprintf(val, sizeof val, "%s",
                    v->play_mode == SESSION_PLAY_LOOP ? "ON" : "OFF");
        ui_knob_slot_set_range(&out[2], "LOOP", val,
                               v->play_mode == SESSION_PLAY_LOOP ? 1.0f : 0.0f,
                               0.0f, 1.0f, 2);
        ui_snprintf(val, sizeof val, "%s", song_quant_name(v->song_quant));
        ui_knob_slot_set_range(&out[3], "SWAP QNT", val,
                               (float)v->song_quant, 0.0f, 2.0f, 3);
        ui_snprintf(val, sizeof val, "%s", sync_name(v->tempo_sync));
        ui_knob_slot_set_range(&out[4], "TEMPO SYN", val,
                               (float)v->tempo_sync, 0.0f, 1.0f, 4);
        out[5].field = 5;
        return 1;
    }

    if (page == UI_SESSION_PAGE_PATTERNS) {
        fmt_pat(val, sizeof val, s.pat_sel,
                s.pat_sel == (int)v->active_pattern && v->live_dirty);
        ui_knob_slot_set_range(&out[0], "PATTERN #", val, (float)s.pat_sel,
                               0.0f, (float)(SESSION_PATTERNS - 1), 0);
        ui_snprintf(val, sizeof val, "%s",
                    len_mode_name(v->pattern_len_mode[s.pat_sel]));
        ui_knob_slot_set_range(&out[1], "LEN MODE", val,
                               (float)v->pattern_len_mode[s.pat_sel], 0.0f,
                               1.0f, 1);
        fmt_track(val, sizeof val, v->pattern_anchor[s.pat_sel]);
        ui_knob_slot_set_range(&out[2], "ANCH TRK", val,
                               (float)v->pattern_anchor[s.pat_sel], 0.0f,
                               (float)(SESSION_TRACKS - 1), 2);
        ui_snprintf(val, sizeof val, "%s", pat_quant_name(v->pat_quant));
        ui_knob_slot_set_range(&out[3], "PAT QNT", val, (float)v->pat_quant,
                               0.0f, 3.0f, 3);
        fmt_reps(val, sizeof val, s.slot_reps);
        ui_knob_slot_set_range(&out[4], "SLOT REPS", val,
                               (float)s.slot_reps, 1.0f, 32.0f, 4);
        return 1;
    }

    fmt_clip(val, sizeof val, s.clip_sel);
    ui_knob_slot_set_range(&out[0], "CLIP #", val, (float)s.clip_sel,
                           0.0f, (float)(SESSION_CLIPS - 1), 0);
    ui_snprintf(val, sizeof val, "%s",
                end_mode_name(v->clip_end[tr][s.clip_sel]));
    ui_knob_slot_set_range(&out[1], "END MODE", val,
                           (float)v->clip_end[tr][s.clip_sel], 0.0f, 1.0f,
                           1);
    ui_snprintf(val, sizeof val, "%s", clip_quant_name(v->clip_quant));
    ui_knob_slot_set_range(&out[2], "SWAP QNT", val,
                           (float)v->clip_quant, 0.0f, 2.0f, 2);
    ui_snprintf(val, sizeof val, "%s",
                v->pattern_len_mode[active_pattern_slot()] ==
                    SESSION_LEN_ANCHOR ? "ON" : "OFF");
    ui_knob_slot_set_range(&out[3], "SET ANCH", val,
                           v->pattern_len_mode[active_pattern_slot()] ==
                               SESSION_LEN_ANCHOR ? 1.0f : 0.0f,
                           0.0f, 1.0f, 3);
    return 1;
}

static int step_index(int cur, int delta, int lo, int hi)
{
    return clamp_int(cur + delta, lo, hi);
}

int ui_session_knob(ui_ctx_t *c, int knob, int delta_steps, int shift)
{
    const session_view_t *v = session_view_get();
    int tr;
    int d;

    if (!c || knob < 0 || knob >= 15 || delta_steps == 0) return 0;
    setup_defaults();
    tr = clamp_track(c);
    d = delta_steps * (shift ? 10 : 1);
#define SESSION_KNOB_OK() \
    (s.last_knob = (int8_t)knob, c->hl = (int8_t)knob, 1)

    if (is_song_arrange(c)) return 0;

    if (is_song(c)) {
        if (knob == 0) {
            if (ui_frame_knob_turn(c, 0, delta_steps, shift))
                return SESSION_KNOB_OK();
            return 0;
        }
        if (knob == 1) {
            if (shift) {
                s.slot_reps = (int8_t)step_index(s.slot_reps, delta_steps,
                                                 1, 32);
            } else {
                s.brush_pat = (int8_t)step_index(s.brush_pat, d, 0,
                                                 SESSION_PATTERNS - 1);
            }
            return SESSION_KNOB_OK();
        }
        if (knob == 2) {
            send_cmd(SESSION_CMD_SONG_PLAY_MODE,
                     v->play_mode == SESSION_PLAY_LOOP ? SESSION_PLAY_SONG
                                                       : SESSION_PLAY_LOOP,
                     0, 0);
            return SESSION_KNOB_OK();
        }
        if (knob == 3) {
            send_cmd(SESSION_CMD_SONG_SWAP_QUANT,
                     step_index(v->song_quant, delta_steps, 0,
                                SESSION_SONGQ_NOW), 0, 0);
            return SESSION_KNOB_OK();
        }
        if (knob == 4) {
            send_cmd(SESSION_CMD_SONG_TEMPO_SYNC,
                     v->tempo_sync == SESSION_SYNC_SONG ? SESSION_SYNC_LOCK
                                                        : SESSION_SYNC_SONG,
                     0, 0);
            return SESSION_KNOB_OK();
        }
        if (knob == 5) {
            if (ui_frame_knob_turn(c, 5, delta_steps, 0))
                return SESSION_KNOB_OK();
            return 0;
        }
        return 0;
    }

    if (page_of(c) == UI_SESSION_PAGE_PATTERNS) {
        if (knob == 0) {
            s.pat_sel = (int8_t)step_index(s.pat_sel, d, 0,
                                           SESSION_PATTERNS - 1);
            return SESSION_KNOB_OK();
        }
        if (knob == 1) {
            send_cmd(SESSION_CMD_PATTERN_LEN, s.pat_sel,
                     v->pattern_len_mode[s.pat_sel] == SESSION_LEN_ANCHOR
                         ? SESSION_LEN_LONGEST : SESSION_LEN_ANCHOR, 0);
            return SESSION_KNOB_OK();
        }
        if (knob == 2) {
            send_cmd(SESSION_CMD_PATTERN_ANCHOR, s.pat_sel,
                     step_index(v->pattern_anchor[s.pat_sel], d, 0,
                                SESSION_TRACKS - 1), 0);
            return SESSION_KNOB_OK();
        }
        if (knob == 3) {
            send_cmd(SESSION_CMD_PAT_QUANT,
                     step_index(v->pat_quant, delta_steps, 0,
                                SESSION_PATQ_END), 0, 0);
            return SESSION_KNOB_OK();
        }
        if (knob == 4) {
            s.slot_reps = (int8_t)step_index(s.slot_reps, delta_steps, 1, 32);
            return SESSION_KNOB_OK();
        }
        return 0;
    }

    if (knob == 0) {
        s.clip_sel = (int8_t)step_index(s.clip_sel, d, 0, SESSION_CLIPS - 1);
        return SESSION_KNOB_OK();
    }
    if (knob == 1) {
        send_cmd(SESSION_CMD_CLIP_END, tr, s.clip_sel,
                 v->clip_end[tr][s.clip_sel] == SESSION_END_STOP
                     ? SESSION_END_LOOP : SESSION_END_STOP);
        return SESSION_KNOB_OK();
    }
    if (knob == 2) {
        send_cmd(SESSION_CMD_CLIP_QUANT,
                 step_index(v->clip_quant, delta_steps, 0, SESSION_SWAP_PAT),
                 0, 0);
        return SESSION_KNOB_OK();
    }
    if (knob == 3) {
        send_cmd(SESSION_CMD_SET_ANCHOR, delta_steps > 0 ? 1 : 0, tr, 0);
        return SESSION_KNOB_OK();
    }
    return 0;
#undef SESSION_KNOB_OK
}

/* ---------------------------------------------------------------- draw --- */

static void header(ui_ctx_t *c, const session_view_t *v)
{
    const ui_theme_t *t = ui_mode_theme(c);
    char left[16];
    char ctx[40];
    char right[24];
    int pat = active_pattern_slot();
    int bars = v->pattern_bars[pat] ? v->pattern_bars[pat] : 1;

    ui_snprintf(left, sizeof left, "SONG");
    if (is_song(c)) {
        ui_snprintf(ctx, sizeof ctx, "// SONG - S%03d", v->active_slot + 1);
    } else if (page_of(c) == UI_SESSION_PAGE_PATTERNS) {
        char pv[12];

        fmt_pat(pv, sizeof pv, pat,
                pat == (int)v->active_pattern && v->live_dirty);
        ui_snprintf(ctx, sizeof ctx, "// PATTERNS - %s", pv);
    } else {
        ui_snprintf(ctx, sizeof ctx, "// CLIPS - T%02d", clamp_track(c) + 1);
    }

    bt_header(c->dl, t, left, ctx, c->playing != 0, false);

    if (v->pattern_len_mode[pat] == SESSION_LEN_ANCHOR) {
        ui_snprintf(right, sizeof right, "ANCH T%02d (%dB)",
                    v->pattern_anchor[pat] + 1, bars);
    } else {
        ui_snprintf(right, sizeof right, "LONGEST (%dB)", bars);
    }
    /* Leave the far-right corner to the page counter (1/2) and the playing
     * dot; both used to draw on top of the last glyphs of "LONGEST (1B)". */
    bt_text_right(c->dl, 266, 22, UI_FONT_BT_11, t->red, right, 0,
                  UI_ROLE_NOW);
}

/* ------------------------------------------------- graphic view drawing --- */

/* Every graphic view spends from one EVE word budget, so a dense song can
 * never overflow the panel's display list: what does not fit is dropped,
 * notes first (they are drawn last). */
typedef struct {
    ui_dl_t *dl;
    size_t used;
    size_t cap;
} dl_budget_t;

static void bud_init(dl_budget_t *b, ui_dl_t *dl)
{
    b->dl = dl;
    b->used = ui_dl_eve_entries(dl);
    b->cap = DL_WORDS_CAP - DL_RESERVE;
}

static int bud_room(const dl_budget_t *b, size_t words)
{
    return b->used + words <= b->cap &&
           b->dl->count < UI_DL_MAX_COMMANDS - 16;
}

static int bud_rect(dl_budget_t *b, int x0, int y0, int x1, int y1,
                    uint32_t rgb, ui_role_t role)
{
    if (x1 < x0 || y1 < y0 || !bud_room(b, 5u)) return 0;
    /* Inclusive corners: a one-pixel line is x0 == x1 (gfx ends are open). */
    gfx_rect(b->dl, x0, y0, x1 + 1, y1 + 1, rgb, role);
    b->used += 5u;
    return 1;
}

/* A one-pixel line.  The playheads are drawn as lines, not rectangles: a
 * full-height line is a gridline to ui_backend_soft_validate_guard(), so a
 * playhead may cross a label (a rectangle may not), and the label can stay
 * on screen while the line sweeps over it. */
static int bud_line(dl_budget_t *b, int x0, int y0, int x1, int y1,
                    uint32_t rgb, ui_role_t role)
{
    if (!bud_room(b, 5u)) return 0;
    gfx_line(b->dl, x0, y0, x1, y1, rgb, role);
    b->used += 5u;
    return 1;
}

static int bud_text(dl_budget_t *b, int x, int baseline, int font,
                    uint32_t rgb, const char *str, ui_role_t role)
{
    /* ui/backend_hal.c charges 4 + one word per glyph, the worst case. */
    size_t words = 4u + strlen(str);

    if (!bud_room(b, words)) return 0;
    bt_text(b->dl, x, baseline, font, rgb, str, 0, role);
    b->used += words;
    return 1;
}

/* Black on the bright track colours, white on the dark ones: the choice
 * with the higher WCAG contrast (the crossover is relative luminance
 * 0.1791).  The palette is constant, so the 16 decisions are memoised per
 * theme instead of running the sRGB curve every frame.  Returns the role
 * that goes with the colour. */
static float srgb_lum(uint32_t rgb)
{
    float v[3];
    int i;

    v[0] = (float)((rgb >> 16) & 0xFFu) / 255.0f;
    v[1] = (float)((rgb >> 8) & 0xFFu) / 255.0f;
    v[2] = (float)(rgb & 0xFFu) / 255.0f;
    for (i = 0; i < 3; i++)
        v[i] = (v[i] <= 0.04045f) ? v[i] / 12.92f
                                  : fast_powf((v[i] + 0.055f) / 1.055f, 2.4f);
    return 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2];
}

static ui_role_t on_track(const ui_theme_t *t, int track, uint32_t *rgb)
{
    static const ui_theme_t *memo_theme;
    static uint8_t memo_ink[16];
    int i;

    if (memo_theme != t) {
        for (i = 0; i < 16; i++)
            memo_ink[i] = srgb_lum(t->track_colors[i]) > 0.1791f ? 0u : 1u;
        memo_theme = t;
    }
    if (memo_ink[track & 15]) {
        *rgb = t->ink;
        return UI_ROLE_INK;
    }
    *rgb = t->paper;
    return UI_ROLE_PAPER;
}

static void note_name(char *out, size_t cap, int note)
{
    static const char *const names[12] = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
    };

    if (note < 0) note = 0;
    if (note > 127) note = 127;
    ui_snprintf(out, cap, "%s%d", names[note % 12], note / 12 - 1);
}

static void track_label(const ui_ctx_t *c, int t, char *out, size_t cap)
{
    const char *eng = NULL;

    if (c && c->p) eng = engine_type_name((int)c->p->track[t].engine);
    if (eng && eng[0]) {
        char sh[5];
        int i;

        for (i = 0; i < 4 && eng[i]; i++)
            sh[i] = (char)((eng[i] >= 'a' && eng[i] <= 'z')
                           ? eng[i] - 32 : eng[i]);
        sh[i] = '\0';
        ui_snprintf(out, cap, "T%02d %s", t + 1, sh);
    } else {
        ui_snprintf(out, cap, "T%02d", t + 1);
    }
}

/* CLIPS: the selected clip as 8 lanes over 16 steps (the page under the
 * playhead while it plays), notes as bars with their length and name. */
#define ROLL_X0 26
#define ROLL_X1 314
#define ROLL_Y0 108
#define ROLL_LH 15

static int roll_x(int st)
{
    return ROLL_X0 + (st * (ROLL_X1 - ROLL_X0)) / 16;
}

static void draw_clip_roll(ui_ctx_t *c, dl_budget_t *b)
{
    const ui_theme_t *t = ui_mode_theme(c);
    session_clip_info_t ci;
    int tr = clamp_track(c);
    int clip = s.clip_sel;
    int ph, first, pages, lane, st;
    char buf[24];

    if (session_view_clip_info(tr, clip, &ci) != 0) {
        ui_snprintf(buf, sizeof buf, "T%02d C%03d  EMPTY", tr + 1, clip + 1);
        bt_text_center(b->dl, 160, 172, UI_FONT_BT_11, t->grey, buf, 0,
                       UI_ROLE_GREY);
        return;
    }
    ph = session_view_clip_step(tr, clip);
    pages = (ci.steps + 15) / 16;
    first = ph >= 0 ? (ph / 16) * 16 : 0;

    /* Lane labels and the grid: lanes, steps, beats. */
    for (lane = 0; lane < 8; lane++) {
        int y = ROLL_Y0 + lane * ROLL_LH;

        ui_snprintf(buf, sizeof buf, "%d", lane + 1);
        (void)bud_text(b, 8, y + 11, UI_FONT_BT_8, t->grey, buf,
                       UI_ROLE_GREY);
        (void)bud_rect(b, ROLL_X0, y, ROLL_X1, y, t->faint, UI_ROLE_FAINT);
    }
    (void)bud_rect(b, ROLL_X0, ROLL_Y0 + 8 * ROLL_LH, ROLL_X1,
                   ROLL_Y0 + 8 * ROLL_LH, t->faint, UI_ROLE_FAINT);
    for (st = 0; st <= 16; st++) {
        int x = roll_x(st);
        int beat = (st % 4) == 0;

        (void)bud_rect(b, x, ROLL_Y0, x, ROLL_Y0 + 8 * ROLL_LH,
                       beat ? t->grey : t->faint,
                       beat ? UI_ROLE_GREY : UI_ROLE_FAINT);
    }
    if (pages > 1) {
        ui_snprintf(buf, sizeof buf, "%d/%d", first / 16 + 1, pages);
        (void)bud_text(b, 2, ROLL_Y0 + 8 * ROLL_LH + 10, UI_FONT_BT_8,
                       t->grey, buf, UI_ROLE_GREY);
    }

    /* Notes: a bar per step event, as long as its length (ties run on). */
    for (lane = 0; lane < 8; lane++) {
        int y = ROLL_Y0 + lane * ROLL_LH;

        for (st = first; st < first + 16 && st < (int)ci.steps; st++) {
            const seq_lane_step_t *cell =
                session_view_clip_cell(tr, clip, lane, st);
            int col = st - first;
            int len, x0, x1, w;

            if (!cell || !(cell->flags & SEQ_LANE_FLAG_ON)) continue;
            len = seq_lane_length_32(cell);
            if (len > 16 * 32) len = 16 * 32;
            x0 = roll_x(col) + 1;
            x1 = roll_x(col) + ((roll_x(col + 1) - roll_x(col)) * len) / 32;
            if (x1 > ROLL_X1 - 1) x1 = ROLL_X1 - 1;
            if (x1 < x0 + 2) x1 = x0 + 2;
            if (!bud_rect(b, x0, y + 2, x1, y + ROLL_LH - 2, t->ink,
                          UI_ROLE_INK))
                return;
            note_name(buf, sizeof buf, cell->note);
            w = gfx_text_w(UI_FONT_BT_8, buf);
            if (w + 2 <= x1 - x0)
                (void)bud_text(b, x0 + 2, y + 11, UI_FONT_BT_8, t->onInk,
                               buf, UI_ROLE_ON_INK);
        }
    }

    /* The playhead (a gridline, so a note label may run under it). */
    if (ph >= first && ph < first + 16) {
        int x = roll_x(ph - first);

        (void)bud_line(b, x, ROLL_Y0 - 2, x, ROLL_Y0 + 8 * ROLL_LH + 2,
                       t->red, UI_ROLE_NOW);
    }
}

/* PATTERNS: the tracks (rows) against four patterns (columns) with the clip
 * each track points at; A/B past the last knob walk the rows. */
#define PG_X0 56
#define PG_X1 314
#define PG_Y0 104
#define PG_HDR 12
#define PG_RH 15

static void draw_pattern_grid(ui_ctx_t *c, const session_view_t *v,
                              dl_budget_t *b)
{
    const ui_theme_t *t = ui_mode_theme(c);
    int first = (s.pat_sel / PAT_COLS) * PAT_COLS;
    int top = pat_top_for();
    int cw = (PG_X1 - PG_X0) / PAT_COLS;
    int gy0 = PG_Y0 + PG_HDR;
    int gy1 = gy0 + PAT_ROWS * PG_RH;
    int k, r;
    char buf[24];

    /* Column headers: the selected pattern is inverted, the playing one is
     * red. */
    for (k = 0; k < PAT_COLS; k++) {
        int p = first + k;
        int x = PG_X0 + k * cw;
        int sel = p == s.pat_sel;
        int now = p == (int)v->active_pattern;

        if (p >= SESSION_PATTERNS) break;
        fmt_pat(buf, sizeof buf, p, 0);
        if (sel) {
            (void)bud_rect(b, x + 1, PG_Y0, x + cw - 1, gy0 - 1, t->ink,
                           UI_ROLE_INK);
            (void)bud_text(b, x + 4, PG_Y0 + 9, UI_FONT_BT_8, t->onInk, buf,
                           UI_ROLE_ON_INK);
        } else {
            (void)bud_text(b, x + 4, PG_Y0 + 9, UI_FONT_BT_8,
                           now ? t->red : (v->pattern_used[p] ? t->ink
                                                              : t->faint),
                           buf, now ? UI_ROLE_NOW
                                    : (v->pattern_used[p] ? UI_ROLE_INK
                                                          : UI_ROLE_FAINT));
        }
        (void)bud_rect(b, x, gy0, x, gy1, t->faint, UI_ROLE_FAINT);
    }
    (void)bud_rect(b, PG_X1, gy0, PG_X1, gy1, t->faint, UI_ROLE_FAINT);

    for (r = 0; r < PAT_ROWS; r++) {
        int tr = top + r;
        int y = gy0 + r * PG_RH;
        int cur = tr == s.pat_row;

        if (tr >= SESSION_TRACKS) break;
        (void)bud_rect(b, 4, y, PG_X1, y, t->faint, UI_ROLE_FAINT);
        track_label(c, tr, buf, sizeof buf);
        if (cur) {
            (void)bud_rect(b, 4, y + 1, PG_X0 - 3, y + PG_RH - 1, t->ink,
                           UI_ROLE_INK);
            (void)bud_text(b, 6, y + 11, UI_FONT_BT_8, t->onInk, buf,
                           UI_ROLE_ON_INK);
        } else {
            (void)bud_text(b, 6, y + 11, UI_FONT_BT_8,
                           tr == clamp_track(c) ? t->ink : t->grey, buf,
                           tr == clamp_track(c) ? UI_ROLE_INK : UI_ROLE_GREY);
        }
        for (k = 0; k < PAT_COLS; k++) {
            int p = first + k;
            int x = PG_X0 + k * cw;
            int ptr;

            if (p >= SESSION_PATTERNS || !v->pattern_used[p]) continue;
            ptr = v->pattern_ptr[p][tr];
            if (ptr < 0) {
                /* A dot, not faint: text has to clear the 3:1 accent floor. */
                (void)bud_text(b, x + 6, y + 11, UI_FONT_BT_8, t->grey,
                               "\xc2\xb7", UI_ROLE_GREY);
                continue;
            }
            fmt_clip(buf, sizeof buf, ptr);
            (void)bud_text(b, x + 6, y + 11, UI_FONT_BT_8,
                           cur ? t->ink : t->grey, buf,
                           cur ? UI_ROLE_INK : UI_ROLE_GREY);
        }
    }
    (void)bud_rect(b, 4, gy1, PG_X1, gy1, t->faint, UI_ROLE_FAINT);
    /* Scroll bar: which 8 of the 16 tracks are shown. */
    (void)bud_rect(b, 1, gy0 + (top * (gy1 - gy0)) / SESSION_TRACKS, 2,
                   gy0 + ((top + PAT_ROWS) * (gy1 - gy0)) / SESSION_TRACKS - 1,
                   t->grey, UI_ROLE_GREY);

    /* The playhead moves through the playing pattern's column. */
    if (v->active_pattern < SESSION_PATTERNS &&
        (int)v->active_pattern >= first &&
        (int)v->active_pattern < first + PAT_COLS) {
        uint32_t pos = 0, len = 1;

        if (session_view_pattern_pos(&pos, &len) == 0 && len > 0u) {
            int x = PG_X0 + ((int)v->active_pattern - first) * cw +
                    (int)((pos * (uint32_t)(cw - 2)) / len) + 1;

            (void)bud_line(b, x, gy0, x, gy1, t->red, UI_ROLE_NOW);
        }
    }
}

/* SONG arrangement: 16 tracks (8 visible) over four timeline slots, each
 * block the clip the slot's pattern plays on that track, with its notes. */
#define AR_X0 46
#define AR_X1 316
#define AR_Y0 44
#define AR_RH 23

static void draw_song_arrange(ui_ctx_t *c, const session_view_t *v,
                              dl_budget_t *b)
{
    const ui_theme_t *t = ui_mode_theme(c);
    int top = song_top_for(c);
    int left = song_left_for(v);
    int sw = (AR_X1 - AR_X0) / ARR_SLOTS;
    int sel = clamp_track(c);
    int k, r, blocks_left, ph_x;
    char buf[24];

    /* Ruler: slot number, pattern and repeats; the playing slot is red. */
    for (k = 0; k < ARR_SLOTS; k++) {
        int sl = left + k;
        int x = AR_X0 + k * sw;
        int now = v->playing && sl == (int)v->active_slot;

        if (sl >= SESSION_SLOTS) break;
        if (v->slot_pat[sl] == SESSION_SLOT_EMPTY) {
            ui_snprintf(buf, sizeof buf, "S%03d", sl + 1);
        } else {
            char rp[8];

            fmt_reps(rp, sizeof rp, v->slot_reps[sl]);
            ui_snprintf(buf, sizeof buf, "S%03d P%03d %s", sl + 1,
                        v->slot_pat[sl] + 1, rp);
        }
        (void)bud_text(b, x + 3, AR_Y0 - 4, UI_FONT_BT_8,
                       now ? t->red : t->grey, buf,
                       now ? UI_ROLE_NOW : UI_ROLE_GREY);
        (void)bud_rect(b, x, AR_Y0, x, AR_Y0 + ARR_ROWS * AR_RH, t->faint,
                       UI_ROLE_FAINT);
    }
    (void)bud_rect(b, AR_X1, AR_Y0, AR_X1, AR_Y0 + ARR_ROWS * AR_RH, t->faint,
                   UI_ROLE_FAINT);

    /* Room kept back for the clip numbers: they are drawn after the notes
     * and the playhead (so the line never covers them), and a dense song
     * must not let the notes eat their budget.  8 words per label (4 + 4
     * glyphs), 15 for the three playhead lines, 5 for the scroll bar. */
    const size_t label_reserve = (size_t)ARR_ROWS * ARR_SLOTS * 8u + 20u;

    /* Where the playhead is (drawn before the clip numbers). */
    {
        uint32_t pos = 0, len = 1;

        ph_x = -100;
        if (v->playing && (int)v->active_slot >= left &&
            (int)v->active_slot < left + ARR_SLOTS &&
            session_view_pattern_pos(&pos, &len) == 0 && len > 0u)
            ph_x = AR_X0 + ((int)v->active_slot - left) * sw + 2 +
                   (int)((pos * (uint32_t)(sw - 4)) / len);
    }

    /* Track labels and the blocks. */
    blocks_left = ARR_ROWS * ARR_SLOTS;
    for (r = 0; r < ARR_ROWS; r++) {
        int tr = top + r;
        int y = AR_Y0 + r * AR_RH;

        (void)bud_rect(b, 2, y, AR_X1, y, t->faint, UI_ROLE_FAINT);
        track_label(c, tr, buf, sizeof buf);
        if (tr == sel) {
            (void)bud_rect(b, 2, y + 1, AR_X0 - 5, y + AR_RH - 1, t->ink,
                           UI_ROLE_INK);
            (void)bud_text(b, 4, y + 10, UI_FONT_BT_8, t->onInk, buf,
                           UI_ROLE_ON_INK);
        } else {
            (void)bud_text(b, 4, y + 10, UI_FONT_BT_8, t->grey, buf,
                           UI_ROLE_GREY);
        }
    }
    (void)bud_rect(b, 2, AR_Y0 + ARR_ROWS * AR_RH, AR_X1,
                   AR_Y0 + ARR_ROWS * AR_RH, t->faint, UI_ROLE_FAINT);

    for (r = 0; r < ARR_ROWS; r++) {
        int tr = top + r;
        int y = AR_Y0 + r * AR_RH;

        for (k = 0; k < ARR_SLOTS; k++, blocks_left--) {
            int sl = left + k;
            int x = AR_X0 + k * sw;
            int p, clip, lane, quota, drawn = 0;
            session_clip_info_t ci;
            uint32_t pticks, cticks, lrgb;
            ui_role_t lrole;

            if (sl >= SESSION_SLOTS || v->slot_pat[sl] == SESSION_SLOT_EMPTY)
                continue;
            p = v->slot_pat[sl];
            if (p >= SESSION_PATTERNS || !v->pattern_used[p]) continue;
            clip = v->pattern_ptr[p][tr];
            if (clip < 0 || session_view_clip_info(tr, clip, &ci) != 0)
                continue;
            if (!bud_rect(b, x + 2, y + 2, x + sw - 2, y + AR_RH - 2,
                          t->track_colors[tr & 15], UI_ROLE_TRACK))
                continue;

            /* Notes: one mark per lane event, deduped to pixels, within
             * this block's share of what is left of the budget. */
            pticks = (uint32_t)v->pattern_bars[p] * SESSION_BAR_TICKS;
            cticks = (uint32_t)ci.steps * ci.step_ticks;
            if (pticks == 0u || cticks == 0u) continue;
            quota = blocks_left > 0
                ? (int)(((b->cap > b->used + label_reserve)
                         ? b->cap - b->used - label_reserve : 0u) /
                        (5u * (size_t)blocks_left))
                : 0;
            lrole = on_track(t, tr, &lrgb);
            for (lane = 0; lane < 8 && drawn < quota; lane++) {
                int ly = y + 11 + (lane * 9) / 8;
                int last_x = -1;
                int st;

                for (st = 0; st < (int)ci.steps && drawn < quota; st++) {
                    const seq_lane_step_t *cell =
                        session_view_clip_cell(tr, clip, lane, st);
                    uint32_t tk;

                    if (!cell || !(cell->flags & SEQ_LANE_FLAG_ON)) continue;
                    for (tk = (uint32_t)st * ci.step_ticks; tk < pticks;
                         tk += cticks) {
                        int nx = x + 2 + (int)((tk * (uint32_t)(sw - 4)) / pticks);
                        int nw = (int)((ci.step_ticks * (uint32_t)(sw - 4)) / pticks);

                        if (nw < 1) nw = 1;
                        if (nx > last_x && drawn < quota) {
                            if (!bud_rect(b, nx, ly, nx + nw - 1, ly,
                                          lrgb, lrole))
                                break;
                            drawn++;
                            last_x = nx + nw - 1;
                        }
                        if (ci.end_mode == SESSION_END_STOP) break;
                    }
                }
            }
        }
    }

    /* The playhead through the playing slot: a 1 px paper edge either side
     * of the red core, so it stays visible on T01 (whose block colour is
     * almost the playhead red) and over the yellow/orange tracks.  Drawn as
     * lines so the block labels can stay under it (see bud_line). */
    if (ph_x > 0) {
        int y1 = AR_Y0 + ARR_ROWS * AR_RH;

        (void)bud_line(b, ph_x - 1, AR_Y0, ph_x - 1, y1, t->paper,
                       UI_ROLE_PAPER);
        (void)bud_line(b, ph_x, AR_Y0, ph_x, y1, t->red, UI_ROLE_NOW);
        (void)bud_line(b, ph_x + 1, AR_Y0, ph_x + 1, y1, t->paper,
                       UI_ROLE_PAPER);
    }

    /* Clip numbers last, over the playhead: the line may cross a block, the
     * number must stay readable. */
    for (r = 0; r < ARR_ROWS; r++) {
        int tr = top + r;
        int y = AR_Y0 + r * AR_RH;

        for (k = 0; k < ARR_SLOTS; k++) {
            int sl = left + k;
            int x = AR_X0 + k * sw;
            int p, clip;
            session_clip_info_t ci;
            uint32_t lrgb;
            ui_role_t lrole;

            if (sl >= SESSION_SLOTS || v->slot_pat[sl] == SESSION_SLOT_EMPTY)
                continue;
            p = v->slot_pat[sl];
            if (p >= SESSION_PATTERNS || !v->pattern_used[p]) continue;
            clip = v->pattern_ptr[p][tr];
            if (clip < 0 || session_view_clip_info(tr, clip, &ci) != 0)
                continue;
            fmt_clip(buf, sizeof buf, clip);
            lrole = on_track(t, tr, &lrgb);
            (void)bud_text(b, x + 4, y + 9, UI_FONT_BT_8, lrgb, buf, lrole);
        }
    }
    /* Scroll bar: which 8 of the 16 tracks are shown. */
    {
        int h = ARR_ROWS * AR_RH;

        (void)bud_rect(b, AR_X0 - 3, AR_Y0 + (top * h) / SESSION_TRACKS,
                       AR_X0 - 2,
                       AR_Y0 + ((top + ARR_ROWS) * h) / SESSION_TRACKS - 1,
                       t->grey, UI_ROLE_GREY);
    }
}

uint32_t ui_session_anim_sig(const ui_ctx_t *c)
{
    const session_view_t *v;
    uint32_t pos = 0, len = 1;

    if (!c || !c->playing) return 0u;
    setup_defaults();
    v = session_view_get();
    if (is_song(c)) {
        if (c->page != (int)UI_SONG_PAGE_ARRANGE) return 0u;
        if (session_view_pattern_pos(&pos, &len) != 0 || len == 0u) return 0u;
        /* About one step of the block width per change. */
        return 1u + (uint32_t)v->active_slot * 256u + (pos * 64u) / len;
    }
    if (page_of(c) == UI_SESSION_PAGE_PATTERNS) {
        if (session_view_pattern_pos(&pos, &len) != 0 || len == 0u) return 0u;
        return 1u + (uint32_t)v->active_pattern * 256u + (pos * 64u) / len;
    }
    return (uint32_t)(session_view_clip_step(clamp_track(c), s.clip_sel) + 1);
}

void ui_session_draw(ui_ctx_t *c)
{
    const ui_theme_t *t;
    const session_view_t *v;
    ui_knob_slot_t slots[15];
    dl_budget_t bud;
    int n;
    int hl;

    if (!c || !c->dl) return;
    t = ui_mode_theme(c);
    v = session_view_get();
    setup_defaults();
    n = session_knob_count(c);
    hl = (c->hl >= 0 && c->hl < n) ? (int)c->hl : 0;
    c->hl = (int8_t)hl;
    header(c, v);
    if (is_song_arrange(c)) {
        bud_init(&bud, c->dl);
        draw_song_arrange(c, v, &bud);
        return;
    }
    ui_session_knob_map(c, 0, slots);
    if (is_song(c)) {
        ui_mode_knob_board(c->dl, t, slots, hl, NULL, NULL);
        return;
    }
    /* CLIPS and PATTERNS use one row of knobs; the view fills the rest.
     * While the PATTERNS list cursor is active no knob is highlighted. */
    ui_mode_knob_board_rows(c->dl, t, slots,
                            (page_of(c) == UI_SESSION_PAGE_PATTERNS &&
                             s.pat_row >= 0) ? -1 : hl,
                            NULL, NULL, 1);
    bud_init(&bud, c->dl);
    if (page_of(c) == UI_SESSION_PAGE_PATTERNS)
        draw_pattern_grid(c, v, &bud);
    else
        draw_clip_roll(c, &bud);
}

/* ----------------------------------------------------------------- LEDs --- */

static void set_rgb(uint8_t rgb[8][20][3], int r, int c,
                    int rd, int g, int b)
{
    if (r < 0 || r > 7 || c < 0 || c > 19) return;
    rgb[r][c][0] = (uint8_t)rd;
    rgb[r][c][1] = (uint8_t)g;
    rgb[r][c][2] = (uint8_t)b;
}

void ui_session_rgb(ui_ctx_t *c, uint8_t rgb[8][20][3])
{
    const session_view_t *v = session_view_get();
    int song = is_song(c);
    ui_session_page_t page = page_of(c);
    int tr = clamp_track(c);
    int pat = active_pattern_slot();
    int r, col, t;

    if (!rgb) return;

    for (r = 0; r < 8; r++) {
        for (col = 0; col < 16; col++) {
            int idx = r * 16 + col;
            int used = 0;
            int playing = 0;
            int queued = 0;
            int rest = 0;

            if (song) {
                used = v->slot_pat[idx] != SESSION_SLOT_EMPTY;
                playing = idx == (int)v->active_slot && used;
                queued = 0;
            } else if (page == UI_SESSION_PAGE_PATTERNS) {
                used = v->pattern_used[idx];
                playing = idx == (int)v->active_pattern;
                queued = idx == (int)v->queued_pattern;
            } else {
                used = v->clip_used[tr][idx];
                playing = v->playing_clip[tr] == idx;
                queued = v->queued_clip[tr] == idx;
                rest = v->clip_rest[tr] && playing;
            }

            if (playing && rest) {
                set_rgb(rgb, r, col, 10, 10, 10);
            } else if (playing) {
                set_rgb(rgb, r, col, 64, 0, 0);
            } else if (queued) {
                if (c && c->blink) set_rgb(rgb, r, col, 64, 0, 0);
                else set_rgb(rgb, r, col, 22, 0, 0);
            } else if (!used) {
                set_rgb(rgb, r, col, 0, 0, 0);
            } else {
                set_rgb(rgb, r, col, 14, 14, 14);
            }
        }
    }

    /* T01..T16 in cols 16/17: dim white = active clip, red = focused track,
     * red dot = anchor (rendered as a low red pad), faded = STOP resting. */
    for (t = 0; t < SESSION_TRACKS; t++) {
        int row = t & 7;
        int tcol = 16 + (t >> 3);
        int active = 0;
        int anchor = 0;
        int resting = 0;

        if (v->live_ptr[t] < SESSION_CLIPS)
            active = v->clip_used[t][v->live_ptr[t]];
        anchor = v->pattern_len_mode[pat] == SESSION_LEN_ANCHOR &&
                 v->pattern_anchor[pat] == t;
        resting = v->clip_rest[t];

        if (t == tr) set_rgb(rgb, row, tcol, 64, 0, 0);
        else if (anchor) set_rgb(rgb, row, tcol, 32, 0, 0);
        else if (resting) set_rgb(rgb, row, tcol, 5, 5, 5);
        else if (active) set_rgb(rgb, row, tcol, 14, 14, 14);
        else set_rgb(rgb, row, tcol, 0, 0, 0);
    }
}

void ui_session_leds(ui_ctx_t *c, uint8_t led[8][16])
{
    uint8_t rgb[8][20][3];
    int r, col;

    if (!led) return;
    memset(led, 0, sizeof(uint8_t) * 8u * 16u);
    memset(rgb, 0, sizeof rgb);
    ui_session_rgb(c, rgb);
    for (r = 0; r < 8; r++) {
        for (col = 0; col < 16; col++) {
            if (rgb[r][col][0] || rgb[r][col][1] || rgb[r][col][2])
                led[r][col] = ui_led_make(0, 1, 0);
        }
    }
}

/* ------------------------------------------------------------ inspection --- */

int ui_session_clip_sel(void) { setup_defaults(); return s.clip_sel; }
int ui_session_brush_pat(void) { setup_defaults(); return s.brush_pat; }
int ui_session_last_knob(void) { return s.last_knob; }

void ui_session_set_selection(int clip, int pattern, int brush, int reps)
{
    s.clip_sel = (int8_t)clamp_int(clip, 0, SESSION_CLIPS - 1);
    s.pat_sel = (int8_t)clamp_int(pattern, 0, SESSION_PATTERNS - 1);
    s.brush_pat = (int8_t)clamp_int(brush, 0, SESSION_PATTERNS - 1);
    s.slot_reps = (int8_t)clamp_int(reps, 1, 32);
    s.last_knob = -1;
}

void ui_session_popup_text(ui_ctx_t *c, int knob, char *out, size_t cap)
{
    ui_knob_slot_t slots[15];

    if (!out || cap == 0) return;
    out[0] = '\0';
    if (knob < 0 || knob >= 15) return;
    if (ui_session_knob_map(c, 0, slots) <= 0) return;
    if (!slots[knob].mapped) return;
    ui_snprintf(out, cap, "%s %s", slots[knob].label, slots[knob].value);
}
