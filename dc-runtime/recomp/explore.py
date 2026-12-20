"""Ad-hoc idiom survey over the Ghidra function list (development aid)."""
import collections
import csv
import struct
import sys

from sh4.decode import decode, disasm

BASE = 0x8C010000
img = open(sys.argv[1], "rb").read()
funcs = [int(r["start"], 16) for r in csv.DictReader(open(sys.argv[2]))]


def op_at(a):
    return struct.unpack_from("<H", img, a - BASE)[0]


counts = collections.Counter()
examples = collections.defaultdict(list)
seen = set()
for f in funcs:
    work = [f]
    while work:
        pc = work.pop()
        while BASE <= pc < BASE + len(img) - 1 and pc not in seen:
            seen.add(pc)
            i = decode(op_at(pc))
            if i is None:
                counts["<illegal>"] += 1
                break
            counts[i.name] += 1
            if i.name in ("braf", "jmp", "lds_fpscr", "ldsl_fpscr", "fschg", "frchg", "ldc_sr", "trapa", "bsrf", "rte", "sleep", "ftrv", "fcnvsd", "fcnvds") and len(examples[i.name]) < 3:
                ctx = [f"{a:08x}: {disasm(decode(op_at(a)), a)}" for a in range(pc - 12, pc + 4, 2)]
                examples[i.name].append(ctx)
            if i.name in ("bt", "bf", "bt_s", "bf_s"):
                work.append(pc + 4 + i.sdisp8 * 2)
            if i.name == "bra":
                if i.delayed:
                    seen.add(pc + 2)
                pc = pc + 4 + i.sdisp12 * 2
                continue
            if i.name in ("rts", "jmp", "braf", "rte"):
                break
            pc += 2

for k in sorted(counts, key=lambda k: -counts[k]):
    print(f"{k:14s} {counts[k]}")
for k, v in examples.items():
    print("==", k)
    for ctx in v:
        print("   " + "\n   ".join(ctx))
        print()
