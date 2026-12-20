#!/usr/bin/env python3
"""Compare D2's story / progress fields in two main-RAM dumps (input script
dump-ram, 16 MiB from 0x0C000000): a scene fast-forwarded with and without
the faster scene sound (hostopt ff_fast_scenes, runtime/src/d2_game.c
ff_rate; test d2_ff_fast_scenes through tools/d2_route_check.py --progress),
or any two runs that must reach the same point of the story by different
timings (findings skill lessons.md: judge a skip by named progress fields,
not by whole-RAM hashes).

Fields (findings skill d2.md): the game state S = *0x8C2D1244 (its mode mask
at +0, the current disc +4, the chapter +0x68, the story bits +0xC4 / +0xC8
/ +0xD8), SETNEXTTASKDEMO's block 0x8C4BF5A8 (+0xC the next event, +0x1C the
demo index), the disc the change-disc screen asks for 0x8C3C8098, the
inventory 0x8C3C81D0 (one word per item 0..0x21), Laura's position
0x8C2D12C4 and her life 0x8C2D12B0.  Every other differing word of S's first
0x400 bytes is listed too, not counted (time-dependent ones are expected
there); --strict-state counts them.

Usage: d2_progress_compare.py A.bin B.bin [--pos-tol 1.0] [--quiet] [--strict-state]
Exit 0: every progress field equal (position within --pos-tol); 1 otherwise.
"""
import argparse
import struct
import sys

BASE = 0x8C000000
NAMED = (0, 4, 0x68, 0xC4, 0xC8, 0xD8)   # S offsets checked by name


def rd(m, a, fmt="<I"):
    return struct.unpack_from(fmt, m, (a - BASE) & 0x00FFFFFF)[0]


def fields(m):
    s = rd(m, 0x8C2D1244)
    f = {
        "mode mask": rd(m, s),
        "current disc": rd(m, s + 4),
        "chapter (S+0x68)": rd(m, s + 0x68),
        "story bits S+0xC4": rd(m, s + 0xC4),
        "story bits S+0xC8": rd(m, s + 0xC8),
        "story bits S+0xD8": rd(m, s + 0xD8),
        "next event (0x8C4BF5B4)": rd(m, 0x8C4BF5B4),
        "demo index (0x8C4BF5C4)": rd(m, 0x8C4BF5C4),
        "disc asked (0x8C3C8098)": rd(m, 0x8C3C8098),
        "Laura's life": rd(m, 0x8C2D12B0, "<f"),
    }
    for i in range(0x22):
        f["item %02X" % i] = rd(m, 0x8C3C81D0 + 4 * i, "<i")
    pos = tuple(rd(m, 0x8C2D12C4 + 4 * i, "<f") for i in range(3))
    return s, f, pos


def compare(ma, mb, pos_tol=1.0, quiet=False, strict_state=False, out=print):
    """the number of differing progress fields (0: the same story point)"""
    sa, fa, pa = fields(ma)
    sb, fb, pb = fields(mb)
    bad = 0
    for k in fa:
        same = fa[k] == fb[k]
        bad += not same
        if not same or not quiet:
            va, vb = fa[k], fb[k]
            fmt = (lambda v: "%.2f" % v) if isinstance(va, float) else (lambda v: "0x%X" % (v & 0xFFFFFFFF))
            out(("same  " if same else "DIFF  ") + "%-26s %s  %s" % (k, fmt(va), fmt(vb)))
    d = max(abs(x - y) for x, y in zip(pa, pb))
    ok = d <= pos_tol
    bad += not ok
    out(("same  " if ok else "DIFF  ") + "%-26s (%.1f %.1f %.1f)  (%.1f %.1f %.1f)  max %.2f" % (("position",) + pa + pb + (d,)))
    if sa == sb:
        others = []
        for off in range(0, 0x400, 4):
            if off in NAMED:
                continue
            x, y = rd(ma, sa + off), rd(mb, sb + off)
            if x != y:
                others.append("S+0x%03X 0x%08X 0x%08X" % (off, x, y))
        out("other words of S's first 0x400 bytes that differ (%d): %s" % (len(others), "; ".join(others[:24]) or "none"))
        if strict_state:
            bad += len(others)
    else:
        out("DIFF  the state block itself: 0x%08X  0x%08X" % (sa, sb))
        bad += 1
    out("PROGRESS SAME" if not bad else "PROGRESS DIFFERS (%d field(s))" % bad)
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--pos-tol", type=float, default=1.0)
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--strict-state", action="store_true")
    a = ap.parse_args()
    with open(a.a, "rb") as f:
        ma = f.read()
    with open(a.b, "rb") as f:
        mb = f.read()
    return 0 if not compare(ma, mb, a.pos_tol, a.quiet, a.strict_state) else 1


if __name__ == "__main__":
    sys.exit(main())
