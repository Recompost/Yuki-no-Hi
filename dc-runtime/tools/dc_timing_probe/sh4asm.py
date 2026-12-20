#!/usr/bin/env python3
"""Minimal SH-4 (little-endian) assembler for the Dreamcast timing probe.

Original work, MIT licence (see the repository's LICENSE).  It covers the
subset of the SH-4 instruction set the probe needs plus most of the rest of
the integer and single-precision FPU instructions; encodings are written out
from the SH-4 programming manual's opcode tables and are cross-checked
against the repository's independent decoder (recomp/sh4/decode.py) by
verify_image() after every build.

Syntax (GNU-as flavoured):
  label:                     labels (letters, digits, _ and .)
  mov.l  @(8,r4),r1          instruction, operands separated by commas
  ! comment   ; comment      comments ('!' or ';' outside quotes)
  li     r1, EXPR            pseudo: load a 32-bit constant (mov.l from the
                             next .pool)
  mov.l  label,rN            PC-relative load (also mov.w, mova)
  .org EXPR                  load address (first statement only)
  .equ NAME, EXPR            constant
  .align N                   pad to N bytes (nop words where possible)
  .byte/.word/.long EXPR,..  data
  .ascii "s" / .asciz "s"    strings
  .space N[, FILL]           N bytes of FILL (default 0)
  .incbin "file"             the file's bytes (looked up in the include dirs)
  .pool                      emit pending li constants here (4-aligned)
  .include "file"            textual include (relative to the including file,
                             then Assembler(include_dirs=...))
  .rept N / .endr            repeat a block
  .macro NAME a,b / .endm    macro; \\a, \\b substituted, \\@ = unique number
  .assert EXPR, "msg"        checked in the final pass
Expressions are Python expressions over the defined symbols (integers).
"""
import os
import re
import struct
import sys

