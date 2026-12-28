#include "model/sample_lib.h"

#include <string.h>

#include "engine/engines/sample.h"

#if defined(__arm__)
#define SAMPLE_LIB_SECTION __attribute__((section(".project_bss"), aligned(16)))
#else
#define SAMPLE_LIB_SECTION
#endif

typedef struct {
    const sample_lib_fs_t *fs;
    char name[SAMPLE_LIB_MAX][SAMPLE_LIB_NAME];
    uint32_t size[SAMPLE_LIB_MAX];
    int16_t slot_index[SAMPLE_LIB_MAX];   /* loaded file index, -1 = none */
    uint16_t count;
    int8_t status;
    uint8_t init;
    uint8_t pad;
    int index;
    int slot;
    uint32_t file_size;
    uint32_t got;
    char dir[SAMPLE_LIB_DIR];
} sample_lib_state_t;

static sample_lib_state_t s SAMPLE_LIB_SECTION;
static uint8_t s_stage[SAMPLE_LIB_STAGE] SAMPLE_LIB_SECTION;

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void ensure_init(void)
{
    int i;

    if (s.init) return;
    memset(&s, 0, sizeof s);
    for (i = 0; i < SAMPLE_LIB_MAX; i++) s.slot_index[i] = -1;
    s.status = SAMPLE_LIB_IDLE;
    memset(s.dir, 0, sizeof s.dir);
    memcpy(s.dir, "SAMPLES", 8);
    s.init = 1;
}

void sample_lib_set_dir(const char *dir)
{
    ensure_init();
    memset(s.dir, 0, sizeof s.dir);
    if (!dir || !dir[0]) {
        memcpy(s.dir, "SAMPLES", 8);
        return;
    }
    strncpy(s.dir, dir, sizeof s.dir - 1u);
}

const char *sample_lib_dir(void)
{
    ensure_init();
    return s.dir[0] ? s.dir : "SAMPLES";
}

void sample_lib_set_fs(const sample_lib_fs_t *fs)
{
    ensure_init();
    s.fs = fs;
}

void sample_lib_reset(void)
{
    int i;

    if (s.status == SAMPLE_LIB_LOADING && s.fs && s.fs->close)
        s.fs->close(s.fs->user);
    memset(&s.name, 0, sizeof s.name);
    memset(&s.size, 0, sizeof s.size);
    for (i = 0; i < SAMPLE_LIB_MAX; i++) s.slot_index[i] = -1;
    s.count = 0;
    s.status = SAMPLE_LIB_IDLE;
    s.index = -1;
    s.slot = -1;
    s.file_size = 0;
    s.got = 0;
    s.init = 1;
}

static int add_name(void *user, const char *name, uint32_t size)
{
    sample_lib_state_t *st = user;
    size_t n;

    if (!st || !name || !name[0]) return 0;
    if (st->count >= SAMPLE_LIB_MAX) return 0;
    n = strlen(name);
    if (n >= SAMPLE_LIB_NAME) n = SAMPLE_LIB_NAME - 1;
    memcpy(st->name[st->count], name, n);
    st->name[st->count][n] = '\0';
    st->size[st->count] = size;
    st->count++;
    return 0;
}

void sample_lib_clear_slots(void)
{
    int i;

    ensure_init();
    if (s.status == SAMPLE_LIB_LOADING && s.fs && s.fs->close)
        s.fs->close(s.fs->user);
    for (i = 0; i < SAMPLE_LIB_MAX; i++) s.slot_index[i] = -1;
    s.status = SAMPLE_LIB_IDLE;
    s.index = -1;
    s.slot = -1;
    s.file_size = 0;
    s.got = 0;
}

int sample_lib_scan(void)
{
    int i, n;

    ensure_init();
    if (!s.fs || !s.fs->scan) return -1;
    /* Only refresh the directory listing; do not abort an in-flight load or
     * wipe sample_pool occupancy (sample_lib_slot_sample reads the pool). */
    memset(&s.name, 0, sizeof s.name);
    memset(&s.size, 0, sizeof s.size);
    for (i = 0; i < SAMPLE_LIB_MAX; i++) s.slot_index[i] = -1;
    s.count = 0;
    n = s.fs->scan(s.fs->user, add_name, &s);
    if (n < 0) return -1;
    return (int)s.count;
}

int sample_lib_count(void)
{
    ensure_init();
    return (int)s.count;
}

const char *sample_lib_name(int index)
{
    ensure_init();
    if (index < 0 || index >= (int)s.count) return NULL;
    return s.name[index];
}

uint32_t sample_lib_size(int index)
{
    ensure_init();
    if (index < 0 || index >= (int)s.count) return 0;
    return s.size[index];
}

int sample_lib_find(const char *name)
{
    int i;

    ensure_init();
    if (!name) return -1;
    for (i = 0; i < (int)s.count; i++) {
        const char *a = s.name[i];
        const char *b = name;
        int same = 1;

        while (*a && *b) {
            char ca = *a, cb = *b;

            if (ca >= 'a' && ca <= 'z') ca = (char)(ca - 'a' + 'A');
            if (cb >= 'a' && cb <= 'z') cb = (char)(cb - 'a' + 'A');
            if (ca != cb) { same = 0; break; }
            a++;
            b++;
        }
        if (same && *a == '\0' && *b == '\0') return i;
    }
    return -1;
}

