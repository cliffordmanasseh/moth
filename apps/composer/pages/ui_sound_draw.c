#include "ui_sound_internal.h"

/* -------------------------------------------------------------- screen --- */

/* The engine table's unit string doubles as an enum legend when it lists
 * alternatives ("BYPASS/LP/BP/HP/COMB", "comb/series/parallel", "+/-").  Show the
 * one the value selects; fall back to the number when it does not fit. */
__attribute__((noinline)) int ui_sound_enum_legend(const char *unit, int index, char *buf, size_t cap)
{
    const char *p = unit;
    int i = 0;
    size_t n;

    if (!unit || !strchr(unit, '/')) return 0;
    while (*p && i < index) {
        p = strchr(p, '/');
        if (!p) return 0;
        p++;
        i++;
    }
    {
        const char *slash = strchr(p, '/');

        n = slash ? (size_t)(slash - p) : strlen(p);
    }
    if (n == 0 || n + 1 > cap) return 0;
    memcpy(buf, p, n);
    buf[n] = '\0';
    return 1;
}

/* Discrete parameters whose engine table has no slash list still get a
 * name.  Sourced from the engine control docs. */
static int discrete_name(const ui_ctx_t *c, const param_desc_t *d, int iv,
                         char *buf, size_t cap)
{
    proj_track_t *tr = ui_sound_track_of(c);
    const char *en = tr ? engine_type_name(tr->engine) : "";
    const char *n = d->name ? d->name : "";

    if (strcmp(n, "comb_polarity") == 0) {
        ui_snprintf(buf, cap, "%s", iv ? "NEG" : "POS");
        return 1;
    }
    if (ui_sound_enum_legend(d->unit, iv, buf, cap)) return 1;
    if (strcmp(en, "fm") == 0) {
        if (strcmp(n, "algorithm") == 0) {
            ui_snprintf(buf, cap, "ALG %d", iv + 1);
            return 1;
        }
    } else if (strcmp(en, "sample") == 0) {
        if (strcmp(n, "sample") == 0) {
            /* "01 KICK": the active rack slot's number and its short name
             * (as on the rack); the number alone when the file has no
             * name yet. */
            char short_name[8];
            const rack_slot_t *rs = rack_slot(iv);
            const char *nm = rs ? rs->name : NULL;
            size_t k = 0;

            if (!nm || !nm[0]) {
                ui_snprintf(buf, cap, "%02d", iv + 1);
                return 1;
            }
            ui_sound_upper_name(nm, short_name, sizeof short_name);
            for (k = 0; short_name[k] && short_name[k] != '.'; k++) { }
            short_name[k] = '\0';
            ui_snprintf(buf, cap, "%02d %s", iv + 1, short_name);
            return 1;
        }
        if (strcmp(n, "slice") == 0 || strcmp(n, "slice_sel") == 0) {
            if (iv <= 0) ui_snprintf(buf, cap, "OFF");
            else ui_snprintf(buf, cap, "SL %d", iv);
            return 1;
        }
        if (strcmp(n, "slice_mode") == 0) {
            ui_snprintf(buf, cap, "%s", iv ? "SLICE" : "NOTE MAP");
            return 1;
        }
        if (strcmp(n, "reverse") == 0) {
            ui_snprintf(buf, cap, "%s", iv ? "REV" : "FWD");
            return 1;
        }
        if (strcmp(n, "loop_mode") == 0) {
            static const char *const lm[3] = { "OFF", "FWD", "P-PONG" };

            ui_snprintf(buf, cap, "%s", lm[iv < 0 ? 0 : (iv > 2 ? 2 : iv)]);
            return 1;
        }
        if (strcmp(n, "auto_slice") == 0) {
            static const char *const cs[5] = {
                "OFF", "4 EQ", "8 EQ", "16 EQ", "TRANS"
            };

            ui_snprintf(buf, cap, "%s", cs[iv < 0 ? 0 : (iv > 4 ? 4 : iv)]);
            return 1;
        }
        if (strcmp(n, "eco") == 0) {
            ui_snprintf(buf, cap, "%s", iv ? "ECO 9.5k" : "FULL 44k");
            return 1;
        }
        if (strcmp(n, "choke") == 0) {
            if (iv <= 0) ui_snprintf(buf, cap, "OFF");
            else ui_snprintf(buf, cap, "GRP %d", iv);
            return 1;
        }
        if (strcmp(n, "stereo") == 0) {
            ui_snprintf(buf, cap, "%s", iv ? "STEREO" : "MONO");
            return 1;
        }
        if (strcmp(n, "rand") == 0) {
            ui_snprintf(buf, cap, "SEED %d", iv);
            return 1;
        }
    }
    return 0;
}

/* The two sample pages' value formats (design doc sections 2-3): the pitch
 * and region values in their musical units, the per-cent depths and the
 * stereo position centred at 0.5.  Everything else keeps put_value's generic
 * format.  Returns 1 when it wrote the string. */
static int sample_value(const ui_ctx_t *c, const param_desc_t *d, float v,
                        char *out, size_t cap)
{
    proj_track_t *tr = ui_sound_track_of(c);
    const char *n = d && d->name ? d->name : "";
    int iv = (int)(v + (v < 0.0f ? -0.5f : 0.5f));

    if (!tr || !engine_type_name(tr->engine) ||
        strcmp(engine_type_name(tr->engine), "sample") != 0)
        return 0;
    if (strcmp(n, "tune") == 0) {
        ui_snprintf(out, cap, "%+d st", iv);
        return 1;
    }
    if (strcmp(n, "fine") == 0) {
        ui_snprintf(out, cap, "%+d ct", iv);
        return 1;
    }
    if (strcmp(n, "pan") == 0) {
        int p = (int)((v - 0.5f) * 200.0f +
                      (v < 0.5f ? -0.5f : 0.5f));

        if (p > -3 && p < 3) ui_snprintf(out, cap, "CENTER");
        else ui_snprintf(out, cap, "%c%d", p < 0 ? 'L' : 'R',
                         p < 0 ? -p : p);
        return 1;
    }
    if (strcmp(n, "start") == 0 || strcmp(n, "end") == 0 ||
        strcmp(n, "loop_start") == 0 || strcmp(n, "loop_end") == 0 ||
        strcmp(n, "loop_xfade") == 0 || strcmp(n, "level") == 0 ||
        strcmp(n, "vel_amp") == 0 || strcmp(n, "vel_start") == 0 ||
        strcmp(n, "vel_amt") == 0 || strcmp(n, "grain_spray") == 0 ||
        strcmp(n, "grain_jitter") == 0 || strcmp(n, "grain_shape") == 0) {
        ui_snprintf(out, cap, "%d%%", (int)(v * 100.0f + (v < 0.0f ? -0.5f
                                                                    : 0.5f)));
        return 1;
    }
    if (strcmp(n, "grain_size") == 0) {
        if (v < 0.01f) ui_snprintf(out, cap, "OFF");
        else ui_snprintf(out, cap, "%dMS", 15 + (int)(v * 235.0f + 0.5f));
        return 1;
    }
    if (strcmp(n, "grain_scan") == 0) {
        if (fast_fabsf(v) < 0.03f) {
            ui_snprintf(out, cap, "FREEZE");
        } else {
            int neg = v < 0.0f;
            float av = neg ? -v : v;
            int t10 = (int)(av * 10.0f + 0.5f);

            ui_snprintf(out, cap, "%c%d.%dx", neg ? '-' : '+',
                        t10 / 10, t10 % 10);
        }
        return 1;
    }
    return 0;
}

