/* Host tests for the TAPE RACK page (ui_sample_rack.c) driving the REAL
 * rack model (model/rack.h + the sample pool) through a fake SD card:
 * the page plumbing into the SOUND window, the rack state machine
 * (selection, lift, menu actions, the API's unload-and-compact and
 * reference remap, the CLR confirm, the SD picker), the content-rectangle
 * geometry, the dual-spool meter and the EVE RAM_DL budget.
 *
 * The only test double is the SD layer: sample_lib's FS adapter over an
 * in-memory file table (the tests/model/test_sample_lib.c pattern).  Every
 * load, replace, folder batch, ECO toggle and unload goes through
 * model/rack.h exactly as the board backend does.
 */

#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "ui_sample_rack.h"
#include "ui_sound.h"
#include "ui_mode.h"
#include "ui_knobs.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/backend_soft.h"
#include "model/project.h"
#include "model/play.h"
#include "model/rack.h"
#include "model/sample_lib.h"
#include "engine/engine.h"
#include "engine/engines/sample.h"

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

/* ------------------------------------------------------- fake SD card --- */

#define FILE_MAX 1024 * 1024

typedef struct {
    const char *name;
    const char *dir;         /* "SAMPLES" or "SAMPLES/LOOPS" ... */
    uint32_t frames;
} fake_file_t;

static const fake_file_t s_files[] = {
    { "KICK01.WAV",  "SAMPLES",       1024u },
    { "SNARE02.WAV", "SAMPLES",       2048u },
    { "HAT03.WAV",   "SAMPLES",        512u },
    { "BREAK1.WAV",  "SAMPLES/LOOPS", 4096u },
    { "BREAK2.WAV",  "SAMPLES/LOOPS", 3072u },
    { "KIT01.WAV",   "SAMPLES/KITS",  1536u },
};
#define FILE_COUNT ((int)(sizeof s_files / sizeof s_files[0]))

static const char *const s_folders[] = { "LOOPS", "KITS" };
#define FOLDER_COUNT 2

static uint8_t s_wav[FILE_MAX];
static uint32_t s_wav_len;
static const fake_file_t *s_open_file;
static uint32_t s_open_pos;

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void build_wav(const fake_file_t *f)
{
    uint32_t n = f->frames;
    uint32_t data = n * 2u;
    uint8_t *p = s_wav;

    memcpy(p, "RIFF", 4);
    put32(p + 4, 36u + data);
    memcpy(p + 8, "WAVEfmt ", 8);
    put32(p + 16, 16);
    put16(p + 20, 1);            /* PCM */
    put16(p + 22, 1);            /* mono */
    put32(p + 24, 44100);
    put32(p + 28, 88200);
    put16(p + 32, 2);
    put16(p + 34, 16);
    memcpy(p + 36, "data", 4);
    put32(p + 40, data);
    for (uint32_t i = 0; i < n; i++)
        put16(p + 44 + i * 2u, (uint16_t)((i * 97u) & 0x3FFFu));
    s_wav_len = 44u + data;
}

static int fs_scan(void *user, sample_lib_name_cb cb, void *cb_user)
{
    const char *dir = sample_lib_dir();
    int n = 0;

    (void)user;
    for (int i = 0; i < FILE_COUNT; i++) {
        if (strcmp(s_files[i].dir, dir) != 0) continue;
        cb(cb_user, s_files[i].name, s_files[i].frames * 2u + 44u);
        n++;
    }
    return n;
}

static int fs_open(void *user, const char *name, uint32_t *size)
{
    const char *dir = sample_lib_dir();
    const char *base = strrchr(name, '/');

    (void)user;
    if (base) name = base + 1;
    for (int i = 0; i < FILE_COUNT; i++) {
        if (strcmp(s_files[i].name, name) != 0) continue;
        if (strcmp(s_files[i].dir, dir) != 0) continue;
        s_open_file = &s_files[i];
        s_open_pos = 0;
        build_wav(s_open_file);
        *size = s_wav_len;
        return 0;
    }
    return -1;
}

static int fs_read(void *user, void *buf, uint32_t len, uint32_t *got)
{
    uint32_t left;

    (void)user;
    if (!s_open_file) return -1;
    left = s_wav_len - s_open_pos;
    if (len > left) len = left;
    memcpy(buf, s_wav + s_open_pos, len);
    s_open_pos += len;
    *got = len;
    return 0;
}

static void fs_close(void *user)
{
    (void)user;
    s_open_file = NULL;
}

static const sample_lib_fs_t s_fs = {
    NULL, fs_scan, fs_open, fs_read, fs_close
};

/* ------------------------------------------------- the API backend ---
 * A faithful copy of the board backend's logic (app_samples.c): the page
 * talks to these functions, they talk to model/rack.h. */

static int be_slot_count(void *user) { (void)user; return rack_count(); }

