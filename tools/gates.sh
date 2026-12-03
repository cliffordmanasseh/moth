#!/bin/bash
# Board release gates in one command: build the PLAY image, snapshot it, and
# check it statically.
#
#   tools/gates.sh [TAG]        # TAG names the snapshot/output dir, default "gate"
#
# Prints flash use and SRAM headroom against their floors, the build-ABI
# check, the header-dependency check and the libm/printf symbol audit.  Exits
# non-zero if any gate fails.  About 10 s.  Never flashes.
#
# Budgets: FLASH_FLOOR is the free flash below which the next feature has no
# room; SRAM_FLOOR keeps the .bss to stack-top gap above the deepest main
# stack measured on the hardware twin (6,424 B).  The 2026-11-30 DSP pass
# spends ~6.3 KB of flash to cut per-voice cost; the owner approved a 22,000 B
# floor, still 22.4 KB free in the release image.  The 2026-12-01 session
# graphic views (PR #20) spend ~4.9 KB; the owner lowered the floor to
# 19,000 B, leaving ~21.0 KB free with that PR merged (20,992 B measured).
# The 2026-12-02 sample wave/grain pages (PR #31) left 16,336 B free; the
# owner lowered the floor: 15,500 B (15,944 B free with #32 and #33); then
# 15,000 B for the generator auto-clip (15,112 B free, 2026-12-02); then
# the owner lowered it to 10,000 B (2026-12-02), then to 6,000 B for LANE
# PITCH and the STEP piano roll (2026-12-03; 6,768 B free with LANE PITCH).
set -u
R=$(cd "$(dirname "$0")/.." && pwd)
TAG=${1:-gate}
OUT=${GATES_OUT:-$R/build/gates}/$TAG
NM=${NM:-nm}   # the host nm reads the ARM ELF symbol table fine
# The ARM prefix from config.mk (or PATH) for the tools below.
export CROSS=${CROSS:-$(make -s -C "$R/apps/composer" print-cross)}
FLASH_FLOOR=${FLASH_FLOOR:-6000}
SRAM_FLOOR=${SRAM_FLOOR:-15512}
mkdir -p "$OUT"

make -C "$R/apps/composer" PLAY=1 IMAGE_NAME=GATE image > "$OUT/build.log" 2>&1 || {
    grep -E "error|ASSERT" "$OUT/build.log" | cut -c1-240; echo "gates: BUILD FAILED"; exit 1; }
cp "$R/apps/composer/build/composer.elf" "$R/apps/composer/build/composer.bin" "$OUT/"
ELF=$OUT/composer.elf; BIN=$OUT/composer.bin

EBSS=$($NM "$ELF" | awk '$3=="_ebss"{print $1}')
STOP=$($NM "$ELF" | awk '$3=="_stack_top"{print $1}')
APP=$(grep -o 'app=0x[0-9a-f]*' "$OUT/build.log" | tail -1 | cut -d= -f2)
FREE=$(( 0xb1000 - APP ))
HEADROOM=$(( 0x$STOP - 0x$EBSS ))
echo "flash: app=$APP of 0xb1000 ($(( APP * 1000 / 0xb1000 )) permille, $FREE B free)"
echo "sram:  headroom $HEADROOM B (_ebss=0x$EBSS)"

rc=0
if [ "$FREE" -lt "$FLASH_FLOOR" ]; then
    echo "flash: FAILED ($FREE B free, floor $FLASH_FLOOR B)"; rc=1
else
    echo "flash: ok ($FREE B free, floor $FLASH_FLOOR B)"
fi
if [ "$HEADROOM" -lt "$SRAM_FLOOR" ]; then
    echo "sram:  FAILED ($HEADROOM B headroom, floor $SRAM_FLOOR B)"; rc=1
else
    echo "sram:  ok ($HEADROOM B headroom, floor $SRAM_FLOOR B)"
fi

# Build ABI: every object must agree on the layout of the structs that cross
# a file boundary (apps/composer/core/abi_stamp.h).  A stale object from an
# incremental build after a header change can smuggle two layouts into one
# image, which hangs at boot.
EXPECT=$(make -s -C "$R/apps/composer" print-app-src 2>/dev/null)
if python3 "$R/tools/check_abi.py" --expect "${EXPECT:-0}" "$ELF" > "$OUT/abi.log" 2>&1; then
    grep -h "objects agree" "$OUT/abi.log" | sed 's/^/abi:   /'
    echo "abi:   ok (every object agrees on the shared struct layouts)"
else
    cat "$OUT/abi.log"
    echo "abi:   FAILED (stale object: rebuild clean, or see $OUT/abi.log)"; rc=1
fi

# Header dependencies: editing a header must schedule the TUs that see it.
# -W pretends the header changed without touching the tree; -n only prints.
if make -C "$R/apps/composer" -n -W ../../apps/composer/frame/ui_mode.h \
        PLAY=1 IMAGE_NAME=GATE image 2>/dev/null | grep -q "apps/composer/core/app_screen\.c"; then
    echo "deps:  ok (a ui_mode.h edit rebuilds app_screen.o and friends)"
else
    echo "deps:  FAILED (a ui_mode.h edit does not rebuild app_screen.o)"; rc=1
fi

# libm audit: the image must not pull a libm archive member or newlib
# printf.  A local definition such as rt/fastmath.c's board-only powf is
# fine; only archive members and newlib printf entry points fail the gate.
MAP=$R/apps/composer/build/composer.map
SYMFAIL=0
if [ ! -f "$MAP" ]; then
    echo "symbols: FAILED (no linker map at $MAP)"; SYMFAIL=1
else
    if grep -q 'libm\.a(' "$MAP"; then
        echo "symbols: FAILED (libm.a member linked: $(grep -o 'libm\.a([^)]*)' "$MAP" | sort -u | head -3 | tr '\n' ' '))"
        SYMFAIL=1
    fi
    if grep -qE 'libc_nano\.a\(libc_a-[a-z_]*printf\.o\)' "$MAP"; then
        echo "symbols: FAILED (newlib printf linked)"
        SYMFAIL=1
    fi
fi
BADPRINTF=$($NM "$ELF" | awk '$2=="T"{print $3}' | grep -xE '(printf|_printf_r|snprintf|_snprintf_r|vsnprintf|_vsnprintf_r|sprintf|_sprintf_r|vprintf|puts|putchar)' | tr '\n' ' ')
if [ -n "$BADPRINTF" ]; then
    echo "symbols: FAILED (printf entry points: $BADPRINTF)"; SYMFAIL=1
fi
if [ $SYMFAIL -eq 0 ]; then
    echo "symbols: clean (no libm.a member, no newlib printf)"
else
    rc=1
fi

[ $rc -eq 0 ] && echo "gates: ALL PASS" || echo "gates: FAILED"
exit $rc
