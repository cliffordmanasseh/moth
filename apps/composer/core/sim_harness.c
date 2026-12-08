/* Simulator-only test harness.  See sim_harness.h.  Built into the PC
 * simulator only (SIM_APP_SRC); the board image never contains it. */
#include "sim_harness.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <time.h>
#include <unistd.h>
#include "mod_audio.h"
extern mod_audio_t g_mod_audio;
#include "composer_internal.h"
#include "seq/mod/mod.h"
#include "fx/fx_params.h"
#include "fx/fx_global.h"
#include "session_view.h"
#include "step_lane.h"
#include "gen_board.h"
#include "midi_io.h"
#include "ui_settings.h"
#include "ui_mod.h"
#include "ui_project.h"
#include "ui_fxpage.h"
#include "ui_session.h"
#include "ui_sample_rack.h"
#include "engine/engines/fm.h"
#include "engine/engines/wavetable.h"
#include "engine/engines/sample.h"

extern void sim_pad(int row, int col, int pressed);
extern void sim_mux(int channel, int pressed);
extern void sim_encoder_turn(int detents);

#define H_SR          44100u
#define H_REC_MAX     (H_SR * 12u)          /* 12 s of stereo float */
#define H_SHIFT_CH    10                    /* right button 6 = Shift */

static FILE *s_in, *s_log;
static char s_out[512];
static int s_on;
static uint32_t s_wait_until;
static int s_pending[15];

/* The command being run when it spans several main-loop passes. */
enum { H_IDLE, H_WAIT, H_PADUP, H_MUXUP, H_REC, H_SNAP, H_SEEK, H_PAGE };
static int s_page_want, s_page_taps;
/* `mark K` remembers a knob's value; `seekn K =` / `seekv K =` return to it. */
static float s_mark_norm[15];
static char s_mark_text[15][24];
static int s_phase;
static int s_pad_r, s_pad_c;
static char s_name[128];

/* Closed-loop knob moves: turn, wait, read the value back, repeat. */
enum { SK_LIMIT, SK_NORM, SK_NEXT, SK_TEXT };
static struct {
    int mode, knob, dir, rounds, stable, steps, last_step, back, fine;
    float target, last_norm, best_err;
    char last_text[24], start_text[24], want_text[24];
    uint32_t due;
} s_sk;

/* Audio thread <-> UI thread. */
static float s_rec[H_REC_MAX * 2u];
static _Atomic uint32_t s_rec_want;     /* frames requested, 0 = off */
static _Atomic uint32_t s_rec_have;
static _Atomic int s_snap_req, s_snap_done;
static engine_t s_snap_eng;
static fx_t s_snap_fx;
static _Atomic uint32_t s_note_on, s_note_off;
static uint32_t s_note_on0, s_note_off0;
static uint32_t s_cnt_on, s_cnt_off;      /* since the last `notes` */

/* Frame values that live outside the four main structs, for the probe. */
typedef struct {
    float master;
    uint8_t cue;
    uint8_t pad[3];
    float tempo;
} sim_master_t;

#include <stdarg.h>

static void hlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void hlog(const char *fmt, ...)
{
    va_list ap;

    if (!s_log) return;
    va_start(ap, fmt);
    vfprintf(s_log, fmt, ap);
    va_end(ap);
    fputc('\n', s_log);
    fflush(s_log);
}

void sim_harness_init(void)
{
    const char *in = getenv("MOTH_HARNESS");
    const char *out = getenv("MOTH_HARNESS_OUT");
    char path[600];

    if (!in || !out) return;
    s_in = fopen(in, "r");
    snprintf(s_out, sizeof s_out, "%s", out);
    snprintf(path, sizeof path, "%s/log.txt", s_out);
    s_log = fopen(path, "w");
    if (!s_in || !s_log) {
        fprintf(stderr, "sim_harness: cannot open %s or %s\n", in, path);
        return;
    }
    s_on = 1;
    hlog("harness start");
}

int sim_harness_take_delta(int k)
{
    int d;

    if (k < 0 || k >= 15) return 0;
    d = s_pending[k];
    s_pending[k] = 0;
    return d;
}

void sim_harness_note(int track, int note, int velocity, int on)
{
    (void)track;
    (void)note;
    (void)velocity;
    if (on) atomic_fetch_add_explicit(&s_note_on, 1u, memory_order_relaxed);
    else atomic_fetch_add_explicit(&s_note_off, 1u, memory_order_relaxed);
}

