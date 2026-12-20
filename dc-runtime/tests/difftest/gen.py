"""Random straight-line SH-4 test case generator + tiny assembler."""
import random
import struct

from sh4.decode import PATTERNS, decode

import sh4interp as I

BASE = 0x8C010000
PAT = {name: pat for pat, name, _ in PATTERNS}


def encode(name, n=0, m=0, imm=0):
    pat = PAT[name]
    vals = {"n": n, "m": m, "i": imm, "d": imm}
    widths = {}
    for ch in pat:
        if ch not in "01":
            widths[ch] = widths.get(ch, 0) + 1
    pos = {ch: widths[ch] for ch in widths}
    op = 0
    for ch in pat:
        op <<= 1
        if ch in "01":
            op |= int(ch)
        else:
            pos[ch] -= 1
            op |= (vals[ch] >> pos[ch]) & 1
    d = decode(op)
    assert d is not None and d.name == name, (name, hex(op), d)
    assert d.n == (n if "n" in pat else 0) and d.m == (m if "m" in pat else 0), (name, n, m, d)
    return op


# ----------------------------------------------------------------------------
# program representation: list of items
#   ("op", name, n, m, imm)
#   ("pool32", reg, value)      mov.l @(disp,PC),Rreg  with a literal
#   ("pool16", reg, value)      mov.w @(disp,PC),Rreg
#   ("mova", value)             mova of a literal slot holding value
# ----------------------------------------------------------------------------
def assemble(items, use_slot):
    body = list(items)
    if use_slot:
        code_items = body[:-1] + [("rts",), body[-1]]
    else:
        code_items = body + [("rts",), ("op", "nop", 0, 0, 0)]
    ncode = len(code_items)
    code_end = BASE + 2 * ncode
    pool_base = (code_end + 3) & ~3
    p32 = [it for it in code_items if it[0] in ("pool32", "mova")]
    p16 = [it for it in code_items if it[0] == "pool16"]
    addr32 = {}
    a = pool_base
    for it in p32:
        addr32[id(it)] = a
        a += 4
    addr16 = {}
    for it in p16:
        addr16[id(it)] = a
        a += 2
    end = a
    buf = bytearray(end - BASE)
    for k, it in enumerate(code_items):
        pc = BASE + 2 * k
        if it[0] == "rts":
            op = 0x000B
        elif it[0] == "op":
            op = encode(it[1], it[2], it[3], it[4])
        elif it[0] in ("pool32", "mova"):
            la = addr32[id(it)]
            disp = (la - ((pc & ~3) + 4)) // 4
            assert 0 <= disp < 256
            if it[0] == "pool32":
                op = encode("movl_pc", it[1], 0, disp)
            else:
                op = encode("mova", 0, 0, disp)
            struct.pack_into("<I", buf, la - BASE, it[-1] & 0xFFFFFFFF)
        elif it[0] == "pool16":
            la = addr16[id(it)]
            disp = (la - (pc + 4)) // 2
            assert 0 <= disp < 256
            op = encode("movw_pc", it[1], 0, disp)
            struct.pack_into("<H", buf, la - BASE, it[2] & 0xFFFF)
        struct.pack_into("<H", buf, pc - BASE, op)
    # pad gaps with a recognisable pattern (never executed)
    return bytes(buf)


# ----------------------------------------------------------------------------
# random values
# ----------------------------------------------------------------------------
EDGE = [0, 1, 2, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFF, 0xFFFFFFFE,
        0x0000FFFF, 0x00008000, 0x00007FFF, 0xFFFF8000, 0x000000FF, 0x00000080,
        0x0000007F, 0xFFFFFF80, 0x00010000, 31, 32, 0xFFFFFFE1, 0xFFFFFFE0]


def rand_u32(rng):
    k = rng.random()
    if k < 0.25:
        return rng.choice(EDGE)
    if k < 0.45:
        return rng.randint(-40, 40) & 0xFFFFFFFF
    if k < 0.55:
        return rng.getrandbits(8)
    if k < 0.65:
        return rng.getrandbits(16)
    return rng.getrandbits(32)


