#!/usr/bin/env python3
"""Exhaustive walk of every composer screen in the PC simulator.

    tools/walk.py [--screens step,sound,...] [--root DIR]

For every side pad the walk opens the screen and covers, with a screenshot
and a display-list dump of every state:

  * NEXT to the last page, then PREV back to the first (every page);
  * on every page: A x6, B x6, encoder +1/-1/+3/-3/+10/-10, push and
    Shift+push;
  * every pad of the screen's 8 rows (the 16 grid columns and the two side
    columns), re-opening the screen after a side-column pad;
  * Shift+A, Shift+B, Shift+PLAY, Shift+PREV, Shift+NEXT.

The checks are objective and read the simulator's EVEDUMP1 display list
(`dump FILE`), not the bitmap:

  C1 FREEZE   the app stopped swapping frames (`shot`, not `shotnow`, at
              least once per event class) or the simulator timed out.
  C2 ENC-REV  a +N/-N encoder pair does not return the drawn value text.
  C3 PAGE     header n/N has n>N (or n<1/N<1).
  C4 CELL     a filled value box has no text, or a page that showed one
              value box shows a different number of them.
  C5 AB       A/B changed drawn content outside the one inverted cell;
              NEXT/PREV changed content while the page stayed the same.
  C6 LAYOUT   two text boxes intersect, or text reaches/exceeds x=316.

A finding is deduplicated by (check, screen, page).  Output:

  build/reports/emu/walk/<screen>/NNN_<event>.png   kept evidence
  build/reports/emu/walk/walk.md                    one line per finding
  build/reports/emu/walk/walk.json                  the same, machine-readable

The app is run under Xvfb even though it is headless: the only way to hold
Shift is an X key event (the simulator script can only tap a button).  The
script emits `marker` lines; walk.py sees them on stdout and holds key 6
with XTest for the spanning group.
"""
from __future__ import annotations

import argparse
import ctypes
import json
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

try:
    from PIL import Image
except ImportError:
    Image = None

ROOT = Path(__file__).resolve().parent.parent
SIM = ROOT / "apps/composer/build/sim/composer"
OUT = ROOT / "build/reports/emu/walk"
FONTS_C = ROOT / "ui/fonts_compressed.c"

SCREENS = [
    # key,   title,       pad row, pad col (1-based, as in the old twin sim_deep script)
    # Bold pad layout: col 18 editors, col 19 views.  LAUNCH,
    # MASTER, PROJECT and SETTINGS lost their pads and are opened by the
    # printed buttons; they are covered by tools/buttons_walk.py.
    ("step",     "STEP",     2, 19),
    ("sound",    "SOUND",    3, 19),
    ("autom",    "AUTOM",    4, 19),
    ("gen",      "GEN",      5, 19),
    ("mod",      "MOD",      6, 19),
    ("fx",       "TRACK FX", 7, 19),
    ("perform",  "PERFORM",  1, 20),
    ("song",     "SONG",     2, 20),
    ("decks",    "DECKS",    3, 20),
    ("mix",      "MIX",      4, 20),
    ("help",     "HELP",     6, 20),
]
SCREEN_BY_KEY = {s[0]: s for s in SCREENS}
PAD = {s[0]: (s[2], s[3]) for s in SCREENS}

# C5: screens whose hero band follows the highlighted cell (the C5
# rule).  A/B legitimately moves that band there, so the walk masks it like
# the inverted cell.  master is included (the hero is the selected
# param's value, the SOUND convention).
HERO_SCREENS = ("sound", "mix", "master")

# C5: screens where A/B are page keys, not highlight keys.  The unified STEP
# page's A opens the SOURCE carousel and B pages the viewport
# by design, so a content change there is the
# feature, not a lost highlight.
AB_PAGE_SCREENS = ("step",)

INK = 0xFFFFFF
RED = 0xFF3B30


# ------------------------------------------------------------------ fonts ---
class Fonts:
    def __init__(self, path: Path):
        src = path.read_text()
        self.widths = {}
        for m in re.finditer(
                r"static const uint8_t (\w+_widths)\[128\] = \{(.*?)\};",
                src, re.S):
            self.widths[m.group(1)] = [
                int(x) for x in re.findall(r"\d+", m.group(2))][:128]
        self.by_handle = {}
        # One ui_font_t literal at a time (flat struct; arrays are named).
        for m in re.finditer(r"\{\s*\.name = \"([^\"]+)\",(.*?)\n    \},",
                             src, re.S):
            body = m.group(2)
            def num(field, default=0):
                mm = re.search(r"\.%s = (\d+)" % field, body)
                return int(mm.group(1)) if mm else default
            wm = re.search(r"\.widths = (\w+)", body)
            handle = num("handle")
            if not handle:
                continue
            self.by_handle[handle] = {
                "name": m.group(1),
                "cell_w": num("cell_w", 8),
                "cell_h": num("cell_h", 10),
                "ascent": num("ascent", 8),
                "first_char": num("first_char", 32),
                "widths": self.widths.get(wm.group(1), [8] * 128)
                if wm else [8] * 128,
            }

    def advance(self, handle, char):
        f = self.by_handle.get(handle)
        if not f:
            return 8
        return f["widths"][char] if 0 <= char < 128 else 8

    def cell_h(self, handle):
        f = self.by_handle.get(handle)
        return f["cell_h"] if f else 10

    def ascent(self, handle):
        f = self.by_handle.get(handle)
        return f["ascent"] if f else 8

    def is_text(self, handle, char):
        f = self.by_handle.get(handle)
        if not f:
            return False
        return f["first_char"] <= char <= 127


FONTS = Fonts(FONTS_C) if FONTS_C.exists() else None


