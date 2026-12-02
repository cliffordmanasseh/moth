#!/usr/bin/env python3
"""Drive the Play board from the PC (composer SOAK build).

Commands go over EP0 vendor request 0x4E (sdk/libplay/include/hal_debug.h),
the control channel the flash tool's read-back also uses; the board's USB-MIDI
input does not receive today (BUG_HUNT 42).  Telemetry and log lines come back
over USB-MIDI SysEx (apps/composer/core/usb_syslog.c), which works.

Needs pyusb: run with the Play MCP server's Python or build/flashenv/bin/python.

    from board_link import Board
    b = Board()
    b.pad(1, 19)          # SOUND page (row, col 0-based)
    b.knob(3, +5)
    b.note(60, 100, 0.3)
    print(b.crc())        # {'proj': ..., 'tracks': [...16]}
"""
from __future__ import annotations

import os
import re
import select
import sys
import time
from pathlib import Path

import usb.core

sys.path.insert(0, str(Path(__file__).resolve().parent))
import hil_usb as U  # noqa: E402

APP_VID, APP_PID = 0x1209, 0x0002
TEXT = {"PING": 1, "PLAY": 2, "STOP": 3, "STATS": 4, "CRC": 5, "MX": 6, "UPD": 7}


class Board:
    def __init__(self, midi_port: str | None = None):
        self.dev = usb.core.find(idVendor=APP_VID, idProduct=APP_PID)
        if self.dev is None:
            raise RuntimeError("board app (1209:0002) not on USB")
        port = midi_port or U.detect_port()
        self.fd = os.open(U.port_to_dev(port), os.O_RDONLY | os.O_NONBLOCK)
        self.buf = bytearray()
        self.lines: list[tuple[float, int, str]] = []
        self.stat: dict[str, int] = {}
        self.soak: dict[str, int] = {}

    # ---------------------------------------------------------- commands --
    def inject(self, kind: int, a: int = 0, b: int = 0) -> bool:
        for _ in range(50):
            r = self.dev.ctrl_transfer(0xC0, 0x4E, (kind & 0xFF) | ((a & 0xFF) << 8),
                                       b & 0xFFFF, 4, timeout=500)
            if r[0]:
                return True
            time.sleep(0.01)          # ring full: the main loop drains it
        raise RuntimeError("board did not accept command kind %d" % kind)

    def pad(self, row: int, col: int, hold: float = 0.06):
        pid = row * 20 + col
        self.inject(1, pid)
        time.sleep(hold)
        self.inject(2, pid)

    def pad_down(self, row: int, col: int):
        self.inject(1, row * 20 + col)

    def pad_up(self, row: int, col: int):
        self.inject(2, row * 20 + col)

    def button(self, ch: int, hold: float = 0.06):
        self.inject(3, ch)
        time.sleep(hold)
        self.inject(4, ch)

    def shift(self, on: bool):
        self.inject(3 if on else 4, 10)

    def knob(self, k: int, detents: int):
        self.inject(5, k, detents)

    def enc(self, detents: int):
        self.inject(6, 0, detents)

    def midi(self, status: int, d1: int, d2: int = 0):
        self.inject(7, status, (d1 & 0x7F) | ((d2 & 0x7F) << 8))

    def note(self, note: int, vel: int = 100, length: float | None = None,
             ch: int = 0):
        self.midi(0x90 | ch, note, vel)
        if length is not None:
            time.sleep(length)
            self.midi(0x80 | ch, note, 0)

    def text(self, cmd: str):
        self.inject(9, TEXT[cmd])

    # --------------------------------------------------------- telemetry --
    def pump(self, seconds: float = 0.0):
        end = time.time() + seconds
        while True:
            r, _, _ = select.select([self.fd], [], [], max(0.0, min(0.1, end - time.time())))
            if r:
                self.buf.extend(os.read(self.fd, 4096))
                for kind, text in U.extract_sysex_frames(self.buf):
                    self.lines.append((time.time(), kind, text))
                    target = self.stat if kind == 0x02 else (
                        self.soak if text.startswith("SOAK ") else None)
                    if target is not None:
                        for k, v in re.findall(r"(\w+)=([0-9a-fA-F]+)", text):
                            try:
                                target[k] = int(v, 16 if k == "srs" else 10)
                            except ValueError:
                                pass
            if time.time() >= end:
                return

    def wait_line(self, pattern: str, timeout: float = 3.0) -> str | None:
        start = len(self.lines)
        end = time.time() + timeout
        while time.time() < end:
            self.pump(0.1)
            for _, _, t in self.lines[start:]:
                if re.search(pattern, t):
                    return t
        return None

    def crc(self, timeout: float = 4.0) -> dict | None:
        start = len(self.lines)
        self.text("CRC")
        end = time.time() + timeout
        out: dict = {"tracks": [None] * 16}
        while time.time() < end:
            self.pump(0.1)
            for _, _, t in self.lines[start:]:
                m = re.match(r"CRC proj=([0-9a-f]+)", t)
                if m:
                    out["proj"] = m.group(1)
                m = re.match(r"CRCT (\d+) (\w+) (\w+) (\w+) (\w+)", t)
                if m:
                    base = int(m.group(1))
                    for i in range(4):
                        out["tracks"][base + i] = m.group(2 + i)
            if "proj" in out and None not in out["tracks"]:
                return out
        return None


if __name__ == "__main__":
    b = Board()
    b.pump(1.0)
    b.text("PING")
    print("PING ->", b.wait_line("PONG"))
    b.pad(1, 19)
    b.pump(1.5)
    print("mode after SOUND pad:", b.stat.get("mode"))
    b.pad(0, 19)
    print("CRC:", b.crc())


def put_file(b: "Board", local: str, name: str) -> str | None:
    """Write a local file to the SD card root over EP0 (SOAK firmware only)."""
    import zlib
    data = open(local, "rb").read()
    n = len(data)
    b.inject(10, (n >> 16) & 0xFF, n & 0xFFFF)
    for ch in name.encode():
        b.inject(11, ch, 0)
    b.inject(11, 0, 0)
    for i in range(0, n, 3):
        c = data[i:i + 3].ljust(3, b"\0")
        b.inject(12, c[0], c[1] | (c[2] << 8))
    b.inject(13, 0, 0)
    line = b.wait_line(r"PUT ", timeout=30.0)
    want = "%08x" % (zlib.crc32(data) & 0xFFFFFFFF)
    return "%s (want got=%d crc=%s)" % (line, n, want)
