/* FX section glue, track/project FX persistence callbacks and UI sinks.
 */
#include "composer_internal.h"

#ifdef COMPOSER_UNDO_TRACK_EXTRA_MAX
_Static_assert(sizeof(u3_trkfx_blob_t) <= COMPOSER_UNDO_TRACK_EXTRA_MAX,
               "track FX undo blob fits the undo snapshot");
#endif

/* Master-FX snapshot accessors for the undo core (mapping.c has no FX
 * link dependency). */
int u3_fx_get(float *out, int cap)
{
    const float *v = fx_global_values();
    int n = fx_global_value_count();

    if (!v || n <= 0 || n > cap) return 0;
    memcpy(out, v, sizeof(float) * (size_t)n);
    return n;
}

int u3_fx_set(const float *v, int n, float bpm)
{
    return fx_global_control_set_values(v, n, bpm);
}


UI_SIZE size_t proj_midi_get_cb(void *user, void *buf, size_t cap)
{
    (void)user;
    if (!buf || cap < sizeof(midi_io_settings_t)) return 0;
    memcpy(buf, midi_io_settings(), sizeof(midi_io_settings_t));
    return sizeof(midi_io_settings_t);
}

UI_SIZE int proj_midi_set_cb(void *user, const void *buf, size_t len)
{
    (void)user;
    if (!buf || len != sizeof(midi_io_settings_t)) return -1;
    *midi_io_settings() = *(const midi_io_settings_t *)buf;
    return 0;
}

void u3_trkfx_get(int track, void *out, size_t cap)
{
    float *dst = (float *)out;

    if (!dst || cap < sizeof(u3_trkfx_blob_t)) return;
    for (int a = 0; a < FX_PARAM_TRK_COUNT; a++)
        dst[a] = fx_track_control_get(track, a);
}

void u3_trkfx_set(int track, const void *in, size_t size)
{
    const u3_trkfx_blob_t *b = (const u3_trkfx_blob_t *)in;

    if (!b || size < sizeof *b || track < 0 || track >= FX_MAX_TRACKS) return;
    /* Preserve earlier tracks staged in a multi-track undo group: only seed
     * from live values when no track-FX batch is already pending. */
    {
        int base = track * FX_PARAM_TRK_COUNT;

        if (!g_trk_fx_project_valid) {
            const float *live = fx_track_values();

            if (live)
                memcpy(&g_trk_fx_project_values[0], live,
                       sizeof g_trk_fx_project_values);
        }
        memcpy(&g_trk_fx_project_values[base], b->v, sizeof b->v);
    }
    g_trk_fx_project_valid = 1;
    g_trk_fx_cmd_sent = 0;
}

/* The P2FX chunk stores the audio-owned master FX value array. */
UI_SIZE size_t proj_fx_get_cb(void *user, void *buf, size_t cap)
{
    (void)user;
    if (!buf || cap < sizeof g_fx_project_values) return 0;
    memcpy(buf, fx_global_values(), sizeof g_fx_project_values);
    return sizeof g_fx_project_values;
}

/* Declared below (synced from loaded P2FX DEL_SYNC when > 0). */
static int s_del_div;

UI_SIZE int proj_fx_set_cb(void *user, const void *buf, size_t len)
{
    int sync;

    (void)user;
    if (!buf || len != sizeof g_fx_project_values) return -1;
    memcpy(g_fx_project_values, buf, len);
    sync = (int)(g_fx_project_values[FX_PARAM_GLOB_DEL_SYNC] + 0.5f);
    if (sync > 0 && sync < FX_DELAY_SYNC_COUNT) s_del_div = sync;
    g_fx_project_valid = 1;
    g_fx_reload_pending = 1;
    g_fx_cmd_sent = 0;
    return 0;
}

/* P2TX stores the 16 x FX_PARAM_TRK_COUNT insert/duck values. */
UI_SIZE size_t proj_trkfx_get_cb(void *user, void *buf, size_t cap)
{
    (void)user;
    if (!buf || cap < sizeof g_trk_fx_project_values) return 0;
    memcpy(buf, fx_track_values(), sizeof g_trk_fx_project_values);
    return sizeof g_trk_fx_project_values;
}

UI_SIZE int proj_trkfx_set_cb(void *user, const void *buf, size_t len)
{
    (void)user;
    if (!buf || len != sizeof g_trk_fx_project_values) return -1;
    memcpy(g_trk_fx_project_values, buf, len);
    g_trk_fx_project_valid = 1;
    g_trk_fx_cmd_sent = 0;
    return 0;
}

UI_SIZE size_t proj_ui_get_cb(void *user, void *buf, size_t cap)
{
    (void)user;
    return ui_settings_pack(buf, cap);
}

UI_SIZE int proj_ui_set_cb(void *user, const void *buf, size_t len)
{
    (void)user;
    return ui_settings_unpack(buf, len);
}

/* ---------------------------------------------------------- FX section --- */

/* The FX section UI (ui_fxpage.c) speaks ui_fx_cmd_t.  This is the thin
 * adapter it needs: board/slot -> the existing DSP command space.
 * When the DSP parameter API lands, replace the mapping below with its parameter
 * table; the UI and its tests do not change. */
UI_SIZE static void u11_fx_push(int track, int addr, float value)
{
    cmd_t c;

    memset(&c, 0, sizeof c);
    c.type = CMD_PARAM_SET;
    c.domain = CMD_DOMAIN_FX;
    c.scope = (uint8_t)((track < 0) ? CMD_SCOPE_GLOBAL : track);
    c.a = (uint16_t)addr;
    c.value = value;
    if (seq_cmd_push_raw(&c) != 0) g_drops++;
}

