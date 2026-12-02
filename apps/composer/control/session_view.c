#include "session_view.h"
#include "ui_cmd.h"
#include "model/boundary.h"

#include <stdatomic.h>
#include <string.h>

/* The one session engine (model/session.c). */
extern ses_t g_ses;

#if defined(__arm__)
#define SESSION_VIEW_SDRAM __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define SESSION_VIEW_SDRAM
#endif

static session_view_t s_cache SESSION_VIEW_SDRAM;
static uint32_t s_cached_view_seq;
static uint32_t s_cached_bank_rev;
static uint8_t s_cached_deck;
static uint8_t s_cache_valid;

static uint8_t ticks_to_bars(uint32_t ticks)
{
    uint32_t bars = (ticks + SES_BAR_TICKS - 1u) / SES_BAR_TICKS;

    if (bars < 1u) bars = 1u;
    if (bars > 255u) bars = 255u;
    return (uint8_t)bars;
}

static void fill_from_model(void)
{
    ses_view_t v;
    const ses_bank_t *b;
    uint32_t vseq, rev;
    uint8_t deck;
    int t, c, p;

    s_cache_valid = 0u;
    deck = g_ses.active_deck & 1u;
    vseq = atomic_load_explicit(&g_ses.view_seq, memory_order_acquire);
    b = &g_ses.bank[deck];
    rev = b->rev;
    if (ses_view_snapshot(&g_ses, &v) != 0) return;

    memset(&s_cache, 0, sizeof s_cache);
    s_cache.active_deck = v.active_deck;
    s_cache.playing = v.running;
    s_cache.arm_swap = v.arm;
    s_cache.live_dirty = v.live_dirty;
    s_cache.active_pattern =
        v.live_pat >= 0 ? (uint8_t)v.live_pat : SESSION_NO_PATTERN;
    s_cache.queued_pattern = SESSION_NO_PATTERN;
    s_cache.active_slot = g_ses.tr.slot_pos < SESSION_SLOTS
        ? (uint8_t)g_ses.tr.slot_pos : 0;
    s_cache.loop_start = v.loop_start > 0u ? (uint8_t)(v.loop_start - 1u) : 0;
    s_cache.loop_end = v.loop_end > 0u ? (uint8_t)(v.loop_end - 1u) : 0;
    s_cache.play_mode = v.play_mode;
    s_cache.clip_quant = v.swap_quant <= SES_QUANT_PAT
        ? v.swap_quant : SES_QUANT_PAT;
    s_cache.song_quant = v.swap_quant;
    s_cache.pat_quant = v.pat_quant;
    s_cache.tail_mode = v.tail_mode;
    s_cache.tempo_sync = v.tempo_sync;
    s_cache.cue_slot = g_ses.tr.cue_slot;
    s_cache.pool_full = v.pool_full;
    s_cache.pool_used = v.pool_used;
    s_cache.pool_cap = v.pool_cap;
    s_cache.revision = (uint16_t)(v.tick ^ ((uint32_t)v.live_pat << 8) ^
                                  ((uint32_t)v.playing_slot << 3));

    for (t = 0; t < SESSION_TRACKS; t++) {
        int16_t pc = v.clip[t];
        int16_t qc = v.queued[t];

        /* playing[] is a clip index, queued[] is already a pad column. */
        s_cache.playing_clip[t] = pc >= 0
            ? (int8_t)ses_clip_column(pc) : -1;
        s_cache.queued_clip[t] = qc >= 0 ? (int8_t)qc : -1;
        s_cache.clip_rest[t] = v.track_state[t] == SES_TRK_STOPPED;
        s_cache.live_ptr[t] = b->live[t] >= 0 ? (uint8_t)b->live[t] : 0;
        for (c = 0; c < SESSION_CLIPS; c++) {
            const ses_clip_t *cl = &b->clip[t * SES_CLIPS_PER_TRACK + c];

            if (!cl->used) {
                s_cache.clip_bars[t][c] = 1u;
                continue;
            }
            s_cache.clip_used[t][c] = cl->used;
            s_cache.clip_end[t][c] = cl->end_mode;
            s_cache.clip_bars[t][c] = ticks_to_bars(ses_clip_ticks_c(cl));
        }
    }

    for (p = 0; p < SESSION_PATTERNS; p++) {
        const ses_pattern_t *pat = &b->pat[p];

        if (!pat->used) {
            s_cache.pattern_len_mode[p] = SES_LEN_LONGEST;
            s_cache.pattern_bars[p] = 1u;
            for (t = 0; t < SESSION_TRACKS; t++)
                s_cache.pattern_ptr[p][t] = -1;
            continue;
        }
        s_cache.pattern_used[p] = pat->used;
        s_cache.pattern_len_mode[p] = pat->len_mode;
        s_cache.pattern_anchor[p] = pat->anchor_trk;
        s_cache.pattern_bars[p] = ticks_to_bars(ses_pattern_ticks(b, pat));
        for (t = 0; t < SESSION_TRACKS; t++)
            s_cache.pattern_ptr[p][t] = pat->clip[t] >= 0
                ? (int8_t)pat->clip[t] : -1;
    }

    for (p = 0; p < SESSION_SLOTS; p++) {
        s_cache.slot_pat[p] = b->slot[p].pat >= 0
            ? (uint8_t)b->slot[p].pat : SESSION_SLOT_EMPTY;
        s_cache.slot_reps[p] = b->slot[p].reps;
    }

    if ((vseq & 1u) == 0u &&
        atomic_load_explicit(&g_ses.view_seq, memory_order_acquire) == vseq &&
        (g_ses.active_deck & 1u) == deck &&
        b->rev == rev) {
        s_cached_view_seq = vseq;
        s_cached_bank_rev = rev;
        s_cached_deck = deck;
        s_cache_valid = 1u;
    }
}

