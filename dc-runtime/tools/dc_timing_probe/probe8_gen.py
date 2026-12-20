#!/usr/bin/env python3
"""Generated data for hardware probe disc 8 (probe8.s): targeted PowerVR
stimuli whose pixels each decode one rule, with every target dumped whole.

Original work, MIT licence (part of the game repository).  Every texture, palette and TA
list is synthetic (made here); no game data is used.

Disc 7 found that renders work on the console with TA_ALLOC_CTRL bit 20
clear, and that most of its images differ from both emulators; hashes could
not say why.  Each case here answers one question from the pixels:

  ADDR_*      texel addressing: a texture whose texels hold their own (u, v)
              (16-bit value u << 6 | v; the top bits of each 8-bit channel give
              it back whatever the expansion rule), point-sampled: 1:1 for
              twiddled / rectangular / stride / VQ, sub-pixel offsets and 4x
              magnification, minification; HALF_OFFSET 7 and 0
  BILINEAR    bilinear weights: 2 x 2 colour patterns magnified 16x, in 565,
              4444, 1555 and PAL8 8888
  EXPAND      texel colour expansion: every 565 / 4444 / 1555 channel value 1:1
  SHADE_*     shading arithmetic: 16 texel values (PAL8 8888) x 16 flat vertex
              colours (and offset colours), in 4 x 4 cells
  BLEND       blending: all 256 source alphas (and 255 - x as destination alpha)
              for 16 source / destination instruction pairs, one row each
  FOG_*       fog table lookup: 64 depths (z = 2 ** ((x - 32) / 2)) against an
              identity table, for four FOG_DENSITY values
  GOURAUD     colour interpolation: a 64 x 32 quad and a large clipped triangle
  OPB_UP/DOWN the TA's object pointer blocks after a small list (no render),
              with TA_ALLOC_CTRL bit 20 clear and set: the OL area is filled
              with a marker first and dumped (8 KB), with the first 1 KB of
              parameters, TA_NEXT_OPB and TA_ITP_CURRENT
  DITHER_*    a 565 and a 4444 render of an 8-bit grey ramp, dither on

Render setup: probe7_gen.py's fixed setup (bit 20 clear), loaded as a
private copy (so disc 7's build and decoding are unchanged).
"""
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qrgen  # noqa: E402

_spec = importlib.util.spec_from_file_location("probe7_gen_for8", os.path.join(HERE, "probe7_gen.py"))
p7 = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(p7)
g = p7.g

VERSION = 0x0800
ALL_HASHES = g.ALL_HASHES
HASH_FMT = g.HASH_FMT
BLOBS = g.BLOBS
L_OP, L_TR = g.L_OP, g.L_TR
TA, quad, tsp, tcw, isp, f32, argb = g.TA, g.quad, g.tsp, g.tcw, g.isp, g.f32, g.argb
VRAM32, VRAM64, PVR, TEXA = g.VRAM32, g.VRAM64, g.PVR, g.TEXA
SRC_A, INV_SRC_A, ONE, ZERO, OTHER, INV_OTHER, DST_A, INV_DST_A = (g.SRC_A, g.INV_SRC_A, g.ONE, g.ZERO, g.OTHER,
                                                                   g.INV_OTHER, g.DST_A, g.INV_DST_A)
CASES = []


def case(name, area):
    def deco(fn):
        CASES.append((name, area, fn))
        return fn
    return deco


def setup(c, w, h, **kw):
    p7.setup(c, w=w, h=h, **kw)


def finish(c):
    c.render("R")
    w, h, bpp, tgt = c.geom
    c.hash(VRAM32 + tgt, w * bpp, w * bpp, h, "FB")


def raw16(w, h, fn, twid=True, pitch=None):
    """a 16-bit texture from raw texel values fn(x, y)"""
    pitch = pitch or w
    buf = bytearray(2 * (w * h if twid else pitch * h))
    for y in range(h):
        for x in range(w):
            i = g.tw_index(x, y, w, h) if twid else y * pitch + x
            struct.pack_into("<H", buf, 2 * i, fn(x, y) & 0xFFFF)
    return bytes(buf)


def uvcode(x, y):
    return (x << 6) | y


def palette_ops(c, entries, mode=3):
    """PAL_RAM_CTRL mode (3: ARGB8888) and the 1024 palette words"""
    c.reg(g.PAL_RAM_CTRL, mode)
    full = list(entries) + [0] * (1024 - len(entries))
    c.copy(PVR + g.PALETTE, struct.pack("<1024I", *full))