# ------------------------------------------------------------- dump parse ---
class State:
    """One rendered frame: rects, glyphs and the text runs rebuilt from them."""

    def __init__(self):
        self.rects = []       # (x0, y0, x1, y1, rgb, draw index)
        self.glyphs = []      # (x, y, handle, char, rgb, draw index)
        self.texts = []       # dict(x, y, x1, y1, s, rgb, handle, idx)
        self.page = None      # (n, count)
        self.title = ""

    def covered(self, x0, y0, x1, y1, idx):
        """True when a later opaque rect fully covers this box."""
        for (rx0, ry0, rx1, ry1, rgb, ridx) in self.rects:
            if ridx <= idx:
                continue
            if rx0 <= x0 and ry0 <= y0 and rx1 >= x1 and ry1 >= y1:
                return True
        return False

    def visible(self, t):
        return not self.covered(t["x"], t["y"], t["x1"], t["y1"],
                                t.get("idx", 0))

    def boxes(self, min_h=16, min_w=40):
        """Filled value boxes: white rects with text, not panel frames."""
        out = []
        for (x0, y0, x1, y1, rgb, idx) in self.rects:
            if rgb != INK:
                continue
            w, h = x1 - x0, y1 - y0
            is_value = ((min_h <= h <= 120 and min_w <= w <= 304) or
                        (10 <= h <= 120 and 120 <= w <= 304))
            if not is_value:
                continue
            if x0 < 0 or x1 > 320 or y0 < 20 or y1 > 226:
                continue
            if self.covered(x0, y0, x1, y1, idx):
                continue
            # A frame (note cell, meter outline) has a later background rect
            # inside it; an inverted cell is solid.
            area = max(1.0, w * h)
            framed = False
            for (ix0, iy0, ix1, iy1, irgb, iidx) in self.rects:
                if iidx <= idx:
                    continue
                if ix0 >= x0 and iy0 >= y0 and ix1 <= x1 and iy1 <= y1:
                    if (ix1 - ix0) * (iy1 - iy0) >= area * 0.5:
                        framed = True
                        break
            if framed:
                continue
            inside = [g for g in self.glyphs
                      if x0 <= g[0] <= x1 and y0 - 3 <= g[1] <= y1
                      and g[5] > idx]
            inside.sort(key=lambda g: (g[1], g[0]))
            text = ""
            last_y = None
            for g in inside:
                if last_y is not None and g[1] != last_y:
                    text += " / "
                text += chr(g[3])
                last_y = g[1]
            out.append({"rect": (x0, y0, x1, y1), "text": text,
                        "empty": not inside, "idx": idx})
        return out

    def in_any_box(self, x, y, boxes=None):
        for b in (boxes if boxes is not None else self.boxes()):
            x0, y0, x1, y1 = b["rect"]
            if x0 <= x < x1 and y0 <= y < y1:
                return b
        return None

    def toast(self):
        for (x0, y0, x1, y1, rgb, idx) in self.rects:
            if rgb == 0 and x0 <= 0 and x1 >= 320 and 140 <= y0 <= 200 \
                    and y1 >= 230:
                return True
        return False


def parse_dump(path: Path) -> State | None:
    try:
        data = path.read_bytes()
    except OSError:
        return None
    if len(data) < 64 or data[:8] != b"EVEDUMP1":
        return None
    ramdl_off = struct.unpack_from("<I", data, 40)[0]
    raw = data[ramdl_off:ramdl_off + 8192]
    words = list(struct.unpack_from("<%dI" % (len(raw) // 4), raw, 0))
    st = State()
    i, mode, color = 0, None, 0
    color = 0
    while i < len(words):
        w = words[i]
        if w == 0:
            break
        if (w >> 24) == 0x04:                       # COLOR_RGB
            color = w & 0xFFFFFF
            i += 1
            continue
        if w in (0x26000007,) or (w >> 24) == 0x02:  # CLEAR
            i += 1
            continue
        if w == 0x1F000009:
            mode = "rect"
            i += 1
            continue
        if w in (0x1F000001, 0x1F000003, 0x1F000004, 0x1F000008):
            mode = w
            i += 1
            continue
        if w == 0x21000000:
            mode = None
            i += 1
            continue
        if (w >> 30) == 1:                          # VERTEX2F
            if mode == "rect":
                x = (w >> 15) & 0x7FFF
                y = w & 0x7FFF
                if x & 0x4000:
                    x -= 0x8000
                if y & 0x4000:
                    y -= 0x8000
                st.rects.append((x / 16.0, y / 16.0, 0, 0, color, i))
            i += 1
            continue
        if (w >> 31) == 1:                          # VERTEX2II
            gx = (w >> 21) & 0x1FF
            gy = (w >> 12) & 0x1FF
            handle = (w >> 7) & 0x1F
            char = w & 0x7F
            st.glyphs.append((gx, gy, handle, char, color, i))
            i += 1
            continue
        if w == 0xFFFFFF43:                        # CMD_SETBITMAP + 3 args
            i += 4
            continue
        if w in (0xFFFFFF9B, 0xFFFFFF9C):           # SCISSOR_*
            i += 2
            continue
        if w == 0x0E000000:                        # LINE_WIDTH
            i += 2
            continue
        if w == 0xFFFFFF0C:                        # CMD_TEXT: x, y, font, str
            xy, font = words[i + 1], words[i + 2]
            x, y = xy & 0xFFFF, (xy >> 16) & 0xFFFF
            j = i + 3
            s = bytearray()
            while j < len(words):
                s += struct.pack("<I", words[j])
                j += 1
                if b"\0" in s:
                    break
            st.texts.append({"x": x, "y": y, "font": font,
                             "s": s.split(b"\0")[0].decode("latin1"),
                             "rgb": color, "handle": None})
            i = j
            continue
        i += 1

    # VERTEX2F rects arrive as two corners; pair them in order.
    st.rects = [(a[0], a[1], b[0], b[1], a[4], a[5])
                for a, b in zip(st.rects[0::2], st.rects[1::2])]

    # Rebuild text runs from consecutive glyph draws (the coprocessor expands
    # CMD_TEXT into per-glyph BITMAPS commands).
    glyphs = [g for g in st.glyphs
              if FONTS and FONTS.is_text(g[2], g[3])]
    # A few screens draw their bottom keys twice (same glyph, position and
    # colour).  That is invisible; keep one copy so a text run is not split.
    uniq, seen = [], set()
    for g in glyphs:
        if g[:5] in seen:
            continue
        seen.add(g[:5])
        uniq.append(g)
    glyphs = uniq
    glyphs.sort(key=lambda g: (g[1], g[0]))
    runs = []
    for g in glyphs:
        gx, gy, handle, char, rgb, gidx = g
        if runs:
            r = runs[-1]
            prev = r["glyphs"][-1]
            adv = FONTS.advance(prev[2], prev[3])
            if (prev[1] == gy and prev[2] == handle and prev[4] == rgb and
                    abs(gx - (prev[0] + adv)) <= 2):
                r["glyphs"].append(g)
                r["x1"] = gx + FONTS.advance(handle, char)
                continue
        runs.append({"glyphs": [g], "x": gx, "y": gy,
                     "x1": gx + FONTS.advance(handle, char),
                     "y1": gy + FONTS.ascent(handle), "handle": handle,
                     "rgb": rgb, "idx": g[5]})
    for r in runs:
        r["s"] = "".join(chr(g[3]) for g in r["glyphs"])
        st.texts.append({"x": r["x"], "y": r["y"], "x1": r["x1"],
                         "y1": r["y1"], "s": r["s"], "rgb": r["rgb"],
                         "handle": r["handle"], "idx": r["idx"]})

    # Header: the left token and the right-hand n/N.
    top = [t for t in st.texts if t["y"] < 24]
    if top:
        st.title = " ".join(t["s"] for t in sorted(top, key=lambda t: t["x"]))
        pages = [t for t in top if re.fullmatch(r"\d+/\d+", t["s"].strip())]
        if pages:
            p = max(pages, key=lambda t: t["x"])["s"].strip()
            n, c = p.split("/")
            st.page = (int(n), int(c))
    return st


# --------------------------------------------------------------- X11 shift ---
class XHold:
    """Hold a key in the simulator window; the script's markers time it."""

    def __init__(self, display):
        self.display = display
        self.ok = False
        try:
            self.x11 = ctypes.CDLL("libX11.so.6")
            self.xtst = ctypes.CDLL("libXtst.so.6")
        except OSError:
            return
        x11, xt = self.x11, self.xtst
        x11.XOpenDisplay.restype = ctypes.c_void_p
        x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        x11.XRootWindow.restype = ctypes.c_ulong
        x11.XRootWindow.argtypes = [ctypes.c_void_p, ctypes.c_int]
        x11.XQueryTree.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                                   ctypes.POINTER(ctypes.c_ulong),
                                   ctypes.POINTER(ctypes.c_ulong),
                                   ctypes.POINTER(ctypes.POINTER(ctypes.c_ulong)),
                                   ctypes.POINTER(ctypes.c_uint)]
        x11.XFetchName.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                                   ctypes.POINTER(ctypes.c_char_p)]
        x11.XSetInputFocus.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                                       ctypes.c_int, ctypes.c_ulong]
        x11.XWarpPointer.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                                     ctypes.c_ulong, ctypes.c_int, ctypes.c_int,
                                     ctypes.c_uint, ctypes.c_uint,
                                     ctypes.c_int, ctypes.c_int]
        x11.XStringToKeysym.restype = ctypes.c_ulong
        x11.XStringToKeysym.argtypes = [ctypes.c_char_p]
        x11.XKeysymToKeycode.restype = ctypes.c_ubyte
        x11.XKeysymToKeycode.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        x11.XFlush.argtypes = [ctypes.c_void_p]
        x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
        x11.XFree.argtypes = [ctypes.c_void_p]
        xt.XTestFakeKeyEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint,
                                         ctypes.c_int, ctypes.c_ulong]
        self.dpy = x11.XOpenDisplay(display.encode())
        self.win = 0
        self.codes = {}
        if self.dpy:
            for name in ("1", "2", "3", "4", "5", "6",
                         "F1", "F2", "F3", "F4", "F5", "Return"):
                ks = x11.XStringToKeysym(name.encode())
                self.codes[name] = x11.XKeysymToKeycode(self.dpy, ks)
            self.ok = bool(self.codes["6"])
        self.thread = None
        self.lock = threading.Lock()

    def _key(self, name, down):
        if not self.ok or not self.win:
            return
        code = self.codes.get(name)
        if not code:
            return
        self.xtst.XTestFakeKeyEvent(self.dpy, code, 1 if down else 0, 0)
        self.x11.XFlush(self.dpy)

    def _run(self, seq):
        if not self.ok:
            return
        if not self.win:
            for _ in range(40):
                self.win = self._find(self.x11.XRootWindow(self.dpy, 0))
                if self.win:
                    break
                time.sleep(0.1)
        if not self.win:
            return
        x11 = self.x11
        x11.XSetInputFocus(self.dpy, self.win, 1, 0)
        x11.XWarpPointer(self.dpy, 0, self.win, 0, 0, 0, 0, 50, 50)
        x11.XSync(self.dpy, 0)
        for step in seq:
            kind, arg = step
            if kind == "sleep":
                time.sleep(arg)
            elif kind == "down":
                self._key(arg, True)
            elif kind == "up":
                self._key(arg, False)
            elif kind == "tap":
                self._key(arg, True)
                time.sleep(0.05)
                self._key(arg, False)

    def play(self, seq):
        with self.lock:
            if self.thread and self.thread.is_alive():
                self.thread.join(timeout=0.5)
            self.thread = threading.Thread(target=self._run, args=(seq,),
                                           daemon=True)
            self.thread.start()

    def finish(self):
        with self.lock:
            if self.thread:
                self.thread.join(timeout=5.0)
            if self.ok:
                for name in self.codes:
                    self._key(name, False)
                self.x11.XFlush(self.dpy)

    def _find(self, root):
        x11 = self.x11
        r = ctypes.c_ulong()
        parent = ctypes.c_ulong()
        kids = ctypes.POINTER(ctypes.c_ulong)()
        n = ctypes.c_uint()
        if not x11.XQueryTree(self.dpy, root, ctypes.byref(r),
                              ctypes.byref(parent), ctypes.byref(kids),
                              ctypes.byref(n)):
            return 0
        found = 0
        for i in range(n.value):
            name = ctypes.c_char_p()
            if x11.XFetchName(self.dpy, kids[i], ctypes.byref(name)) \
                    and name.value and b"play-sim" in name.value:
                found = int(kids[i])
                break
            found = self._find(int(kids[i])) or found
            if found:
                break
        if kids:
            x11.XFree(kids)
        return found


