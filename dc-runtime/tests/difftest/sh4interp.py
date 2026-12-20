"""Independent reference SH-4 interpreter (straight-line code only).

Written from the SH-4 software manual semantics, deliberately without
looking at recomp/emit.py.  Executes from an image until an `rts` and its
delay slot have run.  Only the instruction decoder (recomp/sh4/decode.py) is
shared with the translator.

Anything whose result is undefined, implementation specific or not modelled
by the harness (NaN results, denormals, PR-dependent illegal forms, memory
outside the scratch window, ...) raises UB / MemFault so that the generator
can reject the test case.
"""
import math
import os
import struct
import sys
from fractions import Fraction

from sh4.decode import decode

# FIPR/FTRV/FSCA/FSRRA: the bit-exact SH-4 model (MIT, S. K. Mitsis Poiitidis;
# verified on a real Dreamcast by its author and against our probe disc 2
# rows), Python port in third_party/sh4_fpu_approx
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__)))), "third_party", "sh4_fpu_approx"))
import sh4_fpu_approx as fpu_model  # noqa: E402

M32 = 0xFFFFFFFF

# ---- scratch RAM window --------------------------------------------------
WIN_OFF = 0x800000          # offset in the 16 MiB main RAM
WIN_SIZE = 0x1000


class UB(Exception):
    """Undefined / unmodelled behaviour: reject the test case."""


class MemFault(Exception):
    def __init__(self, addr, size):
        super().__init__(f"access 0x{addr:08x}/{size}")
        self.addr, self.size = addr, size


# ---- state ---------------------------------------------------------------
# (name, count) in serialisation order; every element is a uint32
FIELDS = [
    ("r", 16), ("rbank", 8), ("t", 1), ("s", 1), ("q", 1), ("m", 1),
    ("sr_rest", 1), ("gbr", 1), ("vbr", 1), ("ssr", 1), ("spc", 1),
    ("sgr", 1), ("dbr", 1), ("mach", 1), ("macl", 1), ("pr", 1),
    ("fpscr", 1), ("fpul", 1), ("fr", 16), ("xf", 16),
]
NWORDS = sum(c for _, c in FIELDS)

SR_MASK = 0x700083F3        # MD RB BL FD M Q IMASK S T
FPSCR_MASK = 0x003FFFFF
FPSCR_PR = 0x00080000
FPSCR_SZ = 0x00100000
FPSCR_FR = 0x00200000


class State:
    def __init__(self):
        self.r = [0] * 16
        self.rbank = [0] * 8
        self.t = self.s = self.q = self.m = 0
        self.sr_rest = 0x400000F0
        self.gbr = self.vbr = self.ssr = self.spc = self.sgr = self.dbr = 0
        self.mach = self.macl = self.pr = 0
        self.fpscr = 0
        self.fpul = 0
        self.fr = [0] * 16          # current bank, raw bits
        self.xf = [0] * 16          # other bank
        self.win = bytearray(WIN_SIZE)

    def copy(self):
        s = State()
        for name, cnt in FIELDS:
            v = getattr(self, name)
            setattr(s, name, list(v) if cnt > 1 else v)
        s.win = bytearray(self.win)
        return s

    def words(self):
        out = []
        for name, cnt in FIELDS:
            v = getattr(self, name)
            out.extend(v if cnt > 1 else [v])
        return [x & M32 for x in out]

    @classmethod
    def from_words(cls, w, win=None):
        s = cls()
        i = 0
        for name, cnt in FIELDS:
            if cnt > 1:
                setattr(s, name, list(w[i:i + cnt]))
            else:
                setattr(s, name, w[i])
            i += cnt
        if win is not None:
            s.win = bytearray(win)
        return s

    def pack(self):
        return struct.pack(f"<{NWORDS}I", *self.words()) + bytes(self.win)


def field_names():
    out = []
    for name, cnt in FIELDS:
        out.extend([f"{name}[{i}]" for i in range(cnt)] if cnt > 1 else [name])
    return out


# ---- float helpers -------------------------------------------------------
def u2f(u):
    return struct.unpack("<f", struct.pack("<I", u & M32))[0]


def f2u(f):
    """Round a Python (double) value to binary32 (round to nearest even)."""
    try:
        return struct.unpack("<I", struct.pack("<f", f))[0]
    except OverflowError:
        return 0x7F800000 if f > 0 else 0xFF800000


def u2d(hi, lo):
    return struct.unpack("<d", struct.pack("<Q", ((hi & M32) << 32) | (lo & M32)))[0]


def d2u(d):
    v = struct.unpack("<Q", struct.pack("<d", d))[0]
    return v >> 32, v & M32


def chk_in_f(u):
    """Reject NaN and denormal single operands."""
    e = (u >> 23) & 0xFF
    if e == 0xFF and (u & 0x7FFFFF):
        raise UB("NaN operand")
    if e == 0 and (u & 0x7FFFFF):
        raise UB("denormal operand")


