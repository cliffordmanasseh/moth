#!/usr/bin/env python3
"""Generate the 65-point tanh LUT used by the FX DRIVE insert.

The table is tanh(i / 16) for i = 0..64, covering |x| in [0, 4].
Run from the repository root; paste the output into fx/inserts/ins_formant.c or
use --write to update the marked block.
"""
import math
import pathlib
import re
import sys

BEGIN = "/* TANH LUT BEGIN */"
END = "/* TANH LUT END */"


def block() -> str:
    lines = [BEGIN, "    static const float lut[65] = {"]
    for start in range(0, 65, 8):
        chunk = [f"{math.tanh(i / 16.0):.6f}f" for i in range(start, min(start + 8, 65))]
        lines.append("        " + ", ".join(chunk) + ("," if start + 8 < 65 else ""))
    lines.append("    };")
    lines.append(END)
    return "\n".join(lines)


def main() -> int:
    text = block()
    if len(sys.argv) > 1 and sys.argv[1] == "--write":
        path = pathlib.Path("fx/inserts/ins_formant.c")
        src = path.read_text()
        new = re.sub(re.escape(BEGIN) + r".*?" + re.escape(END), text, src, flags=re.S)
        if new == src and BEGIN not in src:
            print("markers not found", file=sys.stderr)
            return 1
        path.write_text(new)
        return 0
    print(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
