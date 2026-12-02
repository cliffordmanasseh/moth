#include "usb_syslog.h"
#include "composer_internal.h"
#include "midi_port.h"
#include "rt/soak_stage.h"

#include <string.h>
#if SOAK
#include "mk66_regs.h"
#include "seq/persist.h"
#include "dsp_comb2.h"
#include "mod_audio.h"
#include "seq/mod/mod.h"

extern mod_audio_t g_mod_audio;
#include "hal_usb_midi.h"
#endif

#define SYSLOG_TAG0 0x7Du
#define SYSLOG_TAG1 0x4Du /* 'M' */
#define SYSLOG_TAG2 0x54u /* 'T' */
#define SYSLOG_TAG3 0x48u /* 'H' */

#define SYSLOG_KIND_LOG  0x01u
#define SYSLOG_KIND_STAT 0x02u
#define SYSLOG_KIND_CMD  0x10u

#define SYSLOG_Q_CAP  8u
#define SYSLOG_LINE   72u

static char s_q[SYSLOG_Q_CAP][SYSLOG_LINE] UI_SDRAM;
static uint8_t s_q_head;
static uint8_t s_q_tail;
static uint32_t s_last_stat_ms;
static uint32_t s_last_drops;
static uint8_t s_force_stat;

static void handle_text(const char *cmd);

static int send_sysex_line(uint8_t kind, const char *txt)
{
    uint8_t buf[6u + SYSLOG_LINE + 1u];
    midi_msg_t m;
    size_t i = 0u, n = 0u;

    if (!txt) return -1;
    buf[i++] = 0xF0u;
    buf[i++] = SYSLOG_TAG0;
    buf[i++] = SYSLOG_TAG1;
    buf[i++] = SYSLOG_TAG2;
    buf[i++] = SYSLOG_TAG3;
    buf[i++] = kind;
    while (txt[n] != '\0' && n < SYSLOG_LINE - 1u) {
        uint8_t ch = (uint8_t)txt[n++];
        if (ch < 0x20u || ch > 0x7Eu) ch = (uint8_t)' ';
        buf[i++] = ch;
    }
    buf[i++] = 0xF7u;
    memset(&m, 0, sizeof m);
    m.type = MIDI_MSG_SYSEX;
    m.sysex = buf;
    m.sysex_len = (uint16_t)i;
#ifndef SIM_BUILD
    return midi_send(MIDI_PORT_USB, &m);
#else
    (void)m;
    return 0;
#endif
}

void usb_syslog_emit(const char *msg)
{
    uint8_t next = (uint8_t)((s_q_tail + 1u) % SYSLOG_Q_CAP);
    size_t n;

    if (!msg || !msg[0]) return;
    if (next == s_q_head) return; /* drop newest when full */
    n = strlen(msg);
    if (n >= SYSLOG_LINE) n = SYSLOG_LINE - 1u;
    memcpy(s_q[s_q_tail], msg, n);
    s_q[s_q_tail][n] = '\0';
    s_q_tail = next;
}

static void emit_telemetry(void)
{
    char line[SYSLOG_LINE];
    uint32_t cb = g_audio_frames >= 128u
        ? (uint32_t)(((uint64_t)g_audio_sum * 100u) /
                     (g_audio_frames / 128u) / AUDIO_PERIOD_CYCLES)
        : 0u;
    uint32_t mx = (uint32_t)(((uint64_t)g_audio_max * 100u) /
                             AUDIO_PERIOD_CYCLES);
    uint32_t bpm = (g_la.seq.bpm_milli + 500u) / 1000u;

    ui_snprintf(line, sizeof line,
                "cb=%u max=%u v=%u pk=%u und=%u bpm=%u play=%u trk=%u mode=%u",
                (unsigned)cb, (unsigned)mx,
                (unsigned)engine_active_voices(&g_engine),
                (unsigned)g_voices_peak,
                (unsigned)g_drops,
                (unsigned)bpm,
                (unsigned)(g_playing ? 1u : 0u),
                (unsigned)g_track,
                (unsigned)g_u1.mode);
    (void)send_sysex_line(SYSLOG_KIND_STAT, line);
}

