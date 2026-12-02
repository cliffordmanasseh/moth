#!/usr/bin/env python3
"""Fail the build when two objects disagree about a struct layout.

Every app translation unit stamps the size and offsets of the structs that
cross a function or file boundary into .abi_stamp (apps/composer/core/abi_stamp.h:
ui_mode.h and gen_board_page.h).  The SDK object rules (sdk/libplay/app.mk,
sdk/sim/sim.mk) compile without -MMD and never include a .d file, so an
incremental build after a header changed a layout used to link objects with
two different versions of the same struct.  The host then aborted in the
first UI frame with "stack smashing detected" and the board - which has no
stack protector - corrupted its stack and hung after the boot splash.

    tools/check_abi.py <elf> [<elf> ...]

Prints one line per stamp group; exits 1 when a group carries two different
words (a stale object) or when the section is missing.
"""
from __future__ import annotations

import os
import collections
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

# $CROSS is the ARM toolchain prefix (as in config.mk); default: PATH.
CROSS = os.environ.get("CROSS", "arm-none-eabi-")
STAMP = "composer_abi_"


def tool(name: str, arm: bool) -> str:
    """The ARM binutils read the ARM image; the host ones read the simulator."""
    if arm:
        return CROSS + name
    return name


def is_arm(elf: Path) -> bool:
    head = elf.read_bytes()[:20]
    if len(head) < 20 or head[:4] != b"\x7fELF":
        return False
    machine = int.from_bytes(head[18:20], "little")
    return machine == 0x28


def symbols(elf: Path) -> list[tuple[int, str]]:
    out = subprocess.check_output([tool("nm", is_arm(elf)), str(elf)],
                                  text=True, errors="replace")
    syms = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) != 3 or not parts[2].startswith(STAMP):
            continue
        try:
            syms.append((int(parts[0], 16), parts[2]))
        except ValueError:
            continue
    return syms


def section_info(elf: Path) -> tuple[int, int]:
    """.abi_stamp (virtual address, size) from the section header, or (0, 0)."""
    out = subprocess.check_output([tool("readelf", is_arm(elf)), "-S", "-W",
                                   str(elf)], text=True, errors="replace")
    for line in out.splitlines():
        parts = line.split()
        if ".abi_stamp" not in parts:
            continue
        i = parts.index(".abi_stamp")
        # name, type, address, offset, size, ...
        if len(parts) < i + 5:
            continue
        return int(parts[i + 2], 16), int(parts[i + 4], 16)
    return 0, 0


def section_bytes(elf: Path) -> bytes:
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "stamp.bin"
        try:
            subprocess.check_output(
                [tool("objcopy", is_arm(elf)), "-O", "binary",
                 "--only-section=.abi_stamp", str(elf), str(out)],
                stderr=subprocess.STDOUT)
        except subprocess.CalledProcessError:
            return b""
        return out.read_bytes() if out.exists() else b""


def check(elf: Path, expect: int = 0) -> bool:
    syms = symbols(elf)
    if not syms:
        print(f"{elf}: FAIL: no {STAMP}* symbols (unstamped or stale build)")
        return False
    data = section_bytes(elf)
    if not data:
        print(f"{elf}: FAIL: no .abi_stamp section")
        return False
    vma, size = section_info(elf)
    if not size or size != len(data) or len(data) % 4:
        print(f"{elf}: FAIL: .abi_stamp header missing or size mismatch")
        return False
    groups: dict[str, set[int]] = collections.defaultdict(set)
    counts: dict[str, int] = collections.defaultdict(int)
    for addr, name in syms:
        off = addr - vma
        if off < 0 or off + 4 > len(data):
            print(f"{elf}: FAIL: {name} at 0x{addr:x} outside .abi_stamp")
            return False
        (word,) = struct.unpack_from("<I", data, off)
        groups[name].add(word)
        counts[name] += 1
    ok = True
    if expect:
        have = counts.get("composer_abi_tu", 0)
        if have != expect:
            print(f"{elf}: FAIL: {have} of {expect} app objects carry a "
                  "composer_abi_tu stamp: the link contains an object built "
                  "before the ABI stamps (or before this tree; run make clean)")
            ok = False
    for name in sorted(groups):
        words = groups[name]
        if len(words) == 1:
            print(f"{elf}: {name}: 0x{next(iter(words)):08x} "
                  f"({counts[name]} objects agree)")
        else:
            vals = ", ".join(f"0x{w:08x}" for w in sorted(words))
            print(f"{elf}: FAIL: {name}: {counts[name]} objects carry "
                  f"{len(words)} layouts ({vals}); a stale object was built "
                  "against a different header")
            ok = False
    return ok


def main(argv: list[str]) -> int:
    if len(argv) < 2:
        print(__doc__)
        return 2
    expect = 0
    args = []
    it = iter(argv[1:])
    for arg in it:
        if arg == "--expect":
            expect = int(next(it, "0") or 0)
        else:
            args.append(arg)
    ok = True
    for arg in args:
        elf = Path(arg)
        if not elf.exists():
            print(f"{elf}: FAIL: not found")
            ok = False
            continue
        ok = check(elf, expect) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
