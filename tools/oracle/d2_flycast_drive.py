#!/usr/bin/env python3
"""Drive D2 in Flycast (the black-box oracle) with one of our input scripts.

Flycast is an external GPL tool: it is run, never copied (see
flycast_capture.py for the GDB-enabled build).  This runs the original game
in it with the SAME route our runtime plays from ILLBLEED_INPUT_SCRIPT, so a
spot can be compared side by side:

  python -I tools/oracle/d2_flycast_drive.py OUT --flycast <dir>/flycast.exe
      --gdi "<D2 disc 1>.gdi" --script tools/input_scripts/ROUTE.txt
      [--vmu CARD.bin] [--watch ADDR[:8|16|32|f][,...]] [--port N]
      [--timeout SECONDS] [--rend 0] [--poll 0.25] [--below-normal]

How (all through Flycast's GDB server; no desktop input, no host pad):
  * Flycast's config dir is the directory of flycast.exe: give it a private
    copy (its emu.cfg and data/vmu_save_A1.bin are rewritten here; --vmu is
    copied in, never written back).  It runs on a desktop of its own that
    is never shown (no window on the player's screen), OpenGL (Vulkan stalled
    on the hidden desktop), its stdout/stderr in OUT/flycast.log (started
    with no stdout it stalled), every SDL joystick backend off (it never sees
    or rumbles a real pad).  A free GDB port is picked per run.
  * Input: the game runs free.  At the first call of Shinobi's
    pdExecPeripheralServer (D2 0x8C09DAFE, signature-matched against
    Illbleed's 0x8C0D475E) a small SH-4 stub (d2_pad_stub.s) is written to an
    all-zero 4 KiB of RAM and the literal of the server's only call
    (0x8C0A10A4, used by `jsr @r3` at 0x8C0A0FCA) is pointed at it.  The stub
    calls the server, counts the call, stores TMU0's count, then overwrites
    the port-A PDS_PERIPHERAL (pdgPeripheral 0x8C4B50D4: on / off / press /
    release / triggers / stick, as Shinobi builds it) from a 256-entry table
    indexed by its call count.  Every --poll seconds the driver stops
    Flycast, reads the count and TMU0, steps the script and fills the table
    128 calls ahead (stopping at every call through a breakpoint ran at
    about one vblank a second).
  * Clock: vblanks are TMU0 ticks (TCOR 0xFFFFFFFF, its prescaler read from
    TCR0) over the ticks of one vblank.  The server runs once per game
    frame (2 to 12 vblanks in Flycast), so a press lands on the first call
    at or after its vblank and lasts while any of its vblanks are covered.
    Checked: the mode-mask changes of the boot are 124 and 173 vblanks
    apart in Flycast, 126 and 173 in ours.
  * The script format is our runtime's (runtime/src/input_script.h): presses
    (absolute / +relative, x= y= stick, L R triggers), wait, wait-mem8/16/32,
    wait-memf, poke, log, exit, include.  walk-to (Illbleed addresses) and
    savestate / loadstate / hash / bugreport / disc are not supported.
    Lines starting `#fc ` are comments to our runtime and commands here:
      #fc shots <count> [every]   dump the displayed picture (BMP) for the
                                  next <count> vblanks, every <every> (1)
      #fc ram <file>              dump main RAM (16 MiB) to OUT/<file>
      #fc watch <addr>[:size]     log the value whenever it changes
      #fc unwatch <addr>
  * --watch logs words at every change, "v=<vblank> <addr>=<value>", to
    OUT/watch.txt (and the script's log lines with the same vblank numbers
    to OUT/log.txt), for counting vblanks between game events.

Guest timing: Flycast's GDB build always interprets, ~4 cycles per
instruction (flycast_capture.py), so run our side with ILLBLEED_CPI=4 for a
matched comparison.  Device time (vblank, TMU) is real in both.
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import os
import re
import shutil
import socket
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from flycast_capture import Gdb  # noqa: E402

SERVER = 0x8C09DAFE         # pdExecPeripheralServer (D2 disc 1, USA)
CALL_POOL = 0x8C0A10A4      # the literal its one call (0x8C0A0FCA jsr @r3) loads
STUB_FALLBACK = [0x8C006000, 0x8C005000, 0x8C004000, 0x8C003000, 0x8C4B7000, 0x8C3B9000]
LOOKAHEAD = 128             # pad table entries written ahead at each poll (ring of 256)
TICKS_PER_VBLANK = 12.5e6 / 59.94
PER = 0x8C4B50D4            # pdgPeripheral[0]: port A's PDS_PERIPHERAL
TCNT0 = 0xFFD8000C
RAM_BASE, RAM_SIZE = 0x8C000000, 0x1000000

BUTTONS = {"C": 1 << 0, "B": 1 << 1, "A": 1 << 2, "START": 1 << 3, "UP": 1 << 4, "DOWN": 1 << 5,
           "LEFT": 1 << 6, "RIGHT": 1 << 7, "Z": 1 << 8, "Y": 1 << 9, "X": 1 << 10, "D": 1 << 11}
TR, TL = 1 << 16, 1 << 17   # Shinobi's digital trigger bits (PDD_DGT_TR / TL)

EMU_CFG = """[config]
Dynarec.Enabled = no
UseReios = yes
FastGDRomLoad = no
Dreamcast.Region = 1
Dreamcast.Broadcast = 0
Dreamcast.Language = 1
Dreamcast.Cable = 0
Dreamcast.AutoLoadState = no
Dreamcast.AutoSaveState = no
PerGameVmu = no
Debug.GDBEnabled = yes
Debug.GDBPort = {port}
Debug.GDBWaitForConnection = yes
UploadCrashLogs = no
pvr.rend = {rend}
rend.EmulateFramebuffer = yes
rend.Resolution = 480
rend.ThreadedRendering = no
rend.WideScreen = no
rend.vsync = no

