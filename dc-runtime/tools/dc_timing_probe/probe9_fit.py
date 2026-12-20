#!/usr/bin/env python3
"""Check disc 9 pixels against the PowerVR rules measured on the console.

Original work, MIT licence (part of the game repository).

  python -I tools/dc_timing_probe/probe9_fit.py RAW [RAW ...]

RAW is a disc 9 payload: from the console via qr_decode6.py, from our harness, or
from flycast_run6.py.  For each rule this prints how many channels/pixels miss the
console's formula (hardware-probes.md, "Probe disc 9 on hardware").  On the
console's payload every count is 0 except the two point-sampling residues noted at
the end.  Use it after a renderer change, on the harness's raw.bin.
"""
import math
import os
import random
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qr_decode6 as q  # noqa: E402
import probe8_read as r  # noqa: E402

BG = 0xFF102030
PAT = [(255, 255, 0, 0), (0, 0, 255, 0), (128, 0, 0, 255), (64, 255, 255, 255)]     # A R G B, 2 x 2
RND16 = [tuple(random.Random(1009 * i + 7).randrange(256) for _ in range(4)) for i in range(256)]
FOG_ROWS = [((37 * j + 11) & 255, (91 * j + 200) & 255, (53 * j + 5) & 255) for j in range(32)]
FOG_COL = (0xC0, 0x80, 0x40)
# Bayer 4 x 4 read from the far corner: dither offset in 1/16 of the output LSB
DITHER = [[5, 13, 7, 15], [9, 1, 11, 3], [6, 14, 4, 12], [10, 2, 8, 0]]


def ch(v):
    return v >> 24 & 255, v >> 16 & 255, v >> 8 & 255, v & 255


def img(p, name):
    return r.target(p, name)[0]


def ap(a):
    """an 8-bit value used as a weight: 255 counts as 256"""
    return a + (a == 255)


# ---- blending: factors with 255 -> 256, each product truncated, sum saturated
def blend_factor(f, k, src, dst, is_src):
    other = dst if is_src else src
    return [0, 256, ap(other[k]), 256 - ap(other[k]), ap(src[0]), 256 - ap(src[0]), ap(dst[0]),
            256 - ap(dst[0])][f]


def check_blend(p):
    im = img(p, "BLEND")
    bad = 0
    for row in range(64):
        sf, df = row >> 3, row & 7
        for x in range(256):
            src, dst = (x, 0xFF, 0x80, 0x10), (255 - x, 0x20, 0x90, 0xF0)
            got = ch(im[row][x])
            for k in range(4):
                want = min(255, ((src[k] * blend_factor(sf, k, src, dst, True)) >> 8)
                           + ((dst[k] * blend_factor(df, k, src, dst, False)) >> 8))
                bad += want != got[k]
    return bad, 64 * 256 * 4