const session_view_t *session_view_get(void)
{
    uint8_t deck = g_ses.active_deck & 1u;
    uint32_t rev = g_ses.bank[deck].rev;
    uint32_t vseq = atomic_load_explicit(&g_ses.view_seq, memory_order_acquire);

    if (s_cache_valid && (vseq & 1u) == 0u &&
        vseq == s_cached_view_seq && rev == s_cached_bank_rev &&
        deck == s_cached_deck) {
        if (atomic_load_explicit(&g_ses.view_seq, memory_order_acquire) == vseq &&
            g_ses.bank[deck].rev == rev &&
            (g_ses.active_deck & 1u) == deck)
            return &s_cache;
    }
    fill_from_model();
    return &s_cache;
}

uint32_t session_view_ui_revision(void)
{
    ses_view_t v;
    uint32_t h = 2166136261u;
    uint8_t deck;
    int t;

    if (ses_view_snapshot(&g_ses, &v) != 0) return 0u;
    deck = v.active_deck & 1u;
    h = (h ^ g_ses.bank[deck].rev) * 16777619u;
    h = (h ^ ((uint32_t)deck | ((uint32_t)v.running << 1) |
              ((uint32_t)v.arm << 2) | ((uint32_t)v.live_dirty << 3) |
              ((uint32_t)v.standby_ready << 4) |
              ((uint32_t)v.pool_full << 5))) * 16777619u;
    h = (h ^ ((uint32_t)(uint16_t)v.live_pat |
              ((uint32_t)v.playing_slot << 16))) * 16777619u;
    h = (h ^ ((uint32_t)g_ses.tr.slot_pos |
              ((uint32_t)g_ses.tr.cue_slot << 8) |
              ((uint32_t)v.slot_rep_done << 16) |
              ((uint32_t)v.slot_reps << 24))) * 16777619u;
    h = (h ^ ((uint32_t)v.loop_start |
              ((uint32_t)v.loop_end << 16))) * 16777619u;
    h = (h ^ ((uint32_t)v.play_mode |
              ((uint32_t)v.swap_quant << 4) |
              ((uint32_t)v.pat_quant << 8) |
              ((uint32_t)v.tail_mode << 12) |
              ((uint32_t)v.tempo_sync << 16) |
              ((uint32_t)v.len_mode << 20) |
              ((uint32_t)v.anchor_trk << 24))) * 16777619u;
    h = (h ^ (uint32_t)v.pool_used) * 16777619u;
    h = (h ^ (uint32_t)(int32_t)(v.bpm * 100.0f)) * 16777619u;
    for (t = 0; t < SESSION_TRACKS; t++) {
        h = (h ^ ((uint32_t)(uint16_t)v.clip[t] |
                  ((uint32_t)(uint16_t)v.queued[t] << 16))) * 16777619u;
        h = (h ^ (uint32_t)v.track_state[t]) * 16777619u;
    }
    return h;
}

