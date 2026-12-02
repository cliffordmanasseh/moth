#!/usr/bin/env python3
"""Create build/sim/sd_rack.img: the FAT32 card for the TAPE RACK
screens in the PC simulator.

    python3 tools/mk_rack_sd.py [image]

The card carries SD:/Samples with twelve .WAV files plus LOOPS/ and
KITS/ folders (two and one .WAV inside).  The sdk fat32 layer has no
directory creation, so this tool writes the FAT and the 8.3 directory
entries directly -- host-only test plumbing, never flashed.
"""
import struct
import subprocess
import sys
from pathlib import Path

SIZE = 64 * 1024 * 1024
PART_LBA = 2048


def fat_name8_3(name):
    stem, _, ext = name.partition(".")
    return (stem.upper().ljust(8)[:8] + ext.upper().ljust(3)[:3]
            ).encode("ascii")


def dir_entry(name, attr, cluster, size=0):
    e = bytearray(32)
    if name == ".":
        e[0:11] = b".          "
    elif name == "..":
        e[0:11] = b"..         "
    else:
        e[0:11] = fat_name8_3(name)
    e[11] = attr
    e[26] = cluster & 0xFF
    e[27] = (cluster >> 8) & 0xFF
    e[20] = (cluster >> 16) & 0xFF
    struct.pack_into("<I", e, 28, size)
    return bytes(e)


def wav_mono(n, rate=44100):
    """A tiny deterministic 16-bit mono WAV (a fixed triangle tone)."""
    data = bytearray()
    for i in range(n):
        phase = ((i * 440) % rate) / rate
        v = int(18000 * (1.0 - abs(phase - 0.5) * 2.0))
        data += struct.pack("<h", v)
    hdr = struct.pack("<4sI4s4sIHHIIHH4sI",
                      b"RIFF", 36 + len(data), b"WAVE",
                      b"fmt ", 16, 1, 1, rate, rate * 2, 2, 16,
                      b"data", len(data))
    return hdr + bytes(data)


class Fat:
    def __init__(self, path):
        self.f = path.open("r+b")
        self.f.seek(PART_LBA * 512)
        bpb = self.f.read(512)
        self.bps = struct.unpack_from("<H", bpb, 11)[0]
        self.spc = bpb[13]
        self.reserved = struct.unpack_from("<H", bpb, 14)[0]
        self.nfats = bpb[16]
        self.fat_sz = struct.unpack_from("<I", bpb, 36)[0]
        self.root_cluster = struct.unpack_from("<I", bpb, 44)[0]
        self.fat_lba = PART_LBA + self.reserved
        self.data_lba = self.fat_lba + self.nfats * self.fat_sz
        self.cluster_bytes = self.spc * self.bps
        self.f.seek(self.fat_lba * self.bps)
        self.fat = bytearray(self.f.read(self.nfats * self.fat_sz * self.bps))
        assert self.bps == 512

    def fat_get(self, c):
        return struct.unpack_from("<I", self.fat, c * 4)[0] & 0x0FFFFFFF

    def fat_set(self, c, v):
        old = struct.unpack_from("<I", self.fat, c * 4)[0] & 0xF0000000
        struct.pack_into("<I", self.fat, c * 4, (v & 0x0FFFFFFF) | old)

    def alloc(self):
        n = (len(self.fat) // 4) - 2
        for c in range(2, 2 + n):
            if self.fat_get(c) == 0:
                self.fat_set(c, 0x0FFFFFFF)
                lba = self.data_lba + (c - 2) * self.spc
                self.f.seek(lba * self.bps)
                self.f.write(bytes(self.cluster_bytes))
                return c
        raise RuntimeError("card full")

    def write_cluster(self, c, chunk):
        lba = self.data_lba + (c - 2) * self.spc
        pad = chunk + bytes(self.cluster_bytes - len(chunk))
        self.f.seek(lba * self.bps)
        self.f.write(pad)

    def add_dir_entry(self, dir_cluster, entry):
        """Append one 32-byte entry to a directory (single cluster)."""
        sec = (self.data_lba + (dir_cluster - 2) * self.spc) * self.bps
        self.f.seek(sec)
        buf = bytearray(self.f.read(self.cluster_bytes))
        for i in range(0, self.cluster_bytes, 32):
            if buf[i] == 0x00:
                buf[i:i + 32] = entry
                self.f.seek(sec)
                self.f.write(buf)
                return
        raise RuntimeError("directory full")

    def flush(self):
        self.f.seek(self.fat_lba * self.bps)
        self.f.write(self.fat)          # both FAT copies, contiguous


def main(path):
    p = Path(path)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(b"\0" * SIZE)
    mbr = bytearray(512)
    mbr[446 + 4] = 0x0C
    struct.pack_into("<I", mbr, 446 + 8, PART_LBA)
    struct.pack_into("<I", mbr, 446 + 12, SIZE // 512 - PART_LBA)
    mbr[510:512] = b"\x55\xaa"
    with p.open("r+b") as f:
        f.seek(0)
        f.write(mbr)
    subprocess.run(["mkfs.fat", "-F", "32", "--offset=%d" % PART_LBA,
                    str(p)], check=True, stdout=subprocess.DEVNULL)

    fs = Fat(p)
    root = fs.root_cluster

    samples = fs.alloc()
    fs.add_dir_entry(root, dir_entry("SAMPLES", 0x10, samples))
    fs.add_dir_entry(samples, dir_entry(".", 0x10, samples))
    fs.add_dir_entry(samples, dir_entry("..", 0x10, root))

    loops = fs.alloc()
    fs.add_dir_entry(samples, dir_entry("LOOPS", 0x10, loops))
    fs.add_dir_entry(loops, dir_entry(".", 0x10, loops))
    fs.add_dir_entry(loops, dir_entry("..", 0x10, samples))

    kits = fs.alloc()
    fs.add_dir_entry(samples, dir_entry("KITS", 0x10, kits))
    fs.add_dir_entry(kits, dir_entry(".", 0x10, kits))
    fs.add_dir_entry(kits, dir_entry("..", 0x10, samples))

    def put(dir_cluster, name, data):
        first = prev = None
        off = 0
        while first is None or off < len(data):
            c = fs.alloc()
            if first is None:
                first = c
            else:
                fs.fat_set(prev, c)
            fs.write_cluster(c, data[off:off + fs.cluster_bytes])
            prev = c
            off += fs.cluster_bytes
        fs.add_dir_entry(dir_cluster, dir_entry(name, 0x20, first, len(data)))

    for i in range(12):
        put(samples, "TAPE%02d.WAV" % (i + 1), wav_mono(11025 + i * 400))
    put(loops, "BREAK1.WAV", wav_mono(22050))
    put(loops, "BREAK2.WAV", wav_mono(18000))
    put(kits, "KIT01.WAV", wav_mono(9000))

    fs.flush()
    print("created %s (FAT32, SAMPLES/ with 12 wavs + LOOPS/ + KITS/)" % p)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "build/sim/sd_rack.img")
