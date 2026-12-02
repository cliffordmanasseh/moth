#ifndef COMPOSER_MIDI_IO_H
#define COMPOSER_MIDI_IO_H
/* MIDI sync and MIDI note out for the composer.
 *
 * Contexts:
 *   audio   : midi_io_audio_note() only (lock-free SPSC push, no I/O).
 *   control : everything else (main loop, ~1 kHz).
 *
 * Time base: 96 PPQN sequencer ticks and microseconds supplied by the caller,
 * so the core runs unchanged on the host (tests) and on the board.
 *
 * Clock out : one 0xF8 per 4 ticks of the audible sequencer position
 *             (seq_la_block_tick of the block being rendered), START / STOP /
 *             CONTINUE + SPP on transport edges, CC123 on stop.
 * Clock in  : 0xF8 / START / STOP / CONTINUE / SPP from the selected port.
 *             The tempo is the smoothed F8 rate; a small phase term pulls the
 *             sequencer onto the external position (no jumps while running).
 * Note out  : sequencer note on/off of tracks whose out channel is set. The
 *             internal engine keeps playing (set the track level to 0 for
 *             "external only").
 *
 * The MIDI and SYNC settings pages (ui_settings_pages.c) edit
 * midi_io_settings() in place.
 */
#include <stdint.h>
#include "midi.h"
#include "seq/event.h"

#define MIDI_IO_TRACKS 16

enum { MIDI_IO_SRC_INT = 0, MIDI_IO_SRC_DIN = 1, MIDI_IO_SRC_USB = 2 };
enum { MIDI_IO_PORT_USB = 0, MIDI_IO_PORT_DIN = 1, MIDI_IO_PORTS = 2 };

typedef struct {
    uint8_t clock_src;                 /* MIDI_IO_SRC_*                       */
    uint8_t clock_out[MIDI_IO_PORTS];  /* send F8 on USB / DIN                 */
    uint8_t send_transport;            /* send START/STOP/CONTINUE/SPP         */
    uint8_t out_ch[MIDI_IO_TRACKS];    /* 0 = off, 1..16                       */
    uint8_t out_port[MIDI_IO_TRACKS];  /* bit0 USB, bit1 DIN (default both)    */
    uint8_t in_ch[MIDI_IO_TRACKS];     /* 0 = off, 1..16 (live input routing)  */
} midi_io_settings_t;

/* Transport requests coming from the external clock source. */
enum { MIDI_IO_XPORT_NONE = 0, MIDI_IO_XPORT_START, MIDI_IO_XPORT_STOP,
       MIDI_IO_XPORT_CONTINUE };

typedef int (*midi_io_send_fn)(int port, const midi_msg_t *m);

void midi_io_init(midi_io_send_fn send);
midi_io_settings_t *midi_io_settings(void);
void midi_io_settings_default(midi_io_settings_t *s);

/* audio context: call for every sequencer event the engine receives. */
void midi_io_audio_note(const seq_event_t *ev);

/* Automation / UI CC out.  Audio context: pushes a lock-free event; the
 * control loop sends it on the track's out channel/port.  cc and value are
 * clamped to 0..127; a track with out_ch = 0 is ignored. */
void midi_io_send_cc(int track, int cc, int value);
uint32_t midi_io_stat_cc_dropped(void);

/* control context: feed an incoming message.  Returns 1 if the message was
 * consumed (realtime / clock of the selected source), 0 to let the caller
 * handle it (notes, CCs). */
int midi_io_feed_in(int port, const midi_msg_t *m, uint32_t now_us);

/* control context, every main-loop pass.
 *   tick96  : sequencer tick of the block now being heard
 *   playing : the composer's transport state                             */
void midi_io_poll(uint32_t now_us, uint32_t tick96, int playing);

/* External transport request (consumed). *spp_tick96 is valid with
 * START (0) and CONTINUE (the last SPP). */
int midi_io_take_transport(uint32_t *spp_tick96);

/* External tempo to apply: returns 1 and the bpm when the sequencer tempo
 * should be updated (rate-limited), using the sequencer's tick96 for the
 * phase term. */
int midi_io_ext_tempo(uint32_t now_us, uint32_t seq_tick96, float *bpm);

/* Status for the screen. */
int midi_io_ext_locked(void);
float midi_io_ext_bpm(void);
uint32_t midi_io_stat_dropped(void);

#endif /* COMPOSER_MIDI_IO_H */
