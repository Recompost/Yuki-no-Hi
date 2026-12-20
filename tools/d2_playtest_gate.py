"""D2 play-test gate: the scripted check of what a player does, run before a
build goes to the owner (one command, headless, in real time).

    python -I tools/d2_playtest_gate.py --exe build-d2/illbleed.exe --card <vmu.bin with a save>

Five runs, all in REAL time (no ILLBLEED_FAST: the guest is paced to 59.94 Hz
as when playing) with the host audio rendered by the real output device
(WASAPI; --audio null for the virtual device, e.g. on a machine without one),
headless (ILLBLEED_WINDOW=0, ILLBLEED_HOST_INPUT=0: no window, the real pad is
never read) and with quick saves on:

  golden  the golden route (tests/golden/d2_boot_to_cabin.script): boot, the
          title, the opening, the first fight, the cabin, a walk.  A quick
          save and load at the title and in the cabin, F12 during the fight.
  card    a memory card with a save (--card, copied: the file is only read)
          loaded from the title with fast loading on (tools/input_scripts/
          d2_card_load.txt), a quick save and load in the Mountain Hut right
          after it (build 2: every quick save there waited for ever), a walk,
          the bookshelf menu's cursor sound, F12.
  fight   the same card: on foot outside the hut until the first encounter
          (tools/input_scripts/d2_outdoor_fight.txt), the enemies left to act,
          then A (fire) until the fight's closing scene (0.2.0 locked up in
          this fight; the golden route's opening fight never reaches it).
  features  the cutscene fast-forward (tools/input_scripts/
          d2_cutscene_fast_forward.txt: Start held in the opening's bed
          scene, A until the first fight) and the movie skip
          (d2_movie_skip.txt: Start held, then Esc, in the Opening Movie),
          each a short run from boot with the default settings.

Checks (each PASS / FAIL in the summary):
  build       which build was tested (tools/build_flavor.py: toolchain,
              ThinLTO, PGO profile); with --require-optimised it fails
              unless that is the release build (llvm-mingw + ThinLTO + PGO,
              tools/pgo_build.py --game d2), the one a package must hold
  route       each run reaches its end, exit code 0, no timed-out wait
  fight       the fight starts and ends (the control word, golden route)
  outdoor fight  the card's first encounter starts and ends, and the main
              loop's stack never moves (d2_game.c stack_check)
  quick N     the state is saved, loaded, and the route goes on after it
              (title, cabin, hut after a card load with fast loading)
  walk        the picture changes while the stick is held (framebuffer hash)
  menu sound  five cursor moves give five key-ons of one sample and none
              in the 5 s after (build 2: one-shots restarted for ever);
              the run's key-on / key-off totals stay sane (see KEYON_*)
  F12         each bug report is written in under 3 s from the request
  interp      no call fell back to the interpreter (zero untranslated
              entry points)
  watchdog    the game never stopped responding; the longest render gap is
              reported (the watchdog's limit is 30 s)
  fast-forward  it switches on (Start held) and off (control), and the
              scene runs at least FF_MIN_SPEED x real time meanwhile
  movie skip  held Start and Esc each skip the movie back to the title

Everything is written in --work (default: a new temp folder; kept, the
summary is gate_result.txt and gate_result.json there).  The disc image:
--gdi, else ILLBLEED_GDI, else extracted/disc_image.txt.  The boot file:
--boot, else extracted/files/1ST_READ.BIN (a package: data/files/1ST_READ.BIN).
--aspect runs everything at that aspect ratio (widescreen; default 4:3).

Exit codes: 0 every check passed, 1 a check failed, 77 not run (no disc,
no boot file, no executable or no card).
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # -I leaves the script's folder out
import build_flavor  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKIP = 77
GOLDEN_SCRIPT = os.path.join(REPO, "tests", "golden", "d2_boot_to_cabin.script")
CARD_SCRIPT = os.path.join(REPO, "tools", "input_scripts", "d2_card_load.txt")
FF_SCRIPT = os.path.join(REPO, "tools", "input_scripts", "d2_cutscene_fast_forward.txt")
MOVIE_SCRIPT = os.path.join(REPO, "tools", "input_scripts", "d2_movie_skip.txt")
FIGHT_SCRIPT = os.path.join(REPO, "tools", "input_scripts", "d2_outdoor_fight.txt")
FF_MIN_SPEED = 2.0          # the fast-forwarded span against 59.94 vblanks a second
RUN_TIMEOUT = 1500          # seconds per run (each takes about 2-3 minutes)
F12_LIMIT_S = 3.0
MENU_PRESSES = 5
# key-ons over the whole card run (about 2 minutes): the build 2 fault (an
# ended one-shot restarted by every later key-on of any channel) made them
# climb into the thousands; a sane run has a few hundred at most
KEYON_MAX_PER_MIN = 600
BELOW_NORMAL = 0x00004000

INPUT_LOG = re.compile(r"^\[input\] vblank (\d+): (.*)$")
KEYON = re.compile(r"^\[aica\] key on ch(\d+) SA=0x([0-9A-F]+) .*\(sample \d+, vblank (\d+)\)")
AICA_STATS = re.compile(r"keyon=(\d+) keyoff=(\d+)")
BUGREPORT_DONE = re.compile(r"^\[bugreport\] .* ([0-9.]+) ms in all")
HASH = re.compile(r"^\[hash\] (\S+) v=(\d+) (.*)$")


def disc_image(arg):
    if arg:
        return arg if os.path.exists(arg) else None
    gdi = os.environ.get("ILLBLEED_GDI", "")
    if gdi:
        return gdi if os.path.exists(gdi) else None
    txt = os.path.join(REPO, "extracted", "disc_image.txt")
    if not os.path.exists(txt):
        return None
    with open(txt, encoding="utf-8-sig") as f:
        p = f.readline().strip()
    if not p:
        return None
    p = p if os.path.isabs(p) else os.path.join(REPO, "extracted", p)
    return p if os.path.exists(p) else None


def script_lines(path):
    with open(path, encoding="utf-8") as f:
        return [l.rstrip("\n") for l in f]


def golden_script():
    """the golden route with the gate's additions"""
    out = ["# d2_playtest_gate.py: the golden route (tests/golden/d2_boot_to_cabin.script) with",
           "# quick save / load at the title and in the cabin, and F12 in the fight",
           "1440 -",
           "log gate: title quick save",
           "savestate quick",
           "+30 -",
           "log gate: title quick load",
           "loadstate quick",
           "log gate: title after the load"]
    first = True
    for l in script_lines(GOLDEN_SCRIPT):
        s = l.split("#", 1)[0].strip()
        if not s:
            continue
        if first and s.split()[0].isdigit():
            s = "+60 " + " ".join(s.split()[1:])   # the title's Start, after the load
            first = False
        if s == "exit" or s.startswith("exit "):
            continue
        out.append(s)
        if s == "hash fight_over":
            out += ["log gate: F12 fight", "bugreport", "+30 -"]
        if s == "hash cabin_control":
            out += ["log gate: cabin quick save", "savestate quick", "+60 -",
                    "log gate: cabin quick load", "loadstate quick", "+30 -",
                    "log gate: cabin after the load"]
    out += ["+60 -", "log gate: end", "exit 0"]
    return out


