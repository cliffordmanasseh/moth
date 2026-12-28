#include "ui_sound_internal.h"

/* ------------------------------------------------------------ presets --- */

/* One stored sound: the engine it was taken from plus its parameter values.
 * 40 floats per slot times 16 slots times 16 tracks is 40 KiB, which is cold
 * data: it lives in the project's SDRAM window, never in SRAM and never in
 * .ramfunc.  The section is NOLOAD on the board, so the first ui_sound_enter
 * clears it instead of trusting the SDRAM contents. */
sound_slot_t ui_sound_bank[PROJ_TRACKS][UI_SOUND_SLOTS]
    __attribute__((section(UI_SOUND_BANK_SECT)));

/* Cold UI state: SDRAM, never SRAM (project memory rule). */
sound_state_t ui_sound_s UI_SDRAM_STATE;

/* The sample engine's two-target envelope (sample.h): the packed extension
 * table is the audio truth for AMP and PITCH, and the nine target-switched
 * parameters mirror the selected target into it.  Nothing here keeps a copy:
 * the page reads and writes the engine's own storage. */

int ui_sound_bank_get(int track, int slot, proj_preset_t *out)
{
    if (!out || track < 0 || track >= PROJ_TRACKS ||
        slot < 0 || slot >= UI_SOUND_SLOTS)
        return -1;
    *out = ui_sound_bank[track][slot];
    return 0;
}

int ui_sound_bank_set(int track, int slot, const proj_preset_t *in)
{
    if (!in || track < 0 || track >= PROJ_TRACKS ||
        slot < 0 || slot >= UI_SOUND_SLOTS)
        return -1;
    ui_sound_bank[track][slot] = *in;
    ui_sound_s.ready = 1;            /* a loaded bank is fully defined */
    return 0;
}

void ui_sound_set_sinks(ui_sound_param_fn param, ui_sound_engine_fn engine,
                        ui_sound_note_fn note, void *user)
{
    ui_sound_s.param_sink = param;
    ui_sound_s.engine_sink = engine;
    ui_sound_s.note_sink = note;
    ui_sound_s.sink_user = user;
}

void ui_sound_set_voice_sink(ui_sound_voice_fn fn, void *user)
{
    ui_sound_s.voice_sink = fn;
    ui_sound_s.voice_user = user;
}

void ui_sound_set_channel_sinks(const ui_sound_channel_sinks_t *sinks)
{
    if (sinks) ui_sound_s.ch_sinks = *sinks;
    else memset(&ui_sound_s.ch_sinks, 0, sizeof ui_sound_s.ch_sinks);
}

int ui_sound_engine_chosen(int track)
{
    if (track < 0 || track >= PROJ_TRACKS) return 1;
    return ui_sound_s.engine_chosen[track] != 0;
}

void ui_sound_set_engine_chosen(int track, int chosen)
{
    if (track < 0 || track >= PROJ_TRACKS) return;
    if (!ui_sound_s.ready) ui_sound_reset();
    ui_sound_s.engine_chosen[track] = chosen ? 1u : 0u;
    if (!chosen) {
        ui_sound_s.preset_chosen[track] = 0u;
        if (ui_sound_s.ch_sinks.gate)
            ui_sound_s.ch_sinks.gate(ui_sound_s.ch_sinks.user, track, 0);
    }
}

int ui_sound_preset_chosen(int track)
{
    if (track < 0 || track >= PROJ_TRACKS) return 1;
    return ui_sound_s.preset_chosen[track] != 0;
}

void ui_sound_mark_preset_chosen(int track, int chosen)
{
    if (track < 0 || track >= PROJ_TRACKS) return;
    if (!ui_sound_s.ready) ui_sound_reset();
    if (chosen) ui_sound_s.engine_chosen[track] = 1u;
    ui_sound_s.preset_chosen[track] = chosen ? 1u : 0u;
}

void ui_sound_set_preset_chosen(int track, int chosen)
{
    if (track < 0 || track >= PROJ_TRACKS) return;
    ui_sound_mark_preset_chosen(track, chosen);
    if (ui_sound_s.ch_sinks.gate)
        ui_sound_s.ch_sinks.gate(ui_sound_s.ch_sinks.user, track, chosen ? 1 : 0);
}

int ui_sound_is_preset_page(const ui_ctx_t *c)
{
    return c && c->page == 1 &&
           preset_lib_bank_for_engine(ui_sound_engine_type_of(c)) >= 0;
}

static int track_is_gated(const ui_ctx_t *c)
{
    int type;

    if (!c || c->track < 0 || c->track >= PROJ_TRACKS) return 0;
    if (!ui_sound_s.engine_chosen[c->track]) return 1;
    type = ui_sound_engine_type_of(c);
    if (preset_lib_bank_for_engine(type) < 0) return 0;
    return ui_sound_s.preset_chosen[c->track] == 0;
}

void ui_sound_reset(void)
{
    /* The frame installs its sinks at boot, while ui_sound_s.ready is still 0, so the
     * first enter runs this reset.  Keep them across it (57d5b03 wiped them
     * and every SOUND edit then went nowhere). */
    ui_sound_param_fn ps = ui_sound_s.param_sink;
    ui_sound_engine_fn es = ui_sound_s.engine_sink;
    ui_sound_note_fn ns = ui_sound_s.note_sink;
    void *user = ui_sound_s.sink_user;
    ui_sound_voice_fn vs = ui_sound_s.voice_sink;
    void *vs_user = ui_sound_s.voice_user;
    ui_sound_channel_sinks_t cs = ui_sound_s.ch_sinks;

    memset(&ui_sound_bank, 0, sizeof ui_sound_bank);
    memset(&ui_sound_s, 0, sizeof ui_sound_s);
    ui_sound_s.param_sink = ps;
    ui_sound_s.engine_sink = es;
    ui_sound_s.note_sink = ns;
    ui_sound_s.sink_user = user;
    ui_sound_s.voice_sink = vs;
    ui_sound_s.voice_user = vs_user;
    ui_sound_s.ch_sinks = cs;
    for (int t = 0; t < PROJ_TRACKS; t++) {
        ui_sound_s.slot[t] = -1;
        ui_sound_s.preset_active_idx[t] = -1;
    }
    ui_sound_s.store_slot = -1;
    ui_sound_s.name_track = -1;
    ui_sound_s.save_wait_bank = -1;
    ui_sound_s.name_slot = -1;
    ui_sound_s.lib_save_bank = -1;
    ui_sound_s.lib_save_slot = -1;
    ui_sound_s.ready = 1;
    /* FM envelope extension: a fresh UI session starts from the neutral
     * defaults, and the randomizer seeds are a fixed per-boot constant
     * mixed with the track index (deterministic across PC and board). */
    fm_env_reset_all();
    wt_env_reset_all();
    for (int t = 0; t < PROJ_TRACKS; t++) {
        ui_sound_s.rand_seed[t] = 0x9E3779B9u ^ (uint32_t)(t + 1) * 0x85EBCA6Bu;
        ui_sound_s.rand_step[t] = 0;
        ui_sound_s.env_tgt[t] = 0;
        memset(&ui_sound_s.rand_prev[t], 0, sizeof ui_sound_s.rand_prev[t]);
        ui_sound_s.rand_prev[t].pitch_target = -1;
        smp_env_reset(t);
    }
}

/* -------------------------------------------------------------- tables --- */

proj_track_t *ui_sound_track_of(const ui_ctx_t *c)
{
    if (!c || !c->p) return NULL;
    if (c->track < 0 || c->track >= PROJ_TRACKS) return NULL;
    return &c->p->track[c->track];
}

const engine_vtable_t *ui_sound_engine_of(const ui_ctx_t *c)
{
    proj_track_t *tr = ui_sound_track_of(c);
    if (!tr) return NULL;
    return engine_type(tr->engine);
}

/* ---------------------------------------------------------------- board --- */
/* Design rule:
 * SOUND is the knob board.  One page is one bank of parameters laid
 * out in the physical 3x5 knob grid, so the cell under a knob is its label.
 * The generic engines follow the fixed signal flow SOURCE -> FILTER -> AMP ->
 * FX, every parameter sits on exactly one cell of exactly one bank, and the
 * bottom row pins CUTOFF K10, RESONANCE K11, AMP ATTACK K12, AMP RELEASE K13
 * wherever the engine has them (the SOUND board's pinned slots).
 *
 * This is a UI-only mapping: it reads the engine tables and changes nothing in
 * engine/, fx/ or the project model.  Shift never re-maps a knob; it makes a
 * detent 10% (ui_shift.h).
 *
 * The FM and wavetable engines do not use the generic SOURCE/FILTER/AMP/FX
 * banks: their SOUND window is the START page, the CORE page and the
 * ENVELOPE page, three pages in total (see ui_sound_board_build below).  The other
 * engines keep the generic bank flow.
 *
 * The engine has no cell: it is chosen on the START page, and its old cell 1
 * stays reserved blank so parameters keep their positions.  K0 (VOL) and K5
 * (TEMPO) belong to the frame and are not drawn as board cells -- except on
 * the FM and WT core pages, the two banks that own all 15 knobs (the
 * all-15-knobs layout; see the core page blocks below). */

static const char *const s_sec_name[SEC_COUNT] = {
    "SOURCE", "FILTER", "AMP", "FX", "CORE", "ENV", "DYNAMICS",
    "RACK", "PLAY & CHOP", "LOOP & GRAIN", "SHAPE & ENV", "PRESETS"
};

/* The 13 contextual knobs in the order a bank fills them: the physical order
 * of ui_knob_ctx13, which already is left-to-right, top-to-bottom. */
static const int8_t s_cell_order[13] = {
    1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14
};

/* The FM core bank's reading order: all 15 knobs, K0/K5 included. */
static const int8_t s_cell_order15[15] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14
};

sound_board_t ui_sound_bd;

int ui_sound_engine_type_of(const ui_ctx_t *c)
{
    proj_track_t *tr = ui_sound_track_of(c);

    return tr ? (int)tr->engine : -1;
}

/* A cell the board never shows as a parameter: empty or reserved blank. */
static int cell_blank(int id)
{
    return id == SND_EMPTY || id == SND_BLANK;
}

static void bank_open(sound_board_t *bd, int sec)
{
    int b = bd->banks;

    if (b >= SND_MAX_BANKS) return;
    bd->sec[b] = (uint8_t)sec;
    for (int k = 0; k < 15; k++) bd->cell[b][k] = SND_EMPTY;
    bd->cell[b][0] = SND_EMPTY;             /* K0/K5: the frame's VOL/TEMPO, */
    bd->cell[b][5] = SND_EMPTY;             /* not drawn as board cells */
    bd->banks = (uint8_t)(b + 1);
}

/* --------------------------------------------------- FM/WT core pages --- */

int ui_sound_fm_id(void)
{
    static int id = -2;

    if (id == -2) id = engine_type_find("fm");
    return id;
}

int ui_sound_wt_id(void)
{
    static int id = -2;

    if (id == -2) id = engine_type_find("wavetable");
    return id;
}

/* True for the drum engine's slot: resolved by name, never by hard-coded
 * id (the engine table was renumbered in rc/base). */
int ui_sound_drum_engine(int type)
{
    static int id = -2;

    if (id == -2) id = engine_type_find("drums2");
    return type >= 0 && type == id;
}

/* The drum engine's SOUND window is the START page plus two full 15-knob
 * boards, the same physical layout as the FM/WT pages:
 *
 *   page 1 CORE      page 2 DYNAMICS
 *   row 1: K0..K4    row 1: K0..K4
 *   row 2: K5..K9    row 2: K5..K9
 *   row 3: K10..K14  row 3: K10..K14
 *
 * Bank 0 is CORE, bank 1 is DYNAMICS.  Both free the frame's K0 (VOL) and
 * K5 (TEMPO); the header counter reads x/3 (START, CORE, DYNAMICS). */
static int drum_core_bank(const ui_ctx_t *c, int bank)
{
    return bank == 1 && c && ui_sound_drum_engine(ui_sound_engine_type_of(c));
}

static int drum_dyn_bank(const ui_ctx_t *c, int bank)
{
    return bank == 2 && c && ui_sound_drum_engine(ui_sound_engine_type_of(c));
}

/* The two drum boards straight from the engine's shared page tables
 * (drum_page_core / drum_page_dynamics).  Every cell is found by canonical
 * name, so a parameter that the engine table does not expose yet simply
 * leaves its cell blank instead of shifting the others. */
static void board_put_page(int bank, const int8_t page[DRUM_PAGE_KNOBS],
                           int type, int n, uint32_t seen[8])
{
    for (int k = 0; k < DRUM_PAGE_KNOBS; k++) {
        const drum_param_desc_t *d = drum_param_desc(page[k]);
        int id;

        if (!d) continue;
        id = engine_ui_param_id(type, d->name);
        if (id < 0 || id >= n || id >= ENGINE_MAX_PARAMS) continue;
        ui_sound_bd.cell[bank][k] = (int8_t)id;
        seen[id >> 5] |= 1u << (id & 31);
    }
}