def nice_float(rng):
    k = rng.random()
    if k < 0.08:
        v = rng.choice([0.0, -0.0, 1.0, -1.0, 0.5, 2.0])
    elif k < 0.3:
        v = float(rng.randint(-1000, 1000))
    elif k < 0.5:
        v = rng.randint(-256, 256) / 16.0
    elif k < 0.95:
        v = rng.uniform(1.0, 2.0) * 2.0 ** rng.randint(-12, 12) * rng.choice([1, -1])
    else:
        v = rng.uniform(1.0, 2.0) * 2.0 ** rng.randint(28, 40) * rng.choice([1, -1])
    return I.f2u(v)


def nice_double(rng):
    k = rng.random()
    if k < 0.3:
        v = float(rng.randint(-1000, 1000))
    elif k < 0.5:
        v = rng.randint(-4096, 4096) / 64.0
    else:
        v = rng.uniform(1.0, 2.0) * 2.0 ** rng.randint(-20, 20) * rng.choice([1, -1])
    return I.d2u(v)


def win_target(rng, align):
    off = rng.randrange(0x200, 0xE00) & ~(max(align, 1) - 1)
    region = rng.choice([0x8C000000, 0x8C000000, 0x8C000000, 0xAC000000,
                         0x0C000000, 0x8D000000, 0x8F000000])
    return region + I.WIN_OFF + off


def rand_state(rng):
    s = I.State()
    s.r = [rand_u32(rng) for _ in range(16)]
    s.rbank = [rand_u32(rng) for _ in range(8)]
    s.t, s.s, s.q, s.m = (rng.getrandbits(1) for _ in range(4))
    s.sr_rest = 0x400000F0
    s.gbr = rand_u32(rng)
    s.vbr, s.ssr, s.spc, s.sgr, s.dbr = (rand_u32(rng) for _ in range(5))
    s.mach = rand_u32(rng)
    if rng.random() < 0.5:   # keep MAC within 48 bits sometimes (mac.l S=1)
        s.mach = rng.randint(-0x8000, 0x7FFF) & 0xFFFFFFFF
    s.macl = rand_u32(rng)
    s.pr = rand_u32(rng)
    # the entry rounding mode: half the cases start in round-to-zero, the
    # game's own mode (FPSCR 0x00040001 after boot: DN=1, RM=1)
    s.fpscr = rng.choice([0, 0, 1, 0x00040001])
    s.fpul = nice_float(rng) if rng.random() < 0.5 else rand_u32(rng)
    s.fr = [nice_float(rng) for _ in range(16)]
    s.xf = [nice_float(rng) for _ in range(16)]
    # some double-precision pairs
    for k in range(0, 16, 2):
        if rng.random() < 0.3:
            s.fr[k], s.fr[k + 1] = nice_double(rng)
    w = bytearray(rng.getrandbits(8) for _ in range(I.WIN_SIZE))
    for o in range(0, I.WIN_SIZE, 4):
        r = rng.random()
        if r < 0.4:
            struct.pack_into("<I", w, o, nice_float(rng))
        elif r < 0.5:
            struct.pack_into("<I", w, o, rand_u32(rng))
    for o in range(0, I.WIN_SIZE, 8):
        if rng.random() < 0.15:
            hi, lo = nice_double(rng)
            struct.pack_into("<II", w, o, hi, lo)
    s.win = w
    return s


# ----------------------------------------------------------------------------
# instruction menus
# ----------------------------------------------------------------------------
INT_NM = ("mov add addc addv sub subc subv and or xor not neg negc tst cmp_eq "
          "cmp_hs cmp_ge cmp_hi cmp_gt cmp_str div0s div1 dmuls_l dmulu_l mul_l "
          "muls_w mulu_w exts_b exts_w extu_b extu_w swap_b swap_w xtrct shad shld").split()
