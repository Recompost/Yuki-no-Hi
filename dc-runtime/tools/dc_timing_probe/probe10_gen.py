#!/usr/bin/env python3
"""Generated data for hardware probe disc 10 (probe10.s): the ARM7 / AICA
timing that the runtime still models from guesses, and the PowerVR items that
discs 6-9 left unmeasured.

Original work, MIT licence (part of the game repository).  Every ARM7 program, TA list and
texture is synthetic (made here); no game data is used.

Cases, in run order (the ARM7 / AICA ones first: they are the point):

  AICA_SETUP       channel 0 plays silent PCM16 zeros (loop 0..0xFFFF, OCT 0):
                   a 44.1 kHz counter (CA, read through the monitor, MSLC 0)
  CA_DENSE/SPARSE  CA read by the SH-4 back to back (128 points) and every
                   2 ms (64 points), each with the CPU cycle count: the sample
                   clock against the SH-4's, and how CA steps
  TIMERS_*         timers A/B/C at prescales 0-7, polled through MCIPD by the
                   SH-4: overflow count, first and last overflow (CPU cycles),
                   the counter read just after the first overflow and at the end
  TPHASE_*         a timer written with count 0xFF at prescale 0 / 3 / 7, 12
                   times at shifting moments: cycles to the overflow (is the
                   prescaler reset by the write?)
  ARM_*            one ARM7 kernel each (N iterations of a body, timed by CA
                   at its start and end): instruction classes disc 4 did not
                   measure, and ARM7 reads / writes of AICA registers and sound
                   RAM areas (wait states)
  FQ_*             ARM7 FIQ behaviour: acknowledge orders and prescales that
                   bisect disc 6's storm, timers B and C, the sample interrupt
                   at level 1 and level 0, level 0 for timer A, and two "ring"
                   cases that log the main loop's count, CA and the timer at
                   every FIQ entry (FIQ cost and latency)
  AICA_OFF         channel 0 keyed off
  TS_*             TA parameter sizes: one polygon of each kind into a 1-tile
                   target, no render; TA_ITP_CURRENT and TA_NEXT_OPB, the
                   tile's object-list words and the first 64 parameter words
  RD_*             render-done timing (ISTNRM bits 0-2) of small translucent,
                   punch-through and textured scenes, each rendered twice

Every ARM7 program is loaded at sound RAM 0 with the ARM held; parameters at
0xF000, outputs at 0xF100 (see arm_run in probe10.s).
"""
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qrgen  # noqa: E402
import probe4_gen as p4  # noqa: E402  (ArmAsm)
import probe2_gen as g2  # noqa: E402  (AICA channel registers)

_spec = importlib.util.spec_from_file_location("probe9_gen_for10", os.path.join(HERE, "probe9_gen.py"))
p9 = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(p9)
p7, g = p9.p7, p9.g

VERSION = 0x0A00
ALL_HASHES = g.ALL_HASHES
HASH_FMT = g.HASH_FMT
BLOBS = g.BLOBS
L_OP, L_OM, L_TR, L_TM, L_PT = range(5)
TA, quad, tsp, tcw, isp, argb, f32 = g.TA, g.quad, g.tsp, g.tcw, g.isp, g.argb, g.f32
VRAM32, PVR = g.VRAM32, g.PVR
FILL = 0xA5A5A5A5
CASES = []

# sound RAM plan (byte offsets)
PAR = 0xF000
OUT = 0xF100
DATA = 0x10000
DATA_HI = 0x1F0000
ZERO_BLK = 0x30000           # 128 KB of zeros: channel 0's samples
DONE = 0x600D
ARM_CPU_HZ = 22579200        # 512 per sample at 44.1 kHz (nominal)

# extra conditions for ArmAsm (it only had al / eq / ne)
p4.COND.update({"cs": 2, "hs": 2, "cc": 3, "lo": 3, "mi": 4, "pl": 5, "vs": 6, "vc": 7, "hi": 8, "ls": 9,
                "ge": 10, "lt": 11, "gt": 12, "le": 13})
C = p4.COND


def case(name, area):
    def deco(fn):
        CASES.append((name, area, fn))
        return fn
    return deco


# ---------------------------------------------------------------------------
# ARM7 assembler additions (ARMv3 encodings)
# ---------------------------------------------------------------------------
class Arm(p4.ArmAsm):
    def ldrb(self, rd, rn, off=0):
        self.word(0xE5D00000 | (rn << 16) | (rd << 12) | off)

    def strb(self, rd, rn, off=0):
        self.word(0xE5C00000 | (rn << 16) | (rd << 12) | off)

    def str_post(self, rd, rn, step=4, cond="al"):
        self.word((C[cond] << 28) | 0x04800000 | (rn << 16) | (rd << 12) | step)

    def ldr_c(self, rd, rn, off=0, cond="al"):
        self.word((C[cond] << 28) | 0x05900000 | (rn << 16) | (rd << 12) | off)

    def swp(self, rd, rm, rn):
        self.word(0xE1000090 | (rn << 16) | (rd << 12) | rm)

    def mla(self, rd, rm, rs, rn):
        self.word(0xE0200090 | (rd << 16) | (rn << 12) | (rs << 8) | rm)

    def umull(self, rdlo, rdhi, rm, rs):
        self.word(0xE0800090 | (rdhi << 16) | (rdlo << 12) | (rs << 8) | rm)

    def add_rsh(self, rd, rn, rm, rs):
        """add rd, rn, rm, lsl rs (register-specified shift)"""
        self.word(0xE0800010 | (rn << 16) | (rd << 12) | (rs << 8) | rm)

    def swi(self):
        self.word(0xEF000000)

    def movs_pc_lr(self):
        self.word(0xE1B0F00E)

    def subs_pc_lr4(self):
        self.word(0xE25EF004)


