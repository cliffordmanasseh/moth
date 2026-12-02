#ifndef COMPOSER_USB_SYSLOG_H
#define COMPOSER_USB_SYSLOG_H

#include <stddef.h>
#include <stdint.h>

/* Lightweight main-loop USB-MIDI SysEx telemetry & HIL command channel.
 *
 * Frame format (MIDI_PORT_USB, non-realtime 0x7D + 'M''T''H'):
 *   0x01: ASCII log line       F0 7D 4D 54 48 01 <7-bit ASCII> F7
 *   0x02: 1 Hz telemetry line  F0 7D 4D 54 48 02 <key=val ...> F7
 *   0x10: Incoming HIL cmd     F0 7D 4D 54 48 10 <ASCII cmd>   F7
 *
 * Strictly main-loop only (never call from audio/SysTick ISRs).
 */
void usb_syslog_emit(const char *msg);
void usb_syslog_poll(uint32_t now_ms);
void usb_syslog_handle_sysex(const uint8_t *data, size_t len);

/* SOAK builds only (make P2_DEFINES="-DSOAK=1" image): the PC drives the
 * panel over the same channel for an unattended soak (tools/soak_night.py).
 *   PD <id> / PU <id>   pad down / up (id = row * 20 + col, as the keypad)
 *   BD <ch> / BU <ch>   button down / up (mux channel; event id 8 + ch)
 *   K <k> <d>           knob k (0..14) turns d detents
 *   E <d>               encoder turns d detents
 * and once a second a log line "SOAK up=<s> stk=<B> srs=<hex>": uptime,
 * the smallest main-stack headroom seen, the boot reset cause (RCM SRS). */
#ifndef SOAK
#define SOAK 0
#endif
#if SOAK
int soak_knob_take(int k);
int soak_enc_take(void);
void soak_init(void);
#endif

#endif /* COMPOSER_USB_SYSLOG_H */
