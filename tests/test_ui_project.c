/* Host tests for the PROJECTS page: the SD project browser with a fake
 * file list.  Every action is checked twice: the page's own state, and the
 * exact call the app's I/O vtable receives. */

#include <stdio.h>
#include <string.h>

#include "ui_project.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"
#include "model/project.h"
#include "model/play.h"

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

/* ---------------------------------------------------------- fake card --- */

typedef struct {
    char name[UI_PROJECT_NAME];
    uint32_t size;
    uint16_t date;
} fake_file_t;

static fake_file_t s_files[UI_PROJECT_MAX];
static int s_nfiles;
static int s_dirty;
static int s_no_card;
static int s_list_calls;
static int s_autosaves;
static int s_autosave_fail;
static int s_list_calls;

static char s_last_op[24];
static char s_saved_name[UI_PROJECT_NAME];
static char s_last_a[UI_PROJECT_NAME];
static char s_last_b[UI_PROJECT_NAME];
static int s_ops;
/* The board's save is a background job: the file appears later. */
static int s_save_async;

static int fake_find(const char *name)
{
    for (int i = 0; i < s_nfiles; i++)
        if (strcmp(s_files[i].name, name) == 0) return i;
    return -1;
}

static void fake_add(const char *name, uint32_t size)
{
    int i = fake_find(name);

    if (i < 0) {
        if (s_nfiles >= UI_PROJECT_MAX) return;
        i = s_nfiles++;
        snprintf(s_files[i].name, sizeof s_files[i].name, "%s", name);
    }
    s_files[i].size = size;
    s_files[i].date = (uint16_t)((2026u - 1980u) << 9 | (11u << 5) | 14u);
}

static int io_list(void *user, ui_project_entry_t *out, int max)
{
    (void)user;
    s_list_calls++;
    if (s_no_card) return -1;
    /* Deliberately in reverse so the page has to sort. */
    for (int i = 0; i < s_nfiles && i < max; i++) {
        const fake_file_t *f = &s_files[s_nfiles - 1 - i];

        memset(&out[i], 0, sizeof out[i]);
        snprintf(out[i].name, sizeof out[i].name, "%s", f->name);
        out[i].size = f->size;
        out[i].date = f->date;
    }
    return s_nfiles < max ? s_nfiles : max;
}

static int io_load(void *user, const char *name)
{
    (void)user;
    s_ops++;
    snprintf(s_last_op, sizeof s_last_op, "load");
    snprintf(s_last_a, sizeof s_last_a, "%s", name);
    if (fake_find(name) < 0) return -1;
    s_dirty = 0;
    return 0;
}

static int io_save_as(void *user, const char *name)
{
    (void)user;
    s_ops++;
    snprintf(s_last_op, sizeof s_last_op, "save_as");
    snprintf(s_last_a, sizeof s_last_a, "%s", name);
    if (!s_save_async) fake_add(name, 8192u);
    s_dirty = 0;
    return 0;
}

static int io_remove(void *user, const char *name)
{
    int i;

    (void)user;
    s_ops++;
    snprintf(s_last_op, sizeof s_last_op, "remove");
    snprintf(s_last_a, sizeof s_last_a, "%s", name);
    i = fake_find(name);
    if (i < 0) return -1;
    memmove(&s_files[i], &s_files[i + 1],
            (size_t)(s_nfiles - i - 1) * sizeof s_files[0]);
    s_nfiles--;
    return 0;
}

static int io_new(void *user)
{
    (void)user;
    s_ops++;
    snprintf(s_last_op, sizeof s_last_op, "new");
    s_dirty = 1;
    return 0;
}

static int io_dirty(void *user)
{
    (void)user;
    return s_dirty;
}

static uint32_t s_gen;
static int s_save_active;
static int s_autosave_result;

static uint32_t io_change_gen(void *user)
{
    (void)user;
    return s_gen;
}

static int io_autosave(void *user)
{
    (void)user;
    if (s_autosave_fail) return -1;
    s_autosaves++;
    s_save_active = 1;
    s_autosave_result = 0;
    return 0;
}

static int io_save_active(void *user)
{
    (void)user;
    return s_save_active;
}

static int io_autosave_result(void *user)
{
    (void)user;
    return s_autosave_result;
}

static void io_saved(void *user, const char *name)
{
    (void)user;
    /* A notification, not an action: keep s_last_op for the action. */
    snprintf(s_saved_name, sizeof s_saved_name, "%s", name ? name : "");
}

static void io_install(int live)
{
    ui_project_io_t io;

    memset(&io, 0, sizeof io);
    io.list = io_list;
    io.load = io_load;
    io.save_as = io_save_as;
    io.remove = io_remove;
    io.new_project = io_new;
    io.dirty = io_dirty;
    io.saved = io_saved;
    io.autosave = io_autosave;
    if (live) {
        io.change_gen = io_change_gen;
        io.save_active = io_save_active;
        io.autosave_result = io_autosave_result;
    }
    ui_project_set_io(&io);
}

