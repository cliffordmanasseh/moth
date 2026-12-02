#!/usr/bin/env python3
"""Random-input fuzzer for the Moth PC simulator.

Generates seeded random panel scripts (pads, screen keys, right buttons,
encoder, knobs, held pads), runs the real firmware under ASan + UBSan in the
headless simulator, and reports crashes, sanitizer reports, hangs and
non-zero exits.  A failing seed is saved as a script and can be shrunk to a
minimal reproducer, which can then become a regression test.

  tools/fuzz_ui.py build                       # ASan simulator -> build/sim-asan
  tools/fuzz_ui.py run --seeds 1-40 -j 4       # fuzz; failures -> build/fuzz_ui/
  tools/fuzz_ui.py run --seeds 7 --events 800  # one seed, longer
  tools/fuzz_ui.py minimize build/fuzz_ui/seed7.sim
  tools/fuzz_ui.py gen --seed 7 > s.sim        # just print a script

The same script replays with:  <sim> --headless --script FILE --sd CARD
"""
import argparse
import concurrent.futures as cf
import os
import random
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ASAN_B = ROOT / "build" / "sim-asan"
OUT = ROOT / "build" / "fuzz_ui"
SIM = ASAN_B / "composer"
SAN = ("-fsanitize=address,undefined -fno-sanitize-recover=all "
       "-fstack-protector-all -fno-omit-frame-pointer")
BAD = re.compile(r"AddressSanitizer|runtime error:|stack smashing|SEGV|"
                 r"Assertion .* failed|LeakSanitizer|Aborted")


def build(args):
    ASAN_B.mkdir(parents=True, exist_ok=True)
    cmd = ["make", "-C", str(ROOT / "apps/composer"), "UI_FONT_COMPRESSED=1",
           "PLAY=1", "SIM_EVE=raster", "FONT_DIAG=0", f"SIM_B={ASAN_B}",
           f"SIM_CC=cc {SAN}", "sim"]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True)
    (ASAN_B / "build.log").write_text(r.stdout)
    if r.returncode:
        print("\n".join(r.stdout.splitlines()[-15:]))
        print("fuzz_ui: build failed (see %s)" % (ASAN_B / "build.log"))
        return 1
    print("fuzz_ui: built", SIM)
    return 0


def gen(seed, events, gap_ms):
    """One script: boot wait, then `events` weighted random panel actions.

    Screen keys are weighted up so the walk reaches every screen; held pads
    (press ... release) cover shift-style modifier combinations."""
    r = random.Random(seed)
    L = ["# fuzz_ui seed=%d events=%d" % (seed, events), "wait 2500"]
    held = []
    for _ in range(events):
        c = r.random()
        if c < 0.28:
            L.append("pad %d %d" % (r.randint(1, 8), r.randint(1, 20)))
        elif c < 0.42:
            L.append("key %d" % r.randint(1, 5))
        elif c < 0.60:
            L.append("button %d" % r.randint(1, 6))
        elif c < 0.68:
            L.append("push")
        elif c < 0.78:
            L.append("turn %d" % r.choice([-8, -3, -1, 1, 1, 2, 5, 12]))
        elif c < 0.90:
            k = r.randint(1, 15)
            v = r.choice([0, 1, 2047, 4094, 4095, r.randint(0, 4095)])
            L.append("knob %d %d" % (k, v))
        elif c < 0.95 and len(held) < 3:
            p = (r.randint(1, 8), r.randint(1, 20))
            held.append(p)
            L.append("press %d %d" % p)
        elif held:
            L.append("release %d %d" % held.pop(r.randrange(len(held))))
        L.append("wait %d" % gap_ms)
    for p in held:
        L.append("release %d %d" % p)
    L += ["wait 500", "quit"]
    return "\n".join(L) + "\n"


def blank_card():
    card = ASAN_B / "blank_card.img"
    if not card.exists():
        mk = ROOT / "sdk" / "tests" / "fat32" / "mkimage.py"
        subprocess.run([sys.executable, str(mk), str(card)], check=True,
                       stdout=subprocess.DEVNULL)
    return card


