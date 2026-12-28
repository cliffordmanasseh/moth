#include "ui_project.h"
#include "ui/ui_fmt.h"
#include "ui/bt/bt_common.h"
#include "ui_textentry.h"

#include <stdio.h>
#include <string.h>

#include "model/project.h"
#include "ui/theme.h"
#include "ui/fonts.h"

/* PROJECTS page.  See ui_project.h for the model. */

#define UI_PROJECT_ACTIONS UI_PROJECT_ACT_COUNT

typedef struct {
    ui_project_entry_t e[UI_PROJECT_MAX];
    int count;
    int top;                 /* first visible list row */
    int cursor;              /* 0..3 actions, 4.. projects */
    int sel;                 /* the project the actions work on */
    char sel_name[UI_PROJECT_NAME];   /* and its file, across a re-sort */
    int phase;
    int pending_act;         /* action waiting in the confirm dialog */
    char pending_name[UI_PROJECT_NAME];
    char edit[9];            /* last committed name without extension */
    int edit_cursor;
    int unsaved;
    int no_card;
    int fill_held;
    uint8_t files_stale;     /* a background save changed the card */
    int cue_active;
    uint8_t cue_picking;
    char current[UI_PROJECT_NAME];   /* file the running project matches */
    char status[40];
    /* Autosave */
    uint32_t as_next_ms;
    uint32_t as_last_ms;
    uint32_t as_gen;             /* token the last snapshot captured */
    uint32_t as_seen_gen;        /* newest token seen in the editor */
    uint32_t as_seen_ms;         /* when as_seen_gen first appeared */
    uint32_t as_retry_ms;        /* live: no retry before this */
    uint32_t as_waiting_gen;     /* token the running write captured */
    uint8_t as_gen_valid;
    uint8_t as_was_playing;
    uint8_t as_waiting;          /* a write is on the card */
    uint8_t as_stop_pending;     /* STOP happened while a write was running */
    uint8_t as_fail_n;           /* quiet retry backoff */
    ui_project_io_t io;      /* the app's vtable */
} proj_state_t;

#if defined(__arm__)
/* Memory rule: control/UI state lives in SDRAM, never SRAM. */
#define UI_SDRAM_STATE __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define UI_SDRAM_STATE
#endif

/* Cold UI state (~2.7 kB with the file list): SDRAM, never SRAM. */
static proj_state_t s UI_SDRAM_STATE;

void ui_project_set_io(const ui_project_io_t *io)
{
    if (io) s.io = *io;
    else memset(&s.io, 0, sizeof s.io);
}

void ui_project_set_current(const char *name)
{
    if (name && name[0])
        ui_snprintf(s.current, sizeof s.current, "%s", name);
    else
        s.current[0] = '\0';
}

void ui_project_reset(void)
{
    ui_project_io_t io;

    memcpy(&io, &s.io, sizeof io);   /* keep the app's vtable */
    memset(&s, 0, sizeof s);
    s.io = io;
    s.phase = UI_PROJECT_PHASE_LIST;
    s.cursor = UI_PROJECT_ACTIONS;   /* start on the list, not the actions */
    s.top = 0;
}

/* ------------------------------------------------------------- helpers --- */

static __attribute__((noinline)) int clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static __attribute__((noinline)) void set_status(const char *msg)
{
    ui_snprintf(s.status, sizeof s.status, "%s", msg ? msg : "");
}

static __attribute__((noinline)) int dirty(void)
{
    if (s.io.dirty) return s.io.dirty(s.io.user) != 0;
    return s.unsaved != 0;
}

static void mark_saved(const char *name)
{
    s.unsaved = 0;
    if (name) ui_snprintf(s.current, sizeof s.current, "%s", name);
    if (s.io.saved) s.io.saved(s.io.user, name);
}

/* ----------------------------------------------------------- autosave --- */

static __attribute__((noinline)) void refresh(int preserve);

#if !defined(__arm__)
/* Older callers (host fakes) have no change token: keep the two-minute
 * safety copy, only while stopped and dirty. */
static void autosave_legacy(ui_ctx_t *c, uint32_t now_ms)
{
    if (s.as_next_ms == 0) {
        s.as_next_ms = now_ms + UI_AUTOSAVE_PERIOD_MS;
        return;
    }
    if (c && c->playing) return;
    if ((int32_t)(now_ms - s.as_next_ms) < 0) return;
    if (!dirty()) {
        s.as_next_ms = now_ms + UI_AUTOSAVE_PERIOD_MS;
        return;
    }
    if (s.io.autosave(s.io.user) == 0) {
        s.as_last_ms = now_ms ? now_ms : 1u;
        s.as_next_ms = now_ms + UI_AUTOSAVE_PERIOD_MS;
    } else {
        /* Card full or busy: try again soon instead of spinning. */
        s.as_next_ms = now_ms + UI_AUTOSAVE_RETRY_MS;
    }
}
#endif

static uint32_t autosave_retry_delay(uint8_t fail_n)
{
    uint32_t d = UI_AUTOSAVE_FAST_RETRY_MS;

    while (fail_n > 1u) {
        d += d;
        fail_n--;
        if (d >= 40000u) break;
    }
    return d;
}