static __attribute__((noinline)) void put_value(const ui_ctx_t *c, int id, const param_desc_t *d,
                      float v, char *buf, size_t cap)
{
    int unit_ok = d->unit && d->unit[0] && strlen(d->unit) <= 8 &&
                  strchr(d->unit, '/') == NULL;

    if (ui_sound_discrete_param(c, id, d)) {
        int iv = (int)(v + (v < 0.0f ? -0.5f : 0.5f));

        if (discrete_name(c, d, iv, buf, cap)) return;
        ui_snprintf(buf, cap, "%d%s%s", iv, unit_ok ? " " : "",
                 unit_ok ? d->unit : "");
        return;
    }
    if (sample_value(c, d, v, buf, cap)) return;
    /* A stereo position reads L100 / C / R100, not -1.00 .. 1.00. */
    if (d->name && strcmp(d->name, "pan") == 0 &&
        d->min < 0.0f && d->max > 0.0f) {
        int pct = (int)(fast_fabsf(v) * 100.0f + 0.5f);

        if (pct <= 0) ui_snprintf(buf, cap, "C");
        else ui_snprintf(buf, cap, "%c%d", v < 0.0f ? 'L' : 'R', pct);
        return;
    }
    if (!unit_ok) {
        if (d->max <= 1.0f && d->min >= 0.0f) {
            float span = d->max - d->min;

            if (span <= 0.0f) span = 1.0f;
            ui_snprintf(buf, cap, "%.1D%%", ui_fix(((v - d->min) / span * 100.0f), 1));
            return;
        }
        ui_snprintf(buf, cap, "%.2D", ui_fix(v, 2));
        return;
    }
    if (strcmp(d->unit, "Hz") == 0) {
        if (v < 0.1f)
            ui_snprintf(buf, cap, "%.3D Hz", ui_fix(v, 3));
        else if (v < 10.0f)
            ui_snprintf(buf, cap, "%.2D Hz", ui_fix(v, 2));
        else if (v < 1000.0f)
            ui_snprintf(buf, cap, "%.1D Hz", ui_fix(v, 1));
        else
            ui_snprintf(buf, cap, "%.2Dk Hz", ui_fix((v * 0.001f), 2));
    } else if (strcmp(d->unit, "s") == 0) {
        if (v < 0.9995f)
            ui_snprintf(buf, cap, "%d ms", (int)(v * 1000.0f + 0.5f));
        else
            ui_snprintf(buf, cap, "%.2D s", ui_fix(v, 2));
    } else if (strcmp(d->unit, "m") == 0) {
        ui_snprintf(buf, cap, "%.4D m", ui_fix(v, 4));
    } else if (strcmp(d->unit, "dB") == 0) {
        ui_snprintf(buf, cap, "%.2D dB", ui_fix(v, 2));
    } else if (strcmp(d->unit, "cents") == 0 || strcmp(d->unit, "ct") == 0) {
        ui_snprintf(buf, cap, "%.1D%s%s", ui_fix(v, 1), unit_ok ? " " : "",
                     unit_ok ? d->unit : "");
    } else if (strcmp(d->unit, "st") == 0 ||
               strcmp(d->unit, "semitone") == 0) {
        ui_snprintf(buf, cap, "%.2D%s%s", ui_fix(v, 2), unit_ok ? " " : "",
                     unit_ok ? d->unit : "");
    } else {
        if (fast_fabsf(v) < 100.0f)
            ui_snprintf(buf, cap, "%.2D%s%s", ui_fix(v, 2), unit_ok ? " " : "",
                     unit_ok ? d->unit : "");
        else
            ui_snprintf(buf, cap, "%d%s%s",
                     (int)(v + (v < 0.0f ? -0.5f : 0.5f)),
                     unit_ok ? " " : "", unit_ok ? d->unit : "");
    }
}

/* Engine names and parameter names are lowercase table strings; the panel is
 * upper case, so one helper does the conversion in place. */
__attribute__((noinline)) void ui_sound_upper_name(const char *src, char *dst, size_t cap)
{
    size_t k = 0;

    for (; src && src[k] && k + 1 < cap; k++) {
        char ch = src[k];

        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
        if (ch == '_') ch = ' ';
        dst[k] = ch;
    }
    dst[k] = '\0';
}

/* Hero value + unit.  The big faces only carry ASCII 32..90, so the value is
 * digits and uppercase only; the unit goes in the small face beside it. */
/* The hero faces have holes in their glyph set (for example '/'), so map any
 * character the big face cannot draw to a dash: the value stays readable and
 * the glyph validator stays happy. */
static void hero_sanitise(char *txt)
{
    const ui_font_t *f = &ui_fonts[UI_FONT_BT_88];

    for (; txt && *txt; txt++) {
        unsigned char ch = (unsigned char)*txt;

        if (ch < f->first_char || ch > f->last_char || f->widths[ch] == 0)
            *txt = '-';
    }
}

/* ------------------------------------------------------------ graphics --- */

/* The SOUND screen is a picture of the engine, not a list.  The picture is
 * drawn from the project's copy of the sound (tr->param[]), so it moves with
 * the encoder/knobs while the audio path is untouched.  The four-row strip
 * under it is the encoder walk; the preset strip is rows 0-1 of the grid.
 *
 * The filter/reverb/comp curves are display approximations of the same
 * coefficients the DSP uses; they are marked provisional in the control docs
 * until the engine exposes getters for them. */

static void sg_preset_browser(ui_dl_t *dl, const ui_theme_t *t,
                              const ui_ctx_t *c)
{
    int sel = ui_sound_s.preset_sel;

    if (sel < 0) sel = 0;
    if (sel >= UI_SOUND_SLOTS) sel = UI_SOUND_SLOTS - 1;
    gfx_text(dl, SG_X, 22, UI_FONT_BT_11, t->ink, "PRESETS", UI_ROLE_INK);
    gfx_text(dl, SG_R - 92, 22, UI_FONT_BT_8, t->grey,
             "FILL CLOSE", UI_ROLE_GREY);
    for (int i = 0; i < UI_SOUND_SLOTS; i++) {
        int col = i / 8;
        int row = i % 8;
        int x = SG_X + col * 148;
        int y = 40 + row * 20;
        int used = ui_sound_slot_used(c->track, i);
        int is = (i == sel);
        char label[40];

        if (used) {
            const char *nm = ui_sound_slot_name(c->track, i);

            if (nm && nm[0]) {
                ui_snprintf(label, sizeof label, "%02d %s", i + 1, nm);
            } else {
                const char *en = composer_engine_display_name(
                    ui_sound_bank[c->track][i].engine);

                ui_snprintf(label, sizeof label, "%02d %s", i + 1,
                            en ? en : "?");
            }
        } else {
            ui_snprintf(label, sizeof label, "%02d EMPTY", i + 1);
        }
        if (is)
            gfx_rect(dl, x, y - 1, x + 140, y + 14, t->ink, UI_ROLE_INK);
        gfx_text(dl, x + 4, y, UI_FONT_BT_11,
                 is ? t->onInk : (used ? t->ink : t->grey), label,
                 is ? UI_ROLE_ON_INK : (used ? UI_ROLE_INK : UI_ROLE_GREY));
        if (ui_sound_s.slot[c->track] == i && !is)
            gfx_text(dl, x + 124, y, UI_FONT_BT_8, t->red, "*", UI_ROLE_NOW);
    }
    gfx_text(dl, SG_X, 208, UI_FONT_BT_8, t->grey,
             "ENC SELECT  PUSH LOAD  SH+PUSH STORE  COPY RENAME  SH+COPY UNDO",
             UI_ROLE_GREY);
}

static void bt_compact(char *dst, size_t cap, const char *src)
{
    static const struct { const char *from, *to; } rep[] = {
        { "cents", "ct" }, { " semitone", "st" }, { " octave", "oct" },
        { " ms", "ms" }, { " Hz", "Hz" },
        { " st", "st" }, { " m", "m" }, { " s", "s" }, { " dB", "dB" },
        { " x", "x" }, { " ct", "ct" }
    };
    size_t n = 0;

    if (!dst || cap == 0) return;
    while (src && *src && n + 1 < cap) {
        int hit = 0;

        for (unsigned i = 0; i < sizeof rep / sizeof rep[0]; i++) {
            size_t l = strlen(rep[i].from);

            if (strncmp(src, rep[i].from, l) == 0) {
                size_t k = 0;

                while (rep[i].to[k] && n + 1 < cap) dst[n++] = rep[i].to[k++];
                src += l;
                hit = 1;
                break;
            }
        }
        if (!hit) dst[n++] = *src++;
    }
    dst[n] = 0;
}

