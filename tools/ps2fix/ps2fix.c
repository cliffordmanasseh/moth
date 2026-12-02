/* ps2fix: rewrite held-note chains in a Moth project (.PS2) as single
 * long-hold cells, with the firmware's own loader and saver.
 *
 *   ps2fix IN.PS2 OUT.PS2        convert
 *   ps2fix --no-heavy IN OUT     as the first form, and also switch every LIQUID and
 *                                SHATTER insert off (type 0)
 *   ps2fix --check IN.PS2        load + save with no change; reports whether
 *                                the round trip is byte-identical
 *
 * A held note used to be written as one tie cell per step (length > 100 %).
 * The lane player keeps a tie on the sounding voice only while that voice is
 * alive; a decaying patch has already died by the next step, so every tie cell
 * re-attacked: an audible ratchet, one cell per step in the step view and
 * thousands of extra cells.  The firmware has a native long hold: one cell with
 * length 198 + N steps (N = 3..56) or 255 (64 steps).  Only runs of the same
 * pitch with no glide, nudge, ratchet, chance or action are merged; a glide
 * cell keeps its own cell and starts a new run.  Whole steps only: the end of
 * the note is rounded to the nearest step. */
#define _POSIX_C_SOURCE 200809L
#include "engine.h"
#include "fx/fx.h"
#include "fx/fx_global.h"
#include "fx/fx_params.h"
#include "model/model.h"
#include "model/project.h"
#include "model/session.h"
#include "model/session_file.h"
#include "seq.h"
#include "seq/persist.h"
#include "seq/mod/mod.h"
#include "seq/lane.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static engine_t s_engine;
static ses_t s_ses;
static float s_glob_in[FX_PARAM_GLOB_COUNT];
static int s_glob_valid;
static float s_trk_in[FX_MAX_TRACKS * FX_PARAM_TRK_COUNT];
static int s_trk_valid;

static size_t fx_get(void *u, void *buf, size_t cap)
{
    (void)u;
    if (cap < sizeof s_glob_in) return 0;
    memcpy(buf, fx_global_values(), sizeof s_glob_in);
    return sizeof s_glob_in;
}
static int fx_set(void *u, const void *buf, size_t len)
{
    (void)u;
    if (len != sizeof s_glob_in) return -1;
    memcpy(s_glob_in, buf, len);
    s_glob_valid = 1;
    return 0;
}
static size_t trk_get(void *u, void *buf, size_t cap)
{
    (void)u;
    if (cap < sizeof s_trk_in) return 0;
    memcpy(buf, fx_track_values(), sizeof s_trk_in);
    return sizeof s_trk_in;
}
static int trk_set(void *u, const void *buf, size_t len)
{
    (void)u;
    if (len != sizeof s_trk_in) return -1;
    memcpy(s_trk_in, buf, len);
    s_trk_valid = 1;
    return 0;
}

static uint8_t s_in[16u << 20], s_out[16u << 20];

static int plain(const seq_lane_step_t *c)
{
    return c->nudge == 0 && c->ratchet <= 1 && c->chance >= 100 &&
           c->action == 0 && c->rpitch == 0 && c->rslope == 0 &&
           c->humanize == 0 && !(c->flags & SEQ_LANE_FLAG_SAMPLE);
}

static int long_len(int n)
{
    return n >= 64 ? 255 : 198 + n;
}

