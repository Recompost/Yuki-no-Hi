#!/usr/bin/env python3
"""Bug-report replays (runtime/include/replay.h), headless, with either game.

A record run plays an input script (stick, buttons, keys=, mouse=, rstick=)
from a save state (--state, or --state-env NAME; without one it boots and
saves a state at --save-at, which is then the base), makes a bug report
REPORT_AT vblanks after the base, and hashes the guest state (statehash.c) at
base + HASH_AFTER.  The report must hold replay.txt and replay-base.ilbstate
(D2: .ynhstate).
Each replay run sets only ILLBLEED_REPLAY=<report folder> (the report's
settings.txt, state and tape do the rest) and the same ILLBLEED_HASH_AT; its
hash must equal the record's, and its log must say the tape stayed in step.

  python -I tools/replay_check.py --exe build/illbleed.exe [--state-env D2_PLANE_OUTSIDE_STATE]
         [--matrix] [--snapshot-seconds N] [--keep]

Default (ctest): one record, one replay.  --matrix: the determinism matrix:
fast loading on and off (record per setting), replays unpaced, unpaced under
CPU load, paced with sync to display on (a virtual 59.94 Hz display) and off,
a base made by a save during the record run, and a control replay with fast
loading flipped by the environment (expected to differ).  --snapshot-seconds N:
the record run keeps a snapshot in memory every N seconds of play
(ILLBLEED_REPLAY_SNAPSHOT_SECONDS), taken only with the input at rest: the script
has a rest of 400 vblanks from base + 1612 (30 puts the snapshot at base + 1800,
30 s before the report): the report's base must be that snapshot, not the state loaded at the
start, and the replay from it must give the record's hash (the snapshots
leave the game as it was: the replay takes none).

Exit 0 pass, 1 failure, 77 SKIP (no executable or boot file, not Windows,
no report: the game ended early, no disc image for D2).
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKIP = 77
REPORT_AT = 3700
HASH_AFTER = 3600
BELOW_NORMAL = 0x4000

# about 3400 vblanks of play: walking, turning, buttons, a pause, keys, mouse and right stick
SCRIPT = """\
+30 - 240 y=-1
+10 A 6
+20 - 180 x=1 y=-0.5
+10 - 120 keys=W
+30 B 6
+20 - 300 y=-1 rstick=0.8,0
+20 - 200 mouse=15,0 y=-1
+20 - 400 x=-0.7 y=-0.7
+30 X 6
+30 - 600 y=-1 x=0.3 rstick=0,-0.6
+30 START 6
+90 START 6
+30 - 400 y=-1
+20 A 6
+20 - 300 x=0.5 y=-1 mouse=-8,2
+30 Y 40
"""


def state_vblank(path):
    with open(path, "rb") as f:
        h = f.read(72)
    return struct.unpack_from("<QQ", h, 56)   # ss_header: vblank, cycles (savestate.c)


def base_env(d):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k == "ILLBLEED_GDI"}
    env.update({"ILLBLEED_INI": "none", "ILLBLEED_FAST": "1", "ILLBLEED_WINDOW": "0", "ILLBLEED_AUDIO": "null",
                "ILLBLEED_HOST_INPUT": "0", "ILLBLEED_LOG": os.path.join(d, "log.txt"),
                "ILLBLEED_VMU": os.path.join(d, "vmu.bin"), "ILLBLEED_SAVESTATE_DIR": d,
                "ILLBLEED_HASH_OUT": os.path.join(d, "hash.txt")})
    return env


def run(exe, binary, d, env, timeout=1500):
    os.makedirs(d, exist_ok=True)
    p = subprocess.run([exe, binary], cwd=d, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       timeout=timeout, creationflags=BELOW_NORMAL if os.name == "nt" else 0)
    log = os.path.join(d, "log.txt")
    hp = os.path.join(d, "hash.txt")
    return (p.returncode, open(log, encoding="utf-8", errors="replace").read() if os.path.exists(log) else "",
            open(hp, encoding="utf-8", errors="replace").read() if os.path.exists(hp) else "")


def hash_of(text, label):
    m = re.search(r"^\[hash\] v0*" + re.escape(label.lstrip("v")) + r" (v=\d+ .*)$", text, re.M)
    return m.group(1).strip() if m else None


def record(exe, binary, work, tag, state, save_at, extra):
    """returns (report dir, hash line, hash vblank); SystemExit(SKIP) without a report.  The hash and the
    report are at fixed vblanks from the start (the loaded state, or vblank 0 when booting); the base is
    the start state, or the save made save_at vblanks into the script (booting: at vblank save_at)"""
    d = os.path.join(work, tag)
    os.makedirs(d, exist_ok=True)
    env = base_env(d)
    env.update(extra)
    env["ILLBLEED_BUGREPORT_DIR"] = os.path.join(d, "reports")
    env["ILLBLEED_PRESET"] = "enhanced"   # the assists on: the keys, mouse and right stick reach the guest
    script = SCRIPT
    if extra.get("ILLBLEED_REPLAY_SNAPSHOT_SECONDS"):   # a rest of the input (a snapshot is taken only then)
        # ... and only with the camera back behind the player: Enhanced keeps a turned camera since 0.6.1
        # (freecam_mode hold), so the script's mouse turn would hold every snapshot off
        env.setdefault("ILLBLEED_FREECAM_MODE", "return")
        script = script.replace("x=-0.7 y=-0.7\n", "x=-0.7 y=-0.7\n+400 - 1\n", 1)
    if state:
        st = os.path.join(d, "start.ilbstate")
        shutil.copy(state, st)
        env["ILLBLEED_LOADSTATE"] = st
        start_v = state_vblank(st)[0]
        if save_at:   # a save during the run: the newest state on disk, the replay's base
            script = f"+{save_at} - 1\nsavestate {os.path.join(d, 'mid.ilbstate')}\n" + script
    else:
        start_v = save_at
        env["ILLBLEED_SAVESTATE"] = os.path.join(d, "boot.ilbstate") + f"@{save_at}"
        script = f"wait {save_at}\n" + script
    script += f"{REPORT_AT + 120} - 1\nexit 0\n"   # the exit waits for the report (input_script.h)
    sp = os.path.join(d, "script.txt")
    with open(sp, "w") as f:
        f.write(script)
    env["ILLBLEED_INPUT_SCRIPT"] = sp
    hash_v = start_v + HASH_AFTER
    env["ILLBLEED_HASH_AT"] = str(hash_v)
    env["ILLBLEED_BUGREPORT_AT"] = str(start_v + REPORT_AT)
    code, log, hashes = run(exe, binary, d, env)
    reps = os.path.join(d, "reports")
    dirs = sorted(os.path.join(reps, x) for x in os.listdir(reps)) if os.path.isdir(reps) else []
    dirs = [x for x in dirs if os.path.isdir(x)]
    if not dirs:
        print(f"SKIP: no report (exit {code}; no disc image?)")
        raise SystemExit(SKIP)
    return dirs[-1], hash_of(hashes, f"v{hash_v}"), hash_v


def replay(exe, binary, work, tag, rep, hash_v, extra, load=0):
    d = os.path.join(work, tag)
    os.makedirs(d, exist_ok=True)
    env = base_env(d)
    del env["ILLBLEED_INI"]                       # the report's settings.txt
    del env["ILLBLEED_VMU"], env["ILLBLEED_SAVESTATE_DIR"]   # the replay's scratch folder
    env["ILLBLEED_BUGREPORT_DIR"] = os.path.join(d, "reports")
    # a card out at the base (1.0.3) is read anew when it is back: then the recording's card, which nothing
    # wrote to (two blank cards differ in the second they were formatted), not the scratch folder's
    card = os.path.join(os.path.dirname(os.path.dirname(rep)), "vmu.bin")
    if "\n# card_out " in open(os.path.join(rep, "replay.txt"), encoding="utf-8").read() and os.path.exists(card):
        env["ILLBLEED_VMU"] = shutil.copy(card, os.path.join(d, "vmu.bin"))
    env["ILLBLEED_REPLAY"] = rep
    env["ILLBLEED_REPLAY_EXIT"] = "1"
    env["ILLBLEED_HASH_AT"] = str(hash_v)
    env.update(extra)
    burners = []
    if load:
        for _ in range(load):
            burners.append(subprocess.Popen([sys.executable, "-I", "-c", "while True: pass"],
                                            creationflags=BELOW_NORMAL if os.name == "nt" else 0))
    t0 = time.time()
    try:
        code, log, hashes = run(exe, binary, d, env)
    finally:
        for b in burners:
            b.kill()
            b.wait()
    m = re.search(r"\[replay\] reached the report's vblank \d+: .*$", log, re.M)
    return code, hash_of(hashes, f"v{hash_v}"), m.group(0) if m else "no end line", time.time() - t0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--binary", default=os.path.join(REPO, "extracted", "files", "1ST_READ.BIN"))
    ap.add_argument("--state")
    ap.add_argument("--state-env")
    ap.add_argument("--save-at", type=int, default=0, help="a save this many vblanks into the script: the base")
    ap.add_argument("--matrix", action="store_true")
    ap.add_argument("--snapshot-seconds", type=int, default=0)
    ap.add_argument("--snapshot-oom", action="store_true",
                    help="with --snapshot-seconds: every snapshot runs out of memory (ILLBLEED_TEST_SNAPSHOT_OOM): "
                         "the game goes on, the base is the start state and the replay stays in step")
    ap.add_argument("--env", action="append", default=[], help="NAME=VALUE for the record runs")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    state = a.state or (os.environ.get(a.state_env) if a.state_env else None)
    if os.name != "nt" or not os.path.exists(a.exe) or not os.path.exists(a.binary):
        print("SKIP: no executable or boot file (or not Windows)")
        return SKIP
    if state and not os.path.exists(state):
        state = None
    if not state and (a.state_env or not a.save_at):
        print("SKIP: no start state (--state / --state-env; or --save-at alone: from boot)")
        return SKIP
    work = tempfile.mkdtemp(prefix="replay_check_")
    fails = 0

    def check(ok, what):
        nonlocal fails
        print(("ok    " if ok else "FAIL  ") + what)
        fails += not ok

    cases = []   # (record tag, record env, save_at, [(replay tag, env, load, expect_same)])
    snap = {"ILLBLEED_REPLAY_SNAPSHOT_SECONDS": str(a.snapshot_seconds), "ILLBLEED_REPLAY_SNAPSHOT_LOG": "1"} \
        if a.snapshot_seconds else {}   # else the default (60 s)
    if a.snapshot_oom:
        snap["ILLBLEED_TEST_SNAPSHOT_OOM"] = "1"
    snap.update(dict(x.split("=", 1) for x in a.env))
    if not a.matrix:
        cases.append(("rec", snap, a.save_at, [("replay", {}, 0, True)]))
    else:
        lock_on = {"ILLBLEED_FAST": "0", "ILLBLEED_DISPLAY_LOCK_HZ": "59.94"}
        lock_off = {"ILLBLEED_FAST": "0", "ILLBLEED_DISPLAY_LOCK": "0"}
        cases.append(("rec_fl1_paced", dict(lock_on, ILLBLEED_FAST_LOADING="1"), 0,
                      [("fl1_fast", {}, 0, True), ("fl1_fast_load", {}, 3, True),
                       ("fl1_paced_lock_on", lock_on, 0, True), ("fl1_paced_lock_off", lock_off, 0, True),
                       ("fl1_control_fl0", {"ILLBLEED_FAST_LOADING": "0"}, 0, False)]))
        cases.append(("rec_fl0_fast", {"ILLBLEED_FAST_LOADING": "0"}, 0,
                      [("fl0_fast", {}, 0, True), ("fl0_fast_again", {}, 0, True),
                       ("fl0_paced_lock_on_load", lock_on, 3, True), ("fl0_paced_lock_off", lock_off, 0, True),
                       ("fl0_control_fl1", {"ILLBLEED_FAST_LOADING": "1"}, 0, False)]))
        cases.append(("rec_save_base", {}, 600, [("save_base_fast", {}, 0, True), ("save_base_paced", lock_on, 0, True)]))
    for rtag, renv, save_at, replays in cases:
        t0 = time.time()
        rep, rhash, hash_v = record(a.exe, a.binary, work, rtag, state, save_at, renv)
        files = set(os.listdir(rep))
        check("replay.txt" in files and {"replay-base.ilbstate", "replay-base.ynhstate"} & files,
              f"{rtag}: the report has replay.txt and the replay base ({time.time() - t0:.0f} s)")
        base = re.search(r"^base (\d+)", open(os.path.join(rep, "replay.txt")).read(), re.M) if "replay.txt" in files else None
        check(rhash is not None, f"{rtag}: hash at vblank {hash_v}, the base at vblank {base.group(1) if base else '-'} "
                                 f"({rhash[:60] if rhash else 'none'}...)")
        if a.snapshot_seconds and "report.txt" in files:
            rt = open(os.path.join(rep, "report.txt"), encoding="utf-8", errors="replace").read()
            lg = open(os.path.join(work, rtag, "log.txt"), encoding="utf-8", errors="replace").read()
            snaps = re.findall(r"replay snapshot in memory at vblank (\d+): ([\d.]+) MiB, ([\d.]+) ms", lg)
            if a.snapshot_oom:   # savestate.c roll_point: the snapshot skipped, the game going on
                skipped = re.findall(r"replay snapshot at vblank (\d+) skipped: out of memory", lg)
                start_v = state_vblank(state)[0] if state else save_at
                check(skipped and not snaps and base and int(base.group(1)) == start_v,
                      f"{rtag}: out of memory, the snapshot(s) at vblank {', '.join(skipped) or '-'} skipped; "
                      f"the base is the start state (vblank {base.group(1) if base else '-'}, start {start_v})")
            else:
                check("a state the game kept in memory" in rt and base and int(base.group(1)) > (state_vblank(state)[0] if state else save_at),
                  f"{rtag}: the base is a snapshot kept in memory (vblank {base.group(1) if base else '-'}; snapshots: "
                  + ", ".join(f"{v} {mb} MiB {ms} ms" for v, mb, ms in snaps) + ")")
        if "replay.txt" not in files or not rhash:
            continue
        nchg = len([l for l in open(os.path.join(rep, "replay.txt")) if l and not l.startswith(("#", "version", "base",
                                                                                                  "end", "init"))])
        print(f"      {rtag}: {nchg} taped changes")
        for tag, env, load, same in replays:
            code, h, endline, secs = replay(a.exe, a.binary, work, tag, rep, hash_v, env, load)
            if same:
                check(h == rhash and code == 0 and "in step to the end" in endline,
                      f"{tag}: exit {code}, hash {'equal' if h == rhash else 'DIFFERENT: ' + str(h)[:60]}; "
                      f"{endline[endline.find(':') + 2:]} ({secs:.0f} s)")
            else:
                check(h != rhash, f"{tag} (control, expected to differ): hash {'different' if h != rhash else 'EQUAL'}; "
                                  f"{endline[endline.find(':') + 2:]} ({secs:.0f} s)")
    print(f"replay_check: {'FAIL' if fails else 'all passed'}" + (f" ({work})" if fails or a.keep else ""))
    if not fails and not a.keep:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
