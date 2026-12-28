#ifndef COMPOSER_UI_SOUND_INTERNAL_H
#define COMPOSER_UI_SOUND_INTERNAL_H

#include "ui_sound.h"

#include "ui_shift.h"
#include "ui_knobs.h"
#include "fm_xy.h"
#include "fm_random.h"
#include "wt_random.h"
#include "smp_random.h"
#include "model/rack.h"
#include "ui/ui_fmt.h"
#include "rt/fastmath.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "engine.h"
#include "param.h"
#include "mapping.h"
#include "seq.h"
#include "engine/engines/fm.h"
#include "engine/engines/wavetable.h"
#include "engine/env_ext.h"
#include "engine/engines/sample.h"
#include "engine/engines/drums2.h"
#include "engine/engines/drums2_models.h"
#include "engine/dsp_lut.h"
#include "engine/engine_ui.h"
#include "ui/bt/bt_common.h"
#include "model/sample_lib.h"
#include "model/preset_lib.h"
#include "ui_sample_rack.h"
#include "ui_textentry.h"

#define UI_SOUND_BANK_SECT ".project_bss.ui_sound"

#if defined(__arm__)
#define UI_SDRAM_STATE __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define UI_SDRAM_STATE
#endif

typedef proj_preset_t sound_slot_t;

_Static_assert(UI_SOUND_SLOTS == PROJ_PRESET_SLOTS,
               "UI bank slots match the project preset slots");

typedef struct {
    int slot[PROJ_TRACKS];
    uint8_t held_note[8][16];
    uint8_t held_track[8][16];
    int save_held;
    int save_used_pad;
    int store_slot;
    int name_track;
    int name_slot;
    uint8_t ready;
    void (*param_sink)(void *user, int track, int id, float value);
    void (*engine_sink)(void *user, int track, int type);
    void (*note_sink)(void *user, int track, int note, int vel, int on);
    void *sink_user;
    ui_sound_voice_fn voice_sink;
    void *voice_user;
    ui_sound_channel_sinks_t ch_sinks;
    uint8_t engine_chosen[PROJ_TRACKS];
    int8_t engine_sel_idx[PROJ_TRACKS];
    uint8_t preset_chosen[PROJ_TRACKS];
    int16_t preset_sel_idx[PROJ_TRACKS];
    int16_t preset_active_idx[PROJ_TRACKS];
    int8_t lib_save_bank;
    int16_t lib_save_slot;
    int choice_open;
    int choice_item;
    int choice_pending;
    int preset_open;
    int preset_sel;
    char msg[24];
    /* A preset bank write the page waits for (-1: none) and the message
     * it shows when the write lands. */
    int8_t save_wait_bank;
    char save_ok_msg[24];
    proj_preset_t undo_sound;
    int undo_valid;
    proj_preset_t clip_sound;
    int clip_valid;
    int clip_track;
    float xy_x[PROJ_TRACKS];
    float xy_base[PROJ_TRACKS][4];   /* levels when the macro started (BUG_HUNT 7) */
    uint8_t xy_active[PROJ_TRACKS];
    uint32_t rand_seed[PROJ_TRACKS];
    uint16_t rand_step[PROJ_TRACKS];
    fm_rand_patch_t rand_prev[PROJ_TRACKS];
    uint8_t env_tgt[PROJ_TRACKS];
} sound_state_t;

#define SND_ENGINE  (-3)
#define SND_VOICES  (-4)
#define SND_EMPTY   (-1)
#define SND_BLANK   (-5)
#define SND_XY      (-6)

enum {
    SEC_SOURCE, SEC_FILTER, SEC_AMP, SEC_FX, SEC_CORE, SEC_ENV, SEC_DYN,
    SEC_RACK, SEC_PLAY, SEC_LOOP, SEC_SHAPE, SEC_PRESETS, SEC_COUNT
};

#define PIN_CUTOFF   10
#define PIN_RES      11
#define PIN_ATTACK   12
#define PIN_RELEASE  13

#define SND_MAX_BANKS 6

typedef struct {
    uint8_t ready;
    uint8_t banks;
    uint8_t sec[SND_MAX_BANKS];
    int8_t cell[SND_MAX_BANKS][15];
} sound_board_t;

#define ENV_NONE 0
#define ENV_FM   1
#define ENV_WT   2
#define ENV_SMP  3

#define SG_X 14
#define SG_Y 32
#define SG_R 306
#define SG_B 134