static const char *be_slot_name(void *user, int slot)
{
    const rack_slot_t *m = rack_slot(slot);

    (void)user;
    return (m && m->name[0]) ? m->name : NULL;
}

static uint32_t be_slot_bytes(void *user, int slot)
{
    const rack_slot_t *m = rack_slot(slot);

    (void)user;
    return m ? m->bytes : 0;
}

static int be_slot_eco(void *user, int slot)
{
    const rack_slot_t *m = rack_slot(slot);

    (void)user;
    return m ? (int)m->eco : 0;
}

static uint32_t be_bytes_used(void *user)
{
    (void)user;
    return rack_bytes_used();
}

static uint32_t be_bytes_total(void *user)
{
    (void)user;
    return rack_bytes_total();
}

static int be_folder_count(void *user)
{
    (void)user;
    return FOLDER_COUNT;
}

static const char *be_folder_name(void *user, int folder)
{
    (void)user;
    return (folder >= 0 && folder < FOLDER_COUNT) ? s_folders[folder] : NULL;
}

static int be_list_use(int folder)
{
    char dir[32];

    if (folder >= 0 && folder < FOLDER_COUNT)
        snprintf(dir, sizeof dir, "SAMPLES/%s", s_folders[folder]);
    else
        snprintf(dir, sizeof dir, "SAMPLES");
    if (strcmp(sample_lib_dir(), dir) == 0) return 0;
    sample_lib_set_dir(dir);
    return sample_lib_scan() < 0 ? -1 : 0;
}

static int be_file_count(void *user, int folder)
{
    (void)user;
    if (be_list_use(folder) != 0) return 0;
    return sample_lib_count();
}

static const char *be_file_name(void *user, int folder, int index)
{
    (void)user;
    if (be_list_use(folder) != 0) return NULL;
    return sample_lib_name(index);
}

static uint32_t be_file_size(void *user, int folder, int index)
{
    (void)user;
    if (be_list_use(folder) != 0) return 0;
    return sample_lib_size(index);
}

static void be_path(int folder, int index, char *out, size_t cap)
{
    const char *nm = sample_lib_name(index);

    out[0] = 0;
    if (!nm) return;
    if (folder >= 0 && folder < FOLDER_COUNT)
        snprintf(out, cap, "%s/%s", s_folders[folder], nm);
    else
        snprintf(out, cap, "%s", nm);
}

static int be_load_file(void *user, int folder, int index, int slot)
{
    char path[40];
    int rc;

    (void)user;
    if (rack_status() == RACK_LOADING) return -2;
    if (be_list_use(folder) != 0) return -1;
    be_path(folder, index, path, sizeof path);
    if (!path[0]) return -1;
    rc = slot < 0 ? rack_add(path) : rack_replace(slot, path);
    return rc < 0 ? -1 : 0;
}

static int be_load_folder(void *user, int folder, int first)
{
    int i, n, made = 0;

    (void)user;
    (void)first;
    if (rack_status() == RACK_LOADING) return -2;
    if (folder < 0 || folder >= FOLDER_COUNT) return -1;
    if (be_list_use(folder) != 0) return -1;
    n = sample_lib_count();
    for (i = 0; i < n; i++) {
        const char *nm = sample_lib_name(i);
        char path[40];

        if (!nm) continue;
        snprintf(path, sizeof path, "%s/%s", s_folders[folder], nm);
        if (rack_add(path) >= 0) made++;
    }
    return made > 0 ? 0 : -1;
}

static int be_toggle_eco(void *user, int slot)
{
    const rack_slot_t *m = rack_slot(slot);

    (void)user;
    if (!m) return -1;
    if (!m->eco) return rack_set_eco(slot, 1) == 0 ? 1 : -1;
    if (rack_set_eco(slot, 0) != 0) return -1;
    return 0;
}

static int be_unload(void *user, int slot)
{
    (void)user;
    if (rack_status() == RACK_LOADING) return -2;
    return rack_unload(slot) == 0 ? 0 : -1;
}

static int be_clear(void *user)
{
    (void)user;
    if (rack_status() == RACK_LOADING) return -2;
    rack_clear();
    return 0;
}

static int be_busy(void *user)
{
    (void)user;
    return rack_status() == RACK_LOADING ? 1 : 0;
}

static int be_progress(void *user)
{
    (void)user;
    return -1;
}

static void be_poll(void *user)
{
    (void)user;
    rack_poll();
}

static const ui_sample_rack_backend_t s_api = {
    NULL,
    be_slot_count,
    be_slot_name,
    be_slot_bytes,
    be_slot_eco,
    be_bytes_used,
    be_bytes_total,
    be_folder_count,
    be_folder_name,
    be_file_count,
    be_file_name,
    be_file_size,
    be_load_file,
    be_load_folder,
    be_toggle_eco,
    be_unload,
    be_clear,
    be_busy,
    be_progress,
    be_poll
};