void sim_harness_audio(const float *l, const float *r, size_t frames)
{
    uint32_t want = atomic_load_explicit(&s_rec_want, memory_order_acquire);

    if (want) {
        uint32_t have = atomic_load_explicit(&s_rec_have, memory_order_relaxed);
        size_t i;

        for (i = 0; i < frames && have < want; i++, have++) {
            s_rec[have * 2u] = l[i];
            s_rec[have * 2u + 1u] = r[i];
        }
        atomic_store_explicit(&s_rec_have, have, memory_order_release);
    }
    /* Between callbacks the engine and FX state are consistent. */
    if (atomic_load_explicit(&s_snap_req, memory_order_acquire)) {
        memcpy(&s_snap_eng, &g_engine, sizeof s_snap_eng);
        memcpy(&s_snap_fx, &g_fx, sizeof s_snap_fx);
        atomic_store_explicit(&s_snap_req, 0, memory_order_relaxed);
        atomic_store_explicit(&s_snap_done, 1, memory_order_release);
    }
}

static int write_file(const char *suffix, const void *p, size_t n)
{
    char path[800];
    FILE *f;

    snprintf(path, sizeof path, "%s/%s.%s", s_out, s_name, suffix);
    f = fopen(path, "wb");
    if (!f) return -1;
    fwrite(p, 1, n, f);
    fclose(f);
    return 0;
}

static void log_slot(int k, const ui_knob_slot_t *s)
{
    hlog("read %d mapped=%d label=\"%s\" value=\"%s\" norm=%.6f field=%d "
         "kind=%d min=%g max=%g",
         k + 1, s->mapped ? 1 : 0, s->label, s->value, (double)s->norm,
         (int)s->field, (int)s->kind, (double)s->min, (double)s->max);
}

static void read_slot(int k, ui_knob_slot_t *s)
{
    ui_knob_slot_t out[15];

    memset(out, 0, sizeof out);
    u1_knob_mode_slots(g_shift, out);
    *s = out[k];
}

static float fabs_h(float x) { return x < 0.0f ? -x : x; }

static void seek_start(int mode, int knob, int dir, float target, uint32_t now)
{
    ui_knob_slot_t s;

    memset(&s_sk, 0, sizeof s_sk);
    s_sk.mode = mode;
    s_sk.knob = knob;
    s_sk.dir = dir;
    s_sk.target = target;
    read_slot(knob, &s);
    s_sk.last_norm = s.norm;
    s_sk.best_err = fabs_h(s.norm - target);
    snprintf(s_sk.last_text, sizeof s_sk.last_text, "%s", s.value);
    snprintf(s_sk.start_text, sizeof s_sk.start_text, "%s", s.value);
    if (mode == SK_NORM) {
        if (s_sk.best_err < 1.0e-6f) {
            hlog("seek %d done value=\"%s\" norm=%.6f steps=0", knob + 1,
                 s.value, (double)s.norm);
            return;
        }
        s_sk.dir = target > s.norm ? 1 : -1;
        s_pending[knob] += 3 * s_sk.dir;     /* wakes a sleeping knob */
        s_sk.steps = 3;
        s_sk.last_step = 3;
    } else {
        if (mode != SK_TEXT) {
            s_pending[knob] += (mode == SK_LIMIT ? 20 : 1) * dir;
            s_sk.steps = 1;
        }
    }
    s_sk.due = now + 120u;
    s_phase = H_SEEK;
}