# ----------------------------------------------------------------------------
# Instruction table: (mnemonic, operand specs, 16-bit pattern, decode.py name)
#
# Pattern letters: n/m register fields, i immediate, d displacement,
# 0/1 fixed bits.  Operand specs:
#   Rn Rm R0           general registers (R0 = must be r0)
#   #s8 #u8            8-bit immediate (signed / unsigned) into i
#   @Rn @Rm @Rn+ @Rm+ @-Rn
#   @(dS,Rn) @(dS,Rm)  displacement scaled by S (1, 2 or 4) into d
#   @(R0,Rn) @(R0,Rm) @(R0,GBR) @(dS,GBR)
#   PCS                PC-relative literal (mov.w: S=2, mov.l/mova: S=4)
#   B8 B12             branch targets
#   FRn FRm FR0 FVn FVm XMTRX
#   DRn                an even FR pair (dr0..dr14) in a 3-bit field (fsca)
#   SR GBR VBR SSR SPC SGR DBR MACH MACL PR FPUL FPSCR   literal names
# ----------------------------------------------------------------------------
TABLE = [
    ("nop", (), "0000000000001001", "nop"),
    ("rts", (), "0000000000001011", "rts"),
    ("clrt", (), "0000000000001000", "clrt"),
    ("sett", (), "0000000000011000", "sett"),
    ("clrmac", (), "0000000000101000", "clrmac"),
    ("clrs", (), "0000000001001000", "clrs"),
    ("sets", (), "0000000001011000", "sets"),
    ("div0u", (), "0000000000011001", "div0u"),
    ("sleep", (), "0000000000011011", "sleep"),
    ("rte", (), "0000000000101011", "rte"),
    ("frchg", (), "1111101111111101", "frchg"),
    ("fschg", (), "1111001111111101", "fschg"),

    # data transfer
    ("mov", ("Rm", "Rn"), "0110nnnnmmmm0011", "mov"),
    ("mov", ("#s8", "Rn"), "1110nnnniiiiiiii", "mov_imm"),
    ("mov.w", ("PC2", "Rn"), "1001nnnndddddddd", "movw_pc"),
    ("mov.l", ("PC4", "Rn"), "1101nnnndddddddd", "movl_pc"),
    ("mova", ("PC4", "R0"), "11000111dddddddd", "mova"),
    ("mov.b", ("Rm", "@Rn"), "0010nnnnmmmm0000", "movb_s"),
    ("mov.w", ("Rm", "@Rn"), "0010nnnnmmmm0001", "movw_s"),
    ("mov.l", ("Rm", "@Rn"), "0010nnnnmmmm0010", "movl_s"),
    ("mov.b", ("@Rm", "Rn"), "0110nnnnmmmm0000", "movb_l"),
    ("mov.w", ("@Rm", "Rn"), "0110nnnnmmmm0001", "movw_l"),
    ("mov.l", ("@Rm", "Rn"), "0110nnnnmmmm0010", "movl_l"),
    ("mov.b", ("Rm", "@-Rn"), "0010nnnnmmmm0100", "movb_s_dec"),
    ("mov.w", ("Rm", "@-Rn"), "0010nnnnmmmm0101", "movw_s_dec"),
    ("mov.l", ("Rm", "@-Rn"), "0010nnnnmmmm0110", "movl_s_dec"),
    ("mov.b", ("@Rm+", "Rn"), "0110nnnnmmmm0100", "movb_l_inc"),
    ("mov.w", ("@Rm+", "Rn"), "0110nnnnmmmm0101", "movw_l_inc"),
    ("mov.l", ("@Rm+", "Rn"), "0110nnnnmmmm0110", "movl_l_inc"),
    ("mov.b", ("R0", "@(d1,Rn)"), "10000000nnnndddd", "movb_s_disp"),
    ("mov.w", ("R0", "@(d2,Rn)"), "10000001nnnndddd", "movw_s_disp"),
    ("mov.l", ("Rm", "@(d4,Rn)"), "0001nnnnmmmmdddd", "movl_s_disp"),
    ("mov.b", ("@(d1,Rm)", "R0"), "10000100mmmmdddd", "movb_l_disp"),
    ("mov.w", ("@(d2,Rm)", "R0"), "10000101mmmmdddd", "movw_l_disp"),
    ("mov.l", ("@(d4,Rm)", "Rn"), "0101nnnnmmmmdddd", "movl_l_disp"),
    ("mov.b", ("Rm", "@(R0,Rn)"), "0000nnnnmmmm0100", "movb_s_r0"),
    ("mov.w", ("Rm", "@(R0,Rn)"), "0000nnnnmmmm0101", "movw_s_r0"),
    ("mov.l", ("Rm", "@(R0,Rn)"), "0000nnnnmmmm0110", "movl_s_r0"),
    ("mov.b", ("@(R0,Rm)", "Rn"), "0000nnnnmmmm1100", "movb_l_r0"),
    ("mov.w", ("@(R0,Rm)", "Rn"), "0000nnnnmmmm1101", "movw_l_r0"),
    ("mov.l", ("@(R0,Rm)", "Rn"), "0000nnnnmmmm1110", "movl_l_r0"),
    ("mov.b", ("R0", "@(d1,GBR)"), "11000000dddddddd", "movb_s_gbr"),
    ("mov.w", ("R0", "@(d2,GBR)"), "11000001dddddddd", "movw_s_gbr"),
    ("mov.l", ("R0", "@(d4,GBR)"), "11000010dddddddd", "movl_s_gbr"),
    ("mov.b", ("@(d1,GBR)", "R0"), "11000100dddddddd", "movb_l_gbr"),
    ("mov.w", ("@(d2,GBR)", "R0"), "11000101dddddddd", "movw_l_gbr"),
    ("mov.l", ("@(d4,GBR)", "R0"), "11000110dddddddd", "movl_l_gbr"),
    ("movt", ("Rn",), "0000nnnn00101001", "movt"),
    ("movca.l", ("R0", "@Rn"), "0000nnnn11000011", "movca_l"),
    ("swap.b", ("Rm", "Rn"), "0110nnnnmmmm1000", "swap_b"),
    ("swap.w", ("Rm", "Rn"), "0110nnnnmmmm1001", "swap_w"),
    ("xtrct", ("Rm", "Rn"), "0010nnnnmmmm1101", "xtrct"),

    # arithmetic
    ("add", ("Rm", "Rn"), "0011nnnnmmmm1100", "add"),
    ("add", ("#s8", "Rn"), "0111nnnniiiiiiii", "add_imm"),
    ("addc", ("Rm", "Rn"), "0011nnnnmmmm1110", "addc"),
    ("addv", ("Rm", "Rn"), "0011nnnnmmmm1111", "addv"),
    ("cmp/eq", ("#s8", "R0"), "10001000iiiiiiii", "cmp_eq_imm"),
    ("cmp/eq", ("Rm", "Rn"), "0011nnnnmmmm0000", "cmp_eq"),
    ("cmp/hs", ("Rm", "Rn"), "0011nnnnmmmm0010", "cmp_hs"),
    ("cmp/ge", ("Rm", "Rn"), "0011nnnnmmmm0011", "cmp_ge"),
    ("cmp/hi", ("Rm", "Rn"), "0011nnnnmmmm0110", "cmp_hi"),
    ("cmp/gt", ("Rm", "Rn"), "0011nnnnmmmm0111", "cmp_gt"),
    ("cmp/pz", ("Rn",), "0100nnnn00010001", "cmp_pz"),
    ("cmp/pl", ("Rn",), "0100nnnn00010101", "cmp_pl"),
    ("cmp/str", ("Rm", "Rn"), "0010nnnnmmmm1100", "cmp_str"),
    ("div1", ("Rm", "Rn"), "0011nnnnmmmm0100", "div1"),
    ("div0s", ("Rm", "Rn"), "0010nnnnmmmm0111", "div0s"),
    ("dmuls.l", ("Rm", "Rn"), "0011nnnnmmmm1101", "dmuls_l"),
    ("dmulu.l", ("Rm", "Rn"), "0011nnnnmmmm0101", "dmulu_l"),
    ("dt", ("Rn",), "0100nnnn00010000", "dt"),
    ("exts.b", ("Rm", "Rn"), "0110nnnnmmmm1110", "exts_b"),
    ("exts.w", ("Rm", "Rn"), "0110nnnnmmmm1111", "exts_w"),
    ("extu.b", ("Rm", "Rn"), "0110nnnnmmmm1100", "extu_b"),
    ("extu.w", ("Rm", "Rn"), "0110nnnnmmmm1101", "extu_w"),
    ("mac.l", ("@Rm+", "@Rn+"), "0000nnnnmmmm1111", "mac_l"),
    ("mac.w", ("@Rm+", "@Rn+"), "0100nnnnmmmm1111", "mac_w"),
    ("mul.l", ("Rm", "Rn"), "0000nnnnmmmm0111", "mul_l"),
    ("muls.w", ("Rm", "Rn"), "0010nnnnmmmm1111", "muls_w"),
    ("mulu.w", ("Rm", "Rn"), "0010nnnnmmmm1110", "mulu_w"),
    ("neg", ("Rm", "Rn"), "0110nnnnmmmm1011", "neg"),
    ("negc", ("Rm", "Rn"), "0110nnnnmmmm1010", "negc"),
    ("sub", ("Rm", "Rn"), "0011nnnnmmmm1000", "sub"),
    ("subc", ("Rm", "Rn"), "0011nnnnmmmm1010", "subc"),
    ("subv", ("Rm", "Rn"), "0011nnnnmmmm1011", "subv"),

    # logic
    ("and", ("Rm", "Rn"), "0010nnnnmmmm1001", "and"),
    ("and", ("#u8", "R0"), "11001001iiiiiiii", "and_imm"),
    ("and.b", ("#u8", "@(R0,GBR)"), "11001101iiiiiiii", "andb_gbr"),
    ("not", ("Rm", "Rn"), "0110nnnnmmmm0111", "not"),
    ("or", ("Rm", "Rn"), "0010nnnnmmmm1011", "or"),
    ("or", ("#u8", "R0"), "11001011iiiiiiii", "or_imm"),
    ("or.b", ("#u8", "@(R0,GBR)"), "11001111iiiiiiii", "orb_gbr"),
    ("tas.b", ("@Rn",), "0100nnnn00011011", "tas_b"),
    ("tst", ("Rm", "Rn"), "0010nnnnmmmm1000", "tst"),
    ("tst", ("#u8", "R0"), "11001000iiiiiiii", "tst_imm"),
    ("tst.b", ("#u8", "@(R0,GBR)"), "11001100iiiiiiii", "tstb_gbr"),
    ("xor", ("Rm", "Rn"), "0010nnnnmmmm1010", "xor"),
    ("xor", ("#u8", "R0"), "11001010iiiiiiii", "xor_imm"),
    ("xor.b", ("#u8", "@(R0,GBR)"), "11001110iiiiiiii", "xorb_gbr"),

    # shifts
    ("rotl", ("Rn",), "0100nnnn00000100", "rotl"),
    ("rotr", ("Rn",), "0100nnnn00000101", "rotr"),
    ("rotcl", ("Rn",), "0100nnnn00100100", "rotcl"),
    ("rotcr", ("Rn",), "0100nnnn00100101", "rotcr"),
    ("shad", ("Rm", "Rn"), "0100nnnnmmmm1100", "shad"),
    ("shld", ("Rm", "Rn"), "0100nnnnmmmm1101", "shld"),
    ("shal", ("Rn",), "0100nnnn00100000", "shal"),
    ("shar", ("Rn",), "0100nnnn00100001", "shar"),
    ("shll", ("Rn",), "0100nnnn00000000", "shll"),
    ("shlr", ("Rn",), "0100nnnn00000001", "shlr"),
    ("shll2", ("Rn",), "0100nnnn00001000", "shll2"),
    ("shlr2", ("Rn",), "0100nnnn00001001", "shlr2"),
    ("shll8", ("Rn",), "0100nnnn00011000", "shll8"),
    ("shlr8", ("Rn",), "0100nnnn00011001", "shlr8"),
    ("shll16", ("Rn",), "0100nnnn00101000", "shll16"),
    ("shlr16", ("Rn",), "0100nnnn00101001", "shlr16"),

    # branches
    ("bf", ("B8",), "10001011dddddddd", "bf"),
    ("bf/s", ("B8",), "10001111dddddddd", "bf_s"),
    ("bt", ("B8",), "10001001dddddddd", "bt"),
    ("bt/s", ("B8",), "10001101dddddddd", "bt_s"),
    ("bra", ("B12",), "1010dddddddddddd", "bra"),
    ("bsr", ("B12",), "1011dddddddddddd", "bsr"),
    ("braf", ("Rn",), "0000nnnn00100011", "braf"),
    ("bsrf", ("Rn",), "0000nnnn00000011", "bsrf"),
    ("jmp", ("@Rn",), "0100nnnn00101011", "jmp"),
    ("jsr", ("@Rn",), "0100nnnn00001011", "jsr"),

    # system
    ("ldc", ("Rn", "SR"), "0100nnnn00001110", "ldc_sr"),
    ("ldc", ("Rn", "GBR"), "0100nnnn00011110", "ldc_gbr"),
    ("ldc", ("Rn", "VBR"), "0100nnnn00101110", "ldc_vbr"),
    ("ldc.l", ("@Rn+", "SR"), "0100nnnn00000111", "ldcl_sr"),
    ("ldc.l", ("@Rn+", "GBR"), "0100nnnn00010111", "ldcl_gbr"),
    ("lds", ("Rn", "MACH"), "0100nnnn00001010", "lds_mach"),
    ("lds", ("Rn", "MACL"), "0100nnnn00011010", "lds_macl"),
    ("lds", ("Rn", "PR"), "0100nnnn00101010", "lds_pr"),
    ("lds", ("Rn", "FPUL"), "0100nnnn01011010", "lds_fpul"),
    ("lds", ("Rn", "FPSCR"), "0100nnnn01101010", "lds_fpscr"),
    ("lds.l", ("@Rn+", "MACH"), "0100nnnn00000110", "ldsl_mach"),
    ("lds.l", ("@Rn+", "MACL"), "0100nnnn00010110", "ldsl_macl"),
    ("lds.l", ("@Rn+", "PR"), "0100nnnn00100110", "ldsl_pr"),
    ("lds.l", ("@Rn+", "FPUL"), "0100nnnn01010110", "ldsl_fpul"),
    ("lds.l", ("@Rn+", "FPSCR"), "0100nnnn01100110", "ldsl_fpscr"),
    ("stc", ("SR", "Rn"), "0000nnnn00000010", "stc_sr"),
    ("stc", ("GBR", "Rn"), "0000nnnn00010010", "stc_gbr"),
    ("stc", ("VBR", "Rn"), "0000nnnn00100010", "stc_vbr"),
    ("stc", ("SSR", "Rn"), "0000nnnn00110010", "stc_ssr"),
    ("stc", ("SPC", "Rn"), "0000nnnn01000010", "stc_spc"),
    ("stc", ("SGR", "Rn"), "0000nnnn00111010", "stc_sgr"),
    ("stc", ("DBR", "Rn"), "0000nnnn11111010", "stc_dbr"),
    ("ldc", ("Rn", "SSR"), "0100nnnn00111110", "ldc_ssr"),
    ("ldc", ("Rn", "SPC"), "0100nnnn01001110", "ldc_spc"),
    ("stc.l", ("SR", "@-Rn"), "0100nnnn00000011", "stcl_sr"),
    ("stc.l", ("GBR", "@-Rn"), "0100nnnn00010011", "stcl_gbr"),
    ("sts", ("MACH", "Rn"), "0000nnnn00001010", "sts_mach"),
    ("sts", ("MACL", "Rn"), "0000nnnn00011010", "sts_macl"),
    ("sts", ("PR", "Rn"), "0000nnnn00101010", "sts_pr"),
    ("sts", ("FPUL", "Rn"), "0000nnnn01011010", "sts_fpul"),
    ("sts", ("FPSCR", "Rn"), "0000nnnn01101010", "sts_fpscr"),
    ("sts.l", ("MACH", "@-Rn"), "0100nnnn00000010", "stsl_mach"),
    ("sts.l", ("MACL", "@-Rn"), "0100nnnn00010010", "stsl_macl"),
    ("sts.l", ("PR", "@-Rn"), "0100nnnn00100010", "stsl_pr"),
    ("sts.l", ("FPUL", "@-Rn"), "0100nnnn01010010", "stsl_fpul"),
    ("sts.l", ("FPSCR", "@-Rn"), "0100nnnn01100010", "stsl_fpscr"),
    ("pref", ("@Rn",), "0000nnnn10000011", "pref"),
    ("ocbi", ("@Rn",), "0000nnnn10010011", "ocbi"),
    ("ocbp", ("@Rn",), "0000nnnn10100011", "ocbp"),
    ("ocbwb", ("@Rn",), "0000nnnn10110011", "ocbwb"),
    ("trapa", ("#u8",), "11000011iiiiiiii", "trapa"),

    # FPU (single precision forms; FPSCR.PR = 0, SZ = 0)
    ("fadd", ("FRm", "FRn"), "1111nnnnmmmm0000", "fadd"),
    ("fsub", ("FRm", "FRn"), "1111nnnnmmmm0001", "fsub"),
    ("fmul", ("FRm", "FRn"), "1111nnnnmmmm0010", "fmul"),
    ("fdiv", ("FRm", "FRn"), "1111nnnnmmmm0011", "fdiv"),
    ("fcmp/eq", ("FRm", "FRn"), "1111nnnnmmmm0100", "fcmp_eq"),
    ("fcmp/gt", ("FRm", "FRn"), "1111nnnnmmmm0101", "fcmp_gt"),
    ("fmov.s", ("@(R0,Rm)", "FRn"), "1111nnnnmmmm0110", "fmov_l_r0"),
    ("fmov.s", ("FRm", "@(R0,Rn)"), "1111nnnnmmmm0111", "fmov_s_r0"),
    ("fmov.s", ("@Rm", "FRn"), "1111nnnnmmmm1000", "fmov_l"),
    ("fmov.s", ("@Rm+", "FRn"), "1111nnnnmmmm1001", "fmov_l_inc"),
    ("fmov.s", ("FRm", "@Rn"), "1111nnnnmmmm1010", "fmov_s"),
    ("fmov.s", ("FRm", "@-Rn"), "1111nnnnmmmm1011", "fmov_s_dec"),
    ("fmov", ("FRm", "FRn"), "1111nnnnmmmm1100", "fmov"),
    ("fmac", ("FR0", "FRm", "FRn"), "1111nnnnmmmm1110", "fmac"),
    ("fsts", ("FPUL", "FRn"), "1111nnnn00001101", "fsts"),
    ("flds", ("FRm", "FPUL"), "1111mmmm00011101", "flds"),
    ("float", ("FPUL", "FRn"), "1111nnnn00101101", "float"),
    ("ftrc", ("FRm", "FPUL"), "1111mmmm00111101", "ftrc"),
    ("fneg", ("FRn",), "1111nnnn01001101", "fneg"),
    ("fabs", ("FRn",), "1111nnnn01011101", "fabs"),
    ("fsqrt", ("FRn",), "1111nnnn01101101", "fsqrt"),
    ("fsrra", ("FRn",), "1111nnnn01111101", "fsrra"),
    ("fldi0", ("FRn",), "1111nnnn10001101", "fldi0"),
    ("fldi1", ("FRn",), "1111nnnn10011101", "fldi1"),
    ("fipr", ("FVm", "FVn"), "1111nnmm11101101", "fipr"),
    ("ftrv", ("XMTRX", "FVn"), "1111nn0111111101", "ftrv"),
    ("fsca", ("FPUL", "DRn"), "1111nnn011111101", "fsca"),
    # double-precision conversions (FPSCR.PR = 1): DRn written as its even FR
    ("fcnvsd", ("FPUL", "FRn"), "1111nnnn10101101", "fcnvsd"),
    ("fcnvds", ("FRm", "FPUL"), "1111mmmm10111101", "fcnvds"),
]

