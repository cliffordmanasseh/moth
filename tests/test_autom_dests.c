/* Every AUTOM destination the picker offers must do something.
 *
 * For each engine type and each destination from composer_autom_dest_at(),
 * play the lane value 0.0 then 1.0 through the same autom_apply_core() the
 * board's audio context uses, and require an observable change: an engine
 * parameter, volume/pan, a send, the track filter, a master-FX or
 * compressor value queued for the control context, or a MIDI CC out.
 *
 * Before this test, COMP THR / COMP RAT (no handler) and FILT CUT (looked
 * for an engine param "cutoff" that no engine has) were silent.
 * The labels must be spelled out: no "FLT", "DLY", "LVL" ... */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "apps/composer/control/autom_apply.h"
#include "apps/composer/control/mapping.h"
#include "engine/engine.h"
#include "engine/engines/wavetable.h"
#include "model/session.h"
#include "model/session_file.h"
#include "seq/out.h"
#include "seq/persist.h"

static int g_pass, g_fail;

#define CHECK(cond, ...) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL line %d: ", __LINE__); \
           printf(__VA_ARGS__); printf("\n"); } \
} while (0)

static engine_t s_e;
static fx_t s_fx;
static volatile float s_fxa_val[32];
static volatile uint32_t s_fxa_dirty;
static volatile float s_fxt_val[FX_MAX_TRACKS][2];
static volatile uint32_t s_fxt_dirty;
static seq_out_state_t s_out;

typedef struct {
    float params[ENGINE_MAX_PARAMS];
    float vol, vol_t, pan, pan_t;
    float filt[DSP_FILTER_PARAMS];
    float send_a, send_b;
    float fxa[32];
    float fxt[2];
    int16_t bend[SEQ_LANE_COUNT];
    int cc;
} snap_t;

static void take(snap_t *s, int cc)
{
    const engine_track_t *t = &s_e.tracks[0];

    memset(s, 0, sizeof *s);
    memcpy(s->params, t->params, sizeof s->params);
    s->vol = t->volume;
    s->vol_t = t->volume_target;
    s->pan = t->pan;
    s->pan_t = t->pan_target;
    memcpy(s->filt, t->filt_p, sizeof s->filt);
    s->send_a = s_fx.trk_sends[0].send_a;
    s->send_b = s_fx.trk_sends[0].send_b;
    for (int i = 0; i < 32; i++) s->fxa[i] = s_fxa_val[i];
    s->fxt[0] = s_fxt_val[0][0];
    s->fxt[1] = s_fxt_val[0][1];
    for (int i = 0; i < SEQ_LANE_COUNT; i++) s->bend[i] = s_out.lane[0][i].bend;
    s->cc = cc;
}

static const autom_apply_ctx_t s_cx = {
    &s_e, &s_fx, s_fxa_val, &s_fxa_dirty, s_fxt_val, &s_fxt_dirty, &s_out
};

static int apply(int kind, uint16_t addr, float v)
{
    int cc = -1;
    int r = autom_apply_core(&s_cx, 0, kind, addr, v, &cc);

    engine_flush_params(&s_e);
    return r == AUTOM_APPLY_MIDI_CC ? cc : -1;
}

static void init_engine(int type)
{
    engine_config_t ec;

    engine_config_defaults(&ec);
    ec.max_voices = 4;
    ec.voice_budget = ENGINE_BUDGET_UNLIMITED;
    ec.track_type[0] = (uint8_t)type;
    CHECK(engine_init(&s_e, &ec) == 0, "engine init type %d", type);
    memset(&s_fx, 0, sizeof s_fx);
    seq_out_state_init(&s_out);
}

