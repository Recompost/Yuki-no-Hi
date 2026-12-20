#!/usr/bin/env python3
"""Run probe disc 2 in Flycast, invisibly, and print its pages.

Original work, MIT licence (part of illbleed-recomp).  Flycast (GPL) is only
run as a separate program, never copied or linked.

  python -I tools/dc_timing_probe/flycast_run2.py <disc.gdi> <out_dir>
        [--flycast EXE] [--port N] [--timeout S] [--sym probe2.sym]

--flycast defaults to $ILLBLEED_FLYCAST (the GDB-enabled flycast.exe that
tools/oracle/flycast_capture.py describes); one of the two is required.

Flycast is started on a separate, never-shown Windows desktop (CreateDesktop
+ STARTUPINFO.lpDesktop), at below-normal priority, so no window appears on
the user's screen.  Settings are passed as -config overrides (AICA DSP on, VGA, interpreter,
null audio), so emu.cfg is not rewritten; GDB (enabled, waiting for a
connection, port) comes from the existing emu.cfg, because overriding the
GDB options on the command line stops its GDB server from starting.
A breakpoint on all_done (from the .sym file) stops it when every test has
run; the TEXT pages and RES block are then read over GDB and written to
<out_dir>/flycast_pages.txt and flycast_res.bin.  If the disc halts on its
exception screen instead, the DIAG_SAVE block is printed.
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "tools", "oracle"))
from flycast_capture import Gdb  # noqa: E402

DEFAULT_FLYCAST = os.environ.get("ILLBLEED_FLYCAST", "")   # no machine-specific default: --flycast or this
INFO = 0x8C0BFF00
DIAG_SAVE = 0x8C0BFE00
CONFIG = [
    "config:Dynarec.Enabled=no",
    "config:UseReios=yes",
    "config:FastGDRomLoad=yes",
    "config:Dreamcast.Cable=0",
    "config:Dreamcast.Region=1",
    "config:Dreamcast.Broadcast=0",
    "config:Dreamcast.AutoLoadState=no",
    "config:Dreamcast.AutoSaveState=no",
    "config:UploadCrashLogs=no",
    "config:aica.DSPEnabled=yes",
    "audio:backend=null",
]

BELOW_NORMAL_PRIORITY_CLASS = 0x00004000
DESKTOP_ALL = 0x01FF | 0x000F0000


class STARTUPINFOW(ctypes.Structure):
    _fields_ = [("cb", wt.DWORD), ("lpReserved", wt.LPWSTR), ("lpDesktop", wt.LPWSTR),
                ("lpTitle", wt.LPWSTR), ("dwX", wt.DWORD), ("dwY", wt.DWORD),
                ("dwXSize", wt.DWORD), ("dwYSize", wt.DWORD), ("dwXCountChars", wt.DWORD),
                ("dwYCountChars", wt.DWORD), ("dwFillAttribute", wt.DWORD), ("dwFlags", wt.DWORD),
                ("wShowWindow", wt.WORD), ("cbReserved2", wt.WORD), ("lpReserved2", ctypes.c_void_p),
                ("hStdInput", wt.HANDLE), ("hStdOutput", wt.HANDLE), ("hStdError", wt.HANDLE)]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [("hProcess", wt.HANDLE), ("hThread", wt.HANDLE),
                ("dwProcessId", wt.DWORD), ("dwThreadId", wt.DWORD)]


def start_hidden(exe, args, cwd):
    """CreateProcess on a new desktop that is never switched to"""
    u = ctypes.WinDLL("user32", use_last_error=True)
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    u.CreateDesktopW.restype = wt.HANDLE
    name = f"irp_probe2_{os.getpid()}"
    hdesk = u.CreateDesktopW(name, None, None, 0, DESKTOP_ALL, None)
    if not hdesk:
        raise OSError(f"CreateDesktop failed ({ctypes.get_last_error()})")
    si = STARTUPINFOW()
    si.cb = ctypes.sizeof(si)
    si.lpDesktop = name
    si.dwFlags = 1          # STARTF_USESHOWWINDOW
    si.wShowWindow = 7      # SW_SHOWMINNOACTIVE (belt and braces)
    pi = PROCESS_INFORMATION()
    cmd = " ".join(f'"{a}"' for a in [exe] + args)
    ok = k.CreateProcessW(None, ctypes.create_unicode_buffer(cmd), None, None, False,
                          BELOW_NORMAL_PRIORITY_CLASS, None, cwd, ctypes.byref(si), ctypes.byref(pi))
    if not ok:
        raise OSError(f"CreateProcess failed ({ctypes.get_last_error()})")
    return pi, hdesk


def kill(pi):
    k = ctypes.WinDLL("kernel32")
    k.TerminateProcess(pi.hProcess, 1)
    k.WaitForSingleObject(pi.hProcess, 5000)
    k.CloseHandle(pi.hProcess)
    k.CloseHandle(pi.hThread)


def emu_cfg_port(fly_dir):
    """the GDB port: a -config override of Debug.GDBPort stops Flycast's GDB
    server from starting at all, so the port comes from emu.cfg (read only)"""
    port = 9999
    try:
        for line in open(os.path.join(fly_dir, "emu.cfg")):
            k, _, v = line.partition("=")
            if k.strip() == "Debug.GDBPort":
                port = int(v)
    except OSError:
        pass
    return port


def pages_text(g):
    hdr = g.read(INFO, 64)
    w = lambda o: int.from_bytes(hdr[o:o + 4], "little")  # noqa: E731
    npages, text = w(44), w(48)
    raw = g.read(text, npages * 25 * 44)
    out = []
    for p in range(npages):
        out.append(f"---- page {p + 1} ----")
        for r in range(25):
            b = raw[(p * 25 + r) * 44:(p * 25 + r) * 44 + 40]
            if b[0] == 0:
                continue
            out.append(b.split(b"\0")[0].decode("latin-1").rstrip())
    return hdr, "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("gdi")
    ap.add_argument("out")
    ap.add_argument("--flycast", default=DEFAULT_FLYCAST)
    ap.add_argument("--port", type=int, help="GDB port (default: Debug.GDBPort from Flycast's emu.cfg)")
    ap.add_argument("--timeout", type=float, default=900)
    ap.add_argument("--sym", help="probe2.sym (default: next to the .gdi's build)")
    args = ap.parse_args()
    if not args.flycast:
        ap.error("pass --flycast <flycast.exe> or set ILLBLEED_FLYCAST")
    os.makedirs(args.out, exist_ok=True)
    sym = args.sym
    if not sym:
        d = os.path.dirname(os.path.abspath(args.gdi))
        for cand in (os.path.join(d, "..", "..", "probe2.sym"), os.path.join(d, "probe2.sym")):
            if os.path.exists(cand):
                sym = cand
    syms = {}
    for line in open(sym):  # noqa: SIM115
        a, n = line.split()
        syms[n] = int(a, 16)
    stop_at = syms["all_done"]
    exc_halt = syms.get("de_halt")

    fly = os.path.abspath(args.flycast)
    cfg = []
    for c in CONFIG:
        cfg += ["-config", c]
    port = args.port or emu_cfg_port(os.path.dirname(fly))
    pi, hdesk = start_hidden(fly, cfg + [os.path.abspath(args.gdi)], os.path.dirname(fly))
    t0 = time.time()
    try:
        g = Gdb(port, timeout=60)
        g.cmd("?")
        armed = {stop_at & 0x1FFFFFFF}
        print(g.cmd(f"Z0,{stop_at:x},2"))
        if exc_halt:
            print(g.cmd(f"Z0,{exc_halt:x},2"))
            armed.add(exc_halt & 0x1FFFFFFF)
        g.s.settimeout(args.timeout)
        rep = g.cont(armed, poll=5.0)
        pc = g.regs()["pc"]
        print(f"stopped ({rep}) at pc {pc:08X} after {time.time() - t0:.1f} s")
        if (pc & 0x1FFFFFFF) != (stop_at & 0x1FFFFFFF):
            d = g.read(DIAG_SAVE, 0x100)
            print("not at all_done; DIAG_SAVE:", d[:64].hex())
        hdr, text = pages_text(g)
        with open(os.path.join(args.out, "flycast_pages.txt"), "w") as f:
            f.write(text)
        with open(os.path.join(args.out, "flycast_res.bin"), "wb") as f:
            f.write(g.read(0x8C0D0000, 0x1000))
        sys.stdout.write(text)
        return 0 if (pc & 0x1FFFFFFF) == (stop_at & 0x1FFFFFFF) else 1
    finally:
        kill(pi)
        ctypes.WinDLL("user32").CloseDesktop(hdesk)


if __name__ == "__main__":
    sys.exit(main())
