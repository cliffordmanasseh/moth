/* The MOD page adapter: real seqlock view + MOD_CMD sink.
 *
 * The model lives in seq/mod/mod.c.  This file keeps the UI's copy of the
 * engine type and the display name, and forwards every edit to the sink the
 * frame installed (the frame turns it into rt/cmd.h CMD_MOD).  It does no
 * audio work and never mutates the model.
 */

#include "mod_view.h"

#include "model/project.h"
#include "engine/engine.h"

#include <string.h>

static mod_view_send_fn s_send;
static void *s_user;

static void copy_upper(char *dst, size_t cap, const char *src)
{
    size_t k = 0;

    if (!dst || cap == 0) return;
    for (; src && src[k] && k + 1u < cap; k++) {
        char ch = src[k];

        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        if (ch == '_') ch = ' ';
        dst[k] = ch;
    }
    dst[k] = '\0';
}

void mod_view_set_sink(mod_view_send_fn fn, void *user)
{
    s_send = fn;
    s_user = user;
}

void mod_view_read(int track, modv_view_t *out)
{
    const proj_project_t *p = proj_get();
    const engine_vtable_t *vt;
    const char *name;

    if (!out) return;
    memset(out, 0, sizeof *out);
    if (track < 0 || track >= MOD_TRACKS) track = 0;
    out->track = track;
    out->engine_type = (p && track < PROJ_TRACKS)
        ? (int)p->track[track].type : 0;
    mod_view_get(&out->vm);
    out->n_dest = mod_dest_count(out->engine_type);
    vt = engine_type(out->engine_type);
    name = vt ? vt->name : "ENGINE";
    if (strcmp(name, "drums2") == 0) name = "drums";
    copy_upper(out->engine, sizeof out->engine, name);
}

int mod_view_send(int kind, int track, int index, int a, int b, float value)
{
    if (!s_send) return 0;
    return s_send(s_user, track, kind, index, a, b, value) == 0;
}

int mod_view_pin_slot(const modv_view_t *v, int src, int dest_index)
{
    int i;

    if (!v || src < 0 || src >= MOD_SRC_COUNT || dest_index < 0) return -1;
    for (i = 0; i < MOD_PINS_PER_TRACK; i++) {
        const mod_pin_t *pin = &v->vm.pin[v->track][i];

        if (!mod_pin_used(pin) || (int)pin->src != src) continue;
        if (mod_dest_index(v->engine_type, (int)pin->dest) == dest_index)
            return i;
    }
    return -1;
}
