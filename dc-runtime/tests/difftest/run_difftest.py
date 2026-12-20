"""Differential test: SH-4 -> C translator vs. independent reference interpreter.

Usage (from the repo root):
  python -I tests/difftest/run_difftest.py [--n 3000] [--seed 1] [--focus fadd,fsub]
                                           [--maxlen 8] [--no-minimize] [--show 3]
                                           [--cc clang-cl|mingw|both] [--mingw <llvm-mingw dir>]

Generates random straight-line cases, translates each with recomp/emit.py,
compiles them together with runtime/src/helpers.c and a stub harness, runs
them and compares final states with sh4interp.py.  Half the cases start in
round-to-zero (FPSCR.RM = 1, the game's mode) and lds/ldsl fpscr switch modes
within a case; the reference models both modes.

Compilers: the harness is compiled with the game's own options (CMakeLists.txt
sh4_flags for a Release clang-cl build; tools/setup/setup.c's compile line for
llvm-mingw, -O2 -frounding-math -ffp-contract=off), so optimiser effects that
only appear with those options are tested.  --cc both (the release gate) runs
the same cases through clang-cl and llvm-mingw (--mingw <dir>, or $LLVM_MINGW,
or $DIFFTEST_CC naming x86_64-w64-mingw32-clang); the exit code is 1 if either
mismatches.
"""
import argparse
import collections
import os
import random
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path[0:0] = [os.path.join(ROOT, "recomp"), HERE]

from analysis import Image, scan_function   # noqa: E402
from emit import Emitter                    # noqa: E402

import gen                                  # noqa: E402
import sh4interp as I                       # noqa: E402

BUILD = os.path.join(HERE, "build")
GUARD = 0x400
NAMES = I.field_names()
RT_INC = os.path.join(ROOT, "runtime", "include")
HELPERS = os.path.join(ROOT, "runtime", "src", "helpers.c")


def find_clang():
    p = shutil.which("clang-cl")
    if p:
        return p
    p = os.path.join(os.environ.get("USERPROFILE", ""), "scoop", "apps", "llvm", "current",
                     "bin", "clang-cl.exe")
    if os.path.exists(p):
        return p
    sys.exit("clang-cl not found")


def translate(case, idx):
    img = Image(case.image, base=gen.BASE)
    f = scan_function(img, gen.BASE, {gen.BASE})
    src = Emitter(img, {gen.BASE: f}).function(f)
    name = "sub_%08X" % gen.BASE
    if name not in src:
        name = "sub_%08x" % gen.BASE
    return src.replace(name, f"dt_case_{idx}")


# the game's FP and optimiser options (keep in step with CMakeLists.txt sh4_flags
# + CMake's Release flags, and with compile_cmd in tools/setup/setup.c)
CLANG_CL_FLAGS = ["/nologo", "/O2", "/Ob2", "/DNDEBUG", "/DWIN32", "/D_WINDOWS", "/MD", "/D_CRT_SECURE_NO_WARNINGS",
                  "/fp:precise", "/std:c11", "/clang:-fno-strict-aliasing", "/clang:-ffp-contract=off",
                  "/clang:-frounding-math", "-Wno-overriding-option", "/w"]
MINGW_FLAGS = ["-O2", "-DNDEBUG", "-std=c11", "-D_CRT_SECURE_NO_WARNINGS", "-fno-strict-aliasing",
               "-ffp-contract=off", "-frounding-math", "-Wno-overriding-option", "-w"]
CC = "clang-cl"          # the compiler build_and_run uses: "clang-cl" or a path to x86_64-w64-mingw32-clang


def find_mingw(arg):
    for d in (arg, os.environ.get("LLVM_MINGW")):
        if d:
            p = os.path.join(d, "bin", "x86_64-w64-mingw32-clang.exe")
            if os.path.exists(p):
                return p
    p = os.environ.get("DIFFTEST_CC")
    if p and os.path.exists(p):
        return p
    sys.exit("llvm-mingw not found: --mingw <dir>, $LLVM_MINGW or $DIFFTEST_CC")


