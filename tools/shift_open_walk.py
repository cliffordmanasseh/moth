#!/usr/bin/env python3
"""Shift+Button reachability: PROJECT (Shift+Save) and SETTINGS (Shift+View).

The PROJECT and SETTINGS pads were removed by the bold layout
so the two printed combos are the only way into those
screens.  This walks every screen and overlay of the composer, opens each
overlay with the combo, closes it again and checks where the user lands.

Shift is held with XTest under Xvfb, the same way tools/walk.py does it: the
simulator script can only tap a code, and the combos need Shift *held* while
the button event lands.  Shift+pad combos (MACRO, the AUTOM generator menu)
are done the same way: the pad press is scripted inside the Shift window.

Landing rule: a *mode* screen is restored exactly; an overlay state (CLIPS,
PERFORM, HELP, GEN, MOD, TRACK FX, MACRO, AUTOM menu) is replaced by its mode,
because entering PROJECT/SETTINGS clears sibling overlays by design.
That is checked as "the mode under the overlay is shown", not as a title
mismatch.

Also re-checks the two other new pads that replaced the removed ones: HELP
must open from STEP (it used to be rebound to SELECT there) and REC must arm
and disarm from a normal screen with the REC view showing the armed state.

    python3 tools/shift_open_walk.py [--verbose] [--only NAME]

Exit code 0 only when every screen opens and closes both overlays and both
pad checks pass.
"""
from __future__ import annotations

import argparse
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import walk

PAD = walk.PAD

# A pad press inside a Shift window: Shift down at 0.1 s, pad at ~0.5 s
# (the script waits 500 ms after the marker), Shift up at 2.2 s.
HOLD_PAD = [("sleep", 0.1), ("down", "6"), ("sleep", 2.1), ("up", "6")]

# (name, open lines, shift-pad sequence, kind) - kind "overlay" means closing
# the popup lands on the mode, not back in the overlay.
STATES = [
    ("keys", ["pad %d %d" % PAD["keys"]], None, "mode"),
    ("step", ["pad %d %d" % PAD["step"]], None, "mode"),
    ("sound", ["pad %d %d" % PAD["sound"]], None, "mode"),
    ("autom", ["pad %d %d" % PAD["autom"]], None, "mode"),
    ("gen", ["pad %d %d" % PAD["gen"]], None, "overlay"),
    ("mod", ["pad %d %d" % PAD["mod"]], None, "overlay"),
    ("trackfx", ["pad %d %d" % PAD["fx"]], None, "overlay"),
    ("perform", ["pad %d %d" % PAD["perform"]], None, "overlay"),
    ("clips", ["button 2"], None, "overlay"),
    ("help", ["pad 6 20"], None, "overlay"),
    ("macro", ["pad %d %d" % PAD["mod"], "wait 700", "marker", "wait 500",
               "pad %d %d" % PAD["mod"]], HOLD_PAD, "overlay"),
]


def shift_button(tap: str) -> list[tuple[str, object]]:
    """Press Shift, tap a right-button code, release.  Lands at ~0.35 s."""
    return [("sleep", 0.15), ("down", "6"), ("sleep", 0.1), ("tap", tap),
            ("sleep", 0.2), ("up", "6")]


def shift_event(name: str, tap: str, dump: str) -> walk.Event:
    return walk.event(name, ["marker", "wait 1300", "dump %s.bin" % dump],
                      xtest=shift_button(tap))


def title_of(tmp: Path, name: str) -> str:
    st = walk.parse_dump(tmp / ("%s.bin" % name))
    return st.title if st else ""


def texts_of(tmp: Path, name: str) -> set:
    st = walk.parse_dump(tmp / ("%s.bin" % name))
    return {t["s"] for t in st.texts} if st else set()