/* Live snapshot: one quiet write after stopped edits settle, one immediately
 * when the transport stops, and none at all while playing or while the edit
 * token is still.  Deferring SD snapshots during playback keeps the main loop
 * free for the UI/LED playhead; once stopped, the writer slices card I/O in
 * bounded passes so the foreground stays responsive. */
static void autosave_live(ui_ctx_t *c, uint32_t now_ms)
{
    uint32_t gen = s.io.change_gen(s.io.user);
    int playing = (c && c->playing) ? 1 : 0;
    int due;

    if (!s.as_gen_valid) {
        /* g_proj_edit_gen is zero at reset: anything already edited before
         * the first tick (or while AUTOSAVE was switched off) stays pending
         * instead of being mistaken for the boot baseline. */
        s.as_gen = 0;
        s.as_seen_gen = gen;
        s.as_seen_ms = now_ms;
        s.as_was_playing = (uint8_t)playing;
        s.as_gen_valid = 1;
        if (gen == 0) return;
    }
    if (s.as_waiting) {
        int active = s.io.save_active ? s.io.save_active(s.io.user) : 0;
        int result = s.io.autosave_result ? s.io.autosave_result(s.io.user)
                                          : 1;

        if (active) {
            if (s.as_was_playing && !playing) s.as_stop_pending = 1;
            s.as_was_playing = (uint8_t)playing;
            return;
        }
        s.as_waiting = 0;
        if (result > 0) {
            /* Only now is the token really on the card.  Edits made while
             * it was writing stay pending and get the next snapshot. */
            s.as_gen = s.as_waiting_gen;
            s.as_seen_gen = s.as_waiting_gen;
            s.as_retry_ms = 0;
            s.as_fail_n = 0;
            s.as_last_ms = now_ms ? now_ms : 1u;
        } else if (result < 0) {
            /* The previous good snapshot is still on the card.  Retry
             * without needing another edit, with a quiet backoff. */
            if (s.as_fail_n < 5u) s.as_fail_n++;
            s.as_retry_ms = now_ms + autosave_retry_delay(s.as_fail_n);
        } else {
            /* Canceled/superseded by an explicit SAVE. */
            s.as_gen = s.as_waiting_gen;
            s.as_seen_gen = s.as_waiting_gen;
        }
    }
    if (gen == s.as_gen) {
        /* Nothing new since the last snapshot (or since boot). */
        s.as_retry_ms = 0;
        s.as_fail_n = 0;
        s.as_stop_pending = 0;
        s.as_was_playing = (uint8_t)playing;
        return;
    }
    if (!dirty()) {
        /* A manual SAVE already put this exact state on the card. */
        s.as_gen = gen;
        s.as_seen_gen = gen;
        s.as_seen_ms = now_ms;
        s.as_retry_ms = 0;
        s.as_fail_n = 0;
        s.as_stop_pending = 0;
        s.as_was_playing = (uint8_t)playing;
        return;
    }
    if (gen != s.as_seen_gen) {
        s.as_seen_gen = gen;
        s.as_seen_ms = now_ms;
    }
    if (playing) {
        /* Never start an SD write while playing; checkpoint on STOP. */
        s.as_was_playing = 1;
        return;
    }
    if (s.as_was_playing) {                      /* STOP: checkpoint now */
        s.as_stop_pending = 1;
        s.as_was_playing = 0;
    }
    if (s.as_retry_ms && (int32_t)(now_ms - s.as_retry_ms) < 0)
        return;
    due = (int32_t)(now_ms - s.as_seen_ms) >= (int32_t)UI_AUTOSAVE_IDLE_MS;
    if (s.as_stop_pending) due = 1;
    if (!due) return;
    /* Still due (and STOP still pending) on the next tick: no backoff. */
    if (s.io.defer && s.io.defer(s.io.user)) return;
    if (s.io.autosave(s.io.user) == 0) {
        s.as_waiting = 1;
        s.as_waiting_gen = gen;
        s.as_stop_pending = 0;
    } else {
        /* Busy or card trouble: stay quiet and try again shortly.  The
         * previous good snapshot stays on the card meanwhile. */
        if (s.as_fail_n < 5u) s.as_fail_n++;
        s.as_retry_ms = now_ms + autosave_retry_delay(s.as_fail_n);
    }
}

void ui_autosave_tick(ui_ctx_t *c, uint32_t now_ms)
{
    if (!s.io.autosave) return;
    if (s.io.change_gen) autosave_live(c, now_ms);
#if !defined(__arm__)
    else autosave_legacy(c, now_ms);
#endif
}

uint32_t ui_autosave_last_ms(void) { return s.as_last_ms; }
void ui_autosave_reset_timer(void) { s.as_next_ms = 0; }

int ui_project_count(void) { return s.count; }

const ui_project_entry_t *ui_project_at(int index)
{
    if (index < 0 || index >= s.count) return NULL;
    return &s.e[index];
}

int ui_project_selected(void)
{
    return (s.sel >= 0 && s.sel < s.count) ? s.sel : -1;
}

/* The cursor may sit on an action while the actions still work on the
 * project the user last looked at.  The selection is remembered by *name*,
 * so a card that comes back in another order keeps the same project. */