INT_N = ("dt cmp_pz cmp_pl rotl rotr rotcl rotcr shal shar shll shlr shll2 shll8 "
         "shll16 shlr2 shlr8 shlr16 movt sts_mach sts_macl sts_pr sts_fpul sts_fpscr "
         "lds_mach lds_macl lds_pr lds_fpul stc_gbr stc_vbr stc_ssr stc_spc stc_sgr "
         "stc_dbr ldc_gbr ldc_vbr ldc_ssr ldc_spc ldc_dbr stc_sr").split()
INT_IMM = "mov_imm add_imm cmp_eq_imm and_imm or_imm xor_imm tst_imm".split()
INT_NONE = "nop clrt sett clrs sets clrmac div0u".split()
INT_BANK = "stc_bank ldc_bank".split()

# memory: name -> list of (base, offset_fn, align)  base in 'n','m','gbr'
MEM_NM = ("movb_s movw_s movl_s movb_l movw_l movl_l movb_s_dec movw_s_dec movl_s_dec "
          "movb_l_inc movw_l_inc movl_l_inc movb_s_r0 movw_s_r0 movl_s_r0 movb_l_r0 "
          "movw_l_r0 movl_l_r0 movl_s_disp movl_l_disp movb_s_disp movw_s_disp "
          "movb_l_disp movw_l_disp movb_s_gbr movw_s_gbr movl_s_gbr movb_l_gbr "
          "movw_l_gbr movl_l_gbr movca_l tas_b mac_l mac_w tstb_gbr andb_gbr xorb_gbr "
          "orb_gbr stsl_mach stsl_macl stsl_pr stsl_fpul stsl_fpscr ldsl_mach ldsl_macl "
          "ldsl_pr ldsl_fpul stcl_gbr stcl_vbr stcl_ssr stcl_spc stcl_sgr stcl_dbr stcl_sr "
          "ldcl_gbr ldcl_vbr ldcl_ssr ldcl_spc ldcl_dbr stcl_bank ldcl_bank").split()

FP_SINGLE = ("fadd fsub fmul fdiv fcmp_eq fcmp_gt fmac fmov fneg fabs fsqrt fsrra "
             "fldi0 fldi1 fsts float flds ftrc fipr ftrv fsca fschg frchg").split()
FP_DOUBLE = "fadd fsub fmul fdiv fcmp_eq fcmp_gt fsqrt fneg fabs float ftrc fcnvsd fcnvds".split()
FP_MEM = "fmov_l fmov_l_inc fmov_l_r0 fmov_s fmov_s_dec fmov_s_r0".split()
FP_ANY = "fmov flds fsts".split()

# results compared within a tolerance: none.  FIPR/FTRV/FSCA/FSRRA follow the
# hardware model (third_party/sh4_fpu_approx) and FMAC is fused on both
# sides, so every result is compared exactly.
APPROX = set()

FPSCR_VALUES = [0, I.FPSCR_SZ, I.FPSCR_PR, I.FPSCR_SZ | I.FPSCR_PR, I.FPSCR_FR,
                I.FPSCR_FR | I.FPSCR_SZ, I.FPSCR_FR | I.FPSCR_PR,
                I.FPSCR_FR | I.FPSCR_SZ | I.FPSCR_PR, 0x00040000, 0x00040000 | I.FPSCR_SZ]
# the same with RM = 1 (round to zero, the game's default)
FPSCR_VALUES += [v | 1 for v in FPSCR_VALUES]


def size_of(name):
    for key, sz in (("movb", 1), ("movw", 2), ("movl", 4)):
        if name.startswith(key):
            return sz
    if name in ("tas_b", "tstb_gbr", "andb_gbr", "xorb_gbr", "orb_gbr"):
        return 1
    if name == "mac_w":
        return 2
    return 4


