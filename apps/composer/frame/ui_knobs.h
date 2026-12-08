#ifndef COMPOSER_UI_KNOBS_H
#define COMPOSER_UI_KNOBS_H

/* K2 contextual knob framework (15 physical knobs in 3x5 layout).
 *
 * Knobs 0 (VOL / Shift: CUE) and 5 (TEMPO; Shift: unassigned) stay fixed on
 * screens that leave them free, via ui_frame_knob_fill() /
 * ui_frame_knob_turn().  Pages whose board owns all fifteen (SOUND core,
 * FILTER, STEP, AUTOM, MIX, ...) keep the page's map instead.
 * Knobs 1..4 and 6..14 delegate to the active mode's map/handler:
 *   ui_step_knob_map   / ui_step_knob
 *   ui_autom_knob_map  / ui_autom_knob
 *   ui_mix_knob_map    / ui_mix_knob
 * Any mode without a map falls back to the selected track's SOUND page 1
 * via ui_sound_page1_knob_map() / ui_sound_page1_knob().
 */

#include <stdint.h>
#include "mapping.h"
#include "ui_mode.h"

/* The 13 contextual knobs in physical order.  On screens that leave K0/K5
 * free they are master/cue and tempo; a page that owns the whole board can
 * still use every slot.  This helper list skips the two fixed positions. */
static const int8_t ui_knob_ctx13[13] __attribute__((unused)) = {
    1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14
};

typedef struct {
    composer_ui_state_t *st;
    volatile float *master_vol; /* points to g_master */
    float master_max;          /* e.g. MASTER_MAX (1.5f) */
    float master_default;      /* e.g. MASTER_DEFAULT (1.0f) */
    uint8_t *cue_level;        /* 0..100 */
    uint8_t *rand_amt;         /* 0..100 */
    uint8_t *rep_rate;         /* 0..4 */
    uint8_t *rep_feel;         /* 0..2 */
    int8_t *transpose;         /* [16] */
    int8_t *finetune;          /* [16] */
    float *trk_base_vol;       /* [16] (0..MIX_LEVEL_FULL) */
    uint8_t *trk_comp_amt;     /* [16] (0..100) */
    float *trk_send_c;         /* [16] (0..1) */
    uint32_t *rng_state;       /* sequencer randomise seed */

    int   (*get_bpm_milli)(void);
    float (*get_eng_param)(int track, int id);
    float (*get_fx_send)(int track, int which); /* 0=send_a, 1=send_b, 2=pan */

    void  (*set_master)(float vol);
    void  (*set_eng_param)(int track, int id, float val);
    void  (*set_mix)(int track, uint8_t domain, float val);
    void  (*apply_audibility)(void);
    int   (*seq_cmd)(uint8_t type, uint8_t scope, uint8_t domain,
                     uint16_t a, uint16_t b, float value);
    void  (*push_undo_track)(int track, uint32_t gid, const char *label);
    void  (*push_undo_pat)(int track, proj_pattern_t *pat,
                           uint32_t gid, const char *label);
    void  (*sync_pattern)(int track);
    void  (*live_shape)(int track);
    void  (*mark_dirty)(void);             /* a project edit (may be NULL) */
    void  (*record_autom)(int track, int kind, uint16_t addr, float norm_01);
} ui_knob_env_t;

void ui_knobs_attach(const ui_knob_env_t *env);

int  ui_knob_is_fixed(int knob);
int  ui_knob_find_filter_param(int engine_type_id);
/* The pinned roles of the SOUND board: one name search each, so every
 * screen agrees on where CUTOFF/RES/ATTACK/RELEASE live. */
int  ui_knob_find_reso_param(int engine_type_id);
int  ui_knob_find_attack_param(int engine_type_id);
int  ui_knob_find_release_param(int engine_type_id);
void ui_knob_fmt_eng_val(char *out, size_t cap,
                         const engine_param_info_t *pi, float val);

void ui_frame_knob_fill(const ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_frame_knob_turn(ui_ctx_t *c, int knob, int delta_steps, int shift);

/* Per-mode contracts (declared also in ui_mode.h for main/modes). */
int  ui_step_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_step_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);
/* 1 when the knob is a discrete selector: the pickup jumps at the first
 * detent (no meaningful physical pot position). */
int  ui_step_knob_disc(int knob, int shift);

int  ui_autom_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_autom_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

int  ui_mix_knob_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15]);
int  ui_mix_knob(ui_ctx_t *c, int knob, int delta_steps, int shift);

#endif /* COMPOSER_UI_KNOBS_H */