static __attribute__((noinline)) void sync_sel(void)
{
    int i = s.cursor - UI_PROJECT_ACTIONS;

    if (i >= 0 && i < s.count) {
        s.sel = i;
        ui_snprintf(s.sel_name, sizeof s.sel_name, "%s", s.e[i].name);
    }
    if (s.sel >= s.count) s.sel = s.count > 0 ? s.count - 1 : -1;
    if (s.sel < 0 && s.count > 0) {
        s.sel = 0;
        ui_snprintf(s.sel_name, sizeof s.sel_name, "%s", s.e[0].name);
    }
}

int ui_project_action(void)
{
    return (s.cursor >= 0 && s.cursor < UI_PROJECT_ACTIONS) ? s.cursor : -1;
}

ui_project_phase_t ui_project_phase(void) { return (ui_project_phase_t)s.phase; }
const char *ui_project_editor_name(void)
{
    return (s.phase == UI_PROJECT_PHASE_NAME && ui_textentry_active())
               ? ui_textentry_text()
               : s.edit;
}

int ui_project_editor_cursor(void)
{
    return (s.phase == UI_PROJECT_PHASE_NAME && ui_textentry_active())
               ? ui_textentry_cursor()
               : s.edit_cursor;
}
int ui_project_unsaved(void) { return dirty(); }
int ui_project_cue_state(void)
{
    if (s.io.cue_state) return s.io.cue_state(s.io.user);
    return s.cue_active;
}
const char *ui_project_status(void) { return s.status; }

static __attribute__((noinline)) void ensure_visible(void)
{
    int i = ui_project_selected();

    if (i < 0 || s.count <= 0) {
        s.top = 0;
        return;
    }
    if (i < s.top) s.top = i;
    if (i >= s.top + UI_PROJECT_ROWS) s.top = i - UI_PROJECT_ROWS + 1;
    s.top = clamp_int(s.top, 0, s.count > UI_PROJECT_ROWS ?
                                s.count - UI_PROJECT_ROWS : 0);
}

/* Sort by name.  With `preserve`, the selection stays on the same file
 * (after a save or a delete); otherwise it goes back to the first entry (the
 * card arrives in an arbitrary order, so an index means nothing yet). */
static __attribute__((noinline)) void sort_entries(int preserve)
{
    char keep[UI_PROJECT_NAME];
    int had = preserve && s.sel_name[0] != '\0';
    int found = 0;

    if (had) ui_snprintf(keep, sizeof keep, "%s", s.sel_name);
    for (int i = 1; i < s.count; i++) {
        ui_project_entry_t tmp = s.e[i];
        int j = i - 1;

        while (j >= 0 && strcmp(s.e[j].name, tmp.name) > 0) {
            s.e[j + 1] = s.e[j];
            j--;
        }
        s.e[j + 1] = tmp;
    }
    if (!had) {
        s.sel = s.count > 0 ? 0 : -1;
        if (s.count > 0) {
            s.cursor = UI_PROJECT_ACTIONS;
            ui_snprintf(s.sel_name, sizeof s.sel_name, "%s", s.e[0].name);
        } else {
            s.sel_name[0] = '\0';
        }
        return;
    }
    for (int i = 0; i < s.count; i++) {
        if (strcmp(s.e[i].name, keep) == 0) {
            s.sel = i;
            if (s.cursor >= UI_PROJECT_ACTIONS)
                s.cursor = UI_PROJECT_ACTIONS + i;
            found = 1;
            break;
        }
    }
    if (!found) {
        s.sel = s.count > 0 ? 0 : -1;
        s.sel_name[0] = '\0';
        if (s.count > 0) ui_snprintf(s.sel_name, sizeof s.sel_name, "%s",
                                  s.e[0].name);
    }
}

static __attribute__((noinline)) void refresh(int preserve)
{
    int n;

    s.count = 0;
    s.no_card = 0;
    s.status[0] = '\0';
    if (!s.io.list) {
        s.no_card = 1;
        return;
    }
    n = s.io.list(s.io.user, s.e, UI_PROJECT_MAX);
    if (n < 0) {
        s.no_card = 1;
        s.count = 0;
    } else {
        s.count = clamp_int(n, 0, UI_PROJECT_MAX);
        sort_entries(preserve);
    }
    /* No files: rest on DELETE, not on CUE (hidden while stopped, and it
     * needs a project anyway); the screen used to name an invisible card. */
    if (s.count == 0)
        s.cursor = clamp_int(s.cursor, 0, UI_PROJECT_ACT_DELETE);
    else
        s.cursor = clamp_int(s.cursor, 0,
                             UI_PROJECT_ACTIONS + s.count - 1);
    sync_sel();
    ensure_visible();
}

void ui_project_refresh(ui_ctx_t *c)
{
    (void)c;
    refresh(1);
}

void ui_project_files_changed(void) { s.files_stale = 1; }

void ui_project_service(void)
{
    char keep[sizeof s.status];

    if (!s.files_stale) return;
    s.files_stale = 0;
    /* The text entry owns the screen while it is open; its own confirm
     * re-scans.  Otherwise keep the result line ("SAVED X") on screen. */
    if (s.phase == UI_PROJECT_PHASE_NAME) return;
    ui_snprintf(keep, sizeof keep, "%s", s.status);
    refresh(1);
    ui_snprintf(s.status, sizeof s.status, "%s", keep);
}

