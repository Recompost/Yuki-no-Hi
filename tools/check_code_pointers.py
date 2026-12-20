#!/usr/bin/env python3
"""Static sweep for code the game can reach that has no translation.

    python -I tools/check_code_pointers.py <1ST_READ.BIN> <gen dir> [--config config/d2] [-v]

The game falls back to the interpreter ("[interp] no translated function")
when it enters code that the translator never saw as a function entry.  A
play test only finds the entries its route reaches (D2 build 2's combat
lock-up followed two such entries), so this sweep looks for them in the boot
file instead.  Two kinds:

1. Resume points of functions that return twice.  A call to a setjmp-like
   function returns again later, from somewhere else, to the instruction
   after the call (D2's coroutine library: 0x8C0613D8 saves a context like
   setjmp, 0x8C06133C restores one and calls the saved PC).  The code after
   every such call is entered as a function, so each must be translated.
   The functions are listed in <config>/returns_twice.txt (one address per
   line; none listed: nothing to check).  A call is a jsr @Rn whose Rn was
   loaded from a literal-pool word holding the function's address (as SHC
   emits it), or a bsr to it.

2. Function-pointer tables.  A run of aligned words in which words pointing
   at translated function entries recur (at least 3 of them, at most 3 other
   words apart: tables of plain pointers or of small structs) is a table;
   any other word in it that points at code shaped like a function entry
   (an SHC prologue, a stub that jumps on, or a short leaf ending in rts:
   recomp/find_code_pointers.py's test) and is not translated fails.

Entries that are known not to be code go in <config>/not_code.txt (address
and reason).  Exit 0 if every target is translated, 1 if not, 77 (skipped)
without the boot file or the gen dir's functions.txt.
"""
import argparse
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "dc-runtime", "recomp"))   # the translator (the dc-runtime submodule)
from analysis import BASE, Image, update_consts  # noqa: E402
from find_code_pointers import looks_like_entry  # noqa: E402

SKIP = 77


def read_addrs(path):
    """{address: comment} of a config list (one hex address per line, # comments)"""
    out = {}
    if path and os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            for line in f:
                body, _, note = line.partition("#")
                body = body.strip()
                if body:
                    out[0x8C000000 | (int(body.split()[0], 16) & 0x00FFFFFF)] = note.strip()
    return out


def read_functions(path):
    """{entry: (instruction count, HLE)} of the generated code's functions.txt"""
    funcs = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            m = re.match(r"\s*0x([0-9A-Fa-f]{8})\s+(\d+)", line)
            if m:
                funcs[int(m.group(1), 16)] = (int(m.group(2)), line.rstrip().endswith(" HLE"))
    return funcs


def _jsr_uses(img, start, rn, value, limit=20000):
    """call sites (jsr @rn) reached from start while rn still holds value.

    Follows the code's flow, not its address order: both ways of a
    conditional branch, a bra to its target (never into the literal pool
    after it), a call's return; it stops at rts / rte / jmp / braf and on any
    path where rn is overwritten (analysis.update_consts: a load, a move, an
    ALU result, r0-r7 after a call).  D2 loads 0x8C0613D8 into r10 once and
    calls it from code that lies before the load (a loop's head reached by a
    bra), from past a literal pool whose words decode as a reload, or more than
    400 instructions on: an address-order scan missed 26 of them (0.3.0)."""
    sites = set()
    seen = set()
    work = [(start, {rn: value})]
    steps = 0
    while work and steps < limit:
        pc, consts = work.pop()
        consts = dict(consts)
        while steps < limit:
            steps += 1
            if pc in seen or not img.contains(pc):
                break
            seen.add(pc)
            i = img.insn(pc)
            if i is None:
                break
            name = i.name
            slot = img.insn(pc + 2) if i.delayed else None
            if name in ("bt", "bf", "bt_s", "bf_s"):
                update_consts(consts, img, i, pc)
                if i.delayed:
                    update_consts(consts, img, slot, pc + 2)
                if consts.get(rn) != value:
                    break
                work.append((pc + 4 + i.sdisp8 * 2, dict(consts)))
                pc += 4 if i.delayed else 2
                continue
            if name == "bra":
                update_consts(consts, img, slot, pc + 2)
                if consts.get(rn) != value:
                    break
                pc = pc + 4 + i.sdisp12 * 2
                continue
            if name in ("jsr", "bsr", "bsrf"):
                if name == "jsr" and i.n == rn and consts.get(rn) == value:
                    sites.add(pc)
                update_consts(consts, img, i, pc)
                update_consts(consts, img, slot, pc + 2)
                if consts.get(rn) != value:
                    break
                pc += 4
                continue
            if name in ("rts", "rte", "jmp", "braf") or i.delayed:
                break
            update_consts(consts, img, i, pc)
            if consts.get(rn) != value:
                break
            pc += 2
    return sites


