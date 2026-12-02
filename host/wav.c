#include "wav.h"

#include <stdio.h>
#include <string.h>

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static float clamp1(float x)
{
    if (x < -1.0f) return -1.0f;
    if (x > 1.0f) return 1.0f;
    return x;
}

static int16_t to_s16(float x)
{
    return (int16_t)(clamp1(x) * 32767.0f);
}

int wav_open(wav_writer_t *w, const char *path, uint32_t sample_rate)
{
    uint8_t header[44];
    FILE *f;

    if (!w || !path || sample_rate == 0) return -1;
    memset(w, 0, sizeof *w);
    f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "wav: cannot create %s\n", path);
        return -1;
    }
    w->file = f;
    w->sample_rate = sample_rate;

    memset(header, 0, sizeof header);
    memcpy(header + 0, "RIFF", 4);
    memcpy(header + 8, "WAVE", 4);
    memcpy(header + 12, "fmt ", 4);
    put_u32(header + 16, 16);
    put_u16(header + 20, 1);          /* PCM */
    put_u16(header + 22, 2);          /* stereo */
    put_u32(header + 24, sample_rate);
    put_u32(header + 28, sample_rate * 4u);
    put_u16(header + 32, 4);          /* block align */
    put_u16(header + 34, 16);         /* bits */
    memcpy(header + 36, "data", 4);

    if (fwrite(header, 1, sizeof header, f) != sizeof header) {
        fclose(f);
        w->file = NULL;
        return -1;
    }
    return 0;
}

int wav_write(wav_writer_t *w, const float *left, const float *right,
              size_t frames)
{
    uint8_t buf[512];
    FILE *f;
    size_t i = 0;

    if (!w || !w->file || !left || !right) return -1;
    f = w->file;

    while (i < frames) {
        size_t n = frames - i;
        size_t k;
        size_t bytes;
        if (n > sizeof buf / 4u) n = sizeof buf / 4u;
        for (k = 0; k < n; k++) {
            int16_t a = to_s16(left[i + k]);
            int16_t b = to_s16(right[i + k]);
            put_u16(buf + k * 4u + 0, (uint16_t)a);
            put_u16(buf + k * 4u + 2, (uint16_t)b);
        }
        bytes = n * 4u;
        if (fwrite(buf, 1, bytes, f) != bytes) {
            w->failed = 1;
            return -1;
        }
        w->frames += (uint32_t)n;
        i += n;
    }
    return 0;
}

int wav_close(wav_writer_t *w)
{
    FILE *f;
    uint8_t word[4];
    uint32_t data_bytes;

    if (!w || !w->file) return -1;
    f = w->file;
    data_bytes = w->frames * 4u;

    if (fseek(f, 4, SEEK_SET) != 0) w->failed = 1;
    put_u32(word, 36u + data_bytes);
    if (fwrite(word, 1, 4, f) != 4) w->failed = 1;

    if (fseek(f, 40, SEEK_SET) != 0) w->failed = 1;
    put_u32(word, data_bytes);
    if (fwrite(word, 1, 4, f) != 4) w->failed = 1;

    if (fclose(f) != 0) w->failed = 1;
    w->file = NULL;
    return w->failed ? -1 : 0;
}

static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}

#include <stdlib.h>
#include "engine/engines/sample.h"

int wav_read(const char *path, int16_t **pcm_out, uint32_t *frames_out,
             uint8_t *channels_out, uint32_t *sample_rate_out)
{
    FILE *f;
    uint8_t hdr[12];
    uint16_t format = 0;
    uint16_t channels = 0;
    uint32_t sample_rate = 0;
    uint16_t bits = 0;
    uint32_t data_bytes = 0;
    long data_pos = 0;
    int got_fmt = 0;
    int got_data = 0;

    if (!path || !pcm_out || !frames_out || !channels_out || !sample_rate_out)
        return -1;
    *pcm_out = NULL;
    *frames_out = 0;

    f = fopen(path, "rb");
    if (!f) return -1;

    if (fread(hdr, 1, 12, f) != 12) {
        fclose(f);
        return -1;
    }
    if (memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        fclose(f);
        return -1;
    }

    while (!feof(f)) {
        uint8_t chdr[8];
        uint32_t clen;
        long next_pos;

        if (fread(chdr, 1, 8, f) != 8) break;
        clen = get_u32(chdr + 4);
        next_pos = ftell(f) + (long)((clen + 1u) & ~1u);

        if (memcmp(chdr, "fmt ", 4) == 0 && clen >= 16) {
            uint8_t fmt[16];
            if (fread(fmt, 1, 16, f) != 16) break;
            format = get_u16(fmt + 0);
            channels = get_u16(fmt + 2);
            sample_rate = get_u32(fmt + 4);
            bits = get_u16(fmt + 14);
            got_fmt = 1;
        } else if (memcmp(chdr, "data", 4) == 0) {
            data_bytes = clen;
            data_pos = ftell(f);
            got_data = 1;
        }
        if (fseek(f, next_pos, SEEK_SET) != 0) break;
    }

    if (!got_fmt || !got_data || (channels != 1 && channels != 2) ||
        (format != 1 && format != 3)) {
        fclose(f);
        return -1;
    }

    uint32_t bytes_per_sample = bits / 8u;
    if (bytes_per_sample == 0) {
        fclose(f);
        return -1;
    }
    uint32_t total_samples = data_bytes / bytes_per_sample;
    uint32_t frames = total_samples / channels;

    int16_t *pcm = malloc(total_samples * sizeof(int16_t));
    if (!pcm) {
        fclose(f);
        return -1;
    }

    if (fseek(f, data_pos, SEEK_SET) != 0) {
        free(pcm);
        fclose(f);
        return -1;
    }

    if (format == 1 && bits == 16) {
        if (fread(pcm, sizeof(int16_t), total_samples, f) != total_samples) {
            free(pcm);
            fclose(f);
            return -1;
        }
    } else if (format == 1 && bits == 24) {
        uint8_t raw[3];
        for (uint32_t i = 0; i < total_samples; i++) {
            if (fread(raw, 1, 3, f) != 3) {
                free(pcm);
                fclose(f);
                return -1;
            }
            int32_t s24 = (int32_t)((raw[0]) | (raw[1] << 8) | ((int8_t)raw[2] << 16));
            pcm[i] = (int16_t)(s24 >> 8);
        }
    } else if (format == 3 && bits == 32) {
        float fval;
        for (uint32_t i = 0; i < total_samples; i++) {
            if (fread(&fval, sizeof(float), 1, f) != 1) {
                free(pcm);
                fclose(f);
                return -1;
            }
            if (fval < -1.0f) fval = -1.0f;
            if (fval > 1.0f) fval = 1.0f;
            pcm[i] = (int16_t)(fval * 32767.0f);
        }
    } else {
        free(pcm);
        fclose(f);
        return -1;
    }

    fclose(f);
    *pcm_out = pcm;
    *frames_out = frames;
    *channels_out = (uint8_t)channels;
    *sample_rate_out = sample_rate;
    return 0;
}

void wav_free(int16_t *pcm)
{
    free(pcm);
}

int sample_load_wav(const char *path, uint8_t root_note)
{
    int16_t *pcm = NULL;
    uint32_t frames = 0;
    uint8_t channels = 0;
    uint32_t sr = 0;
    int id;

    if (wav_read(path, &pcm, &frames, &channels, &sr) != 0) {
        return -1;
    }
    id = sample_pool_add(pcm, frames, channels, (float)sr, root_note);
    wav_free(pcm);
    return id;
}
