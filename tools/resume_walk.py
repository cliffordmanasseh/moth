#!/usr/bin/env python3
"""Boot resume, end to end in the simulator.

    tools/resume_walk.py [--sim PATH] [--keep DIR]

A power-on must reopen the session the card was left on, not force
COMPOSER.SYN or an empty project back on the user:

  - SAVE writes COMPOSER.SYN; the next boot reports RESUMED COMPOSER.SYN
    with the same steps;
  - SAVE AS DEMO makes DEMO.PS2 the session; the next boot reopens it;
  - an edit made while the transport plays is snapshotted in the
    background and is what the next boot reopens;
  - NEW PROJECT is the session too: the next boot stays empty (and does
    not bring the older DEMO.PS2 back).

Run: make resume-test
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
import manual_shots as m  # noqa: E402


def probe(s, tag):
    s.raw("echo @" + tag)
    s.raw("projsum")
    s.raw("projui")


def save_and_wait(s, tag):
    """Start a save, then give the cooperative writer time to commit."""
    for _ in range(30):
        s.wait(1000)
        probe(s, tag)
    s.raw("echo @wait_done")


def script_save() -> m.Script:
    s = m.Script(card="blank")
    probe(s, "boot0")
    s.page("STEP")
    s.push()
    for (r, c) in [(1, 1), (1, 5), (1, 9)]:
        s.grid(r, c)
    s.tap("SAVE", 600)
    save_and_wait(s, "saved")
    return s


def script_boot(tag) -> m.Script:
    s = m.Script(card="blank")
    probe(s, tag)
    return s


def script_save_as() -> m.Script:
    s = m.Script(card="blank")
    probe(s, "boot1")
    s.shift("SAVE", 800)             # PROJECT page
    s.tap("SAVE", 600)               # SAVE AS: the text entry
    s.grid(2, 12)                    # CLR
    for (r, c) in [(3, 3), (2, 3), (4, 8), (2, 9)]:      # D E M O
        s.grid(r, c)
    s.push(400)
    save_and_wait(s, "saved")
    return s


def script_edit_playing() -> m.Script:
    """Play, change a step, stop, and let the deferred autosave commit on STOP
    so playback is never stalled by SD writes."""
    s = m.Script(card="blank")
    probe(s, "boot2")
    s.tap("PLAY", 800)
    s.page("STEP")
    s.push()
    s.grid(1, 13)                    # a fourth step while playing
    s.tap("PLAY", 600)               # STOP triggers the deferred checkpoint
    s.wait(30000)                    # cooperative card write + commit
    probe(s, "auto")
    return s


def script_new() -> m.Script:
    s = m.Script(card="blank")
    probe(s, "boot3")
    s.shift("SAVE", 800)             # PROJECT page
    for _ in range(8):
        s.enc(-1)                    # to the first action, NEW PROJECT
    s.push(700)
    s.tap("NEXT", 1500)              # dirty: NEW PROJECT? NEXT = yes
    s.wait(500)
    probe(s, "new")
    return s


def parse(log: str) -> dict:
    out, tag = {}, None
    for line in log.splitlines():
        if line.startswith("echo @"):
            tag = line[6:].strip()
            out[tag] = {"status": ""}
        elif tag and line.startswith("projsum "):
            out[tag].update(dict(re.findall(r"(\w+)=(\S+)", line)))
        elif tag and line.startswith("projui files="):
            out[tag]["status"] = line.split(" status=", 1)[1]
    return out


def run_script(tpl: Path, work: Path, tag: str, sim: Path, s: m.Script):
    m.BLANK_TEMPLATE = tpl
    _, log = m.run(s, sim, work / tag)
    return parse(log), work / tag / "sd.img"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim", default=str(ROOT / "apps/composer/build/sim/composer"))
    ap.add_argument("--keep")
    a = ap.parse_args()
    sim = Path(a.sim).resolve()
    work = Path(a.keep or tempfile.mkdtemp(prefix="resume_walk_")).resolve()
    work.mkdir(parents=True, exist_ok=True)
    blank = work / "blank.img"
    subprocess.run([sys.executable, str(ROOT / "sdk/tests/fat32/mkimage.py"),
                    str(blank)], check=True, stdout=subprocess.DEVNULL)

    st0, sd = run_script(blank, work, "save", sim, script_save())
    st1, sd = run_script(sd, work, "boot1", sim, script_boot("boot1"))
    st2, sd = run_script(sd, work, "save_as", sim, script_save_as())
    st3, sd = run_script(sd, work, "boot2", sim, script_boot("boot2"))
    st4, sd = run_script(sd, work, "auto", sim, script_edit_playing())
    st5, sd = run_script(sd, work, "boot3", sim, script_boot("boot3"))
    st6, sd = run_script(sd, work, "new", sim, script_new())
    st7, sd = run_script(sd, work, "boot4", sim, script_boot("boot4"))

    fails = 0

    def check(ok, what):
        nonlocal fails
        print(("ok    " if ok else "FAIL  ") + what)
        fails += 0 if ok else 1

    # SAVE AS starts after the new step edit marked the project dirty.
    check(st2.get("saved", {}).get("path") == "DEMO.PS2",
          "SAVE AS: DEMO.PS2 is the session")
    check(st3.get("boot2", {}).get("path") == "DEMO.PS2" and
          int(st3.get("boot2", {}).get("on", -1)) == 3,
          "next boot: reopens DEMO.PS2 with its 3 steps")

    check(st4.get("auto", {}).get("path") == "DEMO.PS2" and
          st4.get("auto", {}).get("dirty") == "1" and
          int(st4.get("auto", {}).get("on", -1)) == 4,
          "playing edit: the live snapshot holds the 4th step")
    check(st5.get("boot3", {}).get("path") == "DEMO.PS2" and
          st5.get("boot3", {}).get("dirty") == "1" and
          int(st5.get("boot3", {}).get("on", -1)) == 4,
          "next boot: resumes the playing edit from the live snapshot")

    check(st6.get("new", {}).get("on") == "0", "NEW: the project is empty")
    check(st7.get("boot4", {}).get("on") == "0" and
          st7.get("boot4", {}).get("path") == "COMPOSER.SYN",
          "next boot: stays on the NEW project, not the older DEMO.PS2")

    check(st1.get("boot1", {}).get("on") == "3" and
          st1.get("boot1", {}).get("path") == "COMPOSER.SYN",
          "first reboot: resumes COMPOSER.SYN with its 3 steps")
    check(st0.get("saved", {}).get("on") == "3",
          "SAVE: the card holds the 3 steps")

    errs = [l for l in (st0, st1, st2, st3, st4, st5, st6, st7) if not l]
    check(not errs, "every boot produced a probe")
    print("resume_walk: %d failures (work dir %s)" % (fails, work))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