def prologue(A, fiq=None):
    """vectors, the undefined / SWI / hang handlers, then 'reset' with
    r11 = PAR, r9 = 0x802800, r10 = DATA, r8 = 0 (undefined count), the CPSR
    at reset in OUT+4"""
    A.b("reset")                                    # 0x00
    A.b("undef_h")                                  # 0x04
    A.b("swi_h")                                    # 0x08
    for _ in range(4):
        A.b("hang")                                 # 0x0C - 0x18
    A.label("fiq")                                  # 0x1C
    if fiq:
        fiq(A)
    else:
        A.b("hang")
    A.label("undef_h")                              # count, skip the instruction
    A.dp("add", 8, 8, imm=1)
    A.movs_pc_lr()
    A.label("swi_h")
    A.movs_pc_lr()
    A.label("hang")
    A.mov(1, imm=PAR)
    A.ldr_const(0, 0xDEAD)
    A.str_(0, 1, 0x100)
    A.label("hang_l")
    A.b("hang_l")
    A.label("reset")
    A.mov(11, imm=PAR)
    A.mrs(0)
    A.str_(0, 11, 0x104)
    A.ldr_const(9, 0x00802800)
    A.mov(10, imm=DATA)
    A.mov(8, imm=0)


def epilogue_done(A):
    A.ldr_const(0, DONE)
    A.str_(0, 11, 0x100)
    A.label("spin")
    A.b("spin")


# ---------------------------------------------------------------------------
# ARM7 kernels: name -> (body builder, accesses A, internal cycles I per
# iteration including the subs + bne, setup builder or None).  The A / I counts
# are the ARM7 S/N/I decomposition (probe4_analysis.md (b)): what the runtime's
# hw model (A = 65/8, I = 31/8 ARM cycles) predicts.
# ---------------------------------------------------------------------------
KERNELS = {}


def kernel(name, a, i, setup=None):
    def deco(fn):
        KERNELS[name] = (fn, a, i, setup)
        return fn
    return deco


@kernel("LOOP", 4, 0)
def _(A):
    pass


@kernel("ALU16", 20, 0)
def _(A):
    for _ in range(16):
        A.dp("add", 0, 0, imm=1)


@kernel("SHIFTREG16", 20, 16, setup=lambda A: (A.mov(1, imm=3), A.mov(2, imm=2)))
def _(A):
    for _ in range(16):
        A.add_rsh(0, 0, 1, 2)


@kernel("CONDFALSE16", 20, 0)
def _(A):
    for _ in range(16):
        A.dp("add", 0, 0, imm=1, cond="eq")       # Z is clear in the loop


@kernel("PSR16", 20, 0, setup=lambda A: A.mrs(3))
def _(A):
    for _ in range(8):
        A.mrs(0)
        A.msr(3)


@kernel("LDR8", 20, 8)
def _(A):
    for _ in range(8):
        A.ldr(0, 10, 0)


@kernel("LDRB8", 20, 8)
def _(A):
    for k in range(8):
        A.ldrb(0, 10, k)


@kernel("STR8", 20, 0)
def _(A):
    for _ in range(8):
        A.str_(0, 10, 0)


@kernel("STRB8", 20, 0)
def _(A):
    for k in range(8):
        A.strb(0, 10, k)


@kernel("LDRHI8", 20, 8, setup=lambda A: A.ldr_const(7, DATA_HI))
def _(A):
    for _ in range(8):
        A.ldr(0, 7, 0)


@kernel("LDM1X8", 20, 8)
def _(A):
    for _ in range(8):
        A.ldm(10, [0])


@kernel("LDM4X4", 24, 4)
def _(A):
    for _ in range(4):
        A.ldm(10, range(4))


@kernel("LDM8X2", 22, 2)
def _(A):
    for _ in range(2):
        A.ldm(10, range(8))


@kernel("STM1X8", 20, 0)
def _(A):
    for _ in range(8):
        A.stm(10, [0])


@kernel("STM4X4", 24, 0)
def _(A):
    for _ in range(4):
        A.stm(10, range(4))


def _mul_kernel(name, rs, mla=False):
    m = 1 if rs in (3, 0xFFFFFFFF) else 2 if rs < 1 << 16 else 3 if rs < 1 << 24 else 4

    @kernel(name, 12, 8 * (m + (1 if mla else 0)), setup=lambda A: (A.ldr_const(2, rs), A.mov(3, imm=5)))
    def _(A):
        for _ in range(8):
            if mla:
                A.mla(0, 3, 2, 0)
            else:
                A.mul(0, 3, 2)