def pal8_tex(c, k, w, h, fn):
    return g.tex_at(c, k, g.tex_pal(w, h, 8, fn))


PT = dict(filt=0, shade=0)       # point sampled, decal


@case("WARMUP", "warmup")
def _(c):
    """a first render, not hashed: Flycast skips the first render after boot
    (disc 6), which would otherwise be ADDR_1TO1_HO7's"""
    setup(c, 32, 32, lists=[L_OP])
    ta = TA()
    ta.poly(L_OP, quad(0, 0, 32, 32, 1.0, base=0xFFFFFFFF))
    ta.end()
    c.ta_send(ta)
    c.render("R")


# ---------------------------------------------------------------------------
# Texel addressing
# ---------------------------------------------------------------------------
def addr_textures(c):
    """four textures holding their own (u, v): twiddled 64, rectangular 64,
    stride (width 96, TEXT_CONTROL stride 3), VQ 32 (one code per 2 x 2 block)"""
    t_tw = g.tex_at(c, 0x00000, raw16(64, 64, uvcode))
    t_rc = g.tex_at(c, 0x02000, raw16(64, 64, uvcode, twid=False))
    t_st = g.tex_at(c, 0x04000, raw16(96, 64, uvcode, twid=False))
    cb = bytearray(2048)
    idx = bytearray(16 * 16)
    for by in range(16):
        for bx in range(16):
            k = by * 16 + bx
            idx[g.tw_index(bx, by, 16, 16)] = k
            for sub in range(4):
                sx, sy = sub >> 1, sub & 1
                struct.pack_into("<H", cb, 8 * k + 2 * sub, uvcode(2 * bx + sx, 2 * by + sy))
    t_vq = g.tex_at(c, 0x08000, bytes(cb) + bytes(idx))
    c.reg(g.TEXT_CONTROL, 3)
    return {"tw": tcw(t_tw, 1), "rect": tcw(t_rc, 1, twid=0), "stride": tcw(t_st, 1, twid=0, stride=1),
            "vq": tcw(t_vq, 1, vq=1)}


TEXSIZE = {"tw": (64, 64), "rect": (64, 64), "stride": (128, 64), "vq": (32, 32)}


def tquad(ta, t, x0, y0, x1, y1, u0, v0, u1, v1, tex_kind, z=1.0, **tkw):
    us, vs = TEXSIZE[tex_kind]
    ta.poly(L_OP, quad(x0, y0, x1, y1, z, u=(u0 / us, u1 / us, u0 / us, u1 / us),
                       v=(v0 / vs, v0 / vs, v1 / vs, v1 / vs), base=0xFFFFFFFF),
            tsp_w=tsp(us=us, vs=vs, **{**PT, **tkw}), tcw_w=t, tex=1)


def _addr_case(name, half):
    @case(name, "addr")
    def _(c):
        setup(c, 64, 64, lists=[L_OP])
        c.reg(g.HALF_OFFSET, half)
        T = addr_textures(c)
        ta = TA()
        # quadrants, 1:1 (texels 0..31 / 0..31 of each texture)
        for (qx, qy), kind in zip(((0, 0), (32, 0), (0, 32), (32, 32)), ("tw", "rect", "stride", "vq")):
            tquad(ta, T[kind], qx, qy, qx + 32, qy + 32, 0, 0, 32, 32, kind)
        ta.end()
        c.ta_send(ta)
        finish(c)


_addr_case("ADDR_1TO1_HO7", 7)
_addr_case("ADDR_1TO1_HO0", 0)


def _sub_case(name, half):
    @case(name, "addr")
    def _(c):
        """four bands (7 rows used of 8) at sub-pixel offsets f = 0, 1/4, 1/2, 3/4
        in x and y: left half 1:1, right half 4x magnified"""
        setup(c, 64, 32, lists=[L_OP])
        c.reg(g.HALF_OFFSET, half)
        T = addr_textures(c)
        ta = TA()
        for k, f in enumerate((0.0, 0.25, 0.5, 0.75)):
            y0 = 8 * k + f
            tquad(ta, T["tw"], f, y0, 32 + f, y0 + 7, 0, 8 * k, 32, 8 * k + 7, "tw")
            tquad(ta, T["tw"], 32 + f, y0, 64 + f, y0 + 7, 0, 2 * k, 8, 2 * k + 1.75, "tw")
        ta.end()
        c.ta_send(ta)
        finish(c)


