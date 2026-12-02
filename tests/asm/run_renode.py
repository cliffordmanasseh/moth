#!/usr/bin/env python3
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
RENODE = os.environ.get("RENODE", "renode")
ELF = os.path.join(ROOT, "build", "asm", "test_asm_arm.elf")
HOST_BIN = os.path.join(ROOT, "build", "asm", "test_asm_host")
UART_LOG = os.path.join(ROOT, "build", "asm", "uart_arm.txt")
RESC = os.path.join(ROOT, "build", "asm", "test.resc")


def parse_output(text):
    cases = {}
    cur = None
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("CASE "):
            parts = line.split()
            name = parts[1]
            cyc = int(parts[3]) if len(parts) >= 4 else 0
            cur = {"cyc": cyc, "samples": []}
            cases[name] = cur
        elif cur is not None and line.startswith("L "):
            parts = line.split()
            idx = int(parts[1])
            l_hex = int(parts[2], 16)
            r_hex = int(parts[4], 16) if len(parts) >= 5 and parts[3] == "R" else None
            cur["samples"].append((idx, l_hex, r_hex))
    return cases


def parse_perf(text):
    cases = {}
    for line in text.splitlines():
        line = line.strip()
        if not line.startswith("PERF "):
            continue
        parts = line.split()
        if len(parts) < 5:
            continue
        name, unit, value, samples = parts[1], parts[2], int(parts[3]), int(parts[4])
        cases.setdefault(name, {})[unit] = (value, samples)
    return cases


def main():
    if os.path.exists(UART_LOG):
        os.remove(UART_LOG)

    resc_content = f"""mach create "m4f_test"
machine LoadPlatformDescription @platforms/cpus/stm32f4.repl
sysbus LoadELF @{ELF}
sysbus.usart1 CreateFileBackend @{UART_LOG} true
emulation RunFor "3.0"
quit
"""
    with open(RESC, "w") as f:
        f.write(resc_content)

    proc = subprocess.run(
        [RENODE, "--disable-xwt", "--plain", "--port", "-2", RESC],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        timeout=60,
    )
    if proc.returncode != 0:
        print(proc.stdout)
        sys.exit(f"Renode exited with {proc.returncode}")

    if not os.path.exists(UART_LOG):
        print(proc.stdout)
        sys.exit("Renode produced no UART log")

    with open(UART_LOG, "r", errors="replace") as f:
        arm_text = f.read()

    if "ASM_TEST_DONE" not in arm_text:
        print("Renode UART output incomplete:\n", arm_text)
        print("Renode stdout:\n", proc.stdout)
        sys.exit(1)

    host_proc = subprocess.run(
        [HOST_BIN],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        check=True,
    )

    arm_cases = parse_output(arm_text)
    host_cases = parse_output(host_proc.stdout)
    arm_perf = parse_perf(arm_text)
    host_perf = parse_perf(host_proc.stdout)

    print(f"{'Case':<24} {'Samples':>7} {'Mismatches':>10} {'Max ULP':>8} {'ARM Cyc':>9} {'Cyc/Smp':>8} {'Status':>8}")
    print("-" * 80)

    all_ok = True
    for name, hcase in host_cases.items():
        if name not in arm_cases:
            print(f"{name:<24} MISSING IN ARM")
            all_ok = False
            continue
        acase = arm_cases[name]
        hs = hcase["samples"]
        as_ = acase["samples"]
        if len(hs) != len(as_):
            print(f"{name:<24} LENGTH MISMATCH {len(as_)} vs {len(hs)}")
            all_ok = False
            continue

        mismatches = 0
        max_ulp = 0
        for (hi, hl, hr), (ai, al, ar) in zip(hs, as_):
            if hl != al:
                mismatches += 1
                ulp = abs(hl - al)
                if ulp > max_ulp:
                    max_ulp = ulp
            if hr is not None and ar is not None and hr != ar:
                mismatches += 1
                ulp = abs(hr - ar)
                if ulp > max_ulp:
                    max_ulp = ulp

        status = "PASS" if mismatches == 0 else "FAIL"
        if mismatches > 0:
            all_ok = False
        cyc = acase["cyc"]
        cps = cyc / len(hs) if len(hs) else 0.0
        print(f"{name:<24} {len(hs):>7} {mismatches:>10} {max_ulp:>8} {cyc:>9} {cps:>8.2f} {status:>8}")

    names = sorted(set(arm_perf) | set(host_perf))
    if names:
        print()
        print(f"{'Perf case':<18} {'ARM cyc/smp':>12} {'Host ns/smp':>12}")
        print("-" * 46)
        for name in names:
            ac = arm_perf.get(name, {}).get("CYC", (0, 0))[0]
            an = arm_perf.get(name, {}).get("CYC", (0, 0))[1]
            hn = host_perf.get(name, {}).get("NS", (0, 0))[0]
            hnn = host_perf.get(name, {}).get("NS", (0, 0))[1]
            acps = ac / an if an else 0.0
            hns = hn / hnn if hnn else 0.0
            print(f"{name:<18} {acps:>12.2f} {hns:>12.2f}")

    if not all_ok:
        sys.exit(1)


if __name__ == "__main__":
    main()
