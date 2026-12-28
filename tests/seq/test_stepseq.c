/* Step-sequencer core: playhead state machine, actions, lane voice tracking.
 *
 * The playhead orders are checked against the spec's formulas for N = 1, 2, 5
 * and 16 (at least 3N ticks), the stateful modes against their invariants
 * (SHUF covers every step before it reshuffles, DRUNK walks +-1, RAND stays in
 * range), and the lane voice test drives the real engine through
 * seq_apply_event_state() so a glide that keeps its voice is counted, not
 * assumed.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "engine.h"
#include "engine/engines/wavetable.h"
#include "seq/lane.h"
#include "seq/mod/mod.h"
#include "seq/out.h"
#include "seq/stepseq.h"

static int checks;
static int fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

/* ---------------------------------------------------------------- capture --- */

typedef struct {
    uint8_t lane;
    uint8_t note;
    uint8_t velocity;
    uint8_t flags;
    int16_t cents;
    int glide_ms;
    uint32_t tick;
} cap_ev_t;

typedef struct {
    cap_ev_t ev[4096];
    int n;
    uint32_t tick;
} cap_t;

static void cap_emit(void *user, const seq_event_t *ev)
{
    cap_t *c = user;

    if (c->n >= (int)(sizeof c->ev / sizeof c->ev[0])) return;
    c->ev[c->n].lane = ev->lane ? (uint8_t)(ev->lane - 1) : 0xFFu;
    c->ev[c->n].note = ev->note;
    c->ev[c->n].velocity = ev->velocity;
    c->ev[c->n].flags = ev->flags;
    c->ev[c->n].cents = ev->cents;
    c->ev[c->n].glide_ms = (int)ev->lane_glide_ms;
    c->ev[c->n].tick = c->tick;
    c->n++;
}

static int cap_count_on(const cap_t *c, int lane)
{
    int i, n = 0;

    for (i = 0; i < c->n; i++)
        if (c->ev[i].lane == (uint8_t)lane &&
            (c->ev[i].flags & SEQ_EVF_ON))
            n++;
    return n;
}

static const cap_ev_t *cap_first_on(const cap_t *c, int lane)
{
    int i;

    for (i = 0; i < c->n; i++)
        if (c->ev[i].lane == (uint8_t)lane && (c->ev[i].flags & SEQ_EVF_ON))
            return &c->ev[i];
    return NULL;
}

static void cap_clear(cap_t *c)
{
    memset(c, 0, sizeof *c);
}

/* Advance one tick at a time and record the playhead step whenever it moves
 * (the first step counts). */
static int run_collect(seq_stepseq_t *ss, seq_lane_pattern_t *pat, cap_t *cap,
                       uint8_t *steps, int max_steps, int windows)
{
    cap_t local;
    seq_stepseq_cfg_t cfg;
    int n = 0;
    int w;

    if (!cap) { cap = &local; }
    cap_clear(cap);
    seq_stepseq_cfg_defaults(&cfg);
    cfg.track = 0;
    seq_stepseq_bind(ss, pat, &cfg);
    seq_stepseq_start(ss, 0, cap_emit, cap);
    cap->tick = 0;
    seq_stepseq_advance(ss, 1, cap_emit, cap);
    cap->tick = 1;
    for (w = 0; w < windows; w++) {
        if (n < max_steps) steps[n++] = (uint8_t)seq_stepseq_step(ss);
        {
            uint32_t d = seq_stepseq_step_ticks(ss);
            uint32_t t;

            for (t = 0; t < d; t++) {
                cap->tick = ss->tick;
                seq_stepseq_advance(ss, 1, cap_emit, cap);
            }
        }
    }
    return n;
}

/* --------------------------------------------------------------- orders --- */

static void test_orders(void)
{
    static const int ns[] = { 1, 2, 5, 16 };
    int mi, ni;

    for (mi = 0; mi <= SEQ_PH_2F_1B; mi++) {
        for (ni = 0; ni < 4; ni++) {
            seq_lane_pattern_t pat;
            seq_stepseq_t ss;
            uint8_t expect[128];
            uint8_t got[512];
            int n = ns[ni];
            int elen, want, i, k;
            char what[96];

            seq_lane_pattern_defaults(&pat);
            pat.steps = (uint8_t)n;
            pat.zoom = SEQ_LANE_ZOOM_16;   /* 24 ticks */
            pat.playhead = (uint8_t)mi;
            pat.seed = 0x1234u;
            elen = seq_ph_order(mi, n, expect, (int)sizeof expect);
            CHECK(elen > 0, "deterministic mode has an order");
            want = 3 * n;
            run_collect(&ss, &pat, NULL, got, (int)sizeof got, want + elen);
            for (k = 0; k < want; k++) {
                snprintf(what, sizeof what,
                         "%s N=%d tick %d is %d, expected %d",
                         seq_lane_playhead_name(mi), n, k, got[k],
                         expect[k % elen]);
                CHECK(got[k] == expect[k % elen], what);
            }
            /* The cycle repeats exactly: one more full cycle matches. */
            for (i = 0; i < elen; i++) {
                k = want + i;
                if (k >= (int)sizeof got) break;
                snprintf(what, sizeof what, "%s N=%d repeats exactly",
                         seq_lane_playhead_name(mi), n);
                CHECK(got[k] == expect[k % elen], what);
            }
        }
    }
}

/* The literal spec formulas for the short Ns, so a systematic error in
 * seq_ph_order() cannot hide behind itself. */
static void test_order_literals(void)
{
    static const struct {
        int mode;
        int n;
        const char *order;
    } cases[] = {
        { SEQ_PH_FWD, 5, "0 1 2 3 4" },
        { SEQ_PH_REV, 5, "4 3 2 1 0" },
        { SEQ_PH_PING, 5, "0 1 2 3 4 3 2 1" },
        { SEQ_PH_PING, 2, "0 1" },
        { SEQ_PH_PING_PLUS, 3, "0 1 2 2 1 0" },
        { SEQ_PH_ODD_EVN, 5, "0 2 4 1 3" },
        { SEQ_PH_IN_OUT, 5, "0 4 1 3 2" },
        { SEQ_PH_OUT_IN, 5, "2 3 1 4 0" },
        { SEQ_PH_2F_1B, 3, "0 1 2 1 1 2 0 2 2 0 1 0" },
        { SEQ_PH_FWD, 1, "0" },
    };
    unsigned ci;

    for (ci = 0; ci < sizeof cases / sizeof cases[0]; ci++) {
        uint8_t out[64];
        char want[128];
        char got[256];
        int len = seq_ph_order(cases[ci].mode, cases[ci].n, out,
                               (int)sizeof out);
        int i, p = 0;

        got[0] = '\0';
        for (i = 0; i < len && p < (int)sizeof got - 4; i++)
            p += snprintf(got + p, sizeof got - (size_t)p, "%s%d",
                          i ? " " : "", out[i]);
        snprintf(want, sizeof want, "%s", cases[ci].order);
        CHECK(len > 0 && strcmp(want, got) == 0,
              "literal order matches the spec formula");
    }
}

/* -------------------------------------------------------- stateful modes --- */

static void test_drunk(void)
{
    static const int ns[] = { 1, 2, 5, 16 };
    int ni;

    for (ni = 0; ni < 4; ni++) {
        seq_lane_pattern_t pat;
        seq_stepseq_t ss;
        uint8_t got[128];
        int n = ns[ni];
        int count, i;

        seq_lane_pattern_defaults(&pat);
        pat.steps = (uint8_t)n;
        pat.playhead = SEQ_PH_DRUNK;
        pat.seed = 0xBEEF01u;
        count = run_collect(&ss, &pat, NULL, got, (int)sizeof got, 5 * n + 4);
        CHECK(got[0] == 0, "drunk starts on step 0");
        for (i = 1; i < count; i++) {
            int d = ((int)got[i] - (int)got[i - 1] + n) % n;

            if (d != 1 && d != n - 1) break;
        }
        CHECK(i == count, "drunk moves exactly one step each tick, wrapping");
    }
}

