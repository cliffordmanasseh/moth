/* RANDOMIZE / MUTATE: the strong definition of the
 * hook the PATTERNS button calls (plain = randomize, Shift = mutate).
 *
 * This file is the app glue: it names the current page, mixes the
 * deterministic seed, pushes the one undo snapshot the page needs and shows
 * the toast.  The actual page walk lives in randomize_engine.c, which is
 * plain C11 and host-tested.  Nothing here runs on the audio path. */

#include "composer_internal.h"
#include "mod_view.h"
#include "randomize_engine.h"
#include "step_lane.h"
#include "ui_mod.h"

/* One press counter per track, in SDRAM so it costs no SRAM.  It is UI
 * state, not project data: a reload restarts the sequence deterministically
 * (the determinism rule). */
static uint32_t s_rand_n[PROJ_TRACKS] UI_SDRAM;

/* The undo group of the press in flight.  A unique, non-zero group keeps the
 * new snapshot from being coalesced into the previous gesture, while the
 * command path's own group-0 pushes coalesce into it (one undo step). */
static uint32_t s_rand_gid;

static void rand_undo_pat(void *user, int track, uint32_t gid,
                          const char *label)
{
    (void)user;
    (void)gid;
    u3_push_undo_track(track, s_rand_gid ? s_rand_gid : 1u, label);
}

static void rand_undo_track(void *user, int track, uint32_t gid,
                            const char *label)
{
    (void)user;
    (void)gid;
    composer_undo_push_track(track, s_rand_gid ? s_rand_gid : 1u, label);
}

static void rand_undo_global(void *user, uint32_t gid, const char *label)
{
    (void)user;
    (void)gid;
    composer_undo_push_global(s_rand_gid ? s_rand_gid : 1u, label);
}

/* The frame's own board: the same map and turn dispatcher a hand uses, so
 * every page (SOUND, FILTER, MIX, MOD, FX, and any board added later) is
 * covered without this file knowing its cells. */
static int rand_map(ui_ctx_t *c, int shift, ui_knob_slot_t out[15])
{
    (void)c;
    u1_knob_mode_slots(shift, out);
    return 0;
}

static int rand_turn(ui_ctx_t *c, int knob, int delta_steps, int shift)
{
    (void)c;
    return u1_knob_mode_turn(knob, delta_steps, shift);
}

static int rand_mod_pin_set(int track, int pin, int src, int dest, int depth)
{
    return mod_view_send(MOD_CMD_PIN_SET, track, pin, src, dest, (float)depth)
        ? 0 : -1;
}

static const ui_rand_ops_t s_rand_ops = {
    .map = rand_map,
    .turn = rand_turn,
    .undo_pat = rand_undo_pat,
    .undo_track = rand_undo_track,
    .undo_global = rand_undo_global,
    .mod_pin_set = rand_mod_pin_set,
    .user = NULL
};

/* Deterministic seed = the project's stored seed for the track, the track
 * index and this track's press counter.  Same project + same press count =
 * the same page, on the PC and on the board. */
static uint32_t rand_seed_for(int track)
{
    proj_project_t *p = proj_get();
    proj_track_t *pt = p ? proj_track(p, track) : NULL;
    uint32_t base = (pt && pt->ugen.seed) ? pt->ugen.seed : 1u;

    s_rand_n[track]++;
    base ^= 0x52414E44u + (uint32_t)(track + 1) * 0x85EBCA6Bu;
    base ^= s_rand_n[track] * 0x9E3779B9u;
    base ^= base >> 15;
    base *= 0x2545F491u;
    base ^= base >> 13;
    return base ? base : 1u;
}

