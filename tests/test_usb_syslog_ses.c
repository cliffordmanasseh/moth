/* Host unit test for the paced multi-line SES dump in usb_syslog.c.
 *
 * The production source is included directly so the static dump state
 * machine is exercised exactly as it is compiled into the firmware.  The
 * stubs below replace the model, formatter and MIDI transport; midi_send()
 * models the 128-packet USB-MIDI TX ring and rejects a whole SysEx message
 * atomically when it does not fit, which is what the real HAL does.
 *
 * Build (from the repository root):
 *   cc -std=c11 -O2 -g -Wall -Wextra -Werror -ffp-contract=off \
 *      -Wdouble-promotion -fsingle-precision-constant \
 *      -Wstrict-prototypes -Wmissing-prototypes \
 *      -I. -Iengine -Ihost -Iseq -Iseq/gen -Iseq/harmony -Imodel -Irt \
 *      -Ifx -Iui -Iapps/composer/core -Iapps/composer/frame \
 *      -Iapps/composer/pages -Iapps/composer/control \
 *      -Iapps/composer/patch -Isdk/libplay/include -DSOAK=1 \
 *      -Wno-unused-function -Wno-unused-variable -Wno-shadow \
 *      -Wno-pointer-to-int-cast -Wno-maybe-uninitialized \
 *      -Wno-uninitialized -ffunction-sections -fdata-sections \
 *      -Wl,--gc-sections tests/test_usb_syslog_ses.c \
 *      -o build/test_usb_syslog_ses
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define SOAK 1
/* Include every header the production file uses before neutralising its ARM
 * inline asm for the x86 host, so no library/header declaration is affected. */
#include "usb_syslog.h"
#include "composer_internal.h"
#include "midi_port.h"
#include "rt/soak_stage.h"
#include "ui_sound.h"
#include "mk66_regs.h"
#include "seq/persist.h"
#include "dsp_comb2.h"
#include "mod_audio.h"
#include "seq/mod/mod.h"
#include "step_lane.h"
#include "hal_usb_midi.h"

/* The board-only fault/watchdog helpers use Cortex-M inline asm; they are
 * unreachable from the SES state machine under test and are discarded by
 * --gc-sections once the statements are emptied for the host build. */
#define __asm__
#define __asm
#define volatile(...)
#include "../apps/composer/core/usb_syslog.c"
#undef volatile
#undef __asm
#undef __asm__

#define TEST_TX_PACKETS 128
#define TEST_MAX_LINES  2100

static char t_lines[TEST_MAX_LINES][SYSLOG_LINE];
static int t_nlines;
static int t_calls;
static int t_tx_used;
static int t_drain;
static seq_lane_step_t t_cells[SEQ_LANE_COUNT][SEQ_LANE_MAX_STEPS];

ses_t g_ses;
int g_track;

/* ------------------------------------------------------------------ stubs */

int ui_snprintf(char *dst, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(dst, cap, fmt, ap);
    va_end(ap);
    return n;
}

const ses_bank_t *ses_active_const(const ses_t *s)
{
    return &s->bank[s->active_deck & 1u];
}

int ses_clip_index(int track, int column)
{
    if (track < 0 || track >= SES_TRACKS) return SES_NONE;
    if (column < 0 || column >= SES_CLIPS_PER_TRACK) return SES_NONE;
    return track * SES_CLIPS_PER_TRACK + column;
}

const seq_lane_step_t *ses_clip_cell_const(const ses_bank_t *b, int clip,
                                           int lane, int step)
{
    (void)b;
    (void)clip;
    if (lane < 0 || lane >= SEQ_LANE_COUNT) return NULL;
    if (step < 0 || step >= SEQ_LANE_MAX_STEPS) return NULL;
    return &t_cells[lane][step];
}

/* Model the USB-MIDI TX ring: one SysEx line costs ceil(len / 3) packets,
 * the ring holds 128 and t_drain packets leave between simulated polls. */
int midi_send(enum midi_port p, const midi_msg_t *m)
{
    size_t len, i;
    int packets;

    (void)p;
    t_calls++;
    if (!m || m->type != MIDI_MSG_SYSEX || !m->sysex) return -1;
    len = m->sysex_len;
    if (len < 8u || m->sysex[0] != 0xF0u || m->sysex[len - 1u] != 0xF7u)
        return -1;
    if (m->sysex[1] != SYSLOG_TAG0 || m->sysex[2] != SYSLOG_TAG1 ||
        m->sysex[3] != SYSLOG_TAG2 || m->sysex[4] != SYSLOG_TAG3 ||
        m->sysex[5] != SYSLOG_KIND_LOG)
        return -1;
    packets = (int)((len + 2u) / 3u);
    if (t_tx_used + packets > TEST_TX_PACKETS) return -1;  /* atomic reject */
    if (t_nlines >= TEST_MAX_LINES) return -1;
    i = 0u;
    while (6u + i + 1u < len && i + 1u < SYSLOG_LINE) {
        t_lines[t_nlines][i] = (char)m->sysex[6u + i];
        i++;
    }
    t_lines[t_nlines][i] = '\0';
    t_nlines++;
    t_tx_used += packets;
    return 0;
}