# ---- dither: v + (m * step) // 16, then truncate to the channel's bits
def check_dither(p, name):
    im = img(p, name)
    chans = ((11, 5), (5, 6), (0, 5)) if name.endswith("565") else ((12, 4), (8, 4), (4, 4), (0, 4))
    bad = 0
    for y in range(32):
        for x in range(64):
            v = 64 * (y // 8) + x
            m = DITHER[y & 3][x & 3]
            for sh, bits in chans:
                step = 1 << (8 - bits)
                want = min((1 << bits) - 1, (v + m * step // 16) // step)
                bad += want != (im[y][x] >> sh) & ((1 << bits) - 1)
    return bad, 32 * 64 * len(chans)


# ---- fog: c + (((F - c) * f) >> 8) == (c * (256 - f) + F * f) >> 8, no 255 -> 256
def check_fog_blend(p):
    im = img(p, "FOG_BLEND")
    bad = 0
    for y in range(32):
        for x in range(64):
            f = 4 * x + 3
            got = ch(im[y][x])
            for k in range(3):
                bad += (FOG_ROWS[y][k] * (256 - f) + FOG_COL[k] * f) >> 8 != got[k + 1]
    return bad, 32 * 64 * 3


def check_fog_interp(p):
    im = img(p, "FOG_INTERP")
    bad = 0
    for y in range(32):
        hi, lo = (0x40, 0xC0) if y < 16 else (0xC0, 0x40)
        for x in range(64):
            f = (hi * (64 - x) + lo * x) >> 6        # high byte at fraction 0, low byte at 1
            bad += (255 * f) >> 8 != (im[y][x] & 255)
    return bad, 2048


# ---- bilinear: sample (x + bit1 / 2), texel coordinate - bit2 / 2, minus a little
#      (< 1/64 texel), weights truncated to 1/32, u pass then v pass, each >> 5
def bilinear(tex, u, v):
    tu, tv = u - 1 / 64, v - 1 / 64
    iu, iv = math.floor(tu), math.floor(tv)
    wu, wv = math.floor((tu - iu) * 32 + 1e-9), math.floor((tv - iv) * 32 + 1e-9)
    out = []
    for k in range(4):
        a, b, c, d = tex(iu, iv)[k], tex(iu + 1, iv)[k], tex(iu, iv + 1)[k], tex(iu + 1, iv + 1)[k]
        top = (a * (32 - wu) + b * wu) >> 5
        bot = (c * (32 - wu) + d * wu) >> 5
        out.append((top * (32 - wv) + bot * wv) >> 5)
    return tuple(out)


def pat(ix, iy):
    return PAT[(iy & 1) * 2 + (ix & 1)]


def rnd(ix, iy):
    return RND16[(iy & 15) * 16 + (ix & 15)]


def check_bilinear(p, name, half=7):
    """BILIN32, BILIN4 (half 7) or the bottom half of HO_n"""
    im = img(p, name)
    hp = 0.5 if half & 2 else 0.0          # bit 1: texture sample at the pixel centre
    ht = 0.5 if half & 4 else 0.0          # bit 2: texel centres at +0.5
    if name == "BILIN32":
        tex, y0, rows, f = pat, 0, 64, lambda s: 3 + s / 32
    elif name == "BILIN4":
        tex, y0, rows, f = rnd, 0, 64, lambda s: s / 4
    else:
        tex, y0, rows, f = pat, 32, 32, lambda s: 3 + s / 16
    bad = 0
    for y in range(rows):
        for x in range(64):
            bad += bilinear(tex, f(x + hp) - ht, f(y + hp) - ht) != ch(im[y0 + y][x])
    return bad, rows * 64


# ---- point sampling bands (top half of HO_n): coverage at x + bit0 / 2, texture at
#      x + bit1 / 2, texel floor(u - eps)
QUADS = []
for _k, _f in enumerate((0.0, 0.25, 0.5, 0.75)):
    QUADS.append((_f, 8 * _k + _f, 32 + _f, 8 * _k + _f + 7, 0, 8 * _k, 32, 8 * _k + 7))
    QUADS.append((32 + _f, 8 * _k + _f, 64 + _f, 8 * _k + _f + 7, 0, 2 * _k, 8, 2 * _k + 1.75))


def check_point(p, name, half):
    im = img(p, name)
    hc, ht = (0.5 if half & 1 else 0.0), (0.5 if half & 2 else 0.0)
    bad = 0
    for y in range(32):
        for x in range(64):
            qd = None
            for qq in QUADS:
                if qq[0] <= x + hc < qq[2] and qq[1] <= y + hc < qq[3]:
                    qd = qq
            v = im[y][x]
            if qd is None or v == BG:
                bad += (qd is None) != (v == BG)
                continue
            x0, y0, x1, y1, u0, v0, u1, v1 = qd
            u = u0 + (x + ht - x0) * (u1 - u0) / (x1 - x0)
            w = v0 + (y + ht - y0) * (v1 - v0) / (y1 - y0)
            bad += r.uv_of(v) != (max(0, math.floor(u - 1e-6)), max(0, math.floor(w - 1e-6)))
    return bad, 2048


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    for path in sys.argv[1:]:
        p = q.load_raw(path)
        print(f"== {path}")
        rows = [("BLEND", check_blend(p)), ("DITHER_565", check_dither(p, "DITHER_565")),
                ("DITHER_4444", check_dither(p, "DITHER_4444")), ("FOG_BLEND", check_fog_blend(p)),
                ("FOG_INTERP", check_fog_interp(p)), ("BILIN32", check_bilinear(p, "BILIN32")),
                ("BILIN4", check_bilinear(p, "BILIN4"))]
        for h in (0, 1, 2, 4):
            rows.append((f"HO_{h} bilinear", check_bilinear(p, f"HO_{h}", h)))
            rows.append((f"HO_{h} point", check_point(p, f"HO_{h}", h)))
        for n, (bad, tot) in rows:
            print(f"  {n:16s} {bad:6d} / {tot:6d} miss the console's rule")
        print("  (on the console: HO_1 point 28 and HO_2 point 49 (exact-boundary samples, as disc 8's"
              " 49); everything else 0)")


if __name__ == "__main__":
    main()