def card_script():
    out = ["# d2_playtest_gate.py: a card load with fast loading (tools/input_scripts/d2_card_load.txt),",
           "# quick save / load in the Mountain Hut, a walk, the bookshelf menu's sound, F12"]
    for l in script_lines(CARD_SCRIPT):
        s = l.split("#", 1)[0].strip()
        if s and not (s == "exit" or s.startswith("exit ")):
            out.append(s)
    out += ["log gate: hut quick save", "savestate quick", "+60 -",
            "log gate: hut quick load", "loadstate quick", "+60 -",
            "log gate: hut after the load",
            "hash walk_before",
            "+10 - 150 y=-1",
            "+10 - 40 x=-1",
            "+10 - 120 y=-1",
            "+30 -",
            "hash walk_after",
            "log gate: menu open",
            "+30 START 8",
            "+240 -",
            "log gate: menu presses",
            "+30 DOWN 6", "+40 DOWN 6", "+40 DOWN 6", "+40 UP 6", "+40 UP 6",
            "log gate: menu idle",
            "+300 -",
            "log gate: menu end",
            "+30 START 8",
            "+120 -",
            "log gate: F12 hut",
            "bugreport",
            "+180 -",
            "log gate: end",
            "exit 0"]
    return out


def plain_script(path, what):
    """a route as it is, ending with the gate's end marker"""
    out = [f"# d2_playtest_gate.py: {what} ({os.path.basename(path)})"]
    for l in script_lines(path):
        s = l.split("#", 1)[0].strip()
        if s and not (s == "exit" or s.startswith("exit ")):
            out.append(s)
    return out + ["+30 -", "log gate: end", "exit 0"]


