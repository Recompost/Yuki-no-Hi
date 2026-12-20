"""Oracle capture format, shared by flycast_capture.py and compare.py.

It must stay identical to what runtime/src/oracle.c writes:
  manifest.txt   `<seq> <ADDR> <k> <name>` per checkpoint, in capture order
  <name>.regs    `key=HEX` lines (r0..r15, rb0..rb7, sr, gbr, vbr, ssr, spc,
                 sgr, dbr, mach, macl, pr, pc, fpscr, fpul, fr0..15, xf0..15;
                 `info_*` keys are informational, never compared)
  <name>.ram     b"ORAM" u32 version=1, u32 npages, npages x (u32 page, 4096 B):
                 pages of the 16 MiB RAM (0x8C000000) changed since the
                 previous checkpoint of the manifest (the first holds all)
  trace.txt      `<seq> <ADDR> <k> pr=<HEX> r4=<HEX>` per hooked entry, then
                 optional fields: `t=<HEX>` TMU0 TCNT (the syTmr clock),
                 `cyc=<dec>` our c->cycles
  notes.txt      free-form (capture tool remarks)
"""
import csv
import os
import struct

RAM_SIZE = 0x01000000
RAM_BASE = 0x8C000000
PAGE = 4096
MAGIC = 0x4D41524F  # "ORAM"


# ---------------------------------------------------------------- checkpoint spec
def parse_at(s):
    """`ADDR=RANGES;...` with RANGES = `n`, `a-b`, `a-b/step` comma list"""
    specs = {}
    for item in filter(None, (x.strip() for x in s.split(";"))):
        a, rng = item.split("=", 1)
        out = []
        for r in filter(None, rng.split(",")):
            step = 1
            if "/" in r:
                r, st = r.split("/")
                step = int(st) or 1
            lo, _, hi = r.partition("-")
            out.append((int(lo), int(hi) if hi else int(lo), step))
        specs[int(a, 16)] = out
    return specs


def wanted(ranges, k):
    return any(lo <= k <= hi and (k - lo) % st == 0 for lo, hi, st in ranges)


def last_wanted(ranges):
    """highest k a range list selects (`100-299/4` -> 296)"""
    return max(lo + (hi - lo) // st * st for lo, hi, st in ranges)


def finished(specs, counts):
    return all(counts.get(a, 0) > last_wanted(rs) for a, rs in specs.items())


# ---------------------------------------------------------------- symbols / hooks
def load_symbol_names(path):
    names = {}
    if path and os.path.exists(path):
        for r in csv.DictReader(open(path)):
            names[int(r["addr"], 16)] = r["name"]
    return names


def load_hooks(path, names):
    by_name = {v: k for k, v in names.items()}
    hooks = set()
    for line in open(path):
        line = line.split("#", 1)[0].split()
        if line:
            hooks.add(int(line[0], 16) if line[0].lower().startswith("0x") else by_name[line[0]])
    return hooks


# ---------------------------------------------------------------- writer
class CaptureWriter:
    def __init__(self, out, trace=True):
        self.out = out
        os.makedirs(out, exist_ok=True)
        self.manifest = open(os.path.join(out, "manifest.txt"), "w", newline="\n")
        self.tr = open(os.path.join(out, "trace.txt"), "w", newline="\n") if trace else None
        self.notes = open(os.path.join(out, "notes.txt"), "w", newline="\n")
        self.prev = None
        self.seq = 0
        self.tseq = 0

    def trace(self, addr, k, pr, r4, tcnt=None):
        if self.tr:
            t = "" if tcnt is None else f" t={tcnt:08X}"
            self.tr.write(f"{self.tseq} {addr:08X} {k} pr={pr:08X} r4={r4:08X}{t}\n")
            self.tr.flush()
        self.tseq += 1

    def note(self, s):
        self.notes.write(s + "\n")
        self.notes.flush()

    def checkpoint(self, addr, k, regs, ram):
        name = f"{addr:08X}_{k:06d}"
        with open(os.path.join(self.out, name + ".regs"), "w", newline="\n") as f:
            for key, v in regs.items():
                if key.startswith("info_"):
                    f.write(f"{key}={v}\n")
                else:
                    f.write(f"{key}={v:08X}\n")
        pages = []
        for p in range(RAM_SIZE // PAGE):
            cur = ram[p * PAGE:(p + 1) * PAGE]
            if self.prev is None or cur != self.prev[p * PAGE:(p + 1) * PAGE]:
                pages.append(struct.pack("<I", p) + cur)
        with open(os.path.join(self.out, name + ".ram"), "wb") as f:
            f.write(struct.pack("<III", MAGIC, 1, len(pages)))
            f.write(b"".join(pages))
        self.prev = ram
        self.manifest.write(f"{self.seq} {addr:08X} {k} {name}\n")
        self.manifest.flush()
        self.seq += 1

    def close(self):
        self.manifest.close()
        self.notes.close()
        if self.tr:
            self.tr.close()


# ---------------------------------------------------------------- reader
def read_manifest(d):
    out = []
    for line in open(os.path.join(d, "manifest.txt")):
        p = line.split()
        if len(p) == 4:
            out.append((int(p[0]), int(p[1], 16), int(p[2]), p[3]))
    return out


def read_regs(d, name):
    regs = {}
    for line in open(os.path.join(d, name + ".regs")):
        k, _, v = line.strip().partition("=")
        if k and not k.startswith("info_"):
            regs[k] = int(v, 16)
    return regs


def read_info(d, name):
    info = {}
    for line in open(os.path.join(d, name + ".regs")):
        k, _, v = line.strip().partition("=")
        if k.startswith("info_"):
            info[k[5:]] = v
    return info


class RamReplayer:
    """Rebuilds the full RAM at each checkpoint by applying the page deltas in
    manifest order."""

    def __init__(self, d):
        self.d = d
        self.ram = bytearray(RAM_SIZE)

    def apply(self, name):
        with open(os.path.join(self.d, name + ".ram"), "rb") as f:
            magic, ver, n = struct.unpack("<III", f.read(12))
            if magic != MAGIC or ver != 1:
                raise ValueError(f"{name}.ram: bad header")
            for _ in range(n):
                (p,) = struct.unpack("<I", f.read(4))
                self.ram[p * PAGE:(p + 1) * PAGE] = f.read(PAGE)
        return self.ram


def read_trace(d, times=False):
    """[(addr, k, pr, r4)], or with times=True [(addr, k, t)] where t is the
    optional `t=` field (TMU0 TCNT at the entry) or None"""
    out = []
    p = os.path.join(d, "trace.txt")
    if not os.path.exists(p):
        return out
    for line in open(p):
        f = line.split()
        if len(f) >= 5:
            if times:
                t = next((int(x[2:], 16) for x in f[5:] if x.startswith("t=")), None)
                out.append((int(f[1], 16), int(f[2]), t))
            else:
                out.append((int(f[1], 16), int(f[2]), int(f[3][3:], 16), int(f[4][3:], 16)))
    return out