/* Abbreviations a destination name must not use as a word. */
static int has_short_word(const char *lbl)
{
    static const char *const bad[] = {
        "FLT", "FILT", "CUT", "DLY", "FDBK", "REV", "LVL", "THR", "RAT",
        "COMP", "MIX LEVEL", "POS", "O1", "O2", "ATK", "DEC", "COL", "XMOD",
        "XFADE", "SNP", "PTC", "CLK", "AP", "PM", "KEY", "SVF", "VEL", "ENV",
        "TBL", "FMT", "RES", "SUS", "REL", "LOOP_XFADE"
    };
    char w[32];
    const char *p = lbl;

    while (*p) {
        size_t n = 0;

        while (*p == ' ') p++;
        while (p[n] && p[n] != ' ' && n + 1 < sizeof w) { w[n] = p[n]; n++; }
        w[n] = '\0';
        p += n;
        if (!n) continue;
        for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++)
            if (strcmp(w, bad[i]) == 0 &&
                /* "HIGH CUT", "KEY TRACKING" are full words in context. */
                !(strcmp(w, "CUT") == 0 && strstr(lbl, "HIGH CUT")) &&
                !(strcmp(w, "KEY") == 0 && strstr(lbl, "KEY TRACKING")))
                return 1;
        if (strchr(w, '_')) return 1;
    }
    return 0;
}

static void test_every_dest_changes_something(void)
{
    for (int type = 0; type < engine_type_count(); type++) {
        int n = composer_autom_dest_count(type);

        init_engine(type);
        for (int i = 0; i < n; i++) {
            int kind = 0;
            uint16_t addr = 0;
            char lbl[24];
            snap_t a, b;
            int cc;

            CHECK(composer_autom_dest_at(type, i, &kind, &addr, NULL) == 0,
                  "dest %d of type %d", i, type);
            composer_autom_dest_label(type, kind, addr, lbl, sizeof lbl);
            CHECK(lbl[0] != '\0' && !has_short_word(lbl),
                  "type %d dest %d label \"%s\" is spelled out", type, i, lbl);
            CHECK(composer_autom_find_dest_idx(type, kind, addr) == i,
                  "type %d dest %d \"%s\" finds itself", type, i, lbl);

            cc = apply(kind, addr, 0.0f);
            take(&a, cc);
            cc = apply(kind, addr, 1.0f);
            take(&b, cc);
            CHECK(memcmp(&a, &b, sizeof a) != 0,
                  "type %d dest %d \"%s\" (kind %d addr %u) changes nothing",
                  type, i, lbl, kind, (unsigned)addr);
        }
    }
}

static float render_rms(float cutoff_norm)
{
    static float l[4096], r[4096];
    double acc = 0.0;

    init_engine(engine_type_find("wavetable"));
    (void)apply(PROJ_DEST_TRACK_FX, 16u + DSP_FILTER_CUTOFF, cutoff_norm);
    engine_note_on(&s_e, 0, 72, 1.0f);
    memset(l, 0, sizeof l);
    memset(r, 0, sizeof r);
    for (int blk = 0; blk < 4096 / 32; blk++)
        engine_render(&s_e, l + blk * 32, r + blk * 32, 32);
    for (int i = 2048; i < 4096; i++) acc += (double)l[i] * (double)l[i];
    return (float)sqrt(acc / (double)2048);
}

static void test_filter_cutoff_is_audible(void)
{
    float open = render_rms(1.0f);
    float shut = render_rms(0.0f);

    printf("filter cutoff automation: rms open %.4f, closed %.4f\n",
           (double)open, (double)shut);
    CHECK(open > 0.001f, "the note sounds with the filter open");
    CHECK(shut < open * 0.5f, "cutoff lane at 0 filters the note");
    CHECK(s_e.tracks[0].filt.bypass == 0, "closed filter is not bypassed");
}

static void test_legacy_filt_cut_lane(void)
{
    char lbl[24];

    init_engine(engine_type_find("wavetable"));
    (void)apply(PROJ_DEST_TRACK_FX, 2u, 0.0f);
    CHECK(s_e.tracks[0].filt_p[DSP_FILTER_CUTOFF] < 0.5f,
          "a saved FILT CUT lane (TRACK_FX 2) drives the filter cutoff");
    composer_autom_dest_label(0, PROJ_DEST_TRACK_FX, 2u, lbl, sizeof lbl);
    CHECK(strcmp(lbl, "FILTER CUTOFF") == 0, "legacy lane label \"%s\"", lbl);
    CHECK(composer_autom_find_dest_idx(0, PROJ_DEST_TRACK_FX, 2u) ==
          composer_autom_find_dest_idx(0, PROJ_DEST_TRACK_FX,
                                       16u + DSP_FILTER_CUTOFF),
          "legacy lane sits on FILTER CUTOFF in the picker");
}

