#!/usr/bin/env python3
"""The quick menu's Assists column switches the same option as Settings'
Assists page (gamedesc.h game_assists: one table for both), with the same
effect on the game.

  python -I tools/d2_assist_equiv.py --exe build/illbleed.exe --card-env D2_FREE_ROAM_CARD

The walk of tools/input_scripts/d2_no_random_encounter.txt (where the game
rolls a random encounter without the assist) is run twice from a COPY of the
card, each with its own illbleed.ini (Enhanced) and the assist switched on as
a player does it, once Kimberly is on foot outdoors (vblank 2459):

  quick     Back's quick menu, its Assists column, A on "No random encounters",
            close;
  settings  Settings' Assists page, a click on "No random encounters", close
            (the gameplay notice), close again (its Keep).

Each must save cheat_no_encounters = 1 in its ini (the same line), hold the
encounters off and reach the route's end still on foot outdoors.  The quick
run also checks the main row's label after the switch ("Assists · On") and
that switching it off again reads "Assists" (nothing on) in a third run that
flips it twice.  SKIPs (77) without the executable, the disc image or the
card.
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
SCRIPT = os.path.join(REPO, "tools", "input_scripts", "d2_no_random_encounter.txt")
SKIP = 77
V = 2459   # on foot outdoors (the route's wait; ILLBLEED_FAST, fixed RTC: the same vblank every run)
PATHS = {
    "quick": f"{V + 5}:quick;{V + 10}:qm=Assists;{V + 15}:qmassist=0;{V + 20}:close",
    "settings": f"{V + 5}:open=access;{V + 10}:click=No random encounters;{V + 15}:close;{V + 20}:close",
    "twice": f"{V + 5}:quick;{V + 10}:qmassist=0;{V + 15}:qmassist=0;{V + 20}:close",
}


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


def run(exe, card, work, clicks):
    os.makedirs(work, exist_ok=True)
    shutil.copyfile(card, os.path.join(work, "vmu.bin"))   # a copy: the game writes its card
    ini = os.path.join(work, "illbleed.ini")
    with open(ini, "w", encoding="utf-8") as f:
        f.write("preset = enhanced\n")
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k == "ILLBLEED_GDI"}
    env.update({"ILLBLEED_RTC": "1000000000", "ILLBLEED_INI": ini, "ILLBLEED_FAST": "1", "ILLBLEED_WINDOW": "0",
                "ILLBLEED_AUDIO": "0", "ILLBLEED_HOST_INPUT": "0", "ILLBLEED_INPUT_SCRIPT": SCRIPT,
                "ILLBLEED_VMU": os.path.join(work, "vmu.bin"), "ILLBLEED_OVERLAY_CLICKS": clicks,
                "ILLBLEED_OUTPUT_SIZE": "640x480"})   # aspect auto: not the host's display (d2_route_check.py)
    flags = 0x4000 if os.name == "nt" else 0   # BELOW_NORMAL_PRIORITY_CLASS
    p = subprocess.run([exe, BINARY], cwd=work, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=1500, creationflags=flags)
    log = p.stdout.decode("utf-8", "replace").splitlines()
    with open(os.path.join(work, "run.log"), "w", encoding="utf-8") as f:
        f.write("\n".join(log) + "\n")
    keys = {}
    if os.path.exists(ini):
        for ln in open(ini, encoding="utf-8"):
            m = re.match(r"\s*([a-z0-9_]+)\s*=\s*(.*?)\s*$", ln)
            if m:
                keys[m.group(1)] = m.group(2)
    return p.returncode, log, keys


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
    top = a.keep or tempfile.mkdtemp(prefix="d2assist_")
    ok = True

    def check(cond, what, detail=""):
        nonlocal ok
        print("%s: %s%s" % ("ok" if cond else "FAIL", what, (" (" + detail + ")") if detail else ""))
        ok &= bool(cond)

    try:
        res = {}
        for name, clicks in PATHS.items():
            rc, log, keys = run(a.exe, card, os.path.join(top, name), clicks)
            res[name] = (rc, log, keys)
            check(rc == 0, f"{name}: the route ran to its end", f"exit {rc}")
            check(not any("[interp] no translated function" in ln for ln in log), f"{name}: nothing untranslated")
        for name in ("quick", "settings"):
            rc, log, keys = res[name]
            check(keys.get("cheat_no_encounters") == "1", f"{name}: illbleed.ini has cheat_no_encounters = 1",
                  "got %r" % keys.get("cheat_no_encounters"))
            check(any("random encounters held off" in ln for ln in log), f"{name}: random encounters held off")
            check(any("still on foot outdoors: no random encounter" in ln for ln in log),
                  f"{name}: still on foot outdoors at the walk's end")
        q, s = res["quick"][2], res["settings"][2]
        check(q.get("cheat_no_encounters") == s.get("cheat_no_encounters"), "quick menu and Settings: the same ini value")
        qlog = res["quick"][1]
        sw = [ln for ln in qlog if "quick menu: assist" in ln]
        check(any('"No random encounters" on (cheat_no_encounters = 1), row "Assists · On"' in ln for ln in sw),
              'quick: the switch turns the assist on and the row reads "Assists · On"', sw[0] if sw else "no line")
        check(any("click test: no quick menu row" in ln for ln in qlog) is False, "quick: the Assists row is there")
        tlog, tkeys = res["twice"][1], res["twice"][2]
        tw = [ln for ln in tlog if "quick menu: assist" in ln]
        check(len(tw) == 2 and 'row "Assists"' in tw[-1] and "off (cheat_no_encounters = 0)" in tw[-1],
              'twice: switched back off, the row reads "Assists"', tw[-1] if tw else "no line")
        check(tkeys.get("cheat_no_encounters", "0") == "0", "twice: the ini keeps cheat_no_encounters = 0",
              "got %r" % tkeys.get("cheat_no_encounters"))
        print("PASS" if ok else "FAIL")
        return 0 if ok else 1
    finally:
        if not a.keep:
            shutil.rmtree(top, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
