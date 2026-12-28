#include "engine.h"
#include "param_pages.h"
#include "model.h"
#include "seq.h"
#include "lookahead.h"
#include "cmd.h"
#include "mapping.h"
#include "step_lane.h"
#include "presets.h"
#include "ui_cmd.h"
#include "ui_knobs.h"
#include "ui_sound.h"
#include "randomize_engine.h"
#include "seq/mod/mod.h"
#include "model/play.h"
#include "model/project.h"
#include "model/autom.h"
#include "model/session.h"
#include "gen_board.h"
#include "fx/fx.h"
#include "fx/fx_params.h"
#include "engine/env_ext.h"
#include "engine/engines/fm.h"
#include "engine/engines/wavetable.h"
#include "engine/engines/sample.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef COMPOSER_HAS_MIX_PAN_TEXT
#define COMPOSER_HAS_MIX_PAN_TEXT 0
#endif

#ifndef COMPOSER_HAS_SHIFT_MAP
#define COMPOSER_HAS_SHIFT_MAP 0
#endif

static int checks, failures;

static void check(int cond, const char *what)
{
    checks++;
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

/* Put a note on the step at `tick` in the first free lane; 0 on success. */
static int tc_add_step(proj_pattern_t *p, uint32_t tick, int note)
{
    int step = (int)(tick / PROJ_STEP_TICKS);

    for (int l = 0; l < SEQ_LANE_COUNT; l++) {
        seq_lane_step_t *c = seq_lane_cell(&p->lanes, l, step);
        if (c && !(c->flags & SEQ_LANE_FLAG_ON)) {
            seq_lane_defaults(c);
            c->flags = SEQ_LANE_FLAG_ON;
            c->note = (uint8_t)note;
            p->used = 1;
            return 0;
        }
    }
    return -1;
}

/* ON lane cells in the pattern's step range. */
static int tc_steps_on(const proj_pattern_t *p)
{
    int n = 0, steps = (int)p->lanes.steps;

    if (steps > SEQ_LANE_MAX_STEPS) steps = SEQ_LANE_MAX_STEPS;
    for (int l = 0; l < SEQ_LANE_COUNT; l++)
        for (int s = 0; s < steps; s++) {
            const seq_lane_step_t *c = seq_lane_cell_const(&p->lanes, l, s);
            if (c && (c->flags & SEQ_LANE_FLAG_ON)) n++;
        }
    return n;
}

/* The note of the first ON lane cell on step 0, or -1. */
static int tc_note0(const proj_pattern_t *p)
{
    for (int l = 0; l < SEQ_LANE_COUNT; l++) {
        const seq_lane_step_t *c = seq_lane_cell_const(&p->lanes, l, 0);
        if (c && (c->flags & SEQ_LANE_FLAG_ON)) return (int)c->note;
    }
    return -1;
}

static struct {
    proj_project_t *p;
    float *master;
    uint8_t *cue;
    int bpm_milli;
    int seq_len;
    int seq_dir;
    float pan;
    float sa;
    float sb;
    uint8_t last_cmd_type;
    uint8_t last_cmd_domain;
    float last_cmd_val;
    int last_eng_id;
    float last_eng_val;
    int sync_calls;
    int undo_calls;
    int aud_calls;
} s_k2m;

static int k2_t_get_bpm(void) { return s_k2m.bpm_milli; }
static float k2_t_get_eng(int tr, int id) { return s_k2m.p->track[tr].param[id]; }
static float k2_t_get_fx(int tr, int w)
{
    (void)tr;
    return w == 0 ? s_k2m.sa : (w == 1 ? s_k2m.sb : s_k2m.pan);
}
static void k2_t_set_master(float v)
{
    *s_k2m.master = v < 0.0f ? 0.0f : (v > 1.5f ? 1.5f : v);
}
static void k2_t_set_eng(int tr, int id, float v)
{
    (void)tr;
    s_k2m.last_eng_id = id;
    s_k2m.last_eng_val = v;
}
static void k2_t_set_mix(int tr, uint8_t dom, float v)
{
    (void)tr;
    if (dom == CMD_DOMAIN_PAN) s_k2m.pan = v;
    else if (dom == CMD_DOMAIN_SEND_A) s_k2m.sa = v;
    else if (dom == CMD_DOMAIN_SEND_B) s_k2m.sb = v;
}
static void k2_t_aud(void) { s_k2m.aud_calls++; }
static int k2_t_seq_cmd(uint8_t ty, uint8_t sc, uint8_t dm,
                        uint16_t a, uint16_t b, float val)
{
    (void)sc; (void)a; (void)b;
    s_k2m.last_cmd_type = ty;
    s_k2m.last_cmd_domain = dm;
    s_k2m.last_cmd_val = val;
    if (ty == CMD_SEQ_TEMPO) s_k2m.bpm_milli = (int)(val * 1000.0f + 0.5f);
    return 0;
}
static void k2_t_undo_tr(int tr, uint32_t g, const char *l)
{
    (void)tr; (void)g; (void)l; s_k2m.undo_calls++;
}
static void k2_t_undo_pat(int tr, proj_pattern_t *pt, uint32_t g, const char *l)
{
    (void)tr; (void)pt; (void)g; (void)l; s_k2m.undo_calls++;
}
static void k2_t_sync(int tr) { (void)tr; s_k2m.sync_calls++; }

static void dump_led_json(const char *path, const char *title,
                          const uint8_t rgb[8][20][3])
{
    FILE *f = fopen(path, "w");
    int r, c;

    if (!f) return;
    fprintf(f, "{\"title\":\"%s\",\"grid\":[", title);
    for (r = 0; r < 8; r++) {
        fprintf(f, "[");
        for (c = 0; c < 20; c++) {
            fprintf(f, "[%u,%u,%u]%s",
                    (unsigned)rgb[r][c][0],
                    (unsigned)rgb[r][c][1],
                    (unsigned)rgb[r][c][2],
                    c < 19 ? "," : "");
        }
        fprintf(f, "]%s", r < 7 ? "," : "");
    }
    fprintf(f, "]}\n");
    fclose(f);
}

static void test_u1_mappings(int dump_dir)
{
    composer_ui_state_t st;
    uint8_t rgb[8][20][3];

    /* Side columns 16..19 (col 19 = sections,
     * col 18 = record/settings/FX). */
    check(composer_track_select(16, 0) == 0, "track A row 0");
    check(composer_track_select(16, 7) == 7, "track A row 7");
    check(composer_track_select(17, 0) == 8, "track B row 0");
    check(composer_track_select(17, 7) == 15, "track B row 7");
    check(composer_track_select(15, 7) == -1, "main grid not a track");
    {
        ui_side_slot_t sl;

        check(composer_side_slot(18, 1, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_MIDI &&
              strcmp(sl.name, "MIDI") == 0, "col 18 r1 is MIDI");
        check(composer_side_slot(18, 2, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_SYNC &&
              strcmp(sl.name, "SYNC") == 0, "col 18 r2 is SYNC");
        check(composer_side_slot(18, 3, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_RECSETUP &&
              strcmp(sl.name, "REC SET") == 0, "col 18 r3 is REC SET");
        check(composer_side_slot(18, 4, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_DISPLAY &&
              strcmp(sl.name, "DISPLAY") == 0, "col 18 r4 is DISPLAY");
        check(composer_side_slot(18, 5, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_SYSTEM &&
              strcmp(sl.name, "SYSTEM") == 0, "col 18 r5 is SYSTEM");
        check(composer_side_slot(19, 0, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_STEP &&
              strcmp(sl.name, "STEP") == 0, "col 19 r0 is STEP");
        check(composer_side_slot(19, 1, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_SOUND &&
              strcmp(sl.name, "SOUND") == 0, "col 19 r1 is SOUND");
        check(composer_side_slot(19, 2, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_FILTER &&
              strcmp(sl.name, "FILTER") == 0, "col 19 r2 is FILTER");
        check(composer_side_slot(19, 3, &sl) == 0 &&
              sl.kind == UI_COL_DEST_OV_MOD && strcmp(sl.name, "MOD") == 0,
              "col 19 r3 is MOD");
        check(composer_side_slot(19, 4, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_AUTOM &&
              strcmp(sl.name, "AUTOM") == 0, "col 19 r4 is AUTOM");
        check(composer_side_slot(19, 5, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_MIX &&
              strcmp(sl.name, "MIX") == 0, "col 19 r5 is MIX");
        check(composer_side_slot(19, 6, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_SESSION &&
              strcmp(sl.name, "SESSION") == 0,
              "col 19 r6 is SESSION (CLIPS/PATTERNS pages)");
        check(composer_side_slot(19, 7, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_SONG &&
              strcmp(sl.name, "SONG") == 0, "col 19 r7 is SONG");
        check(composer_side_slot(18, 0, &sl) == 0 &&
              sl.kind == UI_COL_DEST_REC && strcmp(sl.name, "REC") == 0,
              "col 18 r0 is REC");
        check(composer_side_slot(18, 6, &sl) == 0 &&
              sl.kind == UI_COL_DEST_OV_FX && strcmp(sl.name, "FX") == 0,
              "col 18 r6 is the FX pad");
        check(composer_side_slot(18, 7, &sl) == 0 &&
              sl.kind == UI_COL_DEST_NONE && sl.name[0] == '\0',
              "col 18 r7 is the spare pad and stays empty");
        /* The old pads are re-assigned. */
        check(composer_side_slot(19, 4, &sl) == 0 &&
              sl.kind == UI_COL_DEST_MODE && sl.mode == UI_MODE_AUTOM,
              "old REC at 19/r4 is now AUTOM");
    }
    check(UI_MODE_COUNT == 12,
          "twelve modes: seven sections plus the five settings pages");
    check(composer_is_drum_track((int)engine_type_find("drums2")) == 1 &&
          composer_is_drum_track(0) == 0, "drum track predicates");

    /* Chromatic is the new-project default; the project header keeps
     * root/type for the SOUND audition keyboard and the generators. */
    {
        static proj_project_t cr17_p;

        proj_init(&cr17_p);
        check(cr17_p.scale_type == composer_scale_type_chromatic(),
              "new projects default to chromatic");
        check(strcmp(seq_scale_type_name(composer_scale_type_chromatic()),
                     "chromatic") == 0,
              "the chromatic type resolves by name");
    }

    /* MIX helpers */
    check(composer_mix_fader_level_for_row(4) == 1.00f, "mix row 4 = 1.0");
    check(composer_mix_fader_level_for_row(5) == 0.75f, "mix row 5 = 0.75");
    check(composer_mix_fader_level_for_row(6) == 0.50f, "mix row 6 = 0.50");
    check(composer_mix_fader_level_for_row(7) == 0.25f, "mix row 7 = 0.25");
    check(composer_mix_fader_level_for_row(3) < 0.0f, "mix row 3 invalid");
    check(composer_mix_select_pad_track(2, 5) == 5,
          "MIX row 2 tap selects track 5");
    check(composer_mix_select_pad_track(2, 0) == 0 &&
          composer_mix_select_pad_track(2, 15) == 15,
          "MIX row 2 selects the first and last track");
    check(composer_mix_select_pad_track(2, 16) == -1,
          "MIX row 2 only selects the 16 track columns");
    check(composer_mix_select_pad_track(1, 5) == -1 &&
          composer_mix_select_pad_track(3, 5) == -1,
          "MIX mute/solo/momentary rows do not select");
    check(composer_mix_track_audible(0, 0, 0, 0) == 1, "mix open audible");
    check(composer_mix_track_audible(1u, 0, 0, 0) == 0, "mix mute blocks");
    check(composer_mix_track_audible(0, 2u, 0, 0) == 0 &&
          composer_mix_track_audible(0, 2u, 0, 1) == 1, "mix solo isolates");
    check(composer_mix_track_audible(1u, 0, 1u, 0) == 1,
          "mix momentary unmute");
    /* Solo semantics: any solo isolates, several may be soloed, unsolo
     * restores, and mute wins over solo on the same track. */
    check(composer_mix_track_audible(0, 0x3u, 0, 0) == 1 &&
          composer_mix_track_audible(0, 0x3u, 0, 1) == 1 &&
          composer_mix_track_audible(0, 0x3u, 0, 2) == 0,
          "multi-solo: both soloed tracks sound, the third is silent");
    check(composer_mix_track_audible(0, 0, 0, 0) == 1 &&
          composer_mix_track_audible(0, 0, 0, 2) == 1,
          "unsolo restores every track");
    check(composer_mix_track_audible(1u, 1u, 0, 0) == 0,
          "mute+solo on one track: mute wins");
    check(composer_mix_track_audible(1u, 0x2u, 0, 0) == 0 &&
          composer_mix_track_audible(1u, 0x2u, 0, 1) == 1,
          "solo on B silences muted A; B is still audible");
    {
        char lv[24];

        composer_level_text(1.0f, lv, sizeof lv);
        check(strstr(lv, "100%") == lv && strstr(lv, "0.0dB") != NULL &&
              strstr(lv, "-") == NULL,
              "MIX level popup shows percent and dB (0 dB at full)");
        composer_level_text(0.80f, lv, sizeof lv);
        check(strstr(lv, "80%") == lv && strstr(lv, "-1.9dB") != NULL,
              "a 0.80 level reads 80% -1.9dB, below full scale");
        composer_level_text(0.0f, lv, sizeof lv);
        check(strncmp(lv, "0%", 2) == 0 && strstr(lv, "-INF") != NULL,
              "MIX level popup shows 0% and -INF at silence");
    }

    /* Entering a mode starts on page 0, whatever the old page was. */
    st.page = 4;
    st.page_count = 9;
    composer_mode_enter(&st, UI_MODE_STEP);
    check(st.mode == UI_MODE_STEP && st.page == 0 && st.page_count == 0,
          "mode entry opens page 0");

    /* LED rendering: selected track and active mode pads. */
    composer_ui_state_init(&st);
    st.mode = UI_MODE_SYNC;
    st.track = 0;
    st.track_type = 0;
    st.track_sounding_mask = (1u << 2);
    composer_render_leds(&st, rgb);
    check(rgb[0][16][0] == 64 && rgb[0][16][1] == 64 && rgb[0][16][2] == 64,
          "selected track pad white");
    check(rgb[2][18][0] == 64 && rgb[2][18][1] == 64 && rgb[2][18][2] == 64,
          "active SYNC mode pad white at 18/R2");
    check(rgb[0][18][0] == 14 && rgb[0][18][1] == 18 && rgb[0][18][2] == 22,
          "the REC pad at 18/R0 is the idle dim pad, not dark");

    /* BUG_HUNT 45: the selected track pad stays white when it is muted. */
    composer_ui_state_init(&st);
    st.mode = UI_MODE_STEP;
    st.mix_mute_mask = 0xFFFFu;
    for (int t = 0; t < 16; t++) {
        st.track = t;
        composer_render_leds(&st, rgb);
        check(rgb[t & 7][16 + (t >> 3)][0] == rgb[t & 7][16 + (t >> 3)][1] &&
              rgb[t & 7][16 + (t >> 3)][1] == rgb[t & 7][16 + (t >> 3)][2] &&
              rgb[t & 7][16 + (t >> 3)][0] >= 24,
              "muted selected track pad shows white");
    }

    /* MIX state */
    composer_ui_state_init(&st);
    st.mode = UI_MODE_MIX;
    st.track = 2;
    st.mix_mute_mask = (1u << 1);
    st.mix_solo_mask = (1u << 2);
    st.mix_staged_mute_mask = (1u << 4);
    st.blink_phase = 1;
    composer_render_leds(&st, rgb);
    check(rgb[0][1][0] > 0 && rgb[0][1][0] < rgb[0][0][0],
          "MIX muted col 1 row 0 dimmed track color");
    check(rgb[1][2][0] == 64 && rgb[1][2][1] == 48 && rgb[1][2][2] == 0,
          "MIX solo col 2 row 1 amber");
    check(rgb[2][2][0] == 64 && rgb[2][2][1] == 4 && rgb[2][2][2] == 4,
          "MIX row 2 marks the selected track red");
    check(rgb[2][0][0] > 0 && rgb[2][0][0] < 64 &&
          rgb[2][0][1] < rgb[2][0][0],
          "MIX row 2 unselected pads stay dim in the track colour");
    check(rgb[2][1][0] > 0 && rgb[2][1][0] < 64,
          "MIX row 2 has no arm marker on unselected tracks");
    check(rgb[5][19][0] == 64 && rgb[5][19][1] == 64 && rgb[5][19][2] == 64,
          "MIX mode pad bright at 19/R5");
    if (dump_dir)
        dump_led_json("build/u1_leds/led_map_mix.json",
                      "MIX (Mute / Solo / Select / Staged / Faders)", rgb);
}

static void test_u2_step(void)
{
    /* 1. Zoom ticks & AUTOM length */
    check(composer_step_ticks_per_col(0) == 3, "zoom 1/128 = 3 ticks");
    check(composer_step_ticks_per_col(1) == 6, "zoom 1/64 = 6 ticks");
    check(composer_step_ticks_per_col(2) == 12, "zoom 1/32 = 12 ticks");
    check(composer_step_ticks_per_col(3) == 24, "zoom 1/16 = 24 ticks");
    check(composer_step_ticks_per_col(4) == 48, "zoom 1/8 = 48 ticks");
    check(composer_step_ticks_per_col(5) == 96, "zoom 1/4 = 96 ticks");
    check(composer_step_ticks_per_col(6) == 384, "zoom 1bar = 384 ticks");
    check(composer_autom_length_move(8 * PROJ_STEP_TICKS, -1) == PROJ_STEP_TICKS,
          "AUTOM length: 8 steps left -> minimum, not 16 bars");
    check(composer_autom_length_move(PROJ_BAR_TICKS, -1) == PROJ_STEP_TICKS,
          "AUTOM length: 1 bar left -> minimum");
    check(composer_autom_length_move(16 * PROJ_BAR_TICKS, 1) == 16 * PROJ_BAR_TICKS,
          "AUTOM length: 16 bars right -> 16 bars");
    check(composer_autom_length_move(2 * PROJ_BAR_TICKS, 1) == 3 * PROJ_BAR_TICKS,
          "AUTOM length: one turn adds one bar");
    check(composer_autom_length_move(120, -100) == PROJ_STEP_TICKS,
          "AUTOM length: a huge CCW turn cannot go below one step");
    check(composer_autom_length_move(120, 100) == 16 * PROJ_BAR_TICKS,
          "AUTOM length: a huge CW turn stops at 16 bars");
}

static void test_u3_recording_and_undo(int dump_dir)
{
    static proj_project_t proj;
    composer_ui_state_t st;
    uint8_t rgb[8][20][3];
    uint32_t out_tick = 0u;
    int8_t micro = 0;
    int out_tr = -1;
    char lbl[32];
    int i;

    proj_init(&proj);
    composer_undo_init();
    composer_ui_state_init(&st);

    /* 1. 32-level Undo/Redo ring, 33rd overwrite wrap, redo truncation, group coalesce */
    proj_pattern_t *p0 = proj_pattern(&proj, 0, 0);
    check(p0 != NULL, "u3 pattern exists");
    proj_pattern_set_length(p0, 16u * PROJ_STEP_TICKS);
    for (i = 0; i < 32; i++) {
        char tag[16];
        snprintf(tag, sizeof tag, "ADD %d", i);
        composer_undo_push(0, 0, p0, 0u, tag);
        tc_add_step(p0, (uint32_t)(i % 16) * PROJ_STEP_TICKS, 48 + i);
    }
    check(composer_undo_count() == 32 && composer_redo_count() == 0,
          "32-level undo full");
    /* 33rd push drops oldest */
    composer_undo_push(0, 0, p0, 0u, "ADD 32");
    tc_add_step(p0, 0u, 72);
    check(composer_undo_count() == 32 && tc_steps_on(p0) == 33,
          "33rd undo keeps 32 levels");

    for (i = 0; i < 32; i++) {
        check(composer_undo_apply(&proj, &out_tr, lbl, sizeof lbl) == 1 &&
              out_tr == 0, "undo step ok");
    }
    check(composer_undo_count() == 0 && composer_redo_count() == 32 &&
          tc_steps_on(p0) == 1, "32 undos stop at oldest surviving edit");
    check(composer_undo_apply(&proj, &out_tr, lbl, sizeof lbl) == 0,
          "extra undo rejected when empty");

    for (i = 0; i < 32; i++) {
        check(composer_redo_apply(&proj, &out_tr, lbl, sizeof lbl) == 1,
              "redo step ok");
    }
    check(composer_undo_count() == 32 && composer_redo_count() == 0 &&
          tc_steps_on(p0) == 33, "32 redos restore all 33 notes");

    /* Undo 4, then push a new edit -> truncates redo branch */
    for (i = 0; i < 4; i++)
        check(composer_undo_apply(&proj, &out_tr, lbl, sizeof lbl) == 1,
              "undo 4");
    check(composer_redo_count() == 4, "redo depth is 4");
    composer_undo_push(0, 0, p0, 0u, "BRANCH");
    tc_add_step(p0, 24u, 74);
    check(composer_redo_count() == 0, "new edit clears redo stack");

    /* Coalesced group_id pass merges multiple pushes into 1 undo */
    composer_undo_init();
    proj_pattern_clear(p0);
    proj_pattern_set_length(p0, 16u * PROJ_STEP_TICKS);
    composer_undo_push(0, 0, p0, 77u, "REC PASS");
    tc_add_step(p0, 0u, 60);
    composer_undo_push(0, 0, p0, 77u, "REC PASS");
    tc_add_step(p0, 24u, 62);
    check(composer_undo_count() == 1, "grouped rec pass uses 1 undo slot");
    check(composer_undo_apply(&proj, &out_tr, lbl, sizeof lbl) == 1 &&
          strcmp(lbl, "REC PASS") == 0 && tc_steps_on(p0) == 0,
          "grouped undo reverts whole rec pass");

    /* 2. Destructive input quantise + per-track non-destructive quantise % */
    check(composer_rec_quantise_grid_ticks(REC_QUANT_OFF) == 0u, "Q OFF=0");
    check(composer_rec_quantise_grid_ticks(REC_QUANT_32) == 12u, "Q 1/32=12");
    check(composer_rec_quantise_grid_ticks(REC_QUANT_16) == 24u, "Q 1/16=24");
    check(composer_rec_quantise_grid_ticks(REC_QUANT_16T) == 16u, "Q 1/16T=16");
    check(composer_rec_quantise_grid_ticks(REC_QUANT_8) == 48u, "Q 1/8=48");

    composer_rec_quantise_tick(29u, 384u, REC_QUANT_16, &out_tick, &micro);
    check(out_tick == 24u && micro == 0, "destructive 1/16 snaps 29->24");
    composer_rec_quantise_tick(29u, 384u, REC_QUANT_OFF, &out_tick, &micro);
    check(out_tick == 24u && micro == 5, "Q OFF keeps micro=+5");

    /* 3. Live overdub / replace sweep + note-off duration + looper bar rounding */
    proj_pattern_clear(p0);
    proj_pattern_set_length(p0, 384u);
    st.rec_quantise = REC_QUANT_16;
    st.rec_replace = 0;
    check(composer_rec_live_note_on(&st, p0, 22u, 60u, 110u, &out_tick) == 0,
          "live note on added");
    check(out_tick == 24u && tc_steps_on(p0) == 1,
          "live note quantised to step");
    {
        const seq_lane_step_t *lc = seq_lane_cell_const(&p0->lanes, 0, 1);
        check(lc && (lc->flags & SEQ_LANE_FLAG_ON) && lc->note == 60u &&
              lc->velocity == 110u, "live note synced to pat->lanes");
    }
    check(composer_rec_live_note_off(p0, out_tick, 60u, 48u) == 0,
          "live note off finds the note");
    {
        const seq_lane_step_t *lc = seq_lane_cell_const(&p0->lanes, 0, 1);
        check(lc && seq_lane_length_ticks(lc, 24u) == 48u &&
              seq_lane_length_32(lc) == 64,
              "live note off updates gate length in pat->lanes");
    }
    composer_rec_replace_sweep(p0, 20u, 30u, 384u);
    {
        const seq_lane_step_t *lc = seq_lane_cell_const(&p0->lanes, 0, 1);
        check(lc && !(lc->flags & SEQ_LANE_FLAG_ON),
              "replace sweep erases crossed lane cell");
    }

    /* Looper length rounding: 600 ticks (~1.56 bars) -> 2 bars (768 ticks) */
    proj_pattern_clear(p0);
    proj_pattern_set_length(p0, 16u * PROJ_BAR_TICKS);
    st.rec_looper_active = 1u;
    st.rec_looper_start_tick = 100u;
    tc_add_step(p0, 120u, 64);
    check(composer_rec_looper_finish(&st, p0, 100u + 600u) == 2u * PROJ_BAR_TICKS,
          "looper rounds up to whole bars");
    check(p0->length == 2u * PROJ_BAR_TICKS && !st.rec_looper_active,
          "looper updated length & cleared flag");
    check(p0->lanes.steps == 32u,
          "looper resized pat->lanes to 2 bars (32 steps)");

    if (dump_dir) {
        composer_ui_state_init(&st);
        st.mode = UI_MODE_STEP;
        st.track = 0;
        st.track_type = 0;
        st.step_rec_active = 0u;
        st.rec_armed = 1u;
        st.rec_recording = 1u;
        st.playing = 1u;
        st.blink_phase = 1u;
        composer_render_leds(&st, rgb);
        check(rgb[0][16][0] == 64 && rgb[0][16][1] == 0 && rgb[0][16][2] == 0,
              "live rec pulses track 1 pad bright red");
        dump_led_json("build/u1_leds/led_map_live_rec.json",
                      "U3 LIVE REC (Pulsing Red Track + Armed STEP)", rgb);
    }
}

static uint32_t s_fake_undo_ms;

static uint32_t fake_undo_now(void)
{
    return s_fake_undo_ms;
}

static uint8_t s_fake_extra[8];

static void fake_extra_get(int track, void *out, size_t cap)
{
    (void)track;
    if (cap >= sizeof s_fake_extra) memcpy(out, s_fake_extra, sizeof s_fake_extra);
}

static void fake_extra_set(int track, const void *in, size_t size)
{
    (void)track;
    if (size >= sizeof s_fake_extra) memcpy(s_fake_extra, in, sizeof s_fake_extra);
}

/* The track FX row as the app snapshots it (u3_trkfx_blob_t): every
 * FX_PARAM_TRK_* value of one track, 152 bytes. */
static float s_fake_trkfx[FX_PARAM_TRK_COUNT];

static void fake_trkfx_get(int track, void *out, size_t cap)
{
    (void)track;
    if (cap < sizeof s_fake_trkfx) return;
    memcpy(out, s_fake_trkfx, sizeof s_fake_trkfx);
}

static void fake_trkfx_set(int track, const void *in, size_t size)
{
    (void)track;
    if (size < sizeof s_fake_trkfx) return;
    memcpy(s_fake_trkfx, in, sizeof s_fake_trkfx);
}

static void test_undo_track_global(void)
{
    proj_project_t *p = proj_get();
    static engine_t eng;
    static seq_t seq;
    engine_config_t ec;
    seq_config_t sc;
    int tr = -1;
    char lbl[24];

    proj_init(p);
    composer_undo_init();
    composer_undo_set_clock(fake_undo_now);
    s_fake_undo_ms = 1000u;

    engine_config_defaults(&ec);
    ec.max_voices = 4;
    ec.voice_budget = ENGINE_BUDGET_UNLIMITED;
    check(engine_init(&eng, &ec) == 0, "undo test engine init");
    seq_config_defaults(&sc);
    sc.track_count = 16;
    sc.sample_rate = 44100.0f;
    sc.bpm = 120.0f;
    check(seq_init(&seq, &sc) == 0, "undo test seq init");
    composer_undo_attach(&eng, &seq, NULL);
    composer_undo_set_track_extra(fake_extra_get, fake_extra_set,
                                  sizeof s_fake_extra);

    p->track[0].level = 0.8f;
    p->track[0].pan = 0.0f;
    p->track[0].send_a = 0.2f;
    eng.tracks[0].volume = 0.8f;
    eng.tracks[0].volume_target = 0.8f;
    eng.tracks[0].params_target[0] = 111.0f;
    engine_flush_params(&eng);
    seq.track[0].cfg.mute = 0u;

    composer_undo_push_track(0, 0u, "MIX");
    p->track[0].level = 0.3f;
    p->track[0].pan = -0.5f;
    p->track[0].send_a = 0.9f;
    eng.tracks[0].volume = 0.3f;
    eng.tracks[0].volume_target = 0.3f;
    eng.tracks[0].params_target[0] = 999.0f;
    engine_flush_params(&eng);
    seq.track[0].cfg.mute = 1u;

    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 && tr == 0,
          "track undo applies");
    check(fabsf(p->track[0].level - 0.8f) < 1.0e-6f &&
          fabsf(p->track[0].pan) < 1.0e-6f &&
          fabsf(p->track[0].send_a - 0.2f) < 1.0e-6f,
          "track project meta restored");
    check(fabsf(eng.tracks[0].volume - 0.8f) < 1.0e-6f &&
          fabsf(eng.tracks[0].params[0] - 111.0f) < 1.0e-6f,
          "engine track state restored");
    check(seq.track[0].cfg.mute == 0u, "seq cfg restored");

    check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1,
          "track redo applies");
    check(fabsf(p->track[0].level - 0.3f) < 1.0e-6f &&
          fabsf(eng.tracks[0].volume - 0.3f) < 1.0e-6f &&
          seq.track[0].cfg.mute == 1u,
          "track redo restores the edit");

    /* Extra app state (track compressor) rides in the same entry. */
    composer_undo_init();
    s_fake_extra[0] = 0x11;
    s_fake_extra[7] = 0x77;
    composer_undo_push_track(0, 0u, "COMP");
    s_fake_extra[0] = 0x22;
    s_fake_extra[7] = 0x88;
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          s_fake_extra[0] == 0x11 && s_fake_extra[7] == 0x77,
          "extra track state is restored");
    check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          s_fake_extra[0] == 0x22,
          "extra track state redoes");

    /* MOD pins ride in the track snapshot (matrix undo). */
    composer_undo_init();
    (void)mod_pin_set(0, 0, MOD_SRC_L1, (int)MOD_DEST_VOLUME, 40);
    composer_undo_push_track(0, 0u, "MOD");
    (void)mod_pin_set(0, 0, MOD_SRC_L2, (int)MOD_DEST_PAN, 80);
    {
        mod_pin_t pins[MOD_PINS_PER_TRACK];

        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "MOD pin undo applies");
        (void)mod_pins_copy(0, pins);
        check(pins[0].src == MOD_SRC_L1 && pins[0].depth == 40,
              "MOD pin undo");
        check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "MOD pin redo applies");
        (void)mod_pins_copy(0, pins);
        check(pins[0].src == MOD_SRC_L2 && pins[0].depth == 80,
              "MOD pin redo");
    }

    /* RANDOMIZE on the MOD matrix is one TRACK step: FILL restores the
     * depths, redo re-applies the randomized ones. */
    composer_undo_init();
    (void)mod_pin_set(0, 0, MOD_SRC_L1, (int)MOD_DEST_VOLUME, 40);
    (void)mod_pin_set(0, 1, MOD_SRC_L2, (int)MOD_DEST_PAN, -30);
    composer_undo_push_track(0, 0u, "RANDOMIZE");
    check(mod_pin_set(0, 0, MOD_SRC_L1, (int)MOD_DEST_VOLUME, 88) == MOD_OK &&
          mod_pin_set(0, 1, MOD_SRC_L2, (int)MOD_DEST_PAN, -55) == MOD_OK,
          "MOD RANDOMIZE edits pins");
    {
        mod_pin_t pins[MOD_PINS_PER_TRACK];

        (void)mod_pins_copy(0, pins);
        check(pins[0].depth != 40 || pins[1].depth != -30,
              "MOD RANDOMIZE moved a depth");
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "MOD RANDOMIZE undoes");
        (void)mod_pins_copy(0, pins);
        check(pins[0].depth == 40 && pins[1].depth == -30,
              "FILL restores the pre-RANDOMIZE depths");
        check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "MOD RANDOMIZE redoes");
    }
    /* CLEAR (the VIEW action) is undoable the same way. */
    composer_undo_init();
    composer_undo_push_track(0, 0u, "MOD CLEAR");
    check(mod_cmd_apply(0, MOD_CMD_PIN_CLEAR, 0, 0, 0, 0.0f) == MOD_OK,
          "CLEAR removes a pin through the command sink");
    {
        mod_pin_t pins[MOD_PINS_PER_TRACK];

        (void)mod_pins_copy(0, pins);
        check(!mod_pin_used(&pins[0]), "the cleared pin is gone");
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "MOD CLEAR undoes");
        (void)mod_pins_copy(0, pins);
        check(mod_pin_used(&pins[0]), "FILL restores the cleared pin");
    }

    /* Track FX undo (064207a): the whole 152 B row is snapshotted and restored. */
    composer_undo_set_track_extra(fake_trkfx_get, fake_trkfx_set,
                                  sizeof s_fake_trkfx);
    composer_undo_init();
    memset(s_fake_trkfx, 0, sizeof s_fake_trkfx);
    s_fake_trkfx[FX_PARAM_TRK_INS_TYPE] = 3.0f;
    s_fake_trkfx[FX_PARAM_TRK_INS_P1] = 0.25f;
    s_fake_trkfx[FX_PARAM_TRK_COUNT - 1] = 0.5f;
    composer_undo_push_track(0, 0u, "TRK FX");
    s_fake_trkfx[FX_PARAM_TRK_INS_TYPE] = 5.0f;
    s_fake_trkfx[FX_PARAM_TRK_INS_P1] = 0.9f;
    s_fake_trkfx[FX_PARAM_TRK_COUNT - 1] = 0.1f;
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          s_fake_trkfx[FX_PARAM_TRK_INS_TYPE] == 3.0f &&
          s_fake_trkfx[FX_PARAM_TRK_INS_P1] == 0.25f &&
          s_fake_trkfx[FX_PARAM_TRK_COUNT - 1] == 0.5f,
          "undo restores the track insert and its params");
    check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          s_fake_trkfx[FX_PARAM_TRK_INS_TYPE] == 5.0f &&
          s_fake_trkfx[FX_PARAM_TRK_INS_P1] == 0.9f,
          "redo re-applies the track insert");
    composer_undo_set_track_extra(fake_extra_get, fake_extra_set,
                                  sizeof s_fake_extra);

    /* Preset-load MOD undo (064207a): restores full LFO/ENV/STEP/RAND setup. */
    composer_undo_init();
    {
        mod_track_preset_t pr, got;

        (void)mod_track_export(0, &pr);
        pr.lfo[0].rate_hz = 1.5f;
        pr.lfo[2].rate_hz = 4.0f;
        pr.env[0].a_ms = 20.0f;
        pr.step.divider = 2;
        check(mod_track_import(0, &pr) == MOD_OK, "old MOD setup");
        composer_undo_push_track(0, 0u, "PRESET");
        pr.lfo[0].rate_hz = 9.0f;
        pr.lfo[2].rate_hz = 12.0f;
        pr.env[0].a_ms = 800.0f;
        pr.step.divider = 6;
        check(mod_track_import(0, &pr) == MOD_OK, "preset MOD setup loaded");
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "preset undo applies");
        (void)mod_track_export(0, &got);
        check(fabsf(got.lfo[0].rate_hz - 1.5f) < 1e-6f &&
              fabsf(got.lfo[2].rate_hz - 4.0f) < 1e-6f,
              "preset undo restores the old LFO rates");
        check(fabsf(got.env[0].a_ms - 20.0f) < 1e-6f &&
              got.step.divider == 2,
              "preset undo restores the old ENV and STEP");
        check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "preset redo applies");
        (void)mod_track_export(0, &got);
        check(fabsf(got.lfo[0].rate_hz - 9.0f) < 1e-6f,
              "preset redo re-applies the LFO rate");
    }

    /* Envelope extension undo (sound-6): FM/WT/SAMPLE env_ext survive undo/redo. */
    {
        composer_undo_init();
        p->track[0].engine = (uint8_t)ENGINE_ID_FM;
        fm_env_reset(0);
        fm_env_set(0, 0, FMENV_PRE, 0.0f);
        composer_undo_push_track(0, 0u, "ENV");
        fm_env_set(0, 0, FMENV_PRE, 0.25f);
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              fabsf(fm_env_get(0, 0, FMENV_PRE)) < 1e-3f,
              "FM env_ext PRE-DLY restored on undo");
        check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              fabsf(fm_env_get(0, 0, FMENV_PRE) - 0.25f) < 0.01f,
              "FM env_ext PRE-DLY restored on redo");
        fm_env_reset(0);

        composer_undo_init();
        p->track[0].engine = (uint8_t)ENGINE_ID_WAVETABLE;
        wt_env_reset(0);
        wt_env_set(0, 0, ENVX_PRE, 0.0f);
        composer_undo_push_track(0, 0u, "ENV");
        wt_env_set(0, 0, ENVX_PRE, 0.30f);
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              fabsf(wt_env_get(0, 0, ENVX_PRE)) < 1e-3f,
              "WT env_ext PRE-DLY restored on undo");
        check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              fabsf(wt_env_get(0, 0, ENVX_PRE) - 0.30f) < 0.01f,
              "WT env_ext PRE-DLY restored on redo");
        wt_env_reset(0);

        composer_undo_init();
        p->track[0].engine = (uint8_t)ENGINE_ID_SAMPLE;
        smp_env_reset(0);
        smp_env_set(0, SMP_ENV_AMP, ENVX_HOLD, 0.0f);
        composer_undo_push_track(0, 0u, "ENV");
        smp_env_set(0, SMP_ENV_AMP, ENVX_HOLD, 0.20f);
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              fabsf(smp_env_get(0, SMP_ENV_AMP, ENVX_HOLD)) < 1e-3f,
              "SAMPLE env_ext HOLD restored on undo");
        check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              fabsf(smp_env_get(0, SMP_ENV_AMP, ENVX_HOLD) - 0.20f) < 0.01f,
              "SAMPLE env_ext HOLD restored on redo");
        smp_env_reset(0);
    }

    /* Track undo must NEVER overwrite live audio-ISR runtime state (race-2):
     * (1) mono track snapshot while sounding -> undone after note release must
     *     not leak active=1 and permanently block new notes;
     * (2) snapshot while silent -> undone while playing must keep active,
     *     render_active, filt_key_notes, mod_on, and fx *_mod intact. */
    composer_undo_init();
    {
        static fx_t fx;
        float out_l[64], out_r[64];
        int v1, v2;

        memset(&fx, 0, sizeof fx);
        composer_undo_attach(&eng, &seq, &fx);
        engine_set_type(&eng, 0, ENGINE_ID_FM);
        engine_set_polyphony(&eng, 0, 1);
        p->track[0].engine = (uint8_t)ENGINE_ID_FM;
        v1 = engine_note_on(&eng, 0, 60, 1.0f);
        check(v1 >= 0 && eng.tracks[0].active == 1u,
              "race-2 setup: mono FM note active");
        composer_undo_push_track(0, 0u, "PARAM");
        engine_param(&eng, 0, 0, 3.0f);
        engine_note_off(&eng, 0, 60);
        for (int b = 0; b < 400 && eng.tracks[0].active > 0u; b++)
            engine_render_raw(&eng, out_l, out_r, 64);
        check(eng.tracks[0].active == 0u && eng.active_voices == 0u,
              "race-2 setup: mono note finished cleanly");
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "race-2: undo after release applies");
        check(eng.tracks[0].active == 0u && eng.tracks[0].render_active == 0u,
              "race-2: active/render_active not leaked by undo");
        v2 = engine_note_on(&eng, 0, 64, 1.0f);
        check(v2 >= 0 && eng.tracks[0].active == 1u,
              "race-2: track still accepts new notes after undo");

        /* Reverse direction: snapshot silent, undo while note sounding + mod + sends_mod. */
        engine_all_notes_off(&eng);
        for (int b = 0; b < 400 && eng.tracks[0].active > 0u; b++)
            engine_render_raw(&eng, out_l, out_r, 64);
        fx.trk_sends[0].send_a = 0.25f;
        fx.trk_sends[0].send_a_mod = 0.0f;
        fx.trk_sends[0].pan_mod = 0.0f;
        composer_undo_push_track(0, 0u, "SENDS");
        fx.trk_sends[0].send_a = 0.75f;
        v1 = engine_note_on(&eng, 0, 60, 1.0f);
        eng.tracks[0].mod_on = 1u;
        eng.tracks[0].mod_volume = 0.15f;
        fx.trk_sends[0].send_a_mod = 0.40f;
        fx.trk_sends[0].pan_mod = -0.30f;
        check(v1 >= 0 && eng.tracks[0].active == 1u &&
              eng.tracks[0].render_active == 1u &&
              eng.tracks[0].filt_key_notes == 1u,
              "race-2 rev setup: live voice, key hold and mod active");
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "race-2 rev: undo while sounding applies");
        check(eng.tracks[0].active == 1u &&
              eng.tracks[0].render_active == 1u &&
              eng.tracks[0].filt_key_notes == 1u &&
              eng.tracks[0].mod_on == 1u &&
              fabsf(eng.tracks[0].mod_volume - 0.15f) < 1e-6f,
              "race-2 rev: live voice/render/key/mod state preserved across undo");
        check(fabsf(fx.trk_sends[0].send_a - 0.25f) < 1e-6f &&
              fabsf(fx.trk_sends[0].send_a_mod - 0.40f) < 1e-6f &&
              fabsf(fx.trk_sends[0].pan_mod - (-0.30f)) < 1e-6f,
              "race-2 rev: base send restored while audio *_mod preserved");
        composer_undo_attach(&eng, &seq, NULL);
    }

    composer_undo_init();
    p->tempo = 120.0f;
    composer_undo_push_global(0u, "GLOBAL");
    p->tempo = 141.0f;
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
          "global undo applies");
    check(fabsf(p->tempo - 120.0f) < 1.0e-6f,
          "global state restored");
    check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          fabsf(p->tempo - 141.0f) < 1.0e-6f,
          "global redo restores the edit");

    composer_undo_init();
    s_fake_undo_ms = 5000u;
    composer_undo_push_track(0, 0u, "SWEEP");
    p->track[0].pan = 0.1f;
    s_fake_undo_ms += 100u;
    composer_undo_push_track(0, 0u, "SWEEP");
    p->track[0].pan = 0.2f;
    check(composer_undo_count() == 1, "a fast sweep coalesces to one undo");
    s_fake_undo_ms += 400u;
    composer_undo_push_track(0, 0u, "SWEEP");
    check(composer_undo_count() == 2, "a pause starts a new undo slot");

    composer_undo_init();
    for (int i = 0; i < 40; i++)
        composer_undo_push_track(0, (uint32_t)(i + 1), "DEPTH");
    check(composer_undo_count() == 32, "undo depth is 32");

    composer_undo_set_clock(NULL);
    composer_undo_attach(NULL, NULL, NULL);
    composer_undo_set_track_extra(NULL, NULL, 0);
    composer_undo_set_track_extra(NULL, NULL, 0);
}