/* ------------------------------------------------- clip contents (read) --- */

int session_view_clip_info(int track, int clip, session_clip_info_t *out)
{
    const ses_bank_t *b = &g_ses.bank[g_ses.active_deck & 1u];
    const ses_clip_t *cl;

    if (out) memset(out, 0, sizeof *out);
    if (track < 0 || track >= SESSION_TRACKS || clip < 0 ||
        clip >= SESSION_CLIPS)
        return -1;
    cl = &b->clip[ses_clip_index(track, clip)];
    if (!cl->used || cl->steps == 0u) return -1;
    if (out) {
        out->used = 1u;
        out->end_mode = cl->end_mode;
        out->zoom = cl->zoom;
        out->steps = cl->steps;
        out->step_ticks = (uint16_t)seq_lane_zoom_ticks((int)cl->zoom);
    }
    return 0;
}

const seq_lane_step_t *session_view_clip_cell(int track, int clip, int lane,
                                              int step)
{
    const ses_bank_t *b = &g_ses.bank[g_ses.active_deck & 1u];

    if (track < 0 || track >= SESSION_TRACKS || clip < 0 ||
        clip >= SESSION_CLIPS)
        return NULL;
    return ses_clip_cell_const(b, ses_clip_index(track, clip), lane, step);
}

int session_view_pattern_pos(uint32_t *pos, uint32_t *len)
{
    uint32_t l = g_ses.tr.pat_len;
    uint32_t p;

    if (l == 0u) l = SES_BAR_TICKS;
    p = g_ses.tr.tick - g_ses.tr.pat_start;
    if (p >= 0x80000000u) p = 0u;          /* start not reached yet */
    if (pos) *pos = p % l;
    if (len) *len = l;
    return g_ses.tr.running ? 0 : -1;
}

int session_view_clip_step(int track, int clip)
{
    session_clip_info_t ci;
    uint32_t ticks, rel;

    if (!g_ses.tr.running || track < 0 || track >= SESSION_TRACKS)
        return -1;
    if (g_ses.tr.playing[track] != ses_clip_index(track, clip))
        return -1;
    if (session_view_clip_info(track, clip, &ci) != 0) return -1;
    ticks = (uint32_t)ci.steps * ci.step_ticks;
    if (ticks == 0u) return -1;
    rel = g_ses.tr.tick - g_ses.tr.clip_start[track];
    if (rel >= 0x80000000u) return -1;
    if (ci.end_mode == SESSION_END_STOP && rel >= ticks) return -1;
    return (int)((rel % ticks) / ci.step_ticks);
}

/* ------------------------------------------------------------- commands --- */