UI_SIZE static int u11_fx_old_type(int board)
{
    switch (board) {
    case UI_FX_BOARD_SLAP:       return FX_INS_SLAP;
    case UI_FX_BOARD_RESONATOR:  return FX_INS_RESO;
    case UI_FX_BOARD_CHORUS:     return FX_INS_CHORUS;
    case UI_FX_BOARD_LIQUID:     return FX_INS_LIQUID;
    case UI_FX_BOARD_SHATTER:    return FX_INS_SHATTER;
    case UI_FX_BOARD_WAVEFOLDER: return FX_INS_WAVEFOLD;
    case UI_FX_BOARD_BITCRUSH:   return FX_INS_BITCRUSH;
    case UI_FX_BOARD_OVERDRIVE:  return FX_INS_OVERDRIVE;
    case UI_FX_BOARD_PHASER:     return FX_INS_PHASER;
    case UI_FX_BOARD_RINGMOD:    return FX_INS_RINGMOD;
    case UI_FX_BOARD_FREQSHIFT:  return FX_INS_FREQSHIFT;
    case UI_FX_BOARD_FORMANT:    return FX_INS_FORMANT;
    case UI_FX_BOARD_MELT:       return FX_INS_MELT;
    case UI_FX_BOARD_DROPOUT:    return FX_INS_DROPOUT;
    case UI_FX_BOARD_RECTIFIER:  return FX_INS_RECTIFIER;
    default:                     return FX_INS_OFF;
    }
}

UI_SIZE static int u11_fx_new_type(int old)
{
    switch (old) {
    case FX_INS_OVERDRIVE:  return UI_FX_BOARD_OVERDRIVE;
    case FX_INS_WAVEFOLD:   return UI_FX_BOARD_WAVEFOLDER;
    case FX_INS_BITCRUSH:   return UI_FX_BOARD_BITCRUSH;
    case FX_INS_RESO:       return UI_FX_BOARD_RESONATOR;
    case FX_INS_SLAP:       return UI_FX_BOARD_SLAP;
    case FX_INS_CHORUS:     return UI_FX_BOARD_CHORUS;
    case FX_INS_LIQUID:     return UI_FX_BOARD_LIQUID;
    case FX_INS_SHATTER:    return UI_FX_BOARD_SHATTER;
    case FX_INS_PHASER:     return UI_FX_BOARD_PHASER;
    case FX_INS_RINGMOD:    return UI_FX_BOARD_RINGMOD;
    case FX_INS_FREQSHIFT:  return UI_FX_BOARD_FREQSHIFT;
    case FX_INS_FORMANT:    return UI_FX_BOARD_FORMANT;
    case FX_INS_MELT:       return UI_FX_BOARD_MELT;
    case FX_INS_DROPOUT:    return UI_FX_BOARD_DROPOUT;
    case FX_INS_RECTIFIER:  return UI_FX_BOARD_RECTIFIER;
    default:                return UI_FX_BOARD_NONE;
    }
}

/* Insert parameter index: SLAP/RESONATOR/LIQUID/SHATTER keep their custom
 * sparse slot order; the 11 redesigned inserts map 1:1 by slot index. */
/* The FX board's slot -> the insert DSP's parameter index (the prepare
 * functions in fx/inserts/ins_*.c, "FX section board slots").  -1: the
 * board shows a knob the DSP does not implement. */
UI_SIZE static int u11_fx_ins_index(int board, int slot)
{
    switch (board) {
    case UI_FX_BOARD_SLAP:            /* DSP: 0 TIME ms, 1 FDBK, 2 MIX, 3 TONE Hz,
                                       * 4 LOW CUT, 5 HIGH CUT, 6 SAT */
        if (slot >= 0 && slot <= 1) return slot;
        if (slot == 4) return 2;      /* DRY/WET (column 5 on every board) */
        if (slot == 2) return 3;      /* TONE % -> Hz (u11_fx_ins_value) */
        if (slot == 3) return 4;      /* LOW CUT Hz */
        if (slot == 5) return 5;      /* HIGH CUT Hz */
        if (slot == 6) return 6;      /* SAT % */
        break;
    case UI_FX_BOARD_RESONATOR:       /* DSP: 0 Hz, 1 DECAY, 2 MIX, 3 DAMP, 4 FREEZE */
        if (slot == 0 || slot == 1) return 0;     /* PITCH + FINE -> Hz */
        if (slot == 2) return 1;
        if (slot == 4) return 2;
        if (slot == 3) return 3;
        if (slot == 7) return 4;
        if (slot == 5) return 5;      /* CHORD */
        if (slot == 6) return 6;      /* BRIGHT */
        break;
    case UI_FX_BOARD_LIQUID:          /* DSP: 0 DENSITY, 2 MIX, 3 ROOT, 4 LOCK, 6 SPRAY */
        if (slot == 5) return 0;
        if (slot == 4) return 2;
        if (slot == 0) return 3;      /* used to go to 1 (the grain rate) */
        if (slot == 3) return 4;
        if (slot == 8) return 6;
        if (slot == 1) return 7;      /* SCALE */
        if (slot == 2) return 8;      /* CHORD */
        if (slot == 6) return 9;      /* GRAIN SZ */
        if (slot == 7) return 1;      /* RES CLD (births per second) */
        if (slot == 9) return 10;     /* DAMPING (WIDTH left the board: mono bus) */
        if (slot == 10) return 11;    /* FREEZE */
        break;
    case UI_FX_BOARD_SHATTER:         /* DSP: 0 IMPACT, 1 DECAY, 2 MIX, 3 ROOT,
                                       * 5 SHARDS 1..8, 6 SCATTER, 7 BRIGHT, 8 FREEZE */
        if (slot == 5) return 0;
        if (slot == 8) return 1;
        if (slot == 4) return 2;
        if (slot == 3) return 3;
        if (slot == 6) return 5;
        if (slot == 7) return 6;
        if (slot == 9) return 7;
        if (slot == 10) return 8;
        if (slot == 0) return 9;      /* MATERIAL */
        if (slot == 1) return 10;     /* PRESET */
        if (slot == 2) return 11;     /* SCALE */
        break;
    case UI_FX_BOARD_CHORUS:
    case UI_FX_BOARD_WAVEFOLDER:
    case UI_FX_BOARD_BITCRUSH:
    case UI_FX_BOARD_OVERDRIVE:
    case UI_FX_BOARD_PHASER:
    case UI_FX_BOARD_RINGMOD:
    case UI_FX_BOARD_FREQSHIFT:
    case UI_FX_BOARD_FORMANT:
    case UI_FX_BOARD_MELT:
    case UI_FX_BOARD_DROPOUT:
    case UI_FX_BOARD_RECTIFIER:
        if (ui_fxpage_slot_populated(board, slot)) return slot;
        break;
    default:
        break;
    }
    return -1;
}

