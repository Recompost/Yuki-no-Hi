#!/usr/bin/env python3
"""Read disc 8's dumped targets back as the rules they test (raw.bin from the
QR decoder, our harness or flycast_run6.py).

Original work, MIT licence (part of the game repository).

  python -I tools/dc_timing_probe/probe8_read.py RAW [--case NAME] [--vs RAW2]

Prints, per case, the decoded values: the texel (u, v) each pixel sampled
(ADDR_*), channel values (EXPAND, BILINEAR, SHADE_*, BLEND, FOG, DITHER), the
OPB words written (OPB_*).  --vs prints only the pixels where RAW2 differs.
"""
import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qr_decode6 as q  # noqa: E402


def target(p, name, label=None):
    """-> (pixels as rows of ints, fmt) from the dumped blocks of the case's hash"""
    for c in p.cases:
        if c["name"] != name:
            continue
        for idx, lbl, _ in c["hashes"]:
            if label and lbl != label:
                continue
            _, _, _, _, rowbytes, rows = p.hashes[idx]
            fmt = p.gen.HASH_FMT[idx]
            bpp = {0: 2, 1: 2, 2: 2, 3: 2, 4: 3, 5: 4, 6: 4}[fmt]
            bw, bh = rowbytes // 4, rows // 4
            img = [[None] * (rowbytes // bpp) for _ in range(rows)]
            for blk in range(16):
                d = p.dumps.get((idx, blk))
                if d is None:
                    continue
                for y in range(bh):
                    for x in range(bw // bpp):
                        o = y * bw + x * bpp
                        img[(blk >> 2) * bh + y][(blk & 3) * (bw // bpp) + x] = int.from_bytes(d[o:o + bpp], "little")
            return img, fmt
    raise SystemExit(f"no case {name}")


def argb8888(v):
    return v >> 24 & 255, v >> 16 & 255, v >> 8 & 255, v & 255


def uv_of(v):
    """an ADDR pixel (ARGB8888 of a 565 texel u << 6 | v) -> (u, v), or None"""
    if v is None:
        return None
    _, r, g, b = argb8888(v)
    t = (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)
    return t >> 6, t & 63


def show(p, name, other=None):
    img, fmt = target(p, name, "OL" if name.startswith("OPB") else None)
    oimg = target(other, name, "OL" if name.startswith("OPB") else None)[0] if other else None
    print(f"== {name} ({len(img[0])} x {len(img)}, format {fmt})")
    if name.startswith("OPB"):
        base = 0x400000 - 0x800
        for y, row in enumerate(img):
            for x, w in enumerate(row):
                if w is not None and w != 0xA5A5A5A5 and (oimg is None or oimg[y][x] != w):
                    print(f"  {base + (y * len(row) + x) * 4:06X}: {w:08X}")
        return
    for y, row in enumerate(img):
        if oimg is not None and row == oimg[y]:
            continue
        if name.startswith("ADDR"):
            print(f"  y{y:2d}: " + " ".join(f"{uv_of(px)[0]:2d},{uv_of(px)[1]:2d}" if px is not None else "  ?  "
                                          for px in row))
        elif fmt == 6:
            print(f"  y{y:2d}: " + " ".join(f"{px:08X}" if px is not None else "????????" for px in row))
        else:
            print(f"  y{y:2d}: " + " ".join(f"{px:04X}" if px is not None else "????" for px in row))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("raw")
    ap.add_argument("--case", action="append")
    ap.add_argument("--vs")
    a = ap.parse_args()
    p = q.load_raw(a.raw)
    o = q.load_raw(a.vs) if a.vs else None
    for c in p.cases:
        if c["hashes"] and (not a.case or c["name"] in a.case):
            show(p, c["name"], o)


if __name__ == "__main__":
    main()
