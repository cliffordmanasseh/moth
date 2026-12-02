#!/usr/bin/env python3
"""Generate engine/engines/wavetable_table.c for the wavetable engine.

Tables 0..7 are clean-room DSP: every frame is a formula from public
literature (additive synthesis, formant envelopes, piecewise wavefolding,
amplitude quantisation).  Tables 8.. are IMPORTED third-party single-cycle
frames (Serum-format packs, see THIRD_PARTY.md): tools/import_wavetables.py
reduces them to 96 harmonics each in tools/wavetable_imports.json, and this
script feeds them through the same normalise / band-limit / dedupe path.

Band limiting: each frame formula is evaluated at high resolution, expanded
into a harmonic series (real DFT), and every band group keeps only the
harmonics that stay below Nyquist at the top of its octave band:

    band group  dsp bands  length  harmonics
    0           0..2     256      96   (f0 <= 128 Hz: bass / growl range)
    1           3..4      64      32   (f0 <= 512 Hz: 32 * 512 < 22050)
    2           5         64      21   (f0 <= 1024 Hz)
    3           6         32      10   (f0 <= 2048 Hz)
    4           7         16       5
    5           8          8       2
    6           9          4       1

A group's shorter table is a truncated resynthesis of the same harmonic
series, so the timbre only loses top harmonics as the note rises -- the
classic mip approach of band-limited wavetable synthesis.

Usage:  tools/gen_wavetables.py   (writes engine/engines/wavetable_table.c)
"""
import json
import math
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

N = 2048          # analysis length of every frame formula
MAX_HARM = 96     # harmonics kept in the base band group
SCALE = 16384.0   # int16 scale, matches DSP_MIP_SCALE (1/16384)
PEAK = 0.98       # normalised frame peak, crossfade headroom

N_FORMULA_TABLES = 8   # tables 0..7 are formulas; 8.. are imported
FOLD_BELOW = 1e-2      # kept energy < 1% of the frame: fold the rest down
FLOOR_RMS = 0.35       # a high-note frame keeps >= 35% of the full RMS
MAX_GAIN = 12.0        # (+21.6 dB) lift cap

# band group -> (length, harmonics)
GROUPS = [(256, 96), (64, 32), (64, 21), (32, 10), (16, 5), (8, 2), (4, 1)]
# dsp_mip_band(hz) 0..9 -> band group index
BAND_GROUP = [0, 0, 0, 1, 1, 2, 3, 4, 5, 6]


# ------------------------------------------------------------- formulas ---
def f_sine(t):
    return math.sin(2.0 * math.pi * t)


def f_tri(t):
    return 2.0 * abs(2.0 * (t - math.floor(t + 0.5))) - 1.0


def f_saw(t):
    return 2.0 * (t - math.floor(t + 0.5))


def f_square(t):
    return 1.0 if (t % 1.0) < 0.5 else -1.0


def f_pulse(d):
    def f(t):
        return 1.0 if (t % 1.0) < d else -1.0
    return f


def f_rolloff(rho):
    """Analog-style saw: harmonic k amplitude (1/k) * rho**k -- a saw
    whose top end droops like a real oscillator with a slow front end."""
    def f(t):
        s = 0.0
        for k in range(1, MAX_HARM * 2):
            s += (rho ** k) / k * math.sin(2.0 * math.pi * k * t)
        return s * (2.0 / math.pi)
    return f


def f_formant(f1, f2, f3):
    """Vowel: buzz (saw amplitudes 1/k) weighted by three formant bumps.
    Fixed formant centre frequencies (Peterson-Barney-style ranges)."""
    def g(hz, centre, bw):
        x = (hz - centre) / bw
        return math.exp(-x * x)
    def f(t):
        s = 0.0
        base = 130.0
        for k in range(1, MAX_HARM * 2):
            hz = k * base
            a = (1.0 / k) * (g(hz, f1, 90.0) + 0.7 * g(hz, f2, 120.0)
                              + 0.4 * g(hz, f3, 160.0))
            if a < 1e-6:
                continue
            s += a * math.sin(2.0 * math.pi * k * t)
        return s * (2.0 / math.pi)
    return f


def f_glass(s):
    """Sine plus rising even harmonics -- a shimmering, glassy partial set."""
    def f(t):
        s2 = 0.0
        for m in range(1, 9):          # even harmonic 2,4,..16
            k = 2 * m
            s2 += (s ** (m - 1)) * 0.8 / m * math.sin(2.0 * math.pi * k * t)
        return f_sine(t) + 0.35 * s2
    return f


def f_fold(gain):
    """Piecewise wavefolding of a sine (textbook folder): the input is
    scaled up and folded back into [-1, 1] by the triangle map, adding a
    fold pair each time the gain passes an odd integer."""
    def fold(x):
        # map x onto the periodic triangle wave in [-1, 1]
        u = (x + 1.0) * 0.5              # input range centre 0.5
        u = u % 2.0
        if u > 1.0:
            u = 2.0 - u
        return 2.0 * u - 1.0
    def f(t):
        return fold(gain * f_sine(t))
    return f


