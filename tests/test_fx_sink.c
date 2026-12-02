/* FX board -> DSP parameter sink: the DELAY board's PING switch.
 *
 * The board declares PING (MONO/PING) and the delay DSP has a pingpong
 * parameter, but the sink used to drop slot 3, so the screen changed and
 * the effect did not.  This drives the real s_u11_fx_sinks command/get
 * paths and checks the command carries FX_PARAM_GLOB_DEL_PINGPONG. */

#include <stdio.h>
#include <string.h>

#include "composer_internal.h"
#include "ui_fxpage.h"
#include "fx/fx_params.h"
#include "rt/cmd.h"

static int checks, fails;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

/* The command ring the sink pushes into (rt/cmd.h). */
cmd_ring_t g_seq_cmd;
volatile uint32_t g_drops;
uint32_t g_seq_sent;

void composer_pendsv_kick(void) { }

/* Only the global value array is read by the DELAY get path. */
static float s_glob[FX_PARAM_GLOB_COUNT];

const float *fx_global_values(void) { return s_glob; }

static int pop_cmd(cmd_t *out)
{
    return cmd_pop(&g_seq_cmd, out);
}

static void send(int board, int slot, int track, float value)
{
    ui_fx_cmd_t c;

    memset(&c, 0, sizeof c);
    c.op = UI_FX_OP_SET;
    c.board = (uint8_t)board;
    c.slot = (uint8_t)slot;
    c.track = (uint8_t)track;
    c.value = value;
    CHECK(s_u11_fx_sinks.command(NULL, &c) == 0, "the sink accepts the edit");
}

static void test_delay_ping(void)
{
    cmd_t c;

    cmd_ring_init(&g_seq_cmd);
    memset(s_glob, 0, sizeof s_glob);
    s_glob[FX_PARAM_GLOB_DEL_PINGPONG] = 1.0f;

    send(UI_FX_BOARD_DELAY, 3, 0, 1.0f);
    CHECK(pop_cmd(&c) == 0, "PING sends one command");
    CHECK(c.type == CMD_PARAM_SET, "PING is a parameter set");
    CHECK(c.domain == CMD_DOMAIN_FX, "PING goes to the FX domain");
    CHECK(c.scope == CMD_SCOPE_GLOBAL, "PING is a global delay parameter");
    CHECK(c.a == FX_PARAM_GLOB_DEL_PINGPONG, "PING writes the pingpong address");
    CHECK(c.value == 1.0f, "PING ON writes 1");

    send(UI_FX_BOARD_DELAY, 3, 0, 0.0f);
    CHECK(pop_cmd(&c) == 0, "MONO sends one command");
    CHECK(c.a == FX_PARAM_GLOB_DEL_PINGPONG, "MONO writes the pingpong address");
    CHECK(c.value == 0.0f, "MONO writes 0");

    {
        float v = -1.0f;

        s_glob[FX_PARAM_GLOB_DEL_PINGPONG] = 0.0f;
        CHECK(s_u11_fx_sinks.get(NULL, UI_FX_BOARD_DELAY, 3, 0, &v) == 0,
              "the board reads PING back from the DSP");
        CHECK(v == 0.0f, "PING reads MONO");
        s_glob[FX_PARAM_GLOB_DEL_PINGPONG] = 1.0f;
        CHECK(s_u11_fx_sinks.get(NULL, UI_FX_BOARD_DELAY, 3, 0, &v) == 0,
              "the board reads PING back from the DSP");
        CHECK(v == 1.0f, "PING reads PING");
    }
}

/* BUG_HUNT 31: TEMPO -> MS -> TEMPO returns to the same division. */
static void test_delay_division_kept(void)
{
    cmd_t c;

    cmd_ring_init(&g_seq_cmd);
    memset(s_glob, 0, sizeof s_glob);
    s_glob[FX_PARAM_GLOB_DEL_SYNC] = 5.0f;          /* TEMPO, division 5 */
    send(UI_FX_BOARD_DELAY, 1, 0, 0.0f);            /* to MS */
    CHECK(pop_cmd(&c) == 0 && c.value == 0.0f, "MS clears SYNC");
    s_glob[FX_PARAM_GLOB_DEL_SYNC] = 0.0f;
    send(UI_FX_BOARD_DELAY, 1, 0, 1.0f);            /* back to TEMPO */
    CHECK(pop_cmd(&c) == 0 && c.value == 5.0f,
          "TEMPO restores the division MS left");
}

/* BUG_HUNT 19: the DUCKER has an explicit ON knob; MODE and SC SRC no longer
 * switch it on or off behind the player's back. */
static void test_ducker_on_knob(void)
{
    cmd_t c;

    cmd_ring_init(&g_seq_cmd);
    send(UI_FX_BOARD_DUCKER, 8, 3, 0.0f);                 /* MODE = COMP */
    CHECK(pop_cmd(&c) == 0 && c.a == FX_PARAM_TRK_DUCK_MODE, "MODE writes MODE");
    CHECK(pop_cmd(&c) != 0, "MODE does not touch ON");
    send(UI_FX_BOARD_DUCKER, 10, 3, 2.0f);                /* SC SRC = TRIG */
    CHECK(pop_cmd(&c) == 0 && c.a == FX_PARAM_TRK_DUCK_SC_SOURCE, "SC SRC writes SC SRC");
    CHECK(pop_cmd(&c) != 0, "SC SRC TRIG does not switch the ducker on");
    send(UI_FX_BOARD_DUCKER, 14, 3, 1.0f);                /* ON */
    CHECK(pop_cmd(&c) == 0 && c.a == FX_PARAM_TRK_DUCK_ON && c.value == 1.0f,
          "ON switches the ducker on");
    send(UI_FX_BOARD_DUCKER, 14, 3, 0.0f);
    CHECK(pop_cmd(&c) == 0 && c.a == FX_PARAM_TRK_DUCK_ON && c.value == 0.0f,
          "OFF bypasses the ducker");
}