_sub_case("ADDR_SUB_HO7", 7)
_sub_case("ADDR_SUB_HO0", 0)


@case("ADDR_MIN", "addr")
def _(c):
    """minified, point sampled: 64 texels over 32 pixels (2x), 48 over 32 (1.5x)"""
    setup(c, 64, 32, lists=[L_OP])
    T = addr_textures(c)
    ta = TA()
    tquad(ta, T["tw"], 0, 0, 32, 32, 0, 0, 64, 64, "tw")
    tquad(ta, T["tw"], 32, 0, 64, 32, 0, 0, 48, 48, "tw")
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---------------------------------------------------------------------------
# Bilinear weights, texel expansion
# ---------------------------------------------------------------------------
PAT4 = [(255, 255, 0, 0), (255, 0, 255, 0), (255, 0, 0, 255), (255, 255, 255, 255)]     # A R G B
PAT4A = [(255, 255, 0, 0), (0, 0, 255, 0), (128, 0, 0, 255), (64, 255, 255, 255)]


@case("BILINEAR", "bilinear")
def _(c):
    """2 x 2-periodic 8 x 8 textures, 2 texels over 32 pixels (16x): quadrants
    565, 4444 (with alpha), 1555 (alpha 0 / 1), PAL8 ARGB8888"""
    setup(c, 64, 64, lists=[L_OP])
    pal = [argb(*p) for p in PAT4A] + [0] * 252
    palette_ops(c, pal)
    def pat(p):
        return lambda x, y: p[(y & 1) * 2 + (x & 1)]
    texs = [(g.tex_at(c, 0, g.tex16(8, 8, 1, fn=pat(PAT4))), 1),
            (g.tex_at(c, 0x400, g.tex16(8, 8, 2, fn=pat(PAT4A))), 2),
            (g.tex_at(c, 0x800, g.tex16(8, 8, 0, fn=pat(PAT4A))), 0),
            (pal8_tex(c, 0xC00, 8, 8, lambda x, y: (y & 1) * 2 + (x & 1)), 6)]
    ta = TA()
    for (qx, qy), (addr, fmt) in zip(((0, 0), (32, 0), (0, 32), (32, 32)), texs):
        ta.poly(L_OP, quad(qx, qy, qx + 32, qy + 32, 1.0, u=(3 / 8, 5 / 8, 3 / 8, 5 / 8),
                           v=(3 / 8, 3 / 8, 5 / 8, 5 / 8), base=0xFFFFFFFF),
                tsp_w=tsp(filt=1, shade=0, us=8, vs=8, use_alpha=1), tcw_w=tcw(addr, fmt), tex=1)
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("EXPAND", "expand")
def _(c):
    """one row per channel ramp, texels 1:1 (point): 565 R G B; 4444 A R G B;
    1555 A R G B; 565 grey"""
    setup(c, 64, 12, lists=[L_OP])
    rows = [(1, lambda x: (x & 31) << 11), (1, lambda x: (x & 63) << 5), (1, lambda x: x & 31),
            (2, lambda x: (x & 15) << 12 | 0x0888), (2, lambda x: 0xF000 | (x & 15) << 8),
            (2, lambda x: 0xF000 | (x & 15) << 4), (2, lambda x: 0xF000 | (x & 15)),
            (0, lambda x: (x & 1) << 15 | 0x4210), (0, lambda x: 0x8000 | (x & 31) << 10),
            (0, lambda x: 0x8000 | (x & 31) << 5), (0, lambda x: 0x8000 | (x & 31)),
            (1, lambda x: (x >> 1) << 11 | x << 5 | (x >> 1))]
    ta = TA()
    for r, (fmt, fn) in enumerate(rows):
        addr = g.tex_at(c, 0x1000 * r, raw16(64, 8, lambda x, y: fn(x), twid=False))
        ta.poly(L_OP, quad(0, r, 64, r + 1, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 0.125, 0.125),
                           base=0xFFFFFFFF),
                tsp_w=tsp(filt=0, shade=0, us=64, vs=8, use_alpha=1), tcw_w=tcw(addr, fmt, twid=0), tex=1)
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---------------------------------------------------------------------------
# Shading arithmetic
# ---------------------------------------------------------------------------
VALS = [0, 1, 2, 3, 15, 16, 64, 85, 127, 128, 129, 191, 192, 253, 254, 255]


def tex_val(i):
    """texel i (A R G B): different values in each channel"""
    return VALS[(5 * i + 3) % 16], VALS[i], VALS[15 - i], VALS[(7 * i) % 16]


