# Third-party notices

Moth is MIT-licensed (see [`LICENSE`](LICENSE)).  It includes the following
third-party material under its own licence.

## Inter Tight font

- Files: `tools/fonts/InterTight-*.ttf`, and the glyph data generated from them
  by `tools/mkfont.py` (`ui/fonts_data.c`, `ui/fonts_compressed.c`).
- Copyright 2022 The Inter Project Authors (https://github.com/rsms/inter-tight).
- Licence: SIL Open Font License 1.1, full text in
  [`licenses/OFL.txt`](licenses/OFL.txt).

## puff (DEFLATE decoder)

- Files: `ui/puff.c`, `ui/puff.h`.
- Copyright (C) 2002-2013 Mark Adler.  From zlib's `contrib/puff`, version 2.3.
- Licence: the zlib licence, reproduced in `ui/puff.h`.
- This is an altered version: `setjmp()`/`longjmp()` are replaced with GCC's
  `__builtin_setjmp()`/`__builtin_longjmp()` (see the note in `ui/puff.c`).

## SDK

`sdk/` is the separate moth-sdk project (MIT).  Its own third-party notices
are in `sdk/THIRD_PARTY.md`.
