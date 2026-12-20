#!/usr/bin/env python3
"""A D2 route with expectations on its log: the host-side D2 features
(runtime/src/d2_game.c: movie skip, cutscene skip, first-person controls,
the free camera) are checked by running an input-script route headless and
reading what the runtime and the script say.

  python -I tools/d2_route_check.py --exe build/illbleed.exe --script ROUTE[,TAIL...]
         [--prep ROUTE[,TAIL]] [--expect [N:]REGEX ...] [--reject REGEX ...]
         [--env NAME=VALUE ...] [--card VMU | --card-env NAME] [--state-env NAME]
         [--compare ROUTE2 [--compare-env NAME=VALUE ...] [--progress DUMP ...]] [--keep DIR]

The run must end with exit code 0: a `wait-mem` that times out ends a
headless run with exit code 3, so a route's waits are its assertions on the
game's state.  ROUTE,TAIL: the route (a golden route, say) without its exit
items, then TAIL.  Every --expect must match a log line (N: at least N lines,
=N: exactly N),
no --reject may match one, nothing may run untranslated ("[interp] no
translated function") and the stack may not drift ("[stack] ... the stack is
drifting", runtime/src/stackdrift.c).  --prep runs ROUTE (without its exit items) and TAIL
first and starts the checked run from the memory card it leaves (a save made
on the golden route, say).  --card starts from a COPY of a memory card image
(a player's save, never written; the check SKIPs when it is not given or
not there: a route that needs a place only a save reaches).  --state-env
NAME: a COPY of the save state that environment variable names is put in the
run's directory as start.ilbstate for the script's `loadstate start.ilbstate`
(SKIPs without one: a player's state is never in the repository).  --compare runs
ROUTE2 as well (same settings) and requires every hash label the two share
to have the same guest-state hash: a host feature that must leave the game
as it would have been (the cutscene fast-forward vs watching).
--compare-env NAME=VALUE sets a variable for the compared run only, and
--progress DUMP (a `dump-ram DUMP` both routes make) compares the story's
progress fields in the two dumps (tools/d2_progress_compare.py) instead of
the hashes: a host feature that may change the timing but not the story
(the faster scene fast-forward, ff_fast_scenes, on vs off); with it,
--hash-area AREA still requires that area of every shared hash label to
match (aica: the same voices playing).

--game is always D2: the disc image is found as golden.py finds it (ILLBLEED_GDI
or extracted/disc_image.txt); without one the check SKIPs (77).  Every run is
headless with host input off and keeps its VMU and logs in a temporary
directory (or --keep, outside the repository's tracked files).  Each run
writes its coverage map there (ILLBLEED_COVERAGE, coverage.h); with
D2_COVERAGE_DIR set, a copy of each is kept there for tools/coverage_merge.py.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINARY = os.path.join(REPO, "extracted", "files", "1ST_READ.BIN")
BASE_ENV = {
    "ILLBLEED_RTC": "1000000000",   # bit-reproducible runs
    "ILLBLEED_INI": "none",         # no user settings
    "ILLBLEED_FAST": "1",
    "ILLBLEED_WINDOW": "0",
    "ILLBLEED_AUDIO": "0",
    "ILLBLEED_HOST_INPUT": "0",     # never the real pad or keyboard
    # the headless output size: without it, aspect auto (the Enhanced preset)
    # takes the primary display's mode, and the widescreen factor changes what
    # the game does (a Remote Desktop session at 1512x950 gave the first fight
    # another course than the 640x480 the expectations were written at)
    "ILLBLEED_OUTPUT_SIZE": "640x480",
}
SKIP = 77
INTERP = "[interp] no translated function"
DRIFT = "the stack is drifting"   # runtime/src/stackdrift.c (coverage.h)


def disc_found():
    gdi = os.environ.get("ILLBLEED_GDI", "")
    if gdi:
        return os.path.exists(gdi)
    txt = os.path.join(REPO, "extracted", "disc_image.txt")
    if not os.path.exists(txt):
        return False
    with open(txt, encoding="utf-8-sig") as f:
        p = f.readline().strip()
    return bool(p) and os.path.exists(p if os.path.isabs(p) else os.path.join(REPO, "extracted", p))


def expect_spec(e):
    """an --expect: (count, exact, regex) from N:REGEX (at least N), =N:REGEX
    (exactly N) or REGEX (at least 1)"""
    m = re.match(r"(=?)(\d+):(.*)", e)
    return (int(m.group(2)), m.group(1) == "=", m.group(3)) if m else (1, False, e)


def without_exit(path):
    with open(path, encoding="utf-8") as f:
        return [ln for ln in f.read().splitlines() if not re.match(r"\s*exit\b", ln)]


def coverage_name(script, work, tag, test=""):
    """the kept coverage map's file name: the ctest test (D2_TEST_NAME, set by
    CMakeLists.txt) and the script, so tests that share a script (four run
    d2_modern_move.txt) keep a map each; by the script alone the last one won
    (code review D-8)"""
    name = os.path.splitext(os.path.basename(script))[0]
    if name in ("route", "prep"):
        name = os.path.basename(work.rstrip("/\\"))
    if test and test != name:
        name = "%s-%s" % (test, name)
    return "%s-%s.txt" % (name, tag)


def run(exe, script, work, extra_env, tag, timeout):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k == "ILLBLEED_GDI"}
    env.update(BASE_ENV)
    cov = os.path.join(work, "coverage-%s.txt" % tag)
    env.update({"ILLBLEED_INPUT_SCRIPT": script, "ILLBLEED_VMU": os.path.join(work, "vmu.bin"),
                "ILLBLEED_INTERP_LOG": os.path.join(work, "interp_entries.txt"),
                "ILLBLEED_COVERAGE": cov})
    env.update(extra_env)
    flags = 0x4000 if os.name == "nt" else 0   # BELOW_NORMAL_PRIORITY_CLASS
    p = subprocess.run([exe, BINARY], cwd=work, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=timeout, creationflags=flags)
    log = p.stdout.decode("utf-8", "replace").splitlines()
    with open(os.path.join(work, tag + ".log"), "w", encoding="utf-8") as f:
        f.write("\n".join(log) + "\n")
    # D2_COVERAGE_DIR: keep each run's coverage map (coverage.h) for
    # tools/coverage_merge.py, named after the test, the script and the run
    keep = os.environ.get("D2_COVERAGE_DIR", "")
    if keep and os.path.isfile(cov):
        os.makedirs(keep, exist_ok=True)
        shutil.copyfile(cov, os.path.join(keep, coverage_name(script, work, tag, os.environ.get("D2_TEST_NAME", ""))))
    return p.returncode, log


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--script", required=True)
    ap.add_argument("--prep")
    ap.add_argument("--expect", action="append", default=[])
    ap.add_argument("--reject", action="append", default=[])
    ap.add_argument("--env", action="append", default=[])
    ap.add_argument("--card")
    ap.add_argument("--card-env", help="--card from this environment variable (read when the check runs)")
    ap.add_argument("--state-env", help="a save state named by this environment variable, copied to start.ilbstate "
                    "in the run's directory (the script loads it: `loadstate start.ilbstate`); SKIPs without one")
    ap.add_argument("--compare")
    ap.add_argument("--compare-env", action="append", default=[],
                    help="NAME=VALUE for the --compare run only (an option on in one run, off in the other)")
    ap.add_argument("--progress", action="append", default=[],
                    help="a RAM dump (dump-ram) both routes write: its story fields must be the same "
                         "(tools/d2_progress_compare.py) instead of the hashes")
    ap.add_argument("--hash-area", action="append", default=[],
                    help="with --progress: this area (aica, vram ...) of every hash label both routes print must match")
    ap.add_argument("--keep")
    ap.add_argument("--timeout", type=int, default=1500)
    a = ap.parse_args()
    if a.card_env:
        a.card = os.environ.get(a.card_env, "")
    if not os.path.exists(a.exe) or not os.path.exists(BINARY) or not disc_found():
        print("SKIP: no executable, boot file or D2 disc image")
        return SKIP
    if a.card is not None and not (a.card and os.path.isfile(a.card)):
        print("SKIP: no memory card image (--card)")
        return SKIP
    state = os.environ.get(a.state_env, "") if a.state_env else None
    if state is not None and not (state and os.path.isfile(state)):
        print("SKIP: no save state (%s)" % a.state_env)
        return SKIP
    extra = dict(kv.split("=", 1) for kv in a.env)
    work = a.keep or tempfile.mkdtemp(prefix="d2check_")
    os.makedirs(work, exist_ok=True)
    if a.card:
        shutil.copyfile(a.card, os.path.join(work, "vmu.bin"))   # a copy: the game writes its card
    if state:
        shutil.copyfile(state, os.path.join(work, "start.ilbstate"))   # a copy: never the player's file
    try:
        if a.prep:
            parts = a.prep.split(",")
            lines = without_exit(parts[0])
            for tail in parts[1:]:
                lines += open(tail, encoding="utf-8").read().splitlines()
            ps = os.path.join(work, "prep.txt")
            with open(ps, "w", encoding="utf-8") as f:
                f.write("\n".join(lines) + "\n")
            rc, log = run(a.exe, ps, work, extra, "prep", a.timeout)
            if rc != 0:
                print("FAIL: the preparing run ended with exit code %d:\n  %s" % (rc, "\n  ".join(log[-12:])))
                return 1
        parts = a.script.split(",")
        script = os.path.abspath(parts[0])
        if len(parts) > 1:   # ROUTE,TAIL...: the route without its exit items, then the tails
            lines = without_exit(parts[0])
            for i, tail in enumerate(parts[1:]):
                lines += without_exit(tail) if i < len(parts) - 2 else open(tail, encoding="utf-8").read().splitlines()
            script = os.path.join(work, "route.txt")
            with open(script, "w", encoding="utf-8") as f:
                f.write("\n".join(lines) + "\n")
        vmu = os.path.join(work, "vmu.bin")
        vmu0 = open(vmu, "rb").read() if os.path.exists(vmu) else None   # the card both runs start from
        rc, log = run(a.exe, script, work, extra, "run", a.timeout)
        ok = True
        if rc != 0:
            print("FAIL: exit code %d (3: a wait timed out):\n  %s" % (rc, "\n  ".join(log[-15:])))
            ok = False
        for e in a.expect:
            n, exact, rx = expect_spec(e)
            hits = [ln for ln in log if re.search(rx, ln)]
            good = len(hits) == n if exact else len(hits) >= n
            print("%s: %d line(s) match %r (want %s%d)" % ("ok" if good else "FAIL", len(hits), rx,
                                                         "exactly " if exact else "", n))
            for ln in hits[:4]:
                print("    " + ln)
            ok &= good
        for rx in a.reject:
            hits = [ln for ln in log if re.search(rx, ln)]
            if hits:
                print("FAIL: %r matches: %s" % (rx, hits[0]))
                ok = False
        if a.compare:
            if vmu0 is None:
                if os.path.exists(vmu):
                    os.remove(vmu)
            else:
                with open(vmu, "wb") as f:
                    f.write(vmu0)
            for name in a.progress:   # the first run's dumps, kept apart
                p = os.path.join(work, name)
                if os.path.exists(p):
                    os.replace(p, p + ".run")
            extra2 = dict(extra)
            extra2.update(dict(kv.split("=", 1) for kv in a.compare_env))
            rc2, log2 = run(a.exe, os.path.abspath(a.compare), work, extra2, "compare", a.timeout)
            if rc2 != 0:
                print("FAIL: the compared route ended with exit code %d:\n  %s" % (rc2, "\n  ".join(log2[-12:])))
                ok = False
            if a.progress:
                sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
                import d2_progress_compare
                for name in a.progress:
                    p = os.path.join(work, name)
                    if not (os.path.exists(p + ".run") and os.path.exists(p)):
                        print("FAIL: %s was not written by both routes" % name)
                        ok = False
                        continue
                    with open(p + ".run", "rb") as f:
                        m1 = f.read()
                    with open(p, "rb") as f:
                        m2 = f.read()
                    print("progress %s (run, compare):" % name)
                    bad = d2_progress_compare.compare(m1, m2, quiet=True, out=lambda s: print("    " + s))
                    print("%s: progress %s %s" % ("ok" if not bad else "FAIL", name, "the same" if not bad else "differs"))
                    ok &= not bad
                # --hash-area: these areas of every shared hash label must still match (aica: the
                # same voices keyed on, nothing stuck)
                h1 = {m.group(1): m.group(2) for m in (re.match(r"\[hash\] (\S+) (.*)", ln) for ln in log) if m}
                h2 = {m.group(1): m.group(2) for m in (re.match(r"\[hash\] (\S+) (.*)", ln) for ln in log2) if m}
                for k in sorted(set(h1) & set(h2)) if a.hash_area else []:
                    for area in a.hash_area:
                        v1 = re.search(r"\b%s=(\S+)" % re.escape(area), h1[k])
                        v2 = re.search(r"\b%s=(\S+)" % re.escape(area), h2[k])
                        same = bool(v1 and v2 and v1.group(1) == v2.group(1))
                        print("%s: hash %s %s %s" % ("ok" if same else "FAIL", k, area, "equal" if same else "differs"))
                        ok &= same
            else:
                h1 = {m.group(1): m.group(2) for m in (re.match(r"\[hash\] (\S+) (.*)", ln) for ln in log) if m}
                h2 = {m.group(1): m.group(2) for m in (re.match(r"\[hash\] (\S+) (.*)", ln) for ln in log2) if m}
                common = sorted(set(h1) & set(h2))
                if not common:
                    print("FAIL: no hash label in both routes")
                    ok = False
                for k in common:
                    same = h1[k] == h2[k]
                    print("%s: hash %s %s" % ("ok" if same else "FAIL", k, "equal" if same else "differs:\n    %s\n    %s" % (h1[k], h2[k])))
                    ok &= same
            log = log + log2
        interp = [ln for ln in log if INTERP in ln]
        if interp:
            print("FAIL: untranslated code ran: " + interp[0])
            ok = False
        drift = [ln for ln in log if DRIFT in ln]
        if drift:
            print("FAIL: " + drift[0])
            ok = False
        print("PASS" if ok else "FAIL")
        return 0 if ok else 1
    finally:
        if not a.keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