/* ------------------------------------------------------------- drum pages ---
 *
 * The drum engine's two SOUND boards (drums2_models.h is the
 * engine-side source of truth; the names below are the published contract,
 * so the board is matched by name and does not move when the engine gains
 * parameters).  Every value format follows the design mockup:
 *   Hz / semitones / ms-s / % / SNAP-LIN-FAT / x / DARK-WHITE-AIR /
 *   FELT-WOOD-STICK / TIGHT-FLAM-DLY / ONE-SHOT-GATE-CHOKE / SEED n.
 * The HARM and CHAR labels change with the drum model.  Labels are short
 * enough for the 53 px text box of a dial tile. */

static const char *const s_drum_harm_label[DRUM_MODEL_COUNT] = {
    "OVERTONE", "SHELL RAT", "CLAP SPRD", "MTL DET",
    "MTL DET", "RIM OVER", "TWIN INT", "FM RATIO"
};
static const char *const s_drum_char_label[DRUM_MODEL_COUNT] = {
    "SUBPUNCH", "WIRE TENS", "MULTIFLAM", "MTL RING",
    "MTL RING", "HEADTENS", "SHELLRING", "FM CHAOS"
};


int ui_sound_drum_model(const ui_ctx_t *c)
{
    proj_track_t *tr = ui_sound_track_of(c);
    float v;
    int m;

    if (!tr || DRUM_PARAM_MODEL >= PROJ_PARAMS) return 0;
    v = tr->param[DRUM_PARAM_MODEL];
    m = (int)(v + (v < 0.0f ? -0.5f : 0.5f));
    if (m < 0) m = 0;
    if (m >= DRUM_MODEL_COUNT) m = DRUM_MODEL_COUNT - 1;
    return m;
}

/* One drum cell's value, printed through ui_snprintf (the board gate
 * forbids newlib printf) in the mockup's units:
 * Hz / st / ms-s / % / SNAP-LIN-FAT / x / DARK-WHITE-AIR / FELT-WOOD-STICK /
 * TIGHT-FLAM-DLY / ONE-SHOT-GATE-CHOKE / SEED n.  Returns 1 when the id is a
 * drum parameter, 0 to fall through to the generic formatter. */
static int drum_value_text(const ui_ctx_t *c, int pid, float v, char *out,
                           size_t cap)
{
    const drum_param_desc_t *cd = drum_param_desc(pid);

    (void)c;
    if (!cd) return 0;
    switch (cd->fmt) {
    case DRUM_FMT_HZ:
        ui_snprintf(out, cap, "%dHz", (int)(v + 0.5f));
        break;
    case DRUM_FMT_SEMI:
        ui_snprintf(out, cap, "%+dst",
                    (int)(v + (v < 0.0f ? -0.5f : 0.5f)));
        break;
    case DRUM_FMT_MS:
        if (v < 0.1f) ui_snprintf(out, cap, "%dms", (int)(v * 1000.0f + 0.5f));
        else ui_snprintf(out, cap, "%.2Ds", ui_fix(v, 2));
        break;
    case DRUM_FMT_PCT:
        ui_snprintf(out, cap, "%d%%", (int)(v * 100.0f + 0.5f));
        break;
    case DRUM_FMT_MODEL: {
        int m = v < 0.0f ? 0 : (int)(v + 0.5f);

        if (m >= DRUM_MODEL_COUNT) m = DRUM_MODEL_COUNT - 1;
        ui_snprintf(out, cap, "%s", drum_models[m].id_name);
        break;
    }
    case DRUM_FMT_SNAP:
        ui_snprintf(out, cap, "%s",
                    v < 0.38f ? "SNAP" : v > 0.62f ? "FAT" : "LIN");
        break;
    case DRUM_FMT_TIGHT:
        ui_snprintf(out, cap, "%.2Dx", ui_fix(dsp_lut_exp2(4.0f * (v - 0.5f)), 2));
        break;
    case DRUM_FMT_COLOR:
        ui_snprintf(out, cap, "%s",
                    v < 0.35f ? "DARK" : v > 0.65f ? "AIR" : "WHITE");
        break;
    case DRUM_FMT_CLICKTONE:
        ui_snprintf(out, cap, "%s",
                    v < 0.35f ? "FELT" : v > 0.65f ? "STICK" : "WOOD");
        break;
    case DRUM_FMT_FLAM:
        if (v < 0.004f) ui_snprintf(out, cap, "TIGHT");
        else if (v < 0.038f)
            ui_snprintf(out, cap, "FLAM %dms", (int)(v * 1000.0f + 0.5f));
        else
            ui_snprintf(out, cap, "DLY %dms", (int)(v * 1000.0f + 0.5f));
        break;
    case DRUM_FMT_TRIG: {
        int t = (int)(v + 0.5f);

        ui_snprintf(out, cap, "%s",
                    t == DRUM_TRIG_GATE ? "GATE"
                    : t == DRUM_TRIG_CHOKE ? "CHOKE" : "ONE-SHOT");
        break;
    }
    case DRUM_FMT_SEED:
        ui_snprintf(out, cap, "SEED %d", (int)(v + 0.5f));
        break;
    default:
        ui_snprintf(out, cap, "%.2D", ui_fix(v, 2));
        break;
    }
    return 1;
}

/* The complete value string the SOUND page draws.  Nothing here is
 * truncated to a pixel width; the renderer picks a smaller font instead. */
int ui_sound_value_text(const ui_ctx_t *c, int pid, char *out, size_t cap)
{
    proj_track_t *tr = ui_sound_track_of(c);

    if (!out || cap == 0 || !tr || pid < 0) return -1;
    if (ui_sound_drum_engine(ui_sound_engine_type_of(c)) &&
        drum_value_text(c, pid, ui_sound_value(c, pid), out, cap))
        return 0;
    {
        /* The wavetable X-Mod cell prints its meaning, which follows the
         * routing: drive for FREE, sweep for SYNC, ring mix for RING and
         * FM index for X-FM. */
        if (engine_type_name(tr->engine) &&
            strcmp(engine_type_name(tr->engine), "wavetable") == 0 &&
            pid == engine_ui_param_id((int)tr->engine, "xmod")) {
            static const char *const xmod_name[4] = {
                "DRV", "SWP", "RNG", "FM"
            };
            int routing = (int)(ui_sound_value(
                    c, engine_ui_param_id((int)tr->engine, "routing")) +
                    0.5f);
            float v = ui_sound_value(c, pid);

            if (routing < 0) routing = 0;
            if (routing > 3) routing = 3;
            ui_snprintf(out, cap, "%s %d%%", xmod_name[routing],
                        (int)(v * 100.0f + 0.5f));
            return 0;
        }
    }
    {
        param_desc_t d;
        char tmp[40];

        if (ui_sound_desc_for(c, pid, &d) != 0) return -1;
        put_value(c, pid, &d, ui_sound_value(c, pid), tmp, sizeof tmp);
        if (ui_sound_discrete_param(c, pid, &d)) ui_sound_upper_name(tmp, tmp, sizeof tmp);
        bt_compact(out, cap, tmp);
    }
    return 0;
}

/* The label the SOUND page draws.  A name that fits 68 px at BT_8 is
 * kept whole; only names that would overrun get a documented short form.
 * There is no character cut. */
