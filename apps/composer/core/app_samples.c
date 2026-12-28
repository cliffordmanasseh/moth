/* Sample library plumbing for the composer app.
 *
 * Board FS adapter, boot-time restore service, and TAPE RACK board
 * backend.  Moved verbatim out of main.c.
 */

#include "composer_internal.h"

/* --------------------------------------------------------- sample library --- */
/* Board FS adapter for model/sample_lib.c.  fat32_list enumerates
 * SAMPLES; files are read in 8 KiB chunks by the main loop. */
static fat32_file_t g_sample_file
    __attribute__((section(".sdram_bss"), aligned(8)));
/* Cold: only touched when the browser opens a file; SDRAM keeps the
 * small SRAM stack headroom intact. */
static char g_sample_path[64] UI_SDRAM;
volatile uint8_t g_sample_restore_pending;
static int g_sample_restore_track = PROJ_TRACKS;

typedef struct {
    sample_lib_name_cb cb;
    void *user;
    int count;
} sample_scan_ctx_t;

static void sample_list_cb(void *ctx, const fat32_entry_t *e)
{
    sample_scan_ctx_t *sc = ctx;
    const char *name = (const char *)e->name;
    size_t n;

    if (e->attr & 0x10u) return;
    n = strlen(name);
    if (n < 5 || name[n - 4] != '.') return;
    if (((name[n - 3] | 32) != 'w') || ((name[n - 2] | 32) != 'a') ||
        ((name[n - 1] | 32) != 'v'))
        return;
    sc->cb(sc->user, name, e->size);
    sc->count++;
}

static int sample_board_scan(void *user, sample_lib_name_cb cb, void *cb_user)
{
    sample_scan_ctx_t sc = { cb, cb_user, 0 };

    (void)user;
    if (fat32_list(&g_fs, sample_lib_dir(), sample_list_cb, &sc) != 0) return -1;
    return sc.count;
}

static int sample_board_open(void *user, const char *name, uint32_t *size)
{
    (void)user;
    if (strchr(name, '/'))
        ui_snprintf(g_sample_path, sizeof g_sample_path, "SAMPLES/%s", name);
    else
        ui_snprintf(g_sample_path, sizeof g_sample_path, "%s/%s",
                    sample_lib_dir(), name);
    if (fat32_open_read(&g_fs, g_sample_path, &g_sample_file) != 0) return -1;
    *size = g_sample_file.size;
    return 0;
}

static int sample_board_read(void *user, void *buf, uint32_t len,
                             uint32_t *got)
{
    (void)user;
    return fat32_file_read(&g_sample_file, buf, len, got);
}

static void sample_board_close(void *user)
{
    (void)user;
    (void)fat32_file_close(&g_sample_file);
}

const sample_lib_fs_t g_sample_fs = {
    NULL, sample_board_scan, sample_board_open, sample_board_read,
    sample_board_close
};

UI_SIZE static void sample_audio_quiesce(void)
{
    uint32_t n;
    uint32_t t0;

    if (g_engine_hold) return;
    n = hal_audio_cb_count;
    t0 = hal_millis();
    g_engine_hold = 1;
    while (hal_audio_cb_count == n && (uint32_t)(hal_millis() - t0) < 30u)
        ;
}

UI_SIZE static void rack_cmd_param_sink(void *user, int track, int id,
                                        float value)
{
    (void)user;
    push_param(track, id, value);
}

static void sample_restore_begin(void)
{
    int was_hold = g_engine_hold;

    sample_audio_quiesce();
    sample_pool_reset();
    sample_lib_clear_slots();
    g_engine_hold = was_hold;
    g_sample_restore_track = 0;
}