static void test_reverb_decay_curve(void)
{
    init_engine(0);
    (void)apply(PROJ_DEST_MASTER_FX, FX_PARAM_GLOB_REV_DECAY, 0.5f);
    /* EXP 0.1..20 s: the midpoint is sqrt(0.1 * 20) = 1.41 s, not 10 s. */
    CHECK(fabsf(s_fxa_val[FX_PARAM_GLOB_REV_DECAY] - 1.414f) < 0.02f,
          "reverb decay lane at 50%% = %.3f s",
          (double)s_fxa_val[FX_PARAM_GLOB_REV_DECAY]);
}


/* A saved FILT CUT lane (TRACK_FX 2) loads as FILTER CUTOFF (TRACK_FX 16),
 * so knob bypass, recording and the picker all find that one lane. */
static void test_legacy_lane_migrates_on_load(void)
{
    static ses_t s1, s2;
    static uint8_t buf[1u << 20];
    seq_persist_writer_t w;
    seq_persist_reader_t r;
    uint32_t id;
    const uint8_t *data;
    size_t dsz, sz;
    ses_auto_lane_t *al;

    ses_init(&s1);
    s1.bank[0].auto_slot[0].used = 1u;
    al = &s1.bank[0].auto_slot[0].lane[0];
    al->used = 1u;
    al->kind = PROJ_DEST_TRACK_FX;
    al->addr = 2u;
    al->count = 1u;
    al->ev[0].value = 0.3f;
    al = &s1.bank[0].auto_slot[0].lane[1];
    al->used = 1u;
    al->kind = PROJ_DEST_TRACK_FX;
    al->addr = 0u;                      /* compressor: unchanged */
    seq_persist_writer_init(&w, buf, sizeof buf);
    CHECK(ses_file_add_chunks(&w, &s1) == 0, "session save");
    sz = seq_persist_finish(&w);
    ses_init(&s2);
    ses_file_load_begin(&s2);
    CHECK(seq_persist_open(&r, buf, sz) == 0, "session open");
    while (seq_persist_next(&r, &id, &data, &dsz) > 0)
        (void)ses_file_read_chunk(&s2, id, data, dsz);
    CHECK(s2.bank[0].auto_slot[0].lane[0].addr == 16u,
          "FILT CUT lane loads as FILTER CUTOFF (addr %u)",
          (unsigned)s2.bank[0].auto_slot[0].lane[0].addr);
    CHECK(s2.bank[0].auto_slot[0].lane[1].addr == 0u,
          "compressor lane keeps its addr");
}

/* ------------------------------------------------------- LANE PITCH --- */

static void lane_on(int lane, int note, uint16_t glide_ms)
{
    seq_event_t ev;

    memset(&ev, 0, sizeof ev);
    ev.track = 0;
    ev.note = (uint8_t)note;
    ev.velocity = 100;
    ev.flags = SEQ_EVF_ON | (glide_ms ? SEQ_EVF_SLIDE : 0u);
    ev.lane = (uint8_t)(lane + 1);
    ev.lane_glide_ms = glide_ms;
    seq_apply_event_state(&s_e, &ev, &s_out);
}

static const engine_voice_t *lane_voice(int lane)
{
    uint32_t h = s_out.lane[0][lane].handle;

    if (!s_out.lane[0][lane].active || !engine_voice_alive(&s_e, h)) return NULL;
    return &s_e.voices[h & 0xFFFFu];
}

static void render_blocks(int n)
{
    static float l[32], r[32];

    for (int i = 0; i < n; i++) engine_render(&s_e, l, r, 32);
}