/* ------------------------------------------------------------- harness --- */

static void ctx_init(ui_ctx_t *c, proj_project_t *p, play_t *pl)
{
    memset(c, 0, sizeof *c);
    c->p = p;
    c->play = pl;
    c->theme = ui_theme_bigtype();
}

static void fresh(ui_ctx_t *c, proj_project_t *p, play_t *pl)
{
    proj_init(p);
    play_init(pl, p);
    s_nfiles = 0;
    s_dirty = 0;
    s_no_card = 0;
    s_ops = 0;
    s_save_async = 0;
    s_autosaves = 0;
    s_autosave_fail = 0;
    s_gen = 0;
    s_save_active = 0;
    s_autosave_result = 0;
    ui_autosave_reset_timer();
    s_last_op[0] = '\0';
    s_saved_name[0] = '\0';
    s_last_a[0] = '\0';
    s_last_b[0] = '\0';
    ui_project_reset();
    io_install(0);
    ctx_init(c, p, pl);
    ui_project_enter(c);
}

static void write_ppm(const char *dir, const char *name,
                      const uint8_t fb[UI_FB_H][UI_FB_W][3])
{
    char path[512];
    FILE *f;

    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    f = fopen(path, "wb");
    if (!f) {
        printf("FAIL: cannot write %s\n", path);
        fails++;
        return;
    }
    fprintf(f, "P6\n320 240\n255\n");
    (void)fwrite(fb[0], 1, (size_t)320 * 240 * 3, f);
    fclose(f);
    printf("  shot %s\n", path);
}

static void shot(ui_ctx_t *c, const char *dir, const char *name)
{
    ui_dl_t dl;
    uint8_t fb[UI_FB_H][UI_FB_W][3];
    /* The device runs the Big Type theme (black paper, white ink); render
     * the shots with it so they match the panel. */
    const ui_theme_t *t = ui_theme_bigtype();
    const char *err = NULL;

    ui_dl_init(&dl);
    ui_frame_begin(&dl, t);
    c->dl = &dl;
    c->theme = t;
    ui_project_draw(c);
    c->dl = NULL;

    CHECK(ui_backend_soft_validate_guard(&dl, &err), err ? err : "guard");
    err = NULL;
    CHECK(ui_dl_validate_roles(&dl, t, &err), err ? err : "roles");
    err = NULL;
    CHECK(ui_dl_validate_glyphs(&dl, &err), err ? err : "glyphs");
    CHECK(ui_dl_eve_entries(&dl) <= 1900, "the display list fits EVE RAM_DL");
    if (fails) return;
    ui_backend_soft_render(&dl, fb);
    if (dir) write_ppm(dir, name, fb);
}

static void press(ui_ctx_t *c, int btn)
{
    ui_project_button(c, btn, true);
    ui_project_button(c, btn, false);
}

/* Walk the cursor to one of the four actions, from wherever it is. */
static void focus_action(ui_ctx_t *c, int act)
{
    if (c->page != 1) ui_project_set_page(c, 1);
    for (int i = 0; i < 40 && ui_project_action() != act; i++) {
        int cur = ui_project_action();

        if (cur < 0) press(c, UI_BTN_A);
        else if (cur < act) press(c, UI_BTN_B);
        else press(c, UI_BTN_A);
    }
}

/* ---------------------------------------------------------------- tests --- */

static void test_list(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    CHECK(ui_project_count() == 0, "an empty card lists nothing");
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_LIST, "starts in the list");
    CHECK(ui_project_unsaved() == 0, "a fresh project is saved");

    fake_add("PRJ02.PS2", 2000u);
    fake_add("PRJ00.PS2", 1000u);
    fake_add("BASS.PS2", 9000u);
    ui_project_refresh(&c);
    CHECK(ui_project_count() == 3, "the card is listed");
    CHECK(strcmp(ui_project_at(0)->name, "BASS.PS2") == 0,
          "entries are sorted by name");
    CHECK(strcmp(ui_project_at(1)->name, "PRJ00.PS2") == 0, "sorted 2");
    CHECK(ui_project_at(0)->size == 9000u, "the size comes through");
    CHECK(ui_project_at(0)->date != 0, "the date comes through");
}