#if SOAK
/* ------------------------------------------------------- soak driver --- */
extern uint32_t _ebss[], _stack_top[];
#define SOAK_PAINT 0x50414B53u            /* "SKAP" */
/* One FIFO per knob: every K command is delivered in its own poll, so +3 / -3 /
 * +1 (the wake gesture, then the detent) is never merged into a net +1. */
#define SOAK_KQ 16
static volatile int16_t s_soak_kq[15][SOAK_KQ];
static volatile uint8_t s_soak_kh[15], s_soak_kt[15];
static volatile int16_t s_soak_enc;
static uint16_t s_soak_srs;
static uint32_t s_soak_stk_min = 0xFFFFFFFFu;
/* The previous run's fault record (libplay BOOT_RECORD 0x1FFF7FF0: CFSR,
 * HFSR, PC, LR, xPSR at words 1..5), read before anything can overwrite it
 * and cleared so the next boot reports only a new fault. */
static uint32_t s_soak_br[12];
static uint8_t s_soak_br_sent;

/* SOAK fault catcher: store the registers in the fault record (words 1..5
 * as libplay does, 7 = marker, 8..10 = BFAR, MMFAR, SP) and soft-reset, so
 * the next boot can report where the app died.  Does not touch the
 * bootloader: it is an ordinary system reset of the running app. */
#define SOAK_FAULT_MARK 0xFA17FA17u
void soak_fault_c(uint32_t *frame);
__attribute__((naked, noreturn)) static void soak_fault(void)
{
    __asm volatile(
        "tst lr, #4\n"
        "ite eq\n"
        "mrseq r0, msp\n"
        "mrsne r0, psp\n"
        "b soak_fault_c\n"
    );
}

__attribute__((noreturn)) void soak_fault_c(uint32_t *frame)
{
    volatile uint32_t *br = (volatile uint32_t *)0x1FFF7FF0u;

    br[1] = SystemControl->SCB_CFSR;
    br[2] = SystemControl->SCB_HFSR;
    br[3] = frame[6];
    br[4] = frame[5];
    br[5] = frame[7];
    br[8] = SystemControl->SCB_BFAR;
    br[9] = SystemControl->SCB_MMFAR;
    br[10] = (uint32_t)frame;
    br[7] = SOAK_FAULT_MARK;
    SystemControl->SCB_AIRCR = 0x05FA0004u;
    for (;;) { }
}

/* SOAK stall detector: the main loop bumps g_soak_hb every pass.  SysTick
 * (priority 0x20, above USB and every main-context work) watches it; if it
 * has not moved for 8 s, record where the CPU was and soft-reset. */
static volatile uint32_t s_soak_hb;
void (*soak_tick_orig)(void);
void soak_tick_c(uint32_t *frame);
__attribute__((naked)) static void soak_tick(void)
{
    __asm volatile(
        "tst lr, #4\n"
        "ite eq\n"
        "mrseq r0, msp\n"
        "mrsne r0, psp\n"
        "push {r4, lr}\n"
        "bl soak_tick_c\n"
        "pop {r4, lr}\n"
        "ldr r12, =soak_tick_orig\n"
        "ldr r12, [r12]\n"
        "bx r12\n"
    );
}

void soak_tick_c(uint32_t *frame)
{
    static uint32_t last_hb, last_ms, last_stage;
    uint32_t now = hal_millis(), hb = s_soak_hb;
    uint32_t stg = *(volatile uint32_t *)(0x1FFF7FF0u + 44u);

    /* Armed only once the main loop is demonstrably running (a slow boot must
     * never look like a stall: the first soak14 build reset-looped on that). */
    if (hb != last_hb || hb < 8u || now < 6000u) {
        last_hb = hb;
        last_ms = now;
        last_stage = stg;
        return;
    }
    /* A project load is one long synchronous operation: a slow card is
     * progress, not a stall.  Give every load stage its own budget, and
     * restart the clock when the stage advances.  Stage 9 is the post-load
     * list refresh; without it, a read that used most of the 8 s window
     * resets the board just after the project was applied. */
    if (stg != last_stage) {
        last_stage = stg;
        last_ms = now;
    }
    if ((uint32_t)(now - last_ms) <= soak_stage_limit_ms(stg)) return;
    {
        volatile uint32_t *br = (volatile uint32_t *)0x1FFF7FF0u;

        br[1] = 0x57A11u;
        br[2] = hb;
        br[3] = frame[6];
        br[4] = frame[5];
        br[5] = frame[7];
        br[8] = 0u;
        br[9] = 0u;
        br[10] = (uint32_t)frame;
        br[7] = SOAK_FAULT_MARK;
        SystemControl->SCB_AIRCR = 0x05FA0004u;
        for (;;) { }
    }
}

