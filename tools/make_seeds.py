#!/usr/bin/env python3
"""Write config/seeds.txt (the translator's entry points, addresses only) from
the local, gitignored analysis files: the start of every function in a Ghidra
export (ExportFunctions.java) and every signature match of tools/sigmatch.py.
No names are written.

  python -I tools/make_seeds.py [--functions analysis/local/functions.csv]
         [--symbols analysis/local/sdk_symbols.csv] [--out config/seeds.txt]
"""
import argparse
import csv
import os


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--functions", default="analysis/local/functions.csv")
    ap.add_argument("--symbols", default="analysis/local/sdk_symbols.csv")
    ap.add_argument("--out", default="config/seeds.txt")
    args = ap.parse_args()
    tags = {}
    if os.path.exists(args.functions):
        for r in csv.DictReader(open(args.functions)):
            tags.setdefault(int(r["start"], 16), set()).add("ghidra")
    if os.path.exists(args.symbols):
        for r in csv.DictReader(open(args.symbols)):
            if r["how"].startswith("sig"):
                tags.setdefault(int(r["addr"], 16), set()).add("sig")
    if not tags:
        raise SystemExit("no input: neither file exists")
    with open(args.out, "w", newline="\n") as f:
        f.write("# Function entry points the translator starts from (recomp/recomp.py, find_code_pointers.py).\n"
                "# <address> <how>: ghidra = Ghidra auto-analysis found a function there,\n"
                "# sig = a byte-signature match against the Katana SDK libraries (tools/sigmatch.py).\n"
                "# Addresses only: no names (local names: analysis/local/sdk_symbols.csv, optional).\n"
                "# More entries: config/extra_functions.txt (by hand), config/pointer_functions.txt.\n"
                "# Written by tools/make_seeds.py.\n")
        for a in sorted(tags):
            f.write(f"0x{a:08X} {','.join(sorted(tags[a]))}\n")
    print(f"{len(tags)} entry points -> {args.out}")


if __name__ == "__main__":
    main()
