#!/usr/bin/env python3
"""The quick menu's Quick save and Quick load are F5 and F9 (overlay_quickmenu.cpp).

Proof by determinism, headless, as savestate_roundtrip.py does it:

  F    the boot route, then F5 (`savestate quick`) at vblank --at; hashes at --hash
  Q    the same route, then the quick menu at --at (Back alone, as the click
       test's `quick`), its Quick save, then the menu closed: the hashes must
       be F's (the menu changes nothing in the game), and the quick save has
       its picture and label beside it (quicksave.ilbstate.thumb)
  LF   started from F's quick save (ILLBLEED_LOADSTATE): F's hashes
  LQ   started from Q's quick save: F's hashes (the menu's save continues
       exactly as an F5 save)
  MQ   the quick menu's Quick load (A twice: the short confirm) at --load-at
       with Q's quick save in its folder: F's hashes, the menu closed and the
       game's pad live again
  M9   F9 (`loadstate quick`) at --load-at with the same file: F's hashes
  QX   as Q, with the pad's X (the click test's qmx) for the Quick save row: the
       hashes are F's and the save is at F5's safe point (headless runs give
       ImGui no pad: the X / Y keys themselves need the window, feed_pad)
  MY   as MQ, with Y (qmy: the Quick load column) and then its first save
       (qmload=0): F's hashes

  python -I tools/quickmenu_equiv.py [--exe build/illbleed.exe] [--keep DIR]
  python -I tools/quickmenu_equiv.py --game d2 --state-env D2_PLANE_STATE [--exe ...]

--game d2: D2 has no boot route to a safe point here, so every run starts
from a COPY of the save state the environment variable names (a player's
state, never in the repository; SKIPs without one), with its memory card:
the save at the state's vblank + 120, the hashes at + 240 and + 300, the
loads of MQ and M9 at + 60.

Exit codes: 0 pass, 1 mismatch or failure, 77 skipped (no extracted
1ST_READ.BIN or no executable).  Everything a run writes stays in the work
directory (a temporary one unless --keep); states hold game RAM and are
never committed.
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
ROUTE = os.path.join(REPO, "tools", "input_scripts", "boot_to_gameplay.txt")
BASE_ENV = {
    "ILLBLEED_RTC": "1000000000",
    "ILLBLEED_INI": "none",
    "ILLBLEED_FAST": "1",
    "ILLBLEED_WINDOW": "0",
    "ILLBLEED_AUDIO": "0",
    "ILLBLEED_HOST_INPUT": "0",
    "ILLBLEED_QUICK_SAVES": "1",   # quick saves on (Enhanced has them; ILLBLEED_INI=none is Original)
    "ILLBLEED_MENU_SOUNDS": "1",   # the menu sounds on (host-side only: the hashes do not depend on them)
    "ILLBLEED_UI_SOUND_LOG": "1",  # ui_sound.c logs each request that passed its menus-only gate
}
SKIP = 77
SOUND = "[overlay] quick menu sound: "   # logged in headless runs only (overlay_quickmenu.cpp qm_snd)
# a sound that reached ui_sound() and passed its gate (a menu open and focused: menu_up(), which
# includes the quick menu); F5 / F9 / the chords / a closed menu must never get one
UIS = "[ui_sound] request "
HASH = re.compile(r"^\[hash\] (\S+) v=(\d+) (.*)$")


def disc_found():   # D2: the disc image, as golden.py finds it
    gdi = os.environ.get("ILLBLEED_GDI", "")
    if gdi:
        return os.path.exists(gdi)
    txt = os.path.join(REPO, "extracted", "disc_image.txt")
    if not os.path.exists(txt):
        return False
    with open(txt, encoding="utf-8-sig") as f:
        p = f.readline().strip()
    return bool(p) and os.path.exists(p if os.path.isabs(p) else os.path.join(REPO, "extracted", p))


def default_exe():
    for d in ("build", "build-ss"):
        p = os.path.join(REPO, d, "illbleed.exe")
        if os.path.exists(p):
            return p
    return os.path.join(REPO, "build", "illbleed.exe")


def child_env(environ):
    """the caller's environment without its ILLBLEED_ settings, but with
    ILLBLEED_GDI: the disc image disc_found() decided on (dropped, every run
    started with no disc and the hashes could agree on nothing: code review
    D-7)"""
    return {k: v for k, v in environ.items() if not k.startswith("ILLBLEED_") or k == "ILLBLEED_GDI"}


def run(exe, work, tag, env_extra, timeout, below_normal=True):
    d = os.path.join(work, tag)
    os.makedirs(d, exist_ok=True)
    env = child_env(os.environ)
    env.update(BASE_ENV)
    env.update({
        "ILLBLEED_LOG": os.path.join(d, "session.txt"),
        "ILLBLEED_SAVESTATE_DIR": d,
        "ILLBLEED_VMU": os.path.join(d, "vmu.bin"),
        "ILLBLEED_BUGREPORT_DIR": os.path.join(d, "bugreports"),
        "ILLBLEED_PIPELINE_CACHE": os.path.join(work, "pipelines.bin"),
        "ILLBLEED_HASH_OUT": os.path.join(d, "hash.txt"),
    })
    env.update(env_extra)
    flags = 0x4000 if below_normal and os.name == "nt" else 0   # BELOW_NORMAL_PRIORITY_CLASS
    p = subprocess.run([exe, BINARY], cwd=d, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=timeout, creationflags=flags)
    log = p.stdout.decode("utf-8", "replace").splitlines()
    with open(os.path.join(d, "log.txt"), "w") as f:
        f.write("\n".join(log) + "\n")
    hashes = {}
    if os.path.exists(env["ILLBLEED_HASH_OUT"]):
        for line in open(env["ILLBLEED_HASH_OUT"]):
            m = HASH.match(line.strip())
            if m:
                hashes[m.group(1)] = m.group(3)
    if p.returncode != 0:
        print(f"[{tag}] exit code {p.returncode}; last output:\n  " + "\n  ".join(log[-12:]))
    return hashes, log, d


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", default=default_exe())
    ap.add_argument("--at", type=int, default=1000, help="vblank of the save (after the route: the pad is idle)")
    ap.add_argument("--load-at", type=int, default=300, help="vblank of the loads in MQ and M9")
    ap.add_argument("--hash", default="1100,1200")
    ap.add_argument("--keep")
    ap.add_argument("--timeout", type=int, default=900)
    ap.add_argument("--game", choices=("illbleed", "d2"), default="illbleed")
    ap.add_argument("--state-env", help="--game d2: the save state every run starts from (a copy)")
    a = ap.parse_args()
    if not os.path.exists(BINARY):
        print(f"SKIP: {BINARY} not found (extract the disc first)")
        return SKIP
    if not os.path.exists(a.exe):
        print(f"SKIP: {a.exe} not found")
        return SKIP
    start, v0 = None, 0
    ext = ".ynhstate" if a.game == "d2" else ".ilbstate"   # gamedesc.h state_ext
    if a.game == "d2":
        if not disc_found():
            print("SKIP: no D2 disc image (ILLBLEED_GDI or extracted/disc_image.txt)")
            return SKIP
        src = os.environ.get(a.state_env or "", "")
        if not (src and os.path.isfile(src)):
            print(f"SKIP: no save state ({a.state_env})")
            return SKIP
        v0 = int.from_bytes(open(src, "rb").read(72)[56:64], "little")   # the state header's vblank
        a.at, a.load_at, a.hash = v0 + 120, v0 + 60, f"{v0 + 240},{v0 + 300}"
    ms = [int(x) for x in a.hash.split(",")]
    labels = [f"v{m:06d}" for m in ms]
    exit_after = f"{max(ms) / 59.94 + 1.5:.2f}"   # guest seconds: the same for runs that start from a state
    work = a.keep or tempfile.mkdtemp(prefix="qmeq_")
    os.makedirs(work, exist_ok=True)
    fails = []
    if a.game == "d2":
        start = os.path.join(work, "start.ilbstate")
        shutil.copyfile(src, start)   # a copy: never the player's file

    def check(ok, what, detail=""):
        print(f"  {'ok  ' if ok else 'FAIL'} {what}{(': ' + detail) if detail and not ok else ''}")
        if not ok:
            fails.append(what)

    try:
        def script(name, text):
            p = os.path.join(work, name)
            with open(p, "w") as f:
                f.write(text)
            return p
        idle_to = max(ms) + 30
        common = {"ILLBLEED_HASH_AT": a.hash, "ILLBLEED_EXIT_AFTER": exit_after}
        # from the state (D2) every run starts there; LF / LQ / CS / CL set their own
        st = {"ILLBLEED_LOADSTATE": start, "ILLBLEED_LOADSTATE_VMU": "1"} if start else {}
        if start:   # a script's clock restarts at the state's vblank: its times count from v0
            s_f = script("route_f5.txt", f"{a.at - v0} - 1\nsavestate quick\n{idle_to - v0} - 1\n")
            s_q = script("route.txt", f"{idle_to - v0} - 1\n")
        else:
            # a time after a wait is counted from where the wait ended (the route ends with
            # the player in control, vblank 950 on this route): F5 50 vblanks later, at --at
            s_f = script("route_f5.txt", f"include {ROUTE}\n+{a.at - 950} - 1\nsavestate quick\n{idle_to} - 1\n")
            s_q = script("route.txt", f"include {ROUTE}\n{idle_to} - 1\n")
        t0 = v0 if start else 0
        s_idle = script("idle.txt", f"{idle_to - t0} - 1\n")
        s_f9 = script("f9.txt", f"{a.load_at - t0} - 1\nloadstate quick\n{idle_to - t0} - 1\n")

        hf, log_f, d_f = run(a.exe, work, "F", dict(common, ILLBLEED_INPUT_SCRIPT=s_f, **st), a.timeout)
        print(f"F (F5 at v{a.at}): {len(hf)} hash(es)")
        check(all(l in hf for l in labels), "F: hashes at every checkpoint", str(sorted(hf)))
        text_f = "\n".join(log_f)
        check("[overlay] save indicator: icon (saved)" in text_f and SOUND not in text_f and UIS not in text_f,
              "F: F5 shows the save indicator and makes no menu sound")
        # close-saved: the menu closes at +20 or, if the save is not done by then (the writer
        # thread is late on a loaded host: 0.5.4's -j4 flake), as soon as it is, so the
        # saved sound and the menu's own indicator always come with the menu open.  The
        # writer is held 1 s here (ILLBLEED_TEST_SAVE_DELAY_MS): far past +20 unpaced
        # vblanks, so every run takes the late-save path the flake needed
        hq, log_q, d_q = run(a.exe, work, "Q", dict(common, ILLBLEED_INPUT_SCRIPT=s_q, ILLBLEED_TEST_SAVE_DELAY_MS="1000",
                                                     ILLBLEED_OVERLAY_CLICKS=(
            f"{a.at}:quick;{a.at}:qm=Quick save;{a.at + 20}:close-saved"), **st), a.timeout)
        print(f"Q (quick menu's Quick save at v{a.at})")
        text_q = "\n".join(log_q)
        check("[overlay] quick menu open" in text_q and "[overlay] quick menu: quick save asked for" in text_q,
              "Q: the menu opened and asked for the quick save")
        check(re.search(r"\[savestate\] message: Quick saved \d\d:\d\d:\d\d", text_q) is not None, "Q: quick saved")
        check(re.search(r"click test: v\d+ close-saved -> menu closed, game pad live", text_q) is not None and
              "close-saved: the save is still not done" not in text_q,
              "Q: the menu closed after the save was done, the game's pad live again")
        check(all(hq.get(l) == hf.get(l) for l in labels), "Q: the game ran on exactly as F (the menu changes nothing)")
        check("[overlay] save indicator:" not in text_q and SOUND + "saved" in text_q,
              "Q: the menu's save: no in-game indicator (the row shows the icon), the saved sound")
        check(UIS + "saved" in text_q, "Q: the quick menu's sound passed the menus-only gate (menu_up includes it)")
        qs_q = os.path.join(d_q, "quicksave" + ext)
        thumb = qs_q + ".thumb"
        check(os.path.exists(qs_q), "Q: the quick save written")

        def point(p):   # the state header's vblank and cycle (savestate.c ss_header)
            with open(p, "rb") as f:
                h = f.read(72)
            return (int.from_bytes(h[56:64], "little"), int.from_bytes(h[64:72], "little")) if len(h) == 72 else None
        qs_f = os.path.join(d_f, "quicksave" + ext)
        pf, pq = (point(qs_f) if os.path.exists(qs_f) else None), (point(qs_q) if os.path.exists(qs_q) else None)
        check(pf is not None and pf == pq, "Q: saved at F5's safe point (vblank and cycle)", f"F {pf}, Q {pq}")
        ok_thumb = os.path.exists(thumb) and open(thumb, "rb").read(8) == b"SBQTHMB1"
        check(ok_thumb, "Q: its picture and label beside it (.thumb)")

        # the pad's X is the Quick save row and Y opens Quick load (overlay_quickmenu.cpp
        # pad_x_save / pad_y_load), through the click test's qmx (QX) and qmy (MY below)
        hx, log_x, d_x = run(a.exe, work, "QX", dict(common, ILLBLEED_INPUT_SCRIPT=s_q, ILLBLEED_OVERLAY_CLICKS=(
            f"{a.at}:quick;{a.at}:qmx;{a.at + 20}:close-saved"), **st), a.timeout)
        text_x = "\n".join(log_x)
        check("[overlay] quick menu: X: Quick save" in text_x and
              re.search(r"\[savestate\] message: Quick saved \d\d:\d\d:\d\d", text_x) is not None,
              "QX: X in the menu quick saves")
        qs_x = os.path.join(d_x, "quicksave" + ext)
        px = point(qs_x) if os.path.exists(qs_x) else None
        check(px is not None and px == pf, "QX: saved at F5's safe point", f"F {pf}, QX {px}")
        check(all(hx.get(l) == hf.get(l) for l in labels), "QX: the game ran on exactly as F")

        for tag, src in (("LF", os.path.join(d_f, "quicksave" + ext)), ("LQ", qs_q)):
            h, _, _ = run(a.exe, work, tag, dict(common, ILLBLEED_INPUT_SCRIPT=s_idle, ILLBLEED_LOADSTATE=src,
                                                  ILLBLEED_LOADSTATE_VMU="1"), a.timeout)
            check(all(l in h for l in labels) and all(h[l] == hf[l] for l in labels),
                  f"{tag}: started from {'F5' if tag == 'LF' else 'the menu'}'s quick save, the hashes are F's",
                  " ".join(f"{l}:{'=' if h.get(l) == hf.get(l) else 'differs'}" for l in labels))

        for tag in ("MQ", "MY", "M9"):
            d = os.path.join(work, tag)
            os.makedirs(d, exist_ok=True)
            shutil.copyfile(qs_q, os.path.join(d, "quicksave" + ext))
            shutil.copyfile(thumb, os.path.join(d, "quicksave" + ext + ".thumb"))
            env = dict(common, ILLBLEED_LOADSTATE_VMU="1")
            env.update(st)
            if tag == "MQ":
                env.update(ILLBLEED_INPUT_SCRIPT=s_idle, ILLBLEED_OVERLAY_CLICKS=(
                    f"{a.load_at}:quick;{a.load_at}:qm=Quick load;{a.load_at + 2}:qm=Quick load"))
            elif tag == "MY":
                env.update(ILLBLEED_INPUT_SCRIPT=s_idle, ILLBLEED_OVERLAY_CLICKS=(
                    f"{a.load_at}:quick;{a.load_at}:qmy;{a.load_at + 2}:qmload=0"))
            else:
                env.update(ILLBLEED_INPUT_SCRIPT=s_f9)
            h, log_m, _ = run(a.exe, work, tag, env, a.timeout)
            text_m = "\n".join(log_m)
            loaded = "[savestate] loaded:" in text_m
            check(loaded, f"{tag}: the quick save loaded")
            if tag == "MQ":
                check(re.search(r"click test: v\d+ qm=Quick load -> menu closed, game pad live", text_m) is not None,
                      "MQ: A twice loads; the menu closes, the game's pad live again")
                after = text_m[text_m.rfind("[overlay] quick menu closed"):]
                check(SOUND not in after and UIS not in after, "MQ: no menu sound once the menu has closed (the load makes none)")
            elif tag == "MY":
                check("[overlay] quick menu: Y: Quick load (1 quick save)" in text_m, "MY: Y opens the Quick load column")
            else:
                check(SOUND not in text_m and UIS not in text_m, "M9: F9 makes no menu sound")
            check("[overlay] save indicator: icon (loaded)" in text_m,
                  f"{tag}: the load indicator shows (the menu closed first)")
            check(all(l in h for l in labels) and all(h[l] == hf[l] for l in labels),
                  f"{tag}: the hashes after the load are F's",
                  " ".join(f"{l}:{'=' if h.get(l) == hf.get(l) else 'differs'}" for l in labels))
        # the pad chords (Controls: "Quick save / load: Back + RB / LB", off by default):
        # on, Back + RB quick saves (CS) and Back + LB loads (CL, with Q's save), no
        # menu left open.  Two runs: a state keeps the input script's place, so a
        # load of a save made by the same script would replay the Back + LB.
        # (Started from Q's save: the script's clock starts at its vblank; times
        # after a wait count from its end.)
        for tag, sh in (("CS", "RB"), ("CL", "LB")):
            d = os.path.join(work, tag)
            os.makedirs(d, exist_ok=True)
            shutil.copyfile(qs_q, os.path.join(d, "quicksave" + ext))
            s_c = script(f"chord_{sh}.txt", f"wait 90\n0 BACK 14\n4 {sh} 4\nwait 90\n")
            _, log_c, _ = run(a.exe, work, tag, dict(common, ILLBLEED_INPUT_SCRIPT=s_c, ILLBLEED_PAD_QUICK_CHORD="1",
                                                      ILLBLEED_LOADSTATE=qs_q, ILLBLEED_LOADSTATE_VMU="1"), a.timeout)
            text_c = "\n".join(log_c)
            if sh == "RB":
                check("[overlay] Back + RB: quick save" in text_c and
                      re.search(r"\[savestate\] message: Quick saved \d\d:\d\d:\d\d", text_c) is not None and
                      "[overlay] save indicator: icon (saved)" in text_c,
                      "CS: chord on, Back + RB quick saves (F5's indicator)")
            else:
                check("[overlay] Back + LB: quick load" in text_c and text_c.count("[savestate] loaded:") == 2 and
                      "[overlay] save indicator: icon (loaded)" in text_c,
                      "CL: chord on, Back + LB loads the quick save (F9's indicator)")
            check("Back was a chord" not in text_c and text_c.count("[overlay] quick menu open") ==
                  text_c.count("[overlay] quick menu closed") and SOUND not in text_c and UIS not in text_c,
                  f"{tag}: no menu left open, no menu sound")
        print("PASS" if not fails else f"FAIL ({len(fails)}: {'; '.join(fails)})")
        return 1 if fails else 0
    finally:
        if not a.keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
