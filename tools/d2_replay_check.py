#!/usr/bin/env python3
"""A D2 bug report's replay with expectations on its log.

Plays a report folder (ILLBLEED_REPLAY, runtime/include/replay.h) headless
and checks what the runtime says on the way: a fix replayed against the
player's own input (the fast-forward after the game's pause, report 204047).

  python -I tools/d2_replay_check.py --exe build/illbleed.exe --replay-env NAME
         [--end VBLANK] [--expect [=]N:REGEX ...] [--reject REGEX ...]
         [--env NAME=VALUE ...] [--in-step] [--keep DIR]
         [--stop VBLANK[:N]] [--press VBLANK:MASK[:N] ...] [--pops VBLANK:SECONDS:MAX ...]

NAME names the report folder (a player's report is never in the
repository: SKIPs (77) without it, or without a disc image: ILLBLEED_GDI or
extracted/disc_image.txt).  The folder is only read: its replay-base.ilbstate,
replay.txt and settings.txt are copied into the run's directory.  --end
VBLANK ends the replay there (the tape's later changes dropped).  Every
--expect must match a log line (N: at least N lines, =N: exactly N), no
--reject may match one, and nothing may run untranslated.  A fix usually
changes what the game does after it, so the replay may go out of step (exit
4) unless --in-step is given; it must reach its end either way.

--stop VBLANK[:N] cuts the tape there and presses Start for N vblanks (6:
a fast-forward stopped at that moment; 30: one started there; the run ends 600 vblanks later unless
--end).  --press VBLANK:MASK[:N] (after the stop; repeatable) then presses
the buttons of MASK (hex, Dreamcast bits: A = 4) for N vblanks (6): the
player's own press after a fast-forward.  --pops records the sound (ILLBLEED_AUDIO_WAV) and allows at most MAX
pops in the SECONDS from VBLANK (pops(): the recording is placed by its end).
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
INTERP = "[interp] no translated function"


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


def expect_spec(e):
    m = re.match(r"(=?)(\d+):(.*)", e)
    return (int(m.group(2)), m.group(1) == "=", m.group(3)) if m else (1, False, e)


def copy_report(src, dst, end, stop=None, hold=6, presses=()):
    """The tape, to END; with STOP, every change from vblank STOP on is dropped
    and Start is pressed there for 6 vblanks (a fast-forward's Start stop at a
    chosen moment).  Returns (base vblank, end vblank)."""
    # system.txt: an older tape's aspect (replay.c; newer tapes carry an aspect line)
    for name in ("replay-base.ynhstate", "replay-base.ilbstate", "settings.txt", "system.txt"):
        if os.path.exists(os.path.join(src, name)):
            shutil.copyfile(os.path.join(src, name), os.path.join(dst, name))
    out = []
    base = last_end = None
    pad = None
    for ln in open(os.path.join(src, "replay.txt"), encoding="utf-8").read().splitlines():
        f = ln.split()
        if f and f[0] == "base":
            base = int(f[1])
        if f and f[0] == "end":
            last_end = int(f[1])
            if end is not None:
                ln = "end %d" % end
        elif len(f) == 4 and not ln.startswith("#") and f[0] not in ("init", "base"):
            if end is not None and int(f[2]) > end:
                continue
            if stop is not None and int(f[2]) >= stop:
                continue
            if f[0] == "pad":
                pad = f[3]
        elif len(f) == 3 and f[0] == "init" and f[1] == "pad":
            pad = pad or f[2]
        out.append(ln)
    if stop is not None:
        # the pad's call number is its vblank's distance from the base, less 1 (one poll a vblank)
        held = int(pad, 16) & ~0x8   # Start (active low) down, the rest as it was
        out.append("pad %d %d %016x" % (stop - base - 1, stop, held))
        out.append("pad %d %d %s" % (stop + hold - base - 1, stop + hold, pad))
    # --press: after the stop, a button (its Dreamcast bit, active low) for N vblanks
    for vb, mask, n in presses:
        out.append("pad %d %d %016x" % (vb - base - 1, vb, int(pad, 16) & ~mask))
        out.append("pad %d %d %s" % (vb + n - base - 1, vb + n, pad))
    with open(os.path.join(dst, "replay.txt"), "w", encoding="utf-8", newline="\n") as fo:
        fo.write("\n".join(out) + "\n")
    return base, (end if end is not None else last_end)


def pops(wav, t0, t1):
    """Pops (clicks) in the left channel between t0 and t1 seconds: a second
    difference over 6000 (s16), hits within 50 samples counted once.  Returns
    (pops, raw hits, length in seconds).  A pop also stands out of the sound
    around it: its second difference is at least 7 times the median one of
    the 400 samples around it.  The stream ring's pops after a stop at x3
    (report 221745) stand 8-520x out, mostly over 90x; loud speech with
    sharp highs crosses 6000 at 5-6x (the stop at 870000 at x2: 2 such hits,
    no step in the waveform)."""
    import array
    import wave
    w = wave.open(wav, "rb")
    sr = w.getframerate()
    a = array.array("h")
    a.frombytes(w.readframes(w.getnframes()))
    left = a[0::2]

    def d2(k):
        return abs(left[k] - 2 * left[k - 1] + left[k - 2])

    n = raw = 0
    prev = -999
    for i in range(max(2, int(t0 * sr)), min(len(left), int(t1 * sr))):
        d = d2(i)
        if d > 6000:
            if i - prev > 50:
                raw += 1
                loc = sorted(d2(k) for k in range(max(2, i - 200), min(len(left), i + 200)) if abs(k - i) > 4)
                if loc and d >= 7 * max(loc[len(loc) // 2], 1):
                    n += 1
            prev = i
    return n, raw, len(left) / sr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--replay-env", required=True)
    ap.add_argument("--end", type=int)
    ap.add_argument("--expect", action="append", default=[])
    ap.add_argument("--reject", action="append", default=[])
    ap.add_argument("--env", action="append", default=[])
    ap.add_argument("--in-step", action="store_true")
    ap.add_argument("--keep")
    ap.add_argument("--timeout", type=int, default=1500)
    ap.add_argument("--stop")
    ap.add_argument("--pops", action="append", default=[])
    ap.add_argument("--press", action="append", default=[])
    a = ap.parse_args()
    hold = 6
    if a.stop is not None:
        s, _, n = a.stop.partition(":")
        a.stop, hold = int(s), int(n or 6)
    presses = []
    for spec in a.press:
        f = spec.split(":")
        presses.append((int(f[0]), int(f[1], 16), int(f[2]) if len(f) > 2 else 6))
    if presses and (a.stop is None or any(vb <= a.stop + hold for vb, _, _ in presses)):
        ap.error("--press needs --stop, and a vblank after the stop's Start")
    if a.stop is not None and a.end is None:
        a.end = a.stop + 600
    rep = os.environ.get(a.replay_env)
    if not rep or not os.path.exists(os.path.join(rep, "replay.txt")):
        print(f"SKIP: no report folder in {a.replay_env}")
        return SKIP
    gdi = disc()
    if not os.path.exists(a.exe) or not os.path.exists(BINARY) or not gdi:
        print("SKIP: no executable, boot file or disc image")
        return SKIP
    work = a.keep or tempfile.mkdtemp(prefix="d2_replay_")
    os.makedirs(work, exist_ok=True)
    rdir = os.path.join(work, "report")
    os.makedirs(rdir, exist_ok=True)
    base, end_vb = copy_report(rep, rdir, a.end, a.stop, hold, presses)
    wav = os.path.join(work, "out.wav")
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_")}
    env.update({"ILLBLEED_GDI": gdi, "ILLBLEED_REPLAY": rdir, "ILLBLEED_REPLAY_EXIT": "1", "ILLBLEED_FAST": "1",
                "ILLBLEED_WINDOW": "0", "ILLBLEED_AUDIO": "null", "ILLBLEED_HOST_INPUT": "0",
                "ILLBLEED_LOG_LIMIT": "0",
                "ILLBLEED_SAVESTATE_DIR": work, "ILLBLEED_VMU": os.path.join(work, "vmu.bin"),
                "ILLBLEED_BUGREPORT_DIR": os.path.join(work, "reports")})
    if a.pops:
        env.update({"ILLBLEED_AUDIO_WAV": wav, "ILLBLEED_AUDIO_WAV_SECONDS": str((end_vb - base) // 60 + 30)})
    for e in a.env:
        k, _, v = e.partition("=")
        env[k] = v
    errp = os.path.join(work, "err.txt")
    with open(errp, "w", encoding="utf-8", errors="replace") as ef:
        p = subprocess.run([a.exe, BINARY], cwd=work, env=env, stdout=subprocess.DEVNULL, stderr=ef,
                           timeout=a.timeout, creationflags=0x4000 if os.name == "nt" else 0)
    log = open(errp, encoding="utf-8", errors="replace").read()
    lines = log.splitlines()
    fails = 0

    def check(ok, what):
        nonlocal fails
        print(("ok    " if ok else "FAIL  ") + what)
        fails += not ok

    end = re.search(r"^\[replay\] reached the report's vblank .*$", log, re.M)
    if a.in_step:
        check(p.returncode == 0 and end is not None and "in step to the end" in end.group(0),
              f"the replay ran to its end in step (exit {p.returncode}; {end.group(0) if end else 'no end line'})")
    else:
        check(p.returncode in (0, 4) and end is not None,
              f"the replay ran to its end (exit {p.returncode}; {end.group(0) if end else 'no end line'})")
    check(not any(INTERP in ln for ln in lines), "nothing ran untranslated")
    for e in a.expect:
        n, exact, rx = expect_spec(e)
        got = sum(1 for ln in lines if re.search(rx, ln))
        check(got == n if exact else got >= n, f"log has {'exactly' if exact else 'at least'} {n} of /{rx}/ ({got})")
    for rx in a.reject:
        hit = next((ln for ln in lines if re.search(rx, ln)), None)
        check(hit is None, f"log has no /{rx}/" + (f" ({hit.strip()})" if hit else ""))
    for spec in a.pops:
        # VBLANK:SECONDS:MAX: at most MAX pops in SECONDS from VBLANK.  The recording
        # starts at the first sound, so it is placed by its end: the replay's end vblank.
        vb, secs, most = spec.split(":")
        vb, secs, most = int(vb), float(secs), int(most)
        if not os.path.exists(wav):
            check(False, f"pops after vblank {vb}: no recording")
            continue
        _, _, length = pops(wav, 0, 0)
        t0 = length - (end_vb - vb) / 60.0
        n, raw, _ = pops(wav, t0, t0 + secs)
        check(t0 >= 0 and t0 + secs <= length and n <= most,
              f"at most {most} pops in the {secs:g} s from vblank {vb} ({n}; {raw} loud highs; "
              f"at {t0:.2f} s of {length:.2f} s)")
    print(f"d2_replay_check: {'FAIL' if fails else 'all passed'} ({work})")
    if not fails and not a.keep:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