static const struct { const char *name, *short_name; } s_short_labels[] = {
    { "filter_mode",     "FLT MODE" },
    { "resonance",       "RESO"     },
    /* The wavetable ENV page reuses the engine's amp ADSR for GLOBAL AMP, so
     * those four cells draw these names. */
    { "amp_attack",      "AMP ATK"  },
    { "amp_decay",       "AMP DEC"  },
    { "amp_sustain",     "AMP SUS"  },
    { "amp_release",     "AMP REL"  },
    { "comb_pitch",      "COMB PT"  },
    { "comb_decay",      "COMB DC"  },
    { "comb_hicut",      "COMB HI"  },
    { "comb_allpass",    "ALLPASS"  },
    { "comb_polarity",   "COMB POL" },
    { "comb_exciter",    "COMB EXC" },
    { "comb_route",      "COMB RT"  },
    { "algorithm",       "ALGO"     },
    { "lfo_pitch",       "LFO PIT"  },
    { "lfo_filter",      "LFO FLT"  },
    { "lfo_amp",         "LFO AMP"  },
    { "loop_mode",       "LOOP MD"  },
    { "loop_start",      "LOOP ST"  },
    { "loop_xfade",      "LOOP XF"  },
    { "slice_mode",      "SL MODE"  },
    { "rise_cutoff",     "RISE CUT" },
    { "time_scale",      "TIME SCL" },
    { "kick_pitch_decay","PITCH DEC"},
    { "hat_open_decay",  "OPEN DEC" }
};

/* Names that fit but are jargon in the panel. */
static const struct { const char *name, *label; } s_alias_labels[] = {
    { "eco",         "ECO"        },
    /* FM core page: the numbered operator parameters get the panel's
     * RATIO n / LEVEL n / DETUNE n spelling. */
    { "ratio1",      "RATIO 1"    },
    { "ratio2",      "RATIO 2"    },
    { "ratio3",      "RATIO 3"    },
    { "ratio4",      "RATIO 4"    },
    { "level1",      "LEVEL 1"    },
    { "level2",      "LEVEL 2"    },
    { "level3",      "LEVEL 3"    },
    { "level4",      "LEVEL 4"    },
    { "detune1",     "DETUNE 1"   },
    { "detune2",     "DETUNE 2"   },
    { "detune3",     "DETUNE 3"   },
    { "detune4",     "DETUNE 4"   },
    /* WT core page: the short cell labels (rows 1-3). */
    { "o1_table",    "O1 TBL"     },
    { "o1_pos",      "O1 POS"     },
    { "o2_table",    "O2 TBL"     },
    { "o2_pos",      "O2 POS"     },
    { "routing",     "ROUTE"      },
    { "o1_level",    "O1 LVL"     },
    { "o2_level",    "O2 LVL"     },
    { "sub_level",   "SUB"        },
    { "noise_level", "NOISE"      },
    { "unison",      "UNISON"     },
    { "o1_tune",     "O1 TUNE"    },
    { "o2_tune",     "O2 TUNE"    },
    { "noise_color", "N COLOR"    },
    { "xmod",        "X-MOD"      },
    { "vel_amp",     "V AMP"      },
    { "rand",        "RAND"       },
    /* The sample pages' cell labels (design doc sections 2-3). */
    { "sample",      "SAMPLE"     },
    { "slice",       "SLICE"      },
    { "tune",        "TUNE"       },
    { "fine",        "FINE"       },
    { "start",       "START"      },
    { "end",         "END"        },
    { "reverse",     "REV"        },
    { "loop_mode",   "LOOP"       },
    { "slice_sel",   "SLICE"      },
    { "level",       "LVL"        },
    { "loop_start",  "L STR"      },
    { "loop_end",    "L END"      },
    { "loop_xfade",  "XFADE"      },
    { "auto_slice",  "CHOP"       },
    { "vel_start",   "V STR"      },
    { "pan",         "PAN"        },
    { "choke",       "CHOKE"      },
    { "grain_size",  "GRAIN"      },
    { "grain_scan",  "SCAN"       },
    { "grain_spray", "SPRAY"      },
    { "grain_jitter","JITTER"     },
    { "grain_shape", "SHAPE"      }
};

/* The drum boards' cell codes (the mockup's short labels).  HARM and CHAR
 * are model-adaptive and are handled before this table. */
int ui_sound_label_text(const ui_ctx_t *c, int pid, char *out, size_t cap)
{
    proj_track_t *tr = ui_sound_track_of(c);
    param_desc_t d;
    char full[40];

    if (!out || cap == 0 || !tr) return -1;
    if (ui_sound_drum_engine(ui_sound_engine_type_of(c))) {
        const drum_param_desc_t *cd = drum_param_desc(pid);

        if (cd) {
            if (pid == DRUM_PARAM_HARM)
                ui_snprintf(out, cap, "%s", s_drum_harm_label[ui_sound_drum_model(c)]);
            else if (pid == DRUM_PARAM_CHAR)
                ui_snprintf(out, cap, "%s", s_drum_char_label[ui_sound_drum_model(c)]);
            else
                ui_snprintf(out, cap, "%s", cd->code);
            return 0;
        }
    }
    if (ui_sound_desc_for(c, pid, &d) != 0) return -1;
    for (unsigned i = 0; i < sizeof s_alias_labels / sizeof s_alias_labels[0]; i++) {
        if (d.name && strcmp(d.name, s_alias_labels[i].name) == 0) {
            ui_snprintf(out, cap, "%s", s_alias_labels[i].label);
            return 0;
        }
    }
    ui_sound_upper_name(d.name ? d.name : "?", full, sizeof full);
    if (gfx_text_w(UI_FONT_BT_8, full) <= 52) {
        ui_snprintf(out, cap, "%s", full);
        return 0;
    }
    for (unsigned i = 0; i < sizeof s_short_labels / sizeof s_short_labels[0]; i++) {
        if (d.name && strcmp(d.name, s_short_labels[i].name) == 0) {
            ui_snprintf(out, cap, "%s", s_short_labels[i].short_name);
            return 0;
        }
    }
    ui_snprintf(out, cap, "%s", full);
    return 0;
}

/* ------------------------------------------------------------- the board --- */

/* Short engine name for the header and the ENGINE cell. */
static const char *engine_short(const ui_ctx_t *c)
{
    const engine_vtable_t *vt = ui_sound_engine_of(c);
    const char *n = vt ? vt->name : "?";

    if (!n) return "?";
    if (strcmp(n, "wavetable") == 0) return "WT";
    if (strcmp(n, "sample") == 0) return "SMPL";
    if (strcmp(n, "drums2") == 0) return "DRUM";
    return n;
}

/* Fill the 15 board cells from the current bank.  K0 and K5 (the frame's
 * VOL/TEMPO) draw blank on every bank but the FM core page, where they
 * are FM parameters; the freed ENGINE cell draws blank; the cells keep
 * their knob positions. */
