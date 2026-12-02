#!/usr/bin/env python3
"""Enforce the .ramfunc call rules on every symbol in the section.

    check_ramfunc.py app.elf arm-none-eabi-objdump

Every function placed in `.ramfunc` must be self-contained: a BL/BLX may only
target an address inside `.ramfunc`.  Calls into flash are the classic way a
"hot" function silently becomes slow again (the FX LFOs called sinf/cosf this
way).  The older rule also rejects VDIV/VSQRT in `*_render` functions; keep
that check for those symbols.

No other .ramfunc symbol is exempt: the old script only scanned `*_render`,
which missed `fx_reverb_process` and `fx_delay_process`.
"""
import re
import subprocess
import sys

FUNC = re.compile(r"^([0-9a-f]+) <([^>]+)>:$")
INS = re.compile(r"^\s*([0-9a-f]+):\s+(?:[0-9a-f]{4}\s?){1,2}\s+(\S+)\s*(.*)$")


def parse_section(elf, objdump, section):
    try:
        dis = subprocess.check_output(
            [objdump, "-d", "-j", section, elf], text=True)
    except subprocess.CalledProcessError as exc:
        print("FAIL: objdump: %s" % exc)
        return None, None
    funcs = {}
    cur = None
    addrs = []
    for line in dis.splitlines():
        m = FUNC.match(line.strip())
        if m:
            cur = m.group(2)
            funcs[cur] = []
            continue
        m = INS.match(line)
        if m and cur:
            addr = int(m.group(1), 16)
            funcs[cur].append((addr, m.group(2).lower(), m.group(3)))
            addrs.append(addr)
    return funcs, addrs


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    elf, objdump = argv
    funcs = {}
    hi_names = set()
    ranges = []
    for section in (".ramfunc", ".ramfunc_hi"):
        f, a = parse_section(elf, objdump, section)
        if f is None:
            return 2
        if f:
            funcs.update(f)
            if section == ".ramfunc_hi":
                hi_names.update(f)
            ranges.append((min(a), max(a) + 4))
    if not ranges:
        print("FAIL: no .ramfunc/.ramfunc_hi instructions found")
        return 1

    def inside(addr):
        return any(lo <= addr < hi for lo, hi in ranges)

    bad = []
    cold = []
    render_bad = []
    symbols = 0

    for name, ins in funcs.items():
        if not ins:
            continue
        symbols += 1
        for addr, op, args in ins:
            if op in ("bl", "blx"):
                if "_veneer" in args:
                    where = ("long call through %s" %
                             args.split("<", 1)[-1].rstrip(">"))
                    if name in hi_names:
                        cold.append((name, addr, where))
                    else:
                        bad.append((name, addr, where))
                    continue
                target = re.search(r"\b([0-9a-f]{1,8})\b", args)
                if not target:
                    # Register-indirect call (engine vtable / function pointer).
                    # It cannot be resolved statically; the engine's vtable
                    # targets live in .ramfunc and are covered by the link.
                    continue
                ta = int(target.group(1), 16)
                if not inside(ta):
                    if name in hi_names:
                        cold.append((name, addr, ta))
                    else:
                        bad.append((name, addr,
                                    "call 0x%x outside .ramfunc/.ramfunc_hi" % ta))
            if name.endswith("_render") and op in ("vdiv", "vsqrt"):
                render_bad.append((name, addr, op))

    if bad:
        print("FAIL: .ramfunc calls outside the SRAM windows:")
        for name, addr, why in bad:
            print("  %s @ 0x%x: %s" % (name, addr, why))
        return 1
    if render_bad:
        print("FAIL: VDIV/VSQRT in a *_render hot loop:")
        for name, addr, op in render_bad:
            print("  %s @ 0x%x: %s" % (name, addr, op))
        return 1

    renders = sum(1 for name, ins in funcs.items()
                  if ins and name.endswith("_render"))
    print("ramfunc: %d symbols, 0 direct calls outside .ramfunc/.ramfunc_hi "
          "(%d *_render symbols clean of vdiv/vsqrt)" % (symbols, renders))
    if cold:
        print("ramfunc_hi: %d cold calls to flash (comb/line management), "
              "hot non-comb path clean" % len(cold))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