/* A bytes-only stub for the exact meter fractions the real pool cannot
 * reach (the 1 MB stage and the decimated copy cap the fill well under
 * 95 %).  Everything else is empty; only the meter is drawn for real. */
static uint32_t s_stub_used;

static int stub_zero_i(void *user) { (void)user; return 0; }
static uint32_t stub_used(void *user) { (void)user; return s_stub_used; }
static uint32_t stub_total(void *user) { (void)user; return 12u * 1024u * 1024u; }
static const char *stub_name_i(void *user, int a)
{
    (void)user; (void)a; return NULL;
}
static const char *stub_name_ii(void *user, int a, int b)
{
    (void)user; (void)a; (void)b; return NULL;
}
static uint32_t stub_bytes_i(void *user, int a) { (void)user; (void)a; return 0; }
static uint32_t stub_bytes_ii(void *user, int a, int b)
{
    (void)user; (void)a; (void)b; return 0;
}
static int stub_load(void *user, int folder, int index, int slot)
{
    (void)user; (void)folder; (void)index; (void)slot; return -1;
}
static int stub_load_folder(void *user, int folder, int first)
{
    (void)user; (void)folder; (void)first; return -1;
}
static int stub_slot_i(void *user, int a) { (void)user; (void)a; return -1; }
static int stub_zero_ii(void *user, int a) { (void)user; (void)a; return 0; }
static int stub_clear(void *user) { (void)user; return 0; }

static const ui_sample_rack_backend_t s_stub = {
    NULL,
    stub_zero_i,          /* slot_count   */
    stub_name_i,          /* slot_name    */
    stub_bytes_i,         /* slot_bytes   */
    stub_zero_ii,         /* slot_eco     */
    stub_used,            /* bytes_used   */
    stub_total,           /* bytes_total  */
    stub_zero_i,          /* folder_count */
    stub_name_i,          /* folder_name  */
    stub_zero_ii,         /* file_count   */
    stub_name_ii,         /* file_name    */
    stub_bytes_ii,        /* file_size    */
    stub_load,            /* load_file    */
    stub_load_folder,     /* load_folder  */
    stub_slot_i,          /* toggle_eco   */
    stub_slot_i,          /* unload       */
    stub_clear,           /* clear        */
    stub_zero_i,          /* busy         */
    stub_zero_i,          /* progress     */
    NULL                  /* poll         */
};

/* -------------------------------------------------------------- ctx --- */

static int smp_id(void)
{
    return engine_type_find("sample");
}

static void ctx_init(ui_ctx_t *c, proj_project_t *p, play_t *pl)
{
    memset(c, 0, sizeof *c);
    proj_init(p);
    play_init(pl, p);
    /* model/rack.h and model/project.c always act on proj_get(), so the
     * tests must drive that same project. */
    c->p = p;
    c->play = pl;
    c->track = 0;
    c->theme = ui_theme_bigtype();
    c->dl = NULL;
}

static void fresh(ui_ctx_t *c, proj_project_t *p, play_t *pl)
{
    int smp = smp_id();

    ctx_init(c, p, pl);
    p->track[0].engine = (uint8_t)smp;
    p->track[0].type = (uint8_t)smp;
    p->track[0].param_count = 0;
    c->page = 1;
    /* a clean card and a clean rack every test */
    sample_pool_reset();
    sample_lib_clear_slots();
    rack_reset_meta();
    sample_lib_set_fs(&s_fs);
    sample_lib_set_dir("SAMPLES");
    (void)sample_lib_scan();
    ui_sample_rack_reset();
    ui_sample_rack_set_backend(&s_api, NULL);
}

/* Drive the cooperative loader (the UI poll does this on the board). */
static void settle(ui_ctx_t *c)
{
    for (int i = 0; i < 5000; i++) {
        rack_poll();
        if (rack_status() != RACK_LOADING) break;
    }
    ui_sample_rack_poll();
    (void)c;
}

/* ------------------------------------------------------------ frame --- */

static ui_dl_t s_dl;

static void build(ui_ctx_t *c)
{
    ui_dl_init(&s_dl);
    ui_frame_begin(&s_dl, ui_theme_bigtype());
    c->dl = &s_dl;
    c->theme = ui_theme_bigtype();
    ui_sound_draw(c);
    c->dl = NULL;
}

static int content_end(void)
{
    for (int i = 0; i < s_dl.count; i++) {
        const gfx_cmd_t *cmd = &s_dl.commands[i];

        if (cmd->type == GFX_CMD_RECT &&
            cmd->data.rect.x0 == 0 && cmd->data.rect.y0 == 44 &&
            cmd->data.rect.x1 == 3 && cmd->data.rect.y1 == 62)
            return i;
    }
    return s_dl.count;
}