int session_view_send(const session_cmd_t *cmd)
{
    const session_view_t *v;
    int op, track, a, b;

    if (!cmd) return -1;
    v = session_view_get();
    op = cmd->op;
    track = -1;
    a = cmd->a;
    b = cmd->b;

    switch ((session_cmd_op_t)op) {
    case SESSION_CMD_CLIP_LAUNCH:
        track = cmd->a;
        return ui_cmd_session(UI_SES_CLIP_LAUNCH, track, cmd->b, 0);
    case SESSION_CMD_CLIP_STOP:
        track = cmd->a;
        return ui_cmd_session(UI_SES_CLIP_STOP, track, 0, 0);
    case SESSION_CMD_CLIP_DELETE:
        track = cmd->a;
        return ui_cmd_session(UI_SES_CLIP_DELETE, track, cmd->b, 0);
    case SESSION_CMD_CLIP_DUPLICATE:
        return ui_cmd_session(UI_SES_CLIP_DUPLICATE, -1, cmd->a, cmd->b);
    case SESSION_CMD_CLIP_NEW:
        track = cmd->a;
        return ui_cmd_session(UI_SES_CLIP_NEW, track, cmd->b, 0);
    case SESSION_CMD_CLIP_END:
        track = cmd->a;
        return ui_cmd_session(UI_SES_CLIP_END_MODE, track, cmd->b, cmd->c);
    case SESSION_CMD_CLIP_QUANT:
        return ui_cmd_session(UI_SES_SWAP_QUANT, -1, cmd->a, 0);
    case SESSION_CMD_SET_ANCHOR:
        if (cmd->a)
            return ui_cmd_session(UI_SES_PAT_ANCHOR, cmd->b, 0, 0);
        return ui_cmd_session(UI_SES_PAT_LEN_MODE, -1, SES_LEN_LONGEST, 0);
    case SESSION_CMD_CAPTURE:
        return ui_cmd_session(UI_SES_CAPTURE, -1,
                              cmd->a < 0 ? 0xFF : cmd->a, 0);
    case SESSION_CMD_PATTERN_SWITCH:
        return ui_cmd_session(UI_SES_PAT_QUEUE, -1, cmd->a, 0);
    case SESSION_CMD_PATTERN_DELETE:
        return ui_cmd_session(UI_SES_PAT_DELETE, -1, cmd->a, 0);
    case SESSION_CMD_PATTERN_DUPLICATE:
        return ui_cmd_session(UI_SES_PAT_DUPLICATE, -1, cmd->a, cmd->b);
    case SESSION_CMD_PATTERN_LEN:
        return ui_cmd_session(UI_SES_PAT_LEN_MODE, -1, cmd->b,
                              v->pattern_anchor[cmd->a]);
    case SESSION_CMD_PATTERN_ANCHOR:
        return ui_cmd_session(UI_SES_PAT_ANCHOR, cmd->b, 0, 0);
    case SESSION_CMD_PAT_QUANT:
        return ui_cmd_session(UI_SES_PAT_QUANT, -1, cmd->a, 0);
    case SESSION_CMD_SONG_STAMP:
        return ui_cmd_session(UI_SES_SLOT_STAMP, -1, cmd->a + 1,
                              (cmd->c << 8) | (cmd->b & 0xFF));
    case SESSION_CMD_SONG_CLEAR:
        return ui_cmd_session(UI_SES_SLOT_CLEAR, -1, cmd->a + 1, 0);
    case SESSION_CMD_SONG_LOOP_START:
        return ui_cmd_session(UI_SES_LOOP_RANGE, -1, cmd->a + 1,
                              v->loop_end + 1);
    case SESSION_CMD_SONG_LOOP_END:
        return ui_cmd_session(UI_SES_LOOP_RANGE, -1, v->loop_start + 1,
                              cmd->a + 1);
    case SESSION_CMD_SONG_PLAY_MODE:
        return ui_cmd_session(UI_SES_PLAY_MODE, -1, cmd->a, 0);
    case SESSION_CMD_SONG_CUE:
        return ui_cmd_session(UI_SES_CUE_SLOT, -1, cmd->a + 1, 0);
    case SESSION_CMD_SONG_SWAP_QUANT:
        return ui_cmd_session(UI_SES_SWAP_QUANT, -1, cmd->a, 0);
    case SESSION_CMD_SONG_TAIL:
        return ui_cmd_session(UI_SES_TAIL_MODE, -1, cmd->a, 0);
    case SESSION_CMD_SONG_TEMPO_SYNC:
        return ui_cmd_session(UI_SES_TEMPO_SYNC, -1, cmd->a, 0);
    case SESSION_CMD_SONG_ARM:
        if (cmd->a)
            return ui_cmd_session(UI_SES_ARM, -1, 1 - v->active_deck, 0);
        return ui_cmd_session(UI_SES_ARM, -1, v->active_deck, 1);
    default:
        break;
    }
    (void)a;
    (void)b;
    return -1;
}

/* ---------------------------------------------------------- test hooks --- */

