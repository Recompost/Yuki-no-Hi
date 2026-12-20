#!/usr/bin/env python3
"""Print a render list file (ILLBLEED_RLIST_DUMP, runtime/src/pvr_rlist_io.c) as text:
the frame parameters, then one line per draw (list, state, texture, vertex count and
screen box), optionally the vertices of draws covering a screen region.

Original work, MIT licence (part of the game repository).

  python -I tools/oracle/rlist_info.py FILE.rlist [--verts] [--region x0,y0,x1,y1] [--min-area N] [--list TR]

Read-only; uses the header's struct sizes (pvr_frame_params / pvr_vertex / pvr_draw of
the version 4 layout).
"""
import argparse
import struct
import sys

LISTS = {0: "OP", 1: "OPV", 2: "TR", 3: "TRV", 4: "PT"}
FACTORS = ("0", "1", "OC", "1-OC", "SA", "1-SA", "DA", "1-DA")
DEPTH = ("never", "<", "==", "<=", ">", "!=", ">=", "always")
STATE = struct.Struct("<20B4Hi")          # pvr_draw_state, 32 bytes
VERT = struct.Struct("<5f2I")             # pvr_vertex, 28 bytes


def load(path):
    with open(path, "rb") as f:
        b = f.read()
    if b[:4] != b"PVRL":
        raise SystemExit(f"{path}: not a render list")
    ver, sf, sv, sd = struct.unpack_from("<4I", b, 4)
    if sv != VERT.size or ver != 4:
        raise SystemExit(f"{path}: version {ver}, vertex size {sv}: not supported")
    o = 20
    fr = b[o:o + sf]
    o += sf
    w, h, aref, fct, fcv, fden = struct.unpack_from("<IIfIIf", fr, 0)
    tail = struct.unpack_from("<IfIII", fr, 24 + 256)
    frame = dict(width=w, height=h, alpha_ref=aref, fog_col_table=fct, fog_col_vertex=fcv, fog_density=fden,
                 autosort=tail[0], wide=tail[1], shadow_scale=tail[2], hw=tail[3], half_offset=tail[4])
    nverts, ndraws, ntex, tris, culled, unsup, trs, nmv, has2, smv = struct.unpack_from("<10I", b, o)
    o += 40
    verts = [VERT.unpack_from(b, o + i * sv) for i in range(nverts)]
    o += nverts * sv
    if has2:
        o += nverts * sv
    draws = []
    for i in range(ndraws):
        st = STATE.unpack_from(b, o)
        first, count = struct.unpack_from("<II", b, o + 32)
        mod = b[o + 40]
        draws.append((st, first, count, mod))
        o += sd
    o += nmv * smv
    texs = []
    for i in range(ntex):
        tw, th, lv = struct.unpack_from("<3I", b, o)
        offs = struct.unpack_from("<12I", b, o + 12)
        key = struct.unpack_from("<Q", b, o + 60)[0]
        o += 68 + 4 * offs[lv]
        texs.append((tw, th, lv, key))
    return dict(frame=frame, verts=verts, draws=draws, texs=texs, tris=tris, culled=culled, nmv=nmv)


def box(verts, first, count):
    xs = [verts[i][0] for i in range(first, first + count)]
    ys = [verts[i][1] for i in range(first, first + count)]
    return min(xs), min(ys), max(xs), max(ys)


def describe(rl, i):
    st, first, count, mod = rl["draws"][i]
    (lst, dm, dw, blend, sf, df, tx, off, ua, ita, shade, fog, lin, cu, cv, fu, fv, bump, cm, s2d) = st[:20]
    tex = st[24]
    t = rl["texs"][tex] if tex >= 0 else None
    tdesc = f"tex{tex}:{t[0]}x{t[1]}L{t[2]}:{t[3] & 0xFFFFFF:06X}" if t else "-"
    x0, y0, x1, y1 = box(rl["verts"], first, count)
    flags = "".join(c for c, on in (("o", off), ("a", ua), ("i", ita), ("l", lin), ("2", s2d), ("m", mod)) if on)
    return (f"{i:5d} {LISTS.get(lst, lst):3} z{DEPTH[dm]}{'w' if dw else ''} {FACTORS[sf]}/{FACTORS[df]} "
            f"sh{shade} fog{fog} {tdesc} n{count} [{x0:7.1f},{y0:7.1f} .. {x1:7.1f},{y1:7.1f}] {flags}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("file")
    ap.add_argument("--verts", action="store_true", help="print each listed draw's vertices")
    ap.add_argument("--region", help="only draws whose box overlaps x0,y0,x1,y1")
    ap.add_argument("--min-area", type=float, default=0, help="only draws whose box is at least this many pixels")
    ap.add_argument("--list", help="only this list (OP, TR, PT)")
    a = ap.parse_args()
    rl = load(a.file)
    fr = rl["frame"]
    print(f"{a.file}: {fr['width']}x{fr['height']} draws {len(rl['draws'])} verts {len(rl['verts'])} "
          f"textures {len(rl['texs'])} volumes {rl['nmv']} wide {fr['wide']:.3f} autosort {fr['autosort']} "
          f"hw {fr['hw']:#x} alpha_ref {fr['alpha_ref']:.0f}")
    reg = [float(v) for v in a.region.split(",")] if a.region else None
    for i, (st, first, count, mod) in enumerate(rl["draws"]):
        if a.list and LISTS.get(st[0]) != a.list:
            continue
        x0, y0, x1, y1 = box(rl["verts"], first, count)
        if (x1 - x0) * (y1 - y0) < a.min_area:
            continue
        if reg and (x1 < reg[0] or x0 > reg[2] or y1 < reg[1] or y0 > reg[3]):
            continue
        print(describe(rl, i))
        if a.verts:
            for k in range(first, first + count):
                x, y, z, u, v, base, offs = rl["verts"][k]
                print(f"        ({x:8.2f},{y:8.2f}) 1/w {z:.6g} uv ({u:.5f},{v:.5f}) base {base:08X} off {offs:08X}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