static void test_shuf(void)
{
    static const int ns[] = { 1, 2, 5, 16 };
    int ni;

    for (ni = 0; ni < 4; ni++) {
        seq_lane_pattern_t pat;
        seq_stepseq_t ss;
        uint8_t got[512];
        int n = ns[ni];
        int count, i, bag;

        seq_lane_pattern_defaults(&pat);
        pat.steps = (uint8_t)n;
        pat.playhead = SEQ_PH_SHUF;
        pat.seed = 0xF00D11u;
        count = run_collect(&ss, &pat, NULL, got, (int)sizeof got, 3 * n);
        CHECK(count == 3 * n, "shuf produced a step per window");
        for (bag = 0; bag + n <= count; bag += n) {
            uint8_t seen[SEQ_LANE_STEPS];

            memset(seen, 0, sizeof seen);
            for (i = 0; i < n; i++) seen[got[bag + i]]++;
            for (i = 0; i < n; i++)
                if (seen[i] != 1) break;
            CHECK(i == n, "shuf bag covers every step before it reshuffles");
        }
    }
}

static void test_rand(void)
{
    static const int ns[] = { 1, 2, 5, 16 };
    int ni;

    for (ni = 0; ni < 4; ni++) {
        seq_lane_pattern_t pat;
        seq_stepseq_t ss;
        uint8_t got[256];
        int n = ns[ni];
        int count, i;

        seq_lane_pattern_defaults(&pat);
        pat.steps = (uint8_t)n;
        pat.playhead = SEQ_PH_RAND;
        pat.seed = 0xC0DE01u;
        count = run_collect(&ss, &pat, NULL, got, (int)sizeof got, 4 * n + 4);
        for (i = 0; i < count; i++)
            if (got[i] >= n) break;
        CHECK(i == count, "rand stays inside N");
    }
}

/* --------------------------------------------------------------- actions --- */

static void test_actions(void)
{
    seq_lane_pattern_t pat;
    seq_stepseq_t ss;
    cap_t cap;
    const cap_ev_t *ev;
    int lane;

    seq_lane_pattern_defaults(&pat);
    pat.steps = 8;
    pat.zoom = SEQ_LANE_ZOOM_16;
    pat.playhead = SEQ_PH_FWD;
    pat.seed = 0xACE01u;
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        seq_lane_step_t *c = &pat.step[lane][0];

        c->flags = SEQ_LANE_FLAG_ON;
        c->note = 60;
        c->velocity = 100;
        c->length = 50;
        c->chance = 100;
    }
    pat.step[1][0].action = SEQ_LANE_ACT_SKIP;
    pat.step[2][0].action = SEQ_LANE_ACT_OCT_UP;
    pat.step[3][0].action = SEQ_LANE_ACT_OCT_DOWN;
    pat.step[4][0].action = SEQ_LANE_ACT_RATCH;
    pat.step[4][0].ratchet = 1;         /* the action forces a burst */
    pat.step[5][0].note = 61;
    pat.step[5][0].action = SEQ_LANE_ACT_R_NOTE;
    pat.step[6][0].action = SEQ_LANE_ACT_R_VEL;
    pat.step[7][0].chance = 0;

    run_collect(&ss, &pat, &cap, NULL, 0, 2);
    CHECK(cap_count_on(&cap, 0) == 1, "PLAY fires one note");
    CHECK(cap_count_on(&cap, 1) == 0, "SKIP fires nothing");
    ev = cap_first_on(&cap, 2);
    CHECK(ev && ev->note == 72, "OCT+1 transposes the lane note up an octave");
    ev = cap_first_on(&cap, 3);
    CHECK(ev && ev->note == 48, "OCT-1 transposes the lane note down");
    ev = cap_first_on(&cap, 4);
    CHECK(cap_count_on(&cap, 4) == 4, "RATCH fires a 4-repeat burst");
    if (ev) {
        int i, seen = 0, gaps_ok = 1;
        uint32_t last = 0;

        for (i = 0; i < cap.n; i++) {
            if (cap.ev[i].lane != 4 || !(cap.ev[i].flags & SEQ_EVF_ON))
                continue;
            if (seen > 0 && cap.ev[i].tick <= last) gaps_ok = 0;
            last = cap.ev[i].tick;
            seen++;
        }
        CHECK(seen == 4, "the burst has four attacks");
        CHECK(gaps_ok, "ratchet repeats are spaced, not simultaneous");
    }
    ev = cap_first_on(&cap, 5);
    CHECK(ev != NULL, "R-NOTE still plays a note");
    if (ev) {
        int semi = ev->note % 12;
        int in_set = semi == 0 || semi == 2 || semi == 4 || semi == 5 ||
                     semi == 7 || semi == 9 || semi == 11;

        CHECK(in_set, "R-NOTE picks from the C major set");
        CHECK(ev->note / 12 == 61 / 12, "R-NOTE stays in the cell's octave");
    }
    ev = cap_first_on(&cap, 6);
    CHECK(ev && ev->velocity >= 80 && ev->velocity <= 120,
          "R-VEL stays within +-20 % of the stored velocity");
    CHECK(cap_count_on(&cap, 7) == 0, "CHANCE 0 never fires");
}

/* The ratchet curve: rpitch rises across the burst in cents and rslope
 * moves the velocity per repeat; the glide field reaches the event. */
static void test_ratchet_curve(void)
{
    seq_lane_pattern_t pat;
    seq_stepseq_t ss;
    cap_t cap;
    const cap_ev_t *on[8];
    int n = 0, i;

    seq_lane_pattern_defaults(&pat);
    pat.steps = 4;
    pat.zoom = SEQ_LANE_ZOOM_16;
    pat.playhead = SEQ_PH_FWD;
    pat.seed = 0x77u;
    pat.step[0][0].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][0].note = 60;
    pat.step[0][0].velocity = 40;
    pat.step[0][0].length = 100;
    pat.step[0][0].ratchet = 4;
    pat.step[0][0].rslope = 100;
    pat.step[0][0].rpitch = 12;
    pat.step[1][0].flags = SEQ_LANE_FLAG_ON;
    pat.step[1][0].note = 64;
    pat.step[1][0].glide = 45;
    run_collect(&ss, &pat, &cap, NULL, 0, 2);
    for (i = 0; i < cap.n; i++) {
        if (cap.ev[i].lane == 0 && (cap.ev[i].flags & SEQ_EVF_ON) && n < 8)
            on[n++] = &cap.ev[i];
    }
    CHECK(n == 4, "ratch pitch/slope: four attacks");
    if (n == 4) {
        CHECK(on[0]->cents == 0 && on[3]->cents == 1200,
              "ratch pitch spreads rpitch over the burst in cents");
        CHECK(on[0]->cents < on[1]->cents && on[1]->cents < on[2]->cents &&
              on[2]->cents < on[3]->cents, "ratch pitch rises monotonically");
        CHECK(on[0]->velocity < on[1]->velocity &&
              on[1]->velocity < on[2]->velocity &&
              on[2]->velocity < on[3]->velocity, "ratch slope rises");
        CHECK(on[3]->velocity > on[0]->velocity,
              "ratch slope +100 % makes the burst louder");
    }
    for (i = 0; i < cap.n; i++) {
        if (cap.ev[i].lane == 1 && (cap.ev[i].flags & SEQ_EVF_ON)) break;
    }
    CHECK(i < cap.n, "glide lane fires");
    if (i < cap.n) {
        CHECK(cap.ev[i].glide_ms == 450, "glide reaches the event in ms");
        CHECK((cap.ev[i].flags & SEQ_EVF_SLIDE) != 0,
              "a glide step carries the slide flag");
    }
}

/* RATCH RATE: the repeats sit on the beat (here 1/16 = 24 ticks apart),
 * even across later steps; a later note on the lane ends the burst. */