static void board_build_drum_core(int type, int n, uint32_t seen[8])
{
    bank_open(&ui_sound_bd, SEC_CORE);
    board_put_page(1, drum_page_core, type, n, seen);
}

static void board_build_drum_dyn(int type, int n, uint32_t seen[8])
{
    bank_open(&ui_sound_bd, SEC_DYN);
    board_put_page(2, drum_page_dynamics, type, n, seen);
}

/* The sample engine's SOUND window is the TAPE RACK redesign: START,
 * RACK, then the PLAY&CHOP and SHAPE&ENV boards.  It has no generic knob
 * bank; the rack page owns the window (ui_sample_rack.c) and the two
 * pages after it are full 15-knob boards. */
int ui_sound_smp_id(void)
{
    static int id = -2;

    if (id == -2) id = engine_type_find("sample");
    return id;
}

/* Bank 1 of the FM engine is the FM core page; bank 1 of the wavetable
 * engine is the WT core page (bank 0 is PRESETS).  Both are full 15-knob
 * boards that free the frame's K0/K5 for the engine. */
static int fm_core_bank(const ui_ctx_t *c, int bank)
{
    return bank == 1 && c && ui_sound_engine_type_of(c) == ui_sound_fm_id();
}

static int wt_core_bank(const ui_ctx_t *c, int bank)
{
    return bank == 1 && c && ui_sound_engine_type_of(c) == ui_sound_wt_id();
}

/* The sample engine's SOUND window has four pages (design doc sections 1-3):
 * START (the engine selector, frame page 1), RACK (bank 0, the cassette
 * loader - encoder and buttons only, the fifteen knobs sleep, built by the
 * rack page), PLAY & CHOP (bank 1) and SHAPE & ENV (bank 2).  The two knob
 * boards own all fifteen knobs, K0 and K5 included, like the FM and
 * wavetable pages. */
int ui_sound_smp_play_bank(const ui_ctx_t *c, int bank)
{
    return bank == 1 && c && ui_sound_engine_type_of(c) == ui_sound_smp_id();
}

int ui_sound_smp_loop_bank(const ui_ctx_t *c, int bank)
{
    return bank == 2 && c && ui_sound_engine_type_of(c) == ui_sound_smp_id();
}

int ui_sound_smp_shape_bank(const ui_ctx_t *c, int bank)
{
    return bank == 3 && c && ui_sound_engine_type_of(c) == ui_sound_smp_id();
}

static int smp_page_bank(const ui_ctx_t *c, int bank)
{
    return ui_sound_smp_play_bank(c, bank) ||
           ui_sound_smp_loop_bank(c, bank) ||
           ui_sound_smp_shape_bank(c, bank);
}

static int sound_core_bank(const ui_ctx_t *c, int bank)
{
    return fm_core_bank(c, bank) || wt_core_bank(c, bank) ||
           drum_core_bank(c, bank);
}


/* The FM SOUND board is this knob map: the SECOND page of the SOUND
 * window (bank index 0) is the FM core page, a full 3x5 board that owns
 * ALL 15 physical knobs -- the frame's K0 (VOL) and K5 (TEMPO) are freed
 * for FM on this page and on the ENVELOPE page that follows it:
 *
 *   row 1: K0 RATIO 1   K1 RATIO 2   K2 RATIO 3   K3 RATIO 4   K4 ALGO
 *   row 2: K5 LEVEL 1   K6 LEVEL 2   K7 LEVEL 3   K8 LEVEL 4   K9 X/Y
 *   row 3: K10 DETUNE 1 K11 DETUNE 2 K12 DETUNE 3 K13 DETUNE 4 K14 FEEDBACK
 *
 * K9 is the X/Y macro (SND_XY), a UI-only control that writes LEVEL 1-4
 * through the normal parameter path (see the X/Y block below).  The
 * other 14 cells are engine parameters found by NAME in the engine's own
 * table, so nothing here shifts when the engine gains parameters. */
static void board_build_fm_core(int type, int n, uint32_t seen[8])
{
    static const char *const cell_name[15] = {
        "ratio1", "ratio2", "ratio3", "ratio4", "algorithm",
        "level1", "level2", "level3", "level4", NULL,
        "detune1", "detune2", "detune3", "detune4", "feedback"
    };
    int k;

    bank_open(&ui_sound_bd, SEC_CORE);
    for (k = 0; k < 15; k++) {
        int id;

        if (k == 9) {                       /* K9: the X/Y macro */
            ui_sound_bd.cell[1][k] = SND_XY;
            continue;
        }
        id = engine_ui_param_id(type, cell_name[k]);
        if (id < 0 || id >= n || id >= ENGINE_MAX_PARAMS) continue;
        ui_sound_bd.cell[1][k] = (int8_t)id;
        seen[id >> 5] |= 1u << (id & 31);
    }
}

/* Bank 2 of the FM engine is the FM ENVELOPE page (page 4 of SOUND):
 *
 *   row 1: K0 ATK  K1 DEC  K2 SUS  K3 REL  K4 TARGET
 *   row 2: K5 PRE-DLY K6 ATK SNAP K7 REL SNAP K8 STRETCH K9 INVERT
 *   row 3: K10 O1 VEL K11 O2 VEL K12 O3 VEL K13 O4 VEL K14 RANDOM
 *
 * TARGET (K4) picks which envelope rows 1 and 2 edit; every target has
 * its own complete set of values and switching swaps all nine on
 * screen.  Targets OP1..OP4 AMP reuse the engine's own ADSR parameters,
 * which this bank claims (seen[]) so no later bank repeats them; the
 * other six targets and all the shape fields live in the FM envelope
 * extension (engine/engines/fm.h).  Row 3 is target-independent.
 * K14 RANDOM is the patch randomizer (fm_random.h): one knob step
 * writes one complete new patch through the normal parameter path. */
int ui_sound_fm_env_bank(const ui_ctx_t *c, int bank)
{
    return bank == 2 && c && ui_sound_engine_type_of(c) == ui_sound_fm_id();
}

static void board_build_fm_env(int type, int n, uint32_t seen[8])
{
    static const int8_t cell[15] = {
        SND_ENV_A, SND_ENV_D, SND_ENV_S, SND_ENV_R, SND_ENV_TGT,
        SND_ENV_PRE, SND_ENV_SNA, SND_ENV_SNR, SND_ENV_STR, SND_ENV_INV,
        SND_ENV_VEL, SND_ENV_VEL, SND_ENV_VEL, SND_ENV_VEL, SND_RAND
    };
    static const char *const adsr_name[4][4] = {
        { "attack1", "decay1", "sustain1", "release1" },
        { "attack2", "decay2", "sustain2", "release2" },
        { "attack3", "decay3", "sustain3", "release3" },
        { "attack4", "decay4", "sustain4", "release4" }
    };
    int k, op, j;

    bank_open(&ui_sound_bd, SEC_ENV);
    for (k = 0; k < 15; k++) ui_sound_bd.cell[2][k] = cell[k];
    /* The operator AMP ADSRs are this page's row 1 for the OPn AMP
     * targets: claim them so the later AMP banks do not repeat them. */
    for (op = 0; op < 4; op++) {
        for (j = 0; j < 4; j++) {
            int id = engine_ui_param_id(type, adsr_name[op][j]);

            if (id < 0 || id >= n || id >= ENGINE_MAX_PARAMS) continue;
            seen[id >> 5] |= 1u << (id & 31);
        }
    }
}


/* The WT SOUND board is this knob map:
 * the SECOND page of the SOUND window (bank index 0) is the WT core page,
 * a full 3x5 board that owns ALL 15 physical knobs -- the frame's K0 (VOL)
 * and K5 (TEMPO) are freed for the engine on this one page only and keep
 * their VOL/TEMPO behaviour on every other screen and every other WT bank:
 *
 *   row 1: K0 O1 TBL  K1 O1 POS  K2 O2 TBL  K3 O2 POS  K4 ROUTE
 *   row 2: K5 O1 LVL  K6 O2 LVL  K7 SUB     K8 NOISE   K9 UNISON
 *   row 3: K10 O1 TUNE K11 O2 TUNE K12 DETUNE K13 N COLOR K14 X-MOD
 *
 * Every cell is an engine parameter found by NAME in the engine's own
 * table, so nothing here shifts when the engine gains parameters.  The
 * ENVELOPES page follows as page 3; the kept subtractive filter section has
 * no page (it is neutral by default and a FILTER page can be added later). */
static void board_build_wt_core(int type, int n, uint32_t seen[8])
{
    static const char *const cell_name[15] = {
        "o1_table", "o1_pos", "o2_table", "o2_pos", "routing",
        "o1_level", "o2_level", "sub_level", "noise_level", "unison",
        "o1_tune", "o2_tune", "detune", "noise_color", "xmod"
    };
    int k;

    bank_open(&ui_sound_bd, SEC_CORE);
    for (k = 0; k < 15; k++) {
        int id = engine_ui_param_id(type, cell_name[k]);

        if (id < 0 || id >= n || id >= ENGINE_MAX_PARAMS) continue;
        ui_sound_bd.cell[1][k] = (int8_t)id;
        seen[id >> 5] |= 1u << (id & 31);
    }
}

/* Bank 2 of the wavetable engine is the ENVELOPES page (page 4 of SOUND):
 *
 *   row 1: K0 ATK  K1 DEC  K2 SUS  K3 REL  K4 TARGET
 *   row 2: K5 PRE-DLY K6 ATK SNAP K7 REL SNAP K8 STRETCH K9 INVERT
 *   row 3: K10 O1 VEL K11 O2 VEL K12 SUB VEL K13 NOISE VEL K14 RANDOM
 *
 * TARGET (K4) picks which of nine envelopes rows 1 and 2 edit; every target
 * has its own complete set of values and switching swaps all nine on
 * screen.  GLOBAL AMP reuses the engine's own amp ADSR parameters, which
 * this bank claims (seen[]) so no later bank repeats them; the other eight
 * targets and all the shape fields live in the wavetable envelope
 * extension (wavetable.h).  Row 3 is target-independent.  K14 RANDOM steps
 * S along the knob's travel and applies the pure patch of that step
 * (wt_random.h). */
int ui_sound_wt_env_bank(const ui_ctx_t *c, int bank)
{
    return bank == 2 && c && ui_sound_engine_type_of(c) == ui_sound_wt_id();
}

static void board_build_wt_env(int type, int n, uint32_t seen[8])
{
    static const int8_t cell[15] = {
        SND_ENV_A, SND_ENV_D, SND_ENV_S, SND_ENV_R, SND_ENV_TGT,
        SND_ENV_PRE, SND_ENV_SNA, SND_ENV_SNR, SND_ENV_STR, SND_ENV_INV,
        SND_ENV_VEL, SND_ENV_VEL, SND_ENV_VEL, SND_ENV_VEL, SND_RAND
    };
    int k;

    (void)type;
    (void)n;
    (void)seen;
    bank_open(&ui_sound_bd, SEC_ENV);
    for (k = 0; k < 15; k++) ui_sound_bd.cell[2][k] = cell[k];
    /* GLOBAL AMP's ADSR is the engine's own amp_* parameters, the one amp
     * envelope the engine has. */
}

/* -------------------------------------------------- sample sound pages ---
 *
 * The sample engine has exactly four SOUND pages: START (the engine
 * selector), RACK (the cassette loader: encoder and buttons only, no knob
 * cells at all - the rack page draws it), PLAY & CHOP and SHAPE & ENV.  The
 * two knob boards own every physical knob, K0 and K5 included (the
 * all-15-knobs layout, as on the FM/WT/ADD pages):
 *
 *   PLAY & CHOP  row 1: SAMPLE  SLICE  TUNE  FINE   LVL
 *                row 2: START   END    REV   LOOP   ECO
 *                row 3: L STR   L END  XFADE CHOP   VOICES
 *
 *   SHAPE & ENV  row 1: ATK     DEC    SUS   REL    TRGT
 *                row 2: HOLD    A SNP  R SNP SCALE  INVRT
 *                row 3: V AMP   V STR  -     CHOKE  RAND
 *
 * Every cell is an engine parameter found by NAME in the engine's own table
 * (the design doc's canonical names), so nothing here shifts when the engine
 * gains parameters.  The three virtual cells are the shared env board's:
 * rows 1-2 edit the selected TARGET's envelope (SND_ENV_*), and K14 RAND is
 * the seeded patch randomizer (SND_RAND, its step lives in "rand").  The
 * sample board's K14 is SND_VOICES: the track's MONO/POLY setting, which no
 * engine parameter covers. */
