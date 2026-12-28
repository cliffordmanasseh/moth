/* LED frames: the main 8x16 pad frame (STEP lane grid, AUTOM, MIX).
 *
 * Moved verbatim out of main.c.  audio_priority_init() stays in main.c.
 */
#include "composer_internal.h"
#include "step_lane.h"
#include "ui_mod.h"

#ifdef SIM_BUILD
uint8_t g_sim_rgb[8][20][3];     /* last LED frame, read by the harness */
#endif

/* ------------------------------------------------------------------ LEDs --- */

/* Undo snapshot for a generator pass fired from the LED/control tick. */
UI_SIZE static void u1_gen_undo(void *user, const proj_pattern_t *pat)
{
    int tr = (int)(intptr_t)user;
    if (pat) u3_push_undo_pat(tr, pat, 0u, "GEN");
}

UI_SIZE void led_frame(void)
{
    /* Main-loop only.  Never kick an LED frame from the audio or SysTick
     * interrupt; libplay's frame start is not ISR-safe. */
    uint8_t rgb[8][20][3];
    int i, r, c;
    uint16_t sounding = 0;

    g_u1.playing = (uint8_t)(g_playing != 0);
    g_u1.rec_recording = (uint8_t)(g_playing && g_u1.rec_armed &&
                                   !g_u1.step_rec_active &&
                                   g_u1.rec_count_in_remaining == 0u);
    g_u1.track = g_track;
    g_u1.track_type = track_type();
    g_u1.blink_phase = (uint8_t)((hal_millis() / 250u) & 1u);

    for (i = 0; i < (int)g_engine.max_voices; i++) {
        const engine_voice_t *v = &g_engine.voices[i];

        if (!v->active || v->retiring || v->owner >= 16) continue;
        sounding |= (uint16_t)(1u << v->owner);
    }
    g_u1.track_sounding_mask = sounding;

    {
        proj_project_t *cur_proj = proj_get();

        /* Never hijack a PendSV CUE swap: cue_finish_main() adopts the cued
         * project without running project_v2_apply() live or wiping samples.
         * Load proj_get() before g_cue_swapped so a PendSV preemption between
         * the two reads cannot leak through. */
        if (cur_proj != g_ui_last_proj &&
            !atomic_load_explicit(&g_cue_swapped, memory_order_acquire)) {
            g_ui_last_proj = cur_proj;
            project_v2_apply();
            /* The project's level, not the audibility-gated engine volume. */
            for (i = 0; i < 16; i++)
                g_u1_trk_base_vol[i] = cur_proj->track[i].level;
            g_led_dirty = 1u;
        }
    }

    /* A generator track whose clip the control side grew fills again here
     * (the fill is not safe in the control interrupt). */
    for (i = 0; i < 16; i++) {
        if (!ses_live_take_refill(&g_ses, i)) continue;
        if (gen_board_refill(i, u2_active_pattern(i),
                             composer_is_sample_track(g_engine.tracks[i].type))) {
            u2_request_pat_sync(i);
            if (i == g_track) g_ui_sent_sig = 0;
            g_led_dirty = 1u;
        }
    }

    /* Service armed source handoffs and FREE-run seed advances on every
     * track, regardless of which track or screen is currently focused. */
    {
        static uint8_t s_gen_was_playing;
        int playing_now = g_playing != 0;

        if (playing_now || s_gen_was_playing) {
            s_gen_was_playing = (uint8_t)playing_now;
            for (i = 0; i < PROJ_TRACKS; i++) {
                int armed = playing_now ? gen_board_armed(i) : -1;
                gen_page_t *gp = gen_board_page(i);

                if (!playing_now || (armed < 0 && !gp->free_run)) {
                    gp->last_rel = -1;
                    gp->last_page = -1;
                    continue;
                }
                {
                    proj_pattern_t *tpat = u2_active_pattern(i);
                    int is_smp = composer_is_sample_track(
                        g_engine.tracks[i].type);

                    if (gen_board_service(i, u2_track_play_tick(i), 1,
                                          tpat, is_smp, u1_gen_undo,
                                          (void *)(intptr_t)i) >= 0) {
                        if (tpat) u2_request_pat_sync(i);
                        if (armed >= 0) proj_mark_dirty();
                        if (i == g_track) g_ui_sent_sig = 0;
                        g_led_dirty = 1u;
                    }
                }
            }
        }
    }

    static uint32_t s_idle_gen;
    static uint16_t s_idle_sounding;
    static uint8_t s_idle_mode, s_idle_ov, s_idle_track, s_idle_tt;
    static uint8_t s_idle_blink, s_idle_rec, s_idle_srec, s_idle_valid;
    uint8_t cur_ov = (uint8_t)u4_active_overlay();

    if (!g_playing && !g_led_dirty && s_idle_valid &&
        s_idle_gen == g_led_inval_gen &&
        s_idle_sounding == sounding &&
        s_idle_mode == (uint8_t)g_u1.mode &&
        s_idle_ov == cur_ov &&
        s_idle_track == (uint8_t)g_track &&
        s_idle_tt == (uint8_t)g_u1.track_type &&
        s_idle_blink == g_u1.blink_phase &&
        s_idle_rec == (uint8_t)g_u1.rec_armed &&
        s_idle_srec == (uint8_t)g_u1.step_rec_active) {
        return;
    }

#ifndef SIM_BUILD
    /* Skip rendering if the previous WS2812 DMA transfer is still in flight;
     * project swap, refill and GEN service above have already run, and
     * g_led_dirty stays set so the next pass transmits the update. */
    if (hal_ws2812_busy()) return;
#endif

    if (g_u1.mode == UI_MODE_STEP &&
        u1_frame_screen() == FRAME_SCREEN_STEP) {
        const proj_pattern_t *pat = u2_active_pattern(g_track);
        uint32_t ph_tick = u2_track_play_tick(g_track);

        step_lane_enter(g_track, (proj_pattern_t *)pat);
        u1_step_window_sync();
        step_lane_publish(&g_u1, g_track, g_playing ? (int)ph_tick : -1);
    } else if (g_u1.mode == UI_MODE_AUTOM &&
               u1_frame_screen() == FRAME_SCREEN_AUTOM) {
        const proj_pattern_t *pat = u2_active_pattern(g_track);
        if (g_playing && pat && pat->length > 0u) {
            int st = composer_autom_col_ticks(&g_u1, pat);
            uint32_t rel = g_la.seq.tick % pat->length;
            int pg = (int)(rel / (uint32_t)(st * 16));
            int pc = composer_autom_page_count(&g_u1, pat);
            if (pg < 0) pg = 0;
            if (pg >= pc) pg = pc - 1;
            g_u1.page = pg;
            g_u1.page_count = pc;
        }
        composer_autom_sync_view(&g_u1, pat, g_la.seq.tick);
    }

    switch ((u4_overlay_t)cur_ov) {
    /* FX owns 18/R6 and MOD owns 19/R3, so each overlay lights its own
     * pad.  PROJECT has no pad; the five settings pages are ordinary
     * column 18 modes and light themselves. */
    case U4_OV_MASTER:   g_u1.active_col_ov = UI_COL_DEST_OV_FX; break;
    case U4_OV_MOD:      g_u1.active_col_ov = UI_COL_DEST_OV_MOD; break;
    default:             g_u1.active_col_ov = UI_COL_DEST_NONE; break;
    }
    composer_render_leds(&g_u1, rgb);
    if (cur_ov == U4_OV_NONE &&
        (g_u1.mode == UI_MODE_SESSION || g_u1.mode == UI_MODE_SONG)) {
        /* SESSION (both pages) and SONG own the 8x16 grid and T01-T16 with
         * the spec's pad grammar; cols 18/19 keep the frame's mode LEDs. */
        u4_sync_ui_ctx(0);
        ui_session_rgb(&g_ui_ctx, rgb);
    } else {
        u4_mode_ops_t mops;
        if (u4_mode_ops(g_u1.mode, (u4_overlay_t)cur_ov, &mops) && mops.leds) {
            uint8_t led8x16[8][16];
            memset(led8x16, 0, sizeof led8x16);
            u4_sync_ui_ctx(0);
            mops.leds(&g_ui_ctx, led8x16);
            for (r = 0; r < 8; r++) {
                for (c = 0; c < 16; c++) {
                    uint8_t lv = led8x16[r][c];
                    if (!ui_led_is_lit(lv) ||
                        (ui_led_is_blink(lv) && !g_u1.blink_phase)) {
                        rgb[r][c][0] = 0;
                        rgb[r][c][1] = 0;
                        rgb[r][c][2] = 0;
                    } else if (u4_active_overlay() == U4_OV_MOD) {
                        /* MOD's three-state grammar: dim white pin, solid
                         * red focused pin, dashed (blink) muted pin.  The
                         * page's LED bytes carry only the state bits; the
                         * track palette is not used on this screen. */
                        if (ui_led_is_bright(lv)) {
                            rgb[r][c][0] = 64;
                            rgb[r][c][1] = 0;
                            rgb[r][c][2] = 0;
                        } else {
                            rgb[r][c][0] = 26;
                            rgb[r][c][1] = 26;
                            rgb[r][c][2] = 26;
                        }
                    } else {
                        uint8_t tc[3];
                        composer_track_colour(ui_led_colour(lv), tc);
                        if (!ui_led_is_bright(lv)) {
                            tc[0] = (uint8_t)(tc[0] >> 2);
                            tc[1] = (uint8_t)(tc[1] >> 2);
                            tc[2] = (uint8_t)(tc[2] >> 2);
                        }
                        rgb[r][c][0] = tc[0];
                        rgb[r][c][1] = tc[1];
                        rgb[r][c][2] = tc[2];
                    }
                }
            }
        }
    }
#ifdef SIM_BUILD
    memcpy(g_sim_rgb, rgb, sizeof rgb);        /* the simulator reads the frame back */
#endif
    {
        static uint8_t s_prev[8][20][3] UI_SDRAM;
        static uint8_t s_prev_valid;
        static int16_t s_prev_brt = -1;
        int brt = ui_settings_led_brt();
        int same = (s_prev_valid && s_prev_brt == (int16_t)brt &&
                    memcmp(s_prev, rgb, sizeof rgb) == 0);

        s_idle_gen = g_led_inval_gen;
        s_idle_sounding = sounding;
        s_idle_mode = (uint8_t)g_u1.mode;
        s_idle_ov = cur_ov;
        s_idle_track = (uint8_t)g_track;
        s_idle_tt = (uint8_t)g_u1.track_type;
        s_idle_blink = g_u1.blink_phase;
        s_idle_rec = (uint8_t)g_u1.rec_armed;
        s_idle_srec = (uint8_t)g_u1.step_rec_active;
        s_idle_valid = 1u;
        g_led_dirty = 0u;
        if (same) return;
        memcpy(s_prev, rgb, sizeof rgb);
        s_prev_brt = (int16_t)brt;
        s_prev_valid = 1u;
    }
    hal_leds_clear();
    for (r = 0; r < 8; r++) {
        for (c = 0; c < 20; c++) {
            hal_leds_set_pad(r, c, rgb[r][c][0], rgb[r][c][1], rgb[r][c][2]);
        }
    }
    hal_leds_show();
}

uint32_t g_led_inval_gen = 1u;
uint8_t g_led_dirty = 1u;


void led_frame_invalidate(void)
{
    if (++g_led_inval_gen == 0u) g_led_inval_gen = 1u;
    g_led_dirty = 1u;
}
