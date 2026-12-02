#!/usr/bin/env python3
"""mkfont.py: Generate EVE legacy L4 custom-font blocks and C data tables for Moth.

Complete Big Type font set generated from Inter Tight (OFL 1.1)
using the printable scheme (first=32, symbols on reserved codes):
  - bt_8:  8 px,  SemiBold (600),  ASCII 32..127 + symbols (handle 1)
  - bt_9:  9 px,  SemiBold (600),  ASCII 32..127 + symbols (handle 2)
  - bt_11: 11 px, ExtraBold (800), ASCII 32..127 + symbols (handle 3)
  - bt_13: 13 px, ExtraBold (800), ASCII 32..127 + symbols (handle 4)
  - bt_22: 22 px, Black (900),     ASCII 32..127 + symbols (handle 5)
  - bt_40: 40 px, Black (900),     ASCII 32..96  + symbols + k/s/d (handle 6)
  - bt_48: 48 px, Black (900),     ASCII 32..96  + symbols + k/s/d (handle 7)
  - bt_64: 64 px, Black (900),     ASCII 32..90  + symbols + k/s/d (handle 8)
  - bt_72: 72 px, Black (900),     ASCII 32..90  + symbols + k/s/d (handle 9)
  - bt_88: 88 px, Black (900),     ASCII 32..90  + symbols + k/s/d (handle 10)

Symbols mapped onto reserved printable codes:
  0x24 ($):   ■ (U+25A0 BLACK SQUARE)
  0x3B (;):   × (U+00D7 MULTIPLICATION SIGN)
  0x40 (@):   ∞ (U+221E INFINITY)
  0x5B ([):   ↑ (U+2191 UPWARDS ARROW)
  0x5C (\\):   — (U+2014 EM DASH)
  0x5D (]):   ↓ (U+2193 DOWNWARDS ARROW)
  0x5E (^):   → (U+2192 RIGHTWARDS ARROW)
  0x60 (`):   · (U+00B7 MIDDLE DOT)
  0x7F (DEL): ± (U+00B1 PLUS-MINUS SIGN)
And in display/hero fonts (40..88 px, where last <= 96):
  0x26 (&):   d (lowercase 'd' for dB)
  0x3C (<):   k (lowercase 'k' for 2.4k)
  0x3E (>):   s (lowercase 's' for 2.4s)
"""

from __future__ import annotations

import struct
import zlib
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

# EVE renders printable codes reliably, and a legacy (L4) font block indexes at most
# codes 0..127.  So every text font has first=32, and the typographic symbols live on
# printable ASCII codes the UI never uses literally.  The decoder maps UTF-8 symbols
# onto these codes and *rejects* the literal ASCII characters, so a stray '$' or '`'
# in a UI string fails the host test instead of drawing the wrong glyph.
EXTRA_SYMBOLS = {
    0x24: '■',   # $   -> filled square
    0x3B: '×',   # ;   -> multiplication sign
    0x40: '∞',   # @   -> infinity
    0x5B: '↑',   # [   -> up arrow
    0x5C: '—',   # \   -> em dash
    0x5D: '↓',   # ]   -> down arrow
    0x5E: '→',   # ^   -> right arrow
    0x60: '·',   # `   -> middle dot
    0x7F: '±',   # DEL -> plus-minus (last legacy code)
}

UPPER_SYMBOLS = {
    **EXTRA_SYMBOLS,
    0x26: 'd',   # &   -> lowercase 'd' (for dB)
    0x3C: 'k',   # <   -> lowercase 'k' (for 2.4k)
    0x3E: 's',   # >   -> lowercase 's' (for 2.4s)
}

# Unused ASCII punctuation slots in uppercase display/hero fonts (40..88 px).
# Leaving these unused slots blank prevents unused descenders from inflating cell_h.
UNUSED_DISPLAY_SLOTS = {ord(c) for c in ['!', '"', "'", '(', ')', '*', ',']}

# FLASH B (font consolidation): the firmware keeps FOUR text faces --
# BT_9, BT_18, BT_40 and BT_72.  The other ids stay in the enum so every
# caller still compiles, but they carry no glyph data: each one is an alias of
# the face it draws with (same handle, widths, header and payload).  The app
# layer also remaps ids (ui_font_face) and can step an alias up when the text
# still fits (ui_font_fit); the alias table here is what makes every direct
# ui_fonts[] read agree with that remap.
ALIASES = {
    "bt_8": "bt_9",
    "bt_11": "bt_9",
    "bt_13": "bt_9",
    "bt_22": "bt_18",
    "bt_48": "bt_40",
    "bt_64": "bt_40",
    "bt_88": "bt_72",
    "leg_11": "bt_9",
}