static void board_build_smp_play(int type, int n, uint32_t seen[8])
{
    /* Row 1 (K0..K4) holds the live waveform overview; rows 2-3 hold 10 knobs:
     *   row 2: START   END     CHOP    SLICE   VOICES
     *   row 3: SAMPLE  TUNE    FINE    LVL     REV */
    static const char *const cell_name[15] = {
        NULL, NULL, NULL, NULL, NULL,
        "start", "end", "auto_slice", "slice", NULL,
        "sample", "tune", "fine", "level", "reverse"
    };
    int k;

    bank_open(&ui_sound_bd, SEC_PLAY);
    for (k = 0; k < 5; k++) ui_sound_bd.cell[1][k] = SND_BLANK;
    for (k = 5; k < 15; k++) {
        int id;

        if (!cell_name[k]) continue;
        id = engine_ui_param_id(type, cell_name[k]);
        if (id < 0 || id >= n || id >= ENGINE_MAX_PARAMS) continue;
        ui_sound_bd.cell[1][k] = (int8_t)id;
        seen[id >> 5] |= 1u << (id & 31);
    }
    ui_sound_bd.cell[1][9] = SND_VOICES;
}

static void board_build_smp_loop(int type, int n, uint32_t seen[8])
{
    /* Row 1 (K0..K4) holds the zoomed region waveform; rows 2-3 hold 10 knobs:
     *   row 2: LOOP    L STR   L END   XFADE   ECO
     *   row 3: GRAIN   SCAN    SPRAY   JITTER  SHAPE */
    static const char *const cell_name[15] = {
        NULL, NULL, NULL, NULL, NULL,
        "loop_mode", "loop_start", "loop_end", "loop_xfade", "eco",
        "grain_size", "grain_scan", "grain_spray", "grain_jitter", "grain_shape"
    };
    int k;

    bank_open(&ui_sound_bd, SEC_LOOP);
    for (k = 0; k < 5; k++) ui_sound_bd.cell[2][k] = SND_BLANK;
    for (k = 5; k < 15; k++) {
        int id;

        if (!cell_name[k]) continue;
        id = engine_ui_param_id(type, cell_name[k]);
        if (id < 0 || id >= n || id >= ENGINE_MAX_PARAMS) continue;
        ui_sound_bd.cell[2][k] = (int8_t)id;
        seen[id >> 5] |= 1u << (id & 31);
    }
}

static void board_build_smp_shape(int type, int n, uint32_t seen[8])
{
    /* Rows 1-2: the shared target-switched envelope board.  SND_ENV_PRE is
     * its fifth cell, which the sample engine spends on the HOLD stage
     * between attack and peak (the other engines use it for pre-delay). */
    static const int8_t cell[15] = {
        SND_ENV_A, SND_ENV_D, SND_ENV_S, SND_ENV_R, SND_ENV_TGT,
        SND_ENV_PRE, SND_ENV_SNA, SND_ENV_SNR, SND_ENV_STR, SND_ENV_INV,
        SND_EMPTY, SND_EMPTY, SND_EMPTY, SND_EMPTY, SND_RAND
    };
    /* K12 is blank: MIX PAN is the one pan control. */
    static const char *const row3[4] = {
        "vel_amp", "vel_start", NULL, "choke"
    };
    int k;

    bank_open(&ui_sound_bd, SEC_SHAPE);
    for (k = 0; k < 15; k++) ui_sound_bd.cell[3][k] = cell[k];
    for (k = 0; k < 4; k++) {
        int id = row3[k] ? engine_ui_param_id(type, row3[k]) : -1;

        if (id < 0 || id >= n || id >= ENGINE_MAX_PARAMS) continue;
        ui_sound_bd.cell[3][10 + k] = (int8_t)id;
        seen[id >> 5] |= 1u << (id & 31);
    }
}

static void board_build_smp(int type, int n, uint32_t seen[8])
{
    /* Bank 0 is the rack page: reserved here, drawn by the rack page. */
    bank_open(&ui_sound_bd, SEC_RACK);
    board_build_smp_play(type, n, seen);
    board_build_smp_loop(type, n, seen);
    board_build_smp_shape(type, n, seen);
}

/* Every board that owns all fifteen physical knobs: the FM/WT/ADD CORE and
 * ENV pages, the two drum boards and the sample engine's two knob boards.
 * K0/K5 are freed on these pages only. */
static int sound_all15_bank(const ui_ctx_t *c, int bank)
{
    return sound_core_bank(c, bank) || ui_sound_fm_env_bank(c, bank) ||
           ui_sound_wt_env_bank(c, bank) ||
           drum_dyn_bank(c, bank) || smp_page_bank(c, bank);
}

void ui_sound_board_build(const ui_ctx_t *c)
{
    const engine_vtable_t *vt = ui_sound_engine_of(c);
    int type = ui_sound_engine_type_of(c);
    int n = vt ? (int)vt->param_count : 0;
    uint32_t seen[8];

    /* The plan depends only on the engine type, so a built plan is
     * reused; every getter calls this (four times per drawn frame). */
    if (type >= 0 && ui_sound_bd.ready == (uint8_t)(type + 1)) return;
    memset(&ui_sound_bd, 0, sizeof ui_sound_bd);
    ui_sound_bd.ready = (uint8_t)(type + 1);
    memset(seen, 0, sizeof seen);
    if (!vt || n <= 0) {
        bank_open(&ui_sound_bd, SEC_SOURCE);
        ui_sound_bd.cell[0][2] = SND_VOICES;
        return;
    }
    /* The wavetable, FM, and drum engines have four pages: START (engine
     * selector, page 0), PRESETS (bank 0, carousel), CORE (bank 1) and
     * ENV/DYNAMICS (bank 2). */
    if (type == ui_sound_fm_id()) {
        bank_open(&ui_sound_bd, SEC_PRESETS);
        board_build_fm_core(type, n, seen);
        board_build_fm_env(type, n, seen);
        return;
    }
    if (type == ui_sound_wt_id()) {
        bank_open(&ui_sound_bd, SEC_PRESETS);
        board_build_wt_core(type, n, seen);
        board_build_wt_env(type, n, seen);
        return;
    }
    if (ui_sound_drum_engine(type)) {
        bank_open(&ui_sound_bd, SEC_PRESETS);
        board_build_drum_core(type, n, seen);
        board_build_drum_dyn(type, n, seen);
        return;
    }
    if (type == ui_sound_smp_id()) {
        /* The sample engine has four pages: START, RACK, PLAY & CHOP and
         * SHAPE & ENV.  No generic SOURCE/FILTER/AMP/FX banks and no group
         * pages: the designed boards above carry the playable controls (the
         * kept filter and LFO parameters have no cell, like the wavetable's
         * filter section). */
        board_build_smp(type, n, seen);
        return;
    }
    if (ui_sound_bd.banks == 0) {
        bank_open(&ui_sound_bd, SEC_SOURCE);
        ui_sound_bd.cell[0][2] = SND_VOICES;
    }
}

/* Kept small on purpose: every one of these answers from the cached plan.
 * Frame page 1 is the START page (the engine selector); the banks follow,
 * so the count the header shows is one more than the bank plan.  The bank
 * getters below stay bank-indexed: callers pass page - 1. */
int ui_sound_page_count(const ui_ctx_t *c)
{
    if (c && c->track >= 0 && c->track < PROJ_TRACKS &&
        !ui_sound_s.engine_chosen[c->track])
        return 1;
    ui_sound_board_build(c);
    if (ui_sound_engine_type_of(c) == ui_sound_smp_id()) {
        /* START + RACK + PLAY & CHOP + LOOP & GRAIN + SHAPE & ENV. */
        return 5;
    }
    return (ui_sound_bd.banks > 0 ? ui_sound_bd.banks : 1) + 1;
}

int ui_sound_bank_section(const ui_ctx_t *c, int bank)
{
    ui_sound_board_build(c);
    if (bank < 0 || bank >= ui_sound_bd.banks) return SEC_SOURCE;
    return (int)ui_sound_bd.sec[bank];
}

const char *ui_sound_bank_name(const ui_ctx_t *c, int bank)
{
    ui_sound_board_build(c);
    if (bank < 0 || bank >= ui_sound_bd.banks) return "-";
    return s_sec_name[ui_sound_bd.sec[bank]];
}

/* Parameter id on a cell of a bank: a real param id, SND_VOICES, SND_BLANK or
 * SND_EMPTY. */
int ui_sound_cell_param(const ui_ctx_t *c, int bank, int knob)
{
    ui_sound_board_build(c);
    if (bank < 0 || bank >= ui_sound_bd.banks) return SND_EMPTY;
    if (knob < 0 || knob >= 15) return SND_EMPTY;
    return (int)ui_sound_bd.cell[bank][knob];
}

/* Where a parameter lives: encoded bank * 16 + knob, or -1 when the current
 * engine has no such cell (the third-party id). */
int ui_sound_cell_of_param(const ui_ctx_t *c, int id)
{
    ui_sound_board_build(c);
    for (int b = 0; b < ui_sound_bd.banks; b++)
        for (int k = 0; k < 15; k++)
            if ((int)ui_sound_bd.cell[b][k] == id) return b * 16 + k;
    return -1;
}

int ui_sound_first_cell(const ui_ctx_t *c, int bank)
{
    int all15;
    int cnt;
    const int8_t *order;

    ui_sound_board_build(c);
    if (bank < 0 || bank >= ui_sound_bd.banks) return 1;
    all15 = sound_all15_bank(c, bank);
    cnt = all15 ? 15 : 13;
    order = all15 ? s_cell_order15 : s_cell_order;
    for (int i = 0; i < cnt; i++) {
        int k = order[i];

        if (!cell_blank(ui_sound_bd.cell[bank][k])) return k;
    }
    return 1;
}

/* A/B walk the mapped cells of the current bank and wrap.  The FM and
 * WT core pages and the FM envelope page (all 15 knobs) walk all 15
 * cells; every other bank walks the 13 contextual ones. */
static void ui_sound_move_hl(ui_ctx_t *c, int delta)
{
    int cur = -1;
    int first = -1;
    int last = -1;
    int all15;
    int cnt;
    const int8_t *order;

    if (!c || delta == 0) return;
    ui_sound_board_build(c);
    /* Frame page 1 is the START page: it has no cells to walk. */
    if (c->page <= 0 || c->page - 1 >= ui_sound_bd.banks) return;
    all15 = sound_all15_bank(c, c->page - 1);
    cnt = all15 ? 15 : 13;
    order = all15 ? s_cell_order15 : s_cell_order;
    for (int i = 0; i < cnt; i++) {
        int k = order[i];

        if (cell_blank(ui_sound_bd.cell[c->page - 1][k])) continue;
        if (first < 0) first = k;
        if (k == c->hl) cur = i;
        last = k;
    }
    if (first < 0) {
        c->hl = 1;
        return;
    }
    if (cur < 0) {
        c->hl = delta > 0 ? first : last;
        return;
    }
    {
        int i = cur;
        int left = delta > 0 ? delta : -delta;
        int dir = delta > 0 ? 1 : -1;

        while (left > 0) {
            i += dir;
            if (i < 0) i = cnt - 1;
            if (i >= cnt) i = 0;
            if (!cell_blank(ui_sound_bd.cell[c->page - 1][order[i]])) left--;
            else if (i == cur) break;
        }
        c->hl = order[i];
    }
}

__attribute__((noinline)) int ui_sound_desc_for(const ui_ctx_t *c, int id, param_desc_t *out)
{
    proj_track_t *tr = ui_sound_track_of(c);

    if (!tr || !out) return -1;
    return param_desc(param_make(0, PARAM_DOMAIN_ENG, id), tr->engine, out);
}

/* The engine table carries the knob kind (continuous/discrete); the model's
 * descriptor only carries range and curve. */
__attribute__((noinline)) int ui_sound_discrete_param(const ui_ctx_t *c, int id, const param_desc_t *d)
{
    proj_track_t *tr = ui_sound_track_of(c);
    const engine_param_info_t *pi;

    if (!tr) return 0;
    pi = engine_param_info(tr->engine, id);
    if (pi) {
        if (pi->kind == ENGINE_PARAM_DISCRETE) return 1;
        /* The drum randomizer is a seed step 0..100, not a continuous
         * parameter: one detent is one integer step (the engine table
         * carries it as continuous because the DSP never sees it). */
        if (ui_sound_drum_engine((int)tr->engine) && id == DRUM_PARAM_RAND)
            return 1;
        return 0;
    }
    return d->curve == PARAM_CURVE_INT || d->curve == PARAM_CURVE_ENUM;
}

float ui_sound_value(const ui_ctx_t *c, int id)
{
    proj_track_t *tr = ui_sound_track_of(c);

    if (!tr || id < 0 || id >= PROJ_PARAMS) return 0.0f;
    return tr->param[id];
}

