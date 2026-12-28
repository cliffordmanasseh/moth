#include "model.h"

#include <math.h>
#include <string.h>

#include "persist.h"
#include "seq/mod/mod.h"

/* ------------------------------------------------------------- ENGN ------ */

typedef struct {
    uint16_t version;     /* ENGN_CHUNK_VERSION */
    uint16_t ntracks;     /* 1 for patch, 16 for project */
    uint32_t reserved;
} engn_chunk_header_t;

typedef struct {
    uint8_t track_idx;
    uint8_t engine_type;
    uint8_t polyphony;
    uint8_t paraphonic;
    float volume;
    float pan;
    uint16_t param_count;
    uint16_t reserved;
} engn_track_header_t;

typedef struct {
    uint16_t id;
    uint16_t reserved;
    float value;
} engn_param_entry_t;

_Static_assert(sizeof(engn_chunk_header_t) == 8, "engn_chunk_header_t size");
_Static_assert(sizeof(engn_track_header_t) == 16, "engn_track_header_t size");
_Static_assert(sizeof(engn_param_entry_t) == 8, "engn_param_entry_t size");

int engine_persist_add_engn(seq_persist_writer_t *w, const engine_t *e)
{
    uint8_t buf[sizeof(engn_chunk_header_t) +
                ENGINE_MAX_TRACKS * (sizeof(engn_track_header_t) +
                                     ENGINE_MAX_PARAMS * sizeof(engn_param_entry_t))];
    engn_chunk_header_t *hdr = (engn_chunk_header_t *)(void *)buf;
    uint8_t *p = buf + sizeof(engn_chunk_header_t);
    int t, i;

    if (!w || !e) return -1;
    memset(buf, 0, sizeof buf);
    hdr->version = ENGN_CHUNK_VERSION;
    hdr->ntracks = ENGINE_MAX_TRACKS;
    hdr->reserved = 0;

    for (t = 0; t < ENGINE_MAX_TRACKS; t++) {
        const engine_track_t *tr = &e->tracks[t];
        const engine_vtable_t *vt = engine_type(tr->type);
        uint16_t nparams = vt ? vt->param_count : ENGINE_MAX_PARAMS;
        engn_track_header_t *th;

        if (nparams > ENGINE_MAX_PARAMS) nparams = ENGINE_MAX_PARAMS;
        th = (engn_track_header_t *)(void *)p;
        th->track_idx = (uint8_t)t;
        th->engine_type = tr->type;
        th->polyphony = tr->polyphony_base ?
                        tr->polyphony_base : tr->polyphony;
        th->paraphonic = 0;   /* reserved in the file format */
        th->volume = tr->volume_target;
        th->pan = tr->pan_target;
        th->param_count = nparams;
        th->reserved = 0;
        p += sizeof(engn_track_header_t);

        for (i = 0; i < nparams; i++) {
            engn_param_entry_t *pe = (engn_param_entry_t *)(void *)p;
            pe->id = (uint16_t)i;
            pe->reserved = 0;
            pe->value = tr->params_target[i];
            p += sizeof(engn_param_entry_t);
        }
    }
    return seq_persist_chunk(w, SEQ_CHUNK_ENGN, buf, (size_t)(p - buf));
}

int engine_persist_read_engn(engine_t *e, const void *data, size_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    const engn_chunk_header_t *hdr;
    size_t off;
    int t;

    if (!e || !data || size < sizeof(engn_chunk_header_t)) return -1;
    hdr = (const engn_chunk_header_t *)data;
    if (hdr->version != ENGN_CHUNK_VERSION) return -1;
    if (hdr->ntracks < 1 || hdr->ntracks > ENGINE_MAX_TRACKS) return -1;

    off = sizeof(engn_chunk_header_t);
    for (t = 0; t < hdr->ntracks; t++) {
        const engn_track_header_t *th;
        int track_idx;
        uint8_t type, poly, para;
        float vol, pan;
        uint16_t nparams;
        int i;

        if (off + sizeof(engn_track_header_t) > size) return -1;
        th = (const engn_track_header_t *)(p + off);
        off += sizeof(engn_track_header_t);

        track_idx = th->track_idx;
        if (track_idx >= ENGINE_MAX_TRACKS) track_idx = t;
        type = th->engine_type;
        if (type >= engine_type_count()) type = 0u;
        poly = th->polyphony;
        if (poly < 1 || poly > ENGINE_MAX_VOICES) poly = 8;
        para = th->paraphonic ? 1 : 0;
        (void)para;
        vol = th->volume;
        if (!isfinite(vol) || vol < 0.0f) vol = 0.0f;
        if (vol > 2.0f) vol = 2.0f;
        pan = th->pan;
        if (!isfinite(pan) || pan < -1.0f) pan = -1.0f;
        if (pan > 1.0f) pan = 1.0f;

        engine_set_type(e, track_idx, type);
        engine_set_polyphony(e, track_idx, poly);
        engine_set_volume(e, track_idx, vol);
        engine_set_pan(e, track_idx, pan);

        nparams = th->param_count;
        if (off + (size_t)nparams * sizeof(engn_param_entry_t) > size) return -1;
        for (i = 0; i < nparams; i++) {
            const engn_param_entry_t *pe = (const engn_param_entry_t *)(p + off);
            off += sizeof(engn_param_entry_t);
            if (pe->id < ENGINE_MAX_PARAMS && isfinite(pe->value)) {
                engine_param(e, track_idx, pe->id, pe->value);
            }
        }
    }
    return 0;
}