PIPE_LIMIT_MS = 50.0        # a frame's first-use pipeline builds (the [stall] lines' "pipelines N")
STALL_PIPES = re.compile(r"^\[stall(?:watch)?\] vblank (\d+): .*?\bpipelines ([0-9.]+)")
PIPE_CACHE = None           # --pipeline-cache: the file each run starts from (copied; None: none)


def pipeline_check(ck, name, lines):
    """no frame of the run spent over PIPE_LIMIT_MS building pipelines; enforced
    only when the runs start from a pipeline cache (an install's: setup builds
    every pipeline into it)"""
    worst = max(((float(m.group(2)), int(m.group(1))) for _, l in lines for m in [STALL_PIPES.match(l)]
                 if m and float(m.group(2)) > 0.0), default=None)   # stalls of other causes: "pipelines 0.0"
    over = worst is not None and worst[0] > PIPE_LIMIT_MS
    if PIPE_CACHE is None:
        ck.add(f"{name}: pipelines", True, "no pipeline cache given: not checked" +
               (f" (longest first-use build {worst[0]:.0f} ms at vblank {worst[1]})" if worst else ""))
        return
    ck.add(f"{name}: pipelines", not over,
           (f"longest first-use pipeline build in a frame {worst[0]:.1f} ms at vblank {worst[1]}" if worst else
            "no frame built a pipeline long enough to stall") + f"; limit {PIPE_LIMIT_MS:.0f} ms (from {PIPE_CACHE})")