/* ------------------------------------------------------------ writing --- */

__attribute__((noinline)) void ui_sound_param_changed(ui_ctx_t *c, int id, float value)
{
    proj_track_t *tr = ui_sound_track_of(c);

    if (!tr || id < 0 || id >= PROJ_PARAMS) return;
    composer_undo_push_track(c->track, 0u, "SOUND");
    tr->param[id] = value;
    if ((int)tr->param_count < id + 1) tr->param_count = (uint16_t)(id + 1);
    /* The sound no longer matches its preset pad. */
    if (c->track >= 0 && c->track < PROJ_TRACKS) ui_sound_s.slot[c->track] = -1;
    if (ui_sound_s.param_sink) ui_sound_s.param_sink(ui_sound_s.sink_user, c->track, id, value);
}

static void init_track_sound(const ui_ctx_t *c)
{
    proj_track_t *tr = ui_sound_track_of(c);
    const engine_vtable_t *vt = ui_sound_engine_of(c);

    if (!tr || !vt) return;
    if ((int)tr->param_count == (int)vt->param_count) return;
    if ((int)tr->param_count > (int)vt->param_count) {
        /* A stale count (a corrupt file, or a track saved for an engine
         * with more parameters): start over from the defaults. */
        memset(tr->param, 0, sizeof tr->param);
        tr->param_count = 0;
    }
    /* Every id of the engine's table takes its default when the track has
     * never stored it; ids already stored are kept.  (Ids are compact per
     * engine, and there are no old projects to migrate.) */
    for (int i = 0; i < (int)vt->param_count; i++) {
        const engine_param_info_t *pi = &vt->param_info[i];

        if ((int)pi->id < (int)tr->param_count) continue;
        if (pi->id < PROJ_PARAMS) tr->param[pi->id] = pi->def;
    }
    tr->param_count = vt->param_count;
}

/* An engine parameter whose table unit is "internal" (the FM envelope
 * extension's env_slot registration): engine plumbing that never
 * belongs to a stored preset. */
static int param_is_internal(const engine_vtable_t *vt, int id)
{
    const engine_param_info_t *pi =
        (vt && id >= 0 && id < (int)vt->param_count) ? &vt->param_info[id]
                                                    : NULL;

    return pi && pi->unit && strcmp(pi->unit, "internal") == 0;
}

static void set_engine_core(ui_ctx_t *c, int type, int push_undo)
{
    proj_track_t *tr = ui_sound_track_of(c);
    const engine_vtable_t *vt = engine_type(type);
    int env_sid = -1;

    if (!tr || !vt ||
        (ui_sound_s.engine_chosen[c->track] && tr->engine == type))
        return;
    if (c->playing || (c->play && c->play->running)) {
        /* An engine switch costs about four audio blocks (measured on the
         * board, W-09): not while the sequencer plays (owner). */
        ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "STOP TO CHANGE ENGINE");
        return;
    }
    /* Snapshot undo BEFORE mutating tr->engine / params / env_ext so UNDO
     * reverts both proj_track_t and the live engine cleanly (sound-5). */
    if (push_undo) composer_undo_push_track(c->track, 0u, "ENGINE");
    ui_sound_s.engine_chosen[c->track] = 1u;
    tr->engine = (uint8_t)type;
    tr->type = (uint8_t)type;
    tr->param_count = 0;
    init_track_sound(c);
    /* A new engine is a new sound: its envelope extension starts from
     * neutral defaults.  env_slot is pushed AFTER engine_sink() so the
     * engine switch cannot reset WT_ENV_SLOT / FM_ENV_SLOT back to 0
     * (sound-2 / sound-5 / sound-13). */
    if (type == ui_sound_fm_id()) {
        fm_env_reset(c->track);
        env_sid = engine_ui_param_id(type, "env_slot");
    } else if (type == ui_sound_wt_id()) {
        wt_env_reset(c->track);
        env_sid = engine_ui_param_id(type, "env_slot");
    } else if (type == ui_sound_smp_id()) {
        smp_env_reset(c->track);
    }
    if (ui_sound_s.engine_sink) ui_sound_s.engine_sink(ui_sound_s.sink_user, c->track, type);
    if (env_sid >= 0 && env_sid < PROJ_PARAMS) {
        tr->param[env_sid] = (float)c->track;
        if (ui_sound_s.param_sink)
            ui_sound_s.param_sink(ui_sound_s.sink_user, c->track, env_sid,
                                  (float)c->track);
    }
    for (int i = 0; i < (int)vt->param_count; i++) {
        const engine_param_info_t *pi = &vt->param_info[i];

        /* The env_slot registration above already pushed the track's
         * own value; the defaults loop must not overwrite it. */
        if (pi->id < PROJ_PARAMS && ui_sound_s.param_sink &&
            !param_is_internal(vt, pi->id))
            ui_sound_s.param_sink(ui_sound_s.sink_user, c->track, pi->id, tr->param[pi->id]);
    }
    ui_sound_s.slot[c->track] = -1;
    ui_sound_s.xy_active[c->track] = 0;     /* new engine: the macro is off */
    ui_sound_s.preset_active_idx[c->track] = -1;
    ui_sound_s.preset_sel_idx[c->track] = 0;
    ui_sound_set_preset_chosen(c->track,
                               preset_lib_bank_for_engine(type) < 0 ? 1 : 0);
}

static void set_engine(ui_ctx_t *c, int type)
{
    set_engine_core(c, type, 1);
}


/* ----------------------------------------------------------- presets ---- */

const char *ui_sound_preset_name(int track, int slot)
{
    if (track < 0 || track >= PROJ_TRACKS ||
        slot < 0 || slot >= UI_SOUND_SLOTS)
        return "";
    return ui_sound_bank[track][slot].name;
}

static void ui_sound_preset_set_name(int track, int slot, const char *name)
{
    if (track < 0 || track >= PROJ_TRACKS ||
        slot < 0 || slot >= UI_SOUND_SLOTS)
        return;
    ui_snprintf(ui_sound_bank[track][slot].name, sizeof ui_sound_bank[0][0].name, "%s",
                name ? name : "");
}

int ui_sound_slot_used(int track, int slot)
{
    if (track < 0 || track >= PROJ_TRACKS) return 0;
    if (slot < 0 || slot >= UI_SOUND_SLOTS) return 0;
    return ui_sound_bank[track][slot].used != 0;
}

UI_SIZE static void preset_name_done(void *user, bool accepted, const char *text)
{
    (void)user;
    if (!accepted || !text || !text[0]) return;
    ui_sound_preset_set_name(ui_sound_s.name_track, ui_sound_s.name_slot, text);
}

/* An engine parameter whose table unit is "internal" (the FM envelope
 * extension's env_slot registration): engine plumbing that never
 * belongs to a stored preset. */
static void capture_sound(const ui_ctx_t *c, proj_preset_t *out)
{
    proj_track_t *tr = ui_sound_track_of(c);
    const engine_vtable_t *vt = ui_sound_engine_of(c);
    int i;

    if (!out || !tr || !vt) return;
    memset(out, 0, sizeof *out);
    for (i = 0; i < (int)vt->param_count; i++) {
        const engine_param_info_t *pi = &vt->param_info[i];

        if (pi->id < ENGINE_MAX_PARAMS && !param_is_internal(vt, pi->id))
            out->v[pi->id] = tr->param[pi->id];
    }
    out->engine = tr->engine;
    out->count = vt->param_count;
    out->used = 1;
    if (tr->engine == ui_sound_fm_id())
        (void)fm_env_export(c->track, out->env_ext, PROJ_ENV_BYTES);
    else if (tr->engine == ui_sound_wt_id())
        (void)wt_env_export(c->track, out->env_ext, PROJ_ENV_BYTES);
    else if (tr->engine == ui_sound_smp_id())
        (void)smp_env_export(c->track, out->env_ext, PROJ_ENV_BYTES);
}

/* The track's extension blob into a preset record (the engine that owns
 * the track; other engines keep the zero blob). */
static void capture_env_ext(const ui_ctx_t *c, uint8_t *dst)
{
    proj_track_t *tr = ui_sound_track_of(c);

    memset(dst, 0, PROJ_ENV_BYTES);
    if (!tr) return;
    if (tr->engine == ui_sound_fm_id())
        (void)fm_env_export(c->track, dst, PROJ_ENV_BYTES);
    else if (tr->engine == ui_sound_wt_id())
        (void)wt_env_export(c->track, dst, PROJ_ENV_BYTES);
    else if (tr->engine == ui_sound_smp_id())
        (void)smp_env_export(c->track, dst, PROJ_ENV_BYTES);
}

/* Load a preset's extension blob into the track (whichever engine owns the
 * track).  The engine's import() sanitises every field; a bad or missing
 * blob lands neutral. */
static void apply_env_ext(ui_ctx_t *c, const uint8_t *src)
{
    proj_track_t *tr = ui_sound_track_of(c);

    if (!tr || !src) return;
    if (tr->engine == ui_sound_fm_id()) {
        (void)fm_env_import(c->track, src, PROJ_ENV_BYTES);
    } else if (tr->engine == ui_sound_wt_id()) {
        (void)wt_env_import(c->track, src, PROJ_ENV_BYTES);
    } else if (tr->engine == ui_sound_smp_id()) {
        (void)smp_env_import(c->track, src, PROJ_ENV_BYTES);
        ui_sound_smp_env_push(c, ui_sound_s.env_tgt[c->track]);
        return;
    } else {
        return;
    }
    ui_sound_env_commit(c);
}

static void apply_sound(ui_ctx_t *c, const proj_preset_t *in, int slot)
{
    proj_track_t *tr;
    const engine_vtable_t *vt;

    if (!c || !in || !in->used) return;
    tr = ui_sound_track_of(c);
    if (!tr) return;
    composer_undo_push_track(c->track, 0u, "SOUND");
    if (in->engine != tr->engine) {
        set_engine_core(c, in->engine, 0);
        if (tr->engine != in->engine) return;
    }
    vt = ui_sound_engine_of(c);
    for (int id = 0; id < (int)in->count && id < ENGINE_MAX_PARAMS; id++) {
        param_desc_t d;

        if (param_is_internal(vt, id)) continue;
        if (ui_sound_desc_for(c, id, &d) != 0) continue;
        ui_sound_param_changed(c, id, ui_sound_quantise(c, id, &d, in->v[id]));
    }
    /* The preset's engine extension blob (FM/WT/SAMPLE envelope table):
     * import sanitises, so a blob from another engine lands neutral. */
    apply_env_ext(c, in->env_ext);
    ui_sound_s.slot[c->track] = slot;
    ui_sound_s.xy_active[c->track] = 0;     /* the levels changed wholesale */
    ui_sound_set_preset_chosen(c->track, 1);
}

UI_SIZE static void store_slot(ui_ctx_t *c, int slot)
{
    proj_track_t *tr = ui_sound_track_of(c);
    const engine_vtable_t *vt = ui_sound_engine_of(c);
    sound_slot_t *b;

    if (!tr || !vt || slot < 0 || slot >= UI_SOUND_SLOTS) return;
    b = &ui_sound_bank[c->track][slot];
    memset(b->v, 0, sizeof b->v);
    for (int i = 0; i < (int)vt->param_count; i++) {
        const engine_param_info_t *pi = &vt->param_info[i];

        if (pi->id < ENGINE_MAX_PARAMS && !param_is_internal(vt, pi->id))
            b->v[pi->id] = tr->param[pi->id];
    }
    b->engine = tr->engine;
    b->count = vt->param_count;
    b->used = 1;
    capture_env_ext(c, b->env_ext);
    ui_sound_s.slot[c->track] = slot;
    ui_sound_s.store_slot = slot;
    ui_sound_s.undo_valid = 0;
    ui_sound_s.name_track = c->track;
    ui_sound_s.name_slot = slot;
    ui_textentry_open("PRESET NAME",
                      b->name[0] ? b->name : "PRESET", 8,
                      UI_TEXT_CHARSET_LABEL, preset_name_done, NULL);
    ui_textentry_set_validator(NULL, NULL, "");
}

static void load_slot(ui_ctx_t *c, int slot)
{
    if (slot < 0 || slot >= UI_SOUND_SLOTS) return;
    if (!ui_sound_slot_used(c->track, slot)) return;
    capture_sound(c, &ui_sound_s.undo_sound);
    ui_sound_s.undo_valid = 1;
    apply_sound(c, &ui_sound_bank[c->track][slot], slot);
    ui_sound_set_preset_chosen(c->track, 1);
}

/* ----------------------------------------------------- preset carousel --- */

int ui_sound_preset_carousel_count(int bank)
{
    int count = 1; /* 0 = INIT */
    int i;

    if (bank < 0 || bank >= PRESET_LIB_ENGINES) return 1;
    for (i = 0; i < PRESET_LIB_FACTORY; i++) {
        if (preset_lib_slot_used(bank, i)) count++;
    }
    return count + PRESET_LIB_USER;
}

