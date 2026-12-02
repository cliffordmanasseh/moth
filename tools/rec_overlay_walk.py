#!/usr/bin/env python3
"""Every screen pad must leave the REC ARMED overlay.

    tools/rec_overlay_walk.py [--keep-tmp] [--display :N]

For each of the 16 screen pads the simulator walks:

  1. open the pad's screen from the clean KEYS baseline  -> shot `ref`
  2. go back to KEYS, hold Shift (XTest under Xvfb, the
     walk.py mechanism) and tap PLAY                    -> REC ARMED overlay
                                                        -> shot `armed`
  3. press the same screen pad again                     -> shot `landing`

Check: the landing frame must be (pixel-wise) its screen, not the armed
overlay:

      diff(landing, ref) < 0.5 * diff(landing, armed)

On a build where the overlay traps navigation the landing frame IS the
armed overlay (diff(landing, armed) == 0), so every pad fails.
Output: build/reports/emu/rec_overlay/<pad>_{ref,armed,landing}.png and a
per-pad PASS/FAIL line; exit 1 if any pad fails.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from walk import SCREENS  # noqa: E402

try:
    from PIL import Image
except ImportError:
    Image = None

ROOT = Path(__file__).resolve().parent.parent
SIM = ROOT / "apps/composer/build/sim/composer"
OUT = ROOT / "build/reports/emu/rec_overlay"

KEYS_PAD = (0, 19)          # STEP, the back-to-baseline screen pad
REC_PAD = (0, 18)           # the only record control


def diff_frac(a: Path, b: Path) -> float:
    """Fraction of pixels that differ between two screenshots."""
    if Image is None:
        raise SystemExit("rec_overlay_walk: PIL (pillow) is required")
    ia = Image.open(a).convert("RGB")
    ib = Image.open(b).convert("RGB")
    if ia.size != ib.size:
        return 1.0
    pa, pb = ia.load(), ib.load()
    w, h = ia.size
    bad = 0
    for y in range(0, h, 2):          # every other row: 160x120 samples
        for x in range(0, w, 2):
            ra, ga, ba_ = pa[x, y]
            rb, gb, bb = pb[x, y]
            if abs(ra - rb) > 40 or abs(ga - gb) > 40 or abs(ba_ - bb) > 40:
                bad += 1
    return bad / ((w // 2) * (h // 2))


def script_for(row: int, col: int) -> list[str]:
    return [
        "wait 2600",
        # 1. reference: the pad's screen from the clean STEP baseline
        "pad %d %d" % (row, col),
        "wait 500",
        "shotnow ref",
        # back to STEP (clears any overlay the screen opened)
        "pad %d %d" % KEYS_PAD,
        "wait 400",
        # 2. arm live rec from the REC pad (18/R0)
        "pad %d %d" % REC_PAD,
        "wait 500",
        "shotnow armed",
        # 3. the same screen pad from the overlay
        "pad %d %d" % (row, col),
        "wait 500",
        "shotnow landing",
        "quit",
    ]


def run_pad(display: str, row: int, col: int, name: str, tmp: Path,
            out: Path) -> tuple[bool, float, float]:
    script = tmp / ("%s.txt" % name)
    script.write_text("\n".join(script_for(row, col)) + "\n")
    shots = out / name
    shots.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, DISPLAY=display)
    proc = subprocess.Popen(
        [str(SIM), "--script", str(script), "--shots", str(shots),
         "--name", name],
        cwd=str(tmp), env=env, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, bufsize=1)
    deadline = time.time() + 60
    try:
        for line in proc.stdout:
            if time.time() > deadline:
                proc.kill()
                break
        proc.wait(timeout=10)
    finally:
        if proc.poll() is None:
            proc.kill()

    ref = shots / "ref.png"
    armed = shots / "armed.png"
    landing = shots / "landing.png"
    for p in (ref, armed, landing):
        if not p.exists():
            print("FAIL %-8s missing %s (sim log above?)" % (name, p.name))
            return False, 1.0, 1.0
    d_ref = diff_frac(landing, ref)
    d_armed = diff_frac(landing, armed)
    ok = d_ref < 0.5 * d_armed
    print("%-4s %-8s landing~ref %.3f  landing~armed %.3f" %
          ("PASS" if ok else "FAIL", name, d_ref, d_armed))
    return ok, d_ref, d_armed


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep-tmp", action="store_true")
    ap.add_argument("--display", default=None)
    ap.add_argument("--pads", default="",
                    help="comma-separated subset, e.g. keys,step")
    args = ap.parse_args(argv[1:])

    if Image is None:
        print("rec_overlay_walk: PIL (pillow) is required", file=sys.stderr)
        return 2
    if not SIM.exists():
        print("rec_overlay_walk: build the simulator first:\n"
              "  make -C apps/composer UI_FONT_COMPRESSED=1 PLAY=1 "
              "SIM_EVE=bt8xxemu FONT_DIAG=0 sim", file=sys.stderr)
        return 2

    pads = SCREENS
    if args.pads:
        want = [s.strip() for s in args.pads.split(",") if s.strip()]
        pads = [s for s in SCREENS if s[0] in want]
        missing = [w for w in want if w not in {s[0] for s in pads}]
        if missing:
            print("rec_overlay_walk: unknown pad(s) %s" % ",".join(missing),
                  file=sys.stderr)
            return 2

    OUT.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="rec_overlay_"))
    display = args.display or (":%d" % (110 + os.getpid() % 50))
    xvfb = None
    if not args.display:
        xvfb = subprocess.Popen(
            ["Xvfb", display, "-screen", "0", "800x600x24"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(0.8)

    results = []
    try:
        for key, _title, row, col in pads:
            results.append((key, *run_pad(display, row, col, key, tmp, OUT)))
    finally:
        if xvfb is not None:
            xvfb.terminate()
        if not args.keep_tmp:
            shutil.rmtree(tmp, ignore_errors=True)

    # Sanity: every run must have armed the SAME overlay.  If Shift+PLAY
    # never landed, the "armed" frame is just the KEYS baseline and the
    # per-pad comparison above would pass vacuously.
    if results:
        base_key = results[0][0]
        base_armed = OUT / base_key / "armed.png"
        base_ref = OUT / base_key / "ref.png"
        if diff_frac(base_armed, base_ref) < 0.10:
            print("FAIL sanity: the armed frame is not the REC overlay "
                  "(Shift+PLAY never armed; check the Xvfb/XTest setup)")
            return 1
        for key, _ok, _d_ref, _d_armed in results:
            if diff_frac(OUT / key / "armed.png", base_armed) > 0.02:
                print("FAIL %-8s armed frame differs from the shared REC "
                      "overlay" % key)
                return 1

    failed = [r for r in results if not r[1]]
    print("\n%d/%d screen pads leave the REC ARMED overlay" %
          (len(results) - len(failed), len(results)))
    if failed:
        print("trapped or mismatched: %s" % ", ".join(f[0] for f in failed))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