UI_SIZE void sample_restore_service(void)
{
    if (g_sample_restore_pending) {
        if (sample_lib_status() == SAMPLE_LIB_LOADING) return;
        g_sample_restore_pending = 0;
        if (!rack_restore_pending()) sample_restore_begin();
    }
    /* A project with a TAPE RACK chunk reloads its slots in order; the old
     * per-track sample_name path stays as the fallback for files without
     * one. */
    if (rack_restore_pending()) {
        rack_restore_service();
        return;
    }
    if (sample_lib_status() == SAMPLE_LIB_LOADING) return;
    while (g_sample_restore_track < PROJ_TRACKS) {
        int t = g_sample_restore_track++;
        proj_track_t *tr = &proj_get()->track[t];
        int idx;

        if (!tr->sample_name[0]) continue;
        idx = sample_lib_find(tr->sample_name);
        if (idx < 0) {
            ui_snprintf(g_status, sizeof g_status, "MISSING %.12s",
                     tr->sample_name);
            continue;
        }
        if (sample_lib_load(idx, tr->sample_slot) == 0) {
            push_param(t, SMP_PARAM_SAMPLE, (float)tr->sample_slot);
            return;
        }
    }
}

/* ----------------------------------------------------- TAPE RACK backend ---
 * ui_sample_rack.c's board backend (the ui_sample.c browser pattern): the
 * whole rack data model is model/rack.h (slots, names, sizes, eco,
 * bytes, add/replace/folder/unload-compact/clear), and libplay FAT32 only
 * feeds the SD:/Samples picker listings.  Every load the page starts goes
 * through the rack API; the page never touches the sample pool.
 *
 * The picker lists one directory at a time through sample_lib's set_dir /
 * scan pair (the existing SD browsing infrastructure): the root SAMPLES
 * listing for the [+] files and the flat list, a folder listing for a
 * folder's .wavs.  The rack API's loader resolves a queued job by file
 * name against that listing and opens it relative to the same directory,
 * so a folder batch leaves sample_lib pointed at the folder until the
 * queue drains; u4_rack_service() then restores the flat root listing.
 */

#define RACK_FOLDERS     16

typedef struct {
    /* the picker caches */
    char folders[RACK_FOLDERS][13];
    int8_t folders_n;
    int8_t folders_ok;
    char list_dir[13];            /* "" = flat SAMPLES, else folder   */
    int8_t list_ok;
    uint8_t dir_held;             /* sample_lib is off the flat root  */
    uint8_t was_loading;
    /* the track re-point rule (the mockup's "the new tape becomes the
     * track's sample"): remember what the last job type was.          */
    uint8_t repoint;              /* 1 = append/replace from the page */
    int8_t replace_slot;
} rack_be_t;

static rack_be_t g_rack_be UI_SDRAM;

/* The folder list of SD:/Samples.  fat32_list has no capture context and
 * this walk only ever runs from the main loop, so one file-scope cursor is
 * enough. */
static struct {
    char (*names)[13];
    int cap;
    int n;
} s_folder_walk;

UI_SIZE static void rack_be_dir_cb(void *ctx, const fat32_entry_t *e)
{
    (void)ctx;
    if (!(e->attr & 0x10u)) return;
    if (e->name[0] == '.') return;    /* the . and .. self entries */
    if (s_folder_walk.n >= s_folder_walk.cap) return;
    ui_snprintf(s_folder_walk.names[s_folder_walk.n], 13, "%.12s",
                (const char *)e->name);
    s_folder_walk.n++;
}

UI_SIZE static void rack_be_dirs_scan(void)
{
    g_rack_be.folders_n = 0;
    g_rack_be.folders_ok = 0;
    if (!hal_sd_ready()) return;
    s_folder_walk.names = g_rack_be.folders;
    s_folder_walk.cap = RACK_FOLDERS;
    s_folder_walk.n = 0;
    if (fat32_list(&g_fs, "SAMPLES", rack_be_dir_cb, NULL) != 0) return;
    g_rack_be.folders_n = (int8_t)s_folder_walk.n;
    g_rack_be.folders_ok = 1;
}

/* Point sample_lib's listing at `folder` ("" = the flat SAMPLES scan) when
 * it is not already there.  The picker and every queued rack load resolve
 * their file names against this listing. */
