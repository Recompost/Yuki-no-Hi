#!/usr/bin/env python3
"""Generated data for hardware probe disc 7 (probe7.s): disc 6's render
cases with a render setup fixed for real hardware, after render sanity
cases that find out why every disc 6 render timed out on a real Dreamcast.

Original work, MIT licence (part of the game repository).  Every texture, TA list and
palette is synthetic (made here or in probe6_gen.py); no game data is used.

The render cases come from probe6_gen.py, loaded as a private copy of the
module (so disc 6's own build and decoding are unchanged) whose setup() and
Case.render are replaced here:

  setup (render cases): SOFTRESET 3 then 0 (TA and core: disc 6 reset only
      the TA, and nothing reset the core after the boot ROM, as KOS's
      pvr_init and Kamui do); a KOS-style region array (a first region
      0x10000000, "no write-out", every list empty, then the tiles); the OPB
      grows up (TA_ALLOC_CTRL bit 20 clear, as KOS now); the rest as disc 6.
  render: STARTRENDER = 0xFFFFFFFF (Kamui and KOS; disc 6 wrote 1), and a
      core reset after a timeout so that one hung render does not hang the
      rest.

Op 0x06 RENDER now has two words: the STARTRENDER value and a mode (bit 0
core reset after a timeout, bit 1 the snapshot: ISTNRM after the clear, just
after the write and at the end, then SNAP_NAMES' registers).

Writes into <out>/gen/: qr_tables.s, qr_tables_data.s, probe7_data.s,
probe7_aica.s, probe7_blobs.s, blobs.bin, cases.txt.
"""
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qrgen  # noqa: E402

_spec = importlib.util.spec_from_file_location("probe6_gen_for7", os.path.join(HERE, "probe6_gen.py"))
g = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(g)

VERSION = 0x0700
START_GO = 0xFFFFFFFF
M_RESET, M_SNAP = 1, 2
SNAP_NAMES = ["IST_clr", "IST_post", "IST_end",
              "STARTRENDER", "PARAM_BASE", "REGION_BASE", "FB_W_CTRL", "FB_W_LINESTRIDE", "FB_W_SOF1",
              "FB_X_CLIP", "FB_Y_CLIP", "FPU_PARAM_CFG", "ISP_BACKGND_T", "SPG_STATUS", "TA_NEXT_OPB",
              "TA_ITP_CURRENT", "TA_ALLOC_CTRL", "TA_LIST_INIT", "ISTEXT"]
DROP_AREAS = ("arm7", "ch2dma")
ALLOC_UP = g.ALLOC_CTRL & ~0x00100000

ALL_HASHES = g.ALL_HASHES
HASH_FMT = g.HASH_FMT
BLOBS = g.BLOBS
base_setup = g.setup


def render(self, tag="R", value=START_GO, mode=M_RESET):
    self.ops.append([g.OP_RENDER, value & 0xFFFFFFFF, mode])
    self.res += [f"{tag}_b0", f"{tag}_b1", f"{tag}_b2", f"{tag}_isterr"]
    if mode & M_SNAP:
        self.res += [f"{tag}_{n}" for n in SNAP_NAMES]


g.Case.render = render


def region_array(tw, th, lists, presort=0, first=True):
    """KOS's layout (pvr_buffers.c): a first region 0x10000000 (no write-out,
    every list empty), then each tile; the last tile has bit 31"""
    out = [0x10000000] + [0x80000000] * 5 if first else []
    area = g.OPB_WORDS * 4 * tw * th
    for y in range(th):
        for x in range(tw):
            ctl = (y << 8) | (x << 2) | (presort << 29)
            if x == tw - 1 and y == th - 1:
                ctl |= 0x80000000
            out.append(ctl)
            for lst in range(5):
                out.append(g.OL_BASE + lst * area + (y * tw + x) * g.OPB_WORDS * 4 if lst in lists else 0x80000000)
    return struct.pack(f"<{len(out)}I", *out)


