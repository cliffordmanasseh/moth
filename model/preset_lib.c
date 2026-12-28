#include "model/preset_lib.h"

#include <string.h>

#if defined(__arm__)
#define PRESET_SDRAM __attribute__((section(".sdram_bss"), aligned(16)))
#else
#define PRESET_SDRAM
#endif

#define PRESET_BANK_MAGIC   0x4B4E424Du /* "MBNK" */
#define PRESET_BANK_VERSION 1u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t engine;
    uint16_t slots;
    uint16_t record_size;
    uint32_t reserved;
} preset_bank_hdr_t;

_Static_assert(sizeof(preset_bank_hdr_t) == 16, "preset_bank_hdr_t is 16 bytes");

typedef struct {
    preset_bank_hdr_t hdr;
    preset_record_t rec[PRESET_LIB_SLOTS];
} preset_bank_file_t;

static preset_record_t g_banks[PRESET_LIB_ENGINES][PRESET_LIB_SLOTS] PRESET_SDRAM;
static preset_bank_file_t g_io_buf PRESET_SDRAM;
static const preset_lib_fs_t *g_fs;
static uint8_t g_ready;
/* A bank may be written back only when its RAM copy is the card's content:
 * it loaded cleanly, or (factory generator) its factory slots were stored
 * here.  A bank whose load failed is zeroed, and saving it would replace the
 * card's 64 factory presets with empty slots. */
static uint8_t g_bank_valid[PRESET_LIB_ENGINES];
/* Deferred writes: banks with an unwritten request, and each bank's
 * PRESET_SAVE_* state. */
static uint8_t g_save_dirty;
static uint8_t g_save_state[PRESET_LIB_ENGINES];

static const char *const s_bank_paths[PRESET_LIB_ENGINES] = {
    "PRESET_W.BNK",
    "PRESET_F.BNK",
    "PRESET_D.BNK"
};

static const char *const s_bank_engines[PRESET_LIB_ENGINES] = {
    "wavetable",
    "fm",
    "drums2"
};

static void ensure_init(void)
{
    if (g_ready) return;
    memset(g_banks, 0, sizeof g_banks);
    memset(g_bank_valid, 0, sizeof g_bank_valid);
    g_ready = 1;
}

void preset_lib_set_fs(const preset_lib_fs_t *fs)
{
    ensure_init();
    g_fs = fs;
}

void preset_lib_reset(void)
{
    memset(g_banks, 0, sizeof g_banks);
    memset(g_bank_valid, 0, sizeof g_bank_valid);
    g_save_dirty = 0;
    memset(g_save_state, 0, sizeof g_save_state);
    g_ready = 1;
}

int preset_lib_bank_loaded(int bank)
{
    ensure_init();
    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return 0;
    return g_bank_valid[bank] != 0;
}

int preset_lib_bank_for_engine(int engine_id)
{
    const engine_vtable_t *vt = engine_type(engine_id);
    int b;

    if (!vt || !vt->name) return -1;
    for (b = 0; b < PRESET_LIB_ENGINES; b++) {
        if (strcmp(vt->name, s_bank_engines[b]) == 0) return b;
    }
    return -1;
}

int preset_lib_engine_for_bank(int bank)
{
    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return -1;
    return engine_type_find(s_bank_engines[bank]);
}

const char *preset_lib_bank_path(int bank)
{
    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return NULL;
    return s_bank_paths[bank];
}

static void sanitise_record(preset_record_t *r, int engine_id, int is_factory)
{
    int i;

    if (!r) return;
    if (!r->used) {
        memset(r, 0, sizeof *r);
        return;
    }
    r->engine = (uint8_t)engine_id;
    r->flags = is_factory ? (uint8_t)PRESET_FLAG_FACTORY : 0u;
    r->name[PRESET_LIB_NAME_MAX - 1] = '\0';
    for (i = 0; i < ENGINE_MAX_PARAMS; i++) {
        if (!(r->param[i] == r->param[i])) r->param[i] = 0.0f;
    }
    dsp_filter_clamp(r->filter);
    if (r->ins_type >= FX_INS_COUNT) r->ins_type = FX_INS_OFF;
    r->ins_bypass = r->ins_bypass ? 1u : 0u;
    for (i = 0; i < FX_INS_PARAM_MAX; i++) {
        if (!(r->ins_p[i] == r->ins_p[i])) r->ins_p[i] = 0.0f;
    }
}

