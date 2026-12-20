#!/usr/bin/env python3
"""Settings are saved on every way out (Yuki no Hi 0.4.0: the owner's settings
came back as the first launch).  Each case starts the game headless with a
fresh illbleed.ini path (no file: the first launch), changes a setting with
the overlay's click test (ILLBLEED_OVERLAY_CLICKS, the menu's own close and
save paths) and leaves one way; the ini must then exist and hold the value.

  python -I tools/settings_exit_check.py --exe build/illbleed.exe [--binary 1ST_READ.BIN] [--keep DIR]

Cases:
  prompt      the first-launch question answered (Enhanced), then exit
  quit        Settings > Quit game > Quit (the window's close path)
  exit_open   exit() with Settings open and the change not yet saved
              (ILLBLEED_EXIT_AFTER_VBLANKS: the exit handlers save it)
  ctrl_break  Ctrl+Break (the console's close path: the emulation thread
              exits at its next vblank); skipped without a console to share
  killed      the process ended (TerminateProcess) with Settings still
              open, after the autosave a second after the change
  unwritable  an ini path whose folder does not exist: the failure is
              logged with its reason and the game runs on
  d2_*        D2 only (its boot file): each of D2's Controls rows chosen with
              a click, the menu closed, the game exits; the ini holds the new
              value (five rows never marked the settings changed: code review
              D-2)

Exit 0 all passed, 1 a failure, 77 SKIP (no executable or boot file).
"""
import argparse
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINARY = os.path.join(REPO, "extracted", "files", "1ST_READ.BIN")
SKIP = 77
BASE_ENV = {
    "ILLBLEED_RTC": "1000000000",
    "ILLBLEED_WINDOW": "0",
    "ILLBLEED_AUDIO": "null",
    "ILLBLEED_HOST_INPUT": "0",
}
CHANGE = "40:open=gameplay;42:click=Fast loading"
FAST_ON = r"^fast_loading = 1$"
D2_BOOT_SIZE = 2887012   # runtime/include/game.h: D2 (USA)'s 1ST_READ.BIN
# D2's Controls rows (overlay_d2.cpp): (case, row label, the ini line after one click); the ini
# starts with Modern movement and the right-stick camera on, so every row is enabled
D2_ROWS = [
    ("d2_movement", "Movement", r"^movement = 0$"),
    ("d2_first_person", "First-person view", r"^first_person_toggle = 1$"),
    ("d2_let_go", "When you let go", r"^freecam_mode = hold$"),
    ("d2_outdoor", "Outdoor camera", r"^outdoor_camera = 1$"),
]
D2_INI = "movement = 1\nfirst_person_toggle = 0\nfreecam = 1\noutdoor_camera = 0\n"


class Run:
    """the game, its log read as it comes (a thread), stopped by us or by itself"""

    def __init__(self, exe, binary, env, group=False):
        flags = 0x4000 if os.name == "nt" else 0   # BELOW_NORMAL_PRIORITY_CLASS
        if group:
            flags |= subprocess.CREATE_NEW_PROCESS_GROUP
        self.lines = []
        self.lock = threading.Lock()
        self.p = subprocess.Popen([exe, binary], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  creationflags=flags)
        self.t = threading.Thread(target=self._read, daemon=True)
        self.t.start()

    def _read(self):
        for raw in self.p.stdout:
            with self.lock:
                self.lines.append(raw.decode("utf-8", "replace").rstrip("\r\n"))

    def wait_line(self, rx, timeout):
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                if any(re.search(rx, l) for l in self.lines):
                    return True
            if self.p.poll() is not None:
                self.t.join(5)
                with self.lock:
                    return any(re.search(rx, l) for l in self.lines)
            time.sleep(0.05)
        return False

    def finish(self, timeout):
        try:
            code = self.p.wait(timeout)
        except subprocess.TimeoutExpired:
            self.p.kill()
            code = self.p.wait(30)
        self.t.join(10)
        return code, list(self.lines)


