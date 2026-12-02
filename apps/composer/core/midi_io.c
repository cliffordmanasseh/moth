/* MIDI sync and note out for the composer.  See midi_io.h. */
#include "midi_io.h"

#include <stdatomic.h>
#include <string.h>

#define RING 256u   /* power of two */

typedef struct {
    uint8_t track, note, vel, flags;
} mio_ev_t;

static midi_io_settings_t g_set;
static midi_io_send_fn g_send;

/* audio -> control note ring (SPSC) */
static mio_ev_t g_ring[RING] __attribute__((section(".sdram_bss"), aligned(8)));
static _Atomic uint32_t g_head;   /* audio writes */
static _Atomic uint32_t g_tail;   /* control writes */
static _Atomic uint32_t g_dropped;

/* audio -> control CC ring (SPSC) */
#define CC_RING 64u
typedef struct {
    uint8_t track, cc, value, pad;
} mio_cc_t;
static mio_cc_t g_cc[CC_RING] __attribute__((section(".sdram_bss"), aligned(8)));
static _Atomic uint32_t g_cc_head;
static _Atomic uint32_t g_cc_tail;
static _Atomic uint32_t g_cc_dropped;

/* notes sounding on external gear, per track (for STOP / all-off) */
/* Control-side only: SDRAM, so the SRAM stack keeps its headroom. */
static uint32_t g_sounding[MIDI_IO_TRACKS][4] __attribute__((section(".sdram_bss"), aligned(8)));
/* channel each sounding note was sent on, so an out-channel change mid-note
 * still releases the right note */
static uint8_t g_sent_ch[MIDI_IO_TRACKS][128] __attribute__((section(".sdram_bss"), aligned(8)));

/* clock out */
static int g_was_playing;
static uint32_t g_clk_next;

/* clock in */
static int g_in_running;
static int g_in_locked;
static uint32_t g_in_last_us;
static uint32_t g_in_count;
static float g_in_period_us;          /* smoothed F8 interval */
static uint32_t g_in_tick96;          /* external position    */
static int g_xport;
static uint32_t g_xport_tick;
static uint32_t g_tempo_last_us;
static float g_tempo_last_bpm;

static void send_port_mask(unsigned mask, const midi_msg_t *m)
{
    if (!g_send) return;
    if (mask & 1u) (void)g_send(MIDI_IO_PORT_USB, m);
    if (mask & 2u) (void)g_send(MIDI_IO_PORT_DIN, m);
}

static unsigned clock_mask(void)
{
    return (g_set.clock_out[MIDI_IO_PORT_USB] ? 1u : 0u) |
           (g_set.clock_out[MIDI_IO_PORT_DIN] ? 2u : 0u);
}

static void send_rt(unsigned mask, midi_msg_type_t t, uint16_t value)
{
    midi_msg_t m;
    memset(&m, 0, sizeof m);
    m.type = t;
    m.value = value;
    send_port_mask(mask, &m);
}

void midi_io_settings_default(midi_io_settings_t *s)
{
    memset(s, 0, sizeof *s);
    s->clock_src = MIDI_IO_SRC_INT;
    s->clock_out[MIDI_IO_PORT_USB] = 1;
    s->clock_out[MIDI_IO_PORT_DIN] = 1;
    s->send_transport = 1;
    for (int t = 0; t < MIDI_IO_TRACKS; t++) {
        s->out_ch[t] = 0;
        s->out_port[t] = 3u;
        s->in_ch[t] = 0;
    }
}

void midi_io_init(midi_io_send_fn send)
{
    g_send = send;
    midi_io_settings_default(&g_set);
    atomic_store(&g_head, 0u);
    atomic_store(&g_tail, 0u);
    atomic_store(&g_dropped, 0u);
    atomic_store(&g_cc_head, 0u);
    atomic_store(&g_cc_tail, 0u);
    atomic_store(&g_cc_dropped, 0u);
    memset(g_sounding, 0, sizeof g_sounding);
    memset(g_sent_ch, 0, sizeof g_sent_ch);
    g_was_playing = 0;
    g_clk_next = 0;
    g_in_running = g_in_locked = 0;
    g_in_last_us = g_in_count = 0;
    g_in_period_us = 0.0f;
    g_in_tick96 = 0;
    g_xport = MIDI_IO_XPORT_NONE;
    g_xport_tick = 0;
    g_tempo_last_us = 0;
    g_tempo_last_bpm = 0.0f;
}

