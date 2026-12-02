#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "ui/gfx.h"
#include "ui/theme.h"
#include "ui/bt/bt_common.h"

/* AUTOM: hero lane, four values (destination, resolution, mute, length) */
typedef struct {
    const char *track_num;    /* "AUTOM" */
    const char *context;      /* "T01" */
    bool playing;
    const char *lane_str;     /* "L03" */
    const char *lane_lbl;     /* "LANE" */
    bool lane_sel;            /* A/B on the lane: hero is white + underlined */
    const char *vals[4];      /* DEST, RES, MUTE, LENGTH */
    const char *lbls[4];
    int sel;                  /* 0..3 bottom value, -1 when lane_sel */
    int playhead_col;         /* 0..15, -1 */
    uint8_t curve_h[16];      /* 0 = no value, else 1..44 px */
} bt_autom_view_t;

/* 06: Mix */
typedef struct {
    const char *context;      /* "03 GLASS PAD" */
    bool playing;
    const char *level_val;    /* "−6.0" */
    const char *level_unit;   /* "dB" */
    const char *level_lbl;    /* "LEVEL" */
    uint8_t bar_h[16];        /* height in px (16..64) */
    int selected_track;       /* 0..15 (2 -> white bar) */
    uint16_t mute_mask;       /* bitmask of muted tracks (outline bar) */
    uint16_t sound_mask;      /* bitmask of tracks sounding (red tick below) */
    uint16_t solo_mask;
    uint16_t staged_mask;
    bool show_hl;
    int hl_idx;
    const char *hl_str;
    const char *knob_vals[4]; /* subtle right-side readout: VOL, PAN, SEND A, SEND B */
    bool sel_mute;            /* selected track's mute/solo for the key row */
    bool sel_solo;
    const char *state_str;    /* "MUTE"/"SOLO"/"MUTE SOLO" in the header */
} bt_mix_view_t;

void bt_render_autom(ui_dl_t *dl, const ui_theme_t *t, const bt_autom_view_t *v);
void bt_render_mix(ui_dl_t *dl, const ui_theme_t *t, const bt_mix_view_t *v);
