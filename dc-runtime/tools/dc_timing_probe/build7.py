#!/usr/bin/env python3
"""Build hardware probe disc 7 (probe7.s): render sanity (why disc 6's renders
timed out on hardware), then disc 6's render cases with the fixed setup; all
results as QR codes.

Original work, MIT licence (part of the game repository).

  python -I tools/dc_timing_probe/build7.py [--out DIR] [--ip-template IP.BIN|.gdi]
                                            [--expect FILE] [-D NAME=VALUE ...] [--no-disc]

Steps:
  1. probe7_gen.py writes <out>/gen/: QR tables, the cases (TA lists,
     textures, register lists), the expected hashes
     (--expect: a JSON file {hash index: [16 words]} from a harness run of a
     first build, i.e. our runtime's answers; default <out>/expect_ours.json,
     else build-dcprobe7/expect_ours.json, else zeros: every block then
     reports as different; DEBUG_DUMP builds always use zeros)
  2. assemble probe7.s (1ST_READ.BIN + listing + symbols)
  3. IP.BIN (title D2 RC HW PROBE 7, serial T0000IR7, V7.000; bootstrap
     copied at build time from your own game's IP.BIN, never stored in the
     repo), openMenu 5-track layout -> <out>/gdemu/P7/
  4. check_gdi.py's checks

Defines worth knowing: AUTO=1 (emulator runs: every QR page once, then
INFO+60 = 1), AUTO_HOLD, PAGE_FIELDS, CRASH_AT.
"""
import argparse
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import dcdisc  # noqa: E402
import check_gdi  # noqa: E402
import probe7_gen  # noqa: E402
from build2 import assemble  # noqa: E402

TITLE = "D2 RC HW PROBE 7"
PRODUCT = "T0000IR7"
VERSION = "V7.000"
VOLUME_ID = "D2RC_HW_PROBE_7"
README_TXT = (b"D2 RC HW PROBE 7 - homebrew Dreamcast test disc (PowerVR rendering and timing,\r\n"
              b"render sanity; results as QR codes; MIT licence).\r\nNot an audio CD.\r\n")
DEFAULT_DEFINES = {"DIAG_STACK": 0x8CFF8000}


def load_expect(path):
    if not path or not os.path.exists(path):
        return None
    with open(path) as f:
        d = json.load(f)
    return {int(k): v for k, v in d.items()}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", default=os.path.join(REPO, "build-dcprobe7"))
    ap.add_argument("--ip-template", help="your own IP.BIN, or a .gdi to read it from (read only)")
    ap.add_argument("--date", help="IP.BIN date YYYYMMDD (default today)")
    ap.add_argument("--expect", help="expected hashes (JSON); default <out>/expect_ours.json")
    ap.add_argument("--no-disc", action="store_true")
    ap.add_argument("-D", action="append", default=[], metavar="NAME=VALUE")
    args = ap.parse_args()
    out = os.path.abspath(args.out)
    gen = os.path.join(out, "gen")
    os.makedirs(gen, exist_ok=True)
    defines = dict(DEFAULT_DEFINES)
    for d in args.D:
        k, v = d.split("=", 1)
        defines[k.strip()] = int(v, 0)
    ep = args.expect
    if not ep:
        for cand in (os.path.join(out, "expect_ours.json"), os.path.join(REPO, "build-dcprobe7", "expect_ours.json")):
            if os.path.exists(cand):
                ep = cand
                break
    expect = load_expect(ep)
    if args.D and any(k.split("=")[0] in ("DEBUG_DUMP",) for k in args.D):
        expect = None           # debug dumps want every block: compare against zeros
    spec, cases = probe7_gen.emit(gen, qr_ver=22, qr_ecc="M", qr_mask=0, expect=expect)
    print(f"QR version {spec.ver}-M: {spec.size}x{spec.size} modules, byte capacity {spec.capacity}; "
          f"{len(cases)} cases, {len(probe7_gen.ALL_HASHES)} hashes, expected hashes "
          f"{'baked (' + str(len(expect)) + ')' if expect else 'not baked (zeros)'}")
    image = assemble(os.path.join(HERE, "probe7.s"), out, defines, [gen])
    print(f"1ST_READ.BIN: {len(image)} bytes")
    if args.no_disc:
        return 0
    ip = dcdisc.make_ip(dcdisc.load_ip_template(args.ip_template), title=TITLE, product=PRODUCT,
                        version=VERSION, date=args.date)
    disc = os.path.join(out, "gdemu", "P7")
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
    return 0


if __name__ == "__main__":
    sys.exit(main())
