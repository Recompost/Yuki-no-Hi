#!/usr/bin/env python3
"""Compare two oracle captures (Flycast vs. recompiled build).

Usage:
  python -I tools/oracle/compare.py REF_DIR TEST_DIR
      [--ignore config/oracle_ignore.txt] [--symbols analysis/local/sdk_symbols.csv]
      [--functions build-gen-oracle/functions.txt] [--top 25] [--details 3]
      [--trace] [--no-ignore]

For every checkpoint present in both captures (same hook address and entry
count k) it diffs registers and main RAM, drops what the ignore list covers,
groups differing bytes into ranges (gaps < 16 bytes merged) and names them
after the nearest preceding symbol. Reports the first checkpoint with
non-ignored differences, its top regions, the checkpoint where each region
first diverged, and a per-checkpoint summary. --trace compares the hook
entry traces (trace.txt) instead/as well: first point where the sequences of
hooked entries differ, plus per-address entry counts.

Ignore file syntax (one per line, `#` comments give the reason):
  ram  START END          # main RAM range [START, END), P1 addresses
  ram  START +LEN
  ram  START +LEN every STRIDE COUNT   # the same field of COUNT array elements
  stack LOW HIGH         # a stack region: when LOW <= r15 < HIGH, [LOW, r15) holds only
                          # dead frames (below SP) and is not compared
  reg  NAME [NAME...]     # registers never compared
"""
import argparse
import bisect
import csv
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import oracle_fmt as fmt  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PAGE = fmt.PAGE
GROUP = re.compile(rb"[^\x00](?:\x00{0,15}[^\x00])*")


# ---------------------------------------------------------------- symbols
class Symbols:
    def __init__(self, sym_csv, functions_txt):
        m = {}
        if functions_txt and os.path.exists(functions_txt):
            for line in open(functions_txt):
                p = line.split()
                if len(p) >= 3:
                    a = int(p[0], 16)
                    m[a] = p[2] if p[2] != "-" else f"sub_{a:08X}"
        if sym_csv and os.path.exists(sym_csv):
            for r in csv.DictReader(open(sym_csv)):
                m[int(r["addr"], 16)] = r["name"]
        self.addrs = sorted(m)
        self.names = [m[a] for a in self.addrs]

    def name(self, a):
        i = bisect.bisect_right(self.addrs, a) - 1
        if i < 0:
            return "?"
        off = a - self.addrs[i]
        return self.names[i] if off == 0 else f"{self.names[i]}+0x{off:X}"


# ---------------------------------------------------------------- ignore list
class Ignore:
    def __init__(self, path):
        self.ram = []        # (lo, hi, reason) P1 addresses
        self.stacks = []     # (low, high, reason)
        self.regs = {}
        if not path:
            return
        for raw in open(path):
            line, _, reason = raw.partition("#")
            p = line.split()
            if not p:
                continue
            reason = reason.strip()
            if p[0] == "ram":
                lo = int(p[1], 16)
                hi = lo + int(p[2][1:], 16) if p[2].startswith("+") else int(p[2], 16)
                stride, count = 0, 1
                if len(p) >= 5 and p[3] == "every":   # a field of each array element
                    stride, count = int(p[4], 16), int(p[5], 16) if len(p) > 5 else 1
                for i in range(count):
                    self.ram.append((lo + i * stride, hi + i * stride, reason))
            elif p[0] == "stack":
                self.stacks.append((int(p[1], 16), int(p[2], 16), reason))
            elif p[0] == "reg":
                for r in p[1:]:
                    self.regs[r] = reason
            else:
                raise ValueError(f"{path}: bad line {raw!r}")

    def ranges_for(self, sp):
        out = [(lo, hi, why) for lo, hi, why in self.ram]
        sp1 = (sp & 0x1FFFFFFF) | 0x80000000
        for low, high, why in self.stacks:
            if low <= sp1 < high:
                out.append((low, sp1, why or "below SP"))
        return out


def mask_ranges(ranges, lo, hi):
    """parts of [lo,hi) not covered by ranges"""
    parts = [(lo, hi)]
    for a, b, _ in ranges:
        nxt = []
        for x, y in parts:
            if b <= x or a >= y:
                nxt.append((x, y))
            else:
                if x < a:
                    nxt.append((x, a))
                if b < y:
                    nxt.append((b, y))
        parts = nxt
    return parts


# ---------------------------------------------------------------- diffing
NZ = bytes([0] + [0xFF] * 255)   # translate table: nonzero byte -> 0xFF