static int test_sink(void *user, int op, int a, int b, int c, float value)
{
    int packed = (int)(value + 0.5f);
    int track = b;
    int rc;

    (void)user;
    if (op != UI_CMD_SESSION) return -1;
    switch (a) {
    case UI_SES_CLIP_LAUNCH:
        rc = ses_cmd_clip_launch(&g_ses, track, c, 1); break;
    case UI_SES_CLIP_STOP:
        rc = ses_cmd_clip_stop(&g_ses, track, 1); break;
    case UI_SES_CLIP_DELETE:
        rc = ses_cmd_clip_delete(&g_ses, track, c); break;
    case UI_SES_CLIP_DUPLICATE:
        rc = ses_cmd_clip_duplicate(&g_ses, c >> 7, c & 0x7F,
                                    packed >> 7, packed & 0x7F); break;
    case UI_SES_CLIP_NEW:
        rc = ses_cmd_clip_new(&g_ses, track, c, 1); break;
    case UI_SES_CLIP_END_MODE:
        rc = ses_cmd_clip_end_mode(&g_ses, track, c, packed); break;
    case UI_SES_CLIP_STEPS:
        rc = ses_cmd_clip_steps(&g_ses, track, c, packed); break;
    case UI_SES_CLIP_ZOOM:
        rc = ses_cmd_clip_zoom(&g_ses, track, c, packed); break;
    case UI_SES_CAPTURE:
        rc = ses_cmd_capture(&g_ses, c == 0xFF ? SES_NONE : c); break;
    case UI_SES_PAT_QUEUE:
        rc = ses_cmd_pattern_queue(&g_ses, c, 1); break;
    case UI_SES_PAT_DELETE:
        rc = ses_cmd_pattern_delete(&g_ses, c); break;
    case UI_SES_PAT_DUPLICATE:
        rc = ses_cmd_pattern_duplicate(&g_ses, c, packed); break;
    case UI_SES_PAT_LEN_MODE:
        rc = ses_cmd_pattern_len_mode(&g_ses, c, packed); break;
    case UI_SES_PAT_ANCHOR:
        rc = ses_cmd_pattern_anchor(&g_ses, track); break;
    case UI_SES_SLOT_STAMP:
        rc = ses_cmd_slot_stamp(&g_ses, c - 1, packed & 0xFF,
                                (packed >> 8) & 0xFF); break;
    case UI_SES_SLOT_CLEAR:
        rc = ses_cmd_slot_clear(&g_ses, c - 1); break;
    case UI_SES_LOOP_RANGE:
        rc = ses_cmd_loop_range(&g_ses, c - 1, packed - 1); break;
    case UI_SES_PLAY_MODE:
        rc = ses_cmd_play_mode(&g_ses, c); break;
    case UI_SES_CUE_SLOT:
        rc = ses_cmd_cue_slot(&g_ses, c - 1); break;
    case UI_SES_SWAP_QUANT:
        rc = ses_cmd_swap_quant(&g_ses, c); break;
    case UI_SES_PAT_QUANT:
        rc = ses_cmd_pat_quant(&g_ses, c); break;
    case UI_SES_TAIL_MODE:
        rc = ses_cmd_tail_mode(&g_ses, c); break;
    case UI_SES_TEMPO_SYNC:
        rc = ses_cmd_tempo_sync(&g_ses, c); break;
    case UI_SES_ARM:
        rc = ses_cmd_arm(&g_ses, (packed & 1) ? SES_NONE : c); break;
    case UI_SES_FOCUS:
        rc = ses_cmd_focus(&g_ses, track); break;
    default:
        return -1;
    }
    ses_view_publish(&g_ses);
    return rc;
}

void session_view_test_install_direct_sink(void)
{
    ui_cmd_set_sink(test_sink, NULL);
}

void session_view_test_reset(void)
{
    ses_init(&g_ses);
    fill_from_model();
}

#if !defined(__arm__)
/* Host tests and screenshots only: kept out of the board image. */
void session_view_test_seed_notes(void)
{
    static const uint8_t scale[8] = { 48, 50, 52, 55, 57, 60, 62, 64 };
    ses_bank_t *b = ses_active(&g_ses);
    int t, c, lane, st;

    for (t = 0; t < SESSION_TRACKS; t++) {
        for (c = 0; c < 6; c++) {
            int clip = ses_clip_index(t, c);
            int steps;

            if (!b->clip[clip].used) {
                (void)ses_clip_resize(b, clip, 32 + 16 * ((t + c) % 3),
                                      SEQ_LANE_ZOOM_16);
            }
            steps = b->clip[clip].steps;
            for (lane = 0; lane < 8; lane++) {
                for (st = 0; st < steps; st++) {
                    seq_lane_step_t *cell = ses_clip_cell(b, clip, lane, st);
                    unsigned h = (unsigned)(t * 131 + c * 31 + lane * 7 + st * 3);

                    if (!cell) continue;
                    if ((h % 5u) != 0u && !(lane == 0 && (st & 3) == 0))
                        continue;
                    cell->flags = SEQ_LANE_FLAG_ON;
                    cell->note = (uint8_t)(scale[lane] + 12 * (int)(h % 2u));
                    cell->velocity = 100;
                    cell->length = (uint8_t)((h % 3u) == 0u ? 180 : 80);
                }
            }
        }
    }
    for (t = 0; t < SESSION_TRACKS; t++) {
        b->pat[0].clip[t] = (int16_t)(t % 6);
        b->pat[2].clip[t] = (int16_t)((t + 2) % 6);
    }
    b->rev++;
}