# ------------------------------------------------------------------ runner ---
class Event:
    def __init__(self, name, lines, keep=True, dump=True, check=True,
                 kind="event", xtest=None):
        self.name = name
        self.lines = lines
        self.keep = keep
        self.dump = dump
        self.check = check
        self.kind = kind
        self.xtest = xtest


class Run:
    def __init__(self, screen, events, tmp, display, timeout, playing=False):
        self.screen = screen
        self.events = events
        self.tmp = tmp
        self.display = display
        self.timeout = timeout
        self.playing = playing
        self.freeze = None
        self.log = []
        self.xtest_by_marker = []
        for ev in events:
            if ev.xtest is not None:
                self.xtest_by_marker.append(ev.xtest)

    def go(self):
        script = self.tmp / ("%s.txt" % self.screen)
        self.script = script
        lines = ["wait 2600"]
        if not self.playing:
            lines += ["key 4", "wait 500"]   # run the transport: continuous swaps
        for ev in self.events:
            lines += ev.lines
        lines.append("quit")
        script.write_text("\n".join(lines) + "\n")
        shots = self.tmp / ("shots_%s" % self.screen)
        shots.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ, DISPLAY=self.display)
        proc = subprocess.Popen(
            [str(SIM), "--script", str(script), "--shots", str(shots),
             "--name", self.screen],
            cwd=str(self.tmp), env=env, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, bufsize=1)
        holder = XHold(self.display)
        markers = 0
        last_shot = self.events[0].name if self.events else "open"
        deadline = time.time() + self.timeout
        try:
            for line in proc.stdout:
                self.log.append(line.rstrip())
                if line.startswith("shot "):
                    last_shot = Path(line.split()[-1]).stem
                elif line.startswith("marker"):
                    seq = (self.xtest_by_marker[markers]
                           if markers < len(self.xtest_by_marker) else None)
                    markers += 1
                    if seq is not None and holder.ok:
                        holder.play(seq)
                if time.time() > deadline:
                    proc.kill()
                    self.freeze = (last_shot, "simulator timeout")
                    break
            rc = proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            rc = -1
            self.freeze = (last_shot, "simulator hung")
        finally:
            holder.finish()
            if proc.poll() is None:
                proc.kill()
        if rc not in (0, None) and not self.freeze:
            err = "\n".join(self.log[-6:])
            if "stopped swapping frames" in err:
                m = re.search(r"shot (\S+): the app stopped swapping frames",
                              err)
                self.freeze = (m.group(1) if m else last_shot,
                               "no frame swaps")
            else:
                self.freeze = (last_shot, "simulator exit %s" % rc)
        return shots


# ---------------------------------------------------------------- scripts ---
def tap_key(n, wait=260):
    return ["key %d" % n, "wait %d" % wait]