int ui_sound_preset_carousel_slot(int bank, int idx)
{
    int pos = 1;
    int i;

    if (idx <= 0 || bank < 0 || bank >= PRESET_LIB_ENGINES) return -1;
    for (i = 0; i < PRESET_LIB_FACTORY; i++) {
        if (!preset_lib_slot_used(bank, i)) continue;
        if (pos == idx) return i;
        pos++;
    }
    idx -= pos;
    if (idx >= 0 && idx < PRESET_LIB_USER)
        return PRESET_LIB_FACTORY + idx;
    return -1;
}

UI_SIZE static void capture_preset_record(const ui_ctx_t *c, preset_record_t *out)
{
    proj_track_t *tr = ui_sound_track_of(c);
    const engine_vtable_t *vt = ui_sound_engine_of(c);
    int i;

    if (!out || !tr || !vt) return;
    memset(out, 0, sizeof *out);
    out->used = 1;
    out->engine = tr->engine;
    out->param_count = vt->param_count;
    if (ui_sound_drum_engine((int)tr->engine))
        out->subtype = (uint8_t)ui_sound_drum_model(c);
    for (i = 0; i < (int)vt->param_count; i++) {
        const engine_param_info_t *pi = &vt->param_info[i];

        if (pi->id < ENGINE_MAX_PARAMS && !param_is_internal(vt, pi->id))
            out->param[pi->id] = tr->param[pi->id];
    }
    capture_env_ext(c, out->env_ext);
    if (ui_sound_s.ch_sinks.filter_get)
        ui_sound_s.ch_sinks.filter_get(ui_sound_s.ch_sinks.user, c->track,
                                       out->filter);
    else
        dsp_filter_defaults(out->filter);
    if (ui_sound_s.ch_sinks.mod_get)
        ui_sound_s.ch_sinks.mod_get(ui_sound_s.ch_sinks.user, c->track,
                                    &out->mod);
    else
        mod_track_preset_defaults(&out->mod);
    if (ui_sound_s.ch_sinks.ins_get)
        ui_sound_s.ch_sinks.ins_get(ui_sound_s.ch_sinks.user, c->track,
                                    &out->ins_type, &out->ins_bypass,
                                    out->ins_p);
    else
        out->ins_type = FX_INS_OFF;
}

UI_SIZE static void apply_preset_record(ui_ctx_t *c, const preset_record_t *in,
                                        int carousel_idx)
{
    proj_track_t *tr;
    const engine_vtable_t *vt;
    int id;

    if (!c || !in || !in->used) return;
    tr = ui_sound_track_of(c);
    if (!tr) return;
    composer_undo_push_track(c->track, 0u, "PRESET");
    if (in->engine != tr->engine) {
        set_engine_core(c, in->engine, 0);
        if (tr->engine != in->engine) return;
    }
    vt = ui_sound_engine_of(c);
    for (id = 0; id < (int)in->param_count && id < ENGINE_MAX_PARAMS; id++) {
        param_desc_t d;

        if (param_is_internal(vt, id)) continue;
        if (ui_sound_desc_for(c, id, &d) != 0) continue;
        ui_sound_param_changed(c, id, ui_sound_quantise(c, id, &d,
                                                        in->param[id]));
    }
    apply_env_ext(c, in->env_ext);
    if (ui_sound_s.ch_sinks.filter_set)
        ui_sound_s.ch_sinks.filter_set(ui_sound_s.ch_sinks.user, c->track,
                                       in->filter);
    if (ui_sound_s.ch_sinks.mod_set)
        ui_sound_s.ch_sinks.mod_set(ui_sound_s.ch_sinks.user, c->track,
                                    &in->mod);
    if (ui_sound_s.ch_sinks.ins_set) {
        int rc = ui_sound_s.ch_sinks.ins_set(ui_sound_s.ch_sinks.user, c->track,
                                             in->ins_type, in->ins_bypass,
                                             in->ins_p);
        if (rc < 0)
            ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "FX POOL FULL");
    }
    ui_sound_s.slot[c->track] = -1;
    ui_sound_s.xy_active[c->track] = 0;
    ui_sound_s.preset_active_idx[c->track] = (int16_t)carousel_idx;
    ui_sound_set_preset_chosen(c->track, 1);
}

/* Ask the main loop to write the bank (one deferred, atomic write; a store
 * and its rename coalesce).  The page says SAVING... until the write ends,
 * then `ok` or SD WRITE ERR (ui_sound_preset_save_poll). */
UI_SIZE static int lib_request_save(int bank, const char *ok)
{
    int rc = preset_lib_request_save(bank);

    if (rc != 0) {
        ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "%s",
                    rc == PRESET_LIB_ERR_NOT_LOADED ? "NO PRESET BANK"
                                                    : "SD WRITE ERR");
        ui_sound_s.save_wait_bank = -1;
        return rc;
    }
    ui_snprintf(ui_sound_s.save_ok_msg, sizeof ui_sound_s.save_ok_msg, "%s",
                ok);
    ui_sound_s.save_wait_bank = (int8_t)bank;
    ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "SAVING...");
    return 0;
}

void ui_sound_preset_save_poll(void)
{
    int st;

    if (ui_sound_s.save_wait_bank < 0) return;
    st = preset_lib_save_state(ui_sound_s.save_wait_bank);
    if (st == PRESET_SAVE_DONE) {
        ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "%s",
                    ui_sound_s.save_ok_msg);
        ui_sound_s.save_wait_bank = -1;
    } else if (st == PRESET_SAVE_ERR || st == PRESET_SAVE_IDLE) {
        ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "SD WRITE ERR");
        ui_sound_s.save_wait_bank = -1;
    }
}

UI_SIZE static void lib_preset_name_done(void *user, bool accepted,
                                         const char *text)
{
    const preset_record_t *cur;
    preset_record_t rec;
    int bank = ui_sound_s.lib_save_bank;
    int slot = ui_sound_s.lib_save_slot;

    (void)user;
    if (!accepted || !text || !text[0]) return;
    cur = preset_lib_get(bank, slot);
    if (!cur || !cur->used) return;
    rec = *cur;
    ui_snprintf(rec.name, sizeof rec.name, "%s", text);
    /* The store's write has not started while the name entry was open, so
     * this request joins it: one card write for store + name. */
    if (preset_lib_store_user(bank, slot, &rec) == 0) {
        char ok[24];

        ui_snprintf(ok, sizeof ok, "SAVED USR %02d",
                    slot - PRESET_LIB_FACTORY + 1);
        (void)lib_request_save(bank, ok);
    }
}

UI_SIZE static void preset_page_step(ui_ctx_t *c, int delta)
{
    int type = ui_sound_engine_type_of(c);
    int bank = preset_lib_bank_for_engine(type);
    int n = ui_sound_preset_carousel_count(bank);
    int cur;

    if (n < 1) n = 1;
    cur = ui_sound_s.preset_sel_idx[c->track];
    cur = (cur + delta) % n;
    if (cur < 0) cur += n;
    ui_sound_s.preset_sel_idx[c->track] = (int16_t)cur;
}

UI_SIZE static void preset_page_click(ui_ctx_t *c)
{
    int type = ui_sound_engine_type_of(c);
    int bank = preset_lib_bank_for_engine(type);
    int n = ui_sound_preset_carousel_count(bank);
    int idx = ui_sound_clamp_int(ui_sound_s.preset_sel_idx[c->track], 0,
                                 n > 0 ? n - 1 : 0);
    int slot = ui_sound_preset_carousel_slot(bank, idx);
    preset_record_t init_rec;
    const preset_record_t *rec;

    if (slot < 0) {
        preset_lib_make_init(type, &init_rec);
        rec = &init_rec;
    } else {
        rec = preset_lib_get(bank, slot);
        if (!rec || !rec->used) {
            ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "EMPTY SLOT");
            return;
        }
    }
    apply_preset_record(c, rec, idx);
    if (ui_sound_s.msg[0] == 0)
        ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "LOADED %s",
                    rec->name);
    if (ui_sound_page_count(c) > 2) {
        c->page = 2;
        c->hl = ui_sound_first_cell(c, 1);
    }
}

UI_SIZE static void preset_page_store(ui_ctx_t *c)
{
    int type = ui_sound_engine_type_of(c);
    int bank = preset_lib_bank_for_engine(type);
    int idx = ui_sound_s.preset_sel_idx[c->track];
    int slot = ui_sound_preset_carousel_slot(bank, idx);
    preset_record_t rec;
    const preset_record_t *old;
    char def_name[PRESET_LIB_NAME_MAX];
    char ok[24];

    if (bank < 0) return;
    if (track_is_gated(c)) {
        ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg,
                    "CHOOSE PRESET FIRST");
        return;
    }
    if (!preset_lib_bank_loaded(bank)) {
        ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "NO PRESET BANK");
        return;
    }
    if (slot < PRESET_LIB_FACTORY) {
        slot = preset_lib_first_free_user(bank);
        if (slot < 0) {
            ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg,
                        "USER BANK FULL");
            return;
        }
    }
    capture_preset_record(c, &rec);
    old = preset_lib_get(bank, slot);
    if (!old) return;
    if (old->used && old->name[0])
        ui_snprintf(def_name, sizeof def_name, "%s", old->name);
    else
        ui_snprintf(def_name, sizeof def_name, "USER %02d",
                    slot - PRESET_LIB_FACTORY + 1);
    ui_snprintf(rec.name, sizeof rec.name, "%s", def_name);
    if (preset_lib_store_user(bank, slot, &rec) == 0) {
        int n = ui_sound_preset_carousel_count(bank);
        int i;

        ui_snprintf(ok, sizeof ok, "SAVED USR %02d",
                    slot - PRESET_LIB_FACTORY + 1);
        if (lib_request_save(bank, ok) != 0) return;
        for (i = 0; i < n; i++) {
            if (ui_sound_preset_carousel_slot(bank, i) == slot) {
                ui_sound_s.preset_sel_idx[c->track] = (int16_t)i;
                ui_sound_s.preset_active_idx[c->track] = (int16_t)i;
                break;
            }
        }
        ui_sound_s.lib_save_bank = (int8_t)bank;
        ui_sound_s.lib_save_slot = (int16_t)slot;
        ui_textentry_open("PRESET NAME", def_name, 12,
                          UI_TEXT_CHARSET_LABEL, lib_preset_name_done, NULL);
        ui_textentry_set_validator(NULL, NULL, "");
    }
}

UI_SIZE static void preset_page_clear_user(ui_ctx_t *c)
{
    int type = ui_sound_engine_type_of(c);
    int bank = preset_lib_bank_for_engine(type);
    int slot = ui_sound_preset_carousel_slot(bank,
                                             ui_sound_s.preset_sel_idx[c->track]);
    char ok[24];

    if (bank < 0 || slot < PRESET_LIB_FACTORY ||
        !preset_lib_slot_used(bank, slot))
        return;
    if (!preset_lib_bank_loaded(bank)) {
        ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "NO PRESET BANK");
        return;
    }
    if (preset_lib_clear_user(bank, slot) == 0) {
        if (ui_sound_s.preset_active_idx[c->track] ==
            ui_sound_s.preset_sel_idx[c->track])
            ui_sound_s.preset_active_idx[c->track] = -1;
        ui_snprintf(ok, sizeof ok, "CLEARED USR %02d",
                    slot - PRESET_LIB_FACTORY + 1);
        (void)lib_request_save(bank, ok);
    }
}

/* --------------------------------------------------------------- keys --- */

static int pad_note(const ui_ctx_t *c, int row, int col)
{
    proj_track_t *tr = ui_sound_track_of(c);
    seq_scale_t scale;

    if (!tr) return -1;
    /* Every engine, drums included, gets the same full-size playable
     * keyboard: a drum track is one drum model, so the pads play its pitch. */
    seq_scale_init(&scale, c->p->scale_root, c->p->scale_type);
    return composer_scale_pad_note(&scale, 3, col, row);
}

/* --------------------------------------------------------------- entry --- */

void ui_sound_release_all(void)
{
    int r, col;

    if (!ui_sound_s.ready) return;
    for (r = 0; r < 8; r++) {
        for (col = 0; col < 16; col++) {
            int note = (int)ui_sound_s.held_note[r][col];

            if (note > 0 && ui_sound_s.note_sink)
                ui_sound_s.note_sink(ui_sound_s.sink_user,
                                     (int)ui_sound_s.held_track[r][col],
                                     note, 0, 0);
            ui_sound_s.held_note[r][col] = 0;
            ui_sound_s.held_track[r][col] = 0;
        }
    }
}

