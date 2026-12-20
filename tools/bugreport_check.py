#!/usr/bin/env python3
"""Bug reports end to end (runtime/src/bugreport.c), headless, with either
game's executable:

  strip   the picture strip (runtime/include/picstrip.h): a report made by an
          input script's `bugreport` with ILLBLEED_BUGREPORT_STRIP=1 has
          strip.png (a PNG contact sheet of the right size for its frames) and
          strip.txt (one line per frame, vblanks in order and not after the
          report's, src H), both also in the zip; without the switch (headless
          default) report.txt says the strip is off and there is no strip.png.
          Run with the default renderer and with the software renderer.

  python -I tools/bugreport_check.py --exe build/illbleed.exe [--binary extracted/files/1ST_READ.BIN] [--keep]

Exit 0 pass, 1 failure, 77 SKIP (no executable or boot file, not Windows, or
the game ended before the report: no disc image for D2).
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKIP = 77
REPORT_AT = 900


def base_env(d):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k == "ILLBLEED_GDI"}
    env.update({"ILLBLEED_RTC": "1000000000", "ILLBLEED_INI": "none", "ILLBLEED_FAST": "1", "ILLBLEED_WINDOW": "0",
                "ILLBLEED_AUDIO": "null", "ILLBLEED_HOST_INPUT": "0",
                "ILLBLEED_LOG": os.path.join(d, "log.txt"), "ILLBLEED_VMU": os.path.join(d, "vmu.bin"),
                "ILLBLEED_SAVESTATE_DIR": d, "ILLBLEED_BUGREPORT_DIR": os.path.join(d, "reports")})
    return env


def run(exe, binary, d, script, extra, timeout=900):
    os.makedirs(d, exist_ok=True)
    sp = os.path.join(d, "script.txt")
    with open(sp, "w") as f:
        f.write(script)
    env = base_env(d)
    env["ILLBLEED_INPUT_SCRIPT"] = sp
    env.update(extra)
    p = subprocess.run([exe, binary], cwd=d, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       timeout=timeout, creationflags=0x4000 if os.name == "nt" else 0)   # below normal
    path = os.path.join(d, "log.txt")
    log = open(path, encoding="utf-8", errors="replace").read() if os.path.exists(path) else ""
    return p.returncode, log


def report_dirs(d):
    r = os.path.join(d, "reports")
    if not os.path.isdir(r):
        return []
    return sorted(os.path.join(r, x) for x in os.listdir(r) if os.path.isdir(os.path.join(r, x)))


def png_size(path):
    with open(path, "rb") as f:
        head = f.read(24)
    if head[:8] != b"\x89PNG\r\n\x1a\n" or head[12:16] != b"IHDR":
        return None
    return struct.unpack(">II", head[16:24])


def check(ok, what, fails):
    print(("ok    " if ok else "FAIL  ") + what)
    return fails + (not ok)


def strip_case(exe, binary, work, tag, extra, on):
    """one report; returns (fails, skipped)"""
    d = os.path.join(work, tag)
    script = f"wait {REPORT_AT}\nbugreport\nwait 30\nexit 0\n"
    env = dict(extra)
    if on:
        env["ILLBLEED_BUGREPORT_STRIP"] = "1"
    code, log = run(exe, binary, d, script, env)
    reps = report_dirs(d)
    if not reps:
        if "[bugreport]" not in log and code == 0:
            return 0, True
        return check(False, f"{tag}: a report folder (exit {code})", 0), False
    rep = reps[-1]
    fails = 0
    txt = os.path.join(rep, "strip.txt")
    png = os.path.join(rep, "strip.png")
    report = open(os.path.join(rep, "report.txt"), encoding="utf-8", errors="replace").read()
    if not on:
        fails = check(not os.path.exists(png) and not os.path.exists(txt) and "picture strip is off" in report,
                      f"{tag}: strip off: no strip.png / strip.txt, report.txt says so", fails)
        return fails, False
    fails = check(os.path.exists(png) and os.path.exists(txt), f"{tag}: strip.png and strip.txt written", fails)
    if fails:
        return fails, False
    lines = [l for l in open(txt, encoding="utf-8").read().splitlines() if l and not l.startswith("#")]
    head = open(txt, encoding="utf-8").read()
    m = re.search(r"made at guest vblank (\d+)", head)
    rv = int(m.group(1)) if m else -1
    rows = [l.split() for l in lines]
    n = len(rows)
    vbs = [int(r[4]) for r in rows]
    ok = n == 120 and all(a <= b for a, b in zip(vbs, vbs[1:])) and 0 < vbs[-1] <= rv and all(r[9] == "H" for r in rows)
    fails = check(ok, f"{tag}: strip.txt {n} frames (120 wanted), vblanks {vbs[0] if vbs else '-'}..{vbs[-1] if vbs else '-'} "
                      f"in order, report at {rv}, source H", fails)
    ms = [float(r[3]) for r in rows]
    fails = check(all(a <= b for a, b in zip(ms, ms[1:])) and ms[-1] <= 0.0, f"{tag}: times in order, before the report "
                  f"({ms[0]:.0f}..{ms[-1]:.0f} ms)" if ms else f"{tag}: times", fails)
    size = png_size(png)
    cols = min(10, n)
    want = (cols * 322 - 2, ((n + cols - 1) // cols) * 242 - 2)
    fails = check(size == want, f"{tag}: strip.png {size} ({want} wanted), {os.path.getsize(png)} bytes", fails)
    z = rep + ".zip"
    names = zipfile.ZipFile(z).namelist() if os.path.exists(z) else []
    base = os.path.basename(rep)
    fails = check(f"{base}/strip.png" in names and f"{base}/strip.txt" in names, f"{tag}: both in the zip", fails)
    fails = check("strip.png" in report and "strip.txt" in report, f"{tag}: report.txt lists them", fails)
    m = re.search(r"picture strip (\d+) frames (\d+) ms", log)
    print(f"      {tag}: the worker's strip time: {m.group(2) + ' ms' if m else 'not logged'}")
    return fails, False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--binary", default=os.path.join(REPO, "extracted", "files", "1ST_READ.BIN"))
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    if os.name != "nt" or not os.path.exists(a.exe) or not os.path.exists(a.binary):
        print("SKIP: no executable or boot file (or not Windows)")
        return SKIP
    work = tempfile.mkdtemp(prefix="bugreport_check_")
    fails = 0
    for tag, extra, on in (("strip", {}, 1), ("strip_soft", {"ILLBLEED_RENDERER": "soft"}, 1), ("strip_off", {}, 0)):
        f, skipped = strip_case(a.exe, a.binary, work, tag, extra, on)
        if skipped:
            print(f"SKIP: the game ended before the report ({tag}; no disc image?)")
            return SKIP
        fails += f
    print(f"bugreport_check: {'FAIL' if fails else 'all passed'}" + (f" ({work})" if fails or a.keep else ""))
    if not fails and not a.keep:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