static void test_lane_pitch(void)
{
    const engine_voice_t *v, *v1;
    char buf[16];

    init_engine(engine_type_find("wavetable"));

    /* A sounding lane note bends at once, both ways, and back to 0. */
    lane_on(2, 60, 0);
    v = lane_voice(2);
    CHECK(v != NULL, "lane 3 voice is live");
    if (!v) return;
    (void)apply(PROJ_DEST_LANE_PITCH, 2, 1.0f);
    CHECK(v->pitch_applied == 2400, "lane pitch 1.0 = +24 st (%d)", v->pitch_applied);
    (void)apply(PROJ_DEST_LANE_PITCH, 2, 0.0f);
    CHECK(v->pitch_applied == -2400, "lane pitch 0.0 = -24 st (%d)", v->pitch_applied);
    (void)apply(PROJ_DEST_LANE_PITCH, 2, 0.5f + 7.0f / 48.0f);
    CHECK(v->pitch_applied == 700, "lane pitch +7 st (%d)", v->pitch_applied);
    (void)apply(PROJ_DEST_LANE_PITCH, 2, 0.5f);
    CHECK(v->pitch_applied == 0, "lane pitch 0.5 = no change (%d)", v->pitch_applied);

    /* Another lane's bend leaves this voice alone. */
    lane_on(0, 64, 0);
    v1 = lane_voice(0);
    (void)apply(PROJ_DEST_LANE_PITCH, 0, 1.0f);
    CHECK(v->pitch_applied == 0, "lane 1 bend does not move lane 3 (%d)", v->pitch_applied);
    CHECK(v1 && v1->pitch_applied == 2400, "lane 1 bent");

    /* A new note in a bent lane starts bent. */
    (void)apply(PROJ_DEST_LANE_PITCH, 2, 0.5f + 12.0f / 48.0f);
    lane_on(2, 67, 0);
    v = lane_voice(2);
    CHECK(v && v->pitch_applied == 1200, "new note starts with the lane bend (%d)",
          v ? v->pitch_applied : -1);

    /* A glide keeps the bend: it ends on the target note + bend. */
    lane_on(2, 72, 50);
    v = lane_voice(2);
    CHECK(v != NULL, "glide keeps a live voice");
    render_blocks(200);
    CHECK(v && v->note == 72 && v->pitch_applied == 1200,
          "glide lands on note + bend (note %d, cents %d)",
          v ? v->note : -1, v ? v->pitch_applied : -1);

    /* Bad lane addresses do nothing. */
    (void)apply(PROJ_DEST_LANE_PITCH, 8, 1.0f);
    CHECK(v && v->pitch_applied == 1200, "addr 8 ignored");

    /* Pad rows put musical intervals on the grid; row 4 is no change. */
    {
        static const int want[8] = { 24, 12, 7, 5, 0, -7, -12, -24 };

        for (int r = 0; r < 8; r++) {
            float val = composer_autom_row_value(PROJ_DEST_LANE_PITCH, r);
            int st = (int)lroundf((val - 0.5f) * 48.0f);

            CHECK(st == want[r], "row %d = %d st (got %d)", r, want[r], st);
            CHECK(composer_autom_value_row(PROJ_DEST_LANE_PITCH, val) == r,
                  "row %d round-trips", r);
        }
        CHECK(composer_autom_row_value(PROJ_DEST_LEVEL, 0) == 1.0f &&
              composer_autom_row_value(PROJ_DEST_LEVEL, 7) == 0.0f,
              "other destinations keep the linear rows");
    }

    composer_autom_format_val(0, PROJ_DEST_LANE_PITCH, 0, 0.5f, buf, sizeof buf);
    CHECK(strcmp(buf, "0ST") == 0, "format 0 (%s)", buf);
    composer_autom_format_val(0, PROJ_DEST_LANE_PITCH, 0, 0.5f + 7.0f / 48.0f, buf, sizeof buf);
    CHECK(strcmp(buf, "+7.0ST") == 0, "format +7 (%s)", buf);
    composer_autom_format_val(0, PROJ_DEST_LANE_PITCH, 0, 0.0f, buf, sizeof buf);
    CHECK(strcmp(buf, "-24.0ST") == 0, "format -24 (%s)", buf);
}

static void print_names(void)
{
    for (int type = 0; type < engine_type_count(); type++) {
        int n = composer_autom_dest_count(type);

        printf("%s:", engine_type_name(type));
        for (int i = 0; i < n; i++) {
            int kind = 0;
            uint16_t addr = 0;
            char lbl[24];

            composer_autom_dest_at(type, i, &kind, &addr, NULL);
            composer_autom_dest_label(type, kind, addr, lbl, sizeof lbl);
            printf("%s%s", i ? " | " : " ", lbl);
        }
        printf("\n");
    }
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--names") == 0) {
        print_names();
        return 0;
    }
    test_every_dest_changes_something();
    test_filter_cutoff_is_audible();
    test_legacy_filt_cut_lane();
    test_reverb_decay_curve();
    test_legacy_lane_migrates_on_load();
    test_lane_pitch();
    printf("test_autom_dests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