static void cmd_bounds(const gfx_cmd_t *cmd, int *x0, int *y0, int *x1,
                       int *y1)
{
    *x0 = *y0 = 10000;
    *x1 = *y1 = -10000;
    switch (cmd->type) {
    case GFX_CMD_RECT:
        *x0 = cmd->data.rect.x0; *y0 = cmd->data.rect.y0;
        *x1 = cmd->data.rect.x1; *y1 = cmd->data.rect.y1;
        break;
    case GFX_CMD_LINE:
        *x0 = cmd->data.line.x0; *y0 = cmd->data.line.y0;
        *x1 = cmd->data.line.x1; *y1 = cmd->data.line.y1;
        break;
    case GFX_CMD_STRIP:
    case GFX_CMD_POLY: {
        const int *xy = cmd->type == GFX_CMD_STRIP ? cmd->data.strip.xy
                                                   : cmd->data.poly.xy;
        int n = cmd->type == GFX_CMD_STRIP ? cmd->data.strip.count
                                           : cmd->data.poly.count;

        for (int k = 0; k < n && k < UI_MAX_POINTS; k++) {
            if (xy[k * 2] < *x0) *x0 = xy[k * 2];
            if (xy[k * 2] > *x1) *x1 = xy[k * 2];
            if (xy[k * 2 + 1] < *y0) *y0 = xy[k * 2 + 1];
            if (xy[k * 2 + 1] > *y1) *y1 = xy[k * 2 + 1];
        }
        break;
    }
    case GFX_CMD_TEXT:
    case GFX_CMD_TEXT_HANDLE:
        *x0 = cmd->data.text.box_x;
        *y0 = cmd->data.text.box_y;
        *x1 = cmd->data.text.box_x + cmd->data.text.box_w;
        *y1 = cmd->data.text.box_y + cmd->data.text.box_h;
        break;
    default:
        *x0 = *y0 = -10000;
        *x1 = *y1 = 10000;
        break;
    }
}

static int rect_hit(int ax0, int ay0, int ax1, int ay1,
                    int bx0, int by0, int bx1, int by1)
{
    return ax0 < bx1 && bx0 < ax1 && ay0 < by1 && by0 < ay1;
}

static void audit_frame(void)
{
    const ui_theme_t *t = ui_theme_bigtype();
    int end = content_end();
    int text_idx[128];
    int n_text = 0;

    CHECK(end > 1 && end < s_dl.count, "the header closes the content");
    for (int i = 1; i < end; i++) {
        const gfx_cmd_t *cmd = &s_dl.commands[i];
        int x0, y0, x1, y1;

        cmd_bounds(cmd, &x0, &y0, &x1, &y1);
        if (x1 < x0) continue;
        if (!(x0 >= UI_RACK_RECT_X0 && x1 <= UI_RACK_RECT_X1 &&
              y0 >= UI_RACK_RECT_Y0 && y1 <= UI_RACK_RECT_Y1))
            printf("  over rect: cmd %d type %d [%d,%d..%d,%d] '%s'\n",
                   i, (int)cmd->type, x0, y0, x1, y1,
                   cmd->type == GFX_CMD_TEXT ? cmd->data.text.text : "");
        CHECK(x0 >= UI_RACK_RECT_X0 && x1 <= UI_RACK_RECT_X1 &&
              y0 >= UI_RACK_RECT_Y0 && y1 <= UI_RACK_RECT_Y1,
              "a content command stays inside the rack rectangle");
        if (cmd->type == GFX_CMD_TEXT && n_text < 128)
            text_idx[n_text++] = i;
    }
    for (int a = 0; a < n_text; a++)
        for (int b = a + 1; b < n_text; b++) {
            int ax0, ay0, ax1, ay1, bx0, by0, bx1, by1;

            cmd_bounds(&s_dl.commands[text_idx[a]], &ax0, &ay0, &ax1, &ay1);
            cmd_bounds(&s_dl.commands[text_idx[b]], &bx0, &by0, &bx1, &by1);
            CHECK(!rect_hit(ax0, ay0, ax1, ay1, bx0, by0, bx1, by1),
                  "no two text boxes overlap");
        }
    {
        const char *err = NULL;

        CHECK(ui_dl_validate_roles(&s_dl, t, &err), err ? err : "roles");
        err = NULL;
        CHECK(ui_dl_validate_glyphs(&s_dl, &err), err ? err : "glyphs");
        err = NULL;
        CHECK(ui_backend_soft_validate_guard(&s_dl, &err),
              err ? err : "guard");
        CHECK(ui_dl_eve_entries(&s_dl) < 1900,
              "the rack frame fits the 1900-word EVE budget");
    }
}

static void write_ppm(const char *dir, const char *name,
                      const uint8_t fb[UI_FB_H][UI_FB_W][3])
{
    char path[512];
    FILE *fp;

    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    fp = fopen(path, "wb");
    if (!fp) {
        printf("FAIL: cannot write %s\n", path);
        fails++;
        return;
    }
    fprintf(fp, "P6\n320 240\n255\n");
    (void)fwrite(fb[0], 1, (size_t)320 * 240 * 3, fp);
    fclose(fp);
    printf("  shot %s\n", path);
}

