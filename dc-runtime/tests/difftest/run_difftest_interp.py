"""Differential test: runtime SH-4 interpreter (runtime/src/interp.c) vs. the
independent reference interpreter sh4interp.py.

Usage (from the repo root):
  python -I tests/difftest/run_difftest_interp.py [--n 3000] [--seed 1] [--focus fadd,fsub]
                                                  [--maxlen 8] [--translator] [--show 3]

Generates exactly the same random cases as run_difftest.py for the same
options (same generator, same RNG use), runs each case's code image from RAM
at 0x8C010000 through sh4_interp_run (harness_interp.c) and compares the
final states with sh4interp.py.  --translator also runs the same cases
through the translator (run_difftest.build_and_run) and reports both.
Before the cases it checks that the C decoder table matches
recomp/sh4/decode.py on all 65536 opcodes.
"""
import argparse
import collections
import os
import random
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import run_difftest as D                    # noqa: E402  (sets up sys.path)
import gen                                  # noqa: E402
import sh4interp as I                       # noqa: E402
from sh4.decode import TABLE                # noqa: E402

INTERP = os.path.join(D.ROOT, "runtime", "src", "interp.c")


def build_harness():
    os.makedirs(D.BUILD, exist_ok=True)
    exe = os.path.join(D.BUILD, "harness_interp.exe")
    cmd = [D.find_clang(), "/nologo", "/O1", "/w", "/I", D.RT_INC,
           os.path.join(HERE, "harness_interp.c"), INTERP, D.HELPERS,
           f"/Fe{exe}", f"/Fo{D.BUILD}{os.sep}"]
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=D.BUILD)
    if r.returncode != 0:
        print(r.stdout[-6000:], r.stderr[-6000:])
        sys.exit("compile failed")
    return exe


def check_decoder(exe):
    path = os.path.join(D.BUILD, "decode_interp.txt")
    r = subprocess.run([exe, "--decode", path], capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"decoder dump failed rc={r.returncode}")
    lines = open(path).read().splitlines()
    assert len(lines) == 65536, len(lines)
    bad = 0
    for op, line in enumerate(lines):
        d = TABLE[op]
        exp = "-" if d is None else f"{d.name} {d.n} {d.m} {d.imm}"
        if line != exp:
            if bad < 10:
                print(f"  decode 0x{op:04x}: C '{line}' vs decode.py '{exp}'")
            bad += 1
    print(f"decoder table: {65536 - bad} / 65536 opcodes agree with decode.py")
    return bad == 0


def run_cases(exe, cases, tag="interp"):
    inp = os.path.join(D.BUILD, f"in_{tag}.bin")
    outp = os.path.join(D.BUILD, f"out_{tag}.bin")
    with open(inp, "wb") as fp:
        fp.write(struct.pack("<I", len(cases)))
        for c in cases:
            fp.write(c.init.pack())
            fp.write(struct.pack("<I", len(c.image)))
            fp.write(c.image)
    r = subprocess.run([exe, inp, outp], capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout, r.stderr)
        sys.exit(f"harness failed rc={r.returncode}")
    rec = I.NWORDS * 4 + 4 + I.WIN_SIZE + 2 * D.GUARD
    data = open(outp, "rb").read()
    assert len(data) == rec * len(cases), (len(data), rec * len(cases))
    res = []
    for k in range(len(cases)):
        b = data[k * rec:(k + 1) * rec]
        words = list(struct.unpack_from(f"<{I.NWORDS}I", b, 0))
        flags = struct.unpack_from("<I", b, I.NWORDS * 4)[0]
        res.append((words, flags, b[I.NWORDS * 4 + 4:]))
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=3000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--maxlen", type=int, default=8)
    ap.add_argument("--focus", default=None, help="comma separated instruction names")
    ap.add_argument("--single", type=float, default=0.25,
                    help="fraction of cases that are a single instruction")
    ap.add_argument("--exclude", default="", help="comma separated instruction names to skip")
    ap.add_argument("--translator", action="store_true",
                    help="also run the same cases through the translator")
    ap.add_argument("--show", type=int, default=2, help="examples per signature")
    args = ap.parse_args()

    exe = build_harness()
    ok = check_decoder(exe)

    # identical to run_difftest.main()
    rng = random.Random(args.seed)
    g = gen.Gen(rng, focus=args.focus.split(",") if args.focus else None,
                exclude=[x for x in args.exclude.split(",") if x])
    cases = []
    while len(cases) < args.n:
        ml = 1 if rng.random() < args.single else args.maxlen
        c = g.case(max_len=ml)
        if c is not None:
            cases.append(c)
    print(f"generated {len(cases)} cases (seed {args.seed})")

    res = run_cases(exe, cases)
    failing = [(c, D.compare(c, r)) for c, r in zip(cases, res)]
    failing = [(c, d) for c, d in failing if d]
    print(f"interpreter: {len(failing)} / {len(cases)} cases mismatch")
    if args.translator:
        tres = D.build_and_run(cases)
        tfail = sum(1 for c, r in zip(cases, tres) if D.compare(c, r))
        print(f"translator:  {tfail} / {len(cases)} cases mismatch")
        ok = ok and tfail == 0
    if failing:
        groups = collections.OrderedDict()
        for c, d in failing:
            groups.setdefault(D.signature(c, d), []).append((c, d))
        print(f"\n{len(groups)} distinct mismatch signatures:\n")
        for (ops, fields), lst in groups.items():
            print(f"=== ops={','.join(ops)}  fields={','.join(fields)}  ({len(lst)} cases)")
            for c, d in sorted(lst, key=lambda x: len(x[0].items))[:args.show]:
                print(D.describe(c, d))
                print()
    return 0 if ok and not failing else 1


if __name__ == "__main__":
    sys.exit(main())