def reenter(screen):
    """Leave and re-open the screen so enter() runs from page 1."""
    other = "step" if screen == "sound" else "sound"
    r, c = PAD[other]
    r2, c2 = PAD[screen]
    return ["pad %d %d" % (r, c), "wait 350",
            "pad %d %d" % (r2, c2), "wait 700"]


def event(name, lines, **kw):
    return Event(name, lines, **kw)


def page_events(screen, page, use_shot=False):
    """Events for one page: shot, A x6, B x6, encoder pairs, push, shift+push."""
    evs = []
    nav = reenter(screen) + ["key 5"] * page + (["wait 400"] if page else [])
    take = "shot" if use_shot else "shotnow"
    evs.append(event("p%d_open" % page,
                     nav + ["%s p%d_open" % (take, page), "dump p%d_open.bin" % page]))
    prev = "p%d_open" % page
    for i in range(1, 7):
        take = "shot" if (use_shot and i == 1) else "shotnow"
        evs.append(event("p%d_A%d" % (page, i),
                         ["key 1", "wait 260", "%s p%d_A%d" % (take, page, i),
                          "dump p%d_A%d.bin" % (page, i)]))
    for i in range(1, 7):
        take = "shot" if (use_shot and i == 1) else "shotnow"
        evs.append(event("p%d_B%d" % (page, i),
                         ["key 2", "wait 260", "%s p%d_B%d" % (take, page, i),
                          "dump p%d_B%d.bin" % (page, i)]))
    for n in (1, -1, 3, -3, 10, -10):
        nm = "p%d_e%+d" % (page, n)
        take = "shot" if (use_shot and n == 1) else "shotnow"
        evs.append(event(nm,
                         ["turn %d" % n, "wait 260", "%s %s" % (take, nm),
                          "dump %s.bin" % nm],
                         kind="encoder"))
    # Cover every value cell of the page: walk A through the cells and run a
    # +1/-1 pair on each, so a CCW bug in a cell that B never reached shows.
    for i in range(4):
        nm = "p%d_c%d0" % (page, i)
        evs.append(event(nm,
                         ["shotnow %s" % nm, "dump %s.bin" % nm],
                         keep=False, kind="encoder"))
        evs.append(event("p%d_c%d+" % (page, i),
                         ["turn 1", "wait 260",
                          "shotnow p%d_c%d+" % (page, i),
                          "dump p%d_c%d+.bin" % (page, i)], kind="encoder"))
        evs.append(event("p%d_c%d-" % (page, i),
                         ["turn -1", "wait 260",
                          "shotnow p%d_c%d-" % (page, i),
                          "dump p%d_c%d-.bin" % (page, i)], kind="encoder"))
        evs.append(event("p%d_c%dA" % (page, i),
                         ["key 1", "wait 260",
                          "dump p%d_c%dA.bin" % (page, i)],
                         keep=False, kind="nav"))
    nm = "p%d_push" % page
    take = "shot" if use_shot else "shotnow"
    evs.append(event(nm,
                     ["push", "wait 300", "%s %s" % (take, nm),
                      "dump %s.bin" % nm], kind="push"))
    nm = "p%d_shiftpush" % page
    take = "shot" if use_shot else "shotnow"
    evs.append(event(nm,
                     ["marker", "wait 800", "%s %s" % (take, nm),
                      "dump %s.bin" % nm, "wait 500"],
                     kind="shift",
                     xtest=[("sleep", 0.4), ("down", "6"), ("sleep", 0.1),
                            ("tap", "Return"), ("sleep", 0.1), ("up", "6")]))
    return evs


def pad_events(screen, use_shot=False):
    evs = []
    r2, c2 = PAD[screen]
    for row in range(1, 9):
        for col in list(range(1, 17)):
            nm = "pad_r%dc%d" % (row, col)
            take = "shot" if (use_shot and row == 1 and col == 1) else "shotnow"
            evs.append(event(nm,
                             ["pad %d %d" % (row, col), "wait 170",
                              "%s %s" % (take, nm), "dump %s.bin" % nm],
                             keep=False, kind="pad"))
        for col in (19, 20):
            nm = "pad_r%dc%d" % (row, col)
            evs.append(event(nm,
                             ["pad %d %d" % (row, col), "wait 350",
                              "shotnow %s" % nm, "dump %s.bin" % nm],
                             keep=False, kind="pad"))
            # The side pad may have opened another screen; come back.
            evs.append(event("pad_reopen_r%dc%d" % (row, col),
                             ["pad %d %d" % (r2, c2), "wait 500"],
                             keep=False, dump=False, check=False, kind="nav"))
    return evs


def roundtrip_events(screen, pages, use_shot=False):
    """NEXT to the last page, then PREV back; compare with fresh opens.

    The references are taken here, immediately before the sweep: the page
    walk's encoder edits legitimately change values (a generator can switch
    from STEP PAT to GEN LIVE), so an old p_open is not a valid reference.
    """
    evs = []
    take = "shot" if use_shot else "shotnow"
    for p in range(pages):
        evs.append(event("rt_ref%d" % p,
                         reenter(screen) + ["key 5"] * p +
                         ["wait 300", "%s rt_ref%d" % (take, p),
                          "dump rt_ref%d.bin" % p]))
    nav = reenter(screen)
    for _ in range(1, pages):
        nav += ["key 5", "wait 260"]
    evs.append(event("rt_last",
                     nav + ["wait 300", "%s rt_last" % take,
                            "dump rt_last.bin"]))
    for i in range(1, pages + 1):
        take = "shot" if (use_shot and i == 1) else "shotnow"
        evs.append(event("rt_p%d" % i,
                         ["key 3", "wait 300", "%s rt_p%d" % (take, i),
                          "dump rt_p%d.bin" % i]))
    return evs


def shift_events(screen, use_shot=False):
    take = "shot" if use_shot else "shotnow"
    # Screen keys are F1..F5 (A, B, LIVE REC, STOP, PERFORM); the number
    # keys are the six right-hand buttons.
    seq = [("sleep", 0.4), ("down", "6"),
           ("sleep", 0.1), ("tap", "F1"),
           ("sleep", 0.3), ("tap", "F2"),
           ("sleep", 0.3), ("tap", "F4"),
           ("sleep", 0.3), ("tap", "F3"),
           ("sleep", 0.3), ("tap", "F5"),
           ("sleep", 0.1), ("up", "6")]
    evs = [event("shift_A",
                 ["marker", "wait 900", "%s shift_A" % take,
                  "dump shift_A.bin"], kind="shift", xtest=seq)]
    for i, nm in enumerate(("shift_B", "shift_PLAY", "shift_PREV",
                            "shift_NEXT")):
        tail = ["wait 300", "%s %s" % (take, nm), "dump %s.bin" % nm]
        if nm == "shift_NEXT":
            tail.append("wait 800")
        evs.append(event(nm, tail, kind="shift"))
    return evs


# ---------------------------------------------------------------- checks ----
def page_str(st):
    return "%d/%d" % st.page if st.page else "?"


def c3_page(st):
    if not st.page:
        return None
    n, total = st.page
    if n > total or n < 1 or total < 1:
        return "header %d/%d" % (n, total)
    return None


