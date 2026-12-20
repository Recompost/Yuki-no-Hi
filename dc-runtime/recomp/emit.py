"""C code emission for SH-4 functions (see analysis.py for discovery)."""
from analysis import update_consts, const_value
from sh4.decode import disasm

FLOW = {"bt", "bf", "bt_s", "bf_s", "bra", "bsr", "jsr", "bsrf", "jmp", "braf", "rts", "rte"}


def R(n):
    return f"c->r[{n}]"


def FR(n):
    return f"c->fr[{n}].f"


def FU(n):
    return f"c->fr[{n}].u"


def fn_name(a):
    return f"sub_{a:08X}"


def label(a):
    return f"L_{a:08X}"


# ---------------------------------------------------------------- FPU state
UNKNOWN = None


def fpu_transfer(state, insn):
    pr, sz = state
    if insn is None:
        return state
    if insn.name == "fschg":
        return (pr, None if sz is None else sz ^ 1)
    if insn.name in ("lds_fpscr", "ldsl_fpscr"):
        return (UNKNOWN, UNKNOWN)
    return state


def _join(a, b):
    return tuple(x if x == y else UNKNOWN for x, y in zip(a, b))


def successors(f, pc):
    """(next pcs within function) for a stream instruction, excluding the slot."""
    i = f.stream[pc]
    if i is None:
        return []
    n = i.name
    if n in ("bt", "bf"):
        t = pc + 4 + i.sdisp8 * 2
        return [pc + 2] + ([t] if t not in f.tails else [])
    if n in ("bt_s", "bf_s"):
        t = pc + 4 + i.sdisp8 * 2
        return [pc + 4] + ([t] if t not in f.tails else [])
    if n == "bra":
        t = pc + 4 + i.sdisp12 * 2
        return [] if t in f.tails else [t]
    if n in ("bsr", "jsr", "bsrf"):
        return [pc + 4]
    if n == "braf":
        return list(f.jtables.get(pc, []))
    if n in ("jmp", "rts", "rte"):
        return []
    return [pc + 2]


def fpu_states(f, entry_state=(0, 0)):
    st = {f.entry: entry_state}
    work = [f.entry]
    while work:
        pc = work.pop()
        if pc not in f.stream:
            continue
        s = fpu_transfer(st[pc], f.stream[pc])
        i = f.stream[pc]
        if i is not None and i.delayed:
            s = fpu_transfer(s, f.slots.get(pc + 2))
        for nx in successors(f, pc):
            if nx not in f.stream:
                continue
            old = st.get(nx)
            new = s if old is None else _join(old, s)
            if new != old:
                st[nx] = new
                work.append(nx)
    return st


# ---------------------------------------------------------------- per-op
def _dyn(bit, on, off):
    """Emit code that picks a variant at runtime when a mode bit is unknown."""
    return [f"if (c->fpscr & {bit}) {{"] + ["    " + l for l in on] + ["} else {"] + \
           ["    " + l for l in off] + ["}"]


def _by_mode(val, bit, fn):
    if val is UNKNOWN:
        return _dyn(bit, fn(1), fn(0))
    return fn(val)


# Literal-pool addresses the program can write: targets of any MOVA, plus
# words whose address the program takes (Image.written_pool).  Loads from these
# read memory at run time instead of being constant-folded (Shinobi's
# interrupt stub saves R0 into its own pool; syIntInit rewrites the stub's
# master-ISR pointer).
WRITABLE_POOL = set()