def chk_out_f(u):
    chk_in_f(u)


def chk_in_d(hi, lo):
    e = (hi >> 20) & 0x7FF
    mant = ((hi & 0xFFFFF) << 32) | lo
    if e == 0x7FF and mant:
        raise UB("NaN operand (double)")
    if e == 0 and mant:
        raise UB("denormal operand (double)")


def s32(x):
    x &= M32
    return x - (1 << 32) if x & 0x80000000 else x


def s16(x):
    x &= 0xFFFF
    return x - 0x10000 if x & 0x8000 else x


def s8(x):
    x &= 0xFF
    return x - 0x100 if x & 0x80 else x


def _round_bin(q, rz, mbits, emin, emax):
    """Exact nonzero rational -> (sign, biased exponent field, mantissa field)
    of a binary format with mbits stored mantissa bits: round to nearest even
    (FPSCR.RM = 0) or toward zero (RM = 1).  Results in the denormal range are
    UB here (the harness rejects them).  Overflow: infinity (RN) or the
    largest finite value (RZ), as IEEE 754 says."""
    neg = q < 0
    a = abs(q)
    e = a.numerator.bit_length() - a.denominator.bit_length()
    if Fraction(2) ** e > a:
        e -= 1
    if Fraction(2) ** (e + 1) <= a:
        e += 1
    if e < emin:
        raise UB("denormal result")
    scaled = a / Fraction(2) ** (e - mbits)
    m = scaled.numerator // scaled.denominator
    rem = scaled - m
    if not rz and (rem > Fraction(1, 2) or (rem == Fraction(1, 2) and m & 1)):
        m += 1
    if m == 1 << (mbits + 1):
        m >>= 1
        e += 1
    if e > emax:
        return neg, None, None   # overflow
    return neg, e, m & ((1 << mbits) - 1)


def round_f32(q, rz=False):
    """Exact rational -> binary32 bits (RN, or RZ with rz)."""
    if q == 0:
        return 0
    neg, e, m = _round_bin(q, rz, 23, -126, 127)
    sign = 0x80000000 if neg else 0
    if e is None:
        return sign | (0x7F7FFFFF if rz else 0x7F800000)
    return sign | ((e + 127) << 23) | m


def round_f64(q, rz=False):
    """Exact rational -> binary64 bits as (hi, lo) (RN, or RZ with rz)."""
    if q == 0:
        return 0, 0
    neg, e, m = _round_bin(q, rz, 52, -1022, 1023)
    sign = 1 << 63 if neg else 0
    if e is None:
        v = sign | (0x7FEFFFFFFFFFFFFF if rz else 0x7FF0000000000000)
    else:
        v = sign | ((e + 1023) << 52) | m
    return (v >> 32) & M32, v & M32


