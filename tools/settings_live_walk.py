#!/usr/bin/env python3
"""Live wiring: SETTINGS rows must reach the sequencer, not only the file.

`u4_sync_rec_settings()` copies COUNT-IN and REC QUANT from the project into
the composer state that the transport reads.  Nothing compiled it into a host
test, so a no-op there used to ship green.  This drives the real
path in the simulator:

  SETTINGS -> the COUNT-IN row (found BY NAME) = 1 BAR, REC QUANT = 1/16
  KEYS -> REC armed -> the REC view must read "IN Q:1/16" and "CNT:1B"
  PLAY -> the transport must run a count-in of 1 bar (COUNT-IN 4) and end it
  COUNT-IN = 2 BARS -> PLAY -> COUNT-IN 8 (bars * ts_num, lane F's sched)

Rows are located by reading the rendered frame (label + y), never by page or
item index: lane F regrouped SETTINGS from 14 four-row pages into 8 eight-row
pages, which broke the index-based script on the merged tree.

Run: python3 tools/settings_live_walk.py   (sim must exist; see `make sim`)
"""
from __future__ import annotations

import subprocess
import sys
import tempfile
import time
from pathlib import Path

import walk

ROW_X = 20            # row labels are left-aligned at x=14
ROW_Y_MIN = 60        # the page title is above y=52


def shift_event(name: str, tap: str, dump: str) -> walk.Event:
    return walk.event(name, ["marker", "wait 1300", "dump %s.bin" % dump],
                      xtest=[("sleep", 0.15), ("down", "6"),
                             ("sleep", 0.1), ("tap", tap),
                             ("sleep", 0.2), ("up", "6")])


def frame(tmp: Path, name: str):
    return walk.parse_dump(tmp / ("%s.bin" % name))


def rows_of(st) -> list[tuple[str, int, int]]:
    """(label, y, rgb) for the row labels of the drawn SETTINGS page."""
    out = []
    if not st:
        return out
    for t in st.texts:
        if t["x"] >= ROW_X or t["y"] < ROW_Y_MIN:
            continue
        out.append((t["s"], t["y"], t["rgb"]))
    out.sort(key=lambda r: r[1])
    return out


def page_number(st) -> int:
    return st.page[0] if st and st.page else 0


def discover(tmp: Path, display: str) -> tuple[int, dict]:
    """Open SETTINGS and page through it; return (page index, rows) of the
    page that holds COUNT-IN, with the row index of COUNT-IN."""
    evs = [shift_event("open", "5", "open")]
    for i in range(12):                     # enough for any regroup
        evs.append(walk.event("p%d" % i,
                              ["key 5", "wait 450", "dump p%d.bin" % i]))
    walk.Run("settings_discover", evs, tmp, display, 180, playing=True).go()

    total = page_number(frame(tmp, "p0"))
    for i in range(12):
        st = frame(tmp, "p%d" % i)
        if not st:
            continue
        rows = rows_of(st)
        names = [r[0] for r in rows]
        if "COUNT-IN" in names and "REC QUANT" in names:
            # p0 is dumped after the first NEXT, so the page index is i + 1.
            return i + 1, {"total": total, "names": names, "rows": rows}
    return -1, {"total": total}


def nav_lines(page: int, from_row: int, to_row: int) -> list[str]:
    """NEXT to `page`, then A/B from row `from_row` to `to_row`."""
    lines = ["wait 300"]
    for _ in range(page):
        lines += ["key 5", "wait 300"]
    steps = to_row - from_row
    key = "key 2" if steps > 0 else "key 1"
    for _ in range(abs(steps)):
        lines += [key, "wait 150"]
    return lines