def f_reso(peak):
    """Saw with one strong resonant partial -- the spectral-peak sweep."""
    def f(t):
        s = 0.0
        for k in range(1, MAX_HARM * 2):
            a = 1.0 / k * (1.0 + 2.0 * math.exp(-((k - peak) * 0.35) ** 2))
            s += a * math.sin(2.0 * math.pi * k * t)
        return s * (2.0 / math.pi)
    return f


def f_crush(bits):
    """Amplitude-quantised saw (bit-depth reduction)."""
    q = 2.0 ** (bits - 1)
    def f(t):
        return round(f_saw(t) * q) / q
    return f


# table id order matches the panel list: BASIC PWM ANLG VOCAL GLASS FOLD
# RESO CRUSH, then the imported tables (see IMPORTS below).
TABLES = [
    ("BASIC", [(f_sine, "sine"), (f_tri, "tri"),
               (f_saw, "saw"), (f_square, "square")]),
    ("PWM",   [(f_pulse(d / 16.0), "duty %d/16" % d)
               for d in (2, 3, 4, 5, 6, 8)]),
    ("ANLG",  [(f_rolloff(rho), "rolloff %.2f" % rho)
               for rho in (0.97, 0.93, 0.88, 0.80)]),
    ("VOCAL", [(f_formant(*fff), name)
               for (fff, name) in (
                   ((730, 1090, 2440), "A"),
                   ((530, 1840, 2480), "E"),
                   ((270, 2290, 3010), "I"),
                   ((570, 840, 2410), "O"),
                   ((300, 870, 2240), "U"))]),
    ("GLASS", [(f_glass(s), "shimmer %.2f" % s)
               for s in (0.2, 0.45, 0.7, 0.95)]),
    ("FOLD",  [(f_fold(g), "gain %.1f" % g) for g in (2.0, 3.5, 5.0, 7.0)]),
    ("RESO",  [(f_reso(p), "peak h%d" % p) for p in (6, 12, 20, 28)]),
    ("CRUSH", [(f_crush(b), "%d bit" % b) for b in (5, 3, 2)]),
]


# Imported tables are appended AFTER the formula tables so ids 0..7 never move.
IMPORTS = json.loads((ROOT / "tools/wavetable_imports.json").read_text())
for _t in IMPORTS:
    TABLES.append((_t["name"], [((fr["a"], fr["b"]), "%s #%d" % (_t["name"], i))
                                for i, fr in enumerate(_t["frames"])]))


# ------------------------------------------------------------- pipeline ---
def harmonics(fn):
    """Real harmonic series a_k, b_k (k = 1..MAX_HARM) of the formula,
    evaluated at N samples with DC removed.  An imported frame is already
    a harmonic series and is returned as is."""
    if not callable(fn):
        return list(fn[0]), list(fn[1])
    w = [fn(i / N) for i in range(N)]
    mean = sum(w) / N
    a, b = [], []
    for k in range(1, MAX_HARM + 1):
        sa = sb = 0.0
        for i in range(N):
            ph = 2.0 * math.pi * k * i / N
            sa += (w[i] - mean) * math.cos(ph)
            sb += (w[i] - mean) * math.sin(ph)
        a.append(2.0 * sa / N)
        b.append(2.0 * sb / N)
    return a, b


def synth(a, b, kmax, length):
    """Band-limited resynthesis of the first kmax harmonics at `length`
    samples per cycle (plus the wrapped endpoint for interpolation)."""
    out = []
    for n in range(length + 1):
        s = 0.0
        for k in range(1, kmax + 1):
            ph = 2.0 * math.pi * k * n / length
            s += a[k - 1] * math.cos(ph) + b[k - 1] * math.sin(ph)
        out.append(s)
    return out


def keep_audible(a, b, kmax):
    """High-note group of an IMPORTED frame: truncating to kmax harmonics
    can leave (almost) nothing when the frame's energy sits in the upper
    harmonics, so the note would go silent.  Fold the energy of the dropped
    harmonics down onto the kept ones (each kept slot takes the energy of
    its share of the 96-harmonic spectrum, phase of its strongest bin),
    then lift the level to at least FLOOR_RMS of the full frame, capped at
    MAX_GAIN, without the peak exceeding 1.0."""
    en = lambda x, y: sum(u * u + v * v for u, v in zip(x, y)) / 2.0
    full = en(a, b)
    kept = en(a[:kmax], b[:kmax])
    ra, rb = list(a[:kmax]), list(b[:kmax])
    if kept < FOLD_BELOW * full:
        n = len(a)
        ra, rb = [], []
        for j in range(kmax):
            lo, hi = j * n // kmax, (j + 1) * n // kmax
            mag = math.sqrt(sum(a[k] ** 2 + b[k] ** 2 for k in range(lo, hi)))
            best = max(range(lo, hi), key=lambda k: a[k] ** 2 + b[k] ** 2)
            m = math.hypot(a[best], b[best])
            ra.append(mag * a[best] / m if m > 1e-12 else 0.0)
            rb.append(mag * b[best] / m if m > 1e-12 else 0.0)
        kept = en(ra, rb)
    if kept < FLOOR_RMS ** 2 * full and kept > 1e-18:
        g = min(MAX_GAIN, math.sqrt(FLOOR_RMS ** 2 * full / kept))
        ra, rb = [x * g for x in ra], [x * g for x in rb]
    pk = peak_of(synth(ra, rb, kmax, 64))
    if pk > 1.0:
        ra, rb = [x / pk for x in ra], [x / pk for x in rb]
    return ra, rb