/* Next free "PRJnn.PS2" in the list; 0..99, or -1 when the card is full. */
static int next_free_index(void)
{
    for (int n = 0; n < 100; n++) {
        char name[UI_PROJECT_NAME];

        proj_file_name(n, name, sizeof name);
        {
            int used = 0;
            for (int i = 0; i < s.count; i++) {
                if (strcmp(s.e[i].name, name) == 0) {
                    used = 1;
                    break;
                }
            }
            if (!used) return n;
        }
    }
    return -1;
}

static void next_free_name(char *out, size_t cap)
{
    int n = next_free_index();

    if (n >= 0) proj_file_name(n, out, cap);
    else ui_snprintf(out, cap, "PRJ99.PS2");
}

/* Strip ".PS2" for the editor buffer. */
static void base_name(const char *file, char *out, size_t cap)
{
    size_t n = 0;

    if (!file) file = "";
    while (file[n] && file[n] != '.' && n + 1 < cap && n < 8) {
        out[n] = file[n];
        n++;
    }
    out[n] = '\0';
    if (n == 0) ui_snprintf(out, cap, "%s", "PRJ");
}

/* ------------------------------------------------------------- actions --- */

static __attribute__((noinline)) void ask_confirm(int act, const char *name)
{
    s.pending_act = act;
    ui_snprintf(s.pending_name, sizeof s.pending_name, "%s", name ? name : "");
    s.phase = UI_PROJECT_PHASE_CONFIRM;
}

static __attribute__((noinline)) void do_save_as(const char *name)
{
    if (!s.io.save_as) {
        set_status("SAVE UNAVAILABLE");
        return;
    }
    s.phase = UI_PROJECT_PHASE_LIST;
    if (s.io.save_as(s.io.user, name) == 0) {
        char msg[40];

        mark_saved(name);
        /* Select the file that was just written, not what was selected. */
        ui_snprintf(s.sel_name, sizeof s.sel_name, "%s", name);
        refresh(1);
        ui_snprintf(msg, sizeof msg, "SAVED %s", name);
        set_status(msg);
    } else {
        set_status("SAVE FAILED");
    }
}

static __attribute__((noinline)) void do_load(const char *name)
{
    if (!s.io.load) {
        set_status("LOAD UNAVAILABLE");
        return;
    }
    if (s.io.load(s.io.user, name) == 0) {
        char msg[40];

        mark_saved(name);
        ui_snprintf(msg, sizeof msg, "LOADED %s", name);
        set_status(msg);
    } else {
        set_status("LOAD FAILED");
    }
}

static __attribute__((noinline)) void do_cue_cancel(void)
{
    if (s.io.cue_cancel) s.io.cue_cancel(s.io.user);
    s.cue_active = 0;
    s.cue_picking = 0;
    set_status("CUE CANCELLED");
}

static __attribute__((noinline)) void do_cue(ui_ctx_t *c, const char *name)
{
    s.cue_picking = 0;
    if (!c || !c->playing) {
        if (dirty()) ask_confirm(UI_PROJECT_ACT_COUNT, name);
        else do_load(name);
        return;
    }
    if (ui_project_cue_state() != 0) {
        do_cue_cancel();
        return;
    }
    if (!s.io.cue) {
        set_status("CUE UNAVAILABLE");
        return;
    }
    if (s.io.cue(s.io.user, name) == 0) {
        char msg[40];

        s.cue_active = 1;
        ui_snprintf(msg, sizeof msg, "CUED %s", name);
        set_status(msg);
    } else {
        set_status("CUE FAILED");
    }
}

static __attribute__((noinline)) void do_delete(const char *name)
{
    if (!s.io.remove) {
        set_status("DELETE UNAVAILABLE");
        return;
    }
    if (s.io.remove(s.io.user, name) == 0) {
        if (strcmp(name, s.current) == 0) {
            s.current[0] = '\0';
            s.unsaved = 1;
        }
        refresh(1);
        set_status("DELETED");
    } else {
        set_status("DELETE FAILED");
    }
}

static void on_text_done(void *user, bool accepted, const char *stem)
{
    char name[UI_PROJECT_NAME];

    (void)user;
    if (!accepted || !stem || !stem[0]) {
        s.phase = UI_PROJECT_PHASE_LIST;
        set_status("CANCELLED");
        return;
    }
    ui_snprintf(s.edit, sizeof s.edit, "%s", stem);
    s.edit_cursor = (int)strlen(s.edit);
    ui_snprintf(name, sizeof name, "%.8s.PS2", stem);

    for (int i = 0; i < s.count; i++) {
        if (strcmp(s.e[i].name, name) == 0) {
            ask_confirm(UI_PROJECT_ACT_SAVE_AS, name);
            return;
        }
    }
    s.phase = UI_PROJECT_PHASE_LIST;
    do_save_as(name);
}

static void open_editor(void)
{
    const char *from;
    char tmp[UI_PROJECT_NAME];
    const char *title = "SAVE AS";

    from = s.current;
    if (from[0] == '\0' && ui_project_selected() >= 0)
        from = s.e[ui_project_selected()].name;
    if (from[0] == '\0') {
        next_free_name(tmp, sizeof tmp);
        base_name(tmp, s.edit, sizeof s.edit);
    } else {
        base_name(from, s.edit, sizeof s.edit);
    }
    s.edit_cursor = (int)strlen(s.edit);
    if (s.edit_cursor > 7) s.edit_cursor = 7;
    s.phase = UI_PROJECT_PHASE_NAME;
    set_status("");
    ui_textentry_open(title, s.edit, 8, UI_TEXT_CHARSET_83, on_text_done, NULL);
    ui_textentry_set_validator(NULL, NULL, ".PS2");
}

