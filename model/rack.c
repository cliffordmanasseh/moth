#include "model/rack.h"

#include <string.h>

#if defined(__arm__)
#pragma GCC optimize("Os")
#endif

#include "engine/engines/sample.h"
#include "model/project.h"
#include "model/sample_lib.h"

/* TAPE RACK: dense sequential slots on top of the sample pool.  The pool id
 * IS the rack slot, so the engine's `sample` parameter and the project's
 * per-note sample locks keep one number.  Everything here is control
 * context; the audio path never enters this file. */

#if defined(__arm__)
#define RACK_BSS __attribute__((section(".project_bss"), aligned(16)))
#else
#define RACK_BSS
#endif

typedef struct {
    char path[RACK_PATH_LEN];
    uint8_t replace;            /* 1 = replace, 0 = append               */
    uint8_t eco;
    uint8_t slot;
    uint8_t pad;
} rack_job_t;

static rack_slot_t s_slots[RACK_MAX_SLOTS] RACK_BSS;
static rack_job_t s_jobs[RACK_MAX_SLOTS] RACK_BSS;
static int s_count;
static int s_job_head;
static int s_job_tail;
static int s_busy;              /* one sample_lib load in flight          */
static int s_busy_slot;
static int s_busy_eco;
static uint8_t s_busy_replace;
static char s_busy_path[RACK_PATH_LEN];
static uint8_t s_busy_gen;
static uint8_t s_restore;
static uint8_t s_gen;       /* project load restore queue in flight   */
static engine_t *s_engine;
static rack_param_fn s_param_sink;
static void *s_param_user;

static void rack_base_name(const char *path, char *out, size_t cap)
{
    const char *base = path;
    const char *p;
    size_t n;

    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!path) return;
    for (p = path; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    n = strlen(base);
    if (n >= cap) n = cap - 1;
    memcpy(out, base, n);
    out[n] = '\0';
}

static void rack_make_path(const char *path, char *out, size_t cap)
{
    char name[RACK_NAME_LEN];

    if (!out || cap == 0) return;
    if (path && (strchr(path, '/') || strchr(path, '\\'))) {
        strncpy(out, path, cap - 1);
        out[cap - 1] = '\0';
        return;
    }
    rack_base_name(path, name, sizeof name);
    if (strlen(name) + 9 >= cap) name[cap - 10] = '\0';
    memcpy(out, "SAMPLES/", 8);
    memcpy(out + 8, name, strlen(name) + 1u);
}

static void rack_fill_meta(int slot, const char *path, int eco, int loaded)
{
    const char *base;
    const sample_entry_t *e;
    rack_slot_t *m = &s_slots[slot];

    memset(m, 0, sizeof *m);
    rack_make_path(path, m->path, sizeof m->path);
    base = m->path;
    for (const char *p = m->path; *p; p++)
        if (*p == '/') base = p + 1;
    strncpy(m->name, base, sizeof m->name - 1u);
    m->eco = (uint8_t)(eco ? 1 : 0);
    m->loaded = (uint8_t)(loaded ? 1 : 0);
    e = loaded ? sample_pool_get_mut(slot) : NULL;
    if (e && e->in_use) {
        m->frames = e->frames;
        m->channels = e->channels;
        m->slices = e->slice_count ? e->slice_count : 1;
        m->bytes = e->words * (uint32_t)sizeof(int16_t);
    }
}

int rack_count(void)
{
    return s_count;
}

const rack_slot_t *rack_slot(int slot)
{
    if (slot < 0 || slot >= s_count) return NULL;
    return &s_slots[slot];
}

uint32_t rack_bytes_used(void)
{
    return sample_pool_bytes_used();
}

uint32_t rack_bytes_total(void)
{
    return sample_pool_bytes_total();
}

int rack_status(void)
{
    if (s_busy || s_job_head != s_job_tail) return RACK_LOADING;
    return RACK_IDLE;
}

void rack_reset_meta(void)
{
    memset(s_slots, 0, sizeof s_slots);
    s_count = 0;
    s_job_head = s_job_tail = 0;
    s_restore = 0;
}

int rack_remap_id(int id, int removed)
{
    if (removed < 0) return id;
    if (id < 0) return id;
    if (id == removed) return 0;
    if (id > removed) return id - 1;
    return id;
}