/* One seek round; returns 1 when the seek is finished. */
static int seek_round(uint32_t now)
{
    ui_knob_slot_t s;
    int k = s_sk.knob;
    int changed;

    if ((int32_t)(now - s_sk.due) < 0) return 0;
    read_slot(k, &s);
    changed = fabs_h(s.norm - s_sk.last_norm) > 1.0e-7f ||
              strcmp(s.value, s_sk.last_text) != 0;
    s_sk.rounds++;
    if (s_sk.mode == SK_LIMIT) {
        s_sk.stable = changed ? 0 : s_sk.stable + 1;
        if (s_sk.stable >= 3 || s_sk.rounds > 300) {
            hlog("seek %d %s value=\"%s\" norm=%.6f rounds=%d", k + 1,
                 s_sk.dir > 0 ? "max" : "min", s.value, (double)s.norm,
                 s_sk.rounds);
            return 1;
        }
        s_pending[k] += 20 * s_sk.dir;
    } else if (s_sk.mode == SK_TEXT) {
        if (!strcmp(s.value, s_sk.want_text) || s_sk.rounds > 160) {
            hlog("seekv %d %s value=\"%s\" norm=%.6f detents=%d", k + 1,
                 strcmp(s.value, s_sk.want_text) ? "NOT FOUND" : "done",
                 s.value, (double)s.norm, s_sk.steps);
            return 1;
        }
        /* Upward first; a switch that stops at its end (no wrap) is then
         * searched downward. */
        s_sk.stable = changed ? 0 : s_sk.stable + 1;
        if (s_sk.dir > 0 && s_sk.stable >= 6) {
            s_sk.dir = -1;
            s_sk.stable = 0;
        }
        s_pending[k] += s_sk.dir;
        s_sk.steps++;
    } else if (s_sk.mode == SK_NEXT) {
        if (strcmp(s.value, s_sk.start_text) != 0 || s_sk.rounds > 60) {
            hlog("next %d value=\"%s\" norm=%.6f detents=%d%s", k + 1,
                 s.value, (double)s.norm, s_sk.steps,
                 strcmp(s.value, s_sk.start_text) ? "" : " (no change)");
            return 1;
        }
        s_pending[k] += s_sk.dir;
        s_sk.steps++;
    } else {
        /* Coarse steps while far, single detents near; on crossing the
         * target with a single step keep whichever side is closer. */
        float err = s.norm - s_sk.target;
        float aerr = fabs_h(err);
        int past = (s_sk.dir > 0) ? (err > 1.0e-6f) : (err < -1.0e-6f);
        int step;

        if (aerr < 1.0e-6f || s_sk.rounds > 400) {
            hlog("seek %d done value=\"%s\" norm=%.6f steps=%d", k + 1,
                 s.value, (double)s.norm, s_sk.steps);
            return 1;
        }
        if (past) {
            s_sk.fine = 1;          /* from now on single detents only */
            if (s_sk.last_step > 1) {
                s_sk.dir = -s_sk.dir;           /* come back in singles */
            } else if (s_sk.back) {
                hlog("seek %d done value=\"%s\" norm=%.6f steps=%d", k + 1,
                     s.value, (double)s.norm, s_sk.steps);
                return 1;
            } else if (aerr > s_sk.best_err + 1.0e-6f) {
                s_sk.dir = -s_sk.dir;           /* one step back, then stop */
                s_sk.back = 1;
            } else {
                hlog("seek %d done value=\"%s\" norm=%.6f steps=%d", k + 1,
                     s.value, (double)s.norm, s_sk.steps);
                return 1;
            }
            step = 1;
        } else {
            /* Proportional to the distance left (one detent is about 1/256
             * of the range), so a far default is reached in a few rounds;
             * the crossing logic above finishes in single detents. */
            step = (int)(aerr * 256.0f * 0.3f);
            if (step > 12) step = 12;
            if (step < 1 || s_sk.fine) step = 1;
        }
        s_sk.best_err = aerr;
        s_sk.last_step = step;
        s_pending[k] += step * s_sk.dir;
        s_sk.steps += step;
    }
    s_sk.last_norm = s.norm;
    snprintf(s_sk.last_text, sizeof s_sk.last_text, "%s", s.value);
    s_sk.due = now + 120u;
    return 0;
}