def text_in_box(t, b, pad=4):
    x0, y0, x1, y1 = b["rect"]
    return (x0 - pad <= t["x"] <= x1 + pad and
            y0 - pad <= t["y"] <= y1 + pad)


def texts_outside(st, boxes, skip_header=True, skip_hero=False):
    out = []
    for t in st.texts:
        if skip_header and t["y"] < 24:
            continue
        if skip_hero and 24 <= t["y"] < 150:
            continue
        if t["rgb"] == RED:
            continue
        if not st.visible(t):
            continue
        if t["y"] >= 210 and t["s"] == "PLAY":
            continue        # red = transport playing, grey = stopped
        if any(text_in_box(t, b) for b in boxes):
            continue
        out.append((round(t["x"], 1), round(t["y"], 1), t["s"], t["rgb"]))
    return out


def rects_outside(st, boxes, skip_hero=False):
    out = []
    for r in st.rects:
        if r[4] == RED:
            continue
        if r[2] <= r[0] or r[3] <= r[1]:
            continue
        if skip_hero and r[1] >= 24 and r[3] <= 150:
            continue
        if st.covered(r[0], r[1], r[2], r[3], r[5]):
            continue
        if any(b["rect"] == r[:4] for b in boxes):
            continue
        out.append(tuple(round(v, 1) for v in r[:5]))
    return out


def c5_ab(before, after, which, hero=False):
    if before.toast() or after.toast():
        return None
    # The status box (the small white box that names the selected field) is
    # part of the selection feedback, so it is masked like the value cell.
    # On SOUND the hero is the highlighted value (C5), so that band moves
    # with the highlight too.
    boxes = before.boxes(10, 16) + after.boxes(10, 16)
    if texts_outside(before, boxes, skip_hero=hero) != \
            texts_outside(after, boxes, skip_hero=hero):
        return "%s changed text outside the inverted cell" % which
    if rects_outside(before, boxes, skip_hero=hero) != \
            rects_outside(after, boxes, skip_hero=hero):
        return "%s changed a rect outside the inverted cell" % which
    return None


def c5_page(before, after, which):
    if before.page != after.page:
        return None
    return c5_ab(before, after, which)


def c6_layout(st):
    bad = []
    texts = [t for t in st.texts
             if t["rgb"] != RED and t["y"] >= 24 and st.visible(t)]
    for t in texts:
        if t["x1"] >= 316:
            bad.append("text %r reaches x=%d" % (t["s"], int(t["x1"])))
    for i in range(len(texts)):
        a = texts[i]
        for b in texts[i + 1:]:
            if a["x"] < b["x1"] - 1 and b["x"] < a["x1"] - 1 and \
                    a["y"] < b["y1"] - 1 and b["y"] < a["y1"] - 1:
                bad.append("text %r intersects %r" % (a["s"], b["s"]))
    return bad


def selected_text(st):
    boxes = st.boxes()
    if len(boxes) != 1:
        return None
    return boxes[0]["text"]


def signature(st):
    boxes = st.boxes()
    return (tuple(texts_outside(st, boxes)), tuple(rects_outside(st, boxes)))


def full_sig(st):
    """Every visible drawable (text, rect, box), for NEXT/PREV round trips."""
    txt = tuple((round(t["x"], 1), round(t["y"], 1), t["s"], t["rgb"])
                for t in st.texts
                if st.visible(t) and t["rgb"] != RED
                and not (t["y"] >= 210 and t["s"] == "PLAY"))
    rect = tuple(tuple(round(v, 1) for v in r[:5])
                 for r in st.rects if not st.covered(*r[:4], r[5])
                 and r[4] != RED)
    return (txt, rect)


# ------------------------------------------------------------------ report ---
class Report:
    def __init__(self, path):
        self.path = path
        self.data = {"base": "", "screens": {}, "findings": []}
        if path.exists():
            try:
                self.data = json.loads(path.read_text())
            except (OSError, ValueError):
                pass

    def has(self, cid, screen, page):
        return any((f["id"], f["screen"], f["page"]) == (cid, screen, page)
                   for f in self.data["findings"])

    def add(self, cid, screen, page, event, repro, shot, detail):
        key = (cid, screen, page)
        for f in self.data["findings"]:
            if (f["id"], f["screen"], f["page"]) == key:
                return False
        self.data["findings"].append({
            "id": cid, "screen": screen, "page": page, "event": event,
            "repro": repro, "shot": shot, "detail": detail})
        return True

    def save(self):
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.path.write_text(json.dumps(self.data, indent=2) + "\n")
        find = self.data["findings"]
        by_check = {}
        for f in find:
            by_check[f["id"]] = by_check.get(f["id"], 0) + 1
        md = ["# ds4 walk -- objective findings", "",
              "Base: `%s` (beta20).  Every line below is a check result from "
              "the simulator's display list or the frame swap count; no "
              "finding was judged or repaired." % self.data.get("base", ""), "",
              "Checks: C1 FREEZE, C2 ENC-REVERSE, C3 PAGE, C4 CELL, C5 A/B, "
              "C6 OVERLAP/CUT.  Findings dedup by (check, screen, page).", "",
              "**%d findings**: %s." %
              (len(find), ", ".join("%s x%d" % (k, by_check[k])
                                    for k in sorted(by_check))), "",
              "| check | screen | page | event | reproduce | screenshot |",
              "|---|---|---|---|---|---|"]
        for f in sorted(find, key=lambda f: (f["id"], f["screen"], f["page"])):
            script = ("build/reports/emu/walk/%s/script.txt" % f["screen"]
                      if not f["screen"].startswith("m/") else
                      "build/reports/emu/walk/matrix/script.txt")
            md.append("| %s | %s | %s | %s | %s (script: %s) | %s |" %
                      (f["id"], f["screen"], f["page"], f["event"],
                       f["repro"], script, f["shot"] or "-"))
        m = self.data.get("matrix")
        if m:
            srcs = [x[0] for x in SCREENS]
            md += ["", "## 16x16 arrival matrix", "",
                   "`same` = the arrival matches the direct open; `page` = "
                   "the header page/count is stale; `help` = HELP opens on "
                   "the source's topic (by design, not compared).", "",
                   "| target \\ source | " + " | ".join(srcs) + " |",
                   "|---|" + "---|" * len(srcs)]
            code = {"same": "same", "toast": "toast",
                    "help-context": "help"}
            for t in srcs:
                row = m.get(t, {})
                cells = []
                for s in srcs:
                    v = row.get(s, "-")
                    if v.startswith("page"):
                        cells.append("**page**")
                    else:
                        cells.append(code.get(v, v))
                md.append("| **%s** | %s |" % (t, " | ".join(cells)))
        # No hardcoded findings.  Every row of this report comes from
        # the run above; the old "known findings" table was literal text and
        # read as evidence even when the run found nothing.
        md += ["", "## Coverage", "",
               "| screen | pages | events | kept shots | freeze |",
               "|---|---|---|---|---|"]
        for k, s in sorted(self.data["screens"].items()):
            md.append("| %s | %s | %d | %d | %s |" %
                      (k, s.get("pages", "?"), s.get("events", 0),
                       s.get("shots", 0), s.get("freeze", "-") or "-"))
        md += ["", "## Notes and limits", "",
               "has no cell walk; its two pages are otherwise covered.",
               "- SIGFPE (B13): one walk run on a pre-merge tree exited -8 and "
               "never reproduced; no backtrace was kept, so nothing is "
               "asserted here.  A future occurrence must be captured with a "
               "core/gdb rather than described from memory.",
               "- C2 pairs at a range boundary are reported even when the "
               "forward step clamped (e.g. SETTINGS LED BRT 90% +3/-3); the "
               "step reports say which are likely clamps.",
               "- C4 reports an empty box and more than one box per page; it "
               "cannot report a zero count on a page that should have one.",
               "- PERFORM and the CLIPS/LAUNCH screen are the same overlay; "
               "PERFORM is entered with the PERFORM key, LAUNCH with the side "
               "pad.  The macro values morph while the transport runs, so only "
               "the page and the selected cells are compared in the matrix.",
               "- Shift is held with XTest under Xvfb: the script can only tap "
               "a right button, and the tests need Shift held."]
        (self.path.parent / "walk.md").write_text("\n".join(md) + "\n")


