#!/usr/bin/env python3
"""Name functions/data in a Katana-SDK Dreamcast binary using a matching decomp.

Reference: Sonic Adventure 2 (HDR-0165 V1.008) 1ST_READ.BIN plus
reshaped/sonic-adventure-2's config/1st_read/{symbols,splits}.txt.

Pass 1 (signatures): every reference function in a code section (P*) whose
source lives under the chosen prefix (default sdk/) becomes a byte pattern.
Main-RAM pointers in literal pools and branches leaving the function are
wildcarded. Each pattern is searched in the target; unique hits are named.

Pass 2 (propagation): for every matched pair, wildcarded pool words in the
reference that point at known symbols give the target's address of the same
symbol (callees, globals, string tables), even when that callee itself
differs between builds. Conflicting votes are dropped.

Usage:
  python -I sigmatch.py <ref.bin> <symbols.txt> <splits.txt> <target.bin> <out.csv>
         [--prefix sdk/] [--min-size 24]

Write <out.csv> to analysis/local/sdk_symbols.csv (gitignored): symbols.txt
carries no licence, so the names never go into the repository.  The build
needs only addresses (tools/make_seeds.py -> config/seeds.txt).
"""
import argparse
import bisect
import collections
import csv
import re
import struct

BASE = 0x8C010000
RAM_LO, RAM_HI = 0x8C000000, 0x8D000000


def load_symbols(path):
    syms = []
    for line in open(path, encoding="utf-8"):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        if len(parts) >= 2 and parts[0].startswith("0x"):
            syms.append((int(parts[0], 16), parts[1]))
    syms.sort()
    return syms


def load_splits(path):
    sections, files = {}, []
    for line in open(path, encoding="utf-8"):
        line = line.split("#", 1)[0].strip()
        if not line or line.startswith("file"):
            continue
        p = line.split()
        if len(p) == 3 and p[1].startswith("0x"):
            sections[p[0]] = (int(p[1], 16), int(p[2], 16))
        elif len(p) == 4 and p[2].startswith("0x"):
            files.append((int(p[2], 16), int(p[3], 16), p[0], p[1]))
    files.sort()
    return sections, files


def build_pattern(code, start, end):
    """Return (regex bytes, list of (offset, kind)) for code[start:end] (image offsets)."""
    n = end - start
    mask = bytearray(n)  # 1 = wildcard
    wild = []
    # literal-pool words holding main-RAM addresses (4-byte aligned in image)
    a = (start + 3) & ~3
    while a + 4 <= end:
        v = struct.unpack_from("<I", code, a)[0]
        if RAM_LO <= v < RAM_HI:
            for k in range(4):
                mask[a - start + k] = 1
            wild.append((a - start, "ptr", v))
        a += 4
    # bra/bsr leaving the function
    for o in range(0, n - 1, 2):
        if mask[o]:
            continue
        op = struct.unpack_from("<H", code, start + o)[0]
        if op >> 12 in (0xA, 0xB):
            d = op & 0xFFF
            if d & 0x800:
                d -= 0x1000
            tgt = o + 4 + d * 2
            if not (0 <= tgt < n):
                mask[o] = mask[o + 1] = 1
                wild.append((o, "br", None))
    pat = bytearray()
    for i in range(n):
        pat += b"." if mask[i] else re.escape(code[start + i : start + i + 1])
    fixed = n - sum(mask)
    return bytes(pat), wild, fixed