def build_and_run(cases, tag="main"):
    os.makedirs(BUILD, exist_ok=True)
    if CC != "clang-cl":
        tag += "_mingw"
    csrc = os.path.join(BUILD, f"cases_{tag}.c")
    with open(csrc, "w") as fp:
        fp.write('#include "sh4.h"\n#include <math.h>\n#include <string.h>\n\n')
        for k, c in enumerate(cases):
            fp.write(translate(c, k))
            fp.write("\n")
        fp.write("sh4_func dt_tests[] = {\n")
        for k in range(len(cases)):
            fp.write(f"  dt_case_{k},\n")
        fp.write("};\n")
        fp.write(f"int dt_ntests = {len(cases)};\n")
    exe = os.path.join(BUILD, f"harness_{tag}.exe")
    env = None
    if CC != "clang-cl":
        # the toolchain's own bin first (its linker and runtime), nothing from Visual Studio
        env = {k: v for k, v in os.environ.items() if k.upper() not in ("INCLUDE", "LIB", "LIBPATH")}
        env["PATH"] = os.path.dirname(CC) + os.pathsep + env.get("PATH", "")
        cmd = [CC] + MINGW_FLAGS + ["-I", RT_INC, os.path.join(HERE, "harness_main.c"), csrc, HELPERS,
                                    "-static", "-o", exe]
    else:
        objdir = os.path.join(BUILD, "obj_" + tag)
        os.makedirs(objdir, exist_ok=True)
        cmd = [find_clang()] + CLANG_CL_FLAGS + ["/I", RT_INC, os.path.join(HERE, "harness_main.c"), csrc,
                                                 HELPERS, f"/Fe{exe}", f"/Fo{objdir}{os.sep}"]
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=BUILD, env=env)
    if r.returncode != 0:
        print(r.stdout[-6000:], r.stderr[-6000:])
        sys.exit("compile failed")
    inp = os.path.join(BUILD, f"in_{tag}.bin")
    outp = os.path.join(BUILD, f"out_{tag}.bin")
    with open(inp, "wb") as fp:
        fp.write(struct.pack("<I", len(cases)))
        for c in cases:
            fp.write(c.init.pack())
    r = subprocess.run([exe, inp, outp], capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout, r.stderr)
        sys.exit(f"harness failed rc={r.returncode}")
    rec = I.NWORDS * 4 + 4 + I.WIN_SIZE + 2 * GUARD
    data = open(outp, "rb").read()
    assert len(data) == rec * len(cases), (len(data), rec * len(cases))
    res = []
    for k in range(len(cases)):
        b = data[k * rec:(k + 1) * rec]
        words = list(struct.unpack_from(f"<{I.NWORDS}I", b, 0))
        flags = struct.unpack_from("<I", b, I.NWORDS * 4)[0]
        dump = b[I.NWORDS * 4 + 4:]
        res.append((words, flags, dump))
    return res


def close(a, b):
    fa, fb = I.u2f(a), I.u2f(b)
    if fa != fa or fb != fb:
        return False
    d = abs(fa - fb)
    return d <= 1e-4 * max(abs(fa), abs(fb)) or d <= 1e-3


def compare(case, actual):
    """Return list of (field, expected, actual)."""
    _, exp = case.expected()
    words, flags, dump = actual
    ew = exp.words()
    approx = case.approx()
    diffs = []
    if flags:
        diffs.append(("flags", 0, flags))
    for k, (e, a) in enumerate(zip(ew, words)):
        if e != a and not (approx and close(e, a)):
            diffs.append((NAMES[k], e, a))
    guard_lo, win, guard_hi = dump[:GUARD], dump[GUARD:GUARD + I.WIN_SIZE], dump[GUARD + I.WIN_SIZE:]
    if any(guard_lo) or any(guard_hi):
        diffs.append(("ram_outside_window", 0, 1))
    for o in range(0, I.WIN_SIZE, 4):
        e = struct.unpack_from("<I", exp.win, o)[0]
        a = struct.unpack_from("<I", win, o)[0]
        if e != a and not (approx and close(e, a)):
            diffs.append((f"mem[{0x8C800000 + o:08x}]", e, a))
    return diffs


def variants(case):
    """Smaller cases derived from case (for minimisation)."""
    out = []
    items = case.items
    if case.use_slot:
        out.append((items, False))
    for k in range(len(items)):
        sub = items[:k] + items[k + 1:]
        if sub:
            out.append((sub, case.use_slot))
    res = []
    for its, slot in out:
        try:
            st = case.init.copy()
            img = gen.assemble(its, slot)
            I.Interp(img, gen.BASE, st).run()
        except (I.UB, I.MemFault):
            continue
        res.append(gen.Case(its, case.init, slot))
    return res


def minimise(failing, rounds=12):
    """failing: list of Case. Returns list of minimised Cases (same order)."""
    cur = list(failing)
    for rnd in range(rounds):
        batch, owner = [], []
        for ci, c in enumerate(cur):
            for v in variants(c):
                batch.append(v)
                owner.append(ci)
        if not batch:
            break
        res = build_and_run(batch, tag="min")
        progressed = False
        taken = set()
        for v, ci, r in zip(batch, owner, res):
            if ci in taken:
                continue
            if compare(v, r):
                cur[ci] = v
                taken.add(ci)
                progressed = True
        print(f"  minimise round {rnd + 1}: {len(taken)} cases shrank")
        if not progressed:
            break
    return cur


