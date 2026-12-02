#ifndef SEQ_PERSIST_H
#define SEQ_PERSIST_H

/* Project persistence: a small little-endian chunk container.
 *
 *   16-byte header: "PSYN", version, header size, total size, CRC32
 *   chunks:        id (4), size (4), payload (padded to 4 bytes)
 *
 * Chunk IDs are four-character codes.  Unknown chunks are skipped by the
 * reader.  The CRC covers the chunk area.
 */

#include <stddef.h>
#include <stdint.h>


#define SEQ_PERSIST_MAGIC   0x4E595350u  /* "PSYN" */
#define SEQ_PERSIST_VERSION 1u
#define SEQ_PERSIST_HEADER  16u

/* Four-character chunk IDs, little-endian. */
#define SEQ_CHUNK_MODS 0x53444F4Du  /* 'MODS': MOD matrix                 */
#define SEQ_CHUNK_ENGN 0x4E474E45u  /* 'ENGN': engine sound settings      */

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
    uint32_t chunks;
    int failed;
} seq_persist_writer_t;

typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t off;
    uint32_t version;
    uint32_t chunks;
} seq_persist_reader_t;

uint32_t seq_crc32(const void *data, size_t len);

void seq_persist_writer_init(seq_persist_writer_t *w, void *buf, size_t cap);
int seq_persist_chunk(seq_persist_writer_t *w, uint32_t id, const void *data,
                      size_t size);
size_t seq_persist_finish(seq_persist_writer_t *w);

int seq_persist_open(seq_persist_reader_t *r, const void *buf, size_t len);
int seq_persist_next(seq_persist_reader_t *r, uint32_t *id,
                     const uint8_t **data, size_t *size);

#endif
