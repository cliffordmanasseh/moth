#ifndef MODEL_RACK_H
#define MODEL_RACK_H

/* TAPE RACK loader model (SOUND page 2 of the sample engine).
 *
 * The rack is a DENSE sequential list of loaded tapes: slot 0..N-1 with no
 * gaps, N <= 64, one per sample-pool id.  The Page-1 UI drives this API and
 * never touches the sample pool directly.
 *
 * Loading is cooperative: add/folder/replace start a job and the main loop
 * calls rack_poll() until rack_status() is no longer RACK_LOADING (the WAV
 * bytes are streamed from the SD card in chunks by sample_lib, so the audio
 * callback and the display never block).  Everything here is control
 * context; the audio path never calls the rack.
 *
 * UNLOAD AUTO-COMPACTS: later slots shift left, the SDRAM pool is repacked,
 * and every reference to a sample id is remapped (track `sample` params and
 * per-note sound locks in all patterns/clips, plus SOUND presets).  A
 * reference to the removed slot becomes 0 (none/first); larger ids
 * decrement, so the beat stays intact.
 *
 * ECO keeps the source path so REPLACE and the ECO->FULL switch can reload
 * the file from the card.
 */

#include <stdint.h>
#include <stddef.h>

#include "engine/engine.h"

#define RACK_MAX_SLOTS 64
#define RACK_NAME_LEN  32
#define RACK_PATH_LEN  64

typedef enum {
    RACK_IDLE = 0,
    RACK_LOADING = 1,
    RACK_DONE = 2,
    RACK_ERROR = -1
} rack_status_t;

/* Per-slot information for the UI (name, size, frames, channels, eco). */
typedef struct {
    char name[RACK_NAME_LEN];   /* file name, "NAME.WAV"                    */
    char path[RACK_PATH_LEN];   /* "SAMPLES/NAME.WAV"                       */
    uint32_t frames;            /* source frames (full-rate coordinates)    */
    uint32_t bytes;             /* SDRAM bytes currently held by the slot   */
    uint16_t channels;          /* 1 mono, 2 stereo                         */
    uint8_t eco;                /* 9.5 kHz decimated copy only              */
    uint8_t loaded;             /* PCM resident; 0 while restoring          */
    uint8_t slices;             /* current slice markers (1..16)            */
    uint8_t pad;
} rack_slot_t;

/* ---- reading ---------------------------------------------------------- */
int rack_count(void);                       /* dense, 0..RACK_MAX_SLOTS     */
const rack_slot_t *rack_slot(int slot);     /* NULL outside 0..count-1      */
uint32_t rack_bytes_used(void);
uint32_t rack_bytes_total(void);            /* the 12.00 MB SDRAM pool      */
int rack_status(void);                      /* rack_status_t                */

/* ---- loading (control context) ---------------------------------------- */
/* Append at slot N.  `path` is "NAME.WAV" or "SAMPLES/NAME.WAV"; the name is
 * matched against the SAMPLES/ scan.  Returns the new slot or -1. */
int rack_add(const char *path);
/* Replace slot k from a file, keeping the slot's position. */
int rack_replace(int slot, const char *path);
/* Drive the cooperative loader; call from the main loop. */
void rack_poll(void);

/* ---- editing ---------------------------------------------------------- */
/* Unload slot k and compact: later slots shift left, references remap. */
int rack_unload(int slot);
/* Eject every slot and reset the pool. */
void rack_clear(void);
/* Per-slot ECO (1) or back to full rate (0, reloads from the source path). */
int rack_set_eco(int slot, int eco);

/* ---- project persistence --------------------------------------------- */
/* Project load: install a slot record without loading PCM yet; the sample
 * is reloaded from the SD card by rack_restore_service(). */
int rack_restore_slot(int slot, const char *path, int eco);
/* 1 while the project-load restore queue still has work. */
int rack_restore_pending(void);
void rack_restore_service(void);
/* Forget the rack metadata only (the project load calls this first). */
void rack_reset_meta(void);

/* Control-context live-engine sync (main installs the audio engine so an
 * unload can update the tracks' `sample` params; an optional command sink
 * routes the update through g_cmd instead of touching engine_t from main). */
void rack_bind_engine(engine_t *e);
typedef void (*rack_param_fn)(void *user, int track, int param, float val);
void rack_set_param_sink(rack_param_fn fn, void *user);

/* Control-context reference remap helpers used by model/project.c.  They
 * are public so the project round-trip test can assert the exact rule. */
int rack_remap_id(int id, int removed);

#endif /* MODEL_RACK_H */