int preset_lib_load_bank(int bank)
{
    uint32_t got = 0;
    int engine_id, i;

    ensure_init();
    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return -1;
    /* Until this load succeeds the RAM copy is not the card's bank (a
     * remount with another card, a read error): it must not be saved.  A
     * request for the old RAM copy is dropped with it.  (The caller makes
     * sure no deferred write of this bank is in flight: g_io_buf.) */
    g_bank_valid[bank] = 0;
    g_save_dirty &= (uint8_t)~(1u << bank);
    g_save_state[bank] = PRESET_SAVE_IDLE;
    if (!g_fs || !g_fs->read_file) return -1;
    engine_id = preset_lib_engine_for_bank(bank);
    if (engine_id < 0) return -1;

    memset(&g_io_buf, 0, sizeof g_io_buf);
    if (g_fs->read_file(g_fs->user, s_bank_paths[bank], &g_io_buf,
                        (uint32_t)sizeof g_io_buf, &got) != 0)
        return -1;
    if (got != (uint32_t)sizeof g_io_buf) return -1;
    if (g_io_buf.hdr.magic != PRESET_BANK_MAGIC ||
        g_io_buf.hdr.version != PRESET_BANK_VERSION ||
        g_io_buf.hdr.slots != PRESET_LIB_SLOTS ||
        g_io_buf.hdr.record_size != (uint16_t)sizeof(preset_record_t))
        return -1;

    for (i = 0; i < PRESET_LIB_SLOTS; i++) {
        g_banks[bank][i] = g_io_buf.rec[i];
        sanitise_record(&g_banks[bank][i], engine_id, i < PRESET_LIB_FACTORY);
    }
    g_bank_valid[bank] = 1;
    return 0;
}

void preset_lib_load_all(void)
{
    int b;

    for (b = 0; b < PRESET_LIB_ENGINES; b++)
        (void)preset_lib_load_bank(b);
}

/* Pack the bank into g_io_buf, the file image. */
static int pack_bank(int bank)
{
    int engine_id, i;

    ensure_init();
    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return -1;
    if (!g_bank_valid[bank]) return PRESET_LIB_ERR_NOT_LOADED;
    engine_id = preset_lib_engine_for_bank(bank);
    if (engine_id < 0) return -1;

    memset(&g_io_buf, 0, sizeof g_io_buf);
    g_io_buf.hdr.magic = PRESET_BANK_MAGIC;
    g_io_buf.hdr.version = PRESET_BANK_VERSION;
    g_io_buf.hdr.engine = (uint16_t)engine_id;
    g_io_buf.hdr.slots = PRESET_LIB_SLOTS;
    g_io_buf.hdr.record_size = (uint16_t)sizeof(preset_record_t);
    for (i = 0; i < PRESET_LIB_SLOTS; i++) {
        g_io_buf.rec[i] = g_banks[bank][i];
        sanitise_record(&g_io_buf.rec[i], engine_id, i < PRESET_LIB_FACTORY);
    }
    return 0;
}

int preset_lib_save_bank(int bank)
{
    int rc;

    ensure_init();
    if (bank >= 0 && bank < PRESET_LIB_ENGINES && !g_bank_valid[bank])
        return PRESET_LIB_ERR_NOT_LOADED;
    if (!g_fs || !g_fs->write_file) return -1;
    rc = pack_bank(bank);
    if (rc != 0) return rc;
    return g_fs->write_file(g_fs->user, s_bank_paths[bank], &g_io_buf,
                            (uint32_t)sizeof g_io_buf);
}

int preset_lib_request_save(int bank)
{
    ensure_init();
    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return -1;
    if (!g_bank_valid[bank]) return PRESET_LIB_ERR_NOT_LOADED;
    g_save_dirty |= (uint8_t)(1u << bank);
    g_save_state[bank] = PRESET_SAVE_PENDING;
    return 0;
}

int preset_lib_save_pending(void)
{
    int b;

    for (b = 0; b < PRESET_LIB_ENGINES; b++)
        if (g_save_dirty & (1u << b)) return b;
    return -1;
}

int preset_lib_save_snapshot(int bank, const void **buf, uint32_t *len)
{
    int rc;

    if (!buf || !len) return -1;
    rc = pack_bank(bank);
    if (rc != 0) return rc;
    /* Edits from here on are a new request (another write). */
    g_save_dirty &= (uint8_t)~(1u << bank);
    *buf = &g_io_buf;
    *len = (uint32_t)sizeof g_io_buf;
    return 0;
}

