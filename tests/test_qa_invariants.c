#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine.h"
#include "fx.h"
#include "model/project.h"
#include "model/session.h"
#include "model/session_file.h"
#include "seq/persist.h"

static int s_fail;
static int s_checks;

static void chk(int cond, const char *msg)
{
    s_checks++;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        s_fail++;
    }
}

static void test_session_roundtrip(void)
{
    static ses_t s1, s2;
    static uint8_t buf1[256 * 1024], buf2[256 * 1024];
    seq_persist_writer_t w1, w2;
    seq_persist_reader_t r;
    size_t sz1, sz2;
    uint32_t id;
    const uint8_t *data;
    size_t dsz;
    seq_lane_step_t *c;
    ses_auto_lane_t *al;

    ses_init(&s1);
    s1.bpm = 134.5f;
    s1.active_deck = 1u;
    s1.tr.play_mode = SES_PLAY_LOOP;
    s1.tr.loop_start = 1u;
    s1.tr.loop_end = 4u;

    chk(ses_clip_resize(&s1.bank[0], 0, 32, 0) == SES_OK, "alloc clip");
    c = ses_clip_cell(&s1.bank[0], 0, 0, 3);
    chk(c != NULL, "clip cell");
    if (c) {
        c->flags |= SEQ_LANE_FLAG_ON;
        c->note = 64u;
        c->velocity = 110u;
        c->length = 50u;
        c->glide = 1u;
    }

    s1.bank[0].auto_slot[0].used = 1u;
    al = &s1.bank[0].auto_slot[0].lane[0];
    al->used = 1u;
    al->kind = PROJ_DEST_ENGINE;
    al->res = 3u;                       /* 1/32 round-trips */
    al->addr = 3u;
    al->count = 2u;
    al->def = 0.25f;
    al->ev[0].tick = 0u;
    al->ev[0].value = 0.2f;
    al->ev[1].tick = 96u;
    al->ev[1].value = 0.8f;

    seq_persist_writer_init(&w1, buf1, sizeof buf1);
    chk(ses_file_add_chunks(&w1, &s1) == 0, "ses_file_add_chunks 1");
    sz1 = seq_persist_finish(&w1);
    chk(sz1 > 0u, "sz1 > 0");

    ses_init(&s2);
    ses_file_load_begin(&s2);
    chk(seq_persist_open(&r, buf1, sz1) == 0, "seq_persist_open");
    while (seq_persist_next(&r, &id, &data, &dsz) > 0) {
        chk(ses_file_read_chunk(&s2, id, data, dsz) >= 0, "ses_file_read_chunk");
    }

    chk(fabsf(s2.bpm - s1.bpm) < 1e-4f, "roundtrip bpm");
    chk(s2.active_deck == s1.active_deck, "roundtrip deck");
    chk(s2.tr.loop_end == s1.tr.loop_end, "roundtrip loop_end");
    c = ses_clip_cell(&s2.bank[0], 0, 0, 3);
    chk(c && (c->flags & SEQ_LANE_FLAG_ON) && c->note == 64u && c->glide == 1u,
        "roundtrip clip cell");
    chk(s2.bank[0].auto_slot[0].lane[0].count == 2u &&
        fabsf(s2.bank[0].auto_slot[0].lane[0].ev[1].value - 0.8f) < 1e-4f,
        "roundtrip automation");

    seq_persist_writer_init(&w2, buf2, sizeof buf2);
    chk(ses_file_add_chunks(&w2, &s2) == 0, "ses_file_add_chunks 2");
    sz2 = seq_persist_finish(&w2);
    chk(sz1 == sz2 && memcmp(buf1, buf2, sz1) == 0,
        "save -> load -> save bit-identical");
}