void ui_sound_enter(ui_ctx_t *c)
{
    int bank;

    if (!ui_sound_s.ready) ui_sound_reset();
    ui_sound_release_all();
    ui_sound_s.save_held = 0;
    ui_sound_s.save_used_pad = 0;
    ui_sound_s.store_slot = -1;
    ui_sound_s.preset_open = 0;
    ui_sound_s.choice_open = 0;
    ui_sound_s.msg[0] = 0;
    if (ui_sound_s.save_wait_bank >= 0) {
        ui_sound_preset_save_poll();
        if (ui_sound_s.save_wait_bank >= 0)
            ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "SAVING...");
    }
    ui_sound_s.name_track = -1;
    ui_sound_s.name_slot = -1;
    if (!c) return;
    if (c->track < 0 || c->track >= PROJ_TRACKS) {
        c->page = 0;
        c->hl = 1;
        return;
    }
    if (!ui_sound_s.engine_chosen[c->track]) {
        c->page = 0;
        c->hl = 1;
        return;
    }
    init_track_sound(c);
    bank = preset_lib_bank_for_engine(ui_sound_engine_type_of(c));
    if (bank < 0) {
        ui_sound_set_preset_chosen(c->track, 1);
        c->page = 1;
        c->hl = ui_sound_first_cell(c, 0);
    } else if (!ui_sound_s.preset_chosen[c->track]) {
        c->page = 1;
        c->hl = 1;
    } else {
        c->page = 2;
        c->hl = ui_sound_first_cell(c, 1);
    }
}

/* A frame page change (NEXT/PREV) cancels an open Rule E list; the list
 * used to stay on screen and the page key looked dead. */
void ui_sound_leave_choice(ui_ctx_t *c)
{
    ui_sound_s.choice_open = 0;
    ui_sound_s.preset_open = 0;
    if (c) ui_sample_rack_leave(c);
}

/* Is the Rule E list (or the preset browser) modal on the SOUND screen?  The
 * frame uses this to keep the takeover overlay away while a list is open: a
 * knob turn then moves the list's pick (ui_sound_knob), never edits behind
 * it. */
int ui_sound_choice_open(void)
{
    return ui_sound_s.choice_open || ui_sound_s.preset_open;
}

/* --------------------------------------------------------------- input --- */

void ui_sound_pad(ui_ctx_t *c, int row, int col, int vel, bool down)
{
    int note;

    if (!c || !c->p || col < 0 || col > 15 || row < 0 || row > 7) return;
    if (!ui_sound_s.ready) ui_sound_reset();
    if (c->track < 0 || c->track >= PROJ_TRACKS) return;
    if (down) ui_sound_s.msg[0] = 0;

    if (row < 2) {
        if (!down) return;
        if (ui_sound_s.save_held) ui_sound_s.save_used_pad = 1;
        if (track_is_gated(c)) {
            if (!ui_sound_s.save_held && ui_sound_slot_used(c->track, col)) {
                load_slot(c, col);
                ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg,
                            "SLOT %d LOADED", col + 1);
            }
            return;
        }
        if (ui_sound_s.save_held && c->shift) {
            memset(&ui_sound_bank[c->track][col], 0, sizeof ui_sound_bank[c->track][col]);
            if (ui_sound_s.slot[c->track] == col) ui_sound_s.slot[c->track] = -1;
            ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "SLOT %d CLEARED", col + 1);
        } else if (ui_sound_s.save_held) {
            store_slot(c, col);
            ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "SLOT %d STORED", col + 1);
        } else {
            load_slot(c, col);
            if (ui_sound_slot_used(c->track, col))
                ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "SLOT %d LOADED", col + 1);
        }
        return;
    }
    if (!down) {
        int htr = (int)ui_sound_s.held_track[row][col];

        note = (int)ui_sound_s.held_note[row][col];
        ui_sound_s.held_note[row][col] = 0;
        ui_sound_s.held_track[row][col] = 0;
        if (note > 0 && ui_sound_s.note_sink)
            ui_sound_s.note_sink(ui_sound_s.sink_user, htr, note, 0, 0);
        return;
    }
    if (track_is_gated(c)) return;
    note = pad_note(c, row, col);
    if (note < 0) return;
    if (vel < 1) vel = 1;
    if (vel > 127) vel = 127;
    ui_sound_s.held_note[row][col] = (uint8_t)note;
    ui_sound_s.held_track[row][col] = (uint8_t)c->track;
    if (ui_sound_s.note_sink) ui_sound_s.note_sink(ui_sound_s.sink_user, c->track, note, vel, 1);
}

static void move_highlight(ui_ctx_t *c, int delta, int by_page)
{
    (void)by_page;
    ui_sound_move_hl(c, delta);
}

/* ------------------------------------------------------- choice (rule E) --- */

/* The parameter on a cell of the current page (board cell = knob position).
 * Frame page 1 is the START page: it is the engine selector, so every cell
 * reads as the ENGINE cell and the encoder push/turn keep the board's
 * engine behaviour.  Pages 2.. are the banks. */
int ui_sound_cell_param_raw(const ui_ctx_t *c, int cell)
{
    if (c->page == 0) return SND_ENGINE;
    return ui_sound_cell_param(c, c->page - 1, cell);
}

/* Number of options in the highlighted cell's list, and one option's label.
 * The ENGINE cell lists engine names; a discrete parameter lists its integer
 * range.  Returns 0 when the cell is a plain number (no list). */
__attribute__((noinline)) int ui_sound_choice_count(const ui_ctx_t *c, int item)
{
    int id = ui_sound_cell_param_raw(c, item);
    param_desc_t d;

    if (id == SND_VOICES) return 2;
    if (id == SND_ENGINE) return composer_picker_engine_count();
    if (id == SND_XY) return 0;         /* continuous macro: no list */
    if (id == SND_ENV_TGT) return ui_sound_env_target_count_of(ui_sound_env_engine_of(c));
    if (id == SND_ENV_INV) return 2;
    if (id <= SND_ENV_A && id >= SND_RAND) return 0;  /* the ENV macros */
    if (ui_sound_desc_for(c, id, &d) != 0) return 0;
    if (!ui_sound_discrete_param(c, id, &d)) return 0;
    {
        int n = (int)(d.max - d.min + 0.5f) + 1;

        return (n > 0 && n <= 32) ? n : 0;
    }
}

__attribute__((noinline)) void ui_sound_choice_label(const ui_ctx_t *c, int item, int idx, char *out,
                         size_t cap)
{
    int id = ui_sound_cell_param_raw(c, item);
    param_desc_t d;

    out[0] = '\0';
    if (id == SND_VOICES) {
        ui_snprintf(out, cap, "%s", idx ? "MONO" : "POLY");
        return;
    }
    if (id == SND_ENGINE) {
        int et = composer_picker_engine_at(idx);
        const char *n = composer_engine_display_name(et);

        ui_sound_upper_name(n, out, cap);
        return;
    }
    if (id == SND_ENV_TGT) {
        if (idx >= 0 && idx < ui_sound_env_target_count_of(ui_sound_env_engine_of(c)))
            ui_snprintf(out, cap, "%s",
                        ui_sound_env_target_name_of(ui_sound_env_engine_of(c), idx));
        return;
    }
    if (id == SND_ENV_INV) {
        ui_snprintf(out, cap, "%s", idx ? "ON" : "OFF");
        return;
    }
    if (ui_sound_desc_for(c, id, &d) != 0) return;
    {
        proj_track_t *tr = ui_sound_track_of(c);
        int v = (int)(d.min + 0.5f) + idx;

        if (tr && d.name) {
            if (ui_sound_drum_engine((int)tr->engine)) {
                if (strcmp(d.name, "model") == 0 && idx >= 0 &&
                    idx < DRUM_MODEL_COUNT) {
                    ui_snprintf(out, cap, "%s", drum_models[idx].id_name);
                    return;
                }
                if (strcmp(d.name, "trig") == 0) {
                    static const char *const tm[3] = {
                        "ONE-SHOT", "GATE", "CHOKE"
                    };

                    if (idx >= 0 && idx < 3) {
                        ui_snprintf(out, cap, "%s", tm[idx]);
                        return;
                    }
                }
            } else if ((int)tr->engine == ui_sound_fm_id() &&
                       strcmp(d.name, "algorithm") == 0) {
                ui_snprintf(out, cap, "ALG %d", v + 1);
                return;
            } else if ((int)tr->engine == ui_sound_smp_id()) {
                if (strcmp(d.name, "slice") == 0 ||
                    strcmp(d.name, "slice_sel") == 0) {
                    if (v <= 0) ui_snprintf(out, cap, "OFF");
                    else ui_snprintf(out, cap, "SL %d", v);
                    return;
                }
                if (strcmp(d.name, "slice_mode") == 0) {
                    ui_snprintf(out, cap, "%s", v ? "SLICE" : "NOTE MAP");
                    return;
                }
                if (strcmp(d.name, "reverse") == 0) {
                    ui_snprintf(out, cap, "%s", v ? "REV" : "FWD");
                    return;
                }
                if (strcmp(d.name, "loop_mode") == 0) {
                    static const char *const lm[3] = { "OFF", "FWD", "P-PONG" };

                    ui_snprintf(out, cap, "%s",
                                lm[ui_sound_clamp_int(v, 0, 2)]);
                    return;
                }
                if (strcmp(d.name, "auto_slice") == 0) {
                    static const char *const cs[5] = {
                        "OFF", "4 EQ", "8 EQ", "16 EQ", "TRANS"
                    };

                    ui_snprintf(out, cap, "%s",
                                cs[ui_sound_clamp_int(v, 0, 4)]);
                    return;
                }
                if (strcmp(d.name, "eco") == 0) {
                    ui_snprintf(out, cap, "%s", v ? "ECO 9.5k" : "FULL 44k");
                    return;
                }
                if (strcmp(d.name, "choke") == 0) {
                    if (v <= 0) ui_snprintf(out, cap, "OFF");
                    else ui_snprintf(out, cap, "GRP %d", v);
                    return;
                }
                if (strcmp(d.name, "stereo") == 0) {
                    ui_snprintf(out, cap, "%s", v ? "STEREO" : "MONO");
                    return;
                }
            }
        }
        if (ui_sound_enum_legend(d.unit, v, out, cap)) {
            char tmp[24];

            ui_snprintf(tmp, sizeof tmp, "%s", out);
            ui_sound_upper_name(tmp, out, cap);
            return;
        }
        ui_snprintf(out, cap, "%d", v);
    }
}

static __attribute__((noinline)) void choice_commit(ui_ctx_t *c, int item, int idx)
{
    int id = ui_sound_cell_param_raw(c, item);

    if (id == SND_VOICES) {
        proj_track_t *tr = ui_sound_track_of(c);

        if (tr) {
            tr->voice_mode = (uint8_t)(idx ? 1 : 0);
            if (ui_sound_s.voice_sink) ui_sound_s.voice_sink(ui_sound_s.voice_user, c->track,
                                           tr->voice_mode);
            ui_sound_s.slot[c->track] = -1;
            ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "VOICES %s",
                        idx ? "MONO" : "POLY");
        }
        return;
    }
    if (id == SND_ENGINE) {
        set_engine(c, composer_picker_engine_at(idx));
        return;
    }
    if (id == SND_ENV_TGT) {
        int eng = ui_sound_env_engine_of(c);
        int n = ui_sound_env_target_count_of(eng);
        int t = ui_sound_clamp_int(idx, 0, n > 0 ? n - 1 : 0);

        ui_sound_s.env_tgt[c->track] = (uint8_t)t;
        if (eng == ENV_SMP) ui_sound_smp_env_push(c, t);
        return;
    }
    if (id == SND_ENV_INV) {
        proj_track_t *tr = ui_sound_track_of(c);
        int type = tr ? (int)tr->engine : -1;
        int tgt = ui_sound_s.env_tgt[c->track];
        int pid = ui_sound_env_field_param(type, tgt, ENVX_INVERT);
        float v = idx ? 1.0f : 0.0f;

        if (pid >= 0) {
            int smp = ui_sound_env_engine_of(c) == ENV_SMP;

            if (smp) ui_sound_smp_env_push(c, tgt);
            ui_sound_param_changed(c, pid, v);
            if (smp) ui_sound_smp_param_to_table(c, tgt, ENVX_INVERT, pid);
            return;
        }
        composer_undo_push_track(c->track, 0u, "ENV");
        ui_sound_env_ext_set(c, tgt, ENVX_INVERT, v);
        ui_sound_env_commit(c);
        return;
    }
    if (id < 0) return;
    {
        param_desc_t d;

        if (ui_sound_desc_for(c, id, &d) == 0) {
            float old = ui_sound_value(c, id);

            ui_sound_param_changed(c, id, ui_sound_quantise(c, id, &d,
                                          d.min + (float)idx));
            ui_sound_fm_param_edited(c, id);
            ui_sound_drum_param_edited(c, id, old);
        }
    }
}

