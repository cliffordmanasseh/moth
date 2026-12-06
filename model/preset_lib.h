#ifndef MODEL_PRESET_LIB_H
#define MODEL_PRESET_LIB_H

/* Global SD-backed preset library for synth engines (WAVETABLE, FM, DRUM).
 *
 * 128 slots per engine (slots 0..63 = Factory, 64..127 = User), cached in
 * SDRAM_APP on the board so live browsing/auditioning never hits SD I/O.
 * Persisted as three packed bank files on SD:
 *   PRESETS/WT.BNK
 *   PRESETS/FM.BNK
 *   PRESETS/DRUM.BNK
 *
 * Plain C11, no libplay dependency; host tests supply a fake FS vtable.
 */

#include <stdint.h>
#include <stddef.h>

#include "engine/engine.h"
#include "engine/dsp_filter.h"
#include "fx/fx_params.h"
#include "seq/mod/mod.h"
#include "model/project.h"

#define PRESET_LIB_ENGINES    3
#define PRESET_LIB_FACTORY    64
#define PRESET_LIB_USER       64
#define PRESET_LIB_SLOTS      (PRESET_LIB_FACTORY + PRESET_LIB_USER)
#define PRESET_LIB_NAME_MAX   16

#define PRESET_FLAG_FACTORY   0x01u

enum {
    PRESET_BANK_WT = 0,
    PRESET_BANK_FM = 1,
    PRESET_BANK_DRUM = 2
};

typedef struct {
    uint8_t used;
    uint8_t engine;
    uint8_t flags;
    uint8_t subtype;                    /* drum model 0..7 for DRUM */
    uint16_t param_count;
    uint16_t reserved;
    char name[PRESET_LIB_NAME_MAX];
    float param[ENGINE_MAX_PARAMS];
    uint8_t env_ext[PROJ_ENV_BYTES];
    float filter[DSP_FILTER_PARAMS];
    mod_track_preset_t mod;
    uint8_t ins_type;
    uint8_t ins_bypass;
    uint8_t ins_pad[2];
    float ins_p[FX_INS_PARAM_MAX];
    uint8_t pad_tail[32];
} preset_record_t;

_Static_assert(sizeof(preset_record_t) == 640, "preset_record_t is 640 bytes");

typedef struct {
    void *user;
    int (*read_file)(void *user, const char *path, void *buf, uint32_t cap,
                     uint32_t *got);
    int (*write_file)(void *user, const char *path, const void *buf,
                      uint32_t len);
} preset_lib_fs_t;

void preset_lib_set_fs(const preset_lib_fs_t *fs);
void preset_lib_reset(void);

/* Map an engine_type_find() id to PRESET_BANK_* or -1 if unsupported. */
int preset_lib_bank_for_engine(int engine_id);
int preset_lib_engine_for_bank(int bank);
const char *preset_lib_bank_path(int bank);

int preset_lib_load_bank(int bank);
void preset_lib_load_all(void);
int preset_lib_save_bank(int bank);

const preset_record_t *preset_lib_get(int bank, int slot);
int preset_lib_slot_used(int bank, int slot);
int preset_lib_store_factory(int bank, int slot, const preset_record_t *rec);
int preset_lib_store_user(int bank, int slot, const preset_record_t *rec);
int preset_lib_clear_user(int bank, int slot);
int preset_lib_first_free_user(int bank);

/* Build a clean INIT preset for `engine_id` (WAVETABLE, FM, or DRUMS). */
void preset_lib_make_init(int engine_id, preset_record_t *out);

#endif /* MODEL_PRESET_LIB_H */