static void render(ui_ctx_t *c, const char *name)
{
    static const char *const dir = "build/smp_rack_shots";
    uint8_t fb[UI_FB_H][UI_FB_W][3];
    const ui_theme_t *t = ui_theme_bigtype();

    build(c);
    audit_frame();
    ui_backend_soft_render(&s_dl, fb);

    if (ui_sample_rack_mode() == UI_RACK_RACK) {
        int x0 = -1, y0 = -1;

        for (int i = 1; i < content_end(); i++) {
            const gfx_cmd_t *cmd = &s_dl.commands[i];

            if (cmd->type == GFX_CMD_RECT && cmd->rgb == t->ink &&
                cmd->data.rect.y1 - cmd->data.rect.y0 ==
                    UI_RACK_TILE_SIZE - 1 &&
                cmd->data.rect.x1 - cmd->data.rect.x0 ==
                    UI_RACK_TILE_SIZE - 1 &&
                cmd->data.rect.y0 == UI_RACK_TILE_Y - UI_RACK_TILE_LIFT) {
                x0 = cmd->data.rect.x0;
                y0 = cmd->data.rect.y0;
                break;
            }
        }
        CHECK(x0 >= 0 && y0 >= 0, "the selected cartridge is lifted ink");
        if (x0 >= 0) {
            int white = 0;

            for (int y = y0 + 1; y < y0 + UI_RACK_TILE_SIZE - 1; y++)
                for (int x = x0 + 1; x < x0 + UI_RACK_TILE_SIZE - 1; x++)
                    if (fb[y][x][0] > 200 && fb[y][x][1] > 200 &&
                        fb[y][x][2] > 200) white++;
            CHECK(white > 600, "the lifted cartridge renders opaque");
        }
    }

    /* The meter bar reads the rack API's bytes used/total. */
    {
        long long frac = (long long)rack_bytes_used() * 1000 /
                         (long long)(rack_bytes_total() ? rack_bytes_total()
                                                        : 1u);
        int want = frac <= 0 ? 0
                   : (int)((long long)(UI_RACK_RECT_X1 - 84) * frac / 1000);
        int y = UI_RACK_METER_Y1 - 7;
        int run = 0;

        for (int x = 84; x <= UI_RACK_RECT_X1; x++)
            if (fb[y][x][0] > 200 && fb[y][x][1] > 200 &&
                fb[y][x][2] > 200) run++;
        CHECK(run >= want - 2 && run <= want + 2,
              "the pool bar matches the rack API's used fraction");
    }
    write_ppm(dir, name, fb);
}

/* --------------------------------------------------------------- tests --- */

static void test_plumbing(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    ui_knob_slot_t slots[15];
    int other = engine_type_find("fm");

    fresh(&c, p, pl);
    ui_sound_set_engine_chosen(0, 1);
    CHECK(ui_sound_page_count(&c) == 5,
          "the sample engine window is START/RACK/PLAY/LOOP/SHAPE (x/5)");
    c.page = 1;
    CHECK(ui_sample_rack_page(&c) == 1,
          "SOUND page 2 of a sample track is the rack");
    c.page = 0;
    CHECK(ui_sample_rack_page(&c) == 0, "the START page is not the rack");
    c.page = 1;
    ui_sound_knob_map(&c, slots);
    {
        int mapped = 0;

        for (int k = 0; k < 15; k++)
            if (slots[k].mapped) mapped++;
        CHECK(mapped == 0,
              "the 15 knobs sleep on the rack page (blank takeover)");
    }
    p->track[0].engine = (uint8_t)other;
    p->track[0].type = (uint8_t)other;
    ui_sound_set_engine_chosen(0, 1);
    CHECK(ui_sound_page_count(&c) == 4, "the FM window is START/PRESETS/CORE/ENV");
}

