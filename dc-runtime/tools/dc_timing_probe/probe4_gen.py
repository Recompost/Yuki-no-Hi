#!/usr/bin/env python3
"""Data, kernels and the ARM7 program for hardware probe disc 4 (probe4.s).

Original work, MIT licence (part of illbleed-recomp).

Writes into <out>/gen/:

  probe4_kernels.s  the SH-4 timing kernels (one function per kernel: a loop of
                    N iterations, each with U operations), their descriptors and
                    the page table (see KERNELS below)
  probe4_data.s     the AICA command lists for the DSP redo, the DSP result row
                    table, the ARM7 program (.incbin arm7.bin) and the ARM test
                    table
  arm7.bin          the ARM7 program (loaded into sound RAM at 0)
  dsp_script.txt    the DSP command lists for harness/dsp_expect.c (our model)
  kernels.txt       kernel list: page, row, name, N, U, what it measures

The DSP programs are disc 2's (probe2_gen.py), loaded the way the disc 2
results said they must be (tools/dc_timing_probe/README.md, "Probe disc 2"):
MADRS[0] points at a scratch word, each MPRO step is written word 3, 1, 0, 2
(MWT/MRD and the other field changes land last), the results are read while
the program still runs, and the program is stopped by clearing word 2 of
every step first.  The MEMS registers are read directly as well.
"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import probe2_gen as g2  # noqa: E402

# ============================================================================
# 1. AICA DSP redo
# ============================================================================
SCRATCH_W = 0x8080             # word offset from RBP: inside the unscanned gap


class Prog4(g2.Prog):
    """disc 2's program builder with MADRS[0] = scratch and the safe word order"""

    def __init__(self, name):
        super().__init__(name)
        self.madrs = [SCRATCH_W]

    def regs(self):
        out = [(0x3000 + 4 * i, (c << 3) & 0xFFFF) for i, c in enumerate(self.coef)]
        out += [(0x3200 + 4 * i, v) for i, v in enumerate(self.madrs)]
        for s in range(128):
            w = self.w[s]
            for k in (3, 1, 0, 2):
                out.append((0x3400 + 16 * s + 4 * k, (w >> (48 - 16 * k)) & 0xFFFF))
        return out


_orig_prog = g2.Prog
g2.Prog = Prog4
P1 = g2.prog_main()
P2 = g2.prog_quirks()
g2.Prog = _orig_prog
assert P1.madrs[0] == SCRATCH_W and P2.madrs[0] == SCRATCH_W

# read kinds: 0 sound RAM word (16 bits), 1 AICA register (16 bits),
# 2 MIXS (20 bits from two registers), 3 MEMS (24 bits from two registers)
RD = {0: 6, 1: 7, 2: 8, 3: 9}          # run_list op codes
P1_MEMS = [(3, "MEMS3 FLT R"), (8, "MEMS8 ADRS"), (9, "MEMS9 ITP"), (10, "MEMS10 ITP1"),
           (11, "MEMS11 SAME"), (12, "MEMS12 DLY")]
P2_MEMS = [(13, "MEMS13 EVEN"), (14, "MEMS14 +1"), (15, "MEMS15 +2"), (16, "MEMS16 +3"),
           (17, "MEMS17 +4")]


def stop4():
    """word 2 of every step first (no memory access or write can happen after
    that), then the rest"""
    out = [("w", 0x3400 + 16 * s + 8, 0) for s in range(128)]
    out += [("w", 0x3400 + 16 * s + 4 * k, 0) for s in range(128) for k in (0, 1, 3)]
    return out


def dsp_rows():
    """(kind, address, name) in the order the lists read them"""
    rows = [(0, g2.RBP + 2 * w, nm) for w, nm in P1.results]
    rows.append((1, 0x4580, "EFREG0"))
    rows += [(2, 0x4500 + 8 * i, f"MIXS{i} REG") for i in (2, 3)]
    rows += [(3, 0x4400 + 8 * m, nm) for m, nm in P1_MEMS]
    rows += [(0, g2.RBP + 2 * w, nm) for w, nm in P2.results]
    rows += [(3, 0x4400 + 8 * m, nm) for m, nm in P2_MEMS]
    return rows


def list_init4():
    """probe2_gen.list_init (ARM7 held, silent, channels off) with the DSP
    stopped the safe way"""
    out = [e for e in g2.list_init() if not (e[0] == "w" and 0x3400 <= e[1] < 0x3C00)]
    i = next(j for j, e in enumerate(out) if e[0] == "w" and e[1] == 0x2804)
    return out[:i] + stop4() + out[i:]