/* BUG_HUNT 18: SLAP TONE, LOW CUT, HIGH CUT and SAT reach the DSP. */
static void test_slap_knobs(void)
{
    static const struct { int slot, addr; float in, out; } t[] = {
        { 3, FX_PARAM_TRK_INS_P5, 140.0f, 140.0f },
        { 5, FX_PARAM_TRK_INS_P6, 7200.0f, 7200.0f },
        { 6, FX_PARAM_TRK_INS_P7, 20.0f, 20.0f },
    };
    cmd_t c;

    cmd_ring_init(&g_seq_cmd);
    for (int i = 0; i < 3; i++) {
        send(UI_FX_BOARD_SLAP, t[i].slot, 2, t[i].in);
        CHECK(pop_cmd(&c) == 0 && c.a == t[i].addr && c.value == t[i].out,
              "SLAP LOW CUT / HIGH CUT / SAT write their DSP parameter");
    }
    send(UI_FX_BOARD_SLAP, 2, 2, 100.0f);                 /* TONE 100 % */
    CHECK(pop_cmd(&c) == 0, "TONE sends");
    CHECK(c.a == FX_PARAM_TRK_INS_P4 && c.value > 15000.0f,
          "SLAP TONE writes Hz");
}

static void test_reso_knobs(void)
{
    cmd_t c;

    cmd_ring_init(&g_seq_cmd);
    send(UI_FX_BOARD_RESONATOR, 5, 2, 3.0f);
    CHECK(pop_cmd(&c) == 0 && c.a == FX_PARAM_TRK_INS_P6 && c.value == 3.0f,
          "RESONATOR CHORD reaches the DSP");
    send(UI_FX_BOARD_RESONATOR, 6, 2, 80.0f);
    CHECK(pop_cmd(&c) == 0 && c.a == FX_PARAM_TRK_INS_P7 && c.value == 80.0f,
          "RESONATOR BRIGHT reaches the DSP");
}

static void test_heavy_knobs(void)
{
    static const struct { int board, slot, addr; } t[] = {
        { UI_FX_BOARD_LIQUID, 1, FX_PARAM_TRK_INS_P8 },     /* SCALE    */
        { UI_FX_BOARD_LIQUID, 2, FX_PARAM_TRK_INS_P9 },     /* CHORD    */
        { UI_FX_BOARD_LIQUID, 6, FX_PARAM_TRK_INS_P10 },    /* GRAIN SZ */
        { UI_FX_BOARD_LIQUID, 7, FX_PARAM_TRK_INS_P2 },     /* RES CLD  */
        { UI_FX_BOARD_LIQUID, 9, FX_PARAM_TRK_INS_P11 },    /* DAMPING  */
        { UI_FX_BOARD_LIQUID, 10, FX_PARAM_TRK_INS_P12 },   /* FREEZE   */
        { UI_FX_BOARD_SHATTER, 0, FX_PARAM_TRK_INS_P10 },   /* MATERIAL */
        { UI_FX_BOARD_SHATTER, 1, FX_PARAM_TRK_INS_P11 },   /* PRESET   */
        { UI_FX_BOARD_SHATTER, 2, FX_PARAM_TRK_INS_P12 },   /* SCALE    */
    };
    cmd_t c;

    cmd_ring_init(&g_seq_cmd);
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        send(t[i].board, t[i].slot, 2, 1.0f);
        CHECK(pop_cmd(&c) == 0 && c.a == t[i].addr,
              "LIQUID / SHATTER board knobs reach their DSP parameter");
    }
}

/* W-15: the reverb board's four DUCK cells reach the global parameters. */
static void test_reverb_duck_knobs(void)
{
    static const struct { int slot; int addr; float in, out; } t[] = {
        { 9, FX_PARAM_GLOB_REV_DUCK_ON, 1.0f, 1.0f },
        { 10, FX_PARAM_GLOB_REV_DUCK_TRACK, 5.0f, 4.0f },     /* board 1..16 -> track 0..15 */
        { 11, FX_PARAM_GLOB_REV_DUCK_DEPTH, 60.0f, 60.0f },
        { 12, FX_PARAM_GLOB_REV_DUCK_REL, 300.0f, 300.0f },
    };
    cmd_t c;

    cmd_ring_init(&g_seq_cmd);
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        send(UI_FX_BOARD_REVERB, t[i].slot, 0, t[i].in);
        CHECK(pop_cmd(&c) == 0 && c.a == t[i].addr && c.value == t[i].out,
              "REVERB DUCK cells write their global parameter");
    }
}

int main(void)
{
    test_delay_ping();
    test_delay_division_kept();
    test_ducker_on_knob();
    test_slap_knobs();
    test_reso_knobs();
    test_heavy_knobs();
    test_reverb_duck_knobs();
    printf("test_fx_sink: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