UI_SIZE static int rack_list_use(const char *folder)
{
    if (g_rack_be.list_ok && strcmp(g_rack_be.list_dir, folder) == 0) {
        if (folder[0]) g_rack_be.dir_held = 1;
        return 0;
    }
    if (folder[0]) {
        char dir[32];

        ui_snprintf(dir, sizeof dir, "SAMPLES/%.12s", folder);
        sample_lib_set_dir(dir);
    } else {
        sample_lib_set_dir("SAMPLES");
    }
    if (sample_lib_scan() < 0) {
        g_rack_be.list_ok = 0;
        return -1;
    }
    ui_snprintf(g_rack_be.list_dir, sizeof g_rack_be.list_dir, "%.12s",
                folder);
    g_rack_be.list_ok = 1;
    g_rack_be.dir_held = folder[0] ? 1 : 0;
    return 0;
}

/* Restore the flat root listing once a load queue has drained, so every
 * other screen (and the flat [+] picker) sees SAMPLES again. */
UI_SIZE static void rack_list_release(void)
{
    if (!g_rack_be.dir_held) return;
    sample_lib_set_dir("SAMPLES");
    (void)sample_lib_scan();
    g_rack_be.list_dir[0] = 0;
    g_rack_be.list_ok = 1;
    g_rack_be.dir_held = 0;
}

/* Point the current sample-engine track at a pool slot (the mockup's "the
 * new tape becomes the sample" rule).  UI -> audio only through the ring. */
UI_SIZE static void rack_track_use_slot(int slot)
{
    proj_project_t *p = proj_get();
    proj_track_t *tr;
    int t = g_track;

    if (!p || t < 0 || t >= PROJ_TRACKS) return;
    tr = &p->track[t];
    if (tr->engine != (uint8_t)engine_type_find("sample")) return;
    tr->param[SMP_PARAM_SAMPLE] = (float)slot;
    push_param(t, SMP_PARAM_SAMPLE, (float)slot);
    tr->sample_slot = (uint8_t)slot;
    proj_mark_dirty();
}

/* --------------------------------------------------------- read side --- */

UI_SIZE static int rack_be_slot_count(void *user)
{
    (void)user;
    return rack_count();
}

UI_SIZE static const char *rack_be_slot_name(void *user, int slot)
{
    const rack_slot_t *m;

    (void)user;
    m = rack_slot(slot);
    return (m && m->name[0]) ? m->name : NULL;
}

UI_SIZE static uint32_t rack_be_slot_bytes(void *user, int slot)
{
    const rack_slot_t *m;

    (void)user;
    m = rack_slot(slot);
    return m ? m->bytes : 0;
}

UI_SIZE static int rack_be_slot_eco(void *user, int slot)
{
    const rack_slot_t *m;

    (void)user;
    m = rack_slot(slot);
    return m ? (int)m->eco : 0;
}

UI_SIZE static uint32_t rack_be_bytes_used(void *user)
{
    (void)user;
    return rack_bytes_used();
}

UI_SIZE static uint32_t rack_be_bytes_total(void *user)
{
    (void)user;
    return rack_bytes_total();
}

UI_SIZE static int rack_be_folder_count(void *user)
{
    (void)user;
    if (!g_rack_be.folders_ok) rack_be_dirs_scan();
    return g_rack_be.folders_n;
}

UI_SIZE static const char *rack_be_folder_name(void *user, int folder)
{
    (void)user;
    if (folder < 0 || folder >= g_rack_be.folders_n) return NULL;
    return g_rack_be.folders[folder];
}

UI_SIZE static int rack_be_file_count(void *user, int folder)
{
    (void)user;
    if (folder >= 0) {
        if (!g_rack_be.folders_ok) rack_be_dirs_scan();
        if (folder >= g_rack_be.folders_n) return 0;
    }
    if (rack_list_use(folder >= 0 ? g_rack_be.folders[folder] : "") != 0)
        return 0;
    return sample_lib_count();
}