def branch_target(code, off):
    op = struct.unpack_from("<H", code, off)[0]
    d = op & 0xFFF
    if d & 0x800:
        d -= 0x1000
    return BASE + off + 4 + d * 2


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ref")
    ap.add_argument("symbols")
    ap.add_argument("splits")
    ap.add_argument("target")
    ap.add_argument("out")
    ap.add_argument("--prefix", default="sdk/")
    ap.add_argument("--min-size", type=int, default=24)
    args = ap.parse_args()

    ref = open(args.ref, "rb").read()
    tgt = open(args.target, "rb").read()
    syms = load_symbols(args.symbols)
    sections, files = load_splits(args.splits)
    sym_addrs = [a for a, _ in syms]
    name_at = dict(syms)

    # function extents: symbol -> next symbol/split boundary, within P* sections
    bounds = sorted({a for a, _ in syms} | {f[0] for f in files} | {f[1] for f in files})
    funcs = []
    for s, e, src, sec in files:
        if not sec.startswith("P") or not src.startswith(args.prefix):
            continue
        for a, name in syms:
            if s <= a < e:
                nxt = bounds[bisect.bisect_right(bounds, a)]
                nxt = min(nxt, e)
                if nxt - a >= args.min_size and a - BASE + (nxt - a) <= len(ref):
                    funcs.append((a, nxt, name, src))

    tgt_text = tgt
    matched = {}  # name -> (tgt_addr, ref_addr, size, src, how)
    ambiguous = collections.Counter()
    pairs = []
    for a, e, name, src in funcs:
        pat, wild, fixed = build_pattern(ref, a - BASE, e - BASE)
        if fixed < 16:
            continue
        rx = re.compile(pat, re.DOTALL)
        hits = [m.start() for m in rx.finditer(tgt_text) if m.start() % 2 == 0]
        # finditer does not report overlapping hits; good enough for code
        if len(hits) == 1:
            ta = BASE + hits[0]
            matched[name] = (ta, a, e - a, src, "sig")
            pairs.append((a, e, ta, wild))
        elif len(hits) > 1:
            ambiguous[name] = (a, e, src, [BASE + h for h in hits], wild)

    # pass 1b: resolve ambiguous hits by link order (same spacing as the
    # nearest uniquely matched neighbour in the reference)
    anchors = sorted((v[1], v[0]) for v in matched.values())
    anchor_ref = [r for r, _ in anchors]
    resolved = 0
    for name, (a, e, src, hits, wild) in list(ambiguous.items()):
        i = bisect.bisect_left(anchor_ref, a)
        cands = set()
        for j in (i - 1, i):
            if 0 <= j < len(anchors):
                ra, ta = anchors[j]
                cands.add(ta + (a - ra))
        pick = [h for h in hits if h in cands]
        if len(pick) == 1:
            matched[name] = (pick[0], a, e - a, src, "sig+order")
            pairs.append((a, e, pick[0], wild))
            del ambiguous[name]
            resolved += 1

    # pass 2: propagate through wildcarded pointers and branches
    votes = collections.defaultdict(collections.Counter)
    for a, e, ta, wild in pairs:
        for off, kind, _ in wild:
            if kind == "ptr":
                rv = struct.unpack_from("<I", ref, a - BASE + off)[0]
                tv = struct.unpack_from("<I", tgt, ta - BASE + off)[0]
            else:
                rv = branch_target(ref, a - BASE + off)
                tv = branch_target(tgt, ta - BASE + off)
            if rv in name_at and RAM_LO <= tv < RAM_HI:
                votes[name_at[rv]][(tv, rv)] += 1
    propagated = 0
    conflicts = 0
    for name, c in votes.items():
        if name in matched:
            continue
        (tv, rv), n = c.most_common(1)[0]
        if len(c) > 1:
            conflicts += 1
            continue
        matched[name] = (tv, rv, 0, "", f"xref{n}")
        propagated += 1

    with open(args.out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["addr", "name", "ref_addr", "size", "source", "how"])
        for name, (ta, ra, size, src, how) in sorted(matched.items(), key=lambda x: x[1][0]):
            w.writerow([f"0x{ta:08x}", name, f"0x{ra:08x}", size, src, how])

    sig = sum(1 for v in matched.values() if v[4].startswith("sig"))
    byfile = collections.Counter(v[3] for v in matched.values() if v[4].startswith("sig"))
    total_by_file = collections.Counter(f[3] for f in funcs)
    print(f"reference functions considered: {len(funcs)}")
    print(f"signature matches: {sig} ({resolved} disambiguated by link order), "
          f"still ambiguous: {len(ambiguous)}")
    print(f"propagated via xrefs: {propagated} (conflicts dropped: {conflicts})")
    print(f"total named: {len(matched)}")
    libs = collections.Counter()
    libtot = collections.Counter()
    for src, n in total_by_file.items():
        libtot["/".join(src.split("/")[:2])] += n
    for src, n in byfile.items():
        libs["/".join(src.split("/")[:2])] += n
    for lib in sorted(libtot):
        print(f"  {lib:28s} {libs[lib]:5d} / {libtot[lib]}")


if __name__ == "__main__":
    main()
