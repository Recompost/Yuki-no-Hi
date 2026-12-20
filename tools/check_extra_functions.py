"""Check that every entry point in config/extra_functions.txt was translated.

    python -I tools/check_extra_functions.py <gen dir> [config/extra_functions.txt]

The entries there are routines the game reached only at run time (through a
function pointer) and that the interpreter ran until they were added.  If one
is missing from the generated code's functions.txt (a stale build-gen, or a
translator change that drops a seed), the game falls back to the interpreter
again ("[interp] no translated function"), which only a play-test of that
scene would show.  Exit 0 if all are translated, 1 if not, 77 (skipped) when
the gen dir has no functions.txt.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Entries the translator drops on purpose (recomp/analysis.py valid_code_addr:
# the word there is not an instruction).  Listed here so a new one fails.
# Empty since 0x8C0EA7F0 was removed (after v0.7.27): it was never code.  The
# mova at 0x8C0EA6C2 takes the address of a float literal (0x3B800000, 1/256)
# that the next instruction loads (fmov.s @r0,fr4 at 0x8C0EA6CA); r0 is
# overwritten before any use as an address and the routine (0x8C0EA6B4) has
# no jsr/jmp.  A mova is not always a code pointer: check what reads r0.
NOT_CODE = {}


def read_extra(path):
    out = []
    with open(path, encoding='utf-8') as f:
        for n, line in enumerate(f, 1):
            line = line.split('#', 1)[0].strip()
            if line:
                out.append((n, 0x8C000000 | (int(line, 16) & 0x00FFFFFF)))
    return out


def read_functions(path):
    funcs = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            m = re.match(r'\s*0x([0-9A-Fa-f]{8})\s', line)
            if m:
                funcs[int(m.group(1), 16)] = line.rstrip().endswith(' HLE')
    return funcs


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    gen = sys.argv[1]
    extra = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, 'config', 'extra_functions.txt')
    ftxt = os.path.join(gen, 'functions.txt')
    if not os.path.exists(ftxt):
        print(f'SKIP: {ftxt} not found')
        return 77
    funcs = read_functions(ftxt)
    entries = read_extra(extra)
    bad = []
    for n, a in entries:
        if a in NOT_CODE:
            if a in funcs:
                bad.append(f'line {n}: 0x{a:08X} is translated now: remove it from NOT_CODE')
            else:
                print(f'note line {n}: 0x{a:08X} not translated ({NOT_CODE[a]})')
            continue
        if a not in funcs:
            bad.append(f'line {n}: 0x{a:08X} is not in {ftxt} (re-run recomp.py?)')
        elif funcs[a]:
            bad.append(f'line {n}: 0x{a:08X} is HLE, not translated')
    for b in bad:
        print('FAIL ' + b)
    print(f'{len(entries) - len(bad)}/{len(entries)} entries of {extra} translated or known not code')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
