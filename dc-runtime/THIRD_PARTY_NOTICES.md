# Third-party notices

STILLBLEED's own code is under the MIT licence ([LICENSE](LICENSE),
Copyright (c) 2026 Recompost). This file lists everything else: code from other
projects that is in this repository or linked into the game, what the planned
release bundle will add, and the projects and documents that were used only as
references.

No game data, BIOS or firmware is part of this project; see
[DISCLAIMER.md](DISCLAIMER.md).

The setup and launcher icon (`tools/setup/setup.ico`, from
`tools/setup/setup_icon.png`) is the project owner's own artwork; it is not
derived from the game.

## Summary

| Component | Where | Licence | Status |
|---|---|---|---|
| IllbleedRecomp (DCRecomp) | ported into `runtime/src`, `runtime/include`, `runtime/shaders` | MIT | in the tree, linked |
| BlueStingerRecomp (DCRecomp) | ported into `runtime/src/pvr_vk.c`, `runtime/shaders` | MIT | in the tree, linked |
| Dear ImGui 1.91.9b | `third_party/imgui` | MIT | in the tree, linked |
| stb_rect_pack, stb_textedit, stb_truetype (inside Dear ImGui) | `third_party/imgui/imstb_*.h` | MIT or public domain (Unlicense), at our choice: MIT | in the tree, linked |
| ProggyClean font (embedded in Dear ImGui) | `third_party/imgui/imgui_draw.cpp` | MIT | in the tree, linked |
| Vulkan-Headers (Khronos) | `third_party/vulkan` | Apache-2.0 OR MIT: used under MIT | in the tree, headers only |
| sh4_fpu_approx | `third_party/sh4_fpu_approx` | MIT | in the tree, compiled in (derived code in `runtime/include/sh4_fpu_fast.h`) |
| font8x8 | `tools/dc_timing_probe/dclib/font8x8_basic.s` | public domain | in the tree, only in the hardware probe discs, not in the game |
| QR Code generator (Project Nayuki), followed by a re-implementation | `tools/dc_timing_probe/qrgen.py`, `tools/dc_timing_probe/dclib/qr.s` | MIT | in the tree, only in the hardware probe discs and their tools, not in the game |
| libchdr (CHD disc images) | `third_party/libchdr` | BSD-3-Clause | in the tree, linked (game and installer) |
| LZMA SDK 26.02 decoder (inside libchdr) | `third_party/libchdr/deps/lzma-26.02` | public domain | in the tree, linked |
| miniz 3.1.2 (inside libchdr) | `third_party/libchdr/deps/miniz-3.1.2` (also the installer's zip reader, `tools/setup/miniz_setup.c`) | public domain + MIT | in the tree, linked (game and installer) |
| Zstandard 1.6.0 decoder (inside libchdr) | `third_party/libchdr/deps/zstd-1.6.0` | BSD-3-Clause (dual BSD/GPL-2.0, used under BSD) | in the tree, linked |
| dr_flac (inside libchdr) | `third_party/libchdr/include/dr_libs` | public domain or MIT-0 | in the tree, linked |
| llvm-mingw toolchain (trimmed) | downloaded by the installer, not shipped | Apache-2.0 WITH LLVM-exception, plus the licences of its parts | used on the player's computer |
| LLVM runtime parts and mingw-w64 runtime (inside llvm-mingw) | linked into the shipped `STILLBLEED.exe`, `stillbleed-setup.exe` and the prebuilt runtime, and into the player's build | Apache-2.0 WITH LLVM-exception; ZPL-2.1 and other permissive licences | in shipped binaries |
| CPython 3.11.9 embeddable | release package `setup/python` | PSF License 2.0 (+ parts, in its `LICENSE.txt`) | shipped unchanged |
| Segoe UI (Windows font) | read at run time from the player's Windows | Microsoft | **not** shipped |
| Vulkan loader (`vulkan-1.dll`) | comes with the GPU driver, opened at run time | Apache-2.0 | **not** shipped |

Nothing under the GPL or LGPL is in this repository or linked into the game.
GPL programs (Flycast, GD MENU Card Manager) were used only as separate tools or
as behaviour references, as listed under "References" below.

---

## IllbleedRecomp

From DCRecomp's IllbleedRecomp (https://github.com/DCRecomp/IllbleedRecomp).

Parts of the AICA sound emulation are ported to C from IllbleedRecomp
(`legacy/aica/arm7.cpp`, `aica.cpp`, `aica_voice.cpp`):

- `runtime/src/arm7.c`, `runtime/src/arm7_exec.h`, `runtime/include/arm7.h`: ARM7 interpreter
- `runtime/src/aica.c`: AICA register model, interrupt latching, timers, mixer
- `runtime/src/aica_voice.c`, `runtime/src/aica_voice.h`: voice synthesis (formats, envelope, filter, levels)

Parts of the PowerVR2 graphics are ported to C from IllbleedRecomp
(`legacy/pvr/pvr_ta.cpp`, `legacy/pvr/pvr_render.cpp`, the YUV converter in
`legacy/boot/boot_bus.cpp`, and the render list design of
`native/include/ib/render_list.hpp`):

- `runtime/src/pvr_ta.c`: TA parameter decoder, YUV converter
- `runtime/src/pvr_rlist.c`, `runtime/include/pvr.h`: texture decoding and cache, background plane, render list
- `runtime/src/pvr_soft.c`: software rasteriser (shading, fog, blending, sampling)
- `runtime/src/pvr_render.c`: framebuffer write and scan-out

The Vulkan backend is ported to C / GLSL from IllbleedRecomp
(`native/vulkan_backend.cpp`, `native/vulkan_present.cpp`,
`native/vk_loader.cpp`, `native/shaders/pvr.vert`, `native/shaders/pvr.frag`):

- `runtime/src/pvr_vk.c`: device and pipeline set-up, texture cache, readback, swapchain presentation
- `runtime/shaders/pvr_gpu.vert`, `runtime/shaders/pvr_gpu.frag` (and their SPIR-V in `runtime/src/pvr_vk_spv.h`): vertex transform and pixel shading; `runtime/shaders/pvr_mv.vert` / `pvr_mv.frag` build on them

A few hardware values are taken from IllbleedRecomp's Flycast-validated tests
(facts, no code): the GD-ROM DMA read timing in `runtime/src/hle.c` and the
register state at the jump to 1ST_READ.BIN in `runtime/src/main.c`.

All these parts are covered by IllbleedRecomp's licence:

```
MIT License

Copyright (c) 2026 Illbleed Recompiled

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

"Illbleed Recompiled" is the name of that project. STILLBLEED is a separate
project.

## BlueStingerRecomp

From DCRecomp's BlueStingerRecomp (https://github.com/DCRecomp/BlueStingerRecomp).

Per-pixel translucency sorting (used when the game turns on the PowerVR2's
per-pixel sort, ISP_FEED_CFG bit 0 = 0) is ported to C / GLSL from
BlueStingerRecomp (`native/render/vulkan/vk_device.cpp`,
`native/render/vulkan/shaders/pvr.frag` (its AUTOSORT path) and
`native/render/vulkan/shaders/resolve.comp`): per-pixel fragment lists built
by the translucent pass, a compute resolve that sorts and blends each list,
and regrowing the fragment buffer and drawing the frame again on overflow.

- `runtime/shaders/pvr_gpu.frag` (its `OIT` variant) and `runtime/shaders/pvr_oit_resolve.comp` (and their SPIR-V in `runtime/src/pvr_vk_spv.h`)
- `runtime/src/pvr_vk.c`: the list buffers, the list-building pipeline, the resolve pass and the overflow retry
- `runtime/src/pvr_soft.c`: the software reference of the same per-pixel order

Modifier volumes follow the volume model of BlueStingerRecomp
(`native/render/soft_raster` and `native/render/vulkan/shaders/volumes.comp`,
cheap shadow): per volume the parity of its triangles in front of the
stored depth, folded into an inside flag in volume order (inside-last:
or; outside-last: and-not), the affected visible colour scaled by
FPU_SHAD_SCALE. This was written for this project from that model (and the
KallistiOS documentation of the volume instructions and two-parameter
polygons); the translucent volumes, two-parameter polygons and the Vulkan
stencil implementation are this project's own.

- `runtime/src/pvr_soft.c`: modifier volumes in the software reference
- `runtime/src/pvr_vk.c`, `runtime/shaders/pvr_mv.vert`, `runtime/shaders/pvr_mv.frag`: the Vulkan implementation

Design only, no code copied: the Settings screen's confirm-or-revert step for
display changes (`runtime/src/overlay.cpp`) follows the model of
BlueStingerRecomp's settings menu (`app/settings_menu.h`).

```
MIT License

Copyright (c) 2026 Blue Stinger Recompiled contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Dear ImGui

The Settings screen and developer menu (`runtime/src/overlay.cpp`,
`overlay_vk.cpp`, `overlay_soft.cpp`) use Dear ImGui v1.91.9b, vendored
unmodified in `third_party/imgui` (core, `backends/imgui_impl_win32`,
`backends/imgui_impl_vulkan`), from https://github.com/ocornut/imgui:

```
The MIT License (MIT)

Copyright (c) 2014-2025 Omar Cornut

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### stb libraries (inside Dear ImGui)

`third_party/imgui/imstb_rectpack.h` (stb_rect_pack v1.01),
`imstb_textedit.h` (stb_textedit v1.14) and `imstb_truetype.h`
(stb_truetype v1.26) are Sean Barrett's stb libraries as shipped with Dear
ImGui. Each is offered under MIT or public domain (Unlicense); this project
uses them under the MIT alternative:

```
ALTERNATIVE A - MIT License
Copyright (c) 2017 Sean Barrett
Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:
The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### ProggyClean (inside Dear ImGui)

`third_party/imgui/imgui_draw.cpp` embeds the ProggyClean font, the menu's
fallback font when Windows' Segoe UI is not found. Its notice there reads
"Copyright (c) 2004, 2005 Tristan Grimmer; MIT license (see License.txt in
http://www.proggyfonts.net/index.php?menu=download)":

```
Copyright (c) 2004, 2005 Tristan Grimmer

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

Dear ImGui's `imgui_draw.cpp` also contains a table of Japanese kanji code
points that it attributes to Japanese government lists published under CC BY
4.0 (`GetGlyphRangesJapanese`). STILLBLEED does not call that function.

Segoe UI, the menu's normal font, is loaded at run time from the player's
Windows installation (`%WINDIR%\Fonts\segoeui.ttf`). It is not distributed with
this project.

## Vulkan headers (Khronos)

`third_party/vulkan/include` holds the Vulkan API headers (Vulkan-Headers,
header version 1.4.363, as vendored by IllbleedRecomp), Copyright 2014-2026 and
2015-2026 The Khronos Group Inc., `SPDX-License-Identifier: Apache-2.0 OR MIT`.
They are used under the MIT licence below; the upstream licence notice and the
Apache-2.0 text are kept next to them (`third_party/vulkan/LICENSE.md`,
`third_party/vulkan/Apache-2.0.txt`). The Vulkan loader (`vulkan-1.dll`) is
not distributed: it comes with the GPU driver and is opened at run time.

```
Copyright 2015-2026 The Khronos Group Inc.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## sh4_fpu_approx (bit-exact SH-4 FIPR / FTRV / FSCA / FSRRA)

`third_party/sh4_fpu_approx/sh4_fpu_approx.h`, vendored unmodified from
https://gist.github.com/skmp/4bd7b38149fc455978b5104201573236 (revision
29f17b48, 2026-11-20; write-up at https://drk.emudev.org/blog/sh4-fpu/), is
the reference for the runtime's FIPR, FTRV, FSCA and FSRRA
(`runtime/include/sh4.h`, `sh4_fpu_fast.h`, `runtime/src/helpers.c`), for
the difftest reference (`third_party/sh4_fpu_approx/sh4_fpu_approx.py`, a
Python port) and for probe disc 3's expected values
(`tools/dc_timing_probe/harness/probe3_expect.c`). `runtime/include/sh4_fpu_fast.h`
and the Python port are derived from it. The FSCA tables are checked against
the SHA-256s published by GeneralAtrox/sh4-fsca-rom (MIT; only the published
hashes are used). Licence:

```
The MIT License (MIT)

Copyright © 2026 Stefanos Kornilios Mitsis Poiitidis

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the “Software”), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED “AS IS”, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## libchdr and its decoders (CHD disc images)

`third_party/libchdr`, from https://github.com/rtissera/libchdr (commit
72db197, 2026-11-28), unmodified; `third_party/libchdr/README.md` lists what
was kept. Compiled into the runtime (`runtime/src/discimg.c` reads a .chd in
place) and into the installer (`tools/setup`).

```
Copyright Romain Tisserand
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:
    * Redistributions of source code must retain the above copyright
      notice, this list of conditions and the following disclaimer.
    * Redistributions in binary form must reproduce the above copyright
      notice, this list of conditions and the following disclaimer in the
      documentation and/or other materials provided with the distribution.
    * Neither the name of the <organization> nor the
      names of its contributors may be used to endorse or promote products
      derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL <COPYRIGHT HOLDER> BE LIABLE FOR ANY
DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

Its decoders, each under its own terms (full texts in the files named):

- **LZMA SDK 26.02** (Igor Pavlov), decoder only: public domain
  (`deps/lzma-26.02/LICENSE`).
- **miniz 3.1.2**: public domain (Unlicense) for Rich Geldreich's original;
  MIT for the later parts, Copyright 2013-2014 RAD Game Tools and Valve
  Software, Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC
  (`deps/miniz-3.1.2/miniz.c`, `miniz.h`).
- **Zstandard 1.6.0** decoder (Meta Platforms, Inc. and affiliates): dual
  BSD-3-Clause / GPL-2.0; used under **BSD-3-Clause** (`deps/zstd-1.6.0/zstddeclib.c`;
  the BSD text, which the source refers to but upstream keeps outside the
  single-file decoder, is in `deps/zstd-1.6.0/LICENSE` and below).
- **dr_flac** (David Reid): public domain (Unlicense) or MIT-0, at our choice
  (end of `include/dr_libs/dr_flac.h`).

miniz (also compiled into the installer as its zip reader,
`tools/setup/miniz_setup.c`), the MIT part:

```
Copyright 2013-2014 RAD Game Tools and Valve Software
Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC
All Rights Reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

Zstandard:

```
BSD License

For Zstandard software

Copyright (c) Meta Platforms, Inc. and affiliates. All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

 * Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

 * Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

 * Neither the name Facebook, nor Meta, nor the names of its contributors may
   be used to endorse or promote products derived from this software without
   specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

The LZMA SDK decoder and dr_flac (public domain / MIT-0) need no notice; they
are listed for completeness.

The test tool `tests/discimg/make_test_chd.py` (our own CHD writer, used to
test this path on a developer's own disc) uses only Python's standard library.

## font8x8 (hardware probe discs only)

`tools/dc_timing_probe/dclib/font8x8_basic.s` holds glyphs U+0020-U+007F from
font8x8 by Daniel Hepper (https://github.com/dhepper/font8x8), based on Marcel
Sondaar's font and the IBM public-domain VGA fonts. Licence: public domain. It is
used only by the homebrew test discs in `tools/dc_timing_probe`, not by the game.
The rest of `tools/dc_timing_probe` is this project's own MIT code (see its
README for the references it follows).

## QR Code generator by Project Nayuki (hardware probe discs only)

`tools/dc_timing_probe/qrgen.py` (table generator and reference encoder) and
`tools/dc_timing_probe/dclib/qr.s` (the SH-4 encoder on probe disc 5) follow
the algorithm of Project Nayuki's QR Code generator library
(https://www.nayuki.io/page/qr-code-generator-library): its error-correction
tables, Reed-Solomon divisor and remainder, function patterns, format and
version bits, codeword placement and masks. They are a re-implementation, not
a copy, and are used only by the homebrew test discs, not by the game. The
library's licence:

    Copyright (c) Project Nayuki. (MIT License)
    https://www.nayuki.io/page/qr-code-generator-library

    Permission is hereby granted, free of charge, to any person obtaining a copy of
    this software and associated documentation files (the "Software"), to deal in
    the Software without restriction, including without limitation the rights to
    use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
    the Software, and to permit persons to whom the Software is furnished to do so,
    subject to the following conditions:
    - The above copyright notice and this permission notice shall be included in
      all copies or substantial portions of the Software.
    - The Software is provided "as is", without warranty of any kind, express or
      implied, including but not limited to the warranties of merchantability,
      fitness for a particular purpose and noninfringement. In no event shall the
      authors or copyright holders be liable for any claim, damages or other
      liability, whether in an action of contract, tort or otherwise, arising from,
      out of or in connection with the Software or the use or other dealings in the
      Software.

`tools/dc_timing_probe/qr_decode5.py` (reads the disc's QR codes back from
photos) imports zxing-cpp (Apache-2.0) and Pillow (MIT-CMU) when it is run;
they are installed by whoever runs it, not shipped or copied here.

## Tools, tests and shaders

Everything else in the repository is this project's own MIT code: the
translator (`recomp/`), the tools (`tools/`, Python standard library only),
the tests (`tests/`, `runtime/tests`), the Ghidra scripts (`ghidra/scripts`)
and the shaders in `runtime/shaders` other than the ported parts named above
(`pvr_down.comp`, `pvr_present_down.comp` and `pvr_present_gamma.comp` are
written for this project; `pvr_mv.vert` / `pvr_mv.frag` are this project's
modifier-volume variants of the ported `pvr_gpu.vert` / `pvr_gpu.frag`, so
the IllbleedRecomp and BlueStingerRecomp notices above cover the parts they
share).
`runtime/src/aica_tables.inc` is numeric output of `tools/gen_aica_tables.c`
(the C library's pow/sin/cos values), not code from elsewhere.

---

## The release package and the compiler it downloads

The release (`tools/make_release.py`) lets each player build the game from
their own disc with `setup/stillbleed-setup.exe` (`tools/setup`). It contains
our own code and the parts listed above. It also contains, or fetches once on
first setup, the parts below. None of them is in the repository.

| Component | Licence | Notes |
|---|---|---|
| CPython 3.11.9 embeddable package (python.org, `python-3.11.9-embed-amd64.zip`, SHA-256 pinned in `tools/make_release.py`) | PSF License 2.0, plus the licences of its parts (OpenSSL Apache-2.0, libffi MIT, zlib, bzip2, expat, SQLite public domain, mpdecimal BSD-2): all in the package's own `LICENSE.txt` | Shipped unchanged in `setup/python`. It runs the translator (`recomp/`) on the player's computer. The package also holds Microsoft's Visual C++ runtime DLLs (`vcruntime140*.dll`) as python.org distributes them. |
| llvm-mingw 20261202 (https://github.com/mstorsjo/llvm-mingw), UCRT x86_64, trimmed: Clang, LLD, compiler-rt, libc++, libunwind | Apache-2.0 WITH LLVM-exception | Downloaded once by the installer (SHA-256 pinned in `tools/setup/setup.c`) and never shipped by us. The LLVM exception covers the runtime parts compiled into the player's build (libc++, libunwind, compiler-rt builtins). |
| mingw-w64 runtime, headers and winpthreads (inside llvm-mingw) | Zope Public License 2.1 for most of the runtime; some files public domain, MIT or BSD-style (`COPYING.MinGW-w64-runtime` in the bundle) | Linked into the player's build (C runtime start-up, import libraries), and into the release's own `STILLBLEED.exe`, `stillbleed-setup.exe` and prebuilt runtime, which make_release builds with the same pinned llvm-mingw. |
| GPL/LGPL tools of the upstream llvm-mingw bundle (make, gendef, widl, busybox) | GPL / LGPL | **Removed** from the trimmed bundle; none of them is needed to build. |

The installer uses neither CMake nor Ninja. RecompLauncher / Quiver is a
distribution channel with its own terms. The Microsoft Visual C++ build tools
and Windows SDK used for development builds (clang-cl) are not redistributed.

---

## References used for behaviour, facts or format rules only

No code from these was copied into this project. They are listed so the origin
of the knowledge is clear.

- **Flycast** (GPL-2.0): run as a separate, unmodified program; it is the
  comparison oracle (`tools/oracle`, `tools/dc_timing_probe/flycast_run2.py`)
  and a behaviour reference. No code copied or linked.
- **MAME** `src/devices/sound/aicadsp.cpp` (BSD-3-Clause; ElSemi, Deunan Knute,
  R. Belmont) and Neill Corlett's `yam.c` (Highly Theoretical): behaviour
  reference for the AICA DSP step semantics and the LFO waveforms.
  `runtime/src/aica_dsp.c` / `aica_dsp.h` and the key-rate scaling, LFO, pitch
  and filter changes in `runtime/src/aica_voice.c` were written for this
  project from these and from:
  - Yamaha/Sega, "AICA (FQ8005) Sound-block User's Manual" (AICA_E.pdf): DSP
    block diagram and pipeline delays, MPRO field definitions, memory access
    timing, ring buffer, the effective EG rate formula, the LFO frequency and
    depth tables, the Q formula; the FLV-to-cutoff table in `aica_voice.c` is
    read off the manual's cutoff graph;
  - Neill Corlett's AICA notes: MPRO bit layout, ring-buffer float format.
- **KallistiOS** (BSD-style): hardware register definitions, BIOS syscall
  selectors (`runtime/src/hle.c`), interrupt tables (`runtime/src/holly.c`) and
  the video mode register values and cable detection used by the probe discs
  (`tools/dc_timing_probe/dclib/video.s`). Values only.
- **reshaped/sonic-adventure-2** (decompilation of Sonic Adventure 2):
  its SDK sources and `config/1st_read/symbols.txt` / `splits.txt` are used,
  together with the user's own SA2 disc, to name the Katana SDK functions in
  Illbleed's executable (`tools/sigmatch.py`). Its tools, engine and tests are
  MIT (Copyright (c) 2026 Kyle Mayer); its README states that the rest of that
  repository, including `config/1st_read`, is not licensed, so its symbol
  and split files and the name list made from them are not in this
  repository (a few Katana SDK API names, such as `syFbrSwitchToFiber`,
  appear in hand-written comments to say what a function is): a developer
  regenerates the names locally from
  their own checkout into `analysis/local/` (gitignored), and they are
  optional (function names in `build-gen/functions.txt` and the oracle tools'
  output). The translator's entry points are `config/seeds.txt`, addresses
  only, found in Illbleed's own executable. No source code from the
  decompilation is in this repository.
- **Dreamcast SDK function names:** some comments name Dreamcast system library
  (Katana SDK) functions, such as `gdCiGetInterface` or `syFbrSwitchToFiber`, to
  say what a routine in the game's executable is. These names were identified
  from the game's own code and from public decompilation work (see above). No
  SDK material - headers, libraries, sample code or documentation - is
  included in this repository or in any release.
- **GD MENU Card Manager** (sonik-br, GPL-3.0) `GDromBuilder.cs`, itself derived
  from Feyris-Tan's gdidrop (BSD-2-Clause) and using DiscUtils (MIT): the disc
  layout rules that `tools/dc_timing_probe/dcdisc.py` re-implements for the
  probe discs. No code copied.
- **sh4zam** (MIT, Falco Girgis and contributors): reference for SH-4 FPU
  semantics; not used in the build.
- **Hitachi SH-4 software manual**: semantics for the translator and for the
  independent reference interpreter `tests/difftest/sh4interp.py`.
- **Ghidra** (Apache-2.0): the disassembler used during development;
  `ghidra/scripts` are this project's own scripts for it.

## Built on the player's computer, never distributed

These are produced locally from the player's own disc and are never part of
this repository or a release: the files extracted from the disc
(`extracted/`), the C translated from the game's executable (`build-gen/`), the
C translated from the game's sound driver (`build*/arm7x/`), the built
`illbleed.exe`, save files, save states and logs.
