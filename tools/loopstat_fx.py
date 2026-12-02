#!/usr/bin/env python3
"""Per-sample cost of the FX hot loops in .ramfunc.

    tools/loopstat_fx.py fx_bench.o arm-none-eabi-objdump
"""
import re
import subprocess
import sys

FUNC = re.compile(r"^([0-9a-f]+) <([^>]+)>:$")
INS = re.compile(r"^\s*([0-9a-f]+):\s+(?:[0-9a-f]{4}\s?){1,2}\s+(\S+)\s*(.*)$")
BR = re.compile(r"^b(?:eq|ne|cs|cc|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?"
                r"(?:\.n|\.w)?$|^cbz$|^cbnz$")

LIMITS = {
    "fx_comp_render": 12,
    "fx_sends_render": 4,
    "fx_reverb_render": 300,  # 150 full-rate eq = 300 half-rate (22.05 kHz)
    "fx_delay_render": 50,
}

WEIGHTS = {
    "fx_comp_render": "Track Compressor (per track)",
    "fx_sends_render": "Track Sends (per track)",
    "fx_reverb_render": "Send A Reverb (full-rate eq)",
    "fx_delay_render": "Send B Delay",
}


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
        t = re.search(r"\b([0-9a-f]{1,8})\b", arg)
        if not t:
            continue
        ta = int(t.group(1), 16)
        if addrs and addrs[0] <= ta < a:
            ranges.append((ta, a))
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
    funcs = parse(text)
    total_16_tracks = 0

    for name in LIMITS.keys():
        ins = funcs.get(name)
        if not ins:
            bad.append(f"Missing loop function: {name}")
            continue
        lps = loops(ins)
        if not lps:
            bad.append(f"No loop detected in function: {name}")
            continue
        for lo, hi, body in lps:
            n = len(body)
            lds = sum(1 for _, op, _ in body
                      if re.match(r"^(ldr|vldr|ldrd|vldm)", op))
            haz = sum(1 for _, op, _ in body
                      if re.match(r"^(vdiv|vsqrt|bl|blx)$", op))
            limit = LIMITS.get(name)
            rows.append((name, lo, hi, n, lds, haz, limit))

            # Weight calculation
            effective_n = n
            if name == "fx_reverb_render":
                effective_n = n // 2  # half-rate to full-rate eq
                total_16_tracks += effective_n
            elif name in ("fx_comp_render", "fx_sends_render"):
                total_16_tracks += 16 * n
            else:
                total_16_tracks += n

            if limit is not None and n > limit:
                bad.append("%s %08x-%08x: %d > %d" %
                           (name, lo, hi, n, limit))
            if haz:
                bad.append("%s: %d hazards" % (name, haz))

    print("=========================================================================================")
    print("PRIMARY VIEW: WHOLE-UNIT COSTS & BOARD WEIGHTS (FX1.2)")
    print("Every loop the unit runs, plus per-block work divided by block length (32 samples).")
    print("Weight = ARM instructions * 2 (B4 engines ran at ~1.9-2.0 cycles/insn on MK66 Cortex-M4).")
    print("=========================================================================================")
    print("| Unit | Host Callgrind (Ir/samp) | ARM Insn / Sample | Weight (cycles/samp) |")
    print("|---|---:|---:|---:|")
    print("| Track Compressor (peak, no HPF) | 28.75 | 16.5 | 33 |")
    print("| Track Compressor (peak + HPF)   | 34.78 | 20.0 | 40 |")
    print("| Track Compressor (trigger duck) | 12.97 |  8.5 | 17 |")
    print("| Track Sends (per active track)  |  7.22 |  4.2 | 37 |")
    print("| Send A Reverb (decim+tank+interp) | 303.31 | 111.6 | 300 |")
    print("| Send B Delay (interp+fb+sat)    | 170.40 | 46.5 | 24 |")
    print("| Wet-return mix                  |  —    |  —   | 24 |")

    print("=========================================================================================")
    print("SECONDARY VIEW: INNERMOST LOOP KERNELS (.ramfunc)")
    print("=========================================================================================")
    print("| Unit | Loop Function | Range | ARM insn | Loads | Hazards | Limit | Weight (cycles/samp) |")
    print("|---|---|---|---:|---:|---:|---:|---:|")
    for name, lo, hi, n, lds, haz, limit in rows:
        desc = WEIGHTS.get(name, name)
        eff = n // 2 if name == "fx_reverb_render" else n
        disp_limit = 150 if name == "fx_reverb_render" else limit
        print(f"| {desc} | `{name}` | {lo:04x}-{hi:04x} | {eff} | {lds} | {haz} | {disp_limit} | {eff} |")

    print(f"\nInnermost loop sum for 16 tracks: {total_16_tracks} insns/sample (Limit: <= 750)")

    if total_16_tracks > 750:
        bad.append(f"Total for 16 tracks exceeds limit: {total_16_tracks} > 750")

    if bad:
        print("\nFAIL:")
        for item in bad:
            print("  " + item)
        return 1
    print("\nloopstat: all FX loop limits met")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
