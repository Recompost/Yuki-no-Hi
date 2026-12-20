#!/usr/bin/env python3
"""Run every save state of the D2 save corpus for a short segment and check
the run stays sound.

    python -I tools/d2_corpus_check.py --exe build/illbleed.exe [--corpus DIR] [--only NAME[,NAME]]
           [--vblanks N] [--keep DIR]

The corpus is a folder OUTSIDE the repository (D2_CORPUS, or --corpus) of
copies of players' quick saves and bug reports' states (never the players'
own files, never committed): one subfolder per state, with

    state.ilbstate   the state (a copy)
    input.txt        optional: a bug report's input (the last 60 s of the pad)
    README.md / notes.txt   optional, for people

Each state is loaded (`loadstate`), then the segment plays: the report's
input re-timed to start at the load (the state is taken at the END of that
input, so this is not a replay, but the same kind of play from where the
player was) or, without one, a fixed walk and button pattern; at most
--vblanks vblanks (default 1800, 30 s), then the run exits.  The check:

  - the run ends with exit code 0 (the state loaded, the script ran)
  - nothing ran untranslated ("[interp] no translated function")
  - the stack did not drift ("[stack] ... the stack is drifting")
  - the watchdog did not stop the game ("stopped responding"), no
    unresolved indirect call, no "main loop's stack moved" (d2_game.c)

and where the state is (read from a RAM dump right after the load: the disc,
the mode mask, the title phase; d2.md "D2 state words") is printed.  SKIPs
(77) without the corpus, the executable, the boot file or the disc image.
The runs keep their logs and coverage maps in a temporary folder (or
--keep); D2_COVERAGE_DIR keeps the maps as d2_route_check.py does.
"""
import argparse
import os
import re
import shutil
import struct
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import d2_route_check as rc  # noqa: E402  (run, BINARY, disc_found, INTERP, DRIFT)

SKIP = 77
REJECT = [rc.INTERP, rc.DRIFT, "stopped responding", "unresolved indirect call", "main loop's stack moved",
          "unknown syscall target", "load failed", "could not be loaded"]
# without a report's input: stand, walk forward, turn, look (Y), open and close
# the status screen (Start, B), walk again
DEFAULT_SEGMENT = """\
60 - 120
+0 - 90 y=-1
+0 - 60 x=1
+10 Y 30
+30 START 4
+90 B 4
+60 B 4
+60 - 120 y=-1 x=-0.5
"""

STATE_PTR = 0x8C2D1244   # -> the state block: +0 mode mask, +4 the current disc, +8 the area, +0x18 the bg scene
TITLE_PHASE = 0x8C3C7CF8


def ram32(ram, a):
    o = a & 0x00FFFFFF
    return struct.unpack_from("<I", ram, o)[0] if 0 <= o <= len(ram) - 4 else None


def where(dump):
    """a line saying where the state is, from a 16 MiB RAM dump"""
    try:
        ram = open(dump, "rb").read()
    except OSError:
        return "unknown (no RAM dump)"
    p = ram32(ram, STATE_PTR)
    if not p or (p & 0xFF000000) not in (0x8C000000, 0x0C000000, 0xAC000000):
        return "no state block (boot / title)"
    mode, disc, area, bg = ram32(ram, p), ram32(ram, p + 4), ram32(ram, p + 8), ram32(ram, p + 0x18)
    bits = [n for b, n in ((0x20, "scene"), (0x01, "fight"), (0x02, "outdoors"), (0x40, "first person"),
                           (0x400000, "rifle")) if mode is not None and mode & b]
    return "disc %s area %s bg %s, mode 0x%X (%s), title %s" % (
        disc, area, bg, mode or 0, ", ".join(bits) or "-", ram32(ram, TITLE_PHASE))


def segment(input_txt, vblanks):
    """the report's input re-timed from the load (times relative to the loaded vblank), within vblanks"""
    lines = []
    first = None
    for ln in open(input_txt, encoding="utf-8").read().splitlines():
        s = ln.split("#", 1)[0].strip()
        m = re.match(r"(\d+)\s+(.*)", s)
        if not m:
            continue
        t = int(m.group(1))
        first = t if first is None else first
        rel = 30 + t - first
        if rel >= vblanks:
            break
        lines.append("%d %s" % (rel, m.group(2)))
    return lines


