#!/usr/bin/env python3
"""Offline Cortex-M4F (MK66 @ 180 MHz) cycle-accurate static profiler.

Disassembles an ARM ELF binary with arm-none-eabi-objdump and models
Cortex-M4F + MK66 memory-region timing:
  - Standard ALU/mov/shift: 1 cycle
  - ldr/str/vldr/vstr: 2 cycles (1 cycle when pipelined after load/store)
  - ldm/stm/push/pop: 1 + N registers
  - sdiv/udiv: 7 cycles; bl/blx: 4 cycles; branches: 2 cycles
  - FPU single-cycle ops (vadd/vsub/vmul/vcvt/vneg/vabs/vcmp/vmov): 1 cycle
    +1 cycle RAW dependency stall when consuming the previous FP result
  - FPU MAC (vmla/vmls/vfma/vfms): 3 cycles
  - vdiv/vsqrt: 14 cycles
  - Flash wait-state multiplier (default 1.35x) for FLASH VMAs; 1.0x for
    SRAM_L (0x1FFF0800..0x1FFF7FF0) and SRAM_L_HI (0x1FFF8040..0x1FFFFFF0).

Budget references (MK66 @ 180 MHz, 44.1 kHz audio):
  - 4,080 cycles/sample (100% of audio sample budget)
  - 180,000 cycles/ms

Usage:
  tools/m4prof.py <elf> [--top N] [--section all|sram|flash] [--sort cycles|stalls|vdiv] [--json]
  tools/m4prof.py <elf> --func <name>
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys

# $CROSS is the toolchain prefix (as in config.mk); default: PATH.
DEFAULT_OBJDUMP = os.environ.get("CROSS", "arm-none-eabi-") + "objdump"
CYCLES_PER_SAMPLE = 4080.0
CYCLES_PER_MS = 180000.0

FUNC_HDR = re.compile(r"^([0-9a-fA-F]+)\s+<([^>]+)>:\s*$")
INSN_RE = re.compile(
    r"^\s*([0-9a-fA-F]+):\s+([0-9a-fA-F ]+?)\s{2,}([a-zA-Z0-9_.]+)(?:\s+(.*))?$"
)
FP_REG = re.compile(r"\b([sd]\d+)\b")
BL_TARGET = re.compile(r"\b([0-9a-fA-F]+)\s+<([^>]+)>")

FP_SINGLE = re.compile(
    r"^(vadd|vsub|vmul|vneg|vabs|vcvt|vcvtb|vcvtt|vcmp|vcmpe|vmov|vsel)"
)
FP_MAC = re.compile(r"^(vmla|vmls|vnmla|vnmls|vfma|vfms|vfnma|vfnms)")
FP_DIVSQRT = re.compile(r"^(vdiv|vsqrt)")
LD_ST_SINGLE = re.compile(r"^(ldr|str|vldr|vstr)(b|h|sb|sh|d)?(\.w|\.n)?$")
LDM_STM = re.compile(r"^(ldm|stm|vldm|vstm|push|pop|vpush|vpop)")
BRANCH_LINK = re.compile(r"^(bl|blx)(\.w|\.n)?$")
BRANCH = re.compile(r"^b([a-z]{0,2})(\.w|\.n)?$")
INT_DIV = re.compile(r"^(sdiv|udiv)$")


def find_objdump(override: str | None) -> str:
    if override:
        return override
    found = shutil.which(DEFAULT_OBJDUMP)
    if found:
        return found
    raise SystemExit("%s not found: put the ARM toolchain on PATH or set CROSS" % DEFAULT_OBJDUMP)


def region_of(addr: int) -> str:
    if 0x1FFF0800 <= addr <= 0x1FFF7FF0:
        return "SRAM_L"
    if 0x1FFF8040 <= addr <= 0x1FFFFFF0:
        return "SRAM_L_HI"
    if 0x20000000 <= addr <= 0x20030000:
        return "SRAM_U"
    if 0x00000000 <= addr <= 0x001FFFFF:
        return "FLASH"
    return "OTHER"


def strip_cond(mn: str) -> str:
    base = mn.lower().split(".")[0]
    return base


def fp_written(mn: str, ops: str) -> set[str]:
    base = strip_cond(mn)
    if base.startswith(("vstr", "vstm", "vpush", "vcmp", "vmrs")):
        return set()
    if base.startswith(("vldm", "vpop")):
        return set(FP_REG.findall(ops))
    if not (FP_SINGLE.match(base) or FP_MAC.match(base) or FP_DIVSQRT.match(base) or base.startswith("vldr")):
        return set()
    regs = FP_REG.findall(ops)
    if not regs:
        return set()
    if base.startswith("vmov") and "," in ops:
        dst = ops.split(",")[0].strip()
        return {dst} if FP_REG.fullmatch(dst) else set()
    return {regs[0]}


def fp_read(mn: str, ops: str) -> set[str]:
    base = strip_cond(mn)
    regs = FP_REG.findall(ops)
    if not regs:
        return set()
    if base.startswith(("vstr", "vstm", "vpush", "vcmp")):
        return set(regs)
    if base.startswith("vmov"):
        parts = [p.strip() for p in ops.split(",")]
        return {p for p in parts[1:] if FP_REG.fullmatch(p)}
    if base.startswith(("vldr", "vldm", "vpop")):
        return set()
    if FP_MAC.match(base):
        return set(regs)  # MAC reads accumulator too
    return set(regs[1:])


def count_reglist(ops: str) -> int:
    m = re.search(r"\{([^}]+)\}", ops)
    if not m:
        return 1
    body = m.group(1)
    if "-" in body and "," not in body:
        # e.g. s0-s7 or d8-d11
        parts = [p.strip() for p in body.split("-")]
        m0 = re.match(r"([sd])(\d+)", parts[0])
        m1 = re.match(r"([sd])(\d+)", parts[1])
        if m0 and m1:
            n = int(m1.group(2)) - int(m0.group(2)) + 1
            return n * (2 if m0.group(1) == "d" else 1)
    return len([x for x in body.split(",") if x.strip()])


def disassemble(elf: str, objdump: str) -> list[str]:
    proc = subprocess.run(
        [objdump, "-d", elf],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=True,
    )
    return proc.stdout.splitlines()


def analyze_functions(lines: list[str], flash_mult: float) -> list[dict]:
    funcs: list[dict] = []
    cur: dict | None = None
    prev_fp_dst: set[str] = set()
    prev_was_mem = False

    for line in lines:
        mh = FUNC_HDR.match(line)
        if mh:
            addr = int(mh.group(1), 16)
            name = mh.group(2)
            reg = region_of(addr)
            cur = {
                "name": name,
                "addr": addr,
                "region": reg,
                "insns": 0,
                "raw_cycles": 0,
                "cycles": 0.0,
                "fp_insns": 0,
                "fp_stalls": 0,
                "vdiv_vsqrt": 0,
                "cross_calls": [],
                "lines": [],
            }
            funcs.append(cur)
            prev_fp_dst = set()
            prev_was_mem = False
            continue

        if cur is None:
            continue

        mi = INSN_RE.match(line)
        if not mi:
            continue

        insn_addr = int(mi.group(1), 16)
        mn = mi.group(3).lower()
        ops = (mi.group(4) or "").split(";")[0].split("@")[0].strip()
        base = strip_cond(mn)

        if base in (".word", ".short", ".byte", "nop"):
            if base == "nop":
                cur["insns"] += 1
                cur["raw_cycles"] += 1
                cur["lines"].append((insn_addr, mn, ops, 1, ""))
            prev_fp_dst = set()
            prev_was_mem = False
            continue

        cur["insns"] += 1
        note = ""
        is_mem = False

        # Base instruction cost
        if FP_DIVSQRT.match(base):
            cyc = 14
            cur["vdiv_vsqrt"] += 1
            cur["fp_insns"] += 1
            note = "vdiv/vsqrt"
        elif FP_MAC.match(base):
            cyc = 3
            cur["fp_insns"] += 1
        elif FP_SINGLE.match(base):
            cyc = 1
            cur["fp_insns"] += 1
        elif LDM_STM.match(base):
            nregs = count_reglist(ops)
            cyc = 1 + nregs
            is_mem = True
            if base.startswith("v"):
                cur["fp_insns"] += 1
        elif LD_ST_SINGLE.match(base):
            cyc = 1 if prev_was_mem else 2
            is_mem = True
            if base.startswith("v"):
                cur["fp_insns"] += 1
        elif INT_DIV.match(base):
            cyc = 7
        elif BRANCH_LINK.match(base):
            cyc = 4
            bm = BL_TARGET.search(ops)
            if bm:
                tgt_addr = int(bm.group(1), 16)
                tgt_name = bm.group(2)
                tgt_reg = region_of(tgt_addr)
                if cur["region"] in ("SRAM_L", "SRAM_L_HI") and tgt_reg == "FLASH":
                    cur["cross_calls"].append(tgt_name)
                    note = f"FLASH call->{tgt_name}"
        elif BRANCH.match(base) or base in ("cbz", "cbnz", "tbb", "tbh"):
            cyc = 2
        else:
            cyc = 1

        # RAW FP dependency stall
        reads = fp_read(mn, ops)
        if reads & prev_fp_dst:
            cyc += 1
            cur["fp_stalls"] += 1
            note = (note + ", " if note else "") + "FP RAW stall (+1)"

        prev_fp_dst = fp_written(mn, ops)
        prev_was_mem = is_mem
        cur["raw_cycles"] += cyc
        cur["lines"].append((insn_addr, mn, ops, cyc, note))

    for f in funcs:
        mult = flash_mult if f["region"] == "FLASH" else 1.0
        f["cycles"] = round(f["raw_cycles"] * mult, 1)

    return funcs


def print_table(funcs: list[dict], top: int, sort_key: str) -> None:
    key_map = {
        "cycles": lambda f: f["cycles"],
        "stalls": lambda f: f["fp_stalls"],
        "vdiv": lambda f: f["vdiv_vsqrt"],
    }
    ordered = sorted(funcs, key=key_map[sort_key], reverse=True)[:top]
    print(
        f"{'Region':<9} {'Cycles':>8} {'%Samp':>6} {'Insns':>6} {'FP':>5} "
        f"{'Stall':>5} {'VDiv':>4} {'XCall':>5}  Function"
    )
    print("-" * 82)
    for f in ordered:
        pct = 100.0 * f["cycles"] / CYCLES_PER_SAMPLE
        xc = len(f["cross_calls"])
        print(
            f"{f['region']:<9} {f['cycles']:>8.1f} {pct:>5.1f}% {f['insns']:>6d} "
            f"{f['fp_insns']:>5d} {f['fp_stalls']:>5d} {f['vdiv_vsqrt']:>4d} "
            f"{xc:>5d}  {f['name']}"
        )


def print_func_detail(funcs: list[dict], target: str) -> None:
    matches = [f for f in funcs if f["name"] == target]
    if not matches:
        matches = [f for f in funcs if target in f["name"]]
    if not matches:
        raise SystemExit(f"Function '{target}' not found in ELF")
    for f in matches:
        pct = 100.0 * f["cycles"] / CYCLES_PER_SAMPLE
        ms = f["cycles"] / CYCLES_PER_MS
        print(
            f"=== {f['name']} @ 0x{f['addr']:08x} [{f['region']}] ===\n"
            f"Cycles: {f['cycles']:.1f} ({pct:.1f}% of 4080-cyc sample, {ms:.4f} ms) | "
            f"Insns: {f['insns']} | FP: {f['fp_insns']} | Stalls: {f['fp_stalls']} | "
            f"VDiv/VSqrt: {f['vdiv_vsqrt']}"
        )
        if f["cross_calls"]:
            print(f"Cross-region FLASH calls: {', '.join(sorted(set(f['cross_calls'])))}")
        print("-" * 82)
        for addr, mn, ops, cyc, note in f["lines"]:
            note_str = f"  ; {note}" if note else ""
            print(f"  {addr:08x}:  [{cyc:2d}c]  {mn:<10} {ops}{note_str}")
        print()


def main() -> int:
    ap = argparse.ArgumentParser(description="Offline Cortex-M4F cycle-accurate static profiler")
    ap.add_argument("elf", help="Path to ARM ELF binary")
    ap.add_argument("--objdump", default=None, help="Path to arm-none-eabi-objdump")
    ap.add_argument("--top", type=int, default=25, help="Number of top functions to show")
    ap.add_argument("--section", choices=["all", "sram", "flash"], default="all")
    ap.add_argument("--sort", choices=["cycles", "stalls", "vdiv"], default="cycles")
    ap.add_argument("--flash-mult", type=float, default=1.35, help="Cycle multiplier for FLASH functions")
    ap.add_argument("--func", default=None, help="Show line-by-line cycle breakdown for function")
    ap.add_argument("--json", action="store_true", help="Emit JSON summary")
    args = ap.parse_args()

    objdump = find_objdump(args.objdump)
    lines = disassemble(args.elf, objdump)
    funcs = analyze_functions(lines, args.flash_mult)

    if args.section == "sram":
        funcs = [f for f in funcs if f["region"] in ("SRAM_L", "SRAM_L_HI", "SRAM_U")]
    elif args.section == "flash":
        funcs = [f for f in funcs if f["region"] == "FLASH"]

    if args.func:
        print_func_detail(funcs, args.func)
        return 0

    if args.json:
        out = [
            {k: v for k, v in f.items() if k != "lines"}
            for f in sorted(funcs, key=lambda x: x["cycles"], reverse=True)[: args.top]
        ]
        print(json.dumps(out, indent=2))
        return 0

    print_table(funcs, args.top, args.sort)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