SPECIALS = {"sr", "gbr", "vbr", "ssr", "spc", "sgr", "dbr", "mach", "macl", "pr", "fpul",
            "fpscr", "xmtrx"}

BY_MNEM = {}
for _e in TABLE:
    BY_MNEM.setdefault(_e[0], []).append(_e)


class AsmError(Exception):
    pass


# ----------------------------------------------------------------------------
# operand parsing
# ----------------------------------------------------------------------------
_REG = re.compile(r"^r(1[0-5]|[0-9])$")
_FR = re.compile(r"^fr(1[0-5]|[0-9])$")
_FV = re.compile(r"^fv(0|4|8|12)$")
_DR = re.compile(r"^dr(0|2|4|6|8|10|12|14)$")


def split_operands(s):
    out, depth, cur, q = [], 0, "", False
    for ch in s:
        if ch == '"':
            q = not q
        if not q and ch == "(":
            depth += 1
        elif not q and ch == ")":
            depth -= 1
        if ch == "," and depth == 0 and not q:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def reg_num(s):
    m = _REG.match(s.lower())
    return int(m.group(1)) if m else None


def parse_operand(s):
    """-> (kind, payload)"""
    t = s.strip()
    tl = t.lower().replace(" ", "")
    if reg_num(tl) is not None:
        return ("R", reg_num(tl))
    m = _FR.match(tl)
    if m:
        return ("FR", int(m.group(1)))
    m = _FV.match(tl)
    if m:
        return ("FV", int(m.group(1)) // 4)
    m = _DR.match(tl)
    if m:
        return ("DR", int(m.group(1)) // 2)
    if tl in SPECIALS:
        return ("S", tl)
    if t.startswith("#"):
        return ("IMM", t[1:].strip())
    if tl.startswith("@"):
        body = tl[1:]
        if body.startswith("-") and reg_num(body[1:]) is not None:
            return ("DEC", reg_num(body[1:]))
        if body.endswith("+") and reg_num(body[:-1]) is not None:
            return ("INC", reg_num(body[:-1]))
        if reg_num(body) is not None:
            return ("IND", reg_num(body))
        if body.startswith("(") and body.endswith(")"):
            # keep original case for the expression part
            inner = t.strip()[1:].strip()[1:-1]
            parts = split_operands(inner)
            if len(parts) != 2:
                raise AsmError(f"bad operand {s}")
            a, b = parts[0].strip(), parts[1].strip().lower()
            if a.lower() == "r0" and reg_num(b) is not None:
                return ("IDX", reg_num(b))
            if a.lower() == "r0" and b == "gbr":
                return ("GIDX", None)
            if b == "gbr":
                return ("GDISP", a)
            if b == "pc":
                return ("PCREL", a)
            if reg_num(b) is not None:
                return ("DISP", (a, reg_num(b)))
        raise AsmError(f"bad operand {s}")
    return ("EXPR", t)


# ----------------------------------------------------------------------------
# assembler
# ----------------------------------------------------------------------------
class Item:
    """One emitted unit: an instruction or data."""
    __slots__ = ("addr", "size", "kind", "args", "src", "loc", "expect")

    def __init__(self, addr, size, kind, args, src, loc):
        self.addr, self.size, self.kind, self.args = addr, size, kind, args
        self.src, self.loc = src, loc
        self.expect = None


class Assembler:
    def __init__(self, defines=None, include_dirs=None):
        self.include_dirs = list(include_dirs or [])
        self.symbols = dict(defines or {})
        self.fixed = set(self.symbols)      # -D NAME=VALUE: wins over .equ
        self.macro_counter = 0

    # ---- source reading: includes, macros, .rept ----
    def read_lines(self, path):
        out = []
        base = os.path.dirname(os.path.abspath(path))
        with open(path, "r", encoding="utf-8") as f:
            for no, line in enumerate(f, 1):
                s = strip_comment(line).strip()
                m = re.match(r'^\.include\s+"([^"]+)"$', s)
                if m:
                    cand = [os.path.join(d, m.group(1)) for d in [base] + self.include_dirs]
                    found = next((c for c in cand if os.path.exists(c)), cand[0])
                    out.extend(self.read_lines(found))
                else:
                    out.append((s, f"{os.path.basename(path)}:{no}"))
        return out

    def expand(self, lines, macros=None):
        """Expand .macro definitions and .rept blocks (recursively)."""
        if macros is None:
            macros = {}
        out = []
        i = 0
        while i < len(lines):
            s, loc = lines[i]
            m = re.match(r"^\.macro\s+(\w+)\s*(.*)$", s)
            if m:
                name = m.group(1)
                params = [p.strip() for p in m.group(2).split(",") if p.strip()]
                body = []
                i += 1
                while i < len(lines) and not lines[i][0].startswith(".endm"):
                    body.append(lines[i])
                    i += 1
                if i >= len(lines):
                    raise AsmError(f"{loc}: .macro without .endm")
                macros[name] = (params, body)
                i += 1
                continue
            m = re.match(r"^\.rept\s+(.+)$", s)
            if m:
                count = self.eval(m.group(1), loc, required=True)
                body, depth = [], 1
                i += 1
                while i < len(lines):
                    if lines[i][0].startswith(".rept"):
                        depth += 1
                    elif lines[i][0].startswith(".endr"):
                        depth -= 1
                        if depth == 0:
                            break
                    body.append(lines[i])
                    i += 1
                if i >= len(lines):
                    raise AsmError(f"{loc}: .rept without .endr")
                for _ in range(count):
                    out.extend(self.expand_with(body, macros))
                i += 1
                continue
            # .equ is evaluated here too so .rept counts can use it
            m = re.match(r"^\.equ\s+(\w+)\s*,\s*(.+)$", s)
            if m:
                try:
                    if m.group(1) not in self.fixed:
                        self.symbols[m.group(1)] = self.eval(m.group(2), loc, required=True)
                except AsmError:
                    pass
            # macro call?
            head = s.split(None, 1)
            if head and head[0] in macros:
                params, body = macros[head[0]]
                args = split_operands(head[1]) if len(head) > 1 else []
                if len(args) != len(params):
                    raise AsmError(f"{loc}: macro {head[0]} wants {len(params)} args")
                self.macro_counter += 1
                sub = []
                order = sorted(zip(params, args), key=lambda pa: -len(pa[0]))
                for bs, bl in body:
                    for p, a in order:   # longest name first (\iters before \i)
                        bs = bs.replace("\\" + p, a)
                    bs = bs.replace("\\@", str(self.macro_counter))
                    sub.append((bs, f"{loc}>{bl}"))
                out.extend(self.expand_with(sub, macros))
                i += 1
                continue
            out.append((s, loc))
            i += 1
        return out

    def expand_with(self, lines, macros):
        # nested expansion (macro bodies, .rept bodies) with the same macros
        return self.expand(lines, macros)

    # ---- expressions ----
    def eval(self, expr, loc, required=False):
        try:
            v = eval(expr, {"__builtins__": {}}, self.symbols)
        except NameError:
            if required or self.final:
                raise AsmError(f"{loc}: undefined symbol in '{expr}'")
            return 0
        except Exception as e:
            raise AsmError(f"{loc}: bad expression '{expr}': {e}")
        if isinstance(v, float) and v.is_integer():
            v = int(v)
        if not isinstance(v, int):
            raise AsmError(f"{loc}: expression '{expr}' is not an integer")
        return v

    final = False

    # ---- passes ----
    def assemble(self, path):
        lines = self.expand(self.read_lines(path))
        prev = None
        for p in range(8):
            self.final = False
            items = self.layout(lines)
            snap = dict(self.symbols)
            if snap == prev:
                break
            prev = snap
        self.final = True
        items = self.layout(lines)
        image = self.emit(items)
        return image, items

    def layout(self, lines):
        """Assign addresses; define labels.  Returns the items."""
        items = []
        self.base = None
        pc = None
        pending_pool = []      # li items waiting for a pool
        seen_labels = {}
        for s, loc in lines:
            if not s:
                continue
            # labels
            while True:
                m = re.match(r"^([A-Za-z_.][\w.]*)\s*:\s*(.*)$", s)
                if not m:
                    break
                if pc is None:
                    raise AsmError(f"{loc}: label before .org")
                if m.group(1) in seen_labels:
                    raise AsmError(f"{loc}: label {m.group(1)} already defined at "
                                   f"{seen_labels[m.group(1)]}")
                seen_labels[m.group(1)] = loc
                self.symbols[m.group(1)] = pc
                s = m.group(2)
            if not s:
                continue
            parts = s.split(None, 1)
            op = parts[0].lower()
            rest = parts[1] if len(parts) > 1 else ""
            if op == ".org":
                if pc is not None:
                    raise AsmError(f"{loc}: .org only once, at the start")
                pc = self.base = self.eval(rest, loc, required=True)
                continue
            if op == ".equ":
                name, expr = [x.strip() for x in rest.split(",", 1)]
                if name not in self.fixed:
                    self.symbols[name] = self.eval(expr, loc)
                continue
            if pc is None:
                raise AsmError(f"{loc}: statement before .org")
            if op == ".assert":
                args = split_operands(rest)
                items.append(Item(pc, 0, "assert", args, s, loc))
                continue
            if op == ".align":
                n = self.eval(rest, loc, required=True)
                pad = (-pc) % n
                if pad:
                    items.append(Item(pc, pad, "pad", None, s, loc))
                    pc += pad
                continue
            if op in (".byte", ".word", ".long"):
                size = {".byte": 1, ".word": 2, ".long": 4}[op]
                args = split_operands(rest)
                if size > 1 and pc % size:
                    raise AsmError(f"{loc}: misaligned {op}")
                items.append(Item(pc, size * len(args), op, args, s, loc))
                pc += size * len(args)
                continue
            if op in (".ascii", ".asciz"):
                m = re.match(r'^"((?:[^"\\]|\\.)*)"$', rest.strip())
                if not m:
                    raise AsmError(f"{loc}: bad string")
                data = bytes(m.group(1), "utf-8").decode("unicode_escape").encode("latin-1")
                if op == ".asciz":
                    data += b"\0"
                items.append(Item(pc, len(data), "bytes", data, s, loc))
                pc += len(data)
                continue
            if op == ".space":
                args = split_operands(rest)
                n = self.eval(args[0], loc, required=True)
                fill = self.eval(args[1], loc, required=True) if len(args) > 1 else 0
                items.append(Item(pc, n, "bytes", bytes([fill & 0xFF]) * n, s, loc))
                pc += n
                continue
            if op == ".incbin":
                data = self.incbin(rest, loc)
                items.append(Item(pc, len(data), "bytes", data, s, loc))
                pc += len(data)
                continue
            if op == ".pool":
                if pending_pool:
                    pad = (-pc) % 4
                    if pad:
                        items.append(Item(pc, pad, "pad", None, s, loc))
                        pc += pad
                    for li in pending_pool:
                        li.args["pool_addr"] = pc
                        items.append(Item(pc, 4, ".long", [li.args["expr"]], s + " (pool)", li.loc))
                        pc += 4
                    pending_pool = []
                continue
            if op.startswith("."):
                raise AsmError(f"{loc}: unknown directive {op}")
            if pc % 2:
                raise AsmError(f"{loc}: instruction at odd address")
            if op == "li":
                ops = split_operands(rest)
                if len(ops) != 2 or reg_num(ops[0]) is None:
                    raise AsmError(f"{loc}: li rN, expr")
                it = Item(pc, 2, "li", {"reg": reg_num(ops[0]), "expr": ops[1], "pool_addr": None},
                          s, loc)
                items.append(it)
                pending_pool.append(it)
                pc += 2
                continue
            items.append(Item(pc, 2, "insn", (op, split_operands(rest)), s, loc))
            pc += 2
        if pending_pool:
            raise AsmError("li constants left without a .pool at the end")
        self.end = pc
        return items

    def incbin(self, rest, loc):
        """.incbin "file": the file's bytes (searched in the include directories)"""
        m = re.match(r'^"([^"]+)"$', rest.strip())
        if not m:
            raise AsmError(f"{loc}: .incbin \"file\"")
        cache = self.__dict__.setdefault("_incbin", {})
        if m.group(1) not in cache:
            cand = [os.path.join(d, m.group(1)) for d in self.include_dirs]
            found = next((c for c in cand if os.path.exists(c)), None)
            if not found:
                raise AsmError(f"{loc}: .incbin file {m.group(1)} not found")
            with open(found, "rb") as f:
                cache[m.group(1)] = f.read()
        return cache[m.group(1)]

    def emit(self, items):
        out = bytearray(self.end - self.base)
        for it in items:
            o = it.addr - self.base
            if it.kind == "pad":
                if it.size % 2 == 0 and it.addr % 2 == 0:
                    for k in range(0, it.size, 2):
                        struct.pack_into("<H", out, o + k, 0x0009)
                continue
            if it.kind == "bytes":
                out[o:o + it.size] = it.args
                continue
            if it.kind in (".byte", ".word", ".long"):
                size = {".byte": 1, ".word": 2, ".long": 4}[it.kind]
                fmt = {1: "<B", 2: "<H", 4: "<I"}[size]
                for k, a in enumerate(it.args):
                    v = self.eval(a, it.loc)
                    lim = 1 << (8 * size)
                    if not -(lim >> 1) <= v < lim:
                        raise AsmError(f"{it.loc}: value {v} does not fit {it.kind}")
                    struct.pack_into(fmt, out, o + k * size, v & (lim - 1))
                continue
            if it.kind == "assert":
                v = self.eval(it.args[0], it.loc)
                if not v:
                    msg = it.args[1] if len(it.args) > 1 else it.args[0]
                    raise AsmError(f"{it.loc}: assertion failed: {msg}")
                continue
            if it.kind == "li":
                pa = it.args["pool_addr"]
                disp = pa - ((it.addr & ~3) + 4)
                if disp < 0 or disp % 4 or disp // 4 > 255:
                    raise AsmError(f"{it.loc}: pool entry out of range (disp {disp}); add a .pool")
                op = 0xD000 | (it.args["reg"] << 8) | (disp // 4)
                struct.pack_into("<H", out, o, op)
                it.expect = ("movl_pc", {"n": it.args["reg"], "d": disp // 4})
                continue
            op, fields, dec = self.encode(it)
            struct.pack_into("<H", out, o, op)
            it.expect = (dec, fields)
        return bytes(out)

    # ---- instruction encoding ----
    def encode(self, it):
        mnem, ops = it.args
        cands = BY_MNEM.get(mnem)
        if not cands:
            raise AsmError(f"{it.loc}: unknown instruction '{mnem}'")
        parsed = [parse_operand(o) for o in ops]
        errors = []
        for m_, specs, pat, dec in cands:
            if len(specs) != len(parsed):
                continue
            try:
                fields = {}
                for spec, opnd in zip(specs, parsed):
                    self.match(spec, opnd, fields, it)
                return self.build(pat, fields, it), fields, dec
            except _NoMatch as e:
                errors.append(str(e))
        raise AsmError(f"{it.loc}: no form of '{mnem}' matches '{', '.join(ops)}'"
                       + (f" ({'; '.join(e for e in errors if e)})" if any(errors) else ""))

    def match(self, spec, opnd, fields, it):
        kind, val = opnd
        def need(cond, why=""):
            if not cond:
                raise _NoMatch(why)
        if spec in ("Rn", "Rm"):
            need(kind == "R")
            fields[spec[1]] = val
        elif spec == "R0":
            need(kind == "R" and val == 0)
        elif spec in ("#s8", "#u8"):
            need(kind == "IMM")
            v = self.eval(val, it.loc)
            if spec == "#s8":
                need(-128 <= v <= 127, f"immediate {v} out of range")
            else:
                need(0 <= v <= 255, f"immediate {v} out of range")
            fields["i"] = v & 0xFF
        elif spec in ("@Rn", "@Rm"):
            need(kind == "IND")
            fields[spec[2]] = val
        elif spec in ("@Rn+", "@Rm+"):
            need(kind == "INC")
            fields[spec[2]] = val
        elif spec == "@-Rn":
            need(kind == "DEC")
            fields["n"] = val
        elif spec.startswith("@(d") and spec.endswith(",GBR)"):
            need(kind == "GDISP")
            scale = int(spec[3])
            v = self.eval(val, it.loc)
            need(v % scale == 0 and 0 <= v // scale <= 255, f"GBR displacement {v} out of range")
            fields["d"] = v // scale
        elif spec.startswith("@(d"):
            need(kind == "DISP")
            scale = int(spec[3])
            expr, r = val
            v = self.eval(expr, it.loc)
            need(v % scale == 0 and 0 <= v // scale <= 15, f"displacement {v} out of range")
            fields["d"] = v // scale
            fields[spec[-2]] = r
        elif spec in ("@(R0,Rn)", "@(R0,Rm)"):
            need(kind == "IDX")
            fields[spec[-2]] = val
        elif spec == "@(R0,GBR)":
            need(kind == "GIDX")
        elif spec in ("PC2", "PC4"):
            need(kind in ("EXPR", "PCREL"))
            target = self.eval(val, it.loc)
            if spec == "PC2":
                disp = target - (it.addr + 4)
                need(disp % 2 == 0 and 0 <= disp // 2 <= 255 or not self.final,
                     f"PC-relative word {disp} out of range")
                fields["d"] = (disp // 2) & 0xFF
            else:
                need(target % 4 == 0 or not self.final, "PC-relative long target not 4-aligned")
                disp = target - ((it.addr & ~3) + 4)
                need(0 <= disp // 4 <= 255 or not self.final, f"PC-relative long {disp} out of range")
                fields["d"] = (disp // 4) & 0xFF
        elif spec in ("B8", "B12"):
            need(kind == "EXPR")
            target = self.eval(val, it.loc)
            disp = target - (it.addr + 4)
            bits = 8 if spec == "B8" else 12
            if self.final:
                if disp % 2:
                    raise AsmError(f"{it.loc}: odd branch target")
                if not -(1 << (bits - 1)) <= disp // 2 < (1 << (bits - 1)):
                    raise AsmError(f"{it.loc}: branch target out of range ({disp} bytes)")
            fields["d"] = (disp // 2) & ((1 << bits) - 1)
        elif spec in ("FRn", "FRm"):
            need(kind == "FR")
            fields[spec[2]] = val
        elif spec == "FR0":
            need(kind == "FR" and val == 0)
        elif spec in ("FVn", "FVm"):
            need(kind == "FV")
            fields[spec[2]] = val
        elif spec == "DRn":
            need(kind == "DR")
            fields["n"] = val
        else:  # literal special register name
            need(kind == "S" and val == spec.lower())

    @staticmethod
    def build(pat, fields, it):
        op = 0
        pos = {}
        for i, ch in enumerate(pat):
            bit = 15 - i
            if ch in "01":
                op |= int(ch) << bit
            else:
                pos.setdefault(ch, []).append(bit)
        for ch, bits in pos.items():
            v = fields.get(ch)
            if v is None:
                raise AsmError(f"{it.loc}: field {ch} not set")
            if v >> len(bits):
                raise AsmError(f"{it.loc}: field {ch}={v} too wide")
            for k, bit in enumerate(bits):         # MSB first
                op |= ((v >> (len(bits) - 1 - k)) & 1) << bit
        return op


class _NoMatch(Exception):
    pass


def strip_comment(line):
    out, q = "", False
    for i, ch in enumerate(line):
        if ch == '"' and (i == 0 or line[i - 1] != "\\"):
            q = not q
        if not q and ch in "!;":
            break
        out += ch
    return out


# ----------------------------------------------------------------------------
# verification against recomp/sh4/decode.py
# ----------------------------------------------------------------------------
def verify_image(image, base, items, decoder_module):
    """Decode every assembled instruction with the repository's decoder and
    check mnemonic and fields.  Returns the number of instructions checked."""
    n = 0
    for it in items:
        if it.kind not in ("insn", "li"):
            continue
        op = struct.unpack_from("<H", image, it.addr - base)[0]
        ins = decoder_module.decode(op)
        dec, fields = it.expect
        if ins is None:
            raise AsmError(f"{it.loc}: {op:04X} does not decode ({it.src})")
        if ins.name != dec:
            raise AsmError(f"{it.loc}: {op:04X} decodes as {ins.name}, expected {dec} ({it.src})")
        for k, v in fields.items():
            got = {"n": ins.n, "m": ins.m, "i": ins.imm, "d": ins.imm}[k]
            if got != v:
                raise AsmError(f"{it.loc}: {op:04X} field {k}={got}, expected {v} ({it.src})")
        n += 1
    return n


def listing(image, base, items):
    lines = []
    for it in items:
        if it.kind in ("insn", "li"):
            op = struct.unpack_from("<H", image, it.addr - base)[0]
            lines.append(f"{it.addr:08X}  {op:04X}       {it.src}")
        elif it.size:
            data = image[it.addr - base: it.addr - base + min(it.size, 8)]
            lines.append(f"{it.addr:08X}  {data.hex():16s} {it.src}"[:100])
    return "\n".join(lines) + "\n"


def main(argv):
    if len(argv) < 3:
        print("usage: sh4asm.py <in.s> <out.bin> [listing.txt]")
        return 2
    a = Assembler()
    image, items = a.assemble(argv[1])
    with open(argv[2], "wb") as f:
        f.write(image)
    if len(argv) > 3:
        with open(argv[3], "w") as f:
            f.write(listing(image, a.base, items))
    print(f"{argv[2]}: {len(image)} bytes at 0x{a.base:08X}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