static void test_ratchet_rate(void)
{
    seq_lane_pattern_t pat;
    seq_stepseq_t ss;
    static cap_t cap;
    const cap_ev_t *on[8];
    int n = 0, i;

    seq_lane_pattern_defaults(&pat);
    pat.steps = 16;
    pat.zoom = SEQ_LANE_ZOOM_32;            /* 12-tick steps */
    pat.playhead = SEQ_PH_FWD;
    pat.step[0][0].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][0].note = 60;
    pat.step[0][0].length = 75;
    pat.step[0][0].ratchet = seq_lane_ratchet_pack(4, SEQ_RATCH_16);
    seq_lane_pattern_sanitise(&pat);
    CHECK(seq_lane_ratchet_count(&pat.step[0][0]) == 4 &&
          seq_lane_ratchet_rate(&pat.step[0][0]) == SEQ_RATCH_16,
          "ratch rate: count and rate survive the sanitiser");
    run_collect(&ss, &pat, &cap, NULL, 0, 10);
    for (i = 0; i < cap.n; i++)
        if (cap.ev[i].lane == 0 && (cap.ev[i].flags & SEQ_EVF_ON) && n < 8)
            on[n++] = &cap.ev[i];
    CHECK(n == 4, "ratch rate 1/16 x4: four attacks across four steps");
    if (n == 4)
        CHECK(on[1]->tick - on[0]->tick == 24 && on[2]->tick - on[1]->tick == 24 &&
              on[3]->tick - on[2]->tick == 24,
              "ratch rate 1/16: the repeats are exactly a sixteenth apart");

    /* A note on step 4 (tick 48, where the third repeat would land) on the
     * same lane ends the burst. */
    pat.step[0][4].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][4].note = 67;
    n = 0;
    run_collect(&ss, &pat, &cap, NULL, 0, 10);
    for (i = 0; i < cap.n; i++)
        if (cap.ev[i].lane == 0 && (cap.ev[i].flags & SEQ_EVF_ON) && n < 8)
            on[n++] = &cap.ev[i];
    CHECK(n >= 3 && on[n - 1]->note == 67,
          "ratch rate: the next note on the lane is the last attack");
    for (i = 0; i < n; i++)
        if (on[i]->note == 60) CHECK(on[i]->tick < 48u,
                                     "ratch rate: no repeat after the next note");

    /* Clearing the step mid-burst stops it: a long burst never outlives
     * its own step.  4 x 1/16 on 12-tick steps; the step is cleared after
     * the first repeat (tick 30). */
    pat.step[0][4].flags = 0;
    {
        seq_stepseq_cfg_t cfg;
        int ons = 0;
        uint32_t t;

        cap_clear(&cap);
        seq_stepseq_cfg_defaults(&cfg);
        seq_stepseq_bind(&ss, &pat, &cfg);
        seq_stepseq_start(&ss, 0, cap_emit, &cap);
        for (t = 0; t < 120u; t++) {
            if (t == 30u) pat.step[0][0].flags = 0;
            cap.tick = ss.tick;
            seq_stepseq_advance(&ss, 1, cap_emit, &cap);
        }
        for (i = 0; i < cap.n; i++)
            if (cap.ev[i].lane == 0 && (cap.ev[i].flags & SEQ_EVF_ON)) ons++;
        CHECK(ons == 2, "ratch rate: clearing the step ends its burst");
        pat.step[0][0].flags = SEQ_LANE_FLAG_ON;
    }

    /* An old step (rate nibble 0) is AUTO: spread inside the LENGTH. */
    pat.step[0][4].flags = 0;
    pat.step[0][0].ratchet = 4;
    pat.step[0][0].length = 100;
    n = 0;
    run_collect(&ss, &pat, &cap, NULL, 0, 4);
    for (i = 0; i < cap.n; i++)
        if (cap.ev[i].lane == 0 && (cap.ev[i].flags & SEQ_EVF_ON) && n < 8)
            on[n++] = &cap.ev[i];
    CHECK(n == 4 && on[3]->tick - on[0]->tick < 12u,
          "ratch AUTO: the burst stays inside one step");
}

static void test_jump(void)
{
    seq_lane_pattern_t pat;
    seq_stepseq_t ss;
    uint8_t got[64];
    int n, i, found = 0;

    seq_lane_pattern_defaults(&pat);
    pat.steps = 8;
    pat.playhead = SEQ_PH_FWD;
    pat.seed = 0x51u;
    pat.step[0][1].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][1].action = SEQ_LANE_ACT_JUMP;
    pat.step[0][1].jump = 5;
    n = run_collect(&ss, &pat, NULL, got, (int)sizeof got, 6);
    CHECK(got[0] == 0 && got[1] == 1, "fwd plays 0 then 1");
    CHECK(got[2] == 5, "JUMP sends the shared playhead to the stored target");
    for (i = 2; i < n; i++)
        if (got[i] == 6 && got[i - 1] == 5) found = 1;
    CHECK(found, "after the jump the playhead continues from the target");
}

static void test_nudge(void)
{
    seq_lane_pattern_t pat;
    seq_stepseq_t ss;
    cap_t cap;
    const cap_ev_t *ev;

    seq_lane_pattern_defaults(&pat);
    pat.steps = 4;
    pat.zoom = SEQ_LANE_ZOOM_16;    /* 24 ticks per step */
    pat.playhead = SEQ_PH_FWD;
    pat.seed = 3u;
    pat.step[0][0].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][0].nudge = 50;      /* half a step late = +12 ticks */
    run_collect(&ss, &pat, &cap, NULL, 0, 2);
    ev = cap_first_on(&cap, 0);
    CHECK(ev && ev->tick >= 11 && ev->tick <= 13,
          "nudge +50 % delays the attack by half a step");
}

/* ------------------------------------------------------------ determinism --- */

static void test_determinism(void)
{
    seq_lane_pattern_t pat;
    seq_stepseq_t a, b;
    cap_t ca, cb;
    uint8_t sa[64], sb[64];
    int na, nb, i;

    seq_lane_pattern_defaults(&pat);
    pat.steps = 7;
    pat.playhead = SEQ_PH_SHUF;
    pat.seed = 0xDEADBEEFu;
    for (i = 0; i < SEQ_LANE_COUNT; i++) {
        pat.step[i][(i * 3) % 7].flags = SEQ_LANE_FLAG_ON;
        pat.step[i][(i * 3) % 7].action =
            (uint8_t)(i == 2 ? SEQ_LANE_ACT_R_NOTE :
                      i == 3 ? SEQ_LANE_ACT_R_VEL :
                      i == 4 ? SEQ_LANE_ACT_RATCH : SEQ_LANE_ACT_PLAY);
        pat.step[i][(i * 3) % 7].chance = 80;
    }
    na = run_collect(&a, &pat, &ca, sa, (int)sizeof sa, 24);
    nb = run_collect(&b, &pat, &cb, sb, (int)sizeof sb, 24);
    CHECK(na == nb && memcmp(sa, sb, (size_t)na) == 0,
          "same seed gives the same playhead order");
    CHECK(ca.n == cb.n, "same seed gives the same event count");
    if (ca.n == cb.n) {
        for (i = 0; i < ca.n; i++) {
            if (memcmp(&ca.ev[i], &cb.ev[i], sizeof ca.ev[i]) != 0) break;
        }
        CHECK(i == ca.n, "same seed gives an identical event stream");
    }
}

/* ------------------------------------------------------- lane voice track --- */

static void engine_cfg(engine_t *e)
{
    engine_config_t cfg;

    engine_config_defaults(&cfg);
    cfg.max_voices = 16;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.track_type[0] = (uint8_t)engine_type_find("wavetable");
    cfg.track_polyphony[0] = 8;
    (void)engine_init(e, &cfg);
    engine_flush_params(e);
}

typedef struct {
    engine_t *e;
    seq_out_state_t *st;
} apply_ctx_t;

static void apply_emit(void *user, const seq_event_t *ev)
{
    apply_ctx_t *c = user;

    seq_apply_event_state(c->e, ev, c->st);
}

/* Two steps on one lane; the second has glide > 0 and the first is legato,
 * so the lane's voice must be retargeted.  The engine must still hold exactly
 * one voice, and the glide must not produce a non-finite sample. */