UI_SIZE static void u11_fx_set_global(int addr, float value)
{
    u11_fx_push(-1, addr, value);
}

UI_SIZE static void u11_fx_set_reverb(int slot, float v)
{
    switch (slot) {
    case 0: u11_fx_set_global(FX_PARAM_GLOB_REV_PREDELAY, v); break;
    case 1: u11_fx_set_global(FX_PARAM_GLOB_REV_SIZE, 50.0f + v); break;
    case 2: u11_fx_set_global(FX_PARAM_GLOB_REV_DECAY, 0.1f + v * 0.199f); break;
    case 3: u11_fx_set_global(FX_PARAM_GLOB_REV_DAMP,
                              18000.0f - v * 175.0f); break;
    case 4: u11_fx_set_global(FX_PARAM_GLOB_REV_MIX, v); break;
    case 5: u11_fx_set_global(FX_PARAM_GLOB_REV_MOD_RATE, v); break;
    case 6: u11_fx_set_global(FX_PARAM_GLOB_REV_MOD_DEPTH, v); break;
    case 7: u11_fx_set_global(FX_PARAM_GLOB_REV_LOWCUT, v); break;
    case 8: u11_fx_set_global(FX_PARAM_GLOB_REV_WIDTH, v); break;
    case 9: u11_fx_set_global(FX_PARAM_GLOB_REV_DUCK_ON, v >= 0.5f ? 1.0f : 0.0f); break;
    case 10: u11_fx_set_global(FX_PARAM_GLOB_REV_DUCK_TRACK, v - 1.0f); break;
    case 11: u11_fx_set_global(FX_PARAM_GLOB_REV_DUCK_DEPTH, v); break;
    case 12: u11_fx_set_global(FX_PARAM_GLOB_REV_DUCK_REL, v); break;
    default: break;
    }
}

/* UI DELAY TIME division index 0..7 ("1/32","1/16T","1/16","1/8T","1/8",
 * "1/4T","1/4","1/2") -> fx_delay_sync_t enum (which includes dotted steps). */
static const uint8_t k_del_sync_map[8] = {
    FX_DELAY_SYNC_1_32,  FX_DELAY_SYNC_1_16T, FX_DELAY_SYNC_1_16,
    FX_DELAY_SYNC_1_8T,  FX_DELAY_SYNC_1_8,   FX_DELAY_SYNC_1_4T,
    FX_DELAY_SYNC_1_4,   FX_DELAY_SYNC_1_2
};

/* The tempo division the delay had before TIME MODE went to MS (and the one
 * set in TEMPO mode).  Switching back restores it (BUG_HUNT 31). */
static int s_del_div = FX_DELAY_SYNC_1_8D;