/* Command matrix: one representative state change per mutating command
 * type; each must undo to the exact before state and redo to the after state.
 * The production hooks live in control_pendsv (main.c); this test exercises
 * the same core entry points for every kind. */
static float s_fx_vals[FX_PARAM_GLOB_COUNT];

static int fake_fx_get(float *out, int cap)
{
    if (!out || cap < FX_PARAM_GLOB_COUNT) return 0;
    memcpy(out, s_fx_vals, sizeof s_fx_vals);
    return FX_PARAM_GLOB_COUNT;
}

static int fake_fx_set(const float *v, int n, float bpm)
{
    (void)bpm;
    if (!v || n < FX_PARAM_GLOB_COUNT) return -1;
    memcpy(s_fx_vals, v, sizeof s_fx_vals);
    return 0;
}

/* PR #15 review + race-2: same-engine undo preserves the live comb line and
 * dirty state; engine-switch undo switches via engine_set_type() so live
 * voices fade safely and no two tracks ever share a comb line. */
static void test_undo_keeps_comb_line(void)
{
    proj_project_t *p = proj_get();
    static engine_t eng;
    engine_config_t ec;
    float *live0;
    int tr = -1, t, u, shared = 0;
    char lbl[24];

    proj_init(p);
    composer_undo_init();
    composer_undo_set_clock(fake_undo_now);
    s_fake_undo_ms = 9000u;
    engine_config_defaults(&ec);
    ec.max_voices = 4;
    ec.voice_budget = ENGINE_BUDGET_UNLIMITED;
    check(engine_init(&eng, &ec) == 0, "comb undo: engine init");
    composer_undo_attach(&eng, NULL, NULL);
    dsp_comb2_spare_enable();
    eng.tracks[1].filt.comb.dirty = 1u;      /* track 1's comb was played */

    /* Same-engine undo must never clobber the live comb line or dirty bit. */
    live0 = eng.tracks[0].filt.comb.line;
    composer_undo_push_track(0, 0u, "PARAM");
    eng.tracks[0].filt.comb.dirty = 1u;
    engine_param(&eng, 0, 0, 2.0f);
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 && tr == 0,
          "comb undo: same-engine edit undone");
    check(eng.tracks[0].filt.comb.line == live0,
          "comb undo: same-engine undo keeps its live comb line");
    check(eng.tracks[0].filt.comb.dirty == 1u,
          "comb undo: same-engine undo keeps the live line's written state");

    /* Engine-switch undo calls engine_set_type(), handing the dirty line back
     * to the spare cleanly so no two tracks ever share a delay line. */
    composer_undo_init();
    eng.tracks[0].filt.comb.dirty = 0u;
    composer_undo_push_track(0, 0u, "ENGINE");   /* snapshot: engine 0 */
    eng.tracks[0].filt.comb.dirty = 1u;      /* then track 0 plays */
    engine_set_type(&eng, 0, 1);             /* hit: spare swapped in */
    eng.tracks[0].filt.comb.dirty = 1u;      /* the new engine plays */
    while (dsp_comb2_spare_service(DSP_COMB2_LINE)) {}
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 && tr == 0,
          "comb undo: engine switch undone");
    check(eng.tracks[0].type == 0u && eng.tracks[0].vt == engine_type(0),
          "comb undo: engine type restored");
    while (dsp_comb2_spare_service(DSP_COMB2_LINE)) {}
    engine_set_type(&eng, 1, 1);             /* takes the recycled spare */
    for (t = 0; t < ENGINE_MAX_TRACKS; t++)
        for (u = t + 1; u < ENGINE_MAX_TRACKS; u++)
            if (eng.tracks[t].filt.comb.line == eng.tracks[u].filt.comb.line)
                shared = 1;
    check(!shared, "comb undo: no two tracks share a comb line");
    dsp_comb2_spare_disable();
    composer_undo_attach(NULL, NULL, NULL);
}