_mul_kernel("MUL_M1", 3)
_mul_kernel("MUL_M2", 0x300)
_mul_kernel("MUL_M3", 0x30000)
_mul_kernel("MUL_M4", 0x3000000)
_mul_kernel("MUL_NEG1", 0xFFFFFFFF)
_mul_kernel("MLA_M1", 3, mla=True)


@kernel("SWP8", 28, 8, setup=lambda A: A.mov(1, imm=7))
def _(A):
    for _ in range(8):
        A.swp(0, 1, 10)


@kernel("B8", 28, 0)
def _(A):
    for k in range(8):
        A.b(f"bk{k}")
        A.label(f"bk{k}")


@kernel("LDRPC4", 20, 4)
def _(A):
    for k in range(4):
        A.word(0xE51FF004)                             # ldr pc, [pc, #-4]
        A.emit(lambda a, L: a + 4)                     # -> the next instruction


@kernel("SWI4", 28, 0)
def _(A):
    for _ in range(4):
        A.swi()


def _reg_kernel(name, addr, write=False):
    @kernel(name, 20, 0 if write else 8, setup=lambda A: (A.ldr_const(7, addr), A.mov(0, imm=0)))
    def _(A):
        for _ in range(8):
            if write:
                A.str_(0, 7, 0)
            else:
                A.ldr(1, 7, 0)


_reg_kernel("RD_CHREG8", 0x00800000 + 63 * 0x80 + 0x2C)       # channel 63 FLV0
_reg_kernel("RD_COMMON8", 0x00802800)
_reg_kernel("RD_CA8", 0x00802814)                               # the monitor (CA)
_reg_kernel("RD_SCIPD8", 0x008028A0)
_reg_kernel("RD_L8", 0x00802D00)
_reg_kernel("RD_DSPCOEF8", 0x00803000)
_reg_kernel("RD_DSPMEMS8", 0x00804400)
_reg_kernel("WR_CHREG8", 0x00800000 + 63 * 0x80 + 0x2C, True)
_reg_kernel("WR_COMMON8", 0x00802800, True)                     # MVOL 0 (as set)
_reg_kernel("WR_DSPCOEF8", 0x00803000, True)                    # no DSP program runs


@kernel("UMULL4", 12, 4)
def _(A):
    for _ in range(4):
        A.umull(0, 1, 3, 2)


def arm_kernel_program(name):
    body, a, i, setup = KERNELS[name]
    A = Arm()
    prologue(A)
    A.ldr(12, 11, 0)                                # N
    A.mov(3, imm=5)
    A.mov(2, imm=3)
    if setup:
        setup(A)
    A.dp("cmp", 0, 12, imm=0)                       # Z clear (N > 0)
    A.ldr(4, 9, 0x14)                               # CA at the start (stored now:
    A.str_(4, 11, 0x108)                            # LDM8X2 loads r0-r7)
    A.label("K")
    body(A)
    A.dp("sub", 12, 12, imm=1, s=True)
    A.b("K", cond="ne")
    A.ldr(5, 9, 0x14)                               # CA at the end
    A.str_(5, 11, 0x10C)
    A.str_(8, 11, 0x110)                            # undefined-instruction traps
    epilogue_done(A)
    return A.assemble()


# ---------------------------------------------------------------------------
# FIQ programs.  FIQ bank: r8 scratch, r9 = 0x802800, r10 = the SCIRE value,
# r11 = the timer reload value, r12 = count, r13 = OUT (ring: the ring
# pointer).  Handlers store the count to OUT+0x14 (a storm still reports it).
# ---------------------------------------------------------------------------
TOFF = {"A": 0x90, "B": 0x94, "C": 0x98}


def fiq_handler(order, tmr):
    t = TOFF[tmr]

    def L_read(A):
        A.ldr(8, 9, 0x500)
        A.str_(8, 13, 0x18)

    def count(A):
        A.dp("add", 12, 12, imm=1)
        A.str_(12, 13, 0x14)

    def scire(A):
        A.str_(10, 9, 0xA4)

    def reload(A):
        A.str_(11, 9, t)

    def ack(A):
        A.mov(8, imm=1)
        A.str_(8, 9, 0x504)

    def ring(A):
        A.dp("cmp", 0, 12, imm=64)
        A.str_post(0, 13, 4, cond="cc")             # the main loop's count
        A.ldr_c(8, 9, 0x14, cond="cc")
        A.str_post(8, 13, 4, cond="cc")             # CA
        A.ldr_c(8, 9, t, cond="cc")
        A.str_post(8, 13, 4, cond="cc")             # the timer, before its reload

    seq = {"dol": [L_read, reload, scire, count, ack],          # DOLPHIN.DRV's order
           "d4": [count, scire, reload, ack],                   # disc 4's
           "noreload": [L_read, scire, count, ack],
           "monly": [count, ack],
           "mfirst": [L_read, reload, ack, scire, count],
           "ring": [ring, lambda A: A.ldr(8, 9, 0x500), reload, scire,
                    lambda A: A.dp("add", 12, 12, imm=1), ack]}[order]

    def fn(A):
        for s in seq:
            s(A)
        A.subs_pc_lr4()
    return fn


