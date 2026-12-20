#!/usr/bin/env python3
"""Pop-in scan of a render list sequence (ILLBLEED_RLIST_DUMP with ILLBLEED_RLIST_EVERY=1):
textures that vanish (or are replaced: SWAP, a distance LOD) while their screen box was well
inside the picture, and textures that appear there.  The visible picture is guest x 0..640,
y 0..480 at any aspect: with widescreen D2 projects 3D `wide` times as wide into the 640
columns and the renderer stretches it (the dump's "wide").

Original work, MIT licence (part of the game repository).

  python -I tools/oracle/rlist_pop_scan.py DIR [--margin 24] [--hold 3] [--min-area 150]
"""
import argparse, glob, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rlist_info as ri

ap = argparse.ArgumentParser()
ap.add_argument("dir")
ap.add_argument("--margin", type=float, default=24)
ap.add_argument("--hold", type=int, default=3, help="renders the key must stay away")
ap.add_argument("--min-area", type=float, default=150)
a = ap.parse_args()

files = sorted(glob.glob(os.path.join(a.dir, "*.rlist")))
frames = []
for f in files:
    rl = ri.load(f)
    wide = rl["frame"]["wide"] or 1.0
    keys = {}
    for st, first, count, mod in rl["draws"]:
        tex = st[24]
        if tex < 0 or st[19]:   # untextured or 2D
            continue
        k = rl["texs"][tex][3]
        x0, y0, x1, y1 = ri.box(rl["verts"], first, count)
        ws = [rl["verts"][i][2] for i in range(first, first + count)]
        e = keys.get(k)
        if e:
            e[0] = min(e[0], x0); e[1] = min(e[1], y0); e[2] = max(e[2], x1); e[3] = max(e[3], y1)
            e[4] += count; e[5] = min(e[5], min(ws)); e[6] = max(e[6], max(ws))
        else:
            keys[k] = [x0, y0, x1, y1, count, min(ws), max(ws)]
    frames.append((os.path.basename(f), wide, keys))
    del rl

def inside(b, wide, m):
    lo, hi = m, 640 - m   # guest (TA) x: 0..640 spans the whole picture at any aspect (the renderer stretches 3D)
    return b[0] >= lo and b[2] <= hi and b[1] >= m and b[3] <= 480 - m

ev = 0
for i in range(len(frames) - a.hold):
    name, wide, keys = frames[i]
    for k, b in keys.items():
        if (b[2] - b[0]) * (b[3] - b[1]) < a.min_area or not inside(b, wide, a.margin):
            continue
        if any(k in frames[i + j][2] for j in range(1, a.hold + 1)):
            continue
        nxt = frames[i + 1][2]
        swap = [kk for kk, bb in nxt.items() if kk not in keys and bb[0] < b[2] and bb[2] > b[0] and bb[1] < b[3] and bb[3] > b[1]]
        ev += 1
        print(f"{name} -> {frames[i+1][0]}: key {k & 0xFFFFFF:06X} box [{b[0]:.0f},{b[1]:.0f}..{b[2]:.0f},{b[3]:.0f}] "
              f"n{b[4]} 1/w {b[5]:.5f}..{b[6]:.5f} w {1/b[6] if b[6] else 0:.0f}..{1/b[5] if b[5] else 0:.0f} wide {wide:.3f} "
              f"{'SWAP ' + ','.join(f'{x & 0xFFFFFF:06X}' for x in swap[:4]) if swap else 'VANISH'}")
# appearances
for i in range(a.hold, len(frames)):
    name, wide, keys = frames[i]
    for k, b in keys.items():
        if (b[2] - b[0]) * (b[3] - b[1]) < a.min_area or not inside(b, wide, a.margin):
            continue
        if any(k in frames[i - j][2] for j in range(1, a.hold + 1)):
            continue
        ev += 1
        print(f"APPEAR {name}: key {k & 0xFFFFFF:06X} box [{b[0]:.0f},{b[1]:.0f}..{b[2]:.0f},{b[3]:.0f}] n{b[4]} "
              f"w {1/b[6] if b[6] else 0:.0f}..{1/b[5] if b[5] else 0:.0f} wide {wide:.3f}")
print(f"{len(frames)} renders, {ev} events")