static void test_project_swap(void)
{
    proj_project_t *p = proj_get();
    static engine_t e;
    static uint8_t a[512 * 1024];
    static uint8_t b[512 * 1024];
    engine_config_t ec;
    size_t la, lb;

    proj_init(p);
    engine_config_defaults(&ec);
    ec.max_voices = 4;
    ec.voice_budget = ENGINE_BUDGET_UNLIMITED;
    check(engine_init(&e, &ec) == 0, "project swap engine init");

    p->tempo = 111.0f;
    proj_pattern_clear(proj_pattern(p, 0, 0));
    tc_add_step(proj_pattern(p, 0, 0), 0u, 60);
    la = project_file_save(&e, p, a, sizeof a);
    check(la > 0, "project swap snapshot A");

    p->tempo = 222.0f;
    proj_pattern_clear(proj_pattern(p, 0, 0));
    tc_add_step(proj_pattern(p, 0, 0), 0u, 67);
    lb = project_file_save(&e, p, b, sizeof b);
    check(lb > 0, "project swap snapshot B");

    check(project_file_load(&e, p, a, la) == 2 &&
          fabsf(p->tempo - 111.0f) < 1.0e-6f &&
          tc_steps_on(proj_pattern(p, 0, 0)) == 1 &&
          tc_note0(proj_pattern(p, 0, 0)) == 60,
          "project swap restores the earlier session");
    check(project_file_load(&e, p, b, lb) == 2 &&
          fabsf(p->tempo - 222.0f) < 1.0e-6f &&
          tc_steps_on(proj_pattern(p, 0, 0)) == 1 &&
          tc_note0(proj_pattern(p, 0, 0)) == 67,
          "project swap redo restores the later session");
}

static void test_undo_fx_global(void)
{
    proj_project_t *p = proj_get();
    static engine_t eng;
    static seq_t seq;
    engine_config_t ec;
    seq_config_t sc;
    float before, after;
    int tr = -1;
    char lbl[24];

    proj_init(p);
    composer_undo_init();
    engine_config_defaults(&ec);
    ec.max_voices = 4;
    ec.voice_budget = ENGINE_BUDGET_UNLIMITED;
    check(engine_init(&eng, &ec) == 0, "fx undo engine init");
    seq_config_defaults(&sc);
    sc.track_count = 16;
    sc.sample_rate = 44100.0f;
    sc.bpm = 120.0f;
    check(seq_init(&seq, &sc) == 0, "fx undo seq init");
    composer_undo_attach(&eng, &seq, NULL);
    composer_undo_set_fx_io(fake_fx_get, fake_fx_set);
    memset(s_fx_vals, 0, sizeof s_fx_vals);

    before = s_fx_vals[FX_PARAM_GLOB_REV_MIX] = 0.25f;
    composer_undo_push_global(0u, "FX PARAM");
    s_fx_vals[FX_PARAM_GLOB_REV_MIX] = 0.75f;
    after = s_fx_vals[FX_PARAM_GLOB_REV_MIX];
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
          "FX PARAM undo applies");
    check(fabsf(s_fx_vals[FX_PARAM_GLOB_REV_MIX] - before) < 1.0e-6f,
          "FX PARAM undo restores the master FX value");
    check(strcmp(lbl, "FX PARAM") == 0, "FX PARAM undo label");
    check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          fabsf(s_fx_vals[FX_PARAM_GLOB_REV_MIX] - after) < 1.0e-6f,
          "FX PARAM redo restores the edit");

    /* APPLY ALL is a global snapshot too. */
    composer_undo_init();
    before = s_fx_vals[FX_PARAM_GLOB_REV_MIX] = 0.2f;
    composer_undo_push_global(0u, "FX APPLY");
    s_fx_vals[FX_PARAM_GLOB_REV_MIX] = 0.1f;
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          fabsf(s_fx_vals[FX_PARAM_GLOB_REV_MIX] - before) < 1.0e-6f,
          "FX APPLY undo restores the chain");

    composer_undo_set_fx_io(NULL, NULL);
    composer_undo_attach(NULL, NULL, NULL);
}