# -------------------------------------------------------------------- walk ---
def preflight(tmp, display):
    """Is the transport already running after boot?  Then no PLAY needed."""
    evs = [event("pre", ["wait 2600", "shotnow pre", "dump pre.bin"])]
    run = Run("pre", evs, tmp, display, 60, playing=True)
    run.go()
    st = parse_dump(tmp / "pre.bin")
    if st is None:
        return False
    for (x0, y0, x1, y1, rgb, idx) in st.rects:
        if rgb == RED and y0 < 24 and x0 > 290:
            return True
    return False


def discover(screen, tmp, display, report, playing):
    r2, c2 = PAD[screen]
    evs = [event("d0", ["pad %d %d" % (r2, c2), "wait 800",
                        "shot d0", "dump d0.bin"])]
    for i in range(1, 15):
        evs.append(event("d%d" % i,
                         ["key 5", "wait 350", "shotnow d%d" % i,
                          "dump d%d.bin" % i]))
    run = Run(screen, evs, tmp, display, 120, playing)
    shots = run.go()
    states = {}
    for ev in evs:
        st = parse_dump(tmp / ("%s.bin" % ev.name)) if ev.dump else None
        if st:
            states[ev.name] = st
    pages = 1
    header_pages = 0
    for i in range(1, 15):
        st = states.get("d%d" % i)
        if st and st.page:
            header_pages = max(header_pages, st.page[1])
    if header_pages:
        pages = header_pages
    else:
        # No n/N in the header: the screen's last page is where NEXT stops
        # changing the drawn content.
        last = signature(states.get("d0")) if states.get("d0") else None
        changed = 0
        for i in range(1, 15):
            st = states.get("d%d" % i)
            if st is None:
                break
            sig = signature(st)
            if sig != last:
                changed = i
                last = sig
        pages = changed + 1
    if run.freeze:
        report.add("C1", screen, page_str(states.get("d0", State())),
                   run.freeze[0], "open the screen and wait for a frame",
                   "", run.freeze[1])
    return pages, states, shots, run.freeze