def run_script(script, tag, timeout):
    """Run one script on a fresh card.  Returns (signature or None, log)."""
    card = OUT / ("card_%s.img" % tag)
    shutil.copyfile(blank_card(), card)
    env = dict(os.environ,
               ASAN_OPTIONS="detect_leaks=0:abort_on_error=1:strict_string_checks=1",
               UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
    try:
        p = subprocess.run([str(SIM), "--headless", "--script", str(script),
                            "--sd", str(card), "--name", tag],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, timeout=timeout, env=env)
        out, rc = p.stdout, p.returncode
    except subprocess.TimeoutExpired as e:
        out = (e.stdout.decode() if isinstance(e.stdout, bytes)
               else (e.stdout or ""))
        rc = "hang"
    finally:
        card.unlink(missing_ok=True)
    frames = out.count("ui: frame ")
    m = BAD.search(out)
    if m:
        # signature = first sanitizer line + first app frame, to dedupe
        lines = out.splitlines()
        i = next(n for n, l in enumerate(lines) if BAD.search(l))
        fr = next((l.strip() for l in lines[i:i + 40]
                   if re.search(r"#\d+ .* in \w+ .*(apps|engine|model|seq|fx|ui|rt)/", l)),
                  "")
        return "sanitizer: %s | %s" % (lines[i].strip()[:90], fr[:110]), out
    if rc == "hang":
        return "hang (no exit in %ds, %d frames)" % (timeout, frames), out
    if rc != 0:
        return "exit %s" % rc, out
    if frames < 1:
        return "no UI frame drawn", out
    return None, out


def one_seed(a):
    seed, events, gap, timeout = a
    script = OUT / ("seed%d.sim" % seed)
    script.write_text(gen(seed, events, gap))
    t = time.time()
    sig, out = run_script(script, "s%d" % seed, timeout)
    if sig:
        (OUT / ("seed%d.log" % seed)).write_text(out)
    else:
        script.unlink()
    return seed, sig, time.time() - t


def parse_seeds(s):
    out = []
    for part in s.split(","):
        if "-" in part:
            a, b = part.split("-")
            out += range(int(a), int(b) + 1)
        else:
            out.append(int(part))
    return out


def run(args):
    if not SIM.exists():
        print("fuzz_ui: %s missing; run `tools/fuzz_ui.py build`" % SIM)
        return 2
    OUT.mkdir(parents=True, exist_ok=True)
    seeds = parse_seeds(args.seeds)
    work = [(s, args.events, args.gap, args.timeout) for s in seeds]
    fails = {}
    with cf.ThreadPoolExecutor(args.jobs) as ex:
        for seed, sig, dt in ex.map(one_seed, work):
            print("seed %-6d %-4s %5.0fs  %s" % (seed, "FAIL" if sig else "ok",
                                                 dt, sig or ""), flush=True)
            if sig:
                fails.setdefault(sig, []).append(seed)
    print("\n%d seeds, %d failing, %d distinct signatures" %
          (len(seeds), sum(map(len, fails.values())), len(fails)))
    for sig, ss in fails.items():
        print("  %s\n    seeds %s  (scripts in %s)" % (sig, ss, OUT))
    return 1 if fails else 0


def minimize(args):
    """Delta-debug a failing script down to the events that still fail with
    the same signature.  Lines are treated as units; 'wait' lines stay glued
    to the event before them."""
    OUT.mkdir(parents=True, exist_ok=True)
    src = Path(args.script).read_text().splitlines()
    head = [l for l in src[:2] if l.startswith("#") or l.startswith("wait 2500")]
    body = [l for l in src[len(head):] if l not in ("wait 500", "quit")]
    units, cur = [], []
    for l in body:
        cur.append(l)
        if l.startswith("wait"):
            units.append(cur)
            cur = []
    if cur:
        units.append(cur)
    tail = ["wait 500", "quit"]
    probe = OUT / "min_probe.sim"

    def text(us):
        return "\n".join(head + [l for u in us for l in u] + tail) + "\n"

    def sig_of(us):
        probe.write_text(text(us))
        return run_script(probe, "min", args.timeout)[0]

    want = sig_of(units)
    if not want:
        print("minimize: script does not fail")
        return 2
    print("minimize: %d units, target: %s" % (len(units), want))
    n = 2
    while len(units) >= 2:
        size = max(1, len(units) // n)
        chunks = [units[i:i + size] for i in range(0, len(units), size)]
        shrunk = False
        for i in range(len(chunks)):
            cand = [u for j, c in enumerate(chunks) if j != i for u in c]
            if cand and sig_of(cand) == want:
                units, n, shrunk = cand, max(n - 1, 2), True
                print("  -> %d units" % len(units), flush=True)
                break
        if not shrunk:
            if n >= len(units):
                break
            n = min(len(units), n * 2)
    out = Path(args.script).with_suffix(".min.sim")
    out.write_text(text(units))
    probe.unlink(missing_ok=True)
    print("minimize: %d units left -> %s" % (len(units), out))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawTextHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    sp.add_parser("build").set_defaults(fn=build)
    g = sp.add_parser("gen")
    g.add_argument("--seed", type=int, default=1)
    g.add_argument("--events", type=int, default=300)
    g.add_argument("--gap", type=int, default=20)
    g.set_defaults(fn=lambda a: print(gen(a.seed, a.events, a.gap), end="") or 0)
    r = sp.add_parser("run")
    r.add_argument("--seeds", default="1-8")
    r.add_argument("--events", type=int, default=300)
    r.add_argument("--gap", type=int, default=20, help="ms between events")
    r.add_argument("--timeout", type=int, default=240)
    r.add_argument("-j", "--jobs", type=int, default=2)
    r.set_defaults(fn=run)
    m = sp.add_parser("minimize")
    m.add_argument("script")
    m.add_argument("--timeout", type=int, default=240)
    m.set_defaults(fn=minimize)
    a = ap.parse_args()
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
