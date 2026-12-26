#!/usr/bin/env python3
"""F9 / Shift+F9 after the watchdog stopped the game (Yuki no Hi 0.4.0;
runtime/src/pvr_display.c stopped_loop, savestate.c sh4rt_ss_recover).

Run S boots headless and saves a state at vblank --at (ILLBLEED_SAVESTATE).
Run L loads it the usual way (ILLBLEED_LOADSTATE) and hashes the guest state
at --hash.  Then each case boots again, the watchdog declares a stop at
vblank --stop (ILLBLEED_WATCHDOG_TEST_AT, the stop's own path: the bug
report, the message, the stopped loop) and the stopped loop presses a key
once the report is written (ILLBLEED_TEST_STOPPED_KEY):

  f9        the quick save (quicksave.ilbstate): the game must continue from
            it, run on to the exit (exit code 0, not the watchdog's 3) and
            hash exactly as run L at --hash: the recovery is a normal load
  shift_f9  only backup 1 (quicksave.1.ilbstate): the same with Shift+F9
  fiber     as f9, the stop on a host fiber other than the main one (a note,
            not a failure, if the game never takes a vblank there)
  missing   no quick save: F9 says why, the game stays stopped and the run
            ends as a stop does (exit code 3)
  off       quick saves off: F9 only says so; exit code 3

  python -I tools/watchdog_recover_check.py --exe build-d2/illbleed.exe [--at 1500] [--stop 300]
         [--hash 1800] [--keep DIR] [--env NAME=VALUE ...]

Exit 0 pass, 1 failure, 77 SKIP (no executable, boot file or disc image).
States hold game RAM: written to a temporary directory (or --keep, outside
the repository's tracked files), never committed.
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
SKIP = 77
WD_EXIT = 3
BASE_ENV = {
    "ILLBLEED_RTC": "1000000000",
    "ILLBLEED_INI": "none",
    "ILLBLEED_FAST": "1",
    "ILLBLEED_WINDOW": "0",
    "ILLBLEED_AUDIO": "null",
    "ILLBLEED_HOST_INPUT": "0",
}
HASH = re.compile(r"^\[hash\] (\S+) v=(\d+) (.*)$")
AREAS = ("cyc", "ram", "regs", "vram", "aram", "aica", "pvr", "mmio")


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


def run(exe, d, tag, extra, timeout):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k == "ILLBLEED_GDI"}
    env.update(BASE_ENV)
    env.update({"ILLBLEED_VMU": os.path.join(d, "vmu.bin"), "ILLBLEED_BUGREPORT_DIR": os.path.join(d, "reports"),
                "ILLBLEED_HASH_OUT": os.path.join(d, f"hash_{tag}.txt")})
    env.update(extra)
    flags = 0x4000 if os.name == "nt" else 0   # BELOW_NORMAL_PRIORITY_CLASS
    p = subprocess.run([exe, BINARY], cwd=d, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=timeout, creationflags=flags)
    log = p.stdout.decode("utf-8", "replace")
    with open(os.path.join(d, f"log_{tag}.txt"), "w", encoding="utf-8") as f:
        f.write(log)
    hashes = {}
    if os.path.exists(env["ILLBLEED_HASH_OUT"]):
        for line in open(env["ILLBLEED_HASH_OUT"]):
            m = HASH.match(line.strip())
            if m:
                hashes[int(m.group(2))] = dict(kv.split("=", 1) for kv in m.group(3).split())
    return p.returncode, log, hashes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--at", type=int, default=1500)
    ap.add_argument("--stop", type=int, default=300)
    ap.add_argument("--hash", type=int, default=1800)
    ap.add_argument("--env", action="append", default=[])
    ap.add_argument("--keep")
    ap.add_argument("--timeout", type=int, default=900)
    a = ap.parse_args()
    if not os.path.exists(a.exe) or not os.path.exists(BINARY) or not disc_found():
        print("SKIP: no executable, boot file or disc image")
        return SKIP
    if not (a.stop < a.at < a.hash):
        print("--stop < --at < --hash, please")
        return 1
    extra = dict(kv.split("=", 1) for kv in a.env)
    work = a.keep or tempfile.mkdtemp(prefix="wdrecover_")
    os.makedirs(work, exist_ok=True)
    fails, notes = [], []

    def check(name, ok, what, detail=""):
        print(("ok    " if ok else "FAIL  ") + f"{name}: {what}" + (f" ({detail})" if detail else ""))
        if not ok:
            fails.append(name)

    state = os.path.join(work, "state.ilbstate")
    code, log, _ = run(a.exe, work, "S", dict(extra, ILLBLEED_SAVESTATE=f"{state}@{a.at}",
                                              ILLBLEED_EXIT_AFTER_VBLANKS=str(a.at + 60)), a.timeout)
    if not os.path.exists(state):
        print(f"FAIL: run S wrote no state (exit {code}; {work}/log_S.txt)")
        return 1
    # every run that loads has the card run S left: since 1.0.3 the game reads the card again after a load, so
    # another card is another memory
    card, card_s = os.path.join(work, "vmu.bin"), os.path.join(work, "vmu_s.bin")
    shutil.copyfile(card, card_s)
    code, log, hl = run(a.exe, work, "L", dict(extra, ILLBLEED_LOADSTATE=state, ILLBLEED_HASH_AT=str(a.hash),
                                               ILLBLEED_EXIT_AFTER_VBLANKS=str(a.hash - a.at + 60)), a.timeout)
    ref = hl.get(a.hash)
    check("load", code == 0 and ref is not None, f"run L loads the state and hashes at {a.hash}", f"exit {code}")
    # after the stop: the report, then the load and a run to --hash (process vblanks: the stop's, then the rest)
    vb_after = a.stop + (a.hash - a.at) + 60
    cases = [
        ("f9", "F9", {"quicksave.ilbstate"}, {"ILLBLEED_QUICK_SAVES": "1"}, str(a.stop)),
        ("shift_f9", "Shift+F9", {"quicksave.1.ilbstate"}, {"ILLBLEED_QUICK_SAVES": "1"}, str(a.stop)),
        ("fiber", "F9", {"quicksave.ilbstate"}, {"ILLBLEED_QUICK_SAVES": "1"}, f"{a.stop},fiber"),
        ("missing", "F9", set(), {"ILLBLEED_QUICK_SAVES": "1"}, str(a.stop)),
        ("off", "F9", {"quicksave.ilbstate"}, {}, str(a.stop)),
    ]
    for name, key, files, env, stop in cases:
        d = os.path.join(work, name)
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d)
        for fn in files:
            shutil.copyfile(state, os.path.join(d, fn))
        shutil.copyfile(card_s, os.path.join(d, "vmu.bin"))
        e = dict(extra, ILLBLEED_SAVESTATE_DIR=d, ILLBLEED_WATCHDOG_TEST_AT=stop, ILLBLEED_TEST_STOPPED_KEY=key,
                 ILLBLEED_HASH_AT=str(a.hash), ILLBLEED_EXIT_AFTER_VBLANKS=str(vb_after), **env)
        code, log, h = run(a.exe, d, name, e, a.timeout)
        stopped = re.search(r"\[watchdog\] the game stopped responding at vblank \d+: a test stop", log)
        if name == "fiber" and not stopped:
            notes.append("fiber: the game took no vblank on another host fiber before the exit; not run")
            print("note  fiber: no vblank on another host fiber; the stop was never declared")
            continue
        check(name, stopped is not None, "the watchdog's test stop", "" if stopped else "no stop in the log")
        check(name, f"[watchdog] test: {key} pressed" in log, f"{key} pressed in the stopped loop")
        report = os.path.isdir(os.path.join(d, "reports")) and any(n.endswith(".zip") for n in os.listdir(os.path.join(d, "reports")))
        check(name, report, "the stop's bug report written first")
        if name in ("missing", "off"):
            why = "cannot load" if name == "missing" else "Quick saves are off"
            check(name, code == WD_EXIT and why in log and "[savestate] loaded:" not in log,
                  f"F9 says why ('{why}'), the game stays stopped, exit code {WD_EXIT}", f"exit {code}")
            continue
        m = re.search(r"\[savestate\] loaded: vblank (\d+)", log)
        check(name, m is not None and "[watchdog] continuing from a loaded state" in log,
              "the state loaded from the stopped loop", m.group(0) if m else "no load line")
        if name == "fiber":
            fm = re.search(r"\[savestate\] the game stopped responding: loading .* \(stopped on host fiber (\d+)\)", log)
            check(name, fm is not None and fm.group(1) != "0" and "[fiber] to the main fiber" in log,
                  "stopped on another host fiber, the load done on the main one", fm.group(0) if fm else "")
        check(name, code == 0, "the game ran on to the exit (not the watchdog's exit code)", f"exit {code}")
        got = h.get(a.hash)
        diff = [k for k in AREAS if not ref or not got or ref.get(k) != got.get(k)]
        check(name, got is not None and ref is not None and not diff,
              f"the guest state at {a.hash} equals a normal load's", "differs: " + ", ".join(diff) if diff else "")
    for n in notes:
        print("note: " + n)
    print(f"watchdog_recover_check: {'FAIL ' + ', '.join(sorted(set(fails))) if fails else 'all passed'} ({work})")
    if not a.keep and not fails:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
