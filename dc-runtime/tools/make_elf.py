#!/usr/bin/env python3
"""Wrap a raw Dreamcast 1ST_READ.BIN in a minimal SH-4 (little-endian) ELF.

The boot file is loaded by the BIOS at 0x8C010000 and execution starts there.
An ELF lets Ghidra / objdump / IDA load it at the correct address with the
correct architecture without manual setup.

Usage: python -I make_elf.py <1ST_READ.BIN> <out.elf> [load_addr]
"""
import struct
import sys

EM_SH = 42


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)
    src, dst = sys.argv[1], sys.argv[2]
    base = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0x8C010000
    code = open(src, "rb").read()

    ehsize, phsize = 52, 32
    off = 0x1000  # page-align segment data
    eh = struct.pack(
        "<4sBBBBB7sHHIIIIIHHHHHH",
        b"\x7fELF", 1, 1, 1, 0, 0, b"\0" * 7,  # 32-bit, LE, v1
        2, EM_SH, 1, base, ehsize, 0,  # ET_EXEC, entry, phoff, shoff
        0, ehsize, phsize, 1, 40, 0, 0,  # flags, sizes, phnum=1, no sections
    )
    # PT_LOAD RWX; memsz extends to end of 16 MiB main RAM so .bss is mapped
    memsz = max(len(code), 0x8D000000 - base)
    ph = struct.pack("<IIIIIIII", 1, off, base, base & 0x1FFFFFFF,
                     len(code), memsz, 7, 0x1000)
    with open(dst, "wb") as f:
        f.write(eh + ph)
        f.write(b"\0" * (off - ehsize - phsize))
        f.write(code)
    print(f"wrote {dst}: entry {base:#x}, {len(code):#x} bytes")


if __name__ == "__main__":
    main()