def sqrt_trunc(x, mbits):
    """sqrt of a positive rational, truncated to mbits+1 significant bits (exact Fraction)"""
    # k: sqrt(x * 4**k) in [2**mbits, 2**(mbits+1))
    k = (2 * mbits + 2 - (x.numerator.bit_length() - x.denominator.bit_length())) // 2
    while True:
        y = x * Fraction(4) ** k if k >= 0 else x / Fraction(4) ** (-k)
        m = math.isqrt(y.numerator // y.denominator)
        if m >= 1 << (mbits + 1):
            k -= 1
        elif m < 1 << mbits:
            k += 1
        else:
            return Fraction(m) / Fraction(2) ** k if k >= 0 else Fraction(m) * Fraction(2) ** (-k)


def sh4_inner(mul, rec, dn, rz=False):
    """FIPR/FTRV inner product, bits in and out: the hardware model in the
    current rounding mode.  mul: FIPR's FVm / FTRV's
    vector; rec: FIPR's FVn / an FTRV matrix row (the Booth-recoded operands).
    Two products of infinities with the same sign take product 0's sign and
    an exact zero sum is +0, as on hardware."""
    u = fpu_model.dot(mul, rec, int(rz), dn)[0]
    if u == fpu_model.QNAN:
        raise UB("NaN result")
    return u


def fdivide(a, b):
    if b == 0.0:
        if a == 0.0 or math.isnan(a):
            raise UB("0/0")
        neg = (math.copysign(1, a) < 0) != (math.copysign(1, b) < 0)
        return -math.inf if neg else math.inf
    return a / b


# ---- interpreter ---------------------------------------------------------
class Interp:
    def __init__(self, image, base, state):
        self.img = image
        self.base = base
        self.st = state
        self.accesses = []      # (addr, size, 'r'/'w')
        self.trace = []

    # memory ---------------------------------------------------------------
    def _off(self, a, size):
        a &= M32
        if a % size:
            raise UB(f"misaligned access 0x{a:08x}/{size}")
        # area 3 main RAM, any of P0/P1/P2/P3 (not P4), 16 MiB mirrored
        if not ((a & 0x1C000000) == 0x0C000000 and a < 0xE0000000):
            raise MemFault(a, size)
        off = (a & 0x00FFFFFF) - WIN_OFF
        if off < 0 or off + size > WIN_SIZE:
            raise MemFault(a, size)
        return off

    def rd(self, a, size):
        o = self._off(a, size)
        self.accesses.append((a & M32, size, "r"))
        return int.from_bytes(self.st.win[o:o + size], "little")

    def wr(self, a, size, v):
        o = self._off(a, size)
        self.accesses.append((a & M32, size, "w"))
        self.st.win[o:o + size] = (v & ((1 << (8 * size)) - 1)).to_bytes(size, "little")

    def img16(self, a):
        o = a - self.base
        if o < 0 or o + 2 > len(self.img):
            raise UB("pc-relative read outside image")
        return struct.unpack_from("<H", self.img, o)[0]

    def img32(self, a):
        o = a - self.base
        if o < 0 or o + 4 > len(self.img):
            raise UB("pc-relative read outside image")
        return struct.unpack_from("<I", self.img, o)[0]

    # SR / FPSCR -------------------------------------------------------------
    def get_sr(self):
        s = self.st
        return s.sr_rest | s.t | (s.s << 1) | (s.q << 8) | (s.m << 9)

    def set_sr(self, v):
        s = self.st
        v &= SR_MASK
        if v & 0x00008000:
            raise UB("SR.FD set")
        old_rb = s.sr_rest & 0x20000000
        new_rb = v & 0x20000000
        if not (v & 0x40000000) and new_rb:
            pass
        if not (v & 0x40000000):
            raise UB("user mode")
        if old_rb != new_rb:
            s.r[0:8], s.rbank[0:8] = s.rbank[0:8], s.r[0:8]
        s.t = v & 1
        s.s = (v >> 1) & 1
        s.q = (v >> 8) & 1
        s.m = (v >> 9) & 1
        s.sr_rest = v & ~0x303 & M32

    def set_fpscr(self, v):
        s = self.st
        v &= FPSCR_MASK
        if v & 0x2:
            raise UB("FPSCR.RM 2/3 (reserved) not modelled")
        if v & 0x3F000 or v & 0xF80:
            raise UB("cause/enable bits not modelled")
        if (v ^ s.fpscr) & FPSCR_FR:
            s.fr, s.xf = s.xf, s.fr
        s.fpscr = v

    @property
    def pr(self):
        return bool(self.st.fpscr & FPSCR_PR)

    @property
    def dn(self):
        return (self.st.fpscr >> 18) & 1

    @property
    def rz(self):
        """FPSCR.RM = 1: round toward zero (the game's default mode)"""
        return self.st.fpscr & 3 == 1

    def setf_bits(self, n, u):
        chk_out_f(u)
        self.st.fr[n] = u

    def setd_bits(self, n, hi, lo):
        if n & 1:
            raise UB("odd DR register")
        chk_in_d(hi, lo)
        self.st.fr[n], self.st.fr[n + 1] = hi, lo

    def set_rounded(self, n, q, fallback):
        """an exact result q (Fraction), rounded in the current mode, into FRn
        (PR=0) or DRn (PR=1); fallback: the Python float result, used for an
        exact zero (its sign) and for infinite operands"""
        if q is None or q == 0:
            if self.pr:
                self.setd(n, fallback)
            else:
                self.setf(n, fallback)
        elif self.pr:
            self.setd_bits(n, *round_f64(q, self.rz))
        else:
            self.setf_bits(n, round_f32(q, self.rz))

    @property
    def sz(self):
        return bool(self.st.fpscr & FPSCR_SZ)

    # float register access --------------------------------------------------
    def frf(self, n):
        u = self.st.fr[n]
        chk_in_f(u)
        return u2f(u)

    def setf(self, n, x):
        if isinstance(x, float) and math.isnan(x):
            raise UB("NaN result")
        u = f2u(x)
        chk_out_f(u)
        self.st.fr[n] = u

    def drf(self, n):
        if n & 1:
            raise UB("odd DR register")
        hi, lo = self.st.fr[n], self.st.fr[n + 1]
        chk_in_d(hi, lo)
        return u2d(hi, lo)

    def setd(self, n, x):
        if n & 1:
            raise UB("odd DR register")
        if math.isnan(x):
            raise UB("NaN result")
        hi, lo = d2u(x)
        chk_in_d(hi, lo)
        self.st.fr[n], self.st.fr[n + 1] = hi, lo

    def pair(self, r):
        """SZ=1 register specifier: even = DRr (fr), odd = XD(r-1) (xf)."""
        if r & 1:
            return self.st.xf, r & ~1
        return self.st.fr, r

    def need_pr0(self, what):
        if self.pr:
            raise UB(f"{what} with PR=1")

    # main loop ----------------------------------------------------------------
    def run(self, max_insns=64):
        pc = self.base
        for _ in range(max_insns):
            op = self.img16(pc)
            i = decode(op)
            if i is None:
                raise UB("illegal opcode")
            if i.name == "rts":
                slot = decode(self.img16(pc + 2))
                if slot is None or slot.delayed or "X" in slot.flags:
                    raise UB("illegal slot")
                if slot.name in ("movl_pc", "movw_pc", "mova", "ldc_sr", "ldcl_sr"):
                    raise UB("pc-relative / sr write in delay slot not tested")
                self.trace.append((pc, i))
                self.trace.append((pc + 2, slot))
                self.exec(slot, pc + 2)
                return
            if i.delayed or i.ends_block or i.is_call:
                raise UB("branch")
            self.trace.append((pc, i))
            self.exec(i, pc)
            pc += 2
        raise UB("no rts")

    # instruction semantics ------------------------------------------------------
    def exec(self, i, pc):
        s = self.st
        R = s.r
        n, m, imm = i.n, i.m, i.imm
        nm = i.name

        def setT(c):
            s.t = 1 if c else 0

        # ---------------- data movement ----------------
        if nm == "nop":
            pass
        elif nm == "mov":
            R[n] = R[m]
        elif nm == "mov_imm":
            R[n] = i.simm8 & M32
        elif nm == "movw_pc":
            R[n] = s16(self.img16(pc + 4 + imm * 2)) & M32
        elif nm == "movl_pc":
            R[n] = self.img32((pc & ~3) + 4 + imm * 4)
        elif nm == "mova":
            R[0] = ((pc & ~3) + 4 + imm * 4) & M32
        elif nm == "movt":
            R[n] = s.t
        # stores
        elif nm == "movb_s":
            self.wr(R[n], 1, R[m])
        elif nm == "movw_s":
            self.wr(R[n], 2, R[m])
        elif nm == "movl_s":
            self.wr(R[n], 4, R[m])
        elif nm in ("movb_s_dec", "movw_s_dec", "movl_s_dec"):
            sz = {"b": 1, "w": 2, "l": 4}[nm[3]]
            v = R[m]                         # value before the decrement (n==m)
            a = (R[n] - sz) & M32
            self.wr(a, sz, v)
            R[n] = a
        elif nm in ("movb_s_r0", "movw_s_r0", "movl_s_r0"):
            sz = {"b": 1, "w": 2, "l": 4}[nm[3]]
            self.wr(R[0] + R[n], sz, R[m])
        elif nm == "movl_s_disp":
            self.wr(R[n] + imm * 4, 4, R[m])
        elif nm == "movb_s_disp":
            self.wr(R[n] + imm, 1, R[0])
        elif nm == "movw_s_disp":
            self.wr(R[n] + imm * 2, 2, R[0])
        elif nm == "movb_s_gbr":
            self.wr(s.gbr + imm, 1, R[0])
        elif nm == "movw_s_gbr":
            self.wr(s.gbr + imm * 2, 2, R[0])
        elif nm == "movl_s_gbr":
            self.wr(s.gbr + imm * 4, 4, R[0])
        elif nm == "movca_l":
            self.wr(R[n], 4, R[0])
        # loads
        elif nm == "movb_l":
            R[n] = s8(self.rd(R[m], 1)) & M32
        elif nm == "movw_l":
            R[n] = s16(self.rd(R[m], 2)) & M32
        elif nm == "movl_l":
            R[n] = self.rd(R[m], 4)
        elif nm in ("movb_l_inc", "movw_l_inc", "movl_l_inc"):
            sz = {"b": 1, "w": 2, "l": 4}[nm[3]]
            v = self.rd(R[m], sz)
            if sz == 1:
                v = s8(v) & M32
            elif sz == 2:
                v = s16(v) & M32
            if n != m:
                R[m] = (R[m] + sz) & M32
            R[n] = v
        elif nm in ("movb_l_r0", "movw_l_r0", "movl_l_r0"):
            sz = {"b": 1, "w": 2, "l": 4}[nm[3]]
            v = self.rd(R[0] + R[m], sz)
            R[n] = (s8(v) if sz == 1 else s16(v) if sz == 2 else v) & M32
        elif nm == "movl_l_disp":
            R[n] = self.rd(R[m] + imm * 4, 4)
        elif nm == "movb_l_disp":
            R[0] = s8(self.rd(R[m] + imm, 1)) & M32
        elif nm == "movw_l_disp":
            R[0] = s16(self.rd(R[m] + imm * 2, 2)) & M32
        elif nm == "movb_l_gbr":
            R[0] = s8(self.rd(s.gbr + imm, 1)) & M32
        elif nm == "movw_l_gbr":
            R[0] = s16(self.rd(s.gbr + imm * 2, 2)) & M32
        elif nm == "movl_l_gbr":
            R[0] = self.rd(s.gbr + imm * 4, 4)
        elif nm == "swap_b":
            v = R[m]
            R[n] = (v & 0xFFFF0000) | ((v & 0xFF) << 8) | ((v >> 8) & 0xFF)
        elif nm == "swap_w":
            v = R[m]
            R[n] = ((v << 16) | (v >> 16)) & M32
        elif nm == "xtrct":
            R[n] = ((R[m] << 16) | (R[n] >> 16)) & M32
        elif nm == "extu_b":
            R[n] = R[m] & 0xFF
        elif nm == "extu_w":
            R[n] = R[m] & 0xFFFF
        elif nm == "exts_b":
            R[n] = s8(R[m]) & M32
        elif nm == "exts_w":
            R[n] = s16(R[m]) & M32

        # ---------------- arithmetic ----------------
        elif nm == "add":
            R[n] = (R[n] + R[m]) & M32
        elif nm == "add_imm":
            R[n] = (R[n] + i.simm8) & M32
        elif nm == "addc":
            tmp1 = (R[n] + R[m]) & M32
            tmp0 = R[n]
            R[n] = (tmp1 + s.t) & M32
            setT(tmp0 > tmp1 or tmp1 > R[n])
        elif nm == "addv":
            a, b = s32(R[n]), s32(R[m])
            r = a + b
            R[n] = r & M32
            setT(r > 0x7FFFFFFF or r < -0x80000000)
        elif nm == "sub":
            R[n] = (R[n] - R[m]) & M32
        elif nm == "subc":
            tmp1 = (R[n] - R[m]) & M32
            tmp0 = R[n]
            R[n] = (tmp1 - s.t) & M32
            setT(tmp0 < tmp1 or tmp1 < R[n])
        elif nm == "subv":
            a, b = s32(R[n]), s32(R[m])
            r = a - b
            R[n] = r & M32
            setT(r > 0x7FFFFFFF or r < -0x80000000)
        elif nm == "neg":
            R[n] = (-R[m]) & M32
        elif nm == "negc":
            temp = (0 - R[m]) & M32
            res = (temp - s.t) & M32
            R[n] = res
            setT(0 < temp or temp < res)
        elif nm == "dt":
            R[n] = (R[n] - 1) & M32
            setT(R[n] == 0)
        elif nm == "cmp_eq":
            setT(R[n] == R[m])
        elif nm == "cmp_eq_imm":
            setT(R[0] == (i.simm8 & M32))
        elif nm == "cmp_hs":
            setT(R[n] >= R[m])
        elif nm == "cmp_hi":
            setT(R[n] > R[m])
        elif nm == "cmp_ge":
            setT(s32(R[n]) >= s32(R[m]))
        elif nm == "cmp_gt":
            setT(s32(R[n]) > s32(R[m]))
        elif nm == "cmp_pz":
            setT(s32(R[n]) >= 0)
        elif nm == "cmp_pl":
            setT(s32(R[n]) > 0)
        elif nm == "cmp_str":
            x = R[n] ^ R[m]
            setT(any(((x >> sh) & 0xFF) == 0 for sh in (0, 8, 16, 24)))
        elif nm == "div0u":
            s.m = s.q = s.t = 0
        elif nm == "div0s":
            s.q = R[n] >> 31
            s.m = R[m] >> 31
            s.t = s.q ^ s.m
        elif nm == "div1":
            self.div1(n, m)
        elif nm == "dmuls_l":
            p = (s32(R[n]) * s32(R[m])) & 0xFFFFFFFFFFFFFFFF
            s.mach, s.macl = p >> 32, p & M32
        elif nm == "dmulu_l":
            p = R[n] * R[m]
            s.mach, s.macl = p >> 32, p & M32
        elif nm == "mul_l":
            s.macl = (R[n] * R[m]) & M32
        elif nm == "muls_w":
            s.macl = (s16(R[n]) * s16(R[m])) & M32
        elif nm == "mulu_w":
            s.macl = ((R[n] & 0xFFFF) * (R[m] & 0xFFFF)) & M32
        elif nm == "mac_l":
            a = s32(self.rd(R[n], 4))
            R[n] = (R[n] + 4) & M32
            b = s32(self.rd(R[m], 4))
            R[m] = (R[m] + 4) & M32
            mac = (s.mach << 32) | s.macl
            if mac & (1 << 63):
                mac -= 1 << 64
            res = mac + a * b
            if s.s and not (-(1 << 47) <= mac < (1 << 47)):
                # S=1 with a MAC that is not a sign-extended 48-bit value:
                # implementation defined (48-bit adder vs. full 64-bit sum)
                raise UB("mac.l S=1 with MAC outside 48-bit range")
            if s.s:
                res = max(-(1 << 47), min((1 << 47) - 1, res))
            res &= 0xFFFFFFFFFFFFFFFF
            s.mach, s.macl = res >> 32, res & M32
        elif nm == "mac_w":
            a = s16(self.rd(R[n], 2))
            R[n] = (R[n] + 2) & M32
            b = s16(self.rd(R[m], 2))
            R[m] = (R[m] + 2) & M32
            p = a * b
            if s.s:
                r = s32(s.macl) + p
                r = max(-0x80000000, min(0x7FFFFFFF, r))
                s.macl = r & M32        # MACH unchanged (manual's C model)
            else:
                mac = (s.mach << 32) | s.macl
                res = (mac + p) & 0xFFFFFFFFFFFFFFFF
                s.mach, s.macl = res >> 32, res & M32

        # ---------------- logic ----------------
        elif nm == "and":
            R[n] &= R[m]
        elif nm == "and_imm":
            R[0] &= imm
        elif nm == "andb_gbr":
            a = (R[0] + s.gbr) & M32
            self.wr(a, 1, self.rd(a, 1) & imm)
        elif nm == "or":
            R[n] |= R[m]
        elif nm == "or_imm":
            R[0] |= imm
        elif nm == "orb_gbr":
            a = (R[0] + s.gbr) & M32
            self.wr(a, 1, self.rd(a, 1) | imm)
        elif nm == "xor":
            R[n] ^= R[m]
        elif nm == "xor_imm":
            R[0] ^= imm
        elif nm == "xorb_gbr":
            a = (R[0] + s.gbr) & M32
            self.wr(a, 1, self.rd(a, 1) ^ imm)
        elif nm == "not":
            R[n] = (~R[m]) & M32
        elif nm == "tst":
            setT((R[n] & R[m]) == 0)
        elif nm == "tst_imm":
            setT((R[0] & imm) == 0)
        elif nm == "tstb_gbr":
            setT((self.rd((R[0] + s.gbr) & M32, 1) & imm) == 0)
        elif nm == "tas_b":
            v = self.rd(R[n], 1)
            setT(v == 0)
            self.wr(R[n], 1, v | 0x80)

        # ---------------- shifts ----------------
        elif nm == "rotl":
            v = R[n]
            s.t = v >> 31
            R[n] = ((v << 1) | s.t) & M32
        elif nm == "rotr":
            v = R[n]
            s.t = v & 1
            R[n] = (v >> 1) | (s.t << 31)
        elif nm == "rotcl":
            v = R[n]
            R[n] = ((v << 1) | s.t) & M32
            s.t = v >> 31
        elif nm == "rotcr":
            v = R[n]
            R[n] = (v >> 1) | (s.t << 31)
            s.t = v & 1
        elif nm in ("shal", "shll"):
            v = R[n]
            s.t = v >> 31
            R[n] = (v << 1) & M32
        elif nm == "shar":
            v = R[n]
            s.t = v & 1
            R[n] = (s32(v) >> 1) & M32
        elif nm == "shlr":
            v = R[n]
            s.t = v & 1
            R[n] = v >> 1
        elif nm == "shll2":
            R[n] = (R[n] << 2) & M32
        elif nm == "shll8":
            R[n] = (R[n] << 8) & M32
        elif nm == "shll16":
            R[n] = (R[n] << 16) & M32
        elif nm == "shlr2":
            R[n] >>= 2
        elif nm == "shlr8":
            R[n] >>= 8
        elif nm == "shlr16":
            R[n] >>= 16
        elif nm == "shad":
            sh = R[m]
            if not (sh & 0x80000000):
                R[n] = (R[n] << (sh & 31)) & M32
            elif (sh & 31) == 0:
                R[n] = 0xFFFFFFFF if R[n] & 0x80000000 else 0
            else:
                R[n] = (s32(R[n]) >> (32 - (sh & 31))) & M32
        elif nm == "shld":
            sh = R[m]
            if not (sh & 0x80000000):
                R[n] = (R[n] << (sh & 31)) & M32
            elif (sh & 31) == 0:
                R[n] = 0
            else:
                R[n] = R[n] >> (32 - (sh & 31))

        # ---------------- system / T ----------------
        elif nm == "clrt":
            s.t = 0
        elif nm == "sett":
            s.t = 1
        elif nm == "clrs":
            s.s = 0
        elif nm == "sets":
            s.s = 1
        elif nm == "clrmac":
            s.mach = s.macl = 0
        # sts / lds
        elif nm.startswith("sts_") or nm.startswith("stsl_") or \
                nm.startswith("stc_") or nm.startswith("stcl_"):
            reg = nm.split("_", 1)[1]
            if reg == "bank":
                v = s.rbank[m]
            elif reg == "sr":
                v = self.get_sr()
            else:
                v = getattr(s, reg)
            if nm.startswith("sts_") or nm.startswith("stc_"):
                R[n] = v
            else:
                a = (R[n] - 4) & M32
                self.wr(a, 4, v)
                R[n] = a
        elif nm.startswith("lds_") or nm.startswith("ldsl_") or \
                nm.startswith("ldc_") or nm.startswith("ldcl_"):
            reg = nm.split("_", 1)[1]
            # decoder names the source register field 'n' for these
            if nm.startswith("lds_") or nm.startswith("ldc_"):
                v = R[n]
            else:
                v = self.rd(R[n], 4)
                R[n] = (R[n] + 4) & M32
            if reg == "bank":
                s.rbank[m] = v
            elif reg == "sr":
                self.set_sr(v)
            elif reg == "fpscr":
                self.set_fpscr(v)
            else:
                setattr(s, reg, v)

        # ---------------- FPU ----------------
        elif nm == "fschg":
            self.need_pr0("fschg")
            s.fpscr ^= FPSCR_SZ
        elif nm == "frchg":
            self.need_pr0("frchg")
            s.fpscr ^= FPSCR_FR
            s.fr, s.xf = s.xf, s.fr
        elif nm in ("fmov", "fmov_l", "fmov_l_inc", "fmov_l_r0",
                    "fmov_s", "fmov_s_dec", "fmov_s_r0"):
            self.fmov(nm, n, m)
        elif nm == "fldi0":
            self.need_pr0("fldi0")
            s.fr[n] = 0
        elif nm == "fldi1":
            self.need_pr0("fldi1")
            s.fr[n] = 0x3F800000
        elif nm == "flds":
            s.fpul = s.fr[m]
        elif nm == "fsts":
            s.fr[n] = s.fpul
        elif nm == "fneg":
            if self.pr and n & 1:
                raise UB("odd DR")
            s.fr[n] ^= 0x80000000
        elif nm == "fabs":
            if self.pr and n & 1:
                raise UB("odd DR")
            s.fr[n] &= 0x7FFFFFFF
        elif nm in ("fadd", "fsub", "fmul", "fdiv"):
            if self.pr:
                a, b = self.drf(n), self.drf(m)
            else:
                a, b = self.frf(n), self.frf(m)
            r = self.arith(nm, a, b)
            if not self.rz:
                if self.pr:
                    self.setd(n, r)
                else:
                    self.setf(n, r)
            else:
                q = None
                if not any(math.isinf(v) for v in (a, b)) and not (nm == "fdiv" and b == 0.0):
                    fa, fb = Fraction(a), Fraction(b)
                    q = fa + fb if nm == "fadd" else fa - fb if nm == "fsub" else fa * fb if nm == "fmul" \
                        else fa / fb
                self.set_rounded(n, q, r)
        elif nm in ("fcmp_eq", "fcmp_gt"):
            if self.pr:
                a, b = self.drf(n), self.drf(m)
            else:
                a, b = self.frf(n), self.frf(m)
            setT(a == b if nm == "fcmp_eq" else a > b)
        elif nm == "fmac":
            self.need_pr0("fmac")
            a, b, d = self.frf(0), self.frf(m), self.frf(n)
            if any(math.isinf(v) for v in (a, b, d)):
                self.setf(n, a * b + d)
            else:
                # fused: one rounding of the exact a*b + d (hardware, probe disc 2)
                q = Fraction(a) * Fraction(b) + Fraction(d)
                u = round_f32(q, self.rz) if q != 0 else f2u(a * b + d)   # exact 0: IEEE sign
                chk_out_f(u)
                s.fr[n] = u
        elif nm == "fsqrt":
            x = self.drf(n) if self.pr else self.frf(n)
            if x < 0:
                raise UB("sqrt of negative")
            r = math.sqrt(x) if x != math.inf else math.inf
            if x == 0:
                r = x                   # keeps the sign of -0
            if self.rz and 0 < x < math.inf:
                self.set_rounded(n, sqrt_trunc(Fraction(x), 52 if self.pr else 23), r)
            elif self.pr:
                self.setd(n, r)
            else:
                self.setf(n, r)
        elif nm == "fsrra":
            self.need_pr0("fsrra")
            x = self.frf(n)
            if not (x > 0) or x == math.inf:
                raise UB("fsrra of non-positive/inf")
            u = fpu_model.fsrra(s.fr[n], int(self.rz))   # the hardware's cubic, in the current mode
            chk_out_f(u)
            s.fr[n] = u
        elif nm == "float":
            v = float(s32(s.fpul))
            if self.rz:
                self.set_rounded(n, Fraction(s32(s.fpul)), v)
            elif self.pr:
                self.setd(n, v)
            else:
                self.setf(n, v)
        elif nm == "ftrc":
            x = self.drf(m) if self.pr else self.frf(m)
            if x >= 2147483648.0:
                s.fpul = 0x7FFFFFFF
            elif x <= -2147483649.0:
                s.fpul = 0x80000000
            else:
                s.fpul = int(x) & M32       # int() truncates toward zero
        elif nm == "fcnvsd":
            if not self.pr:
                raise UB("fcnvsd with PR=0")
            chk_in_f(s.fpul)
            self.setd(n, u2f(s.fpul))
        elif nm == "fcnvds":
            if not self.pr:
                raise UB("fcnvds with PR=0")
            x = self.drf(m)
            u = round_f32(Fraction(x), True) if self.rz and x != 0 and not math.isinf(x) else f2u(x)
            chk_out_f(u)
            s.fpul = u
        elif nm == "fipr":
            self.need_pr0("fipr")
            vn, vm = n * 4, m * 4
            for k in range(4):
                chk_in_f(s.fr[vm + k])
                chk_in_f(s.fr[vn + k])
            u = sh4_inner(s.fr[vm:vm + 4], s.fr[vn:vn + 4], self.dn, self.rz)
            chk_out_f(u)
            s.fr[vn + 3] = u
        elif nm == "ftrv":
            self.need_pr0("ftrv")
            b = n * 4
            v = s.fr[b:b + 4]
            for k in range(4):
                chk_in_f(v[k])
            for k in range(16):
                chk_in_f(s.xf[k])
            out = [sh4_inner(v, [s.xf[row + 4 * col] for col in range(4)], self.dn, self.rz) for row in range(4)]
            for row in range(4):
                chk_out_f(out[row])
                s.fr[b + row] = out[row]
        elif nm == "fsca":
            self.need_pr0("fsca")
            s.fr[2 * n], s.fr[2 * n + 1] = fpu_model.fsca(s.fpul, int(self.rz))   # the hardware's table
        else:
            raise UB(f"instruction {nm} not supported by the reference interpreter")

    def arith(self, nm, a, b):
        if nm == "fadd":
            r = a + b
        elif nm == "fsub":
            r = a - b
        elif nm == "fmul":
            r = a * b
        else:
            r = fdivide(a, b)
        if math.isnan(r):
            raise UB("NaN result")
        return r

    def fmov(self, nm, n, m):
        s = self.st
        R = s.r
        if not self.sz:
            if nm == "fmov":
                s.fr[n] = s.fr[m]
            elif nm == "fmov_l":
                s.fr[n] = self.rd(R[m], 4)
            elif nm == "fmov_l_inc":
                s.fr[n] = self.rd(R[m], 4)
                R[m] = (R[m] + 4) & M32
            elif nm == "fmov_l_r0":
                s.fr[n] = self.rd(R[0] + R[m], 4)
            elif nm == "fmov_s":
                self.wr(R[n], 4, s.fr[m])
            elif nm == "fmov_s_dec":
                a = (R[n] - 4) & M32
                self.wr(a, 4, s.fr[m])
                R[n] = a
            elif nm == "fmov_s_r0":
                self.wr(R[0] + R[n], 4, s.fr[m])
            return
        # SZ=1: 64-bit pair moves.  FR[n] <-> lower address, FR[n+1] <-> +4
        if nm == "fmov":
            sb, si = self.pair(m)
            db, di = self.pair(n)
            db[di], db[di + 1] = sb[si], sb[si + 1]
            return
        if nm in ("fmov_l", "fmov_l_inc", "fmov_l_r0"):
            db, di = self.pair(n)
            a = R[m] if nm != "fmov_l_r0" else (R[0] + R[m]) & M32
            if a & 7:
                raise UB("fmov.d misaligned")
            hi = self.rd(a, 4)
            lo = self.rd(a + 4, 4)
            db[di], db[di + 1] = hi, lo
            if nm == "fmov_l_inc":
                R[m] = (R[m] + 8) & M32
            return
        sb, si = self.pair(m)
        if nm == "fmov_s":
            a = R[n]
        elif nm == "fmov_s_dec":
            a = (R[n] - 8) & M32
        else:
            a = (R[0] + R[n]) & M32
        if a & 7:
            raise UB("fmov.d misaligned")
        self.wr(a, 4, sb[si])
        self.wr(a + 4, 4, sb[si + 1])
        if nm == "fmov_s_dec":
            R[n] = a

    def div1(self, n, m):
        s = self.st
        R = s.r
        old_q = s.q
        s.q = R[n] >> 31
        tmp2 = R[m]
        R[n] = ((R[n] << 1) | s.t) & M32
        tmp0 = R[n]
        if old_q == 0:
            if s.m == 0:
                R[n] = (R[n] - tmp2) & M32
                tmp1 = R[n] > tmp0
                s.q = int(tmp1) if s.q == 0 else int(not tmp1)
            else:
                R[n] = (R[n] + tmp2) & M32
                tmp1 = R[n] < tmp0
                s.q = int(not tmp1) if s.q == 0 else int(tmp1)
        else:
            if s.m == 0:
                R[n] = (R[n] + tmp2) & M32
                tmp1 = R[n] < tmp0
                s.q = int(tmp1) if s.q == 0 else int(not tmp1)
            else:
                R[n] = (R[n] - tmp2) & M32
                tmp1 = R[n] > tmp0
                s.q = int(not tmp1) if s.q == 0 else int(tmp1)
        s.t = int(s.q == s.m)


def run(image, base, state):
    it = Interp(image, base, state)
    it.run()
    return it
