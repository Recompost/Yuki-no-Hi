"""SH-4 instruction decoder (little-endian, 16-bit fixed-width).

Each opcode pattern is 16 characters, MSB first:
  0/1 fixed bit, n/m register fields, i immediate, d displacement.
A full 65536-entry table is built once, so decode() is a list lookup.
"""
from dataclasses import dataclass

# (pattern, mnemonic, flags)
#   flags: 'D' has delay slot, 'B' ends a basic block, 'C' call, 'X' not allowed in delay slot
PATTERNS = [
    # --- fixed ---
    ("0000000000001001", "nop", ""),
    ("0000000000001011", "rts", "DBX"),
    ("0000000000001000", "clrt", ""),
    ("0000000000011000", "sett", ""),
    ("0000000000101000", "clrmac", ""),
    ("0000000001001000", "clrs", ""),
    ("0000000001011000", "sets", ""),
    ("0000000000011001", "div0u", ""),
    ("0000000000011011", "sleep", ""),
    ("0000000000101011", "rte", "DBX"),
    ("0000000000111000", "ldtlb", ""),
    ("1111101111111101", "frchg", ""),
    ("1111001111111101", "fschg", ""),
    # --- 0xxx ---
    ("0000nnnn00000010", "stc_sr", ""),
    ("0000nnnn00010010", "stc_gbr", ""),
    ("0000nnnn00100010", "stc_vbr", ""),
    ("0000nnnn00110010", "stc_ssr", ""),
    ("0000nnnn01000010", "stc_spc", ""),
    ("0000nnnn00111010", "stc_sgr", ""),
    ("0000nnnn11111010", "stc_dbr", ""),
    ("0000nnnn1mmm0010", "stc_bank", ""),
    ("0000nnnn00000011", "bsrf", "DCX"),
    ("0000nnnn00100011", "braf", "DBX"),
    ("0000nnnn10000011", "pref", ""),
    ("0000nnnn10010011", "ocbi", ""),
    ("0000nnnn10100011", "ocbp", ""),
    ("0000nnnn10110011", "ocbwb", ""),
    ("0000nnnn11000011", "movca_l", ""),
    ("0000nnnnmmmm0100", "movb_s_r0", ""),   # mov.b Rm,@(R0,Rn)
    ("0000nnnnmmmm0101", "movw_s_r0", ""),
    ("0000nnnnmmmm0110", "movl_s_r0", ""),
    ("0000nnnnmmmm0111", "mul_l", ""),
    ("0000nnnn00001010", "sts_mach", ""),
    ("0000nnnn00011010", "sts_macl", ""),
    ("0000nnnn00101010", "sts_pr", ""),
    ("0000nnnn01011010", "sts_fpul", ""),
    ("0000nnnn01101010", "sts_fpscr", ""),
    ("0000nnnnmmmm1100", "movb_l_r0", ""),   # mov.b @(R0,Rm),Rn
    ("0000nnnnmmmm1101", "movw_l_r0", ""),
    ("0000nnnnmmmm1110", "movl_l_r0", ""),
    ("0000nnnnmmmm1111", "mac_l", ""),
    ("0000nnnn00101001", "movt", ""),
    # --- 1xxx ---
    ("0001nnnnmmmmdddd", "movl_s_disp", ""),  # mov.l Rm,@(disp*4,Rn)
    # --- 2xxx ---
    ("0010nnnnmmmm0000", "movb_s", ""),
    ("0010nnnnmmmm0001", "movw_s", ""),
    ("0010nnnnmmmm0010", "movl_s", ""),
    ("0010nnnnmmmm0100", "movb_s_dec", ""),
    ("0010nnnnmmmm0101", "movw_s_dec", ""),
    ("0010nnnnmmmm0110", "movl_s_dec", ""),
    ("0010nnnnmmmm0111", "div0s", ""),
    ("0010nnnnmmmm1000", "tst", ""),
    ("0010nnnnmmmm1001", "and", ""),
    ("0010nnnnmmmm1010", "xor", ""),
    ("0010nnnnmmmm1011", "or", ""),
    ("0010nnnnmmmm1100", "cmp_str", ""),
    ("0010nnnnmmmm1101", "xtrct", ""),
    ("0010nnnnmmmm1110", "mulu_w", ""),
    ("0010nnnnmmmm1111", "muls_w", ""),
    # --- 3xxx ---
    ("0011nnnnmmmm0000", "cmp_eq", ""),
    ("0011nnnnmmmm0010", "cmp_hs", ""),
    ("0011nnnnmmmm0011", "cmp_ge", ""),
    ("0011nnnnmmmm0100", "div1", ""),
    ("0011nnnnmmmm0101", "dmulu_l", ""),
    ("0011nnnnmmmm0110", "cmp_hi", ""),
    ("0011nnnnmmmm0111", "cmp_gt", ""),
    ("0011nnnnmmmm1000", "sub", ""),
    ("0011nnnnmmmm1010", "subc", ""),
    ("0011nnnnmmmm1011", "subv", ""),
    ("0011nnnnmmmm1100", "add", ""),
    ("0011nnnnmmmm1101", "dmuls_l", ""),
    ("0011nnnnmmmm1110", "addc", ""),
    ("0011nnnnmmmm1111", "addv", ""),
    # --- 4xxx ---
    ("0100nnnn00000000", "shll", ""),
    ("0100nnnn00000001", "shlr", ""),
    ("0100nnnn00000010", "stsl_mach", ""),
    ("0100nnnn00000011", "stcl_sr", ""),
    ("0100nnnn00000100", "rotl", ""),
    ("0100nnnn00000101", "rotr", ""),
    ("0100nnnn00000110", "ldsl_mach", ""),
    ("0100nnnn00000111", "ldcl_sr", ""),
    ("0100nnnn00001000", "shll2", ""),
    ("0100nnnn00001001", "shlr2", ""),
    ("0100nnnn00001010", "lds_mach", ""),
    ("0100nnnn00001011", "jsr", "DCX"),
    ("0100nnnn00001110", "ldc_sr", ""),
    ("0100nnnn00010000", "dt", ""),
    ("0100nnnn00010001", "cmp_pz", ""),
    ("0100nnnn00010010", "stsl_macl", ""),
    ("0100nnnn00010011", "stcl_gbr", ""),
    ("0100nnnn00010101", "cmp_pl", ""),
    ("0100nnnn00010110", "ldsl_macl", ""),
    ("0100nnnn00010111", "ldcl_gbr", ""),
    ("0100nnnn00011000", "shll8", ""),
    ("0100nnnn00011001", "shlr8", ""),
    ("0100nnnn00011010", "lds_macl", ""),
    ("0100nnnn00011011", "tas_b", ""),
    ("0100nnnn00011110", "ldc_gbr", ""),
    ("0100nnnn00100000", "shal", ""),
    ("0100nnnn00100001", "shar", ""),
    ("0100nnnn00100010", "stsl_pr", ""),
    ("0100nnnn00100011", "stcl_vbr", ""),
    ("0100nnnn00100100", "rotcl", ""),
    ("0100nnnn00100101", "rotcr", ""),
    ("0100nnnn00100110", "ldsl_pr", ""),
    ("0100nnnn00100111", "ldcl_vbr", ""),
    ("0100nnnn00101000", "shll16", ""),
    ("0100nnnn00101001", "shlr16", ""),
    ("0100nnnn00101010", "lds_pr", ""),
    ("0100nnnn00101011", "jmp", "DBX"),
    ("0100nnnn00101110", "ldc_vbr", ""),
    ("0100nnnn00110010", "stcl_sgr", ""),
    ("0100nnnn00110011", "stcl_ssr", ""),
    ("0100nnnn00110111", "ldcl_ssr", ""),
    ("0100nnnn00111110", "ldc_ssr", ""),
    ("0100nnnn01000011", "stcl_spc", ""),
    ("0100nnnn01000111", "ldcl_spc", ""),
    ("0100nnnn01001110", "ldc_spc", ""),
    ("0100nnnn01010010", "stsl_fpul", ""),
    ("0100nnnn01010110", "ldsl_fpul", ""),
    ("0100nnnn01011010", "lds_fpul", ""),
    ("0100nnnn01100010", "stsl_fpscr", ""),
    ("0100nnnn01100110", "ldsl_fpscr", ""),
    ("0100nnnn01101010", "lds_fpscr", ""),
    ("0100nnnn11110010", "stcl_dbr", ""),
    ("0100nnnn11110110", "ldcl_dbr", ""),
    ("0100nnnn11111010", "ldc_dbr", ""),
    ("0100nnnn1mmm0011", "stcl_bank", ""),
    ("0100nnnn1mmm0111", "ldcl_bank", ""),
    ("0100nnnn1mmm1110", "ldc_bank", ""),
    ("0100nnnnmmmm1100", "shad", ""),
    ("0100nnnnmmmm1101", "shld", ""),
    ("0100nnnnmmmm1111", "mac_w", ""),
    # --- 5xxx ---
    ("0101nnnnmmmmdddd", "movl_l_disp", ""),  # mov.l @(disp*4,Rm),Rn
    # --- 6xxx ---
    ("0110nnnnmmmm0000", "movb_l", ""),
    ("0110nnnnmmmm0001", "movw_l", ""),
    ("0110nnnnmmmm0010", "movl_l", ""),
    ("0110nnnnmmmm0011", "mov", ""),
    ("0110nnnnmmmm0100", "movb_l_inc", ""),
    ("0110nnnnmmmm0101", "movw_l_inc", ""),
    ("0110nnnnmmmm0110", "movl_l_inc", ""),
    ("0110nnnnmmmm0111", "not", ""),
    ("0110nnnnmmmm1000", "swap_b", ""),
    ("0110nnnnmmmm1001", "swap_w", ""),
    ("0110nnnnmmmm1010", "negc", ""),
    ("0110nnnnmmmm1011", "neg", ""),
    ("0110nnnnmmmm1100", "extu_b", ""),
    ("0110nnnnmmmm1101", "extu_w", ""),
    ("0110nnnnmmmm1110", "exts_b", ""),
    ("0110nnnnmmmm1111", "exts_w", ""),
    # --- 7xxx ---
    ("0111nnnniiiiiiii", "add_imm", ""),
    # --- 8xxx ---
    ("10000000nnnndddd", "movb_s_disp", ""),  # mov.b R0,@(disp,Rn)
    ("10000001nnnndddd", "movw_s_disp", ""),  # mov.w R0,@(disp*2,Rn)
    ("10000100mmmmdddd", "movb_l_disp", ""),  # mov.b @(disp,Rm),R0
    ("10000101mmmmdddd", "movw_l_disp", ""),  # mov.w @(disp*2,Rm),R0
    ("10001000iiiiiiii", "cmp_eq_imm", ""),
    ("10001001dddddddd", "bt", "BX"),
    ("10001011dddddddd", "bf", "BX"),
    ("10001101dddddddd", "bt_s", "DBX"),
    ("10001111dddddddd", "bf_s", "DBX"),
    # --- 9xxx ---
    ("1001nnnndddddddd", "movw_pc", ""),
    # --- Axxx / Bxxx ---
    ("1010dddddddddddd", "bra", "DBX"),
    ("1011dddddddddddd", "bsr", "DCX"),
    # --- Cxxx ---
    ("11000000dddddddd", "movb_s_gbr", ""),
    ("11000001dddddddd", "movw_s_gbr", ""),
    ("11000010dddddddd", "movl_s_gbr", ""),
    ("11000011iiiiiiii", "trapa", "X"),
    ("11000100dddddddd", "movb_l_gbr", ""),
    ("11000101dddddddd", "movw_l_gbr", ""),
    ("11000110dddddddd", "movl_l_gbr", ""),
    ("11000111dddddddd", "mova", "X"),
    ("11001000iiiiiiii", "tst_imm", ""),
    ("11001001iiiiiiii", "and_imm", ""),
    ("11001010iiiiiiii", "xor_imm", ""),
    ("11001011iiiiiiii", "or_imm", ""),
    ("11001100iiiiiiii", "tstb_gbr", ""),
    ("11001101iiiiiiii", "andb_gbr", ""),
    ("11001110iiiiiiii", "xorb_gbr", ""),
    ("11001111iiiiiiii", "orb_gbr", ""),
    # --- Dxxx / Exxx ---
    ("1101nnnndddddddd", "movl_pc", ""),
    ("1110nnnniiiiiiii", "mov_imm", ""),
    # --- Fxxx (FPU) ---
    ("1111nnnnmmmm0000", "fadd", ""),
    ("1111nnnnmmmm0001", "fsub", ""),
    ("1111nnnnmmmm0010", "fmul", ""),
    ("1111nnnnmmmm0011", "fdiv", ""),
    ("1111nnnnmmmm0100", "fcmp_eq", ""),
    ("1111nnnnmmmm0101", "fcmp_gt", ""),
    ("1111nnnnmmmm0110", "fmov_l_r0", ""),   # fmov @(R0,Rm),FRn
    ("1111nnnnmmmm0111", "fmov_s_r0", ""),   # fmov FRm,@(R0,Rn)
    ("1111nnnnmmmm1000", "fmov_l", ""),      # fmov @Rm,FRn
    ("1111nnnnmmmm1001", "fmov_l_inc", ""),  # fmov @Rm+,FRn
    ("1111nnnnmmmm1010", "fmov_s", ""),      # fmov FRm,@Rn
    ("1111nnnnmmmm1011", "fmov_s_dec", ""),  # fmov FRm,@-Rn
    ("1111nnnnmmmm1100", "fmov", ""),
    ("1111nnnnmmmm1110", "fmac", ""),
    ("1111nnnn00001101", "fsts", ""),
    ("1111mmmm00011101", "flds", ""),
    ("1111nnnn00101101", "float", ""),
    ("1111mmmm00111101", "ftrc", ""),
    ("1111nnnn01001101", "fneg", ""),
    ("1111nnnn01011101", "fabs", ""),
    ("1111nnnn01101101", "fsqrt", ""),
    ("1111nnnn01111101", "fsrra", ""),
    ("1111nnnn10001101", "fldi0", ""),
    ("1111nnnn10011101", "fldi1", ""),
    ("1111nnnn10101101", "fcnvsd", ""),
    ("1111mmmm10111101", "fcnvds", ""),
    ("1111nnmm11101101", "fipr", ""),       # n,m are 2-bit vector indices
    ("1111nn0111111101", "ftrv", ""),
    ("1111nnn011111101", "fsca", ""),
]