/* One clip.  Returns the number of cells removed. */
static int fix_clip(ses_bank_t *b, int ci, int steps, int *runs)
{
    int lane, removed = 0;

    for (lane = 0; lane < SEQ_LANE_COUNT; lane++) {
        int i = 0;

        while (i < steps) {
            seq_lane_step_t *c = ses_clip_cell(b, ci, lane, i);
            int j, k, n, rem, pos;
            double d;

            if (!c || !(c->flags & SEQ_LANE_FLAG_ON) || c->length <= 100u ||
                c->length > 200u || !plain(c) ||
                (c->flags & SEQ_LANE_FLAG_SAMPLE)) {
                i++;
                continue;
            }
            j = i + 1;
            while (j < steps) {
                const seq_lane_step_t *e = ses_clip_cell(b, ci, lane, j);

                if (!e || !(e->flags & SEQ_LANE_FLAG_ON) || e->length <= 100u ||
                    e->length > 200u || e->glide != 0u || e->note != c->note ||
                    e->cents != c->cents || !plain(e))
                    break;
                j++;
            }
            k = j - i;
            if (k < 2) { i++; continue; }
            {
                const seq_lane_step_t *last = ses_clip_cell(b, ci, lane, j - 1);

                d = (double)(j - 1 - i) + (double)last->length / 100.0 -
                    (double)c->nudge / 100.0;
            }
            n = (int)(d + 0.5);
            if (n < 1) n = 1;
            /* the whole run becomes cells of whole steps */
            {
                seq_lane_step_t tmpl = *c;
                int cell_pos;

                rem = n;
                pos = i;
                cell_pos = 0;
                while (rem > 0 && pos < steps) {
                    int chunk = rem > 64 ? 64 : rem;
                    seq_lane_step_t *dst = ses_clip_cell(b, ci, lane, pos);

                    if (chunk > 56 && chunk < 64) chunk = 56;
                    if (cell_pos > 0) {
                        *dst = tmpl;
                        dst->nudge = 0;
                        dst->glide = 0;
                    }
                    if (chunk >= 3)       dst->length = (uint8_t)long_len(chunk);
                    else if (chunk == 2)  dst->length = 200u;
                    else                  dst->length = 101u;
                    rem -= chunk;
                    pos += chunk;
                    cell_pos++;
                }
                /* cells of the old chain not reused as chunk heads */
                {
                    int s;

                    for (s = i + 1; s < j; s++) {
                        seq_lane_step_t *old = ses_clip_cell(b, ci, lane, s);
                        int head = 0, q = i, rr = n, cp = 0;

                        while (rr > 0 && q < steps) {
                            int ch = rr > 64 ? 64 : rr;

                            if (ch > 56 && ch < 64) ch = 56;
                            if (cp > 0 && q == s) { head = 1; break; }
                            rr -= ch; q += ch; cp++;
                        }
                        if (!head && (old->flags & SEQ_LANE_FLAG_ON)) {
                            old->flags = (uint8_t)(old->flags & ~SEQ_LANE_FLAG_ON);
                            removed++;
                        }
                    }
                }
            }
            (*runs)++;
            i = j > i + n ? j : i + n;
            if (i < j) i = j;
        }
    }
    return removed;
}

static int cells_on(ses_bank_t *b, int ci, int steps)
{
    int lane, s, n = 0;

    for (lane = 0; lane < SEQ_LANE_COUNT; lane++)
        for (s = 0; s < steps; s++) {
            const seq_lane_step_t *c = ses_clip_cell(b, ci, lane, s);

            if (c && (c->flags & SEQ_LANE_FLAG_ON)) n++;
        }
    return n;
}

static uint8_t s_fin[16u << 20];

/* Keep the input file as it is and swap in only the rewritten clip-cell chunks
 * (P2CA / P2CB) and the MOD block (MODS, cleaned by the loader: zero-filled
 * pins become empty), in order.  The saver adds pattern chunks of its own (170 KB per
 * save) that a hand-built file does not need.  Returns the new length, 0 on a
 * mismatch. */
static size_t merge_clips(const uint8_t *orig, size_t olen,
                          const uint8_t *fresh, size_t flen, int with_fx)
{
    seq_persist_reader_t ro, rf;
    seq_persist_writer_t w;
    uint32_t id, fid;
    const uint8_t *d, *fd;
    size_t sz, fsz;
    int swapped = 0;

    if (seq_persist_open(&ro, orig, olen) != 0 ||
        seq_persist_open(&rf, fresh, flen) != 0)
        return 0;
    seq_persist_writer_init(&w, s_fin, sizeof s_fin);
    while (seq_persist_next(&ro, &id, &d, &sz) > 0) {
        if (id == SES_CHUNK_CLIP_A || id == SES_CHUNK_CLIP_B ||
            id == SEQ_CHUNK_MODS || (with_fx && id == 0x32543250u /* P2T2 */)) {
            int ok = 0;

            while (seq_persist_next(&rf, &fid, &fd, &fsz) > 0) {
                if (fid == id) { ok = 1; break; }
            }
            if (!ok) return 0;
            if (seq_persist_chunk(&w, id, fd, fsz) != 0) return 0;
            swapped++;
        } else if (seq_persist_chunk(&w, id, d, sz) != 0) {
            return 0;
        }
    }
    (void)swapped;
    return seq_persist_finish(&w);
}

