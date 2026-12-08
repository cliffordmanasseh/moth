#!/usr/bin/env python3
"""PROJECT page, end to end in the simulator, on a blank card.

    tools/project_walk.py [--sim PATH] [--keep DIR]

Place steps, SAVE AS DEMO, NEW PROJECT, LOAD DEMO, DELETE DEMO.  The
harness probes `projsum` (song content: clips, patterns, ON steps; tempo,
level) and `projui` (the PROJECT page's file list and status) are checked
after every step:

  - SAVE AS: the file shows in the open page once the background write
    finishes (it used to stay at 0 FILES until the page was reopened);
  - NEW: no steps survive and the name is back to COMPOSER.SYN (NEW used to
    reset only the project header, so the song, its clips and steps stayed);
  - LOAD: the saved steps come back;
  - DELETE: the file leaves the list and the card.

Run: make project-test
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import manual_shots as m  # noqa: E402  (Script, run)


def script() -> m.Script:
    s = m.Script(card="blank")

    def probe(tag):
        s.raw("echo @" + tag)
        s.raw("projsum")
        s.raw("projui")

    probe("boot")
    s.page("STEP")
    s.push()
    for (r, c) in [(1, 1), (1, 5), (1, 9), (1, 13), (3, 3)]:
        s.grid(r, c)
    s.page("MIX")
    s.grid(8, 3)                     # level change: the project is unsaved
    s.page("SOUND")
    s.push(100)
    s.push(100)
    s.knob(1, 12)                    # a sound change on track 3
    s.raw("overlay fx")              # MASTER FX
    s.wait(800)
    s.enc(2)                         # SEND A: REVERB
    s.wait(400)
    s.push(800)
    s.knob(1, 12)                    # a master FX change
    s.wait(600)                      # the knob value settles before leaving
    s.page("MIX")                    # leave it
    probe("start")
    s.shift("SAVE", 700)             # PROJECT page
    s.tap("SAVE", 600)               # SAVE AS: the text entry
    s.grid(2, 12)                    # CLR
    for (r, c) in [(3, 3), (2, 3), (4, 8), (2, 9)]:      # D E M O
        s.grid(r, c)
    s.push(400)
    for _ in range(POLLS):           # the background write (slow in the sim)
        s.wait(1500)
        probe("poll")
    for _ in range(8):
        s.enc(-1)                    # to the first action, NEW PROJECT
    s.push(700)
    probe("new")
    s.raw("gatesync")                # the board's drained-gate order
    probe("gated")
    s.lines += ["shift 1", "wait 120", "pad 1 1", "wait 3000",
                "shift 0", "wait 400"]   # Shift+pad 1 = load DEMO.PS2
    probe("load")
    # NEW on an unsaved project asks first; NEXT answers yes.
    s.page("MIX")
    s.grid(8, 3)                     # a level change: unsaved
    s.shift("SAVE", 700)             # PROJECT page
    for _ in range(8):
        s.enc(-1)                    # NEW PROJECT
    s.push(700)                      # the question opens
    probe("ask")
    s.tap("NEXT", 1500)              # yes
    probe("new_yes")
    s.lines += ["muxdown 1", "wait 150", "pad 1 1", "wait 300",
                "muxup 1", "wait 300"]   # Fill+pad 1 = delete DEMO.PS2
    s.tap("NEXT", 1500)              # yes
    probe("delete")
    s.shift("SAVE", 600)
    s.shift("SAVE", 700)             # close and reopen: the card itself
    probe("reopen")
    return s


POLLS = 60          # 90 s of sim time for the save to finish
SAME = ("tempo", "clips", "pats", "slots", "on", "pool", "eng0", "eng2",
        "lvl2", "snd2", "fx")


def parse(log: str) -> dict:
    out, tag = {}, None
    for line in log.splitlines():
        if line.startswith("echo @"):
            tag = line[6:].strip()
            if tag == "poll":
                # The first probe after the write finished is "saved".
                if "saved" in out:
                    tag = None
                    continue
                tag = "saved"
            out[tag] = {"files": []}
        elif tag and line.startswith("projsum "):
            out[tag].update(dict(re.findall(r"(\w+)=(\S+)", line)))
        elif tag and line.startswith("projui file "):
            out[tag]["files"].append(line.split()[2])
        elif tag and line.startswith("projui "):
            d = dict(re.findall(r"(\w+)=(\S+)", line.split(" status=")[0]))
            out[tag]["nfiles"] = int(d["files"])
            out[tag]["ui"] = d
            out[tag]["status"] = line.split(" status=", 1)[1]
            if tag == "saved" and out[tag]["status"].startswith("SAVING"):
                del out[tag]
                tag = None
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim", default=str(ROOT / "apps/composer/build/sim/composer"))
    ap.add_argument("--keep")
    a = ap.parse_args()
    work = Path(a.keep or tempfile.mkdtemp(prefix="project_walk_")).resolve()
    work.mkdir(parents=True, exist_ok=True)
    m.BLANK_TEMPLATE = work / "blank.img"
    subprocess.run([sys.executable, str(ROOT / "sdk/tests/fat32/mkimage.py"),
                    str(m.BLANK_TEMPLATE)], check=True, stdout=subprocess.DEVNULL)
    _, log = m.run(script(), Path(a.sim), work / "run")
    st = parse(log)
    fails = 0

    def check(ok, what):
        nonlocal fails
        print(("ok    " if ok else "FAIL  ") + what)
        fails += 0 if ok else 1

    def g(tag, key, default="?"):
        return st.get(tag, {}).get(key, default)

    check(int(g("start", "on", 0)) == 5, "start: 5 steps placed (%s)" % g("start", "on"))
    for k in ("snd2", "fx", "lvl2"):
        check(g("start", k) != g("boot", k),
              "start: %s changed from boot (%s -> %s)" % (k, g("boot", k), g("start", k)))
    check(g("saved", "path") == "DEMO.PS2" and g("saved", "dirty") == "0",
          "SAVE AS: the project is DEMO.PS2, saved")
    check(g("saved", "files", []) == ["DEMO.PS2"],
          "SAVE AS: DEMO.PS2 shows in the open page (%s)" % g("saved", "files", []))
    check(int(g("new", "on", -1)) == 0, "NEW: no steps survive (%s)" % g("new", "on"))
    check(int(g("new", "pats", -1)) == 1 and int(g("new", "slots", -1)) == 1,
          "NEW: one pattern in one song slot (C001/P001/S001)")
    check(g("new", "path") == "COMPOSER.SYN", "NEW: the name is back to COMPOSER.SYN")
    diff = [k for k in SAME if g("new", k) != g("boot", k)]
    check(not diff, "NEW: equals a fresh boot (differs: %s)" %
          ", ".join("%s %s/%s" % (k, g("boot", k), g("new", k)) for k in diff))
    # A synth track after NEW is silent until a preset is chosen (the SOUND
    # PRESETS gate); otherwise it plays the fresh level, never the old one.
    check(g("new", "vol2") in (g("boot", "vol2"), "0.000"),
          "NEW: track 3 plays the fresh level or is gated, not the old level (%s)"
          % g("new", "vol2"))
    # The MIX levels are the project's, never the gated engine volume: an
    # unassigned track is silent but still shows (and keeps) its level.
    for tag in ("boot", "new", "gated"):
        check(g(tag, "mixmin") == "0.800",
              "%s: every MIX level starts at 0.800 (lowest %s)" % (tag, g(tag, "mixmin")))
    check(g("gated", "lvl2") == "0.800",
          "NEW: a gated track keeps its project level (%s)" % g("gated", "lvl2"))
    check(g("new", "files", []) == ["DEMO.PS2"], "NEW: the saved file stays on the card")
    check(int(g("load", "on", -1)) == 5 and g("load", "path") == "DEMO.PS2",
          "LOAD: DEMO.PS2 brings the 5 steps back (%s)" % g("load", "on"))
    for k in ("lvl2", "snd2", "fx"):
        check(g("load", k) == g("start", k),
              "LOAD: the saved %s is back (%s)" % (k, g("load", k)))
    check(g("ask", "ui", {}).get("phase") == "2" and g("ask", "on") == "5",
          "NEW on an unsaved project asks first (phase %s)" % g("ask", "ui", {}).get("phase"))
    check(int(g("new_yes", "on", -1)) == 0 and g("new_yes", "path") == "COMPOSER.SYN"
          and g("new_yes", "ui", {}).get("phase") == "0",
          "NEW: NEXT on the question makes the new project (%s %s)"
          % (g("new_yes", "on"), g("new_yes", "path")))
    check(g("delete", "files", None) == [], "DELETE: the list is empty")
    check(g("reopen", "files", None) == [], "DELETE: the card has no DEMO.PS2")
    errs = [l for l in log.splitlines() if l.startswith("error")]
    check(not errs, "no harness errors %s" % errs[:2])
    print("project_walk: %d failures (work dir %s)" % (fails, work))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
