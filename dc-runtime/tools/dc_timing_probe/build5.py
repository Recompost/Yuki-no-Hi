#!/usr/bin/env python3
"""Build hardware probe disc 5 (probe5.s): sound-RAM clear timing, Maple DMA
timing, an optional AICA filter tone page; every page as text and as a QR
code.

Original work, MIT licence (part of illbleed-recomp).

  python -I tools/dc_timing_probe/build5.py [--out DIR] [--ip-template IP.BIN|.gdi]
                                            [--copy-to DIR] [-D NAME=VALUE ...] [--no-disc]

Steps:
  1. probe5_gen.py writes <out>/gen/: the QR tables (qrgen.py), the AICA
     lists, the test tones and the ARM7 program
  2. assemble probe5.s, verify every instruction with recomp/sh4/decode.py,
     write 1ST_READ.BIN + listing + symbols
  3. IP.BIN (title ILLBLEED RECOMP HW PROBE 5, serial T0000IR5, V5.000;
     bootstrap copied at build time from your own game's IP.BIN, never stored
     in the repo), openMenu 5-track layout -> <out>/gdemu/P5/
  4. check_gdi.py's checks; --copy-to copies the disc folder (six files)

Defines worth knowing: AUTO=1 (emulator runs: every screen once, then
INFO+60 = 1), AUTO_FILTER=1 (AUTO also plays the tones), AUTO_HOLD,
HOLD_FIELDS (shorter runs), QR_VERSION (default 20; level M, mask 0).
"""
import argparse
import os
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import dcdisc  # noqa: E402
import check_gdi  # noqa: E402
import probe5_gen  # noqa: E402
from build2 import assemble  # noqa: E402

TITLE = "ILLBLEED RECOMP HW PROBE 5"
PRODUCT = "T0000IR5"
VERSION = "V5.000"
VOLUME_ID = "IRP_HW_PROBE_5"
README_TXT = (b"ILLBLEED RECOMP HW PROBE 5 - homebrew Dreamcast test disc (sound RAM clear and\r\n"
              b"Maple timing, AICA filter tones, QR output; illbleed-recomp, MIT licence).\r\n"
              b"Not an audio CD.\r\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", default=os.path.join(REPO, "build-dcprobe5"))
    ap.add_argument("--ip-template", help="your own IP.BIN, or a .gdi to read it from (read only)")
    ap.add_argument("--date", help="IP.BIN date YYYYMMDD (default today)")
    ap.add_argument("--copy-to", help="copy the disc folder (six files) here, e.g. for the SD card")
    ap.add_argument("--no-disc", action="store_true")
    ap.add_argument("-D", action="append", default=[], metavar="NAME=VALUE")
    args = ap.parse_args()
    out = os.path.abspath(args.out)
    gen = os.path.join(out, "gen")
    os.makedirs(gen, exist_ok=True)
    defines = {}
    for d in args.D:
        k, v = d.split("=", 1)
        defines[k.strip()] = int(v, 0)
    qv = defines.pop("QR_VERSION", 20)
    spec = probe5_gen.emit(gen, qr_ver=qv, qr_ecc="M", qr_mask=0)
    print(f"QR version {spec.ver}-M: {spec.size}x{spec.size} modules, byte capacity {spec.capacity}; "
          f"{len(probe5_gen.TONE_NAMES)} tone steps")
    image = assemble(os.path.join(HERE, "probe5.s"), out, defines, [gen])
    if args.no_disc:
        return 0
    ip = dcdisc.make_ip(dcdisc.load_ip_template(args.ip_template), title=TITLE, product=PRODUCT,
                        version=VERSION, date=args.date)
    disc = os.path.join(out, "gdemu", "P5")
    r = dcdisc.build_gdi_openmenu(disc, image, ip=ip, volume_id=VOLUME_ID, readme_text=README_TXT)
    with open(os.path.join(out, "IP.BIN"), "wb") as f:
        f.write(r["ip"])
    print(f"disc image: {os.path.join(disc, 'disc.gdi')} (openMenu layout: track05 at {r['t5_lba']} "
          f"x {r['t5_sectors']}, boot file at {r['boot_lba']})")
    info = check_gdi.check(os.path.join(disc, "disc.gdi"))
    if info["Name"] != TITLE or info["ProductNumber"] != PRODUCT or info["Version"] != VERSION:
        raise SystemExit("IP.BIN check: unexpected name/serial/version")
    if info.get("BootData") != image:
        raise SystemExit("1ST_READ.BIN read back through the ISO9660 differs from the assembled one")
    if args.copy_to:
        dst = os.path.abspath(args.copy_to)
        os.makedirs(dst, exist_ok=True)
        for fn in sorted(os.listdir(disc)):
            shutil.copy2(os.path.join(disc, fn), os.path.join(dst, fn))
        print(f"copied {len(os.listdir(disc))} files to {dst}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