static void test_d2_commands(void)
{
    proj_project_t *p = proj_get();
    static engine_t eng;
    static seq_t seq;
    engine_config_t ec;
    seq_config_t sc;
    uint32_t taps[4] = { 0, 0, 0, 0 };
    uint8_t n = 0;
    float bpm = 0.0f;
    int tr = -1;
    char lbl[24];

    proj_init(p);
    composer_undo_init();
    engine_config_defaults(&ec);
    ec.max_voices = 4;
    ec.voice_budget = ENGINE_BUDGET_UNLIMITED;
    check(engine_init(&eng, &ec) == 0, "D2 command engine init");
    seq_config_defaults(&sc);
    sc.track_count = 16;
    sc.sample_rate = 44100.0f;
    sc.bpm = 120.0f;
    check(seq_init(&seq, &sc) == 0, "D2 command seq init");
    composer_undo_attach(&eng, &seq, NULL);

    /* CMD_TAP_TEMPO backend: four 500 ms taps -> 120 BPM. */
    check(composer_tap_tempo_step(taps, &n, 0u, &bpm) == 0,
          "tap first press arms");
    check(composer_tap_tempo_step(taps, &n, 500u, &bpm) == 1 &&
          fabsf(bpm - 120.0f) < 0.01f, "tap second press = 120 BPM");
    check(composer_tap_tempo_step(taps, &n, 1000u, &bpm) == 1 &&
          composer_tap_tempo_step(taps, &n, 1500u, &bpm) == 1 &&
          fabsf(bpm - 120.0f) < 0.01f, "tap 4/4 stays 120 BPM");
    check(composer_tap_tempo_step(taps, &n, 5000u, &bpm) == 0 && n == 1,
          "tap timeout restarts the history");

    /* CMD_TEMPO_NUDGE backend. */
    check(fabsf(composer_tempo_nudge(120.0f, 5.0f) - 125.0f) < 1.0e-6f,
          "tempo nudge +5");
    check(fabsf(composer_tempo_nudge(190.0f, 200.0f) - 300.0f) < 1.0e-6f,
          "tempo nudge clamps at 300");
    check(fabsf(composer_tempo_nudge(30.0f, -20.0f) - 20.0f) < 1.0e-6f,
          "tempo nudge clamps at 20");

    /* CMD_MUTE_GROUP backend: set / OR / clear and undo. */
    for (int t = 0; t < PROJ_TRACKS; t++) {
        p->track[t].muted = 0;
        seq_set_mute(&seq, t, 0);
    }
    check(composer_mute_mask_next(0x0000u, 0x0005u, CMD_MUTE_SET) == 0x0005u,
          "mute mask set");
    check(composer_mute_mask_next(0x0005u, 0x0002u, CMD_MUTE_OR) == 0x0007u,
          "mute mask OR");
    check(composer_mute_mask_next(0x0007u, 0x0002u, CMD_MUTE_CLEAR) == 0x0005u,
          "mute mask clear");
    composer_undo_push_track(0, 77u, "MUTE GROUP");
    check(composer_mute_mask_apply(p, &seq, 0x0001u) == 1 &&
          p->track[0].muted == 1, "mute mask applies to project");
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          p->track[0].muted == 0, "mute group undo");
    check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          p->track[0].muted == 1, "mute group redo");
    check(composer_mute_mask_apply(p, &seq, 0x0000u) == 1 &&
          p->track[0].muted == 0 && seq.track[0].cfg.mute == 0,
          "mute mask clears project and sequencer");

    /* MIX solo -> un-solo: AUDIBLE mode mirrors the effective audibility to
     * the sequencer only.  Soloing T1 silences T2..T16 in the sequencer
     * without writing their project mutes; un-soloing un-mutes them all. */
    check(composer_seq_mute_sync(&seq, 0xFFFEu) == 15 &&
          seq.track[0].cfg.mute == 0 && seq.track[1].cfg.mute == 1 &&
          seq.track[15].cfg.mute == 1 && p->track[1].muted == 0,
          "solo mutes the sequencer, not the project");
    check(composer_seq_mute_sync(&seq, 0xFFFEu) == 0,
          "an unchanged mask (a LEVEL detent) changes nothing: no refresh");
    check(composer_seq_mute_sync(&seq, 0x0000u) == 15,
          "un-solo reports the 15 tracks it un-mutes");
    {
        int all_open = 1;

        for (int t = 0; t < PROJ_TRACKS; t++)
            if (seq.track[t].cfg.mute || p->track[t].muted) all_open = 0;
        check(all_open, "un-solo restores every track");
    }

    /* CMD_CLIP_RECORD: the target pattern is snapshotted before the clear. */
    {
        proj_pattern_t *clip = proj_pattern(p, 1, 2);

        proj_pattern_clear(clip);
        tc_add_step(clip, 0u, 64);
        composer_undo_push(1, 2, clip, 0u, "CLIP REC");
        proj_pattern_clear(clip);
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              tr == 1 && tc_steps_on(clip) == 1, "clip record undo");
        check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              tc_steps_on(clip) == 0, "clip record redo");
    }

    composer_undo_attach(NULL, NULL, NULL);
}

static void test_undo_command_matrix(void)
{
    proj_project_t *p = proj_get();
    static engine_t eng;
    static seq_t seq;
    engine_config_t ec;
    seq_config_t sc;
    proj_pattern_t *pat;
    int tr = -1;
    char lbl[24];

    proj_init(p);
    composer_undo_init();
    engine_config_defaults(&ec);
    ec.max_voices = 4;
    ec.voice_budget = ENGINE_BUDGET_UNLIMITED;
    check(engine_init(&eng, &ec) == 0, "matrix engine init");
    seq_config_defaults(&sc);
    sc.track_count = 16;
    sc.sample_rate = 44100.0f;
    sc.bpm = 120.0f;
    check(seq_init(&seq, &sc) == 0, "matrix seq init");
    composer_undo_attach(&eng, &seq, NULL);

    pat = proj_pattern(p, 0, 0);
    proj_pattern_clear(pat);
    proj_pattern_set_length(pat, PROJ_BAR_TICKS);

    /* Pattern note edits: pattern snapshot. */
    composer_undo_push(0, 0, pat, 0u, "STEP EDIT");
    tc_add_step(pat, 24u, 64);
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          tc_steps_on(pat) == 0, "pattern note undo");
    check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          tc_steps_on(pat) == 1, "pattern note redo");

    /* Pattern length edits: pattern snapshot. */
    composer_undo_push(0, 0, pat, 0u, "PAT LENGTH");
    pat->length = PROJ_BAR_TICKS / 2u;
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          pat->length == PROJ_BAR_TICKS, "pattern length undo");
    check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          pat->length == PROJ_BAR_TICKS / 2u, "pattern length redo");

    /* CMD_PARAM_SET level: track snapshot. */
    p->track[1].level = 0.8f;
    eng.tracks[1].volume = eng.tracks[1].volume_target = 0.8f;
    composer_undo_push_track(1, 0u, "PARAM");
    p->track[1].level = 0.2f;
    eng.tracks[1].volume = eng.tracks[1].volume_target = 0.2f;
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          tr == 1 && fabsf(p->track[1].level - 0.8f) < 1.0e-6f &&
          fabsf(eng.tracks[1].volume - 0.8f) < 1.0e-6f,
          "CMD_PARAM_SET undo");
    check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          fabsf(p->track[1].level - 0.2f) < 1.0e-6f,
          "CMD_PARAM_SET redo");

    /* CMD_ENGINE: project engine + track snapshot. */
    p->track[1].engine = 0;
    eng.tracks[1].vt = engine_type(0);
    composer_undo_push_track(1, 0u, "ENGINE");
    p->track[1].engine = 1;
    eng.tracks[1].vt = engine_type(1);
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          p->track[1].engine == 0 && eng.tracks[1].vt == engine_type(0),
          "CMD_ENGINE undo");
    check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          p->track[1].engine == 1, "CMD_ENGINE redo");

    /* CMD_SEQ_TEMPO: global snapshot. */
    p->tempo = 120.0f;
    composer_undo_push_global(0u, "TEMPO");
    seq_set_tempo(&seq, 140.0f);
    p->tempo = 140.0f;
    check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          fabsf(p->tempo - 120.0f) < 1.0e-6f &&
          fabsf(seq.bpm_milli * 0.001f - 120.0f) < 0.01f,
          "CMD_SEQ_TEMPO undo");
    check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
          fabsf(p->tempo - 140.0f) < 1.0e-6f, "CMD_SEQ_TEMPO redo");

    composer_undo_attach(NULL, NULL, NULL);
}

static void test_u4_automation(int dump_leds)
{
    static proj_project_t proj;
    static proj_lane_t clip, dup_lane;
    composer_ui_state_t st;
    uint8_t rgb[8][20][3];
    proj_pattern_t *p0, *p1;
    proj_lane_t *lane;
    int kd = 0;
    uint16_t ad = 0;
    const char *dname = NULL;
    char lbuf[32], vbuf[32];
    int n_dest, midi_idx;

    proj_init(&proj);
    composer_ui_state_init(&st);
    st.mode = UI_MODE_AUTOM;
    st.track = 0;
    st.track_type = 0; /* wavetable (default) */
    st.page = 0;
    st.step_zoom = 3; /* 1/16 */
    p0 = proj_pattern(&proj, 0, 0);
    p1 = proj_pattern(&proj, 0, 1);
    check(p0 != NULL && p1 != NULL, "u4 patterns exist");

    /* 1. Destinations: engine params, mixer (LEVEL/PAN/SEND A/B), track FX, MIDI CC */
    n_dest = composer_autom_dest_count(0);
    check(n_dest >= 24, "u4 dest count includes engine + mixer + fx + cc");
    check(composer_autom_find_dest_idx(0, PROJ_DEST_LEVEL, 0) >= 0,
          "u4 finds mixer LEVEL dest");
    check(composer_autom_find_dest_idx(0, PROJ_DEST_PAN, 0) >= 0,
          "u4 finds mixer PAN dest");
    check(composer_autom_find_dest_idx(0, PROJ_DEST_SEND_A, 0) >= 0,
          "u4 finds mixer SEND A dest");
    check(composer_autom_find_dest_idx(0, PROJ_DEST_SEND_B, 0) >= 0,
          "u4 finds mixer SEND B dest");
    check(composer_autom_find_dest_idx(0, PROJ_DEST_TRACK_FX, 0) >= 0,
          "u4 finds track FX dest");
    midi_idx = composer_autom_find_dest_idx(0, PROJ_DEST_MIDI_CC, 74);
    check(midi_idx >= 0, "u4 finds MIDI CC 74 dest");
    {   /* W-14: the reverb and delay are automatable */
        static const struct { uint16_t addr; const char *name; } fx[] = {
            { FX_PARAM_GLOB_REV_MIX, "REVERB MIX" },
            { FX_PARAM_GLOB_REV_DECAY, "REVERB DECAY" },
            { FX_PARAM_GLOB_REV_SIZE, "REVERB SIZE" },
            { FX_PARAM_GLOB_DEL_MIX, "DELAY MIX" },
            { FX_PARAM_GLOB_DEL_FEEDBACK, "DELAY FEEDBACK" },
        };
        char lbl[24];

        for (unsigned i = 0; i < sizeof fx / sizeof fx[0]; i++) {
            check(composer_autom_find_dest_idx(0, PROJ_DEST_MASTER_FX, fx[i].addr) >= 0,
                  "u4 finds a master FX dest");
            check(strcmp(composer_autom_dest_label(0, PROJ_DEST_MASTER_FX, fx[i].addr,
                                                   lbl, sizeof lbl), fx[i].name) == 0,
                  "master FX dest has its name");
        }
    }
    check(composer_autom_dest_at(0, 0, &kd, &ad, &dname) == 0 &&
          kd == PROJ_DEST_ENGINE && dname != NULL,
          "u4 dest 0 is engine param");
    (void)composer_autom_dest_label(0, PROJ_DEST_LEVEL, 0, lbuf, sizeof lbuf);
    check(strstr(lbuf, "LEVEL") != NULL, "u4 mixer label uppercase");
    composer_autom_format_val(0, PROJ_DEST_PAN, 0, 0.0f, vbuf, sizeof vbuf);
    check(strcmp(vbuf, "L50") == 0, "u4 pan L50 unit format");
    composer_autom_format_val(0, PROJ_DEST_MIDI_CC, 74, 1.0f, vbuf, sizeof vbuf);
    check(strcmp(vbuf, "127") == 0, "u4 midi cc 127 format");

    /* 2. Grid tap add/toggle/delete + LED ramp render (row 0 = top max, row 7 = bottom min) */
    check(composer_autom_tap_pad(&st, p0, 2, 7, 0) == 1,
          "u4 tap pad adds event at col 2 bottom");
    lane = proj_lane_get(p0, 0);
    check(lane != NULL && lane->used && lane->count == 1u &&
          lane->res == PROJ_LANE_RES_DEFAULT &&
          fabsf(lane->ev[0].value - 0.0f) < 1e-4f,
          "u4 drawn lane starts at RES 1/16 and row 7 bottom is min");
    check(composer_autom_tap_pad(&st, p0, 2, 7, 0) == 2 && lane->count == 0u,
          "u4 second tap removes event");
    check(composer_autom_tap_pad(&st, p0, 0, 0, 0) == 1 &&
          fabsf(lane->ev[0].value - 1.0f) < 1e-4f,
          "u4 row 0 top is max");
    check(composer_autom_tap_pad(&st, p0, 0, 3, 1) == 2 && lane->count == 0u,
          "u4 delete-held tap removes column event");

    /* The first edit of an empty lane slot creates the lane. */
    {
        proj_lane_t *empty = proj_lane_get(p0, 5);

        st.autom_lane = 5;
        st.autom_dest_idx = (uint8_t)(n_dest - 1);
        check(empty != NULL && !empty->used, "S4: lane 6 starts empty");
        check(composer_autom_col_ticks(&st, p0) == 24,
              "S4: an empty lane shows the 1/16 grid");
        empty = composer_autom_ensure_lane(&st, p0);
        check(empty != NULL && empty->used &&
              empty->res == PROJ_LANE_RES_DEFAULT,
              "S4: the first edit creates the lane at RES 1/16");
        check(empty != NULL && empty->count == 0u &&
              isnan(proj_lane_value(empty, 0u)),
              "S4: a new lane sends nothing until its first event");
        (void)proj_lane_remove(p0, 5);
        st.autom_lane = 0;
        st.autom_dest_idx = 0;
    }

    /* RES: the pads follow the lane's grid. */
    {
        uint32_t keep_len = p0->length;

        (void)proj_lane_clear(lane);
        p0->length = PROJ_BAR_TICKS;             /* one bar: 1/64 fits */
        check(composer_autom_res_step(lane, p0->length, -1) == 3 &&
              composer_autom_col_ticks(&st, p0) == 12,
              "RES one finer is 1/32 (12 ticks per pad)");
        check(composer_autom_tap_pad(&st, p0, 5, 0, 0) == 1 &&
              lane->ev[lane->count - 1].tick == 60u,
              "RES 1/32: pad column 5 writes tick 5 x 12 = 60");
        check(strcmp(composer_autom_res_name(lane->res), "1/32") == 0,
              "RES reads 1/32");
        check(composer_autom_res_step(lane, p0->length, -5) == 2,
              "RES stops at 1/64 on a one-bar lane (64 events fit)");
        (void)proj_pattern_set_length(p0, 4u * PROJ_BAR_TICKS);
        check(lane->res == 4u,
              "making the pattern longer coarsens a lane grid that no "
              "longer fits (1/64 -> 1/16 at four bars)");
        (void)composer_autom_res_step(lane, PROJ_BAR_TICKS, 0);
        p0->length = 4u * PROJ_BAR_TICKS;
        check(composer_autom_res_finest(p0->length) == 4 &&
              composer_autom_res_step(lane, p0->length, -1) == 4,
              "on four bars the finest grid that fits is 1/16");
        check(composer_autom_res_step(lane, p0->length, +9) ==
                  PROJ_LANE_RES_COUNT &&
              composer_autom_col_ticks(&st, p0) == 96,
              "RES coarsest is 1/4 (96 ticks per pad)");
        check(composer_autom_page_count(&st, p0) == 1,
              "four bars at 1/4 fit one page of 16 pads");
        lane->res = PROJ_LANE_RES_DEFAULT;
        (void)proj_lane_clear(lane);
        p0->length = keep_len;
    }

    /* 3. Straight ramp drawing */
    check(composer_autom_draw_ramp(&st, p0, 0, 6, 15, 0) > 0,
          "u4 draw ramp succeeds across 16 steps");
    check(lane->count == 16u &&
          fabsf(proj_lane_value(lane, 0u) - (1.0f / 7.0f)) < 1e-3f &&
          fabsf(proj_lane_value(lane, 8u * PROJ_STEP_TICKS) -
                ((1.0f + 6.0f * (8.0f / 15.0f)) / 7.0f)) < 1e-3f &&
          fabsf(proj_lane_value(lane, 15u * PROJ_STEP_TICKS) - 1.0f) < 1e-3f,
          "u4 ramp interpolates linearly from col A to col B");

    st.playing = 1u;
    composer_autom_sync_view(&st, p0, 8u * PROJ_STEP_TICKS);
    check((st.autom_event_mask & 0xFFFFu) == 0xFFFFu &&
          st.autom_playhead_col == 8,
          "u4 sync_view sets event mask and playhead col");
    composer_render_leds(&st, rgb);
    {
        int has_playhead_red = 0;
        for (int r = 0; r < 8; r++) {
            if (rgb[r][8][0] > rgb[r][8][1] && rgb[r][8][0] > rgb[r][8][2]) {
                has_playhead_red = 1;
            }
        }
        check((rgb[0][15][0] > 0 || rgb[0][15][1] > 0 || rgb[0][15][2] > 0) &&
              (rgb[7][15][0] > 0 || rgb[7][15][1] > 0 || rgb[7][15][2] > 0) &&
              has_playhead_red,
              "u4 leds light event top, dim curve fill, and mark playhead red");
    }
    if (dump_leds) {
        dump_led_json("build/u1_leds/led_map_autom_ramp.json",
                      "U4 AUTOM RAMP (Col 0 Row 6 -> Col 15 Row 0, Playhead Col 8)",
                      rgb);
    }

    /* 4. Live knob recording: touch-latch STEP overwrite + 1/96 thinning */
    (void)proj_lane_clear(lane);
    {
        uint32_t win_start = 0u;
        uint16_t k;
        for (k = 0; k < 24; k++) {
            uint32_t tk = (uint32_t)k * 4u;
            float val = (float)k / 23.0f;
            check(autom_touch(lane, tk, val, win_start) == 0,
                  "u4 autom_touch linear ramp");
            win_start = tk;
        }
        check(lane->count == 24u,
              "u4 a continuous pass keeps every touch (the window start is "
              "the previous touch and survives)");
        check(autom_touch(lane, 16u, 0.90f, 8u) == 0,
              "u4 touch-latch overwrites window [8..16]");
        check(fabsf(proj_lane_value(lane, 16u) - 0.90f) < 1e-3f,
              "u4 touched point reflects new value");
        check(proj_lane_thin(lane, 0.01f) >= 0 && lane->count <= 24u,
              "u4 thinning keeps every change of a stepped lane");
        check(lane->count >= 18u,
              "u4 thinning a 24-step ramp keeps the steps (only repeats go)");
    }

    /* 5. Lane ops: copy/paste, clear, delete all patterns */
    {
        proj_lane_t *l1_p1 = proj_lane_get(p1, 0);
        check(proj_lane_add(p1, kd, ad) == 0,
              "u4 second pattern has lane 0");
        (void)proj_lane_event_add(l1_p1, 0u, 0.25f);
        p1->used = 1;
        check(composer_autom_lane_copy(lane, &clip) == 0 && clip.used &&
              clip.count == lane->count, "u4 lane copy snapshots events");
        check(composer_autom_lane_paste(l1_p1, &clip) == 0 &&
              l1_p1->count == clip.count, "u4 lane paste populates target");
        (void)proj_lane_clear(lane);
        check(lane->count == 0u && isnan(proj_lane_value(lane, 0u)),
              "u4 a cleared lane has no value (sends nothing)");
        check(composer_autom_lane_delete_all_patterns(&proj, 0, 0) == 2 &&
              !proj_lane_get(p0, 0)->used && !proj_lane_get(p1, 0)->used,
              "u4 delete lane clears all patterns on track");
    }

    /* 6. All 6 algorithmic generators + seed determinism + sine LED map */
    lane = composer_autom_ensure_lane(&st, p0);
    check(lane != NULL, "u4 ensure lane recreates lane 0");
    for (int sh = AUTOM_SHAPE_SINE; sh <= AUTOM_SHAPE_SMOOTH; sh++) {
        check(autom_generate(lane, p0->length, 2, 0.1f, 0.9f, sh, 0xCAFE1234u) > 0 &&
              lane->count > 0u,
              "u4 generator populates all 6 shapes");
    }
    check(autom_generate(lane, p0->length, 2, 0.2f, 0.8f,
                         AUTOM_SHAPE_RANDOM, 0x99887766u) > 0,
          "u4 random generate run 1");
    dup_lane = *lane;
    check(autom_generate(lane, p0->length, 2, 0.2f, 0.8f,
                         AUTOM_SHAPE_RANDOM, 0x99887766u) > 0 &&
          lane->count == dup_lane.count &&
          memcmp(lane->ev, dup_lane.ev, lane->count * sizeof lane->ev[0]) == 0,
          "u4 generator random is deterministic for same seed");

    check(autom_generate(lane, p0->length, 2, 0.1f, 0.9f,
                         AUTOM_SHAPE_SINE, 1u) > 0,
          "u4 sine 2x generate");
    st.playing = 0u;
    composer_autom_sync_view(&st, p0, 0u);
    composer_render_leds(&st, rgb);
    if (dump_leds) {
        dump_led_json("build/u1_leds/led_map_autom_sine.json",
                      "U4 AUTOM GEN SINE 2X (10%-90%, Pattern 1)", rgb);
    }
}