static __attribute__((noinline)) int choice_current(const ui_ctx_t *c, int item)
{
    int id = ui_sound_cell_param_raw(c, item);
    param_desc_t d;

    if (id == SND_VOICES) {
        proj_track_t *tr = ui_sound_track_of(c);

        return tr ? (int)tr->voice_mode : 0;
    }
    if (id == SND_ENGINE) {
        proj_track_t *tr = ui_sound_track_of(c);

        return tr ? composer_picker_engine_index(tr->engine) : 0;
    }
    if (id == SND_ENV_TGT) return ui_sound_s.env_tgt[c->track];
    if (id == SND_ENV_INV) {
        proj_track_t *tr = ui_sound_track_of(c);
        int type = tr ? (int)tr->engine : -1;
        int tgt = ui_sound_s.env_tgt[c->track];
        int pid = ui_sound_env_field_param(type, tgt, ENVX_INVERT);
        float v = (pid >= 0) ? ui_sound_value(c, pid)
                             : ui_sound_env_ext_get(c, tgt, ENVX_INVERT);

        return v >= 0.5f ? 1 : 0;
    }
    if (id < 0) return 0;
    if (ui_sound_desc_for(c, id, &d) != 0) return 0;
    return (int)(ui_sound_value(c, id) - d.min + 0.5f);
}

void ui_sound_button(ui_ctx_t *c, int btn, bool down)
{
    if (!c) return;
    /* Save is a held modifier.  Keep it held across Shift so Save+Shift+pad
     * can clear a quick-slot (sound-15); any other button ends it. */
    if (btn != UI_BTN_SAVE && btn != UI_BTN_SHIFT) {
        ui_sound_s.save_held = 0;
        ui_sound_s.save_used_pad = 0;
    }
    if (down && btn != UI_BTN_FILL) ui_sound_s.msg[0] = 0;
    if (ui_sound_engine_type_of(c) == ui_sound_smp_id() && c->page == 1) {
        /* The TAPE RACK page owns every button (the knobs sleep). */
        ui_sample_rack_button(c, btn, down);
        return;
    }
    if (ui_sound_is_preset_page(c) && !ui_sound_s.preset_open &&
        !ui_sound_s.choice_open) {
        if (btn == UI_BTN_SAVE) {
            if (down) {
                ui_sound_s.save_held = 1;
                ui_sound_s.save_used_pad = 0;
            } else {
                int was = ui_sound_s.save_held && !ui_sound_s.save_used_pad;

                ui_sound_s.save_held = 0;
                ui_sound_s.save_used_pad = 0;
                if (was) preset_page_store(c);
            }
            return;
        }
        if (btn == UI_BTN_A && down) {
            if (c->shift) {
                if (c->playing || (c->play && c->play->running)) {
                    ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg,
                                "STOP TO CHANGE ENGINE");
                } else {
                    c->page = 0;
                    c->hl = 1;
                }
            } else {
                preset_page_step(c, -1);
            }
            return;
        }
        if (btn == UI_BTN_B && down) {
            preset_page_step(c, 1);
            return;
        }
        if (btn == UI_BTN_ENC && down) {
            if (c->shift) preset_page_store(c);
            else preset_page_click(c);
            return;
        }
        if (btn == UI_BTN_FILL && down) {
            if (c->shift) {
                preset_page_clear_user(c);
                return;
            }
            if (track_is_gated(c)) return;
        }
    }
    if (ui_sound_s.preset_open) {
        if (btn == UI_BTN_SAVE) {
            ui_sound_s.save_held = down ? 1 : 0;
            return;
        }
        if (btn == UI_BTN_FILL) {
            if (down) ui_sound_s.preset_open = 0;
            return;
        }
        if (btn == UI_BTN_A && down) {
            ui_sound_s.preset_sel = (ui_sound_s.preset_sel + UI_SOUND_SLOTS - 1) % UI_SOUND_SLOTS;
            return;
        }
        if (btn == UI_BTN_B && down) {
            ui_sound_s.preset_sel = (ui_sound_s.preset_sel + 1) % UI_SOUND_SLOTS;
            return;
        }
        if (btn == UI_BTN_COPY && down) {
            if (c->shift) {
                if (ui_sound_s.undo_valid) {
                    apply_sound(c, &ui_sound_s.undo_sound, -1);
                    ui_sound_s.undo_valid = 0;
                    ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "UNDO LOAD");
                    ui_sound_s.preset_open = 0;
                }
                return;
            }
            if (ui_sound_slot_used(c->track, ui_sound_s.preset_sel)) {
                ui_sound_s.name_track = c->track;
                ui_sound_s.name_slot = ui_sound_s.preset_sel;
                ui_textentry_open("RENAME PRESET",
                                  ui_sound_slot_name(c->track, ui_sound_s.preset_sel),
                                  8, UI_TEXT_CHARSET_LABEL,
                                  preset_name_done, NULL);
                ui_textentry_set_validator(NULL, NULL, "");
            }
            return;
        }
        if (btn == UI_BTN_ENC && down) {
            if (c->shift) {
                store_slot(c, ui_sound_s.preset_sel);
                ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "SLOT %d STORED",
                            ui_sound_s.preset_sel + 1);
            } else {
                load_slot(c, ui_sound_s.preset_sel);
                if (ui_sound_slot_used(c->track, ui_sound_s.preset_sel))
                    ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "SLOT %d LOADED",
                                ui_sound_s.preset_sel + 1);
            }
            return;
        }
        return;
    }
    switch (btn) {
    case UI_BTN_SAVE:
        ui_sound_s.save_held = down ? 1 : 0;
        break;
    case UI_BTN_A:
        if (!down) break;
        if (ui_sound_s.choice_open) {
            int n = ui_sound_choice_count(c, ui_sound_s.choice_item);

            ui_sound_s.choice_pending = ui_sound_clamp_int(ui_sound_s.choice_pending - 1, 0,
                                         n > 0 ? n - 1 : 0);
        } else if (c->shift) {
            if (c->playing || (c->play && c->play->running)) {
                ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg,
                            "STOP TO CHANGE ENGINE");
            } else {
                c->page = 0;
                c->hl = ui_sound_first_cell(c, 0);
            }
        } else {
            move_highlight(c, -1, 0);
        }
        break;
    case UI_BTN_B:
        if (!down) break;
        if (ui_sound_s.choice_open) {
            int n = ui_sound_choice_count(c, ui_sound_s.choice_item);

            ui_sound_s.choice_pending = ui_sound_clamp_int(ui_sound_s.choice_pending + 1, 0,
                                         n > 0 ? n - 1 : 0);
        } else {
            move_highlight(c, 1, c->shift != 0);
        }
        break;
    case UI_BTN_COPY: {
        proj_track_t *tr = ui_sound_track_of(c);

        if (down && tr && ui_sound_engine_chosen(c->track)) {
            capture_sound(c, &ui_sound_s.clip_sound);
            ui_sound_s.clip_valid = 1;
            ui_sound_s.clip_track = c->track;
            ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "SOUND COPIED");
        }
        break;
    }
    case UI_BTN_PASTE: {
        proj_track_t *tr = ui_sound_track_of(c);

        if (down && tr && ui_sound_s.clip_valid &&
            ui_sound_engine_chosen(c->track)) {
            apply_sound(c, &ui_sound_s.clip_sound, -1);
            if (tr->engine == ui_sound_s.clip_sound.engine)
                ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg,
                            "SOUND PASTED");
        }
        break;
    }
    case UI_BTN_FILL:
        if (down) {
            if (ui_sound_s.choice_open) {
                ui_sound_s.choice_open = 0;      /* Fill cancels a choice list */
            } else if (ui_sound_engine_chosen(c->track)) {
                ui_sound_s.preset_open = 1;      /* Fill opens the preset browser */
                ui_sound_s.preset_sel = (ui_sound_s.slot[c->track] >= 0) ? ui_sound_s.slot[c->track] : 0;
            }
        }
        break;
    case UI_BTN_ENC: {
        int id;
        param_desc_t d;
        int n;

        if (!down) break;
        if (ui_sound_s.choice_open) {
            /* Confirm the pending option. */
            choice_commit(c, ui_sound_s.choice_item, ui_sound_s.choice_pending);
            ui_sound_s.choice_open = 0;
            break;
        }
        id = ui_sound_cell_param_raw(c, c->hl);
        if (c->shift) {
            if (!ui_sound_engine_chosen(c->track)) break;
            if (id == SND_ENGINE || id == SND_EMPTY || id == SND_BLANK) {
                /* Shift+push on the engine selector (START page) or an
                 * empty/blank cell: initialise the whole sound. */
                const engine_vtable_t *vt = ui_sound_engine_of(c);

                if (vt) {
                    composer_undo_push_track(c->track, 0u, "SOUND INIT");
                    ui_sound_s.xy_active[c->track] = 0;     /* the sound is reset */
                    for (int i = 0; i < (int)vt->param_count; i++) {
                        const engine_param_info_t *pi = &vt->param_info[i];

                        if (pi->id < ENGINE_MAX_PARAMS &&
                            !param_is_internal(vt, pi->id))
                            ui_sound_param_changed(c, pi->id, pi->def);
                    }
                    if (ui_sound_engine_type_of(c) == ui_sound_fm_id())
                        fm_env_reset(c->track);
                    else if (ui_sound_engine_type_of(c) == ui_sound_wt_id())
                        wt_env_reset(c->track);
                    else if (ui_sound_engine_type_of(c) == ui_sound_smp_id()) {
                        smp_env_reset(c->track);
                        ui_sound_smp_env_push(c, ui_sound_s.env_tgt[c->track]);
                    }
                    if (ui_sound_env_engine_of(c) != ENV_NONE) ui_sound_env_commit(c);
                    ui_sound_s.slot[c->track] = -1;
                    ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg, "SOUND INIT");
                }
            } else if (id == SND_VOICES) {
                composer_undo_push_track(c->track, 0u, "VOICES");
                choice_commit(c, c->hl, 0);
            } else if (id == SND_XY) {
                composer_undo_push_track(c->track, 0u, "XY");
                ui_sound_fm_xy_reset(c);
            } else if ((id <= SND_ENV_A && id >= SND_ENV_R) ||
                       (id <= SND_ENV_PRE && id >= SND_ENV_INV) ||
                       id == SND_ENV_VEL) {
                ui_sound_env_reset_cell(c, id);
            } else if (ui_sound_desc_for(c, id, &d) == 0) {
                /* Shift+push resets the highlighted value. */
                float old = ui_sound_value(c, id);

                ui_sound_param_changed(c, id, d.def);
                ui_sound_fm_param_edited(c, id);
                ui_sound_drum_param_edited(c, id, old);
            }
            break;
        }
        if (c->page == 0) {
            if (c->track >= 0 && c->track < PROJ_TRACKS &&
                !ui_sound_s.engine_chosen[c->track]) {
                int type = composer_picker_engine_at(ui_sound_s.engine_sel_idx[c->track]);

                set_engine(c, type);
                if (ui_sound_s.engine_chosen[c->track]) {
                    c->page = 1;
                    c->hl = (preset_lib_bank_for_engine(type) >= 0)
                                ? 1 : ui_sound_first_cell(c, 0);
                }
            } else if (ui_sound_page_count(c) > 1) {
                c->page = 1;
                c->hl = ui_sound_first_cell(c, 0);
            }
            break;
        }
        n = ui_sound_choice_count(c, c->hl);
        if (n > 0) {
            ui_sound_s.choice_open = 1;
            ui_sound_s.choice_item = c->hl;
            ui_sound_s.choice_pending = choice_current(c, c->hl);
        }
        /* A plain number does nothing on push (rule E). */
        break;
    }
    case UI_BTN_PAGE_UP:
        /* The board sends PAGE_UP for Shift+A: back to bank 1. */
        if (down) {
            if (c->playing || (c->play && c->play->running)) {
                ui_snprintf(ui_sound_s.msg, sizeof ui_sound_s.msg,
                            "STOP TO CHANGE ENGINE");
            } else {
                c->page = 0;
                c->hl = ui_sound_first_cell(c, 0);
            }
        }
        break;
    case UI_BTN_PAGE_DOWN:
        /* Shift+B is not a SOUND page jump. */
        break;
    default:
        break;
    }
}

static int tr_voice_other(const ui_ctx_t *c)
{
    proj_track_t *tr = ui_sound_track_of(c);

    return tr ? (tr->voice_mode ? 0 : 1) : 0;
}