void ui_sound_board_slots(const ui_ctx_t *c, ui_knob_slot_t out[15])
{
    proj_track_t *tr = ui_sound_track_of(c);

    ui_knob_slot_init15(out);
    if (!tr) return;
    for (int k = 0; k < 15; k++) {
        int id = ui_sound_cell_param(c, c->page - 1, k);
        char lab[24];
        char val[24];

        const engine_param_info_t *pi;

        if (id == SND_EMPTY || id == SND_BLANK) continue;
        if (id == SND_VOICES) {
            ui_snprintf(lab, sizeof lab, "VOICES");
            ui_snprintf(val, sizeof val, "%s",
                        tr->voice_mode ? "MONO" : "POLY");
            /* Two states: POLY at the bottom, MONO at the top. */
            ui_knob_slot_set_range(&out[k], lab, val,
                                   tr->voice_mode ? 1.0f : 0.0f, 0.0f, 1.0f,
                                   k);
            continue;
        }
        if (id == SND_XY) {
            /* The FM X/Y macro: the carrier/modulator share of the level
             * pool (see the X/Y block above), as a percentage. */
            float x = ui_sound_fm_xy_shown(c);

            ui_snprintf(lab, sizeof lab, "X/Y");
            ui_snprintf(val, sizeof val, "%d%%",
                        (int)(x * 100.0f + 0.5f));
            ui_knob_slot_set_range(&out[k], lab, val, x, 0.0f, 1.0f, k);
            continue;
        }
        if (id == SND_ENV_TGT) {
            int eng = ui_sound_env_engine_of(c);
            int n = ui_sound_env_target_count_of(eng);
            int t = ui_sound_clamp_int(ui_sound_s.env_tgt[c->track], 0, n > 0 ? n - 1 : 0);

            ui_snprintf(lab, sizeof lab, "%s",
                        eng == ENV_SMP ? "TRGT" : "TARGET");
            ui_snprintf(val, sizeof val, "%s", ui_sound_env_target_name_of(eng, t));
            /* A selector: index over count - 1. */
            ui_knob_slot_set_range(&out[k], lab, val, (float)t, 0.0f,
                                   (float)(n > 1 ? n - 1 : 0), k);
            continue;
        }
        if (id <= SND_ENV_A && id >= SND_ENV_R) {
            /* Row 1: the TARGET envelope's ADSR.  A target whose ADSR is
             * the engine's own parameter (FM OPn AMP, WT GLOBAL AMP) uses
             * the normal label and value strings; the rest live in the
             * extension. */
            static const char *const nm[4] = { "ATK", "DEC", "SUS", "REL" };
            static const int fld[4] = {
                ENVX_A, ENVX_D, ENVX_S, ENVX_R
            };
            int tgt = ui_sound_s.env_tgt[c->track];
            int field = fld[SND_ENV_A - id];
            float lo, hi, v;
            int pid = ui_sound_env_amp_param((int)tr->engine, tgt, field);

            if (pid >= 0) {
                if (ui_sound_env_engine_of(c) == ENV_SMP) {
                    /* The sample AMP target is the engine's own ADSR, but
                     * the page keeps the shared row-1 labels and formats. */
                    ui_snprintf(lab, sizeof lab, "%s", nm[field]);
                    ui_sound_env_field_value(field, ui_sound_value(c, pid), val,
                                    sizeof val);
                } else {
                    ui_sound_label_text(c, pid, lab, sizeof lab);
                    ui_sound_value_text(c, pid, val, sizeof val);
                }
                pi = engine_param_info(tr->engine, pid);
                lo = pi ? pi->min : 0.0f;
                hi = pi ? pi->max : 1.0f;
                v = ui_sound_value(c, pid);
            } else {
                ui_sound_env_field_range(ui_sound_env_engine_of(c), field, &lo, &hi);
                v = ui_sound_env_adsr_value(c, tgt, field);
                ui_snprintf(lab, sizeof lab, "%s", nm[field]);
                ui_sound_env_field_value(field, v, val, sizeof val);
            }
            ui_knob_slot_set_range(&out[k], lab, val, v, lo, hi, k);
            continue;
        }
        if (id <= SND_ENV_PRE && id >= SND_ENV_INV) {
            static const char *const nm[5] = {
                "PRE-DLY", "ATK SNAP", "REL SNAP", "STRETCH", "INVERT"
            };
            /* The sample page's row 2 uses short labels; its fifth cell
             * is the HOLD stage. */
            static const char *const smp_nm[5] = {
                "HOLD", "A SNP", "R SNP", "SCALE", "INVRT"
            };
            int eng = ui_sound_env_engine_of(c);
            int tgt = ui_sound_s.env_tgt[c->track];
            int field = ui_sound_env_cell_field(c, id);
            int pid = ui_sound_env_field_param((int)tr->engine, tgt, field);
            float lo, hi, v;

            ui_sound_env_field_range(eng, field, &lo, &hi);
            v = pid >= 0 ? ui_sound_value(c, pid)
                         : ui_sound_env_ext_get(c, tgt, field);
            if (eng == ENV_SMP) {
                ui_snprintf(lab, sizeof lab, "%s", smp_nm[SND_ENV_PRE - id]);
            } else {
                ui_snprintf(lab, sizeof lab, "%s", nm[SND_ENV_PRE - id]);
            }
            if (eng == ENV_SMP && field == ENVX_INVERT)
                ui_snprintf(val, sizeof val, "%s",
                            v >= 0.5f ? "INVERT" : "NORM");
            else if (eng == ENV_SMP &&
                     (field == ENVX_ATK_SNAP || field == ENVX_REL_SNAP))
                ui_snprintf(val, sizeof val, "%s",
                            v < 0.38f ? "SNAP" : (v > 0.62f ? "FAT" : "LIN"));
            else if (eng == ENV_SMP && field == ENVX_STRETCH && pid >= 0)
                /* The engine's scale is a 0..1 knob: 0.5 = 1x. */
                ui_snprintf(val, sizeof val, "%.2Dx", ui_fix(fast_exp2f((v - 0.5f) * 4.0f), 2));
            else
                ui_sound_env_field_value(field, v, val, sizeof val);
            if (pid >= 0) {
                const engine_param_info_t *ep = engine_param_info(tr->engine, pid);

                lo = ep ? ep->min : 0.0f;
                hi = ep ? ep->max : 1.0f;
            }
            ui_knob_slot_set_range(&out[k], lab, val, v, lo, hi, k);
            /* INVERT is an on/off flip (every detent toggles it), not a pot:
             * RANDOMIZE/MUTATE and the pickup must treat it as a switch. */
            if (field == ENVX_INVERT) out[k].kind = UI_CELL_DISCRETE;
            continue;
        }
        if (id == SND_ENV_VEL) {
            int src = ui_sound_clamp_int(k - 10, 0, 3);
            float v = ui_sound_env_vel_get(c, src);

            if (ui_sound_env_engine_of(c) == ENV_WT)
                ui_snprintf(lab, sizeof lab, "%s", ui_sound_wtenv_vel[src]);
            else
                ui_snprintf(lab, sizeof lab, "O%d VEL", src + 1);
            ui_snprintf(val, sizeof val, "%d%%", (int)(v * 100.0f + 0.5f));
            ui_knob_slot_set_range(&out[k], lab, val, v, 0.0f, 1.0f, k);
            continue;
        }
        if (id == SND_RAND) {
            /* The knob position is not a stored value: FM counts the
             * patches generated, the wavetable shows its step S, and the
             * sample engine stores its randomizer step in "rand".  The seeded steps are 0..100, so their arc is the
             * step's own position; the FM count has no declared maximum,
             * so its arc rests at the middle (a pure action, not a pot). */
            int eng = ui_sound_env_engine_of(c);
            int n = (int)ui_sound_s.rand_step[c->track];
            float v = 0.5f;

            ui_snprintf(lab, sizeof lab, "%s", eng == ENV_SMP ? "RAND" : "RANDOM");
            if (eng == ENV_WT) {
                ui_snprintf(val, sizeof val, "S %d", n);
                v = (float)n;
            } else if (eng == ENV_SMP) {
                int rid = engine_ui_param_id((int)tr->engine, "rand");

                n = rid >= 0 ? (int)(ui_sound_value(c, rid) + 0.5f)
                             : (int)ui_sound_s.rand_step[c->track];
                ui_snprintf(val, sizeof val, "SEED %d", n);
                v = (float)n;
            } else {
                ui_snprintf(val, sizeof val, "%d", n);
                ui_knob_slot_set(&out[k], lab, val, 0.5f, k);
                continue;
            }
            ui_knob_slot_set_range(&out[k], lab, val, v, 0.0f, 100.0f, k);
            continue;
        }

        if (ui_sound_label_text(c, id, lab, sizeof lab) != 0) continue;
        if (ui_sound_value_text(c, id, val, sizeof val) != 0) val[0] = 0;
        pi = engine_param_info(tr->engine, id);
        if (pi) {
            float lo = pi->min;
            float hi = pi->max;

            /* The sample selector is a list, not the engine table's 64
             * slots: its declared range is the loaded rack (0..count-1),
             * so the arc steps by index/count and the end of the travel is
             * the last tape. */
            if (id == ui_sound_smp_param(c, "sample")) {
                int rc = rack_count();

                if (rc > 1) hi = (float)(rc - 1);
            }
            ui_knob_slot_set_range(&out[k], lab, val, ui_sound_value(c, id),
                                   lo, hi, k);
        } else {
            ui_knob_slot_clear(&out[k]);
        }
    }

    /* RANDOMIZE/MUTATE metadata (randomize_engine.h): what each cell is and
     * what the page-wide action must never touch.  The drum MODEL is a
     * destructive whole-patch selector; the ENV TARGET picks which envelope
     * the page edits; X/Y is a virtual gesture, not a stored value.  The
     * RAND/RANDOM cell is the engine's own randomizer and is run as an
     * action, never walked. */
    for (int k = 0; k < 15; k++) {
        int id;

        if (!out[k].mapped) continue;
        id = ui_sound_cell_param(c, c->page - 1, k);
        if (id == SND_RAND) {
            out[k].kind = UI_CELL_ACTION;
            continue;
        }
        if (ui_sound_drum_engine((int)tr->engine) && id == DRUM_PARAM_RAND) {
            /* The drum RAND cell is the seed 0..100: one detent is one seed
             * (a new model-locked patch), like any stepped knob.  The page
             * RANDOMIZE never rolls it. */
            out[k].kind = UI_CELL_DISCRETE;
            out[k].flags |= UI_CELL_NO_RAND;
            continue;
        }
        if (id == SND_XY || id == SND_ENV_TGT || id == SND_VOICES)
            out[k].flags |= UI_CELL_NO_RAND;
        if (ui_sound_drum_engine((int)tr->engine) && id == DRUM_PARAM_MODEL)
            out[k].flags |= UI_CELL_NO_RAND;
        if (id >= 0 && ui_sound_knob_discrete(c, k))
            out[k].kind = UI_CELL_DISCRETE;
    }
}