static void test_nav_cell_table(void)
{
    typedef struct {
        const char *name;
        int mode;
        int drum;
        int held;
        int expect;
    } row_t;
    static const row_t rows[] = {
        { "STEP lane board",  UI_MODE_STEP,  0, 0, 15 },
        { "STEP drum board",  UI_MODE_STEP,  2, 0, 15 },
        { "STEP locked step", UI_MODE_STEP,  0, 1, 15 },
        { "AUTOM main",       UI_MODE_AUTOM, 0, 0, 5 },
        { "MIX",              UI_MODE_MIX,   0, 0, 5 },
    };

    for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        composer_ui_state_t st;
        char msg[80];

        memset(&st, 0, sizeof st);
        st.mode = rows[i].mode;
        st.step_held_col = rows[i].held ? 2 : -1;
        snprintf(msg, sizeof msg, "N8 audit: %s A/B count == drawn cells",
                 rows[i].name);
        check(composer_nav_row_count(&st, rows[i].drum) ==
                  rows[i].expect, msg);
    }

}

/* The project header is the single owner of the scale: a CHANGE must land
 * in scale_root/scale_type so a reload does not fall back to chromatic.
 * The 44-scale table itself is exercised by the seq tests; the SOUND
 * audition keyboard reads the same header. */
static void test_scale_header_persist(void)
{
    static proj_project_t p;
    static const char *const names[] = {
        "major", "natural minor", "pentatonic maj",
        "pentatonic min", "dorian", "chromatic"
    };
    int types[6];
    int nt = (int)(sizeof names / sizeof names[0]);

    for (int i = 0; i < nt; i++) {
        types[i] = seq_scale_type_find(names[i]);
        check(types[i] >= 0, "every offered scale exists in the table");
    }

    for (int r = 0; r < 12; r++) {
        for (int i = 0; i < nt; i++) {
            int t = types[i];

            if (t < 0) continue;
            proj_init(&p);
            check(composer_scale_apply(&p, r, t) == t,
                  "the scale owner applies the type");
            check(p.scale_root == r && p.scale_type == t,
                  "root/type persist in the project header");
        }
    }

    /* Out-of-range values wrap instead of corrupting the header. */
    proj_init(&p);
    check(composer_scale_apply(&p, 13, -1) == seq_scale_type_count() - 1 &&
          p.scale_root == 1,
          "root wraps 0..11 and type wraps the table");
}