static void test_navigation(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    for (int i = 0; i < 12; i++) {
        char name[16];

        snprintf(name, sizeof name, "PRJ%02d.PS2", i);
        fake_add(name, 1024u * (uint32_t)(i + 1));
    }
    s_list_calls = 0;
    ui_project_enter(&c);
    CHECK(ui_project_selected() == 0, "enter highlights the first project");
    CHECK(ui_project_action() == -1, "and not an action");
    CHECK(s_list_calls == 1, "enter reads the folder once");
    {
        int calls = s_list_calls;

        ui_project_encoder(&c, 1);
        ui_project_encoder(&c, -1);
        CHECK(s_list_calls == calls,
              "scrolling uses the cached folder (no SD reads)");
        ui_project_refresh(&c);
        CHECK(s_list_calls == calls + 1,
              "refresh re-reads only on entry/action");
    }

    ui_project_set_page(&c, 1);
    CHECK(ui_project_action() == 0, "page 2 starts on NEW");
    press(&c, UI_BTN_B);
    CHECK(ui_project_action() == 1, "B moves the action");
    press(&c, UI_BTN_A);
    CHECK(ui_project_action() == 0, "A moves the action back");
    ui_project_set_page(&c, 0);
    CHECK(ui_project_selected() == 0, "page 1 starts on the first file");

    ui_project_encoder(&c, 1);
    CHECK(ui_project_selected() == 1,
          "the encoder moves one card");
    ui_project_encoder(&c, -1);
    CHECK(ui_project_selected() == 0, "and back");

    for (int i = 1; i < 10; i++) press(&c, UI_BTN_B);
    CHECK(ui_project_selected() == 9, "B moves one row at a time");
    press(&c, UI_BTN_PAGE_DOWN);
    CHECK(ui_project_selected() == 11, "page down is clamped at the end");
    press(&c, UI_BTN_A);
    CHECK(ui_project_selected() == 10, "page/A moves back");
    press(&c, UI_BTN_PAGE_UP);
    CHECK(ui_project_selected() == 3, "page up scrolls a screen page");
    press(&c, UI_BTN_PAGE_UP);
    CHECK(ui_project_selected() == 0, "and stops at the first project");
}

static void test_load(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    fake_add("PRJ00.PS2", 1000u);
    fake_add("PRJ01.PS2", 1000u);
    ui_project_enter(&c);

    press(&c, UI_BTN_ENC);
    CHECK(strcmp(s_last_op, "load") == 0, "push loads the highlighted file");
    CHECK(strcmp(s_last_a, "PRJ00.PS2") == 0, "and names it");
    CHECK(strstr(ui_project_status(), "LOADED") != NULL,
          "the status line reports the load");

    press(&c, UI_BTN_B);
    CHECK(ui_project_selected() == 1, "B selects the second file");

    /* Unsaved changes ask first. */
    s_dirty = 1;
    s_ops = 0;
    press(&c, UI_BTN_ENC);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM,
          "loading over unsaved work asks");
    CHECK(s_ops == 0, "and does nothing yet");
    press(&c, UI_BTN_ENC);
    press(&c, UI_BTN_FILL);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM && s_ops == 0,
          "PUSH and FILL no longer answer the question");
    press(&c, UI_BTN_PAGE_UP);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_LIST, "PREV cancels");
    CHECK(s_ops == 0, "still nothing loaded");
    CHECK(strstr(ui_project_status(), "CANCELLED") != NULL,
          "the cancel is reported");

    press(&c, UI_BTN_ENC);
    press(&c, UI_BTN_PAGE_DOWN);
    CHECK(s_ops == 1 && strcmp(s_last_op, "load") == 0,
          "NEXT confirms the load");
    CHECK(ui_project_unsaved() == 0, "a load is not unsaved");
}

static void test_save_as(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    fake_add("PRJ00.PS2", 1000u);
    ui_project_enter(&c);
    press(&c, UI_BTN_ENC);       /* load it, so it becomes the current name */

    press(&c, UI_BTN_SAVE);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_NAME,
          "Save opens the name editor");
    CHECK(strncmp(ui_project_editor_name(), "PRJ00", 5) == 0,
          "the editor starts from the current name");
    CHECK(ui_project_editor_cursor() == 5, "with the cursor after the name");

    /* A/B move the cursor, the encoder changes the character. */
    press(&c, UI_BTN_A);
    CHECK(ui_project_editor_cursor() == 4, "A moves the cursor left");
    ui_project_encoder(&c, 1);
    CHECK(ui_project_editor_name()[4] == '1',
          "the encoder steps the character (0 -> 1)");
    ui_project_encoder(&c, 1);
    CHECK(ui_project_editor_name()[4] == '2', "and again (1 -> 2)");
    ui_project_encoder(&c, -1);
    CHECK(ui_project_editor_name()[4] == '1', "and back");

    press(&c, UI_BTN_SAVE);
    CHECK(strcmp(s_last_op, "save_as") == 0, "push saves");
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_LIST, "back in the list");
    CHECK(strcmp(s_last_a, "PRJ01.PS2") == 0,
          "the name gets the .PS2 extension");
    CHECK(strcmp(s_saved_name, "PRJ01.PS2") == 0,
          "and the app is told it is the new current file");
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_LIST, "back to the list");
    CHECK(ui_project_unsaved() == 0, "a save clears the unsaved flag");

    /* The new file is in the list and selected. */
    CHECK(ui_project_count() == 2, "the saved file appears in the list");
    CHECK(strcmp(ui_project_at(1)->name, "PRJ01.PS2") == 0, "sorted in");
    CHECK(ui_project_selected() == 1, "and is selected");

    /* The encoder push confirms the editor as well. */
    press(&c, UI_BTN_SAVE);
    s_ops = 0;
    ui_project_encoder(&c, 1);       /* cursor at the end: PRJ01 -> PRJ01A */
    press(&c, UI_BTN_ENC);
    CHECK(strcmp(s_last_op, "save_as") == 0 && s_ops == 1,
          "encoder push confirms the name");
    CHECK(strcmp(s_last_a, "PRJ01A.PS2") == 0, "with the edited name");

    /* Saving over an existing name asks first. */
    press(&c, UI_BTN_SAVE);
    press(&c, UI_BTN_SAVE);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM,
          "an existing name asks before overwriting");
    press(&c, UI_BTN_PAGE_DOWN);
    CHECK(strcmp(s_last_op, "save_as") == 0, "NEXT overwrites");
}