def col_val(j, seed=0):
    return VALS[(3 * j + seed) % 16], VALS[(j + 5 + seed) % 16], VALS[(11 * j + 2 + seed) % 16], VALS[j]


def _shade_case(name, shade, offset=False):
    @case(name, "shade")
    def _(c):
        """cell (i, j) of 4 x 4 pixels: texel i (column) under flat colour j (row)"""
        setup(c, 64, 64, lists=[L_OP])
        palette_ops(c, [argb(*tex_val(i)) for i in range(16)])
        addr = pal8_tex(c, 0, 16, 16, lambda x, y: x)
        ta = TA()
        for j in range(16):
            base = argb(*col_val(j))
            offc = argb(*col_val(j, 7)) if offset else 0
            ta.poly(L_OP, quad(0, 4 * j, 64, 4 * j + 4, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 0.25, 0.25),
                               base=base, off=offc),
                    tsp_w=tsp(filt=0, shade=shade, us=16, vs=16, use_alpha=1), tcw_w=tcw(addr, 6), tex=1,
                    off=1 if offset else 0, gour=0)
        ta.end()
        c.ta_send(ta)
        finish(c)


_shade_case("SHADE_MODULATE", 1)
_shade_case("SHADE_DECAL_ALPHA", 2)
_shade_case("SHADE_MOD_ALPHA", 3)
_shade_case("SHADE_MOD_OFFSET", 1, offset=True)


# ---------------------------------------------------------------------------
# Blending
# ---------------------------------------------------------------------------
BLEND_PAIRS = [(SRC_A, INV_SRC_A), (ONE, ZERO), (ONE, ONE), (SRC_A, ONE), (INV_SRC_A, SRC_A), (OTHER, ZERO),
               (ZERO, OTHER), (OTHER, ONE), (DST_A, INV_DST_A), (INV_DST_A, DST_A), (SRC_A, SRC_A),
               (ONE, INV_SRC_A), (SRC_A, ZERO), (ZERO, INV_SRC_A), (INV_OTHER, ZERO), (ONE, OTHER)]
SRC_RGB, DST_RGB = (0xFF, 0x80, 0x10), (0x20, 0x90, 0xF0)


@case("BLEND", "blend")
def _(c):
    """row r: destination (opaque) colour DST_RGB with alpha 255 - x, then the
    source (translucent) SRC_RGB with alpha x, blended with BLEND_PAIRS[r]"""
    setup(c, 256, 16, lists=[L_OP, L_TR])
    pal = [argb(i, *SRC_RGB) for i in range(256)] + [argb(255 - i, *DST_RGB) for i in range(256)]
    palette_ops(c, pal)
    addr = pal8_tex(c, 0, 256, 8, lambda x, y: x)
    t_src, t_dst = tcw(addr, 6, pal=0), tcw(addr, 6, pal=1)
    uv = dict(u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 0.125, 0.125))
    ta = TA()
    ta.poly(L_OP, quad(0, 0, 256, 16, 1.0, base=0xFFFFFFFF, **uv),
            tsp_w=tsp(filt=0, shade=0, us=256, vs=8, use_alpha=1), tcw_w=t_dst, tex=1)
    ta.end()
    for r, (s, d) in enumerate(BLEND_PAIRS):
        ta.poly(L_TR, quad(0, r, 256, r + 1, 2.0, base=0xFFFFFFFF, **uv),
                tsp_w=tsp(src=s, dst=d, filt=0, shade=0, us=256, vs=8, use_alpha=1), tcw_w=t_src, tex=1)
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---------------------------------------------------------------------------
# Fog
# ---------------------------------------------------------------------------
def _fog_case(name, density):
    @case(name, "fog")
    def _(c):
        """column x: a 1-pixel quad at z = 2 ** ((x - 32) / 2), black, fog colour
        white, identity table: the pixel is the fog alpha"""
        setup(c, 64, 4, lists=[L_OP], fog=(0x00FFFFFF, 0x00FFFFFF, density, 0xFFFFFFFF, 0))
        g.fog_table_ops(c, g.FT_IDENT)
        ta = TA()
        for x in range(64):
            ta.poly(L_OP, quad(x, 0, x + 1, 4, 2.0 ** ((x - 32) / 2.0), base=0xFF000000),
                    isp_w=isp(depth=7), tsp_w=tsp(fog=0), gour=0)
        ta.end()
        c.ta_send(ta)
        finish(c)


