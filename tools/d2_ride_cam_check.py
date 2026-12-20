#!/usr/bin/env python3
"""The right-stick camera on D2's snowmobile (runtime/src/d2_game.c fc_view /
fc_riding): four headless rides from one save state riding the snowmobile.

  off    the right-stick camera off, the ride of tools/input_scripts/d2_ride_cam.txt
  still  the camera on, the same ride, the right stick at rest
  tiny   the same, with a fixed yaw offset of 1e-4 rad (ILLBLEED_D2_RIDE_CAM_YAW):
         our eye in the camera every frame, the view all but the game's
  stick  the ride of d2_ride_cam_stick.txt: the same presses with the right
         stick swinging the camera round, then let go (freecam_mode return)

Checks:
  - off and still end with the same guest-state hashes (nothing written with
    the stick at rest);
  - tiny's ride is still's, frame by frame: the snowmobile's position and
    heading, the mode mask, the game's own eye and camera mode at the start
    of every game frame ([d2] fcr, after the game's eye is put back), and
    the progress fields of the RAM at the end: the ride never reads our eye.
    (A real swing changes what is on screen, and the game's own on-screen
    effects then draw its shared random numbers otherwise, so the stick
    ride itself is not compared: findings d2.md);
  - stick: the camera turned (a yaw past 1 radian), the eye shown never under
    the ground (a sphere dropped onto it) and at most --unclear frames past
    the first contact from her head, no hard cut (the eye shown steps at most
    --jump units past the game's eye's step), and after the stick is let go
    the camera is back to the game's (no eye of ours in the last frames).

  python -I tools/d2_ride_cam_check.py --exe build/illbleed.exe --state-env D2_SNOWMOBILE_STATE
         [--jump 100] [--unclear 2] [--keep DIR]

SKIPs (77) without the save state (a player's state is never in the
repository) or a disc image (ILLBLEED_GDI or extracted/disc_image.txt).
"""
import argparse
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINARY = os.path.join(REPO, "extracted", "files", "1ST_READ.BIN")
SCRIPTS = os.path.join(REPO, "tools", "input_scripts")
SKIP = 77
RIDE = "8C08B174"   # the snowmobile's camera mode


def disc():
    g = os.environ.get("ILLBLEED_GDI")
    if g and os.path.exists(g):
        return g
    p = os.path.join(REPO, "extracted", "disc_image.txt")
    if os.path.exists(p):
        line = open(p, encoding="utf-8-sig").readline().strip()
        if line and not os.path.isabs(line):
            line = os.path.join(REPO, "extracted", line)
        if line and os.path.exists(line):
            return line
    return None


def run(exe, gdi, state, work, tag, script, extra):
    d = os.path.join(work, tag)
    os.makedirs(d, exist_ok=True)
    shutil.copyfile(state, os.path.join(d, "start.ilbstate"))   # a copy: never the player's file
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_")}
    env.update({"ILLBLEED_GDI": gdi, "ILLBLEED_RTC": "1000000000", "ILLBLEED_INI": "none", "ILLBLEED_FAST": "1",
                "ILLBLEED_WINDOW": "0", "ILLBLEED_AUDIO": "null", "ILLBLEED_HOST_INPUT": "0",
                "ILLBLEED_OUTPUT_SIZE": "640x480", "ILLBLEED_PRESET": "enhanced", "ILLBLEED_FREECAM_MODE": "return",
                "ILLBLEED_D2_CAM_LOG": "3", "ILLBLEED_LOG_LIMIT": "0",   # every per-frame line in the log
                "ILLBLEED_INPUT_SCRIPT": os.path.join(SCRIPTS, script), "ILLBLEED_VMU": os.path.join(d, "vmu.bin"),
                "ILLBLEED_SAVESTATE_DIR": d, "ILLBLEED_BUGREPORT_DIR": os.path.join(d, "reports")})
    env.update(extra)
    errp = os.path.join(d, "log.txt")
    with open(errp, "w", encoding="utf-8", errors="replace") as ef:
        p = subprocess.run([exe, BINARY], cwd=d, env=env, stdout=subprocess.DEVNULL, stderr=ef, timeout=1500,
                           creationflags=0x4000 if os.name == "nt" else 0)   # BELOW_NORMAL_PRIORITY_CLASS
    log = open(errp, encoding="utf-8", errors="replace").read()
    ram = os.path.join(d, "ride_end.bin")
    return p.returncode, log, open(ram, "rb").read() if os.path.exists(ram) else None