def walk_screen(screen, tmp, display, report, playing):
    title = SCREEN_BY_KEY[screen][1]
    print("walk: %s" % screen, flush=True)
    # A re-run replaces this screen's evidence and findings, never the others'.
    report.data["findings"] = [f for f in report.data["findings"]
                               if f["screen"] != screen]
    outdir = OUT / screen
    shutil.rmtree(outdir, ignore_errors=True)
    outdir.mkdir(parents=True, exist_ok=True)
    pages, disc, disc_shots, freeze = discover(screen, tmp, display, report,
                                               playing)
    evs = []
    for p in range(pages):
        evs += page_events(screen, p, use_shot=True)
    evs += pad_events(screen, use_shot=True)
    evs += roundtrip_events(screen, pages, use_shot=True)
    evs += shift_events(screen, use_shot=True)
    run = Run(screen, evs, tmp, display, 240 + 30 * pages, playing)
    shots = run.go()
    try:
        shutil.copyfile(run.script, outdir / "script.txt")
    except OSError:
        pass
    if run.freeze:
        (outdir / "crash_log.txt").write_text("\n".join(run.log) + "\n")
        report.add("C1", screen, "?", run.freeze[0],
                   "run the screen's script.txt to the failing event", "", 
                   run.freeze[1])

    outdir = OUT / screen
    outdir.mkdir(parents=True, exist_ok=True)
    seq = 0
    kept = 0
    states = {}
    shot_path = {}
    for ev in evs:
        if not ev.dump:
            continue
        st = parse_dump(tmp / ("%s.bin" % ev.name))
        if st is None:
            continue
        states[ev.name] = st
        # keep the required evidence (pages, A/B, encoder, push, shift);
        # pad-sweep shots stay only when a check below fires.
        if ev.keep:
            src = shots / ("%s.png" % ev.name)
            if src.exists():
                seq += 1
                kept += 1
                dst = outdir / ("%03d_%s.png" % (seq, ev.name))
                recompress(src, dst)
                shot_path[ev.name] = str(dst.relative_to(ROOT))

    findings = 0

    def shot_of(name):
        if name in shot_path:
            return shot_path[name]
        src = shots / ("%s.png" % name)
        if not src.exists():
            return ""
        nonlocal seq, kept
        seq += 1
        kept += 1
        dst = outdir / ("%03d_%s.png" % (seq, name))
        recompress(src, dst)
        shot_path[name] = str(dst.relative_to(ROOT))
        return shot_path[name]

    def add(cid, page, name, repro, detail):
        nonlocal findings
        if report.has(cid, screen, page):
            return 0
        shot = shot_of(name)
        if report.add(cid, screen, page, name, repro, shot, detail):
            findings += 1
            return 1
        return 0

    # C3 / C6 on every captured state (side-column pads land on another
    # screen; those states belong to the arrival matrix, not this screen).
    for name, st in states.items():
        if re.fullmatch(r"pad_r\d+c(19|20)", name):
            continue
        page = page_str(st)
        why = c3_page(st)
        if why:
            add("C3", page, name,
                "open %s and reach %s" % (title, name), why)
        for msg in c6_layout(st)[:4]:
            add("C6", page, name,
                "open %s and reach %s" % (title, name), msg)

    # C4: per page, the number of filled boxes and empty boxes.
    pages_seen = {}
    for name, st in states.items():
        if not re.match(r"p\d+_(open|A\d|B\d|e[+-]\d+)", name):
            continue
        if re.fullmatch(r"pad_r\d+c(19|20)", name):
            continue
        p = name.split("_")[0]
        boxes = st.boxes()
        filled = [b for b in boxes if not b["empty"]]
        empty = [b for b in boxes if b["empty"]]
        pages_seen.setdefault(p, []).append((name, len(filled), len(empty)))
        for b in empty:
            add("C4", page_str(st), name,
                "open %s, page %s" % (title, p),
                "empty inverted box at %s" % (b["rect"],))
    for p, rows in pages_seen.items():
        counts = [c for _, c, _ in rows]
        if max(counts) > 1:
            odd = [(n, c) for n, c, _ in rows if c > 1]
            name = odd[0][0]
            add("C4", p, name,
                "open %s, page %s and step A/B" % (title, p),
                "more than one inverted value cell: %s" %
                ", ".join("%s=%d" % (n, c) for n, c in odd[:6]))
    box_counts = {p: sorted({c for _, c, _ in rows})
                  for p, rows in pages_seen.items()}

    # C2: +N/-N pairs.  Script order: +1, -1, +3, -3, +10, -10.
    starts = {1: "B6", 3: "e-1", 10: "e-3"}
    for p in range(pages):
        for n in (1, 3, 10):
            start = states.get("p%d_%s" % (p, starts[n]))
            minus = states.get("p%d_e-%d" % (p, n))
            if start is None or minus is None:
                continue
            vv = selected_text(start)
            v1 = selected_text(minus)
            vp = selected_text(states.get("p%d_e+%d" % (p, n)))
            if start.page != minus.page or signature(start) != signature(minus):
                continue        # the turn changed the view, not a value
            if vp == vv and v1 != vv:
                continue        # +N clamped at a limit; -N is not a reversal
            if vv is not None and v1 is not None and vv != v1:
                add("C2", page_str(minus), "p%d_e%+d" % (p, n),
                    "open %s, page %d, turn %+d then %d on the selected cell"
                    % (title, p, n, -n),
                    "value %r -> %r after %+d/%d" % (vv, v1, n, -n))
        # The four-cell A sweep: +1/-1 on every cell of the page.
        for i in range(4):
            start = states.get("p%d_c%d0" % (p, i))
            minus = states.get("p%d_c%d-" % (p, i))
            if start is None or minus is None:
                continue
            vv = selected_text(start)
            v1 = selected_text(minus)
            vp = selected_text(states.get("p%d_c%d+" % (p, i)))
            if start.page != minus.page or signature(start) != signature(minus):
                continue        # the turn changed the view, not a value
            if vp == vv and v1 != vv:
                continue        # +1 clamped at a limit; -1 is not a reversal
            if vv is not None and v1 is not None and vv != v1:
                add("C2", page_str(minus), "p%d_c%d-" % (p, i),
                    "open %s, page %d, select cell %d (A), turn +1 then -1"
                    % (title, p, i + 1),
                    "value %r -> %r after +1/-1" % (vv, v1))

    # C5: A/B only move the inverted cell; NEXT/PREV on the same page must
    # not change content.  Screens whose A/B are page keys are exempt.
    for p in range(pages):
        prev = states.get("p%d_open" % p)
        for i in range(1, 7):
            cur = states.get("p%d_A%d" % (p, i))
            if prev and cur and screen not in AB_PAGE_SCREENS:
                why = c5_ab(prev, cur, "A", hero=(screen in HERO_SCREENS))
                if why:
                    add("C5", page_str(cur), "p%d_A%d" % (p, i),
                        "open %s, page %d, press A %d times"
                        % (title, p, i), why)
            prev = cur or prev
        prev = states.get("p%d_A6" % p) or states.get("p%d_open" % p)
        for i in range(1, 7):
            cur = states.get("p%d_B%d" % (p, i))
            if prev and cur and screen not in AB_PAGE_SCREENS:
                why = c5_ab(prev, cur, "B", hero=(screen in HERO_SCREENS))
                if why:
                    add("C5", page_str(cur), "p%d_B%d" % (p, i),
                        "open %s, page %d, press B %d times"
                        % (title, p, i), why)
            prev = cur or prev
    for ev in evs:
        if ev.kind != "pad" or re.fullmatch(r"pad_r\d+c(19|20)", ev.name):
            continue
        st = states.get(ev.name)
        if st is None:
            continue
        for msg in c6_layout(st)[:2]:
            add("C6", page_str(st), ev.name,
                "open %s and press pad %s" %
                (title, ev.name.split("_")[-1]), msg)

    # Page round trip: a page reached by NEXT or PREV must look exactly like
    # the same page opened directly a moment earlier (stale page/highlight).
    for name, st in states.items():
        ref_name = None
        # GEN's page count follows the selected generator; when it changed
        # during the sweep the round-trip reference is stale.  Skip it.
        if (name.startswith("rt_") and st.page and st.page[1] != pages):
            continue
        m = re.match(r"rt_p(\d+)$", name)
        if m and int(m.group(1)) >= 1:
            # Page keys wrap, so the i-th PREV from the last page is
            # page (pages - 1 - i) modulo pages.
            idx = (pages - 1 - int(m.group(1))) % pages
            ref_name = "rt_ref%d" % idx
        elif name == "rt_last" and pages >= 1:
            ref_name = "rt_ref%d" % (pages - 1)
        if ref_name is None:
            continue
        ref = states.get(ref_name)
        if ref is None or not st.page or not ref.page:
            continue
        if st.toast() or ref.toast():
            continue
        if full_sig(ref) == full_sig(st):
            continue
        add("C5", page_str(st), name,
            "open %s, NEXT to the last page, then PREV back" % title,
            "page %s reached by %s differs from the direct open (%s)" %
            (page_str(st), "NEXT" if name == "rt_last" else "PREV",
             ref_name))

    # A screen that shows n/N when it opens must keep showing it.
    p0 = states.get("p0_open")
    if p0 is not None and p0.page and p0.page[1] >= 2:
        for name, st in states.items():
            if re.fullmatch(r"pad_r\d+c(19|20)", name):
                continue
            if not name.startswith(("p", "rt", "shift")):
                continue
            if st.page is None:
                add("C3", "?", name,
                    "open %s and step A/B/encoder" % title,
                    "page indicator %d/%d disappears after this event" %
                    p0.page)
                break

    # NEXT must reach the page it was asked for: pN_open is a fresh open
    # followed by N NEXT presses and must show page N+1.
    for name, st in states.items():
        m = re.match(r"p(\d+)_open$", name)
        if not m or not st.page or st.page[1] < 2:
            continue
        want = int(m.group(1)) + 1
        if st.page[0] != want:
            add("C5", page_str(st), name,
                "open %s and press NEXT %d times" % (title, want - 1),
                "header %d/%d after %d NEXT (expected %d/%d)" %
                (st.page[0], st.page[1], want - 1, want, st.page[1]))

    report.data["screens"][screen] = {
        "title": title, "pages": pages, "events": len(evs),
        "shots": kept, "freeze": run.freeze[1] if run.freeze else "",
        "checks": "C1-C6", "box_counts": box_counts,
    }
    report.save()
    print("walk: %s: %d pages, %d events, %d shots, %d findings%s" %
          (screen, pages, len(evs), kept, findings,
           " FREEZE" if run.freeze else ""), flush=True)
    return findings


def recompress(src, dst):
    if Image is None:
        shutil.copyfile(src, dst)
        return
    im = Image.open(src).convert("RGB")
    im.save(dst, optimize=True)


def box_sig(st):
    return tuple(b["rect"] for b in st.boxes(10, 16))


