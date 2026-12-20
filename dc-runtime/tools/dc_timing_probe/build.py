#!/usr/bin/env python3
"""Build the Dreamcast timing probe disc image (GDI for GDEMU / MODE /
GD MENU Card Manager + openMenu).

Original work, MIT licence (part of illbleed-recomp).

  python -I tools/dc_timing_probe/build.py [--out DIR] [--ip-template IP.BIN|.gdi]

Steps:
  1. assemble probe.s (+ dclib/*.s) -> 1ST_READ.BIN (+ listing, symbols)
  2. verify every instruction with recomp/sh4/decode.py (independent decoder)
  3. IP.BIN via dcdisc.make_ip: header written here (title, serial T0000IRP,
     region free, VGA); bootstrap copied at build time from YOUR OWN game
     disc's IP.BIN (default: extracted/IP.BIN, made by tools/gdi_extract.py).
     Sega's bootstrap is never stored in the repo; the image is for personal
     use only.
  4. dcdisc.build_gdi_openmenu: openMenu's 5-track cooked layout (default),
     or with --layout tosec dcdisc.build_gdi: the old 3-track TOSEC layout
  5. check_gdi.py's checks (GD MENU Card Manager's parsing rules)

Output (default: <repo>/build-dcprobe/, gitignored):
  gdemu/B/         the probe disc to hand over (disc.gdi, track01.iso,
                   track02.raw, track03.iso, track04.raw, track05.iso)
  gdemu/A/         test disc A (--fill: fill.s, screen green)
  1ST_READ.BIN, IP.BIN, probe.lst, probe.dis, probe.sym (fill/: disc A's)
  disc/            --layout tosec only
"""
import argparse
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import sh4asm  # noqa: E402
import dcdisc  # noqa: E402
import check_gdi  # noqa: E402

TITLE = "ILLBLEED RECOMP TIMING PROBE"
PRODUCT = "T0000IRP"          # serial shown by GD MENU Card Manager / openMenu
VERSION = "V1.002"
SAFE_TITLE = TITLE + " SAFE"
SAFE_PRODUCT = "T0000IRS"
VOLUME_ID = "IRP_TIMING_PROBE"
README_TXT = (b"ILLBLEED RECOMP TIMING PROBE - homebrew SH-4 timing test disc for the\r\n"
              b"Sega Dreamcast (illbleed-recomp, MIT licence).  Not an audio CD.\r\n")
# test disc A (--fill): a minimal 1ST_READ that fills the screen green
FILL_TITLE = "PROBE TEST A FILL"
FILL_PRODUCT = "T0000IRA"
FILL_VERSION = "V1.000"
FILL_VOLUME_ID = "IRP_TEST_A_FILL"
FILL_README = (b"PROBE TEST A FILL - homebrew Dreamcast boot test (illbleed-recomp, MIT\r\n"
               b"licence): fills the screen green.  Not an audio CD.\r\n")


