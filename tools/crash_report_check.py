#!/usr/bin/env python3
"""The crash report (runtime/src/logfile.c, Yuki no Hi 0.4.0): an access violation
forced with ILLBLEED_TEST_CRASH_AT=<vblank> (watchdog.c) must leave in the log
a "[crash] exception 0xC0000005 at illbleed.exe+0x... (writing 0x10)" line,
then "[crash] stack ..." whose frames go through pvr_vblank's caller chain
(several frames, the first the faulting address), and a minidump
<log>.crash.dmp; with ILLBLEED_CRASH_DUMP=0 no minidump.  A stack overflow
(ILLBLEED_TEST_CRASH_KIND=overflow: endless recursion on the emulation
thread) must leave the log before it, the fixed line "[crash] exception
0xC00000FD (stack overflow) at 0x<address>" (written with no formatting on
the overflowed stack: STILLBLEED 1.1.1 review N-3), then "[crash] stack
overflow at illbleed.exe+0x..." and the stack from the report's helper thread.
ILLBLEED_TEST_CRASH_KIND=overflow_fiber does the same on one of the game's
host fibers (fiber.c); both must report a 64 KiB stack guarantee where the
overflow happened (SetThreadStackGuarantee is per fiber).

  python -I tools/crash_report_check.py --exe build/illbleed.exe [--binary extracted/files/1ST_READ.BIN]

Exit 0 pass, 1 failure, 77 SKIP (no executable or boot file, or the game
exited normally before the vblank: no disc image for D2).  A crash exit
without the test's line, or no log at all, is a failure, not a SKIP (code
review B-2).
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKIP = 77
AV = 0xC0000005
OVERFLOW = 0xC00000FD


def run(exe, binary, d, dump, kind=""):
    os.makedirs(d, exist_ok=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k == "ILLBLEED_GDI"}
    env.update({"ILLBLEED_RTC": "1000000000", "ILLBLEED_INI": "none", "ILLBLEED_FAST": "1", "ILLBLEED_WINDOW": "0",
                "ILLBLEED_AUDIO": "null", "ILLBLEED_HOST_INPUT": "0", "ILLBLEED_TEST_CRASH_AT": "200",
                "ILLBLEED_LOG": os.path.join(d, "log.txt"), "ILLBLEED_VMU": os.path.join(d, "vmu.bin"),
                "ILLBLEED_SAVESTATE_DIR": d, "ILLBLEED_BUGREPORT_DIR": os.path.join(d, "reports"),
                "ILLBLEED_CRASH_DUMP": "1" if dump else "0"})
    if kind:
        env["ILLBLEED_TEST_CRASH_KIND"] = kind
    p = subprocess.run([exe, binary], cwd=d, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       timeout=600, creationflags=0x4000 if os.name == "nt" else 0)
    path = os.path.join(d, "log.txt")
    log = open(path, encoding="utf-8", errors="replace").read() if os.path.exists(path) else None
    return p.returncode & 0xFFFFFFFF, log


def reached(code, log):
    """'ok' when the test crash was reached; 'skip' when the game exited
    normally before it (no disc image for D2); else what went wrong"""
    if log is None:
        return "no log file (exit 0x%08X)" % code
    if "test: a crash at vblank" in log:
        return "ok"
    if code >= 0xC0000000:   # an exception's exit code: the crash the test is about, or another
        return "crashed (exit 0x%08X) without the test's line in the log" % code
    return "skip"


def check_av(code, log):
    """the access violation's two [crash] lines: (ok, first line found, stack frames)"""
    m = re.search(r"^\[crash\] exception 0xC0000005 at (\S+) \(writing 0x10\)$", log, re.M)
    s = re.search(r"^\[crash\] stack(( \S+)+)$", log, re.M)
    frames = s.group(1).split() if s else []
    ok = code == AV and m is not None and len(frames) >= 4 and frames[0] == m.group(1)
    return ok, m is not None, frames


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--binary", default=os.path.join(REPO, "extracted", "files", "1ST_READ.BIN"))
    a = ap.parse_args()
    if os.name != "nt" or not os.path.exists(a.exe) or not os.path.exists(a.binary):
        print("SKIP: no executable or boot file (or not Windows)")
        return SKIP
    work = tempfile.mkdtemp(prefix="crash_report_")
    fails = 0
    for dump in (1, 0):
        d = os.path.join(work, "dump" if dump else "nodump")
        code, log = run(a.exe, a.binary, d, dump)
        r = reached(code, log)
        if r == "skip":
            print(f"SKIP: the game exited before vblank 200 (exit 0x{code:08X}; no disc image?)")
            return SKIP
        if r != "ok":
            print(f"FAIL  {'dump' if dump else 'nodump'}: {r}")
            fails += 1
            continue
        ok, line, frames = check_av(code, log)
        print(("ok    " if ok else "FAIL  ") + f"{'dump' if dump else 'nodump'}: exit 0x{code:08X}, [crash] line "
              f"{'present' if line else 'missing'}, stack {len(frames)} frames")
        fails += not ok
        dmp = os.path.join(d, "log.txt.crash.dmp")
        has = os.path.exists(dmp) and os.path.getsize(dmp) > 4096
        with open(dmp, "rb") if has else open(os.devnull, "rb") as f:
            magic = f.read(4)
        ok = (has and magic == b"MDMP" and "[crash] minidump written to" in log) if dump else not os.path.exists(dmp)
        print(("ok    " if ok else "FAIL  ") + (f"minidump {os.path.getsize(dmp) if has else 0} bytes" if dump
                                               else "no minidump with ILLBLEED_CRASH_DUMP=0"))
        fails += not ok
    # a stack overflow: the fixed first line and the log's last lines (the test's line,
    # reached(); the fixed line goes straight to the file, so it can come a few lines
    # before the buffered ones), then where it was and the stack, from the report's
    # helper thread (no minidump: quicker)
    # overflow_fiber: the same on one of the game's host fibers (fiber.c), whose
    # 64 KiB stack guarantee is set per fiber (fiber_main); both cases want that
    # guarantee where the overflow happened (the test's line gives it)
    for kind in ("overflow", "overflow_fiber"):
        d = os.path.join(work, kind)
        code, log = run(a.exe, a.binary, d, 0, kind)
        r = reached(code, log)
        first = where = None
        frames = []
        if r == "ok":
            first = re.search(r"^\[crash\] exception 0xC00000FD \(stack overflow\) at 0x[0-9A-F]{16}$", log, re.M)
            where = re.search(r"^\[crash\] stack overflow at (\S+)$", log, re.M)
            s = re.search(r"^\[crash\] stack(?! overflow)(( \S+)+)$", log, re.M)
            frames = s.group(1).split() if s else []
        ok = (code == OVERFLOW and first is not None and where is not None and where.start() > first.start()
              and len(frames) >= 4 and frames[0] == where.group(1))
        print(("ok    " if ok else "FAIL  ") + f"{kind}: exit 0x{code:08X}, "
              + (r if r != "ok" else f"fixed line {'there' if first else 'MISSING'}, where line "
                 f"{'there' if where else 'MISSING'}, stack {len(frames)} frames"))
        fails += not ok
        if r != "ok":
            continue
        t = re.search(r"test: a crash at vblank \d+ on host fiber (\d+), stack guarantee (\d+)", log)
        fib, guar = (int(t.group(1)), int(t.group(2))) if t else (-1, 0)
        ok = guar >= 65536 and (fib > 0 if kind == "overflow_fiber" else fib >= 0)
        print(("ok    " if ok else "FAIL  ") + f"{kind}: on host fiber {fib}, stack guarantee {guar} (64 KiB wanted)")
        fails += not ok
    print(f"crash_report_check: {'FAIL' if fails else 'all passed'}")
    if not fails:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