extern sound_slot_t ui_sound_bank[PROJ_TRACKS][UI_SOUND_SLOTS];
extern sound_state_t ui_sound_s;
extern sound_board_t ui_sound_bd;

static inline int ui_sound_clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* ui_sound.c */
proj_track_t *ui_sound_track_of(const ui_ctx_t *c);
const engine_vtable_t *ui_sound_engine_of(const ui_ctx_t *c);
int ui_sound_engine_type_of(const ui_ctx_t *c);
int ui_sound_fm_id(void);
int ui_sound_wt_id(void);
int ui_sound_smp_id(void);
int ui_sound_drum_engine(int type);
int ui_sound_fm_env_bank(const ui_ctx_t *c, int bank);
int ui_sound_wt_env_bank(const ui_ctx_t *c, int bank);
int ui_sound_smp_play_bank(const ui_ctx_t *c, int bank);
int ui_sound_smp_loop_bank(const ui_ctx_t *c, int bank);
int ui_sound_smp_shape_bank(const ui_ctx_t *c, int bank);
void ui_sound_board_build(const ui_ctx_t *c);
int ui_sound_desc_for(const ui_ctx_t *c, int id, param_desc_t *out);
int ui_sound_discrete_param(const ui_ctx_t *c, int id, const param_desc_t *d);
void ui_sound_param_changed(ui_ctx_t *c, int id, float value);
int ui_sound_cell_param_raw(const ui_ctx_t *c, int cell);
int ui_sound_choice_count(const ui_ctx_t *c, int item);
void ui_sound_choice_label(const ui_ctx_t *c, int item, int idx,
                           char *out, size_t cap);

/* ui_sound_env.c */
extern const char *const ui_sound_wtenv_vel[WTENV_VEL_COUNT];
float ui_sound_fm_xy_shown(const ui_ctx_t *c);
void ui_sound_fm_xy_step(ui_ctx_t *c, int delta, int coarse);
void ui_sound_fm_xy_reset(ui_ctx_t *c);
void ui_sound_fm_param_edited(ui_ctx_t *c, int id);
int ui_sound_env_engine_of(const ui_ctx_t *c);
int ui_sound_env_target_count_of(int eng);
const char *ui_sound_env_target_name_of(int eng, int target);
int ui_sound_env_amp_param(int type, int target, int field);
int ui_sound_env_field_param(int type, int target, int field);
void ui_sound_env_field_range(int eng, int field, float *lo, float *hi);
int ui_sound_env_field_value(int field, float v, char *out, size_t cap);
float ui_sound_env_ext_get(const ui_ctx_t *c, int target, int field);
void ui_sound_env_ext_set(const ui_ctx_t *c, int target, int field, float v);
int ui_sound_env_cell_field(const ui_ctx_t *c, int id);
float ui_sound_env_adsr_value(const ui_ctx_t *c, int target, int field);
void ui_sound_env_commit(ui_ctx_t *c);
void ui_sound_smp_env_push(ui_ctx_t *c, int target);
void ui_sound_smp_param_to_table(ui_ctx_t *c, int target, int field, int id);
void ui_sound_env_reset_cell(ui_ctx_t *c, int id);
float ui_sound_quantise(ui_ctx_t *c, int id, const param_desc_t *d, float v);
void ui_sound_step_value(ui_ctx_t *c, int id, int delta, int coarse);
void ui_sound_env_field_step(ui_ctx_t *c, int target, int field,
                             int delta, int coarse);
float ui_sound_env_vel_get(const ui_ctx_t *c, int source);
void ui_sound_env_vel_step(ui_ctx_t *c, int source, int delta, int coarse);
void ui_sound_env_tgt_step(ui_ctx_t *c, int delta);
void ui_sound_env_random_step(ui_ctx_t *c, int delta);
int ui_sound_smp_param(const ui_ctx_t *c, const char *name);
void ui_sound_smp_slot_step(ui_ctx_t *c, int id, int delta);
void ui_sound_drum_param_edited(ui_ctx_t *c, int id, float old_value);

/* ui_sound_draw.c */
void ui_sound_upper_name(const char *src, char *dst, size_t cap);
int ui_sound_enum_legend(const char *unit, int index, char *buf, size_t cap);
int ui_sound_drum_model(const ui_ctx_t *c);
void ui_sound_board_slots(const ui_ctx_t *c, ui_knob_slot_t out[15]);
int ui_sound_preset_carousel_count(int bank);
int ui_sound_preset_carousel_slot(int bank, int idx);

#endif