static void test_selection_and_lift(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    static const int pick_row[3] = { 2, 3, 4 };   /* B presses to KICK/SNARE/HAT */

    fresh(&c, p, pl);
    CHECK(ui_sample_rack_cursor() == 1,
          "the rack opens on the [+] cassette (empty)");
    ui_sample_rack_encoder(&c, 1);
    CHECK(ui_sample_rack_cursor() == 2, "the turn slides right");
    ui_sample_rack_encoder(&c, -3);
    CHECK(ui_sample_rack_cursor() == 0,
          "the turn slides to [DIR] and clamps");

    /* Three tapes through the API: [+] -> picker -> a root file. */
    ui_sample_rack_encoder(&c, 1);                /* from [DIR] to [+] */
    for (int i = 0; i < 3; i++) {
            CHECK(ui_sample_rack_cursor() == rack_count() + 1,
              "the cursor sits on the fresh [+]");
        ui_sample_rack_button(&c, UI_BTN_ENC, true);
        CHECK(ui_sample_rack_mode() == UI_RACK_PICKER,
              "[+] opens the SD picker");
        for (int k = 0; k < pick_row[i]; k++)
            ui_sample_rack_button(&c, UI_BTN_B, true);
        ui_sample_rack_button(&c, UI_BTN_ENC, true);
        settle(&c);
    }
    CHECK(rack_count() == 3, "three tapes load through rack_add");
    CHECK(strcmp(rack_slot(0)->name, "KICK01.WAV") == 0,
          "slot 1 carries the first picked file");
    CHECK(strcmp(rack_slot(2)->name, "HAT03.WAV") == 0,
          "slot 3 carries the third picked file");
    for (int i = 0; i < 8; i++) ui_sample_rack_encoder(&c, 1);
    CHECK(ui_sample_rack_cursor() == 5,
          "the turn clamps at the [CLR] end (3 slots: 6 items)");
    ui_sample_rack_button(&c, UI_BTN_A, true);
    CHECK(ui_sample_rack_cursor() == 4, "A steps back a cartridge");
    ui_sample_rack_button(&c, UI_BTN_B, true);
    CHECK(ui_sample_rack_cursor() == 5, "B steps forward");
    ui_sample_rack_encoder(&c, -2);
    render(&c, "rack_3_loaded");
}

static void test_menu_actions(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    CHECK(rack_add("KICK01.WAV") == 0, "API appends slot 0");
    CHECK(rack_add("SNARE02.WAV") == 1, "API appends slot 1");
    CHECK(rack_add("HAT03.WAV") == 2, "API appends slot 2");
    settle(&c);
    CHECK(rack_count() == 3 && strcmp(rack_slot(1)->name, "SNARE02.WAV") == 0,
          "the API rack holds the three tapes in order");

    CHECK(ui_sample_rack_cursor() == 1, "the cursor rests on slot 01");
    ui_sample_rack_button(&c, UI_BTN_ENC, true);
    CHECK(ui_sample_rack_mode() == UI_RACK_MENU,
          "pushing a loaded cartridge opens the action menu");
    render(&c, "menu_open");

    /* Row 2 (UNLOAD + SHIFT LEFT): the API compacts and remaps refs. */
    p->track[0].param_count = (uint8_t)SMP_PARAM_COUNT;
    p->track[0].param[SMP_PARAM_SAMPLE] = 2.0f;         /* track -> slot 3 */
    ui_sample_rack_button(&c, UI_BTN_B, true);
    ui_sample_rack_button(&c, UI_BTN_B, true);
    ui_sample_rack_button(&c, UI_BTN_ENC, true);
    CHECK(rack_count() == 2 && strcmp(rack_slot(0)->name, "SNARE02.WAV") == 0,
          "unload compacts the survivors left through the API");
    CHECK(p->track[0].param[SMP_PARAM_SAMPLE] == 1.0f,
          "the API remaps the track's sample reference");
    CHECK(ui_sample_rack_mode() == UI_RACK_RACK,
          "unload returns to the rack");
    CHECK(strstr(ui_sample_rack_status(), "COMPACTED") != NULL,
          "the status reports the compaction");

    /* Row 1 (CONVERT TO ECO 9.5K): the API's per-slot ECO frees the pool. */
    {
        uint32_t full_bytes = rack_slot(0)->bytes;

        ui_sample_rack_button(&c, UI_BTN_ENC, true);    /* menu on slot 0 */
        ui_sample_rack_button(&c, UI_BTN_B, true);      /* sel 1 */
        ui_sample_rack_button(&c, UI_BTN_ENC, true);
            CHECK(rack_slot(0)->eco == 1, "the slot is now ECO in the API");
        CHECK(rack_slot(0)->bytes < full_bytes,
              "ECO frees the full-rate pool block");
        CHECK(strstr(ui_sample_rack_status(), "ECO") != NULL,
              "the status reports the conversion");
    }

    /* Row 0 (REPLACE FROM SD): the API swaps the file in place. */
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* menu again */
    CHECK(ui_sample_rack_mode() == UI_RACK_MENU, "the menu reopens");
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* sel 0: replace */
    CHECK(ui_sample_rack_mode() == UI_RACK_PICKER, "replace opens the picker");
    ui_sample_rack_button(&c, UI_BTN_B, true);
    ui_sample_rack_button(&c, UI_BTN_B, true);
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* sel 3: KICK01 */
    CHECK(ui_sample_rack_mode() == UI_RACK_BUSY, "the swap runs");
    settle(&c);
    CHECK(ui_sample_rack_mode() == UI_RACK_RACK, "the rack returns");
    CHECK(strcmp(rack_slot(0)->name, "KICK01.WAV") == 0,
          "slot 1 now holds the picked file (replace in place)");
    CHECK(strstr(ui_sample_rack_status(), "REPLACED") != NULL,
          "the status reports the swap");
}