void preset_lib_save_finish(int bank, int rc)
{
    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return;
    if (rc != 0) {
        /* Not retried on its own (no endless card writes); the next
         * request writes the whole bank again. */
        g_save_dirty &= (uint8_t)~(1u << bank);
        g_save_state[bank] = PRESET_SAVE_ERR;
    } else {
        g_save_state[bank] = (g_save_dirty & (1u << bank))
                                 ? PRESET_SAVE_PENDING : PRESET_SAVE_DONE;
    }
}

int preset_lib_save_state(int bank)
{
    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return PRESET_SAVE_IDLE;
    return g_save_state[bank];
}

int preset_lib_save_service(void)
{
    const void *buf;
    uint32_t len;
    int bank = preset_lib_save_pending();
    int rc;

    if (bank < 0) return 0;
    rc = preset_lib_save_snapshot(bank, &buf, &len);
    if (rc == 0)
        rc = (g_fs && g_fs->write_file)
                 ? g_fs->write_file(g_fs->user, s_bank_paths[bank], buf, len)
                 : -1;
    preset_lib_save_finish(bank, rc);
    return 1;
}

const preset_record_t *preset_lib_get(int bank, int slot)
{
    ensure_init();
    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return NULL;
    if (slot < 0 || slot >= PRESET_LIB_SLOTS) return NULL;
    return &g_banks[bank][slot];
}

int preset_lib_slot_used(int bank, int slot)
{
    const preset_record_t *r = preset_lib_get(bank, slot);

    return r && r->used != 0;
}

static int store_slot(int bank, int slot, const preset_record_t *rec,
                      int is_factory)
{
    int engine_id;

    ensure_init();
    if (!rec || bank < 0 || bank >= PRESET_LIB_ENGINES) return -1;
    if (is_factory) {
        if (slot < 0 || slot >= PRESET_LIB_FACTORY) return -1;
    } else {
        if (slot < PRESET_LIB_FACTORY || slot >= PRESET_LIB_SLOTS) return -1;
    }
    engine_id = preset_lib_engine_for_bank(bank);
    if (engine_id < 0) return -1;

    g_banks[bank][slot] = *rec;
    g_banks[bank][slot].used = 1;
    sanitise_record(&g_banks[bank][slot], engine_id, is_factory);
    /* The factory generator builds a bank from scratch: what it stores is
     * the bank, so it may be saved. */
    if (is_factory) g_bank_valid[bank] = 1;
    return 0;
}

int preset_lib_store_factory(int bank, int slot, const preset_record_t *rec)
{
    return store_slot(bank, slot, rec, 1);
}

int preset_lib_store_user(int bank, int slot, const preset_record_t *rec)
{
    return store_slot(bank, slot, rec, 0);
}

int preset_lib_clear_user(int bank, int slot)
{
    ensure_init();
    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return -1;
    if (slot < PRESET_LIB_FACTORY || slot >= PRESET_LIB_SLOTS) return -1;
    memset(&g_banks[bank][slot], 0, sizeof g_banks[bank][slot]);
    return 0;
}

int preset_lib_first_free_user(int bank)
{
    int i;

    ensure_init();
    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return -1;
    for (i = PRESET_LIB_FACTORY; i < PRESET_LIB_SLOTS; i++) {
        if (!g_banks[bank][i].used) return i;
    }
    return -1;
}

void preset_lib_make_init(int engine_id, preset_record_t *out)
{
    const engine_vtable_t *vt = engine_type(engine_id);
    int i;

    if (!out) return;
    memset(out, 0, sizeof *out);
    out->used = 1;
    out->engine = (uint8_t)(engine_id >= 0 ? engine_id : 0);
    memcpy(out->name, "INIT", 5);
    if (vt) {
        out->param_count = vt->param_count;
        for (i = 0; i < (int)vt->param_count; i++) {
            const engine_param_info_t *pi = &vt->param_info[i];

            if (pi->id < ENGINE_MAX_PARAMS) {
                if (pi->unit && strcmp(pi->unit, "internal") == 0)
                    out->param[pi->id] = 0.0f;
                else
                    out->param[pi->id] = pi->def;
            }
        }
    }
    dsp_filter_defaults(out->filter);
    mod_track_preset_defaults(&out->mod);
    out->ins_type = FX_INS_OFF;
    out->ins_bypass = 0;
}