/* --------------------------------------------------------------- fixtures */

static int t_failures;

static void t_check(int cond, const char *what)
{
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", what);
        t_failures++;
    }
}

static void t_reset(void)
{
    memset(&g_ses.bank[0], 0, sizeof g_ses.bank[0]);
    g_ses.active_deck = 0;
    g_track = 0;
    memset(t_cells, 0, sizeof t_cells);
    t_nlines = 0;
    t_calls = 0;
    t_tx_used = 0;
    t_drain = 16;
}

static void t_make_clip(int track, int col, int steps, int used, int zoom)
{
    int ci = ses_clip_index(track, col);

    g_ses.bank[0].live[track] = (int16_t)col;
    if (ci < 0) return;
    g_ses.bank[0].clip[ci].steps = (uint16_t)steps;
    g_ses.bank[0].clip[ci].zoom = (uint8_t)zoom;
    g_ses.bank[0].clip[ci].used = (uint8_t)used;
}

static void t_cell_on(int lane, int step, int note, int vel, int len)
{
    seq_lane_step_t *c = &t_cells[lane][step];

    memset(c, 0, sizeof *c);
    c->flags = SEQ_LANE_FLAG_ON;
    c->note = (uint8_t)note;
    c->velocity = (uint8_t)vel;
    c->length = (uint8_t)len;
}

/* One main-loop USB pass: drain the fake ring, then try to advance the dump. */
static void t_poll(void)
{
    t_tx_used -= t_drain;
    if (t_tx_used < 0) t_tx_used = 0;
    (void)ses_dump_step();
}

static int t_run(int max_polls)
{
    int polls = 0;

    while (s_ses_dump.state != SES_DUMP_IDLE && polls < max_polls) {
        t_poll();
        polls++;
    }
    return polls;
}

/* ------------------------------------------------------------ test cases */

static void t_case_64_cells(void)
{
    int lane, step, i;

    t_reset();
    t_make_clip(0, 0, 64, 1, SEQ_LANE_ZOOM_16);
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
        for (step = 0; step < 8; step++)
            t_cell_on(lane, step, 48 + lane, 64 + step, 40 + lane);
    t_drain = 4;                        /* slower than one full line per pass */

    ses_dump_start();
    (void)t_run(10000);

    t_check(s_ses_dump.state == SES_DUMP_IDLE, "dump reaches idle");
    t_check(t_nlines == 66, "header + 64 cells + SE");
    t_check(t_calls > t_nlines, "the ring filled and lines were retried");
    if (t_nlines != 66) return;

    t_check(strcmp(t_lines[0], "SES 0 0 64 3 1") == 0, "SES header");
    i = 1;
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        for (step = 0; step < 8; step++, i++) {
            char want[SYSLOG_LINE];

            snprintf(want, sizeof want, "S %d %d %d %d %d",
                     lane, step, 48 + lane, 64 + step, 40 + lane);
            t_check(strcmp(t_lines[i], want) == 0, "S cell text and order");
        }
    }
    t_check(strcmp(t_lines[65], "SE") == 0, "SE terminates the dump");
}

static void t_case_full_ring_retries(void)
{
    int i;

    t_reset();
    t_make_clip(0, 0, 64, 1, SEQ_LANE_ZOOM_16);
    t_cell_on(0, 0, 60, 100, 50);
    ses_dump_start();

    t_tx_used = TEST_TX_PACKETS;
    for (i = 0; i < 10; i++) (void)ses_dump_step();
    t_check(t_nlines == 0, "a full ring accepts no line");
    t_check(s_ses_dump.state == SES_DUMP_HEAD, "header is not consumed");
    t_check(t_calls == 10, "each failed attempt is a non-blocking retry");

    (void)t_run(1000);
    t_check(s_ses_dump.state == SES_DUMP_IDLE, "dump resumes after space");
    t_check(t_nlines == 3, "header + one cell + SE");
    if (t_nlines == 3) {
        t_check(strcmp(t_lines[0], "SES 0 0 64 3 1") == 0,
                "header after retry");
        t_check(strcmp(t_lines[1], "S 0 0 60 100 50") == 0, "cell after retry");
        t_check(strcmp(t_lines[2], "SE") == 0, "SE after retry");
    }
}

static void t_case_end_retries(void)
{
    int i;

    t_reset();
    t_make_clip(0, 0, 64, 1, SEQ_LANE_ZOOM_16);
    t_cell_on(3, 5, 55, 90, 45);
    ses_dump_start();

    /* Header and the only cell must get through first. */
    for (i = 0; i < 1000 && t_nlines < 2; i++) t_poll();
    t_check(t_nlines == 2, "header and cell before the end");

    /* The next pass scans past the last cell and tries SE; fill the ring so
     * that exactly this terminal line has to be retried. */
    t_tx_used = TEST_TX_PACKETS;
    (void)ses_dump_step();
    t_check(s_ses_dump.state == SES_DUMP_END,
            "state waits at the terminating SE");
    for (i = 0; i < 5; i++) (void)ses_dump_step();
    t_check(t_nlines == 2, "a full ring does not consume SE");
    t_check(s_ses_dump.state == SES_DUMP_END, "SE is retried, not dropped");

    (void)t_run(1000);
    t_check(s_ses_dump.state == SES_DUMP_IDLE, "dump ends after retry");
    t_check(t_nlines == 3, "SE arrived exactly once");
    if (t_nlines == 3)
        t_check(strcmp(t_lines[2], "SE") == 0, "last line is SE");
}