static __attribute__((noinline)) void do_new(void)
{
    if (!s.io.new_project) {
        set_status("NEW UNAVAILABLE");
        return;
    }
    if (s.io.new_project(s.io.user) == 0) {
        s.current[0] = '\0';
        s.unsaved = 1;
        set_status("NEW PROJECT");
    } else {
        set_status("NEW FAILED");
    }
}

/* Run the action the confirm dialog is asking about. */
static __attribute__((noinline)) void confirm_yes(void)
{
    int act = s.pending_act;

    s.phase = UI_PROJECT_PHASE_LIST;
    switch (act) {
    case UI_PROJECT_ACT_NEW:
        do_new();
        break;
    case UI_PROJECT_ACT_DELETE:
        do_delete(s.pending_name);
        break;
    case UI_PROJECT_ACT_SAVE_AS:
        do_save_as(s.pending_name);
        break;
    case UI_PROJECT_ACT_COUNT:      /* the LOAD pseudo-action */
        do_load(s.pending_name);
        break;
    default:
        break;
    }
}

/* Push on the cursor: an action, or load the selected project. */
static __attribute__((noinline)) void run_cursor(ui_ctx_t *c)
{
    int act = ui_project_action();
    int sel = ui_project_selected();

    set_status("");
    if (act >= 0) {
        switch (act) {
        case UI_PROJECT_ACT_NEW:
            if (dirty()) ask_confirm(UI_PROJECT_ACT_NEW, "");
            else do_new();
            break;
        case UI_PROJECT_ACT_SAVE_AS:
            open_editor();
            break;
        case UI_PROJECT_ACT_DELETE: {
            int at = (sel >= 0) ? sel : 0;
            const ui_project_entry_t *e = (sel >= 0) ? &s.e[at] : NULL;

            if (e) ask_confirm(UI_PROJECT_ACT_DELETE, e->name);
            else set_status("PICK A PROJECT");
            break;
        }
        case UI_PROJECT_ACT_CUE: {
            if (ui_project_cue_state() != 0) {
                do_cue_cancel();
            } else if (!c || !c->playing) {
                int at = (sel >= 0) ? sel : 0;
                const ui_project_entry_t *e = (sel >= 0) ? &s.e[at] : NULL;

                if (e) do_cue(c, e->name);
                else set_status("PICK A PROJECT");
            } else if (s.count <= 0) {
                set_status("NO PROJECTS");
            } else {
                int pick = 0;

                for (int i = 0; i < s.count; i++) {
                    if (!s.current[0] ||
                        strcmp(s.e[i].name, s.current) != 0) {
                        pick = i;
                        break;
                    }
                }
                s.cue_picking = 1;
                c->page = 0;
                s.cursor = UI_PROJECT_ACTIONS + pick;
                sync_sel();
                ensure_visible();
                set_status("PICK PROJECT TO CUE");
            }
            break;
        }
        default:
            break;
        }
        return;
    }
    if (sel < 0) return;
    if (s.cue_picking) {
        s.cue_picking = 0;
        do_cue(c, s.e[sel].name);
        return;
    }
    if (dirty()) ask_confirm(UI_PROJECT_ACT_COUNT, s.e[sel].name);
    else do_load(s.e[sel].name);
}

/* --------------------------------------------------------------- input --- */

/* Shift+SAVE: always the project carousel. */
void ui_project_enter(ui_ctx_t *c)
{
    ui_textentry_close();
    s.phase = UI_PROJECT_PHASE_LIST;
    s.pending_act = 0;
    s.fill_held = 0;
    s.cue_picking = 0;
    s.cursor = UI_PROJECT_ACTIONS;
    if (c) c->page = 0;
    s.sel = -1;
    s.sel_name[0] = '\0';
    s.top = 0;
    refresh(0);
    if (c) c->page = (s.cursor < UI_PROJECT_ACTIONS) ? 1 : 0;
}

static __attribute__((noinline)) void move_cursor(ui_ctx_t *c, int delta)
{
    int last = UI_PROJECT_ACTIONS + s.count - 1;
    int playing = c && c->playing;

    if (s.cue_picking && !playing) s.cue_picking = 0;
    if (s.cue_picking && s.count > 0) {
        s.cursor = clamp_int(s.cursor + delta, UI_PROJECT_ACTIONS, last);
    } else {
        s.cursor = clamp_int(s.cursor + delta, 0, last);
        if (!playing && s.cursor == UI_PROJECT_ACT_CUE) {
            if (delta >= 0) s.cursor = s.count > 0 ? UI_PROJECT_ACTIONS : UI_PROJECT_ACT_DELETE;
            else s.cursor = UI_PROJECT_ACT_DELETE;
        }
    }
    if (c) c->page = (s.cursor < UI_PROJECT_ACTIONS) ? 1 : 0;
    sync_sel();
    ensure_visible();
}