UI_SIZE static const char *rack_be_file_name(void *user, int folder,
                                             int index)
{
    (void)user;
    if (folder >= 0 && folder >= g_rack_be.folders_n) return NULL;
    if (rack_list_use(folder >= 0 ? g_rack_be.folders[folder] : "") != 0)
        return NULL;
    return sample_lib_name(index);
}

UI_SIZE static uint32_t rack_be_file_size(void *user, int folder,
                                          int index)
{
    (void)user;
    if (folder >= 0 && folder >= g_rack_be.folders_n) return 0;
    if (rack_list_use(folder >= 0 ? g_rack_be.folders[folder] : "") != 0)
        return 0;
    return sample_lib_size(index);
}

/* -------------------------------------------------------- write side --- */

/* A queued job's path: the root files are "NAME.WAV", a folder's files are
 * "FOLDER/NAME.WAV" (the rack model keeps the folder part, so the slot
 * metadata and a later ECO->FULL reload point at the same file). */
UI_SIZE static void rack_be_path(int folder, int index, char *out,
                                 size_t cap)
{
    const char *nm = sample_lib_name(index);

    out[0] = 0;
    if (!nm) return;
    if (folder >= 0 && folder < g_rack_be.folders_n)
        ui_snprintf(out, cap, "%.12s/%s", g_rack_be.folders[folder], nm);
    else
        ui_snprintf(out, cap, "%s", nm);
}

UI_SIZE static int rack_be_load_file(void *user, int folder, int index,
                                     int slot)
{
    char path[40];
    int rc;

    (void)user;
    if (rack_status() == RACK_LOADING) return -2;
    if (folder >= 0) {
        if (!g_rack_be.folders_ok) rack_be_dirs_scan();
        if (folder >= g_rack_be.folders_n) return -1;
    }
    if (rack_list_use(folder >= 0 ? g_rack_be.folders[folder] : "") != 0)
        return -1;
    rack_be_path(folder, index, path, sizeof path);
    if (!path[0]) return -1;
    rc = slot < 0 ? rack_add(path) : rack_replace(slot, path);
    /* rack_add returns the new slot id, rack_replace the slot; both >= 0 on
     * success, -1 on error. */
    if (rc < 0) return -1;
    g_rack_be.repoint = 1;
    g_rack_be.replace_slot = (int8_t)(slot < 0 ? -1 : slot);
    return 0;
}

UI_SIZE static int rack_be_load_folder(void *user, int folder, int first)
{
    int i, n, made = 0;

    (void)user;
    (void)first;
    if (rack_status() == RACK_LOADING) return -2;
    if (folder < 0) return -1;
    if (!g_rack_be.folders_ok) rack_be_dirs_scan();
    if (folder >= g_rack_be.folders_n) return -1;
    if (rack_list_use(g_rack_be.folders[folder]) != 0) return -1;
    n = sample_lib_count();
    for (i = 0; i < n; i++) {
        const char *nm = sample_lib_name(i);
        char path[40];

        if (!nm) continue;
        if (rack_count() + made >= RACK_MAX_SLOTS) break;
        ui_snprintf(path, sizeof path, "%.12s/%s", g_rack_be.folders[folder],
                    nm);
        if (rack_add(path) >= 0) made++;
    }
    if (made == 0) return -1;
    g_rack_be.repoint = 1;
    g_rack_be.replace_slot = -1;
    return 0;
}