midi_io_settings_t *midi_io_settings(void) { return &g_set; }

/* ---------------------------------------------------------- audio side --- */
void midi_io_audio_note(const seq_event_t *ev)
{
    uint32_t h, t;

    if (!ev || ev->track >= MIDI_IO_TRACKS) return;
    if (!(ev->flags & (SEQ_EVF_ON | SEQ_EVF_OFF | SEQ_EVF_ALL_OFF))) return;
    /* A note-off must still go out after its channel was switched off, so
     * offs are queued whenever the note may be sounding; the control side
     * filters them. */
    if (g_set.out_ch[ev->track] == 0u && (ev->flags & SEQ_EVF_ON)) return;
    h = atomic_load_explicit(&g_head, memory_order_relaxed);
    t = atomic_load_explicit(&g_tail, memory_order_acquire);
    if (h - t >= RING) {
        atomic_fetch_add_explicit(&g_dropped, 1u, memory_order_relaxed);
        return;
    }
    g_ring[h & (RING - 1u)] = (mio_ev_t){ ev->track, (uint8_t)(ev->note & 127u),
                                          ev->velocity, ev->flags };
    atomic_store_explicit(&g_head, h + 1u, memory_order_release);
}

/* -------------------------------------------------------- control side --- */
static void note_send(int track, int note, int vel, int on, int ch)
{
    midi_msg_t m;
    memset(&m, 0, sizeof m);
    m.type = on ? MIDI_MSG_NOTE_ON : MIDI_MSG_NOTE_OFF;
    m.channel = (uint8_t)(ch - 1);
    m.data1 = (uint8_t)note;
    m.data2 = (uint8_t)(on ? (vel < 1 ? 1 : vel > 127 ? 127 : vel) : 0);
    send_port_mask(g_set.out_port[track], &m);
}

static void track_all_off(int track)
{
    for (int n = 0; n < 128; n++) {
        if (g_sounding[track][n >> 5] & (1u << (n & 31))) {
            note_send(track, n, 0, 0, g_sent_ch[track][n]);
        }
    }
    memset(g_sounding[track], 0, sizeof g_sounding[track]);
}

static void drain_notes(void)
{
    uint32_t t = atomic_load_explicit(&g_tail, memory_order_relaxed);
    uint32_t h = atomic_load_explicit(&g_head, memory_order_acquire);

    while (t != h) {
        mio_ev_t e = g_ring[t & (RING - 1u)];
        int tr = e.track, n = e.note;
        uint32_t bit = 1u << (n & 31);

        if (e.flags & SEQ_EVF_ALL_OFF) {
            track_all_off(tr);
        } else if (e.flags & SEQ_EVF_ON) {
            int ch = g_set.out_ch[tr];
            if (ch >= 1 && ch <= 16) {
                if (g_sounding[tr][n >> 5] & bit)          /* retrigger */
                    note_send(tr, n, 0, 0, g_sent_ch[tr][n]);
                note_send(tr, n, e.vel, 1, ch);
                g_sounding[tr][n >> 5] |= bit;
                g_sent_ch[tr][n] = (uint8_t)ch;
            }
        } else if (e.flags & SEQ_EVF_OFF) {
            if (g_sounding[tr][n >> 5] & bit) {
                note_send(tr, n, 0, 0, g_sent_ch[tr][n]);
                g_sounding[tr][n >> 5] &= ~bit;
            }
        }
        t++;
    }
    atomic_store_explicit(&g_tail, t, memory_order_release);
}