/* Hardware watchdog: 20 s on the 1 kHz LPO (STCTRLH CLKSRC=1; 0 would be the
 * bus clock, a sub-millisecond timeout).  It is armed only 5 s after boot, so
 * a slow boot can never loop, and the main loop refreshes it every pass.  It
 * does not depend on the CPU running, so it also catches a bus or driver hang;
 * a watchdog reset keeps RAM, so the load-stage word survives it. */
static uint8_t s_soak_wd_armed;
static void soak_wdog_service(uint32_t now_ms)
{
    uint32_t pm;

    if (!s_soak_wd_armed && now_ms < 5000u) return;
    __asm volatile ("mrs %0, primask\n cpsid i" : "=r"(pm) :: "memory");
    if (!s_soak_wd_armed) {
        s_soak_wd_armed = 1u;
        WDOG->WDOG_UNLOCK = 0xC520u;
        WDOG->WDOG_UNLOCK = 0xD928u;
        WDOG->WDOG_STCTRLH = 0x0113u;     /* WDOGEN, CLKSRC=LPO, ALLOWUPDATE */
        WDOG->WDOG_TOVALH = 0u;
        WDOG->WDOG_TOVALL = 20000u;
        WDOG->WDOG_PRESC = 0u;
    }
    WDOG->WDOG_REFRESH = 0xA602u;
    WDOG->WDOG_REFRESH = 0xB480u;
    __asm volatile ("msr primask, %0" :: "r"(pm) : "memory");
}

/* Paint the unused stack below the current SP (minus a margin), so the
 * lowest unpainted word later shows the deepest the stack has been. */
void soak_init(void)
{
    uint32_t sp, pm, *w;

    {
        volatile uint32_t *br = (volatile uint32_t *)0x1FFF7FF0u;
        int i;

        s_soak_br[11] = br[11];      /* load stage, survives a watchdog reset */
        if (br[7] == SOAK_FAULT_MARK) {
            for (i = 1; i < 12; i++) s_soak_br[i] = br[i];
            s_soak_br[0] = 1u;
        }
        for (i = 1; i < 12; i++) br[i] = 0u;
        soak_tick_orig = hal_get_exception_handler(HAL_EXC_SYSTICK);
        if (soak_tick_orig)
            (void)hal_set_exception_handler(HAL_EXC_SYSTICK, soak_tick);
        (void)hal_set_exception_handler(HAL_EXC_HARDFAULT, soak_fault);
        (void)hal_set_exception_handler(HAL_EXC_MEMMANAGE, soak_fault);
        (void)hal_set_exception_handler(HAL_EXC_BUSFAULT, soak_fault);
        (void)hal_set_exception_handler(HAL_EXC_USAGEFAULT, soak_fault);
    }
    s_soak_srs = (uint16_t)(((uint16_t)RCM->RCM_SRS1 << 8) | RCM->RCM_SRS0);
    /* Interrupts off: an ISR frame below SP must not be painted over. */
    __asm__ volatile ("mrs %0, primask\n cpsid i" : "=r"(pm) :: "memory");
    __asm__ volatile ("mov %0, sp" : "=r"(sp));
    for (w = _ebss; (uint32_t)(w + 1) < sp - 256u; w++) *w = SOAK_PAINT;
    __asm__ volatile ("msr primask, %0" :: "r"(pm) : "memory");
}

