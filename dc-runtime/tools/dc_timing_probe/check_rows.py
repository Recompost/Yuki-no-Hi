#!/usr/bin/env python3
"""Check rows transcribed from a photo of the timing probe's screen.

Original work, MIT licence (part of illbleed-recomp).

Each row ends in a 2-digit hex checksum over its first 38 characters:
h = (h * 31 + c) & 0xFF.  Spacing need not be transcribed exactly: rows are
re-laid-out from their fields before checking.  Input: a text file (or
stdin) with one row per line, e.g.

  PASS A  CCR=0909  CABLE=0  MODE=VGA   89
  VBL 120F 25022817 TK 59.945HZ 5F
  1 EMPTY 8.00 8.00 2.0 4.00 3C
  0 MEASOVH 64.00 64.00 0.0 - 48

Prints OK / BAD per row, and a CSV of the test rows (name, min, median,
insn, cpi) for rows that check out.

  python -I check_rows.py rows.txt

Probe disc 2 (probe2.s) uses a spacing-free checksum, h = (h * 31 + c) & 0xFF
over the non-space characters of columns 0-37, so any row works as typed:

  python -I check_rows.py --probe2 rows.txt
"""
import re
import sys


def cksum(s):
    h = 0
    for ch in s.encode("ascii"):
        h = (h * 31 + ch) & 0xFF
    return h


def rjust(s, w):
    return s if len(s) >= w else " " * (w - len(s)) + s


def layout_test(tok):
    # id name min med insn cpi ck
    tid, name, mn, md, ins, cpi = tok[:6]
    row = rjust(tid, 2) + " " + name.ljust(7)[:7] + " " + rjust(mn, 7) + " " + rjust(md, 7) \
        + " " + rjust(ins, 4) + " " + rjust(cpi, 5) + " "
    return row


def layout_l1(text):
    m = re.match(r"PASS\s+([AB])\s+CCR=([0-9A-F]{4})\s+CABLE=(\d)\s+MODE=(\w+)\s+([0-9A-F]{2})$", text)
    if not m:
        return None, None
    row = f"PASS {m.group(1)}  CCR={m.group(2)}  CABLE={m.group(3)}  MODE={m.group(4).ljust(4)}  "
    return row, m.group(5)


def layout_l2(text):
    m = re.match(r"VBL\s+(\d+)F\s+(\d+|NO VBLANK)\s+TK\s+([\d.]+)?\s*HZ\s+([0-9A-F]{2})$", text)
    if not m:
        return None, None
    row = list("VBL    F            TK        HZ        ")
    f = rjust(m.group(1), 3)
    row[4:7] = f
    t = rjust(m.group(2), 9)
    row[10:19] = t
    if m.group(3):
        row[23:30] = rjust(m.group(3), 7)
    return "".join(row)[:38], m.group(4)


def cksum_ns(s):
    h = 0
    for ch in s.encode("ascii"):
        if ch != 32:
            h = (h * 31 + ch) & 0xFF
    return h


def main_probe2(src):
    bad = 0
    for line in src:
        tok = line.strip().upper().split()
        if not tok:
            continue
        ck = tok[-1]
        if len(tok) < 2 or not re.fullmatch(r"[0-9A-F]{2}", ck):
            print(f"?? {line.rstrip()}  (no checksum at the end)")
            bad += 1
            continue
        got = cksum_ns("".join(tok[:-1]))
        ok = got == int(ck, 16)
        bad += not ok
        print(f"{'OK ' if ok else 'BAD'} {' '.join(tok)}" + ("" if ok else f"   (computed {got:02X})"))
    return 1 if bad else 0


def main():
    args = sys.argv[1:]
    if args and args[0] == "--probe2":
        return main_probe2(open(args[1]) if len(args) > 1 else sys.stdin)
    src = open(sys.argv[1]) if len(sys.argv) > 1 else sys.stdin
    good = []
    bad = 0
    for line in src:
        text = " ".join(line.strip().upper().split())
        if not text:
            continue
        if text.startswith("PASS"):
            row, ck = layout_l1(text)
        elif text.startswith("VBL"):
            row, ck = layout_l2(text)
        else:
            tok = text.split()
            if len(tok) != 7:
                print(f"?? {line.rstrip()}  (expected 7 fields)")
                bad += 1
                continue
            row, ck = layout_test(tok), tok[6]
            if cksum(row) == int(ck, 16):
                good.append(tok)
        if row is None:
            print(f"?? {line.rstrip()}  (not recognised)")
            bad += 1
            continue
        ok = cksum(row) == int(ck, 16)
        bad += not ok
        print(f"{'OK ' if ok else 'BAD'} {row}{ck}" + ("" if ok else f"   (computed {cksum(row):02X})"))
    if good:
        print("\nid,name,min_cyc,med_cyc,insn,cpi")
        for t in good:
            print(",".join(t[:6]))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
