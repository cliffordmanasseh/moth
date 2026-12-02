# apps/composer — the Moth firmware application

This directory is the Play application: the main loop, the execution
contexts, every screen and the board build.  The DSP engines, sequencer,
project model and UI toolkit it drives live in the plain-C11 folders at the
repository root (`engine/`, `seq/`, `model/`, `rt/`, `fx/`, `ui/`); only this
directory talks to libplay (`sdk/`).

## Folders

| Folder | What lives there |
|---|---|
| `core/` | Firmware entry point and board glue. `main.c` (audio callback, sequencer pump, main loop), `control_pendsv.c` (sequencer control context), the `app_*.c` modules split out of the main loop (input dispatch, knobs, LEDs, screen plumbing, SD card, samples, FX glue), boot order and splash, MIDI and USB syslog, the encoder filter, the build ABI stamps and `version.h`. `composer_internal.h` is the shared header for these files only. |
| `frame/` | The page frame every screen sits in. `ui_mode.*` (the contract between the frame and a screen), `frame_nav.*` (PREV/NEXT page navigation), `ui_knobs.*` (the 15-knob 3x5 board), `ui_popup.*` (the knob value popup), `ui_textentry.*` (the QWERTY overlay), `ui_cmd.*` (the one way a screen changes transport state), `ui_shift.h`. |
| `pages/` | One screen per file (or file group). SOUND (`ui_sound*.c`), FILTER, FX (`ui_fxpage.c`), MOD, SESSION/SONG, PROJECTS, SETTINGS, the TAPE RACK sample loader, and the STEP/GEN boards (`step_lane_page.c`, `gen_board*.c`). |
| `control/` | App state between the screens and the model/sequencer/engines. `mapping.*` (pads, modes, key and scale maps), `step_lane.*` and `step_play.*` (the STEP lane model and its playback), `session_view.*` and `mod_view.*` (read-only views plus the command sinks), `mod_audio.*` (block-rate MOD application) and `presets.*` (factory sounds, generated). |
| `patch/` | Patch helpers the SOUND pages call: the per-engine randomizers (`fm_random`, `wt_random`, `smp_random`), page-wide RANDOMIZE/MUTATE (`randomize*.c`) and the FM X/Y macro (`fm_xy`). |

`Makefile` builds the board image and the PC simulator; `app.ld` is the app
link script (it places the hot DSP code in SRAM_L).

Headers are included by bare name (`#include "ui_mode.h"`).  Every folder
above is on the include path of both this Makefile and the top-level host
Makefile, so a file can move between folders without touching its includes.
A new folder must be added to `COMPOSER_DIRS` in both Makefiles.

## Building

From the repository root (see the top-level README for the toolchain):

```
make -C apps/composer PLAY=1 IMAGE_NAME=<tag> image   # build/<tag>_p0_0xb1000.ppf
make -C apps/composer sim                            # PC simulator
tools/gates.sh <tag>                                 # build + release gates
```

Optimisation is chosen per object: everything on the audio callback, the DSP
kernels and the per-block sequencer path builds at `-O3`; UI and other cold
code builds at `-Os` to fit the 0xB1000-byte app window (`SIZE_OPT_OBJ` and
`COLD_APP` in the Makefile pick those objects by file name).

### Diagnostic image

`make P2_DEFINES="-DP2_DIAG=1" image` builds a test image: it starts the
demo at boot, stops playback on a CPU overload and toggles FX bypass on a
1.5 s Shift hold (with `UI_FONT_DIAG=1` it also shows the font load status
on the REST page).  Run
`make clean` first when switching between this and the release image.

### Seamless project switch (`CUE`)

While playing, the PROJECTS page offers `CUE` to load the selected project
in the background and swap at the next bar without stopping transport or
muting audio. Undo is not supported for a cued switch in v1.