static void test_lane_voice(void)
{
    static seq_lane_pattern_t pat;
    static seq_stepseq_t ss;
    static engine_t e;
    static seq_out_state_t st;
    seq_stepseq_cfg_t cfg;
    apply_ctx_t ctx;
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    uint32_t handle0 = ENGINE_VOICE_NONE;
    int t, b, bad = 0;

    engine_cfg(&e);
    seq_out_state_init(&st);
    ctx.e = &e;
    ctx.st = &st;
    seq_lane_pattern_defaults(&pat);
    pat.steps = 4;
    pat.zoom = SEQ_LANE_ZOOM_16;
    pat.playhead = SEQ_PH_FWD;
    pat.seed = 9u;
    /* Step 0: note 60, legato past step 1's attack. */
    pat.step[0][0].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][0].note = 60;
    pat.step[0][0].length = 200;
    /* Step 1: note 72, glide 200 ms. */
    pat.step[0][1].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][1].note = 72;
    pat.step[0][1].length = 50;
    pat.step[0][1].glide = 20;
    seq_stepseq_cfg_defaults(&cfg);
    cfg.track = 0;
    seq_stepseq_bind(&ss, &pat, &cfg);
    seq_stepseq_start(&ss, 0, apply_emit, &ctx);

    /* Run into step 1 (24 ticks per step at 1/16). */
    for (t = 0; t < 26; t++)
        seq_stepseq_advance(&ss, 1, apply_emit, &ctx);
    handle0 = st.lane[0][0].handle;
    CHECK(st.lane[0][0].active, "the lane keeps a live voice across the glide");
    CHECK(handle0 != ENGINE_VOICE_NONE, "the lane voice has a handle");
    CHECK(engine_track_active(&e, 0) == 1,
          "a glide step does not allocate a second voice");
    CHECK(engine_active_voices(&e) == 1,
          "the engine holds exactly one voice for the lane");

    /* Render through the glide: one voice, finite output. */
    for (b = 0; b < 700; b++) {
        engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
        for (t = 0; t < ENGINE_BLOCK_FRAMES; t++) {
            if (!isfinite(l[t]) || !isfinite(r[t])) bad = 1;
        }
    }
    CHECK(bad == 0, "glide never produces NaN/Inf");
    CHECK(engine_track_active(&e, 0) >= 1, "the retargeted voice is still on");

    /* A legato step with no glide retargets in place too (TIE flag). */
    pat.step[0][2].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][2].note = 67;
    pat.step[0][2].length = 200;
    while (seq_stepseq_step(&ss) != 2)
        seq_stepseq_advance(&ss, 1, apply_emit, &ctx);
    seq_stepseq_advance(&ss, 2, apply_emit, &ctx);
    CHECK(engine_track_active(&e, 0) == 1,
          "a legato tie (length > 100 %) reuses the lane's voice");

    /* Stop releases every lane voice, and the engine finishes them. */
    seq_stepseq_stop(&ss, apply_emit, &ctx);
    for (b = 0; b < 1400; b++) engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
    CHECK(engine_active_voices(&e) == 0, "stop releases the lane voices");
}

/* BUG_HUNT P3: a long note (length up to 255) and a short one (down to 3) set
 * on the STEP page survive the load-time sanitise. */
static void test_length_survives_sanitise(void)
{
    static seq_lane_pattern_t pat;
    const uint8_t keep[] = { 3, 9, 150, 201, 230, 255 };
    int i;

    memset(&pat, 0, sizeof pat);
    pat.steps = 16;
    for (i = 0; i < 16; i++) seq_lane_defaults(&pat.step[0][i]);
    for (i = 0; i < 6; i++) pat.step[0][i].length = keep[i];
    seq_lane_pattern_sanitise(&pat);
    for (i = 0; i < 6; i++)
        CHECK(pat.step[0][i].length == keep[i], "step length survives the sanitise");
}

static void init_all_on_pat(seq_lane_pattern_t *pat, int steps, int zoom)
{
    int i;

    seq_lane_pattern_defaults(pat);
    pat->steps = (uint16_t)steps;
    pat->zoom = (uint8_t)zoom;
    pat->playhead = SEQ_PH_FWD;
    pat->seed = 1u;
    for (i = 0; i < steps; i++) {
        seq_lane_step_t *c = seq_lane_cell(pat, 0, i);

        if (!c) continue;
        c->flags = SEQ_LANE_FLAG_ON;
        c->note = (uint8_t)(48 + (i % 24));
        c->velocity = 100;
        c->length = 50;
    }
}

/* Changing pat.steps mid-playback must not reset to step 0 and must stay
 * phase-locked to the global transport clock (tick / d) % steps. */
static void test_steps_edit_no_restart_and_phase_locked(void)
{
    static seq_lane_pattern_t pat1, pat_ref;
    static seq_stepseq_t ss1, ss_ref;
    static cap_t cap1, cap_ref;
    seq_stepseq_cfg_t cfg;
    uint32_t t;
    int step_match_ok = 1;

    init_all_on_pat(&pat1, 16, SEQ_LANE_ZOOM_16);
    init_all_on_pat(&pat_ref, 12, SEQ_LANE_ZOOM_16);
    cap_clear(&cap1);
    cap_clear(&cap_ref);
    seq_stepseq_cfg_defaults(&cfg);
    cfg.track = 0;
    seq_stepseq_bind(&ss1, &pat1, &cfg);
    seq_stepseq_bind(&ss_ref, &pat_ref, &cfg);
    seq_stepseq_start(&ss1, 0, cap_emit, &cap1);
    seq_stepseq_start(&ss_ref, 0, cap_emit, &cap_ref);

    for (t = 0; t < 100; t++) {
        cap1.tick = t;
        cap_ref.tick = t;
        seq_stepseq_advance(&ss1, 1, cap_emit, &cap1);
        seq_stepseq_advance(&ss_ref, 1, cap_emit, &cap_ref);
    }

    /* Change steps mid-step 4 (tick 100, d = 24). */
    pat1.steps = 12;
    cap_clear(&cap1);
    cap_clear(&cap_ref);
    for (t = 100; t < 400; t++) {
        cap1.tick = t;
        cap_ref.tick = t;
        seq_stepseq_advance(&ss1, 1, cap_emit, &cap1);
        seq_stepseq_advance(&ss_ref, 1, cap_emit, &cap_ref);
        if (t == 120) {
            CHECK(seq_stepseq_step(&ss1) == 5,
                  "steps edit does not reset to step 0 at next boundary");
        }
        if (t >= 120) {
            if (seq_stepseq_step(&ss1) != seq_stepseq_step(&ss_ref) ||
                ss1.window_end != ss_ref.window_end)
                step_match_ok = 0;
        }
    }
    CHECK(step_match_ok, "steps edit stays phase-locked to global clock");
}

/* Changing pat.zoom mid-playback keeps step boundaries on multiples of d and
 * returns in exact phase with a reference track at the original zoom. */
