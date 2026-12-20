#!/usr/bin/env python3
"""Capture guest state from Flycast at game-logic checkpoints (the "oracle").

Flycast is an external GPL tool: it is run, never copied into this repo. It
must be built with its GDB server (CMake -DENABLE_GDB_SERVER=ON; release
builds have the Debug.GDB* options but not the server). Build (VS 2022 x64
developer environment, outside the repo; v2.7 was used):
  git clone --depth 1 --branch v2.7 --recurse-submodules --shallow-submodules \
      https://github.com/flyinghead/flycast.git <tools>/flycast/src
  cmake -S src -B build-gdb -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl \
      -DCMAKE_CXX_COMPILER=cl -DENABLE_GDB_SERVER=ON -DUSE_BREAKPAD=OFF -DUSE_DX9=OFF
  cmake --build build-gdb && copy build-gdb/flycast.exe <tools>/flycast/run/
(the directory of flycast.exe is Flycast's config dir; its data/ subdir gets
the VMU image). No BIOS files are needed: UseReios = HLE BIOS. <tools> is any
folder outside the repo, e.g. C:/Users/<you>/tools.

What this does:
  1. writes a fresh emu.cfg next to flycast.exe (Flycast's portable config
     dir) — HLE BIOS (reios), GDB server waiting for a connection, interpreter,
     no audio, VGA cable (our runtime's PDTRA reads 0 = VGA), port A =
     controller + VMU (slot 1) + Jump Pack (slot 2), like our runtime — and
     deletes the A1 VMU image so both sides start with a freshly formatted VMU
     (or, with --vmu IMAGE, installs that image: pass a copy of the one our
     runtime formatted, and give our run another copy via ILLBLEED_VMU);
  2. starts Flycast on the .gdi (opened read-only; nothing is written next to
     it: config/VMU/savestates live under the Flycast dir);
  3. over the GDB remote protocol: single-steps the reios boot opcode at
     0xA0000000 (which loads IP.BIN and 1ST_READ.BIN), puts a software
     breakpoint on every hook address, and at each hit counts the entry,
     logs it (trace.txt) and, at the requested checkpoints, writes registers
     and main RAM in the format of runtime/src/oracle.c (see oracle_fmt.py).

Usage:
  python -I tools/oracle/flycast_capture.py OUT_DIR
      [--flycast <tools>/flycast/run/flycast.exe]   (default $ILLBLEED_FLYCAST)
      [--gdi <your disc image .gdi>]               (default $ILLBLEED_GDI)
      [--hooks config/oracle_hooks.txt]
      [--at "8C010000=0;8C02E10C=0;8C05E4AC=0;8C05E650=0-299"] [--no-trace]

Breakpoints are `trapa` opcodes written into guest RAM by Flycast; the RAM
dumps are patched back to the original opcodes before they are written.

Guest timing: with the GDB server on, Flycast always runs its SH4
interpreter (the GDB option disables the dynarec, whatever Dynarec.Enabled
says), and a release interpreter underclocks the SH4 on purpose (CPU_RATIO 8
x the pipeline's issue cycles; ~4 cycles per instruction on this game: 1007 ms
for Kamui's VRAM clear in kmInitDevice where 1 cycle/instruction takes 252 ms).
Device time (vblank, TMU, AICA) is real, so Flycast does less guest work per
frame than hardware. Run our build with ILLBLEED_CPI=4 to compare timing-
sensitive state (see runtime/src/sched.c). --trace-time logs TMU0's count
(t=, the game's syTmr clock) per trace entry, as our trace does, so that
tools/oracle/compare.py --times can line the two timelines up.
"""
import argparse
import os
import socket
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import oracle_fmt as fmt  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# no machine-specific defaults: the options, else these variables (unset: required)
DEFAULT_GDI = os.environ.get("ILLBLEED_GDI", "")
DEFAULT_FLYCAST = os.environ.get("ILLBLEED_FLYCAST", "")
DEFAULT_AT = "8C010000=0;8C02E10C=0;8C05E4AC=0;8C05E650=0-299"
RAM_BASE = 0x8C000000
LOAD_ADDR = 0x8C010000