def main() -> int:
    if not walk.SIM.exists():
        sys.stderr.write("settings-live-walk: the simulator is missing\n")
        return 1

    bad: list[str] = []
    disp = ":98"
    xvfb = subprocess.Popen(["Xvfb", disp, "-screen", "0", "800x600x24"],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    time.sleep(1.0)
    try:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)

            # 1. Find the rows by name (one boot: the sim reloads the demo
            # project, so edits do not survive a run).
            page, info = discover(tmp, disp)
            if page < 0:
                bad.append("could not find COUNT-IN / REC QUANT by name; "
                           "rows seen: %r" % (info.get("names"),))
            names = info.get("names") or []
            ci = names.index("COUNT-IN") if "COUNT-IN" in names else 0
            rq = names.index("REC QUANT") if "REC QUANT" in names else 0

            # 2. One run: set both rows, then record with the transport.
            evs = [
                shift_event("open", "5", "open"),
                walk.event("set_count_in",
                           nav_lines(page, 0, ci) + ["turn 1", "wait 350",
                                                     "dump count_in.bin"]),
                walk.event("set_quant",
                           nav_lines(0, ci, rq) + ["turn 2", "wait 350",
                                                   "dump quant.bin"]),
                shift_event("close", "5", "closed"),
                walk.event("keys", ["pad %d %d" % walk.PAD["keys"],
                                    "wait 700", "dump keys.bin"]),
                walk.event("armed", ["pad 5 20", "wait 700",
                                     "dump armed.bin"]),
                walk.event("play", ["key 4", "wait 250", "dump play.bin",
                                    "wait 200", "dump playa.bin"]),
                walk.event("wait_out", ["wait 2600", "dump after.bin"]),
                walk.event("stop", ["key 4", "wait 400", "pad 5 20",
                                    "wait 400"]),
                # 3. Two bars -> eight clicks (bars * ts_num).
                shift_event("open2", "5", "open2"),
                walk.event("set_two_bars",
                           nav_lines(page, 0, ci) + ["turn 1", "wait 350",
                                                     "dump count_in2.bin"]),
                shift_event("close2", "5", "closed2"),
                walk.event("keys2", ["pad %d %d" % walk.PAD["keys"],
                                     "wait 600"]),
                walk.event("armed2", ["pad 5 20", "wait 600"]),
                walk.event("play2", ["key 4", "wait 250", "dump play2.bin",
                                     "wait 200", "dump play2a.bin"]),
            ]
            walk.Run("settings_live", evs, tmp, disp, 260, playing=True).go()

            def texts(name):
                st = frame(tmp, name)
                return [t["s"] for t in st.texts] if st else []

            def highlighted(name):
                st = frame(tmp, name)
                hi = [r[0] for r in rows_of(st) if r[2] == 0] if st else []
                return hi[0] if hi else None

            if highlighted("count_in") != "COUNT-IN":
                bad.append("the COUNT-IN row is not the edited row (%r)"
                           % highlighted("count_in"))
            if highlighted("quant") != "REC QUANT":
                bad.append("the REC QUANT row is not the edited row (%r)"
                           % highlighted("quant"))
            if "1 BAR" not in texts("count_in"):
                bad.append("COUNT-IN did not read 1 BAR after one turn (%r)"
                           % (texts("count_in"),))
            if "1/16" not in texts("quant"):
                bad.append("REC QUANT did not read 1/16 (%r)"
                           % (texts("quant"),))
            if frame(tmp, "closed") and frame(tmp, "closed").title != \
                    (frame(tmp, "keys").title if frame(tmp, "keys") else ""):
                bad.append("SETTINGS did not close back to KEYS (%r)"
                           % (frame(tmp, "closed").title,))

            armed = texts("armed")
            sub = [t for t in armed if t.startswith("IN Q:")]
            if not sub:
                bad.append("the REC view did not show its record summary")
            else:
                if "IN Q:1/16" not in sub[0]:
                    bad.append("REC QUANT did not reach the live state: %r"
                               % sub[0])
                if "CNT:1B" not in sub[0]:
                    bad.append("COUNT-IN did not reach the live state: %r"
                               % sub[0])

            def count_in_max(*names_):
                best = None
                for n in names_:
                    for t in texts(n):
                        if not t.startswith("COUNT-IN"):
                            continue
                        try:
                            v = int(t.split()[-1])
                        except ValueError:
                            continue
                        best = v if best is None or v > best else best
                return best

            play = texts("play")
            # One beat of latency is possible: a dump may land just after the
            # first click, so compare the highest value seen.
            best1 = count_in_max("play", "playa")
            if best1 is None:
                bad.append("PLAY with COUNT-IN 1 BAR started no count-in (%r)"
                           % (play,))
            elif best1 != 4:
                bad.append("a 1-bar count-in at 4/4 must start at COUNT-IN 4, "
                           "got %r" % (best1,))
            after = texts("after")
            if any(t.startswith("COUNT-IN") for t in after):
                bad.append("the count-in never ended (%r)" % (after,))

            best2 = count_in_max("play2", "play2a")
            if best2 != 8:
                bad.append("a 2-bar count-in must start at COUNT-IN 8 (bars * "
                           "ts_num), got %r" % (best2,))
    finally:
        xvfb.kill()

    for b in bad:
        print("FAIL settings-live   %s" % b)
    if not bad:
        print("ok   settings-live   rows found by name; COUNT-IN and REC "
              "QUANT reach the transport; 1 bar = 4 and 2 bars = 8 clicks")
    print("settings-live-walk: %d failures" % len(bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