/* The board's knob handler: a knob edits the parameter printed on its cell of
 * the current bank, and the highlight follows it.  Shift keeps the same
 * parameter and takes a 10% step (ui_shift.h); the bank never changes.
 * On the FM core page the frame's K0/K5 are board knobs too (the
 * all-15-knobs layout); everywhere else they stay VOL/TEMPO. */

static float smp_param_val(const ui_ctx_t *c, const char *name, float fallback)
{
    int id = ui_sound_smp_param(c, name);
    return (id >= 0) ? ui_sound_value(c, id) : fallback;
}

static void draw_smp_waveform(ui_dl_t *dl, const ui_theme_t *t,
                              const ui_ctx_t *c, int loop_view)
{
    const int x0 = 6, y0 = 50, x1 = 313, y1 = 102;
    const int wx0 = x0 + 10, ww = 292, cy = 76;
    int sid = (int)(smp_param_val(c, "sample", 0.0f) + 0.5f);
    int n_pool = sample_pool_count();
    const sample_entry_t *e = (n_pool > 0) ? sample_pool_get(sid) : NULL;

    bt_rect_outline(dl, x0, y0, x1, y1, t->grey, UI_ROLE_GREY);

    if (!e || !e->in_use || e->frames == 0u) {
        bt_text_center(dl, (x0 + x1) / 2, cy + 4, UI_FONT_BT_9, t->grey,
                       "NO SAMPLE", 0, UI_ROLE_GREY);
        return;
    }

    gfx_line(dl, x0 + 2, cy, x1 - 2, cy, t->faint, UI_ROLE_FAINT);

    float start_p = smp_param_val(c, "start", 0.0f);
    float end_p = smp_param_val(c, "end", 1.0f);
    int chop = (int)(smp_param_val(c, "auto_slice", 0.0f) + 0.5f);
    int slice = (int)(smp_param_val(c, "slice", 0.0f) + 0.5f);
    uint32_t g_st = 0, g_en = e->frames;
    uint32_t reg_st = 0, reg_en = e->frames;
    int n_slices = 1;

    sample_compute_slice_bounds(e, start_p, end_p, chop, 0, &g_st, &g_en, NULL);
    sample_compute_slice_bounds(e, start_p, end_p, chop, slice,
                                &reg_st, &reg_en, &n_slices);

    if (!loop_view) {
        for (int i = 0; i < 64; i++) {
            uint8_t a = e->overview[i * 2];
            uint8_t b = e->overview[i * 2 + 1];
            uint8_t pk = a > b ? a : b;
            int h = 1 + ((int)pk * 20) / 255;
            int bx = wx0 + (i * ww) / 63;
            uint32_t bf = ((uint32_t)i * e->frames) / 63u;
            uint32_t col = t->faint;
            ui_role_t role = UI_ROLE_FAINT;

            if (bf >= g_st && bf <= g_en) {
                if (slice > 0 && bf >= reg_st && bf <= reg_en) {
                    col = t->red;
                    role = UI_ROLE_NOW;
                } else {
                    col = (slice > 0) ? t->grey : t->ink;
                    role = (slice > 0) ? UI_ROLE_GREY : UI_ROLE_INK;
                }
            }
            gfx_line(dl, bx, cy - h, bx, cy + h, col, role);
        }
        if (chop > 0 || slice > 0) {
            for (int s = 1; s < n_slices; s++) {
                uint32_t s_st = 0, s_en = 0;
                int sx;

                sample_compute_slice_bounds(e, start_p, end_p, chop, s + 1,
                                            &s_st, &s_en, NULL);
                sx = wx0 + (int)((s_st * (uint32_t)ww) / e->frames);
                gfx_line(dl, sx, y0 + 5, sx, y1 - 5, t->grey, UI_ROLE_GREY);
            }
        }
        {
            int x_st = wx0 + (int)((g_st * (uint32_t)ww) / e->frames);
            int x_en = wx0 + (int)((g_en * (uint32_t)ww) / e->frames);

            gfx_line(dl, x_st, y0 + 2, x_st, y1 - 2, t->ink, UI_ROLE_INK);
            gfx_line(dl, x_st, y0 + 2, x_st + 4, y0 + 2, t->ink, UI_ROLE_INK);
            gfx_line(dl, x_en, y0 + 2, x_en, y1 - 2, t->ink, UI_ROLE_INK);
            gfx_line(dl, x_en - 4, y0 + 2, x_en, y0 + 2, t->ink, UI_ROLE_INK);
        }
    } else {
        uint32_t reg_span = (reg_en > reg_st) ? (reg_en - reg_st) : 1u;
        int loop_mode = (int)(smp_param_val(c, "loop_mode", 0.0f) + 0.5f);
        float ls_p = smp_param_val(c, "loop_start", 0.20f);
        float le_p = smp_param_val(c, "loop_end", 0.78f);
        float xf_p = smp_param_val(c, "loop_xfade", 0.22f);
        float gs_p = smp_param_val(c, "grain_size", 0.0f);
        uint32_t ls_f = reg_st + (uint32_t)(ls_p * (float)reg_span);
        uint32_t le_f = reg_st + (uint32_t)(le_p * (float)reg_span);
        uint32_t xf_f = 0;

        if (le_f <= ls_f + 16u) le_f = reg_en;
        if (loop_mode > 0) {
            uint32_t llen = le_f - ls_f;

            xf_f = (uint32_t)(xf_p * 0.25f * (float)llen);
            if (xf_f > 1024u) xf_f = 1024u;
        }
        for (int i = 0; i < 64; i++) {
            uint32_t bf = reg_st + ((uint32_t)i * reg_span) / 63u;
            int oc = (int)((bf * SAMPLE_OVERVIEW_COLS) / e->frames);
            uint8_t pk;
            int h, bx;
            uint32_t col = t->ink;
            ui_role_t role = UI_ROLE_INK;

            if (oc < 0) oc = 0;
            if (oc >= SAMPLE_OVERVIEW_COLS) oc = SAMPLE_OVERVIEW_COLS - 1;
            pk = e->overview[oc];
            h = 1 + ((int)pk * 20) / 255;
            bx = wx0 + (i * ww) / 63;

            if (loop_mode > 0) {
                if (bf < ls_f || bf > le_f) {
                    col = t->grey;
                    role = UI_ROLE_GREY;
                } else if (xf_f > 0u && bf + xf_f >= le_f) {
                    col = t->red;
                    role = UI_ROLE_NOW;
                }
            }
            gfx_line(dl, bx, cy - h, bx, cy + h, col, role);
        }
        if (loop_mode > 0) {
            int x_ls = wx0 + (int)(((ls_f - reg_st) * (uint32_t)ww) / reg_span);
            int x_le = wx0 + (int)(((le_f - reg_st) * (uint32_t)ww) / reg_span);

            gfx_line(dl, x_ls, y0 + 2, x_ls, y1 - 2, t->ink, UI_ROLE_INK);
            gfx_line(dl, x_ls, y0 + 2, x_ls + 4, y0 + 2, t->ink, UI_ROLE_INK);
            gfx_line(dl, x_le, y0 + 2, x_le, y1 - 2, t->ink, UI_ROLE_INK);
            gfx_line(dl, x_le - 4, y0 + 2, x_le, y0 + 2, t->ink, UI_ROLE_INK);
        }
        if (gs_p >= 0.01f) {
            float g_ms = 15.0f + gs_p * 235.0f;
            float sr = e->sample_rate > 0.0f ? e->sample_rate : 44100.0f;
            float reg_ms = ((float)reg_span / sr) * 1000.0f;
            int gw = (reg_ms > 0.0f) ? (int)((g_ms / reg_ms) * (float)ww) : ww;

            if (gw < 6) gw = 6;
            if (gw > ww) gw = ww;
            gfx_line(dl, wx0, y0 + 3, wx0 + gw, y0 + 3, t->red, UI_ROLE_NOW);
            gfx_line(dl, wx0, y0 + 4, wx0 + gw, y0 + 4, t->red, UI_ROLE_NOW);
        }
    }
}

