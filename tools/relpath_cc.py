#!/usr/bin/env python3
"""Compiler launcher for make_release's runtime build (CMAKE_<LANG>_COMPILER_LAUNCHER):
passes each source file to the compiler by a path relative to the build
folder.

Why: clang names a module after its input path, and with -flto=thin that
name sits in the bitcode the prebuilt runtime ships (lib/*.a).  CMake gives
absolute paths, so the archives carried the build machine's folders and
user name (found by make_release's privacy scan; review B3).
-ffile-prefix-map does not reach that name; a relative input path does.
make_release adds -ffile-prefix-map and -ffile-compilation-dir for the rest
(__FILE__ in headers, the compilation directory).

  python -I tools/relpath_cc.py <compiler> <args...>
"""
import os
import subprocess
import sys

SOURCES = ('.c', '.cc', '.cpp', '.cxx')


def main():
    cmd = sys.argv[1:]
    if not cmd:
        sys.exit('usage: relpath_cc.py <compiler> <args...>')
    cwd = os.getcwd()
    out = [cmd[0]]
    for a in cmd[1:]:
        if os.path.isabs(a) and a.lower().endswith(SOURCES) and os.path.isfile(a):
            try:
                a = os.path.relpath(a, cwd).replace('\\', '/')
            except ValueError:   # another drive: left absolute (the scan then fails the release)
                pass
        out.append(a)
    return subprocess.call(out)


if __name__ == '__main__':
    sys.exit(main())