void ui_project_set_page(ui_ctx_t *c, int page)
{
    if (!c) return;
    s.cue_picking = 0;
    if (!page && s.count <= 0) {
        c->page = 1;
        s.cursor = clamp_int(s.cursor, 0, UI_PROJECT_ACT_DELETE);
        sync_sel();
        ensure_visible();
        return;
    }
    c->page = page ? 1 : 0;
    if (c->page == 1) {
        s.cursor = 0;
    } else {
        s.cursor = UI_PROJECT_ACTIONS;
        if (s.count > 0)
            s.cursor = clamp_int(s.cursor, UI_PROJECT_ACTIONS,
                                 UI_PROJECT_ACTIONS + s.count - 1);
        s.top = 0;
    }
    sync_sel();
    ensure_visible();
}

/* Page keys scroll the list; on the actions they walk the action row. */
static __attribute__((noinline)) void page_cursor(ui_ctx_t *c, int delta)
{
    if (s.cursor >= UI_PROJECT_ACTIONS && s.count > 0) {
        s.cursor = clamp_int(s.cursor + delta, UI_PROJECT_ACTIONS,
                             UI_PROJECT_ACTIONS + s.count - 1);
        sync_sel();
        ensure_visible();
        return;
    }
    move_cursor(c, delta);
}

void ui_project_encoder(ui_ctx_t *c, int delta)
{
    if (s.phase == UI_PROJECT_PHASE_NAME) {
        ui_textentry_encoder(c, delta);
        return;
    }
    if (s.phase != UI_PROJECT_PHASE_LIST) return;
    if (delta == 0) return;
    set_status("");
    move_cursor(c, delta < 0 ? -1 : 1);
}

void ui_project_pad(ui_ctx_t *c, int row, int col, int vel, bool down)
{
    int index;

    if (s.phase == UI_PROJECT_PHASE_NAME) {
        ui_textentry_pad(c, row, col, vel, down);
        return;
    }
    if (!down || row < 0 || row > 7 || col < 0 || col > 15) return;
    if (s.phase != UI_PROJECT_PHASE_LIST) return;
    index = row * 16 + col;
    if (c) c->page = 0;       /* a file pad returns to the file page */
    if (index >= s.count) return;
    s.cursor = UI_PROJECT_ACTIONS + index;
    s.sel = index;
    ui_snprintf(s.sel_name, sizeof s.sel_name, "%s", s.e[index].name);
    ensure_visible();
    if (s.fill_held) {
        set_status("");
        ask_confirm(UI_PROJECT_ACT_DELETE, s.e[index].name);
    } else if (s.cue_picking) {
        s.cue_picking = 0;
        do_cue(c, s.e[index].name);
    } else if (c && c->shift) {
        set_status("");
        if (dirty()) ask_confirm(UI_PROJECT_ACT_COUNT, s.e[index].name);
        else do_load(s.e[index].name);
    }
}

void ui_project_button(ui_ctx_t *c, int btn, bool down)
{
    if (s.phase == UI_PROJECT_PHASE_NAME) {
        if (btn == UI_BTN_FILL) s.fill_held = down ? 1 : 0;
        ui_textentry_button(c, btn, down);
        return;
    }
    switch (btn) {
    case UI_BTN_FILL:
        s.fill_held = down ? 1 : 0;
        /* FILL is not an answer to a question: NEXT/PREV are. */
        if (down && s.phase == UI_PROJECT_PHASE_LIST) {
            if (s.cue_picking) {
                s.cue_picking = 0;
                set_status("CUE CANCELLED");
            } else if (ui_project_cue_state() != 0) {
                do_cue_cancel();
            }
        }
        break;
    case UI_BTN_SAVE:
        if (!down) break;
        if (s.phase == UI_PROJECT_PHASE_LIST) open_editor();
        break;
    case UI_BTN_A:
        if (!down) break;
        if (s.phase == UI_PROJECT_PHASE_LIST) {
            set_status("");
            move_cursor(c, -1);
        }
        break;
    case UI_BTN_B:
        if (!down) break;
        if (s.phase == UI_PROJECT_PHASE_LIST) {
            set_status("");
            move_cursor(c, 1);
        }
        break;
    case UI_BTN_ENC:
        if (!down) break;
        /* The encoder push no longer answers a question (owner: NEXT is
         * yes, PREV is no). */
        if (s.phase == UI_PROJECT_PHASE_LIST) run_cursor(c);
        break;
    case UI_BTN_PAGE_UP:            /* PREV: "no" in a question */
        if (!down) break;
        if (s.phase == UI_PROJECT_PHASE_CONFIRM) {
            s.phase = UI_PROJECT_PHASE_LIST;
            set_status("CANCELLED");
        } else if (s.phase == UI_PROJECT_PHASE_LIST) {
            page_cursor(c, -UI_PROJECT_ROWS);
        }
        break;
    case UI_BTN_PAGE_DOWN:          /* NEXT: "yes" in a question */
        if (!down) break;
        if (s.phase == UI_PROJECT_PHASE_CONFIRM) confirm_yes();
        else if (s.phase == UI_PROJECT_PHASE_LIST)
            page_cursor(c, UI_PROJECT_ROWS);
        break;
    case UI_BTN_PLAY:
        if (down && s.phase != UI_PROJECT_PHASE_LIST) {
            s.phase = UI_PROJECT_PHASE_LIST;
            set_status("CANCELLED");
        }
        break;
    default:
        break;
    }
}