UI_SIZE static int rack_be_toggle_eco(void *user, int slot)
{
    const rack_slot_t *m;

    (void)user;
    m = rack_slot(slot);
    if (!m) return -1;
    if (!m->eco) {
        int was_hold = g_engine_hold;
        int rc;

        sample_audio_quiesce();
        rc = rack_set_eco(slot, 1);
        g_engine_hold = was_hold;
        if (rc != 0) return -1;
        return 1;
    }
    /* Back to full rate: the model reloads the file from its source path,
     * so point sample_lib's listing at the file's own directory first. */
    {
        const char *p = m->path;
        const char *slash;
        char folder[13];

        folder[0] = 0;
        if (strncmp(p, "SAMPLES/", 8) == 0) p += 8;
        slash = strrchr(p, '/');
        if (slash && slash > p) {
            size_t len = (size_t)(slash - p);

            if (len > 12) len = 12;
            memcpy(folder, p, len);
            folder[len] = 0;
        }
        (void)rack_list_use(folder);
    }
    if (rack_set_eco(slot, 0) < 0) return -1;
    g_rack_be.repoint = 0;
    return 0;
}

UI_SIZE static int rack_be_unload_compact(void *user, int slot)
{
    int was_hold;
    int rc;

    (void)user;
    if (rack_status() == RACK_LOADING) return -2;
    was_hold = g_engine_hold;
    sample_audio_quiesce();
    rc = rack_unload(slot);
    g_engine_hold = was_hold;
    if (rc != 0) return -1;
    g_rack_be.repoint = 0;
    return 0;
}

UI_SIZE static int rack_be_clear(void *user)
{
    int was_hold;

    (void)user;
    if (rack_status() == RACK_LOADING) return -2;
    was_hold = g_engine_hold;
    sample_audio_quiesce();
    rack_clear();
    g_engine_hold = was_hold;
    g_rack_be.repoint = 0;
    return 0;
}

UI_SIZE static int rack_be_busy(void *user)
{
    (void)user;
    return rack_status() == RACK_LOADING ? 1 : 0;
}

UI_SIZE static int rack_be_progress(void *user)
{
    (void)user;
    return -1;                 /* the rack model does not publish one */
}

/* One step of the rack's cooperative loader; the main loop calls this via
 * u4_rack_service().  When a queue drains, the picker listing returns to
 * the flat SAMPLES root and an append/replace re-points the track. */
UI_SIZE static void rack_be_poll(void *user)
{
    int loading;
    int was = g_rack_be.was_loading;

    (void)user;
    rack_poll();
    loading = rack_status() == RACK_LOADING;
    g_rack_be.was_loading = (uint8_t)loading;
    if (was && !loading) {
        rack_list_release();
        if (g_rack_be.repoint) {
            int slot = g_rack_be.replace_slot >= 0 ? g_rack_be.replace_slot
                                                   : rack_count() - 1;

            if (slot >= 0) rack_track_use_slot(slot);
            g_rack_be.repoint = 0;
            g_rack_be.replace_slot = -1;
        }
        g_ui_sent_sig = 0;
        ui_sample_rack_poll();
    }
}

/* The main-loop entry point (sample_lib_poll is driven by rack_poll). */
UI_SIZE void u4_rack_service(void)
{
    rack_be_poll(NULL);
}

static const ui_sample_rack_backend_t s_rack_backend = {
    NULL,
    rack_be_slot_count,
    rack_be_slot_name,
    rack_be_slot_bytes,
    rack_be_slot_eco,
    rack_be_bytes_used,
    rack_be_bytes_total,
    rack_be_folder_count,
    rack_be_folder_name,
    rack_be_file_count,
    rack_be_file_name,
    rack_be_file_size,
    rack_be_load_file,
    rack_be_load_folder,
    rack_be_toggle_eco,
    rack_be_unload_compact,
    rack_be_clear,
    rack_be_busy,
    rack_be_progress,
    rack_be_poll
};

UI_SIZE void u4_rack_backend_install(void)
{
    memset(&g_rack_be, 0, sizeof g_rack_be);
    g_rack_be.replace_slot = -1;
    /* No rack_reset_meta() here: the boot project load has already filled
     * the rack metadata and its restore queue by the time the UI backend
     * is installed. */
    rack_set_param_sink(rack_cmd_param_sink, NULL);
    ui_sample_rack_set_backend(&s_rack_backend, NULL);
}