def setup(c, *, w=64, h=64, fbmode=6, dither=0, kval=0, athr=0, target=None, bg=None, bgd=1e-4, presort=0,
          feed=0x00800408, shad=0, fog=(0x00FFFFFF, 0x00FFFFFF, 0xFF07, 0xFFFFFFFF, 0x00000000), scaler=0x400,
          bgt=None, lists=None, fill=True, reset=3, first_region=True, alloc=ALLOC_UP):
    """disc 6's setup() with the fixes (module docstring); reset / first_region
    / alloc let the sanity cases take each fix away"""
    tw, th = w // 32, h // 32
    bpp = {0: 2, 1: 2, 2: 2, 3: 2, 4: 3, 5: 4, 6: 4}[fbmode]
    tgt = g.TARGET if target is None else target
    c.reg(g.SOFTRESET, reset)
    c.reg(g.SOFTRESET, 0)
    c.reg(g.TA_OL_BASE, g.OL_BASE)
    c.reg(g.TA_ISP_BASE_R, g.TA_ISP_BASE)
    c.reg(g.TA_OL_LIMIT, g.OL_LIMIT)
    c.reg(g.TA_ISP_LIMIT_R, g.TA_ISP_LIMIT)
    c.reg(g.TA_GLOB_TILE_CLIP, ((th - 1) << 16) | (tw - 1))
    c.reg(g.TA_ALLOC_CTRL, alloc)
    c.reg(g.TA_NEXT_OPB_INIT, g.OL_BASE + 5 * g.OPB_WORDS * 4 * tw * th)
    c.reg(g.TA_LIST_INIT, 0x80000000)
    c.dread(g.PVR + g.TA_LIST_INIT)
    c.reg(g.ISTERR, 0xFFFFFFFF)
    c.region_lists = list(lists if lists is not None else range(5))
    c.lists = []
    c.copy(g.VRAM32 + g.REGION, region_array(tw, th, c.region_lists, presort, first_region))
    c.copy(g.VRAM32 + g.PARAM_BASE, g.bg_poly(*(bg if bg else ())))
    c.reg(g.PARAM_BASE_R, g.PARAM_BASE)
    c.reg(g.REGION_BASE, g.REGION)
    c.reg(g.SPAN_SORT_CFG, 0x101)
    c.reg(g.FPU_PARAM_CFG, 0x0027DF77)
    c.reg(g.HALF_OFFSET, 7)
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
    if fill and not (tgt & 0x01000000):
        c.fill(g.VRAM32 + tgt, 0xA5A5A5A5, w * h * bpp // 4)
    c.geom = (w, h, bpp, tgt)
    c.fbmode = fbmode


g.setup = setup          # disc 6's case builders call setup() through their module


# ---------------------------------------------------------------------------
# Render sanity cases (first, in this order: the first one is the first
# render after the boot ROM, exactly as disc 6 did it)
# ---------------------------------------------------------------------------
def sanity_scene(c):
    """a gradient background and two opaque quads (64 x 64, ARGB8888)"""
    ta = g.TA()
    ta.poly(g.L_OP, g.quad(8, 8, 40, 40, 2.0, base=0xFFFF8000))
    ta.poly(g.L_OP, g.quad(24, 24, 56, 56, 1.0, base=(0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF, 0xFFFF00FF)))
    ta.end()
    c.ta_send(ta)


SANITY = []


def sanity(name, doc, *, disc6=False, value=START_GO, core_first=False, reset_after=True, **setup_kw):
    def build(c):
        bg = ((0xFFFF0000, 0xFF00FF00, 0xFF0000FF),)
        if disc6:
            base_setup(c, bg=bg, lists=[g.L_OP])
        else:
            setup(c, bg=bg, lists=[g.L_OP], **setup_kw)
        if core_first:
            c.reg(g.SOFTRESET, 2)
            c.reg(g.SOFTRESET, 0)
        sanity_scene(c)
        c.render("R", value=value, mode=M_SNAP | (M_RESET if reset_after else 0))
        w, h, bpp, tgt = c.geom
        c.hash(g.VRAM32 + tgt, w * bpp, w * bpp, h, "FB")
    build.__doc__ = doc
    SANITY.append((name, "sanity", build))


sanity("SAN_DISC6", "disc 6's setup and STARTRENDER = 1, no core reset: does it reproduce the timeout?",
       disc6=True, value=1, reset_after=False)
sanity("SAN_DISC6_GOFF", "as SAN_DISC6, STARTRENDER = 0xFFFFFFFF", disc6=True, reset_after=False)
sanity("SAN_DISC6_CORE", "as SAN_DISC6 (STARTRENDER 1) after SOFTRESET 2, 0 (core)", disc6=True, value=1,
       core_first=True, reset_after=False)
sanity("SAN_DISC6_AGAIN", "as SAN_DISC6 again (no reset): does a render work once one has?", disc6=True, value=1,
       reset_after=False)
sanity("SAN_FIXED", "the render cases' setup: every fix")
sanity("SAN_FIXED_START1", "every fix but STARTRENDER = 1", value=1)
sanity("SAN_FIXED_NOFIRST", "every fix but the first (dummy) region", first_region=False)
sanity("SAN_FIXED_TARESET", "every fix but SOFTRESET 1 (TA only) per case", reset=1)
sanity("SAN_FIXED_DOWN", "every fix but the OPB grows down (TA_ALLOC_CTRL bit 20, as disc 6)",
       alloc=g.ALLOC_CTRL)
sanity("SAN_FIXED_REPEAT", "SAN_FIXED again (after every variant)")


def build_cases():
    """BOOT, the sanity cases, then disc 6's render cases (ARM7 / CH2 left out)"""
    if getattr(build_cases, "done", None):
        return build_cases.done
    boot = g.Case("BOOT", "boot")
    for nm, off in g.BOOT_REGS:
        boot.read(g.PVR + off, nm)
    out = [boot]
    for name, area, fn in SANITY + [x for x in g.CASES if x[1] not in DROP_AREAS]:
        c = g.Case(name, area)
        fn(c)
        out.append(c)
    build_cases.done = out
    return out


def result_layout():
    return [(c.name, c.area, list(c.res)) for c in build_cases()]


def emit(gen, qr_ver=22, qr_ecc="M", qr_mask=0, expect=None):
    """expect: {hash index: 16 words} baked into the disc (our runtime's)"""
    spec = qrgen.Spec(qr_ver, qr_ecc, qr_mask)
    consts, data = spec.asm()
    with open(os.path.join(gen, "qr_tables.s"), "w") as f:
        f.write(consts)
    with open(os.path.join(gen, "qr_tables_data.s"), "w") as f:
        f.write(data)
    cases = build_cases()
    assert not g.ARM_BLOBS
    with open(os.path.join(gen, "blobs.bin"), "wb") as f:
        f.write(bytes(BLOBS.data) + b"\0" * (-len(BLOBS.data) % 32))
    nres = sum(len(c.res) for c in cases)
    L = ["! generated by probe7_gen.py (do not edit)",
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
    with open(os.path.join(gen, "probe7_data.s"), "w") as f:
        f.write("\n".join(L) + "\n")
    import probe5_gen
    with open(os.path.join(gen, "probe7_aica.s"), "w") as f:
        f.write("! generated by probe7_gen.py: ARM7 held, silent, channels off\n" +
                "\n".join(probe5_gen.emit_list("aica_init_list", probe5_gen.list_init())) + "\n")
    with open(os.path.join(gen, "probe7_blobs.s"), "w") as f:
        f.write("! generated by probe7_gen.py\n    .align 32\nblobs:\n    .incbin \"blobs.bin\"\nblobs_end:\n")
    T = [f"# probe disc 7: {len(cases)} cases, {nres} result words, {len(ALL_HASHES)} hashes, "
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