int main(int argc, char **argv)
{
    const char *in, *out = NULL;
    int check = 0;
    FILE *f;
    size_t len, len2;
    engine_config_t ec;
    proj_project_t *p = proj_get();
    int rc, bk, ci, before = 0, after = 0, runs = 0, clips = 0;

    int no_heavy = 0;

    if (argc == 3 && !strcmp(argv[1], "--params")) { check = 3; in = argv[2]; }
    else if (argc == 4 && !strcmp(argv[1], "--no-heavy")) { no_heavy = 1; in = argv[2]; out = argv[3]; }
    else if (argc == 3 && !strcmp(argv[1], "--fx")) { check = 2; in = argv[2]; }
    else if (argc == 3 && !strcmp(argv[1], "--check")) { check = 1; in = argv[2]; }
    else if (argc == 3) { in = argv[1]; out = argv[2]; }
    else { fprintf(stderr, "usage: ps2fix IN.PS2 OUT.PS2 | --check IN.PS2\n"); return 2; }

    f = fopen(in, "rb");
    if (!f) { perror(in); return 1; }
    len = fread(s_in, 1, sizeof s_in, f);
    fclose(f);
    engine_config_defaults(&ec);
    ec.max_voices = 32;
    ec.voice_budget = 2857u;
    if (engine_init(&s_engine, &ec) != 0) return 1;
    fx_global_init();
    fx_track_control_init();
    ses_init(&s_ses);
    proj_set_fx_io(fx_get, fx_set, NULL);
    proj_set_trkfx_io(trk_get, trk_set, NULL);
    proj_set_session(&s_ses);
    proj_init(p);
    rc = project_file_load(&s_engine, p, s_in, len);
    if (rc <= 0) { fprintf(stderr, "%s: load failed: %s\n", in, proj_last_error()); return 1; }
    if (s_glob_valid) fx_global_set_values(s_glob_in, FX_PARAM_GLOB_COUNT);
    if (s_trk_valid) (void)fx_track_values_apply(s_trk_in, FX_MAX_TRACKS * FX_PARAM_TRK_COUNT);

    if (check == 3) {
        int t, i;

        for (t = 0; t < 16; t++) {
            const engine_vtable_t *vt = engine_type(p->track[t].engine);
            int n = p->track[t].param_count;

            if (!vt) continue;
            printf("track %2d %-9s", t + 1, vt->name);
            if (!strcmp(vt->name, "wavetable")) {
                static const char *const tn[20] = { "BASIC", "PWM", "ANLG", "VOCAL", "GLASS", "FOLD",
                    "RESO", "CRUSH", "GRWL1", "GRWL2", "GRWL3", "GROAN", "SCRM", "DIRTY", "ACID",
                    "EBASS", "SQSWP", "SCRAP", "FMSYN", "ROBOT" };
                int k1 = (int)(p->track[t].param[0] + 0.5f), k2 = (int)(p->track[t].param[2] + 0.5f);

                printf(" osc1 %s pos %.2f | osc2 %s pos %.2f | unison %.2f",
                       (k1 >= 0 && k1 < 20) ? tn[k1] : "?", (double)p->track[t].param[1],
                       (k2 >= 0 && k2 < 20) ? tn[k2] : "?", (double)p->track[t].param[3],
                       (double)p->track[t].param[9]);
            }
            for (i = 0; i < n && i < (int)vt->param_count && i < PROJ_PARAMS; i++) {
                const char *nm = vt->param_info[i].name ? vt->param_info[i].name : "?";
                const engine_param_info_t *pi = &vt->param_info[i];
                float v = p->track[t].param[i];

                if (strstr(nm, "crush") || strstr(nm, "bit") || strstr(nm, "rate") ||
                    strstr(nm, "decim") || strstr(nm, "samp") || strstr(nm, "alias") ||
                    strstr(nm, "hold") || strstr(nm, "red"))
                    printf(" [%s=%.3g (range %.3g..%.3g, default %.3g)]", nm, (double)v,
                           (double)pi->min, (double)pi->max, (double)pi->def);
            }
            printf("\n");
        }
        return 0;
    }
    if (check == 2) {
        const float *g = fx_global_values();
        int t;

        printf("%s: master REVERB mix %.0f decay %.1f size %.0f | DELAY mix %.0f fdbk %.0f time %.0f\n", in,
               (double)g[FX_PARAM_GLOB_REV_MIX], (double)g[FX_PARAM_GLOB_REV_DECAY],
               (double)g[FX_PARAM_GLOB_REV_SIZE], (double)g[FX_PARAM_GLOB_DEL_MIX],
               (double)g[FX_PARAM_GLOB_DEL_FEEDBACK], (double)g[FX_PARAM_GLOB_DEL_TIME]);
        printf("  send A (reverb) per track:");
        for (t = 0; t < 16; t++) printf(" %.2f", (double)p->track[t].send_a);
        printf("\n  send B (delay)  per track:");
        for (t = 0; t < 16; t++) printf(" %.2f", (double)p->track[t].send_b);
        printf("\n  insert type per track:");
        for (t = 0; t < 16; t++) printf(" %d", (int)(fx_track_control_get(t, FX_PARAM_TRK_INS_TYPE) + 0.5f));
        {
            int src_n[MOD_SRC_COUNT + 1], used = 0, sl, deep = 0;
            mod_pin_t pins[MOD_PINS_PER_TRACK];

            memset(src_n, 0, sizeof src_n);
            for (t = 0; t < 16; t++) {
                (void)mod_pins_copy(t, pins);
                for (sl = 0; sl < MOD_PINS_PER_TRACK; sl++) {
                    if (!mod_pin_used(&pins[sl])) continue;
                    used++;
                    if (pins[sl].src < MOD_SRC_COUNT) src_n[pins[sl].src]++;
                    if (pins[sl].depth >= 20 || pins[sl].depth <= -20) deep++;
                }
            }
            printf("\n  MOD pins used %d (depth beyond +-20: %d); by source:", used, deep);
            for (sl = 0; sl < MOD_SRC_COUNT; sl++) printf(" %s=%d", mod_src_name(sl), src_n[sl]);
        }
        for (t = 0; t < 16; t++) {
            int ty = (int)(fx_track_control_get(t, FX_PARAM_TRK_INS_TYPE) + 0.5f), k;

            if (ty != FX_INS_LIQUID && ty != FX_INS_SHATTER) continue;
            printf("\n  track %d %s:", t + 1, ty == FX_INS_LIQUID ? "LIQUID" : "SHATTER");
            for (k = 0; k < FX_INS_PARAM_MAX; k++) {
                param_desc_t d;

                if (fx_ins_param_desc(ty, k, &d) != 0) continue;
                printf(" %s=%.3g", d.name ? d.name : "?", (double)fx_track_control_get(t, FX_PARAM_TRK_INS_P1 + k));
            }
        }
        printf("\n  post-fader flag:");
        for (t = 0; t < 16; t++) printf(" %d", (int)p->track[t].send_post);
        printf("\n");
        return 0;
    }
    if (no_heavy) {
        int t, n = 0;

        for (t = 0; t < 16; t++) {
            int ty = (int)(fx_track_control_get(t, FX_PARAM_TRK_INS_TYPE) + 0.5f);

            if (ty == FX_INS_LIQUID || ty == FX_INS_SHATTER) {
                (void)fx_track_control_set(t, FX_PARAM_TRK_INS_TYPE, 0.0f);
                n++;
            }
        }
        printf("%s: %d LIQUID/SHATTER inserts switched off\n", in, n);
    }
    if (!check) {
        for (bk = 0; bk < 2; bk++) {
            ses_bank_t *b = &s_ses.bank[bk];

            for (ci = 0; ci < SES_CLIPS; ci++) {
                ses_clip_t *cp = &b->clip[ci];

                if (!cp->used) continue;
                clips++;
                before += cells_on(b, ci, cp->steps);
                (void)fix_clip(b, ci, cp->steps, &runs);
                after += cells_on(b, ci, cp->steps);
            }
        }
    }
    len2 = project_file_save(&s_engine, p, s_out, sizeof s_out);
    if (!len2) { fprintf(stderr, "project_file_save failed\n"); return 1; }
    if (check) {
        f = fopen("/tmp/ps2fix_check.ps2", "wb");
        if (f) { fwrite(s_out, 1, len2, f); fclose(f); }
        printf("%s: %zu bytes in, %zu out, %s\n", in, len, len2,
               (len == len2 && !memcmp(s_in, s_out, len)) ? "byte-identical" : "DIFFERENT");
        return 0;
    }
    {
        size_t lf = merge_clips(s_in, len, s_out, len2, no_heavy);

        if (!lf) { fprintf(stderr, "%s: chunk merge failed\n", in); return 1; }
        f = fopen(out, "wb");
        if (!f || fwrite(s_fin, 1, lf, f) != lf || fclose(f) != 0) { perror(out); return 1; }
        printf("%s: %d clips, %d runs merged, cells %d -> %d, %zu -> %zu bytes\n",
               in, clips, runs, before, after, len, lf);
    }
    return 0;
}
