#!/usr/bin/env python3
"""Automated memory, ramfunc, and Cortex-M4F cycle-budget gate."""
import json
import os
import re
import subprocess
import sys


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_ELF = os.path.join(ROOT, "apps", "composer", "build", "composer.elf")
# $CROSS is the ARM toolchain prefix (as in config.mk); default: PATH.
OBJDUMP = os.environ.get("CROSS", "arm-none-eabi-") + "objdump"

FLASH_WINDOW = 0xB1000
FLASH_FLOOR = 6000   # matches tools/gates.sh (lowered 2026-12-03)
SRAM_FLOOR = 15000
RENDER_CYCLE_CEIL = 3800.0


def run_cmd(cmd):
    return subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT)


def main() -> int:
    elf = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_ELF
    if not os.path.exists(elf):
        print(f"check_budget: ELF not found: {elf}", file=sys.stderr)
        return 1

    # 1. Ramfunc & hot vdiv/vsqrt gate
    rf = run_cmd(["python3", "tools/check_ramfunc.py", elf, OBJDUMP])
    if rf.returncode != 0:
        print(rf.stdout, rf.stderr, file=sys.stderr)
        return 1
    print(rf.stdout.strip())

    # 2. Flash & SRAM headroom gate from nm + composer.bin
    nm = run_cmd(["nm", elf])
    if nm.returncode != 0:
        print(nm.stderr, file=sys.stderr)
        return 1
    syms = {}
    for line in nm.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            syms[parts[2]] = int(parts[0], 16)
    if "_ebss" in syms and "_stack_top" in syms:
        headroom = syms["_stack_top"] - syms["_ebss"]
        print(f"sram: headroom={headroom} B (floor={SRAM_FLOOR} B)")
        if headroom < SRAM_FLOOR:
            print(f"check_budget: SRAM headroom {headroom} < {SRAM_FLOOR}", file=sys.stderr)
            return 1

    bin_path = os.path.splitext(elf)[0] + ".bin"
    if os.path.exists(bin_path):
        app_sz = os.path.getsize(bin_path)
        free_flash = FLASH_WINDOW - app_sz
        print(f"flash: used={app_sz} B free={free_flash} B (floor={FLASH_FLOOR} B)")
        if free_flash < FLASH_FLOOR:
            print(f"check_budget: flash free {free_flash} < {FLASH_FLOOR}", file=sys.stderr)
            return 1

    # 3. Static Cortex-M4F cycle budget via tools/m4prof.py --json
    prof = run_cmd(["python3", "tools/m4prof.py", elf, "--top", "40", "--json"])
    if prof.returncode != 0:
        print(prof.stderr, file=sys.stderr)
        return 1
    data = json.loads(prof.stdout)
    funcs = data.get("functions", data) if isinstance(data, dict) else data
    hot_bad = []
    for f in funcs:
        name = f.get("name", "")
        cyc = float(f.get("cycles", 0.0))
        if re.search(r"_render(_|$)", name) and cyc > RENDER_CYCLE_CEIL:
            hot_bad.append((name, cyc))
    if hot_bad:
        for name, cyc in hot_bad:
            print(f"check_budget: {name} static cycles {cyc:.1f} > {RENDER_CYCLE_CEIL}", file=sys.stderr)
        return 1

    print("check_budget: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