for _d in (0xFF07, 0x8000, 0xC0FD, 0x810A):
    _fog_case(f"FOG_{_d:04X}", _d)


# ---------------------------------------------------------------------------
# Gouraud
# ---------------------------------------------------------------------------
@case("GOURAUD", "gouraud")
def _(c):
    """top: a 64 x 32 quad (corner colours with fractional slopes); bottom: a
    large triangle reaching far outside the target"""
    setup(c, 64, 64, lists=[L_OP])
    ta = TA()
    ta.poly(L_OP, quad(0, 0, 64, 32, 1.0, base=(argb(255, 255, 0, 128), argb(0, 0, 255, 1),
                                                  argb(128, 1, 200, 255), argb(7, 254, 13, 0))))
    ta.poly(L_OP, [{"x": -37.3, "y": 32.0, "z": 1.0, "base": argb(200, 17, 250, 3)},
                   {"x": 151.7, "y": 32.0, "z": 1.0, "base": argb(3, 240, 9, 129)},
                   {"x": 10.5, "y": 171.9, "z": 1.0, "base": argb(99, 0, 127, 254)}])
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---------------------------------------------------------------------------
# Object pointer blocks (no render)
# ---------------------------------------------------------------------------
OPB_WIN = 0x800            # dumped: OL_BASE - OPB_WIN .. OL_BASE + 0x1800