def mem_reqs(it, pre, sz_mode):
    """Address requirements [(basereg, offset, align)] given the pre-state."""
    _, nm, n, m, imm = it
    R = pre.r
    size = size_of(nm)
    if nm.startswith("fmov"):
        size = 8 if sz_mode else 4
    if nm in ("movb_s", "movw_s", "movl_s", "movca_l", "tas_b", "fmov_s"):
        return [(n, 0, size)]
    if nm in ("movb_l", "movw_l", "movl_l", "movb_l_inc", "movw_l_inc", "movl_l_inc",
              "fmov_l", "fmov_l_inc"):
        return [(m, 0, size)]
    if nm.endswith("_dec") or nm.startswith("stsl_") or nm.startswith("stcl_"):
        return [(n, -size, size)]
    if nm.startswith("ldsl_") or nm.startswith("ldcl_"):
        return [(n, 0, 4)]
    if nm in ("movb_s_r0", "movw_s_r0", "movl_s_r0", "fmov_s_r0"):
        return [(n, R[0] if n != 0 else None, size)]
    if nm in ("movb_l_r0", "movw_l_r0", "movl_l_r0", "fmov_l_r0"):
        return [(m, R[0] if m != 0 else None, size)]
    if nm == "movl_s_disp":
        return [(n, imm * 4, 4)]
    if nm == "movl_l_disp":
        return [(m, imm * 4, 4)]
    if nm in ("movb_s_disp", "movw_s_disp"):
        return [(n, imm * size, size)]
    if nm in ("movb_l_disp", "movw_l_disp"):
        return [(m, imm * size, size)]
    if nm.endswith("_gbr") and nm.startswith("mov"):
        return [("gbr", imm * size, size)]
    if nm in ("tstb_gbr", "andb_gbr", "xorb_gbr", "orb_gbr"):
        return [("gbr", R[0], 1)]
    if nm in ("mac_l", "mac_w"):
        if n == m:
            return [(n, 0, size)]
        return [(n, 0, size), (m, 0, size)]
    raise KeyError(nm)


def addr_ok(a, align):
    a &= 0xFFFFFFFF
    if a % align:
        return False
    if not ((a & 0x1C000000) == 0x0C000000 and a < 0xE0000000):
        return False
    off = (a & 0xFFFFFF) - I.WIN_OFF
    return 0x40 <= off and off + 16 <= I.WIN_SIZE - 0x40