def trace(log):
    """the start of every game frame while riding: vblank -> (mask, position, heading, game eye, mode)"""
    return {int(m.group(1)): m.group(2) for m in re.finditer(r"\] fcr (\d+) (mask .*)$", log, re.M)}


def progress(m):
    """D2's progress fields (tools: d2_progress_compare.py's set)"""
    rd = lambda a, f="<I": struct.unpack_from(f, m, (a - 0x8C000000) & 0x00FFFFFF)[0]
    s = rd(0x8C2D1244)
    f = {"mode mask": rd(s), "disc": rd(s + 4), "chapter": rd(s + 0x68), "story C4": rd(s + 0xC4),
         "story C8": rd(s + 0xC8), "story D8": rd(s + 0xD8), "next event": rd(0x8C4BF5B4),
         "demo index": rd(0x8C4BF5C4), "life": rd(0x8C2D12B0, "<f"),
         "position": tuple(rd(0x8C2D12C4 + 4 * i, "<f") for i in range(3))}
    for i in range(0x22):
        f["item %02X" % i] = rd(0x8C3C81D0 + 4 * i, "<i")
    return f


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--state-env", required=True)
    ap.add_argument("--jump", type=float, default=100.0)
    ap.add_argument("--unclear", type=int, default=2)
    ap.add_argument("--keep")
    a = ap.parse_args()
    state = os.environ.get(a.state_env, "")
    if not state or not os.path.isfile(state):
        print(f"SKIP: no save state ({a.state_env})")
        return SKIP
    gdi = disc()
    if not os.path.exists(a.exe) or not os.path.exists(BINARY) or not gdi:
        print("SKIP: no executable, boot file or disc image")
        return SKIP
    work = a.keep or tempfile.mkdtemp(prefix="d2_ride_cam_")
    os.makedirs(work, exist_ok=True)
    fails = 0

    def check(ok, what):
        nonlocal fails
        print(("ok    " if ok else "FAIL  ") + what)
        fails += not ok

    runs = {}
    for tag, script, extra in (("off", "d2_ride_cam.txt", {"ILLBLEED_FREECAM": "0"}),
                               ("still", "d2_ride_cam.txt", {"ILLBLEED_FREECAM": "1"}),
                               ("tiny", "d2_ride_cam.txt", {"ILLBLEED_FREECAM": "1", "ILLBLEED_D2_RIDE_CAM_YAW": "0.0001"}),
                               ("stick", "d2_ride_cam_stick.txt", {"ILLBLEED_FREECAM": "1"})):
        rc, log, ram = run(a.exe, gdi, state, work, tag, script, extra)
        runs[tag] = (log, ram)
        check(rc == 0 and ram is not None, f"{tag}: the ride ran to its end (exit {rc})")
        check("[interp] no translated function" not in log, f"{tag}: no untranslated code")
    if fails:
        print(f"d2_ride_cam_check: FAIL ({work})")
        return 1

    # 1. the stick at rest: byte for byte the game without the right-stick camera
    h = {t: dict(re.findall(r"^\[hash\] (\S+) (.*)$", runs[t][0], re.M)) for t in ("off", "still")}
    check(h["off"] and h["off"] == h["still"],
          f"still: the guest-state hashes equal the camera-off ride's ({len(h['off'])} label(s))")
    tro, trs = trace(runs["off"][0]), trace(runs["still"][0])
    check(tro == trs and len(trs) > 200, f"still: {len(trs)} ridden frames, all as with the camera off")

    # 2. our eye in, the view all but the game's: the ride is the same, frame by frame
    trt = trace(runs["tiny"][0])
    ours = len(re.findall(r"\] fcf \d+ ", runs["tiny"][0]))
    check(ours > 200, f"tiny: our eye in the camera in {ours} frames")
    diff = [v for v in sorted(set(trs) | set(trt)) if trs.get(v) != trt.get(v)]
    check(not diff and len(trt) > 200, f"tiny: {len(trt)} ridden frames, the ride as the still one's in every one"
                                       + (f"; first difference at vblank {diff[0]}:\n        {trs.get(diff[0])}\n"
                                          f"        {trt.get(diff[0])}" if diff else ""))
    ps, pt = progress(runs["still"][1]), progress(runs["tiny"][1])
    bad = [k for k in ps if ps[k] != pt[k]]
    check(not bad, "tiny: the progress fields at the end as the still ride's" + (f" (differ: {', '.join(bad)})" if bad else ""))
    # 3. the stick: it turns, keeps out of the world, never cuts, and returns
    log = runs["stick"][0]
    check(len(trace(log)) > 200, f"stick: {len(trace(log))} ridden frames (the riding bit 0x08 set)")
    yaws = [abs(float(y)) for y in re.findall(r"\] free camera v=\d+ yaw (-?[0-9.]+)", log)]
    check(yaws and max(yaws) > 1.0, f"stick: the camera swung round (largest yaw {max(yaws or [0]):.2f} rad)")
    under = re.findall(r"^.*is under the ground.*$", log, re.M)
    check(not under, "stick: the eye never under the ground" + (f": {under[0]}" if under else ""))
    unclear = re.findall(r"^.*is not clear of the world.*$", log, re.M)
    check(len(unclear) <= a.unclear, f"stick: {len(unclear)} frame(s) past the first contact from her head "
                                      f"(at most {a.unclear})" + (f": {unclear[0]}" if unclear else ""))
    game, shown = {}, {}
    for m in re.finditer(r"\] fcg (\d+) e (\S+) (\S+) (\S+) t \S+ \S+ \S+ m (\w+)", log):
        game[int(m.group(1))] = ([float(m.group(i)) for i in (2, 3, 4)], m.group(5))
    for m in re.finditer(r"\] fcf (\d+) e \S+ \S+ \S+ p (\S+) (\S+) (\S+)", log):
        shown[int(m.group(1))] = [float(m.group(i)) for i in (2, 3, 4)]
    vs = sorted(game)
    worst, cuts, frames = 0.0, [], 0
    for v0, v1 in zip(vs, vs[1:]):
        if v1 - v0 > 4 or game[v0][1] != RIDE or game[v1][1] != RIDE or (v0 not in shown and v1 not in shown):
            continue
        frames += 1
        e0, e1 = game[v0][0], game[v1][0]
        extra = math.dist(shown.get(v0, e0), shown.get(v1, e1)) - math.dist(e0, e1)
        worst = max(worst, extra)
        if extra > a.jump:
            cuts.append(f"v{v1} {extra:.0f}")
    check(frames > 100, f"stick: {frames} ridden frames with the right-stick camera's eye")
    check(not cuts, f"stick: no hard cut: the shown eye's step at most {worst:.1f} units past the game's "
                    f"(limit {a.jump:.0f})" + (f"; cuts at {', '.join(cuts[:8])}" if cuts else ""))
    let_go = re.search(r"^\[input\] vblank (\d+): stick let go", log, re.M)
    last = max(vs) if vs else 0
    back = let_go and not [v for v in shown if v > last - 40]
    check(bool(back), "stick: back to the game's camera after the stick is let go "
                      f"(our eye last at vblank {max(shown) if shown else 0}, the ride ends at {last})")
    print(f"d2_ride_cam_check: {'FAIL' if fails else 'all passed'} ({work})")
    if not fails and not a.keep:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