static uint32_t soak_stack_headroom(void)
{
    const uint32_t *w = _ebss;

    while (w < _stack_top && *w == SOAK_PAINT) w++;
    return (uint32_t)((const uint8_t *)w - (const uint8_t *)_ebss);
}

int soak_knob_take(int k)
{
    int d;

    if (k < 0 || k >= 15) return 0;
    if (s_soak_kh[k] == s_soak_kt[k]) return 0;
    d = s_soak_kq[k][s_soak_kh[k]];
    s_soak_kh[k] = (uint8_t)((s_soak_kh[k] + 1u) % SOAK_KQ);
    return d;
}

int soak_enc_take(void)
{
    int d = s_soak_enc;

    s_soak_enc = 0;
    return d;
}

static int soak_num(const char **p, int *out)
{
    int neg = 0, v = 0, any = 0;

    while (**p == ' ') (*p)++;
    if (**p == '-') { neg = 1; (*p)++; }
    while (**p >= '0' && **p <= '9') { v = v * 10 + (**p - '0'); (*p)++; any = 1; }
    *out = neg ? -v : v;
    return any;
}

static int soak_cmd(const char *cmd)
{
    const char *p = cmd + 2;
    int a = 0, b = 0;

    if (cmd[0] == 'P' && (cmd[1] == 'D' || cmd[1] == 'U') &&
        soak_num(&p, &a) && a >= 0 && a < 160) {
        hal_input_push(HAL_EV_PAD, (uint8_t)a, cmd[1] == 'D' ? 1 : 0);
        return 1;
    }
    if (cmd[0] == 'B' && (cmd[1] == 'D' || cmd[1] == 'U') &&
        soak_num(&p, &a) && a >= 0 && a < 12) {
        hal_input_push(HAL_EV_BUTTON, (uint8_t)(8 + a), cmd[1] == 'D' ? 1 : 0);
        return 1;
    }
    p = cmd + 1;
    if (cmd[0] == 'K' && cmd[1] == ' ' && soak_num(&p, &a) &&
        soak_num(&p, &b) && a >= 0 && a < 15) {
        uint8_t nt = (uint8_t)((s_soak_kt[a] + 1u) % SOAK_KQ);

        if (nt != s_soak_kh[a]) {                  /* full: drop, never merge */
            s_soak_kq[a][s_soak_kt[a]] = (int16_t)b;
            s_soak_kt[a] = nt;
        }
        return 1;
    }
    if (strcmp(cmd, "UPD") == 0) {
        /* Ask for the bootloader (update mode) from software.  This chip
         * family's convention is BKPT #251 with interrupts off; whatever
         * watches for it takes over.  If nothing answers the BKPT raises a
         * fault, soak_fault soft-resets the app, and the board is back in a
         * few seconds.  Nothing is written anywhere. */
        __asm volatile ("cpsid i" ::: "memory");
        __asm volatile ("bkpt #251");
        for (;;) { }
    }
    if (strcmp(cmd, "MX") == 0) {
        g_audio_max = 0u;       /* per-task CPU peak (BUG_HUNT W-09) */
        { int i; for (i = 0; i < 8; i++) g_ph_worst[i] = 0u; }
        block_prep_mark(&g_block_prep);
        return 1;
    }
    if (strcmp(cmd, "CRC") == 0) {
        /* Project memory checksums, compared with the simulator running the
         * same script (tools/song_test).  ~0.2 s of main loop for 2.7 MB. */
        const proj_project_t *pj = proj_get();
        char line[SYSLOG_LINE];
        int t;

        if (!pj) return 1;
        ui_snprintf(line, sizeof line, "CRC proj=%08x",
                    (unsigned)seq_crc32(pj, sizeof *pj));
        usb_syslog_emit(line);
        for (t = 0; t < 16; t += 4) {
            ui_snprintf(line, sizeof line, "CRCT %d %08x %08x %08x %08x", t,
                        (unsigned)seq_crc32(&pj->track[t], sizeof pj->track[t]),
                        (unsigned)seq_crc32(&pj->track[t + 1], sizeof pj->track[t]),
                        (unsigned)seq_crc32(&pj->track[t + 2], sizeof pj->track[t]),
                        (unsigned)seq_crc32(&pj->track[t + 3], sizeof pj->track[t]));
            usb_syslog_emit(line);
        }
        return 1;
    }
    if (cmd[0] == 'E' && cmd[1] == ' ' && soak_num(&p, &a)) {
        s_soak_enc = (int16_t)(s_soak_enc + a);
        return 1;
    }
    return 0;
}