[audio]
backend = null

[input]
device1 = 0
device1.1 = 1
device1.2 = 3
device2 = 10
device2.1 = 10
device2.2 = 10
device3 = 10
device3.1 = 10
device3.2 = 10
device4 = 10
device4.1 = 10
device4.2 = 10
"""


# ---------------------------------------------------------------- the script
def axis_byte(v):
    return max(0, min(255, int(round(128.0 + v * 128.0))))


def parse_buttons(t):
    b, lt, rt = 0, 0, 0
    if t in ("-", "none", "NONE"):
        return b, lt, rt
    for tok in t.split("+"):
        u = tok.upper()
        if u in BUTTONS:
            b |= BUTTONS[u]
        elif u == "L":
            lt = 255
        elif u == "R":
            rt = 255
        elif u in ("BACK", "RS"):
            pass                      # host-only buttons: never the game's
        else:
            raise ValueError(f"bad button {tok!r}")
    return b, lt, rt


def load_script(path, depth=0):
    out = []
    base = os.path.dirname(os.path.abspath(path))
    with open(path, encoding="utf-8") as f:
        for n, raw in enumerate(f, 1):
            line = raw.rstrip("\r\n")
            s = line.strip()
            if s.startswith("#fc "):
                out.append({"kind": "fc", "args": s[4:].split(), "line": n})
                continue
            s = s.split("#", 1)[0].strip()
            if not s:
                continue
            if s.startswith("include "):
                out += load_script(os.path.join(base, s.split(None, 1)[1].strip()), depth + 1)
                continue
            out.append(parse_item(s, n))
    return out


def parse_item(s, n):
    if s == "log" or s.startswith(("log ", "log\t")):
        return {"kind": "log", "text": s[3:].strip(), "line": n}
    tok = s.split()
    k = tok[0]
    if k == "wait":
        return {"kind": "wait", "time": int(tok[1], 0), "line": n}
    if k == "exit":
        return {"kind": "exit", "line": n}
    if k.startswith("poke"):
        sz = k[4:]
        it = {"kind": "poke", "addr": int(tok[1], 0), "line": n, "size": {"8": 1, "16": 2, "32": 4, "f": 4}[sz]}
        it["value"] = struct.unpack("<I", struct.pack("<f", float(tok[2])))[0] if sz == "f" else int(tok[2], 0)
        return it
    if k.startswith("wait-mem"):
        sz = k[8:]
        it = {"kind": "waitmem", "line": n, "isfloat": sz == "f", "size": {"8": 1, "16": 2, "32": 4, "": 4, "f": 4}[sz],
              "addr": int(tok[1], 0), "op": tok[2], "timeout": 0, "every": 0, "frames": 4,
              "pad": [0, 0, 0, 0x80, 0x80], "hx": False, "hy": False}
        it["value"] = (struct.unpack("<I", struct.pack("<f", float(tok[3])))[0] if it["isfloat"]
                       else int(tok[3], 0))
        for i, t in enumerate(tok[4:]):
            if "=" not in t:
                it["timeout"] = int(t, 0)
                continue
            key, val = t.split("=", 1)
            if key == "press":
                b, lt, rt = parse_buttons(val)
                it["pad"][0:3] = [b, lt, rt]
            elif key == "every":
                it["every"] = int(val, 0)
            elif key == "frames":
                it["frames"] = int(val, 0)
            elif key == "x":
                it["pad"][3], it["hx"] = axis_byte(float(val)), True
            elif key == "y":
                it["pad"][4], it["hy"] = axis_byte(float(val)), True
        return it
    if k in ("walk-to", "savestate", "loadstate", "hash", "bugreport", "tray-open", "disc", "dump-ram"):
        raise ValueError(f"line {n}: {k} is not supported in Flycast")
    rel = k.startswith("+")
    it = {"kind": "press", "line": n, "rel": rel, "time": int(k[1:] if rel else k, 0), "frames": 4,
          "pad": [0, 0, 0, 0x80, 0x80], "hx": False, "hy": False}
    b, lt, rt = parse_buttons(tok[1])
    it["pad"][0:3] = [b, lt, rt]
    for t in tok[2:]:
        if "=" not in t:
            it["frames"] = int(t, 0)
            continue
        key, val = t.split("=", 1)
        if key == "x":
            it["pad"][3], it["hx"] = axis_byte(float(val)), True
        elif key == "y":
            it["pad"][4], it["hy"] = axis_byte(float(val)), True
        elif key == "lt":
            it["pad"][1] = int(val, 0)
        elif key == "rt":
            it["pad"][2] = int(val, 0)
        # keys= mouse= wheel= rstick=: host-only, ignored
    return it


def cmp(op, a, b, isfloat):
    if isfloat:
        a = struct.unpack("<f", struct.pack("<I", a))[0]
        b = struct.unpack("<f", struct.pack("<I", b))[0]
    return {"==": a == b, "!=": a != b, "<": a < b, "<=": a <= b, ">": a > b, ">=": a >= b}.get(op, None) \
        if op != "&" else bool(a & b)


class Script:
    """runtime/src/input_script.c ins_step, ported (the items above)"""

    def __init__(self, items, read, log, fc):
        self.items, self.read, self.log, self.fc = items, read, log, fc
        self.next, self.base, self.last_end = 0, 0, 0
        self.wait_since, self.wait_next = 0, 0
        self.act = []
        self.done = self.failed = self.exit = False

    def clone(self, quiet=False):
        c = Script.__new__(Script)
        c.__dict__.update(self.__dict__)
        c.act = list(self.act)
        if quiet:
            c.log = lambda v, text: None
            c.fc = lambda v, a: None
        return c

    def activate(self, end, it):
        self.act.append((end, it["pad"], it["hx"], it["hy"]))
        self.act = self.act[-16:]
        self.last_end = end

    def step(self, v):
        while self.next < len(self.items):
            it = self.items[self.next]
            k = it["kind"]
            if k not in ("press", "wait") and self.base > v:
                break
            if k == "press":
                t = (self.last_end if it["rel"] else self.base) + it["time"]
                if t > v:
                    break
                self.activate(t + it["frames"], it)
            elif k == "wait":
                self.base = self.last_end = self.last_end + it["time"]
            elif k == "waitmem":
                val = self.read(it["addr"], it["size"])
                if not cmp(it["op"], val, it["value"], it["isfloat"]):
                    if not self.wait_since:
                        self.wait_since, self.wait_next = v + 1, v
                    if it["every"] and v >= self.wait_next:
                        self.activate(v + it["frames"], it)
                        self.wait_next = v + it["every"]
                    if it["timeout"] and v + 1 - self.wait_since >= it["timeout"]:
                        self.log(v, f"line {it['line']}: wait-mem 0x{it['addr']:08X} {it['op']} 0x{it['value']:X} "
                                    f"timed out (value 0x{val:X}); script stopped")
                        self.failed = self.done = True
                        self.act = []
                        return None
                    break
                self.log(v, f"line {it['line']}: wait-mem 0x{it['addr']:08X} {it['op']} 0x{it['value']:X} "
                            f"satisfied (0x{val:X})")
                self.wait_since = 0
                self.base = self.last_end = v
            elif k == "log":
                self.log(v, it["text"])
            elif k == "poke":
                self.fc(v, ["poke", it["addr"], it["size"], it["value"]])
            elif k == "fc":
                self.fc(v, it["args"])
            elif k == "exit":
                self.log(v, "exit")
                self.exit = self.done = True
                return None
            self.next += 1
        self.act = [a for a in self.act if a[0] > v]
        pad = [0, 0, 0, 0x80, 0x80]
        for _, p, hx, hy in self.act:
            pad[0] |= p[0]
            pad[1] = max(pad[1], p[1])
            pad[2] = max(pad[2], p[2])
            if hx:
                pad[3] = p[3]
            if hy:
                pad[4] = p[4]
        if self.next >= len(self.items) and not self.act:
            self.done = True
        return pad


def STUB_IMAGE(stub, mb):
    """tools/oracle/d2_pad_stub.s assembled for these addresses"""
    here = os.path.dirname(os.path.abspath(__file__))
    sys.path.insert(0, os.path.join(os.path.dirname(here), "dc_timing_probe"))
    import sh4asm
    a = sh4asm.Assembler(defines={"STUB": stub, "MB": mb, "SERVER": SERVER, "PER": PER})
    img, _ = a.assemble(os.path.join(here, "d2_pad_stub.s"))
    return bytes(img)


# ---------------------------------------------------------------- Flycast
class FastGdb(Gdb):
    """Flycast's server drops some replies (flycast_capture.Gdb.cmd re-requests
    them); with one stop per vblank a 5 s wait per lost reply dominated the
    run, so small replies are re-requested after 0.4 s"""

    def cmd(self, data, timeout=None, retries=30):
        if timeout is None:
            big = data[0] == "m" and int(data[1:].split(",")[1], 16) > 0x1000
            timeout = 5.0 if big else 1.0
        return super().cmd(data, timeout=timeout, retries=retries)


class STARTUPINFOW(ctypes.Structure):
    _fields_ = [("cb", wt.DWORD), ("lpReserved", wt.LPWSTR), ("lpDesktop", wt.LPWSTR), ("lpTitle", wt.LPWSTR),
                ("dwX", wt.DWORD), ("dwY", wt.DWORD), ("dwXSize", wt.DWORD), ("dwYSize", wt.DWORD),
                ("dwXCountChars", wt.DWORD), ("dwYCountChars", wt.DWORD), ("dwFillAttribute", wt.DWORD),
                ("dwFlags", wt.DWORD), ("wShowWindow", wt.WORD), ("cbReserved2", wt.WORD),
                ("lpReserved2", ctypes.c_void_p), ("hStdInput", wt.HANDLE), ("hStdOutput", wt.HANDLE),
                ("hStdError", wt.HANDLE)]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [("hProcess", wt.HANDLE), ("hThread", wt.HANDLE), ("dwProcessId", wt.DWORD),
                ("dwThreadId", wt.DWORD)]


def start_hidden(exe, args, cwd, log_path, priority=0x20):
    """CreateProcess on a desktop of its own that is never switched to: no
    window on the player's screen, no focus taken, no desktop input.  Its
    stdout / stderr go to log_path (started with none, Flycast stalled)."""
    import msvcrt
    u = ctypes.WinDLL("user32", use_last_error=True)
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    u.CreateDesktopW.restype = wt.HANDLE
    name = f"d2_flycast_{os.getpid()}"
    hdesk = u.CreateDesktopW(name, None, None, 0, 0x01FF | 0x000F0000, None)
    if not hdesk:
        raise OSError(f"CreateDesktop failed ({ctypes.get_last_error()})")
    si = STARTUPINFOW()
    si.cb = ctypes.sizeof(si)
    si.lpDesktop = name
    logf = open(log_path, "wb")
    h = msvcrt.get_osfhandle(logf.fileno())
    os.set_handle_inheritable(h, True)
    si.dwFlags = 1 | 0x100  # STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES
    si.wShowWindow = 7      # SW_SHOWMINNOACTIVE
    si.hStdInput = None
    si.hStdOutput = si.hStdError = h
    pi = PROCESS_INFORMATION()
    cmd = " ".join(f'"{a}"' for a in [exe] + args)
    ok = k.CreateProcessW(None, ctypes.create_unicode_buffer(cmd), None, None, True,
                          priority, None, cwd, ctypes.byref(si), ctypes.byref(pi))
    logf.close()
    if not ok:
        raise OSError(f"CreateProcess failed ({ctypes.get_last_error()})")
    return pi, hdesk


def kill(pi, hdesk):
    k = ctypes.WinDLL("kernel32")
    k.TerminateProcess(pi.hProcess, 1)
    k.WaitForSingleObject(pi.hProcess, 5000)
    k.CloseHandle(pi.hProcess)
    k.CloseHandle(pi.hThread)
    ctypes.WinDLL("user32").CloseDesktop(hdesk)


def bmp(path, w, h, rows):
    stride = (w * 3 + 3) & ~3
    data = bytearray()
    for r in reversed(rows):
        row = bytearray(len(r))
        row[0::3], row[1::3], row[2::3] = r[2::3], r[1::3], r[0::3]
        data += row + b"\0" * (stride - w * 3)
    hdr = b"BM" + struct.pack("<IHHI", 54 + len(data), 0, 0, 54)
    hdr += struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(data), 2835, 2835, 0, 0)
    with open(path, "wb") as f:
        f.write(hdr + data)


def grab_frame(g, w32, path):
    """the scanned-out framebuffer from VRAM (rend.EmulateFramebuffer=yes)"""
    sof = w32(0xA05F8050) & 0xFFFFFC
    ctrl = w32(0xA05F8044)
    size = w32(0xA05F805C)
    fw = (size & 0x3FF) + 1          # 32-bit words per line
    fh = ((size >> 10) & 0x3FF) + 1
    depth = (ctrl >> 2) & 3
    bpp = {0: 2, 1: 2, 2: 3, 3: 4}[depth]
    width = fw * 4 // bpp
    modulus = (size >> 20) & 0x3FF
    line = (fw + modulus - 1) * 4
    raw = g.read(0xA5000000 + sof, line * fh, 0x8000)
    rows = []
    for y in range(fh):
        b = raw[y * line:y * line + width * bpp]
        if bpp == 2:
            v = struct.unpack(f"<{width}H", b)
            row = bytearray(width * 3)
            if depth == 1:
                row[0::3] = bytes(((p >> 11) << 3) & 0xFF for p in v)
                row[1::3] = bytes(((p >> 5) & 63) << 2 for p in v)
            else:
                row[0::3] = bytes(((p >> 10) & 31) << 3 for p in v)
                row[1::3] = bytes(((p >> 5) & 31) << 3 for p in v)
            row[2::3] = bytes((p & 31) << 3 for p in v)
        elif bpp == 4:
            row = bytearray(width * 3)
            row[0::3], row[1::3], row[2::3] = b[2::4], b[1::4], b[0::4]
        else:
            row = bytearray(width * 3)
            row[0::3], row[1::3], row[2::3] = b[2::3], b[1::3], b[0::3]
        rows.append(bytes(row))
    # interlaced / line-doubled modes keep half the lines: scale y to 480
    bmp(path, width, fh, rows)
    return width, fh


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--flycast", default=os.environ.get("ILLBLEED_FLYCAST", ""))
    ap.add_argument("--gdi", default=os.environ.get("ILLBLEED_GDI", ""))
    ap.add_argument("--script", required=True)
    ap.add_argument("--vmu", help="a COPY of a 128 KiB VMU image for A1 (copied again into Flycast's dir)")
    ap.add_argument("--watch", default="", help="ADDR[:8|16|32|f],... logged at every change")
    ap.add_argument("--port", type=int, default=0,
                    help="Flycast's GDB port (default: a free one; reusing the last run's port right after "
                         "it was killed sometimes left Flycast without its server)")
    ap.add_argument("--timeout", type=float, default=7200)
    ap.add_argument("--rend", default="0", help="Flycast pvr.rend (0 = OpenGL; Vulkan stalled on the hidden desktop)")
    ap.add_argument("--poll", type=float, default=0.25,
                    help="host seconds the game runs between the driver's polls")
    ap.add_argument("--stub-addr", type=lambda s: int(s, 0), default=0x8C007000,
                    help="4 KiB of guest RAM the game leaves alone (all zero on the card route in ours and in "
                         "Flycast's reios boot) for the pad stub (+0x100: its mailbox)")
    ap.add_argument("--below-normal", action="store_true",
                    help="run Flycast Below Normal (on a busy machine it then got almost no CPU)")
    ap.add_argument("--keep", action="store_true", help="leave Flycast running (paused) at the end")
    args = ap.parse_args()
    if not args.flycast or not args.gdi:
        ap.error("--flycast and --gdi (or ILLBLEED_FLYCAST / ILLBLEED_GDI) are required")
    items = load_script(args.script)
    if not args.port:
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            args.port = s.getsockname()[1]
    os.makedirs(args.out, exist_ok=True)
    fly_dir = os.path.dirname(os.path.abspath(args.flycast))
    with open(os.path.join(fly_dir, "emu.cfg"), "w", newline="\n") as f:
        f.write(EMU_CFG.format(port=args.port, rend=args.rend))
    data = os.path.join(fly_dir, "data")
    os.makedirs(data, exist_ok=True)
    for nm in ("vmu_save_A1.bin", "vmu_save_A2.bin"):
        p = os.path.join(data, nm)
        if os.path.exists(p):
            os.remove(p)
    if args.vmu:
        if os.path.getsize(args.vmu) != 128 * 1024:
            sys.exit(f"{args.vmu}: not a 128 KiB VMU image")
        shutil.copyfile(args.vmu, os.path.join(data, "vmu_save_A1.bin"))

    # Flycast must never see (or rumble) the player's controller
    for k in ("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "SDL_XINPUT_ENABLED", "SDL_JOYSTICK_HIDAPI",
              "SDL_JOYSTICK_RAWINPUT", "SDL_JOYSTICK_WGI", "SDL_DIRECTINPUT_ENABLED", "SDL_JOYSTICK_VIRTUAL"):
        os.environ[k] = "0"
    os.environ["SDL_HAPTIC_DISABLED"] = "1"

    logf = open(os.path.join(args.out, "log.txt"), "w")
    watchf = open(os.path.join(args.out, "watch.txt"), "w")
    t0 = time.time()

    def log(v, text):
        line = f"[fly] vblank {v}: {text}"
        print(f"[{time.time() - t0:6.0f}s] {line}", flush=True)
        logf.write(line + "\n")
        logf.flush()

    flog = os.path.abspath(os.path.join(args.out, "flycast.log"))
    pi, hdesk = start_hidden(os.path.abspath(args.flycast), [os.path.abspath(args.gdi)], fly_dir, flog,
                             0x4000 if args.below_normal else 0x20)
    fly_pid = pi.dwProcessId
    print(f"flycast pid {fly_pid}", flush=True)
    with open(os.path.join(args.out, "flycast_pid.txt"), "w") as f:
        f.write(f"{fly_pid}\n")
    try:
        for attempt in range(10):     # a busy machine can take minutes to start it
            try:
                g = FastGdb(args.port, timeout=60)
                break
            except OSError:
                if attempt == 9:
                    raise
        # small packets back to back: without this, Nagle's algorithm holds
        # each one for the last one's (delayed) ack
        g.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        g.cmd("?")
        r = g.regs()
        for _ in range(10):
            if r["pc"] != 0xA0000000:
                break
            g._send("s")
            g._packet()
            time.sleep(0.2)
            r = g.regs()
        print(f"boot pc={r['pc']:08X}", flush=True)

        def rd(a, n):
            h = g.cmd(f"m{a:x},{n:x}")
            return bytes.fromhex(h)

        def w32(a):
            return int.from_bytes(rd(a, 4), "little")

        def read(a, size):
            return int.from_bytes(rd(a, size), "little")

        watches = {}
        for spec in filter(None, args.watch.split(",")):
            a, _, sz = spec.partition(":")
            watches[int(a, 0)] = [sz or "32", None]
        shots = {"until": 0}
        cache = {}

        def read_cached(a, size):
            """guest memory as of this poll (the game is stopped while the
            script is stepped, so one read per address and poll)"""
            if (a, size) not in cache:
                cache[(a, size)] = read(a, size)
            return cache[(a, size)]

        def fc(v, a):
            if a[0] == "poke":
                addr, size, val = a[1], a[2], a[3]
                g.cmd(f"M{addr:x},{size:x}:{val.to_bytes(size, 'little').hex()}")
                log(v, f"poke 0x{addr:08X} = 0x{val:X}")
            elif a[0] == "shots":
                shots["until"] = v + int(a[1], 0)
                log(v, f"shots for {a[1]} calls (one per poll)")
            elif a[0] == "ram":
                with open(os.path.join(args.out, a[1]), "wb") as f:
                    f.write(g.read(RAM_BASE, RAM_SIZE, 0x8000))
                log(v, f"RAM -> {a[1]}")
            elif a[0] == "watch":
                ad, _, sz = a[1].partition(":")
                watches[int(ad, 0)] = [sz or "32", None]
            elif a[0] == "unwatch":
                watches.pop(int(a[1], 0), None)
            else:
                log(v, f"unknown #fc command {a}")

        # the pad stub (d2_pad_stub.s) and its mailbox, and the game's call
        # through the literal pool pointed at it, installed at the server's
        # first call (the game has set up its RAM by then)
        assert g.cmd(f"Z0,{SERVER:x},2") == "OK"
        g.cont({SERVER & 0x1FFFFFFF}, poll=5.0)
        g.cmd(f"z0,{SERVER:x},2")
        print(f"[{time.time() - t0:6.0f}s] first pdExecPeripheralServer call: stub installed", flush=True)
        for stub in [args.stub_addr] + STUB_FALLBACK:
            if not any(rd(stub, 0x1000)):
                break
            print(f"0x{stub:08X}..+0x1000 is not all zero here", flush=True)
        else:
            sys.exit("no free 4 KiB for the pad stub: pass --stub-addr")
        mb = stub + 0x100
        print(f"pad stub at 0x{stub:08X}", flush=True)
        g.cmd(f"M{stub:x},{len(STUB_IMAGE(stub, mb)):x}:{STUB_IMAGE(stub, mb).hex()}")
        g.cmd(f"M{mb:x},10:{struct.pack('<IIII', 0, 1, 0, 0).hex()}")
        idle_entry = struct.pack("<IHHhh", 0, 0, 0, 0, 0)
        for k in range(0, 256, 64):
            g.cmd(f"M{mb + 0x10 + 12 * k:x},{12 * 64:x}:{(idle_entry * 64).hex()}")
        if w32(CALL_POOL) != SERVER:
            sys.exit(f"0x{CALL_POOL:08X} does not hold pdExecPeripheralServer: another disc or version?")
        g.cmd(f"M{CALL_POOL:x},4:{struct.pack('<I', stub).hex()}")

        # the clock: TMU0 (Shinobi's syTmr) counts down at Pphi / 4..1024;
        # vblanks = ticks / (ticks per 59.94 Hz field).  The game polls the
        # pad once per game frame (2-3 vblanks in Flycast's interpreter), so
        # the script is stepped in vblanks and each future call gets the pad
        # of the vblank it is expected at (the recent vblanks-per-call rate).
        tcor = w32(0xFFD80008)
        tpsc = read(0xFFD80010, 2) & 7
        ticks_per_vblank = 50e6 / [4, 16, 64, 256, 1024, 1, 1, 1][tpsc] / 59.94
        print(f"TMU0: TCOR 0x{tcor:X}, Pphi/{[4, 16, 64, 256, 1024, 1, 1, 1][tpsc]}", flush=True)
        sc = Script(items, read_cached, log, fc)
        v = 0                 # the vblank the script has been stepped to
        start = None          # (calls, TMU0) at the first poll
        prev = None
        rate = 2.0            # vblanks per call, recent
        last_rate_log = 0
        rc = 0
        while time.time() - t0 < args.timeout:
            g._send("c")
            time.sleep(args.poll)
            for _ in range(10):   # the stop can be slow on a busy machine, and its reply lost
                g.s.sendall(b"\x03")
                try:
                    g.s.settimeout(3.0)
                    g._packet()
                    break
                except (socket.timeout, TimeoutError):
                    pass
            g._drain(0.05)
            calls, _, _, tmu = struct.unpack("<IIII", rd(mb, 16))
            cache.clear()
            if not calls:
                continue
            if start is None:
                start = prev = (calls, tmu)
            ticks = (start[1] - tmu) % (tcor + 1) if tcor != 0xFFFFFFFF else (start[1] - tmu) & 0xFFFFFFFF
            vnow = int(ticks / ticks_per_vblank) + 1
            if calls - prev[0] >= 8:
                dv = ((prev[1] - tmu) & 0xFFFFFFFF) / ticks_per_vblank
                rate = 0.5 * rate + 0.5 * dv / (calls - prev[0])
                prev = (calls, tmu)
            if calls - last_rate_log >= 300:
                last_rate_log = calls
                print(f"[{time.time() - t0:6.0f}s] vblank {vnow} (call {calls}, {rate:.2f} vblanks a call, "
                      f"{g.retries} retries)", flush=True)
            for a, wv in watches.items():
                sz = wv[0]
                val = read_cached(a, {"8": 1, "16": 2, "32": 4, "f": 4}[sz])
                if val != wv[1]:
                    shown = (f"{struct.unpack('<f', struct.pack('<I', val))[0]:g}" if sz == "f" else f"0x{val:X}")
                    watchf.write(f"v={vnow} call={calls} {a:08X}={shown}\n")
                    watchf.flush()
                    wv[1] = val
            # the script up to now (memory as read at this poll)
            while v < vnow and not sc.done:
                v += 1
                sc.step(v)
            if sc.done:
                break
            if shots["until"] > v:
                grab_frame(g, w32, os.path.join(args.out, f"fly_{v:06d}.bmp"))
            # the pads of the next calls, as the script would play them if
            # nothing it waits on changes before the next poll
            sim = sc.clone(quiet=True)
            pads, u = [], v
            for k in range(1, LOOKAHEAD + 1):
                target = vnow + int(round(k * rate))
                p, held = [0, 0, 0, 0x80, 0x80], 0
                while u < target:
                    u += 1
                    p = sim.step(u) or [0, 0, 0, 0x80, 0x80]
                    held |= p[0]      # a press shorter than a call still reaches it
                    if sim.done:
                        break
                on = held | (TL if p[1] >= 0x80 else 0) | (TR if p[2] >= 0x80 else 0)
                pads.append(struct.pack("<IHHhh", on, p[2], p[1], p[3] - 128, p[4] - 128))
            first = calls + 1
            for i in range(0, LOOKAHEAD, 32):        # wrap-safe chunks of the ring
                k = (first + i) & 255
                n = min(32, 256 - k)
                blob = b"".join(pads[i:i + n])
                g.cmd(f"M{mb + 0x10 + 12 * k:x},{len(blob):x}:{blob.hex()}")
                if n < 32:
                    blob = b"".join(pads[i + n:i + 32])
                    g.cmd(f"M{mb + 0x10:x},{len(blob):x}:{blob.hex()}")
        else:
            log(v, "driver timeout")
            rc = 2
        if sc.failed:
            rc = 1
        log(v, f"done ({g.retries} retries, {time.time() - t0:.0f}s)")
    finally:
        if not args.keep:
            kill(pi, hdesk)
    sys.exit(rc)


if __name__ == "__main__":
    main()
