#!/usr/bin/env python3
"""Generated data for hardware probe disc 6 (probe6.s): PowerVR rendering
exactness, render / TA timing, ARM7 FIQ and contention, CH2 DMA to the TA.

Original work, MIT licence (part of illbleed-recomp / the game repository).  Every texture,
TA list and palette is synthetic (made here); no game data is used.

The disc is a small interpreter: each CASE is a list of OPS (register
writes, VRAM copies, a TA list sent through the store queues, a render, a
framebuffer hash, ...) that this script builds.  Ops that produce results
append 32-bit words to the result area in a fixed order, so the decoder
(qr_decode6.py) rebuilds the layout from this same file.

Writes into <out>/gen/:
  qr_tables.s / qr_tables_data.s   QR tables (qrgen.py)
  probe6_data.s                    case table, op lists, blobs (.incbin), the
                                   ARM7 programs, the baked expected hashes
  blobs.bin                        all blobs (TA lists, textures, region arrays)
  cases.txt                        what every case and result word is

Op words (probe6.s run_ops):
  0x01 REG  addr value             32-bit store
  0x02 COPY dst src nwords         32-bit copy (src in RAM, dst VRAM / regs)
  0x03 FILL dst value nwords
  0x04 TA   src nbytes mask        store queues to 0x10000000, wait for ISTNRM
                                   mask -> [push cycles, wait cycles|-1, ISTERR]
  0x05 YUV  src nbytes             store queues to 0x10800000, wait bit 6
                                   -> [push, wait|-1, TA_YUV_TEX_CNT]
  0x06 RENDER                      STARTRENDER, poll ISTNRM bits 0-2
                                   -> [cyc bit0, cyc bit1, cyc bit2, ISTERR]
  0x07 HASH addr pitch rowbytes rows index
                                   4x4 blocks, FNV-1a 32 each -> 16 words;
                                   compared with the baked table, the first
                                   wrong block is dumped (budget permitting)
  0x08 READ addr                   -> [value]
  0x09 DREAD addr                  read, no result (TA_LIST_INIT read-back)
  0x0A WAIT ticks                  TMU0 ticks
  0x10 CALL fn nres a0 a1 a2       fn(r4=a0, r5=a1, r6=a2, r7=results) -> nres words
  0x00 END
"""
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qrgen  # noqa: E402
from probe4_gen import ArmAsm  # noqa: E402

VERSION = 0x0600
OP_END, OP_REG, OP_COPY, OP_FILL, OP_TA, OP_YUV, OP_RENDER, OP_HASH, OP_READ, OP_DREAD, OP_WAIT = range(11)
OP_CALL = 0x10

# ---------------------------------------------------------------------------
# VRAM plan (32-bit path offsets unless said otherwise).  32-bit offsets A
# below 4 MB use the even words of 64-bit-path [0, 2A); 4-6 MB the odd words
# of 64-bit [0, 4 MB).  Textures live in 64-bit [4 MB, 8 MB).
# ---------------------------------------------------------------------------
DISP = 0x000000                 # display 640x480 RGB565
TARGET = 0x130000               # render target (64x64 cases, 640x480 timing cases)
OL_BASE, OL_LIMIT = 0x400000, 0x480000
REGION = 0x480000               # region array
PARAM_BASE = 0x500000           # ISP parameters; background polygon at +0
TA_ISP_BASE, TA_ISP_LIMIT = 0x500400, 0x5E0000
BG_ALT = 0x5F0000               # the background-tag test's second polygon
TEX = 0x400000                  # 64-bit path texture area [4 MB, 8 MB)
TEX_END = 0x800000

PVR = 0xA05F8000
VRAM32 = 0xA5000000
VRAM64 = 0xA4000000
OPB_WORDS = 16                  # TA_ALLOC_CTRL size 2 for every list
ALLOC_CTRL = 0x00100000 | (2 << 16) | (2 << 12) | (2 << 8) | (2 << 4) | 2
LIST_IRQ = {0: 1 << 7, 1: 1 << 8, 2: 1 << 9, 3: 1 << 10, 4: 1 << 21}
L_OP, L_OM, L_TR, L_TM, L_PT = range(5)

# PVR register offsets
SOFTRESET, STARTRENDER, PARAM_BASE_R, REGION_BASE, SPAN_SORT_CFG = 0x08, 0x14, 0x20, 0x2C, 0x30
FB_W_CTRL, FB_W_LINESTRIDE, FB_W_SOF1, FB_W_SOF2, FB_X_CLIP, FB_Y_CLIP = 0x48, 0x4C, 0x60, 0x64, 0x68, 0x6C
FPU_SHAD_SCALE, FPU_CULL_VAL, FPU_PARAM_CFG, HALF_OFFSET, FPU_PERP_VAL = 0x74, 0x78, 0x7C, 0x80, 0x84
ISP_BACKGND_D, ISP_BACKGND_T, ISP_FEED_CFG = 0x88, 0x8C, 0x98
FOG_COL_RAM, FOG_COL_VERT, FOG_DENSITY, FOG_CLAMP_MAX, FOG_CLAMP_MIN = 0xB0, 0xB4, 0xB8, 0xBC, 0xC0
TEXT_CONTROL, SCALER_CTL, PAL_RAM_CTRL, PT_ALPHA_REF = 0xE4, 0xF4, 0x108, 0x11C
TA_OL_BASE, TA_ISP_BASE_R, TA_OL_LIMIT, TA_ISP_LIMIT_R = 0x124, 0x128, 0x12C, 0x130
TA_GLOB_TILE_CLIP, TA_ALLOC_CTRL, TA_LIST_INIT = 0x13C, 0x140, 0x144
TA_YUV_TEX_BASE, TA_YUV_TEX_CTRL, TA_YUV_TEX_CNT, TA_NEXT_OPB_INIT = 0x148, 0x14C, 0x150, 0x164
FOG_TABLE, PALETTE = 0x200, 0x1000
ISTERR = 0xA05F6908