static void run_line(char *line, uint32_t now)
{
    char cmd[32] = "", arg[160] = "";
    int a = 0, b = 0, c = 0;
    int n;
    char *hash = strchr(line, '#');

    if (hash) *hash = 0;
    n = sscanf(line, "%31s %d %d %d", cmd, &a, &b, &c);
    if (n <= 0) return;
    if (!strcmp(cmd, "wait") && n >= 2) {
        s_wait_until = now + (uint32_t)a;
        s_phase = H_WAIT;
    } else if (!strcmp(cmd, "pad") && n == 3) {
        sim_pad(a - 1, b - 1, 1);
        s_pad_r = a - 1;
        s_pad_c = b - 1;
        s_wait_until = now + 80u;
        s_phase = H_PADUP;
    } else if (!strcmp(cmd, "press") && n == 3) {
        sim_pad(a - 1, b - 1, 1);
    } else if (!strcmp(cmd, "release") && n == 3) {
        sim_pad(a - 1, b - 1, 0);
    } else if (!strcmp(cmd, "muxdown") && n == 2) {
        sim_mux(a, 1);
    } else if (!strcmp(cmd, "muxup") && n == 2) {
        sim_mux(a, 0);
    } else if (!strcmp(cmd, "tap") && n == 2) {
        sim_mux(a, 1);                    /* released by H_MUXUP */
        s_pad_r = a;
        s_wait_until = now + 80u;
        s_phase = H_MUXUP;
    } else if (!strcmp(cmd, "page") && n == 2) {
        s_page_want = a;
        s_page_taps = 0;
        s_wait_until = now;
        s_phase = H_PAGE;
    } else if (!strcmp(cmd, "overlay")) {
        /* Simulator-only direct entry for an overlay. */
        const char *which = line + 7;

        while (*which == ' ') which++;
        u4_clear_overlays();
        u4_sync_ui_ctx(1);
        if (!strcmp(which, "mod")) {
            g_u1_mod_overlay = 1;
            u4_sync_ui_ctx(1);
            ui_mod_enter(&g_ui_ctx);
            hlog("overlay mod");
        } else if (!strcmp(which, "project")) {
            g_u1_project_overlay = 1;
            u4_sync_ui_ctx(1);
            ui_project_enter(&g_ui_ctx);
            hlog("overlay project");
        } else if (!strcmp(which, "fx")) {
            g_u1_master_overlay = 1;
            u4_sync_ui_ctx(1);
            ui_fxpage_enter(&g_ui_ctx);
            hlog("overlay fx");
        } else {
            hlog("error unknown overlay: %s", which);
        }
    } else if (!strcmp(cmd, "push")) {
        sim_mux(6, 1);                    /* the encoder push */
        s_pad_r = 6;
        s_wait_until = now + 80u;
        s_phase = H_MUXUP;
    } else if (!strcmp(cmd, "enc") && n == 2) {
        sim_encoder_turn(a);
        s_wait_until = now + 60u;
        s_phase = H_WAIT;
    } else if (!strcmp(cmd, "shift") && n == 2) {
        sim_mux(H_SHIFT_CH, a ? 1 : 0);
    } else if (!strcmp(cmd, "turn") && n == 3 && a >= 1 && a <= 15) {
        s_pending[a - 1] += b;
    } else if (!strcmp(cmd, "seek") &&
               sscanf(line, "%31s %d %127s", cmd, &a, arg) == 3 &&
               a >= 1 && a <= 15) {
        if (!strcmp(arg, "min")) seek_start(SK_LIMIT, a - 1, -1, 0.0f, now);
        else if (!strcmp(arg, "max")) seek_start(SK_LIMIT, a - 1, 1, 0.0f, now);
        else hlog("error seek wants min or max: %s", line);
    } else if (!strcmp(cmd, "mark") && n == 2 && a >= 1 && a <= 15) {
        ui_knob_slot_t sl;

        read_slot(a - 1, &sl);
        s_mark_norm[a - 1] = sl.norm;
        snprintf(s_mark_text[a - 1], sizeof s_mark_text[0], "%s", sl.value);
        hlog("mark %d value=\"%s\" norm=%.6f", a, sl.value, (double)sl.norm);
    } else if (!strcmp(cmd, "seekn") &&
               sscanf(line, "%31s %d %127s", cmd, &a, arg) == 3 &&
               a >= 1 && a <= 15) {
        seek_start(SK_NORM, a - 1, 0,
                   !strcmp(arg, "=") ? s_mark_norm[a - 1] : (float)atof(arg), now);
    } else if (!strcmp(cmd, "seekv") && a >= 1 && a <= 15 &&
               sscanf(line, "%31s %d", cmd, &a) == 2) {
        /* The text after the knob number, spaces included. */
        const char *t = line + 5;

        while (*t == ' ') t++;
        while (*t >= '0' && *t <= '9') t++;
        while (*t == ' ') t++;
        seek_start(SK_TEXT, a - 1, 1, 0.0f, now);
        snprintf(s_sk.want_text, sizeof s_sk.want_text, "%s",
                 !strcmp(t, "=") ? s_mark_text[a - 1] : t);
        if (s_phase != H_SEEK) s_phase = H_SEEK;
    } else if (!strcmp(cmd, "next") && n == 3 && a >= 1 && a <= 15) {
        seek_start(SK_NEXT, a - 1, b >= 0 ? 1 : -1, 0.0f, now);
    } else if (!strcmp(cmd, "read") && n == 2 && a >= 1 && a <= 15) {
        ui_knob_slot_t out[15];

        memset(out, 0, sizeof out);
        u1_knob_mode_slots(g_shift, out);
        log_slot(a - 1, &out[a - 1]);
    } else if (!strcmp(cmd, "readall")) {
        ui_knob_slot_t out[15];
        int k;

        memset(out, 0, sizeof out);
        u1_knob_mode_slots(g_shift, out);
        for (k = 0; k < 15; k++) log_slot(k, &out[k]);
    } else if (!strcmp(cmd, "ledtracks")) {
        extern uint8_t g_sim_rgb[8][20][3];
        char buf[400];
        int t, n = snprintf(buf, sizeof buf, "ledtracks track=%d", g_track);

        for (t = 0; t < 16; t++)
            n += snprintf(buf + n, sizeof buf - (size_t)n, " %d,%d,%d",
                          g_sim_rgb[t & 7][16 + (t >> 3)][0],
                          g_sim_rgb[t & 7][16 + (t >> 3)][1],
                          g_sim_rgb[t & 7][16 + (t >> 3)][2]);
        hlog("%s", buf);
    } else if (!strcmp(cmd, "leds")) {
        /* The whole pad LED frame: 8 rows x 20 columns, "r,g,b" per pad in
         * row order (soak pad checks). */
        extern uint8_t g_sim_rgb[8][20][3];
        static char buf[8 * 20 * 12 + 32];
        int r, col, len = snprintf(buf, sizeof buf, "leds track=%d", g_track);

        for (r = 0; r < 8; r++)
            for (col = 0; col < 20; col++)
                len += snprintf(buf + len, sizeof buf - (size_t)len, " %d,%d,%d",
                                g_sim_rgb[r][col][0], g_sim_rgb[r][col][1],
                                g_sim_rgb[r][col][2]);
        hlog("%s", buf);
    } else if (!strcmp(cmd, "shot") && sscanf(line, "%31s %159s", cmd, arg) == 2) {
        /* The last swapped screen frame as <out>/NAME.png (320 x 240). */
        extern void sim_display_front(uint32_t *dst);
        extern int sim_png_write(const char *path, const uint32_t *rgb,
                                 int w, int h, int stride);
        static uint32_t scr[320 * 240];
        char path[700];

        sim_display_front(scr);
        snprintf(path, sizeof path, "%s/%s.png", s_out, arg);
        hlog("shot %s rc=%d", arg, sim_png_write(path, scr, 320, 240, 320));
    } else if (!strcmp(cmd, "loadproj")) {
        /* The PROJECT overlay's load path (backup + read + apply + FX). */
        const char *name = line + 8;
        int rc;

        while (*name == ' ') name++;
        hlog("loadproj begin %s", name);
        rc = s_u4_proj_io.load(NULL, name);
        hlog("loadproj rc=%d status=%s", rc, g_status);
        {
            const proj_project_t *pp = proj_get();
            int t;

            hlog("loadproj sends, project vs live audio state (A=reverb send):");
            for (t = 3; t < 8; t++)
                hlog("  track %d: project A=%.2f B=%.2f | live A=%.2f B=%.2f", t + 1,
                     (double)pp->track[t].send_a, (double)pp->track[t].send_b,
                     (double)g_fx.trk_sends[t].send_a, (double)g_fx.trk_sends[t].send_b);
            hlog("  reverb mix live=%.2f enabled=%d", (double)g_fx.reverb.mix, (int)g_fx.reverb.enabled);
            {
                char ls[160], ps[160];
                int o1 = 0, o2 = 0;

                for (t = 0; t < 16; t++) {
                    o1 += snprintf(ls + o1, sizeof ls - (size_t)o1, " %d", (int)g_fx.trk_ins[t].type);
                    o2 += snprintf(ps + o2, sizeof ps - (size_t)o2, " %d",
                                   (int)(fx_track_control_get(t, FX_PARAM_TRK_INS_TYPE) + 0.5f));
                }
                hlog("  insert types live:%s", ls);
                hlog("  insert types ctrl:%s", ps);
            }
        }
        {
            int t, sl, pins = 0;

            for (t = 0; t < 16; t++)
                for (sl = 0; sl < MOD_PINS_PER_TRACK; sl++)
                    if (mod_pin_active(t, g_engine.tracks[t].type, sl)) pins++;
            hlog("loadproj mod: active mask=%04x pins=%d", (unsigned)mod_active_track_mask(), pins);
        }
    } else if (!strcmp(cmd, "fxins")) {
        /* Live insert types (what the audio runs) next to the control side. */
        char ls[160], cs[160];
        int t, o1 = 0, o2 = 0;

        for (t = 0; t < 16; t++) {
            o1 += snprintf(ls + o1, sizeof ls - (size_t)o1, " %d", (int)g_fx.trk_ins[t].type);
            o2 += snprintf(cs + o2, sizeof cs - (size_t)o2, " %d",
                           (int)(fx_track_control_get(t, FX_PARAM_TRK_INS_TYPE) + 0.5f));
        }
        hlog("fxins live:%s", ls);
        hlog("fxins ctrl:%s", cs);
    } else if (!strcmp(cmd, "modbench")) {
        /* Host time of the MOD block hook alone, audio held (simulator only). */
        struct timespec a, b;
        int i, n = (getenv("MODBENCH_N") ? atoi(getenv("MODBENCH_N")) : 20000);
        long long ns;

        g_engine_hold = 1;
        usleep(50000);
        mod_audio_prep_enable(&g_mod_audio, 0);    /* time the direct path */
        clock_gettime(CLOCK_MONOTONIC, &a);
        for (i = 0; i < n; i++) mod_audio_block(&g_mod_audio, 32);
        clock_gettime(CLOCK_MONOTONIC, &b);
        g_engine_hold = 0;
        ns = ((long long)(b.tv_sec - a.tv_sec) * 1000000000LL +
              (long long)(b.tv_nsec - a.tv_nsec)) / n;
        hlog("modbench %lld ns per block (host)", ns);
        {   /* one destination class at a time */
            static mod_pin_t save[16][MOD_PINS_PER_TRACK];
            static const char *const cn[5] = { "engine", "mix", "insert", "duck", "filter" };
            int c, t, sl;

            for (t = 0; t < 16; t++) (void)mod_pins_copy(t, save[t]);
            for (c = 0; c < 5; c++) {
                int kept = 0;

                for (t = 0; t < 16; t++)
                    for (sl = 0; sl < MOD_PINS_PER_TRACK; sl++) {
                        const mod_pin_t *pp = &save[t][sl];
                        int d = pp->dest, cls;

                        if (!mod_pin_used(pp)) continue;
                        cls = d < 64 ? 0 : d < 72 ? 1 : d < 75 ? 2 : d == 75 ? 3 : 4;
                        if (cls == c) {
                            (void)mod_pin_set(t, sl, pp->src, d, pp->depth);
                            kept++;
                        } else {
                            (void)mod_pin_set(t, sl, MOD_SRC_NONE, MOD_DEST_NONE, 0);
                        }
                    }
                clock_gettime(CLOCK_MONOTONIC, &a);
                for (i = 0; i < n; i++) mod_audio_block(&g_mod_audio, 32);
                clock_gettime(CLOCK_MONOTONIC, &b);
                ns = ((long long)(b.tv_sec - a.tv_sec) * 1000000000LL +
                      (long long)(b.tv_nsec - a.tv_nsec)) / n;
                hlog("modbench class %s pins=%d: %lld ns per block", cn[c], kept, ns);
            }
            for (t = 0; t < 16; t++)
                for (sl = 0; sl < MOD_PINS_PER_TRACK; sl++)
                    (void)mod_pin_set(t, sl, save[t][sl].src, save[t][sl].dest,
                                      save[t][sl].depth);
        }
        {   /* the evaluator alone: 16 tracks per block */
            float raw[MOD_DEST_COUNT];
            int t;

            clock_gettime(CLOCK_MONOTONIC, &a);
            for (i = 0; i < n; i++) {
                mod_block();
                for (t = 0; t < 16; t++) mod_eval_track(t, raw);
            }
            clock_gettime(CLOCK_MONOTONIC, &b);
            ns = ((long long)(b.tv_sec - a.tv_sec) * 1000000000LL +
                  (long long)(b.tv_nsec - a.tv_nsec)) / n;
            hlog("modbench evaluator alone %lld ns per block (host)", ns);
        }
        mod_audio_prep_enable(&g_mod_audio, 1);
    } else if (!strcmp(cmd, "cpu")) {
        /* Mean and peak audio callback cost since the last "cpu" (host ticks;
         * compare before/after a change, not against the board). */
        static uint32_t last_sum, last_blk;
        uint32_t sum = g_audio_sum, blk = g_audio_block;

        hlog("cpu mean=%u peak=%u blocks=%u", blk > last_blk ?
             (unsigned)((sum - last_sum) / (blk - last_blk)) : 0u,
             (unsigned)g_audio_max, (unsigned)(blk - last_blk));
        last_sum = sum; last_blk = blk; g_audio_max = 0u;
    } else if (!strcmp(cmd, "gatesync")) {
        /* The board's NEW race: the audio side drains the unassigned
         * tracks' gate (volume 0) before the UI re-syncs.  The sim's
         * thread order hides it, so force it, then re-sync as NEW does. */
        int t;

        for (t = 0; t < PROJ_TRACKS; t++)
            if (!g_track_armed[t]) engine_set_volume(&g_engine, t, 0.0f);
        u1_sync_project_state();
        u1_apply_track_audibility();
        hlog("gatesync");
    } else if (!strcmp(cmd, "state")) {
        const proj_project_t *p = proj_get();
        const engine_vtable_t *vt = engine_type(g_engine.tracks[g_track & 15].type);

        hlog("state mode=%d page=%d track=%d overlay=%d shift=%d engine=%s "
             "send_a=%.3f send_b=%.3f level=%.3f",
             (int)g_u1.mode, (int)g_ui_ctx.page, g_track,
             (int)u4_active_overlay(), g_shift, vt ? vt->name : "?",
             p ? (double)p->track[g_track & 15].send_a : (double)-1.0f,
             p ? (double)p->track[g_track & 15].send_b : (double)-1.0f,
             p ? (double)p->track[g_track & 15].level : (double)-1.0f);
    } else if (!strcmp(cmd, "rack")) {
        const char *st = ui_sample_rack_status();

        hlog("rack mode=%d cursor=%d status=\"%s\"", ui_sample_rack_mode(),
             ui_sample_rack_cursor(), st ? st : "");
    } else if (!strcmp(cmd, "note") && n == 4) {
        push_note(a - 1, b, c, 1);
    } else if (!strcmp(cmd, "noteoff") && n == 3) {
        push_note(a - 1, b, 0, 0);
    } else if (!strcmp(cmd, "rec") &&
               sscanf(line, "%31s %127s %d", cmd, s_name, &a) == 3) {
        uint32_t frames = (uint32_t)a * (H_SR / 1000u);

        if (frames > H_REC_MAX) frames = H_REC_MAX;
        if (frames == 0u) frames = 1u;
        s_note_on0 = atomic_load(&s_note_on);
        s_note_off0 = atomic_load(&s_note_off);
        atomic_store(&s_rec_have, 0u);
        atomic_store_explicit(&s_rec_want, frames, memory_order_release);
        s_phase = H_REC;
    } else if (!strcmp(cmd, "snap") &&
               sscanf(line, "%31s %127s", cmd, s_name) == 2) {
        atomic_store(&s_snap_done, 0);
        atomic_store_explicit(&s_snap_req, 1, memory_order_release);
        s_phase = H_SNAP;
    } else if (!strcmp(cmd, "notes") &&
               sscanf(line, "%31s %127s", cmd, arg) == 2) {
        uint32_t on = atomic_load(&s_note_on), off = atomic_load(&s_note_off);

        hlog("notes %s on=%u off=%u", arg, (unsigned)(on - s_cnt_on),
             (unsigned)(off - s_cnt_off));
        s_cnt_on = on;
        s_cnt_off = off;
    } else if (!strcmp(cmd, "projui")) {
        /* The PROJECT page as the owner sees it: files, cursor, status. */
        int i, nf = ui_project_count();

        hlog("projui files=%d action=%d sel=%d phase=%d unsaved=%d status=%s",
             nf, ui_project_action(), ui_project_selected(),
             (int)ui_project_phase(), ui_project_unsaved(), g_status);
        for (i = 0; i < nf; i++) {
            const ui_project_entry_t *e = ui_project_at(i);

            if (e) hlog("projui file %s %u", e->name, (unsigned)e->size);
        }
    } else if (!strcmp(cmd, "projsum")) {
        /* What a project carries: song content (clips, patterns, ON steps
         * in the active song), tempo, track sounds and the file name. */
        const ses_bank_t *bk = ses_active_const(&g_ses);
        const proj_project_t *p = proj_get();
        unsigned clips = 0, pats = 0, on = 0, slots = 0;
        int ci, l, st;

        for (ci = 0; bk && ci < SES_CLIPS; ci++) {
            const ses_clip_t *cl = &bk->clip[ci];

            if (!cl->used) continue;
            clips++;
            for (l = 0; l < SEQ_LANE_COUNT; l++)
                for (st = 0; st < (int)cl->steps; st++) {
                    const seq_lane_step_t *x =
                        ses_clip_cell_const(bk, ci, l, st);
                    if (x && (x->flags & SEQ_LANE_FLAG_ON)) on++;
                }
        }
        for (ci = 0; bk && ci < SES_PATTERNS; ci++) pats += bk->pat[ci].used;
        for (ci = 0; bk && ci < SES_SLOTS; ci++) slots += bk->slot[ci].pat >= 0;
        {
            /* Sound and FX fingerprints: the sum of a track's engine
             * parameters and of the master FX globals. */
            const float *fx = fx_global_values();
            double snd = 0.0, fxs = 0.0;
            float mixmin = 2.0f;

            /* The lowest MIX level on screen (all 16 tracks). */
            for (l = 0; l < 16; l++)
                if (g_u1_trk_base_vol[l] < mixmin) mixmin = g_u1_trk_base_vol[l];
            for (l = 0; l < ENGINE_MAX_PARAMS; l++)
                snd += (double)g_engine.tracks[2].params_target[l];
            for (l = 0; fx && l < FX_PARAM_GLOB_COUNT; l++)
                fxs += (double)fx[l];
            hlog("projsum path=%s dirty=%d tempo=%.1f clips=%u pats=%u "
                 "slots=%u on=%u pool=%u eng0=%d eng2=%d lvl2=%.3f "
                 "vol2=%.3f snd2=%.4f fx=%.4f mixmin=%.3f",
                 g_proj_path, (int)g_proj_dirty, (double)p->tempo, clips,
                 pats, slots, on, bk ? (unsigned)bk->pool_used : 0u,
                 (int)g_engine.tracks[0].type, (int)g_engine.tracks[2].type,
                 (double)p->track[2].level,
                 (double)g_engine.tracks[2].volume, snd, fxs,
                 (double)mixmin);
        }
    } else if (!strcmp(cmd, "echo")) {
        const char *t = line + 4;

        while (*t == ' ') t++;
        hlog("echo %s", t);
    } else if (!strcmp(cmd, "quit")) {
        hlog("quit");
        fclose(s_log);
        s_log = NULL;
        exit(0);
    } else {
        (void)arg;
        hlog("error unknown command: %s", line);
    }
}