@dataclass(frozen=True)
class Insn:
    op: int
    name: str
    n: int
    m: int
    imm: int    # raw immediate/displacement bits
    flags: str

    @property
    def delayed(self):
        return "D" in self.flags

    @property
    def ends_block(self):
        return "B" in self.flags

    @property
    def is_call(self):
        return "C" in self.flags

    @property
    def simm8(self):
        return self.imm - 0x100 if self.imm & 0x80 else self.imm

    @property
    def sdisp8(self):
        return self.simm8

    @property
    def sdisp12(self):
        return self.imm - 0x1000 if self.imm & 0x800 else self.imm


def _compile():
    compiled = []
    for pat, name, flags in PATTERNS:
        assert len(pat) == 16, pat
        mask = val = 0
        fields = {}
        for i, ch in enumerate(pat):
            bit = 15 - i
            if ch in "01":
                mask |= 1 << bit
                val |= int(ch) << bit
            else:
                fields.setdefault(ch, []).append(bit)
        compiled.append((bin(mask).count("1"), mask, val, name, flags, fields))
    # most specific first
    compiled.sort(key=lambda c: -c[0])
    return compiled


def _field(op, bits):
    v = 0
    for b in bits:  # bits listed MSB first
        v = (v << 1) | ((op >> b) & 1)
    return v


