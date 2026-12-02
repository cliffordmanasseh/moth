#ifndef HOST_WAV_H
#define HOST_WAV_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    void *file;
    uint32_t sample_rate;
    uint32_t frames;
    int failed;
} wav_writer_t;

int wav_open(wav_writer_t *w, const char *path, uint32_t sample_rate);
int wav_write(wav_writer_t *w, const float *left, const float *right,
              size_t frames);
int wav_close(wav_writer_t *w);

/* Read a 16-bit PCM WAV (or convert 24/32-bit float to 16-bit).
 * Memory allocated with malloc(), free with wav_free(). */
int wav_read(const char *path, int16_t **pcm_out, uint32_t *frames_out,
             uint8_t *channels_out, uint32_t *sample_rate_out);
void wav_free(int16_t *pcm);

/* Helper: load WAV file directly into the sample pool.
 * Returns sample ID (>= 0) or -1 on error. */
int sample_load_wav(const char *path, uint8_t root_note);

#endif