static ui_rand_page_t current_page(int *track, int *lane)
{
    u4_overlay_t ov = u4_active_overlay();

    *track = (g_track >= 0 && g_track < PROJ_TRACKS) ? g_track : 0;
    *lane = (int)g_u1.autom_lane;

    switch (ov) {
    case U4_OV_NONE:
        break;
    case U4_OV_MASTER:
        return UI_RAND_PAGE_FX;
    case U4_OV_PROJECT:
        return UI_RAND_PAGE_PROJECT;
    case U4_OV_MOD:
        /* MATRIX edits existing pins (depth only); KNOBS is the focused pin
         * plus the shown source's board through the real generic walker. */
        return ui_mod_page() == UI_MOD_PAGE_MATRIX ? UI_RAND_PAGE_MOD_MATRIX
                                                   : UI_RAND_PAGE_MOD;
    case U4_OV_TEXTENTRY:
        return UI_RAND_PAGE_NONE;
    default:
        return UI_RAND_PAGE_NONE;
    }
    switch (g_ui_ctx.mode) {
    case UI_MODE_SOUND:  return UI_RAND_PAGE_SOUND;
    case UI_MODE_FILTER: return UI_RAND_PAGE_FILTER;
    case UI_MODE_MIX:    return UI_RAND_PAGE_MIX;
    case UI_MODE_STEP:   return UI_RAND_PAGE_STEP;
    case UI_MODE_AUTOM:  return UI_RAND_PAGE_AUTOM;
    case UI_MODE_SESSION:
    case UI_MODE_SONG:   return UI_RAND_PAGE_SESSION;
    /* The five settings pages never randomize channels, clock, brightness
     * or system state. */
    case UI_MODE_MIDI:
    case UI_MODE_SYNC:
    case UI_MODE_RECSETUP:
    case UI_MODE_DISPLAY:
    case UI_MODE_SYSTEM: return UI_RAND_PAGE_SETTINGS;
    default:
        return UI_RAND_PAGE_NONE;
    }
}

static const char *page_name(ui_rand_page_t page)
{
    switch (page) {
    case UI_RAND_PAGE_SOUND:  return "SOUND";
    case UI_RAND_PAGE_FILTER: return "FILTER";
    case UI_RAND_PAGE_MIX:    return "MIX";
    case UI_RAND_PAGE_STEP:   return "STEP";
    case UI_RAND_PAGE_AUTOM:  return "AUTOM";
    case UI_RAND_PAGE_MOD:    return "MOD";
    case UI_RAND_PAGE_MOD_MATRIX: return "MOD MATRIX";
    case UI_RAND_PAGE_FX:     return "FX";
    default:                  return "";
    }
}

UI_SIZE void ui_randomize_page(ui_ctx_t *c, int mutate)
{
    ui_rand_page_t page;
    ui_rand_undo_t undo = UI_RAND_UNDO_NONE;
    int track = 0, lane = -1;
    uint32_t seed;

    if (!c) return;
    u4_sync_ui_ctx(0);
    page = current_page(&track, &lane);
    /* Session pages, SETTINGS and the project overlay never randomize. */
    if (page == UI_RAND_PAGE_SESSION || page == UI_RAND_PAGE_SETTINGS ||
        page == UI_RAND_PAGE_PROJECT || page == UI_RAND_PAGE_NONE)
        return;

    seed = rand_seed_for(track);
    s_rand_gid = seed;
    if (!ui_randomize_apply(c, page, mutate ? 1 : 0, track, lane, seed,
                            &s_rand_ops, &undo))
        return;

    /* The engine reported the one snapshot it pushed; refresh what the page
     * and the sequencer read, exactly as the old PATTERNS action did. */
    if (page == UI_RAND_PAGE_STEP) {
        u2_request_pat_sync(track);
        step_lane_publish(&g_u1, track, -1);
        led_frame_invalidate();
    } else if (page == UI_RAND_PAGE_AUTOM) {
        proj_pattern_t *pat = u2_active_pattern(track);

        if (pat)
            composer_autom_sync_view(&g_u1, pat, g_la.seq.tick);
        led_frame_invalidate();
    }
    proj_mark_dirty();
    g_ui_sent_sig = 0;
    u3_toast(mutate ? "MUTATED" : "RANDOMIZED", page_name(page));
}