static int rack_enqueue(const char *path, int replace, int slot, int eco)
{
    rack_job_t *j;

    if (!path || !path[0]) return -1;
    if (s_job_head == s_job_tail) s_job_head = s_job_tail = 0;
    if (s_job_tail >= RACK_MAX_SLOTS) return -1;
    j = &s_jobs[s_job_tail++];
    rack_make_path(path, j->path, sizeof j->path);
    j->replace = (uint8_t)(replace ? 1 : 0);
    j->eco = (uint8_t)(eco ? 1 : 0);
    j->slot = (uint8_t)slot;
    return slot;
}

int rack_add(const char *path)
{
    char name[RACK_NAME_LEN];

    if (!path) return -1;
    if (s_count + (s_job_tail - s_job_head) >= RACK_MAX_SLOTS) return -1;
    rack_base_name(path, name, sizeof name);
    if (sample_lib_status() != SAMPLE_LIB_LOADING &&
        sample_lib_find(name) < 0) {
        if (sample_lib_scan() < 0) return -1;
        if (sample_lib_find(name) < 0) return -1;
    }
    return rack_enqueue(path, 0, s_count + (s_job_tail - s_job_head), 0);
}

int rack_replace(int slot, const char *path)
{
    char name[RACK_NAME_LEN];

    if (!path || slot < 0 || slot >= s_count) return -1;
    rack_base_name(path, name, sizeof name);
    if (sample_lib_find(name) < 0) {
        (void)sample_lib_scan();
        if (sample_lib_find(name) < 0) return -1;
    }
    return rack_enqueue(path, 1, slot, 0);
}

/* Compact queued append slot indices down when an earlier append fails so
 * the dense rack never develops a hole. */
static void rack_shift_append_jobs(int failed_slot)
{
    int i;

    for (i = s_job_head; i < s_job_tail; i++) {
        if (!s_jobs[i].replace && (int)s_jobs[i].slot > failed_slot)
            s_jobs[i].slot--;
    }
}

static void rack_finish_job(void)
{
    int slot = s_busy_slot;

    if (s_busy_gen != s_gen) {
        s_busy = 0;
        return;
    }
    if (slot >= 0 && slot < RACK_MAX_SLOTS) {
        if (sample_lib_status() == SAMPLE_LIB_DONE &&
            sample_lib_slot_sample(slot) >= 0) {
            if (s_busy_eco) (void)sample_pool_set_eco(slot, 1);
            if (slot >= s_count) s_count = slot + 1;
            rack_fill_meta(slot, s_busy_path, s_busy_eco, 1);
        } else if (slot < s_count) {
            /* Missing/undecodable file: do not retry forever on boot. */
            s_slots[slot].loaded = 2;
        } else if (!s_busy_replace) {
            rack_shift_append_jobs(slot);
        }
    }
    s_busy = 0;
}

void rack_bind_engine(engine_t *e)
{
    s_engine = e;
}

void rack_set_param_sink(rack_param_fn fn, void *user)
{
    s_param_sink = fn;
    s_param_user = user;
}

void rack_poll(void)
{
    if (s_busy) {
        (void)sample_lib_poll();
        if (sample_lib_status() == SAMPLE_LIB_LOADING) return;
        rack_finish_job();
        return;
    }
    if (s_job_head == s_job_tail) {
        s_job_head = s_job_tail = 0;
        return;
    }
    {
        rack_job_t *j = &s_jobs[s_job_head];
        char name[RACK_NAME_LEN];
        int rc;

        rack_base_name(j->path, name, sizeof name);
        rc = sample_lib_load_name(name, j->slot);
        if (rc == -2) return;      /* busy: try again next poll */
        if (rc != 0) {
            int slot = j->slot;
            int rep = j->replace;

            s_job_head++;
            if (s_job_head == s_job_tail) s_job_head = s_job_tail = 0;
            if (rep && slot < s_count)
                s_slots[slot].loaded = 2;
            else if (!rep)
                rack_shift_append_jobs(slot);
            return;
        }
        s_busy = 1;
        s_busy_gen = s_gen;
        s_busy_slot = j->slot;
        s_busy_eco = j->eco;
        s_busy_replace = j->replace;
        strncpy(s_busy_path, j->path, sizeof s_busy_path - 1u);
        s_busy_path[sizeof s_busy_path - 1u] = '\0';
        s_job_head++;
        if (s_job_head == s_job_tail) s_job_head = s_job_tail = 0;
    }
}