/* -------------------------------------------------------------- screen --- */



/* Footer: the same three hints the frame draws for its own pages. */


/* One neighbour row: "PRJ03.PS2 12.4K". */

#define PROJ_CAR_VISIBLE 5
#define PROJ_CAR_TILE_W  56
#define PROJ_CAR_TILE_H  92
#define PROJ_CAR_GAP     5
#define PROJ_CAR_X0      10
#define PROJ_CAR_Y       68
#define PROJ_CAR_LIFT    8

static void draw_project_card(ui_dl_t *dl, const ui_theme_t *t, int x, int y,
                              int idx, int focus)
{
    int x1 = x + PROJ_CAR_TILE_W - 1;
    int y1 = y + PROJ_CAR_TILE_H - 1;
    int sel = (idx == focus);
    int is_act = (idx < UI_PROJECT_ACTIONS);
    int pidx = idx - UI_PROJECT_ACTIONS;
    int is_cur = (!is_act && s.current[0] &&
                  strcmp(s.e[pidx].name, s.current) == 0);
    uint32_t fg = sel ? t->onInk : (is_cur ? t->ink : t->grey);
    ui_role_t role = sel ? UI_ROLE_ON_INK
                         : (is_cur ? UI_ROLE_INK : UI_ROLE_GREY);
    char tag[10];
    char foot[8];
    int font;

    if (is_act) {
        static const char *const short_act[UI_PROJECT_ACT_COUNT] = {
            "NEW", "SAVE", "DEL", "CUE"
        };
        ui_snprintf(tag, sizeof tag, "%s", short_act[idx]);
        ui_snprintf(foot, sizeof foot, "ACT");
    } else {
        base_name(s.e[pidx].name, tag, sizeof tag);
        if (strlen(tag) > 6) tag[6] = '\0';
        ui_snprintf(foot, sizeof foot, "%02d", pidx + 1);
    }

    if (sel) {
        gfx_rect(dl, x, y, x1, y1, t->ink, UI_ROLE_INK);
    } else {
        bt_rect_outline(dl, x, y, x1, y1, is_cur ? t->ink : t->grey,
                        is_cur ? UI_ROLE_INK : UI_ROLE_GREY);
    }
    gfx_rect(dl, x + 2, y + 2, x1 - 2, y + 5,
             sel ? t->onInk : (is_cur ? t->red : t->reach),
             sel ? UI_ROLE_ON_INK
                 : (is_cur ? UI_ROLE_NOW : UI_ROLE_REACH));
    bt_dot(dl, x + 12, y + 15, 2, fg, role);
    bt_dot(dl, x + 23, y + 15, 2, fg, role);
    font = gfx_text_w(UI_FONT_BT_18, tag) <= PROJ_CAR_TILE_W - 8
               ? UI_FONT_BT_18 : UI_FONT_BT_11;
    bt_text_center(dl, (x + x1) / 2, y + 52, font, fg, tag, 0, role);
    bt_text_center(dl, (x + x1) / 2, y1 - 6, UI_FONT_BT_9, fg, foot, 0, role);
    if (is_cur) {
        gfx_rect(dl, x + 2, y1 - 3, x1 - 2, y1 - 1, t->red, UI_ROLE_NOW);
    }
}