static void test_dsp_nan_and_determinism(void)
{
    static engine_t e1, e2;
    static fx_t fx;
    float l1[128], r1[128], l2[128], r2[128];
    const size_t bsizes[4] = { 1u, 16u, 32u, 128u };
    int nt = engine_type_count();
    float corners[3] = { 0.0f, 0.5f, 1.0f };

    fx_init(&fx);
    for (int t = 0; t < nt; t++) {
        const engine_vtable_t *vt = engine_type(t);
        if (!vt) continue;
        for (int c = 0; c < 3; c++) {
            engine_config_t cfg;
            engine_config_defaults(&cfg);
            engine_init(&e1, &cfg);
            engine_init(&e2, &cfg);
            engine_set_type(&e1, 0, t);
            engine_set_type(&e2, 0, t);
            for (int p = 0; p < (int)vt->param_count; p++) {
                const engine_param_info_t *pi = &vt->param_info[p];
                float v = pi->min + (pi->max - pi->min) * corners[c];
                engine_param(&e1, 0, p, v);
                engine_param(&e2, 0, p, v);
            }
            engine_note_on(&e1, 0, 60, 100);
            engine_note_on(&e2, 0, 60, 100);
            for (int b = 0; b < 4; b++) {
                size_t n = bsizes[b];
                engine_render(&e1, l1, r1, n);
                engine_render(&e2, l2, r2, n);
                chk(memcmp(l1, l2, n * sizeof(float)) == 0 &&
                    memcmp(r1, r2, n * sizeof(float)) == 0,
                    "engine determinism");
                for (size_t off = 0; off < n; off += FX_BLOCK_FRAMES) {
                    size_t chunk = (n - off > FX_BLOCK_FRAMES)
                        ? FX_BLOCK_FRAMES : (n - off);
                    fx_master_process(&fx, l1 + off, r1 + off, (uint32_t)chunk);
                }
                for (size_t i = 0; i < n; i++) {
                    chk(isfinite(l1[i]) && isfinite(r1[i]), "finite audio");
                    chk(fabsf(l1[i]) < 32.0f && fabsf(r1[i]) < 32.0f,
                        "bounded audio");
                }
            }
            engine_note_off(&e1, 0, 60);
            engine_note_off(&e2, 0, 60);
            engine_render(&e1, l1, r1, 64u);
            engine_render(&e2, l2, r2, 64u);
            chk(memcmp(l1, l2, 64u * sizeof(float)) == 0,
                "release determinism");
        }
    }
    free(fx.delay.lines);
    free(fx.reverb.lines);
    free(fx.reverb.tk);
}

static void test_project_roundtrip(void)
{
    static proj_project_t p1, p2;
    static uint8_t buf1[1024 * 1024], buf2[1024 * 1024];
    size_t sz1, sz2;
    proj_track_t *t;

    proj_init(&p1);
    p1.tempo = 128.25f;
    p1.scale_type = 2u;
    p1.scale_root = 5u;
    t = proj_track(&p1, 0);
    chk(t != NULL, "proj_track 0");
    if (t) {
        t->type = 1u;
        t->engine = 1u;
        t->level = 0.75f;
        t->pan = -0.25f;
        t->send_a = 0.4f;
        t->param[0] = 0.6f;
    }

    sz1 = proj_save(&p1, buf1, sizeof buf1);
    chk(sz1 > 0u, "proj_save 1 > 0");
    proj_init(&p2);
    chk(proj_load(&p2, buf1, sz1) == 2, "proj_load 1");
    chk(fabsf(p2.tempo - p1.tempo) < 1e-4f, "proj roundtrip tempo");
    chk(p2.scale_type == p1.scale_type && p2.scale_root == p1.scale_root,
        "proj roundtrip scale");
    t = proj_track(&p2, 0);
    chk(t && t->type == 1u && fabsf(t->level - 0.75f) < 1e-4f &&
        fabsf(t->pan - (-0.25f)) < 1e-4f, "proj roundtrip track 0");

    sz2 = proj_save(&p2, buf2, sizeof buf2);
    chk(sz1 == sz2 && memcmp(buf1, buf2, sz1) == 0,
        "proj save -> load -> save bit-identical");
}

int main(void)
{
    test_session_roundtrip();
    test_project_roundtrip();
    test_dsp_nan_and_determinism();
    printf("test_qa_invariants: %d checks, %d failures\n", s_checks, s_fail);
    return s_fail ? 1 : 0;
}