void midi_io_send_cc(int track, int cc, int value)
{
    uint32_t h, t;

    if (track < 0 || track >= MIDI_IO_TRACKS) return;
    if (g_set.out_ch[track] == 0u) return;
    if (cc < 0) cc = 0;
    if (cc > 127) cc = 127;
    if (value < 0) value = 0;
    if (value > 127) value = 127;
#if defined(__arm__)
    {
        uint32_t primask;
        __asm volatile ("mrs %0, primask" : "=r" (primask));
        __asm volatile ("cpsid i" ::: "memory");
        h = atomic_load_explicit(&g_cc_head, memory_order_relaxed);
        t = atomic_load_explicit(&g_cc_tail, memory_order_acquire);
        if (h - t >= CC_RING) {
            atomic_fetch_add_explicit(&g_cc_dropped, 1u, memory_order_relaxed);
        } else {
            g_cc[h & (CC_RING - 1u)].track = (uint8_t)track;
            g_cc[h & (CC_RING - 1u)].cc = (uint8_t)cc;
            g_cc[h & (CC_RING - 1u)].value = (uint8_t)value;
            atomic_store_explicit(&g_cc_head, h + 1u, memory_order_release);
        }
        if (!(primask & 1u)) __asm volatile ("cpsie i" ::: "memory");
    }
#else
    h = atomic_load_explicit(&g_cc_head, memory_order_relaxed);
    t = atomic_load_explicit(&g_cc_tail, memory_order_acquire);
    if (h - t >= CC_RING) {
        atomic_fetch_add_explicit(&g_cc_dropped, 1u, memory_order_relaxed);
        return;
    }
    g_cc[h & (CC_RING - 1u)].track = (uint8_t)track;
    g_cc[h & (CC_RING - 1u)].cc = (uint8_t)cc;
    g_cc[h & (CC_RING - 1u)].value = (uint8_t)value;
    atomic_store_explicit(&g_cc_head, h + 1u, memory_order_release);
#endif
}

uint32_t midi_io_stat_cc_dropped(void)
{
    return atomic_load_explicit(&g_cc_dropped, memory_order_relaxed);
}

static void drain_ccs(void)
{
    uint32_t t = atomic_load_explicit(&g_cc_tail, memory_order_relaxed);
    uint32_t h = atomic_load_explicit(&g_cc_head, memory_order_acquire);

    while (t != h) {
        mio_cc_t e = g_cc[t & (CC_RING - 1u)];
        int ch = g_set.out_ch[e.track];

        if (ch >= 1 && ch <= 16) {
            midi_msg_t m;

            memset(&m, 0, sizeof m);
            m.type = MIDI_MSG_CC;
            m.channel = (uint8_t)(ch - 1);
            m.data1 = e.cc;
            m.data2 = e.value;
            send_port_mask(g_set.out_port[e.track], &m);
        }
        t++;
    }
    atomic_store_explicit(&g_cc_tail, t, memory_order_release);
}

void midi_io_poll(uint32_t now_us, uint32_t tick96, int playing)
{
    unsigned cm = clock_mask();
    unsigned tm = g_set.send_transport ? 3u : 0u;

    drain_notes();
    drain_ccs();

    if (playing && !g_was_playing) {
        if (tick96 < 4u) {
            send_rt(tm, MIDI_MSG_START, 0);
            g_clk_next = 0;
        } else {
            uint32_t six = tick96 / 24u;
            send_rt(tm, MIDI_MSG_SONG_POSITION, (uint16_t)(six > 16383u ? 16383u : six));
            send_rt(tm, MIDI_MSG_CONTINUE, 0);
            g_clk_next = six * 24u;
        }
    } else if (!playing && g_was_playing) {
        send_rt(tm, MIDI_MSG_STOP, 0);
        for (int t = 0; t < MIDI_IO_TRACKS; t++) track_all_off(t);
    }
    g_was_playing = playing;

    if (playing && cm) {
        int n = 0;
        /* position moved back (locate / reset): restart the clock grid */
        if (tick96 + 96u < g_clk_next) g_clk_next = tick96 & ~3u;
        while (tick96 >= g_clk_next && n < 8) {
            send_rt(cm, MIDI_MSG_CLOCK, 0);
            g_clk_next += 4u;
            n++;
        }
        if (tick96 >= g_clk_next) g_clk_next = (tick96 & ~3u) + 4u;  /* far behind */
    }

    /* external clock lost */
    if (g_in_locked && (uint32_t)(now_us - g_in_last_us) > 500000u) {
        g_in_locked = 0;
        g_in_count = 0;
    }
}