# Flash saving: each display face keeps only the glyphs actually
# drawn at that size by the host tests, the EVE sim screen tour and the UI
# sources.  The sets differ per size (the hero picks a face by width), which is
# the point of the scan: 88 px draws short values, 40 px draws sample names.
# Codes are legacy EVE codes; the reserved punctuation slots carry symbols.
_D = {
    "bt_40": sorted({32, 35, 37, 43, 45, 46, 47, 58, 95} | set(range(48, 58)) |
                    {ord(c) for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ"} |
                    {0x3B, 0x60, 0x26, 0x3C, 0x3E}),
    "bt_48": sorted({32, 35, 37, 43, 45, 46, 47, 58, 95} | set(range(48, 58)) |
                    {ord(c) for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ"} |
                    {0x3B, 0x60, 0x5B, 0x5C, 0x5D, 0x5E, 0x26, 0x3C, 0x3E}),
    "bt_64": sorted({32, 35, 37, 43, 45, 46, 47, 58} | set(range(48, 58)) |
                    {ord(c) for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ"} |
                    {0x3B, 0x26, 0x3C, 0x3E}),
    "bt_72": sorted({32, 35, 37, 43, 45, 46, 47, 58} | set(range(48, 58)) |
                    {ord(c) for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ"} |
                    {0x3B, 0x26, 0x3C, 0x3E}),
    "bt_88": sorted({32, 35, 37, 43, 45, 46, 58} | set(range(48, 58)) |
                    {ord(c) for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ"} |
                    {0x3B, 0x26, 0x3C, 0x3E}),
}

FONT_SPECS = [
    {
        "id": "UI_FONT_BT_8",
        "name": "bt_8",
        "ttf": "tools/fonts/InterTight-SemiBold.ttf",
        "size": 8,
        "handle": 1,
        "first": 32,
        "last": 127,
        "tracking": 1,
        "space_w": 4,
        "max_fw": None,
        "symbols": EXTRA_SYMBOLS,
        "unused": set(),
    },
    {
        "id": "UI_FONT_BT_9",
        "name": "bt_9",
        "ttf": "tools/fonts/InterTight-SemiBold.ttf",
        "size": 9,
        "handle": 2,
        "first": 32,
        "last": 127,
        "tracking": 0,
        "space_w": 4,
        "max_fw": None,
        "symbols": EXTRA_SYMBOLS,
        "unused": set(),
    },
    {
        "id": "UI_FONT_BT_11",
        "name": "bt_11",
        "ttf": "tools/fonts/InterTight-ExtraBold.ttf",
        "size": 11,
        "handle": 3,
        "first": 32,
        "last": 127,
        "tracking": 1,
        "space_w": 3,
        "max_fw": None,
        "symbols": EXTRA_SYMBOLS,
        "unused": set(),
    },
    {
        "id": "UI_FONT_BT_13",
        "name": "bt_13",
        "ttf": "tools/fonts/InterTight-ExtraBold.ttf",
        "size": 13,
        "handle": 4,
        "first": 32,
        "last": 127,
        "tracking": 0,
        "space_w": 4,
        "max_fw": None,
        "symbols": EXTRA_SYMBOLS,
        "unused": set(),
    },
    {
        "id": "UI_FONT_BT_18",
        "name": "bt_18",
        "ttf": "tools/fonts/InterTight-Black.ttf",
        "size": 18,
        "handle": 5,
        "first": 32,
        "last": 127,
        "tracking": 0,
        "space_w": 5,
        "max_fw": None,
        "symbols": EXTRA_SYMBOLS,
        "unused": set(),
    },
    {
        "id": "UI_FONT_BT_22",
        "name": "bt_22",
        "ttf": "tools/fonts/InterTight-Black.ttf",
        "size": 22,
        "handle": 6,
        "first": 32,
        "last": 127,
        "tracking": -1,
        "space_w": 6,
        "max_fw": None,
        "symbols": EXTRA_SYMBOLS,
        "unused": set(),
    },
    {
        "id": "UI_FONT_BT_40",
        "name": "bt_40",
        "charset": set(_D["bt_40"]),
        "ttf": "tools/fonts/InterTight-Black.ttf",
        "size": 40,
        "handle": 7,
        "first": 32,
        "last": 96,
        "tracking": -2,
        "space_w": 8,
        "max_fw": None,
        "symbols": UPPER_SYMBOLS,
        "unused": UNUSED_DISPLAY_SLOTS,
    },
    {
        "id": "UI_FONT_BT_48",
        "name": "bt_48",
        "charset": set(_D["bt_48"]),
        "ttf": "tools/fonts/InterTight-Black.ttf",
        "size": 48,
        "handle": 8,
        "first": 32,
        "last": 96,
        "tracking": -3,
        "space_w": 9,
        "max_fw": None,
        "symbols": UPPER_SYMBOLS,
        "unused": UNUSED_DISPLAY_SLOTS,
    },
    {
        "id": "UI_FONT_BT_64",
        "name": "bt_64",
        "charset": set(_D["bt_64"]),
        "ttf": "tools/fonts/InterTight-Black.ttf",
        "size": 64,
        "handle": 9,
        "first": 32,
        "last": 90,
        "tracking": -3,
        "space_w": 12,
        "max_fw": 58,
        "symbols": UPPER_SYMBOLS,
        "unused": UNUSED_DISPLAY_SLOTS,
    },
    {
        "id": "UI_FONT_BT_72",
        "name": "bt_72",
        "charset": set(_D["bt_72"]),
        "ttf": "tools/fonts/InterTight-Black.ttf",
        "size": 72,
        "handle": 10,
        "first": 32,
        "last": 90,
        "tracking": -3,
        "space_w": 14,
        "max_fw": 66,
        "symbols": UPPER_SYMBOLS,
        "unused": UNUSED_DISPLAY_SLOTS,
    },
    {
        "id": "UI_FONT_BT_88",
        "name": "bt_88",
        "charset": set(_D["bt_88"]),
        "ttf": "tools/fonts/InterTight-Black.ttf",
        "size": 88,
        "handle": 11,
        "first": 32,
        "last": 90,
        "tracking": -4,
        "space_w": 16,
        "max_fw": 66,
        "symbols": UPPER_SYMBOLS,
        "unused": UNUSED_DISPLAY_SLOTS | {0x24, 0x40, ord('?'), ord('/')},
    },
    {
        "id": "UI_FONT_LEG_11",
        "name": "leg_11",
        "glyph_ref": "bt_11",
        "ttf": "tools/fonts/InterTight-ExtraBold.ttf",
        "size": 11,
        "handle": 14,
        "first": 32,
        "last": 127,
        "tracking": 0,
        "space_w": 4,
        "max_fw": None,
        "symbols": EXTRA_SYMBOLS,
        "unused": set(),
    },
]


def render_font(spec: dict, base: int, repo_root: Path):
    ttf_path = repo_root / spec["ttf"]
    size = spec["size"]
    first = spec["first"]
    last = spec["last"]
    tracking = spec["tracking"]
    space_w = spec["space_w"]
    max_fw = spec["max_fw"]
    symbols = spec["symbols"]
    unused = set(spec["unused"])
    if spec.get("charset"):
        unused |= {c for c in range(first, last + 1) if c not in spec["charset"]}

    font = ImageFont.truetype(str(ttf_path), size)
    raw_ascent, raw_descent = font.getmetrics()
    raw_fh = max(1, raw_ascent + raw_descent)

    widths = [0] * 128
    max_adv = 1
    max_ink = 1
    min_y = raw_fh
    max_y = 0

    for c in range(first, last + 1):
        if c == 32 or c in unused:
            continue
        ch = symbols.get(c, chr(c))
        raw_adv = max(1, int(round(font.getlength(ch))))
        adv = max(1, raw_adv + tracking)
        if max_fw is not None:
            adv = min(adv, max_fw + tracking)
        widths[c] = min(255, adv)
        max_adv = max(max_adv, raw_adv)
        bbox = font.getbbox(ch)
        if bbox:
            max_ink = max(max_ink, bbox[2] - bbox[0])
            min_y = min(min_y, max(0, bbox[1]))
            max_y = max(max_y, min(raw_fh, bbox[3]))

    # Space (ASCII 32) always has a clean positive advance
    widths[32] = min(255, max(1, space_w))

    if min_y >= max_y:
        min_y, max_y = 0, raw_fh

    fw = max(max_adv, max_ink)
    if max_fw is not None:
        fw = min(fw, max_fw)
    if fw & 1:
        fw += 1
    stride = fw // 2
    fh = max(1, max_y - min_y)
    ascent = max(1, raw_ascent - min_y)
    descent = max(0, fh - ascent)

    glyphs_bytes = bytearray()
    count = last - first + 1

    for c in range(first, last + 1):
        if c == 32 or c in unused:
            glyphs_bytes.extend(b"\x00" * (stride * fh))
            continue
        ch = symbols.get(c, chr(c))
        bbox = font.getbbox(ch)
        ink_w = (bbox[2] - bbox[0]) if bbox else fw
        full_w = max(fw, ink_w + 4)
        raw_img = Image.new("L", (full_w, raw_fh), 0)
        draw = ImageDraw.Draw(raw_img)
        y_off = -2 if (ch == '_' and bbox and bbox[3] - min_y >= ascent) else 0
        draw.text((0, y_off), ch, font=font, fill=255)
        cropped = raw_img.crop((0, min_y, full_w, min_y + fh))
        if ink_w > fw:
            # Condense extra-wide glyph (e.g. 'W' in 64/72/88px) to fit cell_w without clipping
            scaled = cropped.crop((0, 0, ink_w, fh)).resize((fw, fh), Image.Resampling.BILINEAR)
            img = scaled
        else:
            img = cropped.crop((0, 0, fw, fh))

        pix = img.load()
        for y in range(fh):
            for x in range(0, fw, 2):
                hi = (pix[x, y] * 15 + 127) // 255
                lo = (pix[x + 1, y] * 15 + 127) // 255 if x + 1 < fw else 0
                glyphs_bytes.append((hi << 4) | (lo & 0x0F))

    header = bytearray(148)
    header[0:128] = bytes(widths)
    struct.pack_into("<IIII", header, 0x80, 2, stride, fw, fh)
    struct.pack_into("<I", header, 0x90, base + 148)

    eve_blob = bytes(header) + bytes(glyphs_bytes)

    return {
        "spec": spec,
        "base": base,
        "ascent": ascent,
        "descent": descent,
        "fw": fw,
        "fh": fh,
        "stride": stride,
        "widths": widths,
        "header": header,
        "glyphs": glyphs_bytes,
        "eve_blob": eve_blob,
        "total_bytes": len(eve_blob),
        "count": count,
    }


def main():
    repo_root = Path(__file__).resolve().parent.parent
    out_dir = repo_root / "build" / "ui" / "fonts"
    out_dir.mkdir(parents=True, exist_ok=True)
    ui_dir = repo_root / "ui"
    ui_dir.mkdir(parents=True, exist_ok=True)

    real = {}
    cur_base = 0x000000
    total_ram_g = 0

    print("Generating the four-face set (BT_9, BT_18, BT_40, BT_72; the rest "
          "are aliases)...")
    for spec in FONT_SPECS:
        if spec["name"] in ALIASES:
            continue
        cur_base = (cur_base + 3) & ~3
        res = render_font(spec, cur_base, repo_root)
        real[spec["name"]] = res
        eve_path = out_dir / f"{spec['name']}.eve"
        eve_path.write_bytes(res["eve_blob"])
        total_ram_g += res["total_bytes"]
        end_addr = cur_base + res["total_bytes"]
        print(f"  {spec['name']:8s} (h={spec['handle']:2d}, {spec['size']:2d}px): "
              f"{res['total_bytes']:6d} B (cell {res['fw']:2d}x{res['fh']:2d}, "
              f"ascent {res['ascent']:2d}, stride {res['stride']:2d}, "
              f"glyphs {res['count']:2d} [{spec['first']}..{spec['last']}], "
              f"RAM_G 0x{cur_base:06X}..0x{end_addr:06X})")
        cur_base = end_addr

    results = []
    for spec in FONT_SPECS:
        name = spec["name"]
        target = ALIASES.get(name)
        if target is None:
            res = real[name]
        else:
            base = real[target]
            res = dict(base)
            res["spec"] = spec
            res["alias_of"] = target
            res["face_spec"] = base["spec"]
        results.append(res)
        if target is not None:
            print(f"  {name:8s} -> {target:8s} (no glyph data)")

    assert cur_base <= 0x0B8000, f"Text fonts overflow the font area: 0x{cur_base:06X} > 0x0B8000"
    print(f"Total text font memory: {total_ram_g:,} B ({total_ram_g / 1024:.1f} KiB), "
          f"end 0x{cur_base:06X} (< 0x0B8000 font area end, < 0x0BF074 limit)\n")

    # Generate ui/fonts.h
    header_path = ui_dir / "fonts.h"
    with open(header_path, "w", encoding="utf-8") as f:
        f.write("/* Auto-generated by tools/mkfont.py - DO NOT EDIT MANUALLY */\n")
        f.write("#pragma once\n\n")
        f.write("#include <stdint.h>\n")
        f.write("#include <stddef.h>\n\n")
        f.write("typedef enum {\n")
        for i, spec in enumerate(FONT_SPECS):
            f.write(f"    {spec['id']} = {i},\n")
        f.write(f"    UI_FONT_COUNT = {len(FONT_SPECS)},\n\n")
        f.write("    /* Role & legacy aliases (same font table on host and board) */\n")
        f.write("    UI_FONT_LABEL      = UI_FONT_BT_9,\n")
        f.write("    UI_FONT_VALUE      = UI_FONT_LEG_11,\n")
        f.write("    UI_FONT_HEAD       = UI_FONT_BT_13,\n")
        f.write("    UI_FONT_BIG        = UI_FONT_BT_18,\n")
        f.write("    UI_FONT_KNOB       = UI_FONT_BT_18,\n")
        f.write("    UI_FONT_DISPLAY_48 = UI_FONT_BT_48,\n")
        f.write("    UI_FONT_DISPLAY_76 = UI_FONT_BT_72,\n")
        f.write("    UI_FONT_BT_NAME    = UI_FONT_BT_72,\n")
        f.write("    UI_FONT_BT_HERO    = UI_FONT_BT_88\n")
        f.write("} ui_font_id_t;\n\n")
        f.write("/* Boot staging buffer for one font block (apps/composer/core/app_screen.c\n")
        f.write(" * inflates each font here, then uploads it to RAM_G).  Only the four\n")
        f.write(" * live faces carry data now; BT_72 is the largest at 122,809 B.\n")
        f.write(" * tests/test_font_packed.c checks this against every face. */\n")
        f.write("#define UI_FONT_STAGE_BYTES 147456u\n\n")
        f.write('/* Bitmap handles: text fonts use handles 1..11 (handle 15 is' + "\n")
        f.write(' * coprocessor scratch; ROM fonts 16..31 stay untouched for libplay screens).' + "\n")
        f.write(" * RAM_G rule: the fonts start at 0x000000 and so overlap libplay's video frame" + "\n")
        f.write(' * area (0x10000..0x4F3FF). The composer never uses hal_video, so this is OK;' + "\n")
        f.write(' * do not enable hal_video in an image that loads these fonts. */' + "\n")
        f.write("typedef struct {\n")
        f.write("    const char *name;\n")
        f.write("    uint8_t handle;\n")
        f.write("    uint32_t ram_g_base;\n")
        f.write("    int size;\n")
        f.write("    int cell_w;\n")
        f.write("    int cell_h;\n")
        f.write("    int ascent;\n")
        f.write("    int stride;\n")
        f.write("    int first_char;\n")
        f.write("    int last_char;\n")
        f.write("    size_t total_bytes;\n")
        f.write("    const uint8_t *widths;\n")
        f.write("    const uint8_t *header;\n")
        f.write("    const uint8_t *glyphs;\n")
        f.write("} ui_font_t;\n\n")
        f.write("/* Board builds use raw-DEFLATE font payloads instead of the full\n")
        f.write(" * glyph arrays, and inflate each one at boot.  The host table in\n")
        f.write(" * ui/fonts_data.c does not define ui_font_packed. */\n")
        f.write("typedef struct {\n")
        f.write("    const uint8_t *data;\n")
        f.write("    uint32_t data_bytes;\n")
        f.write("    uint32_t raw_bytes;\n")
        f.write("    uint32_t crc32;      /* zlib CRC-32 of the inflated glyphs */\n")
        f.write("} ui_font_packed_t;\n\n")
        f.write("/* FLASH B: the display faces share this glyph set. */\n")
        f.write(f"#define UI_FONT_DISPLAY_CODE_COUNT {len(_D["bt_72"])}\n")
        f.write("extern const uint16_t ui_font_display_codes[UI_FONT_DISPLAY_CODE_COUNT];\n\n")
        f.write("extern const ui_font_t ui_fonts[UI_FONT_COUNT];\n")
        f.write("extern const ui_font_packed_t ui_font_packed[UI_FONT_COUNT];\n\n")
        f.write("int gfx_text_w(int font_id, const char *s);\n")
        f.write("int gfx_text_w_track(int font_id, const char *s, int tracking_px);\n")
        f.write("int ui_font_decode_utf8(const char **ps);\n")
        f.write("int ui_font_remap_char(int font_id, int c);\n")
        f.write("int ui_font_encode(int font_id, const char *s, char *out, int max);\n")
        f.write("/* FLASH B: only BT_9, BT_18, BT_40 and BT_72 have glyph data.\n")
        f.write(" * ui_font_face() maps every legacy id to the face it draws with;\n")
        f.write(" * ui_font_fit() is the measured exception: 64 px text may draw at\n")
        f.write(" * 72 px when it still fits max_w, 13 px text at 18 px likewise. */\n")
        f.write("int ui_font_face(int font_id);\n")
        f.write("int ui_font_fit(int font_id, const char *text, int max_w);\n")

    # Generate ui/fonts_data.c
    data_path = ui_dir / "fonts_data.c"
    with open(data_path, "w", encoding="utf-8") as f:
        f.write("/* Auto-generated by tools/mkfont.py - DO NOT EDIT MANUALLY */\n")
        f.write('#include "ui/fonts.h"\n\n')

        for res in results:
            spec = res["spec"]
            name = spec["name"]
            if res.get("alias_of"):
                continue
            f.write(f"static const uint8_t font_{name}_widths[128] = {{\n    ")
            for i, w in enumerate(res["widths"]):
                f.write(f"{w},")
                if (i + 1) % 16 == 0 and i < 127:
                    f.write("\n    ")
                else:
                    f.write(" ")
            f.write("\n};\n\n")

            f.write(f"static const uint8_t font_{name}_header[148] = {{\n    ")
            for i, b in enumerate(res["header"]):
                f.write(f"0x{b:02X},")
                if (i + 1) % 16 == 0 and i < 147:
                    f.write("\n    ")
                else:
                    f.write(" ")
            f.write("\n};\n\n")

            ref = spec.get("glyph_ref", name)
            if ref == name:
                f.write(f"static const uint8_t font_{name}_glyphs[{len(res['glyphs'])}] = {{\n    ")
                for i, b in enumerate(res["glyphs"]):
                    f.write(f"0x{b:02X},")
                    if (i + 1) % 16 == 0 and i < len(res["glyphs"]) - 1:
                        f.write("\n    ")
                    else:
                        f.write(" ")
                f.write("\n};\n\n")

        f.write("const ui_font_t ui_fonts[UI_FONT_COUNT] = {\n")
        for res in results:
            spec = res["spec"]
            name = spec["name"]
            face = res.get("face_spec", spec)
            ref = res.get("alias_of", spec.get("glyph_ref", name))
            f.write("    {\n")
            f.write(f'        .name = "{name}",\n')
            f.write(f"        .handle = {face['handle']},\n")
            f.write(f"        .ram_g_base = 0x{res['base']:08X}u,\n")
            f.write(f"        .size = {face['size']},\n")
            f.write(f"        .cell_w = {res['fw']},\n")
            f.write(f"        .cell_h = {res['fh']},\n")
            f.write(f"        .ascent = {res['ascent']},\n")
            f.write(f"        .stride = {res['stride']},\n")
            f.write(f"        .first_char = {face['first']},\n")
            f.write(f"        .last_char = {face['last']},\n")
            f.write(f"        .total_bytes = {res['total_bytes']},\n")
            f.write(f"        .widths = font_{ref}_widths,\n")
            f.write(f"        .header = font_{ref}_header,\n")
            f.write(f"        .glyphs = font_{ref}_glyphs,\n")
            f.write("    },\n")
        f.write("};\n\n")

        f.write("""int ui_font_decode_utf8(const char **ps) {
    const unsigned char *s = (const unsigned char *)*ps;
    if (!*s) return 0;
    if (*s < 0x80) {
        unsigned char c = *s;
        (*ps)++;
        /* Codes reserved for symbols must not appear literally in UI text. */
        if (c == 0x24 || c == 0x3B || c == 0x40 || c == 0x5B || c == 0x5C || c == 0x5D || c == 0x5E || c == 0x60 || c == 0x7F) return -1;
        if (c < 0x20) return -1;
        return c;
    }
    if (s[0] == 0xE2 && s[1] == 0x96 && s[2] == 0xA0) { /* U+25A0 ■ */
        *ps += 3;
        return 0x24;
    }
    if (s[0] == 0xE2 && s[1] == 0x88 && s[2] == 0x9E) { /* U+221E ∞ */
        *ps += 3;
        return 0x40;
    }
    if (s[0] == 0xE2 && s[1] == 0x80 && s[2] == 0x94) { /* U+2014 — */
        *ps += 3;
        return 0x5C;
    }
    if (s[0] == 0xE2 && s[1] == 0x86 && s[2] == 0x91) { /* U+2191 ↑ */
        *ps += 3;
        return 0x5B;
    }
    if (s[0] == 0xE2 && s[1] == 0x86 && s[2] == 0x93) { /* U+2193 ↓ */
        *ps += 3;
        return 0x5D;
    }
    if (s[0] == 0xE2 && s[1] == 0x86 && s[2] == 0x92) { /* U+2192 → */
        *ps += 3;
        return 0x5E;
    }
    if (s[0] == 0xC2 && s[1] == 0xB7) { /* U+00B7 · */
        *ps += 2;
        return 0x60;
    }
    if (s[0] == 0xC2 && s[1] == 0xB1) { /* U+00B1 ± */
        *ps += 2;
        return 0x7F;
    }
    if (s[0] == 0xE2 && s[1] == 0x80 && s[2] == 0x93) { /* U+2013 – -> - */
        *ps += 3;
        return 0x2D;
    }
    if (s[0] == 0xE2 && s[1] == 0x88 && s[2] == 0x92) { /* U+2212 − -> - */
        *ps += 3;
        return 0x2D;
    }
    if (s[0] == 0xC3 && s[1] == 0x97) { /* U+00D7 × -> 0x3B (';' slot holds '×' in all fonts) */
        *ps += 2;
        return 0x3B;
    }
    if (s[0] == 0xC2 && s[1] == 0xB0) { /* U+00B0 ° -> o */
        *ps += 2;
        return 0x6F;
    }
    if (s[0] == 0xE2 && s[1] == 0x99 && s[2] == 0xAD) { /* U+266D ♭ -> b */
        *ps += 3;
        return 0x62;
    }
    if (s[0] == 0xE2 && s[1] == 0x80 && s[2] == 0x99) { /* U+2019 ’ -> ' */
        *ps += 3;
        return 0x27;
    }
    /* Fallback multi-byte skip */
    if ((s[0] & 0xE0) == 0xC0) *ps += 2;
    else if ((s[0] & 0xF0) == 0xE0) *ps += 3;
    else if ((s[0] & 0xF8) == 0xF0) *ps += 4;
    else (*ps)++;
    return -1;
}

int ui_font_remap_char(int font_id, int c) {
    if (c < 0) return c;
    if (font_id >= UI_FONT_BT_40 && font_id <= UI_FONT_BT_88) {
        /* Lowercase unit suffixes in display/hero fonts (40..88 px) */
        if (c == 'd') return 0x26;
        if (c == 'k') return 0x3C;
        if (c == 's') return 0x3E;
    }
    return c;
}

/* Encode a UTF-8 UI string into the single-byte codes EVE draws with this
 * font.  Characters outside the font become '?' if the font has it, else
 * they are dropped.  Returns the output length (excluding the NUL). */
int ui_font_encode(int font_id, const char *s, char *out, int max) {
    int n = 0;
    if (!out || max <= 0) return 0;
    out[0] = 0;
    if (font_id < 0 || font_id >= UI_FONT_COUNT || !s) return 0;
    font_id = ui_font_face(font_id);
    const ui_font_t *f = &ui_fonts[font_id];
    while (*s && n < max - 1) {
        int c = ui_font_remap_char(font_id, ui_font_decode_utf8(&s));
        if (c < f->first_char || c > f->last_char || f->widths[c] == 0) {
            if (0x3F >= f->first_char && 0x3F <= f->last_char && f->widths[0x3F] > 0) c = 0x3F;
            else continue;
        }
        out[n++] = (char)c;
    }
    out[n] = 0;
    return n;
}

/* Host and board use the EXACT same per-glyph advance table (f->widths[c],
 * which matches EVE's CMD_TEXT metric block header[0..127]).  tracking_px
 * is ignored so no host-only layout path can diverge from the board. */
int gfx_text_w(int font_id, const char *s) {
    if (font_id < 0 || font_id >= UI_FONT_COUNT || !s) return 0;
    font_id = ui_font_face(font_id);
    const ui_font_t *f = &ui_fonts[font_id];
    int w = 0;
    char enc[96];
    ui_font_encode(font_id, s, enc, (int)sizeof enc);
    for (int i = 0; enc[i]; i++) {
        int c = (unsigned char)enc[i];
        if (c >= 0 && c < 128) {
            w += f->widths[c];
        }
    }
    return w;
}

int gfx_text_w_track(int font_id, const char *s, int tracking_px) {
    (void)tracking_px;
    return gfx_text_w(font_id, s);
}

/* FLASH B: one face per size class.  BT_9, BT_18, BT_40 and BT_72 carry
 * glyph data; every other id is an alias entry in the table above (same
 * handle, widths and payload) and maps down to its face here.  The one
 * measured exception is 64 px: a call site that knows its slot width asks
 * ui_font_fit() to keep the 72 px hero when the text fits, else 40 px. */
static const uint8_t ui_font_face_of[UI_FONT_COUNT] = {
    UI_FONT_BT_9,  UI_FONT_BT_9,  UI_FONT_BT_9,  UI_FONT_BT_9,
    UI_FONT_BT_18, UI_FONT_BT_18, UI_FONT_BT_40, UI_FONT_BT_40,
    UI_FONT_BT_40, UI_FONT_BT_72, UI_FONT_BT_72, UI_FONT_BT_9,
};

int ui_font_face(int font_id) {
    if (font_id < 0 || font_id >= UI_FONT_COUNT) return font_id;
    return ui_font_face_of[font_id];
}

int ui_font_fit(int font_id, const char *text, int max_w) {
    if (font_id == UI_FONT_BT_64) {
        if (text && gfx_text_w(UI_FONT_BT_72, text) <= max_w)
            return UI_FONT_BT_72;
        return UI_FONT_BT_40;
    }
    if (font_id == UI_FONT_BT_13) {
        if (text && gfx_text_w(UI_FONT_BT_18, text) <= max_w)
            return UI_FONT_BT_18;
        return UI_FONT_BT_9;
    }
    return ui_font_face(font_id);
}
""")

    # Generate ui/fonts_compressed.c: same metadata and width tables as the
    # host file, but each glyph payload is raw DEFLATE (no zlib header).
    # Aliased faces carry no payload of their own; their table entry points at
    # the face they draw with, so only four text payloads stay in flash.
    zseen = {}
    for res in results:
        if res.get("alias_of"):
            continue
        co = zlib.compressobj(9, zlib.DEFLATED, -15)
        z = co.compress(bytes(res["glyphs"])) + co.flush()
        assert zlib.decompress(z, -15) == bytes(res["glyphs"])
        key = bytes(z)
        if key in zseen:
            res["zglyphs"] = None
            res["zglyphs_name"], res["zglyphs_len"] = zseen[key]
        else:
            zseen[key] = (res["spec"]["name"], len(z))
            res["zglyphs"] = z
            res["zglyphs_name"] = res["spec"]["name"]
            res["zglyphs_len"] = len(z)

    for res in results:
        target = res.get("alias_of")
        if not target:
            continue
        tres = real[target]
        res["zglyphs"] = None
        res["zglyphs_name"] = tres["zglyphs_name"]
        res["zglyphs_len"] = tres["zglyphs_len"]

    comp_path = ui_dir / "fonts_compressed.c"
    raw_text = data_path.read_text(encoding="utf-8")
    common = raw_text[raw_text.index("int ui_font_decode_utf8"):]
    with open(comp_path, "w", encoding="utf-8") as f:
        f.write("/* Auto-generated by tools/mkfont.py - DO NOT EDIT MANUALLY */\n")
        f.write("/* Board table: glyph payloads are raw DEFLATE streams, inflated by\n")
        f.write(" * puff() into g_ui_font_block at boot.  The host table in\n")
        f.write(" * ui/fonts_data.c keeps the uncompressed glyph arrays. */\n")
        f.write('#include "ui/fonts.h"\n\n')

        for res in results:
            spec = res["spec"]
            name = spec["name"]
            if res.get("alias_of"):
                continue
            f.write(f"static const uint8_t font_{name}_widths[128] = {{\n    ")
            for i, w in enumerate(res["widths"]):
                f.write(f"{w},")
                if (i + 1) % 16 == 0 and i < 127:
                    f.write("\n    ")
                else:
                    f.write(" ")
            f.write("\n};\n\n")

            f.write(f"static const uint8_t font_{name}_header[148] = {{\n    ")
            for i, b in enumerate(res["header"]):
                f.write(f"0x{b:02X},")
                if (i + 1) % 16 == 0 and i < 147:
                    f.write("\n    ")
                else:
                    f.write(" ")
            f.write("\n};\n\n")

            z = res["zglyphs"]
            if z is not None:
                f.write(f"static const uint8_t font_{name}_zglyphs[{len(z)}] = {{\n    ")
                for i, b in enumerate(z):
                    f.write(f"0x{b:02X},")
                    if (i + 1) % 16 == 0 and i < len(z) - 1:
                        f.write("\n    ")
                    else:
                        f.write(" ")
                f.write("\n};\n\n")

        f.write("const ui_font_t ui_fonts[UI_FONT_COUNT] = {\n")
        for res in results:
            spec = res["spec"]
            name = spec["name"]
            face = res.get("face_spec", spec)
            ref = res.get("alias_of", name)
            f.write("    {\n")
            f.write(f'        .name = "{name}",\n')
            f.write(f"        .handle = {face['handle']},\n")
            f.write(f"        .ram_g_base = 0x{res['base']:08X}u,\n")
            f.write(f"        .size = {face['size']},\n")
            f.write(f"        .cell_w = {res['fw']},\n")
            f.write(f"        .cell_h = {res['fh']},\n")
            f.write(f"        .ascent = {res['ascent']},\n")
            f.write(f"        .stride = {res['stride']},\n")
            f.write(f"        .first_char = {face['first']},\n")
            f.write(f"        .last_char = {face['last']},\n")
            f.write(f"        .total_bytes = {res['total_bytes']},\n")
            f.write(f"        .widths = font_{ref}_widths,\n")
            f.write(f"        .header = font_{ref}_header,\n")
            f.write("        .glyphs = 0,\n")
            f.write("    },\n")
        f.write("};\n\n")

        f.write("const ui_font_packed_t ui_font_packed[UI_FONT_COUNT] = {\n")
        for res in results:
            name = res["zglyphs_name"]
            crc = zlib.crc32(bytes(res["glyphs"])) & 0xFFFFFFFF
            f.write(f"    {{ font_{name}_zglyphs, "
                    f"{res['zglyphs_len']}, {len(res['glyphs'])}, "
                    f"0x{crc:08X}u }},\n")
        f.write("};\n\n")

        f.write(common)

    # FLASH A: the exact used-code table, for tests/test_font_cover.c.
    charset_path = ui_dir / "font_charset.h"
    with open(charset_path, "w", encoding="utf-8") as f:
        f.write("/* Auto-generated by tools/mkfont.py - DO NOT EDIT MANUALLY */\n")
        f.write("#pragma once\n#include <stdint.h>\n\n")
        f.write("#define UI_FONT_USED_MAX 128\n")
        f.write("static const uint16_t ui_font_used_codes[UI_FONT_COUNT]"
                "[UI_FONT_USED_MAX] = {\n")
        counts = []
        by_name = {s["name"]: s for s in FONT_SPECS}
        for spec in FONT_SPECS:
            name = spec["name"]
            target = ALIASES.get(name)
            if target:
                face = by_name[target]
                codes = _D.get(target) or list(range(face["first"],
                                                    face["last"] + 1))
            elif name in _D:
                codes = _D[name]
            else:
                codes = list(range(spec["first"], spec["last"] + 1))
            counts.append(len(codes))
            f.write("    { " + ", ".join(str(c) for c in codes) + " },\n")
        f.write("};\n")
        f.write("static const uint8_t ui_font_used_count[UI_FONT_COUNT] = { "
                + ", ".join(str(c) for c in counts) + " };\n")
    print(f"Generated {charset_path}")

    print(f"Wrote {header_path}, {data_path} and {comp_path}")


if __name__ == "__main__":
    main()
