#!/usr/bin/env python3
"""USB-MIDI SysEx Syslog & Hardware-in-the-Loop (HIL) soak tool for Moth.

Reads/writes the ALSA rawmidi device (`/dev/snd/midiC<card>D<dev>`) directly
with non-blocking I/O so live SysEx log (`0x01`) and 1 Hz telemetry (`0x02`)
frames print immediately without `amidi` stdout buffering.

Usage:
  tools/hil_usb.py monitor [--port hw:3,0,0]
  tools/hil_usb.py soak --seconds 60 [--port hw:3,0,0] [--max-cpu 95] [--stress]
"""
import argparse
import os
import re
import select
import subprocess
import sys
import time


TAG = bytes([0x7D, 0x4D, 0x54, 0x48])  # 0x7D 'M' 'T' 'H'


def detect_port() -> str:
    res = subprocess.run(["amidi", "-l"], capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"amidi -l failed: {res.stderr.strip()}")
    for line in res.stdout.splitlines():
        if "Play" in line or "Moth" in line or "MIDI" in line:
            parts = line.split()
            if len(parts) >= 2 and parts[1].startswith("hw:"):
                return parts[1]
    raise RuntimeError("No USB-MIDI port found; pass --port hw:X,Y,Z")


def port_to_dev(port: str) -> str:
    if port.startswith("/dev/"):
        return port
    m = re.match(r"^hw:(\d+),(\d+)(?:,\d+)?$", port)
    if not m:
        raise RuntimeError(f"Unsupported port format '{port}' (expected hw:C,D,S or /dev/snd/midi...)")
    return f"/dev/snd/midiC{m.group(1)}D{m.group(2)}"


def send_cmd(fd: int, cmd: str) -> None:
    pkt = b"\xF0" + TAG + b"\x10" + cmd.encode("ascii") + b"\xF7"
    os.write(fd, pkt)


def extract_sysex_frames(buf: bytearray):
    frames = []
    while True:
        start = buf.find(0xF0)
        if start < 0:
            buf.clear()
            break
        if start > 0:
            del buf[:start]
        end = buf.find(0xF7, 1)
        if end < 0:
            break
        pkt = bytes(buf[: end + 1])
        del buf[: end + 1]
        if len(pkt) >= 7 and pkt[1:5] == TAG:
            kind = pkt[5]
            text = pkt[6:-1].decode("ascii", errors="replace")
            frames.append((kind, text))
    return frames


def run_monitor(port: str) -> int:
    dev = port_to_dev(port)
    print(f"[hil_usb] monitoring {port} ({dev}) (Ctrl-C to stop)", flush=True)
    fd = os.open(dev, os.O_RDONLY | os.O_NONBLOCK)
    buf = bytearray()
    try:
        while True:
            r, _, _ = select.select([fd], [], [], 0.25)
            if not r:
                continue
            chunk = os.read(fd, 4096)
            if not chunk:
                continue
            buf.extend(chunk)
            for kind, text in extract_sysex_frames(buf):
                ts = time.strftime("%H:%M:%S")
                tag = "LOG" if kind == 0x01 else "STAT" if kind == 0x02 else f"0x{kind:02X}"
                print(f"[{ts}] [{tag}] {text}", flush=True)
    except KeyboardInterrupt:
        pass
    finally:
        os.close(fd)
    return 0


def run_soak(port: str, seconds: int, max_cpu: int, stress: bool = False) -> int:
    dev = port_to_dev(port)
    print(f"[hil_usb] soak on {port} ({dev}) for {seconds}s (max_cpu={max_cpu}% stress={stress})", flush=True)
    fd = os.open(dev, os.O_RDWR | os.O_NONBLOCK)
    buf = bytearray()
    start = time.monotonic()
    last_ping = 0.0
    last_stress = 0.0
    stress_step = 0
    pongs = 0
    stats_seen = 0
    peak_max = 0
    max_und = 0
    try:
        send_cmd(fd, "PING")
        send_cmd(fd, "STATS")
        if stress:
            send_cmd(fd, "PLAY")
        while time.monotonic() - start < seconds:
            now = time.monotonic()
            if now - last_ping >= 5.0:
                send_cmd(fd, "PING")
                last_ping = now
            if stress and now - last_stress >= 0.5:
                note = 48 + (stress_step % 24)
                cc_val = (stress_step * 17) & 0x7F
                os.write(fd, bytes([0x90, note, 0x64, 0xB0, 0x10, cc_val, 0x80, note, 0x00]))
                stress_step += 1
                last_stress = now
            r, _, _ = select.select([fd], [], [], 0.1)
            if not r:
                continue
            chunk = os.read(fd, 4096)
            if not chunk:
                continue
            buf.extend(chunk)
            for kind, text in extract_sysex_frames(buf):
                ts = time.strftime("%H:%M:%S")
                if kind == 0x01:
                    print(f"[{ts}] [LOG] {text}", flush=True)
                    if text == "PONG":
                        pongs += 1
                elif kind == 0x02:
                    stats_seen += 1
                    print(f"[{ts}] [STAT] {text}", flush=True)
                    m_max = re.search(r"max=(\d+)", text)
                    m_und = re.search(r"und=(\d+)", text)
                    if m_max:
                        val = int(m_max.group(1))
                        peak_max = max(peak_max, val)
                        if val > max_cpu:
                            print(f"[hil_usb] FAIL: max CPU {val}% > {max_cpu}%", file=sys.stderr)
                            return 1
                    if m_und:
                        und = int(m_und.group(1))
                        max_und = max(max_und, und)
                        if und > 0:
                            print(f"[hil_usb] FAIL: underruns/drops={und}", file=sys.stderr)
                            return 1
    finally:
        if stress:
            try:
                send_cmd(fd, "STOP")
            except Exception:
                pass
        os.close(fd)

    if pongs == 0 or stats_seen == 0:
        print(f"[hil_usb] FAIL: pongs={pongs} stats={stats_seen}", file=sys.stderr)
        return 1
    print(f"[hil_usb] PASS: pongs={pongs} stats={stats_seen} peak_max={peak_max}% und={max_und}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("monitor", "soak"):
        p = sub.add_parser(name)
        p.add_argument("--port", default=None)
        if name == "soak":
            p.add_argument("--seconds", type=int, default=30)
            p.add_argument("--max-cpu", type=int, default=95)
            p.add_argument("--stress", action="store_true")
    args = ap.parse_args()
    port = args.port or detect_port()
    if args.cmd == "monitor":
        return run_monitor(port)
    return run_soak(port, args.seconds, args.max_cpu, args.stress)


if __name__ == "__main__":
    sys.exit(main())
