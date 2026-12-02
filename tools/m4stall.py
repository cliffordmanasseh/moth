#!/usr/bin/env python3
"""Static Cortex-M4F stall counter for disassembled functions.

Cortex-M4F FP dependency and load cycle model:
  - an FP result used by the very next instruction costs +1 cycle
    (dependent vadd 2.01 cycles, independent 1.03);
  - vmov core->S followed by a dependent FP op: +~0.7;
  - loads cost 2 cycles, unaligned word loads 3.

This tool walks objdump output for the named functions and reports, for each
function: instructions, FP instructions, back-to-back FP dependencies
("stalls"), and the instructions involved.  It is a schedule check, not a
simulator: branches split nothing, so read the inner loop lines.

usage: m4stall.py <objdump -d output> <function> [<function> ...]
"""
import re
import sys

FP_PRODUCER = re.compile(r"^(vadd|vsub|vmul|vmla|vmls|vnmul|vneg|vabs|vcvt|vcvtb|vcvtt|"
                         r"vldr|vldmia|vmov|vdiv|vsqrt|vfma|vfms)")
REG = re.compile(r"\b([sd]\d+)\b")


def fp_regs_written(mn, ops):
    """FP registers an instruction writes."""
    if mn.startswith("vstr") or mn.startswith("vstm") or mn.startswith("vpush") \
            or mn.startswith("vcmp") or mn.startswith("vmrs"):
        return set()
    if mn.startswith("vldm") or mn.startswith("vpop"):
        return set(REG.findall(ops))
    if not FP_PRODUCER.match(mn):
        return set()
    regs = REG.findall(ops)
    if not regs:
        return set()
    if mn.startswith("vmov") and "," in ops:
        dst = ops.split(",")[0].strip()
        return {dst} if REG.fullmatch(dst) else set()
    return {regs[0]}


def fp_regs_read(mn, ops):
    regs = REG.findall(ops)
    if not regs:
        return set()
    if mn.startswith("vstr") or mn.startswith("vstm") or mn.startswith("vpush") \
            or mn.startswith("vcmp"):
        return set(regs)
    if mn.startswith("vmov"):
        parts = [p.strip() for p in ops.split(",")]
        return {p for p in parts[1:] if REG.fullmatch(p)}
    if mn.startswith("vldr") or mn.startswith("vldm") or mn.startswith("vpop"):
        return set()
    return set(regs[1:])


def parse(path, names):
    funcs, cur = {}, None
    for line in open(path):
        m = re.match(r"^[0-9a-f]+ <([^>]+)>:", line)
        if m:
            cur = m.group(1) if m.group(1) in names else None
            if cur:
                funcs[cur] = []
            continue
        if cur is None:
            continue
        m = re.match(r"^\s*([0-9a-f]+):\s+(\S+)\s*(.*)$", line)
        if m:
            funcs[cur].append((m.group(1), m.group(2), m.group(3).split(";")[0].split("@")[0]))
    return funcs


def analyse(insns):
    stalls = []
    fp = 0
    for i, (addr, mn, ops) in enumerate(insns):
        if mn.startswith("v"):
            fp += 1
        if i == 0:
            continue
        _, pmn, pops = insns[i - 1]
        w = fp_regs_written(pmn, pops)
        if mn.startswith("vmrs") and pmn.startswith("vcmp"):
            stalls.append((addr, pmn + " " + pops, mn + " " + ops))
        elif w and (w & fp_regs_read(mn, ops)):
            stalls.append((addr, pmn + " " + pops.strip(), mn + " " + ops.strip()))
    return fp, stalls


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    funcs = parse(sys.argv[1], set(sys.argv[2:]))
    for name in sys.argv[2:]:
        insns = funcs.get(name)
        if not insns:
            print("%-32s not found" % name)
            continue
        fp, stalls = analyse(insns)
        print("%-32s %5d insns  %4d FP  %4d back-to-back FP stalls"
              % (name, len(insns), fp, len(stalls)))
        if "-v" in sys.argv[0:1] or len(sys.argv) == 3:
            for addr, a, b in stalls:
                print("    %s  %-34s -> %s" % (addr, a, b))


if __name__ == "__main__":
    main()
