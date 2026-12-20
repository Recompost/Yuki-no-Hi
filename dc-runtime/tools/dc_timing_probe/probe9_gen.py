#!/usr/bin/env python3
"""Generated data for hardware probe disc 9 (probe9.s): the PowerVR rules disc 8
left open, at whole tiles, and a vblank / RTC timing case.

Original work, MIT licence (part of the game repository).  Every texture, palette and TA
list is synthetic (made here); no game data is used.

Disc 8's generator gave targets under 32 rows no tiles (h // 32 = 0); both
emulators rendered them, the console did not.  Here setup() rounds the tile
counts up, and check_case() checks every render at build time: tile clip,
region array (written in the same case, every target tile once, the last-tile
bit on the last entry only, list pointers where the TA puts the heads) and
TA_NEXT_OPB_INIT past the heads.  A failure stops the build.

Cases (every target dumped whole, as disc 8):
  TIMING          CPU cycles and TMU0 ticks over 120 vblank-ins; vblank-ins,
                  cycles and TMU0 ticks in one RTC second
  HO_0/1/2/4      HALF_OFFSET 0 and each bit alone: top half disc 8's ADDR_SUB
                  bands (point sampling, sub-pixel offsets, 1:1 and 4x), bottom
                  half a 16x bilinear patch
  BILIN32/BILIN4  bilinear at 32x (2 x 2 pattern) and 4x (16 x 16 random texels)
  EXP1555         1555 R, G and B ramps (alpha 1) and a grey ramp with alpha 0
  BLEND           every source x destination instruction (8 x 8 rows) for all
                  256 alphas: destination alpha 255 - x, source alpha x
  DITHER_565/4444 all 256 grey values (4 bands of 64) written with dither on
  FOG_BLEND       64 fog values (table entry i = 4i + 3, interpolation-free)
                  over 32 texel colours, fog colour 0xC08040
  FOG_INTERP      the interpolation between an entry's bytes: 64 fractions
                  within entry 56 (0x40 -> 0xC0) and entry 57 (0xC0 -> 0x40)
  OPB_UP/DOWN     TA_ALLOC_CTRL bit 20 clear / set, no render: VRAM 0x140000-
                  0x4FFFFF and 0x600000-0x7FFFFF filled with 0xA5A5A5A5, a small
                  list sent, then both ranges scanned for changed words
"""
import importlib.util
import math
import os
import random
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qrgen  # noqa: E402

_spec = importlib.util.spec_from_file_location("probe7_gen_for9", os.path.join(HERE, "probe7_gen.py"))
p7 = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(p7)
g = p7.g

VERSION = 0x0900
ALL_HASHES = g.ALL_HASHES
HASH_FMT = g.HASH_FMT
BLOBS = g.BLOBS
L_OP, L_TR = g.L_OP, g.L_TR
TA, quad, tsp, tcw, isp, argb = g.TA, g.quad, g.tsp, g.tcw, g.isp, g.argb
VRAM32, PVR = g.VRAM32, g.PVR
SCAN_HITS = 64
FILL = 0xA5A5A5A5
SCAN_RANGES = [(0x140000, 0x500000), (0x600000, 0x800000)]
CASES = []


def case(name, area):
    def deco(fn):
        CASES.append((name, area, fn))
        return fn
    return deco