def run(name, exe, boot, work, env_extra, script, audio):
    """one headless run; returns (exit code, [(host seconds, line)], seconds)"""
    d = os.path.join(work, name)
    os.makedirs(d, exist_ok=True)
    if PIPE_CACHE:   # the install's file stays as it is: each run starts from a copy
        shutil.copyfile(PIPE_CACHE, os.path.join(d, "pipelines.bin"))
    sp = os.path.join(d, "route.txt")
    with open(sp, "w", newline="\n") as f:
        f.write("\n".join(script) + "\n")
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_")}
    env.update({
        "ILLBLEED_WINDOW": "0", "ILLBLEED_HOST_INPUT": "0", "ILLBLEED_INI": "none",
        "ILLBLEED_RTC": "1000000000", "ILLBLEED_QUICK_SAVES": "1",
        "ILLBLEED_INPUT_SCRIPT": sp,
        "ILLBLEED_VMU": os.path.join(d, "vmu.bin"),
        "ILLBLEED_SAVESTATE_DIR": d,
        "ILLBLEED_BUGREPORT_DIR": os.path.join(d, "bugreports"),
        "ILLBLEED_LOG": os.path.join(d, "log.txt"),
        "ILLBLEED_INTERP_LOG": os.path.join(d, "interp_entries.txt"),
        "ILLBLEED_HASH_OUT": os.path.join(d, "hashes.txt"),
        "ILLBLEED_PIPELINE_CACHE": os.path.join(d, "pipelines.bin"),
    })
    if audio == "null":
        env["ILLBLEED_AUDIO"] = "null"
    env.update(env_extra)
    lines = []
    t0 = time.monotonic()
    flags = BELOW_NORMAL if os.name == "nt" else 0
    p = subprocess.Popen([exe, boot], cwd=d, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         creationflags=flags)

    def reader():
        for raw in p.stdout:
            lines.append((time.monotonic() - t0, raw.decode("utf-8", "replace").rstrip("\r\n")))

    th = threading.Thread(target=reader, daemon=True)
    th.start()
    try:
        rc = p.wait(timeout=RUN_TIMEOUT)
    except subprocess.TimeoutExpired:
        p.kill()
        rc = p.wait()
        lines.append((time.monotonic() - t0, f"[gate] {name}: no exit after {RUN_TIMEOUT} s: stopped"))
    th.join(10)
    with open(os.path.join(d, "console.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(f"{t:9.3f} {l}" for t, l in lines) + "\n")
    return rc, lines, time.monotonic() - t0


class Checks:
    def __init__(self):
        self.items = []

    def add(self, name, ok, detail):
        self.items.append({"check": name, "result": "PASS" if ok else "FAIL", "detail": detail})


def marker(lines, text):
    """(host seconds, vblank, index) of the first `log text` line, or None"""
    for i, (t, l) in enumerate(lines):
        m = INPUT_LOG.match(l)
        if m and m.group(2) == text:
            return t, int(m.group(1)), i
    return None


def after(lines, i0, pattern, i1=None):
    """the index of the first line after i0 (and before i1) matching pattern"""
    rx = re.compile(pattern)
    for i in range(i0 + 1, len(lines) if i1 is None else i1):
        if rx.search(lines[i][1]):
            return i
    return None


def common_checks(ck, name, rc, lines, d):
    timed_out = [l for _, l in lines if INPUT_LOG.match(l) and "timed out" in l]
    end = marker(lines, "gate: end")
    ck.add(f"{name}: route", rc == 0 and end is not None and not timed_out,
           f"exit code {rc}" + (f", {timed_out[0]}" if timed_out else "") + ("" if end else ", the route's end not reached"))
    interp = [l for _, l in lines if "[interp] no translated function" in l]
    n = 0
    for _, l in lines:
        m = re.search(r"\[interp\] this session: (\d+) untranslated", l)
        if m:
            n = max(n, int(m.group(1)))
    ck.add(f"{name}: interp", not interp and n == 0,
           "no interpreter fallbacks" if not interp and n == 0 else f"{max(n, len(interp))} untranslated entry point(s): {interp[:3]}")
    dead = [l for _, l in lines if "[watchdog] the game stopped responding" in l]
    gaps = [float(m.group(1)) for _, l in lines for m in [re.search(r"\[watchdog\] no render for ([0-9.]+) s", l)] if m]
    ck.add(f"{name}: watchdog", not dead,
           (dead[0] if dead else "never stopped") + (f"; longest render gap logged {max(gaps):.0f} s" if gaps else "; no render gap of 3 s or more"))
    pipeline_check(ck, name, lines)


def quick_check(ck, label, lines, save_marker, load_marker, next_marker):
    s = marker(lines, save_marker)
    l = marker(lines, load_marker)
    nx = marker(lines, next_marker)
    saved = s is not None and after(lines, s[2], r"^\[savestate\] saved ") is not None
    loaded = l is not None and after(lines, l[2], r"^\[savestate\] loaded: ") is not None
    ok = saved and loaded and nx is not None
    detail = []
    if not saved:
        detail.append("not saved")
    if not loaded:
        detail.append("not loaded")
    if nx is None:
        detail.append(f"the route did not reach '{next_marker}' after the load")
    ck.add(f"quick save / load: {label}", ok, "saved, loaded, went on" if ok else "; ".join(detail))


def f12_check(ck, label, lines, mk):
    m = marker(lines, mk)
    if m is None:
        ck.add(f"F12: {label}", False, "not reached")
        return
    i = after(lines, m[2], r"^\[bugreport\] .* ms in all")
    if i is None:
        fail = after(lines, m[2], r"^\[bugreport\] failed")
        ck.add(f"F12: {label}", False, lines[fail][1] if fail else "no report written")
        return
    dt = lines[i][0] - m[0]
    job_ms = float(BUGREPORT_DONE.match(lines[i][1]).group(1))
    ck.add(f"F12: {label}", dt < F12_LIMIT_S, f"{dt:.2f} s from the request to the zip (job {job_ms:.0f} ms); limit {F12_LIMIT_S:.0f} s")


def read_hashes(d):
    out = {}
    p = os.path.join(d, "hashes.txt")
    if os.path.exists(p):
        for line in open(p):
            m = HASH.match(line.strip())
            if m:
                out[m.group(1)] = dict(kv.split("=", 1) for kv in m.group(3).split())
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", required=True, help="the D2 executable (illbleed.exe of a GAME=d2 build, or YukiNoHi.exe)")
    ap.add_argument("--card", default=os.environ.get("D2_GATE_CARD", ""), help="a VMU image with a D2 save in file 1 (only read)")
    ap.add_argument("--gdi", default="", help="disc 1's .gdi (default ILLBLEED_GDI, else extracted/disc_image.txt)")
    ap.add_argument("--boot", default=os.path.join(REPO, "extracted", "files", "1ST_READ.BIN"))
    ap.add_argument("--work", default="", help="output folder (default: a new temp folder)")
    ap.add_argument("--audio", choices=["device", "null"], default="device",
                    help="device: the real output device (default); null: the virtual device")
    ap.add_argument("--only", choices=["golden", "card", "fight", "features"], default="", help="one run only (the result is then INCOMPLETE)")
    ap.add_argument("--aspect", default="", help="every run at this aspect ratio (ILLBLEED_ASPECT, e.g. 16:9; default 4:3)")
    ap.add_argument("--require-optimised", action="store_true",
                    help="fail unless the exe is the release build (llvm-mingw, ThinLTO, a PGO profile: "
                         "tools/pgo_build.py --game d2), as a package must be")
    ap.add_argument("--pipeline-cache", default="auto",
                    help="the Vulkan pipeline cache every run starts from (a copy): auto (default) = "
                         "yukinohi_pipelines.bin (or the earlier illbleed_pipelines.bin) beside the exe if there is one "
                         "(an install's, built by setup), "
                         "none, or a file; with one, a frame building pipelines for over 50 ms fails the run")
    a = ap.parse_args()

    exe = os.path.abspath(a.exe)
    global PIPE_CACHE
    if a.pipeline_cache == "auto":
        ps = [os.path.join(os.path.dirname(exe), n) for n in ("yukinohi_pipelines.bin", "illbleed_pipelines.bin")]
        PIPE_CACHE = next((p for p in ps if os.path.exists(p)), None)
    elif a.pipeline_cache != "none":
        PIPE_CACHE = os.path.abspath(a.pipeline_cache)
        if not os.path.exists(PIPE_CACHE):
            ap.error(f"no pipeline cache {PIPE_CACHE}")
    gdi = disc_image(a.gdi)
    missing = [w for w, ok in (("executable " + exe, os.path.exists(exe)), ("boot file " + a.boot, os.path.exists(a.boot)),
                               ("disc image", gdi is not None),
                               ("card (--card)", a.only in ("golden", "features") or (a.card and os.path.exists(a.card)))) if not ok]
    if missing:
        print("d2_playtest_gate: SKIPPED, missing: " + ", ".join(missing))
        return SKIP
    work = os.path.abspath(a.work) if a.work else tempfile.mkdtemp(prefix="d2gate_")
    os.makedirs(work, exist_ok=True)
    base_env = {"ILLBLEED_GDI": gdi}
    if a.aspect:
        base_env["ILLBLEED_ASPECT"] = a.aspect
    ck = Checks()
    t_all = time.monotonic()
    flavor = build_flavor.read(exe)
    summary = {"exe": exe, "build": flavor or "unknown", "audio": a.audio, "aspect": a.aspect or "4:3", "real_time": True,
               "pipeline_cache": PIPE_CACHE or "none", "runs": {}}
    # which build this tested (the package's must be the optimised one: --require-optimised)
    opt = build_flavor.optimised(flavor)
    ck.add("build", opt or not a.require_optimised,
           f"{flavor or 'unknown (no SH4RT-BUILD marker)'}" + ("" if opt else
           " - not the release build (llvm-mingw + ThinLTO + PGO: tools/pgo_build.py --game d2)"))

    if a.only in ("", "golden"):
        print("[gate] golden route (real time) ...", flush=True)
        rc, lines, secs = run("golden", exe, a.boot, work, base_env, golden_script(), a.audio)
        summary["runs"]["golden"] = {"exit": rc, "seconds": round(secs, 1)}
        common_checks(ck, "golden", rc, lines, os.path.join(work, "golden"))
        fs, fo = marker(lines, "the first fight (first-person aim)"), marker(lines, "fight over")
        ck.add("fight", fs is not None and fo is not None,
               f"started at vblank {fs[1]}, over at {fo[1]}" if fs and fo else "the fight did not start and end")
        quick_check(ck, "title", lines, "gate: title quick save", "gate: title quick load", "opening: advancing the dialogue until the first fight")
        quick_check(ck, "cabin", lines, "gate: cabin quick save", "gate: cabin quick load", "gate: end")
        f12_check(ck, "in the fight", lines, "gate: F12 fight")

    if a.only in ("", "card"):
        print("[gate] memory card load with fast loading (real time) ...", flush=True)
        d = os.path.join(work, "card")
        os.makedirs(d, exist_ok=True)
        shutil.copyfile(a.card, os.path.join(d, "vmu.bin"))
        env = dict(base_env, ILLBLEED_FAST_LOADING="1", ILLBLEED_AICA_LOG="keyon")
        rc, lines, secs = run("card", exe, a.boot, work, env, card_script(), a.audio)
        summary["runs"]["card"] = {"exit": rc, "seconds": round(secs, 1)}
        common_checks(ck, "card", rc, lines, d)
        lc = marker(lines, "Load Completed")
        ck.add("card load", lc is not None and marker(lines, "in the cabin") is not None,
               "loaded from the card, in the Mountain Hut" if lc else "the card's save was not loaded")
        quick_check(ck, "hut after a card load (fast loading)", lines, "gate: hut quick save", "gate: hut quick load", "gate: hut after the load")
        h = read_hashes(d)
        wb, wa = h.get("walk_before"), h.get("walk_after")
        ck.add("walk", bool(wb and wa and wb.get("fb") != wa.get("fb")),
               "the picture changed while walking" if wb and wa and wb.get("fb") != wa.get("fb") else
               "no walk hashes" if not (wb and wa) else "the picture did not change")
        # menu sound: key-ons between the presses and 30 vblanks after the last one; none after that
        mp, mi, me = marker(lines, "gate: menu presses"), marker(lines, "gate: menu idle"), marker(lines, "gate: menu end")
        if mp and mi and me:
            keys = [(int(m.group(3)), m.group(2)) for _, l in lines for m in [KEYON.match(l)] if m]
            press = [sa for v, sa in keys if mp[1] <= v <= mi[1] + 30]
            idle = [sa for v, sa in keys if mi[1] + 30 < v <= me[1]]
            top = max(set(press), key=press.count) if press else None
            n_top = press.count(top) if top else 0
            again = idle.count(top) if top else 0
            ck.add("menu sound", n_top == MENU_PRESSES and again == 0 and len(idle) <= 2,
                   f"{MENU_PRESSES} cursor moves: {n_top} key-on(s) of SA 0x{top or 0} ({len(press)} in all); "
                   f"in the 5 s after: {again} of it, {len(idle)} in all")
        else:
            ck.add("menu sound", False, "the menu part of the route was not reached")
        st = [AICA_STATS.search(l) for _, l in lines]
        st = [m for m in st if m]
        if st:
            kon, koff = int(st[-1].group(1)), int(st[-1].group(2))
            minutes = max(secs / 60.0, 0.1)
            ck.add("key-on / key-off", kon / minutes <= KEYON_MAX_PER_MIN,
                   f"{kon} key-ons, {koff} key-offs in {secs:.0f} s ({kon / minutes:.0f} key-ons a minute; limit {KEYON_MAX_PER_MIN})")
        else:
            ck.add("key-on / key-off", False, "no [aica] statistics line")
        f12_check(ck, "after the card load", lines, "gate: F12 hut")

    if a.only in ("", "fight"):
        print("[gate] the first outdoor encounter from the card (real time) ...", flush=True)
        d = os.path.join(work, "fight")
        os.makedirs(d, exist_ok=True)
        shutil.copyfile(a.card, os.path.join(d, "vmu.bin"))
        rc, lines, secs = run("fight", exe, a.boot, work, base_env, plain_script(FIGHT_SCRIPT, "the first outdoor encounter"), a.audio)
        summary["runs"]["fight"] = {"exit": rc, "seconds": round(secs, 1)}
        common_checks(ck, "fight run", rc, lines, d)
        enc = marker(lines, "the encounter")
        over = marker(lines, "the fight is over (its closing scene: mode bit 0x20)")
        bad = [l for _, l in lines if "main loop's stack moved" in l or "unknown syscall target" in l]
        ck.add("outdoor fight", enc is not None and over is not None and not bad,
               bad[0] if bad else f"encounter at vblank {enc[1]}, over at {over[1]}" if enc and over
               else "the encounter did not start and end")

    if a.only in ("", "features"):
        print("[gate] cutscene fast-forward (real time) ...", flush=True)
        # the skip and the fast-forward are Enhanced's (Original: off since 0.6.1; the runs have no ini)
        skip_env = dict(base_env, ILLBLEED_MOVIE_SKIP="1", ILLBLEED_CUTSCENE_FAST_FORWARD="1")
        rc, lines, secs = run("fastforward", exe, a.boot, work, skip_env, plain_script(FF_SCRIPT, "cutscene fast-forward"), a.audio)
        summary["runs"]["fastforward"] = {"exit": rc, "seconds": round(secs, 1)}
        common_checks(ck, "fast-forward run", rc, lines, os.path.join(work, "fastforward"))
        on = next((i for i, (_, l) in enumerate(lines) if "cutscene fast-forward on (Start held)" in l), None)
        off = next((i for i, (_, l) in enumerate(lines) if "cutscene fast-forward off (control)" in l), None)
        b, c = marker(lines, "the bed scene"), marker(lines, "control: the first fight")
        if on is not None and off is not None and b and c and c[0] > b[0]:
            speed = (c[1] - b[1]) / 59.94 / (c[0] - b[0])
            ck.add("fast-forward", speed >= FF_MIN_SPEED,
                   f"on (Start held) and off (control); the scene: {c[1] - b[1]} vblanks in {c[0] - b[0]:.1f} s, "
                   f"{speed:.1f}x real time (at least {FF_MIN_SPEED:.0f}x)")
        else:
            ck.add("fast-forward", False, ("not switched on" if on is None else "not switched off at control" if off is None
                                           else "the route's markers are missing"))
        print("[gate] movie skip (real time) ...", flush=True)
        rc, lines, secs = run("movieskip", exe, a.boot, work, skip_env, plain_script(MOVIE_SCRIPT, "movie skip"), a.audio)
        summary["runs"]["movieskip"] = {"exit": rc, "seconds": round(secs, 1)}
        common_checks(ck, "movie skip run", rc, lines, os.path.join(work, "movieskip"))
        held = any("movie skip (Start held)" in l for _, l in lines)
        esc = any("movie skip (Esc / Enter)" in l for _, l in lines)
        title = marker(lines, "back at the title again") is not None
        ck.add("movie skip", held and esc and title,
               "Start held and Esc each skipped the Opening Movie back to the title" if held and esc and title else
               f"Start held: {'yes' if held else 'no'}, Esc: {'yes' if esc else 'no'}, back at the title: {'yes' if title else 'no'}")

    ok = all(c["result"] == "PASS" for c in ck.items)
    complete = not a.only
    result = "PASS" if ok and complete else "FAIL" if not ok else "INCOMPLETE"
    summary.update({"result": result, "checks": ck.items, "seconds": round(time.monotonic() - t_all, 1)})
    text = [f"D2 play-test gate: {result}  ({exe}; real time, audio {a.audio}, {summary['seconds']:.0f} s)"]
    for c in ck.items:
        text.append(f"  {c['result']}  {c['check']}: {c['detail']}")
    text.append(f"  output: {work}")
    print("\n".join(text))
    with open(os.path.join(work, "gate_result.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(text) + "\n")
    with open(os.path.join(work, "gate_result.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(summary, f, indent=1)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