static void test_clr_confirm(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    /* Empty rack: [DIR] [+] [CLR]; CLR is item 2. */
    ui_sample_rack_encoder(&c, 2);
    ui_sample_rack_button(&c, UI_BTN_ENC, true);
    CHECK(ui_sample_rack_mode() == UI_RACK_RACK &&
          strstr(ui_sample_rack_status(), "EMPTY") != NULL,
          "an empty rack refuses the eject confirm");
    CHECK(rack_count() == 0, "nothing was cleared");
    render(&c, "rack_empty");

    CHECK(rack_add("KICK01.WAV") == 0, "API appends slot 0");
    CHECK(rack_add("SNARE02.WAV") == 1, "API appends slot 1");
    CHECK(rack_add("HAT03.WAV") == 2, "API appends slot 2");
    settle(&c);
    for (int i = 0; i < 8; i++) ui_sample_rack_encoder(&c, 1);
    ui_sample_rack_button(&c, UI_BTN_ENC, true);
    CHECK(ui_sample_rack_mode() == UI_RACK_CONFIRM,
          "[CLR] asks before ejecting everything");
    ui_sample_rack_button(&c, UI_BTN_B, true);          /* sel 1: CANCEL */
    ui_sample_rack_button(&c, UI_BTN_ENC, true);
    CHECK(ui_sample_rack_mode() == UI_RACK_RACK && rack_count() == 3,
          "CANCEL returns without clearing");
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* confirm again */
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* sel 0: EJECT */
    CHECK(rack_count() == 0 && rack_bytes_used() == 0,
          "confirming ejects every cartridge through rack_clear");
    CHECK(ui_sample_rack_cursor() == 1,
          "the rack lands back on the [+] cassette");
}

static void test_picker(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* cursor 1: [+] */
    CHECK(ui_sample_rack_mode() == UI_RACK_PICKER,
          "[+] opens the SD:/Samples picker");
    render(&c, "picker_root");

    /* Root list: BACK, LOOPS/, KITS/, then the three root .wavs. */
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* open LOOPS/ */
    render(&c, "picker_folder");
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* row 1: BREAK1 */
    CHECK(ui_sample_rack_mode() == UI_RACK_BUSY, "the pick starts a load");
    settle(&c);
    CHECK(rack_count() == 1 &&
          strcmp(rack_slot(0)->name, "BREAK1.WAV") == 0,
          "the folder file landed in slot 1 through the API");
    CHECK(ui_sample_rack_cursor() == 2,
          "the cursor sits on the fresh [+] beside the new tape");

    /* The DIR tile: the folder picker loads every .wav inside. */
    ui_sample_rack_encoder(&c, -2);                     /* cursor 0: [DIR] */
    ui_sample_rack_button(&c, UI_BTN_ENC, true);
    CHECK(ui_sample_rack_mode() == UI_RACK_PICKER, "the folder picker opens");
    CHECK(strcmp(be_folder_name(NULL, 0), "LOOPS") == 0,
          "the folder list comes from SD:/Samples");
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* sel 1: LOOPS */
    CHECK(ui_sample_rack_mode() == UI_RACK_BUSY, "the batch runs");
    settle(&c);
    CHECK(rack_count() == 3, "both LOOPS tapes loaded sequentially");
    CHECK(strcmp(rack_slot(1)->name, "BREAK1.WAV") == 0 &&
          strcmp(rack_slot(2)->name, "BREAK2.WAV") == 0,
          "the batch keeps folder order");
    CHECK(ui_sample_rack_mode() == UI_RACK_RACK, "the rack returns");
    CHECK(ui_sample_rack_cursor() == 4,
          "the cursor sits on the fresh [+] after the batch");
}

static void test_scroll_12(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    /* Twelve cartridges through the API: root files and both folders. */
    for (int i = 0; i < 3; i++) {
        char nm[16];

        snprintf(nm, sizeof nm, "%s", s_files[i].name);
        CHECK(rack_add(nm) == i, "API appends a root file");
    }
    settle(&c);
    for (int i = 0; i < 2; i++) {
        char nm[24];

        snprintf(nm, sizeof nm, "LOOPS/%s", s_files[3 + i].name);
        (void)rack_add(nm);
        settle(&c);
    }
    /* Fill the rest by re-adding files to reach 12 slots. */
    while (rack_count() < 12) {
        char nm[16];

        snprintf(nm, sizeof nm, "%s", s_files[rack_count() % 3].name);
        if (rack_add(nm) < 0) break;
        settle(&c);
    }
    CHECK(rack_count() == 12, "twelve cartridges in the rack");
    c.page = 1;
    for (int i = 0; i < 20; i++) ui_sample_rack_encoder(&c, 1);
    CHECK(ui_sample_rack_cursor() == 14, "the cursor reaches [CLR]");
    render(&c, "rack_12_loaded_scrolled");
    for (int i = 0; i < 7; i++) ui_sample_rack_encoder(&c, -1);
    render(&c, "rack_12_loaded_mid");
}