static void t_case_empty_and_missing_clip(void)
{
    t_reset();
    t_make_clip(0, 0, 64, 1, SEQ_LANE_ZOOM_16);  /* used, but no ON cells */
    ses_dump_start();
    (void)t_run(1000);
    t_check(t_nlines == 2, "empty used clip: header + SE");
    if (t_nlines == 2)
        t_check(strcmp(t_lines[1], "SE") == 0, "empty clip still gets SE");

    t_reset();
    g_ses.bank[0].live[0] = -1;                  /* no live clip at all */
    ses_dump_start();
    (void)t_run(1000);
    t_check(t_nlines == 2, "missing clip: header + SE");
    if (t_nlines == 2) {
        t_check(strcmp(t_lines[0], "SES 0 -1 -1 -1 0") == 0,
                "missing clip header");
        t_check(strcmp(t_lines[1], "SE") == 0, "missing clip still gets SE");
    }
}

static void t_case_restart(void)
{
    int i, base;

    t_reset();
    t_make_clip(0, 0, 64, 1, SEQ_LANE_ZOOM_16);
    for (i = 0; i < SEQ_LANE_COUNT; i++)
        t_cell_on(i, 0, 50 + i, 80, 40);
    ses_dump_start();

    for (i = 0; i < 1000 && t_nlines < 3; i++) t_poll();
    t_check(t_nlines == 3, "first dump is mid-flight");

    /* A new SES while a dump is active replaces it; no stale SE/cells. */
    memset(t_cells, 0, sizeof t_cells);
    t_make_clip(1, 2, 16, 1, SEQ_LANE_ZOOM_16);
    g_track = 1;
    t_cell_on(2, 0, 61, 91, 51);
    t_cell_on(2, 1, 62, 92, 52);
    t_cell_on(2, 2, 63, 93, 53);
    base = t_nlines;
    ses_dump_start();
    (void)t_run(1000);

    t_check(s_ses_dump.state == SES_DUMP_IDLE, "restarted dump reaches idle");
    t_check(t_nlines - base == 5, "new header + 3 cells + SE");
    if (t_nlines - base == 5) {
        t_check(strcmp(t_lines[base], "SES 1 2 16 3 1") == 0,
                "restarted header uses the new clip");
        t_check(strcmp(t_lines[base + 1], "S 2 0 61 91 51") == 0,
                "restarted first cell");
        t_check(strcmp(t_lines[base + 4], "SE") == 0,
                "restarted dump has one SE");
    }
}

static void t_case_no_on_cells_max(void)
{
    /* Worst-case scan: all 8 x 256 cells are visited, none is ON. */
    t_reset();
    t_make_clip(0, 0, SES_MAX_STEPS, 1, SEQ_LANE_ZOOM_16);
    ses_dump_start();
    (void)t_run(100);
    t_check(t_nlines == 2, "full-length empty scan still emits header + SE");
    t_check(s_ses_dump.state == SES_DUMP_IDLE, "full-length scan terminates");
}

static void t_case_max_cells(void)
{
    int lane, step;
    int want = SEQ_LANE_COUNT * SES_MAX_STEPS + 2;

    t_reset();
    t_make_clip(0, 0, SES_MAX_STEPS, 1, SEQ_LANE_ZOOM_16);
    for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
        for (step = 0; step < SES_MAX_STEPS; step++)
            t_cell_on(lane, step, 24 + (step % 60), 1 + (step % 127),
                      (step % 200) + 10);

    ses_dump_start();
    (void)t_run(20000);
    t_check(s_ses_dump.state == SES_DUMP_IDLE, "max dump reaches idle");
    t_check(t_nlines == want, "max dump: header + 2048 cells + SE");
    if (t_nlines != want) return;
    t_check(strcmp(t_lines[0], "SES 0 0 256 3 1") == 0, "max dump header");
    t_check(strcmp(t_lines[1], "S 0 0 24 1 10") == 0, "max dump first cell");
    t_check(strcmp(t_lines[want - 2], "S 7 255 39 2 65") == 0,
            "max dump last cell");
    t_check(strcmp(t_lines[want - 1], "SE") == 0, "max dump SE");
}

int main(void)
{
    t_case_64_cells();
    t_case_full_ring_retries();
    t_case_end_retries();
    t_case_empty_and_missing_clip();
    t_case_restart();
    t_case_no_on_cells_max();
    t_case_max_cells();

    if (t_failures) {
        fprintf(stderr, "test_usb_syslog_ses: %d failure(s)\n", t_failures);
        return 1;
    }
    printf("test_usb_syslog_ses: PASS\n");
    return 0;
}