void session_view_test_set_tick(uint32_t tick, int running)
{
    int t;

    g_ses.tr.running = (uint8_t)(running != 0);
    g_ses.tr.tick = tick;
    g_ses.tr.pat_start = 0u;
    for (t = 0; t < SESSION_TRACKS; t++) {
        g_ses.tr.clip_start[t] = 0u;
        if (g_ses.bank[g_ses.active_deck & 1u].live[t] >= 0)
            g_ses.tr.playing[t] = (int16_t)ses_clip_index(
                t, g_ses.bank[g_ses.active_deck & 1u].live[t]);
    }
    ses_view_publish(&g_ses);
}
#endif

void session_view_test_seed(void)
{
    static const uint8_t bars[16] = {
        4, 3, 2, 1, 3, 2, 4, 2, 1, 3, 2, 4, 1, 2, 3, 4
    };
    ses_bank_t *b;
    int t, c, p;

    ses_init(&g_ses);
    b = ses_active(&g_ses);

    for (t = 0; t < 8; t++) {
        for (c = 0; c < 6; c++) {
            int clip = ses_clip_index(t, c);
            int nbars = bars[(t + c) % 16];

            (void)ses_clip_resize(b, clip, nbars * 16, SEQ_LANE_ZOOM_16);
            b->clip[clip].end_mode =
                (uint8_t)((t == 4 && (c & 1)) ? SES_CLIP_STOP
                                              : SES_CLIP_LOOP);
        }
    }
    for (p = 0; p < 4; p++) {
        ses_pattern_t *pat = &b->pat[p];

        pat->used = 1;
        for (t = 0; t < 4 + (p & 1); t++)
            pat->clip[t] = (int16_t)((p + t) % 4);
        pat->len_mode = (uint8_t)(p == 1 ? SES_LEN_ANCHOR : SES_LEN_LONGEST);
        pat->anchor_trk = 0;
    }
    for (c = 0; c < SES_TRACKS; c++)
        b->live[c] = b->pat[0].clip[c];
    b->live_dirty = 1;

    for (p = 0; p < 4; p++) {
        b->slot[p].pat = (int16_t)p;
        b->slot[p].reps = (uint8_t)(p == 3 ? SES_REPS_INF : 2);
    }

    g_ses.tr.running = 0;
    g_ses.tr.pat_idx = 0;
    g_ses.tr.pat_len = ses_pattern_ticks(b, &b->pat[0]);
    g_ses.tr.slot_pos = 0;
    g_ses.tr.loop_start = 0;
    g_ses.tr.loop_end = SES_SLOTS - 1;
    g_ses.tr.play_mode = SES_PLAY_SONG;
    g_ses.tr.swap_quant = SES_QUANT_BAR;
    g_ses.tr.pat_quant = SES_PATQUANT_END;
    g_ses.tr.tail_mode = SES_TAIL_RING;
    g_ses.tr.tempo_sync = SES_SYNC_LOCK;
    g_ses.tr.cue_slot = 0;
    g_ses.tr.arm = SES_ARM_IDLE;
    for (t = 0; t < SES_TRACKS; t++) {
        /* playing[] holds a clip index (track * SES_CLIPS_PER_TRACK + col),
         * never a bare column: the views compare it with ses_clip_index(). */
        g_ses.tr.playing[t] = (b->live[t] >= 0)
            ? (int16_t)ses_clip_index(t, b->live[t]) : SES_NONE;
        g_ses.tr.queued[t] = -1;
        g_ses.tr.resting[t] = 0;
    }
    ses_view_publish(&g_ses);
    (void)ses_view_snapshot(&g_ses, &g_ses.view);
    s_cache.live_dirty = 1;
    fill_from_model();
}