def arm_fiq_program(order, tmr, tinit):
    """main loop: count in r0 (stored to OUT+0x10 each pass) until CA has
    advanced PAR+0x1C samples, then FIQs off and the results stored"""
    A = Arm()
    prologue(A, fiq_handler(order, tmr))
    t = TOFF[tmr]
    A.mov(1, imm=OUT)
    A.ldr(2, 11, 0x04)                              # SCIRE value
    A.ldr(3, 11, 0x08)                              # timer reload value
    A.mov(0, imm=0xD1)                              # FIQ mode (I = F = 1): its bank
    A.msr(0)
    A.ldr_const(9, 0x00802800)
    A.mov(10, rm=2)
    A.mov(11, rm=3)
    A.mov(12, imm=0)
    A.mov(13, rm=1)
    if order == "ring":
        A.dp("add", 13, 13, imm=0x40)
    A.mov(0, imm=0xD3)                              # back to SVC, I = F = 1
    A.msr(0)
    A.mov(11, imm=PAR)                              # SVC r9 / r11 set again (as disc 6:
    A.ldr_const(9, 0x00802800)                      # not every emulator banks on MSR)
    A.ldr_const(2, 0x7FF)
    A.str_(2, 9, 0xA4)                              # SCIRE: everything pending
    A.ldr(2, 11, 0x0C)
    A.str_(2, 9, 0xA8)                              # SCILV0..2
    A.ldr(2, 11, 0x10)
    A.str_(2, 9, 0xAC)
    A.ldr(2, 11, 0x14)
    A.str_(2, 9, 0xB0)
    A.ldr(2, 11, 0x18)
    A.str_(2, 9, t)                                 # the timer's first value
    A.mov(2, imm=1)
    A.str_(2, 9, 0x504)                             # M: acknowledge anything latched
    A.ldr(5, 11, 0x1C)
    A.dp("mov", 5, 0, rm=5, lsl=16)                 # window << 16 (samples)
    A.mov(0, imm=0)
    A.ldr(4, 9, 0x14)                               # CA at the start
    A.str_(4, 11, 0x108)
    A.ldr(2, 11, 0x00)
    A.str_(2, 9, 0x9C)                              # SCIEB
    A.mov(2, imm=0x93)                              # SVC, I = 1, F = 0
    A.msr(2)
    A.label("ml")
    A.dp("add", 0, 0, imm=1)
    A.str_(0, 11, 0x110)
    A.ldr(2, 9, 0x14)
    A.dp("sub", 2, 2, rm=4)
    A.dp("mov", 2, 0, rm=2, lsl=16)
    A.dp("cmp", 0, 2, rm=5)
    A.b("ml", cond="cc")
    A.mov(2, imm=0xD3)                              # I = F = 1
    A.msr(2)
    A.ldr(3, 9, 0x14)
    A.str_(3, 11, 0x10C)                            # CA at the end
    A.mov(2, imm=0)
    A.str_(2, 9, 0x9C)                              # SCIEB = 0
    A.ldr(2, 9, 0xA0)
    A.str_(2, 11, 0x11C)                            # SCIPD
    A.ldr(2, 9, 0x500)
    A.str_(2, 11, 0x120)                            # L
    A.ldr(2, 9, t)
    A.str_(2, 11, 0x128)                            # the timer register
    A.mov(2, imm=0xD1)
    A.msr(2)
    A.mov(3, rm=12)                                 # FIQ count (bank)
    A.mov(2, imm=0xD3)
    A.msr(2)
    A.mov(11, imm=PAR)
    A.str_(3, 11, 0x124)
    epilogue_done(A)
    del tinit                                       # (part of the blob key; the value comes from PAR)
    return A.assemble()


# ---------------------------------------------------------------------------
# blobs and cases
# ---------------------------------------------------------------------------
ARM_BLOBS = []      # (kind, key) -> index


def arm_blob(key):
    if key not in ARM_BLOBS:
        ARM_BLOBS.append(key)
    return ARM_BLOBS.index(key)


def arm_bytes(key):
    if key[0] == "k":
        return arm_kernel_program(key[1])
    return arm_fiq_program(*key[1:])


KOUT = ["done", "cpsr", "ca0", "ca1", "undefs"]
FOUT = ["done", "cpsr", "ca0", "ca1", "mainloop", "fiqs", "lastL", "SCIPD", "L_end", "fiqs_bank", "timer_end"]


def kernel_n(name, ms=20):
    """iterations for about ms milliseconds under the hw model"""
    _, a, i, _ = KERNELS[name]
    cyc = a * 65 / 8 + i * 31 / 8
    return max(16, int(ms * 1e-3 * ARM_CPU_HZ / cyc))


def _arm_kernel_case(name, ms=20, timeout=400):
    @case(f"ARM_{name}", "armk")
    def _(c):
        b = arm_blob(("k", name))
        par = BLOBS.add(struct.pack("<8I", kernel_n(name, ms), 0, 0, 0, 0, 0, 0, 0))
        c.call("arm_run", ["sh4_cyc"] + KOUT, b | (timeout << 16), ("blob", par), len(KOUT))