static void sg_board(ui_dl_t *dl, const ui_theme_t *t, const ui_ctx_t *c)
{
    ui_knob_slot_t slots[15];
    char ctx[40];
    char hero_ctx[24];
    int hl = c->hl;
    int bank = c->page - 1;
    int smp_play = ui_sound_smp_play_bank(c, bank);
    int smp_loop = ui_sound_smp_loop_bank(c, bank);

    ui_sound_board_slots(c, slots);
    ui_snprintf(ctx, sizeof ctx, "T%02d \xc2\xb7 %s", c->track + 1,
                engine_short(c));
    bt_header(dl, t, "SOUND", ctx, c->playing != 0, false);
    /* The fixed page plans are counted by the frame's header (x/3 or x/4),
     * so their sub-header names the page.  The generic engines keep the bank
     * position they always had ("2/4 AMP"). */
    if (ui_sound_engine_type_of(c) == ui_sound_fm_id() ||
        ui_sound_engine_type_of(c) == ui_sound_wt_id() ||
        ui_sound_engine_type_of(c) == ui_sound_smp_id() ||
        ui_sound_drum_engine(ui_sound_engine_type_of(c)))
        ui_snprintf(hero_ctx, sizeof hero_ctx, "%s",
                    ui_sound_bank_name(c, bank));
    else
        ui_snprintf(hero_ctx, sizeof hero_ctx, "%d/%d %s", c->page,
                    ui_sound_page_count(c) - 1,
                    ui_sound_bank_name(c, bank));
    if (smp_play || smp_loop) {
        ui_mode_knob_board_band(dl, t, slots, hl, hero_ctx, NULL, 1, 2);
        draw_smp_waveform(dl, t, c, smp_loop);
    } else {
        ui_mode_knob_board(dl, t, slots, hl, hero_ctx, NULL);
    }
    bt_keys(dl, t, true, false, "PREV", "PLAY", "NEXT", false, false, false,
            false);
}

/* The START page: the SOUND screen's engine selector.  A sliding list on
 * the left: the current engine large and fully opaque at the front, the
 * nearest neighbours smaller and faded (grey, then faint), engines farther
 * away not drawn at all.  Turning the encoder slides the list; the picker
 * wraps.  The START page is where the engine is chosen now that the board
 * has no ENGINE cell (ui_sound_cell_param_raw answers SND_ENGINE on this page). */
static void sg_start(ui_dl_t *dl, const ui_theme_t *t, const ui_ctx_t *c)
{
    proj_track_t *tr = ui_sound_track_of(c);
    char ctx[40];
    char hero[24];
    int unassigned = (c->track >= 0 && c->track < PROJ_TRACKS &&
                      !ui_sound_s.engine_chosen[c->track]);
    int cur = unassigned ? (int)ui_sound_s.engine_sel_idx[c->track]
                         : (tr ? composer_picker_engine_index(tr->engine) : 0);
    int n = composer_picker_engine_count();
    /* One engine per distance from the selection: font, y, colour, role.
     * Distance 0 is the front item, its ink box centred in the content
     * area between header and footer (y 32..208, centre 120); the
     * neighbours sit symmetrically above and below it. */
    static const struct {
        int dy;                     /* picker offset from the current one */
        int font;
        int y;
    } row[5] = {
        { -2, UI_FONT_BT_9,  33 },
        { -1, UI_FONT_BT_22, 50 },
        {  0, UI_FONT_BT_72, 84 },
        {  1, UI_FONT_BT_22, 168 },
        {  2, UI_FONT_BT_9,  198 },
    };
    int i;

    if (n < 1) n = 1;
    if (cur < 0) cur = 0;
    if (cur >= n) cur = n - 1;
    if (unassigned)
        ui_snprintf(ctx, sizeof ctx, "T%02d \xc2\xb7 PUSH TO SELECT", c->track + 1);
    else
        ui_snprintf(ctx, sizeof ctx, "T%02d", c->track + 1);
    bt_header(dl, t, "SOUND", ctx, c->playing != 0, false);

    for (i = 0; i < 5; i++) {
        int idx = (cur + row[i].dy) % n;
        uint32_t col;
        ui_role_t role;
        int f = row[i].font;

        if (idx < 0) idx += n;
        ui_sound_upper_name(composer_engine_display_name(composer_picker_engine_at(idx)),
                   hero, sizeof hero);
        if (row[i].dy == 0) {
            col = t->ink;
            role = UI_ROLE_INK;
            /* The front name stays large: step the font down only until
             * the whole name fits. */
            if (gfx_text_w(f, hero) > 280) f = UI_FONT_BT_40;
            if (gfx_text_w(f, hero) > 280) f = UI_FONT_BT_22;
        } else if (row[i].dy == -1 || row[i].dy == 1) {
            col = t->grey;
            role = UI_ROLE_GREY;
            if (gfx_text_w(f, hero) > 280) f = UI_FONT_BT_11;
        } else {
            col = t->faint;
            role = UI_ROLE_FAINT;
        }
        gfx_text(dl, 10, row[i].y, f, col, hero, role);
    }

    bt_keys(dl, t, true, false, "PREV", "PLAY", "NEXT", false, false, false,
            false);
}

