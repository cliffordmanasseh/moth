#!/usr/bin/env python3
"""Capture the screenshots for docs/MANUAL.md from the PC simulator (the twin).

    tools/manual_shots.py [--sim PATH] [--out DIR] [scenario ...]

Each scenario is a short list of panel actions.  It is written as a
simulator-harness script (MOTH_HARNESS, see apps/composer/core/sim_harness.c),
the firmware runs it headless, and every `shot` produces the 320x240 screen
plus the 8x20 pad LED colours.  The two are composed into one picture:
the screen at 2x on the left and the pad grid, with its LEDs, on the right.

The picture is a function of the firmware only: re-run this script after a UI
change and the manual's pictures follow.  Nothing here touches the SD card of
a real board.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_SIM = ROOT / "apps/composer/build/sim/composer"
SD_TEMPLATE = None          # a FAT32 card image copied into every run
BLANK_TEMPLATE = None       # an empty card (project saves work on it)

# ----------------------------------------------------------------- panel ----
# Column 19 / 20 (1-based) are the two right-hand pad columns; columns 17 and
# 18 select a track; 1..16 is the 8x16 grid.
PAGES = {"STEP": 1, "SOUND": 2, "FILTER": 3, "MOD": 4,
         "AUTOM": 5, "MIX": 6, "SESSION": 7, "SONG": 8}
MODES = {"REC": 1, "MIDI": 2, "SYNC": 3, "RECSET": 4,
         "DISPLAY": 5, "SYSTEM": 6, "FX": 7}
# Mux channels of the screen keys and right-hand buttons (see sim.h).
KEY = {"A": 0, "B": 3, "PREV": 7, "PLAY": 8, "NEXT": 9,
       "FILL": 1, "PAT": 2, "SAVE": 4, "COPY": 5, "SHIFT": 10, "VIEW": 11,
       "ENC": 6}


class Script:
    """Builds a harness script and remembers which shots it asked for."""

    def __init__(self, boot=2500, card="rack"):
        self.card = card
        self.lines = ["wait %d" % boot]
        self.shots: list[str] = []

    # -- raw ---------------------------------------------------------------
    def wait(self, ms=300):
        self.lines.append("wait %d" % ms)

    def raw(self, line):
        self.lines.append(line)

    # -- pads --------------------------------------------------------------
    def pad(self, row, col, wait=300):
        self.lines += ["pad %d %d" % (row, col), "wait %d" % wait]

    def page(self, name, wait=450):
        self.pad(PAGES[name], 20, wait)

    def mode(self, name, wait=450):
        self.pad(MODES[name], 19, wait)

    def track(self, n, wait=350):
        self.pad((n - 1) % 8 + 1, 17 + (n - 1) // 8, wait)

    def grid(self, row, col, wait=250):
        self.pad(row, col, wait)

    def hold(self, row, col, ms=700):
        self.lines += ["press %d %d" % (row, col), "wait %d" % ms]

    def release(self, row, col, wait=300):
        self.lines += ["release %d %d" % (row, col), "wait %d" % wait]

    # -- keys --------------------------------------------------------------
    def tap(self, name, wait=300):
        self.lines += ["tap %d" % KEY[name], "wait %d" % wait]

    def next(self, n=1, wait=350):
        for _ in range(n):
            self.tap("NEXT", wait)

    def prev(self, n=1, wait=350):
        for _ in range(n):
            self.tap("PREV", wait)

    def shift(self, name, wait=450):
        """Hold Shift, tap a button, release Shift."""
        self.lines += ["shift 1", "wait 120", "tap %d" % KEY[name],
                       "wait 120", "shift 0", "wait %d" % wait]

    def shift_enc(self, n, wait=300):
        self.lines += ["shift 1", "wait 120", "enc %d" % n, "wait 120",
                       "shift 0", "wait %d" % wait]

    def enc(self, n=1, wait=250):
        self.lines += ["enc %d" % n, "wait %d" % wait]

    def push(self, wait=350):
        self.lines += ["push", "wait %d" % wait]

    def knob(self, k, delta, wait=300, wake=True):
        """Turn knob k (1..15) by delta detents.  A resting knob swallows its
        first clicks (the board's anti-jitter wake filter), so wake it first
        with +3 / -3 unless wake=False."""
        if wake:
            self.lines += ["turn %d 3" % k, "wait 150", "turn %d -3" % k,
                           "wait 150"]
        self.lines += ["turn %d %d" % (k, delta), "wait %d" % wait]

    # -- pictures ----------------------------------------------------------
    def shot(self, name, wait=250):
        self.lines += ["wait %d" % wait, "shot %s" % name, "leds"]
        self.shots.append(name)

    def text(self):
        return "\n".join(self.lines + ["quit"]) + "\n"


# --------------------------------------------------------------- composing --
def _font(size):
    for p in ("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
              "/usr/share/fonts/dejavu/DejaVuSansMono.ttf"):
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()


def parse_leds(log: str):
    """Return the list of 8x20 LED frames, one per `leds` line, in order."""
    frames = []
    for line in log.splitlines():
        if not line.startswith("leds "):
            continue
        vals = re.findall(r"(\d+),(\d+),(\d+)", line)
        if len(vals) != 160:
            continue
        frames.append([[tuple(int(x) for x in vals[r * 20 + c])
                        for c in range(20)] for r in range(8)])
    return frames


def led_colour(v, off=(34, 34, 40)):
    r, g, b = v
    if r == g == b == 0:
        return off
    m = max(r, g, b)
    k = min(255 / m, 4.0)          # raw LED values run 0..64
    return (min(255, int(r * k)), min(255, int(g * k)), min(255, int(b * k)))


CELL, GAP = 26, 3


def draw_grid(frame, track_label=True):
    """The 8x20 pad grid.  The four right-hand columns sit slightly apart."""
    w = 20 * CELL + 14
    h = 8 * CELL
    im = Image.new("RGB", (w, h), (24, 24, 28))
    d = ImageDraw.Draw(im)
    for r in range(8):
        for c in range(20):
            x = c * CELL + (14 if c >= 16 else 0)
            y = r * CELL
            d.rectangle([x, y, x + CELL - GAP, y + CELL - GAP],
                        fill=led_colour(frame[r][c]))
    return im


def compose(screen_png: Path, frame, out: Path, scale=2, with_grid=True):
    scr = Image.open(screen_png).convert("RGB")
    scr = scr.resize((scr.width * scale, scr.height * scale), Image.NEAREST)
    if not with_grid:
        scr.save(out)
        return
    grid = draw_grid(frame)
    gs = 1
    grid = grid.resize((grid.width * gs // 1, grid.height * gs // 1),
                       Image.NEAREST)
    W = scr.width + 24 + grid.width
    H = max(scr.height, grid.height)
    im = Image.new("RGB", (W, H), (20, 20, 24))
    im.paste(scr, (0, 0))
    im.paste(grid, (scr.width + 24, (H - grid.height) // 2))
    im.save(out)


# ------------------------------------------------------------------ runner --
def run(script: Script, sim: Path, workdir: Path, timeout=240):
    workdir.mkdir(parents=True, exist_ok=True)
    out = workdir / "out"
    if out.exists():
        shutil.rmtree(out)
    out.mkdir()
    sd = workdir / "sd.img"
    tpl = BLANK_TEMPLATE if script.card == "blank" else SD_TEMPLATE
    if tpl and Path(tpl).exists():
        shutil.copyfile(tpl, sd)
    (workdir / "h.txt").write_text(script.text())
    (workdir / "w.txt").write_text("wait 600000\n")
    env = dict(os.environ, MOTH_HARNESS=str(workdir / "h.txt"),
               MOTH_HARNESS_OUT=str(out))
    p = subprocess.run([str(sim), "--headless", "--script",
                        str(workdir / "w.txt"), "--sd",
                        str(workdir / "sd.img")],
                       cwd=str(workdir), env=env, timeout=timeout,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True)
    log = (out / "log.txt").read_text() if (out / "log.txt").exists() else ""
    errs = [l for l in log.splitlines() if l.startswith("error")]
    if p.returncode != 0 or errs:
        print("  sim rc=%s %s" % (p.returncode, errs[:3]), file=sys.stderr)
    return out, log


def render(script, name_to_png: dict, sim, workdir, outdir, scale=2,
           with_grid=True):
    out, log = run(script, sim, workdir)
    frames = parse_leds(log)
    for i, name in enumerate(script.shots):
        png = out / (name + ".png")
        if not png.exists():
            print("  missing", name, file=sys.stderr)
            continue
        fr = frames[i] if i < len(frames) else [[(0, 0, 0)] * 20] * 8
        compose(png, fr, outdir / (name + ".png"), scale, with_grid)
    return log


# --------------------------------------------------------------- scenarios --
GEN_NAMES = ["STEP", "ANTS", "ARP", "CALL", "CANON", "CONDUCTOR", "ECA",
             "EUCLID", "LIFE", "LIQUID", "LOGISTIC", "LSYS", "MARKOV",
             "MATHSEQ", "PATTERN", "PHYSICS", "SHIFT", "STEP-GEN"]
SCENARIOS = {}


def scenario(fn):
    SCENARIOS[fn.__name__.replace("sc_", "")] = fn
    return fn


def choose_engine(s, track, steps):
    """Select a track, open SOUND, and pick an engine from the carousel
    (`steps` detents from the current engine)."""
    s.track(track)
    s.page("SOUND")
    s.shift("PREV")
    s.enc(steps)
    s.push(600)


@scenario
def sc_overview():
    s = Script()
    s.shot("home")
    s.track(5)
    s.shot("track_select")
    return s


@scenario
def sc_step():
    s = Script()
    s.page("STEP")
    s.shot("step_carousel")
    s.push()
    s.shot("step_board")
    for (r, c) in [(1, 1), (1, 5), (1, 9), (1, 13), (2, 3), (2, 7), (3, 11)]:
        s.grid(r, c)
    s.shot("step_steps")
    s.hold(2, 7, 700)
    s.release(2, 7, 500)
    s.shot("step_lock")
    s.knob(1, 3)
    s.shot("step_lock_note")
    s.knob(2, -20)
    s.shot("step_lock_vel")
    s.shift("PREV", 500)
    s.shot("step_home")
    s.push()
    s.knob(10, 16)
    s.knob(10, 16)
    s.shot("step_len32")
    s.next(1)
    s.grid(1, 2)
    s.shot("step_page2")
    s.prev(1)
    s.tap("PLAY", 1200)
    s.shot("step_playing")
    s.tap("PLAY", 500)
    s.tap("PAT", 500)
    s.shot("step_randomize")
    s.shift("PAT", 500)
    s.shot("step_mutate")
    s.tap("FILL", 500)
    s.shot("step_undo")
    s.tap("VIEW", 600)
    s.shot("step_cleared")
    return s


@scenario
def sc_gen():
    s = Script()
    s.page("STEP")
    s.push()
    for i in range(1, 18):
        s.shift("PREV")
        s.enc(1)
        if i in (1, 7, 12):
            s.shot("gen_carousel_%02d" % i, 150)
        s.push(500)
        s.shot("gen_%02d_%s" % (i, GEN_NAMES[i].lower()), 150)
        if i == 7:
            s.grid(1, 1)
            s.grid(3, 5)
            s.shot("gen_lock_pads")
            s.tap("PAT", 500)
            s.shot("gen_randomize")
            s.shift("PAT", 500)
            s.shot("gen_mutate")
    return s


@scenario
def sc_sound():
    s = Script()
    s.page("SOUND")
    s.shot("sound_wt_core")
    s.hold(5, 3, 400)
    s.shot("sound_audition")
    s.release(5, 3, 200)
    s.next(1)
    s.shot("sound_wt_env")
    s.knob(5, 3)
    s.shot("sound_wt_env_target")
    s.shift("PREV")
    s.shot("sound_engine_carousel")
    s.enc(1)
    s.shot("sound_engine_carousel_fm")
    s.push(600)
    s.shot("sound_engine_choose")
    # FM on T2, drums on T3, sample on T4 (T1 stays wavetable)
    choose_engine(s, 2, 1)
    s.next(1)
    s.shot("sound_fm_core")
    s.next(1)
    s.shot("sound_fm_env")
    choose_engine(s, 3, 2)
    s.next(1)
    s.hold(7, 2, 300)
    s.shot("sound_drums_pads")
    s.release(7, 2, 200)
    s.shot("sound_drums_core")
    s.next(1)
    s.shot("sound_drums_dyn")
    choose_engine(s, 4, 3)
    s.next(1)
    s.shot("sound_sample_rack")
    s.push(600)
    s.shot("sound_sample_browser")
    s.enc(2)
    s.shot("sound_sample_browser2")
    s.push(900)
    s.push(900)
    s.shot("sound_sample_loaded")
    s.next(1)
    s.shot("sound_sample_play")
    s.next(1)
    s.shot("sound_sample_env")
    return s


@scenario
def sc_filter_mod():
    s = Script()
    s.page("FILTER")
    s.shot("filter")
    s.page("MOD")
    s.shot("mod_matrix")
    for (r, c) in [(1, 1), (2, 5), (3, 7), (4, 8)]:
        s.grid(r, c)
    s.shot("mod_pins")
    s.grid(2, 5)
    s.next(1)
    s.shot("mod_knobs_env")
    s.prev(1)
    s.grid(1, 1)
    s.next(1)
    s.shot("mod_knobs_lfo")
    s.prev(1)
    s.grid(3, 7)
    s.next(1)
    s.shot("mod_knobs_step")
    s.prev(1)
    s.grid(4, 8)
    s.next(1)
    s.shot("mod_knobs_rand")
    s.tap("VIEW", 500)
    s.shot("mod_cleared_pin")
    return s


@scenario
def sc_autom():
    s = Script()
    s.page("AUTOM")
    s.shot("autom_empty")
    for (r, c) in [(8, 1), (6, 3), (4, 5), (2, 7), (2, 9), (4, 11), (6, 13), (8, 15)]:
        s.grid(r, c)
    s.shot("autom_points")
    s.tap("B", 300)
    s.shot("autom_hl_dest")
    s.enc(2)
    s.shot("autom_dest_changed")
    s.tap("B", 300)
    s.enc(1)
    s.shot("autom_res")
    s.tap("B", 300)
    s.shot("autom_bypass")
    s.tap("B", 300)
    s.enc(1)
    s.shot("autom_length")
    s.next(1)
    s.shot("autom_page2")
    s.prev(1)
    s.tap("A", 300); s.tap("A", 300); s.tap("A", 300); s.tap("A", 300)
    s.tap("COPY", 500)
    s.shot("autom_copied")
    s.tap("VIEW", 500)
    s.shot("autom_cleared")
    return s


@scenario
def sc_mix():
    s = Script()
    s.page("MIX")
    s.shot("mix")
    s.grid(1, 2)
    s.grid(2, 3)
    s.grid(8, 4)
    s.shot("mix_mute_solo")
    s.knob(1, 6)
    s.shot("mix_vol")
    s.knob(2, 8)
    s.shot("mix_pan")
    s.knob(3, 12)
    s.shot("mix_send_a")
    s.knob(4, 12)
    s.shot("mix_send_b")
    s.lines += ["shift 1", "wait 150"]
    s.grid(1, 6, 300)
    s.lines += ["shift 0", "wait 300"]
    s.shot("mix_staged")
    return s


@scenario
def sc_session_song():
    s = Script()
    s.page("SESSION")
    s.shot("session_clips")
    s.grid(1, 2)
    s.grid(1, 3)
    s.shot("session_clips_pads")
    s.next(1)
    s.shot("session_patterns")
    s.track(2)
    s.page("SESSION")
    s.shot("session_t2")
    s.page("SONG")
    s.shot("song_arrange")
    s.grid(1, 1)
    s.grid(1, 2)
    s.shot("song_slots")
    s.next(1)
    s.shot("song_knobs")
    s.tap("PLAY", 1500)
    s.shot("song_playing")
    s.tap("PLAY", 400)
    return s


@scenario
def sc_fx():
    s = Script()
    s.mode("FX")
    s.shot("fx_carousel1")
    s.push()
    s.shot("fx_insert_slot")
    s.enc(3)
    s.shot("fx_insert_pick")
    s.push(600)
    s.shot("fx_insert_loaded")
    s.next(1)
    s.shot("fx_insert_board")
    s.shift("PREV", 500)
    s.shot("fx_back")
    s.shift("PREV", 500)
    s.enc(1)
    s.push(600)
    s.shot("fx_ducker")
    s.shift("PREV", 500)
    s.enc(1)
    s.push(600)
    s.shot("fx_reverb")
    s.shift("PREV", 500)
    s.enc(1)
    s.push(600)
    s.shot("fx_delay")
    return s


@scenario
def sc_rec():
    s = Script()
    s.page("STEP")
    s.push()
    s.mode("REC")
    s.shot("rec_armed")
    s.tap("PLAY", 1200)
    s.shot("rec_recording")
    s.tap("PLAY", 500)
    s.mode("RECSET")
    s.shot("rec_settings")
    return s


@scenario
def sc_piano():
    """STEP's PIANO view (Shift + VIEW), linking two notes, and the same
    steps back in the lane grid."""
    s = Script()
    s.page("STEP")
    s.push()
    s.shift("VIEW", 600)
    s.shot("step_piano_empty")
    s.grid(4, 1)
    s.shot("step_piano_add", wait=50)
    for (r, c) in [(6, 1), (2, 1), (3, 5), (5, 5), (1, 5),
                   (4, 9), (3, 13)]:
        s.grid(r, c)
    s.shot("step_piano")
    # Link C4 (step 1) to the note on step 5: hold both for ~0.7 s.
    s.lines += ["press 4 1", "wait 80", "press 3 5", "wait 700",
                "release 3 5", "wait 40", "release 4 1", "wait 150"]
    s.shot("step_linked", wait=50)
    s.shift("A", 300)
    s.shot("step_piano_scroll", wait=50)
    s.shift("B", 300)
    s.shift("VIEW", 600)
    s.shot("step_piano_lanes")
    return s


@scenario
def sc_settings():
    s = Script()
    for nm in ("MIDI", "SYNC", "RECSET", "DISPLAY", "SYSTEM"):
        s.mode(nm)
        s.shot("set_" + nm.lower())
    return s


@scenario
def sc_projects():
    s = Script(card="blank")
    s.page("STEP")
    s.push()
    for (r, c) in [(1, 1), (1, 5), (1, 9), (1, 13)]:
        s.grid(r, c)
    s.tap("SAVE", 800)
    s.shot("save_toast")
    s.shift("SAVE", 700)
    s.shot("proj_open")
    s.enc(-1)                             # DELETE -> SAVE AS
    s.shot("proj_saveas")
    s.push(800)
    s.shot("proj_name_entry")
    s.grid(2, 12)
    for (r, c) in [(3, 3), (2, 3), (4, 8), (2, 9)]:      # D E M O
        s.grid(r, c)
    s.shot("proj_name_typed")
    s.push(900)
    s.shift("SAVE", 600)                 # close the overlay
    s.page("MIX")
    s.grid(8, 3)                          # a change that marks the project unsaved
    s.shift("SAVE", 700)
    s.shot("proj_open2")
    for _ in range(5):
        s.enc(-1)
    s.push(700)
    s.shot("proj_new_q")
    s.tap("PREV", 500)
    s.shot("proj_new_no")
    return s


@scenario
def sc_misc():
    s = Script()
    s.page("STEP")
    s.push()
    s.mode("MIDI")
    s.track(3)
    s.knob(1, 2)
    s.knob(2, 4)
    s.shot("midi_out")
    return s


# ------------------------------------------------------------ panel map -----
def panel_map(out: Path):
    """A schematic of the controls with their Moth names (not to scale)."""
    W, H = 1470, 520
    im = Image.new("RGB", (W, H), (24, 24, 28))
    d = ImageDraw.Draw(im)
    f = _font(13)
    fb = _font(15)
    fs = _font(12)
    ink = (235, 235, 235)
    dim = (150, 150, 160)
    key = (58, 58, 66)
    # screen, A / B and the footer keys
    d.rectangle([30, 40, 350, 280], outline=ink, width=2)
    d.text((100, 150), "SCREEN 320 x 240", fill=dim, font=f)
    for nm, y in (("A", 80), ("B", 170)):
        d.rectangle([6, y, 22, y + 50], fill=key)
        d.text((9, y + 16), nm, fill=ink, font=fb)
    for i, nm in enumerate(("PREV", "PLAY / STOP", "NEXT")):
        x = 30 + i * 108
        d.rectangle([x, 292, x + 102, 322], fill=key)
        d.text((x + 8, 300), nm, fill=ink, font=f)
    # grid columns 1-16
    gx, gy, c = 390, 40, 28
    d.text((gx, gy - 22), "PADS: 8 rows x 20 columns", fill=dim, font=f)
    for r in range(8):
        for col in range(16):
            x = gx + col * c
            y = gy + r * c
            d.rectangle([x, y, x + c - 4, y + c - 4], fill=(52, 52, 60))
    d.text((gx, gy + 8 * c + 4), "columns 1-16: the grid", fill=dim, font=f)
    # right-hand columns 17-20, large enough to carry their names
    names18 = ["REC", "MIDI", "SYNC", "REC SET", "DISPLAY", "SYSTEM", "FX", ""]
    names19 = ["STEP", "SOUND", "FILTER", "MOD", "AUTOM", "MIX", "SESSION", "SONG"]
    rx = gx + 16 * c + 18
    cw = 70
    heads = ("17", "18", "19", "20")
    subs = ("tracks", "tracks", "modes", "pages")
    for k in range(4):
        d.text((rx + k * (cw + 4) + 4, gy - 36), "col " + heads[k], fill=dim, font=fs)
        d.text((rx + k * (cw + 4) + 4, gy - 22), subs[k], fill=dim, font=fs)
    for r in range(8):
        y = gy + r * c
        cells = ["T%d" % (r + 1), "T%d" % (r + 9), names18[r], names19[r]]
        for k in range(4):
            x = rx + k * (cw + 4)
            fill = (44, 62, 84) if k < 2 else (60, 60, 72)
            if k == 2 and not cells[k]:
                fill = (36, 36, 42)
            d.rectangle([x, y, x + cw, y + c - 4], fill=fill)
            d.text((x + 6, y + 6), cells[k], fill=ink, font=fs)
    # knobs
    kx, ky = 400, 320
    d.text((kx, ky - 6), "KNOBS K1-K15: three rows of five, the same layout as the screen board",
           fill=dim, font=f)
    for k in range(15):
        cx = kx + 24 + (k % 5) * 58
        cy = ky + 44 + (k // 5) * 56
        d.ellipse([cx - 21, cy - 21, cx + 21, cy + 21], fill=key)
        d.text((cx - 11, cy - 7), "K%d" % (k + 1), fill=ink, font=f)
    # encoder
    ex, ey = 780, 420
    d.ellipse([ex - 40, ey - 40, ex + 40, ey + 40], fill=(68, 68, 78))
    d.ellipse([ex - 28, ey - 28, ex + 28, ey + 28], fill=(40, 40, 46))
    d.text((ex - 25, ey - 7), "ENCODER", fill=ink, font=fs)
    d.text((ex - 38, ey + 48), "turn / push", fill=dim, font=f)
    # right buttons
    bx = 1180
    labels = [("FILL", "UNDO", "REDO"), ("PATTERNS", "RANDOMIZE", "MUTATE"),
              ("SAVE", "SAVE", "PROJECTS"), ("COPY", "COPY", "PASTE"),
              ("VIEW", "CLEAR", ""), ("SHIFT", "hold + press", "")]
    d.text((bx, 16), "SIX BUTTONS (printed label)", fill=dim, font=f)
    for i, (pr, plain, sh) in enumerate(labels):
        y = 40 + i * 78
        d.rectangle([bx, y, bx + 250, y + 64], fill=key)
        d.text((bx + 10, y + 8), pr, fill=ink, font=fb)
        d.text((bx + 10, y + 30), "press: " + plain, fill=dim, font=fs)
        if sh:
            d.text((bx + 10, y + 46), "Shift + press: " + sh, fill=dim, font=fs)
    d.text((30, 480), "Schematic. Positions are not to scale.", fill=dim, font=f)
    im.save(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim", default=str(DEFAULT_SIM))
    ap.add_argument("--out", default=str(ROOT / "docs/manual/img"))
    ap.add_argument("--work", default=None)
    ap.add_argument("--scale", type=int, default=2)
    ap.add_argument("--no-grid", action="store_true")
    ap.add_argument("names", nargs="*")
    a = ap.parse_args()
    outdir = Path(a.out)
    outdir.mkdir(parents=True, exist_ok=True)
    work = Path(a.work or tempfile.mkdtemp(prefix="manual_shots_"))
    work.mkdir(parents=True, exist_ok=True)
    global SD_TEMPLATE, BLANK_TEMPLATE
    SD_TEMPLATE = work / "card.img"
    BLANK_TEMPLATE = work / "blank.img"
    subprocess.run([sys.executable, str(ROOT / "sdk/tests/fat32/mkimage.py"),
                    str(BLANK_TEMPLATE)], check=True, stdout=subprocess.DEVNULL)
    subprocess.run([sys.executable, str(ROOT / "tools/mk_rack_sd.py"),
                    str(SD_TEMPLATE)], check=True, stdout=subprocess.DEVNULL)
    names = a.names or list(SCENARIOS)
    for n in names:
        print("scenario", n)
        render(SCENARIOS[n](), None, Path(a.sim), work / n, outdir,
               a.scale, not a.no_grid)
    if not a.names:
        panel_map(outdir / "panel_map.png")


if __name__ == "__main__":
    main()