/* SAVE AS on the board only starts a background write; the file is on the
 * card when save_commit() runs, several main-loop passes later.  The list
 * must pick it up then, without reopening the page (it used to stay at
 * "0 FILES"). */
static void test_save_as_async(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    CHECK(ui_project_action() == UI_PROJECT_ACT_DELETE,
          "empty card: the cursor rests on a visible card, not CUE");
    CHECK(c.page == 1,
          "empty card: enter syncs page to action page 1");
    ui_project_set_page(&c, 0);
    CHECK(c.page == 1 && ui_project_action() >= 0 &&
          ui_project_action() <= UI_PROJECT_ACT_DELETE,
          "empty card: set_page(0) stays on valid action card (no OOB cursor)");
    s_save_async = 1;
    press(&c, UI_BTN_SAVE);          /* SAVE AS editor, name PRJ00 */
    press(&c, UI_BTN_SAVE);          /* confirm */
    CHECK(strcmp(s_last_op, "save_as") == 0, "async: the save started");
    CHECK(ui_project_count() == 0, "async: no file on the card yet");
    ui_project_service();
    CHECK(ui_project_count() == 0, "async: nothing to re-scan before commit");

    fake_add("PRJ00.PS2", 8192u);    /* save_commit() renamed the temp file */
    ui_project_files_changed();
    CHECK(ui_project_count() == 0, "async: the mark alone does no card I/O");
    ui_project_service();
    CHECK(ui_project_count() == 1, "async: the saved file appears");
    CHECK(ui_project_selected() == 0, "async: and is selected");
    CHECK(strcmp(ui_project_status(), "SAVED PRJ00.PS2") == 0,
          "async: the result line stays");

    /* The text entry keeps the screen: no re-scan under it. */
    press(&c, UI_BTN_SAVE);
    fake_add("PRJ01.PS2", 8192u);
    ui_project_files_changed();
    ui_project_service();
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_NAME &&
          ui_project_count() == 1, "async: no re-scan under the text entry");
}

static void test_delete_new(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    fake_add("PRJ00.PS2", 1000u);
    fake_add("PRJ01.PS2", 1000u);
    ui_project_enter(&c);

    /* The actions are NEW, SAVE AS, DELETE (and CUE while playing): the
     * DUP action is gone (owner, 2026-12-02). */
    CHECK(UI_PROJECT_ACT_COUNT == 4, "four project actions, no DUP");

    /* Delete with the action. */
    CHECK(ui_project_selected() == 0, "the first project is selected");
    focus_action(&c, UI_PROJECT_ACT_DELETE);
    press(&c, UI_BTN_ENC);       /* DELETE */
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM, "DEL confirms");
    press(&c, UI_BTN_PAGE_UP);
    CHECK(ui_project_count() == 2, "cancel keeps the file");
    press(&c, UI_BTN_ENC);       /* DELETE again */
    press(&c, UI_BTN_PAGE_DOWN);       /* confirm */
    CHECK(strcmp(s_last_op, "remove") == 0, "DEL removes");
    CHECK(strcmp(s_last_a, "PRJ00.PS2") == 0, "the highlighted file");
    CHECK(ui_project_count() == 1, "the list shrank");

    /* New, with unsaved work. */
    s_dirty = 1;
    focus_action(&c, UI_PROJECT_ACT_NEW);
    press(&c, UI_BTN_ENC);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM,
          "NEW warns about unsaved work");
    press(&c, UI_BTN_PAGE_DOWN);
    CHECK(strcmp(s_last_op, "new") == 0, "NEW replaces the project");
    CHECK(ui_project_unsaved() == 1, "a new project is unsaved");
}

