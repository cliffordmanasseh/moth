#!/usr/bin/env python3
"""Import single-cycle wavetable frames (Serum-style WAV) as harmonic series.

  tools/import_wavetables.py scan  <root>            profile every WAV
  tools/import_wavetables.py build <root> <out.json> pack_dir/file.wav:NAME:FRAMES ...

Reads RIFF by hand (float32/int16/int24 PCM, 'clm ' chunk for the frame
size, default 2048), picks FRAMES evenly spaced frames, and stores the
first 96 harmonics (a_k, b_k) of each so gen_wavetables.py can regenerate
without the source WAVs.  Pass paths as arguments; run with python3 -I.
"""
import json
import math
import re
import struct
import sys
from pathlib import Path

MAXH = 96


def read_wav(path):
    d = Path(path).read_bytes()
    if d[:4] != b"RIFF" or d[8:12] != b"WAVE":
        raise ValueError("not RIFF/WAVE")
    i, fmt, frame, data = 12, None, 2048, None
    while i + 8 <= len(d):
        cid, sz = d[i:i + 4], struct.unpack("<I", d[i + 4:i + 8])[0]
        body = d[i + 8:i + 8 + sz]
        if cid == b"fmt ":
            fmt = struct.unpack("<HHIIHH", body[:16])
        elif cid == b"clm ":
            m = re.match(rb"<!>(\d+)", body)
            if m:
                frame = int(m.group(1))
        elif cid == b"data":
            data = body
        i += 8 + sz + (sz & 1)
    tag, ch, _, _, _, bits = fmt
    if tag == 3 and bits == 32:
        xs = struct.unpack("<%df" % (len(data) // 4), data[:len(data) // 4 * 4])
    elif tag == 1 and bits == 16:
        xs = [v / 32768.0 for v in struct.unpack("<%dh" % (len(data) // 2), data)]
    elif tag == 1 and bits == 24:
        xs = [int.from_bytes(data[j:j + 3], "little", signed=True) / 8388608.0
              for j in range(0, len(data) // 3 * 3, 3)]
    else:
        raise ValueError("format %d/%d" % (tag, bits))
    xs = xs[::ch]
    if frame < 64 or len(xs) % frame:
        frame = 2048 if len(xs) % 2048 == 0 else len(xs)
    return [list(xs[j:j + frame]) for j in range(0, len(xs) - frame + 1, frame)]


def dft(frame):
    n = len(frame)
    mean = sum(frame) / n
    a, b = [], []
    for k in range(1, MAXH + 1):
        sa = sb = 0.0
        for i, x in enumerate(frame):
            ph = 2.0 * math.pi * k * i / n
            sa += (x - mean) * math.cos(ph)
            sb += (x - mean) * math.sin(ph)
        a.append(2.0 * sa / n)
        b.append(2.0 * sb / n)
    return a, b


def mags(frame):
    a, b = dft(frame[::max(1, len(frame) // 256)])
    return [math.hypot(x, y) for x, y in zip(a, b)]


def centroid(m):
    s = sum(m)
    return sum((k + 1) * v for k, v in enumerate(m)) / s if s > 1e-9 else 0.0


def scan(root):
    for p in sorted(Path(root).rglob("*.wav")):
        if "__MACOSX" in p.parts:
            continue
        try:
            fr = read_wav(p)
        except Exception as e:
            print("ERR", p, e)
            continue
        if len(fr) < 4:
            continue
        sel = [fr[round(i * (len(fr) - 1) / 7)] for i in range(8)]
        ms = [mags(f) for f in sel]
        cs = [centroid(m) for m in ms]
        motion = sum(sum(abs(x - y) for x, y in zip(ms[i], ms[i + 1])) /
                     (sum(ms[i]) + 1e-9) for i in range(7)) / 7
        print("%-60s fr=%3d cen=%5.1f..%5.1f motion=%.2f" %
              (str(p.relative_to(root)), len(fr), cs[0], cs[-1], motion))


def build(root, out, specs):
    res = []
    for sp in specs:
        rel, name, n = sp.rsplit(":", 2)
        fr = read_wav(Path(root) / rel)
        n = int(n)
        idx = sorted({round(i * (len(fr) - 1) / (n - 1)) for i in range(n)})
        res.append({"name": name, "source": rel, "frames": [
            dict(zip(("a", "b"), dft(fr[i]))) for i in idx]})
    Path(out).write_text(json.dumps(res, separators=(",", ":")))
    print("wrote %s: %d tables, %d frames" %
          (out, len(res), sum(len(t["frames"]) for t in res)))


if __name__ == "__main__":
    if sys.argv[1] == "scan":
        scan(sys.argv[2])
    else:
        build(sys.argv[2], sys.argv[3], sys.argv[4:])