static void test_meter_levels(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;
    static const int pct[] = { 10, 50, 95 };
    char name[32];

    fresh(&c, p, pl);
    (void)p;
    (void)pl;
    ui_sample_rack_set_backend(&s_stub, NULL);
    for (unsigned i = 0; i < sizeof pct / sizeof pct[0]; i++) {
        int want_r = UI_RACK_SPOOL_HUB + 1 +
                     (int)lroundf((float)pct[i] * 0.01f *
                                  (UI_RACK_SPOOL_MAX_R -
                                   UI_RACK_SPOOL_HUB - 1));
        int got_r = -1;

        s_stub_used = (12u * 1024u * 1024u) * (uint32_t)pct[i] / 100u;
        snprintf(name, sizeof name, "meter_%d", pct[i]);
        build(&c);
        audit_frame();
        {
            uint8_t fb[UI_FB_H][UI_FB_W][3];

            ui_backend_soft_render(&s_dl, fb);
            write_ppm("build/smp_rack_shots", name, fb);
        }
        for (int q = 1; q < content_end(); q++) {
            const gfx_cmd_t *cmd = &s_dl.commands[q];

            if (cmd->type == GFX_CMD_STRIP && cmd->data.strip.count == 2 &&
                cmd->data.strip.xy[0] == UI_RACK_SPOOL_LX &&
                cmd->data.strip.xy[1] == UI_RACK_SPOOL_CY) {
                got_r = cmd->data.strip.width_16th / 32;
                break;
            }
        }
        CHECK(got_r == want_r,
              "the left spool grows with the pool (10/50/95%)");
    }
    ui_sample_rack_set_backend(&s_api, NULL);
}

static int dl_has_text(const char *needle)
{
    int end = content_end();

    for (int i = 1; i < end; i++) {
        const gfx_cmd_t *cmd = &s_dl.commands[i];

        if ((cmd->type == GFX_CMD_TEXT || cmd->type == GFX_CMD_TEXT_HANDLE) &&
            strcmp(cmd->data.text.text, needle) == 0)
            return 1;
    }
    return 0;
}

static void test_meter_text(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    build(&c);
    audit_frame();
    CHECK(dl_has_text("TAPE 0.00/12.00 MB"),
          "empty rack meter reports 0.00/12.00 MB");

    ui_sample_rack_set_backend(&s_stub, NULL);
    s_stub_used = 3u * 1024u * 1024u;
    build(&c);
    audit_frame();
    CHECK(dl_has_text("TAPE 3.00/12.00 MB"),
          "quarter-full meter reports exact 3.00/12.00 MB");

    s_stub_used = 12u * 1024u * 1024u;
    build(&c);
    audit_frame();
    CHECK(dl_has_text("TAPE 12.00/12.00 MB"),
          "full meter reports exact 12.00/12.00 MB without overlap");

    ui_sample_rack_set_backend(&s_api, NULL);
}

static void test_busy_view(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* [+] -> picker */
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* sel 1: LOOPS/ */
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* row 1: BREAK1 */
    CHECK(ui_sample_rack_mode() == UI_RACK_BUSY, "the load owns the page");
    render(&c, "busy_loading");
    ui_sample_rack_button(&c, UI_BTN_ENC, true);
    CHECK(ui_sample_rack_mode() == UI_RACK_BUSY, "pushes are ignored");
    settle(&c);
    CHECK(ui_sample_rack_mode() == UI_RACK_RACK, "the rack returns");
}

static void test_poll_without_draw(proj_project_t *p, play_t *pl)
{
    ui_ctx_t c;

    fresh(&c, p, pl);
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* [+] -> picker */
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* sel 1: LOOPS/ */
    ui_sample_rack_button(&c, UI_BTN_ENC, true);        /* row 1: BREAK1 */
    CHECK(ui_sample_rack_mode() == UI_RACK_BUSY, "load enters BUSY");
    for (int i = 0; i < 5000; i++) {
        rack_poll();
        if (rack_status() != RACK_LOADING) break;
    }
    CHECK(rack_status() != RACK_LOADING, "loader finished");
    /* Without calling ui_sample_rack_draw(), polling must exit BUSY. */
    ui_sample_rack_poll();
    CHECK(ui_sample_rack_mode() == UI_RACK_RACK,
          "poll exits BUSY without draw");
    CHECK(rack_count() == 1, "loaded slot present");
}

int main(void)
{
    proj_project_t *p = proj_get();
    play_t pl;

    (void)mkdir("build/smp_rack_shots", 0755);
    test_plumbing(p, &pl);
    test_selection_and_lift(p, &pl);
    test_menu_actions(p, &pl);
    test_clr_confirm(p, &pl);
    test_picker(p, &pl);
    test_scroll_12(p, &pl);
    test_meter_levels(p, &pl);
    test_meter_text(p, &pl);
    test_busy_view(p, &pl);
    test_poll_without_draw(p, &pl);

    printf("test_ui_sample_rack: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