void sim_harness_poll(void)
{
    uint32_t now;
    char line[256];
    int k;

    if (!s_on) return;
    now = hal_millis();
    /* A turn is consumed by knob_poll; wait until every one has been. */
    for (k = 0; k < 15; k++)
        if (s_pending[k]) return;
    switch (s_phase) {
    case H_WAIT:
        if ((int32_t)(now - s_wait_until) < 0) return;
        break;
    case H_PAGE:
        if ((int32_t)(now - s_wait_until) < 0) return;
        if ((int)g_ui_ctx.page == s_page_want || s_page_taps >= 10) {
            hlog("page %d %s", (int)g_ui_ctx.page,
                 (int)g_ui_ctx.page == s_page_want ? "ok" : "NOT REACHED");
            s_page_taps = 0;
            break;
        }
        sim_mux(9, 1);                    /* screen key 5: NEXT */
        s_pad_r = 9;
        s_page_taps++;
        s_wait_until = now + 80u;
        s_phase = H_MUXUP;
        return;
    case H_MUXUP:
        if ((int32_t)(now - s_wait_until) < 0) return;
        sim_mux(s_pad_r, 0);
        s_wait_until = now + (s_page_taps && s_pad_r == 9 ? 400u : 80u);
        s_phase = (s_page_taps && s_pad_r == 9) ? H_PAGE : H_WAIT;
        return;
    case H_PADUP:
        if ((int32_t)(now - s_wait_until) < 0) return;
        sim_pad(s_pad_r, s_pad_c, 0);
        s_wait_until = now + 80u;
        s_phase = H_WAIT;
        return;
    case H_REC:
        if (atomic_load_explicit(&s_rec_have, memory_order_acquire) <
            atomic_load(&s_rec_want))
            return;
        {
            uint32_t frames = atomic_load(&s_rec_want);
            uint32_t on = atomic_load(&s_note_on) - s_note_on0;
            uint32_t off = atomic_load(&s_note_off) - s_note_off0;

            atomic_store_explicit(&s_rec_want, 0u, memory_order_release);
            write_file("f32", s_rec, (size_t)frames * 2u * sizeof(float));
            hlog("rec %s frames=%u notes_on=%u notes_off=%u", s_name,
                 (unsigned)frames, (unsigned)on, (unsigned)off);
        }
        break;
    case H_SEEK:
        if (!seek_round(now)) return;
        break;
    case H_SNAP:
        if (!atomic_load_explicit(&s_snap_done, memory_order_acquire)) return;
        {
            size_t mn = 0;
            const void *mc = mod_sim_cfg(&mn);
            const proj_project_t *p = proj_get();

            write_file("eng", &s_snap_eng, sizeof s_snap_eng);
            write_file("fx", &s_snap_fx, sizeof s_snap_fx);
            if (p) write_file("proj", p, sizeof *p);
            if (mc) write_file("mod", mc, mn);
            {
                size_t gn = 0, tn = 0;
                const float *gv = fx_sim_glob(&gn);
                const float *tv = fx_sim_trk(&tn);

                if (gv) write_file("fxg", gv, gn);
                if (tv) write_file("fxt", tv, tn);
            }
            /* Newer pages keep their state outside proj/eng/fx/mod: the
             * UI state (AUTOM lane selection), the session
             * view, the selected track's STEP lane cache and GEN page, the
             * MIDI settings and the persisted UI preferences.  Existing
             * probes ignore these extra files; memprobe_page.py names
             * them so a knob that only moves UI state is not called dead. */
            write_file("ui", &g_u1, sizeof g_u1);
            {
                const session_view_t *sv = session_view_get();
                const step_lane_track_t *lt = step_lane_track(g_track & 15);
                const gen_page_t *gp = gen_board_page(g_track & 15);
                const midi_io_settings_t *ms = midi_io_settings();
                size_t pn = 0;
                const void *pp = ui_settings_sim_state(&pn);
                const proj_project_t *pj = proj_get();
                size_t sn = 0;
                const void *ss = ui_session_sim_state(&sn);
                size_t efn = 0, ewn = 0, esn = 0;
                const void *ef = fm_env_sim_state(g_track & 15, &efn);
                const void *ew = wt_env_sim_state(g_track & 15, &ewn);
                const void *es = smp_env_sim_state(g_track & 15, &esn);
                sim_master_t sm;

                if (sv) write_file("ses", sv, sizeof *sv);
                if (lt) write_file("lane", lt, sizeof *lt);
                if (gp) write_file("gen", gp, sizeof *gp);
                if (ms) write_file("midi", ms, sizeof *ms);
                if (pp && pn) write_file("prefs", pp, pn);
                if (ss && sn) write_file("sui", ss, sn);
                if (ef && efn) write_file("efm", ef, efn);
                if (ew && ewn) write_file("ewt", ew, ewn);
                if (es && esn) write_file("esm", es, esn);
                sm.master = g_master;
                sm.cue = g_u1_cue_level;
                sm.pad[0] = sm.pad[1] = sm.pad[2] = 0;
                sm.tempo = pj ? pj->tempo : 0.0f;
                write_file("mst", &sm, sizeof sm);
            }
            hlog("snap %s", s_name);
        }
        break;
    default:
        break;
    }
    s_phase = H_IDLE;
    if (!fgets(line, sizeof line, s_in)) {
        hlog("eof");
        fclose(s_log);
        s_log = NULL;
        exit(0);
    }
    line[strcspn(line, "\r\n")] = 0;
    run_line(line, now);
}
