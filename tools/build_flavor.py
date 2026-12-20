"""What an executable is: the build flavour CMake bakes into it
(cmake/version.cmake: "SH4RT-BUILD: <toolchain>, ThinLTO|no LTO, PGO <8 hex>|no PGO|PGO instrumented").

    python -I tools/build_flavor.py <exe>      prints it ("unknown": an older build)

Used by tools/d2_package.py (the package must be the optimised build) and
tools/d2_playtest_gate.py (the gate says which build it tested)."""
import re
import sys

MARK = b"SH4RT-BUILD: "


def read(exe):
    """the flavour text, or '' if the exe has none (built before it existed)"""
    with open(exe, "rb") as f:
        data = f.read()
    i = data.find(MARK)
    if i < 0:
        return ""
    j = data.find(b"\0", i)
    return data[i + len(MARK):j if j > 0 else i + 200].decode("ascii", "replace")


def optimised(flavor):
    """the release build: llvm-mingw, ThinLTO and a PGO profile (not the instrumented one)"""
    return bool(flavor.startswith("llvm-mingw ") and ", ThinLTO" in flavor and re.search(r", PGO [0-9a-f]{8}\b", flavor))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    fl = read(sys.argv[1])
    print(fl or "unknown")
    sys.exit(0)
