#!/usr/bin/env python3
"""Name functions from the error strings that name them.

CRI middleware (ADX, Sofdec, stream joints) and parts of the SDK embed the
reporting function's name in its error messages, e.g.
    "E9040827:'adxf' is NULL.(ADXF_Tell)"
A function whose literal pool holds the address of such a string is (almost
always) that function.  This derives names from the game binary itself.

Output CSV: addr,name,string_addr,string,status   where status is
  new        - no name in analysis/local/sdk_symbols.csv at that address
  agrees     - same name already there
  conflicts  - a different name is there (review!)
  ambiguous  - several functions reference strings naming it / one function
               references strings with several names (not written as new)

Usage: python -I tools/names_from_strings.py extracted/files/1ST_READ.BIN \
           build-gen/functions.txt [--out analysis/local/string_names.csv]
"""
import argparse
import csv
import os
import re
import sys

BASE = 0x8C010000
NAME_IN_PARENS = re.compile(rb"\(([A-Za-z_][A-Za-z0-9_]{2,63})\)")
END = {0, 0x0A}   # strings may end in a newline before the NUL


def strings(data, min_len=6):
    """(addr, bytes) of NUL-terminated printable ASCII runs."""
    out, start = [], None
    for k, b in enumerate(data):
        if 0x20 <= b < 0x7F:
            if start is None:
                start = k
        else:
            if start is not None and b in (0, 0x0A) and k - start >= min_len:
                out.append((BASE + start, data[start:k]))
            start = None
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("binary")
    ap.add_argument("functions", help="build-gen/functions.txt (addr, size, name)")
    ap.add_argument("--symbols", default="analysis/local/sdk_symbols.csv")
    ap.add_argument("--out", default="analysis/local/string_names.csv")
    args = ap.parse_args()

    data = open(args.binary, "rb").read()
    u32 = lambda a: int.from_bytes(data[a - BASE:a - BASE + 4], "little")

    starts = []
    for line in open(args.functions):
        p = line.split()
        if p and p[0].startswith("0x"):
            starts.append(int(p[0], 16))
    starts.sort()

    known = {}
    if os.path.exists(args.symbols):
        for r in csv.DictReader(open(args.symbols)):
            known[int(r["addr"], 16)] = r["name"]

    named = {}   # string addr -> (name, text)
    for a, s in strings(data):
        m = NAME_IN_PARENS.findall(s)
        if len(m) == 1:
            named[a] = (m[0].decode(), s.decode("ascii", "replace"))

    # literal-pool words pointing at those strings -> the MOV.L @(disp,PC)
    # instructions that load them -> the function containing each loader
    # (the last function start at or below the loader)
    import bisect
    u16 = lambda a: int.from_bytes(data[a - BASE:a - BASE + 2], "little")
    hits = {}    # func -> {name: [(saddr, text)]}
    for off in range(0, len(data) - 3, 4):
        v = u32(BASE + off)
        if v not in named:
            continue
        pool = BASE + off
        for ld in range(max(BASE, pool - 1020), pool, 2):
            w = u16(ld)
            if (w >> 12) != 0xD or (ld & ~3) + 4 + (w & 0xFF) * 4 != pool:
                continue
            k = bisect.bisect_right(starts, ld) - 1
            if k < 0:
                continue
            f = starts[k]
            nm, text = named[v]
            hits.setdefault(f, {}).setdefault(nm, []).append((v, text))

    by_name = {}
    for f, d in hits.items():
        for nm in d:
            by_name.setdefault(nm, set()).add(f)

    rows, counts = [], {}
    for f in sorted(hits):
        d = hits[f]
        if len(d) != 1:
            status = "ambiguous"
            nm = "|".join(sorted(d))
        else:
            nm = next(iter(d))
            if len(by_name[nm]) > 1:
                status = "ambiguous"
            elif f not in known:
                status = "new"
            elif known[f] == nm:
                status = "agrees"
            else:
                status = "conflicts:" + known[f]
        sa, text = next(iter(d.values()))[0]
        rows.append((f, nm, sa, text, status))
        key = status.split(":")[0]
        counts[key] = counts.get(key, 0) + 1

    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
    with open(args.out, "w", newline="") as fo:
        w = csv.writer(fo)
        w.writerow(["addr", "name", "string_addr", "string", "status"])
        for f, nm, sa, text, status in rows:
            w.writerow([f"0x{f:08x}", nm, f"0x{sa:08x}", text, status])
    print(f"{len(named)} self-naming strings; {len(rows)} functions: "
          + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())))
    for f, nm, sa, text, status in rows:
        if status.startswith("conflicts"):
            print(f"  CONFLICT 0x{f:08X}: string says {nm}, symbols say {status.split(':', 1)[1]}")


if __name__ == "__main__":
    main()
