#!/usr/bin/env python3
"""Run probe disc 6 in Flycast, invisibly, and save its result payload.

Original work, MIT licence (part of the game repository).  Flycast (GPL) is only run as a
separate program, never copied or linked: a black-box second opinion.

  python -I tools/dc_timing_probe/flycast_run6.py <disc.gdi> <out_dir>
        [--flycast EXE] [--port N] [--timeout S] [--sym probe6.sym]

As flycast_run2.py (hidden desktop, below-normal priority, -config
overrides, GDB port from emu.cfg), plus: SDL's joystick back ends are all
turned off in Flycast's environment (it must never see the owner's
controllers), and the framebuffer options that make Flycast write each
render to VRAM (rend.EmulateFramebuffer, rend.RenderToTextureBuffer), which
the disc hashes.  A breakpoint on all_done (normal and AUTO builds) or
dbg_halt (DEBUG_DUMP builds) stops it; the raw payload (INFO +88 / +92) is
written to <out_dir>/raw.bin, the same layout as the harness's raw.bin and
the QR pages' contents: compare with qr_decode6.py --raw / --flycast.
If the disc stops on its exception screen instead, DIAG_SAVE is printed.

Flycast runs with its HLE BIOS (UseReios), so case 0 (the PVR registers at
boot) is the HLE BIOS's state there, not a real boot ROM's.
"""
import argparse
import ctypes
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from flycast_run2 import CONFIG, Gdb, emu_cfg_port, kill, start_hidden  # noqa: E402

INFO = 0x8C0BFF00
DIAG_SAVE = 0x8C0BFE00
CONFIG6 = CONFIG + [
    "config:rend.EmulateFramebuffer=yes",
    "config:rend.RenderToTextureBuffer=yes",
    "config:rend.ThreadedRendering=no",
    "config:rend.Resolution=480",
]
SDL_OFF = {
    "SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS": "0", "SDL_XINPUT_ENABLED": "0", "SDL_JOYSTICK_HIDAPI": "0",
    "SDL_JOYSTICK_RAWINPUT": "0", "SDL_JOYSTICK_WGI": "0", "SDL_DIRECTINPUT_ENABLED": "0",
    "SDL_JOYSTICK_VIRTUAL": "0",
}


def run_until(g, armed, deadline, poll=5.0):
    """as Gdb.cont, plus progress (INFO +116, the case running) and a
    deadline: -> the stop reply, or None at the deadline"""
    import socket
    g._send("c")
    last = None
    while time.time() < deadline:
        g.s.settimeout(poll)
        try:
            return g._packet()
        except (socket.timeout, TimeoutError):
            pass
        pc1 = g.regs()["pc"]
        if (pc1 & 0x1FFFFFFF) in armed:
            time.sleep(0.05)
            if g.regs()["pc"] == pc1:
                return "S05 (stop reply lost)"
        if g.read(INFO, 4) == b"DONE":      # (a breakpoint can be missed; the payload is final)
            return "INFO DONE"
        case = int.from_bytes(g.read(INFO + 116, 4), "little")
        if case != last:
            print(f"  case {case} (pc {pc1:08X})", flush=True)
            last = case
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("gdi")
    ap.add_argument("out")
    ap.add_argument("--flycast", default=os.environ.get("ILLBLEED_FLYCAST", ""))
    ap.add_argument("--port", type=int)
    ap.add_argument("--timeout", type=float, default=900)
    ap.add_argument("--sym", help="probe6.sym (default: two folders above the .gdi)")
    args = ap.parse_args()
    if not args.flycast:
        ap.error("pass --flycast <flycast.exe> or set ILLBLEED_FLYCAST")
    os.makedirs(args.out, exist_ok=True)
    sym = args.sym or os.path.join(os.path.dirname(os.path.abspath(args.gdi)), "..", "..", "probe6.sym")
    syms = {}
    for line in open(sym):  # noqa: SIM115
        a, n = line.split()
        syms[n] = int(a, 16)
    stops = [syms["all_done"], syms["dbg_halt"]]
    exc_halt = syms.get("de_halt")
    os.environ.update(SDL_OFF)          # inherited by Flycast
    fly = os.path.abspath(args.flycast)
    cfg = []
    for c in CONFIG6:
        cfg += ["-config", c]
    port = args.port or emu_cfg_port(os.path.dirname(fly))
    pi, hdesk = start_hidden(fly, cfg + [os.path.abspath(args.gdi)], os.path.dirname(fly))
    print(f"flycast pid {pi.dwProcessId}")
    t0 = time.time()
    try:
        g = Gdb(port, timeout=60)
        g.cmd("?")
        armed = set()
        for s in stops + ([exc_halt] if exc_halt else []):
            g.cmd(f"Z0,{s:x},2")
            armed.add(s & 0x1FFFFFFF)
        rep = run_until(g, armed, t0 + args.timeout)
        pc = g.regs()["pc"]
        if rep is None:
            info = g.read(INFO + 112, 8)
            print(f"TIMEOUT after {args.timeout:.0f} s: pc {pc:08X}, case "
                  f"{int.from_bytes(info[4:8], 'little')} running")
            return 1
        print(f"stopped ({rep}) at pc {pc:08X} after {time.time() - t0:.1f} s")
        if rep != "INFO DONE" and (pc & 0x1FFFFFFF) not in {s & 0x1FFFFFFF for s in stops}:
            d = g.read(DIAG_SAVE, 64)
            nm = ["VEC", "EXPEVT", "INTEVT", "TEA", "SPC", "SSR", "PR", "R15"]
            print("EXCEPTION: " + " ".join(f"{n}={int.from_bytes(d[4 * k:4 * k + 4], 'little'):08X}"
                                           for k, n in enumerate(nm)))
            info = g.read(INFO + 112, 8)
            print(f"case {int.from_bytes(info[4:8], 'little')}")
            return 1
        hdr = g.read(INFO, 128)
        w = lambda o: int.from_bytes(hdr[o:o + 4], "little")  # noqa: E731
        addr, n = w(88), w(92)
        raw = bytearray()
        for k in range(0, n, 0x10000):
            raw += g.read(addr + k, min(0x10000, n - k))
        with open(os.path.join(args.out, "raw.bin"), "wb") as f:
            f.write(raw)
        print(f"raw payload {n} bytes, {w(104)} QR pages, {w(112)} hash ops differ from the baked ones "
              f"-> {os.path.join(args.out, 'raw.bin')} ({time.time() - t0:.1f} s)")
        return 0
    finally:
        kill(pi)
        ctypes.WinDLL("user32").CloseDesktop(hdesk)


if __name__ == "__main__":
    sys.exit(main())