def emit_op(img, i, pc, state):
    """Return C lines for a non-control-flow instruction."""
    if i is None:
        return [f"sh4_illegal(c, 0x{pc:08X}u); return;"]
    n, m, nm = i.n, i.m, i.name
    pr, sz = state
    Rn, Rm = R(n), R(m)
    imm8u = i.imm
    s8 = i.simm8 & 0xFFFFFFFF

    if nm in ("movl_pc", "movw_pc"):
        pa = (pc & ~3) + 4 + i.imm * 4 if nm == "movl_pc" else pc + 4 + i.imm * 2
        if pa in WRITABLE_POOL:
            rd = "RD32" if nm == "movl_pc" else "RD16S"
            return [f"{Rn} = {rd}(0x{pa:08X}u);  /* pool word written at run time */"]
    cv = const_value(img, i, pc)
    if nm in ("movl_pc", "movw_pc", "mova", "mov_imm"):
        if cv is None:
            return [f"sh4_illegal(c, 0x{pc:08X}u); return;"]
        dst = R(0) if nm == "mova" else Rn
        return [f"{dst} = 0x{cv:08X}u;"]

    simple = {
        "nop": "", "clrt": "c->t = 0;", "sett": "c->t = 1;", "clrs": "c->s = 0;", "sets": "c->s = 1;",
        "clrmac": "c->mach = c->macl = 0;", "div0u": "c->m = c->q = c->t = 0;",
        "ldtlb": "", "ocbi": "", "ocbp": "", "ocbwb": "",
        "mov": f"{Rn} = {Rm};",
        "add": f"{Rn} += {Rm};", "sub": f"{Rn} -= {Rm};",
        "and": f"{Rn} &= {Rm};", "or": f"{Rn} |= {Rm};", "xor": f"{Rn} ^= {Rm};",
        "not": f"{Rn} = ~{Rm};", "neg": f"{Rn} = 0u - {Rm};",
        "add_imm": f"{Rn} += 0x{s8:08X}u;",
        "and_imm": f"{R(0)} &= 0x{imm8u:02X}u;", "or_imm": f"{R(0)} |= 0x{imm8u:02X}u;",
        "xor_imm": f"{R(0)} ^= 0x{imm8u:02X}u;",
        "tst": f"c->t = ({Rn} & {Rm}) == 0;", "tst_imm": f"c->t = ({R(0)} & 0x{imm8u:02X}u) == 0;",
        "cmp_eq": f"c->t = {Rn} == {Rm};", "cmp_hs": f"c->t = {Rn} >= {Rm};",
        "cmp_hi": f"c->t = {Rn} > {Rm};",
        "cmp_ge": f"c->t = (int32_t){Rn} >= (int32_t){Rm};",
        "cmp_gt": f"c->t = (int32_t){Rn} > (int32_t){Rm};",
        "cmp_pz": f"c->t = (int32_t){Rn} >= 0;", "cmp_pl": f"c->t = (int32_t){Rn} > 0;",
        "cmp_eq_imm": f"c->t = {R(0)} == 0x{s8:08X}u;",
        "cmp_str": f"{{ uint32_t x = {Rn} ^ {Rm}; c->t = !(x & 0xFF) || !(x & 0xFF00) || !(x & 0xFF0000) || !(x & 0xFF000000u); }}",
        "div0s": f"c->q = {Rn} >> 31; c->m = {Rm} >> 31; c->t = c->q ^ c->m;",
        "div1": f"sh4_div1(c, {n}, {m});",
        "mul_l": f"c->macl = {Rn} * {Rm};",
        "mulu_w": f"c->macl = (uint32_t)(uint16_t){Rn} * (uint16_t){Rm};",
        "muls_w": f"c->macl = (uint32_t)((int32_t)(int16_t){Rn} * (int16_t){Rm});",
        "dmulu_l": f"{{ uint64_t p = (uint64_t){Rn} * {Rm}; c->mach = (uint32_t)(p >> 32); c->macl = (uint32_t)p; }}",
        "dmuls_l": f"{{ int64_t p = (int64_t)(int32_t){Rn} * (int32_t){Rm}; c->mach = (uint32_t)((uint64_t)p >> 32); c->macl = (uint32_t)p; }}",
        "mac_l": f"sh4_mac_l(c, {n}, {m});", "mac_w": f"sh4_mac_w(c, {n}, {m});",
        "addc": f"{{ uint64_t s = (uint64_t){Rn} + {Rm} + c->t; {Rn} = (uint32_t)s; c->t = (uint32_t)(s >> 32); }}",
        "subc": f"{{ uint64_t s = (uint64_t){Rn} - {Rm} - c->t; {Rn} = (uint32_t)s; c->t = (uint32_t)(s >> 32) & 1; }}",
        "negc": f"{{ uint64_t s = 0 - (uint64_t){Rm} - c->t; {Rn} = (uint32_t)s; c->t = (uint32_t)(s >> 32) & 1; }}",
        "addv": f"{{ int64_t s = (int64_t)(int32_t){Rn} + (int32_t){Rm}; {Rn} = (uint32_t)s; c->t = s != (int32_t)s; }}",
        "subv": f"{{ int64_t s = (int64_t)(int32_t){Rn} - (int32_t){Rm}; {Rn} = (uint32_t)s; c->t = s != (int32_t)s; }}",
        "dt": f"{Rn} -= 1; c->t = {Rn} == 0;",
        "extu_b": f"{Rn} = {Rm} & 0xFFu;", "extu_w": f"{Rn} = {Rm} & 0xFFFFu;",
        "exts_b": f"{Rn} = (uint32_t)(int32_t)(int8_t){Rm};",
        "exts_w": f"{Rn} = (uint32_t)(int32_t)(int16_t){Rm};",
        "swap_b": f"{Rn} = ({Rm} & 0xFFFF0000u) | (({Rm} & 0xFFu) << 8) | (({Rm} >> 8) & 0xFFu);",
        "swap_w": f"{Rn} = ({Rm} << 16) | ({Rm} >> 16);",
        "xtrct": f"{Rn} = ({Rn} >> 16) | ({Rm} << 16);",
        "movt": f"{Rn} = c->t;",
        "shll": f"c->t = {Rn} >> 31; {Rn} <<= 1;", "shal": f"c->t = {Rn} >> 31; {Rn} <<= 1;",
        "shlr": f"c->t = {Rn} & 1; {Rn} >>= 1;",
        "shar": f"c->t = {Rn} & 1; {Rn} = (uint32_t)((int32_t){Rn} >> 1);",
        "rotl": f"c->t = {Rn} >> 31; {Rn} = ({Rn} << 1) | c->t;",
        "rotr": f"c->t = {Rn} & 1; {Rn} = ({Rn} >> 1) | (c->t << 31);",
        "rotcl": f"{{ uint32_t t = {Rn} >> 31; {Rn} = ({Rn} << 1) | c->t; c->t = t; }}",
        "rotcr": f"{{ uint32_t t = {Rn} & 1; {Rn} = ({Rn} >> 1) | (c->t << 31); c->t = t; }}",
        "shll2": f"{Rn} <<= 2;", "shll8": f"{Rn} <<= 8;", "shll16": f"{Rn} <<= 16;",
        "shlr2": f"{Rn} >>= 2;", "shlr8": f"{Rn} >>= 8;", "shlr16": f"{Rn} >>= 16;",
        "shad": f"{Rn} = sh4_shad({Rn}, {Rm});", "shld": f"{Rn} = sh4_shld({Rn}, {Rm});",
        # loads (sign-extending for .b/.w)
        "movb_l": f"{Rn} = RD8S({Rm});", "movw_l": f"{Rn} = RD16S({Rm});", "movl_l": f"{Rn} = RD32({Rm});",
        "movb_l_inc": f"{{ uint32_t v = RD8S({Rm}); {Rm} += 1; {Rn} = v; }}",
        "movw_l_inc": f"{{ uint32_t v = RD16S({Rm}); {Rm} += 2; {Rn} = v; }}",
        "movl_l_inc": f"{{ uint32_t v = RD32({Rm}); {Rm} += 4; {Rn} = v; }}",
        "movb_l_r0": f"{Rn} = RD8S({R(0)} + {Rm});", "movw_l_r0": f"{Rn} = RD16S({R(0)} + {Rm});",
        "movl_l_r0": f"{Rn} = RD32({R(0)} + {Rm});",
        "movl_l_disp": f"{Rn} = RD32({Rm} + {i.imm * 4}u);",
        "movb_l_disp": f"{R(0)} = RD8S({Rm} + {i.imm}u);",
        "movw_l_disp": f"{R(0)} = RD16S({Rm} + {i.imm * 2}u);",
        "movb_l_gbr": f"{R(0)} = RD8S(c->gbr + {i.imm}u);",
        "movw_l_gbr": f"{R(0)} = RD16S(c->gbr + {i.imm * 2}u);",
        "movl_l_gbr": f"{R(0)} = RD32(c->gbr + {i.imm * 4}u);",
        # stores
        "movb_s": f"WR8({Rn}, {Rm});", "movw_s": f"WR16({Rn}, {Rm});", "movl_s": f"WR32({Rn}, {Rm});",
        "movb_s_dec": f"{{ uint32_t v = {Rm}; {Rn} -= 1; WR8({Rn}, v); }}",
        "movw_s_dec": f"{{ uint32_t v = {Rm}; {Rn} -= 2; WR16({Rn}, v); }}",
        "movl_s_dec": f"{{ uint32_t v = {Rm}; {Rn} -= 4; WR32({Rn}, v); }}",
        "movb_s_r0": f"WR8({R(0)} + {Rn}, {Rm});", "movw_s_r0": f"WR16({R(0)} + {Rn}, {Rm});",
        "movl_s_r0": f"WR32({R(0)} + {Rn}, {Rm});",
        "movl_s_disp": f"WR32({Rn} + {i.imm * 4}u, {Rm});",
        # 80nd / 81nd: the base register is in the n field
        "movb_s_disp": f"WR8({Rn} + {i.imm}u, {R(0)});",
        "movw_s_disp": f"WR16({Rn} + {i.imm * 2}u, {R(0)});",
        "movb_s_gbr": f"WR8(c->gbr + {i.imm}u, {R(0)});",
        "movw_s_gbr": f"WR16(c->gbr + {i.imm * 2}u, {R(0)});",
        "movl_s_gbr": f"WR32(c->gbr + {i.imm * 4}u, {R(0)});",
        "movca_l": f"WR32({Rn}, {R(0)});",
        "tas_b": f"{{ uint32_t v = sh4_read8(c, {Rn}); c->t = v == 0; WR8({Rn}, v | 0x80u); }}",
        "tstb_gbr": f"c->t = (sh4_read8(c, c->gbr + {R(0)}) & 0x{imm8u:02X}u) == 0;",
        "andb_gbr": f"{{ uint32_t a = c->gbr + {R(0)}; WR8(a, sh4_read8(c, a) & 0x{imm8u:02X}u); }}",
        "orb_gbr": f"{{ uint32_t a = c->gbr + {R(0)}; WR8(a, sh4_read8(c, a) | 0x{imm8u:02X}u); }}",
        "xorb_gbr": f"{{ uint32_t a = c->gbr + {R(0)}; WR8(a, sh4_read8(c, a) ^ 0x{imm8u:02X}u); }}",
        "pref": f"sh4_pref(c, {Rn});",
        # system registers
        "sts_mach": f"{Rn} = c->mach;", "sts_macl": f"{Rn} = c->macl;", "sts_pr": f"{Rn} = c->pr;",
        "sts_fpul": f"{Rn} = c->fpul;", "sts_fpscr": f"{Rn} = c->fpscr;",
        "lds_mach": f"c->mach = {Rn};", "lds_macl": f"c->macl = {Rn};", "lds_pr": f"c->pr = {Rn};",
        "lds_fpul": f"c->fpul = {Rn};", "lds_fpscr": f"sh4_set_fpscr(c, {Rn});",
        "stc_sr": f"{Rn} = sh4_get_sr(c);", "stc_gbr": f"{Rn} = c->gbr;", "stc_vbr": f"{Rn} = c->vbr;",
        "stc_ssr": f"{Rn} = c->ssr;", "stc_spc": f"{Rn} = c->spc;", "stc_sgr": f"{Rn} = c->sgr;",
        "stc_dbr": f"{Rn} = c->dbr;", "stc_bank": f"{Rn} = c->rbank[{m}];",
        "ldc_sr": f"sh4_set_sr(c, {Rn});", "ldc_gbr": f"c->gbr = {Rn};", "ldc_vbr": f"c->vbr = {Rn};",
        "ldc_ssr": f"c->ssr = {Rn};", "ldc_spc": f"c->spc = {Rn};", "ldc_dbr": f"c->dbr = {Rn};",
        "ldc_bank": f"c->rbank[{m}] = {Rn};",
        "trapa": f"sh4_trapa(c, {imm8u}u, 0x{pc:08X}u);",
        "sleep": f"sh4_sleep(c, 0x{pc:08X}u);",
        # FPU (mode independent)
        "fsts": f"{FU(n)} = c->fpul;", "flds": f"c->fpul = {FU(m)};",
        "fneg": f"{FU(n)} ^= 0x80000000u;", "fabs": f"{FU(n)} &= 0x7FFFFFFFu;",
        "fldi0": f"{FU(n)} = 0x00000000u;", "fldi1": f"{FU(n)} = 0x3F800000u;",
        "fsrra": f"{FU(n)} = sh4_fsrra(c, {FU(n)});",
        "fipr": f"sh4_fipr(c, {n * 4}, {m * 4});",
        "ftrv": f"sh4_ftrv(c, {n * 4});",
        "fsca": f"sh4_fsca(c, {n * 2});",
        "frchg": "sh4_frchg(c);",
        "fschg": "c->fpscr ^= FPSCR_SZ;",
        "fmac": f"{FR(n)} = sh4_fmac(c, {FR(0)}, {FR(m)}, {FR(n)});",
    }
    # stc.l/sts.l (pre-decrement store) and ldc.l/lds.l (post-increment load)
    sysregs = {"mach": "c->mach", "macl": "c->macl", "pr": "c->pr", "fpul": "c->fpul",
               "fpscr": "c->fpscr", "gbr": "c->gbr", "vbr": "c->vbr", "ssr": "c->ssr",
               "spc": "c->spc", "sgr": "c->sgr", "dbr": "c->dbr", "sr": "sh4_get_sr(c)",
               "bank": f"c->rbank[{m}]"}
    if nm.startswith(("stsl_", "stcl_")):
        src = sysregs[nm[5:]]
        return [f"{{ uint32_t v = {src}; {Rn} -= 4; WR32({Rn}, v); }}"]
    if nm.startswith(("ldsl_", "ldcl_")):
        reg = nm[5:]
        load = f"uint32_t v = RD32({Rn}); {Rn} += 4;"
        if reg == "sr":
            return [f"{{ {load} sh4_set_sr(c, v); }}"]
        if reg == "fpscr":
            return [f"{{ {load} sh4_set_fpscr(c, v); }}"]
        return [f"{{ {load} {sysregs[reg]} = v; }}"]
    if nm in simple:
        s = simple[nm]
        return [s] if s else []

    # ---- PR-dependent arithmetic
    binops = {"fadd": "+", "fsub": "-", "fmul": "*", "fdiv": "/"}
    if nm in binops:
        o = binops[nm]
        return _by_mode(pr, "FPSCR_PR", lambda p: [
            f"sh4_set_dr(c, {n & 14}, sh4_get_dr(c, {n & 14}) {o} sh4_get_dr(c, {m & 14}));"] if p else
            [f"{FR(n)} = {FR(n)} {o} {FR(m)};" if nm in ("fadd", "fsub") else
             f"{FR(n)} = sh4_{nm}(c, {FR(n)}, {FR(m)});"])
    if nm in ("fcmp_eq", "fcmp_gt"):
        o = "==" if nm == "fcmp_eq" else ">"
        return _by_mode(pr, "FPSCR_PR", lambda p: [
            f"c->t = sh4_get_dr(c, {n & 14}) {o} sh4_get_dr(c, {m & 14});"] if p else
            [f"c->t = {FR(n)} {o} {FR(m)};"])
    if nm == "fsqrt":
        return _by_mode(pr, "FPSCR_PR", lambda p: [
            f"sh4_set_dr(c, {n & 14}, sh4_sqrtd(sh4_get_dr(c, {n & 14})));"] if p else
            [f"{FR(n)} = sh4_sqrtf({FR(n)});"])
    if nm == "float":
        return _by_mode(pr, "FPSCR_PR", lambda p: [
            f"sh4_set_dr(c, {n & 14}, (double)(int32_t)c->fpul);"] if p else
            [f"{FR(n)} = (float)(int32_t)c->fpul;"])
    if nm == "ftrc":
        return _by_mode(pr, "FPSCR_PR", lambda p: [
            f"c->fpul = sh4_ftrc_d(sh4_get_dr(c, {m & 14}));"] if p else
            [f"c->fpul = sh4_ftrc({FR(m)});"])
    if nm == "fcnvsd":
        return [f"{{ sh4_freg x; x.u = c->fpul; sh4_set_dr(c, {n & 14}, (double)x.f); }}"]
    if nm == "fcnvds":
        return [f"{{ sh4_freg x; x.f = (float)sh4_get_dr(c, {m & 14}); c->fpul = x.u; }}"]

    # ---- SZ-dependent moves
    def fmov_variant(z):
        if nm == "fmov":
            if z:
                return [f"{{ sh4_freg *d = FPAIR(c, {n}), *s = FPAIR(c, {m}); d[0] = s[0]; d[1] = s[1]; }}"]
            return [f"{FU(n)} = {FU(m)};"]
        addr = {"fmov_l": Rm, "fmov_l_inc": Rm, "fmov_l_r0": f"{R(0)} + {Rm}",
                "fmov_s": Rn, "fmov_s_dec": Rn, "fmov_s_r0": f"{R(0)} + {Rn}"}[nm]
        if nm.startswith("fmov_l"):
            step = f" {Rm} += {8 if z else 4};" if nm == "fmov_l_inc" else ""
            if z:
                return [f"{{ uint32_t a = {addr}; sh4_freg *d = FPAIR(c, {n}); d[0].u = RD32(a); d[1].u = RD32(a + 4);{step} }}"]
            return [f"{{ uint32_t a = {addr}; {FU(n)} = RD32(a);{step} }}"]
        pre = f"{Rn} -= {8 if z else 4}; " if nm == "fmov_s_dec" else ""
        if z:
            return [f"{{ sh4_freg *s = FPAIR(c, {m}); {pre}uint32_t a = {addr}; WR32(a, s[0].u); WR32(a + 4, s[1].u); }}"]
        return [f"{{ {pre}uint32_t a = {addr}; WR32(a, {FU(m)}); }}"]

    if nm.startswith("fmov"):
        return _by_mode(sz, "FPSCR_SZ", fmov_variant)

    return [f"sh4_illegal(c, 0x{pc:08X}u); return; /* unhandled {nm} */"]


