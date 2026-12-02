#!/usr/bin/env python3
"""Per-sample cost of the hot loops in .ramfunc.

    tools/loopstat.py bench.elf arm-none-eabi-objdump

A loop is a backward branch.  Overlapping back-edges (the FM 4-op loop has
them) are merged into one loop before counting, so an instruction is never
counted twice.  The limits are ARM instructions in the loop body, one
iteration per sample.
"""
import re
import subprocess
import sys

FUNC = re.compile(r"^([0-9a-f]+) <([^>]+)>:$")
INS = re.compile(r"^\s*([0-9a-f]+):\s+(?:[0-9a-f]{4}\s?){1,2}\s+(\S+)\s*(.*)$")
BR = re.compile(r"^b(?:eq|ne|cs|cc|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?"
                r"(?:\.n|\.w)?$|^cbz$|^cbnz$")

# The limits are instruction-count budgets per render call, calibrated on
# the board measurements with a small margin.  The cycles, not these
# counts, decide the voice budget.  (Historical numbers: sub 69,
# eco 38, wave 34 ARM instructions; the wavetable engine's leaves sit near
# the old subtractive ones, and unison-5 at roughly three times a plain
# pair read.  FM is always four operators now: one leaf per algorithm.)
LIMITS = {
    "wt": 90,
    "wt_uni5": 220,
    "fm4": 60,
    "drm2_kick": 20,
    "drm2_tom": 18,
    "drm2_rim": 15,
    "drm2_cowbell": 20,
    "drm2_clap": 25,
    "drm2_snare": 30,
    "drm2_fm_perc": 30,
    "drm2_hat": 35,
    "drm2_cymbal": 45,
    "smp_cubic": 45,
    "smp_linear": 25,
    "smp_sinc": 22,
    "comb_lagrange": 30,
    "comb_linear": 18,
    "comb_allpass": 36,
}


def label(name):
    if name.startswith("drm2_"):
        for m in ("kick", "tom", "rim", "cowbell", "clap", "snare", "fm_perc", "hat", "cymbal"):
            if m in name:
                return "drm2_" + m
    if name == "comb_lagrange_render":
        return "comb_lagrange"
    if name == "comb_linear_render":
        return "comb_linear"
    if name == "comb_allpass_render":
        return "comb_allpass"
    if name.startswith("wt_"):
        return "wt"
    if name.startswith("fm4_"):
        return "fm4"
    if name.startswith("sample_") or name.startswith("smp_"):
        if "sinc" in name and "svf" not in name:
            return "smp_sinc"
        if "linear" in name and "svf" not in name:
            return "smp_linear"
        if "cubic" in name and "svf" not in name:
            return "smp_cubic"
        return None
    return None


def parse(text):
    funcs, cur = {}, None
    for line in text.splitlines():
        m = FUNC.match(line.strip())
        if m:
            cur = m.group(2)
            funcs[cur] = []
            continue
        m = INS.match(line)
        if m and cur:
            funcs[cur].append((int(m.group(1), 16), m.group(2), m.group(3)))
    return funcs


def loops(ins):
    addrs = [a for a, _, _ in ins]
    ranges = []
    for a, op, arg in ins:
        if not BR.match(op):
            continue
        t = re.search(r"\b([0-9a-f]{4,8})\b", arg)
        if not t:
            continue
        ta = int(t.group(1), 16)
        if addrs and addrs[0] <= ta < a:
            ranges.append((ta, a))
    # Merge overlapping or touching ranges (non-nested back-edges).
    ranges.sort()
    merged = []
    for lo, hi in ranges:
        if merged and lo <= merged[-1][1]:
            merged[-1] = (merged[-1][0], max(merged[-1][1], hi))
        else:
            merged.append((lo, hi))
    out = []
    for lo, hi in merged:
        body = [(a, op, arg) for a, op, arg in ins if lo <= a <= hi]
        out.append((lo, hi, body))
    return out


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    elf, objdump = argv
    try:
        text = subprocess.check_output([objdump, "-d", "-j", ".ramfunc", elf],
                                       text=True)
    except subprocess.CalledProcessError as exc:
        print("FAIL: objdump: %s" % exc)
        return 2

    rows, bad = [], []
    for name, ins in parse(text).items():
        if not name.endswith("_render") or name.startswith("engine_render"):
            continue
        for lo, hi, body in loops(ins):
            n = len(body)
            lds = sum(1 for _, op, _ in body
                      if re.match(r"^(ldr|vldr|ldrd|vldm)", op))
            haz = sum(1 for _, op, _ in body
                      if re.match(r"^(vdiv|vsqrt|bl|blx)$", op))
            lab = label(name)
            limit = LIMITS.get(lab)
            rows.append((name, lo, hi, n, lds, haz, lab, limit))
            if limit is not None and n > limit:
                bad.append("%s %08x-%08x: %d > %d (%s)" %
                           (name, lo, hi, n, limit, lab))
            if haz:
                bad.append("%s: %d hazards" % (name, haz))

    print("| loop | range | ARM insn | loads | hazards | limit |")
    print("|---|---|---:|---:|---:|---:|")
    for name, lo, hi, n, lds, haz, lab, limit in rows:
        print("| %s | %08x-%08x | %d | %d | %d | %s |" %
              (name, lo, hi, n, lds, haz,
               "-" if limit is None else limit))

    if bad:
        print("\nFAIL:")
        for item in bad:
            print("  " + item)
        return 1
    print("\nloopstat: all loop limits met")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
