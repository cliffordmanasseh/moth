#!/usr/bin/env python3
"""The six right-hand buttons, one table, checked in the simulator.

Every screen is re-entered before each press, so a button that opens an
overlay cannot affect the next one.  The check reads the simulator's
EVEDUMP1 display list (the header title), not the bitmap.

Table ("Buttons and combos"):

  1 Fill/Delete   hold = fill; tap on SOUND opens the preset browser
  2 Patterns      LAUNCH (Shift+2 = redo)
  3 Save          save project (Shift+3 = PROJECT)
  4 Copy          copy/paste on the active screen (Shift+4 = paste)
  5 View          MASTER FX (Shift+5 = SETTINGS)
  6 Shift         modifier only

Run: python3 tools/buttons_walk.py   (sim must exist; see `make walk`)
"""
from __future__ import annotations

import subprocess
import sys
import tempfile
from pathlib import Path

import walk

SCREENS = ("step", "sound", "autom", "gen")
FORBIDDEN = ("LAUNCH", "MASTER FX", "PICK", "PRESETS")


def title_for(tmp: Path, screen: str, button: int) -> str:
    r, c = walk.PAD[screen]
    script = tmp / ("s_%s_%d.txt" % (screen, button))
    lines = ["wait 2600", "key 4", "wait 400",
             "pad %d %d" % (r, c), "wait 600"]
    if button:
        lines += ["button %d" % button, "wait 500"]
    lines += ["dump d_%s_%d.bin" % (screen, button)]
    script.write_text("\n".join(lines) + "\n")
    subprocess.run([str(walk.SIM), "--headless", "--script", script.name,
                    "--shots", "."], cwd=tmp, check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return walk.parse_dump(tmp / ("d_%s_%d.bin" % (screen, button)))


def main() -> int:
    bad = 0
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        for screen in SCREENS:
            base = title_for(tmp, screen, 0)
            base_t = base.title if base else ""
            for b in (1, 2, 3, 4, 5, 6):
                st = title_for(tmp, screen, b)
                t = st.title if st else ""
                texts = {x["s"] for x in st.texts} if st else set()
                why = ""
                if b == 2:
                    if "LAUNCH" not in texts:
                        why = "button 2 must open LAUNCH"
                elif b == 5:
                    # The entry state is the PICKER (design rule; the
                    # Knob Boards kept it as page 0 and the page count moved
                    # from 4 to 2, so the old "(1,4)" pin went stale).  Read
                    # the rendered frame instead of a title/page constant:
                    # the picker draws its three effect tiles, a board page
                    # draws values instead.
                    picker = {"REV", "DEL", "LIM"}
                    if not st or not st.page:
                        why = "button 5 must open the MASTER FX picker " \
                              "(no page header)"
                    elif st.page[0] != 1:
                        why = "button 5 must open the MASTER FX picker " \
                              "(opened on page %d/%d)" % st.page
                    elif not picker <= texts or "REVERB" not in texts:
                        why = "button 5 must open the MASTER FX picker " \
                              "(tiles %r missing)" % (sorted(picker - texts),)
                    elif "20 MS" in texts:
                        why = "button 5 opened the effect board, not the " \
                              "picker"
                elif b == 1 and screen == "sound":
                    if "PRESETS" not in texts:
                        why = "button 1 on SOUND must open PRESETS"
                else:
                    for word in FORBIDDEN:
                        if word in texts:
                            why = "button %d must not open %s" % (b, word)
                    if not why and screen != "sound" and t != base_t:
                        why = "button %d changed the screen" % b
                if why:
                    bad += 1
                    print("FAIL %-6s button %d: %s (title %r)" %
                          (screen, b, why, t))
                else:
                    print("ok   %-6s button %d" % (screen, b))
    print("buttons: %d screens x 6 buttons, %d failures" %
          (len(SCREENS), bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