def describe(case, diffs):
    lines = [case.disasm()]
    s = case.init
    used = set()
    for _, i in I.Interp(case.image, gen.BASE, case.init.copy()).trace if False else []:
        pass
    lines.append("  init: " + " ".join(f"r{k}={v:08x}" for k, v in enumerate(s.r)))
    lines.append(f"        t={s.t} s={s.s} q={s.q} m={s.m} sr_rest={s.sr_rest:08x} gbr={s.gbr:08x} "
                 f"mach={s.mach:08x} macl={s.macl:08x} fpscr={s.fpscr:08x} fpul={s.fpul:08x}")
    lines.append("        fr: " + " ".join(f"{v:08x}" for v in s.fr))
    lines.append("        xf: " + " ".join(f"{v:08x}" for v in s.xf))
    for f, e, a in diffs[:12]:
        extra = ""
        if f.startswith(("fr", "xf", "fpul", "mem")):
            extra = f"   ({I.u2f(e)!r} vs {I.u2f(a)!r})"
        lines.append(f"  {f:>20}: expected {e:08x} actual {a:08x}{extra}")
    if len(diffs) > 12:
        lines.append(f"  ... {len(diffs) - 12} more differing fields")
    return "\n".join(lines)


def signature(case, diffs):
    ops = tuple(sorted({it[1] if it[0] == "op" else it[0] for it in case.items}))
    fields = tuple(sorted({f.split("[")[0] for f, _, _ in diffs}))
    return ops, fields


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=3000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--maxlen", type=int, default=8)
    ap.add_argument("--focus", default=None, help="comma separated instruction names")
    ap.add_argument("--single", type=float, default=0.25,
                    help="fraction of cases that are a single instruction")
    ap.add_argument("--exclude", default="", help="comma separated instruction names to skip")
    ap.add_argument("--no-minimize", action="store_true")
    ap.add_argument("--show", type=int, default=2, help="examples per signature")
    ap.add_argument("--cc", choices=("clang-cl", "mingw", "both"), default=None,
                    help="compiler(s) for the harness (default clang-cl, or mingw if $DIFFTEST_CC is set)")
    ap.add_argument("--mingw", help="llvm-mingw directory for --cc mingw/both (else $LLVM_MINGW)")
    args = ap.parse_args()
    kind = args.cc or ("mingw" if os.environ.get("DIFFTEST_CC") else "clang-cl")
    # looked up only when asked for: --cc clang-cl needs no llvm-mingw
    compilers = {"clang-cl": lambda: ["clang-cl"], "mingw": lambda: [find_mingw(args.mingw)],
                 "both": lambda: ["clang-cl", find_mingw(args.mingw)]}[kind]()

    rng = random.Random(args.seed)
    g = gen.Gen(rng, focus=args.focus.split(",") if args.focus else None,
                exclude=[x for x in args.exclude.split(",") if x])
    cases = []
    while len(cases) < args.n:
        ml = 1 if rng.random() < args.single else args.maxlen
        c = g.case(max_len=ml)
        if c is not None:
            cases.append(c)
    nrz = sum(1 for c in cases if c.init.fpscr & 3 == 1 or any(
        it[0] == "pool32" and it[2] & 3 == 1 for it in c.items if len(it) > 2 and isinstance(it[2], int)))
    print(f"generated {len(cases)} cases ({nrz} in or switching to round-to-zero)")
    global CC
    rc = 0
    for cc in compilers:
        CC = cc
        name = "clang-cl" if cc == "clang-cl" else "llvm-mingw"
        rc |= check_with(cases, args, name)
    return rc


def check_with(cases, args, name):
    res = build_and_run(cases)
    failing = []
    for c, r in zip(cases, res):
        d = compare(c, r)
        if d:
            failing.append(c)
    print(f"{name}: {len(failing)} / {len(cases)} cases mismatch")
    if not failing:
        return 0
    if not args.no_minimize:
        failing = minimise(failing)
    groups = collections.OrderedDict()
    final = build_and_run(failing, tag="final")
    for c, r in zip(failing, final):
        d = compare(c, r)
        if not d:
            continue
        groups.setdefault(signature(c, d), []).append((c, d))
    print(f"\n{len(groups)} distinct mismatch signatures "
          f"(ops in minimised case / differing fields):\n")
    for (ops, fields), lst in sorted(groups.items(), key=lambda kv: (len(kv[0][0]), kv[0])):
        print(f"=== ops={','.join(ops)}  fields={','.join(fields)}  ({len(lst)} cases)")
        for c, d in sorted(lst, key=lambda x: len(x[0].items))[:args.show]:
            print(describe(c, d))
            print()
    return 1


if __name__ == "__main__":
    sys.exit(main())