def f32(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def argb(a, r, g, b):
    return (a & 255) << 24 | (r & 255) << 16 | (g & 255) << 8 | (b & 255)


# ---------------------------------------------------------------------------
# Parameter words
# ---------------------------------------------------------------------------
def pcw(ptype, lst, tex=0, off=0, gour=1, uv16=0, col=0, vol=0, shadow=0, clip=0, eos=0):
    return ((ptype << 29) | (eos << 28) | (lst << 24) | (clip << 16) | (shadow << 7) | (vol << 6)
            | (col << 4) | (tex << 3) | (off << 2) | (gour << 1) | uv16)


def isp(depth=6, cull=0, zwd=0, tex=0, off=0, gour=1, uv16=0):
    return (depth << 29) | (cull << 27) | (zwd << 26) | (tex << 25) | (off << 24) | (gour << 23) | (uv16 << 22)


def tsp(src=1, dst=0, srcsel=0, dstsel=0, fog=2, clamp=0, use_alpha=0, ign_ta=0, flip=0, clampuv=0, filt=0,
        ss=0, dadj=4, shade=0, us=8, vs=8):
    lg = {8: 0, 16: 1, 32: 2, 64: 3, 128: 4, 256: 5, 512: 6, 1024: 7}
    return ((src << 29) | (dst << 26) | (srcsel << 25) | (dstsel << 24) | (fog << 22) | (clamp << 21)
            | (use_alpha << 20) | (ign_ta << 19) | (flip << 17) | (clampuv << 15) | (filt << 13) | (ss << 12)
            | (dadj << 8) | (shade << 6) | (lg[us] << 3) | lg[vs])


def tcw(addr, fmt, vq=0, twid=1, stride=0, mip=0, pal=0):
    """fmt 0 1555, 1 565, 2 4444, 3 YUV422, 4 bump, 5 PAL4, 6 PAL8; addr 64-bit path"""
    assert addr % 8 == 0 and TEX <= addr < TEX_END, hex(addr)
    w = (mip << 31) | (vq << 30) | (fmt << 27) | ((addr >> 3) & 0x1FFFFF)
    if fmt == 5:
        w |= (pal & 63) << 21
    elif fmt == 6:
        w |= (pal & 3) << 25
    else:
        w |= ((0 if twid else 1) << 26) | (stride << 25)
    return w


def uv16p(u, v):
    return (f32(u) & 0xFFFF0000) | (f32(v) >> 16)


# blend instructions
ZERO, ONE, OTHER, INV_OTHER, SRC_A, INV_SRC_A, DST_A, INV_DST_A = range(8)


class TA:
    """A TA parameter stream (32-byte units)."""

    def __init__(self):
        self.b = bytearray()
        self.lists = []
        self.cur = None

    def unit(self, words):
        assert len(words) in (8, 16), len(words)
        self.b += struct.pack(f"<{len(words)}I", *[w & 0xFFFFFFFF for w in words])

    def _open(self, lst):
        if self.cur is None:
            assert lst not in self.lists, f"list {lst} sent twice"
            self.cur = lst
            self.lists.append(lst)
        assert self.cur == lst, f"list {lst} while {self.cur} is open"

    def end(self):
        assert self.cur is not None
        self.unit([0] * 8)
        self.cur = None

    def clip(self, x0, y0, x1, y1):
        self.unit([0x20000000, 0, 0, 0, x0, y0, x1, y1])

    # ---- polygons ----
    def poly(self, lst, verts, *, isp_w=None, tsp_w=None, tcw_w=0, col="packed", tex=0, off=0, gour=1,
             uv16=0, shadow=0, face=None, face_off=None, clip=0):
        """verts: dicts x y z [u v] base (packed ARGB, float tuple or intensity) [off]"""
        self._open(lst)
        cm = {"packed": 0, "float": 1, "int1": 2, "int2": 3}[col]
        p = pcw(4, lst, tex, off, gour, uv16, cm, 0, shadow, clip)
        iw = isp_w if isp_w is not None else isp()
        iw = (iw & ~(0xF << 22)) | (tex << 25) | (off << 24) | (gour << 23) | (uv16 << 22)
        tw = tsp_w if tsp_w is not None else tsp()
        if cm == 2 and tex and off:
            self.unit([p, iw, tw, tcw_w, 0, 0, 0, 0] + [f32(c) for c in face] + [f32(c) for c in face_off])
        elif cm == 2:
            self.unit([p, iw, tw, tcw_w] + [f32(c) for c in face])
        else:
            self.unit([p, iw, tw, tcw_w, 0, 0, 0, 0])
        for i, v in enumerate(verts):
            vp = 0xF0000000 if i == len(verts) - 1 else 0xE0000000
            xyz = [vp, f32(v["x"]), f32(v["y"]), f32(v["z"])]
            if not tex:
                if cm == 0:
                    self.unit(xyz + [0, 0, v["base"], 0])
                elif cm == 1:
                    self.unit(xyz + [f32(c) for c in v["base"]])
                else:
                    self.unit(xyz + [0, 0, f32(v["base"]), 0])
            else:
                uvw = [uv16p(v["u"], v["v"]), 0] if uv16 else [f32(v["u"]), f32(v["v"])]
                if cm == 0:
                    self.unit(xyz + uvw + [v["base"], v.get("off", 0)])
                elif cm == 1:
                    self.unit(xyz + uvw + [0, 0] + [f32(c) for c in v["base"]] +
                              [f32(c) for c in v.get("off", (0, 0, 0, 0))])
                else:
                    self.unit(xyz + uvw + [f32(v["base"]), f32(v.get("off", 0))])

    def poly2(self, lst, verts, *, isp_w=None, tsp0, tcw0=0, tsp1, tcw1=0, col="packed", tex=0, off=0,
              gour=1, face0=None, face1=None):
        """two-volume polygon: verts carry base0/base1 (and u0 v0 u1 v1 off0 off1 when textured)"""
        self._open(lst)
        cm = {"packed": 0, "int1": 2}[col]
        p = pcw(4, lst, tex, off, gour, 0, cm, 1, 1)
        iw = isp_w if isp_w is not None else isp()
        iw = (iw & ~(0xF << 22)) | (tex << 25) | (off << 24) | (gour << 23)
        if cm == 2:
            self.unit([p, iw, tsp0, tcw0, tsp1, tcw1, 0, 0] + [f32(c) for c in face0] + [f32(c) for c in face1])
        else:
            self.unit([p, iw, tsp0, tcw0, tsp1, tcw1, 0, 0])
        for i, v in enumerate(verts):
            vp = 0xF0000000 if i == len(verts) - 1 else 0xE0000000
            xyz = [vp, f32(v["x"]), f32(v["y"]), f32(v["z"])]
            cv = (lambda k: v[k]) if cm == 0 else (lambda k: f32(v[k]))
            if not tex:
                self.unit(xyz + [cv("base0"), cv("base1"), 0, 0])
            else:
                self.unit(xyz + [f32(v["u0"]), f32(v["v0"]), cv("base0"), cv("off0") if "off0" in v else 0,
                                 f32(v["u1"]), f32(v["v1"]), cv("base1"), cv("off1") if "off1" in v else 0,
                                 0, 0, 0, 0])

    def sprite(self, lst, quads, *, isp_w=None, tsp_w=None, tcw_w=0, tex=0, off=0, base=0xFFFFFFFF, offc=0):
        """quads: list of 4 corners (x, y, z, u, v); D's z/uv are ignored by the hardware"""
        self._open(lst)
        p = pcw(5, lst, tex, off, 0, tex, 0)
        iw = isp_w if isp_w is not None else isp()
        iw = (iw & ~(0xF << 22)) | (tex << 25) | (off << 24) | (tex << 22)
        self.unit([p, iw, tsp_w if tsp_w is not None else tsp(), tcw_w, base, offc, 0, 0])
        for q in quads:
            a, b, c, d = q
            uvs = [uv16p(a[3], a[4]), uv16p(b[3], b[4]), uv16p(c[3], c[4])] if tex else [0, 0, 0]
            self.unit([0xF0000000, f32(a[0]), f32(a[1]), f32(a[2]), f32(b[0]), f32(b[1]), f32(b[2]), f32(c[0]),
                       f32(c[1]), f32(c[2]), f32(d[0]), f32(d[1]), 0] + uvs)

    def modvol(self, lst, tris, last_instr, cull=0):
        """one volume: triangles ((x,y,z) x 3); the last one under a header with
        last_instr (1 inside-last, 2 outside-last)"""
        self._open(lst)
        for k, t in enumerate(tris):
            if k == 0 or k == len(tris) - 1:
                ins = last_instr if k == len(tris) - 1 else 0
                self.unit([pcw(4, lst, 0, 0, 0, 0, 0), (ins << 29) | (cull << 27), 0, 0, 0, 0, 0, 0])
            w = [0xF0000000]
            for p3 in t:
                w += [f32(p3[0]), f32(p3[1]), f32(p3[2])]
            self.unit(w + [0] * 6)


def quad(x0, y0, x1, y1, z, **kv):
    """strip of 4 vertices; per-corner values from kv: key -> value or 4-tuple (TL, TR, BL, BR)"""
    pts = [(x0, y0), (x1, y0), (x0, y1), (x1, y1)]
    out = []
    for i, (x, y) in enumerate(pts):
        v = {"x": x, "y": y, "z": z}
        for k, val in kv.items():
            v[k] = val[i] if isinstance(val, tuple) else val
        out.append(v)
    return out


def fquad(x0, y0, x1, y1, z, **kv):
    """quad() for float colours: base/off are 4-tuples of corner tuples"""
    pts = [(x0, y0), (x1, y0), (x0, y1), (x1, y1)]
    out = []
    for i, (x, y) in enumerate(pts):
        v = {"x": x, "y": y, "z": z}
        for k, val in kv.items():
            v[k] = val[i] if isinstance(val, list) else val
        out.append(v)
    return out


def box_volume(x0, y0, x1, y1, z_near, z_far):
    """closed volume, axis-aligned in screen space: near and far quads (the
    side faces have no area on screen)"""
    a = [(x0, y0, z_near), (x1, y0, z_near), (x0, y1, z_near), (x1, y1, z_near)]
    b = [(x0, y0, z_far), (x1, y0, z_far), (x0, y1, z_far), (x1, y1, z_far)]
    return [(a[0], a[1], a[2]), (a[1], a[3], a[2]), (b[0], b[2], b[1]), (b[1], b[2], b[3])]


# ---------------------------------------------------------------------------
# Textures (64-bit path bytes)
# ---------------------------------------------------------------------------
def spread(v):
    s = 0
    for i in range(11):
        s |= ((v >> i) & 1) << (2 * i)
    return s


def tw_index(x, y, w, h):
    m = min(w, h)
    bits = m.bit_length() - 1
    idx = spread(y & (m - 1)) | spread(x & (m - 1)) << 1
    blk = (x >> bits) if w > h else (y >> bits)
    return idx + (blk << (2 * bits))


def pack16(fmt, a, r, g, b):
    if fmt == 0:
        return (0x8000 if a >= 128 else 0) | (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3)
    if fmt == 1:
        return (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)
    if fmt == 2:
        return (a >> 4) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | (b >> 4)
    raise ValueError(fmt)


def pat_rgba(x, y, w, h, seed=0):
    """a texture pattern whose neighbouring texels all differ (filtering shows)"""
    r = (x * 255 // max(1, w - 1)) ^ (seed * 37 & 0xFF)
    g = (y * 255 // max(1, h - 1))
    b = 255 if (x ^ y) & 1 else (x * 7 + y * 13 + seed * 11) & 0xFF
    a = ((x + y) * 255 // max(1, w + h - 2)) if (x // 2 + y // 2) & 1 else 255 - ((x * 3 + y) & 0x7F)
    return a & 255, r & 255, g & 255, b & 255


def tex16(w, h, fmt, twid=True, stride=None, fn=None):
    fn = fn or (lambda x, y: pat_rgba(x, y, w, h))
    pitch = stride or w
    buf = bytearray(2 * (w * h if twid else pitch * h))
    for y in range(h):
        for x in range(w):
            i = tw_index(x, y, w, h) if twid else y * pitch + x
            struct.pack_into("<H", buf, 2 * i, pack16(fmt, *fn(x, y)))
    return bytes(buf)


def tex_vq(w, h, fmt, ncb=256, seed=0):
    """codebook (2 KB; entries past ncb are left as a marker pattern) + twiddled index bytes"""
    cb = bytearray(b"\xA5\x5A" * 1024)
    for k in range(ncb):
        for sub in range(4):
            sx, sy = sub >> 1, sub & 1
            a = (k * 17 + sub * 64) & 255
            r = (k * 29 + sx * 120) & 255
            g = (k * 53 + sy * 120 + seed) & 255
            b = (k * 7 + sub * 50) & 255
            struct.pack_into("<H", cb, 8 * k + 2 * sub, pack16(fmt, a, r, g, b))
    idx = bytearray((w // 2) * (h // 2))
    for by in range(h // 2):
        for bx in range(w // 2):
            idx[tw_index(bx, by, w // 2, h // 2)] = (bx * 7 + by * 13 + (bx * by) // 3) % ncb
    return bytes(cb), bytes(idx)


def tex_pal(w, h, bits, fn):
    """PAL4 / PAL8, twiddled; fn(x, y) -> index"""
    if bits == 8:
        buf = bytearray(w * h)
        for y in range(h):
            for x in range(w):
                buf[tw_index(x, y, w, h)] = fn(x, y) & 255
        return bytes(buf)
    buf = bytearray(w * h // 2)
    for y in range(h):
        for x in range(w):
            i = tw_index(x, y, w, h)
            v = fn(x, y) & 15
            buf[i // 2] |= v << 4 if i & 1 else v
    return bytes(buf)


def tex_yuv422(w, h, twid=True):
    """texel pairs (x, x+1): word a = Y0 << 8 | U, b = Y1 << 8 | V"""
    buf = bytearray(2 * w * h)
    for y in range(h):
        for x in range(0, w, 2):
            y0 = 16 + (x * 219 // (w - 1))
            y1 = 16 + ((x + 1) * 219 // (w - 1))
            u = 16 + (y * 224 // (h - 1))
            v = 240 - ((x + y * 3) * 7 % 224)
            for xx, word in ((x, y0 << 8 | u), (x + 1, y1 << 8 | v)):
                i = tw_index(xx, y, w, h) if twid else y * w + xx
                struct.pack_into("<H", buf, 2 * i, word)
    return bytes(buf)


MIP_POINT = [0x3, 0x4, 0x8, 0x18, 0x58, 0x158, 0x558, 0x1558, 0x5558, 0x15558, 0x55558]


def tex_mip565(size):
    texels = MIP_POINT[size.bit_length() - 1] + size * size
    buf = bytearray(2 * texels)
    lv = 0
    s = size
    while s >= 1:
        off = MIP_POINT[s.bit_length() - 1]
        for y in range(s):
            for x in range(s):
                a, r, g, b = pat_rgba(x, y, s, s, lv)
                r = (r + lv * 60) & 255
                i = tw_index(x, y, s, s) if s > 1 else 0
                struct.pack_into("<H", buf, 2 * (off + i), pack16(1, a, r, g, b))
        s //= 2
        lv += 1
    return bytes(buf)


def yuv420_macroblock(mx, my):
    """384 bytes: U 8x8, V 8x8, Y 4 x 8x8 (TL, TR, BL, BR)"""
    U = bytes((40 + 20 * mx + 3 * i) & 255 for i in range(64))
    V = bytes((200 - 30 * my - 2 * i) & 255 for i in range(64))
    Y = bytearray()
    for q in range(4):
        qx, qy = q & 1, q >> 1
        for r in range(8):
            for c in range(8):
                Y.append((16 + ((mx * 16 + qx * 8 + c) * 7 + (my * 16 + qy * 8 + r) * 3)) & 255)
    return U + V + bytes(Y)


def yuv422_macroblock(mx, my):
    """512 bytes: U 8x16, V 8x16, Y 4 x 8x8"""
    U = bytes((60 + 17 * mx + 5 * i) & 255 for i in range(128))
    V = bytes((180 - 23 * my - 3 * i) & 255 for i in range(128))
    Y = bytearray()
    for q in range(4):
        qx, qy = q & 1, q >> 1
        for r in range(8):
            for c in range(8):
                Y.append((30 + ((mx * 16 + qx * 8 + c) * 5 + (my * 16 + qy * 8 + r) * 9)) & 255)
    return U + V + bytes(Y)


# ---------------------------------------------------------------------------
# Cases
# ---------------------------------------------------------------------------
class Blobs:
    def __init__(self):
        self.data = bytearray()
        self.index = {}

    def add(self, b):
        b = bytes(b) + b"\0" * (-len(b) % 4)
        if b in self.index:
            return self.index[b]
        self.data += b"\0" * (-len(self.data) % 32)
        off = len(self.data)
        self.data += b
        self.index[b] = off
        return off


BLOBS = Blobs()
FUNCS = {}          # name -> index into probe6.s call_tab
FUNC_NAMES = ["arm_test", "ch2_ta", "sh4_note"]


class Case:
    def __init__(self, name, area):
        self.name, self.area = name, area
        self.ops = []            # word lists; blob references as ("blob", offset)
        self.res = []            # (op index, result word names)
        self.hashes = []         # (hash index, label, block bytes)
        self.lists = []

    # raw ops
    def reg(self, off, val):
        a = PVR + off if off < 0x10000 else off
        self.ops.append([OP_REG, a, val & 0xFFFFFFFF])

    def copy(self, dst, data):
        o = BLOBS.add(data)
        self.ops.append([OP_COPY, dst, ("blob", o), (len(data) + 3) // 4])

    def fill(self, dst, val, nwords):
        self.ops.append([OP_FILL, dst, val & 0xFFFFFFFF, nwords])

    def read(self, addr, name):
        self.ops.append([OP_READ, addr])
        self.res.append(name)

    def dread(self, addr):
        self.ops.append([OP_DREAD, addr])

    def wait(self, ticks):
        self.ops.append([OP_WAIT, ticks])

    def call(self, fn, names, a0=0, a1=0, a2=0):
        m = lambda a: a if isinstance(a, tuple) else a & 0xFFFFFFFF  # noqa: E731
        self.ops.append([OP_CALL, ("func", fn), len(names), m(a0), m(a1), m(a2)])
        self.res += names

    def ta_send(self, ta, tag="TA"):
        assert ta.cur is None, "list left open"
        mask = 0
        for l in ta.lists:
            mask |= LIST_IRQ[l]
        o = BLOBS.add(ta.b)
        self.ops.append([OP_TA, ("blob", o), len(ta.b), mask])
        self.res += [f"{tag}_push", f"{tag}_wait", f"{tag}_isterr"]
        self.lists = sorted(set(self.lists) | set(ta.lists))

    def yuv_send(self, data):
        o = BLOBS.add(data)
        self.ops.append([OP_YUV, ("blob", o), len(data)])
        self.res += ["YUV_push", "YUV_wait", "YUV_cnt"]

    def render(self, tag="R"):
        self.ops.append([OP_RENDER])
        self.res += [f"{tag}_b0", f"{tag}_b1", f"{tag}_b2", f"{tag}_isterr"]

    def hash(self, addr, pitch, rowbytes, rows, label="FB"):
        assert rowbytes % 16 == 0 and rows % 4 == 0
        idx = len(ALL_HASHES)
        ALL_HASHES.append((self, label, addr, pitch, rowbytes, rows))
        HASH_FMT.append("yuv" if label == "YUVOUT" else getattr(self, "fbmode", 6))
        self.ops.append([OP_HASH, addr, pitch, rowbytes, rows, idx])
        self.res += [f"{label}_h{b}" for b in range(16)]
        self.hashes.append((idx, label, (rowbytes // 4) * (rows // 4)))
        return idx


ALL_HASHES = []
HASH_FMT = []       # per hash: FB_W_CTRL packmode, or "yuv"
CASES = []


def bg_poly(colours=(0xFF102030,) * 3, isp_w=0x90800000, tsp_w=0x20800440):
    w = [isp_w, tsp_w, 0]
    for (x, y), c in zip(((0.0, 0.0), (640.0, 0.0), (0.0, 480.0)), colours):
        w += [f32(x), f32(y), f32(0.2), c]
    return struct.pack("<15I", *w)


def region_array(tw, th, lists, presort=0):
    out = []
    area = OPB_WORDS * 4 * tw * th
    for y in range(th):
        for x in range(tw):
            ctl = (y << 8) | (x << 2) | (presort << 29)
            if x == tw - 1 and y == th - 1:
                ctl |= 0x80000000
            ent = [ctl]
            for l in range(5):
                ent.append(OL_BASE + l * area + (y * tw + x) * OPB_WORDS * 4 if l in lists else 0x80000000)
            out += ent
    return struct.pack(f"<{len(out)}I", *out)


def setup(c, *, w=64, h=64, fbmode=6, dither=0, kval=0, athr=0, target=None, bg=None, bgd=1e-4, presort=0,
          feed=0x00800408, shad=0, fog=(0x00FFFFFF, 0x00FFFFFF, 0xFF07, 0xFFFFFFFF, 0x00000000), scaler=0x400,
          bgt=None, lists=None, fill=True):
    """the state every render case starts from (TA reset and buffers, render
    registers, background, target cleared to a marker); lists = the TA lists
    the case will send (region array pointers for the others are 'empty')"""
    tw, th = w // 32, h // 32
    bpp = {0: 2, 1: 2, 2: 2, 3: 2, 4: 3, 5: 4, 6: 4}[fbmode]
    tgt = TARGET if target is None else target
    c.reg(SOFTRESET, 1)
    c.reg(SOFTRESET, 0)
    c.reg(TA_OL_BASE, OL_BASE)
    c.reg(TA_ISP_BASE_R, TA_ISP_BASE)
    c.reg(TA_OL_LIMIT, OL_LIMIT)
    c.reg(TA_ISP_LIMIT_R, TA_ISP_LIMIT)
    c.reg(TA_GLOB_TILE_CLIP, ((th - 1) << 16) | (tw - 1))
    c.reg(TA_ALLOC_CTRL, ALLOC_CTRL)
    c.reg(TA_NEXT_OPB_INIT, OL_BASE + 5 * OPB_WORDS * 4 * tw * th)
    c.reg(TA_LIST_INIT, 0x80000000)
    c.dread(PVR + TA_LIST_INIT)
    c.reg(ISTERR, 0xFFFFFFFF)
    c.region_lists = list(lists if lists is not None else range(5))
    c.lists = []
    c.copy(VRAM32 + REGION, region_array(tw, th, c.region_lists, presort))
    c.copy(VRAM32 + PARAM_BASE, bg_poly(*(bg if bg else ())))
    c.reg(PARAM_BASE_R, PARAM_BASE)
    c.reg(REGION_BASE, REGION)
    c.reg(SPAN_SORT_CFG, 0x101)
    c.reg(FPU_PARAM_CFG, 0x0027DF77)
    c.reg(HALF_OFFSET, 7)
    c.reg(FPU_PERP_VAL, 0)
    c.reg(FPU_CULL_VAL, f32(0.0))
    c.reg(FPU_SHAD_SCALE, shad)
    c.reg(ISP_FEED_CFG, feed)
    c.reg(ISP_BACKGND_D, f32(bgd))
    c.reg(ISP_BACKGND_T, bgt if bgt is not None else (1 << 24))
    c.reg(FOG_COL_RAM, fog[0])
    c.reg(FOG_COL_VERT, fog[1])
    c.reg(FOG_DENSITY, fog[2])
    c.reg(FOG_CLAMP_MAX, fog[3])
    c.reg(FOG_CLAMP_MIN, fog[4])
    c.reg(TEXT_CONTROL, 0)
    c.reg(PAL_RAM_CTRL, 0)
    c.reg(SCALER_CTL, scaler)
    c.reg(FB_W_CTRL, fbmode | (dither << 3) | (kval << 8) | (athr << 16))
    c.reg(FB_W_LINESTRIDE, w * bpp // 8)
    c.reg(FB_W_SOF1, tgt)
    c.reg(FB_W_SOF2, tgt)
    c.reg(FB_X_CLIP, (w - 1) << 16)
    c.reg(FB_Y_CLIP, (h - 1) << 16)
    if fill and not (tgt & 0x01000000):
        c.fill(VRAM32 + tgt, 0xA5A5A5A5, w * h * bpp // 4)
    c.geom = (w, h, bpp, tgt)
    c.fbmode = fbmode


def finish(c, label="FB", tag="R"):
    """render, then hash the target"""
    missing = set(c.region_lists) - set(c.lists)
    assert not missing, f"{c.name}: region array points at lists never sent: {missing}"
    c.render(tag)
    w, h, bpp, tgt = c.geom
    if tgt & 0x01000000:
        c.hash(VRAM64 + (tgt & 0xFFFFFF), w * bpp, w * bpp, h, label)
    else:
        c.hash(VRAM32 + tgt, w * bpp, w * bpp, h, label)


def case(name, area):
    def deco(fn):
        CASES.append((name, area, fn))
        return fn
    return deco


TEXA = TEX            # per-case texture area (cases reuse it; each copies its own textures)


def tex_at(c, k, data):
    """copy texture data to TEX + k (64-bit path), return the address"""
    addr = TEXA + k
    c.copy(VRAM64 + addr, data)
    return addr


WHITE8 = tex16(8, 8, 1, fn=lambda x, y: (255, 255, 255, 255))


# ---- fog ----
def fog_strips(ta, lst, colour, tex=None, off_alpha=False, fogmode=0, clamp=0, zrange=(-3.0, 4.0), extra_tsp=None):
    n = 16
    span = (zrange[1] - zrange[0]) / n
    for k in range(n):
        z0 = 10 ** (zrange[0] + k * span)
        z1 = 10 ** (zrange[0] + (k + 1) * span)
        y0, y1 = 4 * k, 4 * k + 4
        tw = tsp(fog=fogmode, clamp=clamp, **(extra_tsp or {}))
        pts = [(0, y0, z0), (64, y0, z1), (0, y1, z0), (64, y1, z1)]
        if tex is None:
            verts = [{"x": x, "y": y, "z": z, "base": colour} for x, y, z in pts]
            ta.poly(lst, verts, isp_w=isp(depth=7), tsp_w=tw)
        else:
            verts = []
            for i, (x, y, z) in enumerate(pts):
                oa = (16 * k + (15 if x else 0)) & 255 if off_alpha else 0
                verts.append({"x": x, "y": y, "z": z, "u": 0.0, "v": 0.0, "base": colour,
                              "off": argb(oa, 0, 0, 0)})
            ta.poly(lst, verts, isp_w=isp(depth=7), tsp_w=tw | (1 << 6), tcw_w=tex, tex=1, off=1)


def fog_table_ops(c, table):
    c.copy(PVR + FOG_TABLE, struct.pack("<128I", *table))


FT_IDENT = [((2 * i) << 8) | (2 * i + 1) for i in range(128)]
FT_LINEAR = [(round(255 * i / 127) << 8) | round(255 * min(127, i + 1) / 127) for i in range(128)]
FT_EXP = [(round(255 * (1 - math.exp(-i / 24.0))) << 8) | round(255 * (1 - math.exp(-(i + 0.5) / 24.0)))
          for i in range(128)]
FT_STEP = [0xFF00 if i == 64 else (0x00FF if i == 65 else 0) for i in range(128)]
FT_HILO = [(0xF0 << 8) | 0x10 if i % 2 else (0x10 << 8) | 0xF0 for i in range(128)]


def _fog_case(name, table, density, fogmode=0, colour=0xFF000000, fogcol=0x00FFFFFF, clamp=0, clampv=None,
              lst=L_OP, zrange=(-3.0, 4.0), extra_tsp=None):
    @case(name, "fog")
    def _(c):
        fog = (fogcol, 0x00FFFFFF, density, 0xFFFFFFFF, 0)
        if clampv:
            fog = (fogcol, 0x00FFFFFF, density, clampv[0], clampv[1])
        setup(c, fog=fog, lists=[lst])
        fog_table_ops(c, table)
        ta = TA()
        fog_strips(ta, lst, colour, fogmode=fogmode, clamp=clamp, zrange=zrange, extra_tsp=extra_tsp)
        ta.end()
        c.ta_send(ta)
        finish(c)


_fog_case("FIRST_RENDER", FT_IDENT, 0xFF07)     # = FOG_ID_FF07 (Flycast writes no VRAM for its first render)
_fog_case("FOG_ID_FF07", FT_IDENT, 0xFF07)
_fog_case("FOG_ID_8000", FT_IDENT, 0x8000)
_fog_case("FOG_ID_C0FD", FT_IDENT, 0xC0FD)
_fog_case("FOG_ID_810A", FT_IDENT, 0x810A)
_fog_case("FOG_ID_FFF9", FT_IDENT, 0xFFF9)
_fog_case("FOG_ID_FF07_FINE", FT_IDENT, 0xFF07, zrange=(-1.0, 1.0))
_fog_case("FOG_LINEAR", FT_LINEAR, 0xFF07)
_fog_case("FOG_EXP", FT_EXP, 0xC005)
_fog_case("FOG_STEP", FT_STEP, 0xFF07)
_fog_case("FOG_HILO", FT_HILO, 0xFF07)
_fog_case("FOG_MODE2", FT_IDENT, 0xFF07, fogmode=3, colour=0xFFC08040)
_fog_case("FOG_CLAMP", FT_LINEAR, 0xFF07, colour=0xFFFFFFFF, fogcol=0x00402010, clamp=1,
          clampv=(0xFFC0A080, 0xFF203040))
_fog_case("CLAMP_NOFOG", FT_LINEAR, 0xFF07, fogmode=2, colour=0xFFF08010, clamp=1,
          clampv=(0xFFC0A080, 0xFF203040))
_fog_case("FOG_TRANS", FT_LINEAR, 0xFF07, colour=0x80FF0000, fogcol=0x0000FF00, lst=L_TR,
          extra_tsp=dict(src=SRC_A, dst=INV_SRC_A, use_alpha=1))


@case("FOG_VERTEX", "fog")
def _(c):
    setup(c, fog=(0x00FF0000, 0x0000FFFF, 0xFF07, 0xFFFFFFFF, 0), lists=[L_OP])
    t = tex_at(c, 0, WHITE8)
    ta = TA()
    fog_strips(ta, L_OP, 0xFF406080, tex=tcw(t, 1), off_alpha=True, fogmode=1)
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---- modifier volumes ----
def mv_scene(ta, lst=L_OP, two=False, tex=None, tex2=None, trans=False):
    """three quads at depths 0.5 / 2 / 8 (1/w), each 64 wide, stacked rows"""
    for k, (z, col0, col1) in enumerate(((0.5, 0xFFE02020, 0xFF20E020), (2.0, 0xFF2020E0, 0xFFE0E020),
                                          (8.0, 0xFF20E0E0, 0xFFE020E0))):
        y0, y1 = 4 + 20 * k, 20 + 20 * k
        a = 0x80 if trans else 0xFF
        c0 = (col0 & 0xFFFFFF) | a << 24
        c1 = (col1 & 0xFFFFFF) | a << 24
        cols0 = (c0, c0 ^ 0x00303030, c0 ^ 0x00505050, c0)
        cols1 = (c1, c1 ^ 0x00404040, c1, c1 ^ 0x00202020)
        tw0 = tsp(src=SRC_A, dst=INV_SRC_A, use_alpha=1) if trans else tsp()
        if not two:
            verts = quad(0, y0, 64, y1, z, base=cols0)
            ta.poly(lst, verts, tsp_w=tw0, shadow=1)
        elif tex is None:
            verts = quad(0, y0, 64, y1, z, base0=cols0, base1=cols1)
            ta.poly2(lst, verts, tsp0=tw0, tsp1=tsp(src=SRC_A, dst=INV_SRC_A, use_alpha=1) if trans else tsp())
        else:
            verts = quad(0, y0, 64, y1, z, base0=cols0, base1=cols1, u0=(0.0, 1.0, 0.0, 1.0),
                         v0=(0.0, 0.0, 1.0, 1.0), u1=(0.0, 2.0, 0.0, 2.0), v1=(0.0, 0.0, 2.0, 2.0),
                         off0=0x00101010, off1=0x00300000)
            ta.poly2(lst, verts, tex=1, off=1, tsp0=tsp(shade=1, filt=1, us=16, vs=16) | (tw0 & 0xFFF00000),
                     tcw0=tex, tsp1=tsp(shade=3, us=16, vs=16, flip=3) | (tw0 & 0xFFF00000), tcw1=tex2)


def _mv_case(name, *, shad=0, two=False, vols=(((8, 0, 40, 64, 1.0, 4.0), 1),), lst=L_OP, mvl=L_OM, tex=False,
             trans=False, int1=False):
    @case(name, "modvol")
    def _(c):
        setup(c, shad=shad, lists=[lst, mvl])
        t0 = t1 = None
        if tex:
            t0 = tcw(tex_at(c, 0, tex16(16, 16, 2)), 2)
            t1 = tcw(tex_at(c, 0x1000, tex16(16, 16, 1, fn=lambda x, y: pat_rgba(x, y, 16, 16, 3))), 1)
        ta = TA()
        if int1:
            for k, z in enumerate((0.5, 2.0, 8.0)):
                verts = quad(0, 4 + 20 * k, 64, 20 + 20 * k, z, base0=(1.0, 0.5, 0.25, 0.75),
                             base1=(0.2, 0.9, 0.6, 1.0))
                ta.poly2(lst, verts, col="int1", tsp0=tsp(), tsp1=tsp(),
                         face0=(1.0, 0.9, 0.3, 0.2), face1=(1.0, 0.2, 0.4, 0.95))
        else:
            mv_scene(ta, lst, two, t0, t1, trans)
        ta.end()
        for (x0, y0, x1, y1, zn, zf), instr in vols:
            ta.modvol(mvl, box_volume(x0, y0, x1, y1, zn, zf), instr)
        ta.end()
        c.ta_send(ta)
        finish(c)


_mv_case("MV_CHEAP_IN", shad=0x180)
_mv_case("MV_CHEAP_OUT40", shad=0x140, vols=(((8, 0, 40, 64, 1.0, 4.0), 2),))
_mv_case("MV_CHEAP_DEEP", shad=0x1C0, vols=(((16, 0, 48, 64, 0.25, 16.0), 1),))
_mv_case("MV_TWO_IN", two=True)
_mv_case("MV_TWO_OUT", two=True, vols=(((8, 0, 40, 64, 1.0, 4.0), 2),))
_mv_case("MV_TWO_OVERLAP", two=True, vols=(((4, 0, 36, 64, 1.0, 4.0), 1), ((24, 8, 60, 56, 0.25, 3.0), 1)))
_mv_case("MV_TWO_TEX", two=True, tex=True)
_mv_case("MV_TWO_INT", int1=True)
_mv_case("MV_TWO_TRANS", two=True, lst=L_TR, mvl=L_TM, trans=True)
_mv_case("MV_CHEAP_TRANS", shad=0x180, lst=L_TR, mvl=L_TM, trans=True)


@case("MV_TWO_PT", "modvol")
def _(c):
    setup(c, lists=[L_OP, L_PT, L_OM])
    t0 = tcw(tex_at(c, 0, tex16(16, 16, 2)), 2)
    t1 = tcw(tex_at(c, 0x1000, tex16(16, 16, 0, fn=lambda x, y: pat_rgba(y, x, 16, 16, 5))), 0)
    ta = TA()
    op_dummy(ta)
    for k, z in enumerate((0.5, 2.0, 8.0)):
        verts = quad(0, 4 + 20 * k, 64, 20 + 20 * k, z, base0=0xFFFFFFFF, base1=0xFFFFFFFF,
                     u0=(0.0, 1.0, 0.0, 1.0), v0=(0.0, 0.0, 1.0, 1.0), u1=(1.0, 0.0, 1.0, 0.0), v1=(0.0, 0.0, 1.0, 1.0))
        ta.poly2(L_PT, verts, tex=1, tsp0=tsp(shade=1, us=16, vs=16), tcw0=t0, tsp1=tsp(shade=1, us=16, vs=16),
                 tcw1=t1)
    ta.end()
    ta.modvol(L_OM, box_volume(8, 0, 40, 64, 1.0, 4.0), 1)
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---- sprites ----
@case("SPR_FLAT", "sprite")
def _(c):
    setup(c, lists=[L_OP])
    ta = TA()
    ta.sprite(L_OP, [((4, 4, 1, 0, 0), (28, 4, 1, 0, 0), (28, 28, 1, 0, 0), (4, 28, 1, 0, 0)),
                     ((36, 6, 1, 0, 0), (60, 10, 1, 0, 0), (56, 30, 1, 0, 0), (32, 26, 1, 0, 0))],
              base=0xFFC06020)
    ta.sprite(L_OP, [((-8, 40, 2, 0, 0), (20, 40, 2, 0, 0), (20, 72, 2, 0, 0), (-8, 72, 2, 0, 0))], base=0xFF2080F0)
    ta.end()
    c.ta_send(ta)
    finish(c)


def _spr_case(name, filt, offs, trans=False):
    @case(name, "sprite")
    def _(c):
        lst = L_TR if trans else L_OP
        setup(c, lists=[lst])
        t = tcw(tex_at(c, 0, tex16(16, 16, 2 if trans else 1)), 2 if trans else 1)
        ta = TA()
        tw = tsp(filt=filt, shade=3 if trans else 1, us=16, vs=16,
                 **(dict(src=SRC_A, dst=INV_SRC_A, use_alpha=1) if trans else {}))
        qs = []
        for k in range(4):
            x0 = 2 + 16 * k + offs * k
            y0 = 3 + 14 * k + offs
            qs.append(((x0, y0, 1 + k, 0, 0), (x0 + 22.5, y0, 1 + k, 1, 0), (x0 + 22.5, y0 + 21.25, 1 + k, 1, 1),
                       (x0, y0 + 21.25, 1 + k, 0, 1)))
        qs.append(((50, -10, 5, 0.25, 0.25), (80, -10, 5, 0.75, 0.25), (80, 20, 5, 0.75, 0.75), (50, 20, 5, 0.25, 0.75)))
        ta.sprite(lst, qs, tsp_w=tw, tcw_w=t, tex=1, off=1, base=0xC0FFE0C0 if trans else 0xFFFFE0C0,
                  offc=0x00201008)
        ta.end()
        c.ta_send(ta)
        finish(c)


_spr_case("SPR_TEX_BILIN_SUB", 1, 0.25)
_spr_case("SPR_TEX_POINT_SUB", 0, 0.5)
_spr_case("SPR_TEX_TRANS", 1, 0.0, trans=True)


# ---- textures ----
def tex_quad_case(name, area, make, *, us, vs, fmt, filt=1, uv=(0.0, 1.0), flip=0, clampuv=0, shade=1, ss=0,
                  dadj=4, vq=0, twid=1, stride=0, mip=0, size=(64, 64), lst=L_OP, extra=None, base=0xFFFFFFFF,
                  off=0, offc=0, pal=0, texctrl=0, palmode=None, palette=None):
    @case(name, area)
    def _(c):
        setup(c, lists=[lst])
        if texctrl:
            c.reg(TEXT_CONTROL, texctrl)
        if palmode is not None:
            c.reg(PAL_RAM_CTRL, palmode)
            c.copy(PVR + PALETTE, struct.pack(f"<{len(palette)}I", *palette))
        addr = make(c)
        t = tcw(addr, fmt, vq=vq, twid=twid, stride=stride, mip=mip, pal=pal)
        ta = TA()
        tw = tsp(filt=filt, flip=flip, clampuv=clampuv, shade=shade, ss=ss, dadj=dadj, us=us, vs=vs,
                 **(extra or {}))
        u0, u1 = uv
        verts = quad(0, 0, size[0], size[1], 1.0, u=(u0, u1, u0, u1), v=(u0, u0, u1, u1), base=base, off=offc)
        ta.poly(lst, verts, tsp_w=tw, tcw_w=t, tex=1, off=off)
        ta.end()
        c.ta_send(ta)
        finish(c)


def mk_vq(w, h, fmt, ncb=256):
    def m(c):
        cb, idx = tex_vq(w, h, fmt, ncb)
        if ncb < 256:
            # "small VQ" (a file layout, not a hardware mode): only ncb codebook
            # entries are stored, ending where the indices start; the texture
            # address is still 2 KB before the indices
            c.fill(VRAM64 + TEXA + 0x10000, 0x12345678, 2048 // 4)
            return tex_at(c, 0x10000 + 2048 - 8 * ncb, cb[:8 * ncb] + idx) - (2048 - 8 * ncb)
        return tex_at(c, 0, cb + idx)
    return m


def mk_tw(w, h, fmt, fn=None):
    return lambda c: tex_at(c, 0, tex16(w, h, fmt, fn=fn))


tex_quad_case("VQ565_8_MAG", "texture", mk_vq(8, 8, 1), us=8, vs=8, fmt=1, vq=1)
tex_quad_case("VQ4444_64", "texture", mk_vq(64, 64, 2), us=64, vs=64, fmt=2, vq=1, lst=L_TR,
              extra=dict(src=SRC_A, dst=INV_SRC_A))
tex_quad_case("VQ1555_256_PT", "texture", mk_vq(256, 256, 0), us=256, vs=256, fmt=0, vq=1, filt=0)
tex_quad_case("VQ565_1024_MIN", "texture", mk_vq(1024, 1024, 1), us=1024, vs=1024, fmt=1, vq=1)
tex_quad_case("VQ565_64x32", "texture", mk_vq(64, 32, 1), us=64, vs=32, fmt=1, vq=1)
tex_quad_case("SVQ565_32_16CB", "texture", mk_vq(32, 32, 1, ncb=16), us=32, vs=32, fmt=1, vq=1)
tex_quad_case("TW565_32_BILIN", "texture", mk_tw(32, 32, 1), us=32, vs=32, fmt=1)
tex_quad_case("TW4444_32x8", "texture", mk_tw(32, 8, 2), us=32, vs=8, fmt=2, lst=L_TR,
              extra=dict(src=SRC_A, dst=INV_SRC_A))
tex_quad_case("TW1555_8x64", "texture", mk_tw(8, 64, 0), us=8, vs=64, fmt=0)
tex_quad_case("RECT565_64x32", "texture", lambda c: tex_at(c, 0, tex16(64, 32, 1, twid=False)), us=64, vs=32,
              fmt=1, twid=0)
tex_quad_case("STRIDE565_96", "texture", lambda c: tex_at(c, 0, tex16(96, 64, 1, twid=False)), us=128, vs=64,
              fmt=1, twid=0, stride=1, texctrl=3, uv=(0.0, 0.75))
tex_quad_case("UV_REPEAT", "texture", mk_tw(16, 16, 1), us=16, vs=16, fmt=1, uv=(-1.5, 2.5))
tex_quad_case("UV_FLIP", "texture", mk_tw(16, 16, 1), us=16, vs=16, fmt=1, uv=(-1.5, 2.5), flip=3)
tex_quad_case("UV_CLAMP", "texture", mk_tw(16, 16, 1), us=16, vs=16, fmt=1, uv=(-1.5, 2.5), clampuv=3)
tex_quad_case("UV_CLAMPU_FLIPV", "texture", mk_tw(16, 16, 1), us=16, vs=16, fmt=1, uv=(-1.5, 2.5), clampuv=2,
              flip=1)
tex_quad_case("UV_POINT_REPEAT", "texture", mk_tw(16, 16, 1), us=16, vs=16, fmt=1, uv=(-1.5, 2.5), filt=0)
tex_quad_case("MIP565_64_TRIA", "texture", lambda c: tex_at(c, 0, tex_mip565(64)), us=64, vs=64, fmt=1, mip=1,
              filt=2, uv=(0.0, 3.0), dadj=6)
tex_quad_case("MIP565_64_BILIN", "texture", lambda c: tex_at(c, 0, tex_mip565(64)), us=64, vs=64, fmt=1, mip=1,
              filt=1, uv=(0.0, 5.0), dadj=4)
tex_quad_case("SUPERSAMPLE", "texture", mk_tw(32, 32, 1), us=32, vs=32, fmt=1, ss=1, uv=(0.0, 2.0))


def _shade_case(name, shade, extra=None, off=0):
    tex_quad_case(name, "shading", mk_tw(16, 16, 2), us=16, vs=16, fmt=2, shade=shade, lst=L_TR,
                  extra={**dict(src=SRC_A, dst=INV_SRC_A, use_alpha=1), **(extra or {})},
                  base=(0xFFFF0000, 0x8000FF00, 0x400000FF, 0xC0FFFFFF), off=off,
                  offc=(0x00000000, 0x00404000, 0x00004040, 0x80402010) if off else 0)


_shade_case("SHADE_DECAL", 0)
_shade_case("SHADE_MODULATE", 1)
_shade_case("SHADE_DECAL_ALPHA", 2)
_shade_case("SHADE_MOD_ALPHA", 3)
_shade_case("SHADE_MOD_IGN_TA", 1, dict(ign_ta=1))
_shade_case("SHADE_NO_USE_ALPHA", 3, dict(use_alpha=0))
_shade_case("SHADE_MOD_OFFSET", 1, off=1)
_shade_case("SHADE_DECAL_OFFSET", 0, off=1)


@case("INTENSITY1_OFF", "shading")
def _(c):
    setup(c, lists=[L_OP])
    t = tcw(tex_at(c, 0, tex16(16, 16, 1)), 1)
    ta = TA()
    verts = quad(0, 0, 64, 32, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 1.0, 1.0), base=(1.0, 0.25, 0.5, 0.0),
                 off=(0.0, 0.5, 1.0, 0.25))
    ta.poly(L_OP, verts, col="int1", tex=1, off=1, tsp_w=tsp(shade=1, filt=1, us=16, vs=16), tcw_w=t,
            face=(1.0, 0.8, 0.4, 0.2), face_off=(1.0, 0.1, 0.2, 0.4))
    verts = quad(0, 32, 64, 64, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 1.0, 1.0), base=(0.0, 1.0, 0.75, 0.5),
                 off=(0.5, 0.5, 0.0, 1.0))
    ta.poly(L_OP, verts, col="int2", tex=1, off=1, tsp_w=tsp(shade=1, filt=1, us=16, vs=16), tcw_w=t)
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("INTENSITY_NOTEX", "shading")
def _(c):
    setup(c, lists=[L_OP])
    ta = TA()
    ta.poly(L_OP, quad(0, 0, 64, 32, 1.0, base=(1.0, 0.0, 0.5, 0.25)), col="int1", face=(1.0, 0.3, 0.9, 0.6))
    ta.poly(L_OP, quad(0, 32, 64, 64, 1.0, base=(0.1, 0.4, 0.7, 1.0)), col="int2")
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("FLOAT_COLOURS", "shading")
def _(c):
    setup(c, lists=[L_OP])
    t = tcw(tex_at(c, 0, tex16(16, 16, 1)), 1)
    ta = TA()
    ta.poly(L_OP, fquad(0, 0, 64, 32, 1.0, base=[(1.0, 1.5, -0.25, 0.5), (1.0, 0.003, 0.997, 0.5),
                                                 (1.0, 0.5, 0.5, 2.0), (1.0, -1.0, 0.25, 0.75)]), col="float")
    ta.poly(L_OP, fquad(0, 32, 64, 64, 1.0, u=[0.0, 1.0, 0.0, 1.0], v=[0.0, 0.0, 1.0, 1.0],
                        base=[(1.0, 0.9, 0.8, 0.7), (0.5, 0.1, 1.2, 0.3), (1.0, 1.0, 1.0, 1.0), (1.0, 0.0, 0.0, 0.0)],
                        off=[(0.0, 0.1, 0.2, 0.3), (0.0, 0.5, 0.0, 0.0), (0.0, 0.0, 0.0, 0.0), (0.0, 1.0, 1.0, 1.0)]),
            col="float", tex=1, off=1, tsp_w=tsp(shade=1, filt=1, us=16, vs=16), tcw_w=t)
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("BLEND_MODES", "shading")
def _(c):
    setup(c, lists=[L_OP, L_TR])
    ta = TA()
    ta.poly(L_OP, quad(0, 0, 64, 64, 0.5, base=(0xFFFF8040, 0xFF40FF80, 0xFF8040FF, 0xFFFFFFFF)))
    ta.end()
    modes = [(DST_A, INV_DST_A), (OTHER, ZERO), (ZERO, OTHER), (ONE, ONE), (INV_OTHER, SRC_A), (SRC_A, ONE),
             (INV_SRC_A, SRC_A), (DST_A, ONE)]
    for k, (s, d) in enumerate(modes):
        x0 = 8 * k
        ta.poly(L_TR, quad(x0, 0, x0 + 8, 64, 1.0 + k, base=(0x80FF0000, 0x40FFFF00, 0xC00000FF, 0x2000FF00)),
                tsp_w=tsp(src=s, dst=d, use_alpha=1))
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("SECONDARY_ACCUM", "shading")
def _(c):
    setup(c, lists=[L_TR])
    ta = TA()
    # write into the secondary accumulation buffer, then blend it into the primary
    ta.poly(L_TR, quad(0, 0, 64, 64, 1.0, base=(0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF)),
            tsp_w=tsp(src=ONE, dst=ZERO, dstsel=1))
    ta.poly(L_TR, quad(16, 16, 48, 48, 2.0, base=0x80808080), tsp_w=tsp(src=SRC_A, dst=OTHER, srcsel=1, use_alpha=1))
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---- palettes ----
def pal_values(mode, n, seed):
    out = []
    for i in range(n):
        a, r, g, b = (i * 16 + seed) & 255, (i * 37 + seed * 3) & 255, (255 - i * 21) & 255, (i * 73 + 40) & 255
        if mode == 3:
            out.append(argb(a, r, g, b))
        else:
            out.append(pack16([0, 1, 2][mode], a, r, g, b))
    return out


def _pal_case(name, mode, bits, filt, banks):
    @case(name, "palette")
    def _(c):
        lst = L_TR
        setup(c, lists=[lst])
        c.reg(PAL_RAM_CTRL, mode)
        c.copy(PVR + PALETTE, struct.pack("<1024I", *pal_values(mode, 1024, 7)))
        fn = (lambda x, y: (x + 3 * y) & 15) if bits == 4 else (lambda x, y: (x * 9 + y * 5) & 255)
        addr = tex_at(c, 0, tex_pal(16, 16, bits, fn))
        ta = TA()
        for k, bank in enumerate(banks):
            t = tcw(addr, 5 if bits == 4 else 6, pal=bank)
            x0 = 64 * k // len(banks)
            ta.poly(lst, quad(x0, 0, x0 + 64 // len(banks), 64, 1.0 + k, u=(0.0, 1.0, 0.0, 1.0),
                              v=(0.0, 0.0, 1.0, 1.0), base=0xFFFFFFFF),
                    tsp_w=tsp(filt=filt, shade=1, us=16, vs=16, src=SRC_A, dst=INV_SRC_A, use_alpha=1), tcw_w=t,
                    tex=1)
        ta.end()
        c.ta_send(ta)
        finish(c)


_pal_case("PAL4_1555", 0, 4, 0, (0, 5))
_pal_case("PAL4_565", 1, 4, 0, (1, 63))
_pal_case("PAL4_4444", 2, 4, 1, (2, 17))
_pal_case("PAL4_8888", 3, 4, 1, (0, 40))
_pal_case("PAL8_8888_BILIN", 3, 8, 1, (0, 2))
_pal_case("PAL8_565_POINT", 1, 8, 0, (1, 3))
_pal_case("PAL8_4444_BILIN", 2, 8, 1, (3, 1))


# ---- YUV ----
def _yuv_conv_case(name, form422, tex_bit, mbs=(2, 2)):
    @case(name, "yuv")
    def _(c):
        setup(c, lists=[L_OP])
        w, h = 16 * mbs[0], 16 * mbs[1]
        dst = TEXA + 0x20000
        c.fill(VRAM64 + dst, 0x5A5A5A5A, w * h * 2 // 4)
        c.reg(TA_YUV_TEX_BASE, dst)
        c.reg(TA_YUV_TEX_CTRL, (form422 << 16) | (tex_bit << 24) | ((mbs[1] - 1) << 8) | (mbs[0] - 1))
        data = b"".join((yuv422_macroblock if form422 else yuv420_macroblock)(x, y)
                        for y in range(mbs[1]) for x in range(mbs[0]))
        c.yuv_send(data)
        c.hash(VRAM64 + dst, w * 2, w * 2, h, "YUVOUT")
        ta = TA()
        t = tcw(dst, 3, twid=0)
        ta.poly(L_OP, quad(0, 0, 64, 64, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 1.0, 1.0), base=0xFFFFFFFF),
                tsp_w=tsp(filt=1, shade=0, us=w, vs=h), tcw_w=t, tex=1)
        ta.end()
        c.ta_send(ta)
        finish(c)


_yuv_conv_case("YUV420_CONV", 0, 0)
_yuv_conv_case("YUV422_CONV", 1, 0)
_yuv_conv_case("YUV420_CONV_TEXBIT", 0, 1)
tex_quad_case("YUV422_TW_BILIN", "yuv", lambda c: tex_at(c, 0, tex_yuv422(32, 32)), us=32, vs=32, fmt=3, shade=0)
tex_quad_case("YUV422_RECT_POINT", "yuv", lambda c: tex_at(c, 0, tex_yuv422(32, 32, twid=False)), us=32, vs=32,
              fmt=3, twid=0, filt=0, shade=0)


# ---- framebuffer write formats ----
def fb_scene(ta):
    ta.poly(L_OP, quad(0, 0, 64, 64, 1.0, base=(0xFFFF0000, 0x8000FF00, 0x400000FF, 0x00FFFFFF)),
            tsp_w=tsp())
    ta.end()
    ta.poly(L_TR, quad(16, 16, 48, 48, 2.0, base=(0x40FFFFFF, 0xC0000000, 0x80F0C020, 0x10101010)),
            tsp_w=tsp(src=SRC_A, dst=INV_SRC_A, use_alpha=1))
    ta.end()


def _fb_case(name, mode, dither=0, kval=0, athr=0):
    @case(name, "fbformat")
    def _(c):
        setup(c, fbmode=mode, dither=dither, kval=kval, athr=athr, lists=[L_OP, L_TR])
        ta = TA()
        fb_scene(ta)
        c.ta_send(ta)
        finish(c)


for _m in range(7):
    _fb_case(f"FB_MODE{_m}", _m)
for _m in range(4):
    _fb_case(f"FB_MODE{_m}_DITHER", _m, dither=1)
_fb_case("FB_1555_THR40", 3, athr=0x40)
_fb_case("FB_1555_THRC0", 3, athr=0xC0)
_fb_case("FB_0555_K1", 0, kval=0x80)
_fb_case("FB_0888_K5A", 5, kval=0x5A)


def _rtt_case(name, mode, twid_sample=False):
    @case(name, "fbformat")
    def _(c):
        rt = TEXA + 0x40000
        c.fill(VRAM64 + rt, 0x5A5A5A5A, 64 * 64 * 2 // 4)
        setup(c, fbmode=mode, target=rt | 0x01000000, lists=[L_OP, L_TR])
        ta = TA()
        fb_scene(ta)
        c.ta_send(ta)
        finish(c, "RTT", "R1")
        # sample it: a second render to the normal target
        setup(c, lists=[L_OP])
        ta = TA()
        fmt = {1: 1, 2: 2, 3: 0, 0: 0}[mode]
        ta.poly(L_OP, quad(0, 0, 64, 64, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 1.0, 1.0), base=0xFFFFFFFF),
                tsp_w=tsp(filt=1, shade=0, us=64, vs=64), tcw_w=tcw(rt, fmt, twid=0), tex=1)
        ta.end()
        c.ta_send(ta)
        finish(c, "FB", "R2")


_rtt_case("RTT_565", 1)
_rtt_case("RTT_4444", 2)
_rtt_case("RTT_1555", 3)


# ---- punch-through, sorting, depth ----
def op_dummy(ta):
    """an opaque list with one polygon outside the target: Flycast skips a
    render whose first tile has no opaque list, so cases that are about
    other lists send this too (BG_EMPTY_OP and T_BG_ONLY deliberately not)"""
    ta.poly(L_OP, quad(-64, -64, -32, -32, 1.0, base=0xFFFFFFFF))
    ta.end()


def pt_body(c, ref=None):
    """the alpha ramp (texel alpha = 4x + y / 16) as punch-through, at PT_ALPHA_REF
    ref (None: as the boot ROM left it, never written before)"""
    setup(c, lists=[L_OP, L_PT])
    if ref is not None:
        c.reg(PT_ALPHA_REF, ref)
    t = tcw(tex_at(c, 0, tex16(64, 64, 2, fn=lambda x, y: ((x * 4 + y // 16) & 255, 255 - x * 4, y * 4, 128))), 2)
    ta = TA()
    op_dummy(ta)
    ta.poly(L_PT, quad(0, 0, 64, 64, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 1.0, 1.0), base=0xFFFFFFFF),
            tsp_w=tsp(filt=0, shade=1, us=64, vs=64, use_alpha=1), tcw_w=t, tex=1)
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("PT_BOOTREF", "sort")
def _(c):
    pt_body(c)


def trans_layers(ta, equal, order):
    cols = [0x80FF0000, 0x8000FF00, 0x800000FF, 0x80FFFF00]
    zs = [1.0] * 4 if equal else [1.0, 2.0, 3.0, 4.0]
    for k in order:
        x0, y0 = 8 * k, 6 * k
        ta.poly(L_TR, quad(x0, y0, x0 + 36, y0 + 40, zs[k], base=cols[k]),
                tsp_w=tsp(src=SRC_A, dst=INV_SRC_A, use_alpha=1))
    ta.end()


def _sort_case(name, equal, order, feed, presort=0):
    @case(name, "sort")
    def _(c):
        setup(c, feed=feed, presort=presort, lists=[L_TR])
        ta = TA()
        trans_layers(ta, equal, order)
        c.ta_send(ta)
        finish(c)


_sort_case("TR_AUTOSORT_NEARFIRST", False, (3, 2, 1, 0), 0x00800408)
_sort_case("TR_PRESORT_NEARFIRST", False, (3, 2, 1, 0), 0x00800409)
_sort_case("TR_AUTOSORT_EQUAL", True, (0, 1, 2, 3), 0x00800408)
_sort_case("TR_AUTOSORT_EQUAL_REV", True, (3, 2, 1, 0), 0x00800408)
_sort_case("TR_PRESORT_EQUAL", True, (0, 1, 2, 3), 0x00800409)
_sort_case("TR_REGION_PRESORT", False, (3, 2, 1, 0), 0x00800408, presort=1)


@case("DEPTH_MODES", "sort")
def _(c):
    setup(c, lists=[L_OP])
    ta = TA()
    ta.poly(L_OP, quad(0, 16, 64, 48, 2.0, base=0xFF808080), isp_w=isp(depth=7))
    for m in range(8):
        x0 = 8 * m
        ta.poly(L_OP, quad(x0, 0, x0 + 8, 64, 1.0, base=0xFFFF4000 | (m * 32)), isp_w=isp(depth=m))
        ta.poly(L_OP, quad(x0 + 2, 8, x0 + 6, 56, 2.0, base=0xFF00C0FF), isp_w=isp(depth=m))
        ta.poly(L_OP, quad(x0 + 4, 24, x0 + 8, 40, 4.0, base=0xFFFFFF00), isp_w=isp(depth=m))
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("ZWRITE_DISABLE", "sort")
def _(c):
    setup(c, lists=[L_OP])
    ta = TA()
    ta.poly(L_OP, quad(0, 0, 40, 64, 4.0, base=0xFFFF0000), isp_w=isp(depth=6, zwd=1))
    ta.poly(L_OP, quad(24, 0, 64, 64, 2.0, base=0xFF00FF00), isp_w=isp(depth=6))
    ta.poly(L_OP, quad(8, 16, 56, 48, 3.0, base=0xFF0000FF), isp_w=isp(depth=6))
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("CULL_MODES", "sort")
def _(c):
    setup(c, lists=[L_OP])
    c.reg(FPU_CULL_VAL, f32(20.0))
    ta = TA()
    for m in range(4):
        x0 = 16 * m
        # clockwise and counter-clockwise triangles, and a tiny one (area < FPU_CULL_VAL)
        ta.poly(L_OP, [{"x": x0, "y": 0, "z": 1.0, "base": 0xFFFF0000}, {"x": x0 + 14, "y": 0, "z": 1.0, "base": 0xFFFF0000},
                       {"x": x0, "y": 20, "z": 1.0, "base": 0xFFFF0000}], isp_w=isp(cull=m))
        ta.poly(L_OP, [{"x": x0, "y": 24, "z": 1.0, "base": 0xFF00FF00}, {"x": x0, "y": 44, "z": 1.0, "base": 0xFF00FF00},
                       {"x": x0 + 14, "y": 24, "z": 1.0, "base": 0xFF00FF00}], isp_w=isp(cull=m))
        ta.poly(L_OP, [{"x": x0 + 2, "y": 50, "z": 1.0, "base": 0xFF0080FF}, {"x": x0 + 7, "y": 50, "z": 1.0,
                       "base": 0xFF0080FF}, {"x": x0 + 2, "y": 56, "z": 1.0, "base": 0xFF0080FF}], isp_w=isp(cull=m))
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("BG_GRADIENT", "sort")
def _(c):
    setup(c, bg=((0xFFFF0000, 0xFF00FF00, 0xFF0000FF),), lists=[L_OP])
    ta = TA()
    op_dummy(ta)
    c.ta_send(ta)
    finish(c)


@case("BG_EMPTY_OP", "sort")
def _(c):
    """as BG_GRADIENT, but every list pointer of the region array empty (the
    background alone: Flycast skips such a render; the hardware?)"""
    setup(c, bg=((0xFFFF0000, 0xFF00FF00, 0xFF0000FF),), lists=[])
    ta = TA()
    op_dummy(ta)
    c.ta_send(ta)
    c.lists = []
    finish(c)


@case("BG_TAG_ADDR", "sort")
def _(c):
    """which bits of ISP_BACKGND_T are the tag address: a red polygon where
    bits 23:3 put it (word offset W), a green one where bits 20:0 would"""
    W = (BG_ALT - PARAM_BASE) // 4 // 8
    setup(c, bgt=(1 << 24) | (W << 3), lists=[L_OP])
    c.copy(VRAM32 + PARAM_BASE + W * 4, bg_poly((0xFFFF0000,) * 3))
    c.copy(VRAM32 + PARAM_BASE + (W << 3) * 4, bg_poly((0xFF00FF00,) * 3))
    ta = TA()
    ta.poly(L_OP, quad(-64, -64, -32, -32, 1.0, base=0xFFFFFFFF))
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("USER_CLIP", "sort")
def _(c):
    setup(c, w=128, h=64, lists=[L_OP])
    ta = TA()
    ta.clip(1, 0, 2, 0)
    ta.poly(L_OP, quad(0, 0, 128, 64, 1.0, base=(0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF)), clip=2)
    ta.poly(L_OP, quad(8, 8, 120, 56, 2.0, base=0xFFFFFF00), clip=3)
    ta.end()
    c.ta_send(ta)
    finish(c)


@case("HALF_OFFSET0", "sort")
def _(c):
    setup(c, lists=[L_OP])
    c.reg(HALF_OFFSET, 0)
    t = tcw(tex_at(c, 0, tex16(16, 16, 1)), 1)
    ta = TA()
    ta.poly(L_OP, quad(0.5, 0.25, 63.5, 63.75, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 1.0, 1.0),
                       base=(0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF)),
            tsp_w=tsp(filt=1, shade=1, us=16, vs=16), tcw_w=t, tex=1)
    ta.end()
    c.ta_send(ta)
    finish(c)


# ---- render / TA timing (640 x 480, RGB565) ----
def grid_strips(ta, lst, nx, ny, z=1.0, trans=False):
    cw, ch = 640.0 / nx, 480.0 / ny
    for j in range(ny):
        verts = []
        for i in range(nx + 1):
            for yy in (j, j + 1):
                col = argb(0x80 if trans else 0xFF, (i * 255 // nx), (yy * 255 // ny), ((i + yy) * 37) & 255)
                verts.append({"x": i * cw, "y": yy * ch, "z": z, "base": col})
        ta.poly(lst, verts, tsp_w=tsp(src=SRC_A, dst=INV_SRC_A, use_alpha=1) if trans else tsp())


def _time_case(name, build, lists, feed=0x00800408, shad=0, renders=2, pre=None):
    @case(name, "timing")
    def _(c):
        setup(c, w=640, h=480, fbmode=1, lists=lists, feed=feed, shad=shad)
        if pre:
            pre(c)
        ta = TA()
        build(ta, c)
        c.ta_send(ta)
        for k in range(renders):
            c.render(f"R{k + 1}")
        c.hash(VRAM32 + TARGET, 1280, 1280, 480, "FB")


def _layers(n, lst, trans=False):
    def b(ta, c):
        for k in range(n):
            a = 0x40 if trans else 0xFF
            ta.poly(lst, quad(0, 0, 640, 480, 1.0 + k, base=(argb(a, 255 - 9 * k, 9 * k, 128, ), argb(a, 0, 255, 9 * k),
                                                             argb(a, 9 * k, 0, 255), argb(a, 255, 255, 255 - 9 * k))),
                    tsp_w=tsp(src=SRC_A, dst=INV_SRC_A, use_alpha=1) if trans else tsp())
        ta.end()
    return b


def _empty(ta, c):
    ta.poly(L_OP, quad(-64, -64, -32, -32, 1.0, base=0xFFFFFFFF))
    ta.end()


_time_case("T_BG_ONLY", _empty, [])
_time_case("T_OPAQUE_1", _layers(1, L_OP), [L_OP])
_time_case("T_OPAQUE_16", _layers(16, L_OP), [L_OP])
_time_case("T_OPAQUE_64", _layers(64, L_OP), [L_OP])
_time_case("T_TRANS_4", _layers(4, L_TR, True), [L_TR])
_time_case("T_TRANS_16", _layers(16, L_TR, True), [L_TR])
_time_case("T_TRANS_16_PRESORT", _layers(16, L_TR, True), [L_TR], feed=0x00800409)
_time_case("T_PT_4", _layers(4, L_PT), [L_PT])


def _grid(nx, ny, lst=L_OP, trans=False):
    def b(ta, c):
        grid_strips(ta, lst, nx, ny, trans=trans)
        ta.end()
    return b


_time_case("T_GRID_2400", _grid(40, 30), [L_OP])
_time_case("T_GRID_9600", _grid(80, 60), [L_OP])
_time_case("T_GRID_9600_TRANS", _grid(80, 60, L_TR, True), [L_TR])


def _tex_full(ta, c):
    cb, idx = tex_vq(1024, 1024, 1)
    a = TEXA
    c.copy(VRAM64 + a, cb + idx)
    ta.poly(L_OP, quad(0, 0, 640, 480, 1.0, u=(0.0, 1.0, 0.0, 1.0), v=(0.0, 0.0, 1.0, 1.0), base=0xFFFFFFFF),
            tsp_w=tsp(filt=1, shade=1, us=1024, vs=1024), tcw_w=tcw(a, 1, vq=1), tex=1)
    ta.end()


_time_case("T_TEX_VQ1024_FULL", _tex_full, [L_OP])


def _mv_full(ta, c):
    ta.poly(L_OP, quad(0, 0, 640, 480, 1.0, base=0xFF80C0FF), shadow=1)
    ta.end()
    for k in range(8):
        ta.modvol(L_OM, box_volume(40 * k, 30 * k, 40 * k + 320, 30 * k + 240, 0.5, 2.0), 1)
    ta.end()


_time_case("T_MODVOL_8", _mv_full, [L_OP, L_OM], shad=0x180)


# ---- CH2 DMA to the TA (disc 4's timeout) and TA by plain stores ----
def _dma_case(name, variant):
    @case(name, "ch2dma")
    def _(c):
        setup(c, lists=[L_OP])
        ta = TA()
        mv_scene(ta, L_OP)
        ta.end()
        o = BLOBS.add(ta.b)
        c.call("ch2_ta", ["cycles", "dmaend", "taend", "DMATCR2", "CHCR2", "DMAOR", "C2DSTAT", "C2DLEN", "C2DST",
                          "ISTNRM", "ISTERR", "LMMODE0"], variant, ("blob", o), len(ta.b))
        c.lists = [L_OP]
        finish(c)


_dma_case("CH2TA_DISC4", 0)
_dma_case("CH2TA_LMMODE_CHCRLAST", 1)
_dma_case("CH2TA_P2SRC", 2)
_dma_case("TA_PLAIN_STORES", 3)


# ---- ARM7 (sound RAM / FIQ) ----
ARM_PAR = 0x100
ARM_DATA = 0x8000


def arm_program(handler, mode, mwrites=1):
    """handler: 0 none, 1 disc 4's order (count, SCIRE, TIMA, M), 2 DOLPHIN.DRV's
    (read L, TIMA, SCIRE, count, M); M (0x2D04) written mwrites times.  mode
    0 ALU loop, 1 load/store loop.  PAR: +0 SCIEB mask (also the SCIRE value),
    +4 TIMA, +8 SCILV0, +C SCILV1, +10 SCILV2; out +40 progress, +44 FIQs,
    +48 last L, +4C CPSR at reset, +50 alive"""
    A = ArmAsm()
    A.b("reset")
    for _ in range(6):
        A.b("hang")
    A.label("fiq")                                     # 0x1C
    # FIQ bank: r8 scratch, r9 = 0x802800, r10 SCIRE mask, r11 TIMA, r12 PAR
    if handler == 1:
        A.ldr(8, 12, 0x44)
        A.dp("add", 8, 8, imm=1)
        A.str_(8, 12, 0x44)
        A.str_(10, 9, 0xA4)
        A.str_(11, 9, 0x90)
    if handler == 2:
        A.ldr(8, 9, 0x500)                             # L
        A.str_(8, 12, 0x48)
        A.str_(11, 9, 0x90)
        A.str_(10, 9, 0xA4)
        A.ldr(8, 12, 0x44)
        A.dp("add", 8, 8, imm=1)
        A.str_(8, 12, 0x44)
    if handler:
        A.mov(8, imm=1)
        for _ in range(mwrites):
            A.str_(8, 9, 0x504)
    A.word(0xE25EF004)                                 # subs pc, lr, #4
    A.label("hang")
    A.mov(1, imm=ARM_PAR)
    A.ldr_const(0, 0xDEAD)
    A.str_(0, 1, 0x50)
    A.label("hang_l")
    A.b("hang_l")
    A.org(0x200)
    A.label("reset")
    A.mov(1, imm=ARM_PAR)
    A.mrs(0)
    A.str_(0, 1, 0x4C)
    A.mov(7, imm=0)
    A.str_(7, 1, 0x40)
    A.str_(7, 1, 0x44)
    A.str_(7, 1, 0x48)
    A.ldr_const(0, 0xA11E)
    A.str_(0, 1, 0x50)
    if handler:
        A.mov(0, imm=0xD1)                             # FIQ mode: set its bank
        A.msr(0)
        A.ldr_const(9, 0x00802800)
        A.ldr(10, 1, 0x00)
        A.ldr(11, 1, 0x04)
        A.mov(12, rm=1)
        A.mov(0, imm=0xD3)
        A.msr(0)
        A.ldr_const(9, 0x00802800)
        A.ldr_const(2, 0x7FF)
        A.str_(2, 9, 0xA4)                             # SCIRE: clear everything pending
        A.ldr(2, 1, 0x08)
        A.str_(2, 9, 0xA8)                             # SCILV0..2
        A.ldr(2, 1, 0x0C)
        A.str_(2, 9, 0xAC)
        A.ldr(2, 1, 0x10)
        A.str_(2, 9, 0xB0)
        A.ldr(2, 1, 0x04)
        A.str_(2, 9, 0x90)                             # TIMA
        A.mov(2, imm=1)
        A.str_(2, 9, 0x504)
        A.ldr(2, 1, 0x00)
        A.str_(2, 9, 0x9C)                             # SCIEB
        A.mov(2, imm=0x93)                             # SVC, I = 1, F = 0
        A.msr(2)
    A.mov(10, imm=ARM_DATA)
    A.label("loop")
    if mode == 0:
        for _ in range(16):
            A.dp("add", 0, 0, imm=1)
    else:
        A.ldr(3, 10, 0)
        A.str_(3, 10, 4)
    A.dp("add", 7, 7, imm=1)
    A.str_(7, 1, 0x40)
    A.b("loop")
    blob = A.assemble()
    assert len(blob) < ARM_DATA
    return blob


ARM_BLOBS = []    # (handler, mode, mwrites) -> index


def arm_blob(handler, mode, mwrites):
    key = (handler, mode, mwrites)
    if key not in ARM_BLOBS:
        ARM_BLOBS.append(key)
    return ARM_BLOBS.index(key)


ARM_RES = ["progress", "fiqs", "lastL", "cpsr", "alive", "sh4ops", "window_cyc", "SCIPD"]


def _arm_case(name, handler, mode, load, gap, fiqcfg=(0, 0, 0, 0, 0, 1), ms=20):
    """load: 0 SH-4 idle, 1 sound RAM writes, 2 sound RAM reads, 3 G2 DMA to sound RAM;
    gap: SH-4 busy-loop iterations (2 cycles each) between accesses;
    fiqcfg: SCIEB, TIMA, SCILV0, SCILV1, SCILV2, M writes"""
    @case(name, "arm7")
    def _(c):
        b = arm_blob(handler, mode, fiqcfg[5] if handler else 1)
        par = BLOBS.add(struct.pack("<8I", *fiqcfg[:5], 0, 0, 0))
        c.call("arm_test", ARM_RES, b | (load << 8) | (ms << 16), gap, ("blob", par))
    return _


for _mode, _mn in ((0, "ALU"), (1, "LDST")):
    _arm_case(f"ARM_{_mn}_IDLE", 0, _mode, 0, 0)
    for _g in (0, 64, 256, 1024, 4096):
        _arm_case(f"ARM_{_mn}_WR_GAP{_g}", 0, _mode, 1, _g)
    for _g in (0, 256):
        _arm_case(f"ARM_{_mn}_RD_GAP{_g}", 0, _mode, 2, _g)
    _arm_case(f"ARM_{_mn}_G2DMA", 0, _mode, 3, 0)
# FIQ: (SCIEB, TIMA, SCILV0, SCILV1, SCILV2, M writes)
_arm_case("FIQ_DISC4", 1, 0, 0, 0, (0x40, 0x02F0, 0xFF, 0, 0, 1), ms=50)
_arm_case("FIQ_DISC4_M4", 1, 0, 0, 0, (0x40, 0x02F0, 0xFF, 0, 0, 4), ms=50)
_arm_case("FIQ_DOLPHIN", 2, 0, 0, 0, (0x40, 0x00F0, 0x18, 0x50, 0x08, 4), ms=50)
_arm_case("FIQ_DOLPHIN_L1", 2, 0, 0, 0, (0x40, 0x00F0, 0xFF, 0, 0, 4), ms=50)
_arm_case("FIQ_DOLPHIN_M1", 2, 0, 0, 0, (0x40, 0x00F0, 0x18, 0x50, 0x08, 1), ms=50)
_arm_case("FIQ_DOLPHIN_SH4WR", 2, 1, 1, 256, (0x40, 0x00F0, 0x18, 0x50, 0x08, 4), ms=50)
_arm_case("FIQ_SAMPLE_INT", 2, 0, 0, 0, (0x400, 0x00F0, 0x18, 0x50, 0x08, 4), ms=20)


# ---- punch-through at written references (last: PT_ALPHA_REF is never written before) ----
def _pt_case(name, ref):
    @case(name, "sort")
    def _(c):
        pt_body(c, ref)


_pt_case("PT_REF00", 0x00)
_pt_case("PT_REF80", 0x80)
_pt_case("PT_REFFF", 0xFF)
_pt_case("PT_REF41", 0x41)

# the boot snapshot (case 0): read before anything is written
BOOT_REGS = [("PT_ALPHA_REF", PT_ALPHA_REF), ("FPU_SHAD_SCALE", FPU_SHAD_SCALE), ("FPU_CULL_VAL", FPU_CULL_VAL),
             ("FPU_PARAM_CFG", FPU_PARAM_CFG), ("HALF_OFFSET", HALF_OFFSET), ("FPU_PERP_VAL", FPU_PERP_VAL),
             ("ISP_BACKGND_D", ISP_BACKGND_D), ("ISP_BACKGND_T", ISP_BACKGND_T), ("ISP_FEED_CFG", ISP_FEED_CFG),
             ("FOG_COL_RAM", FOG_COL_RAM), ("FOG_COL_VERT", FOG_COL_VERT), ("FOG_DENSITY", FOG_DENSITY),
             ("FOG_CLAMP_MAX", FOG_CLAMP_MAX), ("FOG_CLAMP_MIN", FOG_CLAMP_MIN), ("TEXT_CONTROL", TEXT_CONTROL),
             ("PAL_RAM_CTRL", PAL_RAM_CTRL), ("Y_COEFF", 0x118), ("SCALER_CTL", SCALER_CTL),
             ("FB_W_CTRL", FB_W_CTRL), ("FB_W_LINESTRIDE", FB_W_LINESTRIDE), ("SPAN_SORT_CFG", SPAN_SORT_CFG),
             ("TA_ALLOC_CTRL", TA_ALLOC_CTRL), ("TA_GLOB_TILE_CLIP", TA_GLOB_TILE_CLIP), ("SDRAM_CFG", 0xA8),
             ("SDRAM_REFRESH", 0xA0), ("FB_BURSTCTRL", 0x110), ("PVR_ID", 0x00), ("PVR_REV", 0x04),
             ("FOG_TABLE0", FOG_TABLE), ("FOG_TABLE1", FOG_TABLE + 4), ("FOG_TABLE127", FOG_TABLE + 0x1FC),
             ("PALETTE0", PALETTE), ("PALETTE1", PALETTE + 4), ("PALETTE1023", PALETTE + 0xFFC),
             ("TA_YUV_TEX_CTRL", TA_YUV_TEX_CTRL), ("SPG_CONTROL", 0xD0), ("FB_R_CTRL", 0x44)]


def build_cases():
    """runs the case builders once (module state: BLOBS, ALL_HASHES)"""
    if getattr(build_cases, "done", None):
        return build_cases.done
    boot = Case("BOOT", "boot")
    for nm, off in BOOT_REGS:
        boot.read(PVR + off, nm)
    out = [boot]
    for name, area, fn in CASES:
        c = Case(name, area)
        fn(c)
        out.append(c)
    build_cases.done = out
    return out


def result_layout():
    """[(case name, area, [result names])] in result-area order"""
    return [(c.name, c.area, list(c.res)) for c in build_cases()]


# ---------------------------------------------------------------------------
# Emit
# ---------------------------------------------------------------------------
def emit(gen, qr_ver=22, qr_ecc="M", qr_mask=0, expect=None):
    """expect: {hash index: 16 words} baked into the disc (our runtime's)"""
    spec = qrgen.Spec(qr_ver, qr_ecc, qr_mask)
    consts, data = spec.asm()
    with open(os.path.join(gen, "qr_tables.s"), "w") as f:
        f.write(consts)
    with open(os.path.join(gen, "qr_tables_data.s"), "w") as f:
        f.write(data)
    cases = build_cases()
    for i, key in enumerate(ARM_BLOBS):
        with open(os.path.join(gen, f"arm6_{i}.bin"), "wb") as f:
            f.write(arm_program(*key))
    with open(os.path.join(gen, "blobs.bin"), "wb") as f:
        f.write(bytes(BLOBS.data) + b"\0" * (-len(BLOBS.data) % 32))
    nres = sum(len(c.res) for c in cases)
    L = ["! generated by probe6_gen.py (do not edit)",
         f"    .equ NCASES,     {len(cases)}",
         f"    .equ NRESWORDS,  {nres}",
         f"    .equ NHASHES,    {len(ALL_HASHES)}",
         f"    .equ NARMBLOBS,  {len(ARM_BLOBS)}",
         "    .align 4", "case_tab:"]
    for i in range(len(cases)):
        L.append(f"    .long ops_{i}")
    for i, c in enumerate(cases):
        L.append(f"ops_{i}:")
        for op in c.ops:
            words = []
            for w in op:
                if isinstance(w, tuple) and w[0] == "blob":
                    words.append(f"blobs + 0x{w[1]:X}")
                elif isinstance(w, tuple) and w[0] == "func":
                    words.append(w[1])          # a probe6.s routine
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
    L += ["    .align 4", "arm_tab:"]
    for i in range(len(ARM_BLOBS)):
        L.append(f"    .long arm_b{i}, arm_b{i}_end")
    for i in range(len(ARM_BLOBS)):
        L += ["    .align 4", f"arm_b{i}:", f'    .incbin "arm6_{i}.bin"', f"arm_b{i}_end:"]
    L += ["    .align 4", "exp_hashes:"]
    for idx in range(len(ALL_HASHES)):
        e = (expect or {}).get(idx, [0] * 16)
        L.append("    .long " + ", ".join(f"0x{w:08X}" for w in e))
    with open(os.path.join(gen, "probe6_data.s"), "w") as f:
        f.write("\n".join(L) + "\n")
    import probe5_gen
    with open(os.path.join(gen, "probe6_aica.s"), "w") as f:
        f.write("! generated by probe6_gen.py: ARM7 held, silent, channels off\n" +
                "\n".join(probe5_gen.emit_list("aica_init_list", probe5_gen.list_init())) + "\n")
    # blobs go after the reserved RAM hole (see probe6.s): their own file
    with open(os.path.join(gen, "probe6_blobs.s"), "w") as f:
        f.write("! generated by probe6_gen.py\n    .align 32\nblobs:\n    .incbin \"blobs.bin\"\nblobs_end:\n")
    T = [f"# probe disc 6: {len(cases)} cases, {nres} result words, {len(ALL_HASHES)} hashes, "
         f"blobs {len(BLOBS.data)} bytes"]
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