def load_decoder():
    path = os.path.join(REPO, "recomp", "sh4", "decode.py")
    spec = importlib.util.spec_from_file_location("sh4_decode_for_probe", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def disassemble(image, base, items, dec):
    """Independent disassembly of the code items (repository decoder)."""
    out = []
    for it in items:
        if it.kind in ("insn", "li"):
            op = struct.unpack_from("<H", image, it.addr - base)[0]
            out.append(f"{it.addr:08X} {op:04X}  {dec.disasm(dec.decode(op), it.addr):34s} ; {it.src}")
    return "\n".join(out) + "\n"


def assemble(src, out, defines):
    """Assemble src, verify against decode.py, write 1ST_READ.BIN + listings."""
    a = sh4asm.Assembler(defines)
    image, items = a.assemble(src)
    dec = load_decoder()
    n = sh4asm.verify_image(image, a.base, items, dec)
    stem = os.path.splitext(os.path.basename(src))[0]
    with open(os.path.join(out, "1ST_READ.BIN"), "wb") as f:
        f.write(image)
    with open(os.path.join(out, stem + ".lst"), "w") as f:
        f.write(sh4asm.listing(image, a.base, items))
    with open(os.path.join(out, stem + ".dis"), "w") as f:
        f.write(disassemble(image, a.base, items, dec))
    with open(os.path.join(out, stem + ".sym"), "w") as f:
        for k, v in sorted(a.symbols.items(), key=lambda kv: kv[1]):
            f.write(f"{v & 0xFFFFFFFF:08X} {k}\n")
    print(f"1ST_READ.BIN: {len(image)} bytes, {n} instructions verified against decode.py")
    return image


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", help="output folder (default build-dcprobe/, or build-dcprobe-safe/ with --safe)")
    ap.add_argument("--ip-template", help="your own IP.BIN, or a .gdi to read it from (read only)")
    ap.add_argument("--date", help="IP.BIN release date YYYYMMDD (default: today)")
    ap.add_argument("--no-disc", action="store_true", help="only assemble 1ST_READ.BIN")
    ap.add_argument("--safe", action="store_true",
                    help="safe variant (-D SAFE=1: no CCR writes, no store-queue tests), "
                         "serial T0000IRS, written to disc-safe/")
    ap.add_argument("-D", action="append", default=[], metavar="NAME=VALUE",
                    help="override a probe.s .equ (e.g. -D FIRST_TEST=25 for debugging)")
    ap.add_argument("--fill", action="store_true",
                    help="build test disc A instead (fill.s: screen green, serial T0000IRA)")
    ap.add_argument("--layout", choices=("openmenu", "tosec"), default="openmenu",
                    help="disc layout: openMenu's 5-track cooked layout (default) or the "
                         "old 3-track TOSEC one (V1.001)")
    args = ap.parse_args()
    if args.fill and args.safe:
        raise SystemExit("--fill and --safe are separate discs")
    if args.out is None:
        args.out = os.path.join(REPO, "build-dcprobe-safe" if args.safe else "build-dcprobe")
        if args.fill:
            args.out = os.path.join(REPO, "build-dcprobe", "fill")
    os.makedirs(args.out, exist_ok=True)

    defines = {}
    for d in args.D:
        k, v = d.split("=", 1)
        defines[k.strip()] = int(v, 0)
    src, title, product, version = "probe.s", TITLE, PRODUCT, VERSION
    volume_id, readme, sub = VOLUME_ID, README_TXT, "disc"
    gdemu_sub = "B"
    if args.safe:
        defines["SAFE"] = 1
        title, product, sub, gdemu_sub = SAFE_TITLE, SAFE_PRODUCT, "disc-safe", "SAFE"
    if args.fill:
        src, title, product, version = "fill.s", FILL_TITLE, FILL_PRODUCT, FILL_VERSION
        volume_id, readme, sub = FILL_VOLUME_ID, FILL_README, "disc-fill"
    image = assemble(os.path.join(HERE, src), args.out, defines)
    if args.no_disc:
        return 0

    ip = dcdisc.make_ip(dcdisc.load_ip_template(args.ip_template), title=title,
                        product=product, version=version, date=args.date)
    if args.layout == "openmenu":
        # the folder to hand over: <repo>/build-dcprobe/gdemu/A (fill) or B
        root = os.path.join(REPO, "build-dcprobe") if args.fill else args.out
        disc = os.path.join(root, "gdemu", "A" if args.fill else gdemu_sub)
        r = dcdisc.build_gdi_openmenu(disc, image, ip=ip, volume_id=volume_id,
                                      readme_text=readme)
        ip = r["ip"]
        print(f"disc image: {os.path.join(disc, 'disc.gdi')} (openMenu layout: track03 "
              f"{r['t3_sectors']} sectors, track04 at {r['t4_lba']}, track05 at {r['t5_lba']} "
              f"x {r['t5_sectors']}, boot file at {r['boot_lba']})")
    else:
        disc = os.path.join(args.out, sub)
        total, ip = dcdisc.build_gdi(disc, image, ip=ip, volume_id=volume_id, readme_text=readme)
        print(f"disc image: {os.path.join(disc, 'disc.gdi')} (track03: {total} sectors)")
    with open(os.path.join(args.out, "IP.BIN"), "wb") as f:
        f.write(ip)
    info = check_gdi.check(os.path.join(disc, "disc.gdi"))
    if info["Name"] != title or info["ProductNumber"] != product or info["Version"] != version:
        raise SystemExit("IP.BIN check: unexpected name/serial/version")
    if info.get("BootData") != image:
        raise SystemExit("1ST_READ.BIN read back through the ISO9660 differs from the assembled one")
    return 0


if __name__ == "__main__":
    sys.exit(main())