void ui_project_draw(ui_ctx_t *c)
{
    const ui_theme_t *t = ui_mode_theme(c);
    char ctx[64];
    int total, visible, first, x0, i;
    const char *title;
    const char *info;
    int cur_unsaved;

    if (!c || !c->dl) return;

    if (s.phase == UI_PROJECT_PHASE_NAME) {
        ui_textentry_draw(c);
        return;
    }
    if (s.cue_picking && !c->playing) s.cue_picking = 0;
    cur_unsaved = dirty();
    if (s.no_card) {
        ui_snprintf(ctx, sizeof ctx, "NO SD CARD");
    } else {
        ui_snprintf(ctx, sizeof ctx, "%d FILES \xc2\xb7 %s", s.count,
                    cur_unsaved ? "UNSAVED" : "SAVED");
    }

    ui_frame_begin(c->dl, t);
    bt_header(c->dl, t, "PROJECT", ctx, c->playing != 0, false);
    gfx_rect(c->dl, 14, 44, 308, 45, t->faint, UI_ROLE_FAINT);

    total = UI_PROJECT_ACTIONS + s.count;
    visible = total < PROJ_CAR_VISIBLE ? total : PROJ_CAR_VISIBLE;
    first = s.cursor - PROJ_CAR_VISIBLE / 2;
    if (first > total - visible) first = total - visible;
    if (first < 0) first = 0;
    x0 = PROJ_CAR_X0 + ((PROJ_CAR_VISIBLE - visible) *
                        (PROJ_CAR_TILE_W + PROJ_CAR_GAP)) / 2;

    for (i = 0; i < visible; i++) {
        int idx = first + i;
        if ((!c || !c->playing) && idx == UI_PROJECT_ACT_CUE) continue;
        int x = x0 + i * (PROJ_CAR_TILE_W + PROJ_CAR_GAP);
        int y = PROJ_CAR_Y - (idx == s.cursor ? PROJ_CAR_LIFT : 0);

        draw_project_card(c->dl, t, x, y, idx, s.cursor);
    }

    if (s.cursor < UI_PROJECT_ACTIONS) {
        static const char *const act_titles[UI_PROJECT_ACT_COUNT] = {
            "NEW PROJECT", "SAVE AS", "DELETE", "CUE PROJECT"
        };
        static const char *const act_hints[UI_PROJECT_ACT_COUNT] = {
            "PUSH: START EMPTY PROJECT",
            "PUSH: SAVE WITH NAME",
            "PUSH: REMOVE SELECTED PROJECT",
            "PUSH: PICK PROJECT TO CUE"
        };
        if (s.cursor == UI_PROJECT_ACT_CUE && ui_project_cue_state() != 0) {
            title = "CANCEL CUE";
            info = s.status[0] ? s.status : "PUSH: CANCEL PENDING CUE";
        } else {
            title = act_titles[s.cursor];
            info = s.status[0] ? s.status : act_hints[s.cursor];
        }
    } else {
        int pidx = s.cursor - UI_PROJECT_ACTIONS;
        int is_cur = (s.current[0] &&
                      strcmp(s.e[pidx].name, s.current) == 0);
        title = s.e[pidx].name;
        if (s.cue_picking) {
            info = (s.status[0] &&
                    strcmp(s.status, "PICK PROJECT TO CUE") != 0)
                   ? s.status : "PUSH: CUE THIS PROJECT";
        } else if (s.status[0]) info = s.status;
        else if (is_cur) info = cur_unsaved ? "ACTIVE \xc2\xb7 UNSAVED"
                                            : "ACTIVE \xc2\xb7 SAVED";
        else info = "PUSH: LOAD PROJECT";
    }

    if (s.phase == UI_PROJECT_PHASE_CONFIRM) {
        /* The yes/no question sits in the carousel's own title lines; it
         * used to replace the whole screen with the big hero font. */
        char q_info[UI_PROJECT_NAME + 24];
        const char *name = s.pending_name[0] ? s.pending_name : "THE PROJECT";

        switch (s.pending_act) {
        case UI_PROJECT_ACT_DELETE:
            title = "DELETE?";
            ui_snprintf(q_info, sizeof q_info, "%s IS REMOVED", name);
            break;
        case UI_PROJECT_ACT_NEW:
            title = "NEW PROJECT?";
            ui_snprintf(q_info, sizeof q_info, "UNSAVED CHANGES LOST");
            break;
        case UI_PROJECT_ACT_COUNT:      /* the LOAD pseudo-action */
            title = "LOAD?";
            ui_snprintf(q_info, sizeof q_info, "%s: UNSAVED CHANGES LOST", name);
            break;
        default:                        /* SAVE AS onto a name */
            title = "OVERWRITE?";
            ui_snprintf(q_info, sizeof q_info, "%s IS REPLACED", name);
            break;
        }
        bt_text_center(c->dl, 160, 182, UI_FONT_BT_18, t->red, title, 0,
                       UI_ROLE_WRITE);
        bt_text_center(c->dl, 160, 200, UI_FONT_BT_9, t->grey, q_info, 0,
                       UI_ROLE_GREY);
        bt_text_center(c->dl, 160, 214, UI_FONT_BT_9, t->faint,
                       "NEXT: YES  \xc2\xb7  PREV: NO", 0, UI_ROLE_FAINT);
    } else {
        bt_text_center(c->dl, 160, 182, UI_FONT_BT_18, t->ink, title, 0,
                       UI_ROLE_INK);
        bt_text_center(c->dl, 160, 200, UI_FONT_BT_9, t->grey, info, 0,
                       UI_ROLE_GREY);
        bt_text_center(c->dl, 160, 214, UI_FONT_BT_9, t->faint,
                       "TURN: CHOOSE  \xc2\xb7  PUSH: SELECT", 0,
                       UI_ROLE_FAINT);
    }
    if (s.phase == UI_PROJECT_PHASE_CONFIRM)
        bt_keys(c->dl, t, true, false, "", "PLAY: NO", "", false, false,
                false, false);
    else
        bt_keys(c->dl, t, true, false, "PREV", "PLAY", "NEXT", false, false,
                false, false);
}

void ui_project_leds(ui_ctx_t *c, uint8_t led[8][16])
{
    int sel = ui_project_selected();

    if (!led) return;
    if (s.phase == UI_PROJECT_PHASE_NAME) {
        ui_textentry_leds(c, led);
        return;
    }
    memset(led, 0, 8 * 16);
    for (int i = 0; i < s.count && i < 128; i++) {
        int row = i / 16;
        int col = i % 16;
        int cur = (s.current[0] && strcmp(s.e[i].name, s.current) == 0);
        int bright = (i == sel) || cur;

        if (row > 7) break;
        led[row][col] = ui_led_make(i & 15, bright, cur);
    }
}

UI_SIZE int ui_project_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    (void)c;
    (void)shift;
    if (!out) return -1;
    ui_knob_slot_init15(out);
    return 0;
}

UI_SIZE int ui_project_knob(ui_ctx_t *c, int knob, int delta_steps, int shift)
{
    (void)c;
    (void)knob;
    (void)delta_steps;
    (void)shift;
    return 0;
}