def matrix_events(targets=None):
    """Every source screen -> every target screen, plus a direct-open ref."""
    evs = []
    tlist = targets or [s[0] for s in SCREENS]
    for t in tlist:
        neutral = "step" if t == "sound" else "sound"
        nr, nc = PAD[neutral]
        tr, tc = PAD[t]
        evs.append(event("m_ref_%s" % t,
                         ["pad %d %d" % (nr, nc), "wait 300",
                          "pad %d %d" % (tr, tc), "wait 800",
                          "shotnow m_ref_%s" % t,
                          "dump m_ref_%s.bin" % t],
                         kind="matrix"))
        for s in [x[0] for x in SCREENS]:
            nm = "m_%s_%s" % (s, t)
            sr, sc = PAD[s]
            evs.append(event(nm,
                             ["pad %d %d" % (sr, sc), "wait 500",
                              "pad %d %d" % (tr, tc), "wait 700",
                              "shotnow %s" % nm, "dump %s.bin" % nm],
                             kind="matrix"))
    return evs


def walk_matrix(tmp, display, report, playing, targets=None):
    print("walk: 16x16 arrival matrix", flush=True)
    # A re-run replaces the matrix findings, not the screen findings.
    report.data["findings"] = [
        f for f in report.data["findings"]
        if not f["screen"].startswith("m/")
        and not f["event"].startswith("arrival")]
    report.data["screens"].pop("matrix", None)
    outdir = OUT / "matrix"
    shutil.rmtree(outdir, ignore_errors=True)
    outdir.mkdir(parents=True, exist_ok=True)
    evs = matrix_events(targets)
    # No PLAY press: a stopped transport keeps the PLAY key grey for
    # every arrival (the demo song can stop mid-run).
    run = Run("matrix", evs, tmp, display, 2600, True)
    shots = run.go()
    try:
        shutil.copyfile(run.script, outdir / "script.txt")
    except OSError:
        pass
    if run.freeze:
        (outdir / "crash_log.txt").write_text("\n".join(run.log) + "\n")
        report.add("C1", "matrix", "?", run.freeze[0],
                   "run matrix/script.txt", "", run.freeze[1])

    states = {}
    for ev in evs:
        st = parse_dump(tmp / ("%s.bin" % ev.name))
        if st is not None:
            states[ev.name] = st
    seq = 0
    shot_path = {}
    for ev in evs:
        src = shots / ("%s.png" % ev.name)
        if src.exists():
            seq += 1
            dst = outdir / ("%03d_%s.png" % (seq, ev.name))
            recompress(src, dst)
            shot_path[ev.name] = str(dst.relative_to(ROOT))

    matrix = {}
    for t in (targets or [s[0] for s in SCREENS]):
        ref = states.get("m_ref_%s" % t)
        if ref is None:
            continue
        bad = []
        first_bad = None
        row = {}
        for s in [x[0] for x in SCREENS]:
            arr = states.get("m_%s_%s" % (s, t))
            if arr is None:
                row[s] = "no dump"
                continue
            why = ""
            if t == "help":
                # HELP opens on the current screen's topic (STEP, SOUND, ...);
                # that is by design.
                row[s] = "help-context"
                continue
            # Live values (GEN seed, PERFORM macro morph) change every
            # frame; an arrival is stale when the page or the selected cell
            # differs, so compare those, not the pixels.
            if ref.page and (arr.page is None or arr.page != ref.page):
                why = "page %s" % page_str(arr)
            elif box_sig(ref) != box_sig(arr):
                why = "highlight"
            row[s] = why or "same"
            if why and why != "toast":
                bad.append("%s (%s)" % (s, why))
                if first_bad is None:
                    first_bad = s
        matrix[t] = row
        if bad:
            page = page_str(ref)
            report.add("C5", "m/" + t, page, "arrival from " + ",".join(
                           b.split(" ")[0] for b in bad[:8]),
                       "open each source screen, then open %s; the arrival "
                       "differs from the direct open" % t,
                       shot_path.get("m_%s_%s" % (first_bad, t), ""),
                       "; ".join(bad[:12]))
    report.data["matrix"] = matrix
    report.data["screens"]["matrix"] = {
        "title": "16x16 arrivals", "pages": "-", "events": len(evs),
        "shots": seq, "freeze": run.freeze[1] if run.freeze else "",
        "checks": "C1/C3/C5",
    }
    report.save()
    bad_targets = sum(1 for t, row in matrix.items()
                      if any(v not in ("same", "toast") for v in row.values()))
    print("walk: matrix: %d targets with a differing arrival, %d shots" %
          (bad_targets, seq), flush=True)
    return sum(1 for row in matrix.values() for v in row.values()
               if v not in ("same", "toast"))


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--screens", default=",".join(s[0] for s in SCREENS))
    ap.add_argument("--matrix-targets", default="",
                    help="comma-separated targets for --matrix (debug)")
    ap.add_argument("--matrix", action="store_true",
                    help="run the 16x16 arrival matrix instead of screens")
    ap.add_argument("--keep-tmp", action="store_true")
    ap.add_argument("--display", default=None)
    args = ap.parse_args(argv[1:])
    if not SIM.exists():
        print("walk: build the simulator first:\n"
              "  make -C apps/composer UI_FONT_COMPRESSED=1 PLAY=1 "
              "SIM_EVE=bt8xxemu FONT_DIAG=0 sim", file=sys.stderr)
        return 2
    if FONTS is None:
        print("walk: %s missing" % FONTS_C, file=sys.stderr)
        return 2
    OUT.mkdir(parents=True, exist_ok=True)
    report = Report(OUT / "walk.json")
    # The revision the walk ran on, for the report (none outside a git tree).
    try:
        report.data["base"] = subprocess.check_output(
            ["git", "-C", str(ROOT), "rev-parse", "--short", "HEAD"],
            text=True, stderr=subprocess.DEVNULL).strip()
    except (subprocess.CalledProcessError, OSError):
        report.data["base"] = "unknown"
    wanted = [s.strip() for s in args.screens.split(",") if s.strip()]
    bad = [s for s in wanted if s not in SCREEN_BY_KEY]
    if bad:
        print("walk: unknown screen(s) %s" % ",".join(bad), file=sys.stderr)
        return 2

    tmp = Path(tempfile.mkdtemp(prefix="walk_"))
    display = args.display or (":%d" % (90 + os.getpid() % 9))
    xvfb = None
    if not args.display:
        xvfb = subprocess.Popen(["Xvfb", display, "-screen", "0",
                                 "800x600x24"],
                                stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL)
        time.sleep(0.6)
    total = 0
    try:
        playing = preflight(tmp, display)
        print("walk: transport %s after boot" %
              ("running" if playing else "stopped"), flush=True)
        if args.matrix:
            tg = ([x.strip() for x in args.matrix_targets.split(",")
                   if x.strip()] or None)
            total += walk_matrix(tmp, display, report, playing, tg)
        else:
            for screen in wanted:
                total += walk_screen(screen, tmp, display, report, playing)
    finally:
        if xvfb:
            xvfb.terminate()
        if not args.keep_tmp:
            shutil.rmtree(tmp, ignore_errors=True)
    report.save()
    print("walk: DONE, %d new findings, %d total" %
          (total, len(report.data["findings"])))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
