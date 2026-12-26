#!/usr/bin/env python3
"""Memory card saves survive a quick load (ctest d2_card_quickload).

  python -I tools/d2_card_quickload_check.py --exe build/illbleed.exe [--keep DIR]

The game keeps the memory card's directory in RAM.  A quick save made before a
card save brings the old directory back when it is loaded; in 1.0.2 the game
then wrote its next save over the newer ones.  Since 1.0.3 every loaded state
shows the game the card pulled out and put in again (dc-runtime
runtime/src/maple_vmu.c vmu_state_io), and it reads it anew.

Runs, headless, each on cards of its own:
  A  the golden route to the cabin; File 1 saved on a new card; a quick save;
     File 2; the quick save loaded; at once another quick save; File 3.
     Files 1, 2 and 3 must all be on the card, File 1 and 2 as they were
     written.  Without the fix File 2 is lost: this is the check that fails.
  B  a new start from A's second quick save (made while the card is out) with
     the card as it was then: File 3 saved, Files 1 and 2 must stay.
  C  quick loads alone, with another card and with an equal one, never change
     its file.
  D  a quick save asked for in the middle of a card save waits for its end;
     loaded, File 3 is there and whole.  Without the wait it is made at once:
     this check fails.
Every card must be a sound file system.  SKIPs (77) without the disc image or
the boot file.  Exit 0 all passed, 1 not.
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINARY = os.path.join(REPO, "extracted", "files", "1ST_READ.BIN")
ROUTE = os.path.join(REPO, "tests", "golden", "d2_boot_to_cabin.script")
OUT_IN = "pulled out and put in again"
WAITS = "the game is saving to a memory card: the save waits"
BLOCK = 512

# from the first controllable scene: the status screen's bottom item Save/Load, Save, VMU A1
MENU = ["+60 START 8", "+300 DOWN 6"] + ["+40 DOWN 6"] * 4 + ["+60 A 8", "+120 A 8", "+90 A 8", "+90 -"]
LEAVE = ["+0 B 8"] + ["+90 B 8"] * 4 + ["+150 -"]


def save_to(n):
    """File n, "Create new file. OK?" Yes, back to the game"""
    return MENU + ["+40 RIGHT 6"] * (n - 1) + ["+40 A 8", "+60 UP 6", "+40 A 8", "+600 -", "log File %d saved" % n] + LEAVE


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


def card_files(path):
    """({name: data}, "" or what is wrong with the file system)"""
    b = open(path, "rb").read()
    if len(b) != 256 * BLOCK:
        return {}, "not a card image"
    block = lambda k: b[k * BLOCK:(k + 1) * BLOCK]
    root = block(255)
    fat = struct.unpack("<256H", block(struct.unpack_from("<H", root, 0x46)[0]))
    first_dir, n_dir = struct.unpack_from("<2H", root, 0x4A)
    files, used, wrong = {}, set(), ""
    for j in range(n_dir):
        for i in range(16):
            e = block(first_dir - j)[i * 32:i * 32 + 32]
            if not e[0]:
                continue
            name = e[4:16].decode("latin1").strip("\0 ")
            at, size = struct.unpack_from("<H", e, 2)[0], struct.unpack_from("<H", e, 24)[0]
            chain = []
            while at < 256 and len(chain) < 256:
                chain.append(at)
                at = fat[at]
            if at != 0xFFFA or len(chain) != size:
                wrong = "%s: a chain of %d blocks, %d in the directory" % (name, len(chain), size)
            if used & set(chain):
                wrong = "%s shares blocks with another file" % name
            used |= set(chain)
            files[name] = b"".join(block(k) for k in chain)
    lost = [k for k in range(200) if fat[k] != 0xFFFC and k not in used]
    if lost and not wrong:
        wrong = "blocks in use by no file: %s" % lost[:8]
    return files, wrong


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--keep")
    ap.add_argument("--timeout", type=int, default=900)
    a = ap.parse_args()
    gdi = disc()
    if not os.path.exists(a.exe) or not os.path.exists(BINARY) or not gdi:
        print("SKIP: no executable, boot file or disc image")
        return 77
    exe = os.path.abspath(a.exe)
    work = os.path.abspath(a.keep or tempfile.mkdtemp(prefix="d2_card_quickload_"))
    fails = 0

    def check(ok, what):
        nonlocal fails
        print(("ok    " if ok else "FAIL  ") + what, flush=True)
        fails += not ok

    def run(name, items, card=None, states=(), start=None):
        d = os.path.join(work, name)
        os.makedirs(d, exist_ok=True)
        vmu = os.path.join(d, "vmu.bin")
        if os.path.exists(vmu):
            os.remove(vmu)
        if card:
            shutil.copyfile(card, vmu)
        for s in states:
            shutil.copyfile(s, os.path.join(d, os.path.basename(s)))
        with open(os.path.join(d, "route.txt"), "w", newline="\n") as f:
            f.write("\n".join(items + ["exit"]) + "\n")
        env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_")}
        env.update({"ILLBLEED_GDI": gdi, "ILLBLEED_RTC": "946684800", "ILLBLEED_INI": "none", "ILLBLEED_FAST": "1",
                    "ILLBLEED_WINDOW": "0", "ILLBLEED_AUDIO": "null", "ILLBLEED_HOST_INPUT": "0",
                    "ILLBLEED_OUTPUT_SIZE": "640x480", "ILLBLEED_VMU": vmu, "ILLBLEED_SAVESTATE_DIR": d,
                    "ILLBLEED_BUGREPORT_DIR": os.path.join(d, "reports"), "ILLBLEED_LOG": os.path.join(d, "session.txt"),
                    "ILLBLEED_PIPELINE_CACHE": os.path.join(d, "pipelines.bin"),
                    "ILLBLEED_INPUT_SCRIPT": os.path.join(d, "route.txt")})
        if start:   # the game starts by loading it (a script's loadstate is still waiting when its next line comes)
            env["ILLBLEED_LOADSTATE"] = start
        errp = os.path.join(d, "err.txt")
        with open(errp, "w", encoding="utf-8", errors="replace") as ef:
            p = subprocess.run([exe, BINARY], cwd=d, env=env, stdout=subprocess.DEVNULL, stderr=ef, timeout=a.timeout,
                               creationflags=0x4000 if os.name == "nt" else 0)
        check(p.returncode == 0, "run %s ended (exit %d, %s)" % (name, p.returncode, errp))
        return d, open(errp, encoding="utf-8", errors="replace").read()

    def check_card(name, path, want, same):
        files, wrong = card_files(path)
        check(not wrong, "%s: the card is sound%s" % (name, " (%s)" % wrong if wrong else ""))
        for n in want:
            check(n in files, "%s: %s is on the card" % (name, n))
        for n, data in same.items():
            check(files.get(n) == data, "%s: %s is as it was written" % (name, n))

    route = [ln for ln in open(ROUTE, encoding="utf-8").read().splitlines() if ln.split("#")[0].strip() not in ("exit", "")
             and not ln.startswith(("hash", "#"))]
    p, _ = run("prepare", route + ["wait 5"] + save_to(1) + ["savestate first.ilbstate", "wait 10"] + save_to(2))
    after1 = os.path.join(p, "first.ilbstate")
    before = card_files(os.path.join(p, "vmu.bin"))[0]
    if not {"D2_______001", "D2_______002"} <= set(before) or not os.path.exists(after1):
        check(False, "the preparing run saved Files 1 and 2 (%s)" % sorted(before))
        return 1
    two = {n: before[n] for n in ("D2_______001", "D2_______002")}
    card2 = os.path.join(p, "vmu.bin")

    d, log = run("A", ["wait 2", "savestate out.ilbstate", "wait 60"] + save_to(3), card2, start=after1)
    check(OUT_IN in log, "A: the loaded state's card is another")
    check_card("A", os.path.join(d, "vmu.bin"), ["D2_______003"], two)

    out = os.path.join(d, "out.ilbstate")
    check(os.path.exists(out), "A: the quick save right after the quick load was made")
    if os.path.exists(out):
        d, log = run("B", ["wait 60"] + save_to(3), card2, start=out)
        check(OUT_IN not in log, "B: the state's card is the file's")
        check_card("B", os.path.join(d, "vmu.bin"), ["D2_______003"], two)

    d, log = run("C", ["loadstate first.ilbstate", "wait 300", "savestate second.ilbstate", "wait 10", "loadstate second.ilbstate",
                       "wait 300"], card2, [after1])
    check(log.count(OUT_IN) == 1, "C: the second load has an equal card")
    check(open(os.path.join(d, "vmu.bin"), "rb").read() == open(card2, "rb").read(), "C: loads alone leave the card's file as it was")

    # File 3 again, F5 while it is being written; then the state loaded
    write = [x for x in save_to(3) if x != "+600 -"]
    yes = len(MENU) + 2 + 3   # ... up to and with the Yes
    d, log = run("D", ["wait 60"] + write[:yes] + ["+30 -", "savestate mid.ilbstate", "+900 -"] + LEAVE
                 + ["loadstate mid.ilbstate", "wait 900"] + LEAVE, card2, start=after1)
    check(WAITS in log, "D: the quick save waits for the card save")
    check_card("D", os.path.join(d, "vmu.bin"), ["D2_______003"], two)

    print("d2_card_quickload_check: %s (%s)" % ("FAIL" if fails else "all passed", work))
    if not fails and not a.keep:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