static void test_zoom_edit_keeps_grid_sync(void)
{
    static seq_lane_pattern_t pat1, pat_ref;
    static seq_stepseq_t ss1, ss_ref;
    static cap_t cap1, cap_ref;
    seq_stepseq_cfg_t cfg;
    uint32_t t;
    int triplet_aligned = 1, return_aligned = 1, events_match = 1;
    int i;

    init_all_on_pat(&pat1, 16, SEQ_LANE_ZOOM_16);
    init_all_on_pat(&pat_ref, 16, SEQ_LANE_ZOOM_16);
    cap_clear(&cap1);
    cap_clear(&cap_ref);
    seq_stepseq_cfg_defaults(&cfg);
    cfg.track = 0;
    seq_stepseq_bind(&ss1, &pat1, &cfg);
    seq_stepseq_bind(&ss_ref, &pat_ref, &cfg);
    seq_stepseq_start(&ss1, 0, cap_emit, &cap1);
    seq_stepseq_start(&ss_ref, 0, cap_emit, &cap_ref);

    for (t = 0; t < 50; t++) {
        cap1.tick = t;
        cap_ref.tick = t;
        seq_stepseq_advance(&ss1, 1, cap_emit, &cap1);
        seq_stepseq_advance(&ss_ref, 1, cap_emit, &cap_ref);
    }

    /* Switch to 1/16T (16 ticks/step) at tick 50; next boundary must be 64. */
    pat1.zoom = SEQ_LANE_ZOOM_16T;
    for (t = 50; t < 120; t++) {
        cap1.tick = t;
        cap_ref.tick = t;
        seq_stepseq_advance(&ss1, 1, cap_emit, &cap1);
        seq_stepseq_advance(&ss_ref, 1, cap_emit, &cap_ref);
        if (t == 50)
            CHECK(ss1.window_end == 64u, "zoom edit snaps window_end to next 16T grid");
        if (t >= 64 && (t % 16u) == 0u) {
            if (seq_stepseq_step(&ss1) != (int)((t / 16u) % 16u))
                triplet_aligned = 0;
        }
    }
    CHECK(triplet_aligned, "1/16T steps stay aligned to global tick / 16");

    /* Switch back to 1/16 (24 ticks/step) at tick 120; next boundary is 144. */
    pat1.zoom = SEQ_LANE_ZOOM_16;
    cap_clear(&cap1);
    cap_clear(&cap_ref);
    for (t = 120; t < 480; t++) {
        cap1.tick = t;
        cap_ref.tick = t;
        seq_stepseq_advance(&ss1, 1, cap_emit, &cap1);
        seq_stepseq_advance(&ss_ref, 1, cap_emit, &cap_ref);
        if (t == 120)
            CHECK(ss1.window_end == 144u, "zoom return snaps window_end to next 1/16 grid");
        if (t >= 144) {
            if (seq_stepseq_step(&ss1) != seq_stepseq_step(&ss_ref) ||
                ss1.window_end != ss_ref.window_end)
                return_aligned = 0;
        }
    }
    CHECK(return_aligned, "returning to 1/16 stays in exact phase with reference");

    /* Compare ON events emitted from tick 144 onward. */
    {
        int j = 0;

        for (i = 0; i < cap_ref.n; i++) {
            if (!(cap_ref.ev[i].flags & SEQ_EVF_ON) || cap_ref.ev[i].tick < 144u)
                continue;
            while (j < cap1.n &&
                   (!(cap1.ev[j].flags & SEQ_EVF_ON) || cap1.ev[j].tick < 144u))
                j++;
            if (j >= cap1.n ||
                cap1.ev[j].tick != cap_ref.ev[i].tick ||
                cap1.ev[j].note != cap_ref.ev[i].note) {
                events_match = 0;
                break;
            }
            j++;
        }
    }
    CHECK(events_match, "returning to 1/16 emits ON events on exact reference ticks");
}

/* Starting a track mid-song (on-grid and mid-step) aligns window_end and
 * deterministic playhead position to the global clock. */
static void test_mid_song_start_aligns_to_clock(void)
{
    static seq_lane_pattern_t pat_ref, pat_a, pat_b;
    static seq_stepseq_t ss_ref, ss_a, ss_b;
    static cap_t cap_ref, cap_a, cap_b;
    seq_stepseq_cfg_t cfg;
    uint32_t t;
    int a_ok = 1, b_ok = 1;

    init_all_on_pat(&pat_ref, 16, SEQ_LANE_ZOOM_16);
    init_all_on_pat(&pat_a, 16, SEQ_LANE_ZOOM_16);
    init_all_on_pat(&pat_b, 16, SEQ_LANE_ZOOM_16);
    cap_clear(&cap_ref);
    cap_clear(&cap_a);
    cap_clear(&cap_b);
    seq_stepseq_cfg_defaults(&cfg);
    cfg.track = 0;
    seq_stepseq_bind(&ss_ref, &pat_ref, &cfg);
    seq_stepseq_bind(&ss_a, &pat_a, &cfg);
    seq_stepseq_bind(&ss_b, &pat_b, &cfg);
    seq_stepseq_start(&ss_ref, 0, cap_emit, &cap_ref);

    for (t = 0; t < 240; t++) {
        if (t == 72u) {
            cap_a.tick = t;
            seq_stepseq_start(&ss_a, t, cap_emit, &cap_a);
            CHECK(seq_stepseq_step(&ss_a) == 3 && ss_a.window_end == 96u,
                  "on-grid mid-song start aligns step and window_end");
        }
        if (t == 80u) {
            cap_b.tick = t;
            seq_stepseq_start(&ss_b, t, cap_emit, &cap_b);
            CHECK(ss_b.window_end == 96u && cap_count_on(&cap_b, 0) == 0,
                  "mid-step start waits for next grid boundary without late ON");
        }
        cap_ref.tick = t;
        seq_stepseq_advance(&ss_ref, 1, cap_emit, &cap_ref);
        if (t >= 72u) {
            cap_a.tick = t;
            seq_stepseq_advance(&ss_a, 1, cap_emit, &cap_a);
            if (seq_stepseq_step(&ss_a) != seq_stepseq_step(&ss_ref) ||
                ss_a.window_end != ss_ref.window_end)
                a_ok = 0;
        }
        if (t >= 80u) {
            cap_b.tick = t;
            seq_stepseq_advance(&ss_b, 1, cap_emit, &cap_b);
            if (t >= 96u &&
                (seq_stepseq_step(&ss_b) != seq_stepseq_step(&ss_ref) ||
                 ss_b.window_end != ss_ref.window_end))
                b_ok = 0;
        }
    }
    CHECK(a_ok, "on-grid mid-song start stays in lockstep with reference");
    CHECK(b_ok, "mid-step mid-song start enters in lockstep on next boundary");
    CHECK(cap_first_on(&cap_a, 0) && cap_first_on(&cap_a, 0)->tick == 72u,
          "on-grid mid-song start fires first ON at tick 72");
    CHECK(cap_first_on(&cap_b, 0) && cap_first_on(&cap_b, 0)->tick == 96u,
          "mid-step start fires first ON on next boundary tick 96");
}

/* Editing steps right on a boundary (ss.tick == ss.window_end) must fire that
 * boundary step instead of dropping it. */
static void test_boundary_edit_does_not_drop_step(void)
{
    static seq_lane_pattern_t pat;
    static seq_stepseq_t ss;
    static cap_t cap;
    seq_stepseq_cfg_t cfg;
    uint32_t t;
    const cap_ev_t *ev;

    init_all_on_pat(&pat, 16, SEQ_LANE_ZOOM_16);
    cap_clear(&cap);
    seq_stepseq_cfg_defaults(&cfg);
    cfg.track = 0;
    seq_stepseq_bind(&ss, &pat, &cfg);
    seq_stepseq_start(&ss, 0, cap_emit, &cap);

    for (t = 0; t < 96u; t++) {
        cap.tick = t;
        seq_stepseq_advance(&ss, 1, cap_emit, &cap);
    }
    /* At t = 96, ss.tick == 96 == ss.window_end (boundary step 4 pending). */
    CHECK(ss.tick == 96u && ss.window_end == 96u,
          "test setup stops right on step boundary 96");
    cap_clear(&cap);
    pat.steps = 12;
    cap.tick = 96u;
    seq_stepseq_advance(&ss, 1, cap_emit, &cap);
    ev = cap_first_on(&cap, 0);
    CHECK(seq_stepseq_step(&ss) == 4 && ev && ev->tick == 96u &&
          ev->note == (uint8_t)(48 + 4),
          "boundary edit fires step 4 on tick 96 without dropping it");
}

/* Editing steps/zoom while bound and stopped must be picked up by
 * seq_stepseq_start so the first advance does not cancel the entry step. */
static void test_start_refreshes_stale_settings(void)
{
    static seq_lane_pattern_t pat;
    static seq_stepseq_t ss;
    static cap_t cap;
    seq_stepseq_cfg_t cfg;
    const cap_ev_t *ev;

    init_all_on_pat(&pat, 16, SEQ_LANE_ZOOM_16);
    cap_clear(&cap);
    seq_stepseq_cfg_defaults(&cfg);
    cfg.track = 0;
    seq_stepseq_bind(&ss, &pat, &cfg);

    /* Edit while stopped before mid-song start at tick 64 (4 * 16). */
    pat.steps = 12;
    pat.zoom = SEQ_LANE_ZOOM_16T;
    cap.tick = 64u;
    seq_stepseq_start(&ss, 64u, cap_emit, &cap);
    seq_stepseq_advance(&ss, 1, cap_emit, &cap);
    ev = cap_first_on(&cap, 0);
    CHECK(seq_stepseq_step(&ss) == 4 && ss.window_end == 80u &&
          ev && ev->tick == 64u && ev->note == (uint8_t)(48 + 4),
          "mid-song start refreshes stale steps/zoom and fires step 4 at tick 64");
}

