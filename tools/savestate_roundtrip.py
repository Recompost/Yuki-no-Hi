#!/usr/bin/env python3
"""Save-state round trip: proof by determinism (runtime/src/savestate.c).

Run A boots along an input-script route, saves states at the first safe
point from each vblank N (ILLBLEED_SAVESTATE), runs on to vblank M and hashes
the guest state there (runtime/src/statehash.c).  Run B, one per state, starts
from it (ILLBLEED_LOADSTATE), runs to M and hashes.  Every area must match
(fb, the rendered picture in VRAM, included: same renderer both times).
Run A also presses F5, F9 and Shift+F9 (the script's `quick` items) after the
route with quick saves off (no ini = Original): each must only show "Quick
saves are off (Settings > Saves)", with no quick-save file and no load.

  python -I tools/savestate_roundtrip.py [--exe build/illbleed.exe] [--load-exe OTHER.exe]
         [--script tools/input_scripts/boot_to_gameplay.txt] [--at 150,960] [--hash 1100]
         [--keep DIR] [--game d2] [--no-exit] [--env NAME=VALUE ...]

--game d2 needs D2's disc image (ILLBLEED_GDI, passed through, or
extracted/disc_image.txt) and SKIPs without it.  --no-exit copies the script
into the route without its `exit` items (a golden route that ends the run),
and --env sets more variables in every run (ILLBLEED_DISC=2: start with disc 2
in, for a route across a disc change).

--prep ROUTE[,TAIL] first runs a preparing run P whose memory card every
other run starts from: ROUTE without its exit items, then TAIL (D2: the golden
route to the cabin, then a save to the card, so that the route of A can load
it from the title: a quick save after a card load).

--quick turns quick saves on (ILLBLEED_QUICK_SAVES=1) and, instead of the
"off" check, presses F5 after the route: the quick save must be written within
about 2 s (150 vblanks) of the press, and it is compared like the --at states.

--hash takes ILLBLEED_HASH_AT's forms (n, a-b, a-b/step, comma-separated):
every checkpoint must match.  --load-exe runs B with another build: states
survive updates, so a build with different generated code that computes the
same must continue a state exactly as the build that saved it.

Exit codes: 0 pass, 1 mismatch or failure, 77 skipped (no
extracted/files/1ST_READ.BIN or no executable; ctest treats 77 as skipped).
States hold game RAM: they are written to a temporary directory (or --keep,
which must not be in the repository's tracked files) and never committed.

Isolation: every run is headless with host input off (ILLBLEED_HOST_INPUT=0)
and keeps its VMU, session log, save states, bug reports and Vulkan pipeline
cache in the work directory, so nothing is shared with a game being played
or another test.  The route runs through a wrapper script that keeps the
scripted (idle) pad on port A until after the last hash: when a script ends,
port A reads the host pad, and the v0.7.16 gate saw this test take the
play-tester's controller between vblank 950 (end of the route) and 1100
(the hash) and fail with hashes that changed from run to run.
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
BINARY = os.path.join(REPO, "extracted", "files", "1ST_READ.BIN")
SCRIPT = os.path.join(REPO, "tools", "input_scripts", "boot_to_gameplay.txt")
BASE_ENV = {
    "ILLBLEED_RTC": "1000000000",   # bit-reproducible runs
    "ILLBLEED_INI": "none",         # ignore a user's illbleed.ini (overlay menu settings, cheats)
    "ILLBLEED_FAST": "1",
    "ILLBLEED_WINDOW": "0",
    "ILLBLEED_AUDIO": "0",
    "ILLBLEED_HOST_INPUT": "0",     # never the real pad or keyboard (also the default when headless)
}
SKIP = 77
HASH = re.compile(r"^\[hash\] (\S+) v=(\d+) (.*)$")
SAVED = re.compile(r"\[savestate\] saved (.+) at vblank (\d+) \(cycle \d+\): ([\d.]+) MiB state, ([\d.]+) MiB file, (\d+) ms")
READ = re.compile(r"\[savestate\] read .* in (\d+) ms")
LOADED = re.compile(r"\[savestate\] loaded: vblank (\d+), .* (\d+) parked fibers? rebuilt, (\d+) ms")


def default_exe():
    for d in ("build", "build-ss"):
        p = os.path.join(REPO, d, "illbleed.exe")
        if os.path.exists(p):
            return p
    return os.path.join(REPO, "build", "illbleed.exe")


PASS_ENV = []   # ILLBLEED_ variables passed through (--game d2: ILLBLEED_GDI)
EXTRA_ENV = {}  # --env


def disc_found():
    """a D2 disc image the game will find"""
    gdi = os.environ.get("ILLBLEED_GDI", "")
    if gdi:
        return os.path.exists(gdi)
    txt = os.path.join(REPO, "extracted", "disc_image.txt")
    if not os.path.exists(txt):
        return False
    with open(txt, encoding="utf-8-sig") as f:
        p = f.readline().strip()
    return bool(p) and os.path.exists(p if os.path.isabs(p) else os.path.join(REPO, "extracted", p))


def run(exe, work, tag, env_extra, timeout):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k in PASS_ENV}
    env.update(BASE_ENV)
    env.update(EXTRA_ENV)
    env.update({   # everything the game writes stays in the work directory
        "ILLBLEED_LOG": os.path.join(work, f"session_{tag}.txt"),
        "ILLBLEED_SAVESTATE_DIR": work,
        "ILLBLEED_BUGREPORT_DIR": os.path.join(work, "bugreports"),
        "ILLBLEED_PIPELINE_CACHE": os.path.join(work, "pipelines.bin"),
        "ILLBLEED_INTERP_LOG": os.path.join(work, f"interp_{tag}.txt"),
    })
    env.update(env_extra)
    env["ILLBLEED_HASH_OUT"] = os.path.join(work, f"hash_{tag}.txt")
    t0 = time.time()
    p = subprocess.run([exe, BINARY], cwd=work, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=timeout)
    log = p.stdout.decode("utf-8", "replace").splitlines()
    with open(os.path.join(work, f"log_{tag}.txt"), "w") as f:
        f.write("\n".join(log) + "\n")
    hashes = {}
    if os.path.exists(env["ILLBLEED_HASH_OUT"]):
        for line in open(env["ILLBLEED_HASH_OUT"]):
            m = HASH.match(line.strip())
            if m:
                hashes[m.group(1)] = (int(m.group(2)), dict(kv.split("=", 1) for kv in m.group(3).split()))
    if p.returncode != 0:
        print(f"[{tag}] exit code {p.returncode}; last output:\n  " + "\n  ".join(log[-12:]))
    return hashes, log, time.time() - t0, p.returncode


def hash_points(spec):
    """the vblanks of an ILLBLEED_HASH_AT value (statehash.c's forms)"""
    out = []
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        rng, _, step = part.partition("/")
        lo, _, hi = rng.partition("-")
        lo = int(lo)
        hi = int(hi) if hi else lo
        out += range(lo, hi + 1, int(step) if step else 1)
    return sorted(set(out))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", default=default_exe())
    ap.add_argument("--script", default=SCRIPT)
    ap.add_argument("--at", default="150,960", help="vblanks N to save at (comma-separated)")
    ap.add_argument("--load-exe", help="executable for the runs from the states (default: --exe)")
    ap.add_argument("--hash", default="1100", help="vblanks M to compare at (after every N): n, a-b, a-b/step, ...")
    ap.add_argument("--keep", help="directory for states, logs and hashes (kept)")
    ap.add_argument("--timeout", type=int, default=1800)
    ap.add_argument("--game", default="illbleed", choices=("illbleed", "d2"))
    ap.add_argument("--no-exit", action="store_true", help="drop the script's exit items")
    ap.add_argument("--env", action="append", default=[], metavar="NAME=VALUE")
    ap.add_argument("--prep", metavar="ROUTE[,TAIL]", help="a run that makes the memory card the others start with")
    ap.add_argument("--quick", action="store_true", help="quick saves on: F5 after the route must save within ~2 s")
    a = ap.parse_args()
    if a.quick:
        EXTRA_ENV["ILLBLEED_QUICK_SAVES"] = "1"
    for kv in a.env:
        k, _, v = kv.partition("=")
        EXTRA_ENV[k] = v
    if a.game == "d2":
        PASS_ENV.append("ILLBLEED_GDI")
        if not disc_found():
            print("SKIP: no D2 disc image (set ILLBLEED_GDI or write extracted/disc_image.txt)")
            return SKIP
    a.script = os.path.abspath(a.script)   # the runs start in the work directory
    if not os.path.exists(BINARY):
        print(f"SKIP: {BINARY} not found (extract the disc first)")
        return SKIP
    if not os.path.exists(a.exe):
        print(f"SKIP: {a.exe} not found")
        return SKIP
    a.load_exe = a.load_exe or a.exe
    if not os.path.exists(a.load_exe):
        print(f"SKIP: {a.load_exe} not found")
        return SKIP
    ns = [int(x) for x in a.at.split(",") if x.strip()]
    ms = hash_points(a.hash)
    if not ms or any(n >= min(ms) for n in ns):
        print("every --at must be before --hash")
        return 1
    work = a.keep or tempfile.mkdtemp(prefix="ssrt_")
    os.makedirs(work, exist_ok=True)
    # run to a little past M (vblanks at 59.94 Hz), then exit
    exit_after = f"{max(ms) / 59.94 + 1.5:.2f}"
    try:
        vmu_a = os.path.join(work, "vmu_A.bin")
        if a.prep:
            # run P: a route and a tail that leave a save on the card; A starts with it
            parts = [os.path.abspath(x) for x in a.prep.split(",")]
            prep = os.path.join(work, "prep.txt")
            with open(prep, "w") as f:
                for i, part in enumerate(parts):
                    with open(part, encoding="utf-8-sig") as src:
                        lines = src.readlines()
                    if i < len(parts) - 1:
                        lines = [l for l in lines if l.split()[:1] != ["exit"]]
                    f.write("".join(lines).rstrip("\n") + "\n")
            vmu_p = os.path.join(work, "vmu_P.bin")
            _, log_p, dt_p, rc = run(a.exe, work, "P", {"ILLBLEED_INPUT_SCRIPT": prep, "ILLBLEED_VMU": vmu_p},
                                     a.timeout)
            if rc != 0 or not os.path.exists(vmu_p):
                print(f"FAIL: the preparing run made no memory card (see {work}/log_P.txt)")
                return 1
            interp = [l for l in log_p if l.startswith("[interp] no translated function")]
            if interp:   # the preparing route reaches untranslated code too
                print("FAIL: interpreter fallbacks in run P\n    " + "\n    ".join(interp[:8]))
                return 1
            shutil.copyfile(vmu_p, vmu_a)
            print(f"run P: {dt_p:.0f} s, memory card made")
        # the route, then an idle press after the last hash: the script (not
        # the host pad) drives port A up to every checkpoint.  After the route,
        # F5, F9 and Shift+F9 with quick saves off (ILLBLEED_INI=none is
        # Original): each only says so, writes and loads nothing, and changes
        # no guest state (the hashes after it still match)
        route = os.path.join(work, "route.txt")
        with open(route, "w") as f:
            if a.no_exit:
                with open(a.script, encoding="utf-8-sig") as src:
                    f.write("".join(l for l in src if l.split()[:1] != ["exit"]))
            else:
                f.write(f"include {a.script}\n")
            if a.quick:   # F5 only: a load would rewind run A
                f.write(f"log F5\nsavestate quick\n{max(ms) + 30} - 1\n")
            else:
                f.write(f"savestate quick\nloadstate quick\nloadstate quick-backup\n"
                        f"{max(ms) + 30} - 1\n")
        a.script = route
        states = {n: os.path.join(work, f"state_{n}.ilbstate") for n in ns}
        env_a = {
            "ILLBLEED_INPUT_SCRIPT": a.script,
            "ILLBLEED_VMU": vmu_a,
            "ILLBLEED_SAVESTATE": ";".join(f"{states[n]}@{n}" for n in ns),
            "ILLBLEED_HASH_AT": str(a.hash),
            "ILLBLEED_EXIT_AFTER": exit_after,
        }
        ha, log_a, dt_a, rc = run(a.exe, work, "A", env_a, a.timeout)
        saved = {}
        for line in log_a:
            m = SAVED.search(line)
            if m:
                saved[os.path.normcase(m.group(1))] = (int(m.group(2)), float(m.group(3)), float(m.group(4)), int(m.group(5)))
        labels = [f"v{m:06d}" for m in ms]
        missing = [l for l in labels if l not in ha]
        if missing:
            print(f"FAIL: run A has no hash at {', '.join(missing[:5])} (see {work}/log_A.txt)")
            return 1
        print(f"run A: {dt_a:.0f} s, {len(labels)} checkpoint(s) v={ha[labels[0]][0]}..{ha[labels[-1]][0]}")
        failures = 0
        interp = [l for l in log_a if l.startswith("[interp] no translated function")]
        if interp:   # untranslated code on the route (D2 build 2's lock-up followed two)
            print("  interpreter fallbacks in run A: FAIL\n    " + "\n    ".join(interp[:8]))
            failures += 1
        if a.quick:
            press = next((int(m.group(1)) for m in map(re.compile(r"\[input\] vblank (\d+): F5$").search, log_a) if m),
                         None)
            # quicksave.ilbstate, or with the game's own extension (gamedesc.h state_ext)
            qs = next((p for p in saved if re.fullmatch(r"quicksave\.[a-z]+state", os.path.basename(p))), None)
            info = saved.get(qs)
            if press is None or not info or info[0] - press > 150 or info[0] >= min(ms):
                print(f"  F5: FAIL, pressed at v={press}, saved {'at v=%d' % info[0] if info else 'never'} "
                      f"(must be within 150 vblanks and before the first hash)")
                failures += 1
            else:
                print(f"  F5: pressed at v={press}, quick save written at v={info[0]}")
                states[-1] = qs   # compared like the --at states
                ns.append(-1)
        else:
            off = sum(1 for line in log_a if line.endswith("[savestate] message: Quick saves are off (Settings > Saves)"))
            quick = [p for p in os.listdir(work) if p.startswith("quicksave")]
            acted = [line for line in log_a if "quicksave" in line or "[savestate] loaded:" in line]
            if off != 3 or quick or acted:
                print(f"  quick saves off: FAIL, {off} of 3 messages, files {quick}, actions {acted[:3]}")
                failures += 1
            else:
                print("  quick saves off: F5, F9 and Shift+F9 each said so; nothing saved or loaded")
        for n in ns:
            info = saved.get(os.path.normcase(states[n]))
            if not info or not os.path.exists(states[n]):
                print(f"  {'F5' if n < 0 else 'N=%d' % n}: FAIL, no state saved (no safe point before the run ended?)")
                failures += 1
                continue
            env_b = {
                "ILLBLEED_INPUT_SCRIPT": a.script,
                "ILLBLEED_VMU": os.path.join(work, f"vmu_B{n}.bin"),
                "ILLBLEED_LOADSTATE": states[n],
                "ILLBLEED_LOADSTATE_VMU": "1",
                "ILLBLEED_HASH_AT": str(a.hash),
                "ILLBLEED_EXIT_AFTER": exit_after,
            }
            hb, log_b, dt_b, rc = run(a.load_exe, work, f"B{n}", env_b, a.timeout)
            interp = [l for l in log_b if l.startswith("[interp] no translated function")]
            if interp:
                print(f"  interpreter fallbacks in run B{n}: FAIL\n    " + "\n    ".join(interp[:8]))
                failures += 1
            rd = next((int(m.group(1)) for m in map(READ.search, log_b) if m), None)
            ld = next((m for m in map(LOADED.search, log_b) if m), None)
            perf = (f"saved at v={info[0]}: {info[1]:.1f} MiB state, {info[2]:.1f} MiB file, save {info[3]} ms, "
                    f"read {rd} ms, restore {ld.group(3) if ld else '?'} ms, "
                    f"{ld.group(2) if ld else '?'} fibers rebuilt")
            missing = [l for l in labels if l not in hb]
            if missing:
                print(f"  {'F5' if n < 0 else 'N=%d' % n}: FAIL, run B has no hash at {', '.join(missing[:5])} ({perf}; see {work}/log_B{n}.txt)")
                failures += 1
                continue
            bad = None
            for label in labels:   # the first checkpoint that differs
                va, vals_a = ha[label]
                vb, vals_b = hb[label]
                diff = [k for k in sorted(set(vals_a) | set(vals_b)) if vals_a.get(k) != vals_b.get(k)]
                if va != vb:
                    diff.insert(0, "vblank")
                if diff:
                    bad = (label, diff, vals_a, vals_b)
                    break
            if bad:
                label, diff, vals_a, vals_b = bad
                print(f"  {'F5' if n < 0 else 'N=%d' % n}: MISMATCH at {label} in {', '.join(diff)} ({perf})")
                for k in diff:
                    if k != "vblank":
                        print(f"      {k:5s} A {vals_a.get(k)}  B {vals_b.get(k)}")
                failures += 1
            else:
                print(f"  {'F5' if n < 0 else 'N=%d' % n}: identical at {len(labels)} checkpoint(s) "
                      f"v={hb[labels[0]][0]}..{hb[labels[-1]][0]} ({perf})")
        print("PASS" if not failures else f"FAIL ({failures} of {len(ns) + 1} checks)")
        return 1 if failures else 0
    finally:
        if not a.keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