def diff_ram(ra, rb, ign_ranges, boot=None):
    """-> (list of (start, end, nbytes) P1 ranges not ignored, ignored byte
    count, boot-residue byte count). With boot = (ref_boot, test_boot), a
    byte that differs only because neither side has written it since the
    boot checkpoint (BIOS leftovers, uninitialised RAM) is not reported."""
    out, ignored, residue = [], 0, 0
    for p in range(fmt.RAM_SIZE // PAGE):
        o = p * PAGE
        a, b = ra[o:o + PAGE], rb[o:o + PAGE]
        if a == b:
            continue
        xi = int.from_bytes(a, "little") ^ int.from_bytes(b, "little")
        if boot is not None:
            ca = (int.from_bytes(a, "little") ^ int.from_bytes(boot[0][o:o + PAGE], "little")).to_bytes(PAGE, "little")
            cb = (int.from_bytes(b, "little") ^ int.from_bytes(boot[1][o:o + PAGE], "little")).to_bytes(PAGE, "little")
            m = int.from_bytes(ca.translate(NZ), "little") | int.from_bytes(cb.translate(NZ), "little")
            full = PAGE - xi.to_bytes(PAGE, "little").count(0)
            xi &= m
            x = xi.to_bytes(PAGE, "little")
            residue += full - (PAGE - x.count(0))
            if not xi:
                continue
        else:
            x = xi.to_bytes(PAGE, "little")
        base = fmt.RAM_BASE + o
        for m in GROUP.finditer(x):
            s, e = base + m.start(), base + m.end()
            n = (e - s) - m.group().count(0)
            keep = mask_ranges(ign_ranges, s, e)
            if not keep:
                ignored += n
                continue
            if keep != [(s, e)]:
                kept_n = 0
                for ks, ke in keep:
                    seg = x[ks - base:ke - base]
                    seg_n = len(seg) - seg.count(0)
                    if seg_n:
                        # trim to the first/last differing byte
                        st = ks + next(i for i, c in enumerate(seg) if c)
                        en = ks + len(seg.rstrip(b"\x00"))
                        out.append((st, en, seg_n))
                        kept_n += seg_n
                ignored += n - kept_n
            else:
                out.append((s, e, n))
    # merge ranges split at page boundaries
    merged = []
    for s, e, n in out:
        if merged and s - merged[-1][1] < 16:
            ps, pe, pn = merged[-1]
            merged[-1] = (ps, max(pe, e), pn + n)
        else:
            merged.append((s, e, n))
    return merged, ignored, residue


def hexdump_pair(ra, rb, s, e, limit=32):
    o, n = s - fmt.RAM_BASE, min(e - s, limit)
    return ra[o:o + n].hex(" "), rb[o:o + n].hex(" ")


# ---------------------------------------------------------------- trace compare
def compare_traces(a_dir, b_dir, syms, ctx=8):
    ta, tb = fmt.read_trace(a_dir), fmt.read_trace(b_dir)
    print(f"\n== trace: {len(ta)} entries (ref) vs {len(tb)} (test)")
    n = min(len(ta), len(tb))
    first = next((i for i in range(n) if ta[i][0] != tb[i][0] or ta[i][1] != tb[i][1]), None)
    if first is None:
        print(f"hooked-entry sequences agree over the common {n} entries")
    else:
        print(f"first divergence at trace entry #{first}:")
        for i in range(max(0, first - ctx), min(n, first + ctx)):
            mark = ">>" if i == first else "  "
            fa, fb = ta[i], tb[i]
            print(f" {mark} {i:6d}  ref {fa[0]:08X} {syms.name(fa[0]):24s} k={fa[1]:<5d} pr={fa[2]:08X} r4={fa[3]:08X}"
                  f" | test {fb[0]:08X} {syms.name(fb[0]):24s} k={fb[1]:<5d} pr={fb[2]:08X} r4={fb[3]:08X}")
    # argument differences on matching entries (same addr, same k)
    pos = {(a, k): (pr, r4) for a, k, pr, r4 in tb}
    shown = 0
    for a, k, pr, r4 in ta:
        o = pos.get((a, k))
        if o and o[1] != r4 and shown < 10:
            print(f"   r4 differs at {syms.name(a)} #{k}: ref {r4:08X} test {o[1]:08X} (pr ref {pr:08X} test {o[0]:08X})")
            shown += 1
    ca, cb = {}, {}
    for a, *_ in ta:
        ca[a] = ca.get(a, 0) + 1
    for a, *_ in tb:
        cb[a] = cb.get(a, 0) + 1
    print("per-address entry counts (ref / test):")
    for a in sorted(set(ca) | set(cb)):
        flag = "" if ca.get(a) == cb.get(a) else "   <-- differs"
        print(f"   {a:08X} {syms.name(a):28s} {ca.get(a, 0):6d} / {cb.get(a, 0):6d}{flag}")


TICK_MS = 64 * 4 / 200e6 * 1e3      # one count of syTmr's TMU0 (Pphi/64) in ms
SYTMR_INIT = 0x8C0E01C4             # syTmrInit (restarts TMU0 from 0xFFFFFFFF)


def compare_times(a_dir, b_dir, syms, min_ms):
    """line up the two timelines on the game's syTmr clock (trace `t=` fields):
    ms since the last syTmrInit before each hooked entry, per (addr, k)"""
    ta, tb = fmt.read_trace(a_dir, times=True), fmt.read_trace(b_dir, times=True)

    def timeline(tr):
        out, armed = {}, False
        for a, k, t in tr:
            if armed and t is not None:
                out[(a, k)] = (0xFFFFFFFF - t) * TICK_MS
            if a == SYTMR_INIT:
                armed = True        # TCNT = 0xFFFFFFFF from the next entry on
        return out
    la, lb = timeline(ta), timeline(tb)
    keys = [(a, k) for a, k, _ in ta if (a, k) in la and (a, k) in lb]
    if not keys:
        print("\n== times: no common timed trace entries (capture with --trace-time / a current build)")
        return
    print(f"\n== times (ms since syTmrInit, ref / test; segments whose length differs by >= {min_ms} ms)")
    pa = pb = None
    for key in keys:
        ea, eb = la[key], lb[key]
        da, db = (ea - pa, eb - pb) if pa is not None else (0.0, 0.0)
        if abs(da - db) >= min_ms or key == keys[-1]:
            print(f"   {key[0]:08X} {syms.name(key[0]):24s} k={key[1]:<5d} {ea:9.1f} / {eb:9.1f}"
                  f"   segment {da:8.1f} / {db:8.1f}   offset {ea - eb:+8.1f}")
        pa, pb = ea, eb


# ---------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ref")
    ap.add_argument("test")
    ap.add_argument("--ignore", default=os.path.join(REPO, "config", "oracle_ignore.txt"))
    ap.add_argument("--no-ignore", action="store_true")
    ap.add_argument("--symbols", default=os.path.join(REPO, "analysis", "local", "sdk_symbols.csv"))
    ap.add_argument("--functions", default=os.path.join(REPO, "build-gen-oracle", "functions.txt"))
    ap.add_argument("--top", type=int, default=25, help="regions listed for the first divergent checkpoint")
    ap.add_argument("--details", type=int, default=1, help="number of divergent checkpoints shown in full")
    ap.add_argument("--trace", action="store_true", help="also compare trace.txt")
    ap.add_argument("--trace-only", action="store_true")
    ap.add_argument("--times", type=float, nargs="?", const=5.0, default=None, metavar="MIN_MS",
                    help="line the traces up on the syTmr clock and list the segments whose length "
                         "differs by >= MIN_MS (default 5)")
    ap.add_argument("--max", type=int, default=0, help="stop after this many common checkpoints")
    ap.add_argument("--sort", choices=("size", "addr"), default="size", help="order of the listed ranges")
    ap.add_argument("--show", default="", help="comma list of checkpoint names to show in full (e.g. 8C05E650_000010)")
    ap.add_argument("--no-boot-mask", action="store_true",
                    help="also report bytes that differ only because of the boot state (untouched since checkpoint 0)")
    args = ap.parse_args()

    syms = Symbols(args.symbols, args.functions)
    args.show = set(filter(None, args.show.split(",")))
    if args.trace or args.trace_only:
        compare_traces(args.ref, args.test, syms)
    if args.times is not None:
        compare_times(args.ref, args.test, syms, args.times)
    if args.trace_only:
        return
    ign = Ignore(None if args.no_ignore else args.ignore)

    ma, mb = fmt.read_manifest(args.ref), fmt.read_manifest(args.test)
    names_b = {n for *_, n in mb}
    common = [n for *_, n in ma if n in names_b]
    print(f"\n== {len(ma)} checkpoints (ref), {len(mb)} (test), {len(common)} in common")
    if not common:
        return
    rep_a, rep_b = fmt.RamReplayer(args.ref), fmt.RamReplayer(args.test)
    ia, ib = iter(ma), iter(mb)

    def advance(it, rep, name):
        for *_, n in it:
            ram = rep.apply(n)
            if n == name:
                return ram
        raise RuntimeError(name)

    first_seen = {}          # region start -> (checkpoint, range)
    stats = {}               # symbol -> [checkpoints differing, last checkpoint, max bytes, lo, hi]
    summary = []
    shown = 0
    base = None
    if not args.no_boot_mask and ma[0][3] == mb[0][3]:
        print(f"boot baseline: {ma[0][3]} (bytes neither side wrote since then are not compared)")
    elif not args.no_boot_mask:
        print("no common first checkpoint: boot-residue masking off")
        args.no_boot_mask = True
    for idx, name in enumerate(common):
        if args.max and idx >= args.max:
            break
        ra, rb = advance(ia, rep_a, name), advance(ib, rep_b, name)
        if base is None and not args.no_boot_mask:
            base = (bytes(ra), bytes(rb))
        ga, gb = fmt.read_regs(args.ref, name), fmt.read_regs(args.test, name)
        reg_all = [(k, ga[k], gb[k]) for k in ga if k in gb and ga[k] != gb[k]]
        reg_d = [d for d in reg_all if d[0] not in ign.regs]
        reg_i = [d for d in reg_all if d[0] in ign.regs]
        ranges, ignored, residue = diff_ram(ra, rb, ign.ranges_for(ga.get("r15", 0)), base)
        nbytes = sum(n for *_, n in ranges)
        summary.append((name, reg_d, ranges, nbytes, ignored, residue))
        for s, e, n in ranges:
            key = syms.name(s).split("+")[0]
            first_seen.setdefault(key, (name, s, e))
            st = stats.setdefault(key, [0, name, 0, s, e, name])
            if st[5] != name or st[0] == 0:
                st[0] += 1
                st[5] = name
            st[1] = name
            st[2] = max(st[2], n)
            st[3], st[4] = min(st[3], s), max(st[4], e)
        if (reg_d or ranges) and (shown < args.details or name in args.show):
            shown += 1
            ia_ = fmt.read_info(args.ref, name)
            ib_ = fmt.read_info(args.test, name)
            print(f"\n== {'first' if shown == 1 else 'next'} divergent checkpoint: {name} "
                  f"(#{idx} in common order; ref info {ia_}, test info {ib_})")
            print(f"registers differing ({len(reg_d)}):")
            for k, va, vb in reg_d:
                print(f"   {k:6s} ref {va:08X}  test {vb:08X}")
            if reg_i:
                print("   (ignored: " + ", ".join(f"{k} {va:08X}/{vb:08X}" for k, va, vb in reg_i) + ")")
            print(f"RAM: {nbytes} bytes in {len(ranges)} ranges differ "
                  f"(+{ignored} ignored bytes, +{residue} boot-residue bytes)")
            order = (lambda r: r[0]) if args.sort == "addr" else (lambda r: -r[2])
            for s, e, n in sorted(ranges, key=order)[:args.top]:
                ha, hb = hexdump_pair(ra, rb, s, e)
                print(f"   {s:08X}-{e:08X} {n:6d} B  {syms.name(s)}")
                print(f"        ref : {ha}")
                print(f"        test: {hb}")
    print("\n== per-checkpoint summary (non-ignored differences)")
    print(f"   {'checkpoint':18s} {'regs':>4s} {'bytes':>8s} {'ranges':>6s} {'ignored':>8s} {'residue':>8s}"
          "  first range / registers")
    for name, reg_d, ranges, nbytes, ignored, residue in summary:
        fr = f"{ranges[0][0]:08X} {syms.name(ranges[0][0])}" if ranges else ""
        rn = ",".join(k for k, *_ in reg_d[:6])
        print(f"   {name:18s} {len(reg_d):4d} {nbytes:8d} {len(ranges):6d} {ignored:8d} {residue:8d}  {fr}  {rn}")
    first = next((s for s in summary if s[1] or s[2]), None)
    print("\n== result")
    if first is None:
        print(f"no non-ignored differences in {len(summary)} common checkpoints")
    else:
        print(f"first checkpoint with non-ignored differences: {first[0]}")
        print("regions by the checkpoint where they first differ (symbol, first checkpoint, first range):")
        for key, (nm, s, e) in sorted(first_seen.items(), key=lambda kv: (common.index(kv[1][0]), kv[1][1]))[:60]:
            print(f"   {nm:18s} {s:08X}-{e:08X} {key}")
        print("regions by number of checkpoints where they differ (count, first..last, max bytes, span):")
        for key, st in sorted(stats.items(), key=lambda kv: -kv[1][0])[:60]:
            print(f"   {st[0]:4d}  {first_seen[key][0]}..{st[1]}  {st[2]:6d} B  {st[3]:08X}-{st[4]:08X}  {key}")


if __name__ == "__main__":
    main()
