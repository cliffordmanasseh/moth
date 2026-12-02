/* Combined 32-voice + all-FX + generators stress.
 *
 * This is the audio-side worst case: sixteen tracks, each playing a lane
 * grid filled by one of the 17 generators through its step sequencer, 32
 * engine voices across the four engines and the master FX chain (sends,
 * reverb/delay returns), all in the same block loop.  It fails on a
 * non-finite output sample or an engine nonfinite counter, and prints the
 * host wall-clock ns/block. */

#define _POSIX_C_SOURCE 200809L

#include "engine.h"
#include "seq.h"
#include "stepseq.h"
#include "gen_unified.h"
#include "model/project.h"
#include "fx/fx.h"
#include "fx/fx_global.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define BLK 32
#define BLOCKS 512
#define WARMBLK 32

static engine_t s_engine;
static seq_t s_seq;
static seq_stepseq_t s_ss[16];
static fx_t s_fx;
static fx_lines_t s_lines;
static int s_events;
static int s_bad;

static void emit(void *user, const seq_event_t *ev)
{
    (void)user;
    if (!ev) return;
    s_events++;
    if (ev->flags & SEQ_EVF_ALL_OFF) {
        engine_all_notes_off(&s_engine);
    } else if (ev->flags & SEQ_EVF_ON) {
        (void)engine_note_on(&s_engine, ev->track, ev->note,
                             (float)ev->velocity * (1.0f / 127.0f));
    } else if (ev->flags & SEQ_EVF_OFF) {
        engine_note_off(&s_engine, ev->track, ev->note);
    }
}

static void run_block(float *l, float *r)
{
    uint32_t before = s_seq.tick;

    seq_process_block(&s_seq, BLK, emit, NULL);
    for (int t = 0; t < 16; t++)
        seq_stepseq_advance(&s_ss[t], s_seq.tick - before, emit, NULL);
    engine_render(&s_engine, l, r, BLK);

    /* Every track sends into A/B; the returns and master chain run too. */
    for (int t = 0; t < 16; t++)
        fx_sends_accumulate_track(&s_fx, t, l, r, BLK);
    fx_mix_returns(&s_fx, l, r, BLK);
    fx_master_process(&s_fx, l, r, BLK);

    for (int i = 0; i < BLK; i++)
        if (!isfinite(l[i]) || !isfinite(r[i])) s_bad = 1;
}

int main(void)
{
    proj_project_t *p = proj_get();
    seq_config_t sc;
    engine_config_t ec;
    float l[BLK], r[BLK];
    struct timespec t0, t1;
    double ns_block;
    int t, b;

    proj_init(p);
    seq_config_defaults(&sc);
    sc.track_count = 16;
    sc.sample_rate = 44100.0f;
    sc.bpm = 300.0f;
    sc.seed = 12345u;
    if (seq_init(&s_seq, &sc) != 0) {
        printf("combined: seq_init failed\n");
        return 1;
    }
    for (t = 0; t < 16; t++) {
        int src = 1 + t % (SEQ_UGEN_COUNT - 1);        /* every generator */
        int pat = (int)p->track[t].active;
        seq_stepseq_cfg_t cfg;

        if (seq_ugen_set_source(p, t, pat, src, 1) < 0 ||
            seq_ugen_fill(p, t, pat) < 0) {
            printf("combined: generator %d failed\n", src);
            return 1;
        }
        p->track[t].pattern[pat].used = 1;
        seq_stepseq_cfg_defaults(&cfg);
        cfg.track = (uint8_t)t;
        seq_stepseq_bind(&s_ss[t], &p->track[t].pattern[pat].lanes, &cfg);
        seq_stepseq_start(&s_ss[t], 0, NULL, NULL);
    }
    seq_start(&s_seq);

    engine_config_defaults(&ec);
    ec.max_voices = 32;
    ec.voice_budget = ENGINE_BUDGET_UNLIMITED;
    ec.seed = 99u;
    if (engine_init(&s_engine, &ec) != 0) {
        printf("combined: engine_init failed\n");
        return 1;
    }
    for (t = 0; t < 16; t++) {
        engine_set_type(&s_engine, t, t % ENGINE_ID_COUNT);
        engine_set_polyphony(&s_engine, t, 4);
    }

    /* 32 voices live before the first block: two per track. */
    for (t = 0; t < 16; t++) {
        int ty = t % ENGINE_ID_COUNT;
        int note = ty == ENGINE_ID_DRUMS2 ? 36 : 48 + t;

        (void)engine_note_on(&s_engine, t, note, 0.7f);
        (void)engine_note_on(&s_engine, t, note + 4, 0.6f);
    }

    fx_init(&s_fx);
    fx_attach_lines(&s_fx, &s_lines);
    fx_global_init();
    for (t = 0; t < 16; t++) {
        s_fx.trk_sends[t].send_a = 0.6f;
        s_fx.trk_sends[t].send_b = 0.5f;
    }

    for (b = 0; b < WARMBLK; b++) run_block(l, r);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (b = 0; b < BLOCKS; b++) run_block(l, r);
    clock_gettime(CLOCK_MONOTONIC, &t1);

    {
        long long ns = (long long)(t1.tv_sec - t0.tv_sec) * 1000000000LL +
                       (long long)(t1.tv_nsec - t0.tv_nsec);

        ns_block = (double)ns / (double)BLOCKS;
    }

    printf("combined: %d events, %.1f ns/block, nonfinite=%d\n",
           s_events, ns_block, s_bad);
    if (s_bad || s_engine.nonfinite != 0 || s_events < 16) {
        printf("combined: FAIL\n");
        return 1;
    }
    printf("combined: PASS\n");
    return 0;
}