EMU_CFG = """[config]
Dynarec.Enabled = no
UseReios = yes
FastGDRomLoad = {fastgd}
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

# Flycast's 'g' packet register order (core/debug/debug_agent.h Sh4RegList)
G_NAMES = ([f"r{i}" for i in range(16)] +
           ["pc", "pr", "gbr", "vbr", "mach", "macl", "sr", "fpul", "fpscr"] +
           [f"fr{i}" for i in range(16)] + ["ssr", "spc"] +
           [f"_cur{i}" for i in range(8)] + [f"rb{i}" for i in range(8)])


class Gdb:
    def __init__(self, port, timeout=600):
        deadline = time.time() + 60
        while True:
            try:
                self.s = socket.create_connection(("127.0.0.1", port), timeout=5)
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.5)
        self.s.settimeout(timeout)
        self.buf = bytearray()
        self.retries = 0
        self.lost_stops = 0

    def _send(self, data):
        cs = sum(data.encode()) & 0xFF
        self.s.sendall(f"${data}#{cs:02x}".encode())

    def _packet(self):
        """next $...#xx packet (acks are skipped)"""
        scan = 0
        while True:
            i = self.buf.find(b"$")
            if i >= 0:
                j = self.buf.find(b"#", max(i, scan))
                if j >= 0 and len(self.buf) >= j + 3:
                    body = bytes(self.buf[i + 1:j])
                    del self.buf[:j + 3]
                    if b"}" in body:                  # '}' escapes
                        out, k = bytearray(), 0
                        while k < len(body):
                            if body[k] == 0x7D:
                                out.append(body[k + 1] ^ 0x20)
                                k += 2
                            else:
                                out.append(body[k])
                                k += 1
                        body = bytes(out)
                    return body.decode("latin-1")
                scan = len(self.buf) if j < 0 else j
            chunk = self.s.recv(1 << 20)
            if not chunk:
                raise EOFError("flycast closed the connection")
            self.buf += chunk

    def _drain(self, wait=0.2):
        """discard anything still arriving (a late duplicate reply)"""
        old = self.s.gettimeout()
        self.s.settimeout(wait)
        try:
            while True:
                chunk = self.s.recv(1 << 20)
                if not chunk:
                    break
        except (socket.timeout, TimeoutError):
            pass
        finally:
            self.s.settimeout(old)
        self.buf.clear()

    def cmd(self, data, timeout=None, retries=6):
        """send a command and return its reply. Flycast's server silently
        drops a reply when another packet is still being written, so a reply
        that doesn't come is re-requested (only idempotent commands go through
        here: g, m, z0, Z0, ?, k), and late duplicates are drained."""
        if timeout is None:
            timeout = 20.0 if data[0] == "m" else 5.0
        old = self.s.gettimeout()
        try:
            for attempt in range(retries):
                self._send(data)
                self.s.settimeout(timeout)
                try:
                    reply = self._packet()
                    # a late asynchronous stop reply is not the answer to this command
                    while data[0] != "?" and len(reply) == 3 and reply[0] in "ST":
                        reply = self._packet()
                    if attempt:
                        self._drain()
                    return reply
                except (socket.timeout, TimeoutError):
                    self.retries += 1
            raise TimeoutError(f"no reply to {data[:20]!r}")
        finally:
            self.s.settimeout(old)

    def cont(self, armed, poll=1.0):
        """continue until a breakpoint stops the target. Flycast's GDB server
        drops a packet when it is still writing the previous one, which can
        swallow the asynchronous stop reply (the '+' ack of 'c' is often still
        in flight when a nearby breakpoint hits). So if no reply arrives within
        `poll` seconds, check whether the target sits on an armed breakpoint
        (same pc on two reads). `armed` = set of breakpoint addresses (any mirror)."""
        self._send("c")
        old = self.s.gettimeout()
        self.s.settimeout(poll)
        try:
            while True:
                try:
                    return self._packet()
                except (socket.timeout, TimeoutError):
                    pass
                pc1 = self.regs()["pc"]
                if (pc1 & 0x1FFFFFFF) in armed:
                    time.sleep(0.05)
                    if self.regs()["pc"] == pc1:
                        self.lost_stops += 1
                        return "S05 (stop reply lost)"
                self.s.settimeout(poll)
        finally:
            self.s.settimeout(old)

    def regs(self):
        h = self.cmd("g")
        vals = [int.from_bytes(bytes.fromhex(h[i:i + 8]), "little") for i in range(0, len(h), 8)]
        return dict(zip(G_NAMES, vals))

    def read(self, addr, n, chunk=0x10000):
        out = bytearray()
        while n > 0:
            k = min(chunk, n)
            h = self.cmd(f"m{addr:x},{k:x}")
            if h.startswith("E") and len(h) == 3:
                raise IOError(f"read {addr:08X}: {h}")
            out += bytes.fromhex(h)
            addr += k
            n -= k
        return bytes(out)