void ui_sound_encoder(ui_ctx_t *c, int delta)
{
    int id;

    if (!c || delta == 0) return;
    if (ui_sound_engine_type_of(c) == ui_sound_smp_id() && c->page == 1) {
        /* The TAPE RACK page: the turn slides the cartridge row. */
        ui_sample_rack_encoder(c, delta);
        return;
    }
    if (ui_sound_s.preset_open) {
        ui_sound_s.preset_sel = (ui_sound_s.preset_sel + delta) % UI_SOUND_SLOTS;
        if (ui_sound_s.preset_sel < 0) ui_sound_s.preset_sel += UI_SOUND_SLOTS;
        return;
    }
    if (ui_sound_s.choice_open) {
        int n = ui_sound_choice_count(c, ui_sound_s.choice_item);

        ui_sound_s.choice_pending = ui_sound_clamp_int(ui_sound_s.choice_pending + delta,
                                     0, n > 0 ? n - 1 : 0);
        return;
    }
    if (ui_sound_is_preset_page(c)) {
        preset_page_step(c, c->shift ? delta * 8 : delta);
        return;
    }
    if (c->page == 0) {
        /* START page: the turn only slides the engine list.  When the track
         * has no engine yet, browse engine_sel_idx without assigning until PUSH;
         * once assigned, turning switches via set_engine like before. */
        proj_track_t *tr = ui_sound_track_of(c);
        int n = composer_picker_engine_count();
        int p;

        if (!tr || n < 1) return;
        if (c->track >= 0 && c->track < PROJ_TRACKS &&
            !ui_sound_s.engine_chosen[c->track]) {
            p = ((int)ui_sound_s.engine_sel_idx[c->track] + delta) % n;
            if (p < 0) p += n;
            ui_sound_s.engine_sel_idx[c->track] = (int8_t)p;
            return;
        }
        p = composer_picker_engine_index(tr->engine);
        p = (p + delta) % n;
        if (p < 0) p += n;
        set_engine(c, composer_picker_engine_at(p));
        return;
    }
    if (ui_sound_cell_param_raw(c, c->hl) == SND_ENGINE) {
        proj_track_t *tr = ui_sound_track_of(c);
        int n = composer_picker_engine_count();
        int p;

        if (!tr || n < 1) return;
        /* Turn browses.  The first detent opens the Rule E list on the
         * current engine and moves the pending pick; PUSH confirms.  The
         * old code called set_engine() on every detent, so one bump
         * replaced the track's whole sound. */
        if (ui_sound_s.choice_open && ui_sound_s.choice_item == c->hl) {
            p = ui_sound_s.choice_pending;
        } else {
            ui_sound_s.choice_open = 1;
            ui_sound_s.choice_item = c->hl;
            p = composer_picker_engine_index(tr->engine);
        }
        p = (p + delta) % n;
        if (p < 0) p += n;
        ui_sound_s.choice_pending = p;
        return;
    }
    id = ui_sound_cell_param_raw(c, c->hl);
    if (id == SND_VOICES) {
        choice_commit(c, c->hl, tr_voice_other(c));
        return;
    }
    if (id == SND_XY) {
        ui_sound_fm_xy_step(c, delta, c->shift != 0);
        return;
    }
    if (id == SND_ENV_TGT) {
        ui_sound_env_tgt_step(c, delta);
        return;
    }
    if (id == SND_ENV_A || id == SND_ENV_D || id == SND_ENV_S ||
        id == SND_ENV_R) {
        static const int fld[4] = { ENVX_A, ENVX_D, ENVX_S, ENVX_R };

        ui_sound_env_field_step(c, ui_sound_s.env_tgt[c->track],
                       fld[SND_ENV_A - id], delta, c->shift != 0);
        return;
    }
    if (id <= SND_ENV_PRE && id >= SND_ENV_STR) {
        ui_sound_env_field_step(c, ui_sound_s.env_tgt[c->track], ui_sound_env_cell_field(c, id), delta,
                       c->shift != 0);
        return;
    }
    if (id == SND_ENV_INV) {
        ui_sound_env_field_step(c, ui_sound_s.env_tgt[c->track], ENVX_INVERT, delta,
                       c->shift != 0);
        return;
    }
    if (id == SND_ENV_VEL) {
        ui_sound_env_vel_step(c, ui_sound_clamp_int(c->hl - 10, 0, 3), delta,
                     c->shift != 0);
        return;
    }
    if (id == SND_RAND) {
        ui_sound_env_random_step(c, delta);
        return;
    }
    if (id >= 0 && id == ui_sound_smp_param(c, "sample")) {
        ui_sound_smp_slot_step(c, id, delta);
        return;
    }
    if (id >= 0) ui_sound_step_value(c, id, delta, c->shift != 0);
}

/* The clicky screen encoder edits the highlighted cell, the way the printed
 * knobs edit theirs.  This answers 1 when a turn on that cell is a board
 * value edit that should arm the frame's value takeover: page 1 (START) is
 * the engine selector, the sample rack page slides the cartridge row, and
 * an open Rule E / preset menu is navigation, not a value.  Real parameters
 * and the virtual cells the overlays match (X/Y, the ENV rows, RANDOM) all
 * qualify; a blank cell never does.  The frame adds its own screen checks
 * (mode, overlays, perform, held track pad). */
int ui_sound_encoder_takeover_cell(const ui_ctx_t *c, int cell)
{
    int id;

    if (!c || cell < 0 || cell >= 15) return 0;
    if (c->page <= 0) return 0;
    if (ui_sound_s.preset_open || ui_sound_s.choice_open) return 0;
    if (ui_sound_is_preset_page(c)) return 0;
    if (ui_sound_engine_type_of(c) == ui_sound_smp_id() && c->page == 1) return 0;
    id = ui_sound_cell_param_raw(c, cell);
    if (id >= 0) return 1;
    if (id == SND_XY) return 1;
    return id <= SND_ENV_TGT && id >= SND_RAND;
}

int ui_sound_cell_is_choice(const ui_ctx_t *c, int cell)
{
    if (!c || cell < 0 || cell >= 15 || c->page <= 0) return 0;
    return ui_sound_choice_count(c, cell) > 0 ? 1 : 0;
}


int ui_sound_knob(ui_ctx_t *c, int knob, int delta, int shift)
{
    int id;

    if (!c || knob < 0 || knob >= 15 || delta == 0) return 0;
    /* The Rule E list is modal: while it is open a knob turn moves its pick,
     * exactly like the encoder, instead of editing the value behind it.
     * Editing behind the list used to change the drum MODEL (and fire its
     * full-page overlay) while the list stayed on screen with the same
     * labels, so once the overlay expired the panel held a stale modal
     * frame and stopped updating. */
    if (ui_sound_s.choice_open) {
        int n = ui_sound_choice_count(c, ui_sound_s.choice_item);

        ui_sound_s.choice_pending = ui_sound_clamp_int(ui_sound_s.choice_pending + delta, 0,
                                     n > 0 ? n - 1 : 0);
        c->hl = (int8_t)knob;
        return 1;
    }
    if (c->page <= 0) return 0;                 /* START page: no board */
    if (ui_sound_is_preset_page(c)) return 0;   /* PRESETS page: knobs sleep */
    if (track_is_gated(c)) return 0;            /* gated until preset chosen */
    if ((knob == 0 || knob == 5) &&
        !sound_all15_bank(c, c->page - 1))
        return 0;                               /* frame's VOL / TEMPO */
    id = ui_sound_cell_param(c, c->page - 1, knob);
    if (id == SND_VOICES) {
        choice_commit(c, knob, tr_voice_other(c));
        c->hl = (int8_t)knob;
        return 1;
    }
    if (id == SND_XY) {
        ui_sound_fm_xy_step(c, delta, shift != 0);
        c->hl = (int8_t)knob;
        return 1;
    }
    if (id == SND_ENV_TGT) {
        ui_sound_env_tgt_step(c, delta);
        c->hl = (int8_t)knob;
        return 1;
    }
    if (id == SND_ENV_A || id == SND_ENV_D || id == SND_ENV_S ||
        id == SND_ENV_R) {
        static const int fld[4] = { ENVX_A, ENVX_D, ENVX_S, ENVX_R };

        ui_sound_env_field_step(c, ui_sound_s.env_tgt[c->track],
                       fld[SND_ENV_A - id], delta, shift != 0);
        c->hl = (int8_t)knob;
        return 1;
    }
    if (id <= SND_ENV_PRE && id >= SND_ENV_STR) {
        ui_sound_env_field_step(c, ui_sound_s.env_tgt[c->track], ui_sound_env_cell_field(c, id), delta,
                       shift != 0);
        c->hl = (int8_t)knob;
        return 1;
    }
    if (id == SND_ENV_INV) {
        ui_sound_env_field_step(c, ui_sound_s.env_tgt[c->track], ENVX_INVERT, delta,
                       shift != 0);
        c->hl = (int8_t)knob;
        return 1;
    }
    if (id == SND_ENV_VEL) {
        ui_sound_env_vel_step(c, ui_sound_clamp_int(knob - 10, 0, 3), delta, shift != 0);
        c->hl = (int8_t)knob;
        return 1;
    }
    if (id == SND_RAND) {
        ui_sound_env_random_step(c, delta);
        c->hl = (int8_t)knob;
        return 1;
    }
    if (id >= 0 && id == ui_sound_smp_param(c, "sample")) {
        ui_sound_smp_slot_step(c, id, delta);
        c->hl = (int8_t)knob;
        return 1;
    }
    if (id < 0) return 0;                       /* ENGINE/empty: encoder only */
    ui_sound_step_value(c, id, delta, shift != 0);
    c->hl = (int8_t)knob;
    return 1;
}

/* The ENVELOPES page: the second board page of the FM and wavetable
 * engines (bank index 1, page 3 of the SOUND window) and the sample engine's
 * SHAPE & ENV (bank 2, page 4).  All of them own all fifteen physical knobs.
 * Like ui_sound_core_page() this only answers the page; the caller owns the
 * mode and overlay checks. */

int ui_sound_core_page(const ui_ctx_t *c)
{
    if (!c) return 0;
    /* Both sample boards own all fifteen knobs (pages 3 and 4). */
    if (smp_page_bank(c, c->page - 1)) return 1;
    if (c->page == 2) return sound_core_bank(c, 1);
    /* Both drum boards own all fifteen knobs (CORE on page 3, DYNAMICS on
     * page 4), so the frame frees K0/K5 on either. */
    if (c->page == 3) return drum_dyn_bank(c, 2);
    return 0;
}


/* Is the printed knob's cell a DISCRETE engine parameter (a selector)?
 * Discrete selectors have no meaningful physical knob position, so the
 * frame's soft-takeover pickup would read as a dead knob: turning it
 * must step the table at the first detent instead (app_knobs.c asks). */
int ui_sound_knob_discrete(const ui_ctx_t *c, int knob)
{
    proj_track_t *tr = ui_sound_track_of(c);
    const engine_param_info_t *pi;
    int id;

    if (!c || !tr || knob < 0 || knob >= 15 || c->page <= 0) return 0;
    id = ui_sound_cell_param(c, c->page - 1, knob);
    /* The ENV page's TARGET is a selector with no meaningful pot position:
     * like ALGORITHM or PARTIALS it must step at the first detent.  The
     * RANDOMIZER is an action whose readout is not a pot position either,
     * so it must not wait for a pickup. */
    if (id == SND_ENV_TGT || id == SND_RAND || id == SND_VOICES ||
        id == SND_ENV_INV) return 1;
    if (id < 0) return 0;
    pi = engine_param_info((int)tr->engine, id);
    if (pi && pi->kind == ENGINE_PARAM_DISCRETE) return 1;
    /* FM ratios (0.25..16x) and semitone tune params ("st") snap to a
     * rational/musical grid on normal turns, so shape them like stepped
     * controls instead of accelerating past target values. */
    if (pi && pi->unit) {
        if (strcmp(pi->unit, "st") == 0 || strcmp(pi->unit, "semitone") == 0)
            return 1;
        if (strcmp(pi->unit, "x") == 0 &&
            pi->min >= 0.24f && pi->min <= 0.26f &&
            pi->max >= 15.9f && pi->max <= 16.1f)
            return 1;
    }
    /* The drum RANDOMIZER is a seed step, not a pot: one detent is one
     * integer step, never a soft-takeover wait. */
    if (ui_sound_drum_engine(ui_sound_engine_type_of(c)) && id == DRUM_PARAM_RAND) return 1;
    return 0;
}

/* The board as knob slots, for the frame's slot strip and the takeover.
 * The START page has no board, so the knobs stay blank there.  The
 * sample engine's RACK page sleeps all fifteen too (encoder and buttons
 * only). */
void ui_sound_knob_map(const ui_ctx_t *c, ui_knob_slot_t out[15])
{
    if (!c || c->page == 0) {
        ui_knob_slot_init15(out);
        return;
    }
    ui_sound_board_build(c);
    if (c->page - 1 >= ui_sound_bd.banks) {
        ui_knob_slot_init15(out);
        return;
    }
    ui_sound_board_slots(c, out);
}


/* The whole SOUND screen: the firmware header, the bank sub-header and the
 * 3x5 rotary-dial board. */
