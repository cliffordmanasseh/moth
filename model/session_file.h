#ifndef MODEL_SESSION_FILE_H
#define MODEL_SESSION_FILE_H

/* Session persistence inside the PSYN project container (P2 version 7).
 *
 * The retired v6 chunks P2SC (sections) and P2SG (song slots) are gone; a
 * v6 file is rejected with "older project version" instead of being read
 * into the new model.  The session is stored as:
 *
 *   P2ST  transport settings (bpm, play mode, quantise, loops, cue, deck)
 *   P2BA  SONG A header (name, bpm, live pointers, live dirty)
 *   P2PA  SONG A patterns (128 x 36 B, pointer table + length rule)
 *   P2LA  SONG A timeline (128 x 4 B)
 *   P2XA  SONG A patch snapshots (16 x 100 B)
 *   P2ZA  SONG A per-clip automation slots (sparse, 64 slots)
 *   P2CA  one SONG A clip record per used clip (sparse 16-step pages)
 *   P2BB/P2PB/P2LB/P2XB/P2ZB/P2CB  the same for SONG B
 *
 * A clip record is self-describing: { clip index, descriptor, page count,
 * then per page a cell count + bitmap of non-default cells + those cells }.
 * Pages that only hold default cells cost 16 bytes, so a normal song saves
 * far below the raw 2 KB-per-page size.  Load is sanitised field by field:
 * every index is bounds-checked, the page pool is rebuilt by allocating in
 * clip order, and a bad record is skipped with a status, never trusted.
 *
 * Background load only ever targets the standby bank (ses_bg_*).
 */

#include <stddef.h>
#include <stdint.h>

#include "model/session.h"
#include "seq/persist.h"

#define SES_CHUNK_TRANSPORT 0x54533250u   /* 'P2ST' */
#define SES_CHUNK_BANK_A    0x41423250u   /* 'P2BA' */
#define SES_CHUNK_BANK_B    0x42423250u   /* 'P2BB' */
#define SES_CHUNK_PAT_A     0x41503250u   /* 'P2PA' */
#define SES_CHUNK_PAT_B     0x42503250u   /* 'P2PB' */
#define SES_CHUNK_SLOT_A    0x414C3250u   /* 'P2LA' */
#define SES_CHUNK_SLOT_B    0x424C3250u   /* 'P2LB' */
#define SES_CHUNK_PATCH_A   0x41583250u   /* 'P2XA' */
#define SES_CHUNK_PATCH_B   0x42583250u   /* 'P2XB' */
#define SES_CHUNK_CLIP_A    0x41433250u   /* 'P2CA' */
#define SES_CHUNK_AUTO_A    0x415A3250u   /* 'P2ZA': per-clip automation */
#define SES_CHUNK_AUTO_B    0x425A3250u   /* 'P2ZB' */
#define SES_CHUNK_CLIP_B    0x42433250u   /* 'P2CB' */

/* v2 adds the clip's automation-slot index and the P2ZA/P2ZB chunks.  A v1
 * session chunk set is rejected (no shim): the bank stays default.
 * v4: an automation lane record (P2ZA/P2ZB) drops its DEFAULT value: 7
 * bytes instead of 12.  A v3 chunk set still loads (the value is skipped). */
#define SES_FILE_VERSION 4u

/* Write every session chunk.  Returns 0, or -1 when the writer is full
 * (the caller reports "project too big"). */
int ses_file_add_chunks(seq_persist_writer_t *w, const ses_t *s);

/* One chunk from a PSYN stream.  Returns 1 read, 0 not a session chunk,
 * -1 bad payload (skipped). */
int ses_file_read_chunk(ses_t *s, uint32_t id, const void *data, size_t size);

/* Reset both banks before a project file's session chunks are read; a file
 * without session chunks then re-imports its patterns as clips. */
void ses_file_load_begin(ses_t *s);

/* Start a background load of the standby bank. */
int ses_file_bank_begin(ses_bank_t *b, int deck);
/* Parse at most one more chunk into the standby bank.  *done is set at the
 * end of the stream.  Returns 0, -1 on a malformed container. */
int ses_file_stream_step(ses_t *s, size_t max_bytes, int *done);

/* A clip automation lane's RES travels in the byte that used to hold
 * STEP(0)/RAMP(1): 0 = default, else res + 1, so old files read back as the
 * 1/16 default. */
uint8_t ses_file_res_byte(uint8_t res);
uint8_t ses_file_res_from_byte(uint8_t b);

#endif /* MODEL_SESSION_FILE_H */
