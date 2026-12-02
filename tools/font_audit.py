#!/usr/bin/env python3
"""font_audit.py: report the glyph-subsetting headroom of every UI font.

FLASH A (overnight): before dropping glyphs, measure what is actually drawn.
The script combines three sources:

  1. every C string literal in the UI sources (conservative: includes strings
     drawn at other sizes, so it never under-counts a static label);
  2. the runtime text log from the host tests and the EVE sim screen tour
     (`UI_TEXT_LOG=file`, one `font_id<TAB>text` per gfx_text call);
  3. a dynamic-name safety alphabet (A-Z, 0-9 and the value punctuation).

It then re-renders each font with mkfont.render_font() twice, once as shipped
and once with every code outside the used set blanked, and compares the raw
DEFLATE payload size.  Blanking keeps the EVE legacy grid intact (codes stay
addressable, widths become 0), so this is the exact saving a subsetting pass
would get.

Usage:
  tools/font_audit.py [--log FILE] [--safety none|names]

Run from the repository root.
"""
from __future__ import annotations

import argparse
import importlib.util
import re
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FONT_SOURCES = [
    *ROOT.glob("apps/composer/*/*.c"),
    *ROOT.glob("ui/*.c"),
    *ROOT.glob("ui/bt/*.c"),
    *ROOT.glob("tests/ui/*.c"),
]

NAME_SAFETY = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 .-+/:%#_?=")


def load_mkfont():
    spec = importlib.util.spec_from_file_location("mkfont", ROOT / "tools/mkfont.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def source_chars() -> set[str]:
    chars: set[str] = set()
    for path in FONT_SOURCES:
        text = path.read_text(errors="ignore")
        text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        text = re.sub(r"//[^\n]*", "", text)
        for m in re.finditer(r'"((?:[^"\\]|\\.)*)"', text):
            lit = m.group(1)
            lit = (lit.replace("\\n", "").replace("\\t", "")
                      .replace('\\"', '"').replace("\\\\", "\\"))
            chars.update(lit)
    return chars


def runtime_chars(log: Path) -> set[str]:
    chars: set[str] = set()
    if not log or not log.exists():
        return chars
    for line in log.read_text(errors="ignore").splitlines():
        _font, _, text = line.partition("\t")
        chars.update(text)
    return chars


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--log", type=Path, default=None)
    ap.add_argument("--safety", choices=("none", "names"), default="names")
    ap.add_argument("--source", choices=("on", "off"), default="on")
    args = ap.parse_args()
    mkfont = load_mkfont()

    static = source_chars() if args.source == "on" else set()
    runtime = runtime_chars(args.log) if args.log else set()
    safety = NAME_SAFETY if args.safety == "names" else set()
    used = static | runtime | safety

    total_now = 0
    total_sub = 0
    print(f"{'font':8s} {'now':>7s} {'subset':>7s} {'save':>7s}  kept")
    for spec in mkfont.FONT_SPECS:
        # Symbols live on reserved codes; the source text uses UTF-8, so add
        # them explicitly when any symbol appears in the used text.
        codes = {ord(c) for c in used if ord(c) < 128}
        codes |= set(spec["symbols"].keys()) if any(
            s in used for s in "×·↑↓→—±∞■") else set()
        keep = {c for c in codes if spec["first"] <= c <= spec["last"]} | {32}
        sub = dict(spec)
        sub["unused"] = set(spec["unused"]) | {
            c for c in range(spec["first"], spec["last"] + 1) if c not in keep
        }
        now = mkfont.render_font(spec, 0, ROOT)
        small = mkfont.render_font(sub, 0, ROOT)
        z_now = len(zlib.compress(bytes(now["glyphs"]), 9))
        z_sub = len(zlib.compress(bytes(small["glyphs"]), 9))
        total_now += z_now
        total_sub += z_sub
        print(f"{spec['name']:8s} {z_now:7d} {z_sub:7d} {z_now - z_sub:7d}  "
              f"{len(keep):2d}/{spec['last'] - spec['first'] + 1}")
    print(f"{'total':8s} {total_now:7d} {total_sub:7d} {total_now - total_sub:7d}")
    print("\nSafety set: A-Z 0-9 and value punctuation, so arbitrary project, "
          "sample and preset names still render at display sizes.  With that "
          "safety, the display faces are already minimal: they store uppercase "
          "+ digits + punctuation and no lowercase, so there is almost nothing "
          "left to drop without losing a name character.")


if __name__ == "__main__":
    main()