def divu_chain(f, a, labels):
    """DIV0U at a followed by k >= 8 pairs (ROTCL Rq ; DIV1 Rd,Rr), Rq, Rd, Rr
    distinct, straight-line (no label inside, the next instruction present):
    (q, d, r, k), else None.  Emitted as sh4_divu_chain (sh4.h) with the steps
    as its fallback; the same block, so ticks and polls do not move."""
    k, p, q = 0, a + 2, None
    d = r = None
    while k < 32:
        i1, i2 = f.stream.get(p), f.stream.get(p + 2)
        if i1 is None or i2 is None or i1.name != "rotcl" or i2.name != "div1" or p in labels or p + 2 in labels:
            break
        if q is None:
            q, d, r = i1.n, i2.m, i2.n
        if (i1.n, i2.m, i2.n) != (q, d, r) or len({q, d, r}) != 3:
            break
        k += 1
        p += 4
    if k < 8 or p not in f.stream:
        return None
    return q, d, r, k


# ---------------------------------------------------------------- functions
class Emitter:
    def __init__(self, img, funcs, names=None, hle=None, setjmps=frozenset(), hooks=frozenset(),
                 ss_points=frozenset(), ss_resume=frozenset(), exit_hooks=frozenset(), unwinds=frozenset()):
        self.img, self.funcs, self.names = img, funcs, names or {}
        self.hle = hle or {}
        self.setjmps = setjmps
        self.hooks = hooks  # entries that call sh4rt_hook (oracle checkpoints/trace)
        self.exit_hooks = exit_hooks  # functions whose rts calls sh4rt_hook_exit
        # functions that may return to their caller's caller (recomp.py load_unwinds):
        # a call to one returns from the calling function too when its rts went elsewhere
        self.unwinds = unwinds
        self.cov_index = {}   # entry -> index into sh4_cov_map (recomp.py sets it)
        # save states (config/savestate.txt, runtime/src/savestate.c): safe-point
        # functions call sh4rt_ss_point at entry; resumable functions track their
        # calls and can be re-entered just after any of them
        self.ss_points, self.ss_resume = ss_points, ss_resume
        self._ss_sites = None
        # every (function, resume site) emitted: dispatch.c's table, against
        # which a state's call chains are checked before a load
        self.ss_table = set()
        self.stats = {"dyn_calls": 0, "dyn_jumps": 0, "jtables": 0}
        WRITABLE_POOL.clear()
        WRITABLE_POOL.update(img.written_pool)
        for fn in funcs.values():
            for a, ins in list(fn.stream.items()) + list(fn.slots.items()):
                if ins is not None and ins.name == "mova":
                    WRITABLE_POOL.add((a & ~3) + 4 + ins.imm * 4)

    def call_expr(self, target):
        if target in self.funcs:
            return f"{fn_name(target)}(c);"
        return f"sh4_call(c, 0x{target:08X}u);"

    def slot_code(self, f, pc, state):
        s = f.slots.get(pc + 2)
        if s is None or s.delayed:
            return [f"sh4_illegal(c, 0x{pc + 2:08X}u); return; /* bad delay slot */"]
        # PC-relative loads in slots would need the branch-relative PC; the
        # game has none (checked), so emit_op's slot-address PC is fine.
        return emit_op(self.img, s, pc + 2, state)

    def function(self, f):
        img = self.img
        st = fpu_states(f)
        order = sorted(a for a in f.stream if a in st)
        labels = set(f.labels)
        # fallthrough gotos need labels
        nxt_of = {a: (order[k + 1] if k + 1 < len(order) else None) for k, a in enumerate(order)}
        falls = {}
        for a in order:
            i = f.stream[a]
            if i is None:
                continue
            if i.name in ("bt", "bf"):
                falls[a] = a + 2
            elif i.name in ("bt_s", "bf_s", "bsr", "jsr", "bsrf"):
                falls[a] = a + 4
            elif i.name in ("bra", "jmp", "braf", "rts", "rte"):
                continue
            else:
                falls[a] = a + 2
            if nxt_of[a] != falls[a]:
                labels.add(falls[a])

        # loop headers: targets of backward branches (interrupt poll sites)
        loop_heads = set()
        for a in order:
            i = f.stream[a]
            if i is None:
                continue
            if i.name in ("bt", "bf", "bt_s", "bf_s"):
                tg = [a + 4 + i.sdisp8 * 2]
            elif i.name == "bra":
                tg = [a + 4 + i.sdisp12 * 2]
            elif i.name == "braf":
                tg = f.jtables.get(a, [])
            else:
                continue
            loop_heads.update(t for t in tg if t <= a and t not in f.tails)

        # guest time: each block (label to the next label/terminator) adds its length
        block_len = {}
        cur = None
        for a in order:
            if a in labels or cur is None:
                cur = a
                block_len[cur] = 0
            i = f.stream[a]
            block_len[cur] += 2 if (i is not None and i.delayed) else 1
            if i is None or a not in falls:
                cur = None

        nm = self.names.get(f.entry)
        self._ss_sites = [] if f.entry in self.ss_resume else None
        out = [f"/* {nm} */" if nm else "",
               f"void {fn_name(f.entry)}(sh4_ctx *c) {{",
               "    @SS_RESUME@" if f.entry in self.ss_resume else "",
               f"    sh4rt_ss_point(c, 0x{f.entry:08X}u);" if f.entry in self.ss_points else "",
               f"    sh4rt_hook(c, 0x{f.entry:08X}u);" if f.entry in self.hooks else "",
               "    SH4_POLL(c);",
               # coverage (runtime/src/coverage.c): this function ran (one byte store)
               f"    SH4_COV({self.cov_index[f.entry]});" if f.entry in self.cov_index else ""]
        if order and order[0] != f.entry:
            # code below the entry (a branch target inlined into this
            # function) is emitted first in address order: jump over it
            labels.add(f.entry)
            out.append(f"    goto {label(f.entry)};")
        divu_end = {}   # fused unsigned division chains: address after the last DIV1 -> start
        consts = {}
        for a in order:
            if a in divu_end:
                # end of a fused chain (sh4_divu_chain): the steps above are the fallback
                out.append(f"DIVU_{divu_end.pop(a):08X}:;")
            if a in labels:
                out.append(f"{label(a)}:;")
                consts = {}
                if a in loop_heads and self._ss_sites is not None:
                    # save states: a fiber preempted in this poll resumes after it
                    out.append(f"    if (SH4_UNLIKELY(c->cycles >= c->next_event)) "
                               f"sh4rt_ss_poll(c, 0x{f.entry:08X}u, 0x{a | 1:08X}u);")
                    out.append(f"P_{a | 1:08X}:;")
                    self._ss_sites.append((a | 1, "P"))
                elif a in loop_heads:
                    out.append("    SH4_POLL(c);")
            if a in block_len:
                out.append(f"    SH4_TICK(c, {block_len[a]});")
            i = f.stream[a]
            s = st[a]
            body = []
            if i is None or i.name not in FLOW:
                body = emit_op(img, i, a, s)
                update_consts(consts, img, i, a)
            else:
                body = self.flow(f, a, i, s, consts)
            out.append(f"    /* {a:08X}: {disasm(i, a)} */")
            if i is not None and i.name == "div0u":
                ch = divu_chain(f, a, labels)
                if ch:
                    q, d, r, k = ch
                    end = a + 2 + 4 * k
                    body = body + [f"if (SH4_LIKELY(sh4_divu_chain(c, {q}, {d}, {r}, {k}))) goto DIVU_{a:08X};"]
                    divu_end[end] = a
                    self.stats["divu_chains"] = self.stats.get("divu_chains", 0) + 1
            if self._ss_sites is not None and i is not None and i.name == "sleep":
                # save states: a fiber preempted while sleeping resumes after it
                site = (a & 0x7FFFFFFF) | 1
                body = [f"sh4rt_ss_sleep(c, 0x{f.entry:08X}u, 0x{site:08X}u, 0x{a:08X}u);", f"P_{site:08X}:;"]
                self._ss_sites.append((site, "P"))
            out.extend("    " + l for l in body)
            if a in falls and nxt_of[a] != falls[a]:
                out.append(f"    goto {label(falls[a])};")
                consts = {}
        out.append("}")
        # entry poll: SH4_POLL_ENTRY lets the runtime shadow-check the whole
        # function (shadow.c); not for functions holding a host setjmp frame
        has_setjmp = any("SH4_SETJMP(" in l for l in out)
        if self._ss_sites is not None:
            # save states: the entry poll is a resume site too (site 1)
            if has_setjmp:
                ep = f"if (SH4_UNLIKELY(c->cycles >= c->next_event)) sh4rt_ss_poll(c, 0x{f.entry:08X}u, 1u);"
            else:
                ep = (f"if (SH4_UNLIKELY(c->cycles >= c->next_event) && "
                      f"sh4rt_ss_poll_entry(c, 0x{f.entry:08X}u, {fn_name(f.entry)})) return;")
            out[out.index("    SH4_POLL(c);")] = f"    {ep}\nP_00000001:;"
            self._ss_sites.append((1, "P"))
        elif not has_setjmp:
            out[out.index("    SH4_POLL(c);")] = f"    SH4_POLL_ENTRY(c, 0x{f.entry:08X}u, {fn_name(f.entry)});"
        if self._ss_sites is not None:
            # save-state resume: re-enter just after the call that was in
            # progress at the safe point (sh4rt_ss_resume makes that call first)
            sw = [f"if (SH4_UNLIKELY(sh4rt_ss_resuming)) switch (sh4rt_ss_resume(c, 0x{f.entry:08X}u)) {{"]
            sw += [f"    case 0x{r:08X}u: goto {k}_{r:08X};" for r, k in self._ss_sites]
            sw += ["    }", f"    sh4rt_ss_enter(c, 0x{f.entry:08X}u);"]
            out[out.index("    @SS_RESUME@")] = "    " + "\n".join(sw)
            self.ss_table.update((f.entry, r) for r, k in self._ss_sites)
            self._ss_sites = None
        return "\n".join(x for x in out if x != "")

    def tail(self, f, pc, call):
        """a tail call or a branch into another function (C call, then return);
        in a resumable function its frame stays the caller (save states): site
        = branch PC without bit 31 (calls use the return address, polls are odd)"""
        if self._ss_sites is None:
            return [f"{call} return;"]
        site = pc & 0x7FFFFFFF
        if (site, "T") not in self._ss_sites:
            self._ss_sites.append((site, "T"))
        return [f"sh4rt_ss_tail(c, 0x{f.entry:08X}u, 0x{site:08X}u); {call} T_{site:08X}:; return;"]

    def flow(self, f, pc, i, state, consts):
        nm = i.name
        after_branch = fpu_transfer(state, i)
        slot = lambda: self.slot_code(f, pc, after_branch)

        def go(t):
            if t in f.tails:
                return self.tail(f, pc, self.call_expr(t))
            return [f"goto {label(t)};"]

        if nm in ("bt", "bf"):
            t = pc + 4 + i.sdisp8 * 2
            cond = "c->t" if nm == "bt" else "!c->t"
            update_consts(consts, self.img, i, pc)
            return [f"if ({cond}) {{ {' '.join(go(t))} }}"]
        if nm in ("bt_s", "bf_s"):
            t = pc + 4 + i.sdisp8 * 2
            cond = "cond" if nm == "bt_s" else "!cond"
            lines = ["{", "    uint32_t cond = c->t;"] + ["    " + l for l in slot()] + \
                    [f"    if ({cond}) {{ {' '.join(go(t))} }}", "}"]
            update_consts(consts, self.img, f.slots.get(pc + 2), pc + 2)
            return lines
        if nm == "bra":
            t = pc + 4 + i.sdisp12 * 2
            return slot() + go(t)
        if nm in ("bsr", "jsr", "bsrf"):
            ret = pc + 4
            if nm == "bsr":
                tgt = f"0x{pc + 4 + i.sdisp12 * 2:08X}u"
                known = pc + 4 + i.sdisp12 * 2
            elif nm == "jsr":
                known = consts.get(i.n)
                tgt = R(i.n)
            else:
                known = None
                tgt = f"0x{pc + 4:08X}u + {R(i.n)}"
            lines = ["{", f"    uint32_t tgt = {tgt};", f"    c->pr = 0x{ret:08X}u;"]
            lines += ["    " + l for l in slot()]
            track = self._ss_sites is not None
            if track:   # save states: this frame's call in progress (see function())
                lines.append(f"    sh4rt_ss_call(c, 0x{f.entry:08X}u);")
            if known is not None and known in self.setjmps:
                # host setjmp in this frame, so a guest longjmp can come back here
                lines.append(f"    SH4_SETJMP(c, {fn_name(known)});")
            elif known is not None and known in self.funcs:
                lines.append(f"    {fn_name(known)}(c);")
            else:
                self.stats["dyn_calls"] += 1
                lines.append("    sh4_call(c, tgt);")
            if track and known is not None and known in self.setjmps:
                # a fiber parked in this setjmp: re-arm the host jmp_buf in
                # this frame, then wait for the longjmp (savestate.c)
                lines.append(f"    if (0) {{ J_{ret:08X}: if (!setjmp(*sh4rt_ss_rejmp(c))) sh4rt_ss_park(c); }}")
                lines.append(f"R_{ret:08X}:;")
                self._ss_sites.append((ret, "J"))
            elif track:
                lines.append(f"R_{ret:08X}:;")
                self._ss_sites.append((ret, "R"))
            if known is not None and known in self.unwinds:
                # the rts went to the return address this function's frame held (that
                # frame is gone): this function has returned
                lines.append(f"    if (c->pr != 0x{ret:08X}u) return;")
                self.stats["unwind_calls"] = self.stats.get("unwind_calls", 0) + 1
            lines.append("}")
            update_consts(consts, self.img, i, pc)
            update_consts(consts, self.img, f.slots.get(pc + 2), pc + 2)
            return lines
        if nm == "jmp":
            known = consts.get(i.n)
            lines = ["{", f"    uint32_t tgt = {R(i.n)};"] + ["    " + l for l in slot()]
            if known is not None and known in self.funcs:
                lines += ["    " + l for l in self.tail(f, pc, f"{fn_name(known)}(c);")]
            else:
                self.stats["dyn_jumps"] += 1
                lines += ["    " + l for l in self.tail(f, pc, "sh4_call(c, tgt);")]
            return lines + ["}"]
        if nm == "braf":
            lines = ["{", f"    uint32_t tgt = 0x{pc + 4:08X}u + {R(i.n)};"] + ["    " + l for l in slot()]
            tg = f.jtables.get(pc)
            if tg:
                self.stats["jtables"] += 1
                lines.append("    switch (tgt) {")
                for t in sorted(set(tg)):
                    lines.append(f"    case 0x{t:08X}u: goto {label(t)};")
                lines.append("    }")
            lines.append(f"    sh4_bad_jump(c, 0x{pc:08X}u, tgt); return;")
            return lines + ["}"]
        if nm == "rts":
            ex = [f"    sh4rt_hook_exit(c, 0x{f.entry:08X}u);"] if f.entry in self.exit_hooks else []
            return ["{"] + ["    " + l for l in slot()] + ex + ["    return;", "}"]
        if nm == "rte":
            return ["{"] + ["    " + l for l in slot()] + [f"    sh4_rte(c, 0x{pc:08X}u); return;", "}"]
        raise AssertionError(nm)
