#!/usr/bin/env python3
"""The right-stick camera's path in a D2 bug report's replay: no hard cuts.

Plays a report folder (ILLBLEED_REPLAY, runtime/include/replay.h) headless
with the camera's per-frame log (ILLBLEED_D2_CAM_LOG=3: fcg = the game's eye
and target, fcf = the eye shown) and fails when, in the follow mode, the eye
shown jumps in one frame by more than --jump units beyond the game's own
eye's step (a hard cut of ours: the game's eye shown for a frame or two
instead of ours, as when the collision sweep was blocked; report 094422).
--expect REGEX: a log line that must be there (the block it must ride over).
--max-stall N: fails when the right stick is held over (|x| >= 0.5, the
fci lines) for more than N follow frames in a row while the eye shown turns
less than half a degree a frame round her head (the turn taken back at a
slope's edge, both ways round: reports 200340 / 200853, 22 frames in 0.6.0).

  python -I tools/d2_cam_path_check.py --exe build/illbleed.exe --replay-env D2_HILL_REPLAY
         [--jump 100] [--expect REGEX ...] [--max-stall N] [--keep DIR]

SKIPs (77) without the report folder (a player's report is never in the
repository) or a disc image (ILLBLEED_GDI or extracted/disc_image.txt).
"""
import argparse
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINARY = os.path.join(REPO, "extracted", "files", "1ST_READ.BIN")
SKIP = 77
FOLLOW = "8C0886FC"


def disc():
    g = os.environ.get("ILLBLEED_GDI")
    if g and os.path.exists(g):
        return g
    p = os.path.join(REPO, "extracted", "disc_image.txt")
    if os.path.exists(p):
        line = open(p, encoding="utf-8").readline().strip()
        if line and os.path.exists(line):
            return line
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--replay-env", required=True)
    ap.add_argument("--jump", type=float, default=100.0)
    ap.add_argument("--expect", action="append", default=[])
    ap.add_argument("--max-stall", type=int)
    ap.add_argument("--keep")
    a = ap.parse_args()
    rep = os.environ.get(a.replay_env)
    if not rep or not os.path.exists(os.path.join(rep, "replay.txt")):
        print(f"SKIP: no report folder in {a.replay_env}")
        return SKIP
    gdi = disc()
    if not os.path.exists(a.exe) or not os.path.exists(BINARY) or not gdi:
        print("SKIP: no executable, boot file or disc image")
        return SKIP
    work = a.keep or tempfile.mkdtemp(prefix="d2_cam_path_")
    os.makedirs(work, exist_ok=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_")}
    env.update({"ILLBLEED_GDI": gdi, "ILLBLEED_REPLAY": rep, "ILLBLEED_REPLAY_EXIT": "1", "ILLBLEED_FAST": "1",
                "ILLBLEED_WINDOW": "0", "ILLBLEED_AUDIO": "null", "ILLBLEED_HOST_INPUT": "0",
                "ILLBLEED_D2_CAM_LOG": "3", "ILLBLEED_LOG_LIMIT": "0",   # every per-frame line in the log
                "ILLBLEED_SAVESTATE_DIR": work, "ILLBLEED_VMU": os.path.join(work, "vmu.bin"),
                "ILLBLEED_BUGREPORT_DIR": os.path.join(work, "reports")})
    errp = os.path.join(work, "err.txt")
    with open(errp, "w", encoding="utf-8", errors="replace") as ef:
        p = subprocess.run([a.exe, BINARY], cwd=work, env=env, stdout=subprocess.DEVNULL, stderr=ef, timeout=1500,
                           creationflags=0x4000 if os.name == "nt" else 0)
    log = open(errp, encoding="utf-8", errors="replace").read()
    fails = 0

    def check(ok, what):
        nonlocal fails
        print(("ok    " if ok else "FAIL  ") + what)
        fails += not ok

    end = re.search(r"^\[replay\] reached the report's vblank .*$", log, re.M)
    check(p.returncode == 0 and end is not None and "in step to the end" in end.group(0),
          f"the replay ran to the report in step (exit {p.returncode}; {end.group(0) if end else 'no end line'})")
    game, shown = {}, {}
    for m in re.finditer(r"\] fcg (\d+) e (\S+) (\S+) (\S+) t \S+ \S+ \S+ m (\w+)", log):
        game[int(m.group(1))] = ([float(m.group(i)) for i in (2, 3, 4)], m.group(5))
    for m in re.finditer(r"\] fcf (\d+) e \S+ \S+ \S+ p (\S+) (\S+) (\S+)", log):
        shown[int(m.group(1))] = [float(m.group(i)) for i in (2, 3, 4)]
    vs = sorted(game)
    worst, cuts, frames = 0.0, [], 0
    for v0, v1 in zip(vs, vs[1:]):
        if v1 - v0 > 4 or game[v0][1] != FOLLOW or game[v1][1] != FOLLOW:
            continue
        if v0 not in shown and v1 not in shown:
            continue   # the game's own camera both frames
        frames += 1
        e0, e1 = game[v0][0], game[v1][0]
        s0, s1 = shown.get(v0, e0), shown.get(v1, e1)
        extra = math.dist(s0, s1) - math.dist(e0, e1)
        worst = max(worst, extra)
        if extra > a.jump:
            cuts.append(f"v{v1} {extra:.0f}")
    check(frames > 100, f"{frames} follow frames with the right-stick camera's eye")
    check(not cuts, f"no hard cut: the shown eye's step at most {worst:.1f} units past the game's (limit {a.jump:.0f})"
                    + (f"; cuts at {', '.join(cuts[:8])}" if cuts else ""))
    if a.max_stall is not None:
        stick = {int(m.group(1)): float(m.group(2)) for m in re.finditer(r"\] fci (\d+) stick (\S+)", log)}
        eye = {}
        for m in re.finditer(r"\] fcf (\d+) e \S+ \S+ \S+ p (\S+) \S+ (\S+) t (\S+) \S+ (\S+)", log):
            eye[int(m.group(1))] = math.degrees(math.atan2(float(m.group(2)) - float(m.group(4)),
                                                           float(m.group(3)) - float(m.group(5))))
        run = stall = 0
        stall_end, prev = 0, None
        for v in sorted(eye):
            sx = stick.get(v, stick.get(v - 1, 0.0))
            if prev is not None and v - prev <= 4 and game.get(v, (None, ""))[1] == FOLLOW and abs(sx) >= 0.5 \
                    and abs((eye[v] - eye[prev] + 540) % 360 - 180) < 0.5:
                run += 1
                if run > stall:
                    stall, stall_end = run, v
            else:
                run = 0
            prev = v
        check(stall <= a.max_stall and len(stick) > 0,
              f"the stick held over never left the view standing more than {a.max_stall} frames "
              f"(longest {stall}{f', to vblank {stall_end}' if stall else ''}; {len(stick)} stick polls logged)")
    for x in a.expect:
        check(re.search(x, log, re.M) is not None, f"log has /{x}/")
    print(f"d2_cam_path_check: {'FAIL' if fails else 'all passed'} ({work})")
    if not fails and not a.keep:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
