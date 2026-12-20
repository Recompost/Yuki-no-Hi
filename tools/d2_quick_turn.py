#!/usr/bin/env python3
"""Modern movement's quick turn: the stick held back + B (d2_game.c move_input).

  python -I tools/d2_quick_turn.py --exe build/illbleed.exe [--card-env D2_FREE_ROAM_CARD] [--keep DIR]

Runs tools/input_scripts/d2_quick_turn.txt from a COPY of the card twice,
with the pad the game got recorded (ILLBLEED_INPUT_RECORD) and the movement
log on:

  modern  Enhanced (Modern movement): B alone (standing, walking) reaches
          the game and starts no turn round; back + B starts the game's own
          turn round (full back until it starts, then it plays out) and that
          B never reaches the game; straight back without B steers her round
          with no turn round;
  tank    Original (Tank): nothing converted, and every B of the script
          reaches the game (back + B included).

SKIPs (77) without the executable, the disc image or the card.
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
SCRIPT = os.path.join(REPO, "tools", "input_scripts", "d2_quick_turn.txt")
SKIP = 77
SEGMENTS = ["B alone, standing", "B alone, walking up", "back + B: the game's turn round",
            "straight back, no B: she steers round", "back, then B a moment later: turn round",
            "B held, then back: turn round", "the end"]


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


def run(exe, card, work, preset):
    os.makedirs(work, exist_ok=True)
    shutil.copyfile(card, os.path.join(work, "vmu.bin"))   # a copy: the game writes its card
    rec = os.path.join(work, "pad.txt")
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k == "ILLBLEED_GDI"}
    env.update({"ILLBLEED_RTC": "1000000000", "ILLBLEED_INI": "none", "ILLBLEED_FAST": "1", "ILLBLEED_WINDOW": "0",
                "ILLBLEED_AUDIO": "0", "ILLBLEED_HOST_INPUT": "0", "ILLBLEED_INPUT_SCRIPT": SCRIPT,
                "ILLBLEED_VMU": os.path.join(work, "vmu.bin"), "ILLBLEED_PRESET": preset,
                "ILLBLEED_D2_MOVE_LOG": "1", "ILLBLEED_INPUT_RECORD": rec, "ILLBLEED_CHEAT_NO_ENCOUNTERS": "1",
                "ILLBLEED_OUTPUT_SIZE": "640x480"})   # aspect auto: not the host's display (d2_route_check.py)
    flags = 0x4000 if os.name == "nt" else 0   # BELOW_NORMAL_PRIORITY_CLASS
    p = subprocess.run([exe, BINARY], cwd=work, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=1500, creationflags=flags)
    log = p.stdout.decode("utf-8", "replace").splitlines()
    with open(os.path.join(work, "run.log"), "w", encoding="utf-8") as f:
        f.write("\n".join(log) + "\n")
    presses = []   # (start, end, buttons)
    if os.path.exists(rec):
        for ln in open(rec, encoding="utf-8"):
            m = re.match(r"(\d+) (\S+) (\d+)", ln)
            if m:
                s = int(m.group(1))
                presses.append((s, s + int(m.group(3)), set(m.group(2).split("+"))))
    marks = {}
    for ln in log:
        m = re.match(r"\[input\] vblank (\d+): (.*)$", ln)
        if m and m.group(2) in SEGMENTS:
            marks[m.group(2)] = int(m.group(1))
    return p.returncode, log, presses, marks


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--card-env", default="D2_FREE_ROAM_CARD")
    ap.add_argument("--keep")
    a = ap.parse_args()
    card = os.environ.get(a.card_env, "")
    if not os.path.exists(a.exe) or not os.path.exists(BINARY) or not disc_found():
        print("SKIP: no executable, boot file or D2 disc image")
        return SKIP
    if not (card and os.path.isfile(card)):
        print("SKIP: no memory card image (%s)" % a.card_env)
        return SKIP
    top = a.keep or tempfile.mkdtemp(prefix="d2qturn_")
    ok = True

    def check(cond, what, detail=""):
        nonlocal ok
        print("%s: %s%s" % ("ok" if cond else "FAIL", what, (" (" + detail + ")") if detail else ""))
        ok &= bool(cond)

    try:
        for name, preset in (("modern", "enhanced"), ("tank", "original")):
            rc, log, presses, marks = run(a.exe, card, os.path.join(top, name), preset)
            check(rc == 0, f"{name}: the route ran to its end", f"exit {rc}")
            check(all(s in marks for s in SEGMENTS), f"{name}: every segment logged", str(sorted(marks)))
            if rc != 0 or not all(s in marks for s in SEGMENTS):
                continue
            check(not any("[interp] no translated function" in ln for ln in log), f"{name}: nothing untranslated")

            def seg(i):
                return marks[SEGMENTS[i]], marks[SEGMENTS[i + 1]]

            def b_in(i):   # vblanks with B given to the game in segment i
                lo, hi = seg(i)
                return sum(max(0, min(e, hi) - max(s, lo)) for s, e, b in presses if "B" in b)

            def lines_in(i, rx):
                lo, hi = seg(i)
                out = []
                for ln in log:
                    m = re.match(r"\[d2\] vblank (\d+): (.*)$", ln)
                    if m and lo <= int(m.group(1)) < hi and re.search(rx, m.group(2)):
                        out.append(ln)
                return out

            if name == "modern":
                check(b_in(0) >= 8 and b_in(1) >= 8, "modern: B alone (standing, walking) reaches the game",
                      f"{b_in(0)} and {b_in(1)} vblanks")
                check(not lines_in(0, "turn round") and not lines_in(1, "turn round"),
                      "modern: B alone starts no turn round")
                check(bool(lines_in(2, r"back \+ B \(the stick 1[5-8][0-9] degrees off her heading\): turn round")),
                      "modern: back + B starts the turn round", "; ".join(lines_in(2, "turn round"))[:300])
                check(bool(lines_in(2, r"the turn round starts after ([0-9]|[1-5][0-9]) vblanks of back")),
                      "modern: the game's own turn round starts (full back fed)")
                check(bool(lines_in(2, r"turn round (done|the step back after it) after")),
                      "modern: the turn round plays out", "; ".join(lines_in(2, "turn round"))[:300])
                check(b_in(2) == 0, "modern: the back + B's B never reaches the game", f"{b_in(2)} vblanks with B")
                check(not lines_in(3, "turn round"), "modern: straight back without B starts no turn round")
                # from 140 degrees: Normal turning ends the turn round before at ~148 off (Quick, the
                # script's first timing until 0.6.1, at 150 or more)
                check(bool(lines_in(3, r"on the stick's heading after [0-9]+ vblanks \(from 1[4-8][0-9] degrees off")),
                      "modern: straight back without B steers her round onto the stick's heading")
                for i, what in ((4, "B a moment after the push back"), (5, "B held before the push back")):
                    check(bool(lines_in(i, r"back \+ B \(the stick [0-9]+ degrees off her heading\): turn round")),
                          f"modern: {what} starts the turn round", "; ".join(lines_in(i, "modern move"))[:300])
                    check(bool(lines_in(i, r"the turn round starts after")), f"modern: {what}: the game's own turn round starts")
            else:
                check(not any("modern move" in ln for ln in log), "tank: nothing converted")
                check(b_in(0) >= 8 and b_in(1) >= 8 and b_in(2) >= 8, "tank: every B reaches the game (back + B too)",
                      f"{b_in(0)}, {b_in(1)}, {b_in(2)} vblanks")
        print("PASS" if ok else "FAIL")
        return 0 if ok else 1
    finally:
        if not a.keep:
            shutil.rmtree(top, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