/* Glide links (2026-12-03): a note linked from another lane slides from
 * that lane's previous note, and one note can feed several. */
static void test_glide_link(void)
{
    static seq_lane_pattern_t pat;
    static seq_stepseq_t ss;
    static engine_t e;
    static seq_out_state_t st;
    seq_stepseq_cfg_t cfg;
    apply_ctx_t ctx;
    const engine_voice_t *v1, *v2;
    int t;

    engine_cfg(&e);
    seq_out_state_init(&st);
    ctx.e = &e;
    ctx.st = &st;
    seq_lane_pattern_defaults(&pat);
    pat.steps = 4;
    pat.zoom = SEQ_LANE_ZOOM_16;
    pat.playhead = SEQ_PH_FWD;
    /* Lane 0: C4 on step 0.  Lanes 1 and 2 on step 1 both glide from it. */
    pat.step[0][0].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][0].note = 60;
    pat.step[1][1].flags = (uint8_t)(SEQ_LANE_FLAG_ON | SEQ_LANE_FLAG_LINK |
                                     (0u << SEQ_LANE_LINK_SHIFT));
    pat.step[1][1].note = 72;
    pat.step[1][1].glide = 20;
    pat.step[2][1] = pat.step[1][1];
    pat.step[2][1].note = 67;
    CHECK(seq_lane_link_src(&pat.step[1][1]) == 0, "the link names lane 0");
    CHECK(seq_lane_prev_on(&pat, 0, 1) == 0 && seq_lane_prev_on(&pat, 1, 1) < 0,
          "prev_on finds the source note");

    seq_stepseq_cfg_defaults(&cfg);
    cfg.track = 0;
    seq_stepseq_bind(&ss, &pat, &cfg);
    seq_stepseq_start(&ss, 0, apply_emit, &ctx);
    for (t = 0; t < 26; t++)
        seq_stepseq_advance(&ss, 1, apply_emit, &ctx);

    v1 = st.lane[0][1].active ? &e.voices[st.lane[0][1].handle & 0xFFFFu] : NULL;
    v2 = st.lane[0][2].active ? &e.voices[st.lane[0][2].handle & 0xFFFFu] : NULL;
    CHECK(v1 && v1->note == 72 && v1->pitch_applied <= -1100,
          "lane 1 starts at the linked note's pitch (C4 under C5)");
    CHECK(v2 && v2->note == 67 && v2->pitch_applied <= -600,
          "lane 2 starts at the same source pitch (fan-out)");
    CHECK(v1 && v2 && v1->cents_blocks > 0 && v2->cents_blocks > 0,
          "both are sliding");

    /* The source plays an octave up (OCT UP): the glide starts from the
     * pitch that sounded, C5, not the stored C4. */
    {
        static seq_lane_pattern_t p2;
        static seq_stepseq_t s2;
        static engine_t e2;
        static seq_out_state_t st2;
        apply_ctx_t c2;
        const engine_voice_t *v;

        engine_cfg(&e2);
        seq_out_state_init(&st2);
        c2.e = &e2;
        c2.st = &st2;
        p2 = pat;
        p2.step[0][0].action = SEQ_LANE_ACT_OCT_UP;
        p2.step[2][1].flags = 0;
        seq_stepseq_bind(&s2, &p2, &cfg);
        seq_stepseq_start(&s2, 0, apply_emit, &c2);
        for (t = 0; t < 26; t++)
            seq_stepseq_advance(&s2, 1, apply_emit, &c2);
        v = st2.lane[0][1].active ? &e2.voices[st2.lane[0][1].handle & 0xFFFFu]
                                  : NULL;
        CHECK(v && v->note == 72 && v->pitch_applied > -100 &&
              v->pitch_applied < 100,
              "a link glides from the pitch the source played (OCT UP)");
    }

    /* Older firmware drops the link bits on load: plain own-lane glide. */
    {
        seq_lane_step_t c = pat.step[1][1];

        c.flags = (uint8_t)(c.flags & (SEQ_LANE_FLAG_ON | SEQ_LANE_FLAG_LOCKED |
                                       SEQ_LANE_FLAG_SAMPLE));
        CHECK(seq_lane_link_src(&c) < 0, "without the flag there is no link");
    }
}

/* A lane note that has to steal a voice still gets its lane's bend. */
static void test_stolen_bend(void)
{
    static engine_t e;
    engine_config_t cfg;
    float l[ENGINE_BLOCK_FRAMES], r[ENGINE_BLOCK_FRAMES];
    uint32_t h;
    int b, i, found = 0;

    engine_config_defaults(&cfg);
    cfg.max_voices = 16;
    cfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    cfg.track_type[0] = (uint8_t)engine_type_find("wavetable");
    cfg.track_polyphony[0] = 1;
    (void)engine_init(&e, &cfg);
    engine_flush_params(&e);
    h = engine_note_on_lane_locked_cents(&e, 0, 60, 0.8f, 0, NULL, 0, 700);
    CHECK(h != ENGINE_VOICE_NONE && e.voices[h & 0xFFFFu].bend == 700,
          "a lane note starts with its bend");
    h = engine_note_on_lane_locked_cents(&e, 0, 64, 0.8f, 0, NULL, 0, 700);
    CHECK(h == ENGINE_VOICE_NONE, "polyphony 1: the second note steals");
    for (b = 0; b < 40; b++) engine_render(&e, l, r, ENGINE_BLOCK_FRAMES);
    for (i = 0; i < 16; i++) {
        const engine_voice_t *v = &e.voices[i];

        if (v->active && !v->retiring && v->note == 64) {
            found = 1;
            CHECK(v->bend == 700 && v->pitch_applied == 700,
                  "the stolen note starts bent like its lane");
        }
    }
    CHECK(found, "the stolen note started after the fade");
}

/* Issue #1: 13-bit EXTLEN arbitrary note length (1/32 ST .. 16 BARS) and
 * v0.5.5 legacy backward-compatible length decoding + action preservation. */