def ini_text(path):
    if not os.path.exists(path):
        return None
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--binary", default=BINARY)
    ap.add_argument("--keep")
    ap.add_argument("--timeout", type=int, default=240)
    a = ap.parse_args()
    if not os.path.exists(a.exe) or not os.path.exists(a.binary):
        print("SKIP: no executable or boot file")
        return SKIP
    work = a.keep or tempfile.mkdtemp(prefix="settings_exit_")
    os.makedirs(work, exist_ok=True)
    fails, notes = [], []

    def env_for(d, extra):
        env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k == "ILLBLEED_GDI"}
        env.update(BASE_ENV)
        env.update({"ILLBLEED_INI": os.path.join(d, "illbleed.ini"), "ILLBLEED_VMU": os.path.join(d, "vmu.bin"),
                    "ILLBLEED_SAVESTATE_DIR": d, "ILLBLEED_BUGREPORT_DIR": d})
        env.update(extra)
        return env

    def check(name, ok, what, detail=""):
        print(("ok    " if ok else "FAIL  ") + f"{name}: {what}" + (f" ({detail})" if detail else ""))
        if not ok:
            fails.append(name)

    def case(name, clicks, extra, how, want, log_rx, ini=None):
        d = os.path.join(work, name)
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d)
        env = env_for(d, dict(extra, ILLBLEED_OVERLAY_CLICKS=clicks))
        if ini is not None:   # an ini to start from (not the first launch)
            with open(env["ILLBLEED_INI"], "w", encoding="utf-8") as f:
                f.write(ini)
        r = Run(a.exe, a.binary, env, group=how == "ctrl_break")
        if how == "ctrl_break":
            if not r.wait_line(r"click test: clicked \"Fast loading\"", a.timeout):
                r.p.kill()
            else:
                try:
                    os.kill(r.p.pid, signal.CTRL_BREAK_EVENT)
                except OSError as e:
                    r.p.kill()
                    r.finish(30)
                    notes.append(f"{name}: not run (no console to send Ctrl+Break: {e})")
                    print(f"skip  {name}: no console to send Ctrl+Break ({e})")
                    return
        elif how == "kill":
            if r.wait_line(r"\[overlay\] settings saved \(first change", a.timeout):
                r.p.kill()
        code, log = r.finish(a.timeout)
        with open(os.path.join(d, "log.txt"), "w", encoding="utf-8") as f:
            f.write("\n".join(log) + "\n")
        text = ini_text(env["ILLBLEED_INI"])
        joined = "\n".join(log)
        if want:
            check(name, text is not None and re.search(want, text, re.M) is not None,
                  f"illbleed.ini written with /{want}/",
                  "no file" if text is None else "".join(l for l in text.splitlines(True) if "fast_loading" in l
                                                         or l.startswith("preset") or (ini is not None and l.split(" = ")[0]
                                                         in want)).strip())
        for rx in log_rx:
            check(name, re.search(rx, joined, re.M) is not None, f"log has /{rx}/")
        check(name, "CANNOT WRITE" not in joined or name == "unwritable", "no failed write",
              next((l for l in log if "CANNOT WRITE" in l), ""))
        check(name, not os.path.exists(env["ILLBLEED_INI"] + ".tmp"), "no illbleed.ini.tmp left behind")
        how_saved = [l for l in log if re.search(r"\[overlay\] (settings saved|exit with unsaved)|\[settings\] saved", l)]
        print(f"      {name}: exit code {code}; {'; '.join(how_saved) or 'no save lines'}")
        return code, log

    case("prompt", "40:prompt;42:click=Enhanced##prompt", {"ILLBLEED_EXIT_AFTER_VBLANKS": "60"}, "exit",
         r"^preset = enhanced$", [r"first launch: enhanced chosen"])
    case("quit", CHANGE + ";44:open=display;46:click=Quit game;48:click=Quit##quit", {}, "exit", FAST_ON,
         [r"quit: exiting"])
    case("exit_open", CHANGE, {"ILLBLEED_EXIT_AFTER_VBLANKS": "44"}, "exit", FAST_ON,
         [r"\[overlay\] (exit with unsaved changes: settings saved|settings saved \(first change)"])
    if os.name == "nt":
        case("ctrl_break", CHANGE, {}, "ctrl_break", FAST_ON, [r"console closed or Ctrl\+C: exiting"])
    case("killed", CHANGE, {}, "kill", FAST_ON, [r"\[overlay\] settings saved \(first change"])
    # a folder that does not exist: the write fails, says why, the game runs on to its exit
    d = os.path.join(work, "unwritable")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    env = env_for(d, {"ILLBLEED_OVERLAY_CLICKS": CHANGE + ";44:close", "ILLBLEED_EXIT_AFTER_VBLANKS": "120",
                      "ILLBLEED_INI": os.path.join(d, "missing", "illbleed.ini")})
    code, log = Run(a.exe, a.binary, env).finish(a.timeout)
    with open(os.path.join(d, "log.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(log) + "\n")
    bad = [l for l in log if "[settings] CANNOT WRITE" in l]
    check("unwritable", bool(bad) and code == 0, "the failed write is logged with its reason; exit code 0",
          f"exit {code}; {bad[0] if bad else 'no CANNOT WRITE line'}")
    if os.path.getsize(a.binary) == D2_BOOT_SIZE:
        for name, label, want in D2_ROWS:
            case(name, f"40:open=controls;42:click={label};44:close", {"ILLBLEED_EXIT_AFTER_VBLANKS": "120"}, "exit",
                 want, [r'click test: clicked "%s"' % re.escape(label)], ini=D2_INI)
    for n in notes:
        print("note: " + n)
    print(f"settings_exit_check: {'FAIL ' + ', '.join(sorted(set(fails))) if fails else 'all passed'} ({work})")
    if not a.keep and not fails:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
