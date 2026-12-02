#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "model/model.h"
#include "model/project.h"
#include "model/session.h"
#include "model/boundary.h"
#include "seq/persist.h"
#include "seq/seq.h"

static int checks;
static int failures;

#define CHECK(cond, msg) do {                                         \
    checks++;                                                         \
    if (!(cond)) {                                                    \
        failures++;                                                   \
        fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
    }                                                                 \
} while (0)

typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t pos;
} fake_reader_t;

static size_t fake_read_chunk(fake_reader_t *r, uint8_t *dst, size_t max_bytes)
{
    size_t left = r->len - r->pos;
    size_t n = left < max_bytes ? left : max_bytes;

    if (n > 0) {
        memcpy(dst, r->buf + r->pos, n);
        r->pos += n;
    }
    return n;
}

int main(void)
{
    proj_project_t *a = proj_get();
    seq_t seq_a;
    seq_config_t cfg;
    uint8_t *file_b;
    uint8_t *stage;
    size_t cap = sizeof(proj_project_t) + 65536u;
    size_t len_b, got, total = 0;
    fake_reader_t r;

    file_b = malloc(cap);
    stage = malloc(cap);
    CHECK(file_b && stage, "cue test buffers");
    if (!file_b || !stage) {
        free(file_b);
        free(stage);
        return 1;
    }

    seq_config_defaults(&cfg);
    seq_init(&seq_a, &cfg);

    /* Build project A (playing) at 105 BPM. */
    proj_init(a);
    a->tempo = 105.0f;
    seq_set_tempo(&seq_a, a->tempo);
    seq_start(&seq_a);
    seq_a.tick = 48;
    seq_a.frame = 2000;

    /* Build project B at 132 BPM and save it. */
    proj_init(proj_back());
    proj_back()->tempo = 132.0f;
    len_b = project_file_save(NULL, proj_back(), file_b, cap);
    CHECK(len_b > 0, "project B saved");

    /* Stream project B in 8 KB chunks via fake reader, then parse. */
    r.buf = file_b;
    r.len = len_b;
    r.pos = 0;
    while ((got = fake_read_chunk(&r, stage + total, 8192u)) > 0)
        total += got;
    CHECK(total == len_b, "fake reader streamed full file");

    CHECK(proj_bg_begin(stage, total) == 0, "proj_bg_begin succeeds");
    while (proj_bg_step(4096u) > 0) { }
    CHECK(proj_bg_done(), "proj_bg_step finishes");

    /* Active project is untouched until the bar. */
    CHECK(fabsf(proj_get()->tempo - 105.0f) < 1e-4f,
          "playing project untouched before bar");
    CHECK(proj_bg_try_swap_block(48u, 96u) == 0, "no swap mid-bar");
    CHECK(fabsf(proj_get()->tempo - 105.0f) < 1e-4f,
          "still playing A mid-bar");

    /* At/crossing the bar: swap and take B's tempo while the transport keeps
     * running (what the cue handler does with the swapped project). */
    CHECK(proj_bg_try_swap_block(PROJ_BAR_TICKS - 8u, PROJ_BAR_TICKS + 4u) == 1,
          "swap triggers on bar crossing");
    CHECK(fabsf(proj_get()->tempo - 132.0f) < 1e-4f,
          "proj_get() returns B after bar");
    seq_set_tempo(&seq_a, proj_get()->tempo);
    CHECK(seq_a.running == 1 && seq_a.tick == 48 && seq_a.frame == 2000,
          "sequencer transport kept running across swap");
    CHECK(seq_a.bpm_milli == 132000u, "sequencer took B's tempo");

    /* Corrupt file leaves playing project intact. */
    memset(stage, 0xFF, 64);
    CHECK(proj_bg_begin(stage, 64) != 0, "corrupt file rejected");
    CHECK(fabsf(proj_get()->tempo - 132.0f) < 1e-4f,
          "corrupt file leaves playing project intact");

    /* Session-aware cue swap tests (NOW quant, cue_slot fallback,
     * live re-attach, and TEMPO SYN LOCK vs SONG ramp). */
    {
        static ses_t s_ses;
        proj_project_t *p1;
        proj_project_t *p2;
        uint32_t ev;

        ses_init(&s_ses);
        p1 = proj_get();
        proj_init(p1);
        p1->tempo = 100.0f;
        ses_attach_project(&s_ses, p1);
        /* Deck 0 has S001 filled (by init_bank); start at tick 0. */
        CHECK(ses_transport_start(&s_ses, 0u) == SES_OK, "ses A started");
        s_ses.bpm = 100.0f;

        /* Stage project B with a session chunk whose arrangement only uses
         * S001 (cue_slot defaults to S017 = 16, which is empty in B). */
        p2 = proj_back();
        proj_init(p2);
        p2->tempo = 140.0f;
        ses_bank_defaults(&s_ses.bank[1], "SONG B", 140.0f);
        CHECK(ses_clip_resize(&s_ses.bank[1], 0, 16, SEQ_LANE_ZOOM_16) == SES_OK,
              "B clip C001 created");
        s_ses.bank[1].pat[0].used = 1u;
        s_ses.bank[1].pat[0].clip[0] = 0;
        s_ses.bank[1].slot[0].pat = 0;
        s_ses.bank[1].slot[0].reps = SES_REPS_INF;
        s_ses.bank[1].valid = 1u;
        s_ses.bank[1].defaults = 1u;
        atomic_store_explicit(&s_ses.standby_ready, 1u, memory_order_release);

        /* Prepare background project B load and verify proj_bg_try_swap_now()
         * swaps immediately mid-bar. */
        len_b = project_file_save(NULL, p2, file_b, cap);
        CHECK(len_b > 0, "project B2 saved");
        CHECK(proj_bg_begin(file_b, len_b) == 0, "proj_bg_begin B2");
        while (proj_bg_step(4096u) > 0) { }
        CHECK(proj_bg_done(), "proj_bg_step B2 done");
        CHECK(proj_bg_try_swap_now() == 1, "proj_bg_try_swap_now swaps mid-bar");
        CHECK(proj_get() == p2, "active project pointer flipped to B2");

        /* Handoff with default cue_slot=16 (empty in B2) falls back to S001
         * instead of stopping playback, and preserves LOCK tempo. */
        CHECK(ses_cmd_cue_slot(&s_ses, 16) == SES_OK, "cue_slot = S017");
        CHECK(ses_cmd_tempo_sync(&s_ses, SES_SYNC_LOCK) == SES_OK,
              "tempo sync LOCK");
        (void)ses_take_events(&s_ses);
        CHECK(ses_deck_handoff_now(&s_ses, 120u) == SES_OK,
              "ses_deck_handoff_now succeeds");
        ses_attach_project(&s_ses, proj_get());
        ev = ses_take_events(&s_ses);
        CHECK(s_ses.active_deck == 1u, "deck flipped to 1");
        CHECK(s_ses.tr.running == 1u, "transport keeps running on empty cue_slot");
        CHECK(s_ses.tr.slot_pos == 0u, "empty cue_slot fell back to S001");
        CHECK((ev & SES_EV_SONG_END) == 0u, "no spurious SONG_END");
        CHECK(s_ses.live.p == proj_get(), "ses.live attached to new project");
        CHECK(fabsf(ses_bpm(&s_ses) - 100.0f) < 1e-4f,
              "LOCK preserved outgoing BPM");

        /* Advancing past 1+ bars keeps playback running on the new project. */
        ses_transport_tick(&s_ses, 384u);
        ses_transport_tick(&s_ses, 768u);
        CHECK(s_ses.tr.running == 1u, "still running after 2 bars");

        /* SES_QUANT_NOW in ses_transport_tick fires armed handoff at once,
         * and TEMPO SYN = SONG ramps over SES_BAR_TICKS. */
        CHECK(ses_cmd_tempo_sync(&s_ses, SES_SYNC_SONG) == SES_OK,
              "tempo sync SONG");
        CHECK(ses_cmd_swap_quant(&s_ses, SES_QUANT_NOW) == SES_OK,
              "swap quant NOW");
        s_ses.bank[0].bpm = 128.0f;
        CHECK(ses_cmd_arm(&s_ses, 0) == SES_OK, "arm deck 0");
        ses_transport_tick(&s_ses, 800u);
        CHECK(s_ses.active_deck == 0u && s_ses.tr.arm == SES_ARM_IDLE,
              "SES_QUANT_NOW handoff runs immediately");
        CHECK(s_ses.tr.ramp_len == SES_BAR_TICKS,
              "SONG tempo sync started 1-bar ramp");
        for (uint32_t k = 1; k <= SES_BAR_TICKS + 1u; k++)
            ses_transport_tick(&s_ses, 800u + k);
        CHECK(fabsf(ses_bpm(&s_ses) - 128.0f) < 1e-3f,
              "SONG tempo sync reached target BPM after 1 bar");

        /* Whole-arrangement LOOP ON wraps from last filled slot back to S001,
         * while LOOP OFF stops at the end of the arrangement. */
        ses_init(&s_ses);
        CHECK(ses_clip_resize(&s_ses.bank[0], 0, 16, SEQ_LANE_ZOOM_16) == SES_OK,
              "loop test clip");
        s_ses.bank[0].pat[0].used = 1u;
        s_ses.bank[0].pat[0].clip[0] = 0;
        s_ses.bank[0].slot[0].pat = 0;
        s_ses.bank[0].slot[0].reps = 1u;
        s_ses.bank[0].slot[1].pat = 0;
        s_ses.bank[0].slot[1].reps = 1u;
        CHECK(ses_cmd_play_mode(&s_ses, SES_PLAY_LOOP) == SES_OK, "LOOP ON");
        CHECK(ses_transport_start(&s_ses, 0u) == SES_OK, "loop start S001");
        ses_transport_tick(&s_ses, SES_BAR_TICKS);
        CHECK(s_ses.tr.running == 1u && s_ses.tr.slot_pos == 1u,
              "advanced to S002");
        ses_transport_tick(&s_ses, SES_BAR_TICKS * 2u);
        CHECK(s_ses.tr.running == 1u && s_ses.tr.slot_pos == 0u,
              "LOOP ON wraps whole arrangement back to S001");
        CHECK(ses_cmd_play_mode(&s_ses, SES_PLAY_SONG) == SES_OK, "LOOP OFF");
        ses_transport_tick(&s_ses, SES_BAR_TICKS * 3u);
        ses_transport_tick(&s_ses, SES_BAR_TICKS * 4u);
        CHECK(s_ses.tr.running == 0u, "LOOP OFF stops after last slot");
    }

    /* A cue handoff never starts a stopped song transport, and the PAT swap
     * point follows the live pattern window, not one latched at cue time. */
    {
        static ses_t s_ses;

        ses_init(&s_ses);
        CHECK(ses_clip_resize(&s_ses.bank[0], 0, 16, SEQ_LANE_ZOOM_16) == SES_OK,
              "pat test clip A");
        s_ses.bank[0].pat[0].used = 1u;
        s_ses.bank[0].pat[0].clip[0] = 0;
        s_ses.bank[0].slot[0].pat = 0;
        s_ses.bank[0].slot[0].reps = SES_REPS_INF;
        ses_bank_defaults(&s_ses.bank[1], "SONG B", 120.0f);
        CHECK(ses_clip_resize(&s_ses.bank[1], 0, 16, SEQ_LANE_ZOOM_16) == SES_OK,
              "pat test clip B");
        s_ses.bank[1].pat[0].used = 1u;
        s_ses.bank[1].pat[0].clip[0] = 0;
        s_ses.bank[1].slot[0].pat = 0;
        s_ses.bank[1].slot[0].reps = SES_REPS_INF;
        s_ses.bank[1].valid = 1u;
        atomic_store_explicit(&s_ses.standby_ready, 1u, memory_order_release);

        /* Song transport explicitly stopped while the sequencer may still be
         * running: handoff swaps the deck but must not restart the song. */
        CHECK(ses_transport_start(&s_ses, 0u) == SES_OK, "song started");
        ses_transport_stop(&s_ses, 200u);
        CHECK(s_ses.tr.running == 0u && s_ses.tr.started == 1u,
              "song stopped");
        CHECK(ses_deck_handoff_now(&s_ses, 300u) == SES_OK,
              "handoff on stopped song");
        CHECK(s_ses.active_deck == 1u, "stopped handoff swapped deck");
        CHECK(s_ses.tr.running == 0u,
              "handoff does not start a stopped song transport");

        /* Never-started song stays never-started (first tick starts it). */
        ses_init(&s_ses);
        ses_bank_defaults(&s_ses.bank[1], "SONG B", 120.0f);
        CHECK(ses_clip_resize(&s_ses.bank[1], 0, 16, SEQ_LANE_ZOOM_16) == SES_OK,
              "idle test clip B");
        s_ses.bank[1].pat[0].used = 1u;
        s_ses.bank[1].pat[0].clip[0] = 0;
        s_ses.bank[1].slot[0].pat = 0;
        s_ses.bank[1].slot[0].reps = SES_REPS_INF;
        s_ses.bank[1].valid = 1u;
        atomic_store_explicit(&s_ses.standby_ready, 1u, memory_order_release);
        CHECK(ses_deck_handoff_now(&s_ses, 50u) == SES_OK,
              "handoff on idle song");
        CHECK(s_ses.tr.running == 0u && s_ses.tr.started == 0u,
              "handoff leaves an idle song idle");

        /* PAT boundary detection against the live pattern window. */
        ses_init(&s_ses);
        CHECK(ses_clip_resize(&s_ses.bank[0], 0, 16, SEQ_LANE_ZOOM_16) == SES_OK,
              "pat test clip");
        s_ses.bank[0].pat[0].used = 1u;
        s_ses.bank[0].pat[0].clip[0] = 0;
        s_ses.bank[0].slot[0].pat = 0;
        s_ses.bank[0].slot[0].reps = SES_REPS_INF;
        CHECK(ses_pat_boundary_crossed(&s_ses, 0u, 10u) == -1,
              "no live pattern -> -1 (BAR fallback)");
        CHECK(ses_transport_start(&s_ses, 0u) == SES_OK, "pat song started");
        {
            uint32_t len = s_ses.tr.pat_len;
            uint32_t t;

            CHECK(len > 0u && s_ses.tr.pat_start == 0u, "pattern window");
            CHECK(ses_pat_boundary_crossed(&s_ses, 10u, 20u) == 0,
                  "mid-pattern: no crossing");
            CHECK(ses_pat_boundary_crossed(&s_ses, len - 4u, len + 2u) == 1,
                  "crossing the pattern end detected");
            CHECK(ses_pat_boundary_crossed(&s_ses, len - 4u, len) == 1,
                  "landing exactly on the pattern end counts");
            /* Transport already advanced past the boundary this PendSV:
             * the crossing must still be seen via pat_start. */
            for (t = 1u; t <= len + 3u; t++)
                ses_transport_tick(&s_ses, t);
            CHECK(s_ses.tr.pat_start == len, "transport looped the pattern");
            CHECK(ses_pat_boundary_crossed(&s_ses, len - 2u, len + 3u) == 1,
                  "boundary already passed by transport is still detected");
            /* Cue armed in pattern 1, PAT chosen much later: a mid-pattern
             * window several loops on must not fire (the latched end from the
             * first loop is long past). */
            for (t = len + 4u; t <= len * 3u + len / 2u; t++)
                ses_transport_tick(&s_ses, t);
            CHECK(ses_pat_boundary_crossed(&s_ses, len * 3u + len / 2u - 4u,
                                           len * 3u + len / 2u) == 0,
                  "late PAT switch does not fire mid-pattern");
            CHECK(ses_pat_boundary_crossed(&s_ses, len * 4u - 1u,
                                           len * 4u + 1u) == 1,
                  "late PAT switch fires at the next real pattern end");
            /* Backward jump while the cue is pending (LOCATE back, or
             * STOP + START): prev is ahead of cur and must not wrap into a
             * false crossing. */
            CHECK(ses_pat_boundary_crossed(&s_ses, len * 3u + len / 2u,
                                           len * 3u + 10u) == 0,
                  "backward locate is not a pattern crossing");
            CHECK(ses_transport_start(&s_ses, 0u) == SES_OK,
                  "song restarted at 0");
            CHECK(ses_pat_boundary_crossed(&s_ses, len * 3u + len / 2u,
                                           5u) == 0,
                  "STOP + START rewind is not a pattern crossing");
            CHECK(ses_pat_boundary_crossed(&s_ses, 5u, len + 1u) == 1,
                  "after the rewind the next real pattern end fires");
        }
    }

    free(file_b);
    free(stage);
    printf("test_cue: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
