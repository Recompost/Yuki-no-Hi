#!/usr/bin/env python3
"""Data and expected values for hardware probe disc 2 (probe2.s).

Original work, MIT licence (part of illbleed-recomp).

Everything the disc needs that is easier to describe in Python than in
SH-4 assembly is generated here, into <out>/gen/:

  probe2_data.s   FPU test records with the expected result under each
                  rounding hypothesis, FSCA/FSRRA inputs with the correctly
                  rounded values, the AICA command lists (register writes,
                  sound RAM writes, waits) for the DSP tests, the DSP result
                  table, and the voice/rate test settings.
  dsp_script.txt  the same AICA command lists for harness/dsp_expect.c,
                  which runs them on the runtime's AICA DSP and voice model
                  (runtime/src/aica_dsp.c, aica_voice.c) and prints the
                  value of every DSP result word.
  dsp_expect.s    those values, shown on the disc next to the hardware's
                  (written by write_expect() from dsp_expect.exe's output).

  python -I probe2_gen.py --table     prints the FPU hypotheses table

Float arithmetic is exact (fractions.Fraction), rounded to binary32 in
round-to-nearest-even or round-to-zero, with denormal results flushed to
zero as the SH-4 does with FPSCR.DN = 1.
"""
import math
import os
import random
import struct
import sys
from decimal import Decimal, getcontext
from fractions import Fraction

# ----------------------------------------------------------------------------
# binary32
# ----------------------------------------------------------------------------
RN, RZ = 0, 1