static int src_port(void)
{
    if (g_set.clock_src == MIDI_IO_SRC_DIN) return MIDI_IO_PORT_DIN;
    if (g_set.clock_src == MIDI_IO_SRC_USB) return MIDI_IO_PORT_USB;
    return -1;
}

int midi_io_feed_in(int port, const midi_msg_t *m, uint32_t now_us)
{
    int ours;

    if (!m) return 0;
    switch (m->type) {
    case MIDI_MSG_CLOCK: case MIDI_MSG_START: case MIDI_MSG_CONTINUE:
    case MIDI_MSG_STOP: case MIDI_MSG_SONG_POSITION:
    case MIDI_MSG_ACTIVE_SENSING:
        break;
    default:
        return 0;
    }
    ours = (port == src_port());
    if (!ours) return 1;

    switch (m->type) {
    case MIDI_MSG_CLOCK:
        if (g_in_count > 0u) {
            uint32_t dt = now_us - g_in_last_us;
            if (dt >= 2000u && dt <= 125000u) {          /* 20..1250 bpm */
                if (g_in_period_us <= 0.0f)
                    g_in_period_us = (float)dt;
                else
                    g_in_period_us += ((float)dt - g_in_period_us) * 0.08f;
            }
        }
        g_in_last_us = now_us;
        g_in_count++;
        if (g_in_count >= 24u && g_in_period_us > 0.0f) g_in_locked = 1;
        if (g_in_running) g_in_tick96 += 4u;
        break;
    case MIDI_MSG_START:
        g_in_running = 1;
        g_in_tick96 = 0;
        g_xport = MIDI_IO_XPORT_START;
        g_xport_tick = 0;
        break;
    case MIDI_MSG_CONTINUE:
        g_in_running = 1;
        g_xport = MIDI_IO_XPORT_CONTINUE;
        g_xport_tick = g_in_tick96;
        break;
    case MIDI_MSG_STOP:
        g_in_running = 0;
        g_xport = MIDI_IO_XPORT_STOP;
        break;
    case MIDI_MSG_SONG_POSITION:
        g_in_tick96 = (uint32_t)m->value * 24u;
        break;
    default:
        break;
    }
    return 1;
}

int midi_io_take_transport(uint32_t *spp_tick96)
{
    int x = g_xport;
    g_xport = MIDI_IO_XPORT_NONE;
    if (spp_tick96) *spp_tick96 = g_xport_tick;
    return x;
}

int midi_io_ext_tempo(uint32_t now_us, uint32_t seq_tick96, float *bpm)
{
    float b;

    if (g_set.clock_src == MIDI_IO_SRC_INT || !g_in_locked) return 0;
    if ((uint32_t)(now_us - g_tempo_last_us) < 20000u) return 0;
    b = 60.0e6f / (24.0f * g_in_period_us);
    if (g_in_running) {
        float err = (float)(int32_t)(g_in_tick96 - seq_tick96);
        float corr = err * 0.003f;
        if (corr > 0.06f) corr = 0.06f;
        if (corr < -0.06f) corr = -0.06f;
        b *= 1.0f + corr;
    }
    if (b < 20.0f) b = 20.0f;
    if (b > 400.0f) b = 400.0f;
    g_tempo_last_us = now_us;
    if (b - g_tempo_last_bpm < 0.01f && g_tempo_last_bpm - b < 0.01f) return 0;
    g_tempo_last_bpm = b;
    if (bpm) *bpm = b;
    return 1;
}

int midi_io_ext_locked(void) { return g_in_locked; }

float midi_io_ext_bpm(void)
{
    return g_in_period_us > 0.0f ? 60.0e6f / (24.0f * g_in_period_us) : 0.0f;
}

uint32_t midi_io_stat_dropped(void) { return atomic_load(&g_dropped); }
