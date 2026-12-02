#ifndef COMPOSER_SIM_HARNESS_H
#define COMPOSER_SIM_HARNESS_H

/* Simulator-only test harness (SIM_BUILD).  Not part of the board image.
 *
 * With MOTH_HARNESS=<command file> and MOTH_HARNESS_OUT=<dir> set, the app
 * reads one command per line from the file and runs it on the UI thread,
 * through the same input path a person uses (pads, buttons, knob turns).
 * It can also record the audio output and snapshot the project, engine, FX
 * and MOD state.  Results go to <dir>/log.txt; see tools/param_test/memprobe_filter.py.
 *
 *   wait MS                 do nothing for MS
 *   pad R C | press R C | release R C   pads, 1-based (sim_pad)
 *   muxdown CH | muxup CH   hold or release a button mux channel
 *   tap CH                  tap a button mux channel (screen keys 0,3,7,8,9;
 *                           right buttons 1,2,4,5,11,10)
 *   enc N | push            turn the encoder N detents | press it
 *   page N                  tap NEXT until the screen's page is N
 *   turn K D                turn knob K (1..15) by D detents
 *   seek K min|max          turn until the value stops changing
 *   seekn K NORM            step until the value is back at NORM
 *   mark K                  remember knob K's value; `seekn K =` and
 *                           `seekv K =` return to it
 *   next K +1|-1            step until the shown value changes
 *   seekv K TEXT            step up until the shown value is TEXT (a switch
 *                           that wraps, or one picked by name)
 *   shift 0|1               hold or release Shift (the UI's own flag)
 *   read K                  log the knob's label, value text and norm
 *   readall                 log all 15
 *   state                   log mode, page, track and overlay
 *   note T N V | noteoff T N    a held note on track T (1..16)
 *   rec NAME MS             record MS of output to NAME.f32 (stereo float)
 *   notes NAME              log the note-ons/offs since the last `notes`
 *   snap NAME               write NAME.proj / .eng / .fx / .mod
 *   shot NAME               save the screen as NAME.png (320 x 240)
 *   leds                    log the whole 8 x 20 pad LED frame
 *   echo TEXT               copy TEXT into the log
 *   quit                    flush the log and exit
 */

#include <stddef.h>

#include "seq/event.h"

void sim_harness_init(void);
/* UI thread, once per main-loop pass. */
void sim_harness_poll(void);
/* UI thread (knob_poll): extra detents for knob `k` (0..14). */
int sim_harness_take_delta(int k);
/* Audio thread, once per callback, after the final clip. */
void sim_harness_audio(const float *l, const float *r, size_t frames);
/* Audio thread: a note-on or note-off reaching the engine. */
void sim_harness_note(int track, int note, int velocity, int on);

#endif