/* Commands the host queued over EP0 (vendor request 0x4E): the same text
 * commands as the SysEx channel, which the board does not receive today. */
/* File put over EP0 (no card reader needed).  kind 10: begin, a = size bits
 * 16..23, b = size low 16; kind 11: one name character (a, 0 ends the name
 * and opens the file); kind 12: three data bytes (a, b lo, b hi); kind 13:
 * end, reports the byte count and CRC32.  SOAK builds only. */
static fat32_file_t s_put_f;
static char s_put_name[16];
static uint32_t s_put_size, s_put_got, s_put_crc, s_put_fill;
static uint8_t s_put_buf[512];
static uint8_t s_put_st;                       /* 0 idle, 1 name, 2 data */

static void put_flush(void)
{
    uint32_t put = 0;

    if (s_put_fill && s_put_st == 2) {
        if (fat32_file_write(&s_put_f, s_put_buf, s_put_fill, &put) != 0 ||
            put != s_put_fill)
            s_put_st = 0xFFu;
    }
    s_put_fill = 0u;
}

static void put_byte(uint8_t b)
{
    if (s_put_st != 2 || s_put_got >= s_put_size) return;
    s_put_buf[s_put_fill++] = b;
    {   /* running CRC32 (zlib polynomial), compared by the host */
        uint32_t c = s_put_crc ^ b;
        int i;
        for (i = 0; i < 8; i++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
        s_put_crc = c;
    }
    s_put_got++;
    if (s_put_fill == sizeof s_put_buf) put_flush();
}

static void put_inject(int kind, int a, int b)
{
    char line[SYSLOG_LINE];

    switch (kind) {
    case 10:
        s_put_size = ((uint32_t)a << 16) | (uint16_t)b;
        s_put_got = 0u; s_put_fill = 0u; s_put_crc = 0xFFFFFFFFu; s_put_name[0] = '\0'; s_put_st = 1u;
        break;
    case 11:
        if (s_put_st != 1u) break;
        if (a) {
            size_t l = strlen(s_put_name);
            if (l < sizeof s_put_name - 2u) {
                s_put_name[l] = (char)a; s_put_name[l + 1u] = '\0';
            }
        } else {
            char path[20];
            ui_snprintf(path, sizeof path, "/%s", s_put_name);
            s_put_st = (fat32_open_write_size(&g_fs, path, s_put_size,
                                              &s_put_f) == 0) ? 2u : 0xFFu;
        }
        break;
    case 12:
        put_byte((uint8_t)a); put_byte((uint8_t)b); put_byte((uint8_t)(b >> 8));
        break;
    case 13:
        put_flush();
        if (s_put_st == 2u) {
            if (fat32_file_close(&s_put_f) != 0) s_put_st = 0xFFu;
            else (void)fat32_sync(&g_fs);
        }
        ui_snprintf(line, sizeof line, "PUT %s st=%d got=%u crc=%08x",
                    s_put_name, s_put_st == 2u ? 0 : -1, (unsigned)s_put_got,
                    (unsigned)~s_put_crc);
        usb_syslog_emit(line);
        s_put_st = 0u;
        break;
    }
}

static void soak_drain_inject(void)
{
    static const char *const text[] = { "", "PING", "PLAY", "STOP", "STATS",
                                        "CRC", "MX", "UPD" };
    uint16_t v, ix;
    int n;

    for (n = 0; n < 64 && hal_usb_inject_pop(&v, &ix); n++) {
        char c[24];
        int kind = v & 0xFF, a = v >> 8, b = (int16_t)ix;

        switch (kind) {
        case 1: ui_snprintf(c, sizeof c, "PD %d", a); break;
        case 2: ui_snprintf(c, sizeof c, "PU %d", a); break;
        case 3: ui_snprintf(c, sizeof c, "BD %d", a); break;
        case 4: ui_snprintf(c, sizeof c, "BU %d", a); break;
        case 5: ui_snprintf(c, sizeof c, "K %d %d", a, b); break;
        case 6: ui_snprintf(c, sizeof c, "E %d", b); break;
        case 9:
            if (a < 1 || a > 7) continue;
            ui_snprintf(c, sizeof c, "%s", text[a]);
            break;
        case 10: case 11: case 12: case 13:
            put_inject(kind, a, (int)ix);
            continue;
        default: continue;
        }
        handle_text(c);
    }
}

static void soak_line(uint32_t now_ms)
{
    char line[SYSLOG_LINE];
    uint32_t h = soak_stack_headroom();

    midi_stats_t ms;

    if (h < s_soak_stk_min) s_soak_stk_min = h;
    {   /* worst callback since MX, split by phase (percent of one callback) */
        uint32_t w[8], i;

        for (i = 0; i < 8u; i++)
            w[i] = (uint32_t)(((uint64_t)g_ph_worst[i] * 100u) / AUDIO_PERIOD_CYCLES);
        ui_snprintf(line, sizeof line,
                    "WK dt=%u pre=%u rnd=%u gain=%u fxm=%u tail=%u bus=%u mod=%u",
                    (unsigned)w[0], (unsigned)w[1], (unsigned)w[2], (unsigned)w[3],
                    (unsigned)w[4], (unsigned)w[5], (unsigned)w[6], (unsigned)w[7]);
        usb_syslog_emit(line);
    }
    if (!s_soak_br_sent && now_ms > 3000u) {
        s_soak_br_sent = 1u;
        ui_snprintf(line, sizeof line, "BR f=%u cfsr=%x hfsr=%x pc=%x lr=%x",
                    (unsigned)s_soak_br[0], (unsigned)s_soak_br[1],
                    (unsigned)s_soak_br[2], (unsigned)s_soak_br[3],
                    (unsigned)s_soak_br[4]);
        usb_syslog_emit(line);
        ui_snprintf(line, sizeof line, "BR2 psr=%x bfar=%x mmfar=%x sp=%x",
                    (unsigned)s_soak_br[5], (unsigned)s_soak_br[8],
                    (unsigned)s_soak_br[9], (unsigned)s_soak_br[10]);
        usb_syslog_emit(line);
        ui_snprintf(line, sizeof line, "BR3 stage=%u srs=%x", (unsigned)s_soak_br[11], (unsigned)s_soak_srs);
        usb_syslog_emit(line);
    }
    {   /* block-prep context, measured apart from the audio callback */
        dsp_comb2_spare_stats_t cs;

        dsp_comb2_spare_stats(&cs);
        ui_snprintf(line, sizeof line,
                    "PREP max=%u last=%u runs=%u hit=%u miss=%u rdy=%u "
                    "mh=%u mm=%u md=%u",
                    (unsigned)g_block_prep.cycles_max,
                    (unsigned)g_block_prep.cycles_last,
                    (unsigned)g_block_prep.runs,
                    (unsigned)cs.hits, (unsigned)cs.misses,
                    (unsigned)dsp_comb2_spare_ready(),
                    (unsigned)g_mod_audio.prep_hits,
                    (unsigned)g_mod_audio.prep_misses,
                    (unsigned)mod_events_dropped());
        usb_syslog_emit(line);
    }
    midi_stats(MIDI_PORT_USB, &ms);
    /* USB MIDI receive counters: bytes, decoded messages, malformed,
     * dropped (queue full) -- shows where host -> board input is lost. */
    ui_snprintf(line, sizeof line,
                "SOAK up=%u stk=%u srs=%x rxb=%u rxm=%u mal=%u drp=%u st=%u ph=%u,%u,%u",
                (unsigned)(now_ms / 1000u), (unsigned)s_soak_stk_min,
                (unsigned)s_soak_srs, (unsigned)ms.rx_bytes,
                (unsigned)ms.rx_messages, (unsigned)ms.rx_malformed,
                (unsigned)ms.rx_dropped, (unsigned)g_soak_st_cyc,
                (unsigned)g_eng_prof[1], (unsigned)g_eng_prof[2], (unsigned)g_eng_prof[3]);
    (void)send_sysex_line(SYSLOG_KIND_LOG, line);
    {
        uint32_t d[6];

        hal_usb_midi_debug(d);
        ui_snprintf(line, sizeof line, "USBD e3=%x b0=%x b1=%x o2=%u o3=%u si=%u",
                    (unsigned)d[0], (unsigned)d[1], (unsigned)d[2],
                    (unsigned)d[3], (unsigned)d[4], (unsigned)d[5]);
        (void)send_sysex_line(SYSLOG_KIND_LOG, line);
    }
    {
        uint32_t e[8];

        hal_usb_midi_debug2(e);
        ui_snprintf(line, sizeof line,
                    "USBE cfg=%x,%x now=%x,%x addr=%x n=%x ep2=%x st=%x",
                    (unsigned)e[0], (unsigned)e[1], (unsigned)e[2],
                    (unsigned)e[3], (unsigned)e[4], (unsigned)e[5],
                    (unsigned)e[6], (unsigned)e[7]);
        (void)send_sysex_line(SYSLOG_KIND_LOG, line);
    }
}
#endif

void usb_syslog_poll(uint32_t now_ms)
{
    uint32_t drops = g_drops;

#if SOAK
    s_soak_hb++;
    (void)soak_wdog_service;     /* hardware watchdog removed: it boot-looped the board */
    soak_drain_inject();
#endif

    if (drops != s_last_drops) {
        char w[32];
        s_last_drops = drops;
        ui_snprintf(w, sizeof w, "WARN drops=%u", (unsigned)drops);
        usb_syslog_emit(w);
    }
    if (s_q_head != s_q_tail) {
        if (send_sysex_line(SYSLOG_KIND_LOG, s_q[s_q_head]) == 0)
            s_q_head = (uint8_t)((s_q_head + 1u) % SYSLOG_Q_CAP);
    }
    if (s_force_stat || (uint32_t)(now_ms - s_last_stat_ms) >= 1000u) {
        s_force_stat = 0u;
        s_last_stat_ms = now_ms;
        emit_telemetry();
#if SOAK
        soak_line(now_ms);
#endif
    }
}

void usb_syslog_handle_sysex(const uint8_t *data, size_t len)
{
    char cmd[32];
    size_t n, i;

    if (!data || len < 7u) return;
    if (data[0] != 0xF0u || data[len - 1u] != 0xF7u) return;
    if (data[1] != SYSLOG_TAG0 || data[2] != SYSLOG_TAG1 ||
        data[3] != SYSLOG_TAG2 || data[4] != SYSLOG_TAG3 ||
        data[5] != SYSLOG_KIND_CMD)
        return;
    n = len - 7u;
    if (n >= sizeof cmd) n = sizeof cmd - 1u;
    for (i = 0u; i < n; i++) cmd[i] = (char)data[6u + i];
    cmd[n] = '\0';
    handle_text(cmd);
}

/* One text command, from SysEx or (SOAK) the EP0 inject ring. */
static void handle_text(const char *cmd)
{
#if SOAK
    if (soak_cmd(cmd)) return;
#endif
    if (strcmp(cmd, "PING") == 0) {
        usb_syslog_emit("PONG");
    } else if (strcmp(cmd, "STATS") == 0) {
        s_force_stat = 1u;
    } else if (strcmp(cmd, "PLAY") == 0) {
        if (!g_playing) {
            (void)seq_cmd_push(CMD_SEQ_START, 0, 0, 0, 0.0f);
            g_playing = 1;
            g_u1.playing = 1;
        }
        usb_syslog_emit("OK PLAY");
    } else if (strcmp(cmd, "STOP") == 0) {
        if (g_playing) {
            (void)seq_cmd_push(CMD_SEQ_STOP, 0, 0, 0, 0.0f);
            g_playing = 0;
            g_u1.playing = 0;
        }
        usb_syslog_emit("OK STOP");
    }
}
