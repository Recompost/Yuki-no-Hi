# Contributing to Yuki no Hi

Thanks for wanting to help. Yuki no Hi is an **unofficial fan project**: a
static recompilation of *D2* (Dreamcast, USA) for Windows, not affiliated with
or endorsed by WARP, SEGA or any other rights holder (see
[DISCLAIMER.md](/DISCLAIMER.md)). Its own code is under the MIT licence
([LICENSE](/LICENSE)); by contributing you agree that your contribution is
under the same licence.

## The rules (read these first)

1. **No game data, ever.** Not in commits, pull requests, issues or
   discussions: no disc images, no files extracted from the disc (`extracted/`),
   no translated C (`build-gen-d2/`, `build*/arm7x/`), no save states
   (`.ynhstate`), no memory-card images with game saves, no screenshots of
   game art committed to the repository, no BIOS or firmware. The
   `.gitignore` keeps the usual paths out; the release gate also scans every
   package for game-derived files. Everything in the repository must work on
   files the developer extracts from their **own** disc.
2. **No GPL or LGPL code**, and no code from projects without a licence.
   Only permissive licences (MIT, BSD, Apache-2.0, zlib, public domain and
   similar) may be used, and only **with attribution**: every piece of
   third-party code, ported or vendored, gets an entry in
   [THIRD_PARTY_NOTICES.md](/THIRD_PARTY_NOTICES.md) (what, where, the
   licence text) and a header in the file that names its origin. Vendored
   code goes under `third_party/` unmodified, with its licence file.
   GPL projects such as Flycast may be used **only** as separate programs or
   as behaviour references (Flycast is the black-box comparison oracle in
   `tools/oracle`): reading their documentation or running them is fine;
   copying, translating or closely paraphrasing their code is not.
   Unlicensed decompilations and symbol files stay on your machine
   (`analysis/local/`, `reference/`, both gitignored).
3. **Real hardware is the reference.** Where documentation, emulators and
   real Dreamcast behaviour disagree, the console wins. The measurements and
   the homebrew test discs are in [dc-runtime/docs/HARDWARE.md](/dc-runtime/docs/HARDWARE.md) and
   `dc-runtime/tools/dc_timing_probe`. A change to timing, the FPU, sound or graphics
   behaviour should say what it is based on (a probe-disc result, the
   hardware manual, an oracle capture) and must not undo a hardware-measured
   value without new hardware evidence.
4. **Say how you know.** A change that rests on something you found out about the
   hardware, the game or the translator says what it is and how it was checked,
   in the pull request and in a comment where the code depends on it.
5. **Guest state stays exact.** Options that change what the game does
   (assists, the free camera, widescreen, fast loading) must leave the game's
   own state bit-identical when they are off: the golden hashes check this.
   Enhancements are optional, and the Original preset stays as on the
   console.
6. **Privacy.** No personal data in commits or logs: no user names, home
   folders or e-mail addresses. Bug reports are redacted by the game; keep it
   that way.

## Building

From a Visual Studio 2022 x64 developer environment (clang-cl, CMake, Ninja, Python 3.11+):

```powershell
python -I tools/gdi_extract.py "<your disc 1>.gdi" extracted
python -I dc-runtime/recomp/recomp.py extracted/files/1ST_READ.BIN build-gen-d2 --game d2
cmake -S . -B build -G Ninja -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=Release -DGAME=d2 -DGEN_DIR="$PWD/build-gen-d2" -DARM7_DRIVER="$PWD/extracted/files/DOLPHIN.DRV"
cmake --build build
```

Run Python tools with `python -I` (isolated mode), as the docs and the
installer do.

## Tests that must pass

Before you open a pull request, in the `build` folder above (with
`extracted/` present, so no test is skipped):

```powershell
ctest --test-dir build --no-tests=error -j3            # unit tests, golden boot, save-state round trip, setup flow
python -I dc-runtime/tests/difftest/run_difftest.py --n 3000 --seed 1     # translator vs. the independent SH-4 interpreter
```

- **ctest** must report no failed test. A skipped one (exit 77) is not a pass.
- **golden** compares checkpoints of a fixed route from the boot with
  `tests/golden/`. Re-record (`--update`) only when the change is meant to
  change guest state, and say why in the pull request (`tools/golden.py`'s
  docstring says when that is legitimate).
- **difftest** must report 0 mismatches. A change to the translator or the
  FPU should also run it with `--cc both --mingw <llvm-mingw dir>`, as the
  release gate does.

Some tests need a save state or a report of your own and are skipped without
one; their comments in `CMakeLists.txt` say which.

## Reporting bugs

- **In the game, press F12** (or Settings > Help > Create bug report). It
  writes a report folder and a zip with a screenshot, the redacted log, system
  information, settings and the last minute of input. Settings > Help >
  **Open a bug report on GitHub** opens the issue form prefilled with your
  version and system; attach the zip there.
- Otherwise use the **Bug report** issue form
  (`.github/ISSUE_TEMPLATE/bug_report.yml`). Questions go to Discussions, not
  issues.
- **Save states are private.** A save state holds the game's memory: never
  attach one to a public issue. The report zip leaves it out unless you tick
  "Include a save state"; if a maintainer asks for it, send it privately.
- Security issues: see [SECURITY.md](SECURITY.md), not the public tracker.

## Code style

Follow the code around you. As it stands:

- **C11** for the runtime (`runtime/`) and the installer (`dc-runtime/tools/setup/`);
  C++17 only for the Dear ImGui overlay (`overlay*.cpp`). No new C++ outside
  it.
- 4-space indentation, no tabs, opening braces on the same line, short
  one-line `if` bodies allowed. Names in `snake_case`; runtime entry points
  carry their module prefix (`sh4rt_`, `pvr_`, `aica_`, `padc_`, ...).
- `/* ... */` comments that say **why**: the hardware behaviour, the evidence
  (a finding, a probe-disc page, a review item), what would break otherwise.
  Every file starts with a comment saying what it is; ported or derived files
  name their origin and licence there.
- Determinism matters: no uninitialised reads, no host-dependent floating
  point in guest-visible paths (`-ffp-contract=off`, `/fp:precise`), no
  timestamps or paths in build outputs (builds are reproducible).
- The game thread never waits on host I/O; slow work goes to a worker thread.
- **Python** (translator and tools): the standard library only, a docstring
  at the top of each tool that gives its usage, run with `python -I`.
- Documentation in plain, short sentences; British spelling ("licence",
  "behaviour", "colour").
- Commit messages: one short line saying what changes for the player or the
  developer ("Warm the GPU up before resuming from a pause"), a body for the
  why when it is not obvious. Player-facing changes get a CHANGELOG entry.

## Pull requests

Keep a pull request to one change, with the tests above passing and the
reason in its description (and the evidence, for behaviour changes). A new
third-party component needs its THIRD_PARTY_NOTICES.md entry in the same pull
request.
