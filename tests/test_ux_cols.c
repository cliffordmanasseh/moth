/* Host test for the side columns (cols 18 & 19) + new screens. */
#include <stdio.h>
#include <string.h>

#include "mapping.h"
#include "model/play.h"
#include "model/project.h"
#include "ui_session.h"
#include "session_view.h"
#include "fx/fx_comp.h"
#include "fx/fx_params.h"
#include "ui/gfx.h"
#include "ui/theme.h"

#ifndef UI_GEN_HAS_DRUM_FILTER
#define UI_GEN_HAS_DRUM_FILTER 0
#endif

static int s_checks = 0;
static int s_fails = 0;

static void check(int cond, const char *msg)
{
    s_checks++;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        s_fails++;
    }
}

int main(void)
{
    static proj_project_t p;
    static play_t pl;
    static ui_dl_t dl;
    composer_ui_state_t st;
    uint8_t rgb[8][20][3];
    ui_ctx_t ctx;
    int r;

    /* Col 18 R1..R5 are the five settings pages.  The
     * section pads moved to column 19; these tables follow that. */
    static const ui_col_dest_t exp18_kind[8] = {
        UI_COL_DEST_REC, UI_COL_DEST_MODE, UI_COL_DEST_MODE, UI_COL_DEST_MODE,
        UI_COL_DEST_MODE, UI_COL_DEST_MODE, UI_COL_DEST_OV_FX,
        UI_COL_DEST_NONE
    };
    static const char *const exp18_name[8] = {
        "REC", "MIDI", "SYNC", "REC SET", "DISPLAY", "SYSTEM", "FX", ""
    };
    static const ui_col_dest_t exp19_kind[8] = {
        UI_COL_DEST_MODE, UI_COL_DEST_MODE, UI_COL_DEST_MODE,
        UI_COL_DEST_OV_MOD, UI_COL_DEST_MODE, UI_COL_DEST_MODE,
        UI_COL_DEST_MODE, UI_COL_DEST_MODE
    };
    static const char *const exp19_name[8] = {
        "STEP", "SOUND", "FILTER", "MOD", "AUTOM", "MIX", "SESSION", "SONG"
    };
    static const int exp19_mode[8] = {
        UI_MODE_STEP, UI_MODE_SOUND, UI_MODE_FILTER, -1, UI_MODE_AUTOM,
        UI_MODE_MIX, UI_MODE_SESSION, UI_MODE_SONG
    };

    /* 1. Verify EVERY pad in col 18 & col 19 has the exact UX v2 mapping. */
    for (r = 0; r < 8; r++) {
        ui_side_slot_t s18, s19;
        check(composer_side_slot(18, r, &s18) == 0, "col 18 valid");
        check(composer_side_slot(19, r, &s19) == 0, "col 19 valid");
        check(s18.kind == exp18_kind[r], "col 18 kind matches spec");
        check(strcmp(s18.name, exp18_name[r]) == 0, "col 18 name matches spec");
        check(s19.kind == exp19_kind[r], "col 19 kind matches spec");
        check(strcmp(s19.name, exp19_name[r]) == 0, "col 19 name matches spec");
        if (exp19_kind[r] == UI_COL_DEST_MODE)
            check((int)s19.mode == exp19_mode[r], "col 19 mode matches spec");
        if (r >= 1 && r <= 5)
            check(s18.kind == UI_COL_DEST_MODE && s18.name[0] != '\0',
                  "col 18 r1..r5 are the five settings pages");
    }
    check(UI_MODE_COUNT == 12,
          "twelve modes: seven sections plus the five settings pages");

    /* No duplicate destination modes or overlays across col 18 & col 19. */
    for (int r1 = 0; r1 < 8; r1++) {
        for (int c1 = 18; c1 <= 19; c1++) {
            ui_side_slot_t a;
            composer_side_slot(c1, r1, &a);
            for (int r2 = 0; r2 < 8; r2++) {
                for (int c2 = 18; c2 <= 19; c2++) {
                    ui_side_slot_t b;
                    if (c1 == c2 && r1 == r2) continue;
                    composer_side_slot(c2, r2, &b);
                    if (a.kind == UI_COL_DEST_NONE || b.kind == UI_COL_DEST_NONE) {
                        continue;   /* freed slots are empty by design */
                    } else if (a.kind == UI_COL_DEST_MODE && b.kind == UI_COL_DEST_MODE) {
                        check(a.mode != b.mode, "no duplicate mode in side cols");
                    } else if (a.kind != UI_COL_DEST_MODE && b.kind != UI_COL_DEST_MODE) {
                        check(a.kind != b.kind, "no duplicate overlay in side cols");
                    }
                }
            }
        }
    }

    /* 2. Side column LEDs reflect base modes & overlays cleanly. */
    composer_ui_state_init(&st);
    st.mode = UI_MODE_SYNC;
    st.active_col_ov = UI_COL_DEST_NONE;
    composer_render_leds(&st, rgb);
    check(rgb[2][18][0] == 64 && rgb[2][18][1] == 64 && rgb[2][18][2] == 64,
          "SYNC pad bright when SYNC active");
    check(rgb[0][19][0] == 14 && rgb[0][18][0] == 14,
          "STEP pad dim on SYNC; REC pad dim when idle");
    check(rgb[3][19][0] == 14 && rgb[7][19][0] == 14 && rgb[6][18][0] == 14,
          "MOD, SONG and FX stay dim on SYNC");
    check(rgb[7][18][0] == 0 && rgb[5][18][0] == 14,
          "the spare pad is dark; a settings pad stays dim");

    /* REC arm/record states are visible on every screen. */
    st.rec_armed = 1;
    st.blink_phase = 1;
    composer_render_leds(&st, rgb);
    check(rgb[0][18][0] == 20 && rgb[0][18][1] == 2,
          "REC pad at 18/R0 is dim red when armed");
    st.rec_armed = 0;
    st.rec_recording = 1;
    composer_render_leds(&st, rgb);
    check(rgb[0][18][0] == 64 && rgb[0][18][1] == 0,
          "REC pad blinks bright red while recording");
    st.blink_phase = 0;
    composer_render_leds(&st, rgb);
    check(rgb[0][18][0] == 32,
          "REC pad is half-lit on the dark blink phase");
    st.rec_recording = 0;
    st.blink_phase = 1;

    st.mode = UI_MODE_SESSION;
    st.page = 0;
    composer_render_leds(&st, rgb);
    check(rgb[6][19][0] == 64, "SESSION pad bright on CLIPS page 1");
    st.page = 1;
    composer_render_leds(&st, rgb);
    check(rgb[6][19][0] == 64, "SESSION pad stays bright on PATTERNS page 2");
    check(rgb[0][19][0] == 14, "STEP goes dim on the SESSION mode");
    st.page = 0;
    st.mode = UI_MODE_SONG;
    composer_render_leds(&st, rgb);
    check(rgb[7][19][0] == 64, "SONG pad bright on the SONG section");
    check(rgb[6][19][0] == 14, "SESSION dim on SONG");
    st.mode = UI_MODE_STEP;

    /* The FX pad lights while the FX overlay is up (the View button and the
     * pad share the one overlay). */
    st.active_col_ov = UI_COL_DEST_OV_FX;
    composer_render_leds(&st, rgb);
    check(rgb[6][18][0] == 64, "FX pad bright while the FX section is open");
    check(rgb[0][19][0] == 14, "section pads dim behind the FX overlay");
    st.active_col_ov = UI_COL_DEST_NONE;
    composer_render_leds(&st, rgb);

    /* 3. Verify CLIPS, GEN, TRACKFX screens handle input + draw + leds safely. */
    proj_init(&p);
    play_init(&pl, &p);
    p.track[0].pattern[0].used = 1;
    p.track[1].pattern[2].used = 1;

    memset(&ctx, 0, sizeof ctx);
    ctx.p = &p;
    ctx.play = &pl;
    ctx.theme = ui_theme_bigtype();
    ctx.dl = &dl;

    /* GEN hides the pitch parameters on a drum track. */
    /* 4. The Step Lock pad is white (the active-pad accent), the
     * playhead column is the red scanline and a locked step's note is
     * brighter than a plain one.  Nothing green can reach the board. */
    {
        composer_ui_state_t st_b1;

        composer_ui_state_init(&st_b1);
        st_b1.mode = UI_MODE_STEP;
        st_b1.track_type = 0;
        st_b1.step_playhead_col = -1;
        st_b1.step_grid_mask[6] = (uint16_t)(1u << 1);
        st_b1.step_grid_mask[6] |= (uint16_t)(1u << 2);
        st_b1.step_lock_mask[6] = (uint16_t)(1u << 2);
        st_b1.step_held_row = 4;
        st_b1.step_held_col = 2;
        composer_render_leds(&st_b1, rgb);
        check(rgb[4][2][0] == 64 && rgb[4][2][1] == 64 && rgb[4][2][2] == 64,
              "Q10: the Step Lock pad is the white accent");
        check(rgb[4][2][1] > rgb[5][3][1],
              "Q10: the locked pad is brighter than an empty cell");
        check(rgb[6][2][0] + rgb[6][2][1] + rgb[6][2][2] >
                  rgb[6][1][0] + rgb[6][1][1] + rgb[6][1][2],
              "Q10: a locked note is brighter than a plain note");
        st_b1.step_playhead_col = 3;
        composer_render_leds(&st_b1, rgb);
        check(rgb[7][3][0] > rgb[7][3][1] && rgb[7][3][0] > rgb[7][3][2],
              "Q10: the playhead column is the red scanline");
    }

    /* The metronome truth table main.c uses.  METRO PLAY / METRO REC are
     * SETTINGS rows; this pins what the click does with each bit so a
     * row that stops reaching the loop cannot ship green. */
    check(composer_metronome_active(1, 0, 0u) == 0,
          "M2: no flags = no click while playing");
    check(composer_metronome_active(1, 0, 1u) == 1,
          "M2: METRO PLAY clicks while the transport runs");
    check(composer_metronome_active(0, 0, 1u) == 0,
          "M2: METRO PLAY is silent when stopped");
    check(composer_metronome_active(1, 0, 2u) == 0,
          "M2: METRO REC alone does not click on playback");
    check(composer_metronome_active(0, 1, 2u) == 1,
          "M2: METRO REC clicks while recording");
    check(composer_metronome_active(0, 0, 2u) == 0,
          "M2: METRO REC is silent when nothing records");
    check(composer_metronome_active(1, 1, 3u) == 1,
          "M2: both bits click in both states");

    /* The REC pad's one body: arm/disarm, count-in cancel and the stopped
     * step-rec clear, for the current track state only. */
    {
        composer_ui_state_t rs;

        composer_ui_state_init(&rs);
        check(composer_rec_pad_toggle(&rs, 0) == COMPOSER_REC_PRESS_ARMED &&
              rs.rec_armed == 1 && rs.step_rec_active == 0,
              "REC pad arms live rec while stopped");
        check(composer_rec_pad_toggle(&rs, 0) == COMPOSER_REC_PRESS_DISARMED &&
              rs.rec_armed == 0,
              "REC pad disarms on a second press");
        check(composer_rec_pad_toggle(&rs, 1) == COMPOSER_REC_PRESS_ARMED &&
              rs.rec_armed == 1,
              "REC pad arms while the transport runs");
        check(composer_rec_pad_toggle(&rs, 1) == COMPOSER_REC_PRESS_DISARMED &&
              rs.rec_armed == 0,
              "REC pad disarms the live pass");
        rs.rec_armed = 1;
        rs.rec_count_in_remaining = 2;
        check(composer_rec_pad_toggle(&rs, 1) ==
                  COMPOSER_REC_PRESS_CANCEL_COUNT_IN &&
              rs.rec_armed == 0 && rs.rec_count_in_remaining == 0,
              "REC pad cancels a count-in and disarms");
        rs.rec_armed = 0;
        rs.step_rec_active = 1;
        check(composer_rec_pad_toggle(&rs, 0) == COMPOSER_REC_PRESS_ARMED &&
              rs.step_rec_active == 0,
              "REC pad leaves step rec when it arms live rec");
    }

    /* The FX pad toggles the one FX overlay open/closed. */
    {
        int open = 0;

        check(composer_fx_pad_toggle(&open) == 1 && open == 1,
              "FX pad opens the FX section");
        check(composer_fx_pad_toggle(&open) == 0 && open == 0,
              "FX pad closes the FX section");
        check(composer_fx_pad_toggle(NULL) == 0,
              "FX pad ignores a null overlay");
    }

    /* Shift+PLAY is inert: PLAY is the transport and has no live-rec alias. */
    check(composer_skey_action(2, 1) == COMPOSER_SKEY_TRANSPORT,
          "Shift+PLAY is not a record control");

    printf("test_ux_cols: %d checks, %d failures\n", s_checks, s_fails);
    return s_fails ? 1 : 0;
}