def write_cfg(fly_dir, port, fastgd, vmu=None):
    with open(os.path.join(fly_dir, "emu.cfg"), "w", newline="\n") as f:
        f.write(EMU_CFG.format(port=port, fastgd="yes" if fastgd else "no"))
    data = os.path.join(fly_dir, "data")
    for nm in ("vmu_save_A1.bin", "vmu_save_A2.bin"):
        p = os.path.join(data, nm)
        if os.path.exists(p):
            os.remove(p)
    if vmu:
        # Flycast's own fresh image differs from ours (root block: 1998 format
        # date, custom colour, icon 5; leftover bytes in blocks 0 and 11), and
        # the game copies those bytes into RAM. Seeding both sides with one
        # image removes that environment difference.
        img = open(vmu, "rb").read()
        if len(img) != 128 * 1024:
            sys.exit(f"{vmu}: not a 128 KiB VMU image")
        os.makedirs(data, exist_ok=True)
        with open(os.path.join(data, "vmu_save_A1.bin"), "wb") as f:
            f.write(img)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--flycast", default=DEFAULT_FLYCAST)
    ap.add_argument("--gdi", default=DEFAULT_GDI)
    ap.add_argument("--binary", default=os.path.join(REPO, "extracted", "files", "1ST_READ.BIN"))
    ap.add_argument("--hooks", default=os.path.join(REPO, "config", "oracle_hooks.txt"))
    ap.add_argument("--symbols", default=os.path.join(REPO, "analysis", "local", "sdk_symbols.csv"))
    ap.add_argument("--at", default=DEFAULT_AT, help="same syntax as ILLBLEED_ORACLE_AT")
    ap.add_argument("--port", type=int, default=3263)
    ap.add_argument("--no-trace", action="store_true")
    ap.add_argument("--trace-time", action="store_true",
                    help="also log TMU0 TCNT (t=, the syTmr count) per trace entry (one more GDB read per hook hit)")
    ap.add_argument("--no-fastgd", action="store_true", help="emulate GD-ROM timing (FastGDRomLoad=no)")
    ap.add_argument("--vmu", help="start from this A1 VMU image (e.g. the one our runtime formatted for "
                                  "ILLBLEED_VMU) instead of Flycast's own default image")
    ap.add_argument("--keep", action="store_true", help="leave Flycast running at the end")
    args = ap.parse_args()
    if not args.flycast:
        ap.error("pass --flycast <flycast.exe> or set ILLBLEED_FLYCAST")
    if not args.gdi:
        ap.error("pass --gdi <disc image> or set ILLBLEED_GDI")

    names = fmt.load_symbol_names(args.symbols)
    hooks = fmt.load_hooks(args.hooks, names)
    specs = fmt.parse_at(args.at)
    for a in specs:
        if a not in hooks:
            sys.exit(f"checkpoint address {a:08X} is not in {args.hooks}")
    binary = open(args.binary, "rb").read()
    for a in hooks:   # the step-over needs a non-branch first instruction
        op = int.from_bytes(binary[a - LOAD_ADDR:a - LOAD_ADDR + 2], "little")
        if (op >> 12) in (0xA, 0xB) or (op & 0xF900) == 0x8900 or (op & 0xF0DF) == 0x400B \
                or (op & 0xF0DF) == 0x0003 or op in (0x000B, 0x002B):
            sys.exit(f"hook {a:08X} starts with a branch ({op:04X}); hook another function")

    fly_dir = os.path.dirname(os.path.abspath(args.flycast))
    write_cfg(fly_dir, args.port, not args.no_fastgd, args.vmu)
    os.makedirs(args.out, exist_ok=True)
    log = open(os.path.join(args.out, "flycast.log"), "w")
    proc = subprocess.Popen([args.flycast, args.gdi], cwd=fly_dir, stdout=log, stderr=subprocess.STDOUT)
    t0 = time.time()
    try:
        g = Gdb(args.port)
        print("stop:", g.cmd("?"))
        r = g.regs()
        print(f"connected, pc={r['pc']:08X}")
        for _ in range(10):
            if r["pc"] != 0xA0000000:
                break
            # reios boot opcode: loads IP.BIN + 1ST_READ.BIN, pc -> 0xAC008300.
            # Flycast's step (start + immediate stop of the emu thread) can
            # return before the instruction ran, so check and retry.
            g._send("s")
            g._packet()
            time.sleep(0.2)
            r = g.regs()
            print(f"after reios boot step: pc={r['pc']:08X}")
        code = g.read(LOAD_ADDR, 0x100)
        if code != binary[:0x100]:
            sys.exit("1ST_READ.BIN is not in RAM after the boot step")
        for a in sorted(hooks):
            if g.cmd(f"Z0,{a:x},2") != "OK":
                sys.exit(f"cannot set breakpoint at {a:08X}")

        writer = fmt.CaptureWriter(args.out, trace=not args.no_trace)
        counts = {}
        resume = {}     # temporary breakpoint -> hook to re-arm when it is reached
        while True:
            stop = g.cont({a & 0x1FFFFFFF for a in list(hooks) + list(resume)})
            if not stop.startswith(("S05", "T05")):
                print(f"unexpected stop {stop!r}")
                r = g.regs()
                print(f"  pc={r['pc']:08X} pr={r['pr']:08X}")
                break
            r = g.regs()
            raw_pc = r["pc"]
            if raw_pc in resume:
                pc = raw_pc
            else:
                # the IP.BIN bootstrap enters 1ST_READ.BIN through the uncached P2
                # mirror (0xAC010000); count hooks by their P1 address
                pc = (raw_pc & 0x1FFFFFFF) | 0x80000000
            if pc in resume:
                # the hook's first instruction has run: re-arm the hook
                g.cmd(f"z0,{pc:x},2")
                g.cmd(f"Z0,{resume.pop(pc):x},2")
                continue
            if pc not in hooks:
                print(f"stopped at non-hook pc {pc:08X} (stop {stop})")
                break
            k = counts.get(pc, 0)
            counts[pc] = k + 1
            tcnt = None
            if args.trace_time:
                try:
                    tcnt = int.from_bytes(bytes.fromhex(g.cmd("mffd8000c,4")), "little")
                except (ValueError, TimeoutError):
                    pass
            writer.trace(pc, k, r["pr"], r["r4"], tcnt)
            if pc in specs and fmt.wanted(specs[pc], k):
                tr = time.time()
                ram = bytearray(g.read(RAM_BASE, fmt.RAM_SIZE, 0x40000))
                tr = time.time() - tr
                for a in list(hooks) + list(resume):   # undo the breakpoint opcodes
                    o = a & 0x00FFFFFF
                    b = ((a & 0x1FFFFFFF) | 0x80000000) - LOAD_ADDR
                    ram[o:o + 2] = binary[b:b + 2]
                regs = {n: v for n, v in r.items() if not n.startswith("_")}
                regs["pc"] = pc
                regs["info_k"] = k
                regs["info_rawpc"] = f"{raw_pc:08X}"
                writer.checkpoint(pc, k, regs, bytes(ram))
                print(f"[{time.time() - t0:7.1f}s] checkpoint {pc:08X} #{k} pr={r['pr']:08X} (RAM read {tr:.1f}s)")
                if fmt.finished(specs, counts):
                    break
            # step over the breakpoint without 's' (Flycast's single step is
            # racy): disarm the hook, arm a temporary breakpoint on the next
            # instruction (hook entries are never branches; checked below) and
            # continue; when it hits, the hook is re-armed. An interrupt taken
            # at the hook returns to it while it is disarmed, so it is counted once.
            g.cmd(f"z0,{pc:x},2")
            g.cmd(f"Z0,{raw_pc + 2:x},2")
            resume[raw_pc + 2] = pc
        writer.note(f"gdb: {g.retries} re-requested replies, {g.lost_stops} lost stop replies")
        writer.close()
        print(f"done in {time.time() - t0:.1f}s ({g.retries} retries, {g.lost_stops} lost stops)")
        if not args.keep:
            try:
                g.cmd("k")
            except Exception:
                pass
    finally:
        if not args.keep:
            time.sleep(0.5)
            if proc.poll() is None:
                proc.kill()


if __name__ == "__main__":
    main()
