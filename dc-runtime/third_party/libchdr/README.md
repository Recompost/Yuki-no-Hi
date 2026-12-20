# libchdr (vendored)

Reads MAME's CHD disc images for `runtime/src/discimg.c` (the game reads the
player's .chd in place) and `tools/setup` (the installer's disc check).

- Upstream: https://github.com/rtissera/libchdr, commit
  `72db197125ab29f1ef3bec4066884ec0e10851c8` (2026-11-28).
- Licence: BSD-3-Clause, `LICENSE.txt` (Copyright Romain Tisserand).
- Kept: `include/`, `src/` (less the C++ micro-flac backend), and the
  decoders it uses, with their upstream directory names:

| Directory | What | Licence |
|---|---|---|
| `deps/lzma-26.02` | LZMA SDK 26.02, the decoder only (`LzmaDec.c`; no assembly) | public domain (`deps/lzma-26.02/LICENSE`) |
| `deps/miniz-3.1.2` | miniz 3.1.2 (inflate for the zlib codecs; `tools/setup` also reads zip files with it) | public domain (Unlicense) plus MIT for the later parts (Copyright 2013-2014 RAD Game Tools and Valve Software; 2010-2014 Rich Geldreich and Tenacious Software LLC), see the headers of `miniz.h` / `miniz.c` |
| `deps/zstd-1.6.0` | Zstandard 1.6.0, the single-file decoder `zstddeclib.c` | BSD-3-Clause or GPL-2.0, at our choice: **BSD-3-Clause** (header of `zstddeclib.c`; the BSD text from upstream's root `LICENSE` added as `deps/zstd-1.6.0/LICENSE`) |
| `include/dr_libs/dr_flac.h` | dr_flac (FLAC decoder for CD audio hunks) | public domain (Unlicense) or MIT-0, at our choice (end of the file) |

- Left out: upstream's CMake files, tests, `contrib/`, the assembly decoder
  and the micro-flac backend (Apache-2.0, C++, fetched at build time upstream).
  `libchdr.cmake` here is our own list of sources and options
  (`WANT_RAW_DATA_SECTOR`, `WANT_SUBCODE` and `VERIFY_BLOCK_CRC` on, as
  upstream's defaults).
- No source file was changed.
