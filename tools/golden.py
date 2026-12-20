#!/usr/bin/env python3
"""Golden guest-state hashes: a regression test for the whole game.

Runs the game headless along tests/golden/boot_to_gameplay.script (boot to
the first controllable scene, then ~300 vblanks of walking) with a fixed
clock (ILLBLEED_RTC), and compares per-area hashes of the guest state
(runtime/src/statehash.c: ram, regs, vram, aram, aica, pvr, mmio, plus the
guest cycle count; fb, the rendered picture in VRAM, is recorded but compared
only with --fb, because the soft and Vulkan renderers rasterise differently) at named checkpoints with tests/golden/boot_to_gameplay.txt.

  python -I tools/golden.py [--exe build/illbleed.exe]        check (ctest)
  python -I tools/golden.py --update                           re-record
  python -I tools/golden.py --matrix [--runs 3]                determinism check
  python -I tools/golden.py --diff REF_EXE [--ref-env K=V]     first divergence
                                                               vs a reference build

Exit codes: 0 pass, 1 mismatch or a non-zero game exit, 77 skipped (no
extracted/files/1ST_READ.BIN or no executable; ctest treats 77 as
"skipped"; --release turns a skip into a failure, exit 1).  The default
--exe is build/illbleed.exe.

When is --update legitimate?  Only when the guest is SUPPOSED to behave
differently, e.g.: a translator or runtime fix that changes what the guest
computes (a bug fix found by the oracle or the shadow checker), a timing
model change (ILLBLEED_CPI default, G2/DMA/GD-ROM timing, interrupt
delivery), a device model change that the game observes (AICA, PVR, Maple),
or an intentional change of the route script.  Before updating, run
--diff against a build of the previous commit and check that the first
divergence is where the change should have its effect.  Never update to make
a "pure refactor", a performance change or a renderer change pass: those
must not change the hashes (if they do, that is the bug the test is for).

New config/extra_functions.txt entries are different: the translator
charges a block's cycles at its start, the interpreter what it executes, so
moving a routine from the interpreter to translated code CAN change guest
timing where that routine runs.  The golden route passing only says the
route never reaches it (as with the attraction 3 routines of v0.7.16); it
does not prove the timing elsewhere is unchanged (review round 2 N8).  Say
so in the commit, and check a state where the routine runs when one exists.

Not covered: the rendered picture (fb, see above), host audio output, and
anything after the route.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GOLDEN = os.path.join(REPO, "tests", "golden", "boot_to_gameplay.txt")
SCRIPT = os.path.join(REPO, "tests", "golden", "boot_to_gameplay.script")
BINARY = os.path.join(REPO, "extracted", "files", "1ST_READ.BIN")
AREAS = ("cyc", "ram", "regs", "vram", "aram", "aica", "pvr", "mmio", "fb")
# compared by default: fb (the rendered picture in VRAM) depends on the renderer
COMPARED = [a for a in AREAS if a != "fb"]
# boot checkpoints by vblank (with the route's Start presses, measured at 374fdd6+):
#   150 "Could not perform autoload." message, 360 title (PRESS START BUTTON),
#   400 NEW GAME / LOAD GAME / OPTIONS menu, 580 intro (speech competition)
HASH_AT = "150,360,400,580"
BASE_ENV = {
    "ILLBLEED_RTC": "1000000000",   # bit-reproducible runs
    "ILLBLEED_INI": "none",         # ignore a user's illbleed.ini (overlay menu settings, cheats)
    "ILLBLEED_FAST": "1",           # no real-time pacing (does not change the hashes)
    "ILLBLEED_WINDOW": "0",
    "ILLBLEED_AUDIO": "0",          # no host audio thread (does not change the hashes)
    # renderer: the default (Vulkan if present, else soft); both give the same hashes
}
SKIP = 77
LINE = re.compile(r"^\[hash\] (\S+) v=(\d+) (.*)$")
TIMEOUT = 900

# --game: the route and checkpoints of each game (tests/golden/<name>.txt and
# .script).  D2 boots from its disc image (four GD-ROMs, one boot file): the
# image is found as the game finds it, through extracted/disc_image.txt, or
# taken from ILLBLEED_GDI in the environment (the only ILLBLEED_ variable
# passed through); with neither, the check is skipped.
GAMES = {
    "illbleed": {"name": "boot_to_gameplay", "hash_at": HASH_AT, "timeout": 900, "disc": False},
    # D2: 300 the WARP logo, 1440 the title; the route's `hash` items name the rest
    # The route's Start presses in the opening's scenes are the game's pause: the
    # cutscene fast-forward (it holds Start back for its 1 s hold) stays off here
    "d2": {"name": "d2_boot_to_cabin", "hash_at": "300,1440", "timeout": 1800, "disc": True,
           "env": {"ILLBLEED_CUTSCENE_FAST_FORWARD": "0"}},
}
PASS_ENV = []   # ILLBLEED_ variables passed through to the game (--game d2: ILLBLEED_GDI)


def select_game(game):
    global GOLDEN, SCRIPT, HASH_AT, TIMEOUT
    g = GAMES[game]
    BASE_ENV.update(g.get("env", {}))
    GOLDEN = os.path.join(REPO, "tests", "golden", g["name"] + ".txt")
    SCRIPT = os.path.join(REPO, "tests", "golden", g["name"] + ".script")
    HASH_AT = g["hash_at"]
    TIMEOUT = g["timeout"]
    if g["disc"]:
        PASS_ENV.append("ILLBLEED_GDI")


def disc_found():
    """a disc image the game will find (--game d2)"""
    gdi = os.environ.get("ILLBLEED_GDI", "")
    if gdi:
        return os.path.exists(gdi)
    txt = os.path.join(REPO, "extracted", "disc_image.txt")
    if not os.path.exists(txt):
        return False
    with open(txt, encoding="utf-8-sig") as f:
        p = f.readline().strip()
    return bool(p) and os.path.exists(p if os.path.isabs(p) else os.path.join(REPO, "extracted", p))


def default_exe():
    # build\ is the developer build (docs/DEVELOPING.md); pass --exe for any other
    return os.path.join(REPO, "build", "illbleed.exe")


def parse_env(items):
    out = {}
    for it in items or []:
        k, _, v = it.partition("=")
        out[k] = v
    return out


def run(exe, hash_at=None, extra_env=None, dump=None, timeout=None, tag="run"):
    """Runs the route; returns ([(label, vblank, {area: value})], seconds, log tail)."""
    hash_at = hash_at or HASH_AT
    timeout = timeout or TIMEOUT
    tmp = tempfile.mkdtemp(prefix="golden_")
    try:
        env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k in PASS_ENV}
        env.update(BASE_ENV)
        env.update({
            "ILLBLEED_INPUT_SCRIPT": SCRIPT,
            "ILLBLEED_VMU": os.path.join(tmp, "vmu.bin"),       # fresh VMU every run
            "ILLBLEED_INTERP_LOG": os.path.join(tmp, "interp_entries.txt"),
            "ILLBLEED_HASH_OUT": os.path.join(tmp, "hashes.txt"),
            "ILLBLEED_HASH_AT": hash_at,
        })
        if dump:
            env["ILLBLEED_HASH_DUMP"] = dump
        env.update(extra_env or {})
        t0 = time.time()
        p = subprocess.run([exe, BINARY], cwd=tmp, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=timeout)
        dt = time.time() - t0
        log = p.stdout.decode("utf-8", "replace").splitlines()
        hashes = []
        hp = env["ILLBLEED_HASH_OUT"]
        if os.path.exists(hp):
            for line in open(hp):
                m = LINE.match(line.strip())
                if m:
                    vals = dict(kv.split("=", 1) for kv in m.group(3).split())
                    hashes.append((m.group(1), int(m.group(2)), vals))
        if p.returncode != 0:
            print(f"[{tag}] exit code {p.returncode}; last output:\n  " + "\n  ".join(log[-15:]))
        return hashes, dt, log, p.returncode
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def read_golden(path):
    out = []
    for line in open(path):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        p = line.split()
        out.append((p[0], int(p[1][2:]), dict(kv.split("=", 1) for kv in p[2:])))
    return out


def write_golden(path, hashes, exe):
    with open(path, "w", newline="\n") as f:
        f.write("# Golden guest-state hashes for tools/golden.py (see its docstring before\n"
                "# re-recording with --update).  Hashes only: no game data.\n"
                f"# checkpoints: ILLBLEED_HASH_AT={HASH_AT} (v<N> labels) and the `hash` items of\n"
                f"# tests/golden/{os.path.basename(SCRIPT)}; env "
                + " ".join(f"{k}={v}" for k, v in BASE_ENV.items()) + "\n"
                "# <label> v=<vblank> " + " ".join(f"{a}=" for a in AREAS) + "\n")
        for label, v, vals in hashes:
            f.write(f"{label} v={v} " + " ".join(f"{a}={vals.get(a, '?')}" for a in AREAS) + "\n")


def compare(ref, test, ref_name="golden", test_name="run"):
    """-> list of (label, [areas]) that differ (a missing checkpoint counts)"""
    bad = []
    tmap = {lab: (v, vals) for lab, v, vals in test}
    for lab, v, vals in ref:
        if lab not in tmap:
            bad.append((lab, ["missing"]))
            continue
        tv, tvals = tmap[lab]
        areas = [a for a in COMPARED if vals.get(a) != tvals.get(a)]
        if tv != v:
            areas.insert(0, "vblank")
        if areas:
            bad.append((lab, areas))
    for lab, _, _ in test:
        if lab not in {r[0] for r in ref}:
            bad.append((lab, [f"not in {ref_name}"]))
    return bad


def report(bad, ref, test):
    if not bad:
        return
    tmap = {lab: (v, vals) for lab, v, vals in test}
    rmap = {lab: (v, vals) for lab, v, vals in ref}
    for lab, areas in bad:
        print(f"  {lab}: differs in {', '.join(areas)}")
        if lab in tmap and lab in rmap:
            for a in areas:
                if a in AREAS:
                    print(f"      {a:5s} expected {rmap[lab][1].get(a)}  got {tmap[lab][1].get(a)}")
                elif a == "vblank":
                    print(f"      vblank expected {rmap[lab][0]}  got {tmap[lab][0]}")


# ---------------------------------------------------------------- first divergence
def first_diff(a, b):
    """first index where two hash lists (same HASH_AT) differ, matching by label"""
    bm = {lab: (v, vals) for lab, v, vals in b}
    for i, (lab, v, vals) in enumerate(a):
        if lab not in bm or bm[lab][1] != vals or bm[lab][0] != v:
            return i
    return None


def byte_ranges(x, y, base, limit=12):
    out = []
    n = min(len(x), len(y))
    i = 0
    while i < n and len(out) < limit:
        if x[i] == y[i]:
            i += 1
            continue
        j = i
        while j < n and (x[j] != y[j] or (j + 16 < n and x[j:j + 16] != y[j:j + 16])):
            j += 1
        out.append((base + i, base + j, sum(1 for k in range(i, j) if x[k] != y[k])))
        i = j
    return out


def diff_dumps(da, db, label):
    print(f"\n== {label}: area dumps ({da} vs {db})")
    for ext, base, name in (("vram", 0x04000000, "VRAM (64-bit-path offset)"), ("aram", 0x00800000, "ARAM"),
                            ("aica", 0x00700000, "AICA registers (16-bit words)"),
                            ("pvr", 0x005F8000, "PVR registers")):
        pa, pb = os.path.join(da, f"{label}.{ext}"), os.path.join(db, f"{label}.{ext}")
        if not (os.path.exists(pa) and os.path.exists(pb)):
            continue
        x, y = open(pa, "rb").read(), open(pb, "rb").read()
        if x == y:
            print(f"  {name}: same")
            continue
        rs = byte_ranges(x, y, base)
        print(f"  {name}: {sum(1 for i in range(min(len(x), len(y))) if x[i] != y[i])} bytes differ; first ranges:")
        for s, e, n in rs:
            print(f"     {s:08X}-{e:08X} {n} B  ref {x[s - base:min(e, s + 16) - base].hex(' ')}"
                  f"  test {y[s - base:min(e, s + 16) - base].hex(' ')}")


def diff_mode(args):
    ref_exe, test_exe = os.path.abspath(args.diff), os.path.abspath(args.exe)
    renv, tenv = parse_env(args.ref_env), parse_env(args.test_env)
    step = args.step
    span = f"0-4000/{step}"
    print(f"pass 1: hashes every {step} vblanks (ref {ref_exe} {renv or ''}, test {test_exe} {tenv or ''})")
    a, _, _, _ = run(ref_exe, span, renv, tag="ref")
    b, _, _, _ = run(test_exe, span, tenv, tag="test")
    i = first_diff(a, b)
    if i is None:
        print(f"no difference at {len(a)} checkpoints (ref) / {len(b)} (test)")
        return 0
    lab, v, _ = a[i]
    lo = a[i - 1][1] if i > 0 else 0
    print(f"first differing checkpoint: {lab} (vblank {v}); previous equal: vblank {lo}")
    print(f"pass 2: every vblank in {lo}-{v}")
    a2, _, _, _ = run(ref_exe, f"{lo}-{v}", renv, tag="ref")
    b2, _, _, _ = run(test_exe, f"{lo}-{v}", tenv, tag="test")
    j = first_diff(a2, b2)
    if j is None:
        j, a2, b2 = 0, a[i:i + 1], b[i:i + 1]
        print("(pass 2 found no difference: the divergence is not reproducible run to run?)")
    lab2, v2, va = a2[j]
    vb = {l: x for l, _, x in b2}.get(lab2, {})
    prev = a2[j - 1][1] if j > 0 else lo
    print(f"first differing vblank: {v2} ({lab2}); areas: "
          + ", ".join(f"{k} {va.get(k)}/{vb.get(k)}" for k in AREAS if va.get(k) != vb.get(k)))
    out = os.path.abspath(args.out or tempfile.mkdtemp(prefix="golden_diff_"))
    da, db = os.path.join(out, "ref"), os.path.join(out, "test")
    for d in (da, db):
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d)
    print(f"pass 3: dumps at vblanks {prev} and {v2} -> {out}")
    run(ref_exe, f"{prev},{v2}", renv, dump=da, tag="ref")
    run(test_exe, f"{prev},{v2}", tenv, dump=db, tag="test")
    cmp = [sys.executable, "-I", os.path.join(REPO, "tools", "oracle", "compare.py"), da, db, "--no-ignore",
           "--details", "2", "--no-boot-mask"]
    if args.functions:
        cmp += ["--functions", args.functions]
    print("$ " + " ".join(cmp))
    subprocess.run(cmp)
    diff_dumps(da, db, f"v{v2:06d}")
    print(f"\ndumps kept in {out} (oracle capture format: compare.py, plus raw .vram/.aram/.aica/.pvr)")
    return 1


# ---------------------------------------------------------------- main
def main():
    sys.stdout.reconfigure(line_buffering=True)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", default=default_exe())
    ap.add_argument("--game", default="illbleed", choices=sorted(GAMES),
                    help="whose route and golden file (tests/golden/<route>.txt/.script)")
    ap.add_argument("--golden", default=None)
    ap.add_argument("--update", action="store_true", help="re-record the golden file (read the docstring first)")
    ap.add_argument("--matrix", action="store_true",
                    help="determinism: --runs runs x renderer soft/vulkan x ILLBLEED_FAST 1/0, all must match")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--diff", metavar="REF_EXE", help="first-divergence search: REF_EXE vs --exe")
    ap.add_argument("--ref-env", action="append", metavar="K=V", help="extra env for the reference run (--diff)")
    ap.add_argument("--test-env", action="append", metavar="K=V", help="extra env for the test run (--diff, check)")
    ap.add_argument("--step", type=int, default=10, help="--diff: first-pass checkpoint spacing in vblanks")
    ap.add_argument("--out", help="--diff: where to keep the dumps")
    ap.add_argument("--functions", help="--diff: functions.txt of the generated code (names in compare.py)")
    ap.add_argument("--fb", action="store_true", help="also compare fb (the rendered picture: same renderer only)")
    ap.add_argument("--release", action="store_true", help="a missing input or exe fails (exit 1) instead of skipping")
    args = ap.parse_args()
    select_game(args.game)
    args.golden = args.golden or GOLDEN
    skip = 1 if args.release else SKIP
    if GAMES[args.game]["disc"] and not disc_found():
        print(f"{'FAIL' if args.release else 'SKIP'}: no {args.game} disc image (ILLBLEED_GDI, or "
              f"extracted/disc_image.txt naming the disc 1 image)")
        return skip
    if args.fb:
        COMPARED.append("fb")

    if not os.path.exists(BINARY):
        print(f"{'FAIL' if args.release else 'SKIP'}: {BINARY} not found (extract the disc first, see README)")
        return skip
    if not os.path.exists(args.exe):
        print(f"{'FAIL' if args.release else 'SKIP'}: {args.exe} not found")
        return skip
    if args.diff:
        return diff_mode(args)

    if args.update:
        hashes, dt, _, rc = run(args.exe, extra_env=parse_env(args.test_env))
        if not hashes or rc != 0:
            print(f"not recorded: {len(hashes)} checkpoint(s), exit code {rc}")
            return 1
        write_golden(args.golden, hashes, args.exe)
        print(f"wrote {len(hashes)} checkpoints to {args.golden} ({dt:.1f} s)")
        return 0

    if not os.path.exists(args.golden):
        print(f"no golden file {args.golden}: record one with --update")
        return 1
    ref = read_golden(args.golden)
    configs = [({}, "default")]
    if args.matrix:
        configs = []
        for r in ("soft", "vulkan"):
            for fast in ("1", "0"):
                for k in range(args.runs):
                    configs.append(({"ILLBLEED_RENDERER": r, "ILLBLEED_FAST": fast},
                                    f"renderer={r} fast={fast} run {k + 1}"))
    fails = 0
    for env, name in configs:
        env = dict(env, **parse_env(args.test_env))
        hashes, dt, log, rc = run(args.exe, extra_env=env, tag=name)
        bad = compare(ref, hashes)
        if rc != 0:
            # the hashes can all match and the game still crash at the exit
            bad.append(("exit", [f"exit code {rc}"]))
        interp = [l for l in log if l.startswith("[interp] no translated function")]
        if interp:
            # untranslated code on the route: add the entries to the game's
            # extra_functions.txt (D2 build 2's combat lock-up followed two)
            bad.append(("interp", [l.split(":", 1)[0].replace("[interp] no translated function at ", "")
                                   for l in interp[:8]]))
            print("interpreter fallbacks on the route (untranslated code):\n  " + "\n  ".join(interp[:8]))
        if args.game == "d2" and not any(l.startswith("[saveicon] the game's VMU save icon: found") for l in log):
            # the quick-save indicator's icon comes from the player's boot file (saveicon.c)
            bad.append(("saveicon", ["D2's VMU save icon was not found in the boot file"]))
        print(f"{name}: {len(hashes)} checkpoints, {dt:.1f} s: {'PASS' if not bad else 'FAIL'}")
        if bad:
            fails += 1
            report(bad, ref, hashes)
            first = bad[0][0]
            print(f"first differing checkpoint: {first}.  To find where the guest diverged, run\n"
                  f"  python -I tools/golden.py --exe {args.exe} --diff <illbleed.exe built from the last good commit>")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