def tiles(w, h):
    """whole 32 x 32 tiles covering the target: rounded up, at least 1"""
    return max(1, -(-w // 32)), max(1, -(-h // 32))


def setup(c, w, h, *, fbmode=6, dither=0, kval=0, athr=0, bg=None, bgd=1e-4, presort=0, feed=0x00800408,
          shad=0, fog=(0x00FFFFFF, 0x00FFFFFF, 0xFF07, 0xFFFFFFFF, 0x00000000), scaler=0x400, bgt=None, lists=None,
          fill=True, alloc=p7.ALLOC_UP, half=7):
    """probe7_gen.setup with the tile counts rounded up (disc 8's bug)"""
    tw, th = tiles(w, h)
    bpp = {0: 2, 1: 2, 2: 2, 3: 2, 4: 3, 5: 4, 6: 4}[fbmode]
    tgt = g.TARGET
    c.reg(g.SOFTRESET, 3)
    c.reg(g.SOFTRESET, 0)
    c.reg(g.TA_OL_BASE, g.OL_BASE)
    c.reg(g.TA_ISP_BASE_R, g.TA_ISP_BASE)
    c.reg(g.TA_OL_LIMIT, g.OL_LIMIT)
    c.reg(g.TA_ISP_LIMIT_R, g.TA_ISP_LIMIT)
    c.reg(g.TA_GLOB_TILE_CLIP, ((th - 1) << 16) | (tw - 1))
    c.reg(g.TA_ALLOC_CTRL, alloc)
    c.reg(g.TA_NEXT_OPB_INIT, g.OL_BASE + 5 * g.OPB_WORDS * 4 * tw * th)
    c.reg(g.TA_LIST_INIT, 0x80000000)
    c.dread(PVR + g.TA_LIST_INIT)
    c.reg(g.ISTERR, 0xFFFFFFFF)
    c.region_lists = list(lists if lists is not None else range(5))
    c.lists = []
    c.copy(VRAM32 + g.REGION, p7.region_array(tw, th, c.region_lists, presort, True))
    c.copy(VRAM32 + g.PARAM_BASE, g.bg_poly(*(bg if bg else ())))
    c.reg(g.PARAM_BASE_R, g.PARAM_BASE)
    c.reg(g.REGION_BASE, g.REGION)
    c.reg(g.SPAN_SORT_CFG, 0x101)
    c.reg(g.FPU_PARAM_CFG, 0x0027DF77)
    c.reg(g.HALF_OFFSET, half)
    c.reg(g.FPU_PERP_VAL, 0)
    c.reg(g.FPU_CULL_VAL, g.f32(0.0))
    c.reg(g.FPU_SHAD_SCALE, shad)
    c.reg(g.ISP_FEED_CFG, feed)
    c.reg(g.ISP_BACKGND_D, g.f32(bgd))
    c.reg(g.ISP_BACKGND_T, bgt if bgt is not None else (1 << 24))
    c.reg(g.FOG_COL_RAM, fog[0])
    c.reg(g.FOG_COL_VERT, fog[1])
    c.reg(g.FOG_DENSITY, fog[2])
    c.reg(g.FOG_CLAMP_MAX, fog[3])
    c.reg(g.FOG_CLAMP_MIN, fog[4])
    c.reg(g.TEXT_CONTROL, 0)
    c.reg(g.PAL_RAM_CTRL, 0)
    c.reg(g.SCALER_CTL, scaler)
    c.reg(g.FB_W_CTRL, fbmode | (dither << 3) | (kval << 8) | (athr << 16))
    c.reg(g.FB_W_LINESTRIDE, w * bpp // 8)
    c.reg(g.FB_W_SOF1, tgt)
    c.reg(g.FB_W_SOF2, tgt)
    c.reg(g.FB_X_CLIP, (w - 1) << 16)
    c.reg(g.FB_Y_CLIP, (h - 1) << 16)
    if fill:
        c.fill(VRAM32 + tgt, 0xA5A5A5A5, w * h * bpp // 4)
    c.geom = (w, h, bpp, tgt)
    c.fbmode = fbmode


g.setup = setup
p7.setup = setup


# ---------------------------------------------------------------------------
# Build-time self-check: every render covers its target
# ---------------------------------------------------------------------------
class SetupError(Exception):
    pass


def check_case(c, blobs=None):
    """raise SetupError unless every RENDER in c has a tile clip, region array
    and NEXT_OPB_INIT that cover the FB clip (all written in this case)"""
    regs, region = {}, None
    for op in c.ops:
        code = op[0]
        if code == g.OP_REG:
            regs[op[1]] = op[2]
        elif code == g.OP_COPY and op[1] == VRAM32 + g.REGION:
            off, n = op[2][1], op[3]
            region = struct.unpack_from(f"<{n}I", (blobs or BLOBS).data, off)
        elif code == g.OP_RENDER:
            def need(off, what):
                if PVR + off not in regs:
                    raise SetupError(f"{c.name}: {what} not written before the render")
                return regs[PVR + off]
            w = (need(g.FB_X_CLIP, "FB_X_CLIP") >> 16) + 1
            h = (need(g.FB_Y_CLIP, "FB_Y_CLIP") >> 16) + 1
            tw, th = -(-w // 32), -(-h // 32)
            clip = need(g.TA_GLOB_TILE_CLIP, "TA_GLOB_TILE_CLIP")
            if (clip & 0x3F) + 1 < tw or ((clip >> 16) & 0xF) + 1 < th:
                raise SetupError(f"{c.name}: tile clip {clip:08X} does not cover {w} x {h}")
            ctw, cth = (clip & 0x3F) + 1, ((clip >> 16) & 0xF) + 1
            if region is None:
                raise SetupError(f"{c.name}: no region array written in this case")
            words = list(region)
            if words[0] == 0x10000000:          # KOS's dummy first region
                words = words[6:]
            seen = []
            area = g.OPB_WORDS * 4 * ctw * cth
            for k in range(0, len(words), 6):
                ctl = words[k]
                x, y = (ctl >> 2) & 0x3F, (ctl >> 8) & 0x3F
                last = bool(ctl & 0x80000000)
                if last != (k + 6 == len(words)):
                    raise SetupError(f"{c.name}: last-region bit on entry {k // 6} of {len(words) // 6}")
                for lst in range(5):
                    ptr = words[k + 1 + lst]
                    if ptr & 0x80000000:
                        continue
                    want = g.OL_BASE + lst * area + (y * ctw + x) * g.OPB_WORDS * 4
                    if ptr != want:
                        raise SetupError(f"{c.name}: tile ({x},{y}) list {lst} at {ptr:X}, TA puts it at {want:X}")
                seen.append((x, y))
            missing = {(x, y) for x in range(tw) for y in range(th)} - set(seen)
            if missing or len(seen) != len(set(seen)):
                raise SetupError(f"{c.name}: region array tiles {sorted(seen)} for {w} x {h}")
            nxt = need(g.TA_NEXT_OPB_INIT, "TA_NEXT_OPB_INIT")
            if not g.OL_BASE + 5 * area <= nxt < g.OL_LIMIT:
                raise SetupError(f"{c.name}: TA_NEXT_OPB_INIT {nxt:X} inside the list heads")
            if need(g.REGION_BASE, "REGION_BASE") != g.REGION:
                raise SetupError(f"{c.name}: REGION_BASE")


# ---------------------------------------------------------------------------
# helpers
# ---------------------------------------------------------------------------
def finish(c):
    c.render("R")
    w, h, bpp, tgt = c.geom
    c.hash(VRAM32 + tgt, w * bpp, w * bpp, h, "FB")


def raw16(w, h, fn, twid=True):
    buf = bytearray(2 * w * h)
    for y in range(h):
        for x in range(w):
            i = g.tw_index(x, y, w, h) if twid else y * w + x
            struct.pack_into("<H", buf, 2 * i, fn(x, y) & 0xFFFF)
    return bytes(buf)


def palette_ops(c, entries, mode=3):
    c.reg(g.PAL_RAM_CTRL, mode)
    full = list(entries) + [0] * (1024 - len(entries))
    c.copy(PVR + g.PALETTE, struct.pack("<1024I", *full))


def pal8(c, k, w, h, fn):
    return g.tex_at(c, k, g.tex_pal(w, h, 8, fn))


def uvcode(x, y):
    return (x << 6) | y


PAT = [(255, 255, 0, 0), (0, 0, 255, 0), (128, 0, 0, 255), (64, 255, 255, 255)]   # A R G B, 2 x 2


@case("WARMUP", "warmup")
def _(c):
    """an unhashed first render (Flycast skips the first render after boot)"""
    setup(c, 32, 32, lists=[L_OP])
    ta = TA()
    ta.poly(L_OP, quad(0, 0, 32, 32, 1.0, base=0xFFFFFFFF))
    ta.end()
    c.ta_send(ta)
    c.render("R")


@case("TIMING", "timing")
def _(c):
    """vblank, CPU, TMU0 and RTC rates against each other"""
    c.call("vbl_rtc", ["VBL120_cyc", "VBL120_tmu", "RTC_vbl", "RTC_cyc", "RTC_tmu"], 120)


# ---------------------------------------------------------------------------
# HALF_OFFSET bit by bit
# ---------------------------------------------------------------------------
def _ho_case(name, half):
    @case(name, "halfoff")
    def _(c):
        setup(c, 64, 64, lists=[L_OP], half=half)
        palette_ops(c, [argb(*p) for p in PAT])
        t_uv = g.tex_at(c, 0, raw16(64, 64, uvcode))
        t_bl = pal8(c, 0x2000, 8, 8, lambda x, y: (y & 1) * 2 + (x & 1))
        ta = TA()
        for k, f in enumerate((0.0, 0.25, 0.5, 0.75)):          # disc 8's ADDR_SUB bands
            y0 = 8 * k + f
            for (x0, x1, u0, u1, v0, v1) in ((f, 32 + f, 0, 32, 8 * k, 8 * k + 7),
                                              (32 + f, 64 + f, 0, 8, 2 * k, 2 * k + 1.75)):
                ta.poly(L_OP, quad(x0, y0, x1, y0 + 7, 1.0, u=(u0 / 64, u1 / 64, u0 / 64, u1 / 64),
                                   v=(v0 / 64, v0 / 64, v1 / 64, v1 / 64), base=0xFFFFFFFF),
                        tsp_w=tsp(filt=0, shade=0, us=64, vs=64), tcw_w=tcw(t_uv, 1), tex=1)
        # bilinear: texels 3..7 across 64 pixels, 3..5 down 32 (16x)
        ta.poly(L_OP, quad(0, 32, 64, 64, 1.0, u=(3 / 8, 7 / 8, 3 / 8, 7 / 8), v=(3 / 8, 3 / 8, 5 / 8, 5 / 8),
                           base=0xFFFFFFFF),
                tsp_w=tsp(filt=1, shade=0, us=8, vs=8, use_alpha=1), tcw_w=tcw(t_bl, 6), tex=1)
        ta.end()
        c.ta_send(ta)
        finish(c)


for _h in (0, 1, 2, 4):
    _ho_case(f"HO_{_h}", _h)


# ---------------------------------------------------------------------------
# Bilinear at 32x and 4x
# ---------------------------------------------------------------------------
@case("BILIN32", "bilinear")
def _(c):
    """2 x 2 pattern, texels 3..5 over 64 pixels both ways (32x)"""
    setup(c, 64, 64, lists=[L_OP])
    palette_ops(c, [argb(*p) for p in PAT])
    t = pal8(c, 0, 8, 8, lambda x, y: (y & 1) * 2 + (x & 1))
    ta = TA()
    ta.poly(L_OP, quad(0, 0, 64, 64, 1.0, u=(3 / 8, 5 / 8, 3 / 8, 5 / 8), v=(3 / 8, 3 / 8, 5 / 8, 5 / 8),
                       base=0xFFFFFFFF),
            tsp_w=tsp(filt=1, shade=0, us=8, vs=8, use_alpha=1), tcw_w=tcw(t, 6), tex=1)
    ta.end()
    c.ta_send(ta)
    finish(c)


RND16 = [tuple(random.Random(1009 * i + 7).randrange(256) for _ in range(4)) for i in range(256)]


@case("BILIN4", "bilinear")
def _(c):
    """16 x 16 texels of random ARGB, 4x: texels 0..16 over 64 pixels"""
    setup(c, 64, 64, lists=[L_OP])
    palette_ops(c, [argb(*p) for p in RND16])
    t = pal8(c, 0, 16, 16, lambda x, y: y * 16 + x)
    ta = TA()
    ta.poly(L_OP, quad(0, 0, 64, 64, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 1.0, 1.0), base=0xFFFFFFFF),
            tsp_w=tsp(filt=1, shade=0, us=16, vs=16, use_alpha=1), tcw_w=tcw(t, 6), tex=1)
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---------------------------------------------------------------------------
# 1555 expansion
# ---------------------------------------------------------------------------
@case("EXP1555", "expand")
def _(c):
    """8-row bands: 1555 R, G, B ramps (alpha 1), grey ramp with alpha 0"""
    setup(c, 64, 32, lists=[L_OP])
    rows = [lambda x: 0x8000 | (x & 31) << 10, lambda x: 0x8000 | (x & 31) << 5, lambda x: 0x8000 | (x & 31),
            lambda x: (x & 31) * 0x421]
    ta = TA()
    for r, fn in enumerate(rows):
        addr = g.tex_at(c, 0x1000 * r, raw16(64, 8, lambda x, y: fn(x), twid=False))
        ta.poly(L_OP, quad(0, 8 * r, 64, 8 * r + 8, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 1.0, 1.0),
                           base=0xFFFFFFFF),
                tsp_w=tsp(filt=0, shade=0, us=64, vs=8, use_alpha=1), tcw_w=tcw(addr, 0, twid=0), tex=1)
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---------------------------------------------------------------------------
# Blending
# ---------------------------------------------------------------------------
SRC_RGB, DST_RGB = (0xFF, 0x80, 0x10), (0x20, 0x90, 0xF0)


@case("BLEND", "blend")
def _(c):
    """row 8s + d: source instruction s, destination d; column x: source
    alpha x over a destination with alpha 255 - x"""
    setup(c, 256, 64, lists=[L_OP, L_TR])
    palette_ops(c, [argb(i, *SRC_RGB) for i in range(256)] + [argb(255 - i, *DST_RGB) for i in range(256)])
    addr = pal8(c, 0, 256, 8, lambda x, y: x)
    uv = dict(u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 0.125, 0.125))
    ta = TA()
    ta.poly(L_OP, quad(0, 0, 256, 64, 1.0, base=0xFFFFFFFF, **uv),
            tsp_w=tsp(filt=0, shade=0, us=256, vs=8, use_alpha=1), tcw_w=tcw(addr, 6, pal=1), tex=1)
    ta.end()
    for s in range(8):
        for d in range(8):
            r = 8 * s + d
            ta.poly(L_TR, quad(0, r, 256, r + 1, 2.0, base=0xFFFFFFFF, **uv),
                    tsp_w=tsp(src=s, dst=d, filt=0, shade=0, us=256, vs=8, use_alpha=1), tcw_w=tcw(addr, 6), tex=1)
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---------------------------------------------------------------------------
# Dither
# ---------------------------------------------------------------------------
def _dither_case(name, mode):
    @case(name, "dither")
    def _(c):
        """grey value 64 k + x in band k (8 rows each), alpha the same"""
        setup(c, 64, 32, lists=[L_OP], fbmode=mode, dither=1)
        palette_ops(c, [argb(i, i, i, i) for i in range(256)])
        addr = pal8(c, 0, 64, 32, lambda x, y: 64 * (y // 8) + x)
        ta = TA()
        ta.poly(L_OP, quad(0, 0, 64, 32, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 1.0, 1.0), base=0xFFFFFFFF),
                tsp_w=tsp(filt=0, shade=0, us=64, vs=32, use_alpha=1), tcw_w=tcw(addr, 6), tex=1)
        ta.end()
        c.ta_send(ta)
        finish(c)


_dither_case("DITHER_565", 1)
_dither_case("DITHER_4444", 2)


# ---------------------------------------------------------------------------
# Fog
# ---------------------------------------------------------------------------
def fog_v(index, frac):
    """FOG_DENSITY 1.0 x 1/w for a table index and a fraction within it"""
    e, m = divmod(index, 16)
    return 2.0 ** e * (1 + (m + frac) / 16)


FOG_ROWS = [((37 * j + 11) & 255, (91 * j + 200) & 255, (53 * j + 5) & 255) for j in range(32)]


@case("FOG_BLEND", "fog")
def _(c):
    """column x: fog value 4x + 3 (entry x, both bytes); row y: texel colour
    FOG_ROWS[y] (decal); fog colour 0xC08040"""
    setup(c, 64, 32, lists=[L_OP], fog=(0x00C08040, 0x00FFFFFF, 0x8000, 0xFFFFFFFF, 0))
    g.fog_table_ops(c, [((4 * i + 3) << 8) | (4 * i + 3) if i < 64 else 0xFFFF for i in range(128)])
    palette_ops(c, [argb(255, *rgb) for rgb in FOG_ROWS])
    addr = pal8(c, 0, 8, 32, lambda x, y: y)
    ta = TA()
    for x in range(64):
        ta.poly(L_OP, quad(x, 0, x + 1, 32, fog_v(x, 0.5), u=(0.5 / 8,) * 4, v=(0.0, 0.0, 1.0, 1.0),
                           base=0xFFFFFFFF),
                isp_w=isp(depth=7, tex=1), tsp_w=tsp(fog=0, filt=0, shade=0, us=8, vs=32), tcw_w=tcw(addr, 6),
                tex=1, gour=0)
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("FOG_INTERP", "fog")
def _(c):
    """rows 0-15: entry 56 (0x40, 0xC0) at fraction x / 64; rows 16-31: entry
    57 (0xC0, 0x40); black polygons, white fog"""
    setup(c, 64, 32, lists=[L_OP], fog=(0x00FFFFFF, 0x00FFFFFF, 0x8000, 0xFFFFFFFF, 0))
    g.fog_table_ops(c, [0x40C0 if i == 56 else 0xC040 if i == 57 else 0 for i in range(128)])
    ta = TA()
    for band, idx in ((0, 56), (1, 57)):
        for x in range(64):
            ta.poly(L_OP, quad(x, 16 * band, x + 1, 16 * band + 16, fog_v(idx, x / 64), base=0xFF000000),
                    isp_w=isp(depth=7), tsp_w=tsp(fog=0), gour=0)
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---------------------------------------------------------------------------
# TA writes with bit 20 clear and set (last: they overwrite most of VRAM)
# ---------------------------------------------------------------------------
def _opb_case(name, alloc):
    @case(name, "opb")
    def _(c):
        setup(c, 64, 64, lists=[L_OP, L_TR], alloc=alloc, fill=False)
        for lo, hi in SCAN_RANGES:
            c.fill(VRAM32 + lo, FILL, (hi - lo) // 4)
        ta = TA()
        for k in range(20):
            x, y = (k % 5) * 6, (k // 5) * 6
            ta.poly(L_OP, [{"x": x, "y": y, "z": 1.0, "base": 0xFFFFFFFF},
                           {"x": x + 4, "y": y, "z": 1.0, "base": 0xFFFFFFFF},
                           {"x": x, "y": y + 4, "z": 1.0, "base": 0xFFFFFFFF}])
        ta.poly(L_OP, [{"x": 40, "y": 40, "z": 1.0, "base": 0xFFFFFFFF}, {"x": 60, "y": 40, "z": 1.0,
                       "base": 0xFFFFFFFF}, {"x": 40, "y": 60, "z": 1.0, "base": 0xFFFFFFFF}])
        ta.end()
        ta.poly(L_TR, quad(0, 0, 64, 64, 2.0, base=0x80FFFFFF), tsp_w=tsp(src=g.SRC_A, dst=g.INV_SRC_A, use_alpha=1))
        ta.end()
        c.ta_send(ta)
        c.read(PVR + 0x134, "TA_NEXT_OPB")
        c.read(PVR + 0x138, "TA_ITP_CURRENT")
        c.read(PVR + g.TA_ALLOC_CTRL, "TA_ALLOC_CTRL")
        for k, (lo, hi) in enumerate(SCAN_RANGES):
            c.call("vram_scan", [f"S{k}_count"] + [f"S{k}_{n}{i}" for i in range(SCAN_HITS) for n in ("a", "v")],
                   VRAM32 + lo, (hi - lo) // 4, FILL)


_opb_case("OPB_UP", p7.ALLOC_UP)
_opb_case("OPB_DOWN", g.ALLOC_CTRL)


# ---------------------------------------------------------------------------
def build_cases():
    if getattr(build_cases, "done", None):
        return build_cases.done
    boot = g.Case("BOOT", "boot")          # case 0 runs before the video / timer set-up
    for nm in ("PT_ALPHA_REF", "FPU_PARAM_CFG", "TA_ALLOC_CTRL", "HALF_OFFSET"):
        boot.read(PVR + getattr(g, nm), nm)
    out = [boot]
    for name, area, fn in CASES:
        c = g.Case(name, area)
        fn(c)
        check_case(c)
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
    L = ["! generated by probe9_gen.py (do not edit)",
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
                elif isinstance(w, tuple) and w[0] == "func":
                    words.append(w[1])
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
    with open(os.path.join(gen, "probe9_data.s"), "w") as f:
        f.write("\n".join(L) + "\n")
    import probe5_gen
    with open(os.path.join(gen, "probe9_aica.s"), "w") as f:
        f.write("! generated by probe9_gen.py: ARM7 held, silent, channels off\n" +
                "\n".join(probe5_gen.emit_list("aica_init_list", probe5_gen.list_init())) + "\n")
    with open(os.path.join(gen, "probe9_blobs.s"), "w") as f:
        f.write("! generated by probe9_gen.py\n    .align 32\nblobs:\n    .incbin \"blobs.bin\"\nblobs_end:\n")
    raw = sum(16 * (h[4] // 4) * (h[5] // 4) for h in ALL_HASHES)
    T = [f"# probe disc 9: {len(cases)} cases, {nres} result words, {len(ALL_HASHES)} hashes "
         f"({raw} bytes of dumped pixels), blobs {len(BLOBS.data)} bytes; every render passed check_case"]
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