class Gen:
    def __init__(self, rng, focus=None, exclude=()):
        self.rng = rng
        self.focus = focus
        self.exclude = set(exclude)

    def simulate(self, items, init, use_slot=False, upto=None):
        """Run the program; raise on UB/fault. Returns (interp, state)."""
        prog = list(items if upto is None else items[:upto])
        st = init.copy()
        img = assemble(prog, use_slot) if prog else assemble([("op", "nop", 0, 0, 0)], False)
        it = I.Interp(img, BASE, st)
        it.run()
        return it, st

    def pick(self, pre):
        rng = self.rng
        pr = bool(pre.fpscr & I.FPSCR_PR)
        sz = bool(pre.fpscr & I.FPSCR_SZ)
        r4 = lambda: rng.randrange(16)
        if self.focus:
            nm = rng.choice(self.focus)
            return self.make(nm, pr, sz)
        k = rng.random()
        if getattr(self, "fp_bias", False):
            k = 0.62 + k * 0.38          # FPU-only menu
        if k < 0.30:
            nm = rng.choice(INT_NM + INT_N + INT_IMM + INT_NONE + INT_BANK)
        elif k < 0.50:
            nm = rng.choice(MEM_NM)
        elif k < 0.55:
            nm = rng.choice(["pool32", "pool16", "mova", "div_chain"])
        elif k < 0.62:
            nm = rng.choice(["lds_fpscr", "ldsl_fpscr", "lds_fpscr", "ldc_sr", "ldcl_sr"])
        elif k < 0.80:
            nm = rng.choice(FP_DOUBLE if pr else FP_SINGLE)
        else:
            nm = rng.choice(FP_MEM + FP_ANY)
        if nm in self.exclude:
            return []
        return self.make(nm, pr, sz)

    def make(self, nm, pr, sz):
        """Return a list of items for instruction name nm."""
        rng = self.rng
        r4 = lambda: rng.randrange(16)
        if nm == "pool32":
            return [("pool32", r4(), rand_u32(rng))]
        if nm == "pool16":
            return [("pool16", r4(), rng.getrandbits(16))]
        if nm == "mova":
            return [("mova", rand_u32(rng))]
        if nm == "div_chain":
            # typical unsigned / signed division step sequence
            a, b = rng.sample(range(16), 2)
            seq = [("op", rng.choice(["div0u", "div0s"]), a if True else 0, b, 0)]
            if seq[0][1] == "div0u":
                seq = [("op", "div0u", 0, 0, 0)]
            else:
                seq = [("op", "div0s", a, b, 0)]
            for _ in range(rng.randint(1, 4)):
                seq.append(("op", "div1", a, b, 0))
            return seq
        if nm in ("lds_fpscr", "ldc_sr"):
            k = r4()
            if nm == "lds_fpscr":
                v = rng.choice(FPSCR_VALUES)
            else:
                v = self.rand_sr()
            return [("pool32", k, v), ("op", nm, k, 0, 0)]
        if nm in ("ldsl_fpscr", "ldcl_sr"):
            v = rng.choice(FPSCR_VALUES) if nm == "ldsl_fpscr" else self.rand_sr()
            return [("op", nm, r4(), 0, 0, ("memval", v))]
        pat = PAT[nm]
        has_n, has_m = "n" in pat, "m" in pat
        n = m = imm = 0
        nbits = pat.count("n")
        mbits = pat.count("m")
        if has_n:
            n = rng.getrandbits(nbits)
        if has_m:
            m = rng.getrandbits(mbits)
        if "i" in pat or "d" in pat:
            bits = pat.count("i") + pat.count("d")
            imm = rng.getrandbits(bits)
            if nm.endswith("_gbr") and rng.random() < 0.7:
                imm = rng.getrandbits(5)
        # double-precision forms need even registers
        if pr and nm in FP_DOUBLE:
            if nm in ("fadd", "fsub", "fmul", "fdiv", "fcmp_eq", "fcmp_gt"):
                n &= ~1
                m &= ~1
            elif nm in ("fsqrt", "fneg", "fabs", "float", "fcnvsd"):
                n &= ~1
            elif nm in ("ftrc", "fcnvds"):
                m &= ~1
        return [("op", nm, n, m, imm)]

    def rand_sr(self):
        rng = self.rng
        v = 0x40000000
        v |= rng.getrandbits(1) * 0x20000000   # RB
        v |= rng.getrandbits(1) * 0x10000000   # BL
        v |= rng.getrandbits(4) << 4           # IMASK
        v |= rng.getrandbits(1) * 0x200
        v |= rng.getrandbits(1) * 0x100
        v |= rng.getrandbits(2)
        if rng.random() < 0.2:
            v |= rng.getrandbits(32) & ~0x00008000 & ~0x80000000  # junk bits (masked)
            v |= 0x40000000
        return v & 0xFFFFFFFF

    # ------------------------------------------------------------------
    def fix_addresses(self, items, idx, init, pinned):
        """Make instruction items[idx] access the window. Returns new items or None."""
        it = items[idx]
        for _attempt in range(4):
            try:
                _, pre = self.simulate(items, init, upto=idx)
            except (I.UB, I.MemFault):
                return None
            sz_mode = bool(pre.fpscr & I.FPSCR_SZ)
            reqs = mem_reqs(it[:5], pre, sz_mode)
            changed = False
            for base, off, align in reqs:
                bval = pre.gbr if base == "gbr" else pre.r[base]
                if off is None:      # @(R0,R0): address = 2*R0
                    addr = 2 * bval
                else:
                    addr = bval + off
                if addr_ok(addr, max(align, 4) if align >= 4 else align):
                    continue
                tgt = win_target(self.rng, 8)
                if off is None:
                    newv = tgt // 2
                else:
                    newv = (tgt - off) & 0xFFFFFFFF
                if base not in pinned and self.rng.random() < 0.8:
                    delta = newv - bval
                    if base == "gbr":
                        init.gbr = (init.gbr + delta) & 0xFFFFFFFF
                    else:
                        init.r[base] = (init.r[base] + delta) & 0xFFFFFFFF
                    pinned.add(base)
                else:
                    if base == "gbr":
                        k = self.rng.randrange(16)
                        ins = [("pool32", k, newv), ("op", "ldc_gbr", k, 0, 0)]
                    else:
                        ins = [("pool32", base, newv)]
                    items = items[:idx] + ins + items[idx:]
                    idx += len(ins)
                changed = True
                break
            if not changed:
                return items, idx
        return None

    def case(self, max_len=8):
        rng = self.rng
        init = rand_state(rng)
        items = []
        pinned = set()
        target = rng.randint(1, max_len)
        self.fp_bias = False
        if max_len > 1 and rng.random() < 0.3 and not self.focus:
            # start in a non-default FPU mode (translator assumes PR=SZ=0 at entry)
            k = rng.randrange(16)
            v = rng.choice([I.FPSCR_SZ, I.FPSCR_PR, I.FPSCR_SZ | I.FPSCR_PR,
                            I.FPSCR_PR | I.FPSCR_FR, I.FPSCR_SZ | I.FPSCR_FR]) | rng.choice([0, 1])
            items = [("pool32", k, v), ("op", "lds_fpscr", k, 0, 0)]
            self.fp_bias = True
            target += 2
        tries = 0
        while len(items) < target and tries < 60:
            tries += 1
            try:
                _, pre = self.simulate(items, init)
            except (I.UB, I.MemFault):
                return None
            new = self.pick(pre)
            save_items, save_init, save_pinned = list(items), init.copy(), set(pinned)
            ok = True
            for ni in new:
                items.append(ni)
                idx = len(items) - 1
                if ni[0] == "op" and (ni[1] in MEM_NM or ni[1] in FP_MEM or
                                       ni[1] in ("ldsl_fpscr", "ldcl_sr")):
                    res = self.fix_addresses(items, idx, init, pinned)
                    if res is None:
                        ok = False
                        break
                    items, idx = res
                    if len(ni) > 5:     # plant a memory value for ldsl_fpscr / ldcl_sr
                        try:
                            _, pre2 = self.simulate(items, init, upto=idx)
                        except (I.UB, I.MemFault):
                            ok = False
                            break
                        a = pre2.r[ni[2]]
                        o = (a & 0xFFFFFF) - I.WIN_OFF
                        struct.pack_into("<I", init.win, o, ni[5][1])
                        items[idx] = ni[:5]
            if ok:
                try:
                    self.simulate(items, init)
                except (I.UB, I.MemFault):
                    ok = False
            if not ok:
                items, init, pinned = save_items, save_init, save_pinned
        if not items:
            return None
        use_slot = False
        last = items[-1]
        if last[0] == "op" and rng.random() < 0.3 and last[1] not in ("ldc_sr", "ldcl_sr"):
            try:
                self.simulate(items, init, use_slot=True)
                use_slot = True
            except (I.UB, I.MemFault):
                pass
        # final check
        try:
            self.simulate(items, init, use_slot=use_slot)
        except (I.UB, I.MemFault):
            return None
        return Case(items, init, use_slot)


class Case:
    def __init__(self, items, init, use_slot):
        self.items = items
        self.init = init
        self.use_slot = use_slot
        self.image = assemble(items, use_slot)

    def expected(self):
        st = self.init.copy()
        it = I.Interp(self.image, BASE, st)
        it.run()
        return it, st

    def approx(self):
        return any(x[0] == "op" and x[1] in APPROX for x in self.items)

    def disasm(self):
        from sh4.decode import disasm
        out = []
        for k in range(0, len(self.image), 2):
            pc = BASE + k
            op = struct.unpack_from("<H", self.image, k)[0]
            d = decode(op)
            out.append(f"  {pc:08x}: {op:04x}  {disasm(d, pc)}")
            if d is not None and d.name == "rts":
                op2 = struct.unpack_from("<H", self.image, k + 2)[0]
                out.append(f"  {pc+2:08x}: {op2:04x}  {disasm(decode(op2), pc + 2)}  (slot)")
                break
        return "\n".join(out)