static void test_extlen_and_compat(void)
{
    static seq_lane_pattern_t pat;
    static seq_stepseq_t ss;
    static cap_t rec;
    seq_stepseq_cfg_t cfg;
    seq_lane_step_t s;
    const uint32_t step16 = 24u; /* 1/16 step at 96 PPQN */

    /* Legacy v0.5.5 cell (EXTLEN = 0): length=75 -> 18 ticks, length=255 -> TIE. */
    memset(&s, 0, sizeof s);
    s.flags = SEQ_LANE_FLAG_ON;
    s.length = 75u;
    s.action = SEQ_LANE_ACT_OCT_UP;
    CHECK(seq_lane_length_32(&s) == 24, "legacy length 75 decodes to 24/32 ST");
    CHECK(seq_lane_length_ticks(&s, step16) == 18u, "legacy length 75 -> 18 ticks");
    CHECK(seq_lane_action(&s) == SEQ_LANE_ACT_OCT_UP, "legacy action intact");
    CHECK(!seq_lane_is_tie(&s), "length 75 is not tie");
    s.length = 255u;
    CHECK(seq_lane_is_tie(&s), "legacy length 255 is tie");

    /* Default 24/32 ST keeps legacy encoding (EXTLEN=0, length=75). */
    seq_lane_set_length_32(&s, SEQ_LANE_LEN32_DEF);
    CHECK((s.flags & SEQ_LANE_FLAG_EXTLEN) == 0u && s.length == 75u,
          "default len32=24 writes legacy length=75");
    CHECK(seq_lane_action(&s) == SEQ_LANE_ACT_OCT_UP,
          "default len32 write preserves action");

    /* Arbitrary 13-bit len32 values with every action 0..7. */
    {
        static const int cases[][2] = {
            { 1, 1 },         /* 1/32 ST -> 1 tick (clamped >= 1) */
            { 4, 3 },         /* 1/8 ST -> 3 ticks */
            { 416, 312 },     /* 13 ST -> 312 ticks */
            { 432, 324 },     /* 13.5 ST -> 324 ticks */
            { 576, 432 },     /* 1 BAR + 2 ST (18 ST) -> 432 ticks */
            { 548, 411 },     /* 1 BAR + 1.125 ST (17.125 ST) -> 411 ticks */
            { 8192, 6144 }    /* 16 BARS (256 ST) -> 6144 ticks */
        };
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            int act = (int)(i % SEQ_LANE_ACT_COUNT);

            memset(&s, 0, sizeof s);
            s.flags = SEQ_LANE_FLAG_ON;
            seq_lane_set_action(&s, act);
            seq_lane_set_length_32(&s, cases[i][0]);
            CHECK((s.flags & SEQ_LANE_FLAG_EXTLEN) != 0u, "EXTLEN bit set");
            CHECK(seq_lane_length_32(&s) == cases[i][0],
                  "len32 round-trips exactly");
            CHECK(seq_lane_length_ticks(&s, step16) == (uint32_t)cases[i][1],
                  "len32 produces exact ticks at 1/16");
            CHECK(seq_lane_action(&s) == act,
                  "set_length_32 preserves action bits");
            seq_lane_set_action(&s, (act + 3) % SEQ_LANE_ACT_COUNT);
            CHECK(seq_lane_length_32(&s) == cases[i][0],
                  "set_action preserves upper 5 len32 bits");
        }
    }

    /* Playback emits note-off at exact tick 411 for 1 BAR + 1.125 ST (len32=548). */
    seq_lane_pattern_defaults(&pat);
    (void)seq_lane_pattern_resize(&pat, 32);
    pat.zoom = SEQ_LANE_ZOOM_16;
    pat.step[0][0].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][0].note = 60;
    pat.step[0][0].velocity = 100;
    seq_lane_set_action(&pat.step[0][0], SEQ_LANE_ACT_OCT_UP);
    seq_lane_set_length_32(&pat.step[0][0], 548);
    seq_lane_pattern_sanitise(&pat);
    CHECK(seq_lane_length_32(&pat.step[0][0]) == 548 &&
          seq_lane_action(&pat.step[0][0]) == SEQ_LANE_ACT_OCT_UP,
          "sanitise preserves EXTLEN len32 and action");

    memset(&rec, 0, sizeof rec);
    seq_stepseq_cfg_defaults(&cfg);
    seq_stepseq_bind(&ss, &pat, &cfg);
    seq_stepseq_start(&ss, 0, cap_emit, &rec);
    for (int t = 0; t <= 420; t++) {
        rec.tick = (uint32_t)t;
        seq_stepseq_advance(&ss, 1, cap_emit, &rec);
    }
    CHECK(rec.n >= 2 && (rec.ev[0].flags & SEQ_EVF_ON) &&
          rec.ev[0].note == 72 && rec.ev[0].tick == 0u,
          "EXTLEN step fires with OCT+1 action");
    {
        int found_off_411 = 0;
        for (int i = 0; i < rec.n; i++)
            if (!(rec.ev[i].flags & SEQ_EVF_ON) && rec.ev[i].tick == 411u)
                found_off_411 = 1;
        CHECK(found_off_411,
              "1 BAR + 1.125 ST note-off fires at exact tick 411");
    }
}

/* Issue #2: Beat-synced glide BPM tracking, ms math, and event emission. */
static void test_synced_glide_bpm(void)
{
    static seq_lane_pattern_t pat;
    static seq_stepseq_t ss;
    static cap_t rec;
    seq_stepseq_cfg_t cfg;

    /* Unit math: 2 ST (105) at 1/16 (24 ticks): 48 ticks = 250ms @ 120 BPM,
     * 500ms @ 60 BPM, 167ms @ 180 BPM. */
    CHECK(seq_lane_glide_ms(0, 24u, 120000u) == 0u, "glide OFF = 0 ms");
    CHECK(seq_lane_glide_ms(25, 24u, 120000u) == 250u, "glide 25 = 250 ms");
    CHECK(seq_lane_glide_ms(100, 24u, 120000u) == 1000u, "glide 100 = 1000 ms");
    CHECK(seq_lane_glide_is_sync(100) == 0 && seq_lane_glide_is_sync(101) == 1,
          "sync boundary at 101");
    CHECK(seq_lane_glide_ms(SEQ_GLIDE_SYNC_BASE + 4, 24u, 120000u) == 250u,
          "2 ST @ 120 BPM = 250 ms");
    CHECK(seq_lane_glide_ms(SEQ_GLIDE_SYNC_BASE + 4, 24u, 60000u) == 500u,
          "2 ST @ 60 BPM = 500 ms");
    CHECK(seq_lane_glide_ms(SEQ_GLIDE_SYNC_BASE + 4, 24u, 180000u) == 167u,
          "2 ST @ 180 BPM = 167 ms");
    /* 1 BAR (111) is fixed 384 ticks regardless of ZOOM (1/16 vs 1/8). */
    CHECK(seq_lane_glide_ms(SEQ_GLIDE_SYNC_BASE + 10, 24u, 120000u) == 2000u &&
          seq_lane_glide_ms(SEQ_GLIDE_SYNC_BASE + 10, 48u, 120000u) == 2000u,
          "1 BAR glide is 2000 ms independent of ZOOM");
    /* 4 BARS (113) @ 20 BPM = 48000 ms (fits in uint16_t without overflow). */
    CHECK(seq_lane_glide_ms(SEQ_GLIDE_SYNC_BASE + 12, 24u, 20000u) == 48000u,
          "4 BARS @ 20 BPM = 48000 ms without 32-bit overflow");
    /* ZOOM refine scaling: 2 ST (105) * 2 -> 4 ST (107); 1 BAR (111) unchanged. */
    CHECK(seq_lane_glide_scale(SEQ_GLIDE_SYNC_BASE + 4, 2) ==
          SEQ_GLIDE_SYNC_BASE + 6, "refine 2x scales 2 ST -> 4 ST");
    CHECK(seq_lane_glide_scale(SEQ_GLIDE_SYNC_BASE + 10, 2) ==
          SEQ_GLIDE_SYNC_BASE + 10, "refine 2x keeps 1 BAR fixed");

    /* Live emission through seq_stepseq tracks bpm_milli. */
    seq_lane_pattern_defaults(&pat);
    pat.steps = 4;
    pat.zoom = SEQ_LANE_ZOOM_16;
    pat.step[0][0].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][0].note = 60;
    pat.step[0][0].velocity = 100;
    pat.step[0][0].glide = (uint8_t)(SEQ_GLIDE_SYNC_BASE + 4); /* 2 ST */
    seq_lane_pattern_sanitise(&pat);
    CHECK(pat.step[0][0].glide == SEQ_GLIDE_SYNC_BASE + 4,
          "sanitise preserves synced glide 101..113");

    memset(&rec, 0, sizeof rec);
    seq_stepseq_cfg_defaults(&cfg);
    seq_stepseq_bind(&ss, &pat, &cfg);
    seq_stepseq_set_bpm_milli(&ss, 60000u);
    seq_stepseq_start(&ss, 0, cap_emit, &rec);
    rec.tick = 0u;
    seq_stepseq_advance(&ss, 1, cap_emit, &rec);
    CHECK(rec.n >= 1 && (rec.ev[0].flags & SEQ_EVF_ON) &&
          rec.ev[0].glide_ms == 500,
          "stepseq emits 2 ST synced glide as 500 ms at 60 BPM");
    seq_stepseq_set_bpm_milli(&ss, 120000u);
    memset(&rec, 0, sizeof rec);
    for (int t = 1; t <= 96; t++) {
        rec.tick = (uint32_t)t;
        seq_stepseq_advance(&ss, 1, cap_emit, &rec);
    }
    {
        int saw_250 = 0;
        for (int i = 0; i < rec.n; i++)
            if ((rec.ev[i].flags & SEQ_EVF_ON) && rec.ev[i].glide_ms == 250)
                saw_250 = 1;
        CHECK(saw_250, "live BPM change updates synced glide to 250 ms at 120 BPM");
    }
}