def _fiq_case(name, order, tmr, scieb, tinit, levels, window, timeout=None, ring=False):
    """levels: SCILV0..2; window in samples"""
    reload = tinit if order != "noreload" else 0
    nout = 0x40 // 4 + (64 * 3 if ring else 0)
    names = FOUT + [f"o{k}" for k in range(len(FOUT), 0x40 // 4)]
    if ring:
        names += [f"r{k}_{n}" for k in range(64) for n in ("main", "ca", "tmr")]
    ms = window * 1000 // 44100 + 1

    @case(name, "fiq")
    def _(c):
        b = arm_blob(("f", order, tmr, tinit))
        par = BLOBS.add(struct.pack("<8I", scieb, scieb if order != "ring" else scieb, reload, *levels, tinit,
                                    window))
        c.call("arm_run", ["sh4_cyc"] + names, b | ((timeout or ms + 150) << 16), ("blob", par), nout)


# ---- AICA set-up: channel 0 as a sample counter ----
def aica_list(cmds):
    """run_list's format: (op << 24 | address, value) pairs, 0x7F000000 last"""
    codes = {"w": 0, "m": 1, "t": 4}
    out = []
    for op, a, v in cmds:
        out += [(codes[op] << 24) | a, v & 0xFFFFFFFF]
    out += [0x7F000000, 0]
    return struct.pack(f"<{len(out)}I", *out)


CH0_REGS, CH0_W0 = g2.chan_regs(0, ZERO_BLK, 0, 0xFFFF)


@case("AICA_SETUP", "aica")
def _(c):
    c.call("aram_fill", [], ZERO_BLK, 0x20000 // 4, 0)
    lst = [("w", r, v) for r, v in CH0_REGS] + g2.key([(0, CH0_W0)], True) + [("w", 0x280C, 0)]
    c.call("run_list", [], ("blob", BLOBS.add(aica_list(lst))))
    c.call("ca_trace", ["CA_a_cyc", "CA_a", "CA_b_cyc", "CA_b"], 2, 12500, 0)


@case("CA_DENSE", "ca")
def _(c):
    c.call("ca_trace", [f"{n}{k}" for k in range(128) for n in ("cyc", "ca")], 128, 0, 0)


@case("CA_SPARSE", "ca")
def _(c):
    c.call("ca_trace", [f"{n}{k}" for k in range(64) for n in ("cyc", "ca")], 64, 25000, 0)


TNAMES = [f"{t}_{n}" for t in "ABC" for n in ("count", "first", "last", "rb_first", "rb_end")] + ["SCIPD", "MCIPD"]


def _timers_case(name, pa, pb, pc, count, ms):
    @case(name, "timers")
    def _(c):
        c.call("aica_timers", TNAMES, (pa << 8 | count) | (pb << 8 | count) << 16, (pc << 8 | count) | ms << 16, 0)


_timers_case("TIMERS_P012", 0, 1, 2, 0, 160)
_timers_case("TIMERS_P345", 3, 4, 5, 0xF0, 460)
_timers_case("TIMERS_P670", 6, 7, 0, 0xF0, 820)


def _phase_case(name, p):
    @case(name, "tphase")
    def _(c):
        c.call("timer_phase", [f"dt{k}" for k in range(12)], (p << 8) | 0xFF, 12, 1373)


_phase_case("TPHASE_P0", 0)
_phase_case("TPHASE_P3", 3)
_phase_case("TPHASE_P7", 7)

KERNEL_ORDER = ["LOOP", "ALU16", "SHIFTREG16", "CONDFALSE16", "PSR16", "LDR8", "LDRB8", "STR8", "STRB8", "LDRHI8",
                "LDM1X8", "LDM4X4", "LDM8X2", "STM1X8", "STM4X4", "MUL_M1", "MUL_M2", "MUL_M3", "MUL_M4",
                "MUL_NEG1", "MLA_M1", "SWP8", "B8", "LDRPC4", "SWI4", "RD_CHREG8", "RD_COMMON8", "RD_CA8",
                "RD_SCIPD8", "RD_L8", "RD_DSPCOEF8", "RD_DSPMEMS8", "WR_CHREG8", "WR_COMMON8", "WR_DSPCOEF8",
                "UMULL4"]
for _k in KERNEL_ORDER:
    _arm_kernel_case(_k)

DOL_LV = (0x18, 0x50, 0x08)          # DOLPHIN.DRV's SCILV0..2 (timer A at level 2)
L1 = (0xFF, 0, 0)
L0 = (0, 0, 0)
W50 = 2205                           # 50 ms of samples
_fiq_case("FQ_NONE", "dol", "A", 0, 0xF0, DOL_LV, W50)
_fiq_case("FQ_DOL_P0", "dol", "A", 0x40, 0x00F0, DOL_LV, W50)
_fiq_case("FQ_DOL_P2", "dol", "A", 0x40, 0x02F0, DOL_LV, W50)
_fiq_case("FQ_D4_P0", "d4", "A", 0x40, 0x00F0, L1, W50)
_fiq_case("FQ_D4_P2", "d4", "A", 0x40, 0x02F0, L1, W50)
_fiq_case("FQ_NORELOAD", "noreload", "A", 0x40, 0x00F0, DOL_LV, W50)
_fiq_case("FQ_MONLY", "monly", "A", 0x40, 0x00F0, DOL_LV, W50)
_fiq_case("FQ_MFIRST", "mfirst", "A", 0x40, 0x00F0, DOL_LV, W50)
_fiq_case("FQ_TIMB", "dol", "B", 0x80, 0x00F0, L1, W50)
_fiq_case("FQ_TIMC", "dol", "C", 0x100, 0x00F0, L1, W50)
_fiq_case("FQ_TIMA_L0", "dol", "A", 0x40, 0x00F0, L0, W50)
_fiq_case("FQ_SAMPLE_L1", "noreload", "A", 0x400, 0x0000, L1, 441)
_fiq_case("FQ_SAMPLE_L0", "noreload", "A", 0x400, 0x0000, L0, 441)
_fiq_case("FQ_RING16", "ring", "A", 0x40, 0x00F0, DOL_LV, 16 * 64 + 200, ring=True)
_fiq_case("FQ_RING64", "ring", "A", 0x40, 0x00C0, DOL_LV, 64 * 64 + 400, ring=True)


@case("AICA_OFF", "aica")
def _(c):
    c.call("run_list", [], ("blob", BLOBS.add(aica_list(g2.key([(0, CH0_W0)], False)))))


# ---------------------------------------------------------------------------
# TA parameter sizes: one polygon into a 32 x 32 (one tile) target, no render
# ---------------------------------------------------------------------------
PARAM_PEEK = 64
TRI = [(2.0, 2.0), (20.0, 2.0), (2.0, 20.0)]


def tri(n=1, **kv):
    """an n-triangle strip in tile 0"""
    pts = [(2.0, 2.0), (20.0, 2.0), (2.0, 20.0), (20.0, 20.0), (2.0, 28.0), (20.0, 28.0)][:n + 2]
    out = []
    for k, (x, y) in enumerate(pts):
        v = {"x": x, "y": y, "z": 1.0, "u": (k & 1) * 0.5, "v": (k >> 1) * 0.25}
        v.update(kv)
        out.append(v)
    return out


def _ts_case(name, lst, build):
    @case(name, "tasize")
    def _(c):
        p9.setup(c, 32, 32, lists=[lst], fill=False)
        c.fill(VRAM32 + g.TA_ISP_BASE, FILL, PARAM_PEEK)
        c.fill(VRAM32 + g.OL_BASE, FILL, 5 * 16)
        c.read(PVR + 0x138, "ITP_before")
        t = TA()
        build(t, c)
        t.end()
        c.ta_send(t)
        c.read(PVR + 0x138, "TA_ITP_CURRENT")
        c.read(PVR + 0x134, "TA_NEXT_OPB")
        c.call("peek", [f"ol{k}" for k in range(8)], VRAM32 + g.OL_BASE + lst * 64, 8)
        c.call("peek", [f"p{k}" for k in range(PARAM_PEEK)], VRAM32 + g.TA_ISP_BASE, PARAM_PEEK)


def tex64(c):
    return g.tex_at(c, 0, p9.raw16(64, 64, lambda x, y: (x * 977 + y * 131) & 0xFFFF))


_ts_case("TS_UNTEX", L_OP, lambda t, c: t.poly(L_OP, tri(base=0xFFFF0000)))
_ts_case("TS_UNTEX_3TRI", L_OP, lambda t, c: t.poly(L_OP, tri(3, base=0xFFFF0000)))
_ts_case("TS_FLOAT", L_OP, lambda t, c: t.poly(L_OP, tri(base=(1.0, 0.5, 0.25, 0.125)), col="float"))
_ts_case("TS_INT1", L_OP, lambda t, c: t.poly(L_OP, tri(base=0.75), col="int1", face=(1.0, 1.0, 0.5, 0.25)))
_ts_case("TS_TEX", L_OP, lambda t, c: t.poly(L_OP, tri(base=0xFFFFFFFF), tex=1, tsp_w=tsp(us=64, vs=64),
                                             tcw_w=tcw(tex64(c), 1)))
_ts_case("TS_TEX_3TRI", L_OP, lambda t, c: t.poly(L_OP, tri(3, base=0xFFFFFFFF), tex=1, tsp_w=tsp(us=64, vs=64),
                                                  tcw_w=tcw(tex64(c), 1)))
_ts_case("TS_TEX_UV16", L_OP, lambda t, c: t.poly(L_OP, tri(base=0xFFFFFFFF), tex=1, uv16=1,
                                                  tsp_w=tsp(us=64, vs=64), tcw_w=tcw(tex64(c), 1)))
_ts_case("TS_TEX_OFF", L_OP, lambda t, c: t.poly(L_OP, tri(base=0xFFFFFFFF, off=0xFF202020), tex=1, off=1,
                                                 tsp_w=tsp(us=64, vs=64, shade=2), tcw_w=tcw(tex64(c), 1)))
_ts_case("TS_TEX_OFF_UV16", L_OP, lambda t, c: t.poly(L_OP, tri(base=0xFFFFFFFF, off=0xFF202020), tex=1, off=1,
                                                      uv16=1, tsp_w=tsp(us=64, vs=64, shade=2),
                                                      tcw_w=tcw(tex64(c), 1)))
_ts_case("TS_TEX_FLOAT", L_OP, lambda t, c: t.poly(L_OP, tri(base=(1.0, 1.0, 1.0, 1.0)), col="float", tex=1,
                                                   tsp_w=tsp(us=64, vs=64), tcw_w=tcw(tex64(c), 1)))
_ts_case("TS_TR_TEX", L_TR, lambda t, c: t.poly(L_TR, tri(base=0x80FFFFFF), tex=1,
                                                tsp_w=tsp(src=g.SRC_A, dst=g.INV_SRC_A, use_alpha=1, us=64, vs=64),
                                                tcw_w=tcw(tex64(c), 1)))


def _two_vol(tex, off):
    def build(t, c):
        a = tex64(c) if tex else 0
        vs = []
        for v in tri():
            v = dict(v)
            v.update(base0=0xFFFF0000, base1=0xFF0000FF, u0=v["u"], v0=v["v"], u1=v["u"], v1=v["v"],
                     off0=0xFF101010, off1=0xFF202020)
            vs.append(v)
        t.poly2(L_OP, vs, tsp0=tsp(us=64, vs=64), tcw0=tcw(a, 1) if tex else 0, tsp1=tsp(us=64, vs=64),
                tcw1=tcw(a, 1) if tex else 0, tex=tex, off=off)
    return build


_ts_case("TS_2V", L_OP, _two_vol(0, 0))
_ts_case("TS_2V_TEX", L_OP, _two_vol(1, 0))
_ts_case("TS_2V_TEX_OFF", L_OP, _two_vol(1, 1))
_ts_case("TS_SPRITE", L_OP, lambda t, c: t.sprite(L_OP, [((2, 2, 1, 0, 0), (20, 2, 1, 1, 0), (20, 20, 1, 1, 1),
                                                          (2, 20, 1, 0, 1))], base=0xFF00FF00))
_ts_case("TS_SPRITE_TEX", L_OP, lambda t, c: t.sprite(L_OP, [((2, 2, 1, 0, 0), (20, 2, 1, 1, 0), (20, 20, 1, 1, 1),
                                                              (2, 20, 1, 0, 1))], tex=1, tsp_w=tsp(us=64, vs=64),
                                                      tcw_w=tcw(tex64(c), 1)))
_ts_case("TS_MODVOL", L_OM, lambda t, c: t.modvol(L_OM, g.box_volume(2, 2, 20, 20, 0.5, 2.0), 1))


# ---------------------------------------------------------------------------
# Render-done timing: small scenes, each rendered twice
# ---------------------------------------------------------------------------
TR = dict(tsp_w=tsp(src=g.SRC_A, dst=g.INV_SRC_A, use_alpha=1))


def _rd_case(name, w, h, lists, build, pt_ref=None):
    @case(name, "render")
    def _(c):
        p9.setup(c, w, h, lists=lists)
        if pt_ref is not None:
            c.reg(g.PT_ALPHA_REF, pt_ref)
        t = TA()
        build(t, c, w, h)
        c.ta_send(t)
        c.render("R")
        c.render("R2")


def layers(lst, n, base=0x80FFFFFF, **kw):
    def build(t, c, w, h):
        for lo in sorted(set([L_OP, lst])):
            t._open(lo)
            if lo == lst:
                for k in range(n):
                    t.poly(lst, quad(0, 0, w, h, 1.0 + k, base=base), **kw)
            t.end()
    return build


def tex_scene(tw, th, u1, v1, filt=0, lst=L_OP, base=0xFFFFFFFF, extra=None):
    def build(t, c, w, h):
        addr = g.tex_at(c, 0, p9.raw16(tw, th, lambda x, y: (x * 2654435761 + y * 40503) >> 7 & 0xFFFF))
        kw = dict(tsp_w=tsp(filt=filt, us=tw, vs=th, **(extra or {})), tcw_w=tcw(addr, 1), tex=1)
        for lo in sorted(set([L_OP, lst])):
            t._open(lo)
            if lo == lst:
                t.poly(lst, quad(0, 0, w, h, 1.0, base=base, u=(0.0, u1, 0.0, u1), v=(0.0, 0.0, v1, v1)), **kw)
            t.end()
    return build


def small_tris(n, lst=L_OP):
    def build(t, c, w, h):
        for lo in sorted(set([L_OP, lst])):
            t._open(lo)
            if lo == lst:
                for k in range(n):
                    x, y = (k % 8) * (w // 8), (k // 8) * (h // 8)
                    t.poly(lst, [{"x": x + 1, "y": y + 1, "z": 1.0, "base": 0x80FF8040},
                                 {"x": x + w // 8 - 1, "y": y + 1, "z": 1.0, "base": 0x80FF8040},
                                 {"x": x + 1, "y": y + h // 8 - 1, "z": 1.0, "base": 0x80FF8040}],
                           **(TR if lst == L_TR else {}))
            t.end()
    return build


def empty_op(t, c, w, h):
    t._open(L_OP)
    t.end()


_rd_case("RD_EMPTY", 64, 64, [L_OP], empty_op)
_rd_case("RD_OP1", 64, 64, [L_OP], layers(L_OP, 1, base=0xFFFF8040))
_rd_case("RD_TR1", 64, 64, [L_OP, L_TR], layers(L_TR, 1, **TR))
_rd_case("RD_TR2", 64, 64, [L_OP, L_TR], layers(L_TR, 2, **TR))
_rd_case("RD_TR4", 64, 64, [L_OP, L_TR], layers(L_TR, 4, **TR))
_rd_case("RD_TR8", 64, 64, [L_OP, L_TR], layers(L_TR, 8, **TR))
_rd_case("RD_TR1_32", 32, 32, [L_OP, L_TR], layers(L_TR, 1, **TR))
_rd_case("RD_TR1_128", 128, 128, [L_OP, L_TR], layers(L_TR, 1, **TR))
_rd_case("RD_TR4_128", 128, 128, [L_OP, L_TR], layers(L_TR, 4, **TR))
_rd_case("RD_PT1", 64, 64, [L_OP, L_PT], layers(L_PT, 1, base=0xFFFFFFFF), pt_ref=0x80)
_rd_case("RD_TEX_1TO1", 64, 64, [L_OP], tex_scene(64, 64, 1.0, 1.0))
_rd_case("RD_TEX_1TO1_BL", 64, 64, [L_OP], tex_scene(64, 64, 1.0, 1.0, filt=1))
_rd_case("RD_TEX_MIN4", 64, 64, [L_OP], tex_scene(256, 256, 1.0, 1.0))
_rd_case("RD_TEX_MAG8", 64, 64, [L_OP], tex_scene(8, 8, 1.0, 1.0, filt=1))
_rd_case("RD_TEX_TR", 64, 64, [L_OP, L_TR], tex_scene(64, 64, 1.0, 1.0, lst=L_TR, base=0x80FFFFFF,
                                                      extra=dict(src=g.SRC_A, dst=g.INV_SRC_A, use_alpha=1)))
_rd_case("RD_TEX_128", 128, 128, [L_OP], tex_scene(128, 128, 1.0, 1.0))
_rd_case("RD_SMALL64_OP", 64, 64, [L_OP], small_tris(64))
_rd_case("RD_SMALL64_TR", 64, 64, [L_OP, L_TR], small_tris(64, L_TR))


# ---------------------------------------------------------------------------
def build_cases():
    if getattr(build_cases, "done", None):
        return build_cases.done
    boot = g.Case("BOOT", "boot")          # case 0 runs before the video / timer set-up
    for nm in ("PT_ALPHA_REF", "FPU_PARAM_CFG", "TA_ALLOC_CTRL", "HALF_OFFSET"):
        boot.read(PVR + getattr(g, nm), nm)
    for nm, off in (("AICA_2800", 0x2800), ("AICA_2C00", 0x2C00), ("AICA_TIMA", 0x2890), ("AICA_SCIEB", 0x289C),
                    ("AICA_SCIPD", 0x28A0), ("AICA_MCIEB", 0x28B4), ("AICA_MCIPD", 0x28B8)):
        boot.read(0xA0700000 + off, nm)
    out = [boot]
    for name, area, fn in CASES:
        c = g.Case(name, area)
        fn(c)
        p9.check_case(c)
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
    for i, key in enumerate(ARM_BLOBS):
        b = arm_bytes(key)
        assert len(b) < PAR, (key, len(b))
        with open(os.path.join(gen, f"arm10_{i}.bin"), "wb") as f:
            f.write(b)
    with open(os.path.join(gen, "blobs.bin"), "wb") as f:
        f.write(bytes(BLOBS.data) + b"\0" * (-len(BLOBS.data) % 32))
    nres = sum(len(c.res) for c in cases)
    L = ["! generated by probe10_gen.py (do not edit)",
         f"    .equ NCASES,     {len(cases)}",
         f"    .equ NRESWORDS,  {nres}",
         f"    .equ NHASHES,    {len(ALL_HASHES)}",
         f"    .equ NARMBLOBS,  {len(ARM_BLOBS)}",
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
    L += ["    .align 4", "arm_tab:"]
    L += [f"    .long arm_b{i}, arm_b{i}_end" for i in range(len(ARM_BLOBS))]
    for i in range(len(ARM_BLOBS)):
        L += ["    .align 4", f"arm_b{i}:", f'    .incbin "arm10_{i}.bin"', f"arm_b{i}_end:"]
    L += ["    .align 4", "exp_hashes:"]
    for idx in range(len(ALL_HASHES)):
        e = (expect or {}).get(idx, [0] * 16)
        L.append("    .long " + ", ".join(f"0x{w:08X}" for w in e))
    with open(os.path.join(gen, "probe10_data.s"), "w") as f:
        f.write("\n".join(L) + "\n")
    import probe5_gen
    with open(os.path.join(gen, "probe10_aica.s"), "w") as f:
        f.write("! generated by probe10_gen.py: ARM7 held, silent, channels off\n" +
                "\n".join(probe5_gen.emit_list("aica_init_list", probe5_gen.list_init())) + "\n")
    with open(os.path.join(gen, "probe10_blobs.s"), "w") as f:
        f.write("! generated by probe10_gen.py\n    .align 32\nblobs:\n    .incbin \"blobs.bin\"\nblobs_end:\n")
    T = [f"# probe disc 10: {len(cases)} cases, {nres} result words, {len(ARM_BLOBS)} ARM7 programs, "
         f"blobs {len(BLOBS.data)} bytes; every render passed check_case"]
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
