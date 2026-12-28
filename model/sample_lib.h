#ifndef MODEL_SAMPLE_LIB_H
#define MODEL_SAMPLE_LIB_H

/* Sample library on the board.
 *
 * Scans SAMPLES/NAME.WAV files through a small FS adapter (main supplies fat32; the
 * host test supplies a fake).  Loads one file at a time in the main/control
 * loop, in 8 KiB chunks, into the sample pool in SDRAM.  The WAV parser is
 * plain C and native-only: PCM 16-bit at 44100 Hz, mono or stereo, used in
 * place.  Any other rate or word width is refused (the engine never resamples
 * or converts), no libm double.
 *
 * The pool id is the caller's `slot` (0..63), so a project can store the
 * slot next to the file name and the engine's SMP_PARAM_SAMPLE stays valid
 * across loads.  Sparse slots are allowed.
 *
 * Main installs the FS adapter after mount_sd() and calls sample_lib_poll()
 * from the main loop.  The audio callback never calls this module.
 */

#include <stdint.h>
#include <stddef.h>

#define SAMPLE_LIB_MAX        64
#define SAMPLE_LIB_NAME       32
#define SAMPLE_LIB_STAGE      (1024u * 1024u)
#define SAMPLE_LIB_CHUNK      8192u
#define SAMPLE_LIB_DIR        40

typedef int (*sample_lib_name_cb)(void *user, const char *name, uint32_t size);

typedef struct {
    void *user;
    /* Call cb for every *.WAV in SAMPLES; returns the number seen or <0. */
    int (*scan)(void *user, sample_lib_name_cb cb, void *cb_user);
    int (*open)(void *user, const char *name, uint32_t *size);
    int (*read)(void *user, void *buf, uint32_t len, uint32_t *got);
    void (*close)(void *user);
} sample_lib_fs_t;

typedef enum {
    SAMPLE_LIB_IDLE = 0,
    SAMPLE_LIB_LOADING = 1,
    SAMPLE_LIB_DONE = 2,
    SAMPLE_LIB_ERROR = -1,
} sample_lib_status_t;

void sample_lib_set_fs(const sample_lib_fs_t *fs);
void sample_lib_reset(void);
/* Forget which slots are loaded (keep the scanned name list). */
void sample_lib_clear_slots(void);

/* Directory the next scan enumerates (default "SAMPLES").  The TAPE RACK's
 * LOAD FOLDER uses it to batch-load SAMPLES/<folder>. */
void sample_lib_set_dir(const char *dir);
const char *sample_lib_dir(void);

/* Scan the directory; returns the number of .WAV files (<= SAMPLE_LIB_MAX). */
int sample_lib_scan(void);

int sample_lib_count(void);
const char *sample_lib_name(int index);
/* File size reported by the scan (0 if the FS did not provide it). */
uint32_t sample_lib_size(int index);
int sample_lib_find(const char *name);

/* Start an asynchronous load of file `index` into pool `slot`.  Returns 0
 * started, -2 busy, -1 bad index/FS. */
int sample_lib_load(int index, int slot);
int sample_lib_load_name(const char *name, int slot);

/* Loader state. */
int sample_lib_status(void);

/* Drive the loader from the main loop.  Returns 1 while busy, 0 when done,
 * -1 on error.  Reads at most SAMPLE_LIB_CHUNK bytes per call. */
int sample_lib_poll(void);

/* After DONE: the pool id loaded into `slot`, or -1. */
int sample_lib_slot_sample(int slot);
const char *sample_lib_slot_name(int slot);
/* Shift slot tracking down after dense rack compaction (rack_unload). */
void sample_lib_slot_removed(int slot);

#endif /* MODEL_SAMPLE_LIB_H */