int main(int argc, char **argv)
{
    seq_config_t sc;
    engine_config_t ec;
    static engine_t a, b;
    static seq_la_t la;
    static uint8_t buf[512 * 1024];
    static float out_l[128], out_r[128];
    size_t len;
    int type;
    int bi;
    int dump_leds = (argc > 1 && strcmp(argv[1], "--dump-leds") == 0);

    test_u1_mappings(dump_leds);
    test_scale_header_persist();
    test_u2_step();
    test_u3_recording_and_undo(dump_leds);
    test_undo_track_global();
    test_undo_keeps_comb_line();
    test_project_swap();
    test_undo_fx_global();
    test_d2_commands();
    test_undo_command_matrix();
    test_u4_automation(dump_leds);

    for (type = 0; type < engine_type_count(); type++) {
        const int8_t *page = engine_page(type, 0);
        const engine_vtable_t *vt = engine_type(type);
        int8_t ids[ENGINE_KNOB_PAGE];
        int seen[ENGINE_MAX_PARAMS];
        int pages = engine_knob_pages(type);
        int knob_total = 0;
        int pg, i;

        check(page != NULL, "engine has a page");
        for (i = 0; i < ENGINE_PAGE_KNOBS; i++)
            if (page[i] >= 0)
                check(engine_param_info(type, page[i]) != NULL,
                      "page id exists");

        check(pages > 0, "knob pages exist");
        memset(seen, 0, sizeof seen);
        {
            /* engine plumbing (unit "internal", e.g. FM's env_slot
             * registration) is not a playable control and stays off the
             * contextual knob pages. */
            int playable = 0;

            for (i = 0; i < (int)vt->param_count; i++) {
                const engine_param_info_t *pi = &vt->param_info[i];

                if (pi->unit && strcmp(pi->unit, "internal") == 0) continue;
                playable++;
            }
            for (pg = 0; pg < pages; pg++) {
                check(engine_knob_page(type, pg, ids) == 1,
                      "knob page returned");
                for (i = 0; i < ENGINE_KNOB_PAGE; i++) {
                    if (ids[i] < 0) continue;
                    check(ids[i] < (int)vt->param_count, "knob id valid");
                    check(!seen[ids[i]], "knob parameter unique");
                    seen[ids[i]] = 1;
                    knob_total++;
                }
            }
            check(engine_knob_page(type, pages, ids) == 0,
                  "past the last knob page");
            check(knob_total == playable,
                  "knob pages cover every parameter");
        }
    }

    {
        cmd_ring_t r;
        cmd_t c, out;
        memset(&r, 0, sizeof r);
        cmd_ring_init(&r);
        memset(&c, 0, sizeof c);
        c.type = CMD_NOTE_ON;
        c.scope = 3;
        c.a = 60;
        c.value = 0.8f;
        check(cmd_push(&r, &c) == 0, "command push");
        check(cmd_pop(&r, &out) == 0 && out.type == CMD_NOTE_ON &&
              out.scope == 3 && out.a == 60, "command pop");
        check(cmd_pop(&r, &out) != 0, "command empty");
    }

    /* Project sound round trip. */
    {
        static proj_project_t p0;

        proj_init(&p0);
        p0.tempo = 123.0f;
        engine_config_defaults(&ec);
        ec.track_type[0] = (uint8_t)engine_type_find("fm");
        check(engine_init(&a, &ec) == 0, "engine init");
        len = project_file_save(&a, &p0, buf, sizeof buf);
        check(len > 0, "project save");
        engine_config_defaults(&ec);
        check(engine_init(&b, &ec) == 0, "engine reload init");
        proj_init(&p0);
        check(project_file_load(&b, &p0, buf, len) > 0, "project load");
        check(fabsf(p0.tempo - 123.0f) < 1.0e-6f, "project tempo");
        check(b.tracks[0].type == (uint8_t)engine_type_find("fm"),
              "project engine type");
    }

    /* MIX mute/solo persistence: both live inside the P2TR prefix, so the
     * v2 container round-trips them without a version bump or a size move.
     * A corrupt byte is sanitised back to 0/1. */
    {
        static proj_project_t p1, p2;
        size_t blen;

        proj_init(&p1);
        p1.track[0].muted = 1;
        p1.track[1].soloed = 1;
        p1.track[2].soloed = 1;
        p1.track[3].muted = 0;
        blen = project_file_save(&a, &p1, buf, sizeof buf);
        check(blen > 0, "MIX state save");
        proj_init(&p2);
        check(project_file_load(&b, &p2, buf, blen) > 0,
              "MIX state load");
        check(p2.track[0].muted == 1 && p2.track[1].soloed == 1 &&
              p2.track[2].soloed == 1 && p2.track[3].muted == 0,
              "MIX mute/solo round-trip");
        p2.track[4].muted = 7;
        p2.track[5].soloed = 9;
        /* project_sanitise() runs on load; feed the same bytes again for the
         * clamp path (the saved bytes are the clean ones, so mutate then
         * save the corrupted copy). */
        blen = project_file_save(&a, &p2, buf, sizeof buf);
        proj_init(&p1);
        check(project_file_load(&b, &p1, buf, blen) > 0 &&
              p1.track[4].muted == 1 && p1.track[5].soloed == 1,
              "MIX state load sanitises booleans to 0/1");
    }

    /* The composer boot path: engine, all 16 embedded presets, lookahead
     * pump and one render block. */
    seq_config_defaults(&sc);
    sc.track_count = 16;
    sc.sample_rate = 44100.0f;
    check(seq_la_init(&la, &sc) == 0, "lookahead init");
    engine_config_defaults(&ec);
    ec.voice_budget = 2450;
    ec.max_voices = 64;
    check(engine_init(&a, &ec) == 0, "demo engine init");
    for (bi = 0; bi < 16; bi++) {
        int rc = engine_patch_load(&a, bi, composer_presets[bi].data,
                                   composer_presets[bi].len);

        check(rc == 0, "embedded preset load");
        if (rc != 0)
            printf("preset %d (%s) failed\n", bi,
                   composer_presets[bi].name);
    }
    check(a.tracks[15].type == (uint8_t)engine_type_find("drums2"),
          "D9: the boot T16 preset is DRUMS2");
    check(strcmp(composer_engine_display_name(engine_type_find("drums2")),
                 "drums") == 0,
          "D9: DRUMS2 displays as DRUMS");
    seq_stop(&la.seq);
    for (bi = 0; bi < 8; bi++)
        (void)seq_la_pump(&la, SEQ_LA_BLOCKS);
    engine_render(&a, out_l, out_r, 128);
    for (bi = 0; bi < 128; bi++)
        if (out_l[bi] != out_l[bi] || out_r[bi] != out_r[bi]) break;
    check(bi == 128, "boot render is finite");

    /* MIX solo at the audio level: two tracks sound, then track 1 is made
     * inaudible exactly as u1_apply_track_audibility() does it (gain to 0 +
     * normal-release all-notes-off).  The remaining output must be the solo
     * track alone, bit-for-bit, and the silenced track must end with no
     * active/releasing voice (no stuck note). */
    {
        static engine_t em, ref;
        static float mix_l[128], mix_r[128];
        engine_config_t ec2;
        int blk, i;
        int differs = 0;
        int stuck = 0;
        float rms = 0.0f;

        engine_config_defaults(&ec2);
        ec2.max_voices = 16;
        check(engine_init(&em, &ec2) == 0, "MIX audio engine init");
        check(engine_init(&ref, &ec2) == 0, "MIX audio reference init");
        check(engine_patch_load(&em, 0, composer_presets[0].data,
                                composer_presets[0].len) == 0 &&
              engine_patch_load(&em, 1, composer_presets[0].data,
                                composer_presets[0].len) == 0,
              "MIX audio: two tracks loaded");
        check(engine_patch_load(&ref, 0, composer_presets[0].data,
                                composer_presets[0].len) == 0,
              "MIX audio: reference track loaded");
        engine_flush_params(&em);
        engine_flush_params(&ref);
        check(engine_note_on(&em, 0, 60, 1.0f) == 0 &&
              engine_note_on(&em, 1, 67, 1.0f) == 0,
              "MIX audio: both tracks note on");
        check(engine_note_on(&ref, 0, 60, 1.0f) == 0,
              "MIX audio: reference note on");
        for (blk = 0; blk < 64; blk++) {
            engine_render(&em, out_l, out_r, 128);
            for (i = 0; i < 128; i++) {
                float s = out_l[i] < 0.0f ? -out_l[i] : out_l[i];

                rms += s * s;
            }
            engine_render(&ref, out_l, out_r, 128);
        }
        check(rms > 0.0f, "MIX audio: the two-track mix is not silent");
        /* Solo track 0: track 1's gain goes to 0 and its notes release. */
        engine_set_volume(&em, 1, 0.0f);
        engine_track_all_notes_off(&em, 1);
        for (blk = 0; blk < 400; blk++) {
            engine_render(&em, out_l, out_r, 128);
            engine_render(&ref, out_l, out_r, 128);
        }
        for (i = 0; i < (int)em.max_voices; i++) {
            if (em.voices[i].active && em.voices[i].owner == 1) stuck++;
        }
        check(stuck == 0, "MIX audio: the silenced track has no stuck voice");
        /* One more identical block each, then compare sample by sample. */
        engine_render(&em, mix_l, mix_r, 128);
        engine_render(&ref, out_l, out_r, 128);
        for (i = 0; i < 128; i++)
            if (mix_l[i] != out_l[i] || mix_r[i] != out_r[i]) differs = 1;
        check(!differs, "MIX audio: only the soloed track sounds");
    }

    /* Tap tempo: average last 4 taps, ignore gaps > 2000 ms. */
    {
        uint32_t taps[4] = { 0 };
        uint8_t tc = 0;
        float bpm = 0.0f;

        check(composer_tap_tempo_step(taps, &tc, 1000u, &bpm) == 0 && tc == 1,
              "tap 1 starts window");
        check(composer_tap_tempo_step(taps, &tc, 1500u, &bpm) == 1 && tc == 2 &&
              bpm > 119.9f && bpm < 120.1f, "tap 2 500ms = 120 BPM");
        check(composer_tap_tempo_step(taps, &tc, 2000u, &bpm) == 1 && tc == 3 &&
              bpm > 119.9f && bpm < 120.1f, "tap 3 500ms = 120 BPM");
        check(composer_tap_tempo_step(taps, &tc, 2500u, &bpm) == 1 && tc == 4 &&
              bpm > 119.9f && bpm < 120.1f, "tap 4 500ms = 120 BPM");
        /* Next 3 fast 300ms intervals push out the older 500ms gaps -> 4 taps = 300ms = 200 BPM */
        check(composer_tap_tempo_step(taps, &tc, 2800u, &bpm) == 1 && tc == 4,
              "tap 5 slides 4-tap window");
        (void)composer_tap_tempo_step(taps, &tc, 3100u, &bpm);
        check(composer_tap_tempo_step(taps, &tc, 3400u, &bpm) == 1 && tc == 4 &&
              bpm > 199.9f && bpm < 200.1f, "last 4 taps at 300ms = 200 BPM");
        /* Gap > 2000ms resets window */
        check(composer_tap_tempo_step(taps, &tc, 6000u, &bpm) == 0 && tc == 1,
              "gap > 2s resets tap window");
        check(composer_tap_tempo_step(taps, &tc, 6400u, &bpm) == 1 && tc == 2 &&
              bpm > 149.9f && bpm < 150.1f, "post-gap 400ms = 150 BPM");
    }

    /* Send C command domain contract. */
    {
        cmd_ring_t ring;
        cmd_t c, out;

        check(CMD_DOMAIN_SEND_C == 8, "CMD_DOMAIN_SEND_C defined cleanly after TRACK_COMP");
        cmd_ring_init(&ring);
        memset(&c, 0, sizeof c);
        c.type = CMD_PARAM_SET;
        c.scope = 2u;
        c.domain = CMD_DOMAIN_SEND_C;
        c.value = 0.42f;
        check(cmd_push(&ring, &c) == 0 && cmd_pop(&ring, &out) == 0 &&
              out.domain == CMD_DOMAIN_SEND_C && out.scope == 2u &&
              out.value > 0.41f && out.value < 0.43f,
              "CMD_DOMAIN_SEND_C round-trips via cmd ring");
    }

    /* Encoder Rule E: per-screen row counts & push classifications
     * (STEP, AUTOM, MIX, Rec Settings). */
    {
        composer_ui_state_t st;
        memset(&st, 0, sizeof st);
        st.step_held_col = -1;
        st.step_held_row = -1;

        /* STEP: the lane board is the same fifteen cells on every track
         * and in both editing modes (Brush and Step Lock). */
        st.mode = UI_MODE_STEP;
        check(composer_nav_row_count(&st, 0) == 15,
              "STEP synth board has 15 cells");
        check(composer_nav_row_count(&st, 2) == 15,
              "STEP drum board has 15 cells");
        st.step_held_col = 2;
        check(composer_nav_row_count(&st, 0) == 15,
              "STEP lock mode has the same 15 cells");
        {
            int all_num = 1;

            for (int k = 0; k < 15; k++)
                if (composer_nav_item_kind(&st, 0, k) != COMPOSER_ITEM_NUMBER)
                    all_num = 0;
            check(all_num, "STEP Rule E kinds are all numbers");
        }
        st.step_held_col = -1;

        /* AUTOM */
        st.mode = UI_MODE_AUTOM;
        check(composer_nav_row_count(&st, 0) == 5,
              "AUTOM main has the lane plus four values");
        check(composer_nav_item_kind(&st, 0, 0) == COMPOSER_ITEM_CHOICE &&
              composer_nav_item_kind(&st, 0, 1) == COMPOSER_ITEM_CHOICE &&
              composer_nav_item_kind(&st, 0, 2) == COMPOSER_ITEM_NUMBER &&
              composer_nav_item_kind(&st, 0, 3) == COMPOSER_ITEM_BOOL &&
              composer_nav_item_kind(&st, 0, 4) == COMPOSER_ITEM_NUMBER,
              "AUTOM main Rule E kinds (LANE, DEST, RES, BYPASS, LENGTH)");

        /* MIX (0..4): VOL, PAN, SEND A, SEND B, SEND FADER. */
        st.mode = UI_MODE_MIX;
        check(composer_nav_row_count(&st, 0) == 5, "MIX has 5 rows");
        check(composer_nav_item_kind(&st, 0, 0) == COMPOSER_ITEM_NUMBER &&
              composer_nav_item_kind(&st, 0, 1) == COMPOSER_ITEM_NUMBER &&
              composer_nav_item_kind(&st, 0, 2) == COMPOSER_ITEM_NUMBER &&
              composer_nav_item_kind(&st, 0, 3) == COMPOSER_ITEM_NUMBER &&
              composer_nav_item_kind(&st, 0, 4) == COMPOSER_ITEM_BOOL,
              "MIX Rule E kinds (VOL/PAN/SEND A/B numbers, SEND FADER bool)");
    }

    /* The ui_cmd sink maps PATTERN/SONG/SET commands onto cmd_ring_t. */
    {
        static proj_project_t cmd_proj;
        play_t cmd_play;
        cmd_ring_t ring;
        ui_ctx_t uc;
        cmd_t out;

        proj_init(&cmd_proj);
        play_init(&cmd_play, &cmd_proj);
        cmd_ring_init(&ring);
        ui_cmd_set_sink(composer_ui_cmd_sink, &ring);

        memset(&uc, 0, sizeof uc);
        uc.p = &cmd_proj;
        uc.play = &cmd_play;
        /* Session edits: CLIPS/PATTERNS/SONG -> CMD_SES_*. */
        check(ui_cmd_session(UI_SES_CLIP_LAUNCH, 3, 7, 1) == 0 &&
              cmd_pop(&ring, &out) == 0 &&
              out.type == CMD_SES_CLIP_LAUNCH && out.scope == 3 &&
              out.a == 7 && out.b == 1,
              "session: clip launch -> CMD_SES_CLIP_LAUNCH");
        check(ui_cmd_session(UI_SES_SLOT_STAMP, 0, 17, (4 << 8) | 2) == 0 &&
              cmd_pop(&ring, &out) == 0 &&
              out.type == CMD_SES_SLOT_STAMP && out.a == 17 &&
              out.b == 2 && out.index == 4,
              "session: slot stamp packs slot/pattern/repeats");
        check(ui_cmd_session(UI_SES_ARM, -1, 1, 0) == 0 &&
              cmd_pop(&ring, &out) == 0 &&
              out.type == CMD_SES_ARM && out.a == 1,
              "session: ARM -> CMD_SES_ARM");
        check(ui_cmd_mute_group(0x0005u, CMD_MUTE_OR) == 0 &&
              cmd_pop(&ring, &out) == 0 && out.type == CMD_MUTE_GROUP &&
              out.a == 0x0005u && out.b == CMD_MUTE_OR,
              "D2: UI_CMD_MUTE_GROUP -> CMD_MUTE_GROUP");
        check(ui_cmd_mute_group(0xFFFEu, CMD_MUTE_AUDIBLE) == 0 &&
              cmd_pop(&ring, &out) == 0 && out.type == CMD_MUTE_GROUP &&
              out.a == 0xFFFEu && out.b == CMD_MUTE_AUDIBLE,
              "D2: MIX audibility mode passes validation");
        check(ui_cmd_mute_group(0u, CMD_MUTE_AUDIBLE + 1) != 0,
              "D2: unknown mute mode rejected");

        ui_cmd_set_sink(NULL, NULL);
    }

    /* K2 contextual knob framework: fixed 0 & 5 + STEP/AUTOM/MIX + SOUND p1 fallback. */
    {
        static proj_project_t k2p;
        static composer_ui_state_t k2st;
        static ui_knob_slot_t k2slots[15];
        static float k2_master = 1.0f;
        static uint8_t k2_cue = 80u, k2_rand = 25u, k2_rr = 0u, k2_rf = 0u;
        static int8_t k2_tp[16], k2_ft[16];
        static float k2_vol[16], k2_sc[16];
        static uint8_t k2_comp[16];
        static uint32_t k2_rng = 0x12345678u;

        ui_knob_env_t env = {
            .st = &k2st,
            .master_vol = &k2_master,
            .master_max = 1.5f,
            .master_default = 1.0f,
            .cue_level = &k2_cue,
            .rand_amt = &k2_rand,
            .rep_rate = &k2_rr,
            .rep_feel = &k2_rf,
            .transpose = k2_tp,
            .finetune = k2_ft,
            .trk_base_vol = k2_vol,
            .trk_comp_amt = k2_comp,
            .trk_send_c = k2_sc,
            .rng_state = &k2_rng,
            .get_bpm_milli = k2_t_get_bpm,
            .get_eng_param = k2_t_get_eng,
            .get_fx_send = k2_t_get_fx,
            .set_master = k2_t_set_master,
            .set_eng_param = k2_t_set_eng,
            .set_mix = k2_t_set_mix,
            .apply_audibility = k2_t_aud,
            .seq_cmd = k2_t_seq_cmd,
            .push_undo_track = k2_t_undo_tr,
            .push_undo_pat = k2_t_undo_pat,
            .sync_pattern = k2_t_sync,
            .record_autom = NULL
        };
        ui_ctx_t uc;
        proj_pattern_t *pat;

        memset(&s_k2m, 0, sizeof s_k2m);
        s_k2m.p = &k2p;
        s_k2m.master = &k2_master;
        s_k2m.cue = &k2_cue;
        s_k2m.bpm_milli = 120000;
        s_k2m.seq_len = 16;
        memset(k2_tp, 0, sizeof k2_tp);
        memset(k2_ft, 0, sizeof k2_ft);
        memset(k2_sc, 0, sizeof k2_sc);
        memset(k2_comp, 0, sizeof k2_comp);
        for (int i = 0; i < 16; i++) k2_vol[i] = 0.60f;
        proj_init(&k2p);
        composer_ui_state_init(&k2st);
        ui_knobs_attach(&env);
        memset(&uc, 0, sizeof uc);
        uc.p = &k2p;
        uc.track = 0;

        /* Fixed knobs 0 (VOL/CUE) & 5 (TEMPO) across modes. */
        check(ui_frame_knob_turn(&uc, 0, 5, 0) == 1 && k2_master > 1.0f,
              "K2 fixed knob 0 increases master vol");
        check(ui_frame_knob_turn(&uc, 0, -5, 1) == 1 && k2_cue < 80u,
              "K2 Shift+knob 0 lowers cue level");
        check(ui_frame_knob_turn(&uc, 5, 5, 0) == 1 && s_k2m.bpm_milli == 125000,
              "K2 fixed knob 5 changes tempo");
        check(ui_frame_knob_turn(&uc, 5, 5, 1) == 0,
              "K2 Shift+knob 5 is unassigned");
        check(ui_frame_knob_turn(&uc, 3, 2, 0) == 0,
              "K2 frame handler ignores non-fixed knob 3");

        /* STEP mode: the held step is the spec's lane board (all fifteen
         * cells are the board; the selected step is what they edit). */
        step_lane_init();
        k2st.mode = UI_MODE_STEP;
        pat = proj_pattern(&k2p, 0, 0);
        pat->used = 1;
        tc_add_step(pat, 0u, 60);
        step_lane_enter(0, pat);
        (void)step_lane_select(0, 0, 0);
        ui_step_knob_map(&uc, 0, k2slots);
        check(strcmp(k2slots[0].label, "NOTE") == 0 &&
              strcmp(k2slots[1].label, "VELOCITY") == 0 &&
              k2slots[9].mapped == 1 && k2slots[14].mapped == 1,
              "K2 STEP lock map is the fifteen-cell board");
        check(ui_step_knob(&uc, 1, -5, 0) == 1 &&
              (seq_lane_cell_const(&pat->lanes, 0, 0)->flags & SEQ_LANE_FLAG_ON) &&
              seq_lane_cell_const(&pat->lanes, 0, 0)->velocity < 100u,
              "K2 STEP lock knob 1 edits step velocity in pat->lanes");
        check(ui_step_knob(&uc, 5, 2, 0) == 1 &&
              seq_lane_cell_const(&pat->lanes, 0, 0)->ratchet == 3u,
              "K2 STEP lock knob 5 edits step ratchet in pat->lanes");

        /* ZOOM does not rewrite the pattern length; STEPS does. */
        k2st.step_held_col = -1;
        step_lane_clear_selection(0);
        {
            uint32_t len0 = pat->length;
            int zoom0 = step_lane_zoom(0);
            int8_t scroll0 = k2st.step_pitch_scroll;

            uint8_t rate0 = pat->lanes.zoom;
            int cols0;

            /* One detent out from 1/16 skips 1/8T (not whole sixteenths)
             * and lands on 1/8: two steps per column. */
            check(ui_step_knob(&uc, 4, -1, 0) == 1 &&
                  step_lane_zoom(0) < zoom0 && step_lane_view_k(0) == 2 &&
                  pat->lanes.zoom == rate0,
                  "D12: ZOOM is its own cell (a view: the rate stays)");
            check(pat->length == len0,
                  "D12: ZOOM re-times the grid, STEPS owns the length");
            cols0 = step_lane_cols(0);
            check(ui_step_knob(&uc, 9, 4, 0) == 1 &&
                  pat->length == (uint32_t)(cols0 + 4) *
                      (uint32_t)step_zoom_ticks(step_lane_zoom(0)),
                  "D12: the STEPS cell writes the pattern length");
            check(k2st.step_pitch_scroll == scroll0,
                  "D12: the lane board never flips a pitch scroll");
        }

        /* ZOOM is a view (step_lane.h): it never changes the playback rate.
         * Zoomed out, a column blurs its steps; zoomed in past the rate, the
         * storage refines and the notes keep their time. */
        {
            proj_pattern_t *zp = proj_pattern(&k2p, 0, 1);
            step_lane_gesture_t g;
            int z1bar = -1, z18 = -1, z116t = -1, z14 = -1;

            for (int i = 0; i < step_zoom_count(); i++) {
                if (step_zoom_ticks(i) == 384) z1bar = i;
                if (step_zoom_ticks(i) == 48) z18 = i;
                if (step_zoom_ticks(i) == 16) z116t = i;
                if (step_zoom_ticks(i) == 96) z14 = i;
            }
            /* 16 sixteenths on lane 0, one bar at 1/16. */
            zp->used = 1;
            for (int i = 0; i < 16; i++)
                tc_add_step(zp, (uint32_t)i * PROJ_STEP_TICKS, 60);
            (void)proj_pattern_set_length(zp, 16u * PROJ_STEP_TICKS);
            step_lane_invalidate();
            step_lane_enter(0, zp);
            check(step_lane_set(0, zp, STEP_PARAM_ZOOM, z1bar, 0) == 1 &&
                  zp->lanes.zoom == SEQ_LANE_ZOOM_16 &&
                  zp->length == 16u * PROJ_STEP_TICKS &&
                  step_lane_steps(0) == 16,
                  "ZOOM 1BAR: rate, length and steps are untouched");
            check(step_lane_view_k(0) == 16 && step_lane_cols(0) == 1 &&
                  step_lane_col_on(0, 0, 0) && !step_lane_col_on(0, 1, 0),
                  "ZOOM 1BAR: one column holds the bar, lit by its notes");
            check(step_lane_play_step(0, 15u * PROJ_STEP_TICKS) == 0,
                  "ZOOM 1BAR: the playhead stays in the bar's column");
            check(step_lane_zoom_target(0, z116t, NULL) != z116t,
                  "a triplet ZOOM is skipped on a straight pattern with notes");
            memset(&g, 0, sizeof g);
            (void)step_lane_pad(&g, 0, zp, 0, 0, 1, 0u, 0, 0, NULL, NULL);
            check(step_lane_pad(&g, 0, zp, 0, 0, 0, 10u, 0, 0, NULL, NULL) == 2 &&
                  tc_steps_on(zp) == 0,
                  "ZOOM 1BAR: a tap on a lit column clears its row");
            memset(&g, 0, sizeof g);
            (void)step_lane_pad(&g, 0, zp, 1, 0, 1, 20u, 0, 0, NULL, NULL);
            check(step_lane_pad(&g, 0, zp, 1, 0, 0, 30u, 0, 0, NULL, NULL) == 1 &&
                  tc_steps_on(zp) == 1 && step_lane_on(0, 1, 0),
                  "ZOOM 1BAR: a tap on a dark column places on its first step");

            /* Refine: notes a quarter apart at a 1/4 rate, zoom to 1/8. */
            step_lane_invalidate();
            zp = proj_pattern(&k2p, 0, 2);
            zp->used = 1;
            zp->lanes.zoom = SEQ_LANE_ZOOM_4;
            (void)seq_lane_pattern_resize(&zp->lanes, 4);
            zp->lanes.steps = 4;
            (void)proj_pattern_set_length(zp, 4u * 96u);
            {
                seq_lane_step_t *c0 = seq_lane_cell(&zp->lanes, 0, 0);
                seq_lane_step_t *c1 = seq_lane_cell(&zp->lanes, 0, 1);

                seq_lane_defaults(c0);
                c0->flags = SEQ_LANE_FLAG_ON;
                c0->note = 60;
                c0->length = 75;
                seq_lane_defaults(c1);
                c1->flags = SEQ_LANE_FLAG_ON;
                c1->note = 62;
                c1->length = 75;
            }
            step_lane_enter(0, zp);
            check(step_lane_zoom(0) == z1bar && step_lane_view_k(0) == 4,
                  "a 1/4-rate pattern keeps the 1BAR view (whole steps)");
            check(step_lane_set(0, zp, STEP_PARAM_ZOOM, z14, 0) == 1 &&
                  step_lane_view_k(0) == 1 && zp->lanes.zoom == SEQ_LANE_ZOOM_4,
                  "ZOOM 1/4 on a 1/4 rate: one step per column");
            check(step_lane_set(0, zp, STEP_PARAM_ZOOM, z18, 0) == 1 &&
                  zp->lanes.zoom == SEQ_LANE_ZOOM_8 && zp->lanes.steps == 8 &&
                  zp->length == 4u * 96u,
                  "ZOOM finer than the rate refines it; the length stays");
            check(step_lane_on(0, 0, 0) && !step_lane_on(0, 0, 1) &&
                  step_lane_on(0, 0, 2) && !step_lane_on(0, 0, 3) &&
                  seq_lane_cell_const(&zp->lanes, 0, 2)->note == 62 &&
                  seq_lane_length_ticks(seq_lane_cell_const(&zp->lanes, 0, 2),
                                        48u) == 72u &&
                  seq_lane_length_32(seq_lane_cell_const(&zp->lanes, 0, 2)) == 48,
                  "refine: notes keep their time and their length in ticks");
            check(step_lane_set(0, zp, STEP_PARAM_ZOOM, z14, 0) == 1 &&
                  zp->lanes.zoom == SEQ_LANE_ZOOM_8 &&
                  step_lane_view_k(0) == 2 && step_lane_cols(0) == 4,
                  "zooming back out is a view again (never coarsens)");
            step_lane_invalidate();
            step_lane_enter(0, zp);
            check(step_lane_zoom(0) == z14 && zp->lanes.zoom == SEQ_LANE_ZOOM_8,
                  "re-entering keeps the ZOOM and the rate");

            /* An empty pattern takes a triplet ZOOM as its rate. */
            step_lane_invalidate();
            zp = proj_pattern(&k2p, 0, 3);
            zp->used = 1;
            (void)proj_pattern_set_length(zp, 16u * PROJ_STEP_TICKS);
            step_lane_enter(0, zp);
            check(step_lane_set(0, zp, STEP_PARAM_ZOOM, z116t, 0) == 1 &&
                  zp->lanes.zoom == SEQ_LANE_ZOOM_16T &&
                  step_lane_steps(0) == 24 && zp->length == 384u,
                  "an empty pattern takes a triplet ZOOM as its rate");
            step_lane_invalidate();
        }

        /* AUTOM mode: LANE, DEST, RES and LENGTH only.  The frame's VOL/TEMPO
         * pair and the retired LOCK/DEFAULT knobs stay blank, so twisting
         * them cannot raise those labels on this page. */
        k2st.mode = UI_MODE_AUTOM;
        ui_autom_knob_map(&uc, 0, k2slots);
        check(!k2slots[0].mapped && !k2slots[5].mapped &&
              !k2slots[6].mapped && !k2slots[7].mapped &&
              !k2slots[8].mapped && !k2slots[12].mapped &&
              !k2slots[14].mapped &&
              strcmp(k2slots[1].label, "LANE") == 0 &&
              strcmp(k2slots[2].label, "DEST") == 0,
              "K2 AUTOM keeps LANE/DEST; VOL/TEMPO/LOCK stay blank");
        check(ui_autom_knob(&uc, 0, 3, 0) == 0 &&
              ui_autom_knob(&uc, 5, 3, 0) == 0 &&
              ui_autom_knob(&uc, 6, 3, 0) == 0 &&
              ui_autom_knob(&uc, 7, 3, 0) == 0 &&
              ui_autom_knob(&uc, 12, 3, 0) == 0 &&
              ui_autom_knob(&uc, 8, 1, 0) == 0,
              "K2 AUTOM removed knobs are no-ops");
        check(strcmp(k2slots[3].label, "RES") == 0 &&
              strcmp(k2slots[4].label, "LENGTH") == 0 && !k2slots[8].mapped,
              "K2 AUTOM shows RES/LENGTH on knobs 3/4 and no SHAPE knob");
        ui_autom_knob_map(&uc, 1, k2slots);
        check(!k2slots[0].mapped && strcmp(k2slots[1].label, "LANE") == 0 &&
              strcmp(k2slots[4].label, "LENGTH") == 0,
              "K2 AUTOM Shift board is the same four cells");

        /* MIX mode: four live cells, Row 1 Col 1..4:
         * K0 VOL, K1 PAN, K2 SEND A, K3 SEND B.  Every other cell is
         * unmapped and inert; Shift is the 10% step, not a second layer. */
        k2st.mode = UI_MODE_MIX;
        k2st.hl_index = 0;
        k2p.track[0].level = 0.60f;
        k2p.track[0].send_a = 0.30f;
        k2p.track[0].send_b = 0.20f;
        k2p.track[0].pan = 0.0f;
        s_k2m.sa = 0.30f;
        s_k2m.sb = 0.20f;
        s_k2m.pan = 0.0f;
        ui_mix_knob_map(&uc, 0, k2slots);
        check(strcmp(k2slots[0].label, "VOL") == 0 &&
              strcmp(k2slots[1].label, "PAN") == 0 &&
              strcmp(k2slots[2].label, "SEND A") == 0 &&
              strcmp(k2slots[3].label, "SEND B") == 0,
              "K2 MIX row 1 col 1..4 = VOL / PAN / SEND A / SEND B");
        {
            int live = 0;

            for (int k = 5; k < 15; k++)
                if (k2slots[k].mapped) live++;
            check(live == 0 && k2slots[4].mapped &&
                  strcmp(k2slots[4].label, "SEND FADER") == 0,
                  "K2 MIX: K5 is SEND FADER (PRE/POST), no other mapped cell");
            check(strstr(k2slots[0].value, "%") != NULL &&
                  strcmp(k2slots[1].value, "C") == 0 &&
                  strstr(k2slots[2].value, "%") != NULL &&
                  strstr(k2slots[3].value, "%") != NULL,
                  "K2 MIX popup units: VOL/SEND %, PAN side");
        }
        s_k2m.sa = 0.30f;
        s_k2m.sb = 0.20f;
        s_k2m.pan = 0.0f;
        k2_vol[0] = 0.48f;
        k2p.track[0].level = k2_vol[0];
        check(ui_mix_knob(&uc, 0, 1, 0) == 1 &&
              k2st.hl_index == 0,
              "K2 MIX K0 edits VOL");
        check(fabsf(k2_vol[0] - 0.50f) < 1.0e-5f &&
              fabsf(k2p.track[0].level - k2_vol[0]) < 1.0e-6f,
              "K2 MIX K0 stores the level the sound plays (unity full scale)");
        check(ui_mix_knob(&uc, 1, 1, 0) == 1 &&
              s_k2m.pan > 0.0f && k2p.track[0].pan == s_k2m.pan,
              "K2 MIX K1 emits CMD_DOMAIN_PAN and writes the project");
        check(ui_mix_knob(&uc, 2, 1, 0) == 1 &&
              s_k2m.sa > 0.30f && k2p.track[0].send_a == s_k2m.sa,
              "K2 MIX K2 emits CMD_DOMAIN_SEND_A and writes the project");
        check(ui_mix_knob(&uc, 3, 1, 0) == 1 &&
              s_k2m.sb > 0.20f && k2p.track[0].send_b == s_k2m.sb,
              "K2 MIX K3 emits CMD_DOMAIN_SEND_B and writes the project");
        {
            float before = k2p.track[0].send_a;

            check(ui_mix_knob(&uc, 2, 1, 1) == 1 &&
                  k2p.track[0].send_a > before + 0.08f,
                  "K2 MIX Shift+turn is the 10% step on the same cell");
        }
        {
            int inert = 1;
            float sa_before = s_k2m.sa, sb_before = s_k2m.sb;
            float pan_before = s_k2m.pan;

            for (int k = 5; k < 15; k++) {
                if (ui_mix_knob(&uc, k, 1, 0) != 0) inert = 0;
                if (ui_mix_knob(&uc, k, -1, 1) != 0) inert = 0;
            }
            check(inert && s_k2m.sa == sa_before &&
                  s_k2m.sb == sb_before && s_k2m.pan == pan_before,
                  "K2 MIX every other knob is inert (K5 TEMPO included)");
        }
        /* W-16: K5 switches the track's sends between PRE and POST fader. */
        check(ui_mix_knob(&uc, 4, 1, 0) == 1 && k2p.track[0].send_post == 1u,
              "K2 MIX K5 up = sends POST fader");
        check(ui_mix_knob(&uc, 4, -1, 0) == 1 && k2p.track[0].send_post == 0u,
              "K2 MIX K5 down = sends PRE fader");
        ui_mix_knob_map(&uc, 1, k2slots);
        check(strcmp(k2slots[0].label, "VOL") == 0 &&
              strcmp(k2slots[1].label, "PAN") == 0 &&
              strcmp(k2slots[2].label, "SEND A") == 0 &&
              strcmp(k2slots[3].label, "SEND B") == 0,
              "K2 MIX Shift board is the same four cells");

        /* SOUND is the knob board: its own map fills the slots.  The sample
         * engine's PLAY & CHOP page (page 2) has the waveform on row 1 (K0..K4
         * blank) and 10 knobs on rows 2-3 (K5..K14), freeing K5 from TEMPO. */
        k2p.track[0].engine = (uint8_t)engine_type_find("sample");
        uc.page = 2;
        ui_sound_knob_map(&uc, k2slots);
        int has_sound_slot = 0;
        for (int k = 5; k < 15; k++) {
            if (k != 5 && k2slots[k].mapped) { has_sound_slot = 1; break; }
        }
        check(strcmp(k2slots[10].label, "SAMPLE") == 0 &&
              strcmp(k2slots[5].label, "START") == 0 && has_sound_slot,
              "K2 SOUND board populates PLAY & CHOP engine cells");

        /* Highlight follow: every mapped slot has either a valid row field or
         * is explicitly marked "no row" (field == -1). */
        {
            int max_row;

            /* 1. STEP lock & STEP brush: every cell is its own field, so
             * A/B and the encoder highlight always land on the turned knob. */
            k2st.mode = UI_MODE_STEP;
            step_lane_init();
            step_lane_enter(0, proj_pattern(&k2p, 0, 0));
            (void)step_lane_select(0, 0, 0);
            max_row = composer_nav_row_count(&k2st, 0);
            ui_step_knob_map(&uc, 0, k2slots);
            {
                int step_held_ok = (max_row == 15);

                for (int k = 0; k < 15; k++) {
                    if (!k2slots[k].mapped || k2slots[k].field != k)
                        step_held_ok = 0;
                }
                check(step_held_ok &&
                      strcmp(k2slots[5].label, "RATCHET") == 0,
                      "K2 STEP lock maps all fifteen cells, one field each");
            }
            step_lane_clear_selection(0);
            ui_step_knob_map(&uc, 0, k2slots);
            {
                int step_brush_ok = 1;

                for (int k = 0; k < 15; k++) {
                    if (!k2slots[k].mapped || k2slots[k].field != k)
                        step_brush_ok = 0;
                }
                check(step_brush_ok &&
                      strcmp(k2slots[9].label, "STEPS") == 0 &&
                      strcmp(k2slots[14].label, "PLAYHEAD") == 0,
                      "K2 STEP brush maps ZOOM/STEPS/PLAYHEAD in place");
            }

            /* 4. AUTOM: four live cells, field = the page's encoder row. */
            k2st.mode = UI_MODE_AUTOM;
            max_row = composer_nav_row_count(&k2st, 0);
            ui_autom_knob_map(&uc, 0, k2slots);
            {
                int autom_ok = (max_row == 5);
                int live = 0;

                for (int k = 0; k < 15; k++) {
                    if (!k2slots[k].mapped) continue;
                    live++;
                    if (k2slots[k].field < 0 || k2slots[k].field >= max_row)
                        autom_ok = 0;
                }
                check(autom_ok && live == 4 &&
                      k2slots[1].field == 0 && k2slots[2].field == 1 &&
                      k2slots[3].field == 2 && k2slots[4].field == 4,
                      "K2 AUTOM maps LANE/DEST/RES/LENGTH to their rows");
            }
            check(!k2slots[0].mapped && !k2slots[5].mapped &&
                  !k2slots[6].mapped && !k2slots[7].mapped &&
                  strcmp(k2slots[4].label, "LENGTH") == 0,
                  "K2 AUTOM has no VOL/TEMPO/LOCK/DEFAULT knobs");

            /* LENGTH is pattern-global: a turn adds/removes a bar. */
            {
                uint32_t before = pat->length;

                check(ui_autom_knob(&uc, 4, 1, 0) == 1 &&
                      pat->length == before + PROJ_BAR_TICKS,
                      "K2 AUTOM LENGTH right turn adds a bar");
                check(ui_autom_knob(&uc, 4, -1, 0) == 1 &&
                      pat->length == before,
                      "K2 AUTOM LENGTH left turn removes it");
            }

            /* 5. MIX: five rows, VOL / PAN / SEND A / SEND B / SEND FADER,
             * field = row; the Shift board is the same picture (10% step). */
            k2st.mode = UI_MODE_MIX;
            max_row = composer_nav_row_count(&k2st, 0);
            ui_mix_knob_map(&uc, 0, k2slots);
            check(max_row == 5 &&
                  k2slots[0].mapped && k2slots[0].field == 0 &&
                  k2slots[1].mapped && k2slots[1].field == 1 &&
                  k2slots[2].mapped && k2slots[2].field == 2 &&
                  k2slots[3].mapped && k2slots[3].field == 3 &&
                  k2slots[4].mapped && k2slots[4].field == 4,
                  "K2 MIX slots are rows 0..4 (VOL/PAN/SEND A/B/SEND FADER)");
            {
                int mix_ok = 1;

                for (int k = 5; k < 15; k++)
                    if (k2slots[k].mapped) mix_ok = 0;
                check(mix_ok, "K2 MIX slots 5..14 are unmapped (4 is SEND FADER)");
            }
            ui_mix_knob_map(&uc, 1, k2slots);
            check(k2slots[0].mapped && k2slots[0].field == 0 &&
                  k2slots[3].mapped && k2slots[3].field == 3,
                  "K2 MIX Shift board is the same four cells");

            /* 6. SOUND board (generic engine, page 1; the frame fills
             * K0/K5 on every non-core page) */
            k2p.track[0].engine = (uint8_t)engine_type_find("sample");
            uc.page = 1;
            ui_sound_knob_map(&uc, k2slots);
            ui_frame_knob_fill(&uc, 0, k2slots);
            int sound_ok = (k2slots[0].field == -1 && k2slots[5].field == -1);
            for (int k = 1; k < 15; k++) {
                if (k != 5 && k2slots[k].mapped && k2slots[k].field < 1) sound_ok = 0;
            }
            check(sound_ok, "K2 SOUND board maps cell index field >= 1");
        }
        ui_knobs_attach(NULL);
    }

    /* Wake-path counters & 0x42 packing.  The step rules themselves live in
     * app_knobs.c; here the recorded wakes are fed straight to the keeper.
     * Touching a knob no longer wakes it, so the retired touch/stuck words
     * must stay zero while the step words and summary still arrive. */
    {
        composer_knob_wake_stats_t ws;
        volatile uint32_t misc[4] = { 0u, 0u, 0u, 0u };

        composer_knob_wake_stats_init(&ws);
        composer_knob_wake_record(&ws, 2);
        composer_knob_wake_record(&ws, 11);

        composer_knob_wake_pack_0x42(&ws, misc);
        check(((misc[1] >> (2 * 2)) & 3u) == 1u &&
              ((misc[1] >> (11 * 2)) & 3u) == 1u &&
              misc[0] == 0u && misc[2] == 0u &&
              (misc[3] & 0xFFu) == 0u &&
              ((misc[3] >> 8) & 0xFFu) == 2u &&
              ((misc[3] >> 16) & 0xFFu) == 0u &&
              ((misc[3] >> 24) & 0xFu) == 11u &&
              ((misc[3] >> 28) & 0x3u) == 2u &&
              ((misc[3] >> 30) & 1u) == 0u &&
              ((misc[3] >> 31) & 1u) == 1u,
              "0x42 keeps its layout: step wakes only, touch words zero");
    }

    /* Screen-key map. */
    {
        /* One Shift map for the five screen keys. */
        check(COMPOSER_HAS_SHIFT_MAP == 1,
              "D14: the screen-key Shift map exists");
#if COMPOSER_HAS_SHIFT_MAP
        check(composer_skey_action(0, 0) == COMPOSER_SKEY_HL_PREV &&
              composer_skey_action(0, 1) == COMPOSER_SKEY_HL_PREV,
              "A/B always move the highlight, with or without Shift");
        check(composer_skey_action(1, 0) == COMPOSER_SKEY_HL_NEXT &&
              composer_skey_action(1, 1) == COMPOSER_SKEY_HL_NEXT,
              "B mirrors A");
        check(composer_skey_action(2, 0) == COMPOSER_SKEY_TRANSPORT &&
              composer_skey_action(2, 1) == COMPOSER_SKEY_TRANSPORT,
              "PLAY is transport; Shift+PLAY has no record alias");
        check(composer_skey_action(3, 0) == COMPOSER_SKEY_PAGE_PREV &&
              composer_skey_action(3, 1) == COMPOSER_SKEY_PAGE_PREV,
              "PREV and Shift+PREV are both page-prev (Shift goes home)");
        check(composer_skey_action(4, 0) == COMPOSER_SKEY_PAGE_NEXT &&
              composer_skey_action(4, 1) == COMPOSER_SKEY_PAGE_NEXT,
              "D14: NEXT pages with and without Shift");
#endif
    }

    /* STEP held knob map + FILL condition LEDs. */
    {
        static proj_project_t se_proj;
        static composer_ui_state_t se_st;
        proj_pattern_t *se_pat = &se_proj.track[0].pattern[0];
        ui_ctx_t se_uc;
        ui_knob_slot_t se_slots[15];

        memset(&se_proj, 0, sizeof se_proj);
        composer_ui_state_init(&se_st);
        proj_pattern_set_length(se_pat, 16u * PROJ_STEP_TICKS);
        check(tc_add_step(se_pat, 0u, 60) == 0,
              "step edit full: add initial note");

        /* STEP held knob map maps lock slot to field 10..17 when present. */
        {
            ui_knob_env_t se_env;
            memset(&se_env, 0, sizeof se_env);
            se_env.st = &se_st;
            memset(&se_uc, 0, sizeof se_uc);
            se_uc.p = &se_proj;
            se_uc.track = 0;
            se_st.mode = UI_MODE_STEP;
            step_lane_init();
            step_lane_enter(0, se_pat);
            (void)step_lane_select(0, 0, 0);
            ui_knobs_attach(&se_env);
            ui_step_knob_map(&se_uc, 0, se_slots);
            check(se_slots[0].mapped && strcmp(se_slots[0].label, "NOTE") == 0 &&
                  se_slots[14].mapped && se_slots[8].field == 8,
                  "step edit full: the lane board maps all fifteen cells");
            ui_knobs_attach(NULL);
        }

        /* A lane step lights its lane pad; the retired performance-fill
         * layer is gone. */
        {
            uint8_t led_d4[8][20][3];

            proj_pattern_clear(se_pat);
            check(tc_add_step(se_pat, 0u, 60) == 0, "D4: add a step");
            step_lane_invalidate();
            step_lane_enter(0, se_pat);
            step_lane_publish(&se_st, 0, -1);
            check((se_st.step_grid_mask[0] & 1u) != 0u,
                  "D4: a lane step lights its lane pad");
            composer_render_leds(&se_st, led_d4);
            {
                uint8_t lc[3];

                composer_lane_colour(0, lc);
                check(led_d4[0][0][0] == (uint8_t)((lc[0] * 3 + 2) / 4) &&
                      led_d4[0][0][1] == (uint8_t)((lc[1] * 3 + 2) / 4) &&
                      led_d4[0][0][2] == (uint8_t)((lc[2] * 3 + 2) / 4),
                      "D4: the lane pad takes its lane's colour");
            }
        }

        /* The picker hides the legacy 'drums' alias (idx 2) and labels
         * the live drum engine DRUMS. */
        {
            int cnt = composer_picker_engine_count();
            int d2 = engine_type_find("drums2");
            int saw_drums2 = 0;
            int pick;

            check(cnt == engine_type_count(),
                  "D6: the picker lists every engine");
            for (int pi = 0; pi < cnt; pi++) {
                int et = composer_picker_engine_at(pi);

                if (et == d2) {
                    saw_drums2 = 1;
                    check(strcmp(composer_engine_display_name(et), "drums") == 0,
                          "D6: drums2 presents as DRUMS");
                }
            }
            check(saw_drums2, "D6: the picker includes drums2");
            pick = composer_picker_engine_index(d2);
            check(composer_picker_engine_at(pick) == d2,
                  "D6: drums2 sits at its own cursor");
        }
    }

    /* The MIX PAN readout moves with one encoder detent. */
    {
        check(COMPOSER_HAS_MIX_PAN_TEXT == 1,
              "D6: the MIX pan text helper exists");
#if COMPOSER_HAS_MIX_PAN_TEXT
        char ps0[8], ps1[8];

        composer_pan_text(0.0f, ps0, sizeof ps0);
        composer_pan_text(0.01f, ps1, sizeof ps1);
        check(strcmp(ps0, "C") == 0 && strcmp(ps1, "R1") == 0,
              "D6: one detent moves PAN from C to R1");
        composer_pan_text(-1.0f, ps0, sizeof ps0);
        composer_pan_text(1.0f, ps1, sizeof ps1);
        check(strcmp(ps0, "L100") == 0 && strcmp(ps1, "R100") == 0,
              "D6: PAN reads L100 .. C .. R100");
#endif
    }

    test_nav_cell_table();

    /* Bug 6: live filter autom labels, sequential slot allocation + full guard,
     * and live note recording into STEP lanes. */
    {
        char fbuf[24];
        static proj_pattern_t rpat;
        composer_ui_state_t rst;
        uint32_t qtick = 0u;
        int i;

        composer_autom_dest_label(0, PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_CUTOFF,
                                  fbuf, sizeof fbuf);
        check(strcmp(fbuf, "FILTER CUTOFF") == 0,
              "Bug 6: filter cutoff autom label is FILTER CUTOFF");
        composer_autom_dest_label(0, PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_ROUTE,
                                  fbuf, sizeof fbuf);
        check(strcmp(fbuf, "FILTER ROUTING") == 0,
              "Bug 6: filter route autom label is FILTER ROUTING");

        memset(&rpat, 0, sizeof rpat);
        (void)proj_pattern_set_length(&rpat, PROJ_BAR_TICKS);
        for (i = 0; i < PROJ_LANES; i++) {
            int idx = proj_lane_add(&rpat, PROJ_DEST_ENGINE, (uint16_t)i);
            check(idx == i, "Bug 6: proj_lane_add allocates next empty slot");
        }
        check(proj_lane_add(&rpat, PROJ_DEST_LEVEL, 0u) == -1,
              "Bug 6: proj_lane_add returns -1 when all 16 slots are full");
        check(rpat.lane[0].used && rpat.lane[0].kind == PROJ_DEST_ENGINE &&
              rpat.lane[0].addr == 0u,
              "Bug 6: full guard preserves existing lanes");

        composer_ui_state_init(&rst);
        rst.rec_quantise = 0u;
        seq_lane_pattern_defaults(&rpat.lanes);
        check(composer_rec_live_note_on(&rst, &rpat, PROJ_STEP_TICKS * 3u,
                                        60u, 100u, &qtick) == 0,
              "Bug 6: live note records into pattern");
        {
            const seq_lane_step_t *lc = seq_lane_cell_const(&rpat.lanes, 0, 3);
            check(lc && (lc->flags & SEQ_LANE_FLAG_ON) && lc->note == 60u,
                  "Bug 6: recorded note lands in STEP lane step 3");
        }
    }

    /* Regression: STEP CLEAR and STEP RANDOMIZE -> UNDO/REDO with live
     * session clip mirror attached (seq_lane_set_source active). */
    {
        static ses_t ses;
        proj_project_t *p = proj_get();
        proj_pattern_t *pat;
        composer_ui_state_t st;
        int tr = 0;
        char lbl[24];

        proj_init(p);
        composer_undo_init();
        step_lane_init();
        composer_ui_state_init(&st);
        ses_init(&ses);
        proj_set_session(&ses);

        pat = proj_pattern(p, 0, (int)p->track[0].active);
        step_lane_enter(0, pat);

        /* 1) RANDOMIZE -> UNDO -> REDO from empty live clip. */
        composer_undo_push(0, (int)p->track[0].active, pat, 101u, "RANDOMIZE");
        check(gen_board_step_randomize_seeded(0, pat, 0, 0, 12345u,
                                              NULL, NULL) > 0,
              "live session: STEP RANDOMIZE places notes");
        check(proj_pattern_has_lanes(pat) == 1,
              "live session: randomized pattern has live lane notes");
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "live session: UNDO after STEP RANDOMIZE succeeds");
        check(proj_pattern_has_lanes(pat) == 0,
              "live session: UNDO after STEP RANDOMIZE removes all random notes");
        step_lane_invalidate();
        step_lane_enter(0, proj_pattern(p, 0, (int)p->track[0].active));
        step_lane_publish(&st, 0, -1);
        {
            uint16_t any_mask = 0u;
            for (int l = 0; l < STEP_LANES; l++) any_mask |= st.step_grid_mask[l];
            check(any_mask == 0u,
                  "live session: published step grid is empty after UNDO");
        }
        check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "live session: REDO after UNDO restores random notes");
        check(proj_pattern_has_lanes(pat) == 1,
              "live session: random notes are back after REDO");

        /* 2) CLEAR -> UNDO -> REDO on 16-step live clip. */
        pat = proj_pattern(p, 0, (int)p->track[0].active);
        composer_undo_push(0, (int)p->track[0].active, pat, 0u, "CLEAR");
        proj_pattern_clear_steps(pat);
        check(proj_pattern_has_lanes(pat) == 0,
              "live session: CLEAR empties all page-0 steps in live clip");
        step_lane_invalidate();
        step_lane_enter(0, pat);
        step_lane_publish(&st, 0, -1);
        {
            uint16_t any_mask = 0u;
            for (int l = 0; l < STEP_LANES; l++) any_mask |= st.step_grid_mask[l];
            check(any_mask == 0u,
                  "live session: published step grid is empty after CLEAR");
        }
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
              "live session: UNDO after CLEAR succeeds");
        check(proj_pattern_has_lanes(pat) == 1,
              "live session: UNDO after CLEAR restores cleared steps");

        /* 3) Multi-page (32-step) CLEAR -> UNDO on live clip. */
        {
            ses_bank_t *sb = ses_active(&ses);
            int cidx = ses_clip_index(0, sb->live[0]);
            seq_lane_step_t *c0, *c1;

            check(ses_clip_resize(sb, cidx, 32, SEQ_LANE_ZOOM_16) == SES_OK,
                  "live session: resize clip to 32 steps");
            ses_live_sync(&ses);
            pat = proj_pattern(p, 0, (int)p->track[0].active);
            proj_pattern_clear_steps(pat);
            c0 = seq_lane_cell(&pat->lanes, 0, 3);
            c1 = seq_lane_cell(&pat->lanes, 1, 20);
            check(c0 != NULL && c1 != NULL,
                  "live session: page 0 and page 1 cells resolve");
            if (c0) { c0->flags = SEQ_LANE_FLAG_ON; c0->note = 48; }
            if (c1) { c1->flags = SEQ_LANE_FLAG_ON; c1->note = 67; }

            composer_undo_push(0, (int)p->track[0].active, pat, 0u, "CLEAR");
            proj_pattern_clear_steps(pat);
            check(proj_pattern_has_lanes(pat) == 0,
                  "live session: CLEAR empties 32-step live clip");
            check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
                  "live session: UNDO restores 32-step live clip");
            pat = proj_pattern(p, 0, (int)p->track[0].active);
            c0 = seq_lane_cell(&pat->lanes, 0, 3);
            c1 = seq_lane_cell(&pat->lanes, 1, 20);
            check(c0 && (c0->flags & SEQ_LANE_FLAG_ON) && c0->note == 48,
                  "live session: 32-step UNDO restores page 0 step 3");
            check(c1 && (c1->flags & SEQ_LANE_FLAG_ON) && c1->note == 67,
                  "live session: 32-step UNDO restores page 1 step 20");
        }

        proj_set_session(NULL);
        seq_lane_set_source(NULL, NULL);
    }

    /* Regression: MIX volume/pan/mute/solo, FILTER, SOUND, and grouped GEN
     * undo/redo restore the exact pre-edit project state. */
    {
        proj_project_t *p = proj_get();
        int tr = 0;
        char lbl[24];
        ui_ctx_t uctx;

        proj_init(p);
        composer_undo_init();
        composer_undo_set_clock(NULL);

        /* MIX level + mute undo/redo */
        p->track[0].level = 0.50f;
        p->track[0].muted = 0u;
        composer_undo_push_track(0, 0u, "LEVEL");
        p->track[0].level = 0.90f;
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              fabsf(p->track[0].level - 0.50f) < 1e-4f,
              "MIX LEVEL undo restores exact previous track level");
        check(composer_redo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              fabsf(p->track[0].level - 0.90f) < 1e-4f,
              "MIX LEVEL redo restores new track level");

        composer_undo_push_track(0, 0u, "MUTE");
        p->track[0].muted = 1u;
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              p->track[0].muted == 0u,
              "MIX MUTE undo restores unmuted state");

        /* FILTER undo */
        p->filter[0].v[0] = 40.0f;
        composer_undo_push_track(0, 0u, "FILTER");
        p->filter[0].v[0] = 85.0f;
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              fabsf(p->filter[0].v[0] - 40.0f) < 1e-4f,
              "FILTER undo restores previous cutoff");

        /* SOUND param undo (ui_sound_knob pushes before mutating) */
        memset(&uctx, 0, sizeof uctx);
        uctx.p = p;
        uctx.track = 0;
        p->track[0].engine = (uint8_t)engine_type_find("fm");
        ui_sound_enter(&uctx);
        ui_sound_set_preset_chosen(0, 1);
        uctx.page = 2;
        p->track[0].param[1] = 1.0f;
        (void)ui_sound_knob(&uctx, 0, 1, 0);
        check(fabsf(p->track[0].param[1] - 1.25f) < 1e-4f,
              "SOUND knob edit updates track param");
        check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1 &&
              fabsf(p->track[0].param[1] - 1.0f) < 1e-4f,
              "SOUND param undo restores exact pre-edit param value");

        /* Grouped GEN undo (TRACK + PATTERN with same group_id -> 1 undo) */
        p->track[0].ugen.seed = 42u;
        {
            proj_pattern_t *pat = proj_pattern(p, 0, 0);
            proj_pattern_clear_steps(pat);
            composer_undo_push_track(0, 777u, "RANDOMIZE");
            composer_undo_push(0, 0, pat, 777u, "RANDOMIZE");
            p->track[0].ugen.seed = 999u;
            seq_lane_cell(&pat->lanes, 0, 0)->flags = SEQ_LANE_FLAG_ON;
            check(composer_undo_apply(p, &tr, lbl, sizeof lbl) == 1,
                  "grouped GEN undo pops both TRACK and PATTERN in one step");
            check(p->track[0].ugen.seed == 42u && !proj_pattern_has_lanes(pat),
                  "grouped GEN undo restores both ugen.seed and empty pattern");
        }
    }

    /* midi-5: live recording near loop end with 1/32 quantise must wrap to
     * step 0 with negative nudge instead of growing a 16-step pattern to 17. */
    {
        static proj_pattern_t pat;
        composer_ui_state_t st;
        uint32_t nt = 0;
        const seq_lane_step_t *lc;

        memset(&pat, 0, sizeof pat);
        proj_pattern_clear(&pat);
        pat.lanes.zoom = SEQ_LANE_ZOOM_16;
        pat.length = 16u * PROJ_STEP_TICKS;
        composer_ui_state_init(&st);
        st.rec_quantise = REC_QUANT_32;
        st.rec_looper_active = 0;
        check(composer_rec_live_note_on(&st, &pat, 372u, 60u, 100u, &nt) == 0,
              "midi-5: live note-on at loop end succeeds");
        check(pat.lanes.steps == 16u,
              "midi-5: 16-step pattern stays 16 steps (not 17)");
        lc = seq_lane_cell_const(&pat.lanes, 0, 0);
        check(lc && (lc->flags & SEQ_LANE_FLAG_ON) && lc->note == 60u &&
              lc->nudge == -50,
              "midi-5: loop-end note wraps to step 0 with nudge=-50");
        check(composer_rec_live_note_off(&pat, nt, 60u, 48u) == 0,
              "midi-5: live note-off finds wrapped step 0");

        /* Zoom 1/8 + REC_QUANT_OFF at tick 744 (final half-step of 16x48=768). */
        proj_pattern_clear(&pat);
        pat.lanes.zoom = SEQ_LANE_ZOOM_8;
        pat.length = 16u * 48u;
        st.rec_quantise = REC_QUANT_OFF;
        check(composer_rec_live_note_on(&st, &pat, 744u, 64u, 100u, &nt) == 0,
              "midi-5: 1/8 zoom loop-end note-on succeeds");
        check(pat.lanes.steps == 16u,
              "midi-5: 1/8 zoom stays 16 steps (not 17)");
        lc = seq_lane_cell_const(&pat.lanes, 0, 0);
        check(lc && (lc->flags & SEQ_LANE_FLAG_ON) && lc->note == 64u &&
              lc->nudge == -50,
              "midi-5: 1/8 zoom wraps to step 0 with nudge=-50");
    }

    printf("%d composer checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