def resume_points(img, targets):
    """{pc after the call: call site} for every call to one of targets"""
    out = {}
    for a in range(img.base, img.end - 1, 2):
        op = img.u16(a)
        if op & 0xF000 == 0xB000:   # bsr disp12
            d = op & 0x0FFF
            d = d - 0x1000 if d & 0x800 else d
            if a + 4 + 2 * d in targets:
                out[a + 4] = a
            continue
        if op & 0xF000 != 0xD000:   # mov.l @(disp,PC),Rn
            continue
        rn = (op >> 8) & 15
        lit = ((a + 4) & ~3) + (op & 0xFF) * 4
        if not img.contains(lit, 4) or img.u32(lit) not in targets:
            continue
        for pc in _jsr_uses(img, a + 2, rn, img.u32(lit)):
            out[pc + 4] = pc
    return out


def pointer_tables(img, funcs, min_hits=3, max_gap=3):
    """[(first word, last word, [word addresses pointing into the image])]"""
    tables = []
    run, last_hit = [], None
    for a in range(img.base, img.end - 3, 4):
        v = img.u32(a)
        in_code = img.base <= v < img.end and not v & 1
        hit = in_code and v in funcs
        if hit:
            if last_hit is not None and (a - last_hit) // 4 - 1 > max_gap:
                if sum(1 for w in run if img.u32(w) in funcs) >= min_hits:
                    tables.append((run[0], last_hit, run))
                run = []
            last_hit = a
        if in_code and last_hit is not None and (a - last_hit) // 4 <= max_gap:
            run.append(a)
    if sum(1 for w in run if img.u32(w) in funcs) >= min_hits:
        tables.append((run[0], last_hit, run))
    return tables


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("binary")
    ap.add_argument("gen")
    ap.add_argument("--config", default=os.path.join(ROOT, "config"), help="the game's config folder")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()
    ftxt = os.path.join(a.gen, "functions.txt")
    for p in (a.binary, ftxt):
        if not os.path.exists(p):
            print(f"SKIP: {p} not found")
            return SKIP
    img = Image(open(a.binary, "rb").read())
    funcs = read_functions(ftxt)
    translated = {e for e, (_, hle) in funcs.items() if not hle}
    not_code = read_addrs(os.path.join(a.config, "not_code.txt"))
    twice = read_addrs(os.path.join(a.config, "returns_twice.txt"))
    bad = []

    # 1. resume points after calls to functions that return twice
    rp = resume_points(img, set(twice)) if twice else {}
    miss = sorted(r for r in rp if r not in translated and r not in not_code)
    for r in miss:
        bad.append(f"0x{r:08X}: resume point after the call at 0x{rp[r]:08X} is not translated")
    print(f"returns-twice functions: {len(twice)}; resume points: {len(rp)}, "
          f"{len(rp) - len(miss)} translated")

    # 2. function-pointer tables
    tables = pointer_tables(img, funcs)
    seen = set()
    nwords = 0
    for first, last, words in tables:
        nwords += len(words)
        for w in words:
            v = img.u32(w)
            if v in funcs or v in seen or v in not_code:
                continue
            if img.insn(v) is None or not looks_like_entry(img, v):
                if a.verbose:
                    print(f"  note: 0x{w:08X} -> 0x{v:08X} (table 0x{first:08X}..0x{last:08X}) "
                          f"does not look like an entry")
                continue
            seen.add(v)
            bad.append(f"0x{v:08X}: in the pointer table 0x{first:08X}..0x{last:08X} (word 0x{w:08X}), "
                       f"looks like a function entry, not translated")
    print(f"function-pointer tables: {len(tables)} ({nwords} words into the image); "
          f"{len(seen)} untranslated entry-shaped targets")
    for b in bad:
        print("FAIL " + b)
    if bad:
        print("Add real entries to the game's extra_functions.txt and re-run recomp.py; "
              "list words that are not code in not_code.txt with the reason.")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