def peak_of(samples):
    return max(abs(x) for x in samples)


def build():
    lines = []
    body = lines.append
    body("/* Generated by tools/gen_wavetables.py.  Do not edit.\n"
          " *\n"
          " * Wavetable frames for the wavetable engine: eight formula tables, then\n"
          " * imported third-party tables (THIRD_PARTY.md), each\n"
          " * a small set of single-cycle frames written as formulas (sine,\n"
          " * tri, saw, square, duty sweep, drooping saw, formant vowels,\n"
          " * glass partials, wavefolding, spectral peak, bit crush) and\n"
          " * band-limited by harmonic truncation per octave band.\n"
          " */\n"
          '#include "wavetable_table.h"\n')

    frame_descs = []          # (table, frame) -> group arrays
    emitted = {}              # frame samples -> symbol name already written
    for ti, (tname, frames) in enumerate(TABLES):
        for fi, (fn, label) in enumerate(frames):
            a, b = harmonics(fn)
            # normalise on the base band group (96 harmonics at length 256)
            base = synth(a, b, GROUPS[0][1], GROUPS[0][0])
            pk = peak_of(base)
            norm = PEAK / pk if pk > 1e-9 else 1.0
            a = [x * norm for x in a]
            b = [x * norm for x in b]
            groups = []
            for gi, (length, kmax) in enumerate(GROUPS):
                ga, gb = a, b
                if ti >= N_FORMULA_TABLES and gi > 0:
                    ga, gb = keep_audible(a, b, kmax)
                samples = synth(ga, gb, kmax, length)
                # Some parameters end up band-limiting to the very same
                # series (rolloff, shimmer, odd/even and polarity pairs), so
                # a frame group may repeat one already written.  Reuse that
                # array: the samples are identical, the flash is not.
                key = (length, tuple(int(max(-32768, min(32767, round(s * SCALE))))
                                     for s in samples))
                name = emitted.get(key)
                if name is None:
                    name = "wt_t%d_f%d_g%d" % (ti, fi, gi)
                    emitted[key] = name
                    body("static const int16_t %s[%d] = {" % (name, length + 1))
                    row = []
                    for v in key[1]:
                        row.append("%6d" % v)
                    for i in range(0, len(row), 16):
                        body("    " + ",".join(row[i:i + 16]) + ",")
                    body("};\n")
                groups.append((name, length))
            frame_descs.append(groups)

    # descriptors
    body("static const wt_frame_t wt_frames[] = {")
    idx = 0
    spans = []      # per table: (first frame index, count)
    for ti, (tname, frames) in enumerate(TABLES):
        spans.append((idx, len(frames)))
        for fi, (fn, label) in enumerate(frames):
            groups = frame_descs[idx]
            idx += 1
            entries = []
            for gi, (length, kmax) in enumerate(GROUPS):
                name = groups[gi][0]
                entries.append("{ wt_%s, %du }"
                               % (name.replace("wt_", ""),
                                  32 - int(math.log2(length))))
            body("    { /* %s %s */ { %s } },"
                 % (tname, label, ", ".join(entries)))
    body("};\n")

    body("const wt_table_t wt_tables[WT_TABLES] = {")
    for ti, (tname, frames) in enumerate(TABLES):
        first, count = spans[ti]
        body("    { &wt_frames[%d], %d },    /* %s */"
             % (first, count, tname))
    body("};\n")

    body("/* dsp_mip_band(hz) -> band group index. */\n"
         "const uint8_t wt_band_group[DSP_MIP_BANDS] = { %s };"
         % ", ".join(str(g) for g in BAND_GROUP))

    out = "\n".join(lines) + "\n"
    (ROOT / "engine/engines/wavetable_table.c").write_text(out)
    total = sum(GROUPS[g][0] + 1 for g in range(len(GROUPS))) * 2
    nframes = sum(len(f) for _, f in TABLES)
    print("wavetable_table.c: %d tables, %d frames, %.1f KiB frame data"
          % (len(TABLES), nframes, nframes * total / 1024.0))


if __name__ == "__main__":
    build()
