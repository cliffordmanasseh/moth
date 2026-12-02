#!/usr/bin/env python3
"""Held A/B must be owned by the PERFORM overlay.

    tools/perform_hold_check.py

An earlier fix consumed A/B *taps* on PERFORM, but the 400 ms key-repeat path kept
firing u1_nav_step() while A/B were held there, using the stale key
timestamps from the last press on another screen - the hidden mode's
highlight moved invisibly.  It was once reported as invisible; it is
not: every repeat redraws the frame, so the display swap counter moves.

The check opens PERFORM over the boot screen, holds the A screen key
(X F1 under Xvfb, the walk.py mechanism) for 1.2 s between two `marker`
lines and compares the swap counts:

  parent  ~7 extra swaps (the repeat leak)
  fixed     0 extra swaps

PASS when the delta is <= 2.  Exit 1 otherwise.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from walk import XHold  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
SIM = ROOT / "apps/composer/build/sim/composer"

SCRIPT = """wait 800
pad 1 20
wait 500
marker
wait 1200
marker
wait 300
shotnow hold_state
quit
"""


def main(argv):
    display = ":%d" % (130 + os.getpid() % 50)
    if not SIM.exists():
        print("perform-hold: build the simulator first", file=sys.stderr)
        return 2

    tmp = Path(tempfile.mkdtemp(prefix="perf_hold_"))
    script = tmp / "hold.txt"
    script.write_text(SCRIPT)
    xvfb = subprocess.Popen(["Xvfb", display, "-screen", "0", "800x600x24",
                            "-noreset"], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
    time.sleep(1.2)
    try:
        env = dict(os.environ, DISPLAY=display)
        proc = subprocess.Popen(
            [str(SIM), "--script", str(script), "--shots", str(tmp),
             "--name", "perf_hold"], cwd=str(ROOT), env=env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            bufsize=1)
        holder = XHold(display)
        x11 = holder.x11
        ks = x11.XStringToKeysym(b"F1")
        holder.codes["F1"] = x11.XKeysymToKeycode(holder.dpy, ks)
        markers = 0
        swaps = []
        for line in proc.stdout:
            m = re.match(r"marker .* swaps (\d+)", line)
            if m:
                swaps.append(int(m.group(1)))
            if line.startswith("marker"):
                if markers == 0 and holder.ok:
                    holder.play([("sleep", 0.4), ("down", "F1"),
                                 ("sleep", 1.2), ("up", "F1")])
                markers += 1
        proc.wait(timeout=30)
        holder.finish()
    finally:
        xvfb.terminate()
        shutil.rmtree(tmp, ignore_errors=True)

    if len(swaps) < 2:
        print("perform-hold: FAIL (no swap counts; markers=%d)" % markers)
        return 1
    delta = swaps[1] - swaps[0]
    ok = delta <= 2
    print("perform-hold: holding A on PERFORM cost %d frame swap(s) "
          "over 1.2 s -> %s (leak shows ~7)" % (delta, "PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
