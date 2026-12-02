#!/bin/bash
# asan-boot.sh -- boot the real app in the PC simulator under ASan + UBSan.
#
# The board has no stack protector: a stack buffer overflow in the first UI
# frame silently corrupts the stack and hangs the device after the boot
# splash.  The same code on the
# host aborts with a sanitizer report, so this gate runs the boot path for a
# few seconds and fails on any report.
#
#   tools/asan-boot.sh [build-dir]
#
# Builds the sim into its own tree (so the normal build stays -O3 without
# sanitizer overhead), runs it headless for 3 s and checks the log.  Needs
# the same EVE backend as `make sim` (bt8xxemu here) and ALSA/X11 headers.
set -u
R=$(cd "$(dirname "$0")/.." && pwd)
B=${1:-$R/build/sim-asan}
EVE=${SIM_EVE:-bt8xxemu}
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all -fstack-protector-all -fno-omit-frame-pointer"

mkdir -p "$B"
printf 'wait 3000\nquit\n' > "$B/boot.sim"

make -C "$R/apps/composer" UI_FONT_COMPRESSED=1 PLAY=1 SIM_EVE="$EVE" \
     FONT_DIAG=0 SIM_B="$B" SIM_CC="cc $SAN" sim > "$B/build.log" 2>&1 || {
    grep -E "error|undefined reference" "$B/build.log" | head -5
    echo "asan-boot: BUILD FAILED (see $B/build.log)"; exit 1; }

ASAN_OPTIONS=detect_leaks=0:abort_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
    timeout 300 "$B/composer" --headless --script "$B/boot.sim" \
    > "$B/boot.log" 2>&1
rc=$?

if grep -qE "AddressSanitizer|LeakSanitizer|runtime error:|stack smashing detected|SEGV" "$B/boot.log"; then
    sed -n '/AddressSanitizer\|runtime error\|stack smashing\|SEGV/,$p' "$B/boot.log" | head -40
    echo "asan-boot: FAILED (sanitizer report, see $B/boot.log)"
    exit 1
fi
if [ "$rc" -ne 0 ]; then
    tail -20 "$B/boot.log"
    echo "asan-boot: FAILED (exit $rc, see $B/boot.log)"
    exit 1
fi
frames=$(grep -c "ui: frame " "$B/boot.log")
if [ "$frames" -lt 1 ]; then
    echo "asan-boot: FAILED (the UI never built a frame, see $B/boot.log)"
    exit 1
fi
echo "asan-boot: ok ($frames UI frames, no sanitizer report)"
exit 0
