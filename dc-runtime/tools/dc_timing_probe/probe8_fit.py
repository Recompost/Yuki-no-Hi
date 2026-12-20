#!/usr/bin/env python3
"""Check disc 8 pixels against the PowerVR rules measured on the console.

Original work, MIT licence (part of the game repository).

  python -I tools/dc_timing_probe/probe8_fit.py RAW [RAW ...]

RAW is a disc 8 payload: from the console via qr_decode6.py, from our harness, or
from flycast_run6.py.  For each rule this prints how many cells/pixels miss the
console's formula (hardware-probes.md, "Probe disc 8 on hardware").  On the
console's payload every count is 0 except the addressing exceptions noted below.
Use it after a renderer change, on the harness's raw.bin.

Only cases with whole 32-pixel tile rows are valid on the console (the disc 8
generator gave h < 32 targets no tiles), so EXPAND, BLEND, FOG_* and DITHER_* are
checked only where they drew.
"""
import math
import os
import sys
from fractions import Fraction as Fr

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qr_decode6 as q  # noqa: E402
import probe8_read as r  # noqa: E402
import probe8_gen as p8  # noqa: E402

BG = 0xFF102030          # disc 8's background colour


def ch(v):
    return v >> 24 & 255, v >> 16 & 255, v >> 8 & 255, v & 255


def ap(a):
    """alpha used as a weight: 255 counts as 256"""
    return a + (a == 255)


# ---- texel addressing: texel = floor(u - eps) clamped at 0, sample at the
#      pixel centre (HALF_OFFSET 7) or corner (0)
def addr_quads(name):
    if name.startswith("ADDR_1TO1"):
        return [(qx, qy, qx + 32, qy + 32, 0, 0, 32, 32) for qx, qy in ((0, 0), (32, 0), (0, 32), (32, 32))]
    if name.startswith("ADDR_SUB"):
        out = []
        for k, f in enumerate((0.0, 0.25, 0.5, 0.75)):
            y0 = 8 * k + f
            out.append((f, y0, 32 + f, y0 + 7, 0, 8 * k, 32, 8 * k + 7))
            out.append((32 + f, y0, 64 + f, y0 + 7, 0, 2 * k, 8, 2 * k + 1.75))
        return out
    return [(0, 0, 32, 32, 0, 0, 64, 64), (32, 0, 64, 32, 0, 0, 48, 48)]


def check_addr(p, name):
    h = 0.0 if name.endswith("HO0") else 0.5
    img = r.target(p, name)[0]
    bad = 0
    for y in range(len(img)):
        for x in range(len(img[0])):
            sx, sy = x + h, y + h
            qd = None
            for qq in addr_quads(name):
                if qq[0] <= sx < qq[2] and qq[1] <= sy < qq[3]:
                    qd = qq
            v = img[y][x]
            if qd is None or v == BG:
                bad += (qd is None) != (v == BG)
                continue
            x0, y0, x1, y1, u0, v0, u1, v1 = qd
            u = u0 + (sx - x0) * (u1 - u0) / (x1 - x0)
            w = v0 + (sy - y0) * (v1 - v0) / (y1 - y0)
            want = (max(0, math.floor(u - 1e-6)), max(0, math.floor(w - 1e-6)))
            bad += r.uv_of(v) != want
    return bad, len(img) * len(img[0])


# ---- bilinear: weights floor(frac * 16) / 16 (centre sample), two passes, truncating
def check_bilinear(p):
    img = r.target(p, "BILINEAR")[0]
    bad = 0
    for qx, qy in ((0, 0), (32, 0), (0, 32), (32, 32)):
        t = {(px, py): ch(img[qy + (8 if py else 24)][qx + (8 if px else 24)]) for px in (0, 1) for py in (0, 1)}
        for y in range(32):
            for x in range(32):
                u = 3 + (x + 0.5) / 16 - 0.5
                v = 3 + (y + 0.5) / 16 - 0.5
                iu, iv = math.floor(u), math.floor(v)
                wu, wv = math.floor((u - iu) * 16), math.floor((v - iv) * 16)
                out = []
                for k in range(4):
                    c = lambda a, b: t[(a & 1, b & 1)][k]
                    top = (c(iu, iv) * (16 - wu) + c(iu + 1, iv) * wu) >> 4
                    bot = (c(iu, iv + 1) * (16 - wu) + c(iu + 1, iv + 1) * wu) >> 4
                    out.append((top * (16 - wv) + bot * wv) >> 4)
                bad += tuple(out) != ch(img[qy + y][qx + x])
    return bad, 4096