def f2b(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def b2q(b):
    """bits -> exact Fraction (no NaN/inf in the tests)"""
    s = -1 if b >> 31 else 1
    e = (b >> 23) & 0xFF
    m = b & 0x7FFFFF
    if e == 0:
        return Fraction(0)           # denormals read as zero (DN = 1)
    return s * Fraction(0x800000 | m) * Fraction(2) ** (e - 150)


def rnd(q, mode):
    """exact Fraction -> binary32 bits (RN ties-to-even or RZ), DN = 1"""
    if q == 0:
        return 0
    sign = 0x80000000 if q < 0 else 0
    a = abs(q)
    e = a.numerator.bit_length() - a.denominator.bit_length()
    if Fraction(2) ** e > a:
        e -= 1
    # 2^e <= a < 2^(e+1)
    if e < -126:
        return sign                   # flushed to zero
    scaled = a / Fraction(2) ** (e - 23)          # in [2^23, 2^24)
    m = scaled.numerator // scaled.denominator
    rem = scaled - m
    if mode == RN and (rem > Fraction(1, 2) or (rem == Fraction(1, 2) and m & 1)):
        m += 1
    if m == 1 << 24:
        m >>= 1
        e += 1
    if e > 127:
        return sign | (0x7F800000 if mode == RN else 0x7F7FFFFF)
    return sign | ((e + 127) << 23) | (m & 0x7FFFFF)


def q(x):
    """a Python float that must be exactly binary32 -> Fraction"""
    b = f2b(x)
    assert b2q(b) == Fraction(x), x
    return Fraction(x)


def p2(k):
    return Fraction(2) ** k


# ----------------------------------------------------------------------------
# FIPR / FTRV / FMAC hypotheses
#   E  exact sum of exact products, rounded once ("double-like")
#   S  each product rounded, then ((p0+p1)+p2)+p3 rounding each step
#      (= our runtime: C float arithmetic, contraction off)
#   P  products rounded, (p0+p1)+(p2+p3) rounding each step
#   F  products rounded, their exact sum rounded once
# FMAC: E fused (one rounding), S fmul then fadd (two roundings).
# ----------------------------------------------------------------------------
HYP = "ESPF"


def hyp_dot(a, b, mode):
    pe = [x * y for x, y in zip(a, b)]
    pr = [b2q(rnd(p, mode)) for p in pe]
    E = rnd(sum(pe), mode)
    s = pr[0]
    for p in pr[1:]:
        s = b2q(rnd(s + p, mode))
    S = f2b_q(s)
    P = rnd(b2q(rnd(pr[0] + pr[1], mode)) + b2q(rnd(pr[2] + pr[3], mode)), mode)
    F = rnd(sum(pr), mode)
    return [E, S, P, F]


def f2b_q(x):
    return rnd(x, RN)   # x is already representable


def hyp_fmac(a, b, c, mode):
    E = rnd(a * b + c, mode)
    S = rnd(b2q(rnd(a * b, mode)) + c, mode)
    return [E, S, None, None]


def _cand_values(rng):
    k = rng.choice([0, 0, 1, 2, 3])
    v = Fraction(1)
    for _ in range(k):
        v += rng.choice([1, -1]) * p2(-rng.randint(1, 24))
    v *= p2(rng.randint(-6, 6))
    return v * rng.choice([1, 1, -1])


def search_dot(rng, want, fixed_b=None, tries=200000):
    """find a, b (b fixed if given) whose hypotheses satisfy want(h_rn, h_rz)"""
    for _ in range(tries):
        a = [_cand_values(rng) for _ in range(4)]
        b = fixed_b or [_cand_values(rng) for _ in range(4)]
        if not all(f2b(float(x)) and b2q(f2b(float(x))) == x for x in a + b):
            continue
        hn, hz = hyp_dot(a, b, RN), hyp_dot(a, b, RZ)
        if want(hn, hz):
            return a, b
    raise SystemExit("FPU case search failed")


def fpu_cases():
    """-> list of dicts: op, mode, ins (Fractions), exp[4] (bits or None)"""
    rng = random.Random(20261206)
    one = Fraction(1)
    cases = []

    def add_dot(op, a, b, extra=None):
        for mode in (RN, RZ):
            cases.append(dict(op=op, mode=mode, a=a, b=b, comp=extra, exp=hyp_dot(a, b, mode)))

    # FIPR (b = FV4, a = FV0; result in FR7)
    a1 = [one, p2(-24), p2(-24), Fraction(0)]          # small terms lost one at a time
    a2 = [p2(24), one, -p2(24), Fraction(0)]           # cancellation
    a3 = [one, p2(-24), p2(-24), p2(-24)]              # E/F, S and P all differ (RN)
    ones = [one] * 4
    add_dot("FIPR", a1, ones)
    add_dot("FIPR", a2, ones)
    add_dot("FIPR", a3, ones)
    # product rounding matters: E != F, and S != P
    a4, b4 = search_dot(rng, lambda hn, hz: len({hn[0], hn[1], hn[2], hn[3]}) == 4)
    add_dot("FIPR", a4, b4)
    a5, b5 = search_dot(rng, lambda hn, hz: hn[0] != hn[3] and hz[0] != hz[3] and hn[1] == hn[2])
    add_dot("FIPR", a5, b5)
    # FTRV: XMTRX rows from the cases above, vector v
    v = [one + p2(-12), one + p2(-11), one, one]
    r4, _ = search_dot(rng, lambda hn, hz: len(set(hn)) == 4, fixed_b=v)
    rows = [a1, a2, a3, r4]
    mtx = [rows[i][j] for j in range(4) for i in range(4)]      # XF[i + 4j] = M[i][j]
    for mode in (RN, RZ):
        for i in range(4):
            cases.append(dict(op="FTRV", mode=mode, a=rows[i], b=v, comp=i,
                              exp=hyp_dot(rows[i], v, mode)))
    # FMAC: FRn = FR0 * FRm + FRn
    f1 = (one + p2(-12), one + p2(-12), -(one + p2(-11)))
    f2 = (one + p2(-23), one - p2(-24), -one)
    f3 = (Fraction(3), one + p2(-22) + p2(-23), -Fraction(3))
    for a, b, c in (f1, f2, f3):
        for mode in (RN, RZ):
            cases.append(dict(op="FMAC", mode=mode, a=[a, b, c, Fraction(0)], b=None, comp=None,
                              exp=hyp_fmac(a, b, c, mode)))
    return cases, mtx


# ----------------------------------------------------------------------------
# FSCA / FSRRA
# ----------------------------------------------------------------------------
FSCA_ANGLES = [0x0000, 0x0001, 0x0100, 0x1000, 0x2000, 0x2AAB, 0x4000, 0x5555, 0x8000,
               0xC000, 0xE38E, 0x10001]
FSRRA_INPUTS = [1.0, 2.0, 3.0, 4.0, 0.5, 10.0, 0.75, 1.5, 7.0, 0.001, 1000000.0, 12345.678]


def exact_sin_bits(angle):
    """sin(2 pi a / 65536) rounded to binary32 (from double: exact enough to
    show 1-ulp differences; a double-rounding tie would need a 29-bit run)"""
    a = angle & 0xFFFF
    s = math.sin(2 * math.pi * a / 65536.0)
    if a in (0, 0x8000):
        s = 0.0
    if a == 0x4000:
        s = 1.0
    if a == 0xC000:
        s = -1.0
    return rnd(Fraction(s), RN)


def runtime_fsca(angle):
    """our runtime's FSCA (helpers.c): table of (float)sin(i/65536 turn) for
    a quarter turn, mirrored; cos = sin(a + 0x4000)"""
    def tab(i):
        if i == 0:
            return 0.0
        if i == 0x4000:
            return 1.0
        return struct.unpack("<f", struct.pack("<f", math.sin(2 * math.pi * i / 65536.0)))[0]

    def fs(a):
        a &= 0xFFFF
        quad, i = a >> 14, a & 0x3FFF
        if quad == 0:
            return tab(i)
        if quad == 1:
            return tab(0x4000 - i)
        if quad == 2:
            return 0.0 - tab(i)
        return 0.0 - tab(0x4000 - i)
    return f2b(fs(angle)), f2b(fs((angle + 0x4000) & 0xFFFF))


def exact_rsqrt_bits(x):
    getcontext().prec = 60
    d = Decimal(1) / Decimal(x).sqrt()
    # Fraction from Decimal is exact for the 60-digit value; rounding to 24
    # bits from it is correct unless the value is within 1e-60 of a tie
    return rnd(Fraction(d), RN)


def runtime_fsrra(x):
    """our runtime: 1.0f / sqrtf(x), two binary32 roundings"""
    getcontext().prec = 60
    sq = rnd(Fraction(Decimal(x).sqrt()), RN)
    return rnd(Fraction(1) / b2q(sq), RN)


# ----------------------------------------------------------------------------
# AICA DSP programs (field layout as runtime/src/aica_dsp.c decodes MPRO)
# ----------------------------------------------------------------------------
FIELDS = dict(tra=(57, 7), twt=(56, 1), twa=(49, 7), xsel=(47, 1), ysel=(45, 2), ira=(39, 6),
              iwt=(38, 1), iwa=(33, 5), table=(31, 1), mwt=(30, 1), mrd=(29, 1), ewt=(28, 1),
              ewa=(24, 4), adrl=(23, 1), frcl=(22, 1), shift=(20, 2), yrl=(19, 1), negb=(18, 1),
              zero=(17, 1), bsel=(16, 1), nofl=(15, 1), masa=(9, 6), adreb=(8, 1), nxadr=(7, 1))

RBP = 0x100000                 # ring buffer / table base (byte address in sound RAM)
REG2804 = (RBP >> 11) & 0xFFF  # RBL = 0: 8K-word ring
DATA_W = 0x8000                # input words (word offset from RBP)
RAMP_W = DATA_W + 0x20         # ramp table for ADRS / interpolation reads
RES_W = 0x8100                 # result words
MARK = 0x5A5A
SCAN = [(RBP + 0x4000, (0x10000 - 0x4000) // 4), (RBP + 2 * RES_W + 0x200, (0x20000 - 2 * RES_W - 0x200) // 4)]
DATA = [0x4000, 0x7FFF, 0x8001, 0x3A55, 0x1234, 0xC000, 0x0500, 0xFFC8]
RAMP = [0x1000 * i for i in range(16)]

M_ONE = 0x1000                 # COEF -4096 (13-bit two's complement): X * Y >> 12 = -X


class Prog:
    def __init__(self, name):
        self.name = name
        self.w = [0] * 128
        self.coef = [0] * 128
        self.madrs = []
        self.s = 0              # next free step
        self.results = []       # (word offset, name)

    def madr(self, v):
        if v not in self.madrs:
            self.madrs.append(v)
        assert len(self.madrs) <= 64
        return self.madrs.index(v)

    def put(self, s, coef=0, **f):
        assert 0 <= s < 128, f"{self.name}: step {s} out of range"
        w = 0
        for k, v in f.items():
            pos, width = FIELDS[k]
            assert 0 <= v < (1 << width), (k, v)
            w |= v << pos
        if (f.get("mrd") or f.get("mwt")):
            assert s & 1, f"{self.name}: memory access on even step {s}"
        assert self.w[s] == 0 and w != 0, f"{self.name}: step {s}"
        self.w[s] = w
        self.coef[s] = coef & 0x1FFF

    def step(self, odd=None, **f):
        """next step (optionally forced odd/even: an ACC-preserving filler fills the gap)"""
        if odd is not None and (self.s & 1) != odd:
            self.put(self.s, coef=0, bsel=1, ysel=1)      # ACC = 0 * COEF + ACC
            self.s += 1
        s = self.s
        self.put(s, **f)
        self.s += 1
        return s

    # helpers -----------------------------------------------------------
    def keep(self):
        return dict(bsel=1, ysel=1)                       # ACC unchanged (coef 0)

    def write(self, name, shift=0, nofl=1, extra=None):
        """odd step: sound RAM word RES_W + n <- shifter(ACC of the step before);
        the step keeps ACC (so the next write sees the same value)"""
        n = len(self.results)
        self.results.append((RES_W + n, name))
        f = dict(self.keep(), mwt=1, table=1, masa=self.madr(RES_W + n), nofl=nofl, shift=shift)
        f.update(extra or {})
        return self.step(odd=1, **f)

    def read(self, word, mems, nofl=1, extra=None, iwt_gap=2):
        """odd step MRD (TABLE) word, IWT into MEMS[mems] at step + 2"""
        f = dict(self.keep(), mrd=1, table=1, masa=self.madr(word), nofl=nofl)
        f.update(extra or {})
        s = self.step(odd=1, **f)
        return s

    def regs(self):
        """(AICA register offset, 16-bit value) list loading this program"""
        out = [(0x3000 + 4 * i, (c << 3) & 0xFFFF) for i, c in enumerate(self.coef)]
        out += [(0x3200 + 4 * i, v) for i, v in enumerate(self.madrs)]
        for s in range(128):
            w = self.w[s]
            for k in range(4):
                out.append((0x3400 + 16 * s + 4 * k, (w >> (48 - 16 * k)) & 0xFFFF))
        return out


def iwt(p, s, mems):
    """add IWT into MEMS[mems] to step s (already placed or not)"""
    pos, _ = FIELDS["iwt"]
    if p.w[s] == 0:
        p.put(s, **p.keep(), iwt=1, iwa=mems)
    else:
        p.w[s] |= (1 << pos) | (mems << FIELDS["iwa"][0])


def prog_main():
    """P1: arithmetic, shifter, addressing, conversions, ring buffer, MIXS"""
    p = Prog("P1")
    # loads: MRD at odd step s, IWT at s + 2 (the step of the next load)
    loads = [(DATA_W + 0, 0, 1), (DATA_W + 1, 1, 1), (DATA_W + 2, 2, 1), (DATA_W + 3, 3, 0),
             (DATA_W + 4, 4, 1), (DATA_W + 5, 5, 1), (DATA_W + 6, 6, 1), (DATA_W + 7, 7, 1)]
    for i, (word, mems, nofl) in enumerate(loads):
        s = 1 + 2 * i
        p.put(s - 1, **p.keep())
        p.put(s, **p.keep(), mrd=1, table=1, masa=p.madr(word), nofl=nofl)
    n = len(loads)
    p.put(2 * n, **p.keep())
    for i, (word, mems, nofl) in enumerate(loads):
        iwt(p, 3 + 2 * i, mems)
    p.s = 2 * n + 2
    # MEMS: 0 0x400000, 1 0x7FFF00, 2 0x800100 (-), 3 float 0x3A55, 4 0x123400,
    #       5 0xC00000 (-0x400000), 6 0x050000, 7 0xFFC800 (-0x3800)

    def calc(**f):
        return p.step(**f)

    # T: X * Y basic (0x400000 * 0.5)
    calc(xsel=1, ira=0, ysel=1, zero=1, coef=0x0800)
    p.write("MUL 0.5")
    # positive overflow: ACC = 2 * 0x7FFF00 * 4095/4096, then the four shifter modes
    calc(xsel=1, ira=1, ysel=1, zero=1, coef=0x0FFF)
    calc(xsel=1, ira=1, ysel=1, bsel=1, coef=0x0FFF)
    for sh in range(4):
        p.write(f"OVF+ SH{sh}", shift=sh)
    # moderate value through the four modes
    calc(xsel=1, ira=4, ysel=1, zero=1, coef=0x0FFF)
    for sh in range(4):
        p.write(f"MID SH{sh}", shift=sh)
    # negative overflow, saturating and wrapping
    calc(xsel=1, ira=2, ysel=1, zero=1, coef=0x0FFF)
    calc(xsel=1, ira=2, ysel=1, bsel=1, coef=0x0FFF)
    p.write("OVF- SH0", shift=0)
    p.write("OVF- SH2", shift=2)
    # NEGB with B = TEMP: TEMP[10] <- 0x200000, then X*Y - TEMP
    calc(xsel=1, ira=0, ysel=1, zero=1, coef=0x0800)
    calc(twt=1, twa=10, **p.keep())
    calc(xsel=1, ira=4, ysel=1, tra=10, negb=1, coef=0x0800)
    p.write("NEGB TMP")
    # ZERO with BSEL (B ignored)
    calc(xsel=1, ira=4, ysel=1, zero=1, bsel=1, coef=0x0400)
    p.write("ZERO")
    # Y_REG: YRL latches INPUTS (MEMS4); YSEL 2 = Y_REG[23:11], 3 = Y_REG[15:4]
    calc(ira=4, yrl=1, **p.keep())
    calc(xsel=1, ira=0, ysel=2, zero=1)
    p.write("YSEL2")
    calc(xsel=1, ira=0, ysel=3, zero=1)
    p.write("YSEL3")
    # FRC_REG from the shifter (SHFT 0: SFT_REG[23:11]), then Y = FRC_REG
    calc(xsel=1, ira=4, ysel=1, zero=1, coef=0x0FFF)
    calc(frcl=1, shift=0, **p.keep())
    calc(xsel=1, ira=0, ysel=0, zero=1)
    p.write("FRC SH0")
    # float writes (NOFL = 0)
    calc(xsel=1, ira=4, ysel=1, zero=1, coef=0x0FFF)
    p.write("FLT W BIG", nofl=0)
    calc(xsel=1, ira=4, ysel=1, zero=1, coef=0x0001)
    p.write("FLT W SML", nofl=0)
    calc(xsel=1, ira=5, ysel=1, zero=1, coef=0x0800)
    p.write("FLT W NEG", nofl=0)
    # float read (MEMS3 came from a NOFL = 0 read of 0x3A55): -X
    calc(xsel=1, ira=3, ysel=1, zero=1, coef=M_ONE)
    p.write("FLT R")
    # ADRS from INPUTS[23:16] (ADRL, SHFT != 3): MEMS6 = 0x050000 -> 5
    calc(ira=6, adrl=1, **p.keep())
    s = p.read(RAMP_W, 8, extra=dict(adreb=1))         # ramp[5]
    p.s = s + 1
    p.step(odd=0, **p.keep())
    s2 = p.step(odd=1, **p.keep())
    iwt(p, s2, 8)
    calc(xsel=1, ira=8, ysel=1, zero=1, coef=M_ONE)
    p.write("ADRS INP")
    # interpolation mode (SHFT 3): ACC = 0x3800 -> ADRS 3, FRC 0x800
    calc(xsel=1, ira=7, ysel=1, zero=1, coef=M_ONE)                 # +0x3800
    calc(shift=3, adrl=1, frcl=1, **p.keep())
    s = p.read(RAMP_W, 9, extra=dict(adreb=1))                      # ramp[3]
    s2 = p.read(RAMP_W, 10, extra=dict(adreb=1, nxadr=1))           # ramp[4]
    iwt(p, s2, 9)
    p.s = s2 + 1
    p.step(odd=0, **p.keep())
    s3 = p.step(odd=1, **p.keep())
    iwt(p, s3, 10)
    calc(xsel=1, ira=9, ysel=1, zero=1, coef=M_ONE)
    p.write("ITP ADR")
    calc(xsel=1, ira=10, ysel=1, zero=1, coef=M_ONE)
    p.write("ITP ADR+1")
    calc(xsel=1, ira=10, ysel=0, zero=1)
    p.write("ITP FRC")
    # counter in TEMP (TEMP[0] this sample, TEMP[1] = last sample's TEMP[0])
    calc(xsel=1, ira=0, ysel=1, tra=1, coef=0x0001)                 # C = C' + 0x400
    ring = 0x0040
    s = p.step(odd=1, twt=1, twa=0, shift=3, mwt=1, masa=p.madr(ring), nofl=1, **p.keep())
    s = p.step(odd=1, mrd=1, masa=p.madr(ring), nofl=1, **p.keep())         # same sample
    s2 = p.step(odd=1, mrd=1, masa=p.madr(ring + 1), nofl=1, **p.keep())    # last sample
    iwt(p, s2, 11)
    p.s = s2 + 1
    p.step(odd=0, **p.keep())
    s3 = p.step(odd=1, **p.keep())
    iwt(p, s3, 12)
    calc(xsel=1, ira=11, ysel=1, tra=0, coef=M_ONE)                 # C - read(same sample)
    p.write("RING SAME", shift=3)
    calc(xsel=1, ira=12, ysel=1, tra=0, coef=M_ONE)                 # C - read(last sample)
    p.write("RING DLY", shift=3)
    calc(xsel=0, tra=1, ysel=1, zero=1, coef=M_ONE)                 # -C'
    calc(xsel=0, tra=0, ysel=1, bsel=1, negb=1, coef=M_ONE)         # -C - (-C') = C' - C
    p.write("TEMP DLY", shift=3)
    # EFREG 0 <- 0x200000 >> 8 (read back from the SH-4)
    calc(xsel=1, ira=0, ysel=1, zero=1, coef=0x0800)
    calc(ewt=1, ewa=0, **p.keep())
    # MIXS (channel sends) and EXTS: -X
    for ira, nm in ((0x22, "MIXS2"), (0x23, "MIXS3 OVF"), (0x24, "MIXS4 L13"),
                    (0x25, "MIXS5 TL"), (0x30, "EXTS0")):
        calc(xsel=1, ira=ira, ysel=1, zero=1, coef=M_ONE)
        p.write(nm)
    return p


def prog_quirks():
    """P2: ACC across samples, the all-zero instruction, even-step memory
    access, memory read latency"""
    p = Prog("P2")
    p.results_base = len(PROG_MAIN.results)
    # step 0: ACC = ACC of step 127 of the last sample (0 * COEF + ACC)
    p.put(0, **p.keep())
    # results continue after P1's
    base = p.results_base

    def write_at(s, name, shift=0, nofl=1, **extra):
        n = base + len(p.results)
        p.results.append((RES_W + n, name))
        f = dict(p.keep(), mwt=1, table=1, masa=p.madr(RES_W + n), nofl=nofl, shift=shift)
        f.update(extra)
        p.put(s, **f)

    write_at(1, "ACC KEEP")
    # load D0 -> MEMS0 (MRD 3, IWT 5)
    p.put(3, **p.keep(), mrd=1, table=1, masa=p.madr(DATA_W + 0), nofl=1)
    p.put(5, **p.keep(), iwt=1, iwa=0)
    # all-zero step between a calculation and the write
    p.put(9, xsel=1, ira=0, ysel=1, zero=1, coef=0x0800)          # ACC = 0x200000
    # step 10: all zero
    write_at(11, "ZERO INS")
    # even-step write (forbidden by the manual) of ACC = 0x200000
    p.put(13, xsel=1, ira=0, ysel=1, zero=1, coef=0x0800)
    p.w[14] = 0
    n = base + len(p.results)
    p.results.append((RES_W + n, "EVEN MWT"))
    w = 0
    for k, v in dict(p.keep(), mwt=1, table=1, masa=p.madr(RES_W + n), nofl=1).items():
        w |= v << FIELDS[k][0]
    p.w[14] = w
    # even-step read of D4 (MRD 18, IWT 20 -> MEMS13), written at 23
    w = 0
    for k, v in dict(p.keep(), mrd=1, table=1, masa=p.madr(DATA_W + 4), nofl=1).items():
        w |= v << FIELDS[k][0]
    p.w[18] = w
    p.put(20, **p.keep(), iwt=1, iwa=13)
    p.put(22, xsel=1, ira=13, ysel=1, zero=1, coef=M_ONE)
    write_at(23, "EVEN MRD")
    # read latency: one MRD of D1 at 33, IWT at 34, 35, 36, 37 -> MEMS 14-17
    p.put(33, **p.keep(), mrd=1, table=1, masa=p.madr(DATA_W + 1), nofl=1)
    for k in range(4):
        p.put(34 + k, **p.keep(), iwt=1, iwa=14 + k)
    for k in range(4):
        p.put(40 + 2 * k, xsel=1, ira=14 + k, ysel=1, zero=1, coef=M_ONE)
        write_at(41 + 2 * k, f"MRD+{k + 1} IWT")
    # step 127: ACC = 0x100000 for step 0 of the next sample
    p.put(127, xsel=1, ira=0, ysel=1, zero=1, coef=0x0400)
    return p


PROG_MAIN = prog_main()
PROG_QUIRK = prog_quirks()
RESULTS = PROG_MAIN.results + PROG_QUIRK.results

# ----------------------------------------------------------------------------
# AICA command lists (shared by the disc and harness/dsp_expect.c)
#   ("w", reg, v16)   AICA register write (SH-4 0xA0700000 + reg)
#   ("m", addr, v32)  sound RAM write (0xA0800000 + addr)
#   ("z", addr, n)    n 32-bit zero words
#   ("k", addr, n)    n 32-bit marker words (MARK in each half)
#   ("t", ms, 0)      wait (TMU0 on the disc, samples in the harness)
#   ("s", addr, n)    scan n words for anything but the marker (stray count)
# ----------------------------------------------------------------------------
CONST_A = 0x020000            # PCM16 0x4000 x 64
CONST_B = 0x020100            # PCM16 0x7FFF x 64
ZERO_BLK = 0x030000           # 128 KB of zero samples (envelope and rate tests)
ENV_CH = (8, 9)
RATE_CH = 10


def chan_regs(ch, sa, lsa, lea, loop=1, ar=31, d1r=0, d2r=0, rr=31, dl=0, krs=15, oct_=0, fns=0,
              imxl=0, isel=0, tl=0, disdl=0):
    b = ch * 0x80
    w0 = (loop << 9) | (0 << 7) | ((sa >> 16) & 0x7F)
    regs = [
        (b + 0x00, w0), (b + 0x04, sa & 0xFFFF), (b + 0x08, lsa), (b + 0x0C, lea),
        (b + 0x10, (d2r << 11) | (d1r << 6) | ar),
        (b + 0x14, (krs << 10) | (dl << 5) | rr),
        (b + 0x18, ((oct_ & 15) << 11) | fns),
        (b + 0x1C, 0),
        (b + 0x20, (imxl << 4) | isel),
        (b + 0x24, disdl << 8),
        (b + 0x28, (tl << 8) | 0x20),                  # LPOFF: filter off
    ]
    regs += [(b + 0x2C + 4 * i, 0x1FF8) for i in range(5)]
    regs += [(b + 0x40, 0), (b + 0x44, 0)]
    return regs, w0


def key(ch_w0, on):
    """KYONB per channel, then KYONEX on the first one"""
    out = []
    for ch, w0 in ch_w0:
        out.append(("w", ch * 0x80, w0 | (0x4000 if on else 0)))
    ch, w0 = ch_w0[0]
    out.append(("w", ch * 0x80, w0 | (0x4000 if on else 0) | 0x8000))
    return out


def stop_dsp():
    return [("w", 0x3400 + 16 * s + 4 * k, 0) for s in range(128) for k in range(4)]


def zero_temp():
    return [("w", 0x4000 + 8 * i + k, 0) for i in range(128) for k in (0, 4)]


MIX_CH = []


def list_init():
    """AICA reset state: ARM7 held, MVOL 0 (silent), all channels off"""
    out = [("w", 0x2C00, 1), ("w", 0x2800, 0)]
    for ch in range(64):
        out.append(("w", ch * 0x80 + 0x00, 0x8000))       # key off (KYONEX, KYONB = 0)
        out.append(("w", ch * 0x80 + 0x14, 0x1F))         # RR 31
        out.append(("w", ch * 0x80 + 0x24, 0))            # DISDL 0
        out.append(("w", ch * 0x80 + 0x20, 0))            # IMXL 0
    out += stop_dsp()
    out += [("w", 0x2804, REG2804)]
    out += [("t", 20, 0)]
    return out


def list_dsp_main():
    out = []
    # sample data
    out += [("m", CONST_A + 4 * i, 0x40004000) for i in range(32)]
    out += [("m", CONST_B + 4 * i, 0x7FFF7FFF) for i in range(32)]
    # table area: marker, then inputs and ramp
    out += [("k", RBP + 0x4000, (0x20000 - 0x4000) // 4)]
    words = {DATA_W + i: v for i, v in enumerate(DATA)}
    words.update({RAMP_W + i: v for i, v in enumerate(RAMP)})
    for w in sorted(set(k & ~1 for k in words)):
        lo = words.get(w, MARK)
        hi = words.get(w + 1, MARK)
        out.append(("m", RBP + 2 * w, (hi << 16) | lo))
    out += zero_temp()
    # channels feeding MIXS: ch0 0x4000 -> 2; ch1 + ch2 0x7FFF -> 3 (overflow);
    # ch3 0x4000 IMXL 13 -> 4; ch4 0x4000 TL 16 -> 5
    setups = [(0, CONST_A, 15, 2, 0), (1, CONST_B, 15, 3, 0), (2, CONST_B, 15, 3, 0),
              (3, CONST_A, 13, 4, 0), (4, CONST_A, 15, 5, 16)]
    chw = []
    for ch, sa, imxl, isel, tl in setups:
        regs, w0 = chan_regs(ch, sa, 0, 64, imxl=imxl, isel=isel, tl=tl)
        out += [("w", r, v) for r, v in regs]
        chw.append((ch, w0))
    MIX_CH[:] = chw
    out += key(chw, True)
    out += [("w", r, v) for r, v in PROG_MAIN.regs()]
    out += [("t", 100, 0)]
    # re-mark the area outside the ring, inputs and results, let it run, scan
    out += [("k", a, n) for a, n in SCAN]
    out += [("t", 50, 0)]
    out += [("s", a, n) for a, n in SCAN]
    return out


def list_dsp_quirk():
    out = stop_dsp()
    out += [("t", 5, 0)]
    out += zero_temp()
    out += [("w", r, v) for r, v in PROG_QUIRK.regs()]
    out += [("t", 100, 0)]
    return out


def list_dsp_end():
    out = stop_dsp()
    out += key(MIX_CH, False)
    return out


# result rows: (kind, address, name); kind 0 = sound RAM word (byte address),
# 1 = AICA register (16 bits)
def result_rows():
    rows = [(0, RBP + 2 * w, nm) for w, nm in RESULTS]
    rows.append((1, 0x4580, "EFREG0"))
    for i in (2, 3):
        rows.append((2, 0x4500 + 8 * i, f"MIXS{i} REG"))   # 20 bits: (+4) << 4 | (+0) & 15
    return rows


# ----------------------------------------------------------------------------
# Voice tests
# ----------------------------------------------------------------------------
ENV_INTERVAL_MS = 80
ENV_SAMPLES = 22
ENV_KEYOFF_INDEX = 13           # key off just before sample 13 (1040 ms)
ENV = dict(ar=10, d1r=14, dl=8, d2r=10, rr=15)


def list_env():
    out = []
    out += [("z", ZERO_BLK, 0x400 // 4)]
    chw = []
    for ch, krs, oct_ in ((ENV_CH[0], 15, 0), (ENV_CH[1], 0, -2)):
        regs, w0 = chan_regs(ch, ZERO_BLK, 0, 0x100, krs=krs, oct_=oct_, **ENV)
        out += [("w", r, v) for r, v in regs]
        chw.append((ch, w0))
    return out, chw


# (OCT, FNS, measuring time in ms): CA must stay below LEA (0xFFF0)
RATE_SETTINGS = [(0, 0x000, 1000), (0, 0x200, 800), (-1, 0x000, 1000), (1, 0x000, 500),
                 (-3, 0x155, 1000), (0, 0x3FF, 600), (2, 0x000, 300)]


def rate_nominal_x100(oct_, fns):
    return round(44100 * (1024 + fns) / 1024 * 2.0 ** oct_ * 100)


# ----------------------------------------------------------------------------
# emitters
# ----------------------------------------------------------------------------
def fx(b):
    return f"0x{b:08X}"


def emit_cmds(name, cmds):
    codes = {"w": 0, "m": 1, "z": 2, "k": 3, "t": 4, "s": 5}
    lines = [f"    .align 4", f"{name}:"]
    for op, a, v in cmds:
        lines.append(f"    .long 0x{(codes[op] << 24) | a:08X}, 0x{v & 0xFFFFFFFF:08X}")
    lines.append("    .long 0x7F000000, 0")
    return lines


def script_cmds(cmds):
    out = []
    for op, a, v in cmds:
        out.append(f"{op} {a:x} {v & 0xFFFFFFFF:x}")
    return out


def emit_data(gen_dir):
    cases, mtx = fpu_cases()
    L = ["! generated by probe2_gen.py: do not edit", ""]
    # FPU records (64 bytes): op, fpscr, in[8], exp[4], valid mask, name[4]
    L += ["    .align 4", "fpu_mtx:"]
    L += [f"    .long {fx(rnd(x, RN))}" for x in mtx]
    L += ["fpu_cases:"]
    for c in cases:
        op = {"FIPR": 0, "FTRV": 1, "FMAC": 2}[c["op"]]
        ins = list(c["a"]) + (list(c["b"]) if c["b"] else [Fraction(0)] * 4)
        if c["op"] == "FTRV":
            ins = list(c["b"]) + [Fraction(0)] * 4
        words = [fx(rnd(x, RN)) for x in ins]
        if c["op"] == "FTRV":
            words[4] = str(c["comp"])
        exp = c["exp"]
        mask = sum(1 << i for i, e in enumerate(exp) if e is not None)
        L.append(f"    .long {op}, 0x{0x00040000 | c['mode']:08X}")
        L.append("    .long " + ", ".join(words))
        L.append("    .long " + ", ".join(fx(e or 0) for e in exp) + f", {mask}")
        L.append(f'    .ascii "{c["op"]}"')
    L += ["fpu_cases_end:", f"    .equ FPU_NCASES, {len(cases)}"]
    # FSCA: angle, exact sin, exact cos
    L += ["    .align 4", "fsca_cases:"]
    for a in FSCA_ANGLES:
        L.append(f"    .long 0x{a:08X}, {fx(exact_sin_bits(a))}, {fx(exact_sin_bits((a + 0x4000) & 0xFFFF))}")
    L += [f"    .equ FSCA_N, {len(FSCA_ANGLES)}"]
    L += ["fsrra_cases:"]
    for x in FSRRA_INPUTS:
        L.append(f"    .long {fx(f2b(x))}, {fx(exact_rsqrt_bits(f2b_val(x)))}")
    L += [f"    .equ FSRRA_N, {len(FSRRA_INPUTS)}"]
    # AICA lists
    L += emit_cmds("aica_init_list", list_init())
    L += emit_cmds("dsp_main_list", list_dsp_main())
    L += emit_cmds("dsp_quirk_list", list_dsp_quirk())
    L += emit_cmds("dsp_end_list", list_dsp_end())
    env, chw = list_env()
    L += emit_cmds("env_setup_list", env)
    L += emit_cmds("env_on_list", key(chw, True))
    L += emit_cmds("env_off_list", key(chw, False))
    L += [f"    .equ ENV_CH_A, {ENV_CH[0]}", f"    .equ ENV_CH_B, {ENV_CH[1]}",
          f"    .equ ENV_INTERVAL_TK, {ENV_INTERVAL_MS * 12500}",
          f"    .equ ENV_INTERVAL_MS, {ENV_INTERVAL_MS}",
          f"    .equ ENV_N, {ENV_SAMPLES}", f"    .equ ENV_KEYOFF, {ENV_KEYOFF_INDEX}"]
    # rate test: channel setup, then per setting: pitch register value, ticks, nominal x100
    regs, w0 = chan_regs(RATE_CH, ZERO_BLK, 0, 0xFFF0)
    L += emit_cmds("rate_setup_list", [("z", ZERO_BLK, 0x20000 // 4)] + [("w", r, v) for r, v in regs])
    L += [f"    .equ RATE_CH, {RATE_CH}", f"    .equ RATE_W0, 0x{w0:04X}", "    .align 4", "rate_cases:"]
    for oct_, fns, ms in RATE_SETTINGS:
        L.append(f"    .long {oct_ & 0xFFFFFFFF}, 0x{((oct_ & 15) << 11) | fns:04X}, {ms * 12500}, "
                 f"{rate_nominal_x100(oct_, fns)}")
    L += [f"    .equ RATE_N, {len(RATE_SETTINGS)}"]
    # DSP result rows: kind | address, name (12 chars)
    L += ["    .align 4", "dsp_rows:"]
    for kind, addr, nm in result_rows():
        L.append(f"    .long 0x{(kind << 24) | addr:08X}")
        L.append(f'    .ascii "{nm[:12].ljust(12)}"')
    L += [f"    .equ DSP_NROWS, {len(result_rows())}", f"    .equ DSP_MARK, 0x{MARK:04X}"]
    L += [f"    .equ DSP_SCAN_N, {len(SCAN)}"]
    os.makedirs(gen_dir, exist_ok=True)
    with open(os.path.join(gen_dir, "probe2_data.s"), "w", newline="\n") as f:
        f.write("\n".join(L) + "\n")
    # harness script
    S = ["# generated by probe2_gen.py: AICA command lists for harness/dsp_expect.c"]
    for cmds in (list_init(), list_dsp_main()):
        S += script_cmds(cmds)
    S += script_cmds(list_dsp_quirk())
    for kind, addr, nm in result_rows():
        S.append(f"r {kind} {addr:x}")
    with open(os.path.join(gen_dir, "dsp_script.txt"), "w", newline="\n") as f:
        f.write("\n".join(S) + "\n")
    return cases


def f2b_val(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def write_expect(gen_dir, harness_out):
    """harness output -> dsp_expect.s (one .long per result row, in order)"""
    vals = []
    for line in harness_out.splitlines():
        if line.startswith("R "):
            vals.append(int(line.split()[3], 16))
    rows = result_rows()
    if len(vals) != len(rows):
        raise SystemExit(f"dsp_expect: {len(vals)} values for {len(rows)} rows")
    L = ["! generated by probe2_gen.py from harness/dsp_expect.c (our AICA model)", "    .align 4",
         "dsp_expect:"]
    L += [f"    .long 0x{v:08X}" for v in vals]
    with open(os.path.join(gen_dir, "dsp_expect.s"), "w", newline="\n") as f:
        f.write("\n".join(L) + "\n")
    return vals


def print_table():
    cases, _ = fpu_cases()
    print("FPU cases (hex results expected under each hypothesis; S = our runtime)")
    for i, c in enumerate(cases):
        exp = " ".join(("--------" if e is None else f"{e:08X}") for e in c["exp"])
        ins = ", ".join(f"{rnd(x, RN):08X}" for x in c["a"])
        extra = f" comp {c['comp']}" if c["op"] == "FTRV" else ""
        print(f"{i:2d} {c['op']} {'RN' if c['mode'] == RN else 'RZ'}  E S P F = {exp}   a=[{ins}]{extra}")
        if c["b"] and c["op"] == "FIPR":
            print("            b=[" + ", ".join(f"{rnd(x, RN):08X}" for x in c["b"]) + "]")
    print("\nFSCA (angle: exact sin / cos; our runtime sin / cos)")
    for a in FSCA_ANGLES:
        rs, rc = runtime_fsca(a)
        print(f"  {a:05X}: {exact_sin_bits(a):08X} {exact_sin_bits((a + 0x4000) & 0xFFFF):08X}"
              f"   ours {rs:08X} {rc:08X}")
    print("\nFSRRA (input: exact; our runtime)")
    for x in FSRRA_INPUTS:
        print(f"  {f2b(x):08X} ({x}): {exact_rsqrt_bits(f2b_val(x)):08X}   ours {runtime_fsrra(f2b_val(x)):08X}")
    print(f"\nDSP: P1 {PROG_MAIN.s} steps, {len(PROG_MAIN.madrs)} MADRS; P2 {len(PROG_QUIRK.madrs)} MADRS")
    for kind, addr, nm in result_rows():
        print(f"  {nm:12s} kind {kind} at {addr:06X}")


if __name__ == "__main__":
    if "--table" in sys.argv:
        print_table()
    else:
        out = sys.argv[1] if len(sys.argv) > 1 else "gen"
        emit_data(out)