UI_SIZE static int u11_del_sync_to_ui_div(int sync)
{
    int best = 0;
    int best_d = 99;

    for (int i = 0; i < 8; i++) {
        int d = sync - (int)k_del_sync_map[i];

        if (d < 0) d = -d;
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

UI_SIZE static void u11_fx_set_delay(int slot, float v)
{
    switch (slot) {
    case 0: {
        int mode = (int)(fx_global_values()[FX_PARAM_GLOB_DEL_SYNC] + 0.5f);
        int div = (int)(v * 8.0f / 100.0f);

        if (div < 0) div = 0;
        if (div > 7) div = 7;
        if (mode > 0) {
            s_del_div = (int)k_del_sync_map[div];
            u11_fx_set_global(FX_PARAM_GLOB_DEL_SYNC, (float)s_del_div);
        }
        else
            u11_fx_set_global(FX_PARAM_GLOB_DEL_TIME, 20.0f + v * 9.8f);
        break;
    }
    case 1: {
        int div = (int)(fx_global_values()[FX_PARAM_GLOB_DEL_SYNC] + 0.5f);

        if (div > 0) s_del_div = div;
        if (v >= 0.5f)
            u11_fx_set_global(FX_PARAM_GLOB_DEL_SYNC, (float)s_del_div);
        else
            u11_fx_set_global(FX_PARAM_GLOB_DEL_SYNC, 0.0f);
        break;
    }
    case 2: u11_fx_set_global(FX_PARAM_GLOB_DEL_FEEDBACK, v); break;
    case 3: u11_fx_set_global(FX_PARAM_GLOB_DEL_PINGPONG, v >= 0.5f ? 1.0f : 0.0f);
            break;
    case 4: u11_fx_set_global(FX_PARAM_GLOB_DEL_MIX, v); break;
    case 5: u11_fx_set_global(FX_PARAM_GLOB_DEL_HPF, v); break;
    case 6: u11_fx_set_global(FX_PARAM_GLOB_DEL_LPF, v); break;
    case 7: u11_fx_set_global(FX_PARAM_GLOB_DEL_WOW, v); break;
    case 8: u11_fx_set_global(FX_PARAM_GLOB_DEL_SAT, v); break;
    default: break;
    }
}

UI_SIZE static void u11_fx_set_ducker(int track, int slot, float v)
{
    /* The 15-knob DUCKER board, slot by slot (ui_fxpage.c s_boards), in the
     * FX engine's own units.  Only RELEASE, MODE, SC SRC and SC TRK used to
     * be forwarded (the legacy shorthands); the other ten did nothing. */
    switch (slot) {
    case 0: u11_fx_push(track, FX_PARAM_TRK_DUCK_THRESH, v); break;
    case 1: u11_fx_push(track, FX_PARAM_TRK_DUCK_RATIO, v); break;
    case 2: u11_fx_push(track, FX_PARAM_TRK_DUCK_ATTACK, v); break;
    case 4: u11_fx_push(track, FX_PARAM_TRK_DUCK_MIX, v); break;
    case 5: u11_fx_push(track, FX_PARAM_TRK_DUCK_KNEE, v); break;
    case 6: u11_fx_push(track, FX_PARAM_TRK_DUCK_DETECTOR, v); break;
    case 7: u11_fx_push(track, FX_PARAM_TRK_DUCK_HOLD, v); break;
    case 9: u11_fx_push(track, FX_PARAM_TRK_DUCK_MAKEUP, v); break;
    case 12: u11_fx_push(track, FX_PARAM_TRK_DUCK_SC_HPF, v); break;
    case 13: u11_fx_push(track, FX_PARAM_TRK_DUCK_SC_LPF, v); break;
    case 3: u11_fx_push(track, FX_PARAM_TRK_DUCK_REL, v); break;
    case 8:
        u11_fx_push(track, FX_PARAM_TRK_DUCK_MODE, v);
        break;
    case 14:                        /* ON: the ducker is bypassed or not */
        u11_fx_push(track, FX_PARAM_TRK_DUCK_ON, (v >= 0.5f) ? 1.0f : 0.0f);
        break;
    case 10:
        u11_fx_push(track, FX_PARAM_TRK_DUCK_SC_SOURCE, v);
        break;
    case 11:
        u11_fx_push(track, FX_PARAM_TRK_DUCK_SRC, v - 1.0f);
        break;
    default: break;
    }
}

UI_SIZE static float u11_clamp_pct(float v)
{
    if (v < 0.0f) return 0.0f;
    if (v > 100.0f) return 100.0f;
    return v;
}

UI_SIZE static float u11_pct_to_hz(float pct, float lo, float ln_ratio)
{
    return lo * fast_expf(u11_clamp_pct(pct) * 0.01f * ln_ratio);
}

UI_SIZE static float u11_hz_to_pct(float hz, float lo, float inv_log2_ratio)
{
    if (hz <= lo) return 0.0f;
    return u11_clamp_pct(100.0f * fast_log2f(hz / lo) * inv_log2_ratio);
}

/* The board value in the DSP's units, where they differ. */
UI_SIZE static float u11_fx_ins_value(int board, int slot, float v)
{
    if (board == UI_FX_BOARD_RESONATOR && (slot == 0 || slot == 1)) {
        /* PITCH is a MIDI note and FINE cents; the DSP wants Hz (it used to
         * get the note number as Hz: C4 rang at 60 Hz). */
        float note = slot == 0 ? v : ui_fxpage_param(board, 0);
        float cents = slot == 1 ? v : ui_fxpage_param(board, 1);

        return 440.0f * fast_exp2f((note - 69.0f + cents * 0.01f) *
                                   (1.0f / 12.0f));
    }
    if (board == UI_FX_BOARD_SLAP && slot == 2)      /* TONE % -> 400..16000 Hz */
        return u11_pct_to_hz(v, 400.0f, 3.6888795f);
    if (board == UI_FX_BOARD_CHORUS && slot == 6)    /* TONE % -> 300..18000 Hz */
        return u11_pct_to_hz(v, 300.0f, 4.0943446f);
    if ((board == UI_FX_BOARD_OVERDRIVE && slot == 3) ||
        (board == UI_FX_BOARD_RINGMOD && slot == 5) ||
        (board == UI_FX_BOARD_RECTIFIER && slot == 3)) /* TONE % -> 200..18000 Hz */
        return u11_pct_to_hz(v, 200.0f, 4.4998097f);
    if (board == UI_FX_BOARD_RECTIFIER && slot == 5) /* GATE % -> -60..0 dB */
        return -60.0f + 0.6f * u11_clamp_pct(v);
    if (board == UI_FX_BOARD_FORMANT && slot == 1)   /* SHIFT 0.5..2x -> 50..200 % */
        return v * 100.0f;
    if (board == UI_FX_BOARD_BITCRUSH && slot == 1) { /* DOWN 1..64x -> 0..100 % */
        if (v < 1.0f) v = 1.0f;
        return u11_clamp_pct(fast_log2f(v) * (100.0f / 6.0f));
    }
    if (board == UI_FX_BOARD_DROPOUT && slot == 0)   /* RATE % -> 0..20 Hz */
        return u11_clamp_pct(v) * 0.2f;
    if (board == UI_FX_BOARD_PHASER && slot == 6)    /* STEREO % -> 0..180 deg */
        return u11_clamp_pct(v) * 1.8f;
    if (board == UI_FX_BOARD_SHATTER && slot == 6)
        return 1.0f + 7.0f * u11_clamp_pct(v) * 0.01f; /* SHARDS % -> 1..8 */
    return v;
}

/* Inverse of u11_fx_ins_value() for UI readback. */
UI_SIZE static float u11_fx_ins_readback(int board, int slot, float v)
{
    if (board == UI_FX_BOARD_RESONATOR && (slot == 0 || slot == 1)) {
        float hz = v < 50.0f ? 50.0f : v;
        float midi = 69.0f + 12.0f * fast_log2f(hz * (1.0f / 440.0f));
        float note = (float)(int)(midi + (midi >= 0.0f ? 0.5f : -0.5f));
        float cents;

        if (note < 36.0f) note = 36.0f;
        if (note > 84.0f) note = 84.0f;
        if (slot == 0) return note;
        cents = (midi - note) * 100.0f;
        if (cents < -50.0f) cents = -50.0f;
        if (cents > 50.0f) cents = 50.0f;
        return cents;
    }
    if (board == UI_FX_BOARD_SLAP && slot == 2)
        return u11_hz_to_pct(v, 400.0f, 0.1879018f);
    if (board == UI_FX_BOARD_CHORUS && slot == 6)
        return u11_hz_to_pct(v, 300.0f, 0.1692938f);
    if ((board == UI_FX_BOARD_OVERDRIVE && slot == 3) ||
        (board == UI_FX_BOARD_RINGMOD && slot == 5) ||
        (board == UI_FX_BOARD_RECTIFIER && slot == 3))
        return u11_hz_to_pct(v, 200.0f, 0.1540392f);
    if (board == UI_FX_BOARD_RECTIFIER && slot == 5)
        return u11_clamp_pct((v + 60.0f) * (100.0f / 60.0f));
    if (board == UI_FX_BOARD_FORMANT && slot == 1)
        return v * 0.01f;
    if (board == UI_FX_BOARD_BITCRUSH && slot == 1) {
        float x = fast_exp2f(u11_clamp_pct(v) * 0.06f);
        return x < 1.0f ? 1.0f : (x > 64.0f ? 64.0f : x);
    }
    if (board == UI_FX_BOARD_DROPOUT && slot == 0)
        return u11_clamp_pct(v * 5.0f);
    if (board == UI_FX_BOARD_PHASER && slot == 6)
        return u11_clamp_pct(v * (100.0f / 180.0f));
    if (board == UI_FX_BOARD_SHATTER && slot == 6)
        return u11_clamp_pct((v - 1.0f) * (100.0f / 7.0f));
    return v;
}

UI_SIZE static int u11_fx_sink_cmd(void *user, const ui_fx_cmd_t *cmd)
{
    (void)user;
    if (!cmd) return -1;
    switch (cmd->op) {
    case UI_FX_OP_SET: {
        int track = (int)cmd->track;

        if (cmd->board == UI_FX_BOARD_REVERB) {
            u11_fx_set_reverb((int)cmd->slot, cmd->value);
        } else if (cmd->board == UI_FX_BOARD_DELAY) {
            u11_fx_set_delay((int)cmd->slot, cmd->value);
        } else if (cmd->board == UI_FX_BOARD_DUCKER) {
            u11_fx_set_ducker(track, (int)cmd->slot, cmd->value);
        } else {
            int idx = u11_fx_ins_index((int)cmd->board, (int)cmd->slot);

            if (idx >= 0)
                u11_fx_push(track, FX_PARAM_TRK_INS_P1 + idx,
                            u11_fx_ins_value((int)cmd->board, (int)cmd->slot,
                                             cmd->value));
        }
        return 0;
    }
    case UI_FX_OP_LOAD: {
        int old = u11_fx_old_type((int)cmd->board);

        if (old != FX_INS_OFF &&
            !fx_track_can_set_insert((int)cmd->track, old))
            return -1;
        u11_fx_push((int)cmd->track, FX_PARAM_TRK_INS_TYPE, (float)old);
        return 0;
    }
    case UI_FX_OP_BYPASS:
        g_fx_bypass = (cmd->value >= 0.5f) ? 1 : 0;
        return 0;
    case UI_FX_OP_INIT:
        /* The page sends the individual SET commands for every default. */
        return 0;
    default:
        return -1;
    }
}

/* One DSP-to-board conversion for the live values and the defaults, so
 * the board's defaults are the DSP's by construction (BUG_HUNT 32).
 * `g` is the global value block, `trk` reads a per-track control. */
UI_SIZE static int u11_fx_board_value(int board, int slot, int track,
                                      const float *g,
                                      float (*trk)(int, int), float *out)
{
    if (!g || !out) return -1;
    if (board == UI_FX_BOARD_REVERB) {
        switch (slot) {
        case 0: *out = g[FX_PARAM_GLOB_REV_PREDELAY]; return 0;
        case 1: *out = g[FX_PARAM_GLOB_REV_SIZE] - 50.0f; return 0;
        case 2: *out = (g[FX_PARAM_GLOB_REV_DECAY] - 0.1f) / 0.199f; return 0;
        case 3: *out = (18000.0f - g[FX_PARAM_GLOB_REV_DAMP]) / 175.0f;
                return 0;
        case 4: *out = g[FX_PARAM_GLOB_REV_MIX]; return 0;
        case 5: *out = g[FX_PARAM_GLOB_REV_MOD_RATE]; return 0;
        case 6: *out = g[FX_PARAM_GLOB_REV_MOD_DEPTH]; return 0;
        case 7: *out = g[FX_PARAM_GLOB_REV_LOWCUT]; return 0;
        case 8: *out = g[FX_PARAM_GLOB_REV_WIDTH]; return 0;
        case 9: *out = g[FX_PARAM_GLOB_REV_DUCK_ON] >= 0.5f ? 1.0f : 0.0f; return 0;
        case 10: *out = g[FX_PARAM_GLOB_REV_DUCK_TRACK] + 1.0f; return 0;
        case 11: *out = g[FX_PARAM_GLOB_REV_DUCK_DEPTH]; return 0;
        case 12: *out = g[FX_PARAM_GLOB_REV_DUCK_REL]; return 0;
        default: return -1;
        }
    }
    if (board == UI_FX_BOARD_DELAY) {
        switch (slot) {
        case 0: {
            int sync = (int)(g[FX_PARAM_GLOB_DEL_SYNC] + 0.5f);

            if (sync > 0) *out = ((float)u11_del_sync_to_ui_div(sync) + 0.5f) * 12.5f;
            else *out = (g[FX_PARAM_GLOB_DEL_TIME] - 20.0f) / 9.8f;
            return 0;
        }
        case 1: *out = (g[FX_PARAM_GLOB_DEL_SYNC] > 0.5f) ? 1.0f : 0.0f;
                return 0;
        case 2: *out = g[FX_PARAM_GLOB_DEL_FEEDBACK]; return 0;
        case 3: *out = (g[FX_PARAM_GLOB_DEL_PINGPONG] >= 0.5f) ? 1.0f : 0.0f;
                return 0;
        case 4: *out = g[FX_PARAM_GLOB_DEL_MIX]; return 0;
        case 5: *out = g[FX_PARAM_GLOB_DEL_HPF]; return 0;
        case 6: *out = g[FX_PARAM_GLOB_DEL_LPF]; return 0;
        case 7: *out = g[FX_PARAM_GLOB_DEL_WOW]; return 0;
        case 8: *out = g[FX_PARAM_GLOB_DEL_SAT]; return 0;
        default: return -1;
        }
    }
    if (board == UI_FX_BOARD_DUCKER) {
        switch (slot) {
        case 0:  *out = trk(track, FX_PARAM_TRK_DUCK_THRESH); return 0;
        case 1:  *out = trk(track, FX_PARAM_TRK_DUCK_RATIO); return 0;
        case 2:  *out = trk(track, FX_PARAM_TRK_DUCK_ATTACK); return 0;
        case 3:  *out = trk(track, FX_PARAM_TRK_DUCK_REL); return 0;
        case 4:  *out = trk(track, FX_PARAM_TRK_DUCK_MIX); return 0;
        case 5:  *out = trk(track, FX_PARAM_TRK_DUCK_KNEE); return 0;
        case 6:  *out = trk(track, FX_PARAM_TRK_DUCK_DETECTOR); return 0;
        case 7:  *out = trk(track, FX_PARAM_TRK_DUCK_HOLD); return 0;
        case 8:  *out = trk(track, FX_PARAM_TRK_DUCK_MODE); return 0;
        case 9:  *out = trk(track, FX_PARAM_TRK_DUCK_MAKEUP); return 0;
        case 10: *out = trk(track, FX_PARAM_TRK_DUCK_SC_SOURCE); return 0;
        case 11: *out = trk(track, FX_PARAM_TRK_DUCK_SRC) + 1.0f; return 0;
        case 12: *out = trk(track, FX_PARAM_TRK_DUCK_SC_HPF); return 0;
        case 13: *out = trk(track, FX_PARAM_TRK_DUCK_SC_LPF); return 0;
        case 14: *out = trk(track, FX_PARAM_TRK_DUCK_ON); return 0;
        default: return -1;
        }
    }
    if (board >= UI_FX_BOARD_SLAP && board < UI_FX_BOARD_COUNT &&
        trk == fx_track_control_get) {
        int idx = u11_fx_ins_index(board, slot);

        if (idx >= 0) {
            *out = u11_fx_ins_readback(board, slot,
                                       trk(track, FX_PARAM_TRK_INS_P1 + idx));
            return 0;
        }
    }
    return -1;
}

UI_SIZE static int u11_fx_sink_get(void *user, int board, int slot, int track,
                                   float *out)
{
    (void)user;
    return u11_fx_board_value(board, slot, track, fx_global_values(),
                              fx_track_control_get, out);
}

/* Insert boards return -1: their table defaults are what the page sends
 * when an insert is created, so the board is the source there. */
UI_SIZE static int u11_fx_sink_default(void *user, int board, int slot,
                                       int track, float *out)
{
    (void)user;
    return u11_fx_board_value(board, slot, track, fx_global_default_values(),
                              fx_track_control_default, out);
}

UI_SIZE static int u11_fx_sink_pool(void *user, int board, int *used, int *cap)
{
    (void)user;
    if (board == UI_FX_BOARD_SLAP) {
        (void)fx_track_insert_pool_info(FX_INS_SLAP, used, cap);
        return 0;
    }
    if (board == UI_FX_BOARD_RESONATOR) {
        (void)fx_track_insert_pool_info(FX_INS_RESO, used, cap);
        return 0;
    }
    if (board == UI_FX_BOARD_CHORUS) {
        (void)fx_track_insert_pool_info(FX_INS_CHORUS, used, cap);
        return 0;
    }
    if (board == UI_FX_BOARD_LIQUID) {
        (void)fx_track_insert_pool_info(FX_INS_LIQUID, used, cap);
        return 0;
    }
    if (board == UI_FX_BOARD_SHATTER) {
        (void)fx_track_insert_pool_info(FX_INS_SHATTER, used, cap);
        return 0;
    }
    return -1;
}

UI_SIZE static int u11_fx_sink_insert(void *user, int track)
{
    (void)user;
    return u11_fx_new_type((int)(fx_track_control_get(track,
                                                      FX_PARAM_TRK_INS_TYPE) +
                                  0.5f));
}

UI_SIZE static int u11_fx_sink_bypass(void *user)
{
    (void)user;
    return g_fx_bypass;
}

const ui_fxpage_sinks_t s_u11_fx_sinks = {
    u11_fx_sink_cmd,
    u11_fx_sink_get,
    u11_fx_sink_pool,
    u11_fx_sink_insert,
    u11_fx_sink_bypass,
    u11_fx_sink_default
};

static void filter_bounds(int id, float *lo, float *hi)
{
    if (id == DSP_FILTER_PITCH) { *lo = -24.0f; *hi = 36.0f; }
    else if (id == DSP_FILTER_DECAY) { *lo = -100.0f; *hi = 100.0f; }
    else if (id == DSP_FILTER_ROUTE) { *lo = 0.0f; *hi = 2.0f; }
    else { *lo = 0.0f; *hi = 100.0f; }
}

UI_SIZE void u8_sound_param_sink(void *user, int track, int id, float value)
{
    (void)user;
    if (track < 0 || track >= PROJ_TRACKS) return;
    proj_mark_dirty();
    push_param(track, id, value);
    if (id >= 0) {
        const engine_vtable_t *vt = engine_type(g_engine.tracks[track].type);
        if (vt && id < (int)vt->param_count &&
            !engine_param_is_internal(&vt->param_info[id])) {
            const engine_param_info_t *pi = &vt->param_info[id];
            float span = pi->max - pi->min;
            float norm = (span > 0.0f) ? u1_clamp01((value - pi->min) / span) : 0.0f;
            if (id < 16)
                midi_io_send_cc(track, 16 + id, (int)(norm * 127.0f + 0.5f));
            u3_record_autom(track, PROJ_DEST_ENGINE, (uint16_t)id, norm);
        }
    }
}

/* FILTER page sink: the model copy is authoritative for save/round-trip; the
 * audio context gets the same value through CMD_DOMAIN_FILTER. */
UI_SIZE void u10_filter_set(void *user, int track, int id, float value)
{
    proj_project_t *p = proj_get();
    cmd_t c;
    float lo = 0.0f, hi = 100.0f;
    float span, norm;

    (void)user;
    if (!p || track < 0 || track >= PROJ_TRACKS ||
        id < 0 || id >= PROJ_FILTER_PARAMS) return;
    composer_undo_push_track(track, 0u, "FILTER");
    p->filter[track].v[id] = value;
    proj_mark_dirty();
    memset(&c, 0, sizeof c);
    c.type = CMD_PARAM_SET;
    c.domain = CMD_DOMAIN_FILTER;
    c.scope = (uint8_t)track;
    c.a = (uint16_t)id;
    c.value = value;
    if (cmd_push(&g_cmd, &c) != 0) g_drops++;
    filter_bounds(id, &lo, &hi);
    span = hi - lo;
    norm = span > 0.0f ? u1_clamp01((value - lo) / span) : 0.0f;
    u3_record_autom(track, PROJ_DEST_TRACK_FX, (uint16_t)(16 + id), norm);
}

UI_SIZE float u10_filter_get(void *user, int track, int id)
{
    proj_project_t *p = proj_get();

    (void)user;
    if (!p || track < 0 || track >= PROJ_TRACKS ||
        id < 0 || id >= PROJ_FILTER_PARAMS) return 0.0f;
    return p->filter[track].v[id];
}

UI_SIZE static void u8_ch_filter_get(void *user, int track,
                                     float out[DSP_FILTER_PARAMS])
{
    proj_project_t *p = proj_get();

    (void)user;
    if (!out) return;
    if (!p || track < 0 || track >= PROJ_TRACKS) {
        dsp_filter_defaults(out);
        return;
    }
    memcpy(out, p->filter[track].v, sizeof(float) * DSP_FILTER_PARAMS);
}

UI_SIZE static void u8_ch_filter_set(void *user, int track,
                                     const float in[DSP_FILTER_PARAMS])
{
    proj_project_t *p = proj_get();

    (void)user;
    if (!p || !in || track < 0 || track >= PROJ_TRACKS) return;
    for (int i = 0; i < DSP_FILTER_PARAMS; i++) {
        cmd_t c;

        p->filter[track].v[i] = in[i];
        memset(&c, 0, sizeof c);
        c.type = CMD_PARAM_SET;
        c.domain = CMD_DOMAIN_FILTER;
        c.scope = (uint8_t)track;
        c.a = (uint16_t)i;
        c.value = in[i];
        if (cmd_push(&g_cmd, &c) != 0) g_drops++;
    }
    proj_mark_dirty();
}

UI_SIZE static void u8_ch_mod_get(void *user, int track,
                                  mod_track_preset_t *out)
{
    (void)user;
    if (out) mod_track_export(track, out);
}

UI_SIZE static void u8_ch_mod_set(void *user, int track,
                                  const mod_track_preset_t *in)
{
    (void)user;
    if (!in || track < 0 || track >= PROJ_TRACKS) return;
    (void)mod_track_import(track, in);
    proj_mark_dirty();
}

UI_SIZE static void u8_ch_ins_get(void *user, int track, uint8_t *type,
                                  uint8_t *bypass, float p[FX_INS_PARAM_MAX])
{
    int t;

    (void)user;
    t = (int)(fx_track_control_get(track, FX_PARAM_TRK_INS_TYPE) + 0.5f);
    if (t < 0 || t >= FX_INS_COUNT) t = FX_INS_OFF;
    if (type) *type = (uint8_t)t;
    if (bypass)
        *bypass = fx_track_control_get(track, FX_PARAM_TRK_INS_BYPASS) >= 0.5f
                  ? 1u : 0u;
    if (p) {
        for (int i = 0; i < FX_INS_PARAM_MAX; i++)
            p[i] = fx_track_control_get(track, FX_PARAM_TRK_INS_P1 + i);
    }
}

UI_SIZE static int u8_ch_ins_set(void *user, int track, uint8_t type,
                                 uint8_t bypass,
                                 const float p[FX_INS_PARAM_MAX])
{
    int base;

    (void)user;
    if (track < 0 || track >= PROJ_TRACKS || !p) return FX_CMD_BAD_ARG;
    if (!fx_track_can_set_insert(track, (int)type)) return FX_CMD_POOL_FULL;
    /* Coalesce TYPE + BYPASS + P1..P15 into one CMD_FX_TRACK_APPLY batch
     * instead of bursting 17 separate commands into g_seq_cmd. */
    if (!g_trk_fx_project_valid) {
        const float *live = fx_track_values();

        if (live)
            memcpy(&g_trk_fx_project_values[0], live,
                   sizeof g_trk_fx_project_values);
    }
    base = track * FX_PARAM_TRK_COUNT;
    g_trk_fx_project_values[base + FX_PARAM_TRK_INS_TYPE] = (float)type;
    g_trk_fx_project_values[base + FX_PARAM_TRK_INS_BYPASS] = bypass ? 1.0f : 0.0f;
    for (int i = 0; i < FX_INS_PARAM_MAX; i++)
        g_trk_fx_project_values[base + FX_PARAM_TRK_INS_P1 + i] = p[i];
    g_trk_fx_project_valid = 1;
    g_trk_fx_cmd_sent = 0;
    proj_mark_dirty();
    return FX_CMD_OK;
}

UI_SIZE static void u8_ch_gate(void *user, int track, int armed)
{
    (void)user;
    if (track < 0 || track >= PROJ_TRACKS) return;
    g_track_armed[track] = armed ? 1u : 0u;
    u1_apply_track_audibility_one(track);
}

const ui_sound_channel_sinks_t s_u8_channel_sinks = {
    NULL,
    u8_ch_filter_get,
    u8_ch_filter_set,
    u8_ch_mod_get,
    u8_ch_mod_set,
    u8_ch_ins_get,
    u8_ch_ins_set,
    u8_ch_gate,
};

UI_SIZE void u8_sound_voice_sink(void *user, int track, int mode)
{
    cmd_t c;

    (void)user;
    if (track < 0 || track >= PROJ_TRACKS) return;
    proj_mark_dirty();
    memset(&c, 0, sizeof c);
    c.type = CMD_VOICE_MODE;
    c.scope = (uint8_t)track;
    c.a = (uint16_t)(mode ? 1 : 0);
    if (cmd_push(&g_cmd, &c) != 0) g_drops++;
}

UI_SIZE void u8_sound_engine_sink(void *user, int track, int type)
{
    cmd_t c;

    (void)user;
    if (track < 0 || track >= PROJ_TRACKS) return;
    proj_mark_dirty();
    memset(&c, 0, sizeof c);
    c.type = CMD_ENGINE;
    c.scope = (uint8_t)track;
    c.a = (uint16_t)type;
    if (cmd_push(&g_cmd, &c) != 0) g_drops++;
}

UI_SIZE void u8_sound_note_sink(void *user, int track, int note, int vel, int on)
{
    (void)user;
    if (track < 0 || track >= PROJ_TRACKS) return;
    push_note(track, note, vel, on);
    if (g_u1.rec_recording && g_playing)
        u3_record_note_input(track, note, vel, on);
}

UI_SIZE int u4_ui_cmd_sink(void *user, int op, int a, int b, int c_flag,
                          float value)
{
    cmd_ring_t *ring = user ? (cmd_ring_t *)user : &g_seq_cmd;
    int rc = composer_ui_cmd_sink(ring, op, a, b, c_flag, value);

    if (rc == 0 && ring == &g_seq_cmd) {
        g_seq_sent++;
        composer_pendsv_kick();
    } else if (rc < 0) {
        g_drops++;
    }
    return rc;
}

void master_set(float value)
{
    if (value < 0.0f) value = 0.0f;
    if (value > MASTER_MAX) value = MASTER_MAX;
    g_master = value;
    ui_snprintf(g_status, sizeof g_status, "VOL %u%%",
             (unsigned)(value * 100.0f + 0.5f));
}