# ---- shading instructions
def shade_want(name, t, c, o):
    if name == "SHADE_MODULATE":
        return (t[0], *[(t[k] * c[k]) >> 8 for k in (1, 2, 3)])
    if name == "SHADE_MOD_OFFSET":
        return (t[0], *[min(255, ((t[k] * c[k]) >> 8) + o[k]) for k in (1, 2, 3)])
    if name == "SHADE_DECAL_ALPHA":
        a = ap(t[0])
        return (c[0], *[((t[k] * a) >> 8) + ((c[k] * (256 - a)) >> 8) for k in (1, 2, 3)])
    return (min(255, (ap(t[0]) * ap(c[0])) >> 8), *[(t[k] * c[k]) >> 8 for k in (1, 2, 3)])


def check_shade(p, name):
    img = r.target(p, name)[0]
    bad = 0
    for j in range(16):
        for i in range(16):
            want = shade_want(name, p8.tex_val(i), p8.col_val(j), p8.col_val(j, 7))
            bad += any(ch(img[4 * j + y][4 * i + x]) != want for y in range(4) for x in range(4))
    return bad, 256


# ---- fog: (255 * table_high[index]) >> 8, black polygon, white fog
def fog_index(v):
    if v < 1:
        return 0
    e = math.floor(math.log2(v))
    return min(127, 16 * e + math.floor((v / 2 ** e - 1) * 16))


def check_fog(p, d):
    img = r.target(p, f"FOG_{d:04X}")[0]
    m, e = (d >> 8) / 128.0, d & 0xFF
    dens = m * 2.0 ** (e - 256 if e > 127 else e)
    bad = n = 0
    for x in range(64):
        v = img[0][x]
        if v == BG:
            continue
        n += 1
        bad += ch(v)[1] != (255 * 2 * fog_index(dens * 2 ** ((x - 32) / 2))) >> 8
    return bad, n


# ---- Gouraud (the large triangle): round to nearest
def check_gouraud(p):
    img = r.target(p, "GOURAUD")[0]
    V = [(Fr(-373, 10), Fr(32), (17, 250, 3)), (Fr(1517, 10), Fr(32), (240, 9, 129)),
         (Fr(105, 10), Fr(1719, 10), (0, 127, 254))]
    (x0, y0, _), (x1, y1, _), (x2, y2, _) = V
    d = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2)
    bad = 0
    for y in range(32, 64):
        for x in range(64):
            px, py = Fr(2 * x + 1, 2), Fr(2 * y + 1, 2)
            a = ((y1 - y2) * (px - x2) + (x2 - x1) * (py - y2)) / d
            b = ((y2 - y0) * (px - x2) + (x0 - x2) * (py - y2)) / d
            got = ch(img[y][x])[1:]
            for k in range(3):
                val = a * V[0][2][k] + b * V[1][2][k] + (1 - a - b) * V[2][2][k]
                bad += math.floor(val + Fr(1, 2)) != got[k]
    return bad, 6144


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    for path in sys.argv[1:]:
        p = q.load_raw(path)
        print(f"== {path}")
        rows = [(n, check_addr(p, n)) for n in ("ADDR_1TO1_HO7", "ADDR_1TO1_HO0", "ADDR_SUB_HO7", "ADDR_SUB_HO0",
                                                "ADDR_MIN")]
        rows.append(("BILINEAR", check_bilinear(p)))
        rows += [(n, check_shade(p, n)) for n in ("SHADE_MODULATE", "SHADE_DECAL_ALPHA", "SHADE_MOD_ALPHA",
                                                  "SHADE_MOD_OFFSET")]
        rows += [(f"FOG_{d:04X}", check_fog(p, d)) for d in (0xFF07, 0x8000, 0xC0FD, 0x810A)]
        rows.append(("GOURAUD (triangle)", check_gouraud(p)))
        for n, (bad, tot) in rows:
            print(f"  {n:20s} {bad:5d} / {tot:5d} miss the console's rule")
        print("  (on the console: ADDR_SUB_HO7 49 (one quad's exact u went up), GOURAUD 4 (within 0.0015 of"
              " a half); everything else 0)")


if __name__ == "__main__":
    main()