static void test_pads(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    uint8_t led[8][16];

    fresh(&c, p, pl);
    for (int i = 0; i < 10; i++) {
        char name[16];

        snprintf(name, sizeof name, "PRJ%02d.PS2", i);
        fake_add(name, 2048u);
    }
    ui_project_enter(&c);
    ui_project_leds(&c, led);
    CHECK(ui_led_is_lit(led[0][0]) && ui_led_is_bright(led[0][0]),
          "the selected project is bright on its pad");
    CHECK(ui_led_is_lit(led[0][9]), "the last project of row 0 is lit");
    CHECK(!ui_led_is_lit(led[0][10]), "an empty pad is dark");

    ui_project_pad(&c, 0, 5, 100, true);
    CHECK(ui_project_selected() == 5, "a pad selects its project");
    ui_project_leds(&c, led);
    CHECK(ui_led_is_bright(led[0][5]), "the selection follows the pad");
    CHECK(!ui_led_is_bright(led[0][0]), "and the old one dims");

    s_ops = 0;
    c.shift = 1;
    ui_project_pad(&c, 0, 5, 100, true);
    c.shift = 0;
    CHECK(s_ops == 1 && strcmp(s_last_op, "load") == 0,
          "Shift+tap a pad loads it");

    /* Fill+tap deletes; Copy+tap does nothing (DUP is gone). */
    ui_project_button(&c, UI_BTN_FILL, true);
    ui_project_pad(&c, 0, 6, 100, true);
    ui_project_button(&c, UI_BTN_FILL, false);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM,
          "Fill+tap asks before deleting");
    press(&c, UI_BTN_PAGE_DOWN);
    CHECK(strcmp(s_last_op, "remove") == 0, "and deletes on confirm");

    ui_project_button(&c, UI_BTN_COPY, true);
    ui_project_pad(&c, 0, 2, 100, true);
    ui_project_button(&c, UI_BTN_COPY, false);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_LIST,
          "Copy+tap opens no editor");
    CHECK(strcmp(s_last_op, "remove") == 0, "and runs no file operation");
}

static void test_states(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    s_no_card = 1;
    ui_project_refresh(&c);
    CHECK(ui_project_count() == 0, "no card means no files");
    shot(&c, NULL, NULL);

    s_no_card = 0;
    fake_add("NIGHT.PS2", 12000u);
    fake_add("DEEP.PS2", 3400u);
    ui_project_refresh(&c);
    s_dirty = 1;
    shot(&c, NULL, NULL);
    CHECK(ui_project_unsaved() == 1, "the page shows UNSAVED");

    press(&c, UI_BTN_SAVE);
    shot(&c, NULL, NULL);
    ui_project_encoder(&c, 1);  /* cursor at the end: append a character */
    press(&c, UI_BTN_SAVE);     /* a free name saves without a question */
    CHECK(strcmp(s_last_op, "save_as") == 0, "a new name saves at once");
    CHECK(strcmp(s_last_a, "DEEPA.PS2") == 0, "with the typed name");

    s_dirty = 1;
    press(&c, UI_BTN_B);        /* to a project */
    press(&c, UI_BTN_ENC);      /* ask to load */
    shot(&c, NULL, NULL);
}

static void test_autosave(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    uint32_t now = 1000u;

    fresh(&c, p, pl);
    fake_add("PRJ00.PS2", 1000u);
    ui_project_enter(&c);

    /* The first tick only arms the timer. */
    s_dirty = 1;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 0, "no autosave on the first tick");
    now += UI_AUTOSAVE_PERIOD_MS - 1u;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 0, "nothing before the two minutes are up");

    /* Two minutes, stopped and dirty: save. */
    now += 1u;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 1, "two minutes while stopped and dirty saves");
    CHECK(ui_autosave_last_ms() == now, "the last autosave time is kept");

    /* Clean project: the timer moves on without writing. */
    s_dirty = 0;
    now += UI_AUTOSAVE_PERIOD_MS;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 1, "a clean project is not autosaved");

    /* Dirty but playing: nothing, even well past the period. */
    s_dirty = 1;
    c.playing = 1;
    now += UI_AUTOSAVE_PERIOD_MS * 3u;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 1, "never while playing");

    /* Stopped again: the next tick saves. */
    c.playing = 0;
    ui_autosave_tick(&c, now + 1u);
    CHECK(s_autosaves == 2, "the autosave lands when the transport stops");

    /* A failed write retries sooner than the full period. */
    s_autosave_fail = 1;
    now += UI_AUTOSAVE_PERIOD_MS;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 2, "a failed write does not count");
    s_autosave_fail = 0;
    ui_autosave_tick(&c, now + UI_AUTOSAVE_RETRY_MS);
    CHECK(s_autosaves == 3, "the retry comes after the short interval");

    /* A timer wrap must not block the autosave. */
    ui_autosave_reset_timer();
    ui_autosave_tick(&c, 0xFFFFFF00u);
    ui_autosave_tick(&c, 0xFFFFFF00u + UI_AUTOSAVE_PERIOD_MS);
    CHECK(s_autosaves == 4, "the timer survives the 32-bit wrap");
}

