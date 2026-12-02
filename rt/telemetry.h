#ifndef RT_TELEMETRY_H
#define RT_TELEMETRY_H

/* Telemetry from the audio callback to the UI.  Every field is an
 * atomic word, so TSAN sees no data race; a seqlock makes the snapshot
 * coherent and the reader retries on a torn read. */

#include <stdatomic.h>
#include <stdint.h>

#define TELEM_WORDS 128

typedef struct {
    uint32_t bar, beat, tick;
    float bpm, cpu_pct, bits_per_bar, chaos;
    float master_peak;
    uint8_t playhead[16];
    uint16_t fired[16];
    uint8_t voices[16];
    float track_peak[16];
    uint32_t underruns;
    uint8_t lane_playhead;
    uint32_t log_head;
    uint8_t canvas[128];
    uint16_t watch_addr[16];
    float watch_value[16];
    uint8_t watch_count;
} telemetry_snapshot_t;

typedef struct {
    _Atomic uint32_t seq;
    _Atomic uint32_t word[TELEM_WORDS];
} telemetry_t;

void telemetry_init(telemetry_t *t);
void telemetry_publish(telemetry_t *t, const telemetry_snapshot_t *s);
int telemetry_read(const telemetry_t *t, telemetry_snapshot_t *s);

#endif