int sample_lib_load(int index, int slot)
{
    uint32_t size = 0;

    ensure_init();
    if (!s.fs || !s.fs->open || !s.fs->read || !s.fs->close) return -1;
    if (index < 0 || index >= (int)s.count) return -1;
    if (slot < 0 || slot >= SAMPLE_POOL_MAX_SAMPLES) return -1;
    if (s.status == SAMPLE_LIB_LOADING) return -2;

    if (s.fs->open(s.fs->user, s.name[index], &size) != 0) {
        s.status = SAMPLE_LIB_ERROR;
        return -1;
    }
    if (size == 0 || size > SAMPLE_LIB_STAGE) {
        s.fs->close(s.fs->user);
        s.status = SAMPLE_LIB_ERROR;
        return -1;
    }
    s.index = index;
    s.slot = slot;
    s.file_size = size;
    s.got = 0;
    s.status = SAMPLE_LIB_LOADING;
    return 0;
}

int sample_lib_load_name(const char *name, int slot)
{
    int index = sample_lib_find(name);

    if (index < 0) return -1;
    return sample_lib_load(index, slot);
}

/* Parse a WAV image in s_stage and install it.  Only native PCM16 at the
 * engine's 44100 Hz is accepted, and the data is used in place: the firmware
 * never converts word width or sample rate, so anything else is refused
 * rather than crunched on every block. */
static int wav_install(uint8_t *buf, uint32_t len, int slot)
{
    uint32_t pos = 12, data_off = 0, data_bytes = 0;
    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    int got_fmt = 0, got_data = 0;
    uint32_t bytes_per, total_samples, frames;
    const int16_t *pcm;

    if (!buf || len < 12) return -1;
    if (memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0)
        return -1;

    while (pos + 8 <= len) {
        uint32_t clen = le32(buf + pos + 4);
        uint32_t body = pos + 8;
        uint32_t next;

        if (memcmp(buf + pos, "fmt ", 4) == 0 && clen >= 16 &&
            body + 16 <= len) {
            format = le16(buf + body + 0);
            channels = le16(buf + body + 2);
            rate = le32(buf + body + 4);
            bits = le16(buf + body + 14);
            got_fmt = 1;
        } else if (memcmp(buf + pos, "data", 4) == 0) {
            data_off = body;
            data_bytes = clen;
            got_data = 1;
        }
        if (clen > len - body) break;
        next = body + ((clen + 1u) & ~1u);
        if (next <= pos || next > len) break;
        pos = next;
    }

    if (!got_fmt || !got_data) return -1;
    if (channels != 1 && channels != 2) return -1;
    if (data_off >= len) return -1;
    if (data_bytes > len - data_off) data_bytes = len - data_off;
    if (data_bytes == 0 || rate == 0) return -1;
    /* Only native files: the engine runs at 44100 Hz and never converts
     * sample rate.  A file at any other rate would play back through a
     * fractional phase increment (a worse interpolator path) for the whole
     * take, so refuse it at load and let the caller report it.  16-bit is
     * the engine's native word; wider formats would need a conversion pass
     * at load, which we do not do. */
    if (rate != 44100u || bits != 16 || format != 1) return -1;
    bytes_per = bits / 8u;   /* 2: the guard above pinned 16-bit PCM */
    total_samples = data_bytes / bytes_per;
    frames = total_samples / channels;
    if (frames == 0) return -1;

    /* The guard above already pinned format 1 / 16 bit / 44100 Hz, so the
     * data is used where it lies. */
    pcm = (const int16_t *)(buf + data_off);

    return sample_pool_add_at(slot, pcm, frames, (uint8_t)channels,
                              (float)rate, 60);
}

int sample_lib_status(void)
{
    ensure_init();
    return s.status;
}

int sample_lib_poll(void)
{
    uint32_t n, got = 0;

    ensure_init();
    if (s.status != SAMPLE_LIB_LOADING) {
        return s.status == SAMPLE_LIB_ERROR ? -1 : 0;
    }
    if (s.got < s.file_size) {
        n = s.file_size - s.got;
        if (n > SAMPLE_LIB_CHUNK) n = SAMPLE_LIB_CHUNK;
        if (s.fs->read(s.fs->user, s_stage + s.got, n, &got) != 0 ||
            got == 0) {
            s.fs->close(s.fs->user);
            s.status = SAMPLE_LIB_ERROR;
            return -1;
        }
        s.got += got;
        return 1;
    }

    if (wav_install(s_stage, s.got, s.slot) < 0) {
        s.fs->close(s.fs->user);
        s.status = SAMPLE_LIB_ERROR;
        return -1;
    }
    s.fs->close(s.fs->user);
    s.slot_index[s.slot] = (int16_t)s.index;
    s.status = SAMPLE_LIB_DONE;
    return 0;
}

int sample_lib_slot_sample(int slot)
{
    const sample_entry_t *e;

    ensure_init();
    if (slot < 0 || slot >= SAMPLE_POOL_MAX_SAMPLES) return -1;
    /* sample_pool_get() returns &s_silent_entry (in_use=1) for empty slots;
     * sample_pool_get_mut() returns NULL unless the real slot is occupied. */
    e = sample_pool_get_mut(slot);
    return e ? slot : -1;
}

void sample_lib_slot_removed(int slot)
{
    int i;

    ensure_init();
    if (slot < 0 || slot >= SAMPLE_POOL_MAX_SAMPLES) return;
    for (i = slot; i < SAMPLE_POOL_MAX_SAMPLES - 1; i++)
        s.slot_index[i] = s.slot_index[i + 1];
    s.slot_index[SAMPLE_POOL_MAX_SAMPLES - 1] = -1;
}

const char *sample_lib_slot_name(int slot)
{
    ensure_init();
    if (slot < 0 || slot >= SAMPLE_POOL_MAX_SAMPLES) return NULL;
    if (s.slot_index[slot] < 0 || s.slot_index[slot] >= (int)s.count)
        return NULL;
    return s.name[s.slot_index[slot]];
}
