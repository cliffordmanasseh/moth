#include "persist.h"

#include <string.h>

/* Simple CRC32 (IEEE 802.3, poly 0xEDB88320) for chunk validation.
 * A 16-entry table keeps flash footprint tiny on the MK66. */
static const uint32_t crc_table16[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
    0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
    0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
};

uint32_t seq_crc32(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint32_t crc = 0xFFFFFFFFu;

    if (!p) return 0;
    while (len--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ crc_table16[crc & 0x0Fu];
        crc = (crc >> 4) ^ crc_table16[crc & 0x0Fu];
    }
    return crc ^ 0xFFFFFFFFu;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* ----------------------------------------------------------- writer ------ */

void seq_persist_writer_init(seq_persist_writer_t *w, void *buf, size_t cap)
{
    if (!w) return;
    w->buf = buf;
    w->cap = cap;
    w->len = SEQ_PERSIST_HEADER;
    w->chunks = 0;
    w->failed = (buf == NULL || cap < SEQ_PERSIST_HEADER);
    if (!w->failed) memset(w->buf, 0, SEQ_PERSIST_HEADER);
}

int seq_persist_chunk(seq_persist_writer_t *w, uint32_t id, const void *data,
                      size_t size)
{
    size_t padded;
    uint8_t *p;

    if (!w || w->failed) return -1;
    padded = (size + 3u) & ~(size_t)3u;
    if (w->len + 8u + padded > w->cap) {
        w->failed = 1;
        return -1;
    }
    p = w->buf + w->len;
    put32(p, id);
    put32(p + 4, (uint32_t)size);
    if (size && data) memcpy(p + 8, data, size);
    if (padded > size) memset(p + 8 + size, 0, padded - size);
    w->len += 8u + padded;
    w->chunks++;
    return 0;
}

size_t seq_persist_finish(seq_persist_writer_t *w)
{
    if (!w || w->failed) return 0;
    put32(w->buf, SEQ_PERSIST_MAGIC);
    w->buf[4] = (uint8_t)(SEQ_PERSIST_VERSION & 0xFFu);
    w->buf[5] = (uint8_t)(SEQ_PERSIST_VERSION >> 8);
    w->buf[6] = (uint8_t)(SEQ_PERSIST_HEADER & 0xFFu);
    w->buf[7] = (uint8_t)(SEQ_PERSIST_HEADER >> 8);
    put32(w->buf + 8, (uint32_t)w->len);
    put32(w->buf + 12,
          seq_crc32(w->buf + SEQ_PERSIST_HEADER,
                    w->len - SEQ_PERSIST_HEADER));
    return w->len;
}

/* ----------------------------------------------------------- reader ------ */

int seq_persist_open(seq_persist_reader_t *r, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    size_t total;
    uint32_t crc;

    if (!r || !buf || len < SEQ_PERSIST_HEADER) return -1;
    if (get32(p) != SEQ_PERSIST_MAGIC) return -1;
    r->version = (uint32_t)p[4] | ((uint32_t)p[5] << 8);
    if (((uint32_t)p[6] | ((uint32_t)p[7] << 8)) != SEQ_PERSIST_HEADER)
        return -1;
    total = get32(p + 8);
    if (total < SEQ_PERSIST_HEADER || total > len) return -1;
    crc = get32(p + 12);
    if (seq_crc32(p + SEQ_PERSIST_HEADER, total - SEQ_PERSIST_HEADER) != crc)
        return -1;

    r->buf = p;
    r->len = total;
    r->off = SEQ_PERSIST_HEADER;
    r->chunks = 0;
    return 0;
}

int seq_persist_next(seq_persist_reader_t *r, uint32_t *id,
                     const uint8_t **data, size_t *size)
{
    size_t padded;
    uint32_t sz;

    if (!r || r->off + 8u > r->len) return 0;
    *id = get32(r->buf + r->off);
    sz = get32(r->buf + r->off + 4u);
    padded = (sz + 3u) & ~(size_t)3u;
    if (r->off + 8u + padded > r->len) return -1;
    *data = r->buf + r->off + 8u;
    *size = sz;
    r->off += 8u + padded;
    r->chunks++;
    return 1;
}