def _opb_case(name, alloc):
    @case(name, "opb")
    def _(c):
        """64 x 64 (2 x 2 tiles), every list 16 words per tile: 20 small
        triangles in tile 0 (more than one block), one in tile 3, a translucent
        quad over all four; then the OL area and the first 1 KB of parameters"""
        setup(c, 64, 64, lists=[L_OP, L_TR], alloc=alloc, fill=False)
        c.fill(VRAM32 + g.OL_BASE - OPB_WIN, 0xA5A5A5A5, 0x2000 // 4)
        c.fill(VRAM32 + g.TA_ISP_BASE, 0x5A5A5A5A, 0x400 // 4)
        ta = TA()
        for k in range(20):
            x = (k % 5) * 6
            y = (k // 5) * 6
            ta.poly(L_OP, [{"x": x, "y": y, "z": 1.0, "base": 0xFFFFFFFF}, {"x": x + 4, "y": y, "z": 1.0,
                           "base": 0xFFFFFFFF}, {"x": x, "y": y + 4, "z": 1.0, "base": 0xFFFFFFFF}])
        ta.poly(L_OP, [{"x": 40, "y": 40, "z": 1.0, "base": 0xFFFFFFFF}, {"x": 60, "y": 40, "z": 1.0,
                       "base": 0xFFFFFFFF}, {"x": 40, "y": 60, "z": 1.0, "base": 0xFFFFFFFF}])
        ta.end()
        ta.poly(L_TR, quad(0, 0, 64, 64, 2.0, base=0x80FFFFFF), tsp_w=tsp(src=SRC_A, dst=INV_SRC_A, use_alpha=1))
        ta.end()
        c.ta_send(ta)
        c.read(PVR + 0x134, "TA_NEXT_OPB")
        c.read(PVR + 0x138, "TA_ITP_CURRENT")
        c.read(PVR + g.TA_ALLOC_CTRL, "TA_ALLOC_CTRL")
        c.hash(VRAM32 + g.OL_BASE - OPB_WIN, 512, 512, 16, "OL")
        c.hash(VRAM32 + g.TA_ISP_BASE, 64, 64, 16, "PARAM")


_opb_case("OPB_UP", p7.ALLOC_UP)
_opb_case("OPB_DOWN", g.ALLOC_CTRL)


# ---------------------------------------------------------------------------
# Dither
# ---------------------------------------------------------------------------
def _dither_case(name, mode):
    @case(name, "dither")
    def _(c):
        """an 8-bit grey ramp (texel x = 64 + x, alpha too) written with dither"""
        setup(c, 64, 16, lists=[L_OP], fbmode=mode, dither=1)
        palette_ops(c, [argb(64 + i, 64 + i, 64 + i, 64 + i) for i in range(64)])
        addr = pal8_tex(c, 0, 64, 8, lambda x, y: x)
        ta = TA()
        ta.poly(L_OP, quad(0, 0, 64, 16, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 0.125, 0.125),
                           base=0xFFFFFFFF), tsp_w=tsp(filt=0, shade=0, us=64, vs=8, use_alpha=1),
                tcw_w=tcw(addr, 6), tex=1)
        ta.end()
        c.ta_send(ta)
        finish(c)


_dither_case("DITHER_565", 1)
_dither_case("DITHER_4444", 2)


# ---------------------------------------------------------------------------
def build_cases():
    if getattr(build_cases, "done", None):
        return build_cases.done
    boot = g.Case("BOOT", "boot")          # case 0 runs before the video / timer set-up (probe7.s)
    for nm in ("PT_ALPHA_REF", "FPU_PARAM_CFG", "TA_ALLOC_CTRL"):
        boot.read(PVR + getattr(g, nm), nm)
    out = [boot]
    for name, area, fn in CASES:
        c = g.Case(name, area)
        fn(c)
        out.append(c)
    build_cases.done = out
    return out


def result_layout():
    return [(c.name, c.area, list(c.res)) for c in build_cases()]


def emit(gen, qr_ver=22, qr_ecc="M", qr_mask=0, expect=None):
    spec = qrgen.Spec(qr_ver, qr_ecc, qr_mask)
    consts, data = spec.asm()
    with open(os.path.join(gen, "qr_tables.s"), "w") as f:
        f.write(consts)
    with open(os.path.join(gen, "qr_tables_data.s"), "w") as f:
        f.write(data)
    cases = build_cases()
    with open(os.path.join(gen, "blobs.bin"), "wb") as f:
        f.write(bytes(BLOBS.data) + b"\0" * (-len(BLOBS.data) % 32))
    nres = sum(len(c.res) for c in cases)
    L = ["! generated by probe8_gen.py (do not edit)",
         f"    .equ NCASES,     {len(cases)}",
         f"    .equ NRESWORDS,  {nres}",
         f"    .equ NHASHES,    {len(ALL_HASHES)}",
         "    .equ NARMBLOBS,  0",
         "    .align 4", "case_tab:"]
    L += [f"    .long ops_{i}" for i in range(len(cases))]
    for i, c in enumerate(cases):
        L.append(f"ops_{i}:")
        for op in c.ops:
            words = []
            for w in op:
                if isinstance(w, tuple) and w[0] == "blob":
                    words.append(f"blobs + 0x{w[1]:X}")
                else:
                    words.append(f"0x{w & 0xFFFFFFFF:X}")
            L.append("    .long " + ", ".join(words))
        L.append("    .long 0")
    L += ["    .align 4", "case_nres:"]
    L += [f"    .long {len(c.res)}" for c in cases]
    L += ["    .align 4", "case_names:"]
    L += [f"    .long cname_{i}" for i in range(len(cases))]
    for i, c in enumerate(cases):
        L.append(f'cname_{i}: .asciz "{c.name[:24]}"')
    L += ["    .align 4", "arm_tab:", "    .long 0, 0"]
    L += ["    .align 4", "exp_hashes:"]
    for idx in range(len(ALL_HASHES)):
        e = (expect or {}).get(idx, [0] * 16)
        L.append("    .long " + ", ".join(f"0x{w:08X}" for w in e))
    with open(os.path.join(gen, "probe8_data.s"), "w") as f:
        f.write("\n".join(L) + "\n")
    import probe5_gen
    with open(os.path.join(gen, "probe8_aica.s"), "w") as f:
        f.write("! generated by probe8_gen.py: ARM7 held, silent, channels off\n" +
                "\n".join(probe5_gen.emit_list("aica_init_list", probe5_gen.list_init())) + "\n")
    with open(os.path.join(gen, "probe8_blobs.s"), "w") as f:
        f.write("! generated by probe8_gen.py\n    .align 32\nblobs:\n    .incbin \"blobs.bin\"\nblobs_end:\n")
    raw = sum(16 * (h[4] // 4) * (h[5] // 4) for h in ALL_HASHES)
    T = [f"# probe disc 8: {len(cases)} cases, {nres} result words, {len(ALL_HASHES)} hashes "
         f"({raw} bytes of dumped pixels), blobs {len(BLOBS.data)} bytes"]
    for i, c in enumerate(cases):
        T.append(f"{i:3d} {c.area:9s} {c.name:26s} {len(c.ops):3d} ops  res: {' '.join(c.res[:6])}"
                 f"{' ...' if len(c.res) > 6 else ''}")
    with open(os.path.join(gen, "cases.txt"), "w") as f:
        f.write("\n".join(T) + "\n")
    return spec, cases


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(out, exist_ok=True)
    s, cs = emit(out)
    print(open(os.path.join(out, "cases.txt")).read())