/* Live autosave: token-driven, idle-debounced while stopped, defers while
 * playing so SD writes never stall the playhead, checkpoints immediately on
 * STOP, skips unchanged state, and retries quietly after a failure. */
static void test_autosave_live(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    uint32_t now = 1000u;

    fresh(&c, p, pl);
    io_install(1);

    s_dirty = 1;
    ui_autosave_tick(&c, now);                  /* arms the token */
    CHECK(s_autosaves == 0, "live: the first tick only observes");

    s_gen = 1;
    ui_autosave_tick(&c, now + 1u);
    now += 1u;
    CHECK(s_autosaves == 0, "live: waits after an edit");
    ui_autosave_tick(&c, now + UI_AUTOSAVE_IDLE_MS - 1u);
    CHECK(s_autosaves == 0, "live: nothing before the idle window");
    now += UI_AUTOSAVE_IDLE_MS;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 1, "live: one snapshot after the idle window");
    s_save_active = 0;
    s_autosave_result = 1;
    ui_autosave_tick(&c, now);                  /* observe the commit */
    ui_autosave_tick(&c, now + UI_AUTOSAVE_IDLE_MS * 4u);
    CHECK(s_autosaves == 1, "live: an unchanged token never rewrites");

    /* Edits while playing must defer until STOP so SD I/O never stalls the
     * playhead, then checkpoint immediately on STOP. */
    s_gen = 2;
    c.playing = 1;
    now += 1u;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 1, "live: playing defers edits");
    now += UI_AUTOSAVE_IDLE_MS * 4u;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 1, "live: never starts an SD snapshot while playing");

    s_gen = 3;
    now += 1u;
    ui_autosave_tick(&c, now);                  /* playing, another edit */
    CHECK(s_autosaves == 1, "live: STOP checkpoint stays deferred while playing");
    c.playing = 0;
    ui_autosave_tick(&c, now + 1u);
    CHECK(s_autosaves == 2, "live: STOP makes the deferred snapshot due at once");
    s_save_active = 0;
    s_autosave_result = 1;
    ui_autosave_tick(&c, now + 1u);

    /* Stopped edit interrupted by PLAY also defers until STOP. */
    s_gen = 4;
    now += 10u;
    ui_autosave_tick(&c, now);
    c.playing = 1;
    now += UI_AUTOSAVE_IDLE_MS * 2u;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 2, "live: PLAY before idle expiry defers snapshot");
    c.playing = 0;
    now += 1u;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 3, "live: STOP checkpoints interrupted stopped edit");
    s_save_active = 0;
    s_autosave_result = 1;
    ui_autosave_tick(&c, now);

    s_gen = 5;
    s_autosave_fail = 1;
    now += 1u;
    ui_autosave_tick(&c, now);
    now += UI_AUTOSAVE_IDLE_MS;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 3, "live: a failed snapshot is silent");
    s_autosave_fail = 0;
    ui_autosave_tick(&c, now + UI_AUTOSAVE_FAST_RETRY_MS - 1u);
    CHECK(s_autosaves == 3, "live: retry waits the short interval");
    ui_autosave_tick(&c, now + UI_AUTOSAVE_FAST_RETRY_MS);
    CHECK(s_autosaves == 4, "live: the quiet retry lands");
    s_save_active = 0;
    s_autosave_result = 1;
    ui_autosave_tick(&c, now + UI_AUTOSAVE_FAST_RETRY_MS);

    /* A write that fails after it started must retry by itself: no new edit
     * is needed and the previous good snapshot is still on the card. */
    s_gen = 6;
    now += 1u;
    ui_autosave_tick(&c, now);
    now += UI_AUTOSAVE_IDLE_MS;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 5, "live: the next edit starts a snapshot");
    s_save_active = 0;
    s_autosave_result = -1;
    ui_autosave_tick(&c, now);
    CHECK(s_autosaves == 5, "live: a late write failure is silent");
    ui_autosave_tick(&c, now + UI_AUTOSAVE_FAST_RETRY_MS - 1u);
    CHECK(s_autosaves == 5, "live: late failure waits the retry interval");
    ui_autosave_tick(&c, now + UI_AUTOSAVE_FAST_RETRY_MS);
    CHECK(s_autosaves == 6, "live: the token retries without an edit");
    s_save_active = 0;
    s_autosave_result = 1;
    ui_autosave_tick(&c, now + UI_AUTOSAVE_FAST_RETRY_MS);
}

static int dl_count_text(const ui_dl_t *dl, const char *needle);