static void sg_presets(ui_dl_t *dl, const ui_theme_t *t, const ui_ctx_t *c)
{
    int type = ui_sound_engine_type_of(c);
    int bank = preset_lib_bank_for_engine(type);
    int n = ui_sound_preset_carousel_count(bank);
    int cur = ui_sound_s.preset_sel_idx[c->track];
    char ctx[40];
    char hero[32];
    char badge[32];
    static const struct {
        int dy;
        int font;
        int y;
    } row[5] = {
        { -2, UI_FONT_BT_9,  33 },
        { -1, UI_FONT_BT_22, 50 },
        {  0, UI_FONT_BT_40, 88 },
        {  1, UI_FONT_BT_22, 168 },
        {  2, UI_FONT_BT_9,  198 },
    };
    int i;

    if (n < 1) n = 1;
    if (cur < 0) cur = 0;
    if (cur >= n) cur = n - 1;
    ui_snprintf(ctx, sizeof ctx, "T%02d \xc2\xb7 %s", c->track + 1,
                engine_short(c));
    bt_header(dl, t, "SOUND", ctx, c->playing != 0, false);

    for (i = 0; i < 5; i++) {
        int idx = (cur + row[i].dy) % n;
        int slot;
        const preset_record_t *rec;
        uint32_t col;
        ui_role_t role;
        int f = row[i].font;

        if (idx < 0) idx += n;
        slot = ui_sound_preset_carousel_slot(bank, idx);
        if (slot < 0) {
            ui_snprintf(hero, sizeof hero, "INIT");
        } else {
            rec = preset_lib_get(bank, slot);
            if (rec && rec->used && rec->name[0])
                ui_sound_upper_name(rec->name, hero, sizeof hero);
            else if (slot < PRESET_LIB_FACTORY)
                ui_snprintf(hero, sizeof hero, "FAC %02d", slot + 1);
            else
                ui_snprintf(hero, sizeof hero, "USR %02d",
                            slot - PRESET_LIB_FACTORY + 1);
        }
        if (row[i].dy == 0) {
            int used_item = (slot < 0) ||
                            (preset_lib_slot_used(bank, slot) != 0);

            col = used_item ? t->ink : t->grey;
            role = used_item ? UI_ROLE_INK : UI_ROLE_GREY;
            if (gfx_text_w(f, hero) > 280) f = UI_FONT_BT_22;
            if (gfx_text_w(f, hero) > 280) f = UI_FONT_BT_11;

            if (slot < 0)
                ui_snprintf(badge, sizeof badge, "PRESETS \xc2\xb7 INIT");
            else if (slot < PRESET_LIB_FACTORY)
                ui_snprintf(badge, sizeof badge, "PRESETS \xc2\xb7 FAC %02d",
                            slot + 1);
            else
                ui_snprintf(badge, sizeof badge, "PRESETS \xc2\xb7 USR %02d%s",
                            slot - PRESET_LIB_FACTORY + 1,
                            used_item ? "" : " EMPTY");
            if (ui_sound_s.preset_active_idx[c->track] == idx &&
                ui_sound_s.preset_chosen[c->track])
                gfx_text(dl, UI_MODE_X, 72, UI_FONT_BT_8, t->red, badge, UI_ROLE_NOW);
            else
                gfx_text(dl, UI_MODE_X, 72, UI_FONT_BT_8, t->grey, badge, UI_ROLE_GREY);
            if (ui_sound_s.msg[0])
                gfx_text(dl, UI_MODE_X, 140, UI_FONT_BT_9, t->red, ui_sound_s.msg,
                         UI_ROLE_NOW);
            else if (!ui_sound_s.preset_chosen[c->track])
                gfx_text(dl, UI_MODE_X, 140, UI_FONT_BT_8, t->grey,
                         "PUSH TO LOAD", UI_ROLE_GREY);
        } else if (row[i].dy == -1 || row[i].dy == 1) {
            col = t->grey;
            role = UI_ROLE_GREY;
            if (gfx_text_w(f, hero) > 280) f = UI_FONT_BT_11;
        } else {
            col = t->faint;
            role = UI_ROLE_FAINT;
        }
        gfx_text(dl, UI_MODE_X, row[i].y, f, col, hero, role);
    }

    bt_keys(dl, t, true, false, "PREV", "PLAY", "NEXT", false, false, false,
            false);
}

void ui_sound_draw(ui_ctx_t *c)
{
    const ui_theme_t *t = ui_mode_theme(c);
    proj_track_t *tr = ui_sound_track_of(c);

    if (!c || !c->dl || !tr) return;

    if (ui_sound_s.preset_open) {
        sg_preset_browser(c->dl, t, c);
        return;
    }

    /* Rule E: the choice list is a modal view. */
    if (ui_sound_s.choice_open) {
        char hero[32];
        char nm[24];
        char ctx[48];
        char lab[4][24];
        const char *items[4] = { NULL, NULL, NULL, NULL };
        int n = ui_sound_choice_count(c, ui_sound_s.choice_item);
        int cur = ui_sound_clamp_int(ui_sound_s.choice_pending, 0, n > 0 ? n - 1 : 0);
        int pid = ui_sound_cell_param_raw(c, ui_sound_s.choice_item);
        int rows = n < 4 ? n : 4;
        int start;

        ui_sound_choice_label(c, ui_sound_s.choice_item, cur, hero, sizeof hero);
        hero_sanitise(hero);
        if (pid == SND_VOICES) {
            ui_snprintf(nm, sizeof nm, "VOICES");
        } else if (pid == SND_ENGINE) {
            ui_snprintf(nm, sizeof nm, "ENGINE");
        } else {
            param_desc_t d;

            if (ui_sound_desc_for(c, pid, &d) == 0)
                ui_sound_upper_name(d.name ? d.name : "?", nm, sizeof nm);
            else
                ui_snprintf(nm, sizeof nm, "?");
        }
        ui_snprintf(ctx, sizeof ctx, "CHOOSE \xc2\xb7 %d/%d", cur + 1, n);
        ui_mode_hero(c->dl, t, hero, NULL, nm, ctx);
        /* The 4-row window always contains the selected option.  The
         * old prev/next neighbours left the pick out of its own list. */
        start = cur - 1;
        if (start > n - rows) start = n - rows;
        if (start < 0) start = 0;
        for (int k = 0; k < rows; k++) {
            ui_sound_choice_label(c, ui_sound_s.choice_item, start + k, lab[k], sizeof lab[k]);
            items[k] = lab[k];
        }
        ui_mode_choice_window(c->dl, t, items, rows, cur - start);
        return;
    }

    /* The START page: the engine selector, no knob board. */
    if (c->page == 0) {
        sg_start(c->dl, t, c);
        return;
    }

    if (ui_sound_is_preset_page(c)) {
        sg_presets(c->dl, t, c);
        return;
    }

    if (ui_sound_engine_type_of(c) == ui_sound_smp_id()) {
        /* The sample engine's window: page 2 is the TAPE RACK, pages 3
         * and 4 are the PLAY & CHOP and SHAPE & ENV boards built above
         * (board_build_smp_play/shape).  All three are frame pages 1-3. */
        if (c->page == 1) {
            ui_sample_rack_draw(c);
            return;
        }
        ui_sample_rack_leave(c);
    }

    sg_board(c->dl, t, c);
}


void ui_sound_leds(ui_ctx_t *c, uint8_t led[8][16])
{
    proj_track_t *tr = ui_sound_track_of(c);
    seq_scale_t scale;

    if (!led) return;
    memset(led, 0, 8 * 16);
    if (!tr) return;

    for (int col = 0; col < UI_SOUND_SLOTS; col++) {
        int used = ui_sound_bank[c->track][col].used != 0;
        int cur = (ui_sound_s.slot[c->track] == col);
        int blink = cur || (ui_sound_s.store_slot == col);

        if (!used) continue;
        led[0][col] = ui_led_make(c->track, 1, blink);
        led[1][col] = led[0][col];
    }

    /* One engine per track: a drum track is one drum model, so its pads are
     * the same playable scale keyboard as every other engine's.  The old
     * 16-lane kit grid here contradicted the pad_note() mapping.  While a
     * synth track is gated (no preset or INIT chosen yet), keep the keyboard
     * pads off so the gate is clear. */
    if (preset_lib_bank_for_engine(ui_sound_engine_type_of(c)) >= 0 &&
        !ui_sound_preset_chosen(c->track))
        return;
    seq_scale_init(&scale, c->p->scale_root, c->p->scale_type);
    for (int row = 2; row < 8; row++) {
        for (int col = 0; col < 16; col++) {
            int cls = composer_scale_pad_class(&scale, 3, col, row);

            if (cls == 0) continue;
            led[row][col] = ui_led_make(c->track, cls == 2, 0);
            if (ui_sound_s.held_note[row][col])
                led[row][col] = ui_led_make(c->track, 1, 1);
        }
    }
}