def run_state(name: str, lines, hold, kind: str, tmp: Path, display: str,
              verbose: bool, cleanup=None) -> list[str]:
    bad: list[str] = []
    open_lines = []
    for ln in lines:
        open_lines += [ln, "wait 800"]
    evs = [walk.event("base", ["wait 300", "dump base.bin"])]
    evs.append(walk.event("open", open_lines + ["dump ref.bin"], xtest=hold))
    evs.append(shift_event("proj_open", "3", "proj_open"))
    evs.append(shift_event("proj_close", "3", "proj_close"))
    evs.append(shift_event("set_open", "5", "set_open"))
    evs.append(shift_event("set_close", "5", "set_close"))
    if cleanup:
        evs.append(walk.event("cleanup", cleanup + ["wait 500",
                                                   "dump cleanup.bin"]))
    run = walk.Run("shift_" + name, evs, tmp, display, 150, playing=False)
    run.go()

    ref = title_of(tmp, "ref")
    base = title_of(tmp, "base")
    if not ref:
        return ["could not open the state"]
    want_back = ref if kind == "mode" else base
    if not want_back:
        return ["no base title to return to"]
    for tag, want in (("proj_open", "PROJECT"), ("set_open", "SETTINGS")):
        t = title_of(tmp, tag)
        if not t.startswith(want):
            bad.append("%s: %s did not open (title %r)" % (tag, want, t))
        elif verbose:
            print("    %-15s %-10s %s" % (name, tag, t))
    for tag in ("proj_close", "set_close"):
        t = title_of(tmp, tag)
        if t != want_back:
            bad.append("%s: landed on %r, expected %r"
                       % (tag, t, want_back))
        elif verbose:
            print("    %-15s %-10s %s" % (name, tag, t))
    if cleanup:
        t = title_of(tmp, "cleanup")
        if t != want_back:
            bad.append("cleanup: landed on %r, expected %r" % (t, want_back))
        elif verbose:
            print("    %-15s %-10s %s" % (name, "cleanup", t))
    return bad


def check_help_and_rec(tmp: Path, display: str, verbose: bool) -> list[str]:
    """HELP from STEP, and REC arms/disarms (the REC view shows ARMED)."""
    bad: list[str] = []
    evs = [
        walk.event("h_step", ["pad %d %d" % PAD["step"], "wait 800",
                              "dump h_step.bin"]),
        walk.event("h_help", ["pad 6 20", "wait 700", "dump h_help.bin"]),
        walk.event("h_back", ["pad 6 20", "wait 700", "dump h_back.bin"]),
        walk.event("r_keys", ["pad %d %d" % PAD["keys"], "wait 700",
                              "dump r_keys.bin"]),
        walk.event("r_armed", ["pad 5 20", "wait 700", "dump r_armed.bin"]),
        walk.event("r_off", ["pad 5 20", "wait 700", "dump r_off.bin"]),
    ]
    walk.Run("help_rec", evs, tmp, display, 120, playing=False).go()

    step_t = title_of(tmp, "h_step")
    if not title_of(tmp, "h_help").startswith("HELP"):
        bad.append("HELP did not open from STEP (title %r)"
                   % title_of(tmp, "h_help"))
    if title_of(tmp, "h_back") != step_t:
        bad.append("HELP did not close back to %r (title %r)"
                   % (step_t, title_of(tmp, "h_back")))
    keys_t = title_of(tmp, "r_keys")
    armed_t = title_of(tmp, "r_armed")
    if not armed_t.startswith("REC"):
        bad.append("REC did not arm from KEYS (title %r)" % armed_t)
    elif verbose:
        print("    rec armed view: %s" % armed_t)
    if title_of(tmp, "r_off") != keys_t:
        bad.append("REC did not disarm back to %r (title %r)"
                   % (keys_t, title_of(tmp, "r_off")))
    return bad


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    if not walk.SIM.exists():
        sys.stderr.write("shift-open-walk: the simulator is missing\n")
        return 1

    bad_total = 0
    ran = 0
    pad_bad: list[str] = []
    disp = ":98"
    xvfb = subprocess.Popen(["Xvfb", disp, "-screen", "0", "800x600x24"],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    time.sleep(1.0)
    try:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for state in STATES:
                name, lines, hold, kind = state[:4]
                cleanup = state[4] if len(state) > 4 else None
                if args.only and args.only not in name:
                    continue
                ran += 1
                bad = run_state(name, lines, hold, kind, tmp, disp,
                                args.verbose, cleanup)
                if bad:
                    bad_total += len(bad)
                    for b in bad:
                        print("FAIL %-15s %s" % (name, b))
                else:
                    print("ok   %-15s Shift+Save / Shift+View both work"
                          % name)
            if not args.only:
                pad_bad = check_help_and_rec(tmp, disp, args.verbose)
                for b in pad_bad:
                    print("FAIL help/rec      %s" % b)
                if not pad_bad:
                    print("ok   help/rec       HELP opens from STEP; "
                          "REC arms and disarms")
                bad_total += len(pad_bad)
    finally:
        xvfb.kill()
    print("shift-open-walk: %d states + help/rec, %d failures"
          % (ran, bad_total))
    return 1 if bad_total else 0


if __name__ == "__main__":
    sys.exit(main())