int engine_patch_load(engine_t *e, int track, const void *buf, size_t len)
{
    seq_persist_reader_t r;
    const uint8_t *data;
    size_t size;
    uint32_t id;

    if (!e || track < 0 || track >= ENGINE_MAX_TRACKS || !buf) return -1;
    if (seq_persist_open(&r, buf, len) != 0) return -1;

    while (seq_persist_next(&r, &id, &data, &size) > 0) {
        if (id == SEQ_CHUNK_ENGN) {
            const uint8_t *p = data;
            const engn_chunk_header_t *hdr;
            const engn_track_header_t *th;
            uint8_t type, poly, para;
            float vol, pan;
            uint16_t nparams;
            size_t off;
            int i;

            if (size < sizeof(engn_chunk_header_t) + sizeof(engn_track_header_t))
                return -1;
            hdr = (const engn_chunk_header_t *)p;
            if (hdr->version != ENGN_CHUNK_VERSION) return -1;
            if (hdr->ntracks < 1) return -1;

            off = sizeof(engn_chunk_header_t);
            th = (const engn_track_header_t *)(p + off);
            off += sizeof(engn_track_header_t);

            type = th->engine_type;
            if (type >= engine_type_count()) type = 0u;
            poly = th->polyphony;
            if (poly < 1 || poly > ENGINE_MAX_VOICES) poly = 8;
            para = th->paraphonic ? 1 : 0;
            (void)para;
            vol = th->volume;
            if (!isfinite(vol) || vol < 0.0f) vol = 0.0f;
            if (vol > 2.0f) vol = 2.0f;
            pan = th->pan;
            if (!isfinite(pan) || pan < -1.0f) pan = -1.0f;
            if (pan > 1.0f) pan = 1.0f;

            engine_set_type(e, track, type);
            engine_set_polyphony(e, track, poly);
            engine_set_volume(e, track, vol);
            engine_set_pan(e, track, pan);

            nparams = th->param_count;
            if (off + (size_t)nparams * sizeof(engn_param_entry_t) > size)
                return -1;
            for (i = 0; i < nparams; i++) {
                const engn_param_entry_t *pe = (const engn_param_entry_t *)(p + off);
                off += sizeof(engn_param_entry_t);
                if (pe->id < ENGINE_MAX_PARAMS && isfinite(pe->value)) {
                    engine_param(e, track, pe->id, pe->value);
                }
            }
            return 0;
        }
    }
    return -1;
}

/* ------------------------------------------------------------- MODS ------ */

static int mods_add_chunk(seq_persist_writer_t *w)
{
#if defined(__arm__)
    static uint8_t modbuf[3200] __attribute__((section(".sdram_bss"), aligned(8)));
#else
    uint8_t modbuf[3200];
#endif

    if (mod_saved_size() > sizeof modbuf) return -1;
    if (mod_save(modbuf, sizeof modbuf) == 0) return -1;
    return seq_persist_chunk(w, SEQ_CHUNK_MODS, modbuf, mod_saved_size());
}

/* ------------------------------------------------------- project file ---- */

size_t project_file_build(const engine_t *e, const proj_project_t *p,
                          void *buf, size_t cap, seq_persist_writer_t *w_out)
{
    if (!p || !buf || !w_out) return 0;
    seq_persist_writer_init(w_out, buf, cap);
    if (mods_add_chunk(w_out) != 0) return 0;
    if (e && engine_persist_add_engn(w_out, e) != 0) return 0;
    if (proj_add_chunks(w_out, p) != 0) return 0;
    return w_out->failed ? 0 : w_out->len;
}

size_t project_file_save(const engine_t *e, const proj_project_t *p,
                         void *buf, size_t cap)
{
    seq_persist_writer_t w;

    if (project_file_build(e, p, buf, cap, &w) == 0) return 0;
    return seq_persist_finish(&w);
}

int project_file_load(engine_t *e, proj_project_t *p, const void *buf,
                      size_t len)
{
    seq_persist_reader_t r;
    const uint8_t *data;
    size_t size;
    uint32_t id;
    int rc;

    if (!p || !buf) return -1;
    rc = proj_load(p, buf, len);
    if (rc <= 0) return -1;
    if (seq_persist_open(&r, buf, len) != 0) return -1;
    while (seq_persist_next(&r, &id, &data, &size) > 0) {
        if (id == SEQ_CHUNK_ENGN) {
            if (e && engine_persist_read_engn(e, data, size) != 0) return -1;
        } else if (id == SEQ_CHUNK_MODS) {
            if (mod_load(data, size) != MOD_OK) return -1;
        }
    }
    return rc;
}