def script_end(lines):
    """the vblank (counted from the script's start) where its last press ends,
    by runtime/src/input_script.h's timing: "N" at base + N, "+N" N after the
    previous press's end, frames default 4, "wait n" base = the previous
    press's end + n; other items (logs, dumps, waits on memory) take no time
    here"""
    base = last = end = 0
    for ln in lines:
        tok = ln.split("#", 1)[0].split()
        if not tok:
            continue
        if tok[0] == "wait" and len(tok) > 1 and tok[1].isdigit():
            base = last = last + int(tok[1])
            end = max(end, base)
            continue
        m = re.match(r"^(\+?)(\d+)$", tok[0])
        if not m:
            continue
        frames = int(tok[2]) if len(tok) > 2 and tok[2].isdigit() else 4
        start = (last if m.group(1) else base) + int(m.group(2))
        last = start + frames
        end = max(end, last)
    return end


def build_script(body, vblanks):
    """the corpus run's script: load, RAM dump, the segment (the default one
    when the report's input gave no usable line), then idle up to vblanks
    vblanks after the load, then exit.  An input.txt with no usable line gave
    a run of 2 vblanks that passed; the default segment ran ~740 vblanks, not
    the --vblanks the check claims (code review D-10)"""
    if not body:
        body = DEFAULT_SEGMENT.splitlines()
    # ILLBLEED_LOADSTATE starts from the state with no boot, the script's
    # clock at its vblank (a `loadstate` item would only apply at the
    # boot's first safe point, the items before it running on the boot)
    script = ["1 - 1", "wait 1", "dump-ram ram.bin", "wait 1"]
    script += body
    script += ["wait %d" % max(1, vblanks - script_end(body)), "exit 0"]
    return script


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--corpus", default=os.environ.get("D2_CORPUS", ""))
    ap.add_argument("--only", default="")
    ap.add_argument("--vblanks", type=int, default=1800)
    ap.add_argument("--keep")
    ap.add_argument("--timeout", type=int, default=900)
    a = ap.parse_args()
    if not a.corpus or not os.path.isdir(a.corpus):
        print("SKIP: no save corpus (D2_CORPUS)")
        return SKIP
    if not os.path.exists(a.exe) or not os.path.exists(rc.BINARY) or not rc.disc_found():
        print("SKIP: no executable, boot file or D2 disc image")
        return SKIP
    names = sorted(d for d in os.listdir(a.corpus) if os.path.isfile(os.path.join(a.corpus, d, "state.ilbstate")))
    if a.only:
        want = set(a.only.split(","))
        names = [n for n in names if n in want]
    if not names:
        print("SKIP: no states in %s" % a.corpus)
        return SKIP
    top = a.keep or tempfile.mkdtemp(prefix="d2corpus_")
    fails = []
    try:
        for name in names:
            src = os.path.join(a.corpus, name)
            work = os.path.join(top, name)
            os.makedirs(work, exist_ok=True)
            shutil.copyfile(os.path.join(src, "state.ilbstate"), os.path.join(work, "start.ilbstate"))   # a copy
            inp = os.path.join(src, "input.txt")
            script = build_script(segment(inp, a.vblanks) if os.path.isfile(inp) else [], a.vblanks)
            sp = os.path.join(work, "%s.txt" % name)
            with open(sp, "w", encoding="utf-8") as f:
                f.write("# %s: the corpus segment (tools/d2_corpus_check.py)\n" % name)
                f.write("\n".join(script) + "\n")
            env = {"ILLBLEED_PRESET": "enhanced", "ILLBLEED_LOADSTATE": os.path.join(work, "start.ilbstate")}
            code, log = rc.run(a.exe, sp, work, env, "run", a.timeout)
            if not any("[savestate] loaded" in ln for ln in log):
                code = code or 1
                log.append("load failed: no [savestate] loaded line")
            bad = [ln for ln in log if any(r in ln for r in REJECT)]
            ok = code == 0 and not bad
            ran = [ln for ln in log if ln.startswith("[coverage]") and "ran" in ln]
            print("%s %-24s %s; %s" % ("ok  " if ok else "FAIL", name, where(os.path.join(work, "ram.bin")),
                                       ran[-1].split("]", 1)[1].split(":")[0].strip() if ran else "no coverage map"))
            if code != 0:
                print("     exit code %d:\n       %s" % (code, "\n       ".join(log[-8:])))
            for ln in bad[:3]:
                print("     " + ln)
            try:
                os.remove(os.path.join(work, "ram.bin"))   # 16 MiB each
            except OSError:
                pass
            if not ok:
                fails.append(name)
        print("PASS: %d state(s)" % len(names) if not fails else "FAIL: %s" % ", ".join(fails))
        return 1 if fails else 0
    finally:
        if not a.keep:
            shutil.rmtree(top, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