typedef struct {
    engine_t *e;
    seq_out_state_t *st;
} out_sink_t;

static void out_sink_emit(void *user, const seq_event_t *ev)
{
    out_sink_t *s = user;

    seq_apply_event_state(s->e, ev, s->st);
}

/* seq-4: SLIDE/TIE suppresses SEQ_EVF_OFF for the outgoing note so the lane
 * voice retargets cleanly; seq/out.c must not leak MOD envelope held count. */
static void test_slide_tie_mod_env_release(void)
{
    static engine_t eng;
    static seq_out_state_t ost;
    static seq_lane_pattern_t pat;
    static seq_stepseq_t ss;
    seq_stepseq_cfg_t cfg;
    out_sink_t sink = { &eng, &ost };
    mod_env_cfg_t ec;
    float mout[MOD_DEST_COUNT];
    float lbuf[32], rbuf[32];
    int i, t;

    engine_config_t ecfg;

    engine_config_defaults(&ecfg);
    ecfg.max_voices = 16;
    ecfg.voice_budget = ENGINE_BUDGET_UNLIMITED;
    ecfg.track_type[0] = (uint8_t)engine_type_find("wavetable");
    ecfg.track_polyphony[0] = 8;
    (void)engine_init(&eng, &ecfg);
    engine_flush_params(&eng);
    seq_out_state_init(&ost);
    mod_init(44100.0f, 1u);

    memset(&ec, 0, sizeof ec);
    ec.a_ms = 1.0f;
    ec.d_ms = 5.0f;
    ec.s = 0.7f;
    ec.r_ms = 5.0f;
    ec.shape = MOD_ENV_LIN;
    ec.trig = MOD_TRIG_RETRIG;
    ec.loop = MOD_ENV_LOOP_OFF;
    (void)mod_env_cfg_set(0, 0, &ec);

    seq_lane_pattern_defaults(&pat);
    pat.steps = 8;
    pat.zoom = SEQ_LANE_ZOOM_16;
    /* Step 0: note 60, length 200% (ties across step 1) */
    pat.step[0][0].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][0].note = 60;
    pat.step[0][0].velocity = 100;
    pat.step[0][0].length = 200;
    /* Step 1: note 64, glide 100ms, length 50% (OFF at tick 36) */
    pat.step[0][1].flags = SEQ_LANE_FLAG_ON;
    pat.step[0][1].note = 64;
    pat.step[0][1].velocity = 100;
    pat.step[0][1].glide = 10;
    pat.step[0][1].length = 50;

    seq_stepseq_cfg_defaults(&cfg);
    cfg.track = 0;
    seq_stepseq_bind(&ss, &pat, &cfg);
    seq_stepseq_start(&ss, 0, out_sink_emit, &sink);

    /* Advance through steps 0..1 (ticks 0..47): note ON at 0, slide at 24,
     * note OFF at 36.  Render 1 block per tick so voices stay alive. */
    for (t = 0; t < 48; t++) {
        seq_stepseq_advance(&ss, 1, out_sink_emit, &sink);
        engine_render(&eng, lbuf, rbuf, 32);
        mod_eval_track(0, mout);
        if (t == 26)
            CHECK(mod_source(0, MOD_SRC_E1) > 0.0f,
                  "seq-4: MOD E1 active during slide/tie");
    }
    /* Step 1 released at tick 36; advance 200 blocks (~145 ms >> 5 ms release). */
    for (i = 0; i < 200; i++)
        mod_eval_track(0, mout);
    /* MOD_SRC_E1 outputs 2*level - 1, so IDLE (level == 0) is -1.0f. */
    CHECK(mod_source(0, MOD_SRC_E1) <= -0.99f,
          "seq-4: MOD E1 releases to IDLE after SLIDE/TIE note-off (no held leak)");
}

/* seq-15 part 1 & seq-14 part 3:
 * - SEQ_PH_2F_1B reaches all N steps up to N=256 (cycle 4*N = 1024).
 * - seq_stepseq_start() fires mod_step() on Step 0. */
static void test_2f1b_long_and_step0_mod(void)
{
    static seq_lane_pattern_t pat;
    static seq_stepseq_t ss;
    seq_stepseq_cfg_t cfg;
    uint8_t seen[256];
    int i, visited = 0;

    /* seq-15: 2F_1B on N=160 and N=256 visits every step 0..N-1. */
    seq_lane_pool_init();
    seq_lane_pattern_defaults(&pat);
    (void)seq_lane_pattern_resize(&pat, 160);
    pat.zoom = SEQ_LANE_ZOOM_16;
    pat.playhead = SEQ_PH_2F_1B;
    seq_stepseq_cfg_defaults(&cfg);
    seq_stepseq_bind(&ss, &pat, &cfg);
    seq_stepseq_start(&ss, 0, NULL, NULL);
    CHECK(ss.seq_len == 640u, "seq-15: 2F_1B N=160 has seq_len=640");
    memset(seen, 0, sizeof seen);
    seen[seq_stepseq_step(&ss)] = 1;
    for (i = 0; i < 640; i++) {
        seq_stepseq_advance(&ss, 24, NULL, NULL);
        seen[seq_stepseq_step(&ss)] = 1;
    }
    for (i = 0; i < 160; i++) visited += seen[i];
    CHECK(visited == 160, "seq-15: 2F_1B N=160 visits all 160 steps");

    (void)seq_lane_pattern_resize(&pat, 256);
    seq_stepseq_bind(&ss, &pat, &cfg);
    seq_stepseq_start(&ss, 0, NULL, NULL);
    CHECK(ss.seq_len == 1024u, "seq-15: 2F_1B N=256 has seq_len=1024");
    memset(seen, 0, sizeof seen);
    visited = 0;
    seen[seq_stepseq_step(&ss)] = 1;
    for (i = 0; i < 1024; i++) {
        seq_stepseq_advance(&ss, 24, NULL, NULL);
        seen[seq_stepseq_step(&ss)] = 1;
    }
    for (i = 0; i < 256; i++) visited += seen[i];
    CHECK(visited == 256, "seq-15: 2F_1B N=256 visits all 256 steps");

    /* seq-14 part 3: Step 0 updates MOD_SRC_STEP immediately on start. */
    (void)seq_lane_pattern_resize(&pat, 16);
    pat.playhead = SEQ_PH_FWD;
    seq_stepseq_bind(&ss, &pat, &cfg);
    {
        mod_step_cfg_t sc;
        float mout[MOD_DEST_COUNT];

        mod_init(44100.0f, 1u);
        memset(&sc, 0, sizeof sc);
        sc.dir = MOD_STEP_REV;
        sc.divider = 1u;
        sc.smooth_ms = 0.0f;
        (void)mod_step_cfg_set(0, &sc);
        seq_stepseq_start(&ss, 0u, NULL, NULL);
        mod_eval_track(0, mout);
        /* In REV mode step 0 maps to 1.0 -> MOD_SRC_STEP outputs +1.0. */
        CHECK(mod_source(0, MOD_SRC_STEP) > 0.9f,
              "seq-14: Step 0 updates MOD_SRC_STEP immediately on start");
    }
    seq_lane_pattern_release(&pat);
}

int main(void)
{
    test_length_survives_sanitise();
    test_extlen_and_compat();
    test_synced_glide_bpm();
    test_orders();
    test_order_literals();
    test_drunk();
    test_shuf();
    test_rand();
    test_actions();
    test_ratchet_curve();
    test_ratchet_rate();
    test_jump();
    test_nudge();
    test_determinism();
    test_lane_voice();
    test_glide_link();
    test_stolen_bend();
    test_steps_edit_no_restart_and_phase_locked();
    test_zoom_edit_keeps_grid_sync();
    test_mid_song_start_aligns_to_clock();
    test_boundary_edit_does_not_drop_step();
    test_start_refreshes_stale_settings();
    test_slide_tie_mod_env_release();
    test_2f1b_long_and_step0_mod();
    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