/* The yes/no questions stay on the carousel.  They used to replace the
 * screen with the old big hero ("SAVE" / "DELETE" in the display font), the
 * leftover the owner saw "sometimes" after Shift+SAVE: only an overwrite, a
 * delete or a load/new over unsaved work asks. */
static void test_confirm_on_carousel(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    ui_dl_t dl;

    fresh(&c, p, pl);
    fake_add("NIGHT.PS2", 12000u);
    fake_add("GLASS.PS2", 3400u);
    ui_project_enter(&c);
    focus_action(&c, UI_PROJECT_ACT_DELETE);
    press(&c, UI_BTN_ENC);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM, "DELETE asks");
    ui_dl_init(&dl);
    c.dl = &dl;
    ui_project_draw(&c);
    CHECK(dl_count_text(&dl, "PROJECT") >= 1,
          "the question keeps the PROJECT header");
    CHECK(dl_count_text(&dl, "DELETE?") == 1, "the question is on screen");
    CHECK(dl_count_text(&dl, "NEXT: YES") == 1, "with its yes/no hint");
    CHECK(dl_count_text(&dl, "THIS REPLACES OR REMOVES") == 0,
          "the old hero text is gone");
    {
        const char *err = NULL;

        CHECK(ui_dl_validate_roles(&dl, ui_mode_theme(&c), &err),
              "the question frame uses valid colour roles");
    }
    press(&c, UI_BTN_PAGE_UP);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_LIST, "PREV answers no");
    CHECK(strcmp(s_last_op, "remove") != 0, "and removes nothing");

    s_dirty = 1;
    press(&c, UI_BTN_B);
    press(&c, UI_BTN_ENC);
    CHECK(ui_project_phase() == UI_PROJECT_PHASE_CONFIRM,
          "loading over unsaved work asks");
    ui_dl_init(&dl);
    c.dl = &dl;
    ui_project_draw(&c);
    CHECK(dl_count_text(&dl, "LOAD?") == 1 &&
          dl_count_text(&dl, "UNSAVED CHANGES LOST") == 1 &&
          dl_count_text(&dl, ".PS2: UNSAVED") == 1,
          "the load question names the risk");
    press(&c, UI_BTN_PAGE_UP);
    s_dirty = 0;
}

static void test_shots(proj_project_t *p, play_t *pl, const char *dir)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    fake_add("NIGHT.PS2", 12000u);
    fake_add("GLASS.PS2", 3400u);
    fake_add("LOWTIDE.PS2", 8800u);
    fake_add("DEEP.PS2", 21000u);
    fake_add("AFTER.PS2", 4200u);
    fake_add("SLOW.PS2", 15600u);
    fake_add("PRJ00.PS2", 7000u);
    fake_add("PRJ01.PS2", 900u);
    ui_project_enter(&c);
    s_dirty = 1;
    press(&c, UI_BTN_B);
    press(&c, UI_BTN_B);
    shot(&c, dir, "01_projects");

    fake_add("TAKE2.PS2", 23000u);
    press(&c, UI_BTN_SAVE);
    shot(&c, dir, "02_save_as");

    s_dirty = 1;
    press(&c, UI_BTN_FILL);      /* cancel the editor */
    focus_action(&c, UI_PROJECT_ACT_DELETE);
    press(&c, UI_BTN_ENC);       /* DELETE asks */
    shot(&c, dir, "03_confirm");
    press(&c, UI_BTN_PAGE_UP);
}

static int dl_count_text(const ui_dl_t *dl, const char *needle)
{
    int i;
    int n = 0;

    for (i = 0; i < dl->count; i++) {
        if (dl->commands[i].type == GFX_CMD_TEXT &&
            strstr(dl->commands[i].data.text.text, needle) != NULL)
            n++;
    }
    return n;
}

static void test_no_duplicate_labels(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    ui_dl_t dl;

    fresh(&c, p, pl);
    fake_add("NIGHT.PS2", 12000u);
    ui_project_enter(&c);

    c.page = 0;
    ui_dl_init(&dl);
    c.dl = &dl;
    ui_project_draw(&c);
    CHECK(dl_count_text(&dl, "SELECTED") == 0,
          "page 0 does not repeat selected file in SELECTED cell");
    CHECK(dl_count_text(&dl, "FILES") == 1,
          "page 0 shows FILES only in ctx, not repeated in cell");

    c.page = 1;
    ui_dl_init(&dl);
    c.dl = &dl;
    ui_project_draw(&c);
    CHECK(dl_count_text(&dl, "ACTION") == 0,
          "page 1 uses distinct action labels instead of 4x ACTION");
}

static void test_knobs(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    ui_knob_slot_t slots[15];
    int i;

    fresh(&c, p, pl);
    ui_project_enter(&c);
    for (i = 0; i < 15; i++) slots[i].mapped = 1;
    CHECK(ui_project_knob_map(&c, 0, slots) == 0, "project knob_map returns 0");
    for (i = 0; i < 15; i++)
        CHECK(slots[i].mapped == 0, "project knob slot is blank");
    CHECK(ui_project_knob(&c, 0, 1, 0) == 0, "project knob turn ignored");
}