def list_dsp():
    rows = dsp_rows()
    n1 = len(P1.results) + 3 + len(P1_MEMS)
    out = []
    out += [("m", g2.CONST_A + 4 * i, 0x40004000) for i in range(32)]
    out += [("m", g2.CONST_B + 4 * i, 0x7FFF7FFF) for i in range(32)]
    out += [("k", g2.RBP + 0x4000, (0x20000 - 0x4000) // 4)]
    words = {g2.DATA_W + i: v for i, v in enumerate(g2.DATA)}
    words.update({g2.RAMP_W + i: v for i, v in enumerate(g2.RAMP)})
    for w in sorted(set(k & ~1 for k in words)):
        out.append(("m", g2.RBP + 2 * w, (words.get(w + 1, g2.MARK) << 16) | words.get(w, g2.MARK)))
    out += g2.zero_temp()
    setups = [(0, g2.CONST_A, 15, 2, 0), (1, g2.CONST_B, 15, 3, 0), (2, g2.CONST_B, 15, 3, 0),
              (3, g2.CONST_A, 13, 4, 0), (4, g2.CONST_A, 15, 5, 16)]
    chw = []
    for ch, sa, imxl, isel, tl in setups:
        regs, w0 = g2.chan_regs(ch, sa, 0, 64, imxl=imxl, isel=isel, tl=tl)
        out += [("w", r, v) for r, v in regs]
        chw.append((ch, w0))
    out += g2.key(chw, True)
    out += [("w", r, v) for r, v in P1.regs()]
    out += [("t", 100, 0)]
    out += [("k", a, n) for a, n in g2.SCAN]
    out += [("t", 50, 0)]
    out += [("s", a, n) for a, n in g2.SCAN]
    out += [("r", k, a) for k, a, _ in rows[:n1]]          # P1 still running
    out += stop4()
    out += [("t", 5, 0)]
    out += g2.zero_temp()
    out += [("w", r, v) for r, v in P2.regs()]
    out += [("t", 100, 0)]
    out += [("r", k, a) for k, a, _ in rows[n1:]]          # P2 still running
    out += stop4()
    out += g2.key(chw, False)
    return out


def emit_cmds(name, cmds):
    codes = {"w": 0, "m": 1, "z": 2, "k": 3, "t": 4, "s": 5}
    L = ["    .align 4", f"{name}:"]
    for op, a, v in cmds:
        if op == "r":
            L.append(f"    .long 0x{(RD[a] << 24) | v:08X}, 0")
        else:
            L.append(f"    .long 0x{(codes[op] << 24) | a:08X}, 0x{v & 0xFFFFFFFF:08X}")
    L.append("    .long 0x7F000000, 0")
    return L


def script_cmds(cmds):
    out = []
    for op, a, v in cmds:
        out.append(f"r {a:x} {v:x}" if op == "r" else f"{op} {a:x} {v & 0xFFFFFFFF:x}")
    return out


# ============================================================================
# 2. ARM7 program (ARMv3 / ARM7DI subset), loaded at sound RAM 0
# ============================================================================
COND = {"al": 0xE, "eq": 0x0, "ne": 0x1}
DP = {"and": 0, "eor": 1, "sub": 2, "rsb": 3, "add": 4, "adc": 5, "sbc": 6, "rsc": 7, "tst": 8,
      "teq": 9, "cmp": 10, "cmn": 11, "orr": 12, "mov": 13, "bic": 14, "mvn": 15}


def arm_imm(v):
    v &= 0xFFFFFFFF
    for rot in range(16):
        x = ((v << (2 * rot)) | (v >> (32 - 2 * rot))) & 0xFFFFFFFF if rot else v
        if x < 256:
            return (rot << 8) | x
    return None


class ArmAsm:
    """two-pass: instructions are lambdas of (address, labels)"""

    def __init__(self):
        self.items = []          # (addr, fn)
        self.labels = {}
        self.pc = 0
        self.pool = []           # (label, value)

    def label(self, n):
        assert n not in self.labels, n
        self.labels[n] = self.pc

    def org(self, a):
        assert a >= self.pc
        while self.pc < a:
            self.word(0)

    def emit(self, fn):
        self.items.append((self.pc, fn))
        self.pc += 4

    def word(self, w):
        self.emit(lambda a, L, w=w: w)

    def dp(self, op, rd, rn, imm=None, rm=None, lsl=0, s=False, cond="al"):
        o = DP[op]
        if op in ("tst", "teq", "cmp", "cmn"):
            s, rd = True, 0
        if op in ("mov", "mvn"):
            rn = 0
        base = (COND[cond] << 28) | (o << 21) | (int(s) << 20) | (rn << 16) | (rd << 12)
        if imm is not None:
            e = arm_imm(imm)
            assert e is not None, f"immediate {imm:#x} not encodable"
            self.word(base | (1 << 25) | e)
        else:
            self.word(base | (lsl << 7) | rm)

    def mov(self, rd, imm=None, rm=None):
        self.dp("mov", rd, 0, imm=imm, rm=rm)

    def ldr(self, rd, rn, off=0):
        assert 0 <= off < 4096
        self.word(0xE5900000 | (rn << 16) | (rd << 12) | off)

    def str_(self, rd, rn, off=0):
        assert 0 <= off < 4096
        self.word(0xE5800000 | (rn << 16) | (rd << 12) | off)

    def ldm(self, rn, regs):
        self.word(0xE8900000 | (rn << 16) | sum(1 << r for r in regs))

    def stm(self, rn, regs):
        self.word(0xE8800000 | (rn << 16) | sum(1 << r for r in regs))

    def mul(self, rd, rm, rs):
        self.word(0xE0000090 | (rd << 16) | (rs << 8) | rm)

    def mrs(self, rd):
        self.word(0xE10F0000 | (rd << 12))

    def msr(self, rm):
        self.word(0xE129F000 | rm)       # MSR CPSR_all (fields c + f), Rm

    def b(self, target, cond="al", link=False):
        def f(a, L, target=target, cond=cond, link=link):
            off = (L[target] - (a + 8)) >> 2
            return (COND[cond] << 28) | (0x0B000000 if link else 0x0A000000) | (off & 0xFFFFFF)
        self.emit(f)

    def ldr_const(self, rd, value):
        name = f"_k{len(self.pool)}"
        self.pool.append((name, value))

        def f(a, L, rd=rd, name=name):
            off = L[name] - (a + 8)
            assert 0 <= off < 4096
            return 0xE59F0000 | (rd << 12) | off
        self.emit(f)

    def assemble(self):
        for name, v in self.pool:
            self.label(name)
            self.word(v & 0xFFFFFFFF)
        out = bytearray()
        for a, fn in self.items:
            out += struct.pack("<I", fn(a, self.labels) & 0xFFFFFFFF)
        return bytes(out)


# sound RAM layout (byte offsets)
ARM_PAR = 0x100                # parameter / result block (see probe4.s ARM_ offsets)
ARM_DATA = 0x8000              # data for the load/store kernels
ARM_CODE = 0x200
DONE_MAGIC = 0x600D
ARM_CH63_FLV0 = 0x00800000 + 63 * 0x80 + 0x2C

# (name, body builder, instructions per iteration, N, our model's cycles per iteration)
ARM_KERNELS = []


def arm_program():
    A = ArmAsm()
    A.b("reset")                                      # 0x00 reset
    for _ in range(6):
        A.b("hang")                                   # 0x04 .. 0x18
    A.label("fiq")                                    # 0x1C FIQ (FIQ bank: r8-r14)
    A.dp("add", 8, 8, imm=1)                          # count
    A.str_(10, 9, 0xA4)                               # SCIRE = mask
    A.str_(11, 9, 0x90)                               # timer A reload
    A.str_(13, 9, 0x504)                              # 0x2D04 = 1: FIQ acknowledge
    A.word(0xE25EF004)                                # subs pc, lr, #4
    A.label("hang")
    A.mov(1, imm=ARM_PAR)
    A.ldr_const(0, 0xDEAD)
    A.str_(0, 1, 0x20)
    A.label("hang_l")
    A.b("hang_l")
    A.org(ARM_CODE)
    A.label("reset")
    A.mov(1, imm=ARM_PAR)
    A.mrs(0)
    A.str_(0, 1, 0x30)                                # CPSR at entry
    A.str_(13, 1, 0x34)
    A.str_(14, 1, 0x38)
    A.ldr(0, 1, 0x3C)
    A.dp("add", 0, 0, imm=1)
    A.str_(0, 1, 0x3C)                                # boots
    # FIQ bank: r8 count, r9 AICA registers, r10 SCIRE mask, r11 timer A, r13 = 1
    A.mov(0, imm=0xD1)
    A.msr(0)
    A.mov(8, imm=0)
    A.ldr_const(9, 0x00802800)
    A.ldr(10, 1, 0x08)
    A.ldr(11, 1, 0x0C)
    A.mov(13, imm=1)
    A.mov(0, imm=0xD3)
    A.msr(0)
    A.ldr(12, 1, 0x04)                                # N
    A.ldr_const(9, 0x00802800)
    A.mov(10, imm=ARM_DATA)
    A.ldr_const(11, ARM_CH63_FLV0)
    A.ldr(0, 1, 0x08)                                 # FIQ source mask
    A.dp("cmp", 0, 0, imm=0)
    A.b("nofiq", cond="eq")
    A.ldr_const(2, 0x7FF)
    A.str_(2, 9, 0xA4)                                # SCIRE: clear all pending
    A.mov(2, imm=0xFF)
    A.str_(2, 9, 0xA8)                                # SCILV0 = 0xFF: level 1 for all
    A.mov(2, imm=0)
    A.str_(2, 9, 0xAC)
    A.str_(2, 9, 0xB0)
    A.ldr(2, 1, 0x0C)
    A.str_(2, 9, 0x90)                                # timer A
    A.mov(2, imm=1)
    A.str_(2, 9, 0x504)                               # acknowledge anything latched
    A.str_(0, 9, 0x9C)                                # SCIEB = mask
    A.mov(2, imm=0x93)                                # SVC, I = 1, F = 0
    A.msr(2)
    A.label("nofiq")
    A.ldr(3, 1, 0x00)                                 # kernel
    A.ldr(4, 9, 0x14)                                 # CA of MSLC at the start
    A.str_(4, 1, 0x24)
    disp = A.pc
    A.word(0xE08FF103)                                # add pc, pc, r3, lsl #2
    A.word(0xE1A00000)                                # nop (mov r0, r0)
    assert A.pc == disp + 8
    names = []

    def kern(name, ins, n, model, body):
        names.append((name, ins, n, model, body))

    def k_loop(A, L):
        A.label(L)
    kern("LOOP", 2, 192000, 4, k_loop)

    def k_alu(A, L):
        A.label(L)
        for _ in range(16):
            A.dp("add", 0, 0, imm=1)
    kern("ALU16", 18, 38400, 20, k_alu)

    def k_ldr(A, L):
        A.label(L)
        for _ in range(8):
            A.ldr(0, 10, 0)
    kern("LDR8", 10, 27400, 28, k_ldr)

    def k_str(A, L):
        A.label(L)
        for _ in range(8):
            A.str_(0, 10, 0)
    kern("STR8", 10, 38400, 20, k_str)

    def k_ldm(A, L):
        A.label(L)
        A.ldm(10, range(8))
        A.ldm(10, range(8))
    kern("LDM2X8", 4, 32000, 24, k_ldm)

    def k_stm(A, L):
        A.label(L)
        A.stm(10, range(8))
        A.stm(10, range(8))
    kern("STM2X8", 4, 32000, 24, k_stm)

    def k_mul(A, L):
        A.mov(2, imm=3)
        A.label(L)
        for _ in range(8):
            A.mul(0, 3, 2)
    kern("MUL8", 10, 27400, 28, k_mul)

    def k_regrd(A, L):
        A.label(L)
        for _ in range(8):
            A.ldr(0, 9, 0)
    kern("REGRD8", 10, 8000, 28, k_regrd)

    def k_regwr(A, L):
        A.label(L)
        for _ in range(8):
            A.str_(0, 11, 0)
    kern("REGWR8", 10, 8000, 20, k_regwr)

    def k_call(A, L):
        A.label(L)
        for _ in range(4):
            A.b(L + "f", link=True)
    kern("CALL4", 10, 27400, 28, k_call)

    for i, (name, *_r) in enumerate(names):
        A.b(f"ak{i}")
    for i, (name, ins, n, model, body) in enumerate(names):
        A.label(f"ak{i}")
        body(A, f"ak{i}_L")
        A.dp("sub", 12, 12, imm=1, s=True)
        A.b(f"ak{i}_L", cond="ne")
        A.b("kdone")
        if name == "CALL4":
            A.label(f"ak{i}_Lf")
            A.mov(15, rm=14)                          # mov pc, lr
    A.label("kdone")
    A.ldr(5, 9, 0x14)                                 # CA at the end
    A.mov(0, imm=0xD3)
    A.msr(0)                                          # I = F = 1
    A.mov(0, imm=0)
    A.str_(0, 9, 0x9C)                                # SCIEB = 0
    A.mov(0, imm=0xD1)
    A.msr(0)
    A.mov(6, rm=8)                                    # FIQ count
    A.mov(0, imm=0xD3)
    A.msr(0)
    A.mov(1, imm=ARM_PAR)
    A.str_(5, 1, 0x28)
    A.str_(6, 1, 0x2C)
    A.ldr_const(0, DONE_MAGIC)
    A.str_(0, 1, 0x20)
    A.label("spin")
    A.b("spin")
    blob = A.assemble()
    assert len(blob) < ARM_DATA
    ARM_KERNELS[:] = [(nm, ins, n, model) for nm, ins, n, model, _ in names]
    return blob


# ARM tests run by the SH-4: (row name, ARM kernel, SH-4 mode, FIQ mask, timer A, page)
#   mode 0: SH-4 idle (TMU only, the done flag polled every 10 ms)
#   mode 1: SH-4 reads sound RAM continuously   2: writes it (FIFO-waited)
#   3: reads an AICA register continuously     4: idle, 63 more channels playing
ARM_TESTS = []


def arm_tests():
    T = []
    for i, (nm, ins, n, model) in enumerate(ARM_KERNELS):
        T.append((nm, i, 0, 0, 0, 0))
    alu = [k[0] for k in ARM_KERNELS].index("ALU16")
    T.append(("SH4 RD", alu, 1, 0, 0, 1))
    T.append(("SH4 WR", alu, 2, 0, 0, 1))
    T.append(("SH4 REG", alu, 3, 0, 0, 1))
    T.append(("64 CH", alu, 4, 0, 0, 1))
    T.append(("FIQ TA", alu, 0, 0x40, 0x02F0, 1))     # timer A, /4 prescale, 16 counts: 64 samples
    T.append(("FIQ SMP", alu, 0, 0x400, 0x02F0, 1))   # sample interrupt (bit 10)
    ARM_TESTS[:] = T
    return T


# ============================================================================
# 3. SH-4 timing kernels
# ============================================================================
# Each kernel: function k<i>(r4 = N): setup, then N iterations of the body
# (body lines repeated `reps` times; "{L}" in a body line becomes a label
# unique to the repetition), dt r4 / bf.  U = operations per iteration (the
# per-op column is cycles per iteration / U).  Kernels may use r0-r14; FPSCR
# is restored by measure().
PAGES = ["MEM RD", "MEM WR", "CACHE", "CPU", "FPU", "FPU2", "G2 NOWAIT"]
KERNELS = []

FPSCR_STD = 0x00040000
SZ = 0x00100000
PR = 0x00080000
CBUF = 0x8C200000            # cache-resident buffer (P1)
CBUF0 = 0x0C210000           # copy-back (P0) cache-resident buffer
BIG = 0x8C400000             # 4 MB streaming buffer (P1)
BIG0 = 0x0C400000            # the same through P0 (copy-back)
BIGP2 = 0xAC400000           # the same uncached
VR32 = 0xA5400000
VR64 = 0xA4400000
OCRAM = 0x7C001000
ARAM_SCR = 0xA0980000        # sound RAM 0x180000: scratch for SH-4 accesses


def K(page, name, n, u, body, reps=1, setup=(), teardown=(), ccr=0x0909, desc=""):
    assert len(name) <= 7, name
    KERNELS.append(dict(page=PAGES.index(page), name=name, n=n, u=u, body=list(body), reps=reps,
                        setup=list(setup), teardown=list(teardown), ccr=ccr, desc=desc))


def fp(mode):
    return ["li r0, 0x%08X" % mode, "lds r0, fpscr"]


def rot(fmt, regs, count):
    return [fmt.format(r=regs[i % len(regs)]) for i in range(count)]


def define_kernels():
    KERNELS.clear()
    # ---- MEM RD: cycles per access ----
    K("MEM RD", "MEASOVH", 1, 1, [], desc="measure() overhead: one empty loop pass (cycles total)")
    K("MEM RD", "EMPTYLP", 16384, 1, [], desc="the loop alone (dt + bf): cycles per iteration in every row")
    K("MEM RD", "LDHIT", 65536, 8, [f"mov.l @({4 * i},r1), r{[0, 2, 3, 5, 6, 7, 8, 9][i]}" for i in range(8)],
      setup=[f"li r1, {CBUF}"], desc="8 loads from one cached line (O-cache hit)")
    K("MEM RD", "LDMISS", 16384, 8, ["mov.l @r1, r0", "add #32, r1"], reps=8, setup=[f"li r1, {BIG}"],
      desc="loads at a 32-byte stride over 4 MB: one O-cache line fill per load (clean victim)")
    K("MEM RD", "LDSEQ", 16384, 8, ["mov.l @r1+, r0"], reps=8, setup=[f"li r1, {BIG}"],
      desc="sequential loads over 512 KB: one line fill per 8 loads")
    K("MEM RD", "PREFLD", 16384, 8, ["pref @r3", "add #32, r3"] + ["mov.l @r1+, r0"] * 8,
      setup=[f"li r1, {BIG}", f"li r3, {BIG + 256}"],
      desc="as LDSEQ with pref 8 lines ahead (one pref per line)")
    K("MEM RD", "LDP2", 8192, 8, ["mov.l @r1+, r0"], reps=8, setup=[f"li r1, {BIGP2}"],
      desc="uncached (P2) sequential loads from main RAM")
    K("MEM RD", "VR32LD", 4096, 8, ["mov.l @r1+, r0"], reps=8, setup=[f"li r1, {VR32}"],
      desc="VRAM 32-bit area loads")
    K("MEM RD", "VR64LD", 4096, 8, ["mov.l @r1+, r0"], reps=8, setup=[f"li r1, {VR64}"],
      desc="VRAM 64-bit area loads")
    K("MEM RD", "VR64LDD", 4096, 8, ["fmov.s @r1+, fr0"], reps=8,
      setup=[f"li r1, {VR64}"] + fp(FPSCR_STD | SZ), desc="VRAM 64-bit area, 64-bit FMOV loads (SZ = 1)")
    K("MEM RD", "PVRRD", 2048, 8, ["mov.l @r8, r0"], reps=8, setup=["li r8, 0xA05F810C"],
      desc="PVR register read (SPG_STATUS 0xA05F810C)")
    K("MEM RD", "SBRD", 2048, 8, ["mov.l @r8, r0"], reps=8, setup=["li r8, 0xA05F6900"],
      desc="system bus register read (ISTNRM 0xA05F6900)")
    K("MEM RD", "G2FIFO", 2048, 8, ["mov.l @r8, r0"], reps=8, setup=["li r8, 0xA05F688C"],
      desc="G2 FIFO status read (0xA05F688C)")
    K("MEM RD", "AICARD", 256, 8, ["mov.l @r8, r0"], reps=8, setup=["li r8, 0xA0702800"],
      desc="AICA register read over G2 (0x00702800)")
    K("MEM RD", "ARAMRD", 256, 8, ["mov.l @r1+, r0"], reps=8, setup=[f"li r1, {ARAM_SCR}"],
      desc="sound RAM 32-bit reads over G2")
    K("MEM RD", "ARAMRDW", 256, 8, ["mov.w @r1+, r0"], reps=8, setup=[f"li r1, {ARAM_SCR}"],
      desc="sound RAM 16-bit reads over G2")
    K("MEM RD", "TMURD", 4096, 8, ["mov.l @r8, r0"], reps=8, setup=["li r8, 0xFFD8000C"],
      desc="TMU TCNT0 read (on-chip peripheral)")
    K("MEM RD", "PMCRD", 4096, 8, ["mov.l @r8, r0"], reps=8, setup=["li r8, 0xFF100008"],
      desc="performance counter read (PMCTR1L)")
    K("MEM RD", "OCRAMLD", 65536, 8, [f"mov.l @({4 * i},r1), r0" for i in range(8)],
      setup=[f"li r1, {OCRAM}"], ccr=0x0929, desc="operand cache as RAM (CCR.ORA = 1), loads")
    # ---- MEM WR ----
    K("MEM WR", "STHITWT", 65536, 8, [f"mov.l r0, @({4 * i},r1)" for i in range(8)],
      setup=[f"li r1, {CBUF}"], desc="8 stores to one cached line, P1 (write-through)")
    K("MEM WR", "STHITCB", 65536, 8, [f"mov.l r0, @({4 * i},r1)" for i in range(8)],
      setup=[f"li r1, {CBUF0}"], desc="8 stores to one cached line, P0 (copy-back)")
    K("MEM WR", "STSEQWT", 16384, 8, [f"mov.l r0, @({4 * i},r1)" for i in range(8)] + ["add #32, r1"],
      setup=[f"li r1, {BIG}"], desc="write-through stores streaming over 512 KB (no allocate)")
    K("MEM WR", "CBMISS", 16384, 8, ["mov.l r0, @r1", "add #32, r1"], reps=8, setup=[f"li r1, {BIG0}"],
      desc="copy-back store misses at a 32-byte stride over 4 MB: allocate + dirty victim write-back")
    K("MEM WR", "STP2", 8192, 8, [f"mov.l r0, @({4 * i},r1)" for i in range(8)] + ["add #32, r1"],
      setup=[f"li r1, {BIGP2}"], desc="uncached (P2) stores to main RAM, 8 in a row")
    K("MEM WR", "STP2ALU", 16384, 1, ["mov.l r0, @r1", "add #4, r1", "add #1, r2", "add #1, r3",
                                      "add #1, r5", "add #1, r6", "add #1, r7", "add #1, r8"],
      setup=[f"li r1, {BIGP2}"], desc="one uncached store + 7 ALU ops: is the store absorbed (write buffer)?")
    K("MEM WR", "ALU8REF", 16384, 1, ["add #4, r1", "add #1, r2", "add #1, r3", "add #1, r5",
                                      "add #1, r6", "add #1, r7", "add #1, r8", "add #1, r9"],
      desc="the same 8 ALU ops without the store (reference for STP2ALU)")
    K("MEM WR", "VR32ST", 4096, 8, [f"mov.l r0, @({4 * i},r1)" for i in range(8)] + ["add #32, r1"],
      setup=[f"li r1, {VR32}"], desc="VRAM 32-bit area stores")
    K("MEM WR", "VR64ST", 4096, 8, [f"mov.l r0, @({4 * i},r1)" for i in range(8)] + ["add #32, r1"],
      setup=[f"li r1, {VR64}"], desc="VRAM 64-bit area stores")
    K("MEM WR", "VR64STD", 4096, 8, ["fmov.s fr0, @r1", "add #8, r1"], reps=8,
      setup=[f"li r1, {VR64}"] + fp(FPSCR_STD | SZ), desc="VRAM 64-bit area, 64-bit FMOV stores")
    sq = [f"mov.l r0, @({4 * i},r1)" for i in range(8)] + ["pref @r1", "add #32, r1"]

    def sq_setup(phys):
        return ["li r1, 0xFF000038", f"mov #{((phys >> 26) & 7) << 2}, r0", "mov.l r0, @r1",
                "mov.l r0, @(4,r1)", f"li r1, {0xE0000000 | (phys & 0x03FFFFE0)}", "mov #0, r0"]
    K("MEM WR", "SQVR32", 4096, 1, sq, setup=sq_setup(0x05400000), desc="store queue burst (32 B) to VRAM 32-bit")
    K("MEM WR", "SQVR64", 4096, 1, sq, setup=sq_setup(0x04400000), desc="store queue burst (32 B) to VRAM 64-bit")
    K("MEM WR", "SQRAM", 4096, 1, sq, setup=sq_setup(0x0C400000), desc="store queue burst (32 B) to main RAM")
    K("MEM WR", "PVRWR", 2048, 8, ["mov.l r0, @r8"], reps=8, setup=["li r8, 0xA05F8040", "mov.l @r8, r0"],
      desc="PVR register write (VO_BORDER, its own value)")
    K("MEM WR", "SBWR", 2048, 8, ["mov.l r0, @r8"], reps=8, setup=["li r8, 0xA05F6900", "mov #0, r0"],
      desc="system bus register write (ISTNRM, 0: clears nothing)")
    fifo = ["{L}: mov.l @r9, r0", "tst #0x11, r0", "bf {L}"]
    K("MEM WR", "AICAWRW", 256, 8, fifo + ["mov.l r5, @r8"], reps=8,
      setup=["li r8, 0xA0701FAC", "li r9, 0xA05F688C", "mov #0, r5"],
      desc="AICA register write (ch 63 FLV0), each after a G2 FIFO wait")
    K("MEM WR", "ARAMWRW", 256, 8, fifo + ["mov.l r5, @r8", "add #4, r8"], reps=8,
      setup=[f"li r8, {ARAM_SCR}", "li r9, 0xA05F688C", "mov #0, r5"],
      desc="sound RAM 32-bit write, each after a G2 FIFO wait")
    K("MEM WR", "OCRAMST", 65536, 8, [f"mov.l r0, @({4 * i},r1)" for i in range(8)],
      setup=[f"li r1, {OCRAM}"], ccr=0x0929, desc="operand cache as RAM, stores")
    # ---- CACHE / code ----
    K("CACHE", "IC2K", 256, 64, ["add #1, r0"], reps=1024,
      desc="2 KB of straight-line code (fits the 8 KB I-cache): cycles per 32-byte line (16 instr)")
    K("CACHE", "IC16K", 32, 512, ["add #1, r0"], reps=8192,
      desc="16 KB of straight-line code (twice the I-cache): cycles per line incl. the fill")
    K("CACHE", "MCPYPL", 16384, 1, ["mov.l @r1+, r0", "mov.l @r1+, r2", "mov.l @r1+, r3", "mov.l @r1+, r5",
                                    "mov.l @r1+, r6", "mov.l @r1+, r7", "mov.l @r1+, r8", "mov.l @r1+, r9",
                                    "mov.l r0, @r10", "mov.l r2, @(4,r10)", "mov.l r3, @(8,r10)",
                                    "mov.l r5, @(12,r10)", "mov.l r6, @(16,r10)", "mov.l r7, @(20,r10)",
                                    "mov.l r8, @(24,r10)", "mov.l r9, @(28,r10)", "add #32, r10"],
      setup=[f"li r1, {BIG}", f"li r10, {BIG0 + 0x200000}"],
      desc="memcpy 32 B per iteration, 512 KB P1 -> P0 copy-back (plain)")
    K("CACHE", "MCPYMCA", 16384, 1, ["pref @r11", "add #32, r11", "mov.l @r1+, r0", "mov.l @r1+, r2",
                                     "mov.l @r1+, r3", "mov.l @r1+, r5", "mov.l @r1+, r6", "mov.l @r1+, r7",
                                     "mov.l @r1+, r8", "mov.l @r1+, r9", "movca.l r0, @r10",
                                     "mov.l r2, @(4,r10)", "mov.l r3, @(8,r10)", "mov.l r5, @(12,r10)",
                                     "mov.l r6, @(16,r10)", "mov.l r7, @(20,r10)", "mov.l r8, @(24,r10)",
                                     "mov.l r9, @(28,r10)", "add #32, r10"],
      setup=[f"li r1, {BIG}", f"li r11, {BIG + 256}", f"li r10, {BIG0 + 0x200000}"],
      desc="the same with pref ahead and movca.l (no destination fetch)")
    K("CACHE", "OCBWB", 8192, 1, ["mov.l r0, @r1", "ocbwb @r1", "add #32, r1"], setup=[f"li r1, {BIG0}"],
      desc="store to a copy-back line, then ocbwb it (write-back cost)")
    K("CACHE", "OCBI", 8192, 1, ["mov.l r0, @r1", "ocbi @r1", "add #32, r1"], setup=[f"li r1, {BIG0}"],
      desc="store to a copy-back line, then ocbi it (invalidate, no write-back)")
    K("CACHE", "TASB", 4096, 8, ["tas.b @r1"], reps=8, setup=[f"li r1, {CBUF}"],
      desc="tas.b on a cached P1 byte (read-modify-write, purges the line)")
    K("CACHE", "LDUSEP2", 4096, 8, ["mov.l @r1, r2", "add r2, r3"], reps=8, setup=[f"li r1, {BIGP2}"],
      desc="uncached load followed by its use (load latency to main RAM)")
    # ---- CPU (integer) ----
    K("CPU", "NOP32", 16384, 32, ["nop"], reps=32, desc="nop: two per cycle if they pair")
    K("CPU", "ADDIND", 16384, 32, ["add r5, r0", "add r5, r1", "add r5, r2", "add r5, r3"], reps=8,
      setup=["mov #1, r5"], desc="independent adds (EX group: no pairing with each other)")
    K("CPU", "ADDDEP", 16384, 32, ["add r5, r0"], reps=32, setup=["mov #1, r5"], desc="dependent add chain")
    K("CPU", "ADDMOV", 16384, 32, ["add r5, r0", "mov r6, r7"], reps=16, setup=["mov #1, r5"],
      desc="add (EX) + mov (MT) pairs")
    K("CPU", "ADDLD", 16384, 32, ["add r5, r0", "mov.l @r1, r2"], reps=16, setup=["mov #1, r5", f"li r1, {CBUF}"],
      desc="add (EX) + cached load (LS) pairs")
    K("CPU", "LDUSE", 16384, 32, ["mov.l @r1, r2", "add r2, r3"], reps=16, setup=[f"li r1, {CBUF}"],
      desc="cached load, then its use in the next instruction (load-use stall)")
    K("CPU", "LDUSE1", 16384, 48, ["mov.l @r1, r2", "add r5, r6", "add r2, r3"], reps=16,
      setup=[f"li r1, {CBUF}", "mov #1, r5"], desc="load, one independent op, then the use")
    K("CPU", "SHAD", 16384, 32, ["shad r5, r0"], reps=32, setup=["mov #0, r5"], desc="dynamic shifts")
    K("CPU", "MULL", 16384, 16, ["mul.l r5, r6"], reps=16, setup=["mov #3, r5", "mov #5, r6"],
      desc="mul.l back to back (throughput)")
    K("CPU", "MULLDEP", 16384, 8, ["mul.l r5, r6", "sts macl, r6"], reps=8, setup=["mov #1, r5", "mov #5, r6"],
      desc="mul.l, sts macl, feed back (latency of a multiply chain), per pair")
    K("CPU", "DMULS", 16384, 16, ["dmuls.l r5, r6"], reps=16, setup=["mov #3, r5", "mov #5, r6"],
      desc="dmuls.l back to back")
    K("CPU", "MACW", 16384, 8, ["mov r8, r1", "mov r9, r2"] + ["mac.w @r1+, @r2+"] * 8,
      setup=[f"li r8, {CBUF}", f"li r9, {CBUF + 0x100}", "clrmac"], desc="8 mac.w from cache (+2 movs)")
    K("CPU", "TSTBT", 16384, 16, ["cmp/eq r5, r6", "bt {L}", "{L}: nop"], reps=16,
      setup=["mov #1, r5", "mov #2, r6"], desc="cmp/eq then a not-taken bt (+ nop), per group")
    K("CPU", "BTTAKEN", 16384, 16, ["cmp/eq r5, r5", "bt {L}", "nop", "{L}: nop"], reps=16,
      desc="cmp/eq then a taken bt over one nop (+ nop), per group")
    K("CPU", "BFSDS", 16384, 16, ["clrt", "bf/s {L}", "add #1, r0", "nop", "{L}: nop"], reps=16,
      desc="clrt, taken bf/s with an add in the delay slot (+ nop), per group")
    K("CPU", "BRA", 16384, 16, ["bra {L}", "nop", "{L}: nop"], reps=16, desc="bra + nop delay slot (+ nop)")
    K("CPU", "BSRRTS", 16384, 8, ["bsr {F}", "nop"], reps=8, setup=["sts.l pr, @-r15"],
      teardown=["lds.l @r15+, pr"], desc="bsr to rts; nop, per call")
    K("CPU", "JSRRTS", 16384, 8, ["jsr @r8", "nop"], reps=8, setup=["sts.l pr, @-r15", "li r8, {F}"],
      teardown=["lds.l @r15+, pr"], desc="jsr to rts; nop")
    K("CPU", "BRAF", 16384, 16, ["braf r9", "nop", "nop"], reps=16, setup=["mov #2, r9"],
      desc="braf over one nop (+ delay slot nop)")
    K("CPU", "SRSWAP", 16384, 8, ["stc sr, r0", "ldc r0, sr"], reps=8, desc="stc sr / ldc sr pair")
    # ---- FPU single ----
    fone = ["fldi1 fr%d" % i for i in range(16)]
    K("FPU", "FADDDEP", 16384, 32, ["fadd fr1, fr0"], reps=32, setup=fone, desc="dependent fadd chain")
    K("FPU", "FADDIND", 16384, 32, rot("fadd fr1, {r}", ["fr0", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8"], 8),
      reps=4, setup=fone, desc="fadd into 8 accumulators")
    K("FPU", "FMULDEP", 16384, 32, ["fmul fr1, fr0"], reps=32, setup=fone, desc="dependent fmul chain")
    K("FPU", "FMULIND", 16384, 32, rot("fmul fr1, {r}", ["fr0", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8"], 8),
      reps=4, setup=fone, desc="fmul into 8 registers")
    K("FPU", "FMACDEP", 16384, 32, ["fmac fr0, fr1, fr2"], reps=32, setup=fone, desc="dependent fmac chain")
    K("FPU", "FMACIND", 16384, 32, rot("fmac fr0, fr1, {r}", ["fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8", "fr9"], 8),
      reps=4, setup=fone, desc="fmac into 8 accumulators")
    K("FPU", "FDIVDEP", 4096, 8, ["fdiv fr1, fr0"], reps=8, setup=fone, desc="dependent fdiv chain")
    K("FPU", "FDIVIND", 4096, 8, rot("fdiv fr1, {r}", ["fr0", "fr2", "fr3", "fr4"], 4), reps=2, setup=fone,
      desc="fdiv into 4 registers")
    K("FPU", "FDIVOVL", 4096, 1, ["fdiv fr1, fr0"] + ["add r5, r6"] * 16, setup=fone + ["mov #1, r5"],
      desc="one fdiv then 16 integer adds: does the divide overlap integer work?")
    K("FPU", "FSQRDEP", 4096, 8, ["fsqrt fr0"], reps=8, setup=fone, desc="dependent fsqrt chain")
    K("FPU", "FIPRDEP", 16384, 16, ["fipr fv4, fv0"], reps=16, setup=fone + ["fldi0 fr3"],
      desc="fipr writing FR3, which the next fipr reads (latency)")
    K("FPU", "FIPRIND", 16384, 16, rot("fipr fv0, {r}", ["fv4", "fv8", "fv12"], 16), setup=fone,
      desc="fipr into 3 vectors in turn (throughput)")
    xm = ["li r1, quarter16", "frchg"] + ["fmov.s @r1+, fr%d" % i for i in range(16)] + ["frchg"]
    K("FPU", "FTRVDEP", 16384, 8, ["ftrv xmtrx, fv0"], reps=8, setup=fone + xm, desc="dependent ftrv chain")
    K("FPU", "FTRVIND", 16384, 8, rot("ftrv xmtrx, {r}", ["fv0", "fv4", "fv8", "fv12"], 8), setup=fone + xm,
      desc="ftrv on 4 vectors in turn")
    K("FPU", "FSCA", 16384, 8, rot("fsca fpul, {r}", ["dr0", "dr2", "dr4", "dr6"], 8),
      setup=["li r0, 0x1234", "lds r0, fpul"], desc="fsca into 4 pairs in turn")
    K("FPU", "FSRRDEP", 16384, 16, ["fsrra fr0"], reps=16, setup=fone, desc="dependent fsrra chain")
    K("FPU", "FSRRIND", 16384, 16, rot("fsrra {r}", ["fr%d" % i for i in range(8)], 16), setup=fone,
      desc="fsrra on 8 registers in turn")
    K("FPU", "FMOVRR", 16384, 32, rot("fmov {r}", ["fr1, fr2", "fr3, fr4", "fr5, fr6", "fr7, fr8"], 32),
      setup=fone, desc="fmov register to register (single)")
    K("FPU", "FLTTRC", 16384, 8, ["lds r5, fpul", "float fpul, fr0", "ftrc fr0, fpul", "sts fpul, r5"], reps=8,
      setup=["mov #7, r5"], desc="int -> float -> int round trip (lds, float, ftrc, sts), per chain")
    K("FPU", "FCMPBT", 16384, 16, ["fcmp/gt fr1, fr0", "bt {L}", "{L}: nop"], reps=16, setup=fone,
      desc="fcmp/gt then a not-taken bt (+ nop), per group")
    # ---- FPU double, FMOV pairs, system ----
    dset = ["li r0, 0x3F800000", "lds r0, fpul"] + fp(FPSCR_STD | PR) + \
        ["fcnvsd fpul, fr%d" % i for i in range(0, 16, 2)]
    K("FPU2", "DADDDEP", 8192, 16, ["fadd fr2, fr0"], reps=16, setup=dset, desc="double fadd chain (PR = 1)")
    K("FPU2", "DADDIND", 8192, 16, rot("fadd fr2, {r}", ["fr0", "fr4", "fr6", "fr8"], 16), setup=dset,
      desc="double fadd into 4 registers")
    K("FPU2", "DMULDEP", 8192, 16, ["fmul fr2, fr0"], reps=16, setup=dset, desc="double fmul chain")
    K("FPU2", "DMULIND", 8192, 16, rot("fmul fr2, {r}", ["fr0", "fr4", "fr6", "fr8"], 16), setup=dset,
      desc="double fmul into 4 registers")
    K("FPU2", "DDIVDEP", 2048, 4, ["fdiv fr2, fr0"], reps=4, setup=dset, desc="double fdiv chain")
    K("FPU2", "DSQRDEP", 2048, 4, ["fsqrt fr0"], reps=4, setup=dset, desc="double fsqrt chain")
    K("FPU2", "FCNVSD", 8192, 8, ["fcnvsd fpul, fr0", "fcnvds fr0, fpul"], reps=8, setup=dset,
      desc="fcnvsd + fcnvds round trip, per pair")
    K("FPU2", "FMOV64", 16384, 32, rot("fmov {r}", ["fr0, fr2", "fr4, fr6", "fr8, fr10", "fr12, fr14"], 32),
      setup=fp(FPSCR_STD | SZ), desc="fmov register pair to pair (SZ = 1)")
    K("FPU2", "FMOV64L", 16384, 16, ["fmov.s @r1, fr0", "fmov.s @r1, fr2"], reps=8,
      setup=[f"li r1, {CBUF}"] + fp(FPSCR_STD | SZ), desc="64-bit fmov loads from cache")
    K("FPU2", "FMOV64S", 16384, 16, ["fmov.s fr0, @r1", "fmov.s fr2, @r2"], reps=8,
      setup=[f"li r1, {CBUF0}", f"li r2, {CBUF0 + 64}"] + fp(FPSCR_STD | SZ),
      desc="64-bit fmov stores to a cached copy-back line")
    K("FPU2", "FMOV32L", 16384, 16, ["fmov.s @r1, fr0", "fmov.s @r1, fr2"], reps=8, setup=[f"li r1, {CBUF}"],
      desc="32-bit fmov loads from cache")
    K("FPU2", "FSCHG", 16384, 16, ["fschg"], reps=16, desc="fschg (SZ toggle)")
    K("FPU2", "FRCHG", 16384, 16, ["frchg"], reps=16, desc="frchg (bank toggle)")
    K("FPU2", "LDSFPSC", 16384, 8, ["lds r5, fpscr"], reps=8, setup=["li r5, %d" % FPSCR_STD],
      desc="lds to FPSCR")
    K("FPU2", "TRAPA", 4096, 8, ["trapa #0x30"], reps=8,
      desc="trapa + a 10-instruction handler + rte, per round trip (NO_TRAPA builds: nop)")
    K("FPU2", "IRQBASE", 131072, 32, ["add r5, r0", "add r5, r1", "add r5, r2", "add r5, r3"], reps=8,
      setup=["mov #1, r5"], desc="the IRQ test's loop with no interrupts")
    K("FPU2", "IRQTMU1", 131072, 32, ["add r5, r0", "add r5, r1", "add r5, r2", "add r5, r3"], reps=8,
      setup=["mov #1, r5", "sts.l pr, @-r15", "li r0, irq_on", "jsr @r0", "nop", "lds.l @r15+, pr"],
      teardown=["sts.l pr, @-r15", "li r0, irq_off", "jsr @r0", "nop", "lds.l @r15+, pr"],
      desc="the same loop with TMU1 interrupting every 125 TMU ticks (~100 kHz); handler counts and RTEs")
    # ---- G2 writes without the FIFO wait (risky, run last) ----
    K("G2 NOWAIT", "AICAWR", 256, 8, ["mov.l r5, @r8"], reps=8, setup=["li r8, 0xA0701FAC", "mov #0, r5"],
      desc="AICA register writes with no G2 FIFO wait")
    K("G2 NOWAIT", "ARAMWR", 256, 8, ["mov.l r5, @r8", "add #4, r8"], reps=8,
      setup=[f"li r8, {ARAM_SCR}", "mov #0, r5"], desc="sound RAM writes with no G2 FIFO wait")
    K("G2 NOWAIT", "ARAMW1", 256, 1, ["mov.l r5, @r8"] + ["add r5, r6"] * 64,
      setup=[f"li r8, {ARAM_SCR}", "mov #0, r5"], desc="one sound RAM write + 64 adds: is a single write posted?")
    return KERNELS


def body_lines(k, idx):
    out = []
    for rep in range(k["reps"]):
        lab = f"k{idx}_{rep}"
        for ln in k["body"]:
            ln = ln.replace("{F}", f"k{idx}_F")
            out.append("    " + ln.replace("{L}", lab) if not ln.startswith("{L}:") else ln.replace("{L}", lab))
    return out


def kernel_source(no_trapa=False):
    L = ["! generated by probe4_gen.py: SH-4 timing kernels (do not edit)", ""]
    for i, k in enumerate(KERNELS):
        body = body_lines(k, i)
        if k["name"] == "TRAPA" and no_trapa:
            body = ["    nop"] * 8
        ninsn = sum(1 for b in body if not b.strip().startswith("."))
        big = ninsn >= 100
        L.append("    .align 4")
        L.append(f"k{i}:")
        L += ["    " + s.replace("{F}", f"k{i}_F") for s in k["setup"]]
        if big:
            L.append(f"    li      r14, k{i}_L")
        # the setup's literals go before the loop (a long body is out of reach)
        L += [f"    bra     k{i}_L", "    nop", "    .pool", "    .align 32", f"k{i}_L:"]
        L += body
        L.append("    dt      r4")
        if not big:
            L.append(f"    bf      k{i}_L")
        else:
            L += [f"    bt      k{i}_X", "    jmp     @r14", "    nop"]
        L.append(f"k{i}_X:")
        L += ["    " + s for s in k["teardown"]]
        L += ["    rts", "    nop", f"k{i}_F:", "    rts", "    nop", "    .pool", ""]
    L += ["    .align 4", "quarter16:"]
    L += ["    .long 0x3E800000"] * 16
    # descriptors (32 bytes): kernel, N, U, CCR, flags, 0, 0, 0 -- then names
    L += ["    .align 4", "kdesc:"]
    for i, k in enumerate(KERNELS):
        L.append(f"    .long k{i}, {k['n']}, {k['u']}, 0x{k['ccr']:04X}")
    L.append("kdesc_end:")
    L += ["    .equ NKERN, %d" % len(KERNELS), "kname:"]
    for k in KERNELS:
        L.append(f'    .ascii "{k["name"]:<8}"')
    # page table: first kernel, count
    L += ["    .align 4", "kpages:"]
    for p in range(len(PAGES)):
        idx = [i for i, k in enumerate(KERNELS) if k["page"] == p]
        assert idx == list(range(idx[0], idx[0] + len(idx))), "kernels of a page must be contiguous"
        assert len(idx) <= 20, (PAGES[p], len(idx))
        L.append(f"    .long {idx[0]}, {len(idx)}")
    L.append("    .equ NKPAGES, %d" % len(PAGES))
    for name in ("IRQBASE", "IRQTMU1", "TRAPA", "ALU8REF", "STP2ALU"):
        L.append("    .equ KI_%s, %d" % (name, [k["name"] for k in KERNELS].index(name)))
    return "\n".join(L) + "\n"


# ============================================================================
# emit
# ============================================================================
def emit(gen, no_trapa=False):
    os.makedirs(gen, exist_ok=True)
    blob = arm_program()
    with open(os.path.join(gen, "arm7.bin"), "wb") as f:
        f.write(blob)
    arm_tests()
    define_kernels()
    with open(os.path.join(gen, "probe4_kernels.s"), "w", newline="\n") as f:
        f.write(kernel_source(no_trapa))
    rows = dsp_rows()
    D = ["! generated by probe4_gen.py: do not edit", ""]
    D += emit_cmds("aica_init_list", list_init4())
    D += emit_cmds("dsp_list", list_dsp())
    D += ["    .align 4", "dsp_rows:"]
    for kind, addr, nm in rows:
        D.append(f"    .long {kind}")
        D.append(f'    .ascii "{nm[:12]:<12}"')
    D += [f"    .equ DSP_NROWS, {len(rows)}"]
    # ARM: program, kernel table, test table
    D += ["    .align 4", "arm_blob:", '    .incbin "arm7.bin"', "arm_blob_end:", "    .align 4",
          f"    .equ ARM_DONE_MAGIC, 0x{DONE_MAGIC:X}", f"    .equ ARM_NTESTS, {len(ARM_TESTS)}", "arm_tests:"]
    for nm, ki, mode, mask, tima, page in ARM_TESTS:
        _, ins, n, model = ARM_KERNELS[ki]
        D.append(f"    .long {ki}, {n}, {ins}, {mode}, 0x{mask:X}, 0x{tima:X}, {page}, 0")
        D.append(f'    .ascii "{nm:<8}"')
    alu = [t[0] for t in ARM_TESTS].index("ALU16")
    D += [f"    .equ ARM_T_ALU, {alu}"]
    # channels: 0 = sample clock for the ARM (CA via the monitor), 1-63 for "64 CH"
    ch0, w0 = g2.chan_regs(0, g2.ZERO_BLK, 0, 0xFFFF)
    lst = [("z", g2.ZERO_BLK, 0x20000 // 4)] + [("w", r, v) for r, v in ch0] + g2.key([(0, w0)], True)
    lst += [("w", 0x280C, 0)]
    D += emit_cmds("arm_ch_list", lst)
    many = []
    chw = []
    for ch in range(1, 64):
        regs, w = g2.chan_regs(ch, g2.ZERO_BLK, 0, 0x100)
        many += [("w", r, v) for r, v in regs]
        chw.append((ch, w))
    D += emit_cmds("arm_many_on", many + g2.key(chw, True))
    D += emit_cmds("arm_many_off", g2.key(chw, False))
    D += emit_cmds("arm_ch_off", g2.key([(0, w0)], False))
    with open(os.path.join(gen, "probe4_data.s"), "w", newline="\n") as f:
        f.write("\n".join(D) + "\n")
    S = ["# generated by probe4_gen.py: AICA command lists for harness/dsp_expect.c"]
    S += script_cmds(list_init4()) + script_cmds(list_dsp())
    with open(os.path.join(gen, "dsp_script.txt"), "w", newline="\n") as f:
        f.write("\n".join(S) + "\n")
    with open(os.path.join(gen, "kernels.txt"), "w", newline="\n") as f:
        for p, pname in enumerate(PAGES):
            row = 0
            for k in KERNELS:
                if k["page"] != p:
                    continue
                row += 1
                f.write(f"{pname:10s} {row:2d} {k['name']:8s} N={k['n']:<7d} U={k['u']:<4d} {k['desc']}\n")
        for nm, ki, mode, mask, tima, page in ARM_TESTS:
            knm, ins, n, model = ARM_KERNELS[ki]
            f.write(f"ARM{page + 1}       {nm:8s} kernel {knm:7s} N={n:<7d} insn/iter {ins:2d} mode {mode} "
                    f"FIQ mask {mask:#x} timer A {tima:#x} (our model: {model} cycles/iter)\n")
    return rows


def write_expect(gen, harness_out, rows):
    vals = [int(line.split()[3], 16) for line in harness_out.splitlines() if line.startswith("R ")]
    if len(vals) != len(rows):
        raise SystemExit(f"dsp_expect: {len(vals)} values for {len(rows)} rows")
    stray = sum(int(line.split()[2]) for line in harness_out.splitlines() if line.startswith("S "))
    L = ["! generated by probe4_gen.py from harness/dsp_expect.c (our AICA model)",
         f"    .equ DSP_STRAY_EXP, {stray}", "    .align 4",
         "dsp_expect:"] + [f"    .long 0x{v:08X}" for v in vals]
    with open(os.path.join(gen, "dsp_expect4.s"), "w", newline="\n") as f:
        f.write("\n".join(L) + "\n")
    return vals


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "gen4"
    r = emit(out)
    print(f"{len(r)} DSP rows, {len(KERNELS)} kernels, {len(ARM_TESTS)} ARM tests")