int rack_unload(int slot)
{
    int i;

    if (slot < 0 || slot >= s_count) return -1;
    (void)proj_remap_sample_refs(slot);
    (void)sample_pool_remove(slot);
    sample_lib_slot_removed(slot);
    s_job_head = s_job_tail = 0;
    if (s_param_sink || s_engine) {
        proj_project_t *p = proj_get();
        int t;

        for (t = 0; p && t < PROJ_TRACKS; t++) {
            if (p->track[t].type == (uint8_t)engine_type_find("sample")) {
                float val = p->track[t].param[SMP_PARAM_SAMPLE];

                if (s_param_sink)
                    s_param_sink(s_param_user, t, SMP_PARAM_SAMPLE, val);
                else
                    engine_param(s_engine, t, SMP_PARAM_SAMPLE, val);
            }
        }
    }
    for (i = slot; i < s_count - 1; i++) s_slots[i] = s_slots[i + 1];
    memset(&s_slots[s_count - 1], 0, sizeof s_slots[0]);
    s_count--;
    return 0;
}

void rack_clear(void)
{
    s_gen++;
    s_busy = 0;
    sample_pool_reset();
    sample_lib_clear_slots();
    rack_reset_meta();
}

int rack_set_eco(int slot, int eco)
{
    const rack_slot_t *m;
    char path[RACK_PATH_LEN];

    if (slot < 0 || slot >= s_count) return -1;
    m = &s_slots[slot];
    if (eco) {
        if (sample_pool_set_eco(slot, 1) != 0) return -1;
        strncpy(path, m->path, sizeof path - 1);
        path[sizeof path - 1] = '\0';
        rack_fill_meta(slot, path, 1, 1);
        return 0;
    }
    if (!m->eco) return 0;
    strncpy(path, m->path, sizeof path - 1);
    path[sizeof path - 1] = '\0';
    /* Leave m->eco = 1 until the full-rate reload actually completes. */
    return rack_enqueue(path, 1, slot, 0);
}

int rack_restore_slot(int slot, const char *path, int eco)
{
    if (slot < 0 || slot >= RACK_MAX_SLOTS || !path) return -1;
    if (slot >= s_count) s_count = slot + 1;
    rack_fill_meta(slot, path, eco, 0);
    s_restore = 1;
    return 0;
}

int rack_restore_pending(void)
{
    return s_restore || s_busy || s_job_head != s_job_tail;
}

static void rack_prepare_dir_for_path(const char *path)
{
    const char *slash;
    char dir[SAMPLE_LIB_DIR];
    size_t dlen;

    if (!path) return;
    slash = strrchr(path, '/');
    if (slash && slash > path) {
        if (strncmp(path, "SAMPLES/", 8) == 0) {
            dlen = (size_t)(slash - path);
            if (dlen >= sizeof dir) dlen = sizeof dir - 1u;
            memcpy(dir, path, dlen);
            dir[dlen] = '\0';
        } else {
            size_t sub = (size_t)(slash - path);

            memcpy(dir, "SAMPLES/", 8);
            if (8u + sub >= sizeof dir) sub = sizeof dir - 9u;
            memcpy(dir + 8, path, sub);
            dir[8u + sub] = '\0';
        }
    } else {
        memcpy(dir, "SAMPLES", 8);
    }
    if (strcmp(sample_lib_dir(), dir) != 0 || sample_lib_count() == 0) {
        sample_lib_set_dir(dir);
        (void)sample_lib_scan();
    }
}

void rack_restore_service(void)
{
    int i;

    if (!s_restore) return;
    if (s_busy || s_job_head != s_job_tail) {
        rack_poll();
        return;
    }
    for (i = 0; i < s_count; i++) {
        if (!s_slots[i].loaded) {
            int eco = s_slots[i].eco;
            char name[RACK_NAME_LEN];

            rack_prepare_dir_for_path(s_slots[i].path);
            rack_base_name(s_slots[i].path, name, sizeof name);
            if (sample_lib_find(name) < 0 ||
                rack_enqueue(s_slots[i].path, 1, i, eco) < 0) {
                /* Missing file or queue error: mark failed so we advance
                 * instead of looping forever on this slot. */
                s_slots[i].loaded = 2;
                continue;
            }
            break;
        }
    }
    if (i == s_count) {
        s_restore = 0;
        if (strcmp(sample_lib_dir(), "SAMPLES") != 0) {
            sample_lib_set_dir("SAMPLES");
            (void)sample_lib_scan();
        }
        return;
    }
    rack_poll();
}