def _build_table():
    compiled = _compile()
    table = [None] * 65536
    for op in range(65536):
        for _, mask, val, name, flags, fields in compiled:
            if op & mask == val:
                n = _field(op, fields["n"]) if "n" in fields else 0
                m = _field(op, fields["m"]) if "m" in fields else 0
                imm = 0
                for k in ("i", "d"):
                    if k in fields:
                        imm = _field(op, fields[k])
                table[op] = Insn(op, name, n, m, imm, flags)
                break
    return table


TABLE = _build_table()


def decode(op):
    """Return Insn, or None for an illegal/unknown opcode."""
    return TABLE[op]


def disasm(insn, pc):
    """Human-readable text (for comments in generated code)."""
    if insn is None:
        return "<illegal>"
    nm, n, m = insn.name, insn.n, insn.m
    if nm in ("bt", "bf", "bt_s", "bf_s"):
        return f"{nm.replace('_', '/')} 0x{pc + 4 + insn.sdisp8 * 2:08x}"
    if nm in ("bra", "bsr"):
        return f"{nm} 0x{pc + 4 + insn.sdisp12 * 2:08x}"
    if nm == "movl_pc":
        return f"mov.l @(0x{(pc & ~3) + 4 + insn.imm * 4:08x}),r{n}"
    if nm == "movw_pc":
        return f"mov.w @(0x{pc + 4 + insn.imm * 2:08x}),r{n}"
    if nm == "mova":
        return f"mova 0x{(pc & ~3) + 4 + insn.imm * 4:08x},r0"
    if nm in ("mov_imm", "add_imm"):
        return f"{nm[:-4]} #{insn.simm8},r{n}"
    parts = [nm]
    if "n" in _fields_of(nm):
        parts.append(f"n={n}")
    if "m" in _fields_of(nm):
        parts.append(f"m={m}")
    if _has_imm(nm):
        parts.append(f"#{insn.imm}")
    return " ".join(parts)


_FIELDS = {}
for _pat, _name, _fl in PATTERNS:
    _FIELDS[_name] = _pat


def _fields_of(name):
    return _FIELDS.get(name, "")


def _has_imm(name):
    p = _FIELDS.get(name, "")
    return "i" in p or "d" in p