static int s_cue_calls;
static int s_cue_cancel_calls;
static int s_fake_cue_state;
static char s_cue_name[UI_PROJECT_NAME];

static int fake_cue(void *user, const char *name)
{
    (void)user;
    s_cue_calls++;
    s_fake_cue_state = 1;
    snprintf(s_cue_name, sizeof s_cue_name, "%s", name);
    return 0;
}

static void fake_cue_cancel(void *user)
{
    (void)user;
    s_cue_cancel_calls++;
    s_fake_cue_state = 0;
}

static int fake_cue_state(void *user)
{
    (void)user;
    return s_fake_cue_state;
}

static void test_cue_ui(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    ui_project_io_t io;

    memset(&io, 0, sizeof io);
    io.list = io_list;
    io.load = io_load;
    io.cue = fake_cue;
    io.cue_cancel = fake_cue_cancel;
    io.cue_state = fake_cue_state;
    s_cue_calls = 0;
    s_cue_cancel_calls = 0;
    s_fake_cue_state = 0;
    s_cue_name[0] = '\0';

    fresh(&c, p, pl);
    ui_project_set_io(&io);
    fake_add("ALPHA.PS2", 1000u);
    fake_add("BETA.PS2", 2000u);
    ui_project_enter(&c);

    /* Stopped: CUE is hidden from action navigation. */
    c.playing = false;
    ui_project_set_page(&c, 1);
    for (int i = 0; i < 6; i++) press(&c, UI_BTN_B);
    CHECK(ui_project_action() != UI_PROJECT_ACT_CUE,
          "CUE action is hidden while stopped");

    /* Playing: CUE enters cue-pick mode, skips current project, and cues the
     * chosen project without calling io.load. */
    ui_project_enter(&c);
    c.playing = false;
    press(&c, UI_BTN_ENC);              /* load ALPHA.PS2 so it's current */
    s_ops = 0;

    c.playing = true;
    ui_project_set_page(&c, 1);
    focus_action(&c, UI_PROJECT_ACT_CUE);
    CHECK(ui_project_action() == UI_PROJECT_ACT_CUE,
          "CUE action is offered while playing");
    press(&c, UI_BTN_ENC);
    CHECK(s_cue_calls == 0 && s_ops == 0,
          "pushing CUE enters pick mode without immediate cue/load");
    CHECK(ui_project_action() < 0 && ui_project_selected() == 1,
          "CUE pick mode jumps to file list skipping current project");
    press(&c, UI_BTN_ENC);
    CHECK(s_cue_calls == 1 && strcmp(s_cue_name, "BETA.PS2") == 0 &&
          s_ops == 0,
          "pushing project in cue-pick mode calls io.cue, not io.load");
    CHECK(ui_project_cue_state() == 1, "ui_project_cue_state reflects pending");

    /* Selecting CUE again cancels pending cue. */
    ui_project_set_page(&c, 1);
    focus_action(&c, UI_PROJECT_ACT_CUE);
    press(&c, UI_BTN_ENC);
    CHECK(s_cue_cancel_calls == 1 && ui_project_cue_state() == 0,
          "selecting CUE again cancels pending cue");

    /* FILL cancels cue-pick mode without calling io.cue. */
    focus_action(&c, UI_PROJECT_ACT_CUE);
    press(&c, UI_BTN_ENC);
    CHECK(ui_project_action() < 0 && s_cue_calls == 1,
          "re-entered cue-pick mode");
    press(&c, UI_BTN_FILL);
    CHECK(s_cue_calls == 1, "FILL cancels cue-pick without calling io.cue");
    press(&c, UI_BTN_ENC);
    CHECK(s_cue_calls == 1 && s_ops == 1 && strcmp(s_last_op, "load") == 0,
          "after FILL cancel, pushing project runs normal load");
}

int main(int argc, char **argv)
{
    proj_project_t *p = proj_get();
    play_t pl;
    const char *shots = NULL;

    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--shots") == 0 && i + 1 < argc)
            shots = argv[++i];

    test_list(p, &pl);
    test_navigation(p, &pl);
    test_load(p, &pl);
    test_save_as(p, &pl);
    test_save_as_async(p, &pl);
    test_delete_new(p, &pl);
    test_pads(p, &pl);
    test_states(p, &pl);
    test_autosave(p, &pl);
    test_autosave_live(p, &pl);
    test_knobs(p, &pl);
    test_cue_ui(p, &pl);
    test_no_duplicate_labels(p, &pl);
    test_confirm_on_carousel(p, &pl);
    test_shots(p, &pl, shots);

    printf("test_ui_project: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
